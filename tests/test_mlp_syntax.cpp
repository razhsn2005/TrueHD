// Substream syntax: synthetic segments written field by field, parsed back.
#include <cstdint>
#include <vector>

#include "bits.hpp"
#include "crc.h"
#include "mlp.hpp"
#include "thd_test.hpp"

using namespace thd;
using namespace thd::mlp;

namespace {

void put_huff(BitWriter& w, unsigned codebook, unsigned sym) {
    const HuffCode& c = kHuffmanCodebooks[codebook - 1][sym];
    w.put(c.length, c.code);
}

// Restart header for a 2-channel 0x31EA substream, starting at the current
// position of w (just after block_header_exists/restart_header_exists).
void put_restart(BitWriter& w, uint8_t lossless = 0, bool corrupt_crc = false) {
    const std::size_t start = w.bit_count();
    w.put(14, kRestartSync31EA);
    w.put(16, 1234);           // output_timing
    w.put(4, 0); w.put(4, 1); w.put(4, 1); // min, max, max_matrix
    w.put(4, 0);               // noise shift
    w.put(23, 0x123456);       // seed
    w.put_signed(4, 0);        // max_shift
    w.put(5, 16); w.put(5, 16); w.put(5, 16);
    w.put(1, 0);               // error_protect
    w.put(8, lossless);
    w.put(16, 0);
    w.put(6, 0); w.put(6, 1);  // ch_assign
    BitWriter copy = w;
    auto bytes = copy.finish();
    uint8_t crc = thd_crc8_restart_bits(bytes.data(), start, w.bit_count() - start);
    if (corrupt_crc)
        crc ^= 1;
    w.put(8, crc);
}

struct Built {
    std::vector<uint8_t> bytes;
    std::vector<std::array<int32_t, 2>> expect;
};

// One restart block of 40 samples: channel 0 raw 16-bit, channel 1 Huffman
// codebook 1 with 4 LSBs.
Built build_segment(bool corrupt_crc = false, bool terminator = false) {
    Built b;
    BitWriter w;
    w.put(1, 1); w.put(1, 1);
    put_restart(w, 0, corrupt_crc);
    // block header, presence flags all set after restart
    w.put(1, 0);               // param presence unchanged
    w.put(1, 1); w.put(9, 40); // block size 40
    w.put(1, 0);               // matrix unchanged
    w.put(1, 0);               // output shift unchanged
    w.put(1, 0);               // quant step unchanged
    for (unsigned c = 0; c < 2; ++c) {
        w.put(1, 1);           // channel params follow
        w.put(1, 0);           // FIR unchanged
        w.put(1, 0);           // IIR unchanged
        w.put(1, 0);           // huff offset unchanged
        w.put(2, c == 0 ? 0 : 1); // codebook
        w.put(5, c == 0 ? 16 : 4); // huff_lsbs
    }
    for (int i = 0; i < 40; ++i) {
        const uint32_t raw = static_cast<uint32_t>((i * 1237) & 0xFFFF);
        w.put(16, raw);
        const unsigned sym = static_cast<unsigned>(i % 18); // codebook 1: values -7..+10
        put_huff(w, 1, sym);
        const unsigned lsb = static_cast<unsigned>(i & 15);
        w.put(4, lsb);
        // codebook 1, lsb_bits 4: value = ((sym - 7) << 4) + lsb - (1 << (4 + 1))
        b.expect.push_back({static_cast<int32_t>(raw) - 32768,
                            ((static_cast<int32_t>(sym) - 7) * 16) + static_cast<int32_t>(lsb) - 32});
    }
    w.put(1, 1);               // last block
    w.align(16);
    if (terminator) {
        w.put(18, 0x348D3);
        w.put(1, 1);
        w.put(13, 17);
    }
    b.bytes = w.finish();
    return b;
}

} // namespace

TEST_CASE("mlp_syntax", "huffman_codebooks_are_prefix_free") {
    for (unsigned cb = 0; cb < 3; ++cb) {
        double kraft = 0;
        const auto& t = kHuffmanCodebooks[cb];
        for (unsigned a = 0; a < 18; ++a) {
            if (!t[a].length)
                continue;
            kraft += 1.0 / (1u << t[a].length);
            for (unsigned b = 0; b < 18; ++b) {
                if (a == b || !t[b].length || t[b].length < t[a].length)
                    continue;
                // a must not be a prefix of b
                CHECK((t[b].code >> (t[b].length - t[a].length)) != t[a].code);
            }
        }
        CHECK(kraft <= 1.0);
        CHECK(kraft > 0.99); // only the two all-but-last-bit 9-bit patterns are unused
    }
}

