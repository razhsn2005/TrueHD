// PCM containers: byte-level header checks, sample serialisation, size
// boundaries (simulated, no multi-gigabyte fixtures), channel mapping.
#include <cstring>
#include <string>
#include <vector>

#include "pcm_writer.hpp"
#include "thd_test.hpp"

using namespace thd;
using namespace thd::pcm;

namespace {
uint16_t le16(const std::vector<uint8_t>& b, std::size_t at) {
    return static_cast<uint16_t>(b[at] | b[at + 1] << 8);
}
uint32_t le32(const std::vector<uint8_t>& b, std::size_t at) {
    return static_cast<uint32_t>(b[at]) | static_cast<uint32_t>(b[at + 1]) << 8 |
           static_cast<uint32_t>(b[at + 2]) << 16 | static_cast<uint32_t>(b[at + 3]) << 24;
}
uint64_t le64(const std::vector<uint8_t>& b, std::size_t at) {
    return le32(b, at) | static_cast<uint64_t>(le32(b, at + 4)) << 32;
}
bool tag(const std::vector<uint8_t>& b, std::size_t at, const char* t) { return std::memcmp(&b[at], t, 4) == 0; }

// Locate a RIFF chunk by id; returns offset of its header or 0.
std::size_t find_chunk(const std::vector<uint8_t>& b, const char* id) {
    std::size_t p = 12;
    while (p + 8 <= b.size()) {
        if (tag(b, p, id))
            return p;
        p += 8 + le32(b, p + 4) + (le32(b, p + 4) & 1);
    }
    return 0;
}

std::vector<uint8_t> write_file(Container c, const Format& f, const std::vector<int32_t>& s, std::string comment = {},
                                WriteStatus* st = nullptr) {
    MemorySink sink;
    PcmWriter w;
    WriteStatus r = w.open(sink, c, f, comment);
    if (r == WriteStatus::Ok)
        r = w.write_frames(s.data(), s.size() / f.channels);
    if (r == WriteStatus::Ok)
        r = w.close();
    if (st)
        *st = r;
    return sink.bytes;
}

const uint8_t kPcmGuid[16] = {0x01, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71};
} // namespace

TEST_CASE("pcm", "wav_16bit_stereo_plain_pcm") {
    Format f;
    f.channels = 2;
    f.container_bits = f.valid_bits = 16;
    const std::vector<int32_t> s = {0x123400, -0x100, 0x7FFF00, -0x800000};
    const auto b = write_file(Container::Wav, f, s);
    REQUIRE(b.size() > 44);
    CHECK(tag(b, 0, "RIFF") && tag(b, 8, "WAVE"));
    CHECK_EQ(le32(b, 4), b.size() - 8);
    CHECK(tag(b, 12, "JUNK"));
    CHECK_EQ(le32(b, 16), 28u);
    const std::size_t fmt = find_chunk(b, "fmt ");
    REQUIRE(fmt);
    CHECK_EQ(le32(b, fmt + 4), 16u);
    CHECK_EQ(le16(b, fmt + 8), 1u);        // WAVE_FORMAT_PCM
    CHECK_EQ(le16(b, fmt + 10), 2u);
    CHECK_EQ(le32(b, fmt + 12), 48000u);
    CHECK_EQ(le32(b, fmt + 16), 48000u * 4);
    CHECK_EQ(le16(b, fmt + 20), 4u);
    CHECK_EQ(le16(b, fmt + 22), 16u);
    const std::size_t data = find_chunk(b, "data");
    REQUIRE(data);
    CHECK_EQ(le32(b, data + 4), 8u);
    CHECK_EQ(static_cast<int16_t>(le16(b, data + 8)), 0x1234);
    CHECK_EQ(static_cast<int16_t>(le16(b, data + 10)), -1);
    CHECK_EQ(static_cast<int16_t>(le16(b, data + 12)), 0x7FFF);
    CHECK_EQ(static_cast<int16_t>(le16(b, data + 14)), -0x8000);
}

