#include "parser.hpp"

#include <algorithm>

namespace thd {

namespace {
constexpr double kFbaPeakBitsPerSecond = 18e6; // S1 2.7
}

Status StreamParser::next(ParsedAccessUnit& out) {
    const Status s = split_.next(out.au);
    if (s != Status::Ok)
        return s;
    const AccessUnitInfo& ai = out.au.info;
    const MajorSyncInfo* major = split_.current_major();
    out.seg = {};
    out.samples = samples_per_access_unit(major->format_info.audio_sampling_frequency);
    ++stats_.units;
    stats_.bytes += ai.length_bytes;

    // Access units lost while resynchronising were never reconstructed, so
    // the lossless-check interval they belong to cannot be verified: mark it
    // invalid (reported as "unverifiable", not as a failure). Bytes skipped
    // before the first unit belong to no interval.
    const SplitterStats& fs = split_.stats();
    if (stats_.units > 1 && (fs.bytes_skipped != seen_skipped_ || fs.resyncs != seen_resyncs_)) {
        for (auto& st : st_)
            st.lossless_valid = false;
        ++stats_.lossless_intervals_invalidated;
    }
    seen_skipped_ = fs.bytes_skipped;
    seen_resyncs_ = fs.resyncs;

    // Framing-level check words.
    if (!ai.check_nibble_ok()) ++stats_.check_nibble_failures;
    if (ai.is_major_sync && !ai.major.crc_ok()) ++stats_.major_sync_crc_failures;
    for (unsigned i = 0; i < ai.substreams; ++i) {
        if (!ai.seg[i].parity_ok()) ++stats_.substream_parity_failures;
        else if (!ai.seg[i].crc_ok()) ++stats_.substream_crc_failures;
    }
    if (ai.extra.present && !ai.extra.padding_only &&
        (!ai.extra.length_nibble_ok || !ai.extra.length_fits || !ai.extra.parity_ok()))
        ++stats_.extra_data_failures;
    if (out.au.status != Status::Ok)
        ++stats_.check_word_failures;

    // Major sync bookkeeping (S1 2.5: interval 8..128 units, first two
    // units may both carry major syncs).
    if (ai.is_major_sync) {
        if (stats_.major_syncs > 0) {
            const unsigned iv = units_since_major_;
            const bool start_exception = stats_.units == 2;
            if ((iv < 8 && !start_exception) || iv > 128)
                ++stats_.major_interval_violations;
            stats_.min_major_interval = stats_.major_syncs == 1 ? iv : std::min(stats_.min_major_interval, iv);
            stats_.max_major_interval = std::max(stats_.max_major_interval, iv);
            if (ai.major.format_info_raw != last_format_info_ || ai.major.substream_info != last_substream_info_ ||
                ai.major.substreams != last_substreams_)
                ++stats_.major_sync_changes;
        }
        if (!have_first_major_) {
            first_major_ = ai.major;
            have_first_major_ = true;
        }
        last_format_info_ = ai.major.format_info_raw;
        last_substream_info_ = ai.major.substream_info;
        last_substreams_ = ai.major.substreams;
        ++stats_.major_syncs;
        units_since_major_ = 0;
    }
    ++units_since_major_;

    // Substream segments.
    if (observer_)
        observer_->on_access_unit(ai, out.samples);
    unsigned min_samples = out.samples;
    for (unsigned i = 0; i < ai.substreams; ++i) {
        mlp::SegmentContext ctx;
        ctx.substream_index = i;
        ctx.access_unit_samples = out.samples;
        ctx.major_sync = ai.is_major_sync;
        const auto bytes = std::span<const uint8_t>(out.au.bytes).subspan(ai.seg[i].offset, ai.seg[i].length);
        mlp::SegmentInfo& info = out.seg[i];
        ++stats_.segments;
        mlp::parse_segment(bytes, ctx, st_[i], buf_, bypass_, info, observer_);
        if (!info.parsed) {
            ++stats_.segments_failed;
            // State after a failed parse is unreliable until the next restart.
            st_[i].restart_seen = false;
            st_[i].lossless_valid = false;
        }
        if (info.has_restart) {
            ++stats_.restart_headers;
            if (!info.restart.crc_ok())
                ++stats_.restart_crc_failures;
            if (i == 0 && stats_.restart_headers == 1)
                first_sub0_mono_ = info.restart.max_matrix_chan == 0;
        }
        stats_.blocks += info.blocks.size();
        for (auto is : info.issues)
            ++stats_.issue_counts[static_cast<unsigned>(is)];
        if (info.terminator) {
            stats_.terminator_seen = true;
            if (info.zero_samples_indicated)
                stats_.zero_samples = info.zero_samples;
        }
        if (info.parsed) {
            const unsigned produced = info.samples - std::min<unsigned>(info.zero_samples, info.samples);
            min_samples = std::min(min_samples, produced);
        }
        if (observer_)
            observer_->on_substream(i, st_[i], buf_, bypass_, info);
    }
    stats_.samples += min_samples;
    update_timing(out);
    return Status::Ok;
}

void StreamParser::update_timing(ParsedAccessUnit& pu) {
    const AccessUnitInfo& ai = pu.au.info;
    const MajorSyncInfo* major = split_.current_major();
    TimingStats& t = stats_.timing;

    // Unwrap input_timing (16-bit, modulo 65536, S1 4.1.3).
    if (!have_time_) {
        input_time_ = ai.input_timing;
        have_time_ = true;
    } else {
        const uint16_t delta = static_cast<uint16_t>(ai.input_timing - last_input_raw_);
        if (delta > 0x8000)
            ++t.input_timing_nonmonotonic;
        input_time_ += delta;
    }
    last_input_raw_ = ai.input_timing;
    pu.input_time = input_time_;

    // Output timing: restart headers carry it; otherwise it advances by one
    // audio frame per access unit (S1 2.7).
    bool have_restart_time = false;
    uint16_t restart_raw = 0;
    for (unsigned i = 0; i < ai.substreams; ++i) {
        if (!pu.seg[i].has_restart)
            continue;
        if (!have_restart_time) {
            restart_raw = pu.seg[i].restart.output_timing;
            have_restart_time = true;
        } else if (pu.seg[i].restart.output_timing != restart_raw) {
            ++t.output_timing_mismatch_substreams;
        }
    }
    if (have_restart_time) {
        // Place the 16-bit output time at or after the input time.
        const uint16_t d = static_cast<uint16_t>(restart_raw - ai.input_timing);
        const int64_t restart_out = static_cast<int64_t>(input_time_) + (d < 0x8000 ? d : d - 0x10000);
        if (have_output_ && restart_out != next_output_) {
            // A restart whose output_timing does not continue the running
            // counter marks a splice / seamless branch point: the timing
            // model starts again from here.
            ++t.output_timing_discontinuities;
            fifo_.clear();
            fifo_bytes_ = 0;
        }
        next_output_ = restart_out;
        have_output_ = true;
    }
    if (have_output_) {
        pu.output_time = next_output_;
        pu.output_time_known = true;
        const int64_t delay = pu.output_time - static_cast<int64_t>(pu.input_time);
        if (!t.valid) {
            t.min_delay = t.max_delay = delay;
            t.valid = true;
        } else {
            t.min_delay = std::min(t.min_delay, delay);
            t.max_delay = std::max(t.max_delay, delay);
        }
        if (delay < 0)
            ++t.negative_delay_units;
        next_output_ += pu.samples;

        // FIFO occupancy just after this unit is input: units input so far
        // whose output time has not yet been reached.
        while (!fifo_.empty() && fifo_.front().first <= static_cast<int64_t>(pu.input_time)) {
            fifo_bytes_ -= fifo_.front().second;
            fifo_.pop_front();
        }
        fifo_.emplace_back(pu.output_time, ai.length_bytes);
        fifo_bytes_ += ai.length_bytes;
        t.max_fifo_bytes = std::max(t.max_fifo_bytes, fifo_bytes_);
    }

    // Peak data rate for the previous unit (S1 2.7): size[n] / (in[n+1]-in[n]).
    if (have_prev_) {
        const uint64_t dt = pu.input_time - prev_input_;
        if (dt == 0) {
            ++t.zero_input_interval;
        } else {
            const double rate = static_cast<double>(prev_size_) * 8.0 / static_cast<double>(dt);
            t.max_rate_bits_per_sample = std::max(t.max_rate_bits_per_sample, rate);
            if (major && rate > major->peak_data_rate / 16.0 + 1e-9)
                ++t.rate_over_declared;
            const unsigned fs = major ? sampling_rate_hz(major->format_info.audio_sampling_frequency) : 0;
            if (fs && rate * fs > kFbaPeakBitsPerSecond)
                ++t.rate_over_limit;
        }
    }
    prev_size_ = ai.length_bytes;
    prev_input_ = pu.input_time;
    have_prev_ = true;
}

} // namespace thd
