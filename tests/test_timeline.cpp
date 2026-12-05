// Timeline, damage and error reporting; all-presentations decoding.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "crc.h"
#include "decoder.hpp"
#include "thd_test.hpp"
#include "vectors.hpp"

using namespace thd;

namespace {
struct Run {
    std::vector<int32_t> pcm;
    uint64_t samples = 0, gap_frames = 0, concealed = 0, discontinuities = 0;
    int64_t first_jump = 0;
    uint64_t flag_begin = UINT64_MAX, flag_end = 0; // sample range of gap/concealed frames
    DecoderReport report;
    unsigned channels = 0;
};

Run run(const std::vector<unsigned char>& data, DecoderOptions o = {}, std::size_t chunk = 4096) {
    Run r;
    Decoder d(o);
    DecodedFrame f;
    auto drain = [&] {
        while (d.next(f) == Status::Ok) {
            r.channels = f.channels;
            if (f.gap_fill || f.concealed) {
                r.flag_begin = std::min<uint64_t>(r.flag_begin, r.samples);
                r.flag_end = r.samples + f.samples;
            }
            r.pcm.insert(r.pcm.end(), f.pcm.begin(), f.pcm.end());
            r.samples += f.samples;
            r.gap_frames += f.gap_fill;
            r.concealed += f.concealed;
            if (f.discontinuity) {
                if (!r.discontinuities)
                    r.first_jump = f.discontinuity_samples;
                ++r.discontinuities;
            }
        }
    };
    for (std::size_t off = 0; off < data.size(); off += chunk) {
        d.push(std::span(data.data() + off, std::min(chunk, data.size() - off)));
        drain();
    }
    d.finish();
    drain();
    r.report = d.report();
    return r;
}

std::vector<unsigned char> load(const char* name) {
    std::vector<unsigned char> v;
    thdtest::read_file(thdtest::vector_path(name), v);
    return v;
}
} // namespace

TEST_CASE("timeline", "splice_is_reported_not_filled") {
    const auto data = load("spdifenc-branch-padding.thd");
    if (data.empty())
        SKIP("vector missing");
    const Run r = run(data);
    CHECK_EQ(r.discontinuities, 1u);
    CHECK_EQ(r.gap_frames, 0u);
    CHECK_EQ(r.samples, 40u * 40u);            // every unit, nothing invented
    CHECK(r.first_jump != 0);
    CHECK(r.report.outcome() == DecodeOutcome::Warnings);
    CHECK_EQ(r.report.lossless_failed, 0u);
}

TEST_CASE("timeline", "damage_gap_is_filled_and_measured") {
    const auto clean_data = load("truehd_5.1.raw");
    if (clean_data.empty())
        SKIP("vector missing");
    const Run clean = run(clean_data);
    auto bad = clean_data;
    const std::size_t at = bad.size() / 2;
    for (std::size_t i = 0; i < 2000; ++i)
        bad[at + i] ^= 0xA5;
    const Run filled = run(bad);
    CHECK(filled.gap_frames > 0);
    CHECK_EQ(filled.samples, clean.samples);   // timeline length preserved
    CHECK_EQ(filled.report.lossless_failed, 0u); // lost intervals are unverifiable, not failures
    CHECK(filled.report.lossless_unverifiable > 0);
    CHECK(filled.report.outcome() == DecodeOutcome::Concealed);
    // Outside the filled region the audio is identical, sample for sample,
    // to the clean decode (the timeline is aligned).
    REQUIRE(filled.flag_begin < filled.flag_end);
    const auto ch = static_cast<std::ptrdiff_t>(filled.channels);
    const auto b = static_cast<std::ptrdiff_t>(filled.flag_begin) * ch;
    const auto e = static_cast<std::ptrdiff_t>(filled.flag_end) * ch;
    CHECK(std::equal(filled.pcm.begin(), filled.pcm.begin() + b, clean.pcm.begin()));
    CHECK(std::equal(filled.pcm.begin() + e, filled.pcm.end(), clean.pcm.begin() + e));
    std::printf("  damage: %llu samples filled at output samples %llu..%llu; all other samples equal the clean decode\n",
                static_cast<unsigned long long>(filled.flag_end - filled.flag_begin),
                static_cast<unsigned long long>(filled.flag_begin), static_cast<unsigned long long>(filled.flag_end));

    DecoderOptions nofill;
    nofill.fill_gaps = false;
    const Run jumped = run(bad, nofill);
    CHECK_EQ(jumped.gap_frames, 0u);
    CHECK_EQ(jumped.discontinuities, 1u);
    CHECK_EQ(static_cast<int64_t>(jumped.samples) + jumped.first_jump, static_cast<int64_t>(clean.samples));
}

