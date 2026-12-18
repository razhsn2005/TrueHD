#pragma once

#include "matrix.hpp"
#include "predictor.hpp"
#include "residual.hpp"

namespace thd::enc {

struct Channel {
    Fir fir;
    Coding coding;
    unsigned q = 0;
    bool operator==(const Channel&) const = default;
};
struct Parameters {
    unsigned size = 8;
    Lift lift = Lift::Identity;
    std::array<Channel, 2> ch{};
    bool operator==(const Parameters&) const = default;
};
struct Plan {
    Stereo residual{};
    std::array<Parameters, 4> blocks{};
    unsigned count = 0, bits = 0, changes = 0;
};
struct Unit {
    unsigned frames, depth;
    uint64_t index;
    uint8_t previous_check;
    bool final;
    unsigned padding;
    bool major() const { return index % 8 == 0; }
    unsigned literal_size() const {
        return frames * depth / 4 + (major() ? 56 : 10) + (final ? 4 : 0);
    }
};

unsigned header_bits(const Parameters& old, const Parameters& next, bool restart);
unsigned literal_peak(unsigned frames, unsigned depth);
void patch_peak(std::span<uint8_t> major_au, unsigned peak);
bool pack_au(const Unit& unit, Parameters old, const Plan& plan, std::vector<uint8_t>& out);

} // namespace thd::enc
