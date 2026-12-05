// Helpers for tests that use independent test vectors (git-ignored, fetched
// by tools/scripts/fetch_vectors.sh). None were produced by this project.
#pragma once

#include <cstdio>
#include <string>
#include <vector>

namespace thdtest {

inline std::string vector_path(const char* name) {
    return std::string(THD_VECTOR_DIR) + "/" + name;
}

inline bool read_file(const std::string& path, std::vector<unsigned char>& out) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f)
        return false;
    out.clear();
    unsigned char buf[65536];
    std::size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0)
        out.insert(out.end(), buf, buf + n);
    std::fclose(f);
    return true;
}

struct VectorInfo {
    const char* file;
    unsigned sample_rate;
    bool atmos;
};
// FFmpeg FATE suite (fate-suite.ffmpeg.org).
inline const VectorInfo kTrueHdVectors[] = {
    {"atmos.thd", 48000, true},
    {"truehd_5.1.raw", 48000, false},
    {"ticket-1726-monocut.thd", 48000, false},
    {"spdifenc-branch-padding.thd", 48000, false},
};
// FFmpeg sample archive (samples.ffmpeg.org/A-codecs/TrueHD), elementary
// streams extracted from the original MKV/M2TS files with ffmpeg -c copy.
inline const VectorInfo kSampleVectors[] = {
    {"samples/ff7.thd", 48000, false},
    {"samples/eva.thd", 48000, false},
    {"samples/vc1.thd", 48000, false},
};

template <class Fn>
void for_each_vector(Fn&& fn) {
    for (const auto& v : kTrueHdVectors)
        fn(v);
    for (const auto& v : kSampleVectors)
        fn(v);
}

} // namespace thdtest
