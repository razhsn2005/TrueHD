// Exercise the real MinGW executables through Win32 byte pipes. No command
// interpreter or CRT text streams between the child and the comparison.
#include "cli_pipe.hpp"
#include "cli_test.hpp"
#include "crc.h"
#include "major_sync.hpp"
#include "thd_test.hpp"
#include "vectors.hpp"

using namespace thdtest::pipe;
namespace {

struct Fixture {
    const char* file;
    std::size_t expected[3]; // best8, 6, 2 in s32le bytes, including copied presentations
};
constexpr Fixture fixtures[] = {
    {"atmos.thd", {163840, 122880, 40960}},
    {"truehd_5.1.raw", {3273600, 3273600, 1091200}},
    {"ticket-1726-monocut.thd", {128800, 128800, 257600}},
    {"spdifenc-branch-padding.thd", {12800, 12800, 12800}},
    {"samples/ff7.thd", {18630720, 18630720, 6210240}},
    {"samples/eva.thd", {31788960, 27247680, 9082560}},
    {"samples/vc1.thd", {5972160, 5972160, 1990720}},
};

Bytes vector_bytes(const char* name) {
    const auto path = thdtest::vector_path(name);
    if (!std::filesystem::exists(path))
        SKIP("required vector missing");
    Bytes b;
    if (!thdtest::read_file(path, b))
        return {};
    return b;
}
} // namespace

TEST_CASE("cli_pipes", "raw_stdout_and_stdin_vs_ffmpeg") {
    const char* override_path = std::getenv("THD_FFMPEG");
    const auto ffmpeg = quote(override_path ? override_path : "ffmpeg");
    const auto version = run(ffmpeg + " -hide_banner -version");
    if (version.launch_error == ERROR_FILE_NOT_FOUND || version.launch_error == ERROR_PATH_NOT_FOUND)
        SKIP("ffmpeg unavailable");
    REQUIRE(version.code == 0);
    const char* requests[] = {"best8", "6", "2"};
    const char* downmix[] = {"", "-downmix \"5.1(side)\" ", "-downmix stereo "};
    unsigned compared = 0, piped = 0;
    for (const auto& v : fixtures) {
        const std::string file = v.file;
        const auto path = thdtest::vector_path(v.file);
        if (!std::filesystem::exists(path))
            SKIP("required vector missing");
        for (unsigned k = 0; k < 3; ++k) {
            std::string pan;
            if (!k && file == "atmos.thd")
                pan = " -af \"pan=8c|c0=c0|c1=c1|c2=c2|c3=c3|c4=c6|c5=c7|c6=c4|c7=c5\"";
            if (!k && file == "samples/eva.thd")
                pan = " -af \"pan=7c|c0=c0|c1=c1|c2=c2|c3=c3|c4=c5|c5=c6|c6=c4\"";
            const auto ref = run(ffmpeg + " -v error -f truehd " + downmix[k] + "-i " + quote(path) +
                                 pan + " -f s32le -");
            const auto options = std::string(" - --format raw --bits 32 --presentation ") + requests[k];
            const auto out = run(cli + " decode " + quote(path) + options);
            const bool same = out.bytes == ref.bytes;
            std::printf("RAW %s %s %lu %zu %lu %zu %s\n", v.file, requests[k], out.code, out.bytes.size(),
                        ref.code, ref.bytes.size(), same ? "exact" : "DIFFERENT");
            CHECK_EQ(ref.code, 0u);
            CHECK_EQ(out.code, static_cast<DWORD>(thdtest::decode_exit(file)));
            CHECK_EQ(out.bytes.size(), v.expected[k]);
            CHECK_EQ(ref.bytes.size(), v.expected[k]);
            CHECK(same);
            ++compared;
            if (!k && (file == "atmos.thd" || file == "truehd_5.1.raw")) {
                const auto data = vector_bytes(v.file);
                REQUIRE(!data.empty());
                for (unsigned char c : {'\r', '\n', '\x1a'}) {
                    CHECK(std::find(data.begin(), data.end(), c) != data.end());
                    CHECK(std::find(ref.bytes.begin(), ref.bytes.end(), c) != ref.bytes.end());
                }
                const auto via_stdin = run(cli + " decode -" + options, data);
                CHECK_EQ(via_stdin.code, out.code);
                CHECK(via_stdin.bytes == out.bytes && via_stdin.bytes == ref.bytes);
                std::printf("STDIN %s %lu %zu bytes\n", v.file, via_stdin.code, via_stdin.bytes.size());
                ++piped;
            }
        }
    }
    CHECK_EQ(compared, 21u);
    CHECK_EQ(piped, 2u);
}

