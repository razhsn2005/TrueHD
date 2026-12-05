// access_unit.hpp - access_unit() framing (S1 3.3, 4.1, 4.5, 4.6.6-4.6.7, 4.8).
//
// This layer locates every part of an access unit and verifies every check
// word that does not require decoding audio: check_nibble, major sync CRC,
// substream parity and CRC, EXTRA_DATA length nibble and parity. Substream
// segment contents (blocks) are parsed by later layers.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "major_sync.hpp"
#include "status.hpp"

namespace thd {

inline constexpr std::size_t kMaxAccessUnitBytes = 4095u * 2u; // 12-bit length in words
inline constexpr std::size_t kMlpSyncHeaderBytes = 4;           // nibble, length, input_timing

struct SubstreamDirEntry {
    bool extra_substream_word = false;
    bool restart_nonexistent = false;
    bool crc_present = false;
    uint8_t reserved = 0;
    uint16_t end_ptr = 0;            // in 16-bit words, relative to `start`
    // dynamic_range_control, present iff extra_substream_word
    int16_t drc_gain_update = 0;     // s(9)
    uint8_t drc_time_update = 0;     // u(3)
    uint8_t drc_reserved = 0;        // v(4)
};

struct SubstreamSegmentRef {
    std::size_t offset = 0;      // byte offset of substream_segment() within the AU
    std::size_t length = 0;      // bytes of substream_segment(), excluding parity/CRC
    bool crc_present = false;
    uint8_t parity = 0, parity_computed = 0;
    uint8_t crc = 0, crc_computed = 0;
    bool parity_ok() const noexcept { return !crc_present || parity == parity_computed; }
    bool crc_ok() const noexcept { return !crc_present || crc == crc_computed; }
};

struct ExtraDataRef {
    bool present = false;        // any bytes after the last substream
    bool padding_only = false;   // first word zero (S1 4.8)
    std::size_t offset = 0;      // byte offset within the AU
    std::size_t length = 0;      // bytes from extra_start to unit_end
    uint16_t length_field = 0;   // EXTRA_DATA_length (words - 1)
    bool length_nibble_ok = true;
    bool length_fits = true;     // (length_field + 1) * 2 <= available
    uint8_t parity = 0, parity_computed = 0;
    bool parity_ok() const noexcept { return parity == parity_computed; }
    // Bytes of data() + EXTRA_DATA_padding (between the length word and parity).
    std::size_t payload_offset() const noexcept { return offset + 2; }
    std::size_t payload_length() const noexcept {
        const std::size_t total = (std::size_t{length_field} + 1u) * 2u;
        return total >= 3 ? total - 3 : 0;
    }
};

struct AccessUnitInfo {
    std::size_t length_bytes = 0;
    uint8_t check_nibble = 0;
    unsigned nibble_xor = 0;          // must be 0xF
    uint16_t input_timing = 0;
    bool is_major_sync = false;
    MajorSyncInfo major{};            // valid iff is_major_sync
    unsigned substreams = 0;
    std::size_t start = 0;            // byte offset of label `start`
    std::array<SubstreamDirEntry, kMaxSubstreams> dir{};
    std::array<SubstreamSegmentRef, kMaxSubstreams> seg{};
    ExtraDataRef extra{};

    bool check_nibble_ok() const noexcept { return nibble_xor == 0xF; }
    // True if every check word in this access unit verified.
    bool all_checks_ok() const noexcept;
};

// Total length in bytes from the first 2 bytes of an access unit (0 if fewer
// than 2 bytes are available).
std::size_t access_unit_length(std::span<const uint8_t> au) noexcept;

// Returns true if a major sync (format_sync FBA or FBB) starts at au[4].
bool has_major_sync(std::span<const uint8_t> au) noexcept;

// Parse one complete access unit. `au` must span exactly the access unit.
// `current_major` is the most recent major sync (needed to know the substream
// count of a minor-sync unit); ignored when the unit itself carries one.
//
// Structural errors (truncation, bad length, bad directory, bad format sync,
// bad signature) are returned immediately. Check-word mismatches are recorded
// in `out` and the first one found is returned, with `out` fully populated.
Status parse_access_unit(std::span<const uint8_t> au, const MajorSyncInfo* current_major,
                         AccessUnitInfo& out) noexcept;

} // namespace thd
