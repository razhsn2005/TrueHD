#include "cli_pipe.hpp"
#include "cli_test.hpp"
#include "pcm_writer.hpp"
#include "thd_test.hpp"
#include "vectors.hpp"

#include <cmath>
#include <fstream>

namespace {
using namespace thdtest::pipe;
using std::to_string;
namespace fs = std::filesystem;

struct Layout {
    const char* name;
    unsigned channels, mask;
};
constexpr Layout layouts[] = {{"mono", 1, 4}, {"stereo", 2, 3}, {"2.1", 3, 11},
                              {"3.0", 3, 7}, {"3.1", 4, 15}, {"4.0", 4, 0x107},
                              {"4.1", 5, 0x10f}, {"5.0(side)", 5, 0x607}, {"5.1(side)", 6, 0x60f}};
constexpr Layout back{"5.1", 6, 0x3f}, surround{"7.1", 8, 0x63f};

std::string program(const char* var, const char* name) {
    const char* path = std::getenv(var);
    return quote(path ? path : name);
}
const auto ff = program("THD_FFMPEG", "ffmpeg");
const auto probe = program("THD_FFPROBE", "ffprobe");

Bytes signal(unsigned rate, unsigned bits, unsigned channels) {
    Bytes pcm;
    for (unsigned i = 0; i < rate / 25; ++i) { // 48 complete AUs
        for (unsigned c = 0; c < channels; ++c) {
            const double phase = 6.283185307179586 * (211 + 97 * c) * i / rate + 0.37 * c;
            const auto v = std::lround(((1 << (bits - 1)) - 1) * 0.94 * std::sin(phase));
            for (unsigned b = 0; b < bits; b += 8)
                pcm.push_back(static_cast<unsigned char>(static_cast<unsigned long>(v) >> b));
        }
    }
    return pcm;
}

void check_file(const fs::path& file, Layout layout, unsigned rate, unsigned bits,
                const Bytes& expected, bool keep = false) {
    Bytes data;
    REQUIRE(thdtest::read_file(file.string(), data));
    const bool w64 = file.extension() == ".w64";
    const std::string tag = "fmt ";
    const auto fmt = std::search(data.begin(), data.end(), tag.begin(), tag.end());
    REQUIRE(data.end() - fmt >= 64);
    const auto mask = fmt + (w64 ? 24 : 8) + 20;
    const unsigned wanted = keep && layout.channels == 8 ? 0 : layout.mask;
    for (unsigned i = 0; i < 4; ++i)
        CHECK_EQ(mask[i], (wanted >> (8 * i)) & 255);
    // All fixtures have an integral number of 8-byte blocks, including W64.
    REQUIRE(data.size() > expected.size());
    CHECK(std::equal(expected.rbegin(), expected.rend(), data.rbegin()));
    const auto info = run(probe + " -v error -show_entries stream=sample_rate,channels,channel_layout,bits_per_sample"
                          " -of default=nw=1 " + quote(file.string()));
    REQUIRE(info.code == 0);
    auto meta = info.text();
    std::erase(meta, '\r');
    CHECK(meta.find("sample_rate=" + to_string(rate) + "\n") != std::string::npos);
    CHECK(meta.find("channels=" + to_string(layout.channels) + "\n") != std::string::npos);
    CHECK(meta.find("bits_per_sample=" + to_string(bits) + "\n") != std::string::npos);
    CHECK(meta.find(std::string("channel_layout=") + (wanted ? layout.name : "unknown") + "\n") != std::string::npos);
    const auto read = run(ff + " -v error -i " + quote(file.string()) + " -f s" + to_string(bits) + "le -");
    CHECK_EQ(read.code, 0u);
    CHECK(read.bytes == expected);
}

void containers(const fs::path& dir, const std::string& path, Layout layout, unsigned rate,
                unsigned bits, const Bytes& expected, int status) {
    for (const std::string ext : {"wav", "rf64", "w64", "keep.wav"}) {
        const bool keep = ext == "keep.wav";
        const auto file = dir / ("out." + ext);
        const auto out = run(cli + " decode " + quote(path) + " " + quote(file.string()) +
                             " --presentation best8 --bits " + to_string(bits) + (keep ? " --keep-order" : ""));
        REQUIRE(out.code == static_cast<DWORD>(status));
        if (keep && layout.channels == 8) {
            Bytes raw = expected;
            const auto pair = bits / 4;
            for (std::size_t i = 2 * pair; i < raw.size(); i += 4 * pair)
                std::swap_ranges(raw.begin() + i, raw.begin() + i + pair, raw.begin() + i + pair);
            check_file(file, layout, rate, bits, raw, true);
        } else {
            check_file(file, layout, rate, bits, expected, keep);
        }
        REQUIRE(fs::remove(file));
    }
}

void back_mapping(const fs::path& dir, unsigned rate, unsigned bits) {
    using namespace thd;
    using namespace thd::pcm;
    MajorSyncInfo m{};
    m.substreams = 3;
    m.substream_info = 0x7c;
    m.format_info.presentation_channel_assignment_6ch = 0xf;
    m.format_info.presentation_channel_assignment_8ch = 0x47;
    const auto pres = describe_presentations(m);
    REQUIRE(pres[1].present && pres[2].present);
    using K = ChannelKind;
    const std::vector<ChannelLabel> side = {{K::L}, {K::R}, {K::C}, {K::LFE}, {K::Ls}, {K::Rs}};
    const std::vector<ChannelLabel> rear = {{K::L}, {K::R}, {K::C}, {K::LFE}, {K::Lb}, {K::Rb}};
    CHECK(pres[1].channels == side);
    CHECK(pres[2].channels == rear);
    CHECK_EQ(map_channels(side, false).mask, 0x60fu);
    const auto mapping = map_channels(pres[2].channels, false);
    CHECK_EQ(mapping.mask, back.mask);
    CHECK(mapping.file_labels == rear);
    CHECK(mapping.order == std::vector<unsigned>({0, 1, 2, 3, 4, 5}));
    CHECK_EQ(map_channels(rear, true).mask, back.mask);

    const auto source = signal(rate, bits, back.channels);
    std::vector<int32_t> samples;
    for (std::size_t i = 0; i < source.size(); i += bits / 8) {
        uint32_t v = 0;
        for (unsigned b = 0; b < bits; b += 8)
            v |= uint32_t{source[i + b / 8]} << (32 - bits + b);
        samples.push_back(static_cast<int32_t>(v) >> 8);
    }
    for (auto c : {Container::Wav, Container::Rf64, Container::W64}) {
        MemorySink sink;
        PcmWriter writer;
        REQUIRE(writer.open(sink, c, Format{rate, 6, bits, bits, mapping.mask}) == WriteStatus::Ok);
        REQUIRE(writer.write_frames(samples.data(), rate / 25) == WriteStatus::Ok);
        REQUIRE(writer.close() == WriteStatus::Ok);
        const auto file = dir / ("back." + std::string(thd::pcm::to_string(c)));
        std::ofstream stream(file, std::ios::binary);
        stream.write(reinterpret_cast<const char*>(sink.bytes.data()), static_cast<std::streamsize>(sink.bytes.size()));
        stream.close();
        REQUIRE(stream.good());
        check_file(file, back, rate, bits, source);
        REQUIRE(fs::remove(file));
    }
}

void synthetic(const fs::path& dir, Layout layout, unsigned rate, unsigned depth) {
    std::printf("PROFILE %u/%u %s\n", rate, depth, layout.name);
    std::fflush(stdout);
    const auto source = signal(rate, depth, layout.channels);
    const auto path = (dir / (to_string(rate) + "-" + to_string(depth) + "-" + layout.name + ".thd")).string();
    const auto channels = quote(layout.name);
    const auto encoded = run(ff + " -v error -f s" + to_string(depth) + "le -ar " + to_string(rate) +
                             " -ch_layout " + channels + " -i - -c:a truehd -strict experimental -ch_layout " +
                             channels + " -sample_fmt " + (depth == 16 ? "s16p" : "s32p") + " " + quote(path), source);
    REQUIRE(encoded.code == 0);
    const auto info = run(cli + " info " + quote(path));
    CHECK_EQ(info.code, 0u);
    CHECK(info.text().find("Access unit:        " + to_string(rate / 1200) + " samples") != std::string::npos);
    const auto decode = cli + " decode " + quote(path) + " - --format raw --bits ";
    const auto ref = ff + " -v error -f truehd ";
    for (unsigned bits : {16u, 24u, 32u}) {
        const auto width = to_string(bits);
        const auto out = run(decode + width + " --presentation best8");
        if (depth > bits) {
            CHECK_EQ(out.code, 7u);
            CHECK(out.bytes.empty());
            continue;
        }
        const auto pcm = run(ref + "-i " + quote(path) + " -f s" + width + "le -");
        REQUIRE(pcm.code == 0);
        CHECK_EQ(pcm.bytes.size(), rate / 25 * layout.channels * (bits / 8));
        if (depth == bits)
            CHECK(pcm.bytes == source);
        CHECK_EQ(out.code, 0u);
        CHECK(out.bytes == pcm.bytes);
        containers(dir, path, layout, rate, bits, pcm.bytes, 0);
    }
    for (const std::string request : {"6", "2"}) {
        const auto out = run(decode + "32 --presentation " + request);
        const auto pcm = run(ref + "-downmix " + quote(request == "6" ? "5.1(side)" : "stereo") +
                             " -i " + quote(path) + " -f s32le -");
        REQUIRE(pcm.code == 0 && !pcm.bytes.empty());
        CHECK_EQ(out.code, 0u);
        CHECK(out.bytes == pcm.bytes);
    }
}
} // namespace

