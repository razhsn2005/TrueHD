#include "encoder.hpp"

#include "access_unit.hpp"
#include "bitstream.hpp"
#include "mlp_dsp.hpp"
#include "parser.hpp"

#include <algorithm>
#include <tuple>
#include <utility>

namespace thd::enc {
namespace {

unsigned words(unsigned bits) { return (bits + 15) / 16; }

Plan literal(const Unit& unit, std::span<const int32_t> pcm, const Parameters& old, StreamRange range) {
    Plan result;
    auto& p = result.blocks[0];
    p.size = unit.frames;
    for (unsigned c = 0; c < range.count; ++c)
        p.ch[c].q = 24 - unit.depth;
    result.count = 1;
    result.bits = header_bits(old, p, unit.major(), range) + range.count * unit.frames * unit.depth + 1;
    result.changes = (old.size != p.size) + (old.lift != p.lift);
    for (unsigned c = 0; c < range.count; ++c) {
        result.changes += (old.ch[c].fir != p.ch[c].fir) + (old.ch[c].q != p.ch[c].q) +
                          (old.ch[c].coding != p.ch[c].coding) + (old.ch[c].coding.offset != 0);
        for (unsigned i = 0; i < unit.frames; ++i)
            result.residual[c][i] = pcm[range.count * i + c];
    }
    return result;
}

struct Choice {
    Channel params;
    Plane residual;
    unsigned bits = UINT32_MAX, cost = UINT32_MAX, changes = 0;
};

Choice choose_channel(std::span<const int32_t> x, const History& history, const Channel& old,
                      unsigned max_q, bool allow_update) {
    Choice best{};
    Plane diff;
    auto consider = [&](const Fir& fir, unsigned q) {
        const unsigned fir_bits = fir == old.fir ? 0 : fir.bits();
        if (fir_bits > best.cost || !predict(x, history, fir, q, diff))
            return;
        const auto code = choose_residual(std::span(diff).first(x.size()), q, old.coding, fir_bits);
        if (code.bits == UINT32_MAX)
            return;
        const unsigned cost = code.bits + channel_bits(old.coding, code.coding, fir_bits);
        const unsigned changes = code.changes + (fir != old.fir) + (q != old.q);
        if (std::tie(cost, changes) < std::tie(best.cost, best.changes)) {
            best.params = {fir, code.coding, q};
            best.bits = code.bits;
            best.cost = cost;
            best.changes = changes;
            std::copy_n(diff.begin(), x.size(), best.residual.begin());
        }
    };

    // Prefer the largest safe step. Also price retaining the previous q.
    auto try_filter = [&](const Fir& fir) {
        consider(fir, max_q);
        if (old.q < max_q)
            consider(fir, old.q);
        if (best.cost == UINT32_MAX && max_q && old.q)
            consider(fir, 0);
    };
    try_filter(old.fir);
    if (allow_update && old.fir.order)
        try_filter({});
    if (allow_update && best.cost > 17) {
        // Exact first and second differences complement the finite-window estimates.
        try_filter(Fir{1, 8, 3, 7, {256}});
        try_filter(Fir{2, 8, 4, 7, {512, -256}});
        for (const auto& fir : estimate_fir(x))
            try_filter(fir);
    }
    return best;
}

Plan search(const Unit& unit, std::span<const int32_t> pcm, const Parameters& previous,
            const mlp::SubstreamState& state, StreamRange range, bool top, bool extra_splits) {
    Plan best = literal(unit, pcm, previous, range);
    const bool silent = std::all_of(pcm.begin(), pcm.end(), [](int32_t x) { return x == 0; });
    std::array<Plane, 4> coded;
    for (Lift lift : {Lift::Identity, Lift::LeftMinusRight, Lift::RightMinusLeft}) {
        // A private lift would leave difference samples in the shared buffer
        // of every higher presentation. Only the highest stream can use one.
        if (!top && lift != Lift::Identity)
            break;
        if (!transform(pcm, lift, coded, range.count))
            continue;
        auto partition = [&](std::initializer_list<unsigned> lengths) {
            Plan plan;
            Parameters old = previous;
            std::array<History, 4> history{};
            if (!unit.major())
                for (unsigned c = 0; c < range.count; ++c)
                    history[c] = state.ch[range.first + c].fir.state;
            unsigned start = 0;
            for (unsigned length : lengths) {
                auto& next = plan.blocks[plan.count];
                next.size = length;
                next.lift = lift;
                plan.changes += (old.size != length) + (old.lift != lift);
                for (unsigned c = 0; c < range.count; ++c) {
                    auto x = std::span(coded[c]).subspan(start, length);
                    auto q = trailing_zeroes(x);
                    // The decoder masks the destination again after the lift.
                    if ((lift == Lift::LeftMinusRight && c == range.count - 2) || (lift == Lift::RightMinusLeft && c == range.count - 1)) {
                        while (!inverse_matches(pcm, lift, coded, start, length, q, range.count)) {
                            if (q == 0)
                                return;
                            --q;
                        }
                    }
                    // At a restart establish eight known history samples before
                    // enabling prediction, including when decoding across a splice.
                    const bool update = unit.major() ? plan.count == 1 : !start;
                    const auto choice = choose_channel(x, history[c], old.ch[c], q, update);
                    if (choice.bits == UINT32_MAX)
                        return;
                    next.ch[c] = choice.params;
                    plan.changes += choice.changes;
                    plan.bits += choice.bits;
                    std::copy_n(choice.residual.begin(), length, plan.residual[c].begin() + start);
                    // All legal blocks supply at least eight reconstructed samples.
                    std::copy_n(x.rbegin(), 8, history[c].begin());
                }
                plan.bits += header_bits(old, next, !start && unit.major(), range) + 1;
                ++plan.count;
                start += length;
                old = next;
                if (words(plan.bits) > words(best.bits))
                    return;
            }
            auto rank = [](const Plan& p) { return std::tuple{words(p.bits), p.changes, p.bits, p.count}; };
            if (rank(plan) < rank(best))
                best = plan;
        };
        const unsigned n = unit.frames;
        partition({n});
        if (silent)
            break;
        partition({8, n - 8});
        partition({n / 2, n / 2});
        if (extra_splits) {
            partition({n - 8, 8});
            partition({n / 4, n - n / 4});
            partition({n - n / 4, n / 4});
            if (!range.eb)
                partition({8, n - 16, 8});
        }
        if (!range.eb)
            partition({n / 4, n / 4, n / 4, n / 4});
    }
    return best;
}

// The common buffer holds filtered columns. Only the private work copy
// receives matrix primitives, EA noise columns and output processing.
struct Replay final : mlp::BlockHook {
    mlp::DspState dsp{};
    mlp::SampleBuffer work{};
    mlp::SubstreamOutput output{};
    unsigned frames = 0;
    bool valid = true;
    void on_block(mlp::SubstreamState& st, mlp::SampleBuffer& buf, const mlp::BypassBuffer& bypass,
                  unsigned pos, unsigned count) override {
        if (!pos)
            mlp::start_access_unit(st, dsp, frames);
        for (unsigned c = 0; c < st.rh.min_chan; ++c)
            valid &= st.quant_step[c] == 0 && st.output_shift[c] == 0;
        for (unsigned k = 0; k < st.matrix.count; ++k)
            valid &= st.matrix.out_ch[k] >= st.rh.min_chan;
        mlp::filter_block(st, buf, pos, count);
        std::copy_n(buf.begin() + pos, count, work.begin() + pos);
        mlp::rematrix_block(st, dsp, work, bypass, pos, count, frames);
        mlp::output_block(st, work, pos, count, output);
    }
};

using States = std::array<mlp::SubstreamState, 3>;

bool replay(const Unit& unit, const Topology& layout, std::span<const uint8_t> bytes,
            std::span<const int32_t> pcm, States& states, MajorSyncInfo& major) {
    AccessUnitInfo au;
    if (parse_access_unit(bytes, &major, au) != Status::Ok || au.substreams != layout.streams ||
        !au.all_checks_ok() || au.is_major_sync != unit.major() || au.extra.present)
        return false;
    if (unit.major())
        major = au.major;
    mlp::SampleBuffer buf{};
    mlp::BypassBuffer bypass{};
    for (unsigned j = 0; j < layout.streams; ++j) {
        const auto range = layout.ranges[j];
        mlp::SegmentInfo info;
        Replay hook;
        hook.frames = unit.frames;
        const auto segment = bytes.subspan(au.seg[j].offset, au.seg[j].length);
        if (mlp::parse_segment(segment, {j, unit.frames, unit.major()}, states[j], buf, bypass, info, &hook)
                != Status::Ok || !hook.valid || !info.issues.empty() || info.terminator != unit.final ||
            info.zero_samples != unit.padding || hook.output.channels != range.outputs())
            return false;
        for (unsigned i = 0; i < unit.frames; ++i)
            for (unsigned c = 0; c < range.outputs(); ++c)
                if (hook.output.pcm[i][c] != pcm[layout.channels * i + c])
                    return false;
    }
    return true;
}

unsigned peak_field(unsigned bytes, unsigned frames) {
    return (128 * bytes + frames - 1) / frames;
}

using Checks = std::array<uint32_t, 3>;
struct Interval {
    Checks before{}, after{};
    std::vector<uint8_t> bytes;
    std::vector<unsigned> sizes;
};

enum class Strategy { Literal, Normal, ExtraSplits };

// Each interval starts with a full restart. The only dependency on the
// previous interval is its folded PCM check, invariant under lossless retries.
EncodeStatus encode_interval(Interval& interval, std::span<const int32_t> input_pcm,
                             const Topology& layout, unsigned frames, unsigned depth,
                             uint64_t first, unsigned cadence, bool final, unsigned padding,
                             Strategy strategy, bool legacy, std::optional<FailedUnit>& error) {
    const unsigned stride = layout.channels * frames;
    const unsigned count = static_cast<unsigned>(input_pcm.size() / stride);
    interval.sizes.clear();
    interval.bytes.clear();
    States states{};
    MajorSyncInfo major;
    std::array<Segment, 3> segments{};
    auto active = std::span(segments).first(layout.streams);
    const bool optimize = strategy != Strategy::Literal;
    for (unsigned i = 0; i < count; ++i) {
        const bool last = final && i + 1 == count;
        const Unit unit{frames, depth, first + i, mlp::fold_lossless(interval.before[0]),
                        last, last ? padding : 0, cadence};
        const auto pcm = input_pcm.subspan(stride * i, stride);
        for (unsigned j = 0; j < layout.streams; ++j) {
            auto& segment = active[j];
            const auto range = layout.ranges[j];
            segment.check = mlp::fold_lossless(interval.before[j]);
            std::array<int32_t, 160 * 4> local;
            for (unsigned row = 0; row < frames; ++row)
                std::copy_n(pcm.begin() + row * layout.channels + range.first, range.count,
                            local.begin() + row * range.count);
            const auto input = std::span(local).first(range.count * frames);
            segment.plan = optimize ? search(unit, input, segment.old, states[j], range,
                                             j + 1 == layout.streams, strategy == Strategy::ExtraSplits)
                                    : literal(unit, input, segment.old, range);
        }
        const auto bytes = packed_size(unit, active);
        // E2 promises an individual literal size bound, even after a reset.
        if (legacy && layout.streams == 1 && optimize && bytes > unit.literal_size())
            return encode_interval(interval, input_pcm, layout, frames, depth, first, cadence, final,
                                   padding, Strategy::Literal, true, error);
        const auto field = peak_field(bytes, frames);
        if (bytes > kMaxAccessUnitBytes || (legacy && field > 240000 / frames)) {
            const auto status = bytes > kMaxAccessUnitBytes ? EncodeStatus::TooLarge : EncodeStatus::RateLimit;
            error = FailedUnit{unit.index, bytes, field, status, frames, max_clock_delta + unit.index * frames,
                               0, 9600ull * bytes};
            return status;
        }
        const auto start = interval.bytes.size();
        if ((!optimize && bytes != literal_size(unit, layout)) ||
            !pack_segments(unit, layout, active, interval.bytes) ||
            !replay(unit, layout, std::span(interval.bytes).subspan(start), pcm, states, major))
            return EncodeStatus::PackingError;
        interval.sizes.push_back(bytes);
        for (auto& segment : active)
            segment.old = segment.plan.blocks[segment.plan.count - 1];
    }
    for (unsigned j = 0; j < layout.streams; ++j)
        interval.after[j] = states[j].lossless_accum;
    return EncodeStatus::Ok;
}

bool validate(std::span<const uint8_t> bytes, const Schedule& schedule, unsigned cadence, unsigned frames) {
    StreamParser parser;
    parser.push(bytes);
    parser.finish();
    ParsedAccessUnit u;
    for (std::size_t i = 0; i < schedule.lead.size(); ++i) {
        if (parser.next(u) != Status::Ok || !u.output_time_known ||
            u.output_time - static_cast<int64_t>(u.input_time) != schedule.lead[i] ||
            static_cast<uint16_t>(u.output_time) != static_cast<uint16_t>(i * frames) ||
            u.au.info.is_major_sync != (i % cadence == 0))
            return false;
        if (u.au.info.is_major_sync) {
            const auto& m = u.au.info.major;
            if (m.constant_fifo_delay() != schedule.constant || m.peak_data_rate != schedule.declared_peak)
                return false;
        }
    }
    const auto& a = parser.stats();
    const auto& f = parser.framing_stats();
    const auto& t = a.timing;
    return parser.next(u) == Status::EndOfStream && a.bytes == bytes.size() && a.terminator_seen &&
           !f.bytes_skipped && !f.resyncs && !f.truncated_tail_bytes && !a.major_interval_violations &&
           !a.check_word_failures && !a.segments_failed && !a.restart_crc_failures &&
           std::all_of(a.issue_counts.begin(), a.issue_counts.end(), [](auto x) { return !x; }) &&
           !t.output_timing_discontinuities && !t.output_timing_mismatch_substreams &&
           !t.input_timing_nonmonotonic && !t.zero_input_interval && t.valid && t.min_delay > 0 &&
           t.max_delay <= max_clock_delta && t.max_fifo_bytes == schedule.max_fifo &&
           t.max_fifo_bytes <= FIFO_MAX_BYTES && !t.rate_over_declared && !t.rate_over_limit;
}

} // namespace

Encoder::Encoder(Config config)
    : depth_(config.depth), frames_(config.sample_rate / 1200), mode_(config.mode.value_or(Mode::Literal)),
      layout_(topology(config.layout)) {
    const bool extended_rate = config.sample_rate == 96000 || config.sample_rate == 192000;
    if ((config.sample_rate != 48000 && !(config.mode && extended_rate)) ||
        !layout_ || config.channels != layout_->channels || (depth_ != 16 && depth_ != 24) ||
        (config.layout == Layout::Surround71 && config.sample_rate == 192000) ||
        (mode_ != Mode::Literal && mode_ != Mode::Compressed))
        status_ = EncodeStatus::Unsupported;
}

Encoder::Encoder(Config config, PacingOptions options) : Encoder(config) {
    if (!options.valid(config.sample_rate))
        status_ = EncodeStatus::Unsupported;
    pacing_ = options;
}

EncodeStatus Encoder::push(std::span<const int32_t> samples, std::vector<uint8_t>& out) {
    if (status_ != EncodeStatus::Ok)
        return status_;
    if (samples.size() % layout_->channels)
        return EncodeStatus::InvalidSamples;
    for (int32_t v : samples)
        if (v < -8388608 || v > 8388607 || (depth_ == 16 && (v & 255)))
            return EncodeStatus::InvalidSamples;

    if (pacing_) {
        source_.insert(source_.end(), samples.begin(), samples.end());
        return EncodeStatus::Ok;
    }

    const unsigned capacity = layout_->channels * frames_ *
                              (mode_ == Mode::Compressed || layout_->streams > 1 ? 8 : 1);
    while (!samples.empty()) {
        if (used_ == capacity && emit(false, out) != EncodeStatus::Ok)
            return status_;
        const auto count = std::min(capacity - used_, samples.size());
        std::copy_n(samples.begin(), count, pending_.begin() + used_);
        used_ += count;
        samples = samples.subspan(count);
    }
    return EncodeStatus::Ok;
}

EncodeStatus Encoder::finish(std::vector<uint8_t>& out) {
    if (status_ != EncodeStatus::Ok)
        return status_;
    if (pacing_) {
        const auto result = finish_paced(out);
        status_ = result == EncodeStatus::Ok ? EncodeStatus::Finished : result;
        return result;
    }
    if (!used_)
        return status_ = EncodeStatus::Empty;
    std::fill(pending_.begin() + used_, pending_.end(), 0);
    if (emit(true, out) != EncodeStatus::Ok)
        return status_;
    const bool nested = layout_->streams > 1;
    if (mode_ == Mode::Compressed || nested) {
        auto& target = nested ? nested_ : out;
        if (units_ == 1) {
            // A lone AU has no measured pair. Cap the nominal literal ceiling
            // for profiles whose raw data alone exceeds the delivery limit.
            const Unit first{frames_, depth_, 0, 0, false, 0};
            peak_ = std::min(peak_field(literal_size(first, *layout_), frames_), 240000 / frames_);
        }
        for (auto offset : majors_)
            patch_peak(std::span(target).subspan(offset), peak_);
        if (nested) {
            if (out.empty())
                out.swap(nested_);
            else
                out.insert(out.end(), nested_.begin(), nested_.end());
        }
    }
    status_ = EncodeStatus::Finished;
    return EncodeStatus::Ok;
}

EncodeStatus Encoder::emit(bool final, std::vector<uint8_t>& out) {
    const auto stride = layout_->channels * frames_;
    const unsigned count = (used_ + stride - 1) / stride;
    const auto check = mlp::fold_lossless(lossless_[0]);
    const bool compressed = mode_ == Mode::Compressed;
    const bool nested = layout_->streams > 1;
    if (!nested && compressed && output_ && (output_ != &out || expected_size_ != out.size()))
        return status_ = EncodeStatus::InvalidOutput;

    // The E1 literal API publishes a single AU on each call.
    if (!nested && !compressed) {
        const Unit unit{frames_, depth_, units_, check, final, frames_ - static_cast<unsigned>(used_ / 2)};
        Parameters old;
        if (!unit.major()) {
            old.size = frames_;
            for (unsigned c = 0; c < 2; ++c)
                old.ch[c].q = 24 - depth_;
        }
        const auto pcm = std::span(pending_).first(stride);
        const auto plan = literal(unit, pcm, old, {});
        const auto before = out.size();
        if (!pack_au(unit, old, plan, out) || out.size() - before != unit.literal_size())
            return status_ = EncodeStatus::PackingError;
        if (unit.major())
            lossless_[0] = 0;
        for (unsigned i = 0; i < stride; ++i)
            lossless_[0] ^= (static_cast<uint32_t>(pcm[i]) & 0xffffffu) << (i % 2);
        ++units_;
        used_ = 0;
        return EncodeStatus::Ok;
    }

    Interval interval;
    interval.before = lossless_;
    const unsigned padding = final ? count * frames_ - static_cast<unsigned>(used_ / layout_->channels) : 0;
    status_ = encode_interval(interval, std::span(pending_).first(count * stride), *layout_, frames_, depth_,
                              units_, 8, final, padding, compressed ? Strategy::Normal : Strategy::Literal,
                              true, failure_);
    if (status_ != EncodeStatus::Ok) {
        nested_.clear();
        return status_;
    }
    for (unsigned i = 0; i < count - unsigned(final); ++i)
        peak_ = std::max(peak_, peak_field(interval.sizes[i], frames_));
    auto& target = nested ? nested_ : out;
    majors_.push_back(target.size());
    target.insert(target.end(), interval.bytes.begin(), interval.bytes.end());
    if (!nested) {
        output_ = &out;
        expected_size_ = out.size();
    }
    lossless_ = interval.after;
    units_ += count;
    used_ = 0;
    return EncodeStatus::Ok;
}

EncodeStatus Encoder::finish_paced(std::vector<uint8_t>& out) {
    // Own the spool locally so every failure path releases all staged data.
    auto source = std::move(source_);
    if (source.empty())
        return EncodeStatus::Empty;
    const unsigned stride = frames_ * layout_->channels;
    const unsigned cadence = pacing_->major_cadence;
    const unsigned pad = static_cast<unsigned>((stride - source.size() % stride) % stride);
    source.resize(source.size() + pad);
    const auto count = source.size() / stride;
    std::vector<Interval> intervals(1 + (count - 1) / cadence);
    std::vector<unsigned> sizes(count);
    const auto strategy = mode_ == Mode::Literal ? Strategy::Literal : Strategy::Normal;

    auto build = [&](std::size_t k, Strategy method, Interval& part) {
        const auto start = k * cadence;
        const auto length = std::min<std::size_t>(count - start, cadence);
        const auto pcm = std::span(source).subspan(start * stride, length * stride);
        if (k)
            part.before = intervals[k-1].after;
        return encode_interval(part, pcm, *layout_, frames_, depth_, start, cadence, start + length == count,
                               pad / layout_->channels, method, false, failure_);
    };
    for (std::size_t k = 0; k < intervals.size(); ++k) {
        auto& part = intervals[k];
        auto result = build(k, strategy, part);
        if (result == EncodeStatus::TooLarge && mode_ == Mode::Compressed) {
            result = build(k, Strategy::ExtraSplits, part);
            if (result == EncodeStatus::TooLarge)
                result = build(k, Strategy::Literal, part);
        }
        if (result != EncodeStatus::Ok)
            return result;
        failure_.reset();
        std::copy(part.sizes.begin(), part.sizes.end(), sizes.begin() + k * cadence);
    }

    const unsigned rate = 1200 * frames_;
    auto schedule = pace(sizes, rate, *pacing_);
    // The limiting transfer belongs to the AU preceding the missed
    // arrival. Reprice that restart interval, including parameter resets.
    std::size_t retried = intervals.size();
    while (schedule.failure && mode_ == Mode::Compressed && schedule.failure->index) {
        const auto k = (schedule.failure->index - 1) / cadence;
        if (retried == k)
            break;
        retried = k;
        auto& original = intervals[k];
        for (auto method : {Strategy::ExtraSplits, Strategy::Literal}) {
            Interval alternate;
            const auto result = build(k, method, alternate);
            if (result == EncodeStatus::TooLarge)
                continue;
            if (result != EncodeStatus::Ok || alternate.after != original.after)
                return EncodeStatus::PackingError;
            if (alternate.sizes == original.sizes)
                continue;
            auto start = sizes.begin() + k * cadence;
            std::copy(alternate.sizes.begin(), alternate.sizes.end(), start);
            auto trial = pace(sizes, rate, *pacing_);
            if (!trial.failure || trial.failure->index > schedule.failure->index) {
                original = std::move(alternate);
                schedule = std::move(trial);
                if (!schedule.failure)
                    break;
            } else {
                std::copy(original.sizes.begin(), original.sizes.end(), start);
            }
        }
    }
    failure_ = schedule.failure;
    if (failure_)
        return failure_->status;

    std::vector<uint8_t> staged;
    std::size_t i = 0;
    for (auto& part : intervals) {
        std::size_t offset = 0;
        for (unsigned size : part.sizes) {
            auto au = std::span(part.bytes).subspan(offset, size);
            patch_timing(au, offset == 0, layout_->streams, static_cast<uint16_t>(i * frames_ - schedule.lead[i]),
                         schedule.constant, schedule.declared_peak);
            offset += size;
            ++i;
        }
        staged.insert(staged.end(), part.bytes.begin(), part.bytes.end());
    }
    if (!validate(staged, schedule, cadence, frames_))
        return EncodeStatus::PackingError;
    if (out.empty())
        out.swap(staged);
    else
        out.insert(out.end(), staged.begin(), staged.end());
    units_ = count;
    return EncodeStatus::Ok;
}

} // namespace thd::enc
