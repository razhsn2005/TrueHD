// thd-cli - command-line front end. Day 2 provides `scan`; later days add
// info, verify, inspect, decode, encode, render.
#include <cstdio>
#include <cstring>
#include <vector>

#include "stream.hpp"

namespace {

int usage() {
    std::fprintf(stderr,
                 "usage: thd-cli scan <file.thd|->   list access units and check words\n");
    return 2;
}

int cmd_scan(const char* path) {
    std::FILE* f = std::strcmp(path, "-") == 0 ? stdin : std::fopen(path, "rb");
    if (!f) {
        std::perror(path);
        return 1;
    }
    thd::AccessUnitSplitter sp;
    thd::AccessUnit u;
    std::vector<unsigned char> buf(1 << 16);
    auto drain = [&] {
        while (sp.next(u) == thd::Status::Ok) {
            const auto& i = u.info;
            std::printf("AU %6llu @%-9llu len=%5zu t_in=%5u %s subs=%u [",
                        static_cast<unsigned long long>(u.index), static_cast<unsigned long long>(u.stream_offset),
                        i.length_bytes, i.input_timing, i.is_major_sync ? "MAJOR" : "minor", i.substreams);
            for (unsigned k = 0; k < i.substreams; ++k)
                std::printf("%s%zu%s", k ? " " : "", i.seg[k].length,
                            i.seg[k].crc_present ? (i.seg[k].parity_ok() && i.seg[k].crc_ok() ? "" : "!") : "-");
            std::printf("] extra=%zu%s %s\n", i.extra.length,
                        i.extra.present ? (i.extra.padding_only ? "(pad)" : (i.extra.parity_ok() ? "(ok)" : "(BAD)")) : "",
                        u.status == thd::Status::Ok ? "" : thd::to_string(u.status));
        }
    };
    std::size_t n;
    while ((n = std::fread(buf.data(), 1, buf.size(), f)) > 0) {
        sp.push(std::span(buf.data(), n));
        drain();
    }
    sp.finish();
    drain();
    if (f != stdin)
        std::fclose(f);
    const auto& s = sp.stats();
    std::printf("units=%llu major_syncs=%llu bytes=%llu skipped=%llu resyncs=%llu check_failures=%llu "
                "truncated_tail=%llu\n",
                static_cast<unsigned long long>(s.units), static_cast<unsigned long long>(s.major_syncs), static_cast<unsigned long long>(s.bytes_in),
                static_cast<unsigned long long>(s.bytes_skipped), static_cast<unsigned long long>(s.resyncs),
                static_cast<unsigned long long>(s.check_failures), static_cast<unsigned long long>(s.truncated_tail_bytes));
    return s.check_failures || s.resyncs ? 1 : 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3)
        return usage();
    if (std::strcmp(argv[1], "scan") == 0)
        return cmd_scan(argv[2]);
    return usage();
}
