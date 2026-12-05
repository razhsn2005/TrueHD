// Synthetic access units built field-by-field from the S1 syntax, then parsed.
// These exercise the writer side of the check words too (needed by the encoder).
#include <cstdint>
#include <vector>

#include "access_unit.hpp"
#include "bits.hpp"
#include "crc.h"
#include "stream.hpp"
#include "thd_test.hpp"

using namespace thd;

namespace {

struct AuSpec {
    bool major = true;
    uint16_t input_timing = 0x1234;
    std::vector<uint8_t> segment = {0xF1, 0xEA, 0x00, 0x11, 0x22, 0x33};
    bool crc_present = true;
    std::vector<uint8_t> extra; // raw EXTRA_DATA bytes (already framed)
    bool with_16ch = false;
};

std::vector<uint8_t> major_sync_bytes(bool with_16ch) {
    BitWriter w;
    w.put(32, kFormatSyncFBA);
    FormatInfo fi;
    fi.audio_sampling_frequency = 0; // 48 kHz
    fi.presentation_channel_assignment_6ch = 0x1; // L/R
    fi.presentation_channel_assignment_8ch = 0x1;
    w.put(32, fi.pack());
    w.put(16, kMajorSyncSignature);
    w.put(16, 0x8000);   // flags: constant FIFO delay
    w.put(16, 0);        // reserved
    w.put(1, 1);         // variable_rate
    w.put(15, 0x1234);   // peak_data_rate
    w.put(4, 1);         // substreams
    w.put(2, 0);
    w.put(2, 0);         // extended_substream_info
    w.put(8, with_16ch ? 0x94 : 0x14); // 6ch=copy of 2ch, 8ch=copy of 2ch (+16ch)
    // channel_meaning()
    w.put(6, 0);
    w.put(1, 0); w.put(1, 0); w.put(1, 0); w.put(1, 0);
    w.put_signed(7, -3);
    w.put(6, 31); w.put(6, 10);
    w.put(5, 31); w.put(6, 10); w.put(5, 0);
    w.put(5, 31); w.put(6, 10); w.put(6, 0);
    w.put(1, 0);
    w.put(1, with_16ch ? 1 : 0);
    if (with_16ch) {
        // extra_channel_meaning: 4-bit length + 29-bit 16ch_channel_meaning
        // needs 33 bits, so 3 words (length field = 2).
        const std::size_t ext_start = w.bit_count();
        w.put(4, 2);                // length = 3 words
        w.put(5, 27); w.put(6, 20); // dialnorm, mix level
        w.put(5, 15);               // 16 channels
        w.put(1, 0);                // dyn_object_only
        w.put(4, 0x5);              // loudspeaker feeds followed by dynamic objects
        w.put(1, 0); w.put(1, 0);   // chan_distribute, reserved
        w.put(1, 1);                // lfe_only
        w.put(5, 14);               // 15 dynamic objects
        while (w.bit_count() - ext_start < 48)
            w.put(1, 0);
    }
    auto bytes = w.finish();
    const uint16_t crc = thd_crc16_major_sync(bytes.data(), bytes.size());
    bytes.push_back(static_cast<uint8_t>(crc >> 8));
    bytes.push_back(static_cast<uint8_t>(crc));
    return bytes;
}

std::vector<uint8_t> build_au(const AuSpec& s) {
    std::vector<uint8_t> seg = s.segment;
    if (s.crc_present) {
        const uint8_t par = static_cast<uint8_t>(thd_xor_bytes(seg.data(), seg.size()) ^ THD_PARITY_CONSTANT);
        const uint8_t crc = thd_crc8_substream(seg.data(), seg.size());
        seg.push_back(par);
        seg.push_back(crc);
    }
    std::vector<uint8_t> major = s.major ? major_sync_bytes(s.with_16ch) : std::vector<uint8_t>{};
    BitWriter dir;
    dir.put(1, 0);
    dir.put(1, s.major ? 0 : 1);
    dir.put(1, s.crc_present ? 1 : 0);
    dir.put(1, 0);
    dir.put(12, static_cast<uint32_t>(seg.size() / 2));
    auto dbytes = dir.finish();

    const std::size_t total = 4 + major.size() + dbytes.size() + seg.size() + s.extra.size();
    std::vector<uint8_t> au;
    au.push_back(0);
    au.push_back(0);
    au.push_back(static_cast<uint8_t>(s.input_timing >> 8));
    au.push_back(static_cast<uint8_t>(s.input_timing));
    au[0] = static_cast<uint8_t>((total / 2) >> 8);
    au[1] = static_cast<uint8_t>(total / 2);
    au.insert(au.end(), major.begin(), major.end());
    au.insert(au.end(), dbytes.begin(), dbytes.end());
    au.insert(au.end(), seg.begin(), seg.end());
    au.insert(au.end(), s.extra.begin(), s.extra.end());
    unsigned x = thd_xor_nibbles(au.data(), 4) ^ thd_xor_nibbles(dbytes.data(), dbytes.size());
    au[0] = static_cast<uint8_t>(au[0] | ((x ^ 0xF) << 4));
    return au;
}

std::vector<uint8_t> extra_data(const std::vector<uint8_t>& payload) {
    // payload + parity, preceded by length word; total must be whole words.
    std::vector<uint8_t> x(2);
    x.insert(x.end(), payload.begin(), payload.end());
    x.push_back(0);
    if (x.size() % 2)
        x.insert(x.end() - 1, 0); // padding before parity
    const uint16_t len = static_cast<uint16_t>(x.size() / 2 - 1);
    x[0] = static_cast<uint8_t>(len >> 8);
    x[1] = static_cast<uint8_t>(len);
    const unsigned n = thd_xor_nibbles(x.data(), 2);
    x[0] = static_cast<uint8_t>(x[0] | ((n ^ 0xF) << 4));
    x.back() = static_cast<uint8_t>(thd_xor_bytes(x.data() + 2, x.size() - 3) ^ THD_PARITY_CONSTANT);
    return x;
}

} // namespace

