#include "matroska_demux.hpp"
#include "thd_test.hpp"
#include <algorithm>
#include <string_view>

namespace {
using B = std::vector<uint8_t>;
B operator+(B a, const B& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}
B id(uint32_t n) {
    B b;
    do {
        b.insert(b.begin(), static_cast<uint8_t>(n));
        n >>= 8;
    } while (n);
    return b;
}
B element(uint32_t tag, const B& body) {
    const auto size = static_cast<uint32_t>(body.size());
    return id(tag) + id(size | (size < 127 ? 128 : 16384)) + body;
}
B str(uint32_t tag, std::string_view value) {
    return element(tag, B(value.begin(), value.end()));
}
B track(uint8_t num, const B& extra = {}, const char* codec = "A_TRUEHD", uint8_t type = 2) {
    return element(0xae, element(0xd7, {num}) + element(0x83, {type}) + str(0x86, codec) + extra);
}
B block(uint8_t num, uint8_t flags, const B& frames, uint8_t tag = 0xa3) {
    return element(tag, id(num < 127 ? 128 + num : 16384 + num) + B{0,0,flags} + frames);
}
constexpr uint32_t segment = 0x18538067, cluster = 0x1f43b675, tracks = 0x1654ae6b;
const B header = element(0x1a45dfa3, str(0x4282, "matroska"));
const B prefix = header + id(segment) + B{255};
const B start = prefix + element(tracks, track(1)) + id(cluster) + B{255};

void check(const B& bytes, const B& expected, uint64_t requested = 0) {
    for (auto n : {bytes.size(), size_t{1}, size_t{7}}) {
        matroska::Demux d(requested);
        B out;
        for (size_t p = 0; p < bytes.size(); p += n)
            REQUIRE(d.push(matroska::Bytes(bytes).subspan(p, std::min(n, bytes.size() - p)), out));
        REQUIRE(d.finish());
        CHECK(out == expected);
    }
}
void reject(const B& bytes, uint64_t requested = 0) {
    matroska::Demux d(requested);
    B out;
    CHECK(!d.push(bytes, out) || !d.finish());
    CHECK(!d.error().empty());
    CHECK(out.empty());
}
} // namespace

TEST_CASE("mka", "laces_and_unknown_sizes") {
    const B xiph(520, 0xab), ebml(17, 0x23);
    // Five frames of sizes 3,5,3,3,3. Encode -2 as a two-byte delta.
    const auto body = block(1, 0, {1}) + block(1, 2, B{1,255,255,5} + xiph) +
                      block(1, 4, {1,2,3,4,5}) + block(1, 6, B{4,131,193,0x5f,0xfd,191} + ebml);
    const auto expected = B{1} + xiph + B{2,3,4,5} + ebml;
    check(start + body, expected);
    check(header + element(segment, element(tracks, track(1)) + element(cluster, body)), expected);
    check(start + body + element(cluster, block(1,0,{6})), expected + B{6});
}

TEST_CASE("mka", "empty_track") {
    const auto entries = element(tracks, track(1));
    const auto timestamp = element(0xe7, {0});
    for (const auto& body : {entries, entries + element(cluster, timestamp),
                             entries + id(cluster) + B{255} + timestamp}) {
        check(header + element(segment, body), {});
        check(prefix + body, {});
    }
}

TEST_CASE("mka", "unknown_cluster_boundaries") {
    constexpr uint32_t custom = 0x12345678;
    const auto skipped = element(custom, block(1,0,{9}));
    check(start + skipped, {});
    check(start + skipped + block(1,0,{1}), {1});
    check(start + skipped + element(cluster, block(1,0,{2})), {2});
    reject(start + id(custom) + B{255});
    reject(prefix + element(tracks, track(1)) + id(custom) + B{255});
    reject(start + element(segment, {}));
    reject(start + header);
}

TEST_CASE("mka", "selection_and_groups") {
    const auto enc = element(0x6d80, {});
    const auto entries = track(1, {}, "V_TEST", 1) + track(2, enc, "A_OTHER") +
                         track(3, element(0xb9, {0})) + track(4) + track(200);
    const auto group = element(0xa0, element(0xfb,{1}) + block(4,0,{4},0xa1) + element(0x75a2,{0}));
    const auto file = prefix + element(tracks, entries) + element(0xec, B(1024)) +
                      element(cluster, element(0xbf,B(4)) + element(0x45aa,B(14)) +
                              block(1,0,B(500)) + block(2,0,{2}) + block(3,0,{3}) +
                              group + block(200,0,{9}) + block(4,0,{5}));
    check(file, {4,5});
    check(file, {9}, 200);
    check(file, {3}, 3);
    reject(file, 2);
    reject(file, 6);
    reject(prefix + element(tracks, track(1,enc)));
}

TEST_CASE("mka", "metadata_and_widths") {
    const auto audio = element(0xe1, element(0xb5,{0x47,0x3b,0x80,0}) +
                               element(0x9f,{6}) + element(0x6264,{24}));
    const auto meta = element(0x1549a966, element(0x2ad7b1,{42})) +
                      element(tracks,track(1,audio + element(0x63a2,{1})));
    const auto doc = str(0x4282,"matroska");
    const auto narrow = element(0x1a45dfa3, doc + element(0x42f3,{1}));
    matroska::Demux d;
    B out;
    REQUIRE(d.push(narrow + id(segment) + B{255} + meta, out));
    REQUIRE(d.finish());
    const auto& t = d.selected();
    CHECK(t.rate == 48000 && t.channels == 6 && t.depth == 24 && t.codec_private);
    CHECK(d.timestamp_scale() == 42);
    reject(narrow + id(segment) + B{0x7f,255} + meta);
    reject(element(0x1a45dfa3, doc + element(0x42f2,{3})) + element(segment,meta));
    reject(prefix + element(tracks,track(0)));
}

TEST_CASE("mka", "bad_framing") {
    reject(element(0x1a45dfa3, str(0x4282,"webm")) + id(segment) + B{255} + element(tracks,track(1)));
    reject(prefix + element(tracks,track(1,{},"A_OTHER")));
    reject(prefix + element(cluster,{}));
    reject(B{0x1a,0x45});
    reject(start + B{0xa3,0x85,0x81,0,0,0});
    reject(start + element(0xa3,{0x81,0,0}));
    reject(start + block(1,4,{1,1,2,3}));
    reject(start + block(1,2,{1,255,255}));
    reject(start + block(1,6,{2,129,189,1,2,3}));
    reject(start + block(1,6,{1,140,1,2}));
    reject(start + block(1,2,{0,1}));
    reject(start + B{0xec,255});
    reject(header + element(segment,element(tracks,track(1))) + B{0});
    reject(header + element(segment, B{0xec,0x85,1}));
    for (auto bytes : {prefix + id(tracks), start + B{0xa3}}) {
        matroska::Demux d;
        B out;
        CHECK(!d.push(bytes + B{1,0,0,0,2,0,0,0,129}, out));
    }
}
