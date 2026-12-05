// mlp_syntax.cpp - parsing of substream segments. See mlp.hpp for provenance.
#include <algorithm>

#include "crc.h"
#include "mlp.hpp"

namespace thd::mlp {

namespace {

inline int32_t wrap32(int64_t v) noexcept {
    return static_cast<int32_t>(static_cast<uint32_t>(static_cast<uint64_t>(v)));
}

// --- Huffman lookup tables ----------------------------------------------------
// Entry = (symbol << 4) | length; 0 = invalid prefix. Indexed by the next 9 bits.
using HuffLut = std::array<uint16_t, 512>;

constexpr HuffLut build_lut(const std::array<HuffCode, 18>& cb) {
    HuffLut lut{};
    for (unsigned sym = 0; sym < 18; ++sym) {
        const unsigned len = cb[sym].length;
        if (!len)
            continue;
        const unsigned first = static_cast<unsigned>(cb[sym].code) << (9 - len);
        for (unsigned k = 0; k < (1u << (9 - len)); ++k)
            lut[first + k] = static_cast<uint16_t>(sym << 4 | len);
    }
    return lut;
}

} // namespace

// Three residual codebooks. Structure: symbols 0..6 (values -7..-1) are coded
// as 0^(8-s) 1; then a codebook-specific group of short codes starting with
// '1' (4 codes of 3 bits, 2 of 2 bits, or 1 of 1 bit); then 7 codes 01 0^k 1.
// Codebook 1 covers -7..+10, codebook 2 -7..+8, codebook 3 -7..+7.
const std::array<std::array<HuffCode, 18>, 3> kHuffmanCodebooks = {{
    {{{0x01, 9}, {0x01, 8}, {0x01, 7}, {0x01, 6}, {0x01, 5}, {0x01, 4}, {0x01, 3},
      {0x04, 3}, {0x05, 3}, {0x06, 3}, {0x07, 3},
      {0x03, 3}, {0x05, 4}, {0x09, 5}, {0x11, 6}, {0x21, 7}, {0x41, 8}, {0x81, 9}}},
    {{{0x01, 9}, {0x01, 8}, {0x01, 7}, {0x01, 6}, {0x01, 5}, {0x01, 4}, {0x01, 3},
      {0x02, 2}, {0x03, 2},
      {0x03, 3}, {0x05, 4}, {0x09, 5}, {0x11, 6}, {0x21, 7}, {0x41, 8}, {0x81, 9},
      {0x00, 0}, {0x00, 0}}},
    {{{0x01, 9}, {0x01, 8}, {0x01, 7}, {0x01, 6}, {0x01, 5}, {0x01, 4}, {0x01, 3},
      {0x01, 1},
      {0x03, 3}, {0x05, 4}, {0x09, 5}, {0x11, 6}, {0x21, 7}, {0x41, 8}, {0x81, 9},
      {0x00, 0}, {0x00, 0}, {0x00, 0}}},
}};

namespace {
const std::array<HuffLut, 3> kLuts = {build_lut(kHuffmanCodebooks[0]), build_lut(kHuffmanCodebooks[1]),
                                      build_lut(kHuffmanCodebooks[2])};
}

int huffman_decode(BitReader& br, unsigned codebook) noexcept {
    if (codebook < 1 || codebook > 3)
        return -1;
    const std::size_t left = br.left();
    const unsigned n = static_cast<unsigned>(std::min<std::size_t>(9, left));
    if (n == 0)
        return -1;
    const unsigned idx = br.peek(n) << (9 - n);
    const uint16_t e = kLuts[codebook - 1][idx];
    const unsigned len = e & 0xF;
    if (len == 0 || len > left)
        return -1;
    br.skip(len);
    return e >> 4;
}

int32_t compute_sign_huff_offset(const ChannelParams& cp, unsigned quant_step) noexcept {
    const int lsb_bits = static_cast<int>(cp.huff_lsbs) - static_cast<int>(quant_step);
    const int sign_shift = lsb_bits + (cp.codebook ? 2 - static_cast<int>(cp.codebook) : -1);
    int64_t off = cp.huff_offset;
    if (cp.codebook > 0 && lsb_bits >= 0)
        off -= int64_t{7} << lsb_bits;
    if (sign_shift >= 0 && sign_shift < 63)
        off -= int64_t{1} << sign_shift;
    return wrap32(off);
}

void SubstreamState::reset_defaults_after_restart() noexcept {
    // R2 resets all decoding state of the substream at a restart header,
    // including filter histories; S1 2.4 requires decoding to be possible
    // from any restart point, which a reset guarantees.
    param_presence = 0xFF;
    matrix = MatrixParams{};
    for (auto& c : ch) {
        c.fir = FilterParams{};
        c.iir = FilterParams{};
    }
    blocksize = 8;
    output_shift.fill(0);
    quant_step.fill(0);
    for (unsigned c = rh.min_chan; c <= rh.max_chan && c < kMaxChannels; ++c) {
        ChannelParams& cp = ch[c];
        cp.fir.order = 0;
        cp.iir.order = 0;
        cp.fir.shift = 0;
        cp.iir.shift = 0;
        // Default coding: 24-bit raw PCM.
        cp.huff_offset = 0;
        cp.codebook = 0;
        cp.huff_lsbs = 24;
        cp.sign_huff_offset = compute_sign_huff_offset(cp, 0); // = -(1 << 23)
    }
    noise_seed = rh.noise_seed;
}

bool SegmentInfo::has_hard_issue() const noexcept {
    return std::any_of(issues.begin(), issues.end(), [](Issue i) { return is_hard(i); });
}

const char* to_string(Issue i) noexcept {
    switch (i) {
    case Issue::RestartSyncInvalid: return "restart_sync_word invalid";
    case Issue::RestartSyncWrongSubstream: return "restart_sync_word not permitted for this substream (S1 Table 20)";
    case Issue::RestartCrcMismatch: return "restart_header_CRC mismatch";
    case Issue::RestartChannelRange: return "restart header channel range invalid";
    case Issue::RestartChAssignInvalid: return "ch_assign invalid or not a permutation";
    case Issue::RestartMissingAtMajorSync: return "segment of a major-sync unit does not start with a restart header";
    case Issue::RestartOutsideMajorSync: return "restart header in a minor-sync unit";
    case Issue::NoRestartYet: return "block before any restart header";
    case Issue::BlockSizeInvalid: return "block size invalid";
    case Issue::TooManySamples: return "blocks exceed access unit length";
    case Issue::MatrixCountInvalid: return "too many primitive matrices";
    case Issue::MatrixOutChInvalid: return "matrix output channel invalid";
    case Issue::MatrixFracBitsInvalid: return "matrix fractional bits > 14";
    case Issue::MatrixShiftInvalid: return "0x31EC coefficient scale out of range";
    case Issue::MatrixChangedTwice: return "matrix parameters changed more than once in an access unit";
    case Issue::FilterOrderInvalid: return "filter order too high";
    case Issue::FilterCoeffBitsInvalid: return "filter coefficient bits invalid";
    case Issue::FilterFirHasState: return "FIR filter carries state data";
    case Issue::FilterOrdersTooHigh: return "FIR + IIR order > 8";
    case Issue::FilterShiftMismatch: return "FIR and IIR shifts differ";
    case Issue::FilterChangedTwice: return "filter changed more than once in an access unit";
    case Issue::HuffLsbsInvalid: return "huff_lsbs invalid";
    case Issue::NegativeOutputShift: return "negative output shift";
    case Issue::HuffmanInvalidCode: return "invalid Huffman code";
    case Issue::BlockDataLengthMismatch: return "block_data_bits mismatch";
    case Issue::TooManyBlocks: return "too many blocks in segment (S1 4.6.1)";
    case Issue::SegmentOverrun: return "syntax runs past end of segment";
    case Issue::SegmentLengthMismatch: return "segment length mismatch";
    case Issue::PaddingNonZero: return "non-zero padding bits";
    case Issue::TerminatorInvalid: return "invalid terminator";
    case Issue::SamplesMismatch: return "segment sample count differs from access unit length";
    case Issue::NoiseTableUnavailable: return "0x31EB matrix noise requires an unpublished table";
    }
    return "unknown";
}

bool is_hard(Issue i) noexcept {
    switch (i) {
    case Issue::RestartSyncWrongSubstream:
    case Issue::RestartCrcMismatch:
    case Issue::RestartMissingAtMajorSync:
    case Issue::RestartOutsideMajorSync:
    case Issue::MatrixChangedTwice:
    case Issue::FilterChangedTwice:
    case Issue::NegativeOutputShift:
    case Issue::TooManyBlocks:
    case Issue::PaddingNonZero:
    case Issue::SamplesMismatch:
        return false;
    default:
        return true;
    }
}

namespace {

struct Parser {
    BitReader br;
    std::span<const uint8_t> seg;
    const SegmentContext& ctx;
    SubstreamState& st;
    SampleBuffer& buf;
    BypassBuffer& bypass;
    SegmentInfo& info;
    unsigned matrix_changes = 0;
    std::array<std::array<uint8_t, 2>, kMaxChannels> filter_changes{};

