// thd-cli - command-line front end.
//   scan     access-unit framing and check words
//   info     stream configuration, presentations, integrity, timing summary
//   verify   all structural checks; exit status 0 only if everything passes
//   inspect  per access unit / substream / block listing (--detailed for blocks)
//   decode   TrueHD to PCM
//   encode   seekable PCM to elementary TrueHD
#include <cerrno>
#include <charconv>
#include "matroska_demux.hpp"
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include <array>
#include <cstdlib>
#include <filesystem>
#include <memory>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#endif

#include "decoder.hpp"
#include "encoder.hpp"
#include "pcm_reader.hpp"
#include "pcm_writer.hpp"
#include "parser.hpp"
#include "presentation.hpp"

namespace {

using namespace thd;

int usage() {
    std::fprintf(stderr,
                 "usage:\n"
                 "  thd-cli info    <file|->\n"
                 "  thd-cli verify  <file|->\n"
                 "  thd-cli inspect <file|-> [--detailed]\n"
                 "  thd-cli scan    <file|->\n"
                 "  thd-cli decode  <file|-> <out|-> [options]\n"
                 "  thd-cli decode  <file|-> <directory> --all-presentations [options]\n"
                 "  thd-cli encode  <pcm-file> -o <file.thd> [options]\n"
                 "\n"
                 "encode options:\n"
                 "  --mode literal|compressed  (default compressed)\n"
                 "  --input-format auto|raw    (auto detects WAV/RF64/W64)\n"
                 "  raw requires --rate 48000|96000|192000 --channels N --bits 16|24|32 --layout NAME\n"
                 "  raw is signed little-endian in WAVE speaker order, 32-bit requires 8 zero low bits\n"
#if __has_include("pacer.hpp")
                 "  --layout stereo|5.1-side|5.1-back|7.1  (7.1 up to 96000 Hz)\n"
                 "  --cadence 8..128 (default 8)  --max-peak N (1/16 bit/sample)  --variable-pacing\n"
#else
                 "  --layout stereo\n"
#endif
                 "\n"
                 "TrueHD input: --input-format auto|thd|mka  --track <Matroska TrackNumber>\n"
                 "decode options:\n"
                 "  --presentation best8|best|2|6|8|16  (default best8: largest 2/6/8-ch)\n"
                 "  --all-presentations   write <dir>/<stem>.<2ch|6ch|8ch|16ch>.<ext>, one pass\n"
                 "  --format wav|w64|rf64|raw  (default: from extension, else wav)\n"
                 "  --bits 16|20|24|32    container/valid bits (default 24; 20 = 20 valid in 24;\n"
                 "                        32 = 24-bit data MSB-aligned in 32). Fails (exit 7) rather\n"
                 "                        than drop bits.\n"
                 "  --keep-order          keep decoder (S1) channel order; no speaker mask\n"
                 "  --no-gap-fill         report gaps after damage instead of filling with silence\n"
                 "  --max-gap SECONDS     largest gap filled (default 10)\n"
                 "  --require-verified    exit 13 if any substream's lossless_check could not be compared\n"
                 "\n"
                 "exit codes: 0 clean, 2 usage, 3 input I/O, 4 output I/O, 5 no TrueHD stream,\n"
                 "  6 presentation not available, 7 data would be lost at --bits, 8 encoding failed,\n"
                 "  10 warnings (junk/truncation/splices), 11 concealment, 12 lossless_check failed,\n"
                 "  13 lossless_check not comparable (only with --require-verified)\n");
    return 2;
}

std::FILE* open_input(const char* path) {
    if (std::strcmp(path, "-") == 0)
        return stdin;
    std::FILE* f = std::fopen(path, "rb");
    if (!f)
        std::perror(path);
    return f;
}

unsigned long long ull(uint64_t v) { return static_cast<unsigned long long>(v); }

// Return one elementary chunk, or zero at EOF/error. The first read is
// replayed through the same path as every subsequent read, including on pipes.
struct Input {
    std::string format = "auto";
    uint64_t track = 0;
    int error = 0;
    bool first = true, logged = false;
    matroska::Demux demux;
    std::array<unsigned char, 65536> raw;

    std::size_t read(std::FILE* file, std::vector<unsigned char>& bytes) {
        bytes.clear();
        for (;;) {
            const auto n = std::fread(raw.data(), 1, first ? 4 : raw.size(), file);
            if (std::ferror(file)) {
                std::perror("input");
                error = 3;
                return 0;
            }
            if (first) {
                first = false;
                if (format == "auto")
                    format = n == 4 && !std::memcmp(raw.data(), "\x1a\x45\xdf\xa3", 4) ? "mka" : "thd";
                if (format == "thd" && track) {
                    std::fprintf(stderr, "--track requires Matroska input\n");
                    error = 2;
                    return 0;
                }
                demux = matroska::Demux(track);
            }
            if (format == "thd") {
                bytes.assign(raw.begin(), raw.begin() + n);
                return n;
            }
            if (!(n ? demux.push(std::span(raw.data(), n), bytes) : demux.finish())) {
                std::fprintf(stderr, "Matroska: %s\n", demux.error().c_str());
                error = 3;
                return 0;
            }
            const auto& t = demux.selected();
            if (t.number && !logged) {
                logged = true;
                std::fprintf(stderr, "Matroska A_TRUEHD TrackNumber=%llu Hz=%g channels=%llu bits=%llu%s\n",
                             ull(t.number), t.rate, ull(t.channels), ull(t.depth),
                             t.codec_private ? " (CodecPrivate ignored)" : "");
            }
            if (!bytes.empty() || !n)
                return bytes.size();
        }
    }
};

// Feed both consumers before reading the next chunk, including on non-seekable stdin.
template <class Fn>
bool run_parser(Input& input, const char* path, StreamParser& p, Fn&& fn, Decoder* dec = nullptr) {
    std::FILE* f = open_input(path);
    if (!f)
        return false;
    std::vector<unsigned char> buf;
    ParsedAccessUnit pu;
    DecodedFrame frame;
    bool ok = true;
    for (;;) {
        const std::size_t n = input.read(f, buf);
        if (input.error) {
            ok = false;
            break;
        }
        if (n) {
            p.push(std::span(buf.data(), n));
            if (dec)
                dec->push(std::span(buf.data(), n));
        } else {
            p.finish();
            if (dec)
                dec->finish();
        }
        const Status expected = n ? Status::NeedMoreData : Status::EndOfStream;
        Status s;
        while ((s = p.next(pu)) == Status::Ok)
            fn(pu);
        if (s == expected && dec)
            while ((s = dec->next(frame)) == Status::Ok) {}
        if (s != expected) {
            std::fprintf(stderr, "%s: unexpected drain status: %s\n", path, to_string(s));
            ok = false;
            break;
        }
        if (!n)
            break;
    }
    if (f != stdin)
        std::fclose(f);
    if (ok && dec && p.stats().units && (!dec->stats().frames || !dec->stats().samples)) {
        std::fprintf(stderr, "%s: no audio decoded\n", path);
        return false;
    }
    return ok;
}

std::string join_labels(const std::vector<ChannelLabel>& v) {
    std::string s;
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (i)
            s += ' ';
        s += to_string(v[i]);
    }
    return s;
}

