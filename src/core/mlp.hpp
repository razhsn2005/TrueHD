// mlp.hpp - MLP substream syntax: restart header, decoding parameters
// (block header), block data (LSB bypass + Huffman/raw residuals), and the
// per-substream decoder state they update.
//
// PROVENANCE. S1 (Dolby's high-level description) defines restart_header()
// field widths and the block() skeleton but explicitly excludes block_header()
// and block_data(). The syntax below is the structure embodied in public,
// independently reverse-engineered decoders: FFmpeg libavcodec/mlpdec.c
// (LGPL) for 0x31EA/0x31EB substreams, and the Apache-2.0 `truehd` crate
// (R2 in docs/FEASIBILITY.md) for the 0x31EC (16-channel) matrix syntax, the
// restart-header DRC sub-fields and the restart reset rules. R2's comments
// show it was derived from disassembly of a commercial decoder. Only
// bitstream facts are used here; the code is written from scratch and no
// source is copied. None of it is normative. Correctness is established
// empirically: on independently produced streams every segment must parse to
// exactly its signalled length, every restart header CRC must verify, and
// (Day 4) every lossless_check must match.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "bits.hpp"
#include "status.hpp"

namespace thd::mlp {

inline constexpr unsigned kMaxChannels = 16;          // 16-ch presentation (S1 4.4)
inline constexpr unsigned kNoiseChannels = 2;         // generated noise sources (0x31EA/0x31EC)
inline constexpr unsigned kBufChannels = kMaxChannels + kNoiseChannels;
inline constexpr unsigned kMaxAccessUnitSamples = 160;// 192 kHz (S1 2.2)
inline constexpr unsigned kMaxMatrices = 16;          // 0x31EC: 4-bit count + 1
inline constexpr unsigned kMaxMatricesTrueHD = 8;     // limit for 0x31EA/0x31EB substreams (R1)
inline constexpr unsigned kMaxFirOrder = 8;
inline constexpr unsigned kMaxIirOrder = 4;
inline constexpr unsigned kMaxFilterOrder = 8;        // FIR + IIR combined
inline constexpr unsigned kMinBlockSize = 8;          // S1 2.4

inline constexpr uint16_t kRestartSync31EA = 0x31EA;
inline constexpr uint16_t kRestartSync31EB = 0x31EB;
inline constexpr uint16_t kRestartSync31EC = 0x31EC;

// Bits of param_presence_flags. Each enables a "changed" flag in block headers.
enum : uint8_t {
    kParamBlockSize = 0x80,
    kParamMatrix = 0x40,
    kParamOutputShift = 0x20,
    kParamQuantStep = 0x10,
    kParamFir = 0x08,
    kParamIir = 0x04,
    kParamHuffOffset = 0x02,
    kParamPresence = 0x01,
};

// restart_header(), S1 3.3 field order.
struct RestartHeader {
    uint16_t sync_word = 0;      // v(14)
    uint16_t output_timing = 0;  // u(16)
    uint8_t min_chan = 0;        // u(4)
    uint8_t max_chan = 0;        // u(4)
    uint8_t max_matrix_chan = 0; // u(4)
    uint8_t noise_shift = 0;     // "dither_shift" u(4)
    uint32_t noise_seed = 0;     // "dither_seed" u(23)
    int8_t max_shift = 0;        // s(4)
    uint8_t max_lsbs = 0;        // u(5)
    uint8_t max_bits = 0;        // u(5)
    uint8_t max_bits_2 = 0;      // u(5) (S1 lists max_bits twice)
    bool error_protect = false;  // b(1)
    uint8_t lossless_check = 0;  // u(8)
    uint16_t reserved = 0;       // v(16) as a whole; sub-fields per R2 below
    bool hires_output_timing = false; // 1 bit
    bool heavy_drc_present = false;   // 1 bit (after 2 reserved bits)
    int16_t heavy_drc_gain_update = 0;// s(9), if heavy_drc_present
    uint8_t heavy_drc_time_update = 0;// u(3), if heavy_drc_present
    std::array<uint8_t, kMaxChannels> ch_assign{}; // u(6) per matrix channel
    uint8_t crc = 0, crc_computed = 0;
    std::size_t bit_offset = 0;  // position of restart_sync_word in the segment
    std::size_t bit_length = 0;  // bits covered by the CRC

