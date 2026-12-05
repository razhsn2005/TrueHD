// stream.hpp - push-based access-unit splitter with resynchronisation.
//
// Accepts arbitrary byte chunks (streaming) or a whole file, recognises the two
// file types of S1 5 (plain, or with a 16-byte SMPTE ST 339 timestamp header),
// and emits complete, parsed access units.
//
// Synchronisation policy:
//  * Initial sync and resync require a major sync whose major_sync_info_CRC
//    verifies, because decoding can only start at a restart point (S1 2.4)
//    and the CRC makes false locks on audio data practically impossible.
//  * Once locked, a unit is accepted if its access_unit_length is plausible.
//    Check-word failures inside a unit are reported but do not drop sync.
//    A unit whose framing is broken (bad length, check nibble and directory
//    both inconsistent) drops sync; scanning resumes one byte later.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "access_unit.hpp"
#include "major_sync.hpp"
#include "status.hpp"

namespace thd {

struct SmpteTimestamp {
    uint16_t hours = 0, minutes = 0, seconds = 0, frames = 0; // decoded from BCD
    uint16_t samples = 0;
    uint8_t framerate = 0;
    bool dropframe = false;
};

struct AccessUnit {
    std::vector<uint8_t> bytes;    // exactly one access unit
    AccessUnitInfo info;
    Status status = Status::Ok;    // first check-word failure, or Ok
    uint64_t stream_offset = 0;    // byte offset of the unit in the input
    uint64_t index = 0;            // sequence number of emitted units
};

struct SplitterStats {
    uint64_t units = 0;
    uint64_t major_syncs = 0;
    uint64_t bytes_in = 0;
    uint64_t bytes_skipped = 0;    // bytes discarded while (re)synchronising
    uint64_t resyncs = 0;          // times sync was lost after having been acquired
    uint64_t check_failures = 0;   // units emitted with a check-word failure
    uint64_t truncated_tail_bytes = 0; // partial unit at end of stream
};

class AccessUnitSplitter {
public:
    void push(std::span<const uint8_t> data);
    // Signals that no more input will arrive.
    void finish() noexcept { eof_ = true; }

    // Returns Ok and fills `out` with the next unit, NeedMoreData if more input
    // is required, or EndOfStream once finish() was called and the buffer is
    // exhausted.
    Status next(AccessUnit& out);

    const SplitterStats& stats() const noexcept { return stats_; }
    const std::optional<SmpteTimestamp>& smpte_timestamp() const noexcept { return smpte_; }
    const MajorSyncInfo* current_major() const noexcept { return have_major_ ? &major_ : nullptr; }

private:
    std::size_t available() const noexcept { return buf_.size() - rd_; }
    std::span<const uint8_t> view() const noexcept {
        return std::span<const uint8_t>(buf_).subspan(rd_);
    }
    void consume(std::size_t n) noexcept;
    void compact();
    // Search for a verifiable major sync; returns true when locked at rd_.
    bool hunt();

    std::vector<uint8_t> buf_;
    std::size_t rd_ = 0;
    uint64_t base_offset_ = 0;     // stream offset of buf_[0]
    bool eof_ = false;
    bool started_ = false;         // first bytes examined for SMPTE header
    bool locked_ = false;
    bool ever_locked_ = false;
    bool have_major_ = false;
    MajorSyncInfo major_{};
    std::optional<SmpteTimestamp> smpte_;
    SplitterStats stats_{};
};

} // namespace thd
