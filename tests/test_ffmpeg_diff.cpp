// Differential checks against FFmpeg (independent, reverse-engineered
// implementation, invoked as an external process; never linked).
#include <cstdio>
#include <cstdlib>
#include <string>

#include "cli_test.hpp"
#include "decoder.hpp"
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
// cmd.exe (used by _popen) strips the first and last quote of a command line
// that contains more than two quotes; wrapping the whole line in one extra
// pair keeps quoted program paths intact.
std::string shell_wrap(const std::string& cmd) {
#ifdef _WIN32
    return "\"" + cmd + "\"";
#else
    return cmd;
#endif
}

bool run_capture(const std::string& cmd, std::string& out, int expected = 0) {
    FILE* p = THD_POPEN(shell_wrap(cmd).c_str(), "r");
    if (!p)
        return false;
    out.clear();
    char buf[512];
    while (std::fgets(buf, sizeof buf, p))
        out += buf;
    const bool ok = !std::ferror(p);
    const int code = THD_PCLOSE(p);
    if (code != expected)
        std::fprintf(stderr, "exit %d (expected %d): %s\n%s", code, expected, cmd.c_str(), out.c_str());
    return ok && code == expected;
}

std::string ffprobe() {
    const char* e = std::getenv("THD_FFPROBE");
    return e ? e : "ffprobe";
}
} // namespace

TEST_CASE("ffprobe_diff", "access_unit_count_matches_ffprobe") {
    std::string ver;
    if (!run_capture(ffprobe() + " -hide_banner -version", ver))
        SKIP("ffprobe not available (set THD_FFPROBE)");
    int compared = 0;
    for (const auto& v : thdtest::kTrueHdVectors) {
        const std::string path = thdtest::vector_path(v.file);
        std::vector<unsigned char> data;
        if (!std::filesystem::exists(path))
            SKIP("required vector missing");
        REQUIRE(thdtest::read_file(path, data) && !data.empty());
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
    CHECK_EQ(compared, 4);
}

TEST_CASE("ffprobe_diff", "default_channel_count_matches_ffprobe") {
    // FFmpeg outputs the largest presentation it supports (up to 8 channels).
    std::string ver;
    if (!run_capture(ffprobe() + " -hide_banner -version", ver))
        SKIP("ffprobe not available (set THD_FFPROBE)");
    int compared = 0;
    for (const auto& v : thdtest::kTrueHdVectors) {
        const std::string path = thdtest::vector_path(v.file);
        std::vector<unsigned char> data;
        if (!std::filesystem::exists(path))
            SKIP("required vector missing");
        REQUIRE(thdtest::read_file(path, data) && !data.empty());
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
    CHECK_EQ(compared, 4);
}

namespace {
// FFmpeg orders decoded channels by its native channel-mask bit index; this
// maps our S1 labels to that index (FFmpeg's TrueHD layout table).
int ffmpeg_bit(thd::ChannelLabel l) {
    using K = thd::ChannelKind;
    switch (l.kind) {
    case K::L: case K::Lt: case K::Lbin: return 0;
    case K::R: case K::Rt: case K::Rbin: return 1;
    case K::C: case K::Mono: return 2;
    case K::LFE: return 3;
    case K::Lb: return 4;
    case K::Rb: return 5;
    case K::Lsc: return 6;
    case K::Rsc: return 7;
    case K::Cb: return 8;
    case K::Ls: return 9;
    case K::Rs: return 10;
    case K::Tc: return 11;
    case K::Tfl: return 12;
    case K::Tfc: return 13;
    case K::Tfr: return 14;
    case K::Lw: return 31;
    case K::Rw: return 32;
    case K::Lsd: return 33;
    case K::Rsd: return 34;
    case K::LFE2: return 35;
    default: return 64;
    }
}

bool read_pipe_binary(const std::string& cmd, std::vector<unsigned char>& out) {
    FILE* p = THD_POPEN(shell_wrap(cmd).c_str(), "rb");
    if (!p)
        return false;
    out.clear();
    unsigned char buf[65536];
    std::size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, p)) > 0)
        out.insert(out.end(), buf, buf + n);
    const bool ok = !std::ferror(p);
    return THD_PCLOSE(p) == 0 && ok;
}

std::string ffmpeg() {
    const char* e = std::getenv("THD_FFMPEG");
    return e ? e : "ffmpeg";
}
} // namespace

