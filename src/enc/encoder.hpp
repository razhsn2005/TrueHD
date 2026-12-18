#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace thd::enc {

enum class Mode { Literal, Compressed };

struct Config {
    unsigned sample_rate = 48000;
    unsigned channels = 2;
    unsigned depth = 24;
    // Omission preserves the original 48 kHz-only E1 configuration.
    std::optional<Mode> mode = std::nullopt;
};

enum class EncodeStatus { Ok, Unsupported, InvalidSamples, Empty, Finished, InvalidOutput, PackingError };

class Encoder {
public:
    explicit Encoder(Config config);
    EncodeStatus status() const noexcept { return status_; }
    uint64_t units_written() const noexcept { return units_; }

    // Append complete AUs to out. Input is interleaved L/R at signed 24-bit scale.
    // An invalid batch consumes no samples. finish() emits the held AU exactly once.
    // Compressed mode stages one restart interval. Keep the same append-only
    // vector until finish() patches the measured peak in each major header.
    EncodeStatus push(std::span<const int32_t> samples, std::vector<uint8_t>& out);
    EncodeStatus finish(std::vector<uint8_t>& out);

private:
    EncodeStatus emit(bool final, std::vector<uint8_t>& out);

    unsigned depth_, frames_;
    Mode mode_;
    unsigned peak_ = 0;
    std::vector<std::size_t> majors_;
    std::size_t expected_size_ = 0;
    const std::vector<uint8_t>* output_ = nullptr;
    EncodeStatus status_ = EncodeStatus::Ok;
    std::array<int32_t, 8 * 160 * 2> pending_{};
    std::size_t used_ = 0;
    uint64_t units_ = 0;
    uint32_t lossless_ = 0;
};

} // namespace thd::enc
