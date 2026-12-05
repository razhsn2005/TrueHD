// Complete structural parse of the independent vectors, presentation
// identification, and robustness against corrupted input.
#include <cstdio>
#include <string>

#include "parser.hpp"
#include "presentation.hpp"
#include "thd_test.hpp"
#include "vectors.hpp"

using namespace thd;

namespace {
struct Run {
    ParseStats stats;
    SplitterStats framing;
    MajorSyncInfo major{};
    bool have_major = false;
    bool mono = false;
    std::array<unsigned, 4> coded{};
};

Run parse_all(const std::vector<unsigned char>& data, std::size_t chunk = 1 << 16) {
    Run r;
    StreamParser p;
    ParsedAccessUnit pu;
    auto drain = [&] {
        while (p.next(pu) == Status::Ok)
            for (unsigned i = 0; i < pu.au.info.substreams; ++i)
                if (pu.seg[i].has_restart)
                    r.coded[i] = pu.seg[i].restart.channels();
    };
    for (std::size_t off = 0; off < data.size(); off += chunk) {
        p.push(std::span(data.data() + off, std::min(chunk, data.size() - off)));
        drain();
    }
    p.finish();
    drain();
    r.stats = p.stats();
    r.framing = p.framing_stats();
    if (p.first_major()) {
        r.major = *p.first_major();
        r.have_major = true;
    }
    r.mono = p.first_substream0_mono();
    return r;
}

std::string labels(const std::vector<ChannelLabel>& v) {
    std::string s;
    for (auto& c : v)
        s += (s.empty() ? "" : " ") + to_string(c);
    return s;
}
} // namespace

TEST_CASE("parser", "independent_vectors_parse_completely") {
    int found = 0;
    for (const auto& v : thdtest::kTrueHdVectors) {
        std::vector<unsigned char> data;
        if (!thdtest::read_file(thdtest::vector_path(v.file), data))
            continue;
        ++found;
        const Run r = parse_all(data);
        const auto& s = r.stats;
        std::printf("  %-28s segments=%llu blocks=%llu restarts=%llu failed=%llu restart_crc_fail=%llu fifo_max=%zu "
                    "delay=%lld..%lld splices=%llu\n",
                    v.file, static_cast<unsigned long long>(s.segments), static_cast<unsigned long long>(s.blocks),
                    static_cast<unsigned long long>(s.restart_headers),
                    static_cast<unsigned long long>(s.segments_failed),
                    static_cast<unsigned long long>(s.restart_crc_failures), s.timing.max_fifo_bytes,
                    static_cast<long long>(s.timing.min_delay), static_cast<long long>(s.timing.max_delay),
                    static_cast<unsigned long long>(s.timing.output_timing_discontinuities));
        CHECK(s.segments > 0);
        CHECK_EQ(s.segments_failed, 0u);
        CHECK_EQ(s.restart_crc_failures, 0u);
        CHECK(s.restart_headers > 0);
        CHECK_EQ(s.restart_headers, s.major_syncs * r.major.substreams); // S1 2.5
        CHECK_EQ(s.major_interval_violations, 0u);
        CHECK_EQ(s.timing.negative_delay_units, 0u);
        CHECK_EQ(s.timing.output_timing_mismatch_substreams, 0u);
        CHECK(s.timing.max_fifo_bytes <= 120000u);
        CHECK_EQ(s.timing.rate_over_limit, 0u);
        for (unsigned i = 0; i < s.issue_counts.size(); ++i)
            if (mlp::is_hard(static_cast<mlp::Issue>(i)))
                CHECK_EQ(s.issue_counts[i], 0u);
    }
    if (!found)
        SKIP("no vectors present");
}

TEST_CASE("parser", "presentations_of_independent_vectors") {
    struct Expect {
        const char* file;
        const char* p2;
        const char* p6;
        const char* p8;
        const char* p16;
    };
    // Expected channel lists follow from S1 Tables 4-19 applied to the
    // signalled fields; the coded channel counts in the restart headers are
    // an independent consistency check (below), as is ffprobe (ffmpeg_diff).
    const Expect ex[] = {
        {"atmos.thd", "Lt Rt", "L R C LFE Ls Rs", "L R C LFE Ls Rs Lb Rb",
         "LFE Obj1 Obj2 Obj3 Obj4 Obj5 Obj6 Obj7 Obj8 Obj9 Obj10 Obj11"},
        {"ticket-1726-monocut.thd", "Mono Mono", "C", "C", nullptr},
    };
    int found = 0;
    for (const auto& e : ex) {
        std::vector<unsigned char> data;
        if (!thdtest::read_file(thdtest::vector_path(e.file), data))
            continue;
        ++found;
        const Run r = parse_all(data);
        REQUIRE(r.have_major);
        const auto pres = describe_presentations(r.major, r.mono);
        CHECK(labels(pres[0].channels) == e.p2);
        CHECK(labels(pres[1].channels) == e.p6);
        CHECK(labels(pres[2].channels) == e.p8);
        if (e.p16) {
            CHECK(pres[3].present);
            CHECK(pres[3].consistent);
            CHECK(labels(pres[3].channels) == e.p16);
        } else {
            CHECK(!pres[3].present);
        }
        for (const auto& pr : pres)
            if (pr.present && !pr.copy)
                CHECK_EQ(r.coded[pr.top_substream], pr.channels.size());
    }
    if (!found)
        SKIP("vectors missing");
}

TEST_CASE("parser", "chunked_parse_equals_whole") {
    std::vector<unsigned char> data;
    if (!thdtest::read_file(thdtest::vector_path("atmos.thd"), data))
        SKIP("atmos.thd missing");
    const Run whole = parse_all(data);
    for (std::size_t chunk : {1u, 13u, 999u}) {
        const Run part = parse_all(data, chunk);
        CHECK_EQ(part.stats.segments, whole.stats.segments);
        CHECK_EQ(part.stats.blocks, whole.stats.blocks);
        CHECK_EQ(part.stats.samples, whole.stats.samples);
    }
}

TEST_CASE("parser", "random_corruption_never_crashes") {
    std::vector<unsigned char> data;
    if (!thdtest::read_file(thdtest::vector_path("atmos.thd"), data))
        SKIP("atmos.thd missing");
    uint32_t seed = 12345;
    auto rnd = [&] { seed = seed * 1103515245u + 12345u; return seed >> 8; };
    uint64_t detected = 0;
    for (int iter = 0; iter < 300; ++iter) {
        auto bad = data;
        const int flips = 1 + static_cast<int>(rnd() % 8);
        for (int k = 0; k < flips; ++k) {
            const std::size_t bit = rnd() % (bad.size() * 8);
            bad[bit / 8] ^= static_cast<unsigned char>(1u << (bit % 8));
        }
        const Run r = parse_all(bad, 1 + rnd() % 5000);
        const uint64_t problems = r.stats.check_word_failures + r.stats.segments_failed + r.framing.resyncs +
                                  r.framing.bytes_skipped + r.stats.restart_crc_failures;
        if (problems)
            ++detected;
    }
    std::printf("  corrupted streams with detected damage: %llu / 300\n", static_cast<unsigned long long>(detected));
    CHECK(detected >= 295); // a flip can land in the inert tail of padding
}

TEST_CASE("parser", "garbage_input_yields_nothing") {
    std::vector<unsigned char> g(100000);
    uint32_t x = 7;
    for (auto& b : g) {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        b = static_cast<unsigned char>(x);
    }
    const Run r = parse_all(g, 777);
    CHECK_EQ(r.stats.units, 0u);
    CHECK_EQ(r.framing.bytes_skipped, g.size());
}
