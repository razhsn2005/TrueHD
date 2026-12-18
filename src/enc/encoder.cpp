#include "encoder.hpp"

#include "access_unit.hpp"
#include "bitstream.hpp"
#include "mlp_dsp.hpp"

#include <algorithm>
#include <tuple>

namespace thd::enc {
namespace {

unsigned words(unsigned bits) { return (bits + 15) / 16; }

Plan literal(const Unit& unit, std::span<const int32_t> pcm, const Parameters& old) {
    Plan result;
    auto& p = result.blocks[0];
    p.size = unit.frames;
    for (auto& ch : p.ch)
        ch.q = 24 - unit.depth;
    result.count = 1;
    result.bits = header_bits(old, p, unit.major()) + 2 * unit.frames * unit.depth + 1;
    result.changes = (old.size != p.size) + (old.lift != p.lift);
    for (unsigned c = 0; c < 2; ++c) {
        result.changes += (old.ch[c].fir != p.ch[c].fir) + (old.ch[c].q != p.ch[c].q) +
                          (old.ch[c].coding != p.ch[c].coding) + (old.ch[c].coding.offset != 0);
        for (unsigned i = 0; i < unit.frames; ++i)
            result.residual[c][i] = pcm[2 * i + c];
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
            const mlp::SubstreamState& state) {
    Plan best = literal(unit, pcm, previous);
    const bool silent = std::all_of(pcm.begin(), pcm.end(), [](int32_t x) { return x == 0; });
    Stereo coded;
    for (Lift lift : {Lift::Identity, Lift::LeftMinusRight, Lift::RightMinusLeft}) {
        if (!transform(pcm, lift, coded))
            continue;
        auto partition = [&](std::initializer_list<unsigned> lengths) {
            Plan plan;
            Parameters old = previous;
            std::array<History, 2> history{};
            if (!unit.major())
                for (unsigned c = 0; c < 2; ++c)
                    history[c] = state.ch[c].fir.state;
            unsigned start = 0;
            for (unsigned length : lengths) {
                auto& next = plan.blocks[plan.count];
                next.size = length;
                next.lift = lift;
                plan.changes += (old.size != length) + (old.lift != lift);
                for (unsigned c = 0; c < 2; ++c) {
                    auto x = std::span(coded[c]).subspan(start, length);
                    auto q = trailing_zeroes(x);
                    // The decoder masks the destination again after the lift.
                    if ((lift == Lift::LeftMinusRight && c == 0) || (lift == Lift::RightMinusLeft && c == 1)) {
                        while (!inverse_matches(pcm, lift, coded, start, length, q)) {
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
                plan.bits += header_bits(old, next, !start && unit.major()) + 1;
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
        partition({n / 4, n / 4, n / 4, n / 4});
    }
    return best;
}

// Parse the actual packed bits. The hook sees each block's live parameters,
// including inherited state and any order-zero filter reset.
struct Replay final : mlp::BlockHook {
    mlp::DspState dsp{};
    mlp::SubstreamOutput output{};
    unsigned frames = 0;
    void on_block(mlp::SubstreamState& st, mlp::SampleBuffer& buf, const mlp::BypassBuffer& bypass,
                  unsigned pos, unsigned count) override {
        if (!pos)
            mlp::start_access_unit(st, dsp, frames);
        mlp::filter_block(st, buf, pos, count);
        mlp::rematrix_block(st, dsp, buf, bypass, pos, count, frames);
        mlp::output_block(st, buf, pos, count, output);
    }
};

bool replay(const Unit& unit, std::span<const uint8_t> bytes, std::span<const int32_t> pcm,
            mlp::SubstreamState& state) {
    mlp::SampleBuffer buf{};
    mlp::BypassBuffer bypass{};
    mlp::SegmentInfo info;
    Replay hook;
    hook.frames = unit.frames;
    const unsigned start = unit.major() ? 34 : 6;
    const auto segment = bytes.subspan(start, bytes.size() - start - 2);
    if (mlp::parse_segment(segment, {0, unit.frames, unit.major()}, state, buf, bypass, info, &hook)
            != Status::Ok || !info.issues.empty() || info.terminator != unit.final ||
        info.zero_samples != unit.padding)
        return false;
    for (unsigned i = 0; i < unit.frames; ++i)
        for (unsigned c = 0; c < 2; ++c)
            if (hook.output.pcm[i][c] != pcm[2 * i + c])
                return false;
    return true;
}

} // namespace

Encoder::Encoder(Config config)
    : depth_(config.depth), frames_(config.sample_rate / 1200), mode_(config.mode.value_or(Mode::Literal)) {
    const bool extended_rate = config.sample_rate == 96000 || config.sample_rate == 192000;
    if ((config.sample_rate != 48000 && !(config.mode && extended_rate)) ||
        config.channels != 2 || (depth_ != 16 && depth_ != 24) ||
        (mode_ != Mode::Literal && mode_ != Mode::Compressed))
        status_ = EncodeStatus::Unsupported;
}

EncodeStatus Encoder::push(std::span<const int32_t> samples, std::vector<uint8_t>& out) {
    if (status_ != EncodeStatus::Ok)
        return status_;
    if (samples.size() % 2)
        return EncodeStatus::InvalidSamples;
    for (int32_t v : samples)
        if (v < -8388608 || v > 8388607 || (depth_ == 16 && (v & 255)))
            return EncodeStatus::InvalidSamples;

    const unsigned capacity = 2 * frames_ * (mode_ == Mode::Compressed ? 8 : 1);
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
    if (!used_)
        return status_ = EncodeStatus::Empty;
    std::fill(pending_.begin() + used_, pending_.end(), 0);
    if (emit(true, out) != EncodeStatus::Ok)
        return status_;
    if (mode_ == Mode::Compressed) {
        const auto peak = units_ == 1 ? literal_peak(frames_, depth_) : peak_;
        if (peak > 240000 / frames_)
            return status_ = EncodeStatus::PackingError;
        for (auto offset : majors_)
            patch_peak(std::span(out).subspan(offset), peak);
    }
    status_ = EncodeStatus::Finished;
    return EncodeStatus::Ok;
}

EncodeStatus Encoder::emit(bool final, std::vector<uint8_t>& out) {
    const unsigned count = (used_ / 2 + frames_ - 1) / frames_;
    const auto check = mlp::fold_lossless(lossless_);
    const bool compressed = mode_ == Mode::Compressed;
    if (compressed && output_ && (output_ != &out || expected_size_ != out.size()))
        return status_ = EncodeStatus::InvalidOutput;

    // If inherited parameters make a later literal reset too expensive, retry
    // the whole independent interval as literals before publishing any of it.
    std::vector<uint8_t> staged;
    bool optimize = compressed;
    for (;;) {
        staged.clear();
        mlp::SubstreamState state;
        Parameters old;
        if (units_ % 8) { // E1 streams publish one AU at a time
            old.size = frames_;
            for (auto& ch : old.ch)
                ch.q = 24 - depth_;
        }
        unsigned peak = peak_;
        bool retry = false;
        for (unsigned i = 0; i < count; ++i) {
            const bool last = final && i + 1 == count;
            const Unit unit{frames_, depth_, units_ + i, check, last,
                            last ? count * frames_ - static_cast<unsigned>(used_ / 2) : 0};
            const auto pcm = std::span(pending_).subspan(2 * frames_ * i, 2 * frames_);
            const auto plan = optimize ? search(unit, pcm, old, state) : literal(unit, pcm, old);
            const auto start = staged.size();
            if (!pack_au(unit, old, plan, staged))
                return status_ = EncodeStatus::PackingError;
            const auto bytes = std::span(staged).subspan(start);
            if (optimize && bytes.size() > unit.literal_size()) {
                retry = true;
                break;
            }
            if ((!optimize && bytes.size() != unit.literal_size()) ||
                (compressed && !replay(unit, bytes, pcm, state)))
                return status_ = EncodeStatus::PackingError;
            if (!last)
                peak = std::max(peak, static_cast<unsigned>((128 * bytes.size() + frames_ - 1) / frames_));
            old = plan.blocks[plan.count - 1];
        }
        if (retry) {
            optimize = false;
            continue;
        }
        if (compressed) {
            majors_.push_back(out.size());
            output_ = &out;
            expected_size_ = out.size() + staged.size();
            peak_ = peak;
            lossless_ = state.lossless_accum;
        } else {
            if (units_ % 8 == 0)
                lossless_ = 0;
            for (unsigned i = 0; i < 2 * frames_; ++i)
                lossless_ ^= (static_cast<uint32_t>(pending_[i]) & 0xffffffu) << (i % 2);
        }
        out.insert(out.end(), staged.begin(), staged.end());
        units_ += count;
        used_ = 0;
        return EncodeStatus::Ok;
    }
}

} // namespace thd::enc
