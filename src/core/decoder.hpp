// decoder.hpp - streaming TrueHD decoder: access units in, PCM frames out.
//
// Every substream is reconstructed once per access unit; every presentation
// signalled by the stream is produced from that single reconstruction, and the
// lossless check of every substream that tops a presentation is verified.
//
// TIMELINE (see docs/DECODING.md):
//  * Each access unit contributes samples_per_au - zero_samples sample periods.
//  * A unit whose substreams fail to decode is output as silence ("concealed").
//  * If access units were lost while resynchronising after damage, the gap is
//    measured from the restart header's output_timing and, when fill_gaps is
//    set and the gap is positive and at most max_gap_seconds, filled with
//    silence ("gap fill"). Otherwise the jump is reported as a discontinuity.
//  * A jump in output_timing without preceding damage is a splice/branch: it
//    is never filled; the next frame carries discontinuity = true.
#pragma once

#include <array>
#include <cstdint>
#include <deque>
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
    bool fill_gaps = true;
    double max_gap_seconds = 10.0;
};

struct DecodedFrame {
    uint64_t index = 0;               // access unit index (gap fills repeat the following unit's index)
    unsigned channels = 0;
    unsigned samples = 0;             // valid sample periods (zero_samples removed)
    unsigned sample_rate = 0;
    std::vector<int32_t> pcm;         // interleaved, samples x channels, signed 24-bit scale
    std::vector<ChannelLabel> labels; // channel order of pcm (S1 order)
    PresentationKind presentation = PresentationKind::Ch2;
    unsigned top_substream = 0;
    bool copy = false;                // presentation is signalled as a copy of a smaller one
    bool concealed = false;           // decoding failed: silence substituted
    bool gap_fill = false;            // silence for access units lost to damage
    bool discontinuity = false;       // output timeline jumps before this frame
    int64_t discontinuity_samples = 0;// size of the jump (output_timing - expected)
    int64_t output_time = 0;          // unwrapped output time of the first sample
    bool output_time_known = false;
};

// All presentations of one access unit (or of one gap-fill segment).
struct DecodedUnit {
    std::array<DecodedFrame, 4> frames{}; // indexed by PresentationKind
    std::array<bool, 4> present{};
};

struct LosslessStats {
    uint64_t compared = 0, passed = 0, failed = 0;
    uint64_t not_applicable = 0;      // restart headers of substreams that top no presentation
    uint64_t unverifiable = 0;        // restart with no complete preceding interval
};

struct DecoderStats {
    uint64_t units = 0;                // access units decoded
    uint64_t frames = 0, concealed_frames = 0, samples = 0; // selected presentation (next())
    uint64_t concealed_units = 0;      // units in which any presentation was concealed
    uint64_t gap_fills = 0, gap_samples = 0;
    uint64_t discontinuities = 0;
    std::vector<int64_t> discontinuity_positions; // output sample offsets (first 64)
    std::array<LosslessStats, kMaxSubstreams> lossless{};
    std::array<uint32_t, kMaxSubstreams> magnitude_or{}; // OR of |sample| per substream output
    std::array<uint32_t, kMaxSubstreams> bits_or{};      // OR of sample bits (lowest set bit = unused LSBs)
    std::array<uint64_t, kMaxSubstreams> outputs{};      // access units output per substream
    uint64_t presentation_changes = 0;
};

// Classification of a finished decode, most severe first.
enum class DecodeOutcome : uint8_t {
    LosslessFailure,  // a lossless_check mismatched: output is NOT the encoded audio
    Concealed,        // silence was substituted for damaged or lost audio
    Warnings,         // audio intact, but input had junk, truncation or splices
    Clean,
};
const char* to_string(DecodeOutcome o) noexcept;