std::string substream_list(uint8_t mask) {
    std::string s;
    for (unsigned i = 0; i < 4; ++i)
        if (mask & (1u << i)) {
            if (!s.empty())
                s += '+';
            s += std::to_string(i);
        }
    return s;
}

int dialnorm_lkfs(unsigned v) { return v == 0 ? -31 : -static_cast<int>(v); }

struct Summary {
    std::array<uint16_t, 4> sync_words{};
    std::array<unsigned, 4> channels{};
    std::array<int, 4> max_bits{-1, -1, -1, -1};
    uint64_t extra_units = 0, extra_padding_units = 0;
    uint64_t lossless_seen = 0;
};

void collect(Summary& s, const ParsedAccessUnit& pu) {
    for (unsigned i = 0; i < pu.au.info.substreams; ++i) {
        if (pu.seg[i].has_restart) {
            s.sync_words[i] = pu.seg[i].restart.sync_word;
            s.channels[i] = pu.seg[i].restart.channels();
            s.max_bits[i] = pu.seg[i].restart.max_bits;
        }
    }
    if (pu.au.info.extra.present) {
        ++s.extra_units;
        if (pu.au.info.extra.padding_only)
            ++s.extra_padding_units;
    }
}

void print_integrity(const ParseStats& s, const SplitterStats& fs) {
    std::printf("Integrity:\n");
    std::printf("  check_nibble failures        %llu\n", ull(s.check_nibble_failures));
    std::printf("  major sync CRC failures      %llu\n", ull(s.major_sync_crc_failures));
    std::printf("  substream parity failures    %llu\n", ull(s.substream_parity_failures));
    std::printf("  substream CRC failures       %llu\n", ull(s.substream_crc_failures));
    std::printf("  restart header CRC failures  %llu (of %llu restart headers)\n", ull(s.restart_crc_failures),
                ull(s.restart_headers));
    std::printf("  EXTRA_DATA framing failures  %llu\n", ull(s.extra_data_failures));
    std::printf("  segment parse failures       %llu (of %llu segments, %llu blocks)\n", ull(s.segments_failed),
                ull(s.segments), ull(s.blocks));
    std::printf("  bytes skipped / resyncs      %llu / %llu   truncated tail %llu bytes\n", ull(fs.bytes_skipped),
                ull(fs.resyncs), ull(fs.truncated_tail_bytes));
    for (unsigned i = 0; i < s.issue_counts.size(); ++i)
        if (s.issue_counts[i])
            std::printf("  %s %-52s %llu\n", mlp::is_hard(static_cast<mlp::Issue>(i)) ? "ERROR" : "warn ",
                        mlp::to_string(static_cast<mlp::Issue>(i)), ull(s.issue_counts[i]));
}

unsigned bits_needed(uint32_t magnitude_or) {
    unsigned b = 0;
    while (b < 32 && (magnitude_or >> b))
        ++b;
    return b + 1; // sign bit
}

unsigned unused_lsbs(uint32_t bits_or) {
    if (!bits_or)
        return 0;
    unsigned z = 0;
    while (!((bits_or >> z) & 1))
        ++z;
    return z;
}

int cmd_info(Input& input, const char* path) {
    StreamParser p;
    Summary sum;
    Decoder dec;
    if (!run_parser(input, path, p, [&](const ParsedAccessUnit& pu) { collect(sum, pu); }, &dec))
        return input.error == 2 ? 2 : 1;
    const MajorSyncInfo* m = p.first_major();
    if (!m) {
        std::printf("No Dolby TrueHD (FBA) major sync found.\n");
        return 1;
    }
    const ParseStats& s = p.stats();
    const unsigned fs = sampling_rate_hz(m->format_info.audio_sampling_frequency);
    const unsigned spau = samples_per_access_unit(m->format_info.audio_sampling_frequency);
    const double seconds = fs ? static_cast<double>(s.samples) / fs : 0.0;

    std::printf("File:               %s\n", path);
    std::printf("Codec:              Dolby TrueHD (MLP, FBA syntax)\n");
    std::printf("Sampling frequency: %u Hz (audio_sampling_frequency=%u)\n", fs, m->format_info.audio_sampling_frequency);
    std::printf("Access unit:        %u samples\n", spau);
    std::printf("Substreams:         %u  [restart sync:", m->substreams);
    for (unsigned i = 0; i < m->substreams; ++i)
        std::printf(" %04X", sum.sync_words[i]);
    std::printf("]  [coded channels:");
    for (unsigned i = 0; i < m->substreams; ++i)
        std::printf(" %u", sum.channels[i]);
    std::printf("]\n");
    std::printf("Data rate:          %s, declared peak %.1f kbit/s (peak_data_rate=%u)\n",
                m->variable_rate ? "variable" : "constant", m->peak_data_rate / 16.0 * fs / 1000.0, m->peak_data_rate);
    if (seconds > 0)
        std::printf("                    measured average %.1f kbit/s\n", s.bytes * 8.0 / seconds / 1000.0);
    std::printf("Bit depth:          not signalled by TrueHD; restart header max_bits:");
    for (unsigned i = 0; i < m->substreams; ++i)
        std::printf(" %d", sum.max_bits[i]);
    std::printf(" (semantics unpublished; measured depth needs decoding, Day 4)\n");
    std::printf("Flags:              0x%04X%s\n", m->flags, m->constant_fifo_delay() ? " (constant FIFO delay)" : "");

    std::printf("Presentations:\n");
    const auto pres = describe_presentations(*m, p.first_substream0_mono(), sum.channels[1]);
    for (const auto& pr : pres) {
        if (!pr.present && !(pr.kind == PresentationKind::Ch16 && (m->substream_info & 0x80)))
            continue;
        std::printf("  %-5s substream%s %-7s %2zu ch: %-40s  [%s]", to_string(pr.kind),
                    pr.substream_mask & (pr.substream_mask - 1) ? "s" : " ", substream_list(pr.substream_mask).c_str(),
                    pr.channels.size(), join_labels(pr.channels).c_str(), pr.content.c_str());
        std::printf("  dialnorm %d LKFS", dialnorm_lkfs(pr.dialogue_norm));
        if (!pr.present) std::printf("  (NOT PRESENT: substreams missing)");
        if (!pr.legal || !pr.consistent) std::printf("  INVALID: %s", pr.note.c_str());
        std::printf("\n");
    }
    // Cross-check coded channel counts against the signalled presentations.
    for (const auto& pr : pres) {
        if (!pr.present || pr.copy)
            continue;
        const unsigned coded = sum.channels[pr.top_substream];
        if (coded && coded != pr.channels.size())
            std::printf("  NOTE: %s presentation lists %zu channels; substream %u restart header codes %u\n",
                        to_string(pr.kind), pr.channels.size(), pr.top_substream, coded);
    }

    std::printf("Dolby Atmos:        ");
    if (m->substream_info & 0x80) {
        const auto& p16 = pres[3];
        unsigned objects = m->sixteen_ch ? m->sixteen_ch->dynamic_object_count() : 0;
        std::printf("16-ch presentation SIGNALLED (%zu channels, %u dynamic objects).\n", p16.channels.size(), objects);
        std::printf("                    Object audio decoding and object metadata: NOT IMPLEMENTED (Day 6).\n"
                    "                    Atmos content has NOT been decoded or verified.\n");
    } else {
        std::printf("no 16-ch presentation signalled\n");
    }
    std::printf("EXTRA_DATA:         present in %llu access units (%llu padding only); payload not interpreted yet\n",
                ull(sum.extra_units), ull(sum.extra_padding_units));

    std::printf("Access units:       %llu (%llu major syncs, interval %u..%u, %llu violations)\n", ull(s.units),
                ull(s.major_syncs), s.min_major_interval, s.max_major_interval, ull(s.major_interval_violations));
    std::printf("Duration:           %.3f s (%llu samples)%s\n", seconds, ull(s.samples),
                s.terminator_seen ? "  [stream terminator present]" : "");
    if (auto& ts = p.smpte_timestamp())
        std::printf("SMPTE timestamp:    %02u:%02u:%02u:%02u +%u samples\n", ts->hours, ts->minutes, ts->seconds,
                    ts->frames, ts->samples);
    const TimingStats& t = s.timing;
    if (t.valid && fs) {
        std::printf("Timing:             input->output delay %lld..%lld samples (%.2f..%.2f ms)\n",
                    static_cast<long long>(t.min_delay), static_cast<long long>(t.max_delay), t.min_delay * 1000.0 / fs,
                    t.max_delay * 1000.0 / fs);
        std::printf("                    FIFO model max occupancy %zu bytes (minimum required buffer 120000)\n",
                    t.max_fifo_bytes);
        std::printf("                    peak instantaneous rate %.3f bits/sample = %.0f kbit/s (declared %.0f, FBA limit 18000)\n",
                    t.max_rate_bits_per_sample, t.max_rate_bits_per_sample * fs / 1000.0,
                    m->peak_data_rate / 16.0 * fs / 1000.0);
    }
    const auto& ds = dec.stats();
    std::printf("Reconstruction:\n");
    for (unsigned i = 0; i < m->substreams; ++i) {
        const auto& ls = ds.lossless[i];
        std::printf("  substream %u: %u ch, peak needs %u bits, %u unused LSBs, lossless_check %llu/%llu%s\n", i,
                    dec.substream_output(i).channels, bits_needed(ds.magnitude_or[i]), unused_lsbs(ds.bits_or[i]),
                    ull(ls.passed), ull(ls.compared),
                    ls.compared ? (ls.failed ? "  FAILED" : "  intervals verified")
                                : "  (no complete restart interval: unverified)");
    }
    const DecoderReport rep = dec.report();
    if (rep.tail_unverified_units)
        std::printf("  final interval NOT covered by any lossless_check: %llu access unit(s), %llu sample(s)\n",
                    ull(rep.tail_unverified_units), ull(rep.tail_unverified_samples));
    print_integrity(s, p.framing_stats());
    return 0;
}