    bool fail(Issue i) {
        info.add(i);
        return false;
    }

    bool restart_header() {
        RestartHeader rh;
        rh.bit_offset = br.pos();
        rh.sync_word = static_cast<uint16_t>(br.get(14));
        if (rh.sync_word != kRestartSync31EA && rh.sync_word != kRestartSync31EB &&
            rh.sync_word != kRestartSync31EC)
            return fail(Issue::RestartSyncInvalid);
        static constexpr uint8_t allowed[4] = {0b001, 0b011, 0b010, 0b100}; // EA, EB, EC bits
        const unsigned which = rh.sync_word - kRestartSync31EA;
        if (ctx.substream_index < 4 && !(allowed[ctx.substream_index] & (1u << which)))
            info.add(Issue::RestartSyncWrongSubstream);
        rh.output_timing = static_cast<uint16_t>(br.get(16));
        rh.min_chan = static_cast<uint8_t>(br.get(4));
        rh.max_chan = static_cast<uint8_t>(br.get(4));
        rh.max_matrix_chan = static_cast<uint8_t>(br.get(4));
        // min_chan == max_chan + 1 denotes a substream with no coded channels
        // whose outputs are produced by matrices from lower substreams (seen
        // in independent streams; R2 accepts it). 0x31EA needs two indices
        // above max_matrix_chan for the generated noise channels.
        const unsigned limit = rh.sync_word == kRestartSync31EA ? 13u : 15u;
        if (rh.min_chan > rh.max_chan + 1u || rh.max_matrix_chan > limit || rh.max_chan > 15u)
            return fail(Issue::RestartChannelRange);
        rh.noise_shift = static_cast<uint8_t>(br.get(4));
        rh.noise_seed = br.get(23);
        rh.max_shift = static_cast<int8_t>(br.get_signed(4));
        rh.max_lsbs = static_cast<uint8_t>(br.get(5));
        rh.max_bits = static_cast<uint8_t>(br.get(5));
        rh.max_bits_2 = static_cast<uint8_t>(br.get(5));
        rh.error_protect = br.get_bit();
        rh.lossless_check = static_cast<uint8_t>(br.get(8));
        rh.reserved = static_cast<uint16_t>(br.get(16));
        rh.hires_output_timing = (rh.reserved >> 15) & 1;
        rh.heavy_drc_present = (rh.reserved >> 12) & 1;
        if (rh.heavy_drc_present) {
            const unsigned g = (rh.reserved >> 3) & 0x1FF;
            rh.heavy_drc_gain_update = static_cast<int16_t>(g >= 256 ? static_cast<int>(g) - 512 : static_cast<int>(g));
            rh.heavy_drc_time_update = static_cast<uint8_t>(rh.reserved & 0x7);
        }
        uint32_t seen = 0;
        for (unsigned c = 0; c <= rh.max_matrix_chan; ++c) {
            rh.ch_assign[c] = static_cast<uint8_t>(br.get(6));
            if (rh.ch_assign[c] > rh.max_matrix_chan || (seen & (1u << rh.ch_assign[c])))
                return fail(Issue::RestartChAssignInvalid);
            seen |= 1u << rh.ch_assign[c];
        }
        rh.bit_length = br.pos() - rh.bit_offset;
        if (br.overrun())
            return fail(Issue::SegmentOverrun);
        rh.crc_computed = thd_crc8_restart_bits(seg.data(), rh.bit_offset, rh.bit_length);
        rh.crc = static_cast<uint8_t>(br.get(8));
        if (br.overrun())
            return fail(Issue::SegmentOverrun);
        if (!rh.crc_ok())
            info.add(Issue::RestartCrcMismatch);

        info.has_restart = true;
        info.restart = rh;
        info.restart_prev_lossless_accum = st.lossless_accum;
        info.restart_prev_lossless_valid = st.lossless_valid;
        st.rh = rh;
        st.restart_seen = true;
        st.reset_defaults_after_restart();
        st.lossless_accum = 0;
        st.lossless_valid = true;
        return true;
    }