TEST_CASE("profiles", "elementary_matrix") {
    const auto version = run(ff + " -version");
    if (version.launch_error == ERROR_FILE_NOT_FOUND || version.launch_error == ERROR_PATH_NOT_FOUND)
        SKIP("ffmpeg missing");
    REQUIRE(version.code == 0);
    thdtest::ScratchDir dir;
    REQUIRE(!dir.path.empty());
    for (unsigned rate : {48000u, 96000u, 192000u})
        for (unsigned depth : {16u, 24u}) {
            back_mapping(dir.path, rate, depth);
            for (auto layout : layouts)
                synthetic(dir.path, layout, rate, depth);
        }

    for (const char* name : {"atmos.thd", "truehd_5.1.raw", "samples/ff7.thd", "samples/vc1.thd"}) {
        const auto path = thdtest::vector_path(name);
        if (!fs::exists(path))
            continue; // Optional local corpus. CLI pipes covers raw downmixes.
        const bool eight = std::string_view(name) == "atmos.thd";
        for (unsigned bits : {16u, 24u, 32u}) {
            if (eight && bits == 16)
                continue;
            const auto pcm = run(ff + " -v error -f truehd -i " + quote(path) + " -f s" + to_string(bits) + "le -");
            REQUIRE(pcm.code == 0 && !pcm.bytes.empty());
            containers(dir.path, path, eight ? surround : layouts[8], 48000, bits, pcm.bytes, thdtest::decode_exit(name));
        }
    }
}
