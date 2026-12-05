#include "access_unit.hpp"

#include "bits.hpp"
#include "crc.h"

namespace thd {

bool AccessUnitInfo::all_checks_ok() const noexcept {
    if (!check_nibble_ok())
        return false;
    if (is_major_sync && !major.crc_ok())
        return false;
    for (unsigned i = 0; i < substreams; ++i)
        if (!seg[i].parity_ok() || !seg[i].crc_ok())
            return false;
    if (extra.present && !extra.padding_only &&
        (!extra.length_nibble_ok || !extra.length_fits || !extra.parity_ok()))
        return false;
    return true;
}

std::size_t access_unit_length(std::span<const uint8_t> au) noexcept {
    if (au.size() < 2)
        return 0;
    return (((std::size_t{au[0]} & 0xF) << 8) | au[1]) * 2u;
}

bool has_major_sync(std::span<const uint8_t> au) noexcept {
    if (au.size() < 8)
        return false;
    const uint32_t w = uint32_t{au[4]} << 24 | uint32_t{au[5]} << 16 | uint32_t{au[6]} << 8 | au[7];
    return w == kFormatSyncFBA || w == kFormatSyncFBB;
}

Status parse_access_unit(std::span<const uint8_t> au, const MajorSyncInfo* current_major,
                         AccessUnitInfo& out) noexcept {
    out = AccessUnitInfo{};
    if (au.size() < kMlpSyncHeaderBytes)
        return Status::Truncated;
    const std::size_t len = access_unit_length(au);
    if (len < kMlpSyncHeaderBytes)
        return Status::BadAccessUnitLength;
    if (au.size() < len)
        return Status::Truncated;
    au = au.first(len);
    out.length_bytes = len;
    out.check_nibble = static_cast<uint8_t>(au[0] >> 4);
    out.input_timing = static_cast<uint16_t>(au[2] << 8 | au[3]);

    std::size_t pos = kMlpSyncHeaderBytes;
    const MajorSyncInfo* major = current_major;
    Status first_check_error = Status::Ok;

    if (has_major_sync(au)) {
        out.is_major_sync = true;
        const Status s = parse_major_sync(au.subspan(pos), out.major);
        if (s == Status::BadMajorSyncCrc)
            first_check_error = s;
        else if (s != Status::Ok)
            return s;
        pos += out.major.size_bytes;
        major = &out.major;
    }
    if (!major)
        return Status::NoMajorSync;
    if (major->substreams == 0)
        return Status::BadSubstreamCount;
    if (major->substreams > kMaxSubstreams)
        return Status::Unsupported;
    out.substreams = major->substreams;

    // substream_directory
    const std::size_t dir_begin = pos;
    BitReader br(au.subspan(pos));
    for (unsigned i = 0; i < out.substreams; ++i) {
        SubstreamDirEntry& e = out.dir[i];
        e.extra_substream_word = br.get_bit();
        e.restart_nonexistent = br.get_bit();
        e.crc_present = br.get_bit();
        e.reserved = static_cast<uint8_t>(br.get(1));
        e.end_ptr = static_cast<uint16_t>(br.get(12));
        if (e.extra_substream_word) {
            e.drc_gain_update = static_cast<int16_t>(br.get_signed(9));
            e.drc_time_update = static_cast<uint8_t>(br.get(3));
            e.drc_reserved = static_cast<uint8_t>(br.get(4));
        }
    }
    if (br.overrun())
        return Status::Truncated;
    pos += br.pos() / 8;
    out.start = pos;

    // check_nibble covers the 4-byte MLP sync header and the directory, but
    // not major_sync_info() (S1 4.1.1).
    out.nibble_xor = thd_xor_nibbles(au.data(), kMlpSyncHeaderBytes) ^
                     thd_xor_nibbles(au.data() + dir_begin, pos - dir_begin);
    if (!out.check_nibble_ok() && first_check_error == Status::Ok)
        first_check_error = Status::BadCheckNibble;

    // Segments: substream i occupies [start + 2*end[i-1], start + 2*end[i]).
    std::size_t prev_end = out.start;
    for (unsigned i = 0; i < out.substreams; ++i) {
        const std::size_t end = out.start + 2u * out.dir[i].end_ptr;
        if (end < prev_end || end > len)
            return Status::BadDirectory;
        SubstreamSegmentRef& sg = out.seg[i];
        sg.offset = prev_end;
        sg.crc_present = out.dir[i].crc_present;
        std::size_t seg_len = end - prev_end;
        if (sg.crc_present) {
            if (seg_len < 2)
                return Status::BadDirectory;
            seg_len -= 2;
            sg.parity = au[prev_end + seg_len];
            sg.crc = au[prev_end + seg_len + 1];
            sg.parity_computed =
                static_cast<uint8_t>(thd_xor_bytes(au.data() + prev_end, seg_len) ^ THD_PARITY_CONSTANT);
            sg.crc_computed = thd_crc8_substream(au.data() + prev_end, seg_len);
            if (first_check_error == Status::Ok) {
                if (!sg.parity_ok())
                    first_check_error = Status::BadSubstreamParity;
                else if (!sg.crc_ok())
                    first_check_error = Status::BadSubstreamCrc;
            }
        }
        sg.length = seg_len;
        prev_end = end;
    }

    // EXTRA_DATA from extra_start (= substream_end[last]) to unit_end.
    ExtraDataRef& x = out.extra;
    x.offset = prev_end;
    x.length = len - prev_end;
    x.present = x.length > 0;
    if (x.present) {
        if (x.length < 2 || (au[x.offset] == 0 && au[x.offset + 1] == 0)) {
            // A first word of zero means the whole region is padding.
            x.padding_only = true;
        } else {
            x.length_field = static_cast<uint16_t>(((au[x.offset] & 0xF) << 8) | au[x.offset + 1]);
            x.length_nibble_ok = thd_xor_nibbles(au.data() + x.offset, 2) == 0xF;
            const std::size_t total = (std::size_t{x.length_field} + 1u) * 2u;
            x.length_fits = total >= 4 && total <= x.length;
            if (x.length_fits) {
                x.parity = au[x.offset + total - 1];
                x.parity_computed = static_cast<uint8_t>(
                    thd_xor_bytes(au.data() + x.offset + 2, total - 3) ^ THD_PARITY_CONSTANT);
            }
            if (first_check_error == Status::Ok &&
                (!x.length_nibble_ok || !x.length_fits || !x.parity_ok()))
                first_check_error = Status::BadExtraData;
        }
    }
    return first_check_error;
}

} // namespace thd