    bool filter_params(unsigned c, unsigned which) {
        FilterParams& fp = which == 0 ? st.ch[c].fir : st.ch[c].iir;
        if (++filter_changes[c][which] > 1)
            info.add(Issue::FilterChangedTwice);
        const unsigned order = br.get(4);
        if (order > (which == 0 ? kMaxFirOrder : kMaxIirOrder))
            return fail(Issue::FilterOrderInvalid);
        fp.order = static_cast<uint8_t>(order);
        if (order == 0)
            return true;
        fp.shift = static_cast<uint8_t>(br.get(4));
        fp.coeff_bits = static_cast<uint8_t>(br.get(5));
        fp.coeff_shift = static_cast<uint8_t>(br.get(3));
        if (fp.coeff_bits < 1 || fp.coeff_bits > 16 || fp.coeff_bits + fp.coeff_shift > 16)
            return fail(Issue::FilterCoeffBitsInvalid);
        fp.coeff.fill(0);
        for (unsigned i = 0; i < order; ++i)
            fp.coeff[i] = br.get_signed(fp.coeff_bits) * (1 << fp.coeff_shift);
        if (br.get_bit()) {
            if (which == 0)
                return fail(Issue::FilterFirHasState);
            const unsigned state_bits = br.get(4);
            const unsigned state_shift = br.get(4);
            for (unsigned i = 0; i < order; ++i)
                fp.state[i] = state_bits ? wrap32(int64_t{br.get_signed(state_bits)} << state_shift) : 0;
        }
        return true;
    }

