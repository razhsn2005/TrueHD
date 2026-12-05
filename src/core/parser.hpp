// parser.hpp - complete structural parser: framing (stream.hpp), substream
// segment syntax (mlp.hpp), constraint checks, and the FIFO timing model of
// S1 2.6-2.7.
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <span>

#include "mlp.hpp"
#include "stream.hpp"

namespace thd {

// Receives decoding events; the decoder implements this to run filters and
// matrices. All callbacks are optional.
class ParseObserver : public mlp::BlockHook {
public:
    void on_block(mlp::SubstreamState&, mlp::SampleBuffer&, const mlp::BypassBuffer&, unsigned, unsigned) override {}
    // Called before the segments of an access unit are parsed.
    virtual void on_access_unit(const AccessUnitInfo& /*info*/, unsigned /*samples_per_au*/) {}
    // Called after substream `index` of the current access unit was parsed
    // (successfully or not; check info.parsed).
    virtual void on_substream(unsigned /*index*/, mlp::SubstreamState&, mlp::SampleBuffer&, mlp::BypassBuffer&,
                              const mlp::SegmentInfo&) {}
};

struct ParsedAccessUnit {
    AccessUnit au;
    std::array<mlp::SegmentInfo, kMaxSubstreams> seg{};
    unsigned samples = 0;          // samples per access unit at this rate
    uint64_t input_time = 0;       // unwrapped input_timing (sample periods)
    int64_t output_time = 0;       // unwrapped output time of first sample
    bool output_time_known = false;
};

struct TimingStats {
    bool valid = false;
    int64_t min_delay = 0, max_delay = 0; // output_time - input_time, samples
    uint64_t negative_delay_units = 0;    // access unit arrives after its output time
    uint64_t output_timing_discontinuities = 0; // restart output_timing != running counter (splice/branch)
    uint64_t output_timing_mismatch_substreams = 0; // substreams disagree (S1 2.7)
    uint64_t input_timing_nonmonotonic = 0;
    std::size_t max_fifo_bytes = 0;       // model occupancy (S1 2.7)
    double max_rate_bits_per_sample = 0;  // S1 2.7 peak data rate definition
    uint64_t rate_over_declared = 0;      // > peak_data_rate/16
    uint64_t rate_over_limit = 0;         // > 18 Mbit/s
    uint64_t zero_input_interval = 0;
};

struct ParseStats {
    uint64_t units = 0;
    uint64_t samples = 0;               // output samples (after zero_samples)
    uint64_t bytes = 0;                 // bytes in emitted access units
    uint64_t major_syncs = 0;
    uint64_t major_interval_violations = 0; // S1 2.5: 8..128 units
    unsigned min_major_interval = 0, max_major_interval = 0;
    uint64_t check_word_failures = 0;   // framing-level (nibble, CRCs, parity)
    uint64_t major_sync_crc_failures = 0, substream_parity_failures = 0, substream_crc_failures = 0,
             extra_data_failures = 0, check_nibble_failures = 0;
    uint64_t restart_headers = 0, restart_crc_failures = 0;
    uint64_t segments = 0, segments_failed = 0, blocks = 0;
    std::array<uint64_t, 32> issue_counts{}; // indexed by mlp::Issue
    uint64_t major_sync_changes = 0;    // stream configuration changed
    uint64_t lossless_intervals_invalidated = 0; // framing loss made an interval unverifiable
    bool terminator_seen = false;
    unsigned zero_samples = 0;
    TimingStats timing;
};

class StreamParser {
public:
    void set_observer(ParseObserver* o) noexcept { observer_ = o; }
    void push(std::span<const uint8_t> data) { split_.push(data); }
    void finish() noexcept { split_.finish(); }
    // Parse the next access unit; Ok, NeedMoreData or EndOfStream.
    Status next(ParsedAccessUnit& out);

    // Call once after EndOfStream to finalise rate statistics.
    const ParseStats& stats() const noexcept { return stats_; }
    const SplitterStats& framing_stats() const noexcept { return split_.stats(); }
    const MajorSyncInfo* major() const noexcept { return split_.current_major(); }
    const std::optional<SmpteTimestamp>& smpte_timestamp() const noexcept { return split_.smpte_timestamp(); }
    const mlp::SubstreamState& substream(unsigned i) const noexcept { return st_[i]; }
    const MajorSyncInfo* first_major() const noexcept { return have_first_major_ ? &first_major_ : nullptr; }
    bool first_substream0_mono() const noexcept { return first_sub0_mono_; }

private:
    void update_timing(ParsedAccessUnit& pu);

    AccessUnitSplitter split_;
    ParseObserver* observer_ = nullptr;
    std::array<mlp::SubstreamState, kMaxSubstreams> st_{};
    mlp::SampleBuffer buf_{};
    mlp::BypassBuffer bypass_{};
    ParseStats stats_{};
    bool have_first_major_ = false;
    MajorSyncInfo first_major_{};
    bool first_sub0_mono_ = false;
    uint32_t last_format_info_ = 0;
    uint8_t last_substream_info_ = 0, last_substreams_ = 0;
    unsigned units_since_major_ = 0;
    uint64_t seen_skipped_ = 0, seen_resyncs_ = 0;

    // timing
    bool have_time_ = false;
    uint16_t last_input_raw_ = 0;
    uint64_t input_time_ = 0;
    int64_t next_output_ = 0;
    bool have_output_ = false;
    std::size_t prev_size_ = 0;
    uint64_t prev_input_ = 0;
    bool have_prev_ = false;
    std::deque<std::pair<int64_t, std::size_t>> fifo_; // (output time, bytes)
    std::size_t fifo_bytes_ = 0;
};

} // namespace thd
