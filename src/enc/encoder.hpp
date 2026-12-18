#pragma once

#include "pacer.hpp"
#include "topology.hpp"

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
    Layout layout = Layout::Stereo;
};

class Encoder {
public:
    explicit Encoder(Config config); // legacy fixed timing and publication behavior
    // E4 buffers PCM and publishes only after scheduling and parser validation.
    Encoder(Config config, PacingOptions options);
    EncodeStatus status() const noexcept { return status_; }
    uint64_t units_written() const noexcept { return units_; }

    const std::optional<FailedUnit>& failed_unit() const noexcept { return failure_; }

    // Interleaved decoder order at signed 24-bit scale. Multi-stream output is
    // staged until finish() so a rate failure cannot publish a partial stream.
    // An invalid batch consumes no samples. finish() emits the held AU exactly once.
    // Compressed stereo stages one restart interval. Keep the same append-only
    // vector until finish() patches the measured peak in each major header.
    EncodeStatus push(std::span<const int32_t> samples, std::vector<uint8_t>& out);
    EncodeStatus finish(std::vector<uint8_t>& out);

private:
    EncodeStatus emit(bool final, std::vector<uint8_t>& out);

    EncodeStatus finish_paced(std::vector<uint8_t>& out);
    std::optional<PacingOptions> pacing_;
    std::vector<int32_t> source_;
    unsigned depth_, frames_;
    Mode mode_;
    const Topology* layout_;
    std::optional<FailedUnit> failure_;
    std::vector<uint8_t> nested_;
    unsigned peak_ = 0;
    std::vector<std::size_t> majors_;
    std::size_t expected_size_ = 0;
    const std::vector<uint8_t>* output_ = nullptr;
    EncodeStatus status_ = EncodeStatus::Ok;
    std::array<int32_t, 8 * 160 * 8> pending_{};
    std::size_t used_ = 0;
    uint64_t units_ = 0;
    std::array<uint32_t, 3> lossless_{};
};

} // namespace thd::enc