struct DecoderReport {
    uint64_t units = 0, bytes_in = 0;
    uint64_t leading_bytes_skipped = 0;  // before the first decodable unit
    uint64_t damaged_bytes_skipped = 0;  // skipped after sync was acquired (framing errors)
    uint64_t resyncs = 0, truncated_tail_bytes = 0;
    uint64_t check_word_failures = 0, segments_failed = 0, restart_crc_failures = 0;
    uint64_t concealed_units = 0, gap_fills = 0, gap_samples = 0, discontinuities = 0;
    uint64_t lossless_compared = 0, lossless_failed = 0;
    uint64_t lossless_unverifiable = 0;  // intervals not comparable (after damage); excludes stream start
    // Final open interval (after the last restart header) of the substreams
    // that top a presentation: no lossless_check can cover it. Maximum over
    // those substreams.
    uint64_t tail_unverified_units = 0, tail_unverified_samples = 0;
    unsigned substreams = 0, substreams_lossless_unverified = 0;
    unsigned measured_peak_bits = 0;     // selected presentation: bits needed by the peak incl. sign
    unsigned measured_unused_lsbs = 0;   // selected presentation: low bits always zero
    bool no_stream = false;              // no FBA major sync found
    bool presentation_missing = false;   // requested presentation not signalled
    DecodeOutcome outcome() const noexcept;
};

class Decoder : private ParseObserver {
public:
    explicit Decoder(DecoderOptions opt = {});
    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;

    void push(std::span<const uint8_t> data) { parser_.push(data); }
    void finish() noexcept { parser_.finish(); }

    // Next access unit (or gap fill) with every signalled presentation.
    // Ok, NeedMoreData or EndOfStream.
    Status next_unit(DecodedUnit& out);
    // Next frame of the presentation chosen in DecoderOptions. Ok,
    // NeedMoreData, EndOfStream, or Unsupported if that presentation is not
    // signalled by the stream.
    Status next(DecodedFrame& out);

    const DecoderStats& stats() const noexcept { return stats_; }
    DecoderReport report() const;
    const ParseStats& parse_stats() const noexcept { return parser_.stats(); }
    const SplitterStats& framing_stats() const noexcept { return parser_.framing_stats(); }
    const MajorSyncInfo* first_major() const noexcept { return parser_.first_major(); }
    const std::vector<Presentation>& presentations() const noexcept { return pres_; }
    // Index of the selected presentation in presentations(), or -1.
    int selected_presentation() const noexcept { return selected_; }
    unsigned sample_rate() const noexcept { return sample_rate_; }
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
    void build_frame(unsigned k, const ParsedAccessUnit& pu, DecodedFrame& f);
    void queue_gap(int64_t samples, const ParsedAccessUnit& pu);

    DecoderOptions opt_;
    StreamParser parser_;
    std::array<mlp::DspState, kMaxSubstreams> dsp_{};
    std::array<mlp::SampleBuffer, kMaxSubstreams> work_{};
    std::array<mlp::SubstreamOutput, kMaxSubstreams> out_{};
    std::array<bool, kMaxSubstreams> ok_{};
    std::array<unsigned, kMaxSubstreams> dependencies_{}; // required lower substreams
    std::array<bool, kMaxSubstreams> checked_{}; // substream tops a presentation
    std::array<unsigned, kMaxSubstreams> zero_samples_{};
    std::array<uint64_t, kMaxSubstreams> open_units_{}, open_samples_{};
    unsigned cur_ss_ = 0;
    unsigned spau_ = 0;
    unsigned sample_rate_ = 0;
    std::vector<Presentation> pres_;
    int selected_ = -1;
    std::array<unsigned, 4> last_channels_{};
    std::array<std::vector<ChannelLabel>, 4> last_labels_{};
    std::deque<DecodedUnit> pending_;
    // timeline
    bool have_expected_ = false;
    int64_t expected_output_ = 0;
    uint64_t seen_skipped_ = 0, seen_resyncs_ = 0;
    uint64_t leading_skipped_ = 0;
    bool first_unit_ = true;
    uint64_t emitted_samples_ = 0;   // selected presentation, for discontinuity positions
    DecoderStats stats_{};
};

} // namespace thd
