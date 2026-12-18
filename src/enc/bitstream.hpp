#pragma once

#include "matrix.hpp"
#include "topology.hpp"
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
    std::array<Channel, 4> ch{};
    bool operator==(const Parameters&) const = default;
};
struct Plan {
    std::array<Plane, 4> residual{};
    std::array<Parameters, 4> blocks{};
    unsigned count = 0, bits = 0, changes = 0;
};
struct Unit {
    unsigned frames, depth;
    uint64_t index;
    uint8_t previous_check;
    bool final;
    unsigned padding;
    unsigned cadence = 8;
    bool major() const { return index % cadence == 0; }
    unsigned literal_size() const {
        return frames * depth / 4 + (major() ? 56 : 10) + (final ? 4 : 0);
    }
};

struct Segment {
    Parameters old;
    Plan plan;
    uint8_t check = 0;
};

unsigned header_bits(const Parameters& old, const Parameters& next, bool restart, StreamRange range = {});
unsigned literal_peak(unsigned frames, unsigned depth);
unsigned literal_size(const Unit& unit, const Topology& layout);
unsigned packed_size(const Unit& unit, std::span<const Segment> segments);
bool pack_segments(const Unit& unit, const Topology& layout, std::span<const Segment> segments,
                   std::vector<uint8_t>& out);
void patch_peak(std::span<uint8_t> major_au, unsigned peak);
void patch_timing(std::span<uint8_t> au, bool major, unsigned streams,
                  uint16_t input, bool constant, unsigned peak);
bool pack_au(const Unit& unit, Parameters old, const Plan& plan, std::vector<uint8_t>& out);

} // namespace thd::enc