    bool crc_ok() const noexcept { return crc == crc_computed; }
    // 0x31EB substreams use a table-driven noise buffer; 0x31EA/0x31EC
    // generate two noise channels appended after max_matrix_chan.
    bool noise_type() const noexcept { return sync_word == kRestartSync31EB; }
    unsigned channels() const noexcept { return max_matrix_chan + 1u; }
};

struct FilterParams {
    uint8_t order = 0;
    uint8_t shift = 0;
    uint8_t coeff_bits = 0;
    uint8_t coeff_shift = 0;
    std::array<int32_t, kMaxFirOrder> coeff{};
    // History: state[0] is the most recent value.
    std::array<int32_t, kMaxFirOrder> state{};
};

struct ChannelParams {
    FilterParams fir, iir;
    int32_t huff_offset = 0;           // s(15)
    int32_t sign_huff_offset = -(1 << 23);
    uint8_t codebook = 0;              // u(2): 0 = raw LSBs, 1..3 Huffman
    uint8_t huff_lsbs = 24;            // u(5)
};

inline constexpr unsigned kMatrixFracBits = 18; // stored coefficient precision

struct MatrixParams {
    uint8_t count = 0;
    std::array<uint8_t, kMaxMatrices> out_ch{};
    std::array<uint8_t, kMaxMatrices> frac_bits{};
    // LSB-bypass bits read per sample for each matrix: 0/1 for 0x31EA/0x31EB
    // (lsb_bypass flag), 0..3 for 0x31EC (lsb_bypass_bit_count).
    std::array<uint8_t, kMaxMatrices> bypass_bits{};
    // Noise/dither scale: matrix_noise_shift (0x31EB) or dither_scale (0x31EC).
    std::array<uint8_t, kMaxMatrices> noise_shift{};
    // 0x31EC only.
    std::array<int8_t, kMaxMatrices> cf_shift{};      // cf_shift_code - 1, range -1..6
    std::array<uint16_t, kMaxMatrices> cf_mask{};     // bit c = coefficient for channel c present
    std::array<uint8_t, kMaxMatrices> delta_bits{};
    std::array<uint8_t, kMaxMatrices> delta_precision{};
    bool interpolation = false;
    // Coefficients with kMatrixFracBits fractional bits, per source channel
    // (matrix channels, then the two generated noise channels for 0x31EA).
    std::array<std::array<int32_t, kBufChannels>, kMaxMatrices> coeff{};
    // 0x31EC per-access-unit coefficient deltas (same scale).
    std::array<std::array<int32_t, kBufChannels>, kMaxMatrices> delta{};
};

// Decoding state of one substream; persists across access units.
struct SubstreamState {
    bool restart_seen = false;
    RestartHeader rh{};
    uint8_t param_presence = 0xFF;
    uint16_t blocksize = 8;
    MatrixParams matrix{};
    std::array<int8_t, kMaxChannels> output_shift{};
    std::array<uint8_t, kMaxChannels> quant_step{};
    std::array<ChannelParams, kMaxChannels> ch{};
    uint32_t noise_seed = 0;        // running generator state
    uint32_t lossless_accum = 0;    // XOR accumulator since last restart
    bool lossless_valid = false;    // accumulator covers a full restart interval