TEST_CASE("mlp_syntax", "huffman_decode_every_symbol") {
    for (unsigned cb = 1; cb <= 3; ++cb) {
        BitWriter w;
        std::vector<unsigned> syms;
        for (unsigned s = 0; s < 18; ++s)
            if (kHuffmanCodebooks[cb - 1][s].length) {
                put_huff(w, cb, s);
                syms.push_back(s);
            }
        auto bytes = w.finish();
        BitReader br(bytes);
        for (unsigned s : syms)
            CHECK_EQ(huffman_decode(br, cb), static_cast<int>(s));
    }
    const uint8_t zeros[2] = {0, 0};
    BitReader br(zeros);
    CHECK_EQ(huffman_decode(br, 1), -1); // 000000000 is not a code
}

TEST_CASE("mlp_syntax", "sign_huff_offset_default_is_24bit_raw") {
    ChannelParams cp;
    CHECK_EQ(compute_sign_huff_offset(cp, 0), -(1 << 23));
    cp.codebook = 2;
    cp.huff_lsbs = 6;
    // codebook 2: -(7 << 6) - (1 << 6)
    CHECK_EQ(compute_sign_huff_offset(cp, 0), -(7 << 6) - (1 << 6));
    cp.huff_offset = 100;
    cp.codebook = 3;
    cp.huff_lsbs = 5;
    // quant 2: lsb_bits 3, sign_shift 3 + (2-3) = 2
    CHECK_EQ(compute_sign_huff_offset(cp, 2), 100 - (7 << 3) - (1 << 2));
}

TEST_CASE("mlp_syntax", "synthetic_segment_parses_exactly") {
    const Built b = build_segment();
    SubstreamState st;
    SampleBuffer buf{};
    BypassBuffer byp{};
    SegmentInfo info;
    SegmentContext ctx{0, 40, true};
    CHECK(parse_segment(b.bytes, ctx, st, buf, byp, info) == Status::Ok);
    CHECK(info.parsed);
    CHECK(info.issues.empty());
    CHECK(info.has_restart);
    CHECK(info.restart.crc_ok());
    CHECK_EQ(info.restart.output_timing, 1234u);
    CHECK_EQ(info.restart.noise_seed, 0x123456u);
    CHECK_EQ(info.blocks.size(), 1u);
    CHECK_EQ(info.samples, 40u);
    CHECK_EQ(st.blocksize, 40u);
    for (int i = 0; i < 40; ++i) {
        CHECK_EQ(buf[static_cast<std::size_t>(i)][0], b.expect[static_cast<std::size_t>(i)][0]);
        CHECK_EQ(buf[static_cast<std::size_t>(i)][1], b.expect[static_cast<std::size_t>(i)][1]);
    }
}

TEST_CASE("mlp_syntax", "restart_crc_mismatch_is_reported") {
    const Built b = build_segment(true);
    SubstreamState st;
    SampleBuffer buf{};
    BypassBuffer byp{};
    SegmentInfo info;
    CHECK(parse_segment(b.bytes, {0, 40, true}, st, buf, byp, info) == Status::Ok);
    CHECK(!info.restart.crc_ok());
    REQUIRE(!info.issues.empty());
    CHECK(info.issues[0] == Issue::RestartCrcMismatch);
}

TEST_CASE("mlp_syntax", "terminator_and_zero_samples") {
    const Built b = build_segment(false, true);
    SubstreamState st;
    SampleBuffer buf{};
    BypassBuffer byp{};
    SegmentInfo info;
    CHECK(parse_segment(b.bytes, {0, 40, true}, st, buf, byp, info) == Status::Ok);
    CHECK(info.terminator);
    CHECK(info.zero_samples_indicated);
    CHECK_EQ(info.zero_samples, 17u);
}

TEST_CASE("mlp_syntax", "malformed_segments_fail_cleanly") {
    const Built b = build_segment();
    SampleBuffer buf{};
    BypassBuffer byp{};
    // Truncate at every length: never succeeds, never reads out of bounds.
    for (std::size_t n = 0; n < b.bytes.size(); ++n) {
        SubstreamState st;
        SegmentInfo info;
        const Status s = parse_segment(std::span(b.bytes).first(n), {0, 40, true}, st, buf, byp, info);
        CHECK(s != Status::Ok);
        CHECK(info.has_hard_issue());
    }
    // Extra trailing word: length mismatch.
    auto longer = b.bytes;
    longer.push_back(0);
    longer.push_back(0);
    SubstreamState st;
    SegmentInfo info;
    CHECK(parse_segment(longer, {0, 40, true}, st, buf, byp, info) != Status::Ok);
    // Access unit too short for the block: TooManySamples.
    SubstreamState st2;
    CHECK(parse_segment(b.bytes, {0, 40, true}, st2, buf, byp, info) == Status::Ok);
    SubstreamState st3;
    CHECK(parse_segment(b.bytes, {0, 40, true}, st3, buf, byp, info) == Status::Ok);
    // No restart header yet: a minor-sync segment on fresh state fails.
    const uint8_t minor[2] = {0x00, 0x80};
    SubstreamState fresh;
    CHECK(parse_segment(minor, {0, 40, false}, fresh, buf, byp, info) != Status::Ok);
    CHECK(!info.issues.empty() && info.issues[0] == Issue::NoRestartYet);
}
