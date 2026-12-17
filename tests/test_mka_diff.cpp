#include "cli_pipe.hpp"
#include "cli_test.hpp"
#include "thd_test.hpp"
#include "vectors.hpp"
#include <array>
#include <bit>
#include <cmath>

namespace {
using namespace thdtest::pipe;
using std::to_string;

std::string program(const char* name, const char* fallback) {
    const char* path = std::getenv(name);
    return quote(path ? path : fallback);
}
const auto ff = program("THD_FFMPEG", "ffmpeg") + " -v error ";
const auto probe = program("THD_FFPROBE", "ffprobe") + " -v error ";

void compare(const std::string& name, const std::string& source, const std::string& container, bool mkv) {
    const char* requests[] = {"best8","6","2"};
    const char* downmix[] = {"", "-downmix \"5.1(side)\" ", "-downmix stereo "};
    for (unsigned k = 0; k < 3; ++k) {
        // Match the established cli_pipes speaker order.
        std::string pan;
        if (!k && name == "atmos.thd")
            pan = " -af \"pan=8c|c0=c0|c1=c1|c2=c2|c3=c3|c4=c6|c5=c7|c6=c4|c7=c5\"";
        if (!k && name == "samples/eva.thd")
            pan = " -af \"pan=7c|c0=c0|c1=c1|c2=c2|c3=c3|c4=c5|c5=c6|c6=c4\"";
        const auto options = std::string(" - --format raw --bits 32 --presentation ") + requests[k];
        const auto elementary = run(cli + " decode " + source + options);
        const auto decoded = run(cli + " decode " + container + options);
        const auto reference = run(ff + downmix[k] + "-i " + container + " -map 0:a:0" + pan + " -f s32le -");
        const bool same = decoded.bytes == elementary.bytes && decoded.bytes == reference.bytes;
        std::printf("%s %s %s exit %lu bytes %zu ref %zu %s\n", mkv ? "MKV" : "MKA", name.c_str(),
                    requests[k], decoded.code, decoded.bytes.size(), reference.bytes.size(), same ? "exact" : "DIFF");
        CHECK_EQ(elementary.code, static_cast<DWORD>(thdtest::decode_exit(name)));
        CHECK_EQ(decoded.code, (mkv || name == "spdifenc-branch-padding.thd") ? 10u : 0u);
        CHECK_EQ(reference.code, 0u);
        CHECK(!decoded.bytes.empty() && same);
    }
}

void profile(const std::string& path, unsigned rate, unsigned depth) {
    Bytes signal;
    for (unsigned i = 0; i < rate / 25; ++i) {
        for (unsigned c = 0; c < 6; ++c) {
            const double phase = 6.283185307179586 * (211 + 97 * c) * i / rate + 0.37 * c;
            const auto v = std::lround(((1 << (depth - 1)) - 1) * 0.94 * std::sin(phase));
            for (unsigned b = 0; b < depth; b += 8)
                signal.push_back(static_cast<unsigned char>(static_cast<unsigned long>(v) >> b));
        }
    }
    const auto src = quote(path + ".thd"), mka = quote(path + ".mka");
    REQUIRE(run(ff + "-f s" + to_string(depth) + "le -ar " + to_string(rate) +
                " -ch_layout \"5.1(side)\" -i - -c:a truehd -strict experimental -ch_layout \"5.1(side)\""
                " -sample_fmt " + (depth == 16 ? "s16p " : "s32p ") + src, signal).code == 0);
    REQUIRE(run(ff + "-f truehd -i " + src + " -c copy -f matroska " + mka).code == 0);
    for (unsigned bits : {16u,24u,32u}) {
        const auto opts = " - --format raw --bits " + to_string(bits);
        const auto out = run(cli + " decode " + mka + opts);
        CHECK_EQ(out.code, bits < depth ? 7u : 0u);
        if (bits < depth)
            continue;
        const auto ref = run(ff + "-i " + mka + " -f s" + to_string(bits) + "le -");
        const auto elementary = run(cli + " decode " + src + opts);
        REQUIRE(ref.code == 0 && elementary.code == 0);
        CHECK(ref.bytes == out.bytes && elementary.bytes == out.bytes);
        if (bits == depth)
            CHECK(out.bytes == signal);
    }
}

void streaming(const std::string& src) {
    // cmd.exe connects the native processes directly with a binary OS pipe.
    const auto mux = ff + "-f truehd -i " + src + " -c copy -f matroska -";
    // FFmpeg can still buffer and size the Cluster on a nonseekable mux.
    // Exercise that same byte stream with an unknown Cluster size as well.
    auto live = run(mux);
    REQUIRE(live.code == 0);
    constexpr std::array<uint8_t,4> cluster{0x1f,0x43,0xb6,0x75};
    auto it = std::search(live.bytes.begin(), live.bytes.end(), cluster.begin(), cluster.end());
    REQUIRE(live.bytes.end() - it > 4);
    it += 4;
    const int width = std::countl_zero(*it) + 1;
    REQUIRE(width <= 8 && live.bytes.end() - it >= width);
    *it = static_cast<uint8_t>(255 >> (width - 1));
    std::fill(it + 1, it + width, 255);
    Bytes raw;
    REQUIRE(thdtest::read_file(thdtest::vector_path("atmos.thd"), raw));
    for (std::string cmd : {"decode","info","verify","inspect","scan"}) {
        const auto opts = cmd == "decode" ? " - --format raw --bits 32 --presentation best8" : "";
        const auto consumer = cli + " " + cmd + " -";
        const auto pipe = run("cmd.exe /d /s /c \"" + mux + " | " + consumer + opts + "\"");
        const auto expected = run(consumer + opts, raw);
        const auto unknown = run(consumer + opts, live.bytes);
        CHECK_EQ(expected.code, 0u);
        CHECK_EQ(unknown.code, 0u);
        CHECK_EQ(pipe.code, 0u);
        CHECK(!pipe.bytes.empty());
        CHECK(pipe.bytes == expected.bytes);
        CHECK(unknown.bytes == expected.bytes);
    }
}
} // namespace