TEST_CASE("pcm", "wav_extensible_24bit_with_mask_and_comment") {
    Format f;
    f.channels = 6;
    f.channel_mask = 0x60F;
    const std::vector<int32_t> s = {1, -1, 0x7FFFFF, -0x800000, 0x123456, 0};
    const auto b = write_file(Container::Wav, f, s, "hello");
    const std::size_t fmt = find_chunk(b, "fmt ");
    REQUIRE(fmt);
    CHECK_EQ(le32(b, fmt + 4), 40u);
    CHECK_EQ(le16(b, fmt + 8), 0xFFFEu);
    CHECK_EQ(le16(b, fmt + 20), 18u);      // block align
    CHECK_EQ(le32(b, fmt + 16), 48000u * 18);
    CHECK_EQ(le16(b, fmt + 22), 24u);
    CHECK_EQ(le16(b, fmt + 24), 22u);      // cbSize
    CHECK_EQ(le16(b, fmt + 26), 24u);      // valid bits
    CHECK_EQ(le32(b, fmt + 28), 0x60Fu);
    CHECK(std::memcmp(&b[fmt + 32], kPcmGuid, 16) == 0);
    const std::size_t list = find_chunk(b, "LIST");
    REQUIRE(list);
    CHECK(tag(b, list + 8, "INFO") && tag(b, list + 12, "ICMT"));
    CHECK(std::memcmp(&b[list + 20], "hello", 6) == 0);
    const std::size_t data = find_chunk(b, "data");
    REQUIRE(data);
    CHECK_EQ(le32(b, data + 4), 18u);
    const uint8_t expect[18] = {1, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x7F, 0, 0, 0x80, 0x56, 0x34, 0x12, 0, 0, 0};
    CHECK(std::memcmp(&b[data + 8], expect, 18) == 0);
    CHECK_EQ(le32(b, 4), b.size() - 8);
}

TEST_CASE("pcm", "bit_depth_guards_and_20_in_24") {
    Format f;
    f.channels = 1;
    f.valid_bits = 20;
    WriteStatus st;
    auto b = write_file(Container::Wav, f, {0x123450, -0x10}, {}, &st);
    CHECK(st == WriteStatus::Ok);
    const std::size_t fmt = find_chunk(b, "fmt ");
    CHECK_EQ(le16(b, fmt + 8), 0xFFFEu);
    CHECK_EQ(le16(b, fmt + 22), 24u);
    CHECK_EQ(le16(b, fmt + 26), 20u);
    write_file(Container::Wav, f, {0x123451}, {}, &st);
    CHECK(st == WriteStatus::DataLoss);    // low 4 bits not zero
    Format f16;
    f16.channels = 1;
    f16.container_bits = f16.valid_bits = 16;
    write_file(Container::Wav, f16, {0x100, 0x180}, {}, &st);
    CHECK(st == WriteStatus::DataLoss);    // 0x180 needs more than 16 bits
    Format f24;
    f24.channels = 1;
    write_file(Container::Wav, f24, {0x800000}, {}, &st);
    CHECK(st == WriteStatus::DataLoss);    // outside 24-bit range
    Format f32;
    f32.channels = 1;
    f32.container_bits = 32;
    f32.valid_bits = 32;
    b = write_file(Container::Wav, f32, {-2}, {}, &st);
    CHECK(st == WriteStatus::Ok);
    const std::size_t data = find_chunk(b, "data");
    CHECK_EQ(le32(b, data + 8), 0xFFFFFE00u); // MSB-aligned
    Format bad;
    bad.container_bits = 24;
    bad.valid_bits = 16;
    CHECK(!bad.valid());
}

TEST_CASE("pcm", "odd_data_size_is_padded") {
    Format f;
    f.channels = 1; // 3-byte frames
    const auto b = write_file(Container::Wav, f, {1, 2, 3});
    const std::size_t data = find_chunk(b, "data");
    CHECK_EQ(le32(b, data + 4), 9u);
    CHECK_EQ(b.size(), data + 8 + 9 + 1);
    CHECK_EQ(le32(b, 4), b.size() - 8);
}

TEST_CASE("pcm", "w64_structure") {
    Format f;
    f.channels = 2;
    const auto b = write_file(Container::W64, f, {1, 2, 3}, "ignored"); // 1.5 frames -> 1 frame written
    // riff GUID, size = whole file
    const uint8_t riff[16] = {0x72, 0x69, 0x66, 0x66, 0x2E, 0x91, 0xCF, 0x11,
                              0xA5, 0xD6, 0x28, 0xDB, 0x04, 0xC1, 0x00, 0x00};
    CHECK(std::memcmp(&b[0], riff, 16) == 0);
    CHECK_EQ(le64(b, 16), b.size());
    CHECK(std::memcmp(&b[24], "wave", 4) == 0);
    CHECK(std::memcmp(&b[40], "fmt ", 4) == 0);
    CHECK_EQ(le64(b, 56), 24u + 40u);
    CHECK_EQ(le16(b, 64), 0xFFFEu);
    CHECK(std::memcmp(&b[104], "data", 4) == 0);
    CHECK_EQ(le64(b, 120), 24u + 6u);
    CHECK_EQ(b.size() % 8, 0u);
    CHECK_EQ(b.size(), 128u + 8u); // 6 data bytes + 2 padding
}

