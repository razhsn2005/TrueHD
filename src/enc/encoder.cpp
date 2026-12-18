#include "encoder.hpp"

#include "bitstream.hpp"
#include "mlp_dsp.hpp"

#include <algorithm>

namespace thd::enc {

Encoder::Encoder(Config config) : depth_(config.depth) {
    if (config.sample_rate != 48000 || config.channels != 2 || (depth_ != 16 && depth_ != 24))
        status_ = EncodeStatus::Unsupported;
}

EncodeStatus Encoder::push(std::span<const int32_t> samples, std::vector<uint8_t>& out) {
    if (status_ != EncodeStatus::Ok)
        return status_;
    if (samples.size() % 2)
        return EncodeStatus::InvalidSamples;
    for (int32_t v : samples)
        if (v < -8388608 || v > 8388607 || (depth_ == 16 && (v & 255)))
            return EncodeStatus::InvalidSamples;

    while (!samples.empty()) {
        // Only the first frame of the next AU proves that this AU is nonterminal.
        if (used_ == pending_.size() && emit(false, out) != EncodeStatus::Ok)
            return status_;
        const auto count = std::min(pending_.size() - used_, samples.size());
        std::copy_n(samples.begin(), count, pending_.begin() + used_);
        used_ += count;
        samples = samples.subspan(count);
    }
    return EncodeStatus::Ok;
}

EncodeStatus Encoder::finish(std::vector<uint8_t>& out) {
    if (status_ != EncodeStatus::Ok)
        return status_;
    if (!used_)
        return status_ = EncodeStatus::Empty;
    std::fill(pending_.begin() + used_, pending_.end(), 0);
    if (emit(true, out) != EncodeStatus::Ok)
        return status_;
    status_ = EncodeStatus::Finished;
    return EncodeStatus::Ok;
}

EncodeStatus Encoder::emit(bool final, std::vector<uint8_t>& out) {
    const unsigned padding = static_cast<unsigned>((pending_.size() - used_) / 2);
    if (!pack_literal_au(pending_, depth_, units_, mlp::fold_lossless(lossless_), final, padding, out))
        return status_ = EncodeStatus::PackingError;
    if (units_ % 8 == 0)
        lossless_ = 0;
    for (std::size_t i = 0; i < pending_.size(); ++i)
        lossless_ ^= (static_cast<uint32_t>(pending_[i]) & 0xffffffu) << (i % 2);
    ++units_;
    used_ = 0;
    return EncodeStatus::Ok;
}

} // namespace thd::enc
