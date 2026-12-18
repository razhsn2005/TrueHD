#include "matrix.hpp"

namespace thd::enc {

bool transform(std::span<const int32_t> pcm, Lift lift, Stereo& coded) {
    if (pcm.size() % 2 || pcm.size() > 2 * coded[0].size())
        return false;
    for (unsigned i = 0; i < pcm.size() / 2; ++i) {
        const auto left = pcm[2 * i], right = pcm[2 * i + 1];
        if (left < -8388608 || left > 8388607 || right < -8388608 || right > 8388607)
            return false;
        const int32_t diff = left - right;
        coded[0][i] = lift == Lift::LeftMinusRight ? diff : left;
        coded[1][i] = lift == Lift::RightMinusLeft ? -diff : right;
        for (auto& channel : coded)
            if (channel[i] < -8388608 || channel[i] > 8388607)
                return false;
    }
    return true;
}

bool inverse_matches(std::span<const int32_t> pcm, Lift lift, const Stereo& coded,
                     unsigned start, unsigned count, unsigned q) {
    if (q > 15 || start > 160 || count > 160 - start || pcm.size() < 2 * (start + count))
        return false;
    if (lift == Lift::Identity)
        return true;
    const unsigned out = lift == Lift::RightMinusLeft;
    const int64_t mask = -(int64_t{1} << q);
    for (unsigned i = start; i < start + count; ++i) {
        const int64_t acc = (int64_t{coded[0][i]} + coded[1][i]) * (1 << 18);
        if (((acc >> 18) & mask) != pcm[2 * i + out])
            return false;
    }
    return true;
}
} // namespace thd::enc
