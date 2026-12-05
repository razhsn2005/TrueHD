// CRC kernels: the table-driven implementations must equal the literal
// bit-serial algorithm of S1 4.6.7 for every polynomial and alignment.
#include <cstdint>
#include <vector>

#include "crc.h"
#include "thd_test.hpp"

namespace {
// Literal transcription of S1 4.6.7, generalised to (poly, width, init).
uint32_t s1_bit_serial(uint32_t poly, unsigned width, uint32_t init, const std::vector<uint8_t>& d,
                       std::size_t first_bit, std::size_t nbits) {
    uint32_t crc = init;
    for (std::size_t i = 0; i < nbits; ++i) {
        const std::size_t b = first_bit + i;
        const uint32_t bit = (d[b / 8] >> (7 - b % 8)) & 1u;
        crc = (crc << 1) + bit;
        if (crc & (1u << width))
            crc ^= poly;
    }
    return crc;
}
std::vector<uint8_t> pseudo_random(std::size_t n, uint32_t seed) {
    std::vector<uint8_t> v(n);
    for (auto& b : v) {
        seed = seed * 1664525u + 1013904223u;
        b = static_cast<uint8_t>(seed >> 24);
    }
    return v;
}
} // namespace

TEST_CASE("crc", "substream_crc8_matches_s1_algorithm") {
    for (std::size_t n : {0u, 1u, 2u, 7u, 64u, 1000u, 4093u}) {
        auto d = pseudo_random(n, static_cast<uint32_t>(n) + 1);
        CHECK_EQ(thd_crc8_substream(d.data(), d.size()), s1_bit_serial(0x163, 8, 0xA2, d, 0, n * 8));
    }
}

TEST_CASE("crc", "major_sync_crc16_matches_bit_serial") {
    for (std::size_t n : {0u, 1u, 26u, 58u, 300u}) {
        auto d = pseudo_random(n, static_cast<uint32_t>(n) + 7);
        CHECK_EQ(thd_crc16_major_sync(d.data(), d.size()), s1_bit_serial(0x1002D, 16, 0, d, 0, n * 8));
    }
}

TEST_CASE("crc", "restart_crc8_any_alignment") {
    auto d = pseudo_random(64, 99);
    for (std::size_t off = 0; off < 16; ++off)
        for (std::size_t len : {1u, 7u, 8u, 9u, 77u, 130u, 400u})
            CHECK_EQ(thd_crc8_restart_bits(d.data(), off, len), s1_bit_serial(0x11D, 8, 0, d, off, len));
}

TEST_CASE("crc", "remainder_property_detects_single_bit_errors") {
    auto d = pseudo_random(200, 5);
    const uint8_t ref = thd_crc8_substream(d.data(), d.size());
    int undetected = 0;
    for (std::size_t bit = 0; bit < d.size() * 8; ++bit) {
        d[bit / 8] ^= static_cast<uint8_t>(0x80u >> (bit % 8));
        if (thd_crc8_substream(d.data(), d.size()) == ref)
            ++undetected;
        d[bit / 8] ^= static_cast<uint8_t>(0x80u >> (bit % 8));
    }
    CHECK_EQ(undetected, 0);
}

TEST_CASE("crc", "parity_and_nibbles") {
    const uint8_t d[] = {0x12, 0x34, 0x56};
    CHECK_EQ(thd_xor_bytes(d, 3), 0x12u ^ 0x34u ^ 0x56u);
    CHECK_EQ(thd_xor_nibbles(d, 3), (0x1u ^ 0x2u ^ 0x3u ^ 0x4u ^ 0x5u ^ 0x6u));
}
