#include "predictor.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

namespace thd::enc {
namespace {
Fir quantize(const std::array<double, 8>& taps, unsigned order) {
    Fir result;
    for (int shift = 15; shift >= 0; --shift) {
        unsigned width = 1, scale = 7;
        for (unsigned k = 0; k < order; ++k) {
            const double rounded = std::round(std::ldexp(taps[k], shift));
            if (!(rounded >= -32768 && rounded <= 32767)) {
                width = 17;
                break;
            }
            const auto v = static_cast<int32_t>(rounded);
            result.taps[k] = v;
            width = std::max(width, 1u + std::bit_width(static_cast<unsigned>(v < 0 ? ~v : v)));
            scale = std::min<unsigned>(scale, std::countr_zero(static_cast<unsigned>(v)));
        }
        if (width <= 16) {
            scale = std::min(scale, width - 1);
            result.order = order;
            result.shift = shift;
            result.scale = scale;
            result.width = width - scale;
            return result;
        }
    }
    return {};
}
} // namespace

std::vector<Fir> estimate_fir(std::span<const int32_t> samples) {
    std::array<double, 9> r{};
    for (unsigned lag = 0; lag < r.size() && lag < samples.size(); ++lag)
        for (unsigned i = lag; i < samples.size(); ++i)
            r[lag] += static_cast<double>(samples[i]) * samples[i - lag];

    std::vector<Fir> result;
    double energy = r[0];
    std::array<double, 8> a{};
    for (unsigned order = 1; order <= 8 && order < samples.size() && energy > r[0] * 1e-12; ++order) {
        double corr = r[order];
        for (unsigned k = 1; k < order; ++k)
            corr -= a[k - 1] * r[order - k];
        const double reflection = corr / energy;
        if (!std::isfinite(reflection) || std::abs(reflection) >= 1)
            break;
        const auto previous = a;
        for (unsigned k = 1; k < order; ++k)
            a[k - 1] -= reflection * previous[order - k - 1];
        a[order - 1] = reflection;
        energy *= 1 - reflection * reflection;
        auto fir = quantize(a, order);
        if (fir.order)
            result.push_back(fir);
    }
    return result;
}

int64_t align_prediction(int64_t pred, unsigned q) {
    return pred & -(int64_t{1} << q);
}

bool predict(std::span<const int32_t> samples, History history, const Fir& fir,
             unsigned q, std::span<int32_t> residual) {
    if (q > 15 || fir.order > 8 || fir.shift > 15 || residual.size() < samples.size())
        return false;
    // Eight signed 16 by 32 bit products always fit a signed 64-bit sum.
    for (unsigned k = 0; k < fir.order; ++k)
        if (fir.taps[k] < -32768 || fir.taps[k] > 32767)
            return false;
    const int64_t step = int64_t{1} << q;
    for (unsigned i = 0; i < samples.size(); ++i) {
        const int64_t x = samples[i];
        int64_t acc = 0;
        for (unsigned k = 0; k < fir.order; ++k)
            acc += int64_t{fir.taps[k]} * (i > k ? samples[i - 1 - k] : history[k - i]);
        const auto pred = acc >> fir.shift;
        const auto diff = x - align_prediction(pred, q);
        const auto fits = [](int64_t v) { return v >= INT32_MIN && v <= INT32_MAX; };
        if (!fits(pred) || !fits(diff) || !fits(pred + diff) || !fits(x - pred) ||
            diff % step || align_prediction(pred + diff, q) != x)
            return false;
        residual[i] = static_cast<int32_t>(diff);
    }
    return true;
}
} // namespace thd::enc