int cmd_verify(Input& input, const char* path) {
    StreamParser p;
    Summary sum;
    Decoder dec;
    if (!run_parser(input, path, p, [&](const ParsedAccessUnit& pu) { collect(sum, pu); }, &dec))
        return input.error == 2 ? 2 : 1;
    const ParseStats& s = p.stats();
    const auto& fs = p.framing_stats();
    const TimingStats& t = s.timing;
    int failures = 0;
    auto check = [&](bool ok, const char* what, const std::string& detail = {}) {
        std::printf("[%s] %s%s%s\n", ok ? " OK " : "FAIL", what, detail.empty() ? "" : ": ", detail.c_str());
        if (!ok)
            ++failures;
    };
    auto info = [&](bool ok, const char* what, const std::string& detail = {}) {
        std::printf("[%s] %s%s%s\n", ok ? " OK " : "WARN", what, detail.empty() ? "" : ": ", detail.c_str());
    };
    const MajorSyncInfo* m = p.first_major();
    check(m != nullptr, "TrueHD (FBA) major sync found");
    if (!m)
        return 1;
    check(s.units > 0, "access units framed", std::to_string(s.units));
    check(fs.resyncs == 0, "no loss of synchronisation", std::to_string(fs.resyncs) + " resyncs");
    info(fs.bytes_skipped == 0, "no bytes outside access units", std::to_string(fs.bytes_skipped) + " skipped");
    info(fs.truncated_tail_bytes == 0, "stream ends on an access unit boundary",
         std::to_string(fs.truncated_tail_bytes) + " trailing bytes");
    check(s.check_nibble_failures == 0, "check_nibble (S1 4.1.1)");
    check(s.major_sync_crc_failures == 0, "major_sync_info_CRC (S1 4.2.10)");
    check(s.substream_parity_failures == 0, "substream_parity (S1 4.6.6)");
    check(s.substream_crc_failures == 0, "substream_CRC (S1 4.6.7)");
    check(s.extra_data_failures == 0, "EXTRA_DATA length/parity (S1 4.8)");
    check(s.restart_crc_failures == 0, "restart_header_CRC (S1 4.7.2)",
          std::to_string(s.restart_headers) + " restart headers");
    check(s.segments_failed == 0, "every substream segment parses to its exact length",
          std::to_string(s.segments) + " segments, " + std::to_string(s.blocks) + " blocks");
    uint64_t soft = 0;
    for (unsigned i = 0; i < s.issue_counts.size(); ++i)
        if (!mlp::is_hard(static_cast<mlp::Issue>(i)))
            soft += s.issue_counts[i];
    info(soft == 0, "no constraint warnings", std::to_string(soft));
    check(s.major_interval_violations == 0, "major sync interval 8..128 units (S1 2.5)");
    check(t.output_timing_mismatch_substreams == 0, "output_timing equal across substreams (S1 2.7)");
    info(t.output_timing_discontinuities == 0, "output_timing continuous across restarts",
         std::to_string(t.output_timing_discontinuities) + " splice/branch points");
    check(t.negative_delay_units == 0, "every access unit arrives before its output time");
    check(t.input_timing_nonmonotonic == 0, "input_timing monotonic");
    check(t.max_fifo_bytes <= 120000, "FIFO model occupancy <= 120000 bytes (S1 2.7)", std::to_string(t.max_fifo_bytes));
    check(t.rate_over_limit == 0, "peak rate <= 18 Mbit/s (S1 2.7)");
    info(t.rate_over_declared == 0, "peak rate <= declared peak_data_rate",
         std::to_string(t.rate_over_declared) + " units over");
    const auto pres = describe_presentations(*m, p.first_substream0_mono(), sum.channels[1]);
    for (const auto& pr : pres) {
        if (!pr.present && pr.kind != PresentationKind::Ch16)
            continue;
        if (pr.kind == PresentationKind::Ch16 && !(m->substream_info & 0x80))
            continue;
        std::string d = std::to_string(pr.channels.size()) + " ch";
        bool ok = pr.legal && pr.consistent;
        if (pr.present && !pr.copy && sum.channels[pr.top_substream] &&
            sum.channels[pr.top_substream] != pr.channels.size()) {
            ok = false;
            d += ", but substream " + std::to_string(pr.top_substream) + " codes " +
                 std::to_string(sum.channels[pr.top_substream]);
        }
        if (!pr.note.empty())
            d += " (" + pr.note + ")";
        const std::string what = std::string(to_string(pr.kind)) + " presentation metadata consistent";
        check(ok, what.c_str(), d);
    }
    // Audio reconstruction: every substream, every access unit; the
    // lossless_check in each restart header covers the preceding interval.
    const auto& ds = dec.stats();
    for (unsigned i = 0; i < m->substreams; ++i) {
        const auto& ls = ds.lossless[i];
        const std::string what = "lossless_check substream " + std::to_string(i);
        std::string d = std::to_string(ls.passed) + "/" + std::to_string(ls.compared) + " intervals match";
        if (ls.not_applicable)
            d += ", " + std::to_string(ls.not_applicable) + " n/a (substream tops no presentation)";
        if (ls.compared == 0) {
            std::printf("[WARN] %s: no complete restart interval in this stream; reconstruction NOT verified\n",
                        what.c_str());
        } else {
            check(ls.failed == 0, what.c_str(), d);
        }
    }
    check(ds.concealed_frames == 0, "no concealed access units", std::to_string(ds.concealed_frames));
    if (m->substream_info & 0x80)
        std::printf("[INFO] Atmos object audio/metadata: not decoded (Day 6); only the 16-ch presentation's "
                    "structure was verified\n");
    const DecoderReport rep = dec.report();
    if (failures)
        std::printf("VERIFY FAILED\n");
    else if (rep.substreams_lossless_unverified)
        std::printf("VERIFY PASSED (structure); lossless_check UNVERIFIED for %u substream(s)\n",
                    rep.substreams_lossless_unverified);
    else if (rep.tail_unverified_units)
        std::printf("VERIFY PASSED (structure and lossless_check), except the final %llu sample(s) "
                    "(%llu access unit(s) after the last restart header), which no lossless_check covers\n",
                    ull(rep.tail_unverified_samples), ull(rep.tail_unverified_units));
    else
        std::printf("VERIFY PASSED (structure and lossless_check)\n");
    return failures ? 1 : 0;
}