    bool channel_params(unsigned c) {
        ChannelParams& cp = st.ch[c];
        if ((st.param_presence & kParamFir) && br.get_bit())
            if (!filter_params(c, 0))
                return false;
        if ((st.param_presence & kParamIir) && br.get_bit())
            if (!filter_params(c, 1))
                return false;
        if (cp.fir.order + cp.iir.order > kMaxFilterOrder)
            return fail(Issue::FilterOrdersTooHigh);
        if (cp.fir.order && cp.iir.order && cp.fir.shift != cp.iir.shift)
            return fail(Issue::FilterShiftMismatch);
        // Both filters share one precision; when only the IIR filter is in
        // use its shift becomes the effective one.
        if (!cp.fir.order && cp.iir.order)
            cp.fir.shift = cp.iir.shift;
        if ((st.param_presence & kParamHuffOffset) && br.get_bit())
            cp.huff_offset = br.get_signed(15);
        cp.codebook = static_cast<uint8_t>(br.get(2));
        cp.huff_lsbs = static_cast<uint8_t>(br.get(5));
        const unsigned max_lsbs = st.rh.sync_word == kRestartSync31EC ? 31u : 24u;
        if (cp.codebook > 0 && cp.huff_lsbs > max_lsbs)
            return fail(Issue::HuffLsbsInvalid);
        return true;
    }

