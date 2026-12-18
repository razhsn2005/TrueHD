#include "topology.hpp"

#include "../pcm/pcm_writer.hpp"

#include <bit>

namespace thd::enc {
namespace {
using namespace pcm;
constexpr uint32_t stereo = kSpkFL | kSpkFR;
constexpr uint32_t front = stereo | kSpkFC | kSpkLFE;
constexpr uint32_t side = kSpkSL | kSpkSR;
constexpr uint32_t back = kSpkBL | kSpkBR;
constexpr Topology profiles[] = {
    {2, 1, stereo,              0x14, 1, 1,       {{{0,2}}}},
    {6, 2, front | side,        0x3c, 15, 15,     {{{0,2}, {2,4}}}},
    {6, 3, front | back,        0x7c, 7, 0x47,    {{{0,2}, {2,2}, {4,2,true}}}},
    {8, 3, front | side | back, 0x7c, 15, 0x4f,   {{{0,2}, {2,4}, {6,2,true}}}},
};
} // namespace

const Topology* topology(Layout layout) {
    const auto i = static_cast<unsigned>(layout);
    return i < std::size(profiles) ? &profiles[i] : nullptr;
}

unsigned Topology::decoder_to_wave(unsigned channel) const {
    // Same speaker traversal as PcmReader::prepare. WAVE orders by mask bit.
    for (uint32_t bit : {kSpkFL, kSpkFR, kSpkFC, kSpkLFE, kSpkSL, kSpkSR, kSpkBL, kSpkBR}) {
        if ((wave_mask & bit) && channel-- == 0)
            return std::popcount(wave_mask & (bit - 1));
    }
    return channels;
}

unsigned Topology::wave_to_decoder(unsigned slot) const {
    for (unsigned c = 0; c < channels; ++c)
        if (decoder_to_wave(c) == slot)
            return c;
    return channels;
}

} // namespace thd::enc