TEST_CASE("long_streams", "clock_wrap_and_clusters") {
    const auto version = run(ff + "-version");
    if (version.launch_error == ERROR_FILE_NOT_FOUND || version.launch_error == ERROR_PATH_NOT_FOUND)
        SKIP("ffmpeg unavailable");
    REQUIRE(version.code == 0);
    thdtest::ScratchDir dir;
    REQUIRE(!dir.path.empty());
    for (unsigned rate : {192000u, 96000u}) {
        const unsigned samples = rate == 192000 ? 384000 : 144000;
        // Exercise the low bit on the first ramp. Quantize the other five
        // to keep the experimental encoder within its declared peak at 192 kHz.
        Bytes signal;
        signal.reserve(samples * 18);
        for (unsigned i = 0; i < samples; ++i)
            for (unsigned c = 0; c < 6; ++c) {
                const unsigned phase = (i + c * 101) % 2048;
                const unsigned slope = c ? (62 - c) * 256 : 16001;
                const unsigned v = (phase < 1024 ? phase : 2048 - phase) * slope - 8192000;
                for (unsigned shift : {0u, 8u, 16u})
                    signal.push_back(static_cast<uint8_t>(v >> shift));
            }
        const auto base = (dir.path / to_string(rate)).string();
        const auto src = quote(base + ".thd"), mka = quote(base + ".mka");
        REQUIRE(run(ff + "-f s24le -ar " + to_string(rate) +
                    " -ch_layout \"5.1(side)\" -i - -c:a truehd -strict experimental"
                    " -ch_layout \"5.1(side)\" -sample_fmt s32p " + src, signal).code == 0);
        Bytes raw;
        REQUIRE(thdtest::read_file(base + ".thd", raw));
        unsigned units = 0, wraps = 0, last = 0;
        for (size_t p = 0; p < raw.size(); ++units) {
            REQUIRE(raw.size() - p >= 4);
            const unsigned len = 2u * ((raw[p] & 15u) * 256 + raw[p+1]);
            REQUIRE(len >= 4 && len <= raw.size() - p);
            const unsigned clock = raw[p+2] * 256u + raw[p+3];
            wraps += clock < last;
            last = clock;
            p += len;
        }
        CHECK_EQ(units, samples / (rate / 1200));
        CHECK(wraps >= samples / 65536);
        const auto mux = ff + "-f truehd -i " + src + " -c copy -cluster_time_limit 100 -f matroska ";
        REQUIRE(run(mux + mka).code == 0);
        const auto live = run(mux + "-"); // non-seekable mux produces unknown Segment size
        REQUIRE(live.code == 0);
        constexpr std::array<uint8_t,4> segment{0x18,0x53,0x80,0x67};
        auto size = std::search(live.bytes.begin(), live.bytes.end(), segment.begin(), segment.end());
        REQUIRE(live.bytes.end() - size > 4);
        size += 4;
        const int width = std::countl_zero(*size) + 1;
        REQUIRE(width <= 8 && live.bytes.end() - size >= width);
        CHECK(*size == (255 >> (width - 1)) &&
              std::all_of(size + 1, size + width, [](uint8_t b) { return b == 255; }));
        constexpr std::array<uint8_t,4> cluster{0x1f,0x43,0xb6,0x75};
        unsigned clusters = 0;
        for (auto it = live.bytes.begin(); (it = std::search(it, live.bytes.end(), cluster.begin(), cluster.end()))
                                              != live.bytes.end(); it += 4)
            ++clusters;
        CHECK(clusters > 1);
        std::printf("%u Hz %u samples %u AUs %u wraps %u Clusters\n", rate, samples, units, wraps, clusters);
        const auto verify = run(cli + " verify " + mka);
        std::printf("%s", verify.text().c_str());
        CHECK(verify.code == 0 && verify.text().find("[WARN]") == std::string::npos);
        const auto streamed = run(cli + " verify -", live.bytes);
        CHECK(streamed.code == 0 && streamed.bytes == verify.bytes);
        for (unsigned bits : {24u,32u}) {
            const auto opts = " - --format raw --bits " + to_string(bits);
            const auto ref = run(ff + "-i " + mka + " -f s" + to_string(bits) + "le -");
            REQUIRE(ref.code == 0 && ref.bytes.size() == samples * 6 * (bits / 8));
            if (bits == 24)
                CHECK(ref.bytes == signal);
            const auto file = run(cli + " decode " + mka + opts);
            const auto pipe = run(cli + " decode -" + opts, live.bytes);
            CHECK(file.code == 0 && file.bytes == ref.bytes);
            CHECK(pipe.code == 0 && pipe.bytes == ref.bytes);
        }
    }
}

