#pragma once

#include <cstdint>
#include <span>

namespace thd { class BitWriter; }
namespace thd::enc {

struct Coding {
    unsigned book = 0, lsbs = 24;
    int offset = 0;
    bool operator==(const Coding&) const = default;
};

struct ResidualChoice {
    Coding coding;
    unsigned bits = UINT32_MAX; // payload only
    unsigned changes = 0;
};

unsigned trailing_zeroes(std::span<const int32_t> samples);
unsigned channel_bits(Coding old, Coding code, unsigned fir_bits);
ResidualChoice choose_residual(std::span<const int32_t> residual, unsigned q, Coding old, unsigned fir_bits);
bool put_residual(BitWriter& writer, int32_t value, unsigned q, Coding coding);
} // namespace thd::enc
