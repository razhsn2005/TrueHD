#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace thd::enc {
enum class Lift { Identity, LeftMinusRight, RightMinusLeft };
using Plane = std::array<int32_t, 160>;
using Stereo = std::array<Plane, 2>;

bool transform(std::span<const int32_t> pcm, Lift lift, Stereo& coded);
bool inverse_matches(std::span<const int32_t> pcm, Lift lift, const Stereo& coded,
                     unsigned start, unsigned count, unsigned q);
} // namespace thd::enc