    bool matrix_params() {
        if (++matrix_changes > 1)
            info.add(Issue::MatrixChangedTwice);
        if (st.rh.sync_word == kRestartSync31EC)
            return matrix_params_31ec();
        MatrixParams& m = st.matrix;
        const unsigned count = br.get(4);
        if (count > kMaxMatricesTrueHD)
            return fail(Issue::MatrixCountInvalid);
        m.count = static_cast<uint8_t>(count);
        const unsigned max_src = st.rh.max_matrix_chan + (st.rh.noise_type() ? 0u : kNoiseChannels);
        for (unsigned k = 0; k < count; ++k) {
            m.out_ch[k] = static_cast<uint8_t>(br.get(4));
            m.frac_bits[k] = static_cast<uint8_t>(br.get(4));
            m.bypass_bits[k] = static_cast<uint8_t>(br.get(1));
            if (m.out_ch[k] > st.rh.max_matrix_chan)
                return fail(Issue::MatrixOutChInvalid);
            if (m.frac_bits[k] > 14)
                return fail(Issue::MatrixFracBitsInvalid);
            m.coeff[k].fill(0);
            for (unsigned c = 0; c <= max_src; ++c) {
                int32_t v = 0;
                if (br.get_bit())
                    v = br.get_signed(m.frac_bits[k] + 2u);
                m.coeff[k][c] = v * (1 << (kMatrixFracBits - m.frac_bits[k]));
            }
            m.noise_shift[k] = st.rh.noise_type() ? static_cast<uint8_t>(br.get(4)) : 0;
        }
        return true;
    }

    // 0x31EC matrix syntax (from R2): optional new configuration, masked
    // coefficients with a per-matrix scale, and optional interpolation deltas
    // applied across the access unit.
    bool matrix_params_31ec() {
        MatrixParams& m = st.matrix;
        const unsigned nch = st.rh.max_matrix_chan + 1u;
        if (br.get_bit()) { // new_matrix
            if (br.get_bit()) { // new_matrix_config
                m.count = static_cast<uint8_t>(br.get(4) + 1);
                for (unsigned k = 0; k < m.count; ++k) {
                    m.out_ch[k] = static_cast<uint8_t>(br.get(4));
                    m.frac_bits[k] = static_cast<uint8_t>(br.get(4));
                    m.cf_shift[k] = static_cast<int8_t>(static_cast<int>(br.get(3)) - 1);
                    m.bypass_bits[k] = static_cast<uint8_t>(br.get(2));
                    m.noise_shift[k] = static_cast<uint8_t>(br.get(4));
                    m.cf_mask[k] = static_cast<uint16_t>(br.get(nch));
                    if (m.out_ch[k] > st.rh.max_matrix_chan)
                        return fail(Issue::MatrixOutChInvalid);
                }
            }
            for (unsigned k = 0; k < m.count; ++k) {
                const int shift = static_cast<int>(kMatrixFracBits) + m.cf_shift[k] - m.frac_bits[k];
                if (shift < 0)
                    return fail(Issue::MatrixShiftInvalid);
                m.coeff[k].fill(0);
                for (unsigned c = 0; c < nch; ++c)
                    if ((m.cf_mask[k] >> c) & 1u)
                        m.coeff[k][c] = wrap32(int64_t{br.get_signed(m.frac_bits[k] + 2u)} << shift);
            }
        }
        m.interpolation = br.get_bit();
        if (m.interpolation) {
            if (br.get_bit()) { // new_delta
                if (br.get_bit()) { // new_delta_config
                    for (unsigned k = 0; k < m.count; ++k) {
                        m.delta_bits[k] = static_cast<uint8_t>(br.get(4));
                        m.delta_precision[k] = static_cast<uint8_t>(br.get(2));
                    }
                }
                for (unsigned k = 0; k < m.count; ++k) {
                    const int shift = static_cast<int>(kMatrixFracBits) + m.cf_shift[k] - m.frac_bits[k] -
                                      m.delta_precision[k];
                    m.delta[k].fill(0);
                    for (unsigned c = 0; c < nch; ++c) {
                        if (m.delta_bits[k] == 0 || !((m.cf_mask[k] >> c) & 1u))
                            continue;
                        const int32_t d = br.get_signed(m.delta_bits[k] + 1u);
                        if (shift < 0)
                            return fail(Issue::MatrixShiftInvalid);
                        m.delta[k][c] = wrap32(int64_t{d} << shift);
                    }
                }
            }
        } else {
            for (auto& d : m.delta)
                d.fill(0);
        }
        return !br.overrun() || fail(Issue::SegmentOverrun);
    }