TEST_CASE("ffmpeg_diff", "pcm_bit_exact_for_every_presentation") {
    std::string ver;
    if (!run_capture(ffmpeg() + " -hide_banner -version", ver))
        SKIP("ffmpeg not available (set THD_FFMPEG)");
    int compared = 0;
    thdtest::for_each_vector([&](const thdtest::VectorInfo& v) {
        const std::string path = thdtest::vector_path(v.file);
        std::vector<unsigned char> data;
        if (!std::filesystem::exists(path))
            SKIP("required vector missing");
        REQUIRE(thdtest::read_file(path, data) && !data.empty());
        struct Case { thd::PresentationChoice pc; const char* downmix; };
        const Case cases[] = {{thd::PresentationChoice::Best8, nullptr},
                              {thd::PresentationChoice::Ch6, "5.1(side)"},
                              {thd::PresentationChoice::Ch2, "stereo"}};
        for (const auto& c : cases) {
            thd::Decoder dec({c.pc});
            dec.push(data);
            dec.finish();
            thd::DecodedFrame fr;
            std::vector<int32_t> ours;
            unsigned ch = 0;
            std::vector<thd::ChannelLabel> labels;
            thd::Status status;
            while ((status = dec.next(fr)) == thd::Status::Ok) {
                if (!ch) { ch = fr.channels; labels = fr.labels; }
                REQUIRE(fr.channels == ch && fr.labels == labels && fr.sample_rate == v.sample_rate);
                REQUIRE(fr.pcm.size() == static_cast<std::size_t>(fr.samples) * ch);
                ours.insert(ours.end(), fr.pcm.begin(), fr.pcm.end());
            }
            REQUIRE(status == thd::Status::EndOfStream);
            REQUIRE(ch && labels.size() == ch && !ours.empty());
            std::string cmd = ffmpeg() + " -v error -f truehd ";
            if (c.downmix)
                cmd += std::string("-downmix \"") + c.downmix + "\" ";
            cmd += "-i \"" + path + "\" -f s32le -";
            std::vector<unsigned char> ff;
            REQUIRE(read_pipe_binary(cmd, ff));
            REQUIRE(ff.size() == ours.size() * 4);
            // Our channel c goes to FFmpeg position = rank of its mask bit.
            std::vector<unsigned> pos(ch);
            for (unsigned a = 0; a < ch; ++a) {
                unsigned rank = 0;
                for (unsigned b = 0; b < ch; ++b)
                    if (ffmpeg_bit(labels[b]) < ffmpeg_bit(labels[a]) ||
                        (ffmpeg_bit(labels[b]) == ffmpeg_bit(labels[a]) && b < a))
                        ++rank;
                pos[a] = rank;
            }
            std::size_t mismatches = 0;
            uint64_t energy = 0;
            const std::size_t frames = ours.size() / ch;
            for (std::size_t i = 0; i < frames; ++i)
                for (unsigned a = 0; a < ch; ++a) {
                    const std::size_t k = (i * ch + pos[a]) * 4;
                    const int32_t f = static_cast<int32_t>(static_cast<uint32_t>(ff[k]) | static_cast<uint32_t>(ff[k + 1]) << 8 |
                                                           static_cast<uint32_t>(ff[k + 2]) << 16 |
                                                           static_cast<uint32_t>(ff[k + 3]) << 24);
                    const int32_t o = static_cast<int32_t>(static_cast<uint32_t>(ours[i * ch + a]) << 8);
                    mismatches += f != o;
                    energy += static_cast<uint64_t>(ours[i * ch + a] < 0 ? -static_cast<int64_t>(ours[i * ch + a])
                                                                          : ours[i * ch + a]);
                }
            std::printf("  %-28s %-9s %u ch x %zu samples: %zu mismatches (mean |x| = %.1f)\n", v.file,
                        c.downmix ? c.downmix : "default", ch, frames, mismatches,
                        static_cast<double>(energy) / static_cast<double>(ours.size()));
            CHECK_EQ(mismatches, 0u);
            // Guard against comparing silence. spdifenc-branch-padding.thd is a
            // padding test vector consisting of digital silence and is exempt.
            if (std::string(v.file) != "spdifenc-branch-padding.thd")
                CHECK(energy > 0);
            ++compared;
        }
    });
    CHECK_EQ(compared, 21);
}

TEST_CASE("ffmpeg_containers", "wav_w64_rf64_files_read_back_bit_exact") {
    // thd-cli writes each container; FFmpeg reads the file back. The PCM
    // must equal FFmpeg's own TrueHD decode byte for byte, which checks the
    // container structure, sample serialisation, channel reordering and the
    // speaker mask (FFmpeg orders channels by mask bit).
    std::string ver;
    if (!run_capture(ffmpeg() + " -hide_banner -version", ver))
        SKIP("ffmpeg not available (set THD_FFMPEG)");
    if (!run_capture(ffprobe() + " -hide_banner -version", ver))
        SKIP("ffprobe not available (set THD_FFPROBE)");
    thdtest::ScratchDir scratch;
    REQUIRE(!scratch.path.empty());
    int compared = 0;
    thdtest::for_each_vector([&](const thdtest::VectorInfo& v) {
        const std::string path = thdtest::vector_path(v.file);
        if (!std::filesystem::exists(path))
            SKIP("required vector missing");
        std::vector<unsigned char> ref;
        REQUIRE(read_pipe_binary(ffmpeg() + " -v error -f truehd -i \"" + path + "\" -f s32le -", ref));
        std::string ref_layout;
        REQUIRE(!ref.empty());
        REQUIRE(run_capture(ffprobe() + " -v error -f truehd -show_entries stream=channel_layout -of csv=p=0 \"" +
                            path + "\"", ref_layout));
        REQUIRE(!ref_layout.empty());
        for (const char* ext : {"wav", "w64", "rf64"}) {
            std::string base = v.file;
            for (auto& c : base)
                if (c == '/' || c == '\\') c = '_';
            const std::string out = (scratch.path / (base + "." + ext)).string();
            std::string log;
            const std::string cmd = std::string("\"") + THD_CLI_PATH + "\" decode \"" + path + "\" \"" + out + "\" 2>&1";
            REQUIRE(run_capture(cmd, log, thdtest::decode_exit(v.file)));
            std::vector<unsigned char> back;
            REQUIRE(read_pipe_binary(ffmpeg() + " -v error -i \"" + out + "\" -f s32le -", back));
            std::string layout;
            REQUIRE(run_capture(ffprobe() + " -v error -show_entries stream=channel_layout -of csv=p=0 \"" +
                                out + "\"", layout));
            const bool same = back == ref;
            std::printf("  %-28s %-4s %zu bytes PCM %s, layout %s", v.file, ext, back.size(),
                        same ? "identical" : "DIFFERENT", layout.c_str());
            CHECK(same);
            CHECK(layout == ref_layout);
            ++compared;
        }
    });
    CHECK_EQ(compared, 21);
}
