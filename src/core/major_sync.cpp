#include "major_sync.hpp"

#include "bits.hpp"
#include "crc.h"

namespace thd {

FormatInfo FormatInfo::unpack(uint32_t raw) noexcept {
    // Bit 31 is the MSB of audio_sampling_frequency (S1 4.2.2).
    FormatInfo f;
    f.audio_sampling_frequency = static_cast<uint8_t>((raw >> 28) & 0xF);
    f.multichannel_type_6ch = (raw >> 27) & 1;
    f.multichannel_type_8ch = (raw >> 26) & 1;
    f.reserved = static_cast<uint8_t>((raw >> 24) & 0x3);
    f.presentation_channel_modifier_2ch = static_cast<uint8_t>((raw >> 22) & 0x3);
    f.presentation_channel_modifier_6ch = static_cast<uint8_t>((raw >> 20) & 0x3);
    f.presentation_channel_assignment_6ch = static_cast<uint8_t>((raw >> 15) & 0x1F);
    f.presentation_channel_modifier_8ch = static_cast<uint8_t>((raw >> 13) & 0x3);
    f.presentation_channel_assignment_8ch = static_cast<uint16_t>(raw & 0x1FFF);
    return f;
}

uint32_t FormatInfo::pack() const noexcept {
    return (uint32_t{audio_sampling_frequency} & 0xF) << 28 |
           uint32_t{multichannel_type_6ch} << 27 | uint32_t{multichannel_type_8ch} << 26 |
           (uint32_t{reserved} & 0x3) << 24 |
           (uint32_t{presentation_channel_modifier_2ch} & 0x3) << 22 |
           (uint32_t{presentation_channel_modifier_6ch} & 0x3) << 20 |
           (uint32_t{presentation_channel_assignment_6ch} & 0x1F) << 15 |
           (uint32_t{presentation_channel_modifier_8ch} & 0x3) << 13 |
           (uint32_t{presentation_channel_assignment_8ch} & 0x1FFF);
}

unsigned sampling_rate_hz(uint8_t code) noexcept {
    switch (code) {
    case 0x0: return 48000;
    case 0x1: return 96000;
    case 0x2: return 192000;
    case 0x8: return 44100;
    case 0x9: return 88200;
    case 0xA: return 176400;
    default: return 0;
    }
}

unsigned samples_per_access_unit(uint8_t code) noexcept {
    // 40 samples at the base rate (48 kHz or 44.1 kHz), doubling per octave.
    switch (code) {
    case 0x0: case 0x8: return 40;
    case 0x1: case 0x9: return 80;
    case 0x2: case 0xA: return 160;
    default: return 0;
    }
}

unsigned SixteenChMeaning::dynamic_object_count() const noexcept {
    if (dyn_object_only)
        return channel_count() - (lfe_present ? 1u : 0u);
    if (content_description & 0x4)
        return dynamic_object_count_minus1 + 1u;
    return 0;
}

std::size_t major_sync_size(std::span<const uint8_t> p) noexcept {
    if (p.size() < kMajorSyncBaseSize)
        return 0;
    // extra_channel_meaning_present is the last bit of channel_meaning(),
    // i.e. bit 0 of byte 25; extra_channel_meaning_length is the high nibble
    // of byte 26 and counts 16-bit words minus one (S1 4.3.9, 4.3.10).
    if (p[25] & 1)
        return kMajorSyncBaseSize + 2u * ((p[26] >> 4) + 1u);
    return kMajorSyncBaseSize;
}

static void parse_16ch(BitReader& br, SixteenChMeaning& m) noexcept {
    const std::size_t start = br.pos();
    m.dialogue_norm = static_cast<uint8_t>(br.get(5));
    m.mix_level = static_cast<uint8_t>(br.get(6));
    m.channel_count_minus1 = static_cast<uint8_t>(br.get(5));
    m.dyn_object_only = br.get_bit();
    if (m.dyn_object_only) {
        m.lfe_present = br.get_bit();
    } else {
        m.content_description = static_cast<uint8_t>(br.get(4));
        if (m.content_description & 0x1) {
            m.chan_distribute = br.get_bit();
            m.reserved_a = static_cast<uint8_t>(br.get(1));
            m.lfe_only = br.get_bit();
            if (!m.lfe_only) {
                m.reserved_b = static_cast<uint8_t>(br.get(1));
                m.channel_assignment = static_cast<uint16_t>(br.get(10));
            }
        }
        if (m.content_description & 0x2)
            m.intermediate_spatial_format = static_cast<uint8_t>(br.get(3));
        if (m.content_description & 0x4)
            m.dynamic_object_count_minus1 = static_cast<uint8_t>(br.get(5));
    }
    m.length_bits = br.pos() - start;
}

Status parse_major_sync(std::span<const uint8_t> p, MajorSyncInfo& out) noexcept {
    out = MajorSyncInfo{};
    const std::size_t size = major_sync_size(p);
    if (size == 0 || p.size() < size)
        return Status::Truncated;

    BitReader br(p.first(size));
    out.format_sync = br.get(32);
    if (out.format_sync == kFormatSyncFBB)
        return Status::Unsupported;
    if (out.format_sync != kFormatSyncFBA)
        return Status::BadFormatSync;
    out.format_info_raw = br.get(32);
    out.format_info = FormatInfo::unpack(out.format_info_raw);
    out.signature = static_cast<uint16_t>(br.get(16));
    out.flags = static_cast<uint16_t>(br.get(16));
    out.reserved0 = static_cast<uint16_t>(br.get(16));
    out.variable_rate = br.get_bit();
    out.peak_data_rate = static_cast<uint16_t>(br.get(15));
    out.substreams = static_cast<uint8_t>(br.get(4));
    out.reserved1 = static_cast<uint8_t>(br.get(2));
    out.extended_substream_info = static_cast<uint8_t>(br.get(2));
    out.substream_info = static_cast<uint8_t>(br.get(8));

    ChannelMeaning& cm = out.channel_meaning;
    cm.reserved0 = static_cast<uint8_t>(br.get(6));
    cm.control_enabled_2ch = br.get_bit();
    cm.control_enabled_6ch = br.get_bit();
    cm.control_enabled_8ch = br.get_bit();
    cm.reserved1 = static_cast<uint8_t>(br.get(1));
    cm.drc_start_up_gain = static_cast<int8_t>(br.get_signed(7));
    cm.dialogue_norm_2ch = static_cast<uint8_t>(br.get(6));
    cm.mix_level_2ch = static_cast<uint8_t>(br.get(6));
    cm.dialogue_norm_6ch = static_cast<uint8_t>(br.get(5));
    cm.mix_level_6ch = static_cast<uint8_t>(br.get(6));
    cm.source_format_6ch = static_cast<uint8_t>(br.get(5));
    cm.dialogue_norm_8ch = static_cast<uint8_t>(br.get(5));
    cm.mix_level_8ch = static_cast<uint8_t>(br.get(6));
    cm.source_format_8ch = static_cast<uint8_t>(br.get(6));
    cm.reserved2 = static_cast<uint8_t>(br.get(1));
    cm.extra_channel_meaning_present = br.get_bit();
    if (cm.extra_channel_meaning_present) {
        const std::size_t ext_start = br.pos();
        cm.extra_channel_meaning_length = static_cast<uint8_t>(br.get(4));
        const std::size_t ext_bits = (cm.extra_channel_meaning_length + 1u) * 16u;
        if (out.substream_info & 0x80) {
            SixteenChMeaning m;
            parse_16ch(br, m);
            // 16ch_channel_meaning must fit in extra_channel_meaning_data().
            if (br.pos() - ext_start <= ext_bits)
                out.sixteen_ch = m;
        }
        br.seek(ext_start + ext_bits); // reserved bits and padding
    }
    out.crc = static_cast<uint16_t>(br.get(16));
    if (br.overrun())
        return Status::Truncated;
    out.size_bytes = size;
    out.crc_computed = thd_crc16_major_sync(p.data(), size - 2);

    if (out.signature != kMajorSyncSignature)
        return Status::BadSignature;
    if (!out.crc_ok())
        return Status::BadMajorSyncCrc;
    return Status::Ok;
}

} // namespace thd