    bool block_header(BlockInfo& bi) {
        uint32_t recompute = 0;
        if ((st.param_presence & kParamPresence) && br.get_bit()) {
            st.param_presence = static_cast<uint8_t>(br.get(8));
            bi.changed |= kParamPresence;
        }
        if ((st.param_presence & kParamBlockSize) && br.get_bit()) {
            const unsigned bs = br.get(9);
            if (bs < kMinBlockSize || bs > ctx.access_unit_samples)
                return fail(Issue::BlockSizeInvalid);
            st.blocksize = static_cast<uint16_t>(bs);
            bi.changed |= kParamBlockSize;
        }
        if ((st.param_presence & kParamMatrix) && br.get_bit()) {
            if (!matrix_params())
                return false;
            bi.changed |= kParamMatrix;
        }
        if ((st.param_presence & kParamOutputShift) && br.get_bit()) {
            for (unsigned c = 0; c <= st.rh.max_matrix_chan; ++c) {
                st.output_shift[c] = static_cast<int8_t>(br.get_signed(4));
                if (st.output_shift[c] < 0)
                    info.add(Issue::NegativeOutputShift);
            }
            bi.changed |= kParamOutputShift;
        }
        if ((st.param_presence & kParamQuantStep) && br.get_bit()) {
            for (unsigned c = 0; c <= st.rh.max_chan; ++c) {
                st.quant_step[c] = static_cast<uint8_t>(br.get(4));
                recompute |= 1u << c;
            }
            bi.changed |= kParamQuantStep;
        }
        for (unsigned c = st.rh.min_chan; c <= st.rh.max_chan; ++c) {
            if (br.get_bit()) {
                recompute |= 1u << c;
                bi.channels_changed |= static_cast<uint16_t>(1u << c);
                if (!channel_params(c))
                    return false;
            }
        }
        for (unsigned c = 0; c <= st.rh.max_chan; ++c) {
            if (!(recompute & (1u << c)))
                continue;
            ChannelParams& cp = st.ch[c];
            if (cp.codebook > 0 && cp.huff_lsbs < st.quant_step[c])
                return fail(Issue::HuffLsbsInvalid);
            cp.sign_huff_offset = compute_sign_huff_offset(cp, st.quant_step[c]);
        }
        return !br.overrun() || fail(Issue::SegmentOverrun);
    }

    bool block_data(unsigned blockpos) {
        const MatrixParams& m = st.matrix;
        for (unsigned i = 0; i < st.blocksize; ++i) {
            const unsigned pos = blockpos + i;
            bypass[pos].fill(0);
            for (unsigned k = 0; k < m.count; ++k)
                if (m.bypass_bits[k])
                    bypass[pos][k] = static_cast<uint8_t>(br.get(m.bypass_bits[k]));
            for (unsigned c = st.rh.min_chan; c <= st.rh.max_chan; ++c) {
                const ChannelParams& cp = st.ch[c];
                const unsigned q = st.quant_step[c];
                const int lsb_bits = static_cast<int>(cp.huff_lsbs) - static_cast<int>(q);
                int64_t v = 0;
                if (cp.codebook > 0) {
                    const int sym = huffman_decode(br, cp.codebook);
                    if (sym < 0)
                        return fail(br.left() == 0 ? Issue::SegmentOverrun : Issue::HuffmanInvalidCode);
                    v = sym;
                }
                if (lsb_bits > 0)
                    v = v * (int64_t{1} << lsb_bits) + br.get(static_cast<unsigned>(lsb_bits));
                v += cp.sign_huff_offset;
                v *= int64_t{1} << q;
                buf[pos][c] = wrap32(v);
            }
            if (br.overrun())
                return fail(Issue::SegmentOverrun);
        }
        return true;
    }