    void reset_defaults_after_restart() noexcept;
};

// Sample storage for one access unit: [sample][channel].
using SampleBuffer = std::array<std::array<int32_t, kBufChannels>, kMaxAccessUnitSamples>;
using BypassBuffer = std::array<std::array<uint8_t, kMaxMatrices>, kMaxAccessUnitSamples>; // bypassed LSB values

// Structural problems found while parsing a segment. Hard errors stop the
// parse of that segment; soft ones are constraint violations worth reporting.
enum class Issue : uint8_t {
    RestartSyncInvalid,       // hard
    RestartSyncWrongSubstream,// soft: S1 Table 20
    RestartCrcMismatch,       // soft (fields are still used)
    RestartChannelRange,      // hard: min > max or > limits
    RestartChAssignInvalid,   // hard
    RestartMissingAtMajorSync,// soft: S1 2.5
    RestartOutsideMajorSync,  // soft
    NoRestartYet,             // hard: block data before any restart header
    BlockSizeInvalid,         // hard
    TooManySamples,           // hard: blocks exceed the access unit
    MatrixCountInvalid,       // hard
    MatrixOutChInvalid,       // hard
    MatrixFracBitsInvalid,    // hard
    MatrixShiftInvalid,       // hard: 0x31EC coefficient/delta scale negative
    MatrixChangedTwice,       // soft
    FilterOrderInvalid,       // hard
    FilterCoeffBitsInvalid,   // hard
    FilterFirHasState,        // hard
    FilterOrdersTooHigh,      // hard
    FilterShiftMismatch,      // hard
    FilterChangedTwice,       // soft
    HuffLsbsInvalid,          // hard
    NegativeOutputShift,      // soft (unsupported semantics)
    HuffmanInvalidCode,       // hard
    BlockDataLengthMismatch,  // hard: error_protect block_data_bits
    TooManyBlocks,            // soft: S1 4.6.1 (4 or 2 per segment)
    SegmentOverrun,           // hard: syntax ran past the segment
    SegmentLengthMismatch,    // hard: bits left after padding (no terminator)
    PaddingNonZero,           // soft
    TerminatorInvalid,        // hard
    SamplesMismatch,          // soft: segment samples != access unit samples
    NoiseTableUnavailable,    // decode-time: 0x31EB matrix noise (Day 4)
};
const char* to_string(Issue i) noexcept;
bool is_hard(Issue i) noexcept;

struct BlockInfo {
    std::size_t bit_offset = 0;
    bool has_header = false;
    bool has_restart = false;
    uint8_t changed = 0;        // param bits updated in this block (kParam*)
    uint16_t channels_changed = 0; // channels with channel params in this block
    uint16_t blocksize = 0;
    std::size_t data_bits = 0;  // bits of block_data()
};

struct SegmentInfo {
    bool parsed = false;        // parse reached the end without a hard issue
    bool has_restart = false;
    RestartHeader restart{};    // valid iff has_restart
    std::vector<BlockInfo> blocks;
    unsigned samples = 0;       // samples produced by this segment
    bool terminator = false;    // terminatorA present (last access unit)
    bool zero_samples_indicated = false;
    uint16_t zero_samples = 0;
    std::size_t bits_used = 0;
    // Lossless-check accumulator of the interval that this restart header
    // closes (captured before the restart resets it).
    uint32_t restart_prev_lossless_accum = 0;
    bool restart_prev_lossless_valid = false;
    std::vector<Issue> issues;

    bool has_hard_issue() const noexcept;
    void add(Issue i) {
        if (issues.size() < 32)
            issues.push_back(i);
    }
};

struct SegmentContext {
    unsigned substream_index = 0;
    unsigned access_unit_samples = 0; // 40/80/160
    bool major_sync = false;          // the containing access unit has a major sync
};

// Optional per-block hook, called after each block's residuals are stored in
// buf[blockpos .. blockpos+blocksize). Used by the decoder to run prediction
// filters with the parameters in force for that block.
struct BlockHook {
    virtual ~BlockHook() = default;
    virtual void on_block(SubstreamState& st, SampleBuffer& buf, const BypassBuffer& bypass, unsigned blockpos,
                          unsigned blocksize) = 0;
};

// Parse one substream_segment() (bytes exclude substream_parity/CRC).
// Residuals (already multiplied by the quantiser step) are written to `buf`
// for channels min_chan..max_chan; LSB-bypass bits to `bypass`.
// Returns Ok if the segment parsed to exactly its end; otherwise a failure
// status, with details in info.issues.
Status parse_segment(std::span<const uint8_t> segment, const SegmentContext& ctx, SubstreamState& st,
                     SampleBuffer& buf, BypassBuffer& bypass, SegmentInfo& info, BlockHook* hook = nullptr);

// --- Huffman ----------------------------------------------------------------
struct HuffCode {
    uint16_t code;
    uint8_t length; // 0 = symbol unused
};
// The three residual codebooks; symbol index 0..17 maps to value index - 7.
extern const std::array<std::array<HuffCode, 18>, 3> kHuffmanCodebooks;
// Decode one symbol from codebook 1..3; returns -1 on an invalid code.
int huffman_decode(BitReader& br, unsigned codebook) noexcept;

// sign_huff_offset derivation (depends on huff_offset, codebook, huff_lsbs
// and quant_step).
int32_t compute_sign_huff_offset(const ChannelParams& cp, unsigned quant_step) noexcept;

} // namespace thd::mlp
