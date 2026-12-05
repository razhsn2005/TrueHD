// mlp_dsp.cpp - MLP reconstruction arithmetic. See mlp_dsp.hpp for provenance.
//
// Integer policy: all products are formed in 64 bits; conversions back to the
// 32-bit sample domain wrap explicitly (two's complement), so malformed input
// can never cause undefined behaviour. Valid streams never wrap.
#include "mlp_dsp.hpp"

namespace thd::mlp {

namespace {

inline int32_t wrap32(int64_t v) noexcept {
    return static_cast<int32_t>(static_cast<uint32_t>(static_cast<uint64_t>(v)));
}
inline int64_t wrap_add(int64_t a, int64_t b) noexcept {
    return static_cast<int64_t>(static_cast<uint64_t>(a) + static_cast<uint64_t>(b));
}
inline int64_t wrap_mul(int64_t a, int64_t b) noexcept {
    return static_cast<int64_t>(static_cast<uint64_t>(a) * static_cast<uint64_t>(b));
}
// Mask clearing the low `bits` bits (quantiser step).
inline int32_t msb_mask(unsigned bits) noexcept {
    return bits >= 32 ? 0 : static_cast<int32_t>(~((uint32_t{1} << bits) - 1u));
}
inline int64_t shl64(int64_t v, unsigned s) noexcept {
    return static_cast<int64_t>(static_cast<uint64_t>(v) << (s & 63));
}

} // namespace

// Noise values for 0x31EB/0x31EC matrices. Source: `truehd` crate,
// src/utils/dither.rs, DITHER_LUT (Apache License 2.0; see NOTICE). The same
// table appears in FFmpeg's mlpdec.c. Its correctness is confirmed by the
// lossless_check of independent streams whose matrices use noise.
const std::array<int8_t, 256> kDitherTable = {
     30,  51,  22,  54,   3,   7,  -4,  38,  14,  55,  46,  81,  22,  58,  -3,   2,
     52,  31,  -7,  51,  15,  44,  74,  30,  85, -17,  10,  33,  18,  80,  28,  62,
     10,  32,  23,  69,  72,  26,  35,  17,  73,  60,   8,  56,   2,   6,  -2,  -5,
     51,   4,  11,  50,  66,  76,  21,  44,  33,  47,   1,  26,  64,  48,  57,  40,
     38,  16, -10, -28,  92,  22, -18,  29, -10,   5, -13,  49,  19,  24,  70,  34,
     61,  48,  30,  14,  -6,  25,  58,  33,  42,  60,  67,  17,  54,  17,  22,  30,
     67,  44,  -9,  50, -11,  43,  40,  32,  59,  82,  13,  49, -14,  55,  60,  36,
     48,  49,  31,  47,  15,  12,   4,  65,   1,  23,  29,  39,  45,  -2,  84,  69,
      0,  72,  37,  57,  27,  41, -15, -16,  35,  31,  14,  61,  24,   0,  27,  24,
     16,  41,  55,  34,  53,   9,  56,  12,  25,  29,  53,   5,  20, -20,  -8,  20,
     13,  28,  -3,  78,  38,  16,  11,  62,  46,  29,  21,  24,  46,  65,  43, -23,
     89,  18,  74,  21,  38, -12,  19,  12, -19,   8,  15,  33,   4,  57,   9,  -8,
     36,  35,  26,  28,   7,  83,  63,  79,  75,  11,   3,  87,  37,  47,  34,  40,
     39,  19,  20,  42,  27,  34,  39,  77,  13,  42,  59,  64,  45,  -1,  32,  37,
     45,  -5,  53,  -6,   7,  36,  50,  23,   6,  32,   9, -21,  18,  71,  27,  52,
    -25,  31,  35,  42,  -1,  68,  63,  52,  26,  43,  66,  37,  41,  25,  40,  70,
};

void filter_block(SubstreamState& st, SampleBuffer& buf, unsigned blockpos, unsigned blocksize) noexcept {
    for (unsigned c = st.rh.min_chan; c <= st.rh.max_chan && c < kMaxChannels; ++c) {
        ChannelParams& cp = st.ch[c];
        FilterParams& fir = cp.fir;
        FilterParams& iir = cp.iir;
        // One precision for both filters (the IIR shift was copied into the
        // FIR shift when only the IIR filter is in use).
        const unsigned shift = fir.shift;
        const int32_t mask = msb_mask(st.quant_step[c]);
        for (unsigned i = 0; i < blocksize; ++i) {
            int32_t& s = buf[blockpos + i][c];
            int64_t acc = 0;
            for (unsigned k = 0; k < fir.order; ++k)
                acc = wrap_add(acc, wrap_mul(fir.state[k], fir.coeff[k]));
            for (unsigned k = 0; k < iir.order; ++k)
                acc = wrap_add(acc, wrap_mul(iir.state[k], iir.coeff[k]));
            const int64_t pred = acc >> shift;
            // The residual is already a multiple of the quantiser step, so
            // masking the sum equals masking the prediction.
            const int32_t result = wrap32(wrap_add(pred, s)) & mask;
            const int32_t iir_in = wrap32(wrap_add(result, -pred));
            for (unsigned k = kMaxFirOrder - 1; k > 0; --k) {
                fir.state[k] = fir.state[k - 1];
                iir.state[k] = iir.state[k - 1];
            }
            fir.state[0] = result;
            iir.state[0] = iir_in;
            s = result;
        }
    }
}

void start_access_unit(SubstreamState& st, DspState& dsp, unsigned samples_per_au) noexcept {
    if (st.rh.sync_word == kRestartSync31EA)
        return;
    unsigned n = 1;
    while (n < samples_per_au)
        n <<= 1;
    dsp.dither_size = n;
    uint32_t seed = st.noise_seed;
    for (unsigned k = 0; k < n; ++k) {
        const uint32_t idx = (seed >> 15) & 0xFF;
        dsp.dither[k] = kDitherTable[idx];
        seed = ((seed << 8) ^ idx ^ (idx << 5)) & 0x7FFFFF;
    }
    st.noise_seed = seed;
}

void rematrix_block(SubstreamState& st, const DspState& dsp, SampleBuffer& work, const BypassBuffer& bypass,
                    unsigned blockpos, unsigned blocksize, unsigned samples_per_au) noexcept {
    const MatrixParams& m = st.matrix;
    const unsigned mm = st.rh.max_matrix_chan;
    const bool gen_noise = st.rh.sync_word == kRestartSync31EA;
    const bool is_31ec = st.rh.sync_word == kRestartSync31EC;
    const unsigned max_src = mm + (gen_noise ? kNoiseChannels : 0u);
    const unsigned dmask = dsp.dither_size ? dsp.dither_size - 1 : 0;
    // 0x31EC interpolation step: 2^18 / samples_per_au.
    const int64_t interp_step = (int64_t{1} << 16) / samples_per_au * 4;

    for (unsigned i = 0; i < blocksize; ++i) {
        const unsigned n = blockpos + i; // sample index within the access unit
        auto& row = work[n];
        if (gen_noise) {
            // Two noise channels from a 23-bit generator, one step per sample.
            const uint32_t seed = st.noise_seed;
            const uint32_t shr7 = (seed >> 7) & 0xFFFF;
            row[mm + 1] = static_cast<int32_t>(static_cast<int8_t>(seed >> 15)) * (1 << st.rh.noise_shift);
            row[mm + 2] = static_cast<int32_t>(static_cast<int8_t>(shr7)) * (1 << st.rh.noise_shift);
            st.noise_seed = ((seed << 16) ^ shr7 ^ (shr7 << 5)) & 0x7FFFFF;
        }
        for (unsigned k = 0; k < m.count; ++k) {
            int64_t acc = 0;
            for (unsigned c = 0; c <= max_src; ++c)
                acc = wrap_add(acc, wrap_mul(row[c], m.coeff[k][c]));
            if (!gen_noise && m.noise_shift[k]) {
                const unsigned idx = ((m.count - k) * (2 * n + 1) + n) & dmask;
                acc = wrap_add(acc, shl64(dsp.dither[idx], 11u + m.noise_shift[k]));
            }
            if (is_31ec) {
                int64_t accd = 0;
                for (unsigned c = 0; c <= mm; ++c)
                    accd = wrap_add(accd, wrap_mul(row[c], m.delta[k][c]));
                acc = wrap_add(acc, wrap_mul(wrap_mul(accd >> kMatrixFracBits, n), interp_step));
            }
            const unsigned out = m.out_ch[k];
            row[out] = wrap32(wrap_add(wrap32(acc >> kMatrixFracBits) & msb_mask(st.quant_step[out]), bypass[n][k]));
        }
    }
    if (is_31ec && blockpos + blocksize == samples_per_au) {
        MatrixParams& mw = st.matrix;
        for (unsigned k = 0; k < mw.count; ++k)
            for (unsigned c = 0; c <= mm; ++c)
                mw.coeff[k][c] = wrap32(int64_t{mw.coeff[k][c]} + mw.delta[k][c]);
    }
}

void output_block(SubstreamState& st, const SampleBuffer& work, unsigned blockpos, unsigned n,
                  SubstreamOutput& out) noexcept {
    const unsigned mm = st.rh.max_matrix_chan;
    out.channels = mm + 1;
    uint32_t acc = st.lossless_accum;
    for (unsigned i = 0; i < n; ++i) {
        const unsigned row = blockpos + i;
        for (unsigned c = 0; c <= mm; ++c) {
            const int s = st.output_shift[c];
            int32_t v = work[row][c];
            v = s >= 0 ? static_cast<int32_t>(static_cast<uint32_t>(v) << s) : (v >> -s);
            out.pcm[row][st.rh.ch_assign[c]] = v;
            acc ^= (static_cast<uint32_t>(v) & 0xFFFFFFu) << (c & 7);
        }
    }
    st.lossless_accum = acc;
}

} // namespace thd::mlp
