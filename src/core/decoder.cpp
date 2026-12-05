#include "decoder.hpp"

#include <algorithm>

namespace thd {

Decoder::Decoder(DecoderOptions opt) : opt_(opt) {
    parser_.set_observer(this);
}

void Decoder::select_presentation(const MajorSyncInfo& m) {
    const bool mono = m.substreams > 0 && parser_.substream(0).restart_seen &&
                      parser_.substream(0).rh.max_matrix_chan == 0;
    pres_ = describe_presentations(m, mono);
    checked_.fill(false);
    for (const auto& p : pres_)
        if (p.present && p.legal)
            checked_[p.top_substream] = true;

    int want = -1;
    auto avail = [&](int k) { return pres_[static_cast<std::size_t>(k)].present && pres_[static_cast<std::size_t>(k)].legal; };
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

void Decoder::on_substream(unsigned index, mlp::SubstreamState&, mlp::SampleBuffer&, mlp::BypassBuffer&,
                           const mlp::SegmentInfo& info) {
    cur_ss_ = index + 1;
    if (index >= kMaxSubstreams)
        return;
    ok_[index] = info.parsed;
    out_[index].samples = info.samples;
    zero_samples_[index] = info.zero_samples_indicated ? info.zero_samples : 0;

    if (info.has_restart) {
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

Status Decoder::next(DecodedFrame& out) {
    ParsedAccessUnit pu;
    const Status s = parser_.next(pu);
    if (s != Status::Ok)
        return s;
    const AccessUnitInfo& ai = pu.au.info;
    // Re-describe after the restart headers are known (a 1-channel substream 0
    // changes the 2-ch labels); the selection itself does not change.
    if (ai.is_major_sync)
        select_presentation(*parser_.major());

    out = DecodedFrame{};
    out.index = pu.au.index;
    out.output_time = pu.output_time;
    out.output_time_known = pu.output_time_known;
    ++stats_.frames;

    for (unsigned j = 0; j < ai.substreams && j < kMaxSubstreams; ++j) {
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

    if (selected_ < 0) {
        out.concealed = true;
        ++stats_.concealed_frames;
        return Status::Ok;
    }
    const Presentation& p = pres_[static_cast<std::size_t>(selected_)];
    out.presentation = p.kind;
    out.top_substream = p.top_substream;
    bool good = true;
    for (unsigned j = 0; j <= p.top_substream; ++j)
        good = good && ok_[j];
    const auto& o = out_[p.top_substream];
    const unsigned channels = good ? o.channels : last_channels_;
    const unsigned zs = std::min(zero_samples_[p.top_substream], pu.samples);
    out.channels = channels;
    out.samples = pu.samples - zs;
    out.pcm.assign(static_cast<std::size_t>(out.samples) * channels, 0);
    if (good) {
        for (unsigned i = 0; i < out.samples; ++i)
            for (unsigned c = 0; c < channels; ++c)
                out.pcm[static_cast<std::size_t>(i) * channels + c] = o.pcm[i][c];
        last_channels_ = channels;
    } else {
        out.concealed = true;
        ++stats_.concealed_frames;
    }
    if (p.channels.size() == channels) {
        out.labels = p.channels;
    } else {
        for (unsigned c = 0; c < channels; ++c)
            out.labels.push_back({ChannelKind::Object, static_cast<uint8_t>(c + 1)});
    }
    stats_.samples += out.samples;
    return Status::Ok;
}

} // namespace thd
