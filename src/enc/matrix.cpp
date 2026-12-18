#include "matrix.hpp"

namespace thd::enc {

// Local channels only. In a four-channel extension, leave C and LFE alone
// and offer the two lifts on the surround pair.
bool transform(std::span<const int32_t> pcm, Lift lift, std::span<Plane> coded, unsigned channels) {
    if ((channels != 2 && channels != 4) || coded.size() < channels ||
        pcm.size() % channels || pcm.size() / channels > coded[0].size())
        return false;
    const unsigned left = channels - 2, right = channels - 1;
    for (unsigned i = 0; i < pcm.size() / channels; ++i) {
        for (unsigned c = 0; c < channels; ++c) {
            const auto x = pcm[i * channels + c];
            if (x < -8388608 || x > 8388607)
                return false;
            coded[c][i] = x;
        }
        if (lift != Lift::Identity) {
            const unsigned dest = lift == Lift::LeftMinusRight ? left : right;
            const int32_t difference = coded[dest][i] - coded[dest ^ 1u][i];
            if (difference < -8388608 || difference > 8388607)
                return false;
            coded[dest][i] = difference;
        }
    }
    return true;
}

bool inverse_matches(std::span<const int32_t> pcm, Lift lift, std::span<const Plane> coded,
                     unsigned start, unsigned count, unsigned q, unsigned channels) {
    if ((channels != 2 && channels != 4) || coded.size() < channels || q > 15 ||
        start > 160 || count > 160 - start || pcm.size() < channels * (start + count))
        return false;
    if (lift == Lift::Identity)
        return true;
    const unsigned left = channels - 2;
    const unsigned out = left + (lift == Lift::RightMinusLeft);
    const int64_t mask = -(int64_t{1} << q);
    for (unsigned i = start; i < start + count; ++i) {
        const int64_t acc = (int64_t{coded[left][i]} + coded[left + 1][i]) * (1 << 18);
        if (((acc >> 18) & mask) != pcm[channels * i + out])
            return false;
    }
    return true;
}
} // namespace thd::enc
