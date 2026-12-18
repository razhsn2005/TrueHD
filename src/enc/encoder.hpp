#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace thd::enc {

struct Config {
    unsigned sample_rate = 48000;
    unsigned channels = 2;
    unsigned depth = 24;
};

enum class EncodeStatus { Ok, Unsupported, InvalidSamples, Empty, Finished, PackingError };

class Encoder {
public:
    explicit Encoder(Config config);
    EncodeStatus status() const noexcept { return status_; }
    uint64_t units_written() const noexcept { return units_; }

    // Append complete AUs to out. Input is interleaved L/R at signed 24-bit scale.
    // An invalid batch consumes no samples. finish() emits the held AU exactly once.
    EncodeStatus push(std::span<const int32_t> samples, std::vector<uint8_t>& out);
    EncodeStatus finish(std::vector<uint8_t>& out);

private:
    EncodeStatus emit(bool final, std::vector<uint8_t>& out);

    unsigned depth_;
    EncodeStatus status_ = EncodeStatus::Ok;
    std::array<int32_t, 80> pending_{};
    std::size_t used_ = 0;
    uint64_t units_ = 0;
    uint32_t lossless_ = 0;
};

} // namespace thd::enc