TEST_CASE("cli_io", "single_pass_reports") {
    for (const char* name : {"atmos.thd", "truehd_5.1.raw"}) {
        const auto input = vector_bytes(name);
        REQUIRE(!input.empty());
        const bool atmos = std::string_view(name) == "atmos.thd";
        for (const std::string action : {"info", "verify"}) {
            const auto cmd = cli + " " + action + " ";
            const auto file = run(cmd + quote(thdtest::vector_path(name)));
            const auto pipe = run(cmd + "-", input);
            CHECK_EQ(file.code, 0u);
            CHECK_EQ(pipe.code, file.code);
            const auto a = file.text(), b = pipe.text();
            if (action == "info") {
                // The first line identifies the input path.
                REQUIRE(a.starts_with("File:") && b.starts_with("File:"));
                REQUIRE(a.find('\n') != a.npos && b.find('\n') != b.npos);
                CHECK(a.substr(a.find('\n')) == b.substr(b.find('\n')));
                CHECK(b.find(atmos ? "128 (1 major syncs" : "3410 (214 major syncs") != b.npos);
                CHECK(b.find(atmos ? "lossless_check 0/0" : "lossless_check 213/213") != b.npos);
            } else {
                CHECK(a == b);
                CHECK(b.find(atmos ? "lossless_check UNVERIFIED for 4 substream(s)" :
                                     "except the final 80 sample(s)") != b.npos);
                CHECK(b.find(atmos ? "access units framed: 128" : "access units framed: 3410") != b.npos);
            }
        }
    }
}

TEST_CASE("cli_io", "empty_stdin") {
    for (const std::string action : {"info", "verify"}) {
        const auto r = run(cli + " " + action + " -");
        CHECK_EQ(r.code, 1u);
        CHECK(r.text().find("VERIFY PASSED") == std::string::npos);
    }
}

TEST_CASE("cli_io", "reject_same_count_format_changes") {
    // Append another major sync with only the rate or stereo modifier changed.
    // The original padding vector has 40 AUs of Lt/Rt at 48 kHz.
    const auto original = vector_bytes("spdifenc-branch-padding.thd");
    REQUIRE(original.size() == 622);
    for (bool rate : {false, true}) {
        Bytes data = original;
        data.insert(data.end(), original.begin(), original.end());
        auto major = std::span(data).subspan(original.size() + 4);
        const auto size = thd::major_sync_size(major);
        REQUIRE(size >= 28 && size <= major.size());
        if (rate)
            major[4] ^= 0x80; // 48 to 44.1 kHz, both 40 samples per AU
        else
            major[5] ^= 0x40; // Lt/Rt to L/R
        const auto crc = thd_crc16_major_sync(major.data(), size - 2);
        major[size - 2] = static_cast<unsigned char>(crc >> 8);
        major[size - 1] = static_cast<unsigned char>(crc);
        const auto r = run(cli + " decode - - --format raw --bits 32 --presentation 2", data);
        CHECK_EQ(r.code, 6u);
        CHECK_EQ(r.bytes.size(), 12800u);
    }
}

TEST_CASE("cli_io", "refuse_input_alias") {
    namespace fs = std::filesystem;
    thdtest::ScratchDir dir;
    REQUIRE(!dir.path.empty());
    const auto src = thdtest::vector_path("spdifenc-branch-padding.thd");
    const auto original = vector_bytes("spdifenc-branch-padding.thd");
    REQUIRE(original.size() == 622);
    const auto copy = dir.path / "test.thd";
    std::error_code ec;
    REQUIRE(fs::copy_file(src, copy, ec));
    std::vector<fs::path> paths{copy, dir.path / "TEST.THD", dir.path / "." / "test.thd"};
    const auto link = dir.path / "linked.thd";
    fs::create_hard_link(copy, link, ec);
    if (!ec)
        paths.push_back(link);
    for (const auto& target : paths) {
        const auto r = run(cli + " decode " + quote(copy.string()) + " " + quote(target.string()));
        std::printf("ALIAS %s exit %lu\n", target.string().c_str(), r.code);
        CHECK_EQ(r.code, 4u);
        Bytes after;
        REQUIRE(thdtest::read_file(copy.string(), after));
        REQUIRE(after == original);
    }
}
