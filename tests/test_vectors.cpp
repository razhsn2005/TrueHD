// Structural verification of independently produced TrueHD streams: every
// access unit must frame, and every check word defined by S1 must verify.
// This is the empirical confirmation of the CRC/parity definitions.
#include <cstdio>

#include "stream.hpp"
#include "thd_test.hpp"
#include "vectors.hpp"

using namespace thd;

namespace {
struct ScanResult {
    SplitterStats stats;
    std::vector<AccessUnitInfo> units;
    uint64_t first_offset = 0;
    uint64_t extra_present = 0, extra_padding = 0, extra_parity_ok = 0;
};

ScanResult scan(const std::vector<unsigned char>& data, std::size_t chunk) {
    ScanResult r;
    AccessUnitSplitter sp;
    AccessUnit u;
    for (std::size_t off = 0; off < data.size(); off += chunk) {
        const std::size_t n = std::min(chunk, data.size() - off);
        sp.push(std::span(data.data() + off, n));
        while (sp.next(u) == Status::Ok) {
            if (r.units.empty())
                r.first_offset = u.stream_offset;
            r.units.push_back(u.info);
        }
    }
    sp.finish();
    while (sp.next(u) == Status::Ok)
        r.units.push_back(u.info);
    for (const auto& i : r.units) {
        if (i.extra.present) {
            ++r.extra_present;
            if (i.extra.padding_only)
                ++r.extra_padding;
            else if (i.extra.length_nibble_ok && i.extra.length_fits && i.extra.parity_ok())
                ++r.extra_parity_ok;
        }
    }
    r.stats = sp.stats();
    return r;
}
} // namespace

TEST_CASE("vectors", "fba_streams_frame_and_verify") {
    int found = 0;
    for (const auto& v : thdtest::kTrueHdVectors) {
        std::vector<unsigned char> data;
        if (!thdtest::read_file(thdtest::vector_path(v.file), data)) {
            std::printf("  (missing %s)\n", v.file);
            continue;
        }
        ++found;
        const ScanResult r = scan(data, data.size());
        const auto& s = r.stats;
        std::printf("  %-28s units=%llu major=%llu skipped=%llu resyncs=%llu check_fail=%llu tail=%llu "
                    "extra=%llu (padding %llu, framed+parity ok %llu)\n",
                    v.file, static_cast<unsigned long long>(s.units), static_cast<unsigned long long>(s.major_syncs),
                    static_cast<unsigned long long>(s.bytes_skipped), static_cast<unsigned long long>(s.resyncs),
                    static_cast<unsigned long long>(s.check_failures), static_cast<unsigned long long>(s.truncated_tail_bytes),
                    static_cast<unsigned long long>(r.extra_present), static_cast<unsigned long long>(r.extra_padding),
                    static_cast<unsigned long long>(r.extra_parity_ok));
        CHECK(s.units > 0);
        // Bytes may only be skipped before the first major sync (a capture that
        // starts mid-stream cannot be decoded before a restart point, S1 2.4).
        CHECK_EQ(s.bytes_skipped, r.first_offset);
        CHECK_EQ(s.resyncs, 0u);
        CHECK_EQ(s.check_failures, 0u);
        CHECK(s.major_syncs > 0);
        REQUIRE(!r.units.empty());
        CHECK(r.units.front().is_major_sync);
        CHECK_EQ(sampling_rate_hz(r.units.front().major.format_info.audio_sampling_frequency), v.sample_rate);
        CHECK_EQ(r.units.front().major.has_16ch_presentation(), v.atmos);
        // Every byte is accounted for: units + truncated tail == file size.
        uint64_t total = 0;
        for (const auto& i : r.units)
            total += i.length_bytes;
        CHECK_EQ(s.bytes_skipped + total + s.truncated_tail_bytes, data.size());
        // Directory consistency with S1 4.5.2: restart_nonexistent == !major sync.
        for (const auto& i : r.units)
            for (unsigned k = 0; k < i.substreams; ++k)
                CHECK_EQ(i.dir[k].restart_nonexistent, !i.is_major_sync);
    }
    if (!found)
        SKIP("no vectors in " THD_VECTOR_DIR " (run tools/scripts/fetch_vectors.sh)");
}

TEST_CASE("vectors", "chunked_streaming_matches_whole_file") {
    std::vector<unsigned char> data;
    if (!thdtest::read_file(thdtest::vector_path("atmos.thd"), data))
        SKIP("atmos.thd missing");
    const ScanResult whole = scan(data, data.size());
    for (std::size_t chunk : {1u, 7u, 100u, 4096u}) {
        const ScanResult part = scan(data, chunk);
        CHECK_EQ(part.units.size(), whole.units.size());
        CHECK_EQ(part.stats.bytes_skipped, whole.stats.bytes_skipped);
        CHECK_EQ(part.stats.check_failures, whole.stats.check_failures);
    }
}

TEST_CASE("vectors", "corrupted_stream_resyncs_at_next_major_sync") {
    std::vector<unsigned char> data;
    if (!thdtest::read_file(thdtest::vector_path("truehd_5.1.raw"), data))
        SKIP("truehd_5.1.raw missing");
    const ScanResult clean = scan(data, data.size());
    REQUIRE(clean.stats.major_syncs >= 2);
    // Overwrite 64 bytes in the middle of the stream with garbage.
    auto bad = data;
    const std::size_t at = data.size() / 3;
    for (std::size_t i = 0; i < 64; ++i)
        bad[at + i] = static_cast<unsigned char>(0x5A ^ i);
    const ScanResult r = scan(bad, 1000);
    CHECK(r.stats.resyncs >= 1);
    CHECK(r.units.size() < clean.units.size());
    CHECK(r.units.size() + 140 > clean.units.size()); // at most ~128 units lost + damaged unit
    CHECK(r.stats.bytes_skipped > 0);
}

TEST_CASE("vectors", "fbb_stream_reported_out_of_scope") {
    std::vector<unsigned char> data;
    if (!thdtest::read_file(thdtest::vector_path("luckynight-partial.mlp"), data))
        SKIP("luckynight-partial.mlp missing");
    const ScanResult r = scan(data, data.size());
    // FBB (DVD-Audio) syntax is not described by S1 and is out of scope.
    CHECK_EQ(r.units.size(), 0u);
}

TEST_CASE("vectors", "truncation_never_crashes") {
    std::vector<unsigned char> data;
    if (!thdtest::read_file(thdtest::vector_path("atmos.thd"), data))
        SKIP("atmos.thd missing");
    for (std::size_t n = 0; n < 4096 && n < data.size(); n += 3) {
        std::vector<unsigned char> part(data.begin(), data.begin() + static_cast<std::ptrdiff_t>(n));
        const ScanResult r = scan(part, part.size() ? part.size() : 1);
        uint64_t total = 0;
        for (const auto& i : r.units)
            total += i.length_bytes;
        CHECK_EQ(total + r.stats.truncated_tail_bytes + r.stats.bytes_skipped, n);
    }
}