int cmd_inspect(Input& input, const char* path, bool detailed) {
    StreamParser p;
    const bool ok = run_parser(input, path, p, [&](const ParsedAccessUnit& pu) {
        const auto& i = pu.au.info;
        std::printf("AU %llu @%llu len=%zu in=%llu out=%s%lld %s", ull(pu.au.index), ull(pu.au.stream_offset),
                    i.length_bytes, ull(pu.input_time), pu.output_time_known ? "" : "?",
                    static_cast<long long>(pu.output_time), i.is_major_sync ? "MAJOR" : "minor");
        if (i.extra.present)
            std::printf(" extra=%zuB%s", i.extra.length, i.extra.padding_only ? "(pad)" : "");
        if (pu.au.status != Status::Ok)
            std::printf(" !%s", to_string(pu.au.status));
        std::printf("\n");
        for (unsigned k = 0; k < i.substreams; ++k) {
            const auto& sg = pu.seg[k];
            const auto& st = p.substream(k);
            std::printf("  ss%u %4zuB blocks=%zu samples=%u%s%s", k, i.seg[k].length, sg.blocks.size(), sg.samples,
                        sg.parsed ? "" : " PARSE-FAILED", sg.terminator ? " TERMINATOR" : "");
            if (sg.zero_samples_indicated)
                std::printf(" zero_samples=%u", sg.zero_samples);
            if (sg.has_restart) {
                const auto& r = sg.restart;
                std::printf(" | restart %04X out=%u ch=%u..%u mat=%u noise_shift=%u seed=0x%06X max_shift=%d "
                            "max_lsbs=%u max_bits=%u/%u ep=%d lossless=0x%02X crc=%s assign=",
                            r.sync_word, r.output_timing, r.min_chan, r.max_chan, r.max_matrix_chan, r.noise_shift,
                            r.noise_seed, r.max_shift, r.max_lsbs, r.max_bits, r.max_bits_2, r.error_protect,
                            r.lossless_check, r.crc_ok() ? "ok" : "BAD");
                for (unsigned c = 0; c <= r.max_matrix_chan; ++c)
                    std::printf("%s%u", c ? "," : "", r.ch_assign[c]);
            }
            for (auto is : sg.issues)
                std::printf(" [%s]", mlp::to_string(is));
            std::printf("\n");
            if (!detailed)
                continue;
            for (std::size_t b = 0; b < sg.blocks.size(); ++b) {
                const auto& bi = sg.blocks[b];
                std::printf("    block %zu @bit%zu size=%u data=%zub%s%s", b, bi.bit_offset, bi.blocksize, bi.data_bits,
                            bi.has_header ? " hdr" : "", bi.has_restart ? "+restart" : "");
                if (bi.changed) {
                    std::printf(" changed:");
                    if (bi.changed & mlp::kParamPresence) std::printf(" presence");
                    if (bi.changed & mlp::kParamBlockSize) std::printf(" blocksize");
                    if (bi.changed & mlp::kParamMatrix) std::printf(" matrix");
                    if (bi.changed & mlp::kParamOutputShift) std::printf(" outshift");
                    if (bi.changed & mlp::kParamQuantStep) std::printf(" quant");
                }
                if (bi.channels_changed)
                    std::printf(" chparams=0x%04X", bi.channels_changed);
                std::printf("\n");
            }
            if (sg.has_restart || (pu.au.index == 0)) {
                const auto& m = st.matrix;
                for (unsigned q = 0; q < m.count; ++q) {
                    std::printf("    matrix %u -> ch%u frac=%u bypass_bits=%u noise_shift=%u cf_shift=%d mask=0x%04X coeff(2^-18):",
                                q, m.out_ch[q], m.frac_bits[q], m.bypass_bits[q], m.noise_shift[q], m.cf_shift[q],
                                m.cf_mask[q]);
                    const unsigned nsrc = st.rh.max_matrix_chan + 1 + (st.rh.noise_type() ? 0 : 2);
                    for (unsigned c = 0; c < nsrc; ++c)
                        std::printf(" %d", m.coeff[q][c]);
                    std::printf("\n");
                }
                for (unsigned c = st.rh.min_chan; c <= st.rh.max_chan; ++c) {
                    const auto& cp = st.ch[c];
                    std::printf("    ch%u fir=%u iir=%u shift=%u cb=%u lsbs=%u off=%d quant=%u outshift=%d\n", c,
                                cp.fir.order, cp.iir.order, cp.fir.shift, cp.codebook, cp.huff_lsbs, cp.huff_offset,
                                st.quant_step[c], st.output_shift[c]);
                }
            }
        }
    });
    if (!ok)
        return input.error == 2 ? 2 : 1;
    print_integrity(p.stats(), p.framing_stats());
    return 0;
}

// ---------------------------------------------------------------------------
// decode
// ---------------------------------------------------------------------------
// Exit codes (also documented in docs/CLI.md):
enum ExitCode : int {
    kExitClean = 0,          // decoded; every comparable lossless check passed; no damage
    kExitUsage = 2,          // invalid arguments
    kExitInputIo = 3,        // input cannot be opened or read
    kExitOutputIo = 4,       // output cannot be created or written
    kExitNoStream = 5,       // no Dolby TrueHD (FBA) stream found
    kExitPresentation = 6,   // requested presentation not signalled / layout changed mid-stream
    kExitDataLoss = 7,       // samples do not fit the requested --bits (nothing was truncated)
    kExitEncode = 8,
    kExitWarnings = 10,      // audio intact; leading junk, truncated tail or splices reported
    kExitConcealed = 11,     // silence substituted for damaged or lost audio
    kExitLosslessFail = 12,  // a lossless_check failed: output differs from the encoded audio
    kExitUnverified = 13,    // --require-verified: some substream had no comparable lossless_check
};

