#include "bitstream.hpp"

#include "access_unit.hpp"
#include "bits.hpp"
#include "crc.h"
#include "mlp.hpp"

namespace thd::enc {
namespace {

void major_sync(BitWriter& w, unsigned depth) {
    FormatInfo format;
    format.presentation_channel_assignment_6ch = 1;
    format.presentation_channel_assignment_8ch = 1;
    w.put(32, kFormatSyncFBA);
    w.put(32, format.pack());
    w.put(16, kMajorSyncSignature);
    w.put(16, 0x8000); // constant FIFO delay
    w.pad(16);
    w.put_bit(true);
    w.put(15, depth == 16 ? 692 : 948);
    w.put(4, 1);
    w.pad(4);
    w.put(8, 0x14); // both larger presentations copy stereo
    w.pad(10);
    w.put_signed(7, 0);
    w.put(6, 31);
    w.put(6, 15);
    for (unsigned source_bits : {5u, 6u}) {
        w.put(5, 31);
        w.put(6, 15);
        w.pad(source_bits);
    }
    w.pad(2);
    w.put(16, thd_crc16_major_sync(w.bytes().data() + kMlpSyncHeaderBytes, kMajorSyncBaseSize - 2));
}

bool restart_block(BitWriter& w, unsigned depth, uint16_t time, uint8_t check) {
    w.put(2, 3);
    const auto start = w.bit_count();
    w.put(14, mlp::kRestartSync31EA);
    w.put(16, time);
    w.put(4, 0); // min_chan
    w.put(4, 1); // max_chan
    w.put(4, 1); // max_matrix_chan
    w.put(4, 0);
    w.put(23, 0x123456);
    w.put_signed(4, 0);
    for (unsigned i = 0; i < 3; ++i)
        w.put(5, 24);
    w.put_bit(false);
    w.put(8, check);
    w.pad(16);
    w.put(6, 0);
    w.put(6, 1);
    // Finish only a copy. The CRC starts in the partial byte on the wire.
    const auto count = w.bit_count() - start;
    if (count != 113 + 6 * 2 || w.error())
        return false;
    auto copy = w;
    w.put(8, thd_crc8_restart_bits(copy.finish().data(), start, count));

    w.put(2, 1); // inherit presence mask, change blocksize
    w.put(9, 40);
    w.pad(2); // inherit matrix and output shift
    w.put_bit(depth == 16);
    if (depth == 16) {
        w.put(4, 8);
        w.put(4, 8);
    }
    w.pad(2); // both channels retain book 0, offset 0, L=24
    return !w.error();
}

} // namespace

bool pack_literal_au(std::span<const int32_t, 80> samples, unsigned depth, uint64_t index,
                     uint8_t previous_check, bool final, unsigned padding,
                     std::vector<uint8_t>& out) {
    if ((depth != 16 && depth != 24) || padding >= 40 || (!final && padding))
        return false;
    const bool major = index % 8 == 0;
    const auto time = static_cast<uint16_t>(index * 40);
    BitWriter w;
    w.pad(16); // patch nibble and word count after packing the segment
    w.put(16, static_cast<uint16_t>(time - 40));
    if (major)
        major_sync(w, depth);
    const auto directory = w.bytes().size();
    w.put(4, major ? 2 : 6);
    w.pad(12);
    const auto segment = w.bytes().size();
    if (major) {
        if (!restart_block(w, depth, time, previous_check))
            return false;
    } else {
        w.put_bit(false);
    }
    for (int32_t v : samples) {
        if (v < -8388608 || v > 8388607 || (depth == 16 && (v & 255)))
            return false;
        w.put(depth, static_cast<uint32_t>(v + 8388608) >> (24 - depth));
    }
    w.put_bit(true);
    w.align(16);
    if (final) {
        w.put(18, 0x348d3);
        w.put_bit(padding != 0);
        w.put(13, padding ? padding : 0x1234);
    }
    const auto payload = w.bytes().size() - segment;
    const auto parity = thd_xor_bytes(w.bytes().data() + segment, payload) ^ THD_PARITY_CONSTANT;
    const auto crc = thd_crc8_substream(w.bytes().data() + segment, payload);
    w.put(8, parity);
    w.put(8, crc);

    const auto size = w.bytes().size();
    const unsigned expected = 10 * depth + (major ? 56 : 10) + (final ? 4 : 0);
    if (w.error() || size != expected || size > kMaxAccessUnitBytes ||
        !w.patch(4, 12, size / 2) || !w.patch(directory * 8 + 4, 12, (size - segment) / 2))
        return false;
    const auto nibble = 15 ^ thd_xor_nibbles(w.bytes().data(), kMlpSyncHeaderBytes) ^
                        thd_xor_nibbles(w.bytes().data() + directory, 2);
    if (!w.patch(0, 4, nibble))
        return false;
    out.insert(out.end(), w.bytes().begin(), w.bytes().end());
    return true;
}

} // namespace thd::enc
