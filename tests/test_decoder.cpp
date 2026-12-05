// Reconstruction: lossless_check values written by independent encoders,
// presentation selection, streaming equivalence, corruption handling.
#include <cstdio>
#include <string>

#include "decoder.hpp"
#include "thd_test.hpp"
#include "vectors.hpp"

using namespace thd;

namespace {
struct Decoded {
    std::vector<int32_t> pcm;
    unsigned channels = 0;
    std::vector<ChannelLabel> labels;
    DecoderStats stats;
    unsigned substreams = 0;
};

Decoded decode(const std::vector<unsigned char>& data, PresentationChoice pc, std::size_t chunk = 1 << 16) {
    Decoded d;
    Decoder dec({pc});
    DecodedFrame fr;
    auto drain = [&] {
        while (dec.next(fr) == Status::Ok) {
            if (!d.channels) {
                d.channels = fr.channels;
                d.labels = fr.labels;
            }
            d.pcm.insert(d.pcm.end(), fr.pcm.begin(), fr.pcm.end());
        }
    };
    for (std::size_t off = 0; off < data.size(); off += chunk) {
        dec.push(std::span(data.data() + off, std::min(chunk, data.size() - off)));
        drain();
    }
    dec.finish();
    drain();
    d.stats = dec.stats();
    if (dec.first_major())
        d.substreams = dec.first_major()->substreams;
    return d;
}
} // namespace

TEST_CASE("decoder", "lossless_check_on_all_independent_vectors") {
    int found = 0;
    uint64_t total_compared = 0;
    thdtest::for_each_vector([&](const thdtest::VectorInfo& v) {
        std::vector<unsigned char> data;
        if (!thdtest::read_file(thdtest::vector_path(v.file), data))
            return;
        ++found;
        const Decoded d = decode(data, PresentationChoice::Best);
        std::printf("  %-28s", v.file);
        for (unsigned i = 0; i < d.substreams; ++i) {
            const auto& ls = d.stats.lossless[i];
            std::printf("  ss%u %llu/%llu", i, static_cast<unsigned long long>(ls.passed),
                        static_cast<unsigned long long>(ls.compared));
            CHECK_EQ(ls.failed, 0u);
            total_compared += ls.compared;
        }
        std::printf("  concealed=%llu\n", static_cast<unsigned long long>(d.stats.concealed_frames));
        CHECK_EQ(d.stats.concealed_frames, 0u);
    });
    if (!found)
        SKIP("no vectors present");
    std::printf("  total lossless_check intervals verified: %llu\n", static_cast<unsigned long long>(total_compared));
    CHECK(total_compared > 0);
}

TEST_CASE("decoder", "atmos_16ch_lfe_equals_8ch_lfe") {
    // Internal consistency only: the 16-ch presentation of atmos.thd carries
    // the LFE unrendered, so it must equal the 7.1 presentation's LFE. This
    // does not verify the 16-ch matrices (no independent oracle available).
    std::vector<unsigned char> data;
    if (!thdtest::read_file(thdtest::vector_path("atmos.thd"), data))
        SKIP("atmos.thd missing");
    const Decoded a16 = decode(data, PresentationChoice::Ch16);
    const Decoded a8 = decode(data, PresentationChoice::Ch8);
    REQUIRE(a16.channels == 12 && a8.channels == 8);
    REQUIRE(a16.labels[0].kind == ChannelKind::LFE && a8.labels[3].kind == ChannelKind::LFE);
    const std::size_t n = a16.pcm.size() / 12;
    REQUIRE(n == a8.pcm.size() / 8 && n == 5120);
    std::size_t diff = 0;
    for (std::size_t i = 0; i < n; ++i)
        diff += a16.pcm[i * 12] != a8.pcm[i * 8 + 3];
    CHECK_EQ(diff, 0u);
}

TEST_CASE("decoder", "presentation_selection") {
    std::vector<unsigned char> data;
    if (!thdtest::read_file(thdtest::vector_path("atmos.thd"), data))
        SKIP("atmos.thd missing");
    CHECK_EQ(decode(data, PresentationChoice::Ch2).channels, 2u);
    CHECK_EQ(decode(data, PresentationChoice::Ch6).channels, 6u);
    CHECK_EQ(decode(data, PresentationChoice::Ch8).channels, 8u);
    CHECK_EQ(decode(data, PresentationChoice::Best8).channels, 8u);
    CHECK_EQ(decode(data, PresentationChoice::Best).channels, 12u);
    CHECK_EQ(decode(data, PresentationChoice::Ch16).channels, 12u);
}

TEST_CASE("decoder", "chunked_decode_equals_whole") {
    std::vector<unsigned char> data;
    if (!thdtest::read_file(thdtest::vector_path("truehd_5.1.raw"), data))
        SKIP("truehd_5.1.raw missing");
    const Decoded whole = decode(data, PresentationChoice::Best8);
    for (std::size_t chunk : {1u, 333u, 7000u}) {
        const Decoded part = decode(data, PresentationChoice::Best8, chunk);
        CHECK(part.pcm == whole.pcm);
    }
}

TEST_CASE("decoder", "corruption_conceals_and_recovers") {
    std::vector<unsigned char> data;
    if (!thdtest::read_file(thdtest::vector_path("truehd_5.1.raw"), data))
        SKIP("truehd_5.1.raw missing");
    const Decoded clean = decode(data, PresentationChoice::Best8);
    uint32_t seed = 99;
    auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return seed >> 8; };
    for (int iter = 0; iter < 40; ++iter) {
        auto bad = data;
        for (int k = 0; k < 3; ++k) {
            const std::size_t bit = rnd() % (bad.size() * 8);
            bad[bit / 8] ^= static_cast<unsigned char>(1u << (bit % 8));
        }
        const Decoded d = decode(bad, PresentationChoice::Best8, 4096);
        // Damage costs at most a restart interval (16 units) per flip plus
        // resync losses; the stream must keep decoding afterwards.
        CHECK(d.channels == 6);
        CHECK(d.pcm.size() + 6u * 40u * 3u * 200u >= clean.pcm.size());
    }
}

TEST_CASE("decoder", "final_interval_is_reported_unverified") {
    // The audio after the last restart header is never covered by a
    // lossless_check. The report must say so, sized exactly: units after the
    // last major sync, counted here independently from the framing layer.
    int found = 0;
    thdtest::for_each_vector([&](const thdtest::VectorInfo& v) {
        std::vector<unsigned char> data;
        if (!thdtest::read_file(thdtest::vector_path(v.file), data))
            return;
        ++found;
        AccessUnitSplitter sp;
        sp.push(data);
        sp.finish();
        AccessUnit u;
        uint64_t since_major = 0;
        while (sp.next(u) == Status::Ok)
            since_major = u.info.is_major_sync ? 1 : since_major + 1;
        Decoder d;
        d.push(data);
        d.finish();
        DecodedFrame f;
        while (d.next(f) == Status::Ok) {}
        const DecoderReport r = d.report();
        CHECK_EQ(r.tail_unverified_units, since_major);
        CHECK_EQ(r.tail_unverified_samples, since_major * 40u); // 48 kHz vectors, no terminator
        CHECK(r.tail_unverified_units > 0);
    });
    if (!found)
        SKIP("no vectors present");
}
