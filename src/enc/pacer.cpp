#include "pacer.hpp"

#include "access_unit.hpp"

#include <algorithm>
#include <deque>
#include <limits>

namespace thd::enc {
namespace {
constexpr uint64_t ceil_div(uint64_t n, uint64_t d) {
    return n / d + (n % d != 0);
}

unsigned ceiling(unsigned rate) {
    return MAX_BITRATE_BPS * 16 / rate;
}
} // namespace

bool PacingOptions::valid(unsigned rate) const {
    return (rate == 48000 || rate == 96000 || rate == 192000) &&
           major_cadence >= 8 && major_cadence <= 128 &&
           (!max_peak || (*max_peak && *max_peak <= ceiling(rate)));
}

Schedule pace(std::span<const unsigned> sizes, unsigned rate, PacingOptions options) {
    Schedule result;
    if (!options.valid(rate) || sizes.empty()) {
        result.failure = FailedUnit{0, 0, 0, sizes.empty() ? EncodeStatus::Empty : EncodeStatus::Unsupported};
        return result;
    }
    const unsigned n = rate / 1200;
    const unsigned limit = options.max_peak.value_or(ceiling(rate));
    // Sizes are unsigned, rate <= 192000. All bit products fit in uint64_t.
    // Bound the last output plus the largest possible step (128 * 8190).
    if (sizes.size() > (std::numeric_limits<uint64_t>::max() - max_clock_delta -
                        128 * kMaxAccessUnitBytes) / n) {
        result.failure = FailedUnit{0, 0, 0, EncodeStatus::TooLarge};
        return result;
    }

    struct Entry { uint64_t output; unsigned bytes; };
    std::deque<Entry> fifo;
    unsigned queued = 0, fixed_peak = 0;
    uint64_t previous = 0;
    result.lead.reserve(sizes.size());
    for (std::size_t i = 0; i < sizes.size(); ++i) {
        const uint64_t output = max_clock_delta + uint64_t{i} * n;
        const unsigned bytes = sizes[i];
        uint64_t arrival = output - max_clock_delta;
        auto fail = [&](EncodeStatus status) {
            result.failure = FailedUnit{i, bytes, static_cast<unsigned>(ceil_div(128ull * bytes, n)),
                                        status, i && arrival > previous ? arrival - previous : 0, output, queued,
                                        ceil_div(8ull * bytes * rate, n)};
        };
        if (!bytes || bytes > kMaxAccessUnitBytes) {
            fail(bytes > FIFO_MAX_BYTES ? EncodeStatus::FifoOverflow : EncodeStatus::TooLarge);
            return result;
        }
        if (i) {
            const uint64_t b = sizes[i - 1];
            const auto step = std::max(ceil_div(8 * b * rate, MAX_BITRATE_BPS), ceil_div(128 * b, limit));
            arrival = std::max(arrival, previous + step);
            fixed_peak = std::max(fixed_peak, static_cast<unsigned>(ceil_div(128 * b, n)));
        }
        // Earliest feasible arrival dominates all later choices. Jump directly
        // to the next release when FIFO space is the binding constraint.
        for (;;) {
            while (!fifo.empty() && fifo.front().output <= arrival) {
                queued -= fifo.front().bytes;
                fifo.pop_front();
            }
            if (queued + bytes <= FIFO_MAX_BYTES)
                break;
            arrival = fifo.front().output;
        }
        if (i) {
            const uint64_t dt = arrival - previous;
            if (!dt || dt > max_clock_delta || arrival >= output) {
                fail(dt > max_clock_delta || !dt ? EncodeStatus::RateLimit : EncodeStatus::DeadlineMissed);
                // Delivery of the previous AU caused this miss. Report the
                // rate it would need at the last strictly legal arrival.
                const auto available = std::min<uint64_t>(max_clock_delta, output - 1 - previous);
                result.failure->required_bps = ceil_div(8ull * sizes[i-1] * rate, available);
                result.failure->peak = static_cast<unsigned>(ceil_div(128ull * sizes[i-1], available));
                return result;
            }
            const auto peak = static_cast<unsigned>(ceil_div(128ull * sizes[i-1], dt));
            result.declared_peak = std::max(result.declared_peak, peak);
        }
        result.lead.push_back(static_cast<uint16_t>(output - arrival));
        previous = arrival;
        fifo.push_back({output, bytes});
        queued += bytes;
        result.max_fifo = std::max(result.max_fifo, queued);
    }

    // With exactly one AU of lead each arrival evicts its predecessor.
    // Every legal AU fits by itself and limit already includes the hard cap.
    if (!options.variable_pacing && fixed_peak <= limit) {
        result.constant = true;
        result.declared_peak = fixed_peak;
        result.max_fifo = *std::max_element(sizes.begin(), sizes.end());
        std::fill(result.lead.begin(), result.lead.end(), static_cast<uint16_t>(n));
    }
    if (sizes.size() == 1)
        result.declared_peak = limit;
    return result;
}
} // namespace thd::enc
