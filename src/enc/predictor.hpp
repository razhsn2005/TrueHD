#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace thd::enc {

using History = std::array<int32_t, 8>;
struct Fir {
    unsigned order = 0, shift = 0, width = 0, scale = 0;
    History taps{};
    bool operator==(const Fir&) const = default;
    unsigned bits() const { return order ? 17 + order * width : 4; }
};

std::vector<Fir> estimate_fir(std::span<const int32_t> samples);
int64_t align_prediction(int64_t pred, unsigned q);
bool predict(std::span<const int32_t> samples, History history, const Fir& fir,
             unsigned q, std::span<int32_t> residual);

} // namespace thd::enc
