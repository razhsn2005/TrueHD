#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace thd::enc {

// One zero-padded stereo AU. A non-final AU must contain all 40 frames.
bool pack_literal_au(std::span<const int32_t, 80> samples, unsigned depth, uint64_t index,
                     uint8_t previous_check, bool final, unsigned padding,
                     std::vector<uint8_t>& out);

} // namespace thd::enc
