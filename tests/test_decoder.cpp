// Reconstruction: lossless_check values written by independent encoders,
// presentation selection, streaming equivalence, corruption handling.
#include <cstdio>
#include <string>

#include "bits.hpp"
#include "crc.h"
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

namespace {
// One restart block with default raw 24-bit residuals. An empty row count
// deliberately breaks the restart sync while leaving AU framing intact.
std::vector<uint8_t> segment(unsigned rows, unsigned time, unsigned first_channel) {
    BitWriter w;
    w.put(2, 3);
    w.put(14, rows ? mlp::kRestartSync31EA : 0);
    w.put(16, time);
    w.put(4, first_channel);
    w.put(4, 1);
    w.put(4, 1);
    w.pad(4 + 23 + 4);
    for (unsigned i = 0; i < 3; ++i)
        w.put(5, 24);
    w.pad(1 + 8 + 16); // no protection, zero XOR for even runs, reserved
    w.put(6, 0);
    w.put(6, 1);
    BitWriter copy = w;
    w.put(8, thd_crc8_restart_bits(copy.finish().data(), 2, w.bit_count() - 2));
    w.put(2, 1); // unchanged presence, explicit block size
    w.put(9, rows);
    w.pad(3 + 2 - first_channel); // unchanged matrix, shifts, quantization and channels
    for (unsigned i = 0; i < rows; ++i)
        for (unsigned c = first_channel; c < 2; ++c)
            w.put(24, 0x800001 + time + c);
    w.put_bit(true);
    w.align(16);
    return w.finish();
}

// Two substreams at 48 kHz. The 6-channel presentation either uses stream
// 1 alone or needs channel 0 from stream 0. The 8-channel slot is a copy.
void push_unit(Decoder& d, unsigned time, unsigned lower_rows, unsigned upper_rows, bool dependent,
               bool copy_needs_lower = false) {
    const auto lo = segment(lower_rows, time, 0);
    const auto hi = segment(upper_rows, time, dependent ? 1 : 0);
    BitWriter w;
    w.put(16, static_cast<unsigned>((36 + lo.size() + hi.size()) / 2));
    w.put(16, time);
    w.put(32, kFormatSyncFBA);
    FormatInfo format{};
    format.presentation_channel_assignment_6ch = 1;
    format.presentation_channel_assignment_8ch = 1;
    w.put(32, format.pack());
    w.put(16, kMajorSyncSignature);
    w.pad(32);
    w.put(16, 0x9234);
    w.put(8, 0x20);
    w.put(8, dependent ? 0x3C : (copy_needs_lower ? 0x38 : 0x28));
    w.pad(64);
    auto au = w.finish();
    const auto crc = thd_crc16_major_sync(au.data() + 4, 26);
    au.push_back(static_cast<uint8_t>(crc >> 8));
    au.push_back(static_cast<uint8_t>(crc));
    for (auto end : {lo.size(), lo.size() + hi.size()}) {
        au.push_back(static_cast<uint8_t>(end >> 9));
        au.push_back(static_cast<uint8_t>(end >> 1));
    }
    const unsigned parity = thd_xor_nibbles(au.data(), 4) ^ thd_xor_nibbles(au.data() + 32, 4);
    au[0] |= static_cast<uint8_t>((parity ^ 15) << 4);
    au.insert(au.end(), lo.begin(), lo.end());
    au.insert(au.end(), hi.begin(), hi.end());
    d.push(au);
}
} // namespace

TEST_CASE("decoder", "short_segment_preserves_prefix_and_silences_tail") {
    for (bool all : {false, true}) {
        Decoder d({PresentationChoice::Ch2});
        push_unit(d, 0, 40, 40, true);
        push_unit(d, 40, 16, 40, true);
        push_unit(d, 80, 40, 40, true);
        d.finish();
        DecodedUnit unit;
        DecodedFrame single;
        auto read = [&] { return all ? d.next_unit(unit) : d.next(single); };
        const auto& f = all ? unit.frames[0] : single;
        REQUIRE(read() == Status::Ok);
        REQUIRE(f.pcm.size() == 80 && f.pcm.back() != 0 && !f.concealed);
        REQUIRE(read() == Status::Ok);
        REQUIRE(f.pcm.size() == 80 && f.concealed && !f.gap_fill);
        for (unsigned i = 0; i < 80; ++i)
            CHECK_EQ(f.pcm[i], i < 32 ? 41 + int(i % 2) : 0);
        if (all) {
            REQUIRE(unit.frames[1].concealed && unit.frames[1].pcm.size() == 80);
            CHECK_EQ(unit.frames[1].pcm.back(), 0);
        }
        REQUIRE(read() == Status::Ok);
        CHECK(!f.concealed);
        CHECK_EQ(d.report().concealed_units, 1u);
        CHECK_EQ(d.report().gap_fills, 0u);
        CHECK_EQ(d.report().lossless_unverifiable, 2u);
        CHECK_EQ(d.report().lossless_failed, 0u);
    }
}

TEST_CASE("decoder", "sparse_mask_and_dependent_lossless_intervals") {
    for (bool dependent : {false, true}) {
        Decoder d({PresentationChoice::Ch6});
        push_unit(d, 0, 40, 40, dependent);
        push_unit(d, 40, 0, 40, dependent);
        push_unit(d, 80, 40, 40, dependent);
        push_unit(d, 120, 40, 0, dependent);
        d.finish();
        DecodedFrame f;
        REQUIRE(d.next(f) == Status::Ok && !f.concealed);
        REQUIRE(d.next(f) == Status::Ok && f.pcm.size() == 80);
        CHECK_EQ(f.concealed, dependent);
        for (auto v : f.pcm)
            CHECK_EQ(v == 0, dependent);
        REQUIRE(d.next(f) == Status::Ok && !f.concealed);
        const auto& checks = d.stats().lossless[1];
        CHECK_EQ(checks.unverifiable, dependent ? 2u : 1u);
        CHECK_EQ(checks.passed, dependent ? 1u : 2u);
        REQUIRE(d.next(f) == Status::Ok && f.concealed);
        for (auto v : f.pcm)
            CHECK_EQ(v, 0);
    }
}

TEST_CASE("decoder", "copy_mask_does_not_expand_source_dependencies") {
    Decoder d;
    push_unit(d, 0, 0, 40, false, true);
    d.finish();
    DecodedUnit u;
    REQUIRE(d.next_unit(u) == Status::Ok);
    REQUIRE(u.present[1] && u.present[2]);
    CHECK(!u.frames[1].concealed && u.frames[2].concealed);
}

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
