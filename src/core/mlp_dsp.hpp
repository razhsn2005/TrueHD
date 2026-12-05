// mlp_dsp.hpp - MLP reconstruction arithmetic: prediction filters, lossless
// matrices with noise/dither sources, 0x31EC coefficient interpolation,
// output shift, channel assignment and the lossless check.
//
// PROVENANCE: as mlp.hpp. The arithmetic is the one embodied in R1 (FFmpeg)
// for 0x31EA/0x31EB and R2 (truehd crate) for 0x31EC and the dither table.
// Correctness is established by the in-band lossless_check values written by
// independent encoders and by bit-exact comparison with R1.
#pragma once

#include <array>
#include <cstdint>

#include "mlp.hpp"

namespace thd::mlp {

// Per-substream reconstruction state that is not part of the bitstream syntax.
struct DspState {
    std::array<int8_t, 256> dither{}; // 0x31EB/0x31EC noise values for the current access unit
    unsigned dither_size = 0;         // power of two >= samples per access unit
};

// Output of one substream for one access unit, in output-lane order
// (lane = ch_assign[matrix channel]).
struct SubstreamOutput {
    unsigned channels = 0;
    unsigned samples = 0;
    std::array<std::array<int32_t, kMaxChannels>, kMaxAccessUnitSamples> pcm{};
};

// The 256-entry noise table used by 0x31EB/0x31EC matrices (R2, Apache-2.0).
extern const std::array<int8_t, 256> kDitherTable;

// Run the FIR/IIR prediction filters of channels min_chan..max_chan over
// buf[blockpos .. blockpos+blocksize), updating filter histories.
void filter_block(SubstreamState& st, SampleBuffer& buf, unsigned blockpos, unsigned blocksize) noexcept;

// Regenerate the dither table at the start of an access unit (0x31EB/0x31EC).
void start_access_unit(SubstreamState& st, DspState& dsp, unsigned samples_per_au) noexcept;

// Apply the lossless matrices to work[blockpos .. blockpos+blocksize). `work`
// holds pre-matrix (filtered) values of all channels the substream can see.
// For 0x31EA the two noise channels are generated into work. At the end of
// the access unit (blockpos + blocksize == samples_per_au) 0x31EC deltas are
// added to the coefficients.
void rematrix_block(SubstreamState& st, const DspState& dsp, SampleBuffer& work, const BypassBuffer& bypass,
                    unsigned blockpos, unsigned blocksize, unsigned samples_per_au) noexcept;

// Apply output shifts and channel assignment for rows [blockpos, blockpos+n),
// writing out.pcm and updating the substream's lossless-check accumulator.
void output_block(SubstreamState& st, const SampleBuffer& work, unsigned blockpos, unsigned n,
                  SubstreamOutput& out) noexcept;

// XOR-fold of the 32-bit accumulator to the 8-bit lossless_check value.
inline uint8_t fold_lossless(uint32_t x) noexcept {
    x ^= x >> 16;
    x ^= x >> 8;
    return static_cast<uint8_t>(x);
}

} // namespace thd::mlp