// Check names before opening, including relative paths and links. Fail closed on
// lookup errors. A pipe has no name to compare, but stdin can also be a disk file.
bool safe_output_path(const char* in, const std::filesystem::path& out) {
    namespace fs = std::filesystem;
    if (std::strcmp(in, "-") == 0)
        return true;
    std::error_code ec;
    const auto src = fs::weakly_canonical(in, ec);
    if (ec)
        return false;
    const auto dst = fs::weakly_canonical(out, ec);
    if (ec || src == dst)
        return false;
#ifdef _WIN32
    if (_wcsicmp(src.c_str(), dst.c_str()) == 0)
        return false;
#endif
    if (!fs::exists(out, ec))
        return !ec;
    return !fs::equivalent(in, out, ec) && !ec;
}

std::FILE* open_output(std::FILE* input, const char* path) {
#ifdef _WIN32
    // Recheck actual file identities before truncating, even for redirected
    // stdin or a path replaced since the filesystem check.
    std::FILE* out = std::fopen(path, "r+b");
    if (!out)
        return std::fopen(path, "wbx"); // exclusive creation only
    const auto source = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(input)));
    const auto dest = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(out)));
    BY_HANDLE_FILE_INFORMATION a{}, b{};
    if (GetFileType(source) == FILE_TYPE_DISK &&
        (!GetFileInformationByHandle(source, &a) || !GetFileInformationByHandle(dest, &b) ||
         (a.dwVolumeSerialNumber == b.dwVolumeSerialNumber && a.nFileIndexHigh == b.nFileIndexHigh &&
          a.nFileIndexLow == b.nFileIndexLow))) {
        std::fclose(out);
        return nullptr;
    }
    if (_chsize_s(_fileno(out), 0) != 0) {
        std::fclose(out);
        return nullptr;
    }
    return out;
#else
    (void)input;
    return std::fopen(path, "wb");
#endif
}

// A sibling file keeps publication on one filesystem. Exclusive creation
// ensures a failed write can only remove a file created by this command.
bool publish_thd(const std::filesystem::path& dest, std::span<const uint8_t> bytes) {
    namespace fs = std::filesystem;
    for (unsigned attempt = 0; attempt < 64; ++attempt) {
        auto tmp = dest;
        tmp += ".tmp." + std::to_string(attempt);
#ifdef _WIN32
        auto* file = _wfopen(tmp.c_str(), L"wbx");
#else
        auto* file = std::fopen(tmp.c_str(), "wbx");
#endif
        if (!file) {
            if (errno == EEXIST)
                continue;
            return false;
        }
        const bool written = std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
        std::error_code ec;
        if (std::fclose(file) == 0 && written) {
            fs::rename(tmp, dest, ec);
            if (!ec)
                return true;
        }
        fs::remove(tmp, ec);
        return false;
    }
    return false;
}

int pcm_error(pcm::ReadStatus status) {
    using R = pcm::ReadStatus;
    const char* reason = "invalid PCM format or missing raw parameters";
    switch (status) {
    case R::InvalidLayout: reason = "missing or inconsistent speaker layout"; break;
    case R::Truncated: reason = "truncated PCM or incomplete frame"; break;
    case R::DataLoss: reason = "nonzero unused PCM bits"; break;
    case R::IoError: reason = "cannot read seekable PCM input"; break;
    default: break;
    }
    std::fprintf(stderr, "encode: %s\n", reason);
    return status == R::DataLoss ? kExitDataLoss : kExitInputIo;
}

int encode_error(const enc::Encoder& encoder, enc::EncodeStatus status) {
    using E = enc::EncodeStatus;
    if (status == E::Unsupported) {
        std::fprintf(stderr, "encode: unsupported rate, depth, layout, cadence or peak limit\n");
        return kExitUsage;
    }
#if __has_include("pacer.hpp")
    if (const auto& failure = encoder.failed_unit()) {
        const auto& u = *failure;
        const char* reason = status == E::DeadlineMissed ? "DeadlineMissed" :
                             status == E::TooLarge ? "TooLarge" :
                             status == E::FifoOverflow ? "FifoOverflow" : "RateLimit";
        std::fprintf(stderr, "encode: %s at AU %llu (%u bytes, dt=%llu, deadline=%llu, FIFO=%llu, required=%llu bit/s)\n",
                     reason, ull(u.index), u.bytes, ull(u.dt), ull(u.deadline), ull(u.queued_bytes), ull(u.required_bps));
        return kExitEncode;
    }
#else
    (void)encoder;
#endif
    std::fprintf(stderr, "encode: %s\n", status == E::Empty ? "empty PCM input" : "cannot encode PCM losslessly");
    return kExitEncode;
}

