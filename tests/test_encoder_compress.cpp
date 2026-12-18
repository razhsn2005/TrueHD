#ifdef _WIN32
#include "cli_pipe.hpp"
#include <bcrypt.h>
#endif

#include "bitstream.hpp"
#include "encoder.hpp"
#include "parser.hpp"
#include "thd_test.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <random>
#include <string>

namespace {
using namespace thd::enc;
using Samples = std::vector<int32_t>;
using Bytes = std::vector<uint8_t>;
using E = EncodeStatus;

TEST_CASE("encoder_compress", "integer_contract") {
    CHECK_EQ(trailing_zeroes(Samples(40)), 15u);
    CHECK_EQ(trailing_zeroes(Samples{-8, 0, 12}), 2u);
    CHECK_EQ(align_prediction(-1, 2), -4);
    Plane diff;
    const Fir identity{1, 0, 2, 0, {1}};
    REQUIRE(predict(Samples{0,4}, {-1}, identity, 2, diff));
    CHECK_EQ(diff[0], 4);
    CHECK(!predict(Samples{1}, {}, identity, 2, diff));
    CHECK(!predict(Samples{0}, {INT32_MAX}, Fir{1,0,3,0,{2}}, 0, diff));
    CHECK(estimate_fir(Samples(40)).empty());
    Samples impulse(40);
    impulse[0] = 1;
    const auto filters = estimate_fir(impulse);
    REQUIRE(filters.size() == 8);
    for (unsigned k = 0; k < filters.size(); ++k) {
        const auto& f = filters[k];
        CHECK(f.order == k + 1 && f.shift <= 15 && f.width && f.width + f.scale <= 16);
    }
    CHECK_EQ(choose_residual(Samples{1}, 1, {}, 0).bits, UINT32_MAX);
    const auto outside = choose_residual(Samples(80, 16384), 0, {}, 0);
    CHECK(outside.coding.offset <= 16383 && outside.bits > 0);
    CHECK_EQ(channel_bits({}, {}, Fir{}.bits()), 14u);
    Stereo coded;
    CHECK(!transform(Samples{8388607,-8388608}, Lift::LeftMinusRight, coded));
    CHECK(!transform(Samples{-8388608,8388607}, Lift::RightMinusLeft, coded));
    REQUIRE(transform(Samples{-1,3}, Lift::LeftMinusRight, coded));
    CHECK(!inverse_matches(Samples{-1,3}, Lift::LeftMinusRight, coded, 0, 1, 2));
    CHECK(inverse_matches(Samples{-1,3}, Lift::LeftMinusRight, coded, 0, 1, 0));
    for (int h : {-16384, 0, 16383}) {
        const auto choice = choose_residual(Samples(80, h), 0, {}, 0);
        CHECK_EQ(choice.bits, 0u);
        CHECK_EQ(choice.coding.offset, h);
        CHECK_EQ(choice.coding.lsbs, 0u);
    }
    const Coding inherited{0, 2, -2};
    const auto tie = choose_residual(Samples{-3,-2,-3,-2,-3,-2,-3,-2}, 0, inherited, 0);
    CHECK(tie.coding == inherited);
    CHECK_EQ(channel_bits(inherited, {0,2,0}, 0), 25u);
    const Unit unit{40,24,0,0,false,0};
    Plan plan;
    plan.count = 1;
    plan.blocks[0].size = 40;
    plan.bits = 135 + 16 + 40 * 48 + 1;
    Bytes out;
    REQUIRE(pack_au(unit, {}, plan, out));
    CHECK_EQ(out.size(), 296u);
    --plan.bits;
    CHECK(!pack_au(unit, {}, plan, out));
    CHECK_EQ(out.size(), 296u);
    for (auto config : {Config{44100,2,24,Mode::Compressed}, Config{48000,6,24,Mode::Compressed},
                        Config{96000,2,20,Mode::Literal}, Config{192000,2,32,Mode::Compressed}})
        CHECK(Encoder(config).status() == E::Unsupported);
}

struct Features final : thd::ParseObserver {
    std::array<unsigned, 4> uses{};
    unsigned books = 0, lifts = 0, filters = 0, clears = 0, splits = 0, q15 = 0, b0 = 0, raw = 0;
    std::array<unsigned, 2> prior{};
    void on_block(thd::mlp::SubstreamState& st, thd::mlp::SampleBuffer&, const thd::mlp::BypassBuffer&,
                  unsigned, unsigned) override {
        lifts += st.matrix.count;
        bool literal = !st.matrix.count;
        for (unsigned c = 0; c < 2; ++c) {
            const auto& cp = st.ch[c];
            CHECK(!cp.iir.order && !st.output_shift[c]);
            ++uses[cp.codebook];
            books |= 1u << cp.codebook;
            filters += cp.fir.order != 0;
            clears += prior[c] && !cp.fir.order;
            prior[c] = cp.fir.order;
            q15 += st.quant_step[c] == 15;
            b0 += cp.huff_lsbs == st.quant_step[c];
            literal &= !cp.codebook && cp.huff_lsbs == 24 && !cp.huff_offset && !cp.fir.order;
        }
        raw += literal;
    }
};

void inspect(const Bytes& stream, unsigned rate, unsigned depth, unsigned frames, Mode mode,
             Features& features, std::vector<std::size_t>& offsets) {
    thd::StreamParser parser;
    parser.set_observer(&features);
    parser.push(stream);
    parser.finish();
    thd::ParsedAccessUnit unit;
    const unsigned n = rate / 1200, count = (frames + n - 1) / n;
    unsigned peak = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (i % 8 == 0)
            features.prior = {};
        const auto before = features.raw;
        REQUIRE(parser.next(unit) == thd::Status::Ok);
        const auto& au = unit.au.info;
        const auto& seg = unit.seg[0];
        REQUIRE(seg.parsed && seg.issues.empty() && au.all_checks_ok());
        if (mode == Mode::Compressed && count == 64 && i >= 48 && i < 56)
            CHECK(features.raw == before + 1); // independent full-range white noise
        CHECK(au.is_major_sync == (i % 8 == 0));
        CHECK_EQ(au.input_timing, static_cast<uint16_t>(n * i - n));
        CHECK_EQ(unit.output_time - static_cast<int64_t>(unit.input_time), n);
        CHECK(seg.terminator == (i + 1 == count));
        CHECK(seg.blocks.size() <= 4);
        features.splits += seg.blocks.size() > 1;
        const auto bound = n * depth / 4 + (au.is_major_sync ? 56 : 10) + (seg.terminator ? 4 : 0);
        CHECK(au.length_bytes <= bound);
        if (mode == Mode::Literal)
            CHECK_EQ(au.length_bytes, bound);
        if (au.is_major_sync) {
            offsets.push_back(unit.au.stream_offset);
            const auto& m = au.major;
            CHECK_EQ(thd::sampling_rate_hz(m.format_info.audio_sampling_frequency), rate);
            CHECK(m.variable_rate && m.flags == 0x8000 && m.substream_info == 0x14);
            CHECK_EQ(m.peak_data_rate, parser.first_major()->peak_data_rate);
            CHECK_EQ(seg.restart.output_timing, static_cast<uint16_t>(n * i));
        }
        if (!seg.terminator)
            peak = std::max<unsigned>(peak, (128 * au.length_bytes + n - 1) / n);
    }
    CHECK(parser.next(unit) == thd::Status::EndOfStream);
    CHECK_EQ(parser.stats().samples, frames);
    const auto& t = parser.stats().timing;
    CHECK(!t.rate_over_declared && !t.rate_over_limit && !t.output_timing_discontinuities);
    CHECK_EQ(parser.first_major()->peak_data_rate, mode == Mode::Literal || count == 1 ? literal_peak(n,depth) : peak);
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

Bytes reference(std::span<const int32_t> pcm, unsigned bits) {
    Bytes result;
    for (auto sample : pcm) {
        const uint32_t word = static_cast<uint32_t>(sample) << 8;
        for (unsigned shift = 32 - bits; shift < 32; shift += 8)
            result.push_back(static_cast<uint8_t>(word >> shift));
    }
    return result;
}

void oracles(const Bytes& stream, const Samples& pcm, unsigned depth, unsigned n, const std::vector<std::size_t>& offsets, bool standalone) {
    const char* path = std::getenv("THD_FFMPEG");
    const auto ff = thdtest::pipe::quote(path ? path : "ffmpeg") + " -v error ";
    const auto input = ff + "-f truehd -i - -map 0:a:0 ";
    // cmd_verify accepts extra arguments, but only cmd_decode enforces this flag.
    const std::string strict = offsets.size() > 1 ? " --require-verified" : "";
    const auto verify = run(cli + " verify -" + strict, stream);
    REQUIRE(verify.code == 0);
    const auto report = verify.text();
    CHECK(report.find("0 resyncs") != std::string::npos && report.find("0 skipped") != std::string::npos);
    CHECK(report.find("no concealed access units: 0") != std::string::npos);
    CHECK(report.find("0 trailing bytes") != std::string::npos);
    CHECK(report.find("0 units over") != std::string::npos);
    const auto warning = report.find("[WARN]");
    if (offsets.size() > 1) {
        CHECK(warning == std::string::npos);
        const auto comparisons = std::to_string(offsets.size() - 1);
        CHECK(report.find("lossless_check substream 0: " + comparisons + "/" + comparisons + " intervals match") != std::string::npos);
    } else {
        REQUIRE(warning != std::string::npos);
        CHECK(report.find("[WARN] lossless_check substream 0: no complete restart interval") == warning);
        CHECK(report.find("[WARN]", warning + 1) == std::string::npos);
    }

    const auto mk = run(input + "-c:a copy -f matroska -", stream);
    REQUIRE(mk.code == 0 && !mk.bytes.empty());
    const auto extracted = run(ff + "-i - -map 0:a:0 -c:a copy -bsf:a setts=pts=N:dts=N -f truehd -", mk.bytes);
    CHECK(extracted.code == 0 && extracted.bytes == stream);
    CHECK(sha256(extracted.bytes) == sha256(stream));
    for (unsigned bits : {depth, 32u}) {
        const auto expected = reference(pcm, bits);
        const auto width = std::to_string(bits);
        const auto decode = cli + " decode - - --format raw --bits " + width;
        const auto native = run(decode + strict, stream);
        const auto other = run(input + "-f s" + width + "le -", stream);
        CHECK(native.code == 0 && native.bytes == expected);
        CHECK(other.code == 0 && other.bytes == expected);
        CHECK(sha256(native.bytes) == sha256(other.bytes));
        const auto remux = run(decode + " --input-format mka", mk.bytes);
        CHECK(remux.code == 0 && remux.bytes == expected);
        for (std::size_t j = 1; standalone && j < offsets.size(); ++j) {
            const Bytes suffix(stream.begin() + offsets[j], stream.end());
            const auto restart = run(decode, suffix);
            CHECK(restart.code == 0 && restart.bytes == reference(std::span(pcm).subspan(j * 16 * n), bits));
        }
    }
}
#endif


Samples corpus(unsigned rate, unsigned depth) {
    const unsigned n = rate / 1200;
    const int scale = 1 << (24 - depth);
    const int amplitude = (1 << (depth - 2)) - 1;
    std::mt19937 random(182);
    Samples samples;
    for (unsigned i = 0; i < 64 * n; ++i) {
        const unsigned au = i / n;
        const int tone = static_cast<int>(amplitude * std::sin(6.283185307179586 * 917 * i / rate));
        auto noise = [&] { return static_cast<int>(random() >> (32 - depth)) - (1 << (depth - 1)); };
        int l = 0, r = 0;
        switch (au / 8) {
        case 0: break;
        case 1: l = r = noise(); break;
        case 2: l = tone; r = -tone; break;
        case 3: l = noise() / 2; r = l + int(random() % 7) - 3; break;
        case 4:
            if (au < 37) {
                l = tone;
                r = int(i % (8 * n)) * 9;
            }
            break;
        case 5:
            if (i % n == n / 2) {
                l = amplitude;
                r = -amplitude;
            }
            break;
        case 6: l = noise(); r = noise(); break;
        case 7:
            l = int(random() % 251) - 125;
            l *= 32768 / scale;
            r = int(random() % (au % 2 ? 15 : 5)) - 2;
            break;
        }
        samples.push_back(l * scale);
        samples.push_back(r * scale);
    }
    return samples;
}

void exercise(const Samples& pcm, unsigned rate, unsigned depth, Mode mode, Features& features,
              Bytes& bytes, bool standalone) {
    Encoder enc({rate,2,depth,mode});
    const unsigned n = rate / 1200;
    auto input = std::span(pcm);
    while (!input.empty()) {
        auto part = input.first(std::min<std::size_t>(input.size(), 2 * (3 * n + 7)));
        REQUIRE(enc.push(part, bytes) == E::Ok);
        input = input.subspan(part.size());
    }
    REQUIRE(enc.finish(bytes) == E::Ok);
    std::vector<std::size_t> offsets;
    inspect(bytes, rate, depth, pcm.size() / 2, mode, features, offsets);
    REQUIRE(!offsets.empty());
#ifdef _WIN32
    oracles(bytes, pcm, depth, n, offsets, standalone);
#endif
}

TEST_CASE("encoder_compress", "six_profiles") {
    Features observed;
    for (unsigned rate : {48000u, 96000u, 192000u}) {
        for (unsigned depth : {16u, 24u}) {
            const auto pcm = corpus(rate, depth);
            Features baseline;
            Bytes literal, compressed;
            std::printf("PROFILE %u/%u\n", rate, depth);
            exercise(pcm, rate, depth, Mode::Literal, baseline, literal, true);
            exercise(pcm, rate, depth, Mode::Compressed, observed, compressed, true);
            CHECK(compressed.size() < literal.size());
#ifdef _WIN32
            const auto raw = reference(pcm, depth);
            const char* path = std::getenv("THD_FFMPEG");
            const auto ff = thdtest::pipe::quote(path ? path : "ffmpeg");
            const auto encoded = run(ff + " -v error -f s" + std::to_string(depth) + "le -ar " +
                                     std::to_string(rate) + " -ac 2 -i - -c:a truehd -strict experimental -sample_fmt " +
                                     (depth == 16 ? "s16p" : "s32p") + " -f truehd -", raw);
            REQUIRE(encoded.code == 0 && !encoded.bytes.empty());
            const auto decoded = run(ff + " -v error -f truehd -i - -f s" + std::to_string(depth) + "le -", encoded.bytes);
            std::printf("FFREF %u %u %zu exact=%u\n", rate, depth, decoded.bytes.size(),
                        unsigned(decoded.code == 0 && decoded.bytes == raw));
            std::printf("RATIO %u %u %zu %zu %zu %zu\n", rate, depth, raw.size(), literal.size(),
                        compressed.size(), encoded.bytes.size());
#endif
        }
    }
    std::printf("FEATURES books=%u matrix=%u FIR=%u clears=%u splits=%u q15=%u b0=%u raw=%u\n",
                observed.books, observed.lifts, observed.filters, observed.clears, observed.splits,
                observed.q15, observed.b0, observed.raw);
    std::printf("BOOKS %u %u %u %u\n", observed.uses[0], observed.uses[1], observed.uses[2], observed.uses[3]);
    CHECK_EQ(observed.books, 15u);
    CHECK(observed.lifts && observed.filters && observed.clears);
    CHECK(observed.splits && observed.q15 && observed.b0 && observed.raw);
}

TEST_CASE("encoder_compress", "boundaries") {
    for (unsigned rate : {48000u, 96000u, 192000u}) {
        const unsigned n = rate / 1200;
        for (unsigned depth : {16u, 24u}) {
            for (unsigned frames : {1u, n-1, n, n+1, 8*n, 8*n+1, 10*n}) {
                Samples pcm(frames * 2);
                pcm.front() = -8388608;
                pcm.back() = 8388608 - (1 << (24-depth));
                Features features;
                Bytes stream;
                exercise(pcm, rate, depth, Mode::Compressed, features, stream, true);
            }
        }
    }
}

TEST_CASE("encoder_compress", "clock_wrap") {
    for (unsigned rate : {96000u, 192000u}) {
        const unsigned frames = rate == 96000 ? 144000 : 384000;
        Samples pcm(2 * frames);
        for (unsigned i = 0; i < frames; i += rate / 20)
            pcm[2*i] = 123457 + i;
        Features features;
        Bytes stream;
        exercise(pcm, rate, 24, Mode::Compressed, features, stream, false);
    }
}
} // namespace