    Status run(BlockHook* hook) {
        unsigned blockpos = 0;
        bool last = false;
        while (!last) {
            BlockInfo bi;
            bi.bit_offset = br.pos();
            if (br.get_bit()) {
                bi.has_header = true;
                if (br.get_bit()) {
                    if (!restart_header())
                        return Status::BadDirectory;
                    bi.has_restart = true;
                }
                if (!st.restart_seen) {
                    fail(Issue::NoRestartYet);
                    return Status::BadDirectory;
                }
                if (!block_header(bi))
                    return Status::BadDirectory;
            }
            if (!st.restart_seen) {
                fail(Issue::NoRestartYet);
                return Status::BadDirectory;
            }
            // S1 2.5: a segment starts with a restart block iff its access unit
            // has a major sync; restart headers appear nowhere else.
            if (info.blocks.empty()) {
                if (ctx.major_sync && !bi.has_restart)
                    info.add(Issue::RestartMissingAtMajorSync);
                if (!ctx.major_sync && bi.has_restart)
                    info.add(Issue::RestartOutsideMajorSync);
            } else if (bi.has_restart) {
                info.add(Issue::RestartOutsideMajorSync);
            }

            std::size_t expected_end = 0;
            if (st.rh.error_protect) {
                expected_end = br.pos();
                expected_end += br.get(16);
            }
            if (blockpos + st.blocksize > ctx.access_unit_samples) {
                fail(Issue::TooManySamples);
                return Status::BadDirectory;
            }
            const std::size_t data_start = br.pos();
            if (!block_data(blockpos))
                return Status::BadDirectory;
            bi.data_bits = br.pos() - data_start;
            bi.blocksize = st.blocksize;
            if (hook)
                hook->on_block(st, buf, bypass, blockpos, st.blocksize);
            blockpos += st.blocksize;
            if (st.rh.error_protect) {
                if (br.pos() != expected_end) {
                    fail(Issue::BlockDataLengthMismatch);
                    return Status::BadDirectory;
                }
                br.get(8); // block_header_CRC: coverage not publicly documented; not verified
            }
            info.blocks.push_back(bi);
            last = br.get_bit();
            if (br.overrun()) {
                fail(Issue::SegmentOverrun);
                return Status::BadDirectory;
            }
        }
        const unsigned max_blocks = st.rh.sync_word == kRestartSync31EA ? 4u : 2u;
        if (info.blocks.size() > max_blocks)
            info.add(Issue::TooManyBlocks);

        // Pad to a 16-bit boundary (S1 substream_segment()).
        const std::size_t pad = (16 - br.pos() % 16) % 16;
        if (br.get(static_cast<unsigned>(pad)) != 0)
            info.add(Issue::PaddingNonZero);
        info.samples = blockpos;

        // Terminator in the final access unit (S1 4.6.1-4.6.5).
        if (br.left() >= 32 && br.peek(18) == 0x348D3) {
            br.get(18);
            info.terminator = true;
            info.zero_samples_indicated = br.get_bit();
            const unsigned v = br.get(13);
            if (info.zero_samples_indicated) {
                info.zero_samples = static_cast<uint16_t>(v);
            } else if (v != 0x1234) {
                fail(Issue::TerminatorInvalid);
                return Status::BadDirectory;
            }
        }
        info.bits_used = br.pos();
        if (br.left() != 0) {
            fail(Issue::SegmentLengthMismatch);
            return Status::BadDirectory;
        }
        if (info.samples != ctx.access_unit_samples)
            info.add(Issue::SamplesMismatch);
        info.parsed = true;
        return Status::Ok;
    }
};

} // namespace

Status parse_segment(std::span<const uint8_t> segment, const SegmentContext& ctx, SubstreamState& st,
                     SampleBuffer& buf, BypassBuffer& bypass, SegmentInfo& info, BlockHook* hook) {
    info = SegmentInfo{};
    if (ctx.access_unit_samples == 0 || ctx.access_unit_samples > kMaxAccessUnitSamples)
        return Status::InvalidArgument;
    Parser p{BitReader(segment), segment, ctx, st, buf, bypass, info};
    return p.run(hook);
}

} // namespace thd::mlp