int cmd_encode(int argc, char** argv) {
    using R = pcm::ReadStatus;
    using E = enc::EncodeStatus;
    const char* in = nullptr;
    const char* out = nullptr;
    unsigned rate = 0, channels = 0, bits = 0;
    uint32_t mask = 0;
    bool raw = false;
    auto mode = enc::Mode::Compressed;
#if __has_include("pacer.hpp")
    enc::PacingOptions pacing;
#endif
    for (int i = 0; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (!arg.starts_with('-')) {
            if (in)
                return usage();
            in = argv[i];
            continue;
        }
#if __has_include("pacer.hpp")
        if (arg == "--variable-pacing") {
            pacing.variable_pacing = true;
            continue;
        }
#endif
        if (++i == argc)
            return usage();
        const std::string_view value = argv[i];
        if (arg == "-o") {
            if (out || value.empty() || value == "-")
                return usage();
            out = argv[i];
        } else if (arg == "--input-format") {
            if (value != "auto" && value != "raw")
                return usage();
            raw = value == "raw";
        } else if (arg == "--mode") {
            if (value == "literal") mode = enc::Mode::Literal;
            else if (value == "compressed") mode = enc::Mode::Compressed;
            else return usage();
        } else if (arg == "--layout") {
            if (value == "stereo") mask = 0x003;
#if __has_include("pacer.hpp")
            else if (value == "5.1-side") mask = 0x60f;
            else if (value == "5.1-back") mask = 0x03f;
            else if (value == "7.1") mask = 0x63f;
#endif
            else return usage();
        } else {
            unsigned number = 0;
            const auto end = value.data() + value.size();
            const auto result = std::from_chars(value.data(), end, number);
            if (result.ec != std::errc{} || result.ptr != end || !number)
                return usage();
            if (arg == "--rate") rate = number;
            else if (arg == "--channels") channels = number;
            else if (arg == "--bits" && (number == 16 || number == 24 || number == 32)) bits = number;
#if __has_include("pacer.hpp")
            else if (arg == "--cadence") pacing.major_cadence = number;
            else if (arg == "--max-peak") pacing.max_peak = number;
#endif
            else return usage();
        }
    }
    if (!in || !out)
        return usage();
    std::unique_ptr<std::FILE, decltype(&std::fclose)> file(open_input(in), std::fclose);
    if (!file)
        return kExitInputIo;
    if (!safe_output_path(in, out)) {
        std::fprintf(stderr, "encode: unsafe output path %s\n", out);
        return kExitOutputIo;
    }

    // A recognizable container always goes through the bounded reader.
    // --input-format raw disambiguates PCM beginning with a RIFF signature.
    if (!raw) {
        char tag[4]{};
        const auto n = std::fread(tag, 1, sizeof(tag), file.get());
        if (std::ferror(file.get()))
            return pcm_error(R::IoError);
        const std::string_view id(tag, n);
        raw = id != "RIFF" && id != "RF64" && id != "riff";
    }
    pcm::PcmReader reader;
    R opened;
    if (raw) {
        if (!rate || !channels || !bits || !mask) {
            std::fprintf(stderr, "encode: raw input requires --rate, --channels, --bits and --layout\n");
            return kExitUsage;
        }
        using F = pcm::RawFormat;
        const auto format = bits == 16 ? F::S16LE : bits == 24 ? F::S24LE : F::S32LE;
        opened = reader.open_raw(file.get(), format, rate, mask);
    } else {
        opened = reader.open(file.get(), mask);
    }
    if (opened != R::Ok)
        return pcm_error(opened);
    const auto& fmt = reader.format();
    if ((channels && channels != fmt.channels) || (rate && rate != fmt.sample_rate) ||
        (bits && bits != fmt.container_bits)) {
        std::fprintf(stderr, "encode: PCM format disagrees with supplied options\n");
        return kExitUsage;
    }
    enc::Config config{fmt.sample_rate, fmt.channels, fmt.valid_bits, mode};
#if __has_include("pacer.hpp")
    using L = enc::Layout;
    for (auto layout : {L::Stereo, L::Surround51Side, L::Surround51Back, L::Surround71}) {
        if (enc::topology(layout)->wave_mask == fmt.channel_mask)
            config.layout = layout;
    }
    if (enc::topology(config.layout)->wave_mask != fmt.channel_mask)
        return pcm_error(R::InvalidLayout);
    enc::Encoder encoder(config, pacing);
    const unsigned cadence = pacing.major_cadence;
#else
    enc::Encoder encoder(config);
    const unsigned cadence = 8;
#endif
    if (encoder.status() != E::Ok)
        return encode_error(encoder, encoder.status());
    const auto frames = reader.frames_remaining();
    std::vector<int32_t> batch(4096 * fmt.channels);
    std::vector<uint8_t> bytes;
    while (reader.frames_remaining()) {
        std::size_t count = 0;
        if (auto r = reader.read_frames(batch, count); r != R::Ok)
            return pcm_error(r);
        if (auto r = encoder.push(std::span(batch).first(count * fmt.channels), bytes); r != E::Ok)
            return encode_error(encoder, r);
    }
    if (auto r = encoder.finish(bytes); r != E::Ok)
        return encode_error(encoder, r);
    MajorSyncInfo major;
    if (parse_major_sync(std::span(bytes).subspan(kMlpSyncHeaderBytes), major) != Status::Ok)
        return kExitEncode;
    if (!publish_thd(out, bytes)) {
        std::fprintf(stderr, "encode: cannot publish %s\n", out);
        return kExitOutputIo;
    }
    const auto units = encoder.units_written();
    std::fprintf(stderr, "encoded %llu frames, %llu AUs, %llu majors, peak_data_rate=%u, flags=0x%04X, %zu bytes\n",
                 ull(frames), ull(units), ull(1 + (units - 1) / cadence), major.peak_data_rate, major.flags, bytes.size());
    return kExitClean;
}

struct OutputTarget {
    std::string path;
    std::FILE* file = nullptr;
    std::unique_ptr<pcm::FileSink> sink;
    pcm::PcmWriter writer;
    pcm::ChannelMapping mapping;
    unsigned channels = 0;
    unsigned sample_rate = 0;
    std::vector<ChannelLabel> labels;
    bool opened = false;
    uint64_t frames = 0;
    std::vector<int32_t> reordered;
};

std::string kind_suffix(PresentationKind k) {
    switch (k) {
    case PresentationKind::Ch2: return "2ch";
    case PresentationKind::Ch6: return "6ch";
    case PresentationKind::Ch8: return "8ch";
    case PresentationKind::Ch16: return "16ch";
    }
    return "x";
}

std::string labels_string(const std::vector<ChannelLabel>& v) {
    std::string s;
    for (auto& l : v)
        s += (s.empty() ? "" : " ") + to_string(l);
    return s;
}

