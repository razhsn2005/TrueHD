#include "decoder.hpp"

#include <algorithm>

namespace thd {

const char* to_string(DecodeOutcome o) noexcept {
    switch (o) {
    case DecodeOutcome::LosslessFailure: return "lossless check FAILED";
    case DecodeOutcome::Concealed: return "decoded with concealment";
    case DecodeOutcome::Warnings: return "decoded with warnings";
    case DecodeOutcome::Clean: return "clean";
    }
    return "?";
}

DecodeOutcome DecoderReport::outcome() const noexcept {
    if (lossless_failed)
        return DecodeOutcome::LosslessFailure;
    if (concealed_units || gap_fills || segments_failed || damaged_bytes_skipped || resyncs)
        return DecodeOutcome::Concealed;
    if (leading_bytes_skipped || truncated_tail_bytes || discontinuities || check_word_failures ||
        restart_crc_failures)
        return DecodeOutcome::Warnings;
    return DecodeOutcome::Clean;
}

Decoder::Decoder(DecoderOptions opt) : opt_(opt) {
    parser_.set_observer(this);
}

static unsigned lower_mask(const Presentation& p) {
    // Without a mask, conservatively require all lower substreams.
    const unsigned lower = (1u << p.top_substream) - 1;
    return p.substream_mask ? p.substream_mask & lower : lower;
}

void Decoder::select_presentation(const MajorSyncInfo& m) {
    const bool mono = m.substreams > 0 && parser_.substream(0).restart_seen &&
                      parser_.substream(0).rh.max_matrix_chan == 0;
    const auto& sub1 = parser_.substream(1);
    pres_ = describe_presentations(m, mono, m.substreams > 1 && sub1.restart_seen ? sub1.rh.channels() : 0);
    sample_rate_ = sampling_rate_hz(m.format_info.audio_sampling_frequency);
    checked_.fill(false);
    dependencies_.fill(0);
    for (const auto& p : pres_) {
        if (!p.present || !p.legal)
            continue;
        const unsigned top = p.top_substream;
        // A copy must not add dependencies to its source presentation.
        if (!p.copy || !checked_[top])
            dependencies_[top] = lower_mask(p);
        checked_[top] = true;
    }

    int want = -1;
    auto avail = [&](int k) {
        return pres_[static_cast<std::size_t>(k)].present && pres_[static_cast<std::size_t>(k)].legal;
    };
    switch (opt_.presentation) {
    case PresentationChoice::Best:
        for (int k = 3; k >= 0 && want < 0; --k)
            if (avail(k)) want = k;
        break;
    case PresentationChoice::Best8:
        for (int k = 2; k >= 0 && want < 0; --k)
            if (avail(k)) want = k;
        break;
    case PresentationChoice::Ch2: want = avail(0) ? 0 : -1; break;
    case PresentationChoice::Ch6: want = avail(1) ? 1 : -1; break;
    case PresentationChoice::Ch8: want = avail(2) ? 2 : -1; break;
    case PresentationChoice::Ch16: want = avail(3) ? 3 : -1; break;
    }
    if (selected_ >= 0 && want != selected_)
        ++stats_.presentation_changes;
    selected_ = want;
}

void Decoder::on_access_unit(const AccessUnitInfo& info, unsigned samples_per_au) {
    // Presentations (and therefore which substreams' lossless checks apply)
    // are fixed by the major sync, before any segment is parsed.
    if (info.is_major_sync)
        select_presentation(info.major);
    cur_ss_ = 0;
    spau_ = samples_per_au;
    ok_.fill(false);
    zero_samples_.fill(0);
}

void Decoder::on_block(mlp::SubstreamState& st, mlp::SampleBuffer& buf, const mlp::BypassBuffer& bypass,
                       unsigned blockpos, unsigned blocksize) {
    const unsigned j = cur_ss_;
    if (j >= kMaxSubstreams)
        return;
    if (blockpos == 0)
        mlp::start_access_unit(st, dsp_[j], spau_);
    mlp::filter_block(st, buf, blockpos, blocksize);
    // Matrices act on a private copy: higher substreams must still see the
    // pre-matrix values of the channels coded here.
    for (unsigned i = 0; i < blocksize; ++i)
        work_[j][blockpos + i] = buf[blockpos + i];
    mlp::rematrix_block(st, dsp_[j], work_[j], bypass, blockpos, blocksize, spau_);
    mlp::output_block(st, work_[j], blockpos, blocksize, out_[j]);
}

void Decoder::on_substream(unsigned index, mlp::SubstreamState& st, mlp::SampleBuffer&, mlp::BypassBuffer&,
                           const mlp::SegmentInfo& info) {
    cur_ss_ = index + 1;
    if (index >= kMaxSubstreams)
        return;
    ok_[index] = info.parsed;
    zero_samples_[index] = info.zero_samples_indicated ? info.zero_samples : 0;
    // Lower streams finish first, so their usable rows and validity already
    // account for transitive dependencies. Invalidate only the open interval.
    auto& output = out_[index];
    output.samples = info.samples;
    for (unsigned j = 0; j < index; ++j) {
        if (!(dependencies_[index] & (1u << j)))
            continue;
        ok_[index] = ok_[index] && ok_[j];
        output.samples = std::min(output.samples, out_[j].samples);
        if (!parser_.substream(j).lossless_valid)
            st.lossless_valid = false;
    }
    const unsigned expected = spau_ - std::min(spau_, zero_samples_[index]);
    if (!ok_[index] || output.samples < expected) {
        st.lossless_valid = false;
        if (!ok_[index])
            output.samples = 0;
        for (unsigned i = output.samples; i < expected; ++i)
            output.pcm[i].fill(0);
    }

    if (info.has_restart) {
        // A restart header closes the open lossless interval (compared or not).
        open_units_[index] = 0;
        open_samples_[index] = 0;
        LosslessStats& ls = stats_.lossless[index];
        if (!info.restart_prev_lossless_valid) {
            ++ls.unverifiable;
        } else if (!checked_[index]) {
            ++ls.not_applicable;
        } else {
            ++ls.compared;
            if (mlp::fold_lossless(info.restart_prev_lossless_accum) == info.restart.lossless_check)
                ++ls.passed;
            else
                ++ls.failed;
        }
    }
}

void Decoder::build_frame(unsigned k, const ParsedAccessUnit& pu, DecodedFrame& f) {
    const Presentation& p = pres_[k];
    f = DecodedFrame{};
    f.index = pu.au.index;
    f.presentation = p.kind;
    f.top_substream = p.top_substream;
    f.copy = p.copy;
    f.sample_rate = sample_rate_;
    f.output_time = pu.output_time;
    f.output_time_known = pu.output_time_known;
    const auto& o = out_[p.top_substream];
    bool good = ok_[p.top_substream];
    unsigned available = o.samples;
    const unsigned extra = lower_mask(p) & ~dependencies_[p.top_substream];
    for (unsigned j = 0; j < p.top_substream; ++j) {
        if (extra & (1u << j)) {
            good = good && ok_[j];
            available = std::min(available, out_[j].samples);
        }
    }
    unsigned channels = good ? o.channels : last_channels_[k];
    if (channels == 0)
        channels = static_cast<unsigned>(p.channels.size()); // nothing decoded yet: signalled count
    const unsigned zs = std::min(zero_samples_[p.top_substream], pu.samples);
    f.channels = channels;
    f.samples = pu.samples - zs;
    f.pcm.assign(static_cast<std::size_t>(f.samples) * channels, 0);
    if (good) {
        available = std::min(f.samples, available);
        f.concealed = available < f.samples;
        for (unsigned i = 0; i < available; ++i)
            for (unsigned c = 0; c < channels; ++c)
                f.pcm[static_cast<std::size_t>(i) * channels + c] = o.pcm[i][c];
        last_channels_[k] = channels;
    } else {
        f.concealed = true;
    }
    if (p.channels.size() == channels) {
        f.labels = p.channels;
    } else {
        // Signalled layout disagrees with the coded channel count: generic labels.
        for (unsigned c = 0; c < channels; ++c)
            f.labels.push_back({ChannelKind::Object, static_cast<uint8_t>(c + 1)});
    }
    last_labels_[k] = f.labels;
}

void Decoder::queue_gap(int64_t samples, const ParsedAccessUnit& pu) {
    // Split into pieces of at most 4096 sample periods to bound memory.
    while (samples > 0) {
        const unsigned n = static_cast<unsigned>(std::min<int64_t>(samples, 4096));
        DecodedUnit g;
        for (unsigned k = 0; k < 4 && k < pres_.size(); ++k) {
            if (!pres_[k].present || !pres_[k].legal)
                continue;
            g.present[k] = true;
            DecodedFrame& f = g.frames[k];
            f.index = pu.au.index;
            f.presentation = pres_[k].kind;
            f.top_substream = pres_[k].top_substream;
            f.copy = pres_[k].copy;
            f.sample_rate = sample_rate_;
            f.channels = last_channels_[k] ? last_channels_[k] : static_cast<unsigned>(pres_[k].channels.size());
            f.labels = last_labels_[k].size() == f.channels ? last_labels_[k] : pres_[k].channels;
            f.samples = n;
            f.pcm.assign(static_cast<std::size_t>(n) * f.channels, 0);
            f.gap_fill = true;
            f.output_time_known = true;
            f.output_time = pu.output_time - samples;
        }
        pending_.push_back(std::move(g));
        ++stats_.gap_fills;
        stats_.gap_samples += n;
        samples -= n;
    }
}

Status Decoder::next_unit(DecodedUnit& out) {
    if (!pending_.empty()) {
        out = std::move(pending_.front());
        pending_.pop_front();
        return Status::Ok;
    }
    ParsedAccessUnit pu;
    const Status s = parser_.next(pu);
    if (s != Status::Ok)
        return s;
    const AccessUnitInfo& ai = pu.au.info;
    // Re-describe after the restart headers are known (a 1-channel substream 0
    // changes the 2-ch labels); the selection itself does not change.
    if (ai.is_major_sync)
        select_presentation(*parser_.major());
    ++stats_.units;

    // Damage since the previous unit: framing bytes skipped or a resync.
    const SplitterStats& fs = parser_.framing_stats();
    bool damaged = false;
    if (first_unit_) {
        leading_skipped_ = fs.bytes_skipped;
        first_unit_ = false;
    } else {
        damaged = fs.bytes_skipped != seen_skipped_ || fs.resyncs != seen_resyncs_;
    }
    seen_skipped_ = fs.bytes_skipped;
    seen_resyncs_ = fs.resyncs;

    // Per-substream measurement of the reconstructed signal.
    for (unsigned j = 0; j < ai.substreams && j < kMaxSubstreams; ++j) {
        // Audio since the substream's last restart header: covered only by
        // the lossless_check of a later restart header, if one arrives.
        ++open_units_[j];
        open_samples_[j] += pu.samples - std::min(zero_samples_[j], pu.samples);
        if (!ok_[j])
            continue;
        ++stats_.outputs[j];
        const auto& o = out_[j];
        uint32_t mag = 0, bits = 0;
        for (unsigned i = 0; i < o.samples; ++i)
            for (unsigned c = 0; c < o.channels; ++c) {
                const int32_t v = o.pcm[i][c];
                mag |= static_cast<uint32_t>(v ^ (v >> 31));
                bits |= static_cast<uint32_t>(v);
            }
        stats_.magnitude_or[j] |= mag;
        stats_.bits_or[j] |= bits;
    }

    DecodedUnit cur;
    bool any_concealed = false;
    for (unsigned k = 0; k < 4 && k < pres_.size(); ++k) {
        if (!pres_[k].present || !pres_[k].legal)
            continue;
        cur.present[k] = true;
        build_frame(k, pu, cur.frames[k]);
        any_concealed = any_concealed || cur.frames[k].concealed;
    }
    if (any_concealed)
        ++stats_.concealed_units;

    // Timeline.
    bool gap_queued = false;
    if (pu.output_time_known) {
        if (have_expected_ && pu.output_time != expected_output_) {
            const int64_t delta = pu.output_time - expected_output_;
            const double max_gap = opt_.max_gap_seconds * sample_rate_;
            if (damaged && opt_.fill_gaps && delta > 0 && static_cast<double>(delta) <= max_gap) {
                queue_gap(delta, pu);
                gap_queued = true;
            } else {
                for (auto& f : cur.frames) {
                    f.discontinuity = true;
                    f.discontinuity_samples = delta;
                }
                ++stats_.discontinuities;
                if (stats_.discontinuity_positions.size() < 64)
                    stats_.discontinuity_positions.push_back(static_cast<int64_t>(emitted_samples_));
            }
        }
        expected_output_ = pu.output_time + pu.samples;
        have_expected_ = true;
    }
    if (gap_queued) {
        pending_.push_back(std::move(cur));
        out = std::move(pending_.front());
        pending_.pop_front();
    } else {
        out = std::move(cur);
    }
    return Status::Ok;
}

Status Decoder::next(DecodedFrame& out) {
    DecodedUnit u;
    const Status s = next_unit(u);
    if (s != Status::Ok)
        return s;
    if (selected_ < 0)
        return Status::Unsupported;
    const unsigned k = static_cast<unsigned>(selected_);
    if (!u.present[k])
        return Status::Unsupported;
    out = std::move(u.frames[k]);
    ++stats_.frames;
    if (out.concealed || out.gap_fill)
        ++stats_.concealed_frames;
    stats_.samples += out.samples;
    emitted_samples_ += out.samples;
    return Status::Ok;
}

DecoderReport Decoder::report() const {
    DecoderReport r;
    const ParseStats& ps = parser_.stats();
    const SplitterStats& fs = parser_.framing_stats();
    r.units = stats_.units;
    r.bytes_in = fs.bytes_in;
    r.leading_bytes_skipped = stats_.units ? leading_skipped_ : fs.bytes_skipped;
    r.damaged_bytes_skipped = stats_.units ? fs.bytes_skipped - leading_skipped_ : 0;
    r.resyncs = fs.resyncs;
    r.truncated_tail_bytes = fs.truncated_tail_bytes;
    r.check_word_failures = ps.check_word_failures;
    r.segments_failed = ps.segments_failed;
    r.restart_crc_failures = ps.restart_crc_failures;
    r.concealed_units = stats_.concealed_units;
    r.gap_fills = stats_.gap_fills;
    r.gap_samples = stats_.gap_samples;
    r.discontinuities = stats_.discontinuities;
    const MajorSyncInfo* m = parser_.first_major();
    r.no_stream = m == nullptr;
    r.substreams = m ? m->substreams : 0;
    for (unsigned j = 0; j < r.substreams && j < kMaxSubstreams; ++j) {
        r.lossless_compared += stats_.lossless[j].compared;
        r.lossless_failed += stats_.lossless[j].failed;
        if (checked_[j] && stats_.lossless[j].compared == 0)
            ++r.substreams_lossless_unverified;
        if (checked_[j] && stats_.lossless[j].unverifiable > 1)
            r.lossless_unverifiable += stats_.lossless[j].unverifiable - 1; // first restart has no interval
        // The final interval of every substream is never followed by a
        // restart header, so no lossless_check covers it (format property).
        if (checked_[j]) {
            r.tail_unverified_units = std::max(r.tail_unverified_units, open_units_[j]);
            r.tail_unverified_samples = std::max(r.tail_unverified_samples, open_samples_[j]);
        }
    }
    if (selected_ >= 0) {
        const unsigned top = pres_[static_cast<std::size_t>(selected_)].top_substream;
        const uint32_t mag = stats_.magnitude_or[top], bits = stats_.bits_or[top];
        unsigned b = 0;
        while (b < 32 && (mag >> b))
            ++b;
        r.measured_peak_bits = b + 1;
        unsigned z = 0;
        while (bits && z < 32 && !((bits >> z) & 1u))
            ++z;
        r.measured_unused_lsbs = bits ? z : 0;
    }
    r.presentation_missing = m && selected_ < 0;
    return r;
}

} // namespace thd
