#include "bitstream.hpp"

#include "access_unit.hpp"
#include "bits.hpp"
#include "crc.h"
#include "mlp.hpp"

namespace thd::enc {
namespace {

void major_sync(BitWriter& w, const Unit& unit) {
    FormatInfo format;
    format.audio_sampling_frequency = unit.frames == 40 ? 0 : unit.frames == 80 ? 1 : 2;
    format.presentation_channel_assignment_6ch = 1;
    format.presentation_channel_assignment_8ch = 1;
    w.put(32, kFormatSyncFBA);
    w.put(32, format.pack());
    w.put(16, kMajorSyncSignature);
    w.put(16, 0x8000); // constant FIFO delay
    w.pad(16);
    w.put_bit(true);
    w.put(15, literal_peak(unit.frames, unit.depth));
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

bool restart_block(BitWriter& w, uint16_t time, uint8_t check) {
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

    return !w.error();
}

void write_channel(BitWriter& w, const Channel& old, const Channel& next) {
    const auto& fir = next.fir;
    const bool changed = old.fir != fir || old.coding != next.coding;
    w.put_bit(changed);
    if (!changed)
        return;
    w.put_bit(old.fir != fir);
    if (old.fir != fir) {
        w.put(4, fir.order);
        if (fir.order) {
            w.put(4, fir.shift);
            w.put(5, fir.width);
            w.put(3, fir.scale);
            for (unsigned k = 0; k < fir.order; ++k)
                w.put_signed(fir.width, fir.taps[k] >> fir.scale);
            w.put_bit(false);
        }
    }
    w.put_bit(false); // IIR
    w.put_bit(old.coding.offset != next.coding.offset);
    if (old.coding.offset != next.coding.offset)
        w.put_signed(15, next.coding.offset);
    w.put(2, next.coding.book);
    w.put(5, next.coding.lsbs);
}

void write_parameters(BitWriter& w, const Parameters& old, const Parameters& next) {
    w.put_bit(false); // retain presence mask
    w.put_bit(old.size != next.size);
    if (old.size != next.size)
        w.put(9, next.size);
    w.put_bit(old.lift != next.lift);
    if (old.lift != next.lift) {
        w.put(4, next.lift != Lift::Identity);
        if (next.lift != Lift::Identity) {
            w.put(4, next.lift == Lift::RightMinusLeft);
            w.pad(5); // integer coefficients, no bypass
            for (unsigned i = 0; i < 2; ++i) {
                w.put_bit(true);
                w.put_signed(2, 1);
            }
            w.pad(2); // EA noise sources
        }
    }
    w.put_bit(false); // output shifts
    const bool quant = old.ch[0].q != next.ch[0].q || old.ch[1].q != next.ch[1].q;
    w.put_bit(quant);
    if (quant)
        for (const auto& ch : next.ch)
            w.put(4, ch.q);
    for (unsigned c = 0; c < 2; ++c)
        write_channel(w, old.ch[c], next.ch[c]);
}
} // namespace

unsigned header_bits(const Parameters& old, const Parameters& next, bool restart) {
    if (!restart && old == next)
        return 1;
    unsigned bits = (restart ? 135 : 2) + 7;
    if (old.size != next.size)
        bits += 9;
    if (old.lift != next.lift)
        bits += next.lift == Lift::Identity ? 4 : 21;
    if (old.ch[0].q != next.ch[0].q || old.ch[1].q != next.ch[1].q)
        bits += 8;
    for (unsigned c = 0; c < 2; ++c) {
        const auto& ch = next.ch[c];
        bits += channel_bits(old.ch[c].coding, ch.coding, old.ch[c].fir == ch.fir ? 0 : ch.fir.bits());
    }
    return bits;
}

unsigned literal_peak(unsigned frames, unsigned depth) {
    return (128 * (frames * depth / 4 + 56) + frames - 1) / frames;
}

void patch_peak(std::span<uint8_t> au, unsigned peak) {
    auto* major = au.data() + kMlpSyncHeaderBytes;
    major[14] = static_cast<uint8_t>(0x80 | (peak >> 8));
    major[15] = static_cast<uint8_t>(peak);
    const auto crc = thd_crc16_major_sync(major, kMajorSyncBaseSize - 2);
    major[26] = static_cast<uint8_t>(crc >> 8);
    major[27] = static_cast<uint8_t>(crc);
}

bool pack_au(const Unit& unit, Parameters old, const Plan& plan, std::vector<uint8_t>& out) {
    if (!plan.count || plan.count > 4 || unit.padding >= unit.frames || (!unit.final && unit.padding))
        return false;
    const bool major = unit.major();
    const auto time = static_cast<uint16_t>(unit.index * unit.frames);
    BitWriter w;
    w.pad(16);
    w.put(16, static_cast<uint16_t>(time - unit.frames));
    if (major)
        major_sync(w, unit);
    const auto directory = w.bytes().size();
    w.put(4, major ? 2 : 6);
    w.pad(12);
    const auto segment = w.bytes().size();
    unsigned pos = 0;
    for (unsigned k = 0; k < plan.count; ++k) {
        const auto& next = plan.blocks[k];
        const bool restart = major && !k;
        if (next.size < 8 || next.size > unit.frames - pos)
            return false;
        if (restart) {
            if (!restart_block(w, time, unit.previous_check))
                return false;
        } else if (old != next) {
            w.put(2, 2);
        } else {
            w.put_bit(false);
        }
        if (restart || old != next)
            write_parameters(w, old, next);
        for (unsigned i = pos; i < pos + next.size; ++i)
            for (unsigned c = 0; c < 2; ++c)
                if (!put_residual(w, plan.residual[c][i], next.ch[c].q, next.ch[c].coding))
                    return false;
        pos += next.size;
        w.put_bit(k + 1 == plan.count);
        old = next;
    }
    if (pos != unit.frames || w.bit_count() - segment * 8 != plan.bits)
        return false;
    w.align(16);
    if (unit.final) {
        w.put(18, 0x348d3);
        w.put_bit(unit.padding != 0);
        w.put(13, unit.padding ? unit.padding : 0x1234);
    }
    const auto payload = w.bytes().size() - segment;
    const auto parity = thd_xor_bytes(w.bytes().data() + segment, payload) ^ THD_PARITY_CONSTANT;
    const auto crc = thd_crc8_substream(w.bytes().data() + segment, payload);
    w.put(8, parity);
    w.put(8, crc);

    const auto size = w.bytes().size();
    const unsigned expected = segment + 2 * ((plan.bits + 15) / 16) + (unit.final ? 6 : 2);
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
