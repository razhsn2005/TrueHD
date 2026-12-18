#include "cli_pipe.hpp"
#include "cli_test.hpp"
#include "parser.hpp"
#include "pcm_reader.hpp"
#include "thd_test.hpp"
#include "vectors.hpp"

#include <algorithm>
#include <memory>

namespace {
using namespace thdtest::pipe;
using namespace thd::pcm;
using Samples = std::vector<int32_t>;

bool save(const std::string& path, const Bytes& bytes) {
    auto* f = std::fopen(path.c_str(), "wb");
    if (!f)
        return false;
    const bool ok = bytes.empty() || std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
    return std::fclose(f) == 0 && ok;
}

Bytes pcm_bytes(Container type, Format format, const Samples& samples) {
    MemorySink sink;
    PcmWriter writer;
    CHECK(writer.open(sink, type, format) == WriteStatus::Ok);
    CHECK(writer.write_frames(samples.data(), samples.size() / format.channels) == WriteStatus::Ok);
    CHECK(writer.close() == WriteStatus::Ok);
    return sink.bytes;
}

void round_trip(Container type, Format fmt, const std::string& args, bool wrap = false) {
    thdtest::ScratchDir dir;
    REQUIRE(!dir.path.empty());
    const auto in = (dir.path / "input PCM.bin").string();
    const auto out = (dir.path / "encoded audio.thd").string();
    const unsigned frames = wrap ? 72007 : 327;
    Samples wave(frames * fmt.channels), decoded(wave.size());
    for (unsigned i = 0; i < frames; ++i) {
        for (unsigned c = 0; c < fmt.channels; ++c) {
            // The last two pairs swap between 7.1 WAVE and decoder order.
            const unsigned slot = fmt.channels == 8 && c >= 4 ? c ^ 2 : c;
            if (i % 4096 == c * 3 || i == frames - 1) {
                const int value = (int(c) + 1) * (fmt.valid_bits == 16 ? 65536 : 65537);
                decoded[i * fmt.channels + c] = wave[i * fmt.channels + slot] = c % 2 ? -value : value;
            }
        }
    }
    REQUIRE(save(in, pcm_bytes(type, fmt, wave)));
    REQUIRE(save(out, Bytes{9,8,7})); // successful atomic replacement
    const auto result = run(cli + " encode " + quote(in) + " -o " + quote(out) + " " + args);
    REQUIRE(result.code == 0 && result.bytes.empty());
    const auto verification = run(cli + " verify " + quote(out));
    REQUIRE(!verification.code && verification.text().find("[WARN]") == std::string::npos);
    CHECK(verification.text().find("0 units over") != std::string::npos);
    const auto raw = run(cli + " decode " + quote(out) + " - --format raw --bits " +
                         std::to_string(fmt.container_bits) + " --require-verified");
    REQUIRE(!raw.code && raw.bytes == pcm_bytes(Container::Raw, fmt, decoded));

    Bytes stream;
    REQUIRE(thdtest::read_file(out, stream));
    if (args.find("--mode literal") != std::string::npos)
        CHECK_EQ(stream.size(), 9u * 170 + 46 * 2 + 4);
    if (wrap) {
        thd::StreamParser p;
        p.push(stream);
        p.finish();
        thd::ParsedAccessUnit u;
        unsigned index = 0;
        while (p.next(u) == thd::Status::Ok) {
            CHECK_EQ(u.au.info.is_major_sync, index % 128 == 0);
            if (u.au.info.is_major_sync) {
                CHECK_EQ(u.au.info.major.flags, 0);
                CHECK(u.au.info.major.peak_data_rate <= 1000);
            }
            CHECK_EQ(u.output_time, 65536 + index * 80);
            ++index;
        }
        CHECK_EQ(index, 901u);
        CHECK_EQ(p.stats().major_syncs, 8u);
        CHECK_EQ(p.stats().samples, frames);
        CHECK_EQ(p.stats().timing.input_timing_nonmonotonic, 0u);
    }
    if (fmt.channels == 8) {
        const auto path = (dir.path / "roundtrip.wav").string();
        REQUIRE(!run(cli + " decode " + quote(out) + " " + quote(path) + " --bits 24 --require-verified").code);
        std::unique_ptr<std::FILE, decltype(&std::fclose)> f(std::fopen(path.c_str(), "rb"), std::fclose);
        PcmReader reader;
        REQUIRE(f && reader.open(f.get()) == ReadStatus::Ok);
        REQUIRE(reader.format().channel_mask == 0x63f && reader.frames_remaining() == frames);
        Samples check(decoded.size());
        std::size_t read = 0;
        REQUIRE(reader.read_frames(check, read) == ReadStatus::Ok && read == frames && check == decoded);
    }
}

TEST_CASE("cli_encode", "stereo") {
    round_trip(Container::Raw, {48000,2,16,16,3},
               "--mode literal --rate 48000 --channels 2 --bits 16 --layout stereo");
    round_trip(Container::Wav, {48000,2,24,24}, "--mode compressed");
    round_trip(Container::Raw, {48000,2,32,24,3},
               "--input-format raw --rate 48000 --channels 2 --bits 32 --layout stereo");
}

#if __has_include("pacer.hpp")
TEST_CASE("cli_encode", "surround_and_clock_wrap") {
    round_trip(Container::Rf64, {48000,6,24,24,0x60f}, "--layout 5.1-side");
    round_trip(Container::W64, {48000,6,16,16,0x03f}, "--layout 5.1-back");
    round_trip(Container::Wav, {96000,8,24,24,0x63f}, "--cadence 128 --variable-pacing --max-peak 1000", true);
    round_trip(Container::Raw, {48000,8,24,24,0x63f},
               "--rate 48000 --channels 8 --bits 24 --layout 7.1");
}

TEST_CASE("cli_encode", "failure_does_not_publish") {
    thdtest::ScratchDir dir;
    REQUIRE(!dir.path.empty());
    const auto in = (dir.path / "noise.raw").string();
    const auto out = (dir.path / "failed.thd").string();
    const auto command = cli + " encode " + quote(in) + " -o " + quote(out);
    const std::string opts = " --input-format raw --bits 24 --rate 192000 --channels 6 --layout 5.1-side";
    REQUIRE(save(in, {}));
    CHECK(run(command + opts).code == 8);
    CHECK(!std::filesystem::exists(out));
    CHECK(run(command + " --rate 48000 --channels 2 --bits 16").code == 2);
    CHECK(run(command + opts + " --cadence 129").code == 2);
    CHECK(run(command + opts + " --max-peak 1501").code == 2);
    CHECK(run(command + opts + " --cadence 8x").code == 2);
    Bytes noise(128 * 160 * 6 * 3);
    std::mt19937 rng(947);
    for (auto& b : noise)
        b = static_cast<uint8_t>(rng());
    REQUIRE(save(in, noise));
    CHECK(run(command + " --rate 192000 --channels 8 --bits 24 --layout 7.1").code == 2);
    CHECK(!std::filesystem::exists(out));
    CHECK(run(command + opts).code == 8);
    CHECK(!std::filesystem::exists(out));
    const Bytes sentinel{1,2,3};
    REQUIRE(save(out, sentinel));
    CHECK(run(command + opts + " --mode literal").code == 8);
    Bytes check;
    CHECK(thdtest::read_file(out, check) && check == sentinel);
    CHECK(run(cli + " encode " + quote(in) + " -o " + quote(in) + opts).code == 4);
    CHECK(thdtest::read_file(in, check) && check == noise);
    CHECK_EQ(std::distance(std::filesystem::directory_iterator(dir.path), std::filesystem::directory_iterator{}), 2);
}
#endif
} // namespace
