// decoder.hpp - streaming TrueHD decoder: access units in, PCM frames out.
//
// Every substream is reconstructed in every access unit, so the lossless
// check of every presentation is verified even when only one is output.
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "mlp_dsp.hpp"
#include "parser.hpp"
#include "presentation.hpp"

namespace thd {

enum class PresentationChoice : uint8_t {
    Best8,   // largest of the 2/6/8-ch presentations (what legacy decoders output)
    Best,    // largest presentation including 16-ch
    Ch2, Ch6, Ch8, Ch16,
};

struct DecoderOptions {
    PresentationChoice presentation = PresentationChoice::Best8;
};

struct DecodedFrame {
    uint64_t index = 0;               // access unit index
    unsigned channels = 0;
    unsigned samples = 0;             // valid sample periods (zero_samples removed)
    std::vector<int32_t> pcm;         // interleaved, samples x channels, integer PCM (<= 24 bits)
    std::vector<ChannelLabel> labels; // channel order of pcm
    PresentationKind presentation = PresentationKind::Ch2;
    unsigned top_substream = 0;
    bool concealed = false;           // decoding failed: silence substituted
    int64_t output_time = 0;          // unwrapped output time of the first sample
    bool output_time_known = false;
};

struct LosslessStats {
    uint64_t compared = 0, passed = 0, failed = 0;
    uint64_t not_applicable = 0;      // restart headers of substreams that top no presentation
    uint64_t unverifiable = 0;        // restart with no complete preceding interval
};

struct DecoderStats {
    uint64_t frames = 0, concealed_frames = 0, samples = 0;
    std::array<LosslessStats, kMaxSubstreams> lossless{};
    std::array<uint32_t, kMaxSubstreams> magnitude_or{}; // OR of |sample| per substream output
    std::array<uint32_t, kMaxSubstreams> bits_or{};      // OR of sample bits (lowest set bit = unused LSBs)
    std::array<uint64_t, kMaxSubstreams> outputs{};      // access units output per substream
    uint64_t presentation_changes = 0;
};

class Decoder : private ParseObserver {
public:
    explicit Decoder(DecoderOptions opt = {});
    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;

    void push(std::span<const uint8_t> data) { parser_.push(data); }
    void finish() noexcept { parser_.finish(); }
    // Ok (frame filled), NeedMoreData or EndOfStream.
    Status next(DecodedFrame& out);

    const DecoderStats& stats() const noexcept { return stats_; }
    const ParseStats& parse_stats() const noexcept { return parser_.stats(); }
    const SplitterStats& framing_stats() const noexcept { return parser_.framing_stats(); }
    const MajorSyncInfo* first_major() const noexcept { return parser_.first_major(); }
    const std::vector<Presentation>& presentations() const noexcept { return pres_; }
    // Output of a substream for the most recent access unit (any presentation).
    const mlp::SubstreamOutput& substream_output(unsigned i) const noexcept { return out_[i]; }
    bool substream_ok(unsigned i) const noexcept { return ok_[i]; }

private:
    void on_access_unit(const AccessUnitInfo& info, unsigned samples_per_au) override;
    void on_block(mlp::SubstreamState& st, mlp::SampleBuffer& buf, const mlp::BypassBuffer& bypass, unsigned blockpos,
                  unsigned blocksize) override;
    void on_substream(unsigned index, mlp::SubstreamState& st, mlp::SampleBuffer& buf, mlp::BypassBuffer& bypass,
                      const mlp::SegmentInfo& info) override;
    void select_presentation(const MajorSyncInfo& m);

    DecoderOptions opt_;
    StreamParser parser_;
    std::array<mlp::DspState, kMaxSubstreams> dsp_{};
    std::array<mlp::SampleBuffer, kMaxSubstreams> work_{};
    std::array<mlp::SubstreamOutput, kMaxSubstreams> out_{};
    std::array<bool, kMaxSubstreams> ok_{};
    std::array<bool, kMaxSubstreams> checked_{}; // substream tops a presentation
    std::array<unsigned, kMaxSubstreams> zero_samples_{};
    unsigned cur_ss_ = 0;
    unsigned spau_ = 0;
    std::vector<Presentation> pres_;
    int selected_ = -1;                 // index into pres_
    unsigned last_channels_ = 0;
    DecoderStats stats_{};
};

} // namespace thd
