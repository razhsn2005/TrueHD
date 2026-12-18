#include "pcm_reader.hpp"
#include "encoder.hpp"
#include "cli_test.hpp"
#include "thd_test.hpp"

#include <algorithm>
#include <array>
#include <memory>

namespace {
using namespace thd::pcm;
using Bytes = std::vector<uint8_t>;
using R = ReadStatus;

struct Input {
    thdtest::ScratchDir dir;
    std::unique_ptr<std::FILE, decltype(&std::fclose)> file{nullptr, std::fclose};
    PcmReader reader;

    std::FILE* load(const Bytes& data) {
        if (dir.path.empty())
            return nullptr;
        file.reset();
        file.reset(std::fopen((dir.path / "pcm.bin").string().c_str(), "w+b"));
        if (!file || std::fwrite(data.data(), 1, data.size(), file.get()) != data.size())
            return nullptr;
        return file.get();
    }

    R open(const Bytes& data, uint32_t mask = 0) { return reader.open(load(data), mask); }
};

void set_le(Bytes& data, std::size_t offset, uint64_t value, unsigned n = 4) {
    for (unsigned i = 0; i < n; ++i)
        data.at(offset + i) = static_cast<uint8_t>(value >> (8 * i));
}

Bytes wave(Container container, const Format& format, const std::vector<int32_t>& samples) {
    PcmWriter writer;
    MemorySink sink;
    CHECK(writer.open(sink, container, format, "metadata") == WriteStatus::Ok);
    CHECK(writer.write_frames(samples.data(), samples.size() / format.channels) == WriteStatus::Ok);
    CHECK(writer.close() == WriteStatus::Ok);
    return sink.bytes;
}

void expect_samples(PcmReader& reader, const std::vector<int32_t>& values) {
    const auto channels = reader.format().channels;
    REQUIRE(reader.frames_remaining() == values.size() / channels);
    std::vector<int32_t> frame(channels);
    std::size_t frames;
    for (std::size_t i = 0; i < values.size(); i += channels) {
        REQUIRE(reader.read_frames(frame, frames) == R::Ok && frames == 1);
        CHECK(std::equal(frame.begin(), frame.end(), values.begin() + i));
    }
    CHECK(reader.read_frames(frame, frames) == R::Ok && frames == 0);
}

TEST_CASE("pcm_reader", "containers_and_padding") {
    Input input;
    for (auto container : {Container::Wav, Container::Rf64, Container::W64}) {
        for (unsigned bits : {16u, 24u, 32u}) {
            const Format f{48000, 2, bits, std::min(24u, bits)};
            const std::vector<int32_t> values{-8388608, bits == 16 ? 8388352 : 8388607, 0, -256, 256, 0};
            auto bytes = wave(container, f, values);
            REQUIRE(input.open(bytes) == R::Ok);
            CHECK_EQ(input.reader.format().channel_mask, 3u);
            CHECK_EQ(input.reader.format().container_bits, bits);
            CHECK_EQ(input.reader.format().valid_bits, f.valid_bits);
            expect_samples(input.reader, values);
            bytes.pop_back();
            CHECK(input.open(bytes) == R::Truncated);
        }
    }
    auto bytes = wave(Container::Wav, {48000,2,16,16}, {256,-256});
    bytes.insert(bytes.begin() + 12, {'J','U','N','K',1,0,0,0,7,0,
                                      'L','I','S','T',3,0,0,0,1,2,3,0});
    set_le(bytes, 4, bytes.size() - 8);
    REQUIRE(input.open(bytes) == R::Ok);
    expect_samples(input.reader, {256,-256});
}

TEST_CASE("pcm_reader", "rf64_table_and_overflow") {
    Input input;
    auto bytes = wave(Container::Rf64, {48000,2,24,24}, {1,-1});
    // Extend ds64 by one table entry. Follow with a sentinel-sized odd JUNK chunk.
    bytes.insert(bytes.begin() + 48, {'J','U','N','K',3,0,0,0,0,0,0,0,
                                      'J','U','N','K',255,255,255,255,1,2,3,0});
    set_le(bytes, 16, 40);
    set_le(bytes, 20, bytes.size() - 8, 8);
    set_le(bytes, 44, 1);
    REQUIRE(input.open(bytes) == R::Ok);
    expect_samples(input.reader, {1,-1});
    bytes[48] = 'X';
    CHECK(input.open(bytes) == R::InvalidFormat);
    bytes[48] = 'J';
    set_le(bytes, 52, UINT64_MAX, 8);
    CHECK(input.open(bytes) == R::Truncated);
    set_le(bytes, 44, UINT32_MAX);
    CHECK(input.open(bytes) == R::InvalidFormat);
    set_le(bytes, 44, 1);
    set_le(bytes, 20, UINT64_MAX, 8);
    CHECK(input.open(bytes) == R::Truncated);
}

TEST_CASE("pcm_reader", "stream_into_encoder_across_read_boundaries") {
    Input input;
    for (unsigned depth : {16u, 24u}) {
        std::vector<int32_t> samples(2 * 3073);
        for (std::size_t i = 0; i < samples.size(); ++i)
            samples[i] = (static_cast<int32_t>(i) - 2000) * (depth == 16 ? 256 : 1);
        REQUIRE(input.open(wave(Container::Wav, {48000,2,depth,depth}, samples)) == R::Ok);
        const auto& f = input.reader.format();
        thd::enc::Encoder direct({48000,2,depth}), streamed({f.sample_rate,f.channels,f.valid_bits});
        Bytes expected, actual;
        REQUIRE(direct.push(samples, expected) == thd::enc::EncodeStatus::Ok);
        REQUIRE(direct.finish(expected) == thd::enc::EncodeStatus::Ok);
        std::vector<int32_t> chunk(2 * 2101);
        std::size_t frames;
        CHECK(input.reader.read_frames(std::span(chunk).first(3), frames) == R::InvalidBuffer);
        do {
            REQUIRE(input.reader.read_frames(chunk, frames) == R::Ok);
            REQUIRE(streamed.push(std::span(chunk).first(2 * frames), actual) == thd::enc::EncodeStatus::Ok);
        } while (frames);
        REQUIRE(streamed.finish(actual) == thd::enc::EncodeStatus::Ok);
        CHECK(actual == expected);
    }
}

TEST_CASE("pcm_reader", "mask_permutation_and_raw") {
    Input input;
    const std::vector<int32_t> file_order{1,2,3,4,7,8,5,6};
    const std::vector<int32_t> internal{1,2,3,4,5,6,7,8};
    const Format surround{96000,8,24,24,0x63f};
    REQUIRE(input.open(wave(Container::Wav, surround, file_order)) == R::Ok);
    CHECK_EQ(input.reader.format().sample_rate, 96000u);
    expect_samples(input.reader, internal);
    auto raw = wave(Container::Raw, surround, file_order);
    REQUIRE(input.reader.open_raw(input.load(raw), RawFormat::S24LE, 96000, 0x63f) == R::Ok);
    expect_samples(input.reader, internal);
    auto ambiguous = wave(Container::Wav, {48000,6,16,16}, {0,0,0,0,0,0});
    CHECK(input.open(ambiguous) == R::InvalidLayout);
    CHECK(input.open(ambiguous, 0x60f) == R::Ok);
    CHECK(input.open(ambiguous, 3) == R::InvalidLayout);
    CHECK(input.open(wave(Container::Wav, surround, file_order), 0x60f) == R::InvalidLayout);

    for (auto format : {RawFormat::S16LE, RawFormat::S24LE, RawFormat::S32LE}) {
        const unsigned bits = format == RawFormat::S16LE ? 16 : format == RawFormat::S24LE ? 24 : 32;
        const std::vector<int32_t> samples{-8388608, bits == 16 ? 8388352 : 8388607, -256, 0};
        raw = wave(Container::Raw, {48000,2,bits,std::min(bits,24u)}, samples);
        REQUIRE(input.reader.open_raw(input.load(raw), format, 48000, 3) == R::Ok);
        expect_samples(input.reader, samples);
        CHECK(input.reader.open_raw(input.load(raw), format, 0, 3) == R::InvalidFormat);
        CHECK(input.reader.open_raw(input.load(raw), format, 48000, 0) == R::InvalidLayout);
        raw.pop_back();
        CHECK(input.reader.open_raw(input.load(raw), format, 48000, 3) == R::Truncated);
    }
}

TEST_CASE("pcm_reader", "reject_malformed_formats_and_precision_loss") {
    Input input;
    const auto original = wave(Container::Wav, {48000,2,24,24,3}, {0,0});
    constexpr unsigned fmt = 56; // RIFF + reserved JUNK + fmt header
    auto floating = original;
    set_le(floating, fmt, 3, 2); // WAVE_FORMAT_IEEE_FLOAT
    CHECK(input.open(floating) == R::InvalidFormat);
    for (unsigned field : {8u, 12u, 16u, 18u, 24u}) {
        auto bytes = original;
        bytes[fmt + field] = field == 18 ? 20 : 3;
        CHECK(input.open(bytes) == R::InvalidFormat);
    }
    auto bytes = original;
    set_le(bytes, bytes.size() - 10, 5); // five bytes plus one pad byte
    CHECK(input.open(bytes) == R::Truncated);
    bytes = wave(Container::W64, {48000,2,16,16}, {0,0});
    bytes[45] ^= 1;
    CHECK(input.open(bytes) == R::InvalidFormat);
    bytes[45] ^= 1;
    set_le(bytes, 56, 23, 8);
    CHECK(input.open(bytes) == R::InvalidFormat);
    set_le(bytes, 56, UINT64_MAX, 8);
    CHECK(input.open(bytes) == R::Truncated);

    std::size_t frames;
    std::array<int32_t, 2> out;
    for (unsigned bits : {24u, 32u}) {
        bytes = wave(Container::Wav, {48000,2,bits,24,3}, {0,0});
        set_le(bytes, fmt + 18, 16, 2);
        REQUIRE(input.open(bytes) == R::Ok);
        expect_samples(input.reader, {0,0});
        bytes[bytes.size() - bits / 8] = 1;
        REQUIRE(input.open(bytes) == R::Ok);
        CHECK(input.reader.read_frames(out, frames) == R::DataLoss && frames == 0);
    }
    REQUIRE(input.reader.open_raw(input.load({1,0,0,0,0,0,0,0}), RawFormat::S32LE, 48000, 3) == R::Ok);
    CHECK(input.reader.read_frames(out, frames) == R::DataLoss && frames == 0);
}
} // namespace