TEST_CASE("mka_diff", "containers") {
    for (const auto& tool : {ff,probe}) {
        const auto version = run(tool + "-version");
        if (version.launch_error == ERROR_FILE_NOT_FOUND || version.launch_error == ERROR_PATH_NOT_FOUND)
            SKIP("ffmpeg or ffprobe unavailable");
        REQUIRE(version.code == 0);
    }
    thdtest::ScratchDir dir;
    REQUIRE(!dir.path.empty());
    for (const auto& set : {std::span<const thdtest::VectorInfo>(thdtest::kTrueHdVectors),
                            std::span<const thdtest::VectorInfo>(thdtest::kSampleVectors)}) {
        for (auto v : set) {
            const std::filesystem::path path(thdtest::vector_path(v.file));
            const auto source = quote(path.string());
            const auto temp = (dir.path / path.filename()).string() + ".mka";
            const auto container = quote(temp);
            REQUIRE(run(ff + "-f truehd -i " + source + " -c copy -f matroska " + container).code == 0);
            compare(v.file, source, container, false);
            auto original = path;
            original.replace_extension(".mkv");
            if (std::filesystem::exists(original)) {
                const auto mkv = quote(original.string());
                const auto audio = run(probe + "-select_streams a -show_entries stream=codec_name -of csv=p=0 " + mkv);
                REQUIRE(audio.code == 0 && audio.text().find("truehd") != std::string::npos);
                compare(v.file, source, mkv, true);
            }
            if (std::string(v.file) == "atmos.thd") {
                streaming(source);
                Bytes before, after;
                REQUIRE(thdtest::read_file(temp, before));
                CHECK_EQ(run(cli + " decode " + container + " " + container).code, 4u);
                REQUIRE(thdtest::read_file(temp, after));
                CHECK(before == after);
                CHECK_EQ(run(cli + " info " + source + " --track 1").code, 2u);
                CHECK_EQ(run(cli + " info " + source + " --input-format thd --track 1").code, 2u);
                CHECK_EQ(run(cli + " info " + source + " --input-format mka").code, 1u);
                CHECK_EQ(run(cli + " info - --input-format mka --track 1", before).code, 0u);
                CHECK_EQ(run(cli + " info " + container + " --track 2").code, 1u);
            }
        }
    }
    for (unsigned rate : {48000u,96000u,192000u})
        for (unsigned depth : {16u,24u})
            profile((dir.path / (to_string(rate) + "-" + to_string(depth))).string(), rate, depth);
}