TEST_CASE("timeline", "truncated_input_is_reported") {
    auto data = load("truehd_5.1.raw");
    if (data.empty())
        SKIP("vector missing");
    data.resize(data.size() * 2 / 3 + 5);
    const Run r = run(data);
    CHECK(r.report.truncated_tail_bytes > 0);
    CHECK(r.report.outcome() == DecodeOutcome::Warnings);
    CHECK_EQ(r.report.lossless_failed, 0u);
}

TEST_CASE("timeline", "lossless_failure_is_reported") {
    // Change one residual bit inside a valid segment and repair the segment's
    // parity and CRC: framing stays valid, the audio changes, and the next
    // restart header's lossless_check must expose it.
    const auto data = load("truehd_5.1.raw");
    if (data.empty())
        SKIP("vector missing");
    AccessUnitSplitter sp;
    sp.push(data);
    sp.finish();
    AccessUnit u;
    std::size_t seg_off = 0, seg_len = 0;
    while (sp.next(u) == Status::Ok) {
        if (u.index == 5) { // a minor-sync unit early in a restart interval
            seg_off = static_cast<std::size_t>(u.stream_offset) + u.info.seg[0].offset;
            seg_len = u.info.seg[0].length;
            REQUIRE(u.info.seg[0].crc_present);
            break;
        }
    }
    REQUIRE(seg_len > 8);
    bool found = false;
    for (std::size_t bit = (seg_len - 3) * 8; bit > 16 && !found; --bit) {
        auto bad = data;
        bad[seg_off + bit / 8] ^= static_cast<unsigned char>(0x80u >> (bit % 8));
        bad[seg_off + seg_len] = static_cast<unsigned char>(thd_xor_bytes(&bad[seg_off], seg_len) ^ THD_PARITY_CONSTANT);
        bad[seg_off + seg_len + 1] = thd_crc8_substream(&bad[seg_off], seg_len);
        const Run r = run(bad, {}, 1 << 20);
        if (r.report.segments_failed == 0 && r.report.check_word_failures == 0 && r.report.lossless_failed > 0) {
            found = true;
            CHECK(r.report.outcome() == DecodeOutcome::LosslessFailure);
            CHECK_EQ(r.concealed, 0u);
        }
    }
    CHECK(found);
}

TEST_CASE("timeline", "all_presentations_single_pass_equal_individual") {
    for (const char* name : {"atmos.thd", "samples/eva.thd"}) {
        const auto data = load(name);
        if (data.empty())
            continue;
        Decoder all;
        all.push(data);
        all.finish();
        DecodedUnit u;
        std::array<std::vector<int32_t>, 4> pcm;
        std::array<std::vector<ChannelLabel>, 4> labels;
        uint64_t units = 0;
        while (all.next_unit(u) == Status::Ok) {
            ++units;
            for (unsigned k = 0; k < 4; ++k)
                if (u.present[k]) {
                    pcm[k].insert(pcm[k].end(), u.frames[k].pcm.begin(), u.frames[k].pcm.end());
                    labels[k] = u.frames[k].labels;
                }
        }
        CHECK_EQ(all.stats().units, units);               // each unit reconstructed once
        CHECK_EQ(all.parse_stats().units, units);
        const PresentationChoice choice[4] = {PresentationChoice::Ch2, PresentationChoice::Ch6,
                                              PresentationChoice::Ch8, PresentationChoice::Ch16};
        int compared = 0;
        for (unsigned k = 0; k < 4; ++k) {
            if (pcm[k].empty())
                continue;
            DecoderOptions o;
            o.presentation = choice[k];
            Decoder one(o);
            one.push(data);
            one.finish();
            DecodedFrame f;
            std::vector<int32_t> ref;
            std::vector<ChannelLabel> ref_labels;
            while (one.next(f) == Status::Ok) {
                ref.insert(ref.end(), f.pcm.begin(), f.pcm.end());
                ref_labels = f.labels;
            }
            CHECK(ref == pcm[k]);
            CHECK(ref_labels == labels[k]);
            ++compared;
        }
        std::printf("  %s: %d presentations from one pass, each equal to its individual decode\n", name, compared);
        CHECK(compared >= 3);
    }
}

TEST_CASE("timeline", "missing_presentation_is_unsupported") {
    const auto data = load("samples/ff7.thd");
    if (data.empty())
        SKIP("vector missing");
    DecoderOptions o;
    o.presentation = PresentationChoice::Ch16;
    Decoder d(o);
    d.push(data);
    d.finish();
    DecodedFrame f;
    CHECK(d.next(f) == Status::Unsupported);
    CHECK(d.report().presentation_missing);
}