TEST_CASE("access_unit", "major_sync_unit_roundtrip") {
    auto au = build_au({});
    AccessUnitInfo info;
    CHECK(parse_access_unit(au, nullptr, info) == Status::Ok);
    CHECK(info.is_major_sync);
    CHECK(info.all_checks_ok());
    CHECK_EQ(info.length_bytes, au.size());
    CHECK_EQ(info.input_timing, 0x1234u);
    CHECK_EQ(info.substreams, 1u);
    CHECK_EQ(info.major.size_bytes, 28u);
    CHECK_EQ(sampling_rate_hz(info.major.format_info.audio_sampling_frequency), 48000u);
    CHECK_EQ(info.major.peak_data_rate, 0x1234u);
    CHECK(info.major.variable_rate);
    CHECK(info.major.constant_fifo_delay());
    CHECK_EQ(info.major.channel_meaning.drc_start_up_gain, -3);
    CHECK_EQ(info.major.channel_meaning.dialogue_norm_2ch, 31u);
    CHECK_EQ(info.seg[0].length, 6u);
    CHECK(!info.extra.present);
}

TEST_CASE("access_unit", "sixteen_channel_meaning") {
    AuSpec s;
    s.with_16ch = true;
    auto au = build_au(s);
    AccessUnitInfo info;
    CHECK(parse_access_unit(au, nullptr, info) == Status::Ok);
    REQUIRE(info.major.sixteen_ch.has_value());
    const auto& m = *info.major.sixteen_ch;
    CHECK_EQ(info.major.size_bytes, 34u);
    CHECK_EQ(m.length_bits, 29u);
    CHECK_EQ(m.channel_count(), 16u);
    CHECK_EQ(m.content_description, 0x5u);
    CHECK(m.lfe_only);
    CHECK_EQ(m.dynamic_object_count(), 15u);
    CHECK_EQ(m.dialogue_norm, 27u);
}

TEST_CASE("access_unit", "minor_sync_needs_major") {
    AuSpec s;
    s.major = false;
    auto au = build_au(s);
    AccessUnitInfo info;
    CHECK(parse_access_unit(au, nullptr, info) == Status::NoMajorSync);
    auto mau = build_au({});
    AccessUnitInfo minfo;
    REQUIRE(parse_access_unit(mau, nullptr, minfo) == Status::Ok);
    CHECK(parse_access_unit(au, &minfo.major, info) == Status::Ok);
    CHECK(!info.is_major_sync);
    CHECK(info.dir[0].restart_nonexistent);
}

TEST_CASE("access_unit", "corruption_is_detected") {
    const auto good = build_au({});
    AccessUnitInfo info;
    // check nibble
    auto a = good;
    a[0] ^= 0x10;
    CHECK(parse_access_unit(a, nullptr, info) == Status::BadCheckNibble);
    // major sync CRC (flip a bit in format_info)
    a = good;
    a[9] ^= 0x01;
    CHECK(parse_access_unit(a, nullptr, info) == Status::BadMajorSyncCrc);
    // signature
    a = good;
    a[12] ^= 0xFF;
    CHECK(parse_access_unit(a, nullptr, info) == Status::BadSignature);
    // segment data -> parity fails first
    a = good;
    a[4 + 28 + 2 + 3] ^= 0x01;
    CHECK(parse_access_unit(a, nullptr, info) == Status::BadSubstreamParity);
    // two bit flips in the same bit position of two bytes keep parity, CRC catches it
    a = good;
    a[4 + 28 + 2 + 2] ^= 0x01;
    a[4 + 28 + 2 + 3] ^= 0x01;
    CHECK(parse_access_unit(a, nullptr, info) == Status::BadSubstreamCrc);
    // truncated
    CHECK(parse_access_unit(std::span(good).first(good.size() - 2), nullptr, info) == Status::Truncated);
    // length field zero
    a = good;
    a[0] &= 0xF0;
    a[1] = 0;
    CHECK(parse_access_unit(a, nullptr, info) == Status::BadAccessUnitLength);
}

