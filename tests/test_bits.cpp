#include <cstdint>
#include <vector>

#include "bits.hpp"
#include "thd_test.hpp"

using thd::BitReader;
using thd::BitWriter;

namespace {
struct Rng { // xorshift64*, deterministic
    uint64_t s = 0x9E3779B97F4A7C15ull;
    uint64_t next() { s ^= s >> 12; s ^= s << 25; s ^= s >> 27; return s * 2685821657736338717ull; }
};
}

TEST_CASE("bits", "msb_first_order") {
    const uint8_t d[] = {0xF8, 0x72, 0x6F, 0xBA};
    BitReader br(d);
    CHECK_EQ(br.get(4), 0xFu);
    CHECK_EQ(br.get(12), 0x872u);
    CHECK_EQ(br.get(16), 0x6FBAu);
    CHECK(!br.overrun());
    CHECK_EQ(br.left(), 0u);
}

TEST_CASE("bits", "read_32_bits_unaligned") {
    const uint8_t d[] = {0x0F, 0x87, 0x26, 0xFB, 0xA0};
    BitReader br(d);
    br.skip(4);
    CHECK_EQ(br.get(32), 0xF8726FBAu);
}

TEST_CASE("bits", "signed_fields") {
    BitWriter bw;
    bw.put_signed(9, -256);
    bw.put_signed(9, 255);
    bw.put_signed(7, -1);
    bw.put_signed(4, -8);
    CHECK(!bw.error());
    auto bytes = bw.finish();
    BitReader br(bytes);
    CHECK_EQ(br.get_signed(9), -256);
    CHECK_EQ(br.get_signed(9), 255);
    CHECK_EQ(br.get_signed(7), -1);
    CHECK_EQ(br.get_signed(4), -8);
}

TEST_CASE("bits", "random_roundtrip") {
    Rng rng;
    std::vector<std::pair<unsigned, uint32_t>> fields;
    BitWriter bw;
    for (int i = 0; i < 20000; ++i) {
        const unsigned n = static_cast<unsigned>(rng.next() % 33);
        uint32_t v = static_cast<uint32_t>(rng.next());
        if (n < 32)
            v &= (n ? ((1u << n) - 1) : 0u);
        fields.emplace_back(n, v);
        bw.put(n, v);
    }
    CHECK(!bw.error());
    const std::size_t bits = bw.bit_count();
    auto bytes = bw.finish();
    BitReader br(bytes);
    for (auto [n, v] : fields)
        CHECK_EQ(br.get(n), v);
    CHECK_EQ(br.pos(), bits);
    CHECK(!br.overrun());
}

TEST_CASE("bits", "overrun_is_latched_and_safe") {
    const uint8_t d[] = {0xAB};
    BitReader br(d);
    CHECK_EQ(br.get(4), 0xAu);
    CHECK_EQ(br.get(8), 0u); // only 4 bits left
    CHECK(br.overrun());
    CHECK_EQ(br.left(), 0u);
    CHECK_EQ(br.get(1), 0u);
    BitReader empty{std::span<const uint8_t>{}};
    CHECK_EQ(empty.get(32), 0u);
    CHECK(empty.overrun());
}

TEST_CASE("bits", "invalid_width_rejected") {
    const uint8_t d[8] = {};
    BitReader br(d);
    CHECK_EQ(br.get(33), 0u);
    CHECK(br.overrun());
    BitWriter bw;
    bw.put(4, 0x1F); // value wider than field
    CHECK(bw.error());
    BitWriter bw2;
    bw2.put_signed(4, 8);
    CHECK(bw2.error());
}

TEST_CASE("bits", "align_and_patch") {
    BitWriter bw;
    bw.put(3, 0x5);
    bw.align(16);
    CHECK_EQ(bw.bit_count(), 16u);
    bw.put(16, 0x0000);
    CHECK(bw.patch(16, 12, 0xABC));
    CHECK(!bw.patch(28, 8, 0)); // beyond written data
    auto bytes = bw.finish();
    BitReader br(bytes);
    CHECK_EQ(br.get(3), 0x5u);
    br.align(16);
    CHECK_EQ(br.pos(), 16u);
    CHECK_EQ(br.get(12), 0xABCu);
}