TEST_CASE("pcm", "rf64_ds64_fields") {
    Format f;
    f.channels = 2;
    const auto b = write_file(Container::Rf64, f, {1, 2, 3, 4});
    CHECK(tag(b, 0, "RF64"));
    CHECK_EQ(le32(b, 4), 0xFFFFFFFFu);
    CHECK(tag(b, 12, "ds64"));
    CHECK_EQ(le32(b, 16), 28u);
    CHECK_EQ(le64(b, 20), b.size() - 8); // riffSize
    CHECK_EQ(le64(b, 28), 12u);          // dataSize
    CHECK_EQ(le64(b, 36), 2u);           // sampleCount (frames)
    CHECK_EQ(le32(b, 44), 0u);           // table length
    const std::size_t data = find_chunk(b, "data");
    REQUIRE(data);
    CHECK_EQ(le32(b, data + 4), 0xFFFFFFFFu);
}

TEST_CASE("pcm", "large_size_calculations") {
    Format f;
    f.channels = 8;
    const std::size_t h = header_size(Container::Wav, f, "x");
    CHECK_EQ(h, header_size(Container::Rf64, f, "x")); // in-place promotion possible
    const uint64_t max = max_riff_data_bytes(h);
    CHECK(max + (h - 8) + 1 <= 0xFFFFFFFFull);         // RIFF size incl. pad byte fits
    // 5 GiB as RF64
    const uint64_t big = 5ull << 30;
    auto hb = build_header(Container::Wav, f, big, "x", true);
    CHECK_EQ(hb.size(), h);
    CHECK(tag(hb, 0, "RF64"));
    CHECK_EQ(le64(hb, 20), h - 8 + big);
    CHECK_EQ(le64(hb, 28), big);
    CHECK_EQ(le64(hb, 36), big / f.block_align());
    // At the boundary the writer keeps RIFF; one block more promotes to RF64.
    for (uint64_t extra : {uint64_t{0}, uint64_t{24}}) {
        MemorySink sink;
        PcmWriter w;
        REQUIRE(w.open(sink, Container::Wav, f, "x") == WriteStatus::Ok);
        const uint64_t virt = (max / 24) * 24 + extra;
        w.debug_add_virtual_data(virt);
        REQUIRE(w.close() == WriteStatus::Ok);
        const bool should_promote = virt > max;
        CHECK_EQ(w.promoted_to_rf64(), should_promote);
        CHECK(tag(sink.bytes, 0, should_promote ? "RF64" : "RIFF"));
        if (!should_promote) {
            CHECK_EQ(le32(sink.bytes, 4), static_cast<uint32_t>(h - 8 + virt));
        } else {
            CHECK_EQ(le64(sink.bytes, 28), virt);
        }
    }
    // W64 sizes are 64-bit.
    MemorySink sink;
    PcmWriter w;
    REQUIRE(w.open(sink, Container::W64, f) == WriteStatus::Ok);
    w.debug_add_virtual_data(big);
    REQUIRE(w.close() == WriteStatus::Ok);
    CHECK_EQ(le64(sink.bytes, 16), 128u + big);
    CHECK_EQ(le64(sink.bytes, 120), 24u + big);
}

TEST_CASE("pcm", "large_headers") {
    Format f;
    const auto limit = max_riff_data_bytes(104);
    CHECK_EQ(limit, 0xffffff9eULL);
    for (uint64_t n : {limit - 1, limit, limit + 1}) {
        MemorySink sink;
        PcmWriter w;
        REQUIRE(w.open(sink, Container::Wav, f) == WriteStatus::Ok);
        w.debug_add_virtual_data(n);
        REQUIRE(w.close() == WriteStatus::Ok);
        CHECK_EQ(w.promoted_to_rf64(), n > limit);
        CHECK_EQ(le32(sink.bytes, 4), n > limit ? UINT32_MAX : UINT32_MAX - 1);
    }
    for (uint64_t n : {0xfffffff8ULL, 0xffffffffULL, 0x100000000ULL, 0x100000018ULL, 0x600000006ULL}) {
        for (auto c : {Container::Wav, Container::Rf64, Container::W64}) {
            MemorySink sink;
            PcmWriter w;
            REQUIRE(w.open(sink, c, f) == WriteStatus::Ok);
            w.debug_add_virtual_data(n);
            REQUIRE(w.close() == WriteStatus::Ok);
            const auto& b = sink.bytes;
            if (c == Container::W64) {
                REQUIRE(b.size() == 128 + (8 - n % 8) % 8);
                CHECK(tag(b, 40, "fmt ") && tag(b, 104, "data"));
                CHECK_EQ(le64(b, 16), b.size() + n);
                CHECK_EQ(le64(b, 56), 64u);
                CHECK_EQ(le64(b, 120), 24 + n);
            } else {
                REQUIRE(b.size() == 104 + n % 2);
                CHECK(tag(b, 0, "RF64") && tag(b, 12, "ds64") && tag(b, 96, "data"));
                CHECK_EQ(le32(b, 4), UINT32_MAX);
                CHECK_EQ(le32(b, 100), UINT32_MAX);
                CHECK_EQ(le64(b, 20), b.size() - 8 + n);
                CHECK_EQ(le64(b, 28), n);
                CHECK_EQ(le64(b, 36), n / 6);
            }
        }
    }
}

