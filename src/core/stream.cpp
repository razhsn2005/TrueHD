#include "stream.hpp"

#include <algorithm>

#include "crc.h"

namespace thd {

namespace {

uint16_t bcd16(uint16_t v) noexcept {
    return static_cast<uint16_t>(((v >> 12) & 0xF) * 1000 + ((v >> 8) & 0xF) * 100 +
                                 ((v >> 4) & 0xF) * 10 + (v & 0xF));
}

uint16_t be16(std::span<const uint8_t> p, std::size_t at) noexcept {
    return static_cast<uint16_t>(p[at] << 8 | p[at + 1]);
}

// A major-sync access unit can start here if format_sync (FBA) is at +4 and
// the major_sync_info CRC verifies. FBB (DVD-Audio MLP) is not locked onto.
bool plausible_major_unit(std::span<const uint8_t> p) noexcept {
    if (!has_major_sync(p))
        return false;
    const std::size_t len = access_unit_length(p);
    if (len < kMlpSyncHeaderBytes + kMajorSyncBaseSize)
        return false;
    MajorSyncInfo m;
    const Status s = parse_major_sync(p.subspan(4), m);
    return s == Status::Ok;
}

// Verify an access unit's header before its full length is buffered, so a
// corrupted access_unit_length cannot make the splitter wait for (and then
// swallow) up to 8 KiB of unrelated bytes. Returns Ok, NeedMoreData, or a
// failure status meaning "framing lost".
Status precheck_header(std::span<const uint8_t> v, const MajorSyncInfo* major, bool eof) noexcept {
    const auto need_more = [&] { return eof ? Status::Truncated : Status::NeedMoreData; };
    if (v.size() < 8)
        return need_more();
    std::size_t pos = kMlpSyncHeaderBytes;
    unsigned substreams = 0;
    if (has_major_sync(v)) {
        if (v.size() < kMlpSyncHeaderBytes + kMajorSyncBaseSize)
            return need_more();
        const std::size_t msz = major_sync_size(v.subspan(4));
        if (v.size() < 4 + msz)
            return need_more();
        MajorSyncInfo m;
        const Status s = parse_major_sync(v.subspan(4), m);
        if (s != Status::Ok)
            return s;
        substreams = m.substreams;
        pos += msz;
    } else {
        if (!major)
            return Status::NoMajorSync;
        substreams = major->substreams;
    }
    if (substreams == 0 || substreams > kMaxSubstreams)
        return Status::BadSubstreamCount;
    const std::size_t dir_begin = pos;
    for (unsigned i = 0; i < substreams; ++i) {
        if (v.size() < pos + 2)
            return need_more();
        const bool extra = v[pos] & 0x80;
        pos += extra ? 4 : 2;
    }
    if (v.size() < pos)
        return need_more();
    const unsigned x = thd_xor_nibbles(v.data(), kMlpSyncHeaderBytes) ^
                       thd_xor_nibbles(v.data() + dir_begin, pos - dir_begin);
    if (x != 0xF)
        return Status::BadCheckNibble;
    if (access_unit_length(v) < pos)
        return Status::BadAccessUnitLength;
    return Status::Ok;
}

} // namespace

void AccessUnitSplitter::push(std::span<const uint8_t> data) {
    compact();
    buf_.insert(buf_.end(), data.begin(), data.end());
    stats_.bytes_in += data.size();
}

void AccessUnitSplitter::consume(std::size_t n) noexcept {
    rd_ += n;
}

void AccessUnitSplitter::compact() {
    if (rd_ > 0 && (rd_ >= 65536 || rd_ * 2 >= buf_.size())) {
        buf_.erase(buf_.begin(), buf_.begin() + static_cast<std::ptrdiff_t>(rd_));
        base_offset_ += rd_;
        rd_ = 0;
    }
}

bool AccessUnitSplitter::hunt() {
    constexpr std::size_t kMinCandidate = kMlpSyncHeaderBytes + kMajorSyncBaseSize;
    for (;;) {
        auto v = view();
        // Scan for the first three bytes of format_sync at offset +4.
        std::size_t i = 0;
        bool found = false;
        for (; i + 8 <= v.size(); ++i) {
            if (v[i + 4] == 0xF8 && v[i + 5] == 0x72 && v[i + 6] == 0x6F &&
                (v[i + 7] == 0xBA || v[i + 7] == 0xBB)) {
                found = true;
                break;
            }
        }
        if (!found) {
            // Keep the last 7 bytes unless at EOF: a sync may straddle chunks.
            const std::size_t keep = eof_ ? 0 : std::min<std::size_t>(7, v.size());
            stats_.bytes_skipped += v.size() - keep;
            consume(v.size() - keep);
            return false;
        }
        stats_.bytes_skipped += i;
        consume(i);
        v = view();
        if (v.size() < kMinCandidate) {
            if (eof_) {
                stats_.bytes_skipped += v.size();
                consume(v.size());
            }
            return false;
        }
        const std::size_t need = kMlpSyncHeaderBytes + major_sync_size(v.subspan(4));
        if (v.size() < need && !eof_)
            return false; // wait for the complete major_sync_info()
        if (plausible_major_unit(v)) {
            locked_ = true;
            if (ever_locked_)
                ++stats_.resyncs;
            ever_locked_ = true;
            return true;
        }
        stats_.bytes_skipped += 1;
        consume(1);
    }
}

Status AccessUnitSplitter::next(AccessUnit& out) {
    for (;;) {
        if (!started_) {
            if (available() < 8 && !eof_)
                return Status::NeedMoreData;
            started_ = true;
            auto v = view();
            // S1 5.2: a file starting with 0x0110 carries a 16-byte SMPTE
            // ST 339 timestamp (unless a major sync is at offset 4).
            if (v.size() >= 16 && be16(v, 0) == 0x0110 && !has_major_sync(v)) {
                SmpteTimestamp t;
                t.hours = bcd16(be16(v, 2));
                t.minutes = bcd16(be16(v, 4));
                t.seconds = bcd16(be16(v, 6));
                t.frames = bcd16(be16(v, 8));
                t.samples = be16(v, 10);
                const uint16_t w = be16(v, 12);
                t.framerate = static_cast<uint8_t>((w >> 2) & 0xF);
                t.dropframe = (w >> 1) & 1;
                smpte_ = t;
                consume(16);
            }
        }

        if (!locked_ && !hunt())
            return (eof_ && available() == 0) ? Status::EndOfStream : Status::NeedMoreData;

        if (available() < kMlpSyncHeaderBytes) {
            if (eof_) {
                stats_.truncated_tail_bytes += available();
                consume(available());
                return Status::EndOfStream;
            }
            return Status::NeedMoreData;
        }
        auto v = view();
        const Status pre = precheck_header(v, have_major_ ? &major_ : nullptr, eof_);
        if (pre == Status::NeedMoreData)
            return Status::NeedMoreData;
        if (pre == Status::Truncated) {
            stats_.truncated_tail_bytes += v.size();
            consume(v.size());
            return Status::EndOfStream;
        }
        if (pre != Status::Ok) {
            if (pre == Status::Unsupported && has_major_sync(v)) {
                // FBB (DVD-Audio) major sync: outside scope, keep hunting.
                stats_.bytes_skipped += 1;
                consume(1);
                locked_ = false;
                continue;
            }
            locked_ = false;
            ++stats_.bytes_skipped;
            consume(1);
            continue;
        }
        const std::size_t len = access_unit_length(v);
        if (v.size() < len) {
            if (eof_) {
                stats_.truncated_tail_bytes += v.size();
                consume(v.size());
                return Status::EndOfStream;
            }
            return Status::NeedMoreData;
        }

        AccessUnitInfo info;
        const Status s = parse_access_unit(v.first(len), have_major_ ? &major_ : nullptr, info);
        const bool structural = s == Status::Truncated || s == Status::BadAccessUnitLength ||
                                s == Status::BadDirectory || s == Status::BadFormatSync ||
                                s == Status::BadSignature || s == Status::NoMajorSync ||
                                s == Status::BadSubstreamCount || s == Status::Unsupported;
        // A minor sync with a bad check nibble most likely means we are not
        // looking at an access unit at all: treat it as loss of sync.
        const bool framing_lost = structural || (s == Status::BadCheckNibble && !info.is_major_sync) ||
                                  (s == Status::BadMajorSyncCrc);
        if (framing_lost) {
            if (s == Status::Unsupported && info.is_major_sync) {
                // FBB (DVD-Audio) syntax: outside scope. Skip the unit whole.
                stats_.bytes_skipped += len;
                consume(len);
                locked_ = false;
                continue;
            }
            locked_ = false;
            ++stats_.bytes_skipped;
            consume(1);
            continue;
        }

        if (info.is_major_sync) {
            major_ = info.major;
            have_major_ = true;
            ++stats_.major_syncs;
        }
        out.bytes.assign(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(len));
        out.info = info;
        out.status = s;
        out.stream_offset = base_offset_ + rd_;
        out.index = stats_.units++;
        if (s != Status::Ok)
            ++stats_.check_failures;
        consume(len);
        return Status::Ok;
    }
}

} // namespace thd
