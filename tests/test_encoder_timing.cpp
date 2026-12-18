#include "encoder.hpp"
#include "thd_test.hpp"
#ifdef _WIN32
#include "cli_pipe.hpp"
#include <bcrypt.h>
#endif

#include <algorithm>
#include <array>
#include <cstdio>
#include <random>
#include <string>

namespace {
using namespace thd::enc;
using E = EncodeStatus;
using Samples = std::vector<int32_t>;
using Bytes = std::vector<uint8_t>;
using std::to_string;

TEST_CASE("encoder_timing", "boundaries") {
    for (unsigned rate : {48000u, 96000u, 192000u}) {
        const unsigned n = rate / 1200;
        const auto exact = pace(std::array{1875u, 10u}, rate);
        REQUIRE(exact.constant && exact.status() == E::Ok);
        CHECK_EQ(exact.declared_peak, 240000 / n);
        CHECK_EQ(exact.lead[1], n);
        const auto over = pace(std::array{1876u, 10u}, rate);
        REQUIRE(!over.constant && over.status() == E::Ok);
        CHECK_EQ(over.lead[1], 32766);
        CHECK_EQ(pace(std::array{218u}, rate).declared_peak, 240000 / n);
    }
    const auto tight = pace(std::array{500u, 20u}, 48000, {8, 1000});
    REQUIRE(!tight.constant && tight.status() == E::Ok);
    CHECK_EQ(tight.declared_peak, 1000u);
    CHECK_EQ(32767 + 40 - tight.lead[1], 64);
    const auto equal = pace(std::array{1664u, 1672u, 20u}, 48000, {8, 13});
    REQUIRE(equal.status() == E::DeadlineMissed);
    CHECK_EQ(equal.failure->index, 2u);
    CHECK_EQ(equal.failure->deadline, 32847u); // 16384 + 16463 ticks
    CHECK_EQ(equal.failure->dt, 16463u);
    CHECK(pace(std::array{256u, 20u}, 48000, {8, 1}).status() == E::RateLimit);

    std::array<unsigned, 16> fill;
    fill.fill(7500);
    const auto full = pace(fill, 48000);
    REQUIRE(full.status() == E::Ok && full.max_fifo == 120000);
    CHECK_EQ(full.lead.back(), 32767 - 15 * 120);
    ++fill.back();
    const auto evict = pace(fill, 48000);
    REQUIRE(evict.status() == E::Ok && evict.max_fifo == 112501);
    CHECK_EQ(evict.lead.back(), 15 * 40);
    for (unsigned size : {8191u, 120001u}) {
        auto result = pace(std::array{50u, size}, 96000);
        REQUIRE(result.status() == (size == 8191 ? E::TooLarge : E::FifoOverflow));
        CHECK(result.failure->index == 1 && result.failure->bytes == size &&
              result.failure->deadline == 32847 && result.failure->queued_bytes == 50);
    }
    for (auto opt : {PacingOptions{7}, PacingOptions{129}, PacingOptions{8,0}, PacingOptions{8,6001}})
        CHECK(Encoder({48000,2,24,Mode::Compressed}, opt).status() == E::Unsupported);
}

struct Fixture {
    Config cfg;
    PacingOptions options;
    unsigned units, burst;
    bool constant;
};

Samples make_pcm(const Fixture& f, bool sustained = false) {
    const auto& c = f.cfg;
    const auto stride = c.channels * (c.sample_rate / 1200);
    Samples pcm(f.units * stride);
    std::mt19937 rng(947);
    for (unsigned i = 0; i < f.units; ++i) {
        if (sustained || (i >= 16 && i < 16 + f.burst)) {
            for (unsigned j = 0; j < stride; ++j)
                pcm[i*stride+j] = (int(rng() & 0xffffff) - 8388608) & (c.depth == 16 ? ~255 : -1);
        } else if (i % 127 == 0) {
            for (unsigned j = 0; j < c.channels; ++j)
                pcm[i*stride + j*c.channels+j] = int(j+1) * 98304;
        }
    }
    return pcm;
}

TEST_CASE("encoder_timing", "sustained_noise") {
    for (auto f : {
        Fixture{{192000,6,24,Mode::Compressed,Layout::Surround51Side}, {}, 152, 0, false},
        Fixture{{192000,6,16,Mode::Compressed,Layout::Surround51Back}, {}, 1568, 0, false},
        Fixture{{96000,8,24,Mode::Compressed,Layout::Surround71}, {}, 1568, 0, false}}) {
        auto pcm = make_pcm(f, true);
        Encoder enc(f.cfg, f.options);
        Bytes out{11,22};
        REQUIRE(enc.push(pcm, out) == E::Ok && out.size() == 2);
        const auto result = enc.finish(out);
        REQUIRE(result == E::DeadlineMissed || result == E::RateLimit);
        REQUIRE(enc.failed_unit() && enc.failed_unit()->status == result);
        const auto& x = *enc.failed_unit();
        CHECK(x.index > 0 && x.index < f.units && x.bytes > 1875 && x.deadline > x.dt && x.dt);
        CHECK(x.queued_bytes <= 120000 && x.required_bps > 18000000);
        CHECK(enc.finish(out) == result && out == Bytes({11,22}) && enc.units_written() == 0);
        std::printf("E4FAIL %u %u %u %llu %u %llu %llu %llu %llu\n", f.cfg.sample_rate, f.cfg.channels,
                    f.cfg.depth, x.index, x.bytes, x.dt, x.deadline, x.queued_bytes, x.required_bps);
    }
}

// Independent wire walk. No use of the pacer, splitter or timing model.
// Lift the first output to 65536 and unwrap subsequent arrivals by hand.
void check_wire(const Fixture& f, const Bytes& bytes, std::size_t& restart) {
    const auto& c = f.cfg;
    const unsigned n = c.sample_rate / 1200, cap = f.options.max_peak.value_or(240000 / n);
    const unsigned streams = topology(c.layout)->streams;
    auto word = [&](std::size_t pos) { return unsigned(bytes.at(pos)) * 256 + bytes.at(pos + 1); };
    std::size_t offset = 0;
    unsigned min_lead = 32767, max_lead = 0, max_fifo = 0, largest = 0;
    unsigned peak = 0, measured = 0, wraps = 0, prev_raw = 0, previous_size = 0;
    uint64_t arrival = 0;
    std::vector<uint64_t> totals{0};
    for (unsigned i = 0; i < f.units; ++i) {
        const bool major = i % f.options.major_cadence == 0;
        const uint64_t output = 65536ull + uint64_t{i} * n;
        const unsigned size = (word(offset) & 4095) * 2;
        const auto end = offset + size;
        const auto dir = offset + (major ? 32 : 4);
        REQUIRE(end <= bytes.size() && dir + 2 * streams < end);
        CHECK((word(offset + 4) == 0xf872) == major);
        unsigned x = word(offset) ^ word(offset + 2);
        auto segment = dir + 2 * streams;
        for (unsigned j = 0; j < streams; ++j) {
            const auto entry = word(dir + 2 * j);
            x ^= entry;
            if (major) {
                REQUIRE(segment + 4 <= end);
                CHECK_EQ(word(segment), j == 2 ? 0xf1ebu : 0xf1eau);
                CHECK_EQ(word(segment + 2), output & 65535);
            }
            segment = dir + 2 * streams + 2 * (entry & 4095);
        }
        CHECK_EQ(segment, end);
        CHECK_EQ((x ^ (x >> 4) ^ (x >> 8) ^ (x >> 12)) & 15, 15u);
        if (major) {
            CHECK_EQ(word(offset + 6), 0x6fbau);
            unsigned crc = 0;
            for (auto j = offset + 4; j < offset + 30; ++j) {
                for (int bit = 7; bit >= 0; --bit) {
                    crc = (crc << 1) | ((bytes[j] >> bit) & 1);
                    if (crc & 65536)
                        crc ^= 0x1002d;
                }
            }
            CHECK_EQ(word(offset + 30), crc);
            CHECK_EQ(word(offset + 14), f.constant ? 0x8000u : 0u);
            if (!i)
                peak = word(offset + 18) & 32767;
            CHECK_EQ(word(offset + 18), 32768 + peak);
            CHECK(peak > 0 && peak <= cap);
            if (i && i + f.options.major_cadence < f.units)
                restart = offset;
        }
        const auto raw = word(offset + 2);
        if (i) {
            const unsigned dt = (raw - prev_raw) & 65535;
            REQUIRE(dt > 0 && dt <= 32767);
            arrival += dt;
            wraps += raw < prev_raw;
            CHECK(8ull * previous_size * c.sample_rate <= 18000000ull * dt);
            CHECK(128ull * previous_size <= uint64_t{peak} * dt);
            measured = std::max(measured, (128 * previous_size + dt - 1) / dt);
        } else {
            arrival = raw;
        }
        REQUIRE(arrival < output && output - arrival <= 32767);
        const unsigned lead = static_cast<unsigned>(output - arrival);
        if (f.constant)
            CHECK_EQ(lead, n);
        min_lead = std::min(min_lead, lead);
        max_lead = std::max(max_lead, lead);
        // Fixed output grid gives a direct prefix-sum occupancy oracle.
        const auto due = arrival < 65536 ? 0 : 1 + (arrival - 65536) / n;
        totals.push_back(totals.back() + size);
        const auto queued = totals.back() - totals.at(due);
        CHECK(queued <= 120000);
        max_fifo = std::max(max_fifo, static_cast<unsigned>(queued));
        largest = std::max(largest, size);
        previous_size = size;
        prev_raw = raw;
        offset = end;
    }
    CHECK_EQ(offset, bytes.size());
    CHECK_EQ(peak, f.units == 1 ? cap : measured);
    const auto output_wraps = ((f.units - 1) * n) / 65536;
    if (f.units >= 1800)
        CHECK(wraps >= 2 && output_wraps >= 2);
    if (f.burst)
        CHECK(largest > 1875 && max_fifo > 117000);
    std::printf("E4ROW %u %u %u %u %u %u %zu %u %u %u %u %u %u %u %u\n", c.sample_rate, c.channels, c.depth,
                f.options.major_cadence, f.units, f.burst, bytes.size(), largest, max_fifo, peak, cap,
                min_lead, max_lead, wraps, output_wraps);
    std::fflush(stdout);
}

#ifdef _WIN32
using thdtest::pipe::run;
using thdtest::pipe::cli;

std::array<uint8_t, 32> sha256(const Bytes& bytes) {
    std::array<uint8_t, 32> digest{};
    BCRYPT_ALG_HANDLE provider = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    CHECK(BCryptOpenAlgorithmProvider(&provider, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 &&
          BCryptCreateHash(provider, &hash, nullptr, 0, nullptr, 0, 0) == 0 &&
          BCryptHashData(hash, const_cast<PUCHAR>(bytes.data()), static_cast<ULONG>(bytes.size()), 0) == 0 &&
          BCryptFinishHash(hash, digest.data(), digest.size(), 0) == 0);
    if (hash) BCryptDestroyHash(hash);
    if (provider) BCryptCloseAlgorithmProvider(provider, 0);
    return digest;
}

const std::string ff = thdtest::pipe::quote(std::getenv("THD_FFMPEG") ? std::getenv("THD_FFMPEG") : "ffmpeg") +
                       " -v error ";

Bytes reference(const Samples& pcm, unsigned stride, unsigned channels, unsigned bits) {
    Bytes result;
    for (std::size_t i = 0; i < pcm.size(); ++i) {
        if (i % stride >= channels)
            continue;
        const auto word = static_cast<uint32_t>(pcm[i]) << 8;
        for (unsigned shift = 32 - bits; shift < 32; shift += 8)
            result.push_back(static_cast<uint8_t>(word >> shift));
    }
    return result;
}

void verify(const Bytes& stream, unsigned streams, unsigned intervals) {
    const auto result = run(cli + " verify -", stream);
    const auto report = result.text();
    if (result.code)
        std::fprintf(stderr, "%s", report.c_str());
    REQUIRE(!result.code);
    for (const char* item : {"0 resyncs", "0 skipped", "0 trailing bytes", "0 units over",
                             "no constraint warnings: 0", "no concealed access units: 0"})
        CHECK(report.find(item) != std::string::npos);
    auto warning = report.find("[WARN]");
    for (unsigned i = 0; i < streams; ++i) {
        const auto label = "lossless_check substream " + to_string(i) + ": ";
        if (intervals) {
            const auto k = to_string(intervals);
            CHECK(report.find(label + k + "/" + k + " intervals match") != std::string::npos);
        } else {
            REQUIRE(warning != std::string::npos);
            CHECK(report.find("[WARN] " + label + "no complete restart interval") == warning);
            warning = report.find("[WARN]", warning + 1);
        }
    }
    CHECK(warning == std::string::npos);
}

void oracles(const Fixture& f, const Samples& pcm,
             const Bytes& stream, std::size_t restart) {
    const auto& p = f.cfg;
    const auto depth = p.depth;
    const unsigned n = p.sample_rate / 1200;
    const auto frames = pcm.size() / p.channels;
    const unsigned middle = p.layout == Layout::Surround51Back ? 4 : std::min(6u, p.channels);
    const unsigned intervals = static_cast<unsigned>((frames - 1) / (f.options.major_cadence*n));
    verify(stream, topology(p.layout)->streams, intervals);
    const auto mk = run(ff + "-f truehd -i - -map 0:a:0 -c:a copy -f matroska -", stream);
    REQUIRE(!mk.code && !mk.bytes.empty());
    const auto ext = run(ff + "-i - -map 0:a:0 -c:a copy -bsf:a setts=pts=N:dts=N -f truehd -", mk.bytes);
    REQUIRE(!ext.code && ext.bytes == stream && sha256(ext.bytes) == sha256(stream));
    for (unsigned bits : {depth, 32u}) {
        const unsigned width = bits / 8;
        for (unsigned slot : {2u, 6u, 8u}) {
            const unsigned channels = slot == 2 ? 2 : slot == 6 ? middle : p.channels;
            const auto expected = reference(pcm, p.channels, channels, bits);
            const auto digest = sha256(expected);
            const auto decode = cli + " decode - - --format raw --bits " + to_string(bits) +
                                " --presentation " + to_string(slot);
            const std::string select = slot == 2 ? "-downmix stereo " :
                                       slot == 6 && channels == 6 ? "-downmix \"5.1(side)\" " : "";
            // FFmpeg has no selector for the back layout's four-channel slot.
            const unsigned lanes = channels == 4 ? 6 : channels;
            for (const Bytes* input : {&stream, &mk.bytes, &ext.bytes}) {
                const bool mka = input == &mk.bytes;
                const auto local = run(decode + (intervals ? " --require-verified" : "") +
                                       (mka ? " --input-format mka" : ""), *input);
                REQUIRE(!local.code && local.bytes == expected && sha256(local.bytes) == digest);
                const auto other = run(ff + select + (mka ? "" : "-f truehd ") +
                                       "-i - -map 0:a:0 -f s" + to_string(bits) + "le -", *input);
                REQUIRE(!other.code && other.bytes.size() == frames * lanes * width);
                Bytes projected(expected.size());
                for (std::size_t i = 0; i < frames; ++i) {
                    for (unsigned c = 0; c < channels; ++c) {
                        const unsigned lane = channels == 8 && c >= 4 ? c ^ 2 : c;
                        const auto start = other.bytes.begin() + (i * lanes + lane) * width;
                        std::copy_n(start, width, projected.begin() + (i * channels + c) * width);
                    }
                }
                REQUIRE(projected == local.bytes && sha256(projected) == digest);
            }
            if (intervals >= 2) {
                REQUIRE(restart > 0 && restart < stream.size());
                const auto suffix = run(decode + " --require-verified", Bytes(stream.begin() + restart, stream.end()));
                const auto start = (intervals - 1) * f.options.major_cadence * n;
                CHECK(!suffix.code && suffix.bytes == Bytes(expected.begin() + start*channels*width, expected.end()));
            }
        }
    }
}

#endif

TEST_CASE("encoder_timing", "recovery_via_short_tail_block") {
    // At peak 1 the first AU must be <=255 bytes to fit a 32767-tick gap.
    // The usual partitions pay for eight zero rows at full width.
    const Fixture f{{48000,2,24,Mode::Compressed}, {8,1}, 2, 0, false};
    auto pcm = make_pcm(f, true);
    std::fill(pcm.begin() + 64, pcm.end(), 0);
    Encoder normal(f.cfg);
    Bytes baseline;
    REQUIRE(normal.push(pcm, baseline) == E::Ok && normal.finish(baseline) == E::Ok);
    const unsigned original = ((baseline[0] & 15u) * 256 + baseline[1]) * 2;
    REQUIRE(original > 255);
    Encoder retry(f.cfg, f.options);
    Bytes result;
    REQUIRE(retry.push(pcm, result) == E::Ok && retry.finish(result) == E::Ok);
    const unsigned reduced = ((result[0] & 15u) * 256 + result[1]) * 2;
    CHECK(reduced <= 255);
    std::printf("E4RETRY %u %u\n", original, reduced);
    std::size_t restart = 0;
    check_wire(f, result, restart);
#ifdef _WIN32
    oracles(f, pcm, result, restart);
#endif
}

TEST_CASE("encoder_timing", "wire_and_oracles") {
    constexpr auto compressed = Mode::Compressed;
    for (const Fixture& f : {
        Fixture{{48000,2,16,Mode::Literal}, {}, 1, 0, true},
        Fixture{{48000,2,24,Mode::Literal}, {8, 900}, 25, 0, false},
        Fixture{{48000,6,16,compressed,Layout::Surround51Back}, {128}, 3600, 0, true},
        Fixture{{96000,8,24,compressed,Layout::Surround71}, {128}, 2400, 68, false},
        Fixture{{192000,6,16,compressed,Layout::Surround51Side}, {8}, 112, 68, false},
        Fixture{{192000,6,24,compressed,Layout::Surround51Back}, {8}, 112, 58, false},
        Fixture{{192000,6,24,compressed,Layout::Surround51Side}, {8}, 1800, 58, false},
        Fixture{{96000,8,24,compressed,Layout::Surround71}, {13, 1500, true}, 40, 0, false}}) {
        const auto pcm = make_pcm(f);
        const auto input = std::span(pcm);
        Encoder enc(f.cfg, f.options);
        Bytes bytes;
        REQUIRE(enc.status() == E::Ok);
        REQUIRE(enc.push(input.first(f.cfg.channels), bytes) == E::Ok);
        REQUIRE(enc.push(input.subspan(f.cfg.channels), bytes) == E::Ok && bytes.empty());
        REQUIRE(enc.finish(bytes) == E::Ok && enc.units_written() == f.units);
        std::size_t restart = 0;
        check_wire(f, bytes, restart);
#ifdef _WIN32
        oracles(f, pcm, bytes, restart);
#endif
    }
}

} // namespace
