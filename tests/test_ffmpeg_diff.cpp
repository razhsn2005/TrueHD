// Differential checks against FFmpeg (independent, reverse-engineered
// implementation, invoked as an external process; never linked).
#include <cstdio>
#include <cstdlib>
#include <string>

#include "parser.hpp"
#include "presentation.hpp"
#include "stream.hpp"
#include "thd_test.hpp"
#include "vectors.hpp"

#ifdef _WIN32
#define THD_POPEN _popen
#define THD_PCLOSE _pclose
#else
#define THD_POPEN popen
#define THD_PCLOSE pclose
#endif

#ifndef _WIN32
extern "C" {
FILE* popen(const char*, const char*);
int pclose(FILE*);
}
#endif

namespace {
bool run_capture(const std::string& cmd, std::string& out) {
    FILE* p = THD_POPEN(cmd.c_str(), "r");
    if (!p)
        return false;
    out.clear();
    char buf[512];
    while (std::fgets(buf, sizeof buf, p))
        out += buf;
    return THD_PCLOSE(p) == 0;
}

std::string ffprobe() {
    const char* e = std::getenv("THD_FFPROBE");
    return e ? e : "ffprobe";
}
} // namespace

TEST_CASE("ffmpeg_diff", "access_unit_count_matches_ffprobe") {
    std::string ver;
    if (!run_capture(ffprobe() + " -hide_banner -version", ver))
        SKIP("ffprobe not available (set THD_FFPROBE)");
    int compared = 0;
    for (const auto& v : thdtest::kTrueHdVectors) {
        const std::string path = thdtest::vector_path(v.file);
        std::vector<unsigned char> data;
        if (!thdtest::read_file(path, data))
            continue;
        std::string out;
        const std::string cmd = ffprobe() + " -v error -f truehd -select_streams a:0 -count_packets "
                                "-show_entries stream=nb_read_packets -of csv=p=0 \"" + path + "\"";
        REQUIRE(run_capture(cmd, out));
        const unsigned long ff_packets = std::strtoul(out.c_str(), nullptr, 10);

        thd::AccessUnitSplitter sp;
        sp.push(data);
        sp.finish();
        thd::AccessUnit u;
        unsigned long ours = 0;
        while (sp.next(u) == thd::Status::Ok)
            ++ours;
        std::printf("  %-28s ffprobe packets=%lu  ours=%lu  (tail %llu bytes)\n", v.file, ff_packets, ours,
                    static_cast<unsigned long long>(sp.stats().truncated_tail_bytes));
        CHECK_EQ(ours, ff_packets);
        ++compared;
    }
    if (!compared)
        SKIP("no vectors present");
}

TEST_CASE("ffmpeg_diff", "default_channel_count_matches_ffprobe") {
    // FFmpeg outputs the largest presentation it supports (up to 8 channels).
    std::string ver;
    if (!run_capture(ffprobe() + " -hide_banner -version", ver))
        SKIP("ffprobe not available (set THD_FFPROBE)");
    int compared = 0;
    for (const auto& v : thdtest::kTrueHdVectors) {
        const std::string path = thdtest::vector_path(v.file);
        std::vector<unsigned char> data;
        if (!thdtest::read_file(path, data))
            continue;
        std::string out;
        REQUIRE(run_capture(ffprobe() + " -v error -f truehd -select_streams a:0 -show_entries stream=channels "
                            "-of csv=p=0 \"" + path + "\"", out));
        const unsigned long ff = std::strtoul(out.c_str(), nullptr, 10);
        thd::StreamParser p;
        p.push(data);
        p.finish();
        thd::ParsedAccessUnit pu;
        while (p.next(pu) == thd::Status::Ok) {}
        REQUIRE(p.first_major() != nullptr);
        const auto pres = thd::describe_presentations(*p.first_major(), p.first_substream0_mono());
        std::size_t ours = 0;
        for (unsigned k = 0; k < 3; ++k)
            if (pres[k].present)
                ours = pres[k].channels.size();
        std::printf("  %-28s ffprobe channels=%lu  ours (largest of 2/6/8-ch)=%zu\n", v.file, ff, ours);
        CHECK_EQ(ours, ff);
        ++compared;
    }
    if (!compared)
        SKIP("no vectors present");
}