int cmd_decode(Input& input, const char* in, const char* outp, int argc, char** argv) {
    DecoderOptions opt;
    bool all = false, keep_order = false, require_verified = false;
    unsigned bits = 24;
    std::string format;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        auto value = [&]() -> std::string { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        if (a == "--presentation") {
            const std::string v = value();
            if (v == "best") opt.presentation = PresentationChoice::Best;
            else if (v == "best8") opt.presentation = PresentationChoice::Best8;
            else if (v == "2") opt.presentation = PresentationChoice::Ch2;
            else if (v == "6") opt.presentation = PresentationChoice::Ch6;
            else if (v == "8") opt.presentation = PresentationChoice::Ch8;
            else if (v == "16") opt.presentation = PresentationChoice::Ch16;
            else return usage();
        } else if (a == "--all-presentations") {
            all = true;
        } else if (a == "--format") {
            format = value();
            if (format != "wav" && format != "w64" && format != "rf64" && format != "raw")
                return usage();
        } else if (a == "--bits") {
            bits = static_cast<unsigned>(std::atoi(value().c_str()));
            if (bits != 16 && bits != 20 && bits != 24 && bits != 32)
                return usage();
        } else if (a == "--require-verified") {
            require_verified = true;
        } else if (a == "--keep-order") {
            keep_order = true;
        } else if (a == "--no-gap-fill") {
            opt.fill_gaps = false;
        } else if (a == "--max-gap") {
            opt.max_gap_seconds = std::atof(value().c_str());
        } else {
            std::fprintf(stderr, "unknown option %s\n", a.c_str());
            return usage();
        }
    }
    namespace fs = std::filesystem;
    if (format.empty()) {
        const std::string ext = all ? std::string() : fs::path(outp).extension().string();
        format = ext == ".w64" ? "w64" : ext == ".rf64" ? "rf64" : (ext == ".raw" || ext == ".pcm") ? "raw" : "wav";
    }
    const pcm::Container container = format == "w64"    ? pcm::Container::W64
                                     : format == "rf64" ? pcm::Container::Rf64
                                     : format == "raw"  ? pcm::Container::Raw
                                                        : pcm::Container::Wav;
    const bool to_stdout = std::strcmp(outp, "-") == 0;
    if (all && to_stdout) {
        std::fprintf(stderr, "--all-presentations needs an output directory\n");
        return kExitUsage;
    }
    std::string stem = fs::path(in).stem().string();
    if (stem.empty() || std::strcmp(in, "-") == 0)
        stem = "stdin";
    if (all) {
        std::error_code ec;
        fs::create_directories(outp, ec);
        if (ec) {
            std::fprintf(stderr, "cannot create directory %s: %s\n", outp, ec.message().c_str());
            return kExitOutputIo;
        }
    }

    std::FILE* fin = open_input(in);
    if (!fin)
        return kExitInputIo;

    Decoder dec(opt);
    std::array<OutputTarget, 4> targets;
    int fatal = 0;
    std::string fatal_msg;

    auto open_target = [&](OutputTarget& t, const DecodedFrame& f) -> bool {
        t.channels = f.channels;
        t.sample_rate = f.sample_rate;
        t.labels = f.labels;
        t.mapping = container == pcm::Container::Raw ? pcm::map_channels(f.labels, true)
                                                     : pcm::map_channels(f.labels, keep_order);
        if (container == pcm::Container::Raw) { // raw keeps decoder order, no mask
            t.mapping.mask = 0;
            for (unsigned c = 0; c < f.channels; ++c) t.mapping.order[c] = c;
            t.mapping.file_labels = f.labels;
            t.mapping.reordered = false;
        }
        pcm::Format pf;
        pf.sample_rate = f.sample_rate;
        pf.channels = f.channels;
        pf.container_bits = bits == 20 ? 24 : (bits == 32 ? 32 : bits);
        pf.valid_bits = bits; // 32: 24-bit data MSB-aligned, declared as 32 valid bits
        pf.channel_mask = t.mapping.mask;
        std::string comment = "thd-cli: Dolby TrueHD ";
        comment += to_string(f.presentation);
        comment += " presentation; channels in file order: " + labels_string(t.mapping.file_labels);
        if (!t.mapping.mask)
            comment += "; no speaker mask (" + t.mapping.reason + ")";
        if (f.presentation == PresentationKind::Ch16)
            comment += "; 16-ch channels are object/bed signals, not speaker feeds; decode UNVERIFIED";
        if (to_stdout) {
            t.path = "<stdout>";
            t.file = stdout;
        } else {
            t.path = all ? (fs::path(outp) / (stem + "." + kind_suffix(f.presentation) + "." + format)).string()
                         : std::string(outp);
            if (!safe_output_path(in, t.path)) {
                fatal = kExitOutputIo;
                fatal_msg = "output aliases input or cannot be checked: " + t.path;
                return false;
            }
            t.file = open_output(fin, t.path.c_str());
        }
        if (!t.file) {
            fatal = kExitOutputIo;
            fatal_msg = "cannot create " + t.path;
            return false;
        }
        t.sink = std::make_unique<pcm::FileSink>(t.file, !to_stdout);
        const auto ws = t.writer.open(*t.sink, container, pf, comment);
        if (ws != pcm::WriteStatus::Ok) {
            fatal = kExitOutputIo;
            fatal_msg = t.path + ": " + pcm::to_string(ws);
            return false;
        }
        t.opened = true;
        return true;
    };

    auto write_frame = [&](OutputTarget& t, const DecodedFrame& f) -> bool {
        if (!t.opened && !open_target(t, f))
            return false;
        if (f.channels != t.channels || f.sample_rate != t.sample_rate || f.labels != t.labels) {
            fatal = kExitPresentation;
            fatal_msg = t.path + ": sample rate or channel layout changed mid-stream";
            return false;
        }
        const int32_t* src = f.pcm.data();
        if (t.mapping.reordered) {
            t.reordered.resize(f.pcm.size());
            for (unsigned i = 0; i < f.samples; ++i)
                for (unsigned c = 0; c < f.channels; ++c)
                    t.reordered[static_cast<std::size_t>(i) * f.channels + c] =
                        f.pcm[static_cast<std::size_t>(i) * f.channels + t.mapping.order[c]];
            src = t.reordered.data();
        }
        const auto ws = t.writer.write_frames(src, f.samples);
        if (ws == pcm::WriteStatus::DataLoss) {
            fatal = kExitDataLoss;
            fatal_msg = t.path + ": " + pcm::to_string(ws) + " (requested --bits " + std::to_string(bits) + ")";
            return false;
        }
        if (ws != pcm::WriteStatus::Ok) {
            fatal = kExitOutputIo;
            fatal_msg = t.path + ": " + pcm::to_string(ws);
            return false;
        }
        t.frames += f.samples;
        return true;
    };

    std::vector<unsigned char> buf;
    bool eof = false;
    while (!fatal) {
        Status s;
        if (all) {
            DecodedUnit u;
            s = dec.next_unit(u);
            if (s == Status::Ok) {
                for (unsigned k = 0; k < 4 && !fatal; ++k) {
                    // Copies of smaller presentations are identical to them
                    // and are not written separately.
                    if (u.present[k] && !u.frames[k].copy)
                        write_frame(targets[k], u.frames[k]);
                }
                continue;
            }
        } else {
            DecodedFrame f;
            s = dec.next(f);
            if (s == Status::Ok) {
                write_frame(targets[0], f);
                continue;
            }
            if (s == Status::Unsupported) {
                fatal = kExitPresentation;
                fatal_msg = "requested presentation is not signalled by this stream";
                break;
            }
        }
        if (s == Status::EndOfStream)
            break;
        if (s != Status::NeedMoreData || eof) {
            fatal = kExitInputIo;
            fatal_msg = std::string("unexpected decoder status: ") + to_string(s);
            break;
        }
        const std::size_t n = input.read(fin, buf);
        if (input.error) {
            fatal = input.error;
            fatal_msg = "input rejected";
            break;
        }
        if (n > 0) {
            dec.push(std::span(buf.data(), n));
        } else {
            eof = true;
            dec.finish();
        }
    }
    if (fin != stdin)
        std::fclose(fin);
    for (auto& t : targets) {
        if (!t.file)
            continue;
        const auto ws = t.opened ? t.writer.close() : pcm::WriteStatus::Ok;
        const bool flush_error = std::fflush(t.file) != 0;
        const bool close_error = t.file != stdout && std::fclose(t.file) != 0;
        if (ws != pcm::WriteStatus::Ok || flush_error || close_error) {
            fatal = kExitOutputIo;
            fatal_msg = t.path + ": output finalization failed";
        }
    }

    const DecoderReport r = dec.report();
    const auto& ds = dec.stats();
    if (r.no_stream && !fatal) {
        fatal = kExitNoStream;
        fatal_msg = "no Dolby TrueHD (FBA) stream found";
    }

    // --- report (stderr) ---
    for (const auto& t : targets) {
        if (!t.opened)
            continue;
        std::fprintf(stderr, "wrote %s: %s, %u ch, %llu samples, %u-bit (%u valid), mask 0x%X%s\n", t.path.c_str(),
                     pcm::to_string(container), t.channels, ull(t.frames), bits == 20 ? 24u : bits,
                     bits, t.mapping.mask, t.writer.promoted_to_rf64() ? " [promoted to RF64]" : "");
        std::fprintf(stderr, "  channels (file order): %s%s\n", labels_string(t.mapping.file_labels).c_str(),
                     t.mapping.mask ? "" : ("  [no speaker mask: " + t.mapping.reason + "]").c_str());
    }
    if (all) {
        for (const auto& p : dec.presentations())
            if (p.present && p.copy)
                std::fprintf(stderr, "  %s presentation is a copy of the %s presentation: not written separately\n",
                             to_string(p.kind), to_string(p.copy_of));
        if (dec.presentations().size() == 4 && dec.presentations()[3].present)
            std::fprintf(stderr, "  NOTE: the 16-ch presentation decode is not independently verified\n");
    }
    std::fprintf(stderr, "access units %llu, concealed units %llu, gap fills %llu (%llu samples), discontinuities %llu\n",
                 ull(r.units), ull(r.concealed_units), ull(r.gap_fills), ull(r.gap_samples), ull(r.discontinuities));
    for (std::size_t i = 0; i < ds.discontinuity_positions.size(); ++i)
        std::fprintf(stderr, "  discontinuity before output sample %lld\n",
                     static_cast<long long>(ds.discontinuity_positions[i]));
    std::fprintf(stderr, "framing: %llu bytes in, %llu skipped before sync, %llu skipped after damage, %llu resyncs, "
                         "%llu truncated tail bytes, %llu segment failures, %llu check-word failures\n",
                 ull(r.bytes_in), ull(r.leading_bytes_skipped), ull(r.damaged_bytes_skipped), ull(r.resyncs),
                 ull(r.truncated_tail_bytes), ull(r.segments_failed), ull(r.check_word_failures));
    std::fprintf(stderr, "lossless_check: %llu intervals compared, %llu FAILED", ull(r.lossless_compared),
                 ull(r.lossless_failed));
    if (r.substreams_lossless_unverified)
        std::fprintf(stderr, "; %u substream(s) had no complete restart interval: their output is UNVERIFIED",
                     r.substreams_lossless_unverified);
    if (r.lossless_unverifiable)
        std::fprintf(stderr, "; %llu interval(s) unverifiable after damage", ull(r.lossless_unverifiable));
    std::fprintf(stderr, "\n");
    if (r.tail_unverified_units)
        std::fprintf(stderr,
                     "  final interval NOT verified: %llu access unit(s), %llu sample(s) after the last restart "
                     "header (no later lossless_check exists for it)\n",
                     ull(r.tail_unverified_units), ull(r.tail_unverified_samples));
    if (fatal) {
        std::fprintf(stderr, "ERROR: %s (exit %d)\n", fatal_msg.c_str(), fatal);
        return fatal;
    }
    const DecodeOutcome o = r.outcome();
    int code = o == DecodeOutcome::LosslessFailure ? kExitLosslessFail
               : o == DecodeOutcome::Concealed     ? kExitConcealed
               : o == DecodeOutcome::Warnings      ? kExitWarnings
                                                   : kExitClean;
    std::string verification = r.lossless_failed                       ? "lossless_check mismatch"
                               : r.lossless_compared == 0              ? "lossless UNVERIFIED"
                               : r.substreams_lossless_unverified != 0 ? "lossless PARTLY UNVERIFIED"
                               : r.lossless_unverifiable != 0          ? "lossless verified except intervals lost to damage"
                                                                       : "lossless verified";
    if (!r.lossless_failed && r.lossless_compared && r.tail_unverified_units)
        verification += " except the final " + std::to_string(r.tail_unverified_samples) + " sample(s)";
    if (require_verified && r.substreams_lossless_unverified && code < kExitLosslessFail)
        code = kExitUnverified;
    std::fprintf(stderr, "result: %s, %s (exit %d)\n", to_string(o), verification.c_str(), code);
    return code;
}

