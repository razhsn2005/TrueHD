#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace thd::enc {

inline constexpr unsigned FIFO_MAX_BYTES = 120000;
inline constexpr unsigned MAX_BITRATE_BPS = 18000000;
inline constexpr unsigned max_clock_delta = 32767;

enum class EncodeStatus {
    Ok, Unsupported, InvalidSamples, Empty, Finished, InvalidOutput, PackingError,
    RateLimit, TooLarge, FifoOverflow, DeadlineMissed
};

struct PacingOptions {
    unsigned major_cadence = 8;
    std::optional<unsigned> max_peak = std::nullopt;
    bool variable_pacing = false; // force variable even if the constant lead fits
    bool valid(unsigned rate) const;
};

struct FailedUnit {
    uint64_t index;
    unsigned bytes, peak;
    EncodeStatus status = EncodeStatus::RateLimit;
    uint64_t dt = 0, deadline = 0, queued_bytes = 0, required_bps = 0;
};

struct Schedule {
    // Delay from arrival to output in sample ticks, in AU order.
    std::vector<uint16_t> lead;
    unsigned declared_peak = 0, max_fifo = 0;
    bool constant = false;
    std::optional<FailedUnit> failure;
    EncodeStatus status() const { return failure ? failure->status : EncodeStatus::Ok; }
};

Schedule pace(std::span<const unsigned> sizes, unsigned rate, PacingOptions options = {});

} // namespace thd::enc
