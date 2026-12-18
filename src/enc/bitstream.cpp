#include "bitstream.hpp"

#include "access_unit.hpp"
#include "bits.hpp"
#include "crc.h"
#include "mlp.hpp"

namespace thd::enc {
namespace {

void major_sync(BitWriter& w, const Unit& unit, const Topology& layout) {
    FormatInfo format;
    format.audio_sampling_frequency = unit.frames == 40 ? 0 : unit.frames == 80 ? 1 : 2;
    format.presentation_channel_assignment_6ch = layout.assign6;
    format.presentation_channel_assignment_8ch = layout.assign8;
    w.put(32, kFormatSyncFBA);
    w.put(32, format.pack());
    w.put(16, kMajorSyncSignature);
    w.put(16, 0x8000); // constant FIFO delay
    w.pad(16);
    w.put_bit(true);
    w.put(15, literal_peak(unit.frames, unit.depth)); // patched on multi-stream finish
    w.put(4, layout.streams);
    w.pad(4);
    w.put(8, layout.substream_info);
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

bool restart_block(BitWriter& w, uint16_t time, uint8_t check, StreamRange range) {
    w.put(2, 3);
    const auto start = w.bit_count();
    w.put(14, range.eb ? mlp::kRestartSync31EB : mlp::kRestartSync31EA);
    w.put(16, time);
    w.put(4, range.first);
    w.put(4, range.outputs() - 1);
    w.put(4, range.outputs() - 1);
    w.put(4, 0);
    w.put(23, 0x123456);
    w.put_signed(4, 0);
    for (unsigned i = 0; i < 3; ++i)
        w.put(5, 24);
    w.put_bit(false);
    w.put(8, check);
    w.pad(16);
    for (unsigned c = 0; c < range.outputs(); ++c)
        w.put(6, c);
    // Finish only a copy. The CRC starts in the partial byte on the wire.
    const auto count = w.bit_count() - start;
    if (count != 113 + 6 * range.outputs() || w.error())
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

bool quant_changed(const Parameters& old, const Parameters& next, StreamRange range) {
    for (unsigned c = 0; c < range.count; ++c)
        if (old.ch[c].q != next.ch[c].q)
            return true;
    return false;
}

void write_parameters(BitWriter& w, const Parameters& old, const Parameters& next, StreamRange range) {
    w.put_bit(false); // retain presence mask
    w.put_bit(old.size != next.size);
    if (old.size != next.size)
        w.put(9, next.size);
    w.put_bit(old.lift != next.lift);
    if (old.lift != next.lift) {
        w.put(4, next.lift != Lift::Identity);
        if (next.lift != Lift::Identity) {
            const unsigned left = range.outputs() - 2;
            w.put(4, left + (next.lift == Lift::RightMinusLeft));
            w.pad(5); // integer coefficients, no bypass
            w.pad(left); // no lower-column coefficients
            for (unsigned i = 0; i < 2; ++i) {
                w.put_bit(true);
                w.put_signed(2, 1);
            }
            w.pad(range.eb ? 4 : 2); // EB noise shift or EA noise coefficients
        }
    }
    w.put_bit(false); // output shifts
    const bool quant = quant_changed(old, next, range);
    w.put_bit(quant);
    if (quant) {
        w.pad(4 * range.first);
        for (unsigned c = 0; c < range.count; ++c)
            w.put(4, next.ch[c].q);
    }
    for (unsigned c = 0; c < range.count; ++c)
        write_channel(w, old.ch[c], next.ch[c]);
}
} // namespace

unsigned header_bits(const Parameters& old, const Parameters& next, bool restart, StreamRange range) {
    if (!restart && old == next)
        return 1;
    unsigned bits = (restart ? 123 + 6 * range.outputs() : 2) + 5 + range.count;
    if (old.size != next.size)
        bits += 9;
    if (old.lift != next.lift)
        bits += next.lift == Lift::Identity ? 4 : 17 + range.outputs() + (range.eb ? 4 : 2);
    if (quant_changed(old, next, range))
        bits += 4 * range.outputs();
    for (unsigned c = 0; c < range.count; ++c) {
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

void patch_timing(std::span<uint8_t> au, bool major, unsigned streams,
                  uint16_t input, bool constant, unsigned peak) {
    if (major) {
        au[kMlpSyncHeaderBytes + 10] = constant ? 0x80 : 0;
        patch_peak(au, peak); // also covers the updated flags
    }
    au[2] = static_cast<uint8_t>(input >> 8);
    au[3] = static_cast<uint8_t>(input);
    au[0] &= 0x0f;
    const auto dir = kMlpSyncHeaderBytes + (major ? kMajorSyncBaseSize : 0);
    const auto nibble = 15 ^ thd_xor_nibbles(au.data(), kMlpSyncHeaderBytes) ^
                        thd_xor_nibbles(au.data() + dir, streams * 2);
    au[0] |= static_cast<uint8_t>(nibble << 4);
}

unsigned literal_size(const Unit& unit, const Topology& layout) {
    unsigned size = 4 + (unit.major() ? 28 : 0) + 2 * layout.streams;
    for (unsigned j = 0; j < layout.streams; ++j) {
        const auto range = layout.ranges[j];
        Parameters p;
        p.size = unit.frames;
        for (unsigned c = 0; c < range.count; ++c)
            p.ch[c].q = 24 - unit.depth;
        const unsigned overhead = (unit.major() ? header_bits({}, p, true, range) : 1) + 1;
        size += 2 * ((overhead + 15) / 16) + range.count * unit.frames * unit.depth / 8 +
                (unit.final ? 6 : 2);
    }
    return size;
}

unsigned packed_size(const Unit& unit, std::span<const Segment> segments) {
    unsigned size = 4 + (unit.major() ? 28 : 0);
    for (const auto& s : segments)
        size += 2 + 2 * ((s.plan.bits + 15) / 16) + (unit.final ? 6 : 2);
    return size;
}

static bool write_segment(BitWriter& w, const Unit& unit, StreamRange range, const Segment& data) {
    const Plan& plan = data.plan;
    if (!plan.count || plan.count > range.max_blocks())
        return false;
    const auto time = static_cast<uint16_t>(unit.index * unit.frames);
    auto old = data.old;
    const auto segment = w.bytes().size();
    unsigned pos = 0;
    for (unsigned k = 0; k < plan.count; ++k) {
        const auto& next = plan.blocks[k];
        const bool restart = unit.major() && !k;
        if (next.size < 8 || next.size > unit.frames - pos)
            return false;
        if (restart) {
            if (!restart_block(w, time, data.check, range))
                return false;
        } else if (old != next) {
            w.put(2, 2);
        } else {
            w.put_bit(false);
        }
        if (restart || old != next)
            write_parameters(w, old, next, range);
        for (unsigned i = pos; i < pos + next.size; ++i)
            for (unsigned c = 0; c < range.count; ++c)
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

    return !w.error();
}

bool pack_segments(const Unit& unit, const Topology& layout, std::span<const Segment> segments,
                   std::vector<uint8_t>& out) {
    if (segments.size() != layout.streams || unit.padding >= unit.frames || (!unit.final && unit.padding))
        return false;
    BitWriter w;
    w.pad(16);
    w.put(16, static_cast<uint16_t>(unit.index * unit.frames - unit.frames));
    if (unit.major())
        major_sync(w, unit, layout);
    const auto directory = w.bytes().size();
    for (unsigned j = 0; j < layout.streams; ++j) {
        w.put(4, unit.major() ? 2 : 6);
        w.pad(12);
    }
    const auto start = w.bytes().size();
    for (unsigned j = 0; j < layout.streams; ++j) {
        if (!write_segment(w, unit, layout.ranges[j], segments[j]))
            return false;
        const auto end = (w.bytes().size() - start) / 2;
        if (end > 4095 || !w.patch(8 * directory + 16 * j + 4, 12, end))
            return false;
    }
    const auto size = w.bytes().size();
    if (w.error() || size != packed_size(unit, segments) || size > kMaxAccessUnitBytes ||
        !w.patch(4, 12, size / 2))
        return false;
    if (!unit.major() && w.bytes()[start] == 0xf8 && w.bytes()[start + 1] == 0x72)
        return false;
    const auto nibble = 15 ^ thd_xor_nibbles(w.bytes().data(), kMlpSyncHeaderBytes) ^
                        thd_xor_nibbles(w.bytes().data() + directory, start - directory);
    if (!w.patch(0, 4, nibble))
        return false;
    out.insert(out.end(), w.bytes().begin(), w.bytes().end());
    return true;
}

bool pack_au(const Unit& unit, Parameters old, const Plan& plan, std::vector<uint8_t>& out) {
    const Segment segment{old, plan, unit.previous_check};
    return pack_segments(unit, *topology(Layout::Stereo), std::span(&segment, 1), out);
}

} // namespace thd::enc