TEST_CASE("access_unit", "directory_pointer_out_of_range") {
    auto a = build_au({});
    // end_ptr lives in the low 12 bits of the directory word at offset 32.
    a[32] = static_cast<uint8_t>((a[32] & 0xF0) | 0x0F);
    a[33] = 0xFF;
    AccessUnitInfo info;
    CHECK(parse_access_unit(a, nullptr, info) == Status::BadDirectory);
}

TEST_CASE("access_unit", "extra_data_framing") {
    AuSpec s;
    s.extra = extra_data({0xDE, 0xAD, 0xBE, 0xEF, 0x01});
    auto au = build_au(s);
    AccessUnitInfo info;
    CHECK(parse_access_unit(au, nullptr, info) == Status::Ok);
    CHECK(info.extra.present);
    CHECK(!info.extra.padding_only);
    CHECK(info.extra.length_nibble_ok);
    CHECK(info.extra.parity_ok());
    CHECK_EQ(info.extra.payload_length(), 5u); // 2 + 5 + parity = 8 bytes, no pad
    // corrupt payload
    au[au.size() - 3] ^= 0x40;
    CHECK(parse_access_unit(au, nullptr, info) == Status::BadExtraData);
    // all-zero padding
    AuSpec p;
    p.extra = {0, 0, 0, 0};
    auto pau = build_au(p);
    CHECK(parse_access_unit(pau, nullptr, info) == Status::Ok);
    CHECK(info.extra.padding_only);
}

TEST_CASE("access_unit", "splitter_streaming_and_resync") {
    std::vector<uint8_t> stream;
    auto add = [&](const std::vector<uint8_t>& v) { stream.insert(stream.end(), v.begin(), v.end()); };
    AuSpec minor;
    minor.major = false;
    add({0x00, 0x11, 0x22});      // leading garbage
    add(build_au({}));            // unit 0
    add(build_au(minor));         // unit 1
    add({0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}); // damage
    add(build_au(minor));         // lost: no major sync since the damage
    add(build_au({}));            // unit 2 (resync)
    add(build_au(minor));         // unit 3
    // feed one byte at a time
    AccessUnitSplitter sp;
    std::vector<AccessUnit> units;
    for (uint8_t b : stream) {
        sp.push(std::span(&b, 1));
        AccessUnit u;
        while (sp.next(u) == Status::Ok)
            units.push_back(u);
    }
    sp.finish();
    AccessUnit u;
    while (sp.next(u) == Status::Ok)
        units.push_back(u);
    CHECK_EQ(units.size(), 4u);
    CHECK_EQ(sp.stats().resyncs, 1u);
    CHECK(sp.stats().bytes_skipped > 0);
    CHECK_EQ(sp.stats().check_failures, 0u);
    if (units.size() == 4) {
        CHECK(units[0].info.is_major_sync);
        CHECK(!units[1].info.is_major_sync);
        CHECK(units[2].info.is_major_sync);
        CHECK_EQ(units[0].stream_offset, 3u);
    }
}

TEST_CASE("access_unit", "smpte_timestamp_header") {
    std::vector<uint8_t> f = {0x01, 0x10, 0x00, 0x01, 0x00, 0x23, 0x00, 0x45, 0x00, 0x12,
                              0x00, 0x05, 0x00, 0x00, 0x00, 0x00};
    auto au = build_au({});
    f.insert(f.end(), au.begin(), au.end());
    AccessUnitSplitter sp;
    sp.push(f);
    sp.finish();
    AccessUnit u;
    CHECK(sp.next(u) == Status::Ok);
    REQUIRE(sp.smpte_timestamp().has_value());
    CHECK_EQ(sp.smpte_timestamp()->hours, 1u);
    CHECK_EQ(sp.smpte_timestamp()->minutes, 23u);
    CHECK_EQ(sp.smpte_timestamp()->seconds, 45u);
    CHECK_EQ(sp.smpte_timestamp()->frames, 12u);
    CHECK_EQ(u.stream_offset, 16u);
    CHECK_EQ(sp.stats().bytes_skipped, 0u);
}
