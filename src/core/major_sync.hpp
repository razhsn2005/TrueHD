// major_sync.hpp - major_sync_info() and channel_meaning() (S1 3.3, 4.2-4.4).
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "status.hpp"

namespace thd {

inline constexpr uint32_t kFormatSyncFBA = 0xF8726FBAu; // Dolby TrueHD (S1 4.2.1)
inline constexpr uint32_t kFormatSyncFBB = 0xF8726FBBu; // MLP on DVD-Audio; not described by S1
inline constexpr uint16_t kMajorSyncSignature = 0xB752u; // S1 4.2.3
inline constexpr std::size_t kMajorSyncBaseSize = 28;   // bytes, without extra_channel_meaning
inline constexpr unsigned kMaxSubstreams = 4;           // FBA: substreams 0..3 (S1 Tables 13, 20)

// format_info, S1 Table 2. Field names follow S1.
struct FormatInfo {
    uint8_t audio_sampling_frequency = 0;          // u(4), Table 3
    bool multichannel_type_6ch = false;            // b(1)
    bool multichannel_type_8ch = false;            // b(1)
    uint8_t reserved = 0;                          // v(2)
    uint8_t presentation_channel_modifier_2ch = 0; // v(2), Table 4
    uint8_t presentation_channel_modifier_6ch = 0; // v(2), Tables 5/6
    uint8_t presentation_channel_assignment_6ch = 0; // v(5), Table 7
    uint8_t presentation_channel_modifier_8ch = 0; // v(2), Tables 8/9
    uint16_t presentation_channel_assignment_8ch = 0; // v(13), Tables 10/11

    static FormatInfo unpack(uint32_t raw) noexcept;
    uint32_t pack() const noexcept;
};

// Sampling rate in Hz for an audio_sampling_frequency code, 0 if reserved (S1 Table 3).
unsigned sampling_rate_hz(uint8_t code) noexcept;
// Samples per access unit at that rate: 1/1200 s for 48 kHz family, 1/1102.5 s
// for the 44.1 kHz family (S1 2.2). Returns 0 for reserved codes.
unsigned samples_per_access_unit(uint8_t code) noexcept;

// channel_meaning(), first 64 bits (S1 3.3 / 4.3).
struct ChannelMeaning {
    uint8_t reserved0 = 0;           // v(6)
    bool control_enabled_2ch = false;
    bool control_enabled_6ch = false;
    bool control_enabled_8ch = false;
    uint8_t reserved1 = 0;           // v(1)
    int8_t drc_start_up_gain = 0;    // s(7)
    uint8_t dialogue_norm_2ch = 0;   // u(6)
    uint8_t mix_level_2ch = 0;       // u(6)
    uint8_t dialogue_norm_6ch = 0;   // u(5)
    uint8_t mix_level_6ch = 0;       // u(6)
    uint8_t source_format_6ch = 0;   // v(5)
    uint8_t dialogue_norm_8ch = 0;   // u(5)
    uint8_t mix_level_8ch = 0;       // u(6)
    uint8_t source_format_8ch = 0;   // v(6)
    uint8_t reserved2 = 0;           // v(1)
    bool extra_channel_meaning_present = false;
    uint8_t extra_channel_meaning_length = 0; // u(4): words - 1
};

// 16ch_channel_meaning() (S1 3.3 / 4.4). Stored with S1 field names; derived
// values have an explicit accessor.
struct SixteenChMeaning {
    uint8_t dialogue_norm = 0;       // u(5)
    uint8_t mix_level = 0;           // u(6)
    uint8_t channel_count_minus1 = 0;// u(5)
    bool dyn_object_only = false;    // b(1)
    bool lfe_present = false;        // b(1), only if dyn_object_only
    uint8_t content_description = 0; // v(4), Table 17, only if !dyn_object_only
    bool chan_distribute = false;    // b(1), if content_description & 1
    uint8_t reserved_a = 0;          // b(1)
    bool lfe_only = false;           // b(1)
    uint8_t reserved_b = 0;          // b(1), "set to 1", if !lfe_only
    uint16_t channel_assignment = 0; // v(10), Table 18, if !lfe_only
    uint8_t intermediate_spatial_format = 0; // v(3), Table 19, if content_description & 2
    uint8_t dynamic_object_count_minus1 = 0; // u(5), if content_description & 4
    std::size_t length_bits = 0;     // 16ch_channel_meaning_length_in_bits

    unsigned channel_count() const noexcept { return channel_count_minus1 + 1u; }
    bool has_dynamic_objects() const noexcept {
        return dyn_object_only || (content_description & 0x4);
    }
    // Number of dynamic-object channels, derived per S1 4.4.
    unsigned dynamic_object_count() const noexcept;
};

struct MajorSyncInfo {
    uint32_t format_sync = 0;
    FormatInfo format_info{};
    uint32_t format_info_raw = 0;
    uint16_t signature = 0;
    uint16_t flags = 0;              // Table 12
    uint16_t reserved0 = 0;          // v(16)
    bool variable_rate = false;
    uint16_t peak_data_rate = 0;     // u(15), 1/16 bit per sample period
    uint8_t substreams = 0;          // u(4)
    uint8_t reserved1 = 0;           // v(2)
    uint8_t extended_substream_info = 0; // u(2), Table 13
    uint8_t substream_info = 0;      // v(8), Tables 14-16
    ChannelMeaning channel_meaning{};
    std::optional<SixteenChMeaning> sixteen_ch; // present iff substream_info & 0x80
    uint16_t crc = 0;                // as stored
    uint16_t crc_computed = 0;
    std::size_t size_bytes = 0;      // whole major_sync_info() including CRC

    bool crc_ok() const noexcept { return crc == crc_computed; }
    bool constant_fifo_delay() const noexcept { return flags & 0x8000; }
    bool flags_bit11_8ch_alt_table() const noexcept { return flags & 0x0800; }
    bool has_16ch_presentation() const noexcept { return substream_info & 0x80; }
};

// Size in bytes of major_sync_info() starting at `p` (which must point at
// format_sync), or 0 if fewer than 28 bytes are available.
std::size_t major_sync_size(std::span<const uint8_t> p) noexcept;

// Parse major_sync_info() from `p` (pointing at format_sync). Verifies
// format_sync (FBA), signature and CRC; on CRC mismatch the parsed fields are
// still returned and Status::BadMajorSyncCrc is reported.
Status parse_major_sync(std::span<const uint8_t> p, MajorSyncInfo& out) noexcept;

} // namespace thd
