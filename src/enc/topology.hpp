#pragma once

#include <array>
#include <cstdint>

namespace thd::enc {

enum class Layout { Stereo, Surround51Side, Surround51Back, Surround71 };

struct StreamRange {
    unsigned first = 0, count = 2;
    bool eb = false;
    unsigned outputs() const { return first + count; }
    unsigned max_blocks() const { return eb ? 2 : 4; }
};

struct Topology {
    unsigned channels, streams;
    uint32_t wave_mask;
    uint8_t substream_info, assign6, assign8;
    std::array<StreamRange, 3> ranges;

    // Zero-based lane indices. An invalid index returns channels.
    unsigned wave_to_decoder(unsigned slot) const;
    unsigned decoder_to_wave(unsigned channel) const;
};

const Topology* topology(Layout layout);

} // namespace thd::enc