TEST_CASE("pcm", "counter_overflow") {
    const int32_t frame[2]{};
    for (auto c : {Container::Raw, Container::Rf64, Container::W64}) {
        MemorySink sink;
        PcmWriter w;
        REQUIRE(w.open(sink, c, Format{}) == WriteStatus::Ok);
        CHECK(w.write_frames(frame, SIZE_MAX / 2 + 1) == WriteStatus::TooLarge);
        const auto initial = sink.bytes;
        w.debug_add_virtual_data(UINT64_MAX - initial.size() - 1);
        CHECK(w.write_frames(frame, 1) == WriteStatus::TooLarge);
        CHECK(sink.bytes == initial);
        CHECK_EQ(w.frames_written(), 0u);
    }
}

TEST_CASE("pcm", "non_seekable_outputs") {
    struct PipeSink : ByteSink {
        std::vector<uint8_t> b;
        bool write(const uint8_t* d, std::size_t n) override { b.insert(b.end(), d, d + n); return true; }
        bool seekable() const override { return false; }
        bool seek(uint64_t) override { return false; }
    } pipe;
    Format f;
    PcmWriter w;
    CHECK(w.open(pipe, Container::W64, f) == WriteStatus::NotSeekable);
    CHECK(w.open(pipe, Container::Rf64, f) == WriteStatus::NotSeekable);
    REQUIRE(w.open(pipe, Container::Wav, f) == WriteStatus::Ok);
    CHECK_EQ(le32(pipe.b, 4), 0xFFFFFFFFu); // unknown RIFF size
    const std::size_t data = find_chunk(pipe.b, "data");
    REQUIRE(data);
    CHECK_EQ(le32(pipe.b, data + 4), 0xFFFFFFFFu);
    const auto initial = pipe.b;
    const auto limit = max_riff_data_bytes(initial.size());
    w.debug_add_virtual_data(limit - limit % f.block_align());
    const int32_t frame[2]{};
    CHECK(w.write_frames(frame, 1) == WriteStatus::TooLarge);
    CHECK(pipe.b == initial);
    CHECK(w.close() == WriteStatus::Ok);
}

TEST_CASE("pcm", "channel_mapping") {
    using K = ChannelKind;
    auto L = [](K k, uint8_t i = 0) { return ChannelLabel{k, i}; };
    // 7.1 in S1 order -> WAVE order FL FR FC LFE BL BR SL SR
    auto m = map_channels({L(K::L), L(K::R), L(K::C), L(K::LFE), L(K::Ls), L(K::Rs), L(K::Lb), L(K::Rb)});
    CHECK_EQ(m.mask, 0x63Fu);
    CHECK(m.reordered);
    const std::vector<unsigned> expect = {0, 1, 2, 3, 6, 7, 4, 5};
    CHECK(m.order == expect);
    CHECK(m.file_labels[4] == L(K::Lb));
    // 5.1 already in mask order
    m = map_channels({L(K::L), L(K::R), L(K::C), L(K::LFE), L(K::Ls), L(K::Rs)});
    CHECK_EQ(m.mask, 0x60Fu);
    CHECK(!m.reordered);
    // keep decoder order: 5.1 keeps its mask, 7.1 loses it
    CHECK_EQ(map_channels({L(K::L), L(K::R), L(K::C), L(K::LFE), L(K::Ls), L(K::Rs)}, true).mask, 0x60Fu);
    m = map_channels({L(K::L), L(K::R), L(K::C), L(K::LFE), L(K::Ls), L(K::Rs), L(K::Lb), L(K::Rb)}, true);
    CHECK_EQ(m.mask, 0u);
    CHECK(!m.reordered);
    // objects never get a speaker mask and are never reordered
    m = map_channels({L(K::LFE), L(K::Object, 1), L(K::Object, 2)});
    CHECK_EQ(m.mask, 0u);
    CHECK(!m.reordered);
    CHECK(!m.reason.empty());
    // labels without a WAVE position
    CHECK_EQ(map_channels({L(K::L), L(K::R), L(K::Tsl), L(K::Tsr)}).mask, 0u);
    CHECK_EQ(map_channels({L(K::Lbin), L(K::Rbin)}).mask, 0u);
    CHECK_EQ(map_channels({L(K::L), L(K::R), L(K::LFE2)}).mask, 0u);
    // mono and Lt/Rt
    CHECK_EQ(map_channels({L(K::Mono)}).mask, uint32_t{kSpkFC});
    CHECK_EQ(map_channels({L(K::Mono), L(K::Mono)}).mask, 0x3u);
    CHECK_EQ(map_channels({L(K::Lt), L(K::Rt)}).mask, 0x3u);
}