int cmd_scan(Input& input, const char* path) {
    std::FILE* f = open_input(path);
    if (!f)
        return 1;
    AccessUnitSplitter sp;
    AccessUnit u;
    std::vector<unsigned char> buf;
    auto drain = [&] {
        while (sp.next(u) == Status::Ok) {
            const auto& i = u.info;
            std::printf("AU %6llu @%-9llu len=%5zu t_in=%5u %s subs=%u [", ull(u.index), ull(u.stream_offset),
                        i.length_bytes, i.input_timing, i.is_major_sync ? "MAJOR" : "minor", i.substreams);
            for (unsigned k = 0; k < i.substreams; ++k)
                std::printf("%s%zu%s", k ? " " : "", i.seg[k].length,
                            i.seg[k].crc_present ? (i.seg[k].parity_ok() && i.seg[k].crc_ok() ? "" : "!") : "-");
            std::printf("] extra=%zu%s %s\n", i.extra.length,
                        i.extra.present ? (i.extra.padding_only ? "(pad)" : (i.extra.parity_ok() ? "(ok)" : "(BAD)")) : "",
                        u.status == Status::Ok ? "" : to_string(u.status));
        }
    };
    std::size_t n;
    while ((n = input.read(f, buf)) > 0) {
        sp.push(std::span(buf.data(), n));
        drain();
    }
    if (input.error) {
        if (f != stdin)
            std::fclose(f);
        return input.error == 2 ? 2 : 1;
    }
    sp.finish();
    drain();
    if (f != stdin)
        std::fclose(f);
    const auto& s = sp.stats();
    std::printf("units=%llu major_syncs=%llu bytes=%llu skipped=%llu resyncs=%llu check_failures=%llu "
                "truncated_tail=%llu\n",
                ull(s.units), ull(s.major_syncs), ull(s.bytes_in), ull(s.bytes_skipped), ull(s.resyncs),
                ull(s.check_failures), ull(s.truncated_tail_bytes));
    return s.check_failures || s.resyncs ? 1 : 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3)
        return usage();
    const std::string cmd = argv[1];
    if (cmd == "encode")
        return cmd_encode(argc - 2, argv + 2);
#ifdef _WIN32
    if (std::strcmp(argv[2], "-") == 0 && _setmode(_fileno(stdin), _O_BINARY) == -1) {
        std::perror("stdin");
        return cmd == "decode" ? kExitInputIo : 1;
    }
    if (cmd == "decode" && argc >= 4 && std::strcmp(argv[3], "-") == 0 &&
        _setmode(_fileno(stdout), _O_BINARY) == -1) {
        std::perror("stdout");
        return kExitOutputIo;
    }
#endif
    Input input;
    int keep = cmd == "decode" ? 4 : 3;
    if (argc < keep)
        return usage();
    for (int i = keep; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--input-format") {
            if (++i == argc)
                return usage();
            input.format = argv[i];
            if (input.format != "auto" && input.format != "thd" && input.format != "mka")
                return usage();
        } else if (arg == "--track") {
            if (++i == argc)
                return usage();
            const auto end = argv[i] + std::strlen(argv[i]);
            const auto result = std::from_chars(argv[i], end, input.track);
            if (result.ec != std::errc{} || result.ptr != end || !input.track)
                return usage();
        } else {
            argv[keep++] = argv[i];
        }
    }
    argc = keep;
    if (input.track && input.format == "thd")
        return usage();
    if (cmd == "info") return cmd_info(input, argv[2]);
    if (cmd == "verify") return cmd_verify(input, argv[2]);
    if (cmd == "inspect") return cmd_inspect(input, argv[2], argc > 3 && std::strcmp(argv[3], "--detailed") == 0);
    if (cmd == "scan") return cmd_scan(input, argv[2]);
    if (cmd == "decode" && argc >= 4) return cmd_decode(input, argv[2], argv[3], argc - 4, argv + 4);
    return usage();
}
