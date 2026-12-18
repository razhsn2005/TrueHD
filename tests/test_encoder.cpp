#ifdef _WIN32
#include "cli_pipe.hpp"
#include <bcrypt.h>
#endif
#include "encoder.hpp"
#include "decoder.hpp"
#include "parser.hpp"
#include "thd_test.hpp"

#include <algorithm>
#include <array>
#include <random>

namespace {
using namespace thd::enc;
using Samples = std::vector<int32_t>;
using Bytes = std::vector<uint8_t>;
using E = EncodeStatus;

TEST_CASE("encoder", "profiles_empty_and_precision") {
    Bytes out;
    for (Config config : {Config{96000,2,16}, Config{192000,2,24}, Config{44100,2,16},
                          Config{48000,1,24}, Config{48000,6,24}, Config{48000,8,16},
                          Config{48000,2,20}, Config{48000,2,32}, Config{48000,2,0}}) {
        Encoder enc(config);
        CHECK(enc.status() == E::Unsupported);
        CHECK(enc.push(Samples(160), out) == E::Unsupported);
        CHECK(enc.finish(out) == E::Unsupported);
    }
    Encoder empty({});
    CHECK(empty.push({}, out) == E::Ok);
    CHECK(empty.finish(out) == E::Empty);
    Encoder enc({48000,2,16});
    CHECK(enc.push(Samples{0,1}, out) == E::InvalidSamples);
    CHECK(enc.push(Samples{0}, out) == E::InvalidSamples);
    CHECK(enc.push(Samples{8388608,0}, out) == E::InvalidSamples);
    CHECK(enc.push(Samples{0,-8388609}, out) == E::InvalidSamples);
    CHECK(enc.push(Samples(80), out) == E::Ok);
    CHECK(enc.push({}, out) == E::Ok);
    CHECK(out.empty());
    CHECK(enc.finish(out) == E::Ok);
    CHECK(enc.finish(out) == E::Finished);
    CHECK(enc.push(Samples(2), out) == E::Finished);
    CHECK_EQ(out.size(), 220u);
}

enum class Pattern { Silence, Impulse, Extrema, Alternating, Random };

Samples signal(unsigned depth, unsigned frames, Pattern pattern) {
    const int scale = 1 << (24 - depth);
    std::mt19937 rng(0x314159);
    Samples pcm(frames * 2);
    for (unsigned i = 0; i < pcm.size(); ++i) {
        switch (pattern) {
        case Pattern::Silence: break;
        case Pattern::Impulse:
            if (i == 0 || i == pcm.size() - 1)
                pcm[i] = i ? -3 * scale : scale;
            break;
        case Pattern::Extrema: pcm[i] = (i % 2) ? 8388608 - scale : -8388608; break;
        case Pattern::Alternating: pcm[i] = ((i / 2) % 2 ? -1 : 1) * (i % 2 ? 29 : 101) * scale; break;
        case Pattern::Random:
            pcm[i] = static_cast<int32_t>(rng() & ((1u << depth) - 1)) * scale - 8388608;
            break;
        }
    }
    return pcm;
}

void inspect(const Bytes& stream, const Samples& pcm, unsigned depth, std::vector<std::size_t>& offsets) {
    thd::StreamParser parser;
    parser.push(stream);
    parser.finish();
    thd::ParsedAccessUnit unit;
    const unsigned frames = static_cast<unsigned>(pcm.size() / 2);
    const unsigned count = (frames + 39) / 40;
    CHECK_EQ(stream.size(), count * (10 * depth + 10) + 46 * ((count + 7) / 8) + 4);
    uint8_t expected_check = 0;
    for (unsigned i = 0; i < count; ++i) {
        REQUIRE(parser.next(unit) == thd::Status::Ok);
        const auto& au = unit.au.info;
        const bool major = i % 8 == 0;
        const bool last = i + 1 == count;
        const unsigned padding = last ? count * 40 - frames : 0;
        const unsigned size = (depth == 16 ? (major ? 216 : 170) : (major ? 296 : 250)) + (last ? 4 : 0);
        CHECK_EQ(au.length_bytes, size);
        CHECK(au.is_major_sync == major && au.all_checks_ok() && !au.extra.present);
        CHECK_EQ(au.input_timing, static_cast<uint16_t>(40 * i - 40));
        CHECK_EQ(unit.output_time - static_cast<int64_t>(unit.input_time), 40);
        CHECK_EQ(au.substreams, 1u);
        const auto& dir = au.dir[0];
        CHECK(dir.restart_nonexistent == !major && dir.crc_present && !dir.extra_substream_word && !dir.reserved);
        CHECK_EQ(dir.end_ptr, (depth == 16 ? (major ? 91 : 82) : (major ? 131 : 122)) + (last ? 2 : 0));
        const auto& segment = unit.seg[0];
        REQUIRE(segment.parsed && segment.issues.empty() && segment.blocks.size() == 1);
        CHECK(segment.terminator == last && segment.zero_samples == padding);
        CHECK(segment.zero_samples_indicated == (padding != 0));
        const auto& block = segment.blocks.front();
        CHECK(block.has_header == major && block.has_restart == major);
        CHECK_EQ(block.blocksize, 40u);
        CHECK_EQ(block.data_bits, 80u * depth);
        CHECK_EQ(block.changed, major ? (depth == 16 ? 0x90 : 0x80) : 0);
        CHECK_EQ(block.channels_changed, 0);
        for (unsigned c = 0; c < 2; ++c) {
            const auto& state = parser.substream(0);
            CHECK_EQ(state.quant_step[c], 24 - depth);
            CHECK(state.ch[c].codebook == 0 && state.ch[c].huff_offset == 0 && state.ch[c].huff_lsbs == 24);
        }
        if (major) {
            offsets.push_back(unit.au.stream_offset);
            const auto& m = au.major;
            CHECK(m.format_sync == 0xf8726fba && m.format_info_raw == 0x8001 && m.signature == 0xb752);
            CHECK(m.flags == 0x8000 && m.variable_rate && m.substream_info == 0x14);
            CHECK_EQ(m.peak_data_rate, depth == 16 ? 692 : 948);
            const auto& cm = m.channel_meaning;
            CHECK(cm.dialogue_norm_2ch == 31 && cm.dialogue_norm_6ch == 31 && cm.dialogue_norm_8ch == 31);
            CHECK(cm.mix_level_2ch == 15 && cm.mix_level_6ch == 15 && cm.mix_level_8ch == 15);
            const auto& r = segment.restart;
            CHECK(r.sync_word == 0x31ea && r.min_chan == 0 && r.max_chan == 1 && r.max_matrix_chan == 1);
            CHECK(r.ch_assign[0] == 0 && r.ch_assign[1] == 1 && r.noise_seed == 0x123456);
            CHECK(!r.noise_shift && !r.max_shift && !r.error_protect && !r.reserved);
            CHECK(r.max_lsbs == 24 && r.max_bits == 24 && r.max_bits_2 == 24);
            CHECK(r.crc_ok() && r.bit_offset == 2 && r.bit_length == 125);
            CHECK_EQ(r.output_timing, static_cast<uint16_t>(i * 40));
            CHECK_EQ(r.lossless_check, expected_check);
            expected_check = 0;
        }
        for (unsigned j = i * 80; j < std::min<unsigned>((i + 1) * 80, pcm.size()); ++j) {
            const uint32_t term = (static_cast<uint32_t>(pcm[j]) & 0xffffffu) << (j % 2);
            for (unsigned shift = 0; shift < 32; shift += 8)
                expected_check ^= static_cast<uint8_t>(term >> shift);
        }
    }
    CHECK(parser.next(unit) == thd::Status::EndOfStream);
    CHECK_EQ(parser.stats().samples, frames);
    const auto& t = parser.stats().timing;
    CHECK(t.max_fifo_bytes <= 300 && !t.rate_over_limit && !t.rate_over_declared);
    CHECK(!t.input_timing_nonmonotonic && !t.zero_input_interval && !t.output_timing_discontinuities);
    const auto& f = parser.framing_stats();
    CHECK(!f.resyncs && !f.bytes_skipped && !f.truncated_tail_bytes);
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

void oracles(const Bytes& stream, const Samples& pcm, unsigned depth, const std::vector<std::size_t>& offsets) {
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
    const auto warning = report.find("[WARN]");
    if (offsets.size() > 1) {
        CHECK(warning == std::string::npos);
        CHECK(report.find("lossless_check substream 0: 1/1 intervals match") != std::string::npos);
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
        for (std::size_t j = 1; j < offsets.size(); ++j) {
            const Bytes suffix(stream.begin() + offsets[j], stream.end());
            const auto restart = run(decode, suffix);
            CHECK(restart.code == 0 && restart.bytes == reference(std::span(pcm).subspan(j * 640), bits));
        }
    }
}
#endif

TEST_CASE("encoder", "literal_stereo") {
    for (unsigned depth : {16u, 24u}) {
        for (auto pattern : {Pattern::Silence, Pattern::Impulse, Pattern::Extrema, Pattern::Alternating, Pattern::Random}) {
            for (unsigned frames : {1u,39u,40u,41u,320u,321u,360u,400u}) {
                const auto pcm = signal(depth, frames, pattern);
                Encoder enc({48000,2,depth});
                Bytes stream;
                auto left = std::span(pcm);
                while (!left.empty()) {
                    const auto count = std::min<std::size_t>(left.size(), 34);
                    REQUIRE(enc.push(left.first(count), stream) == E::Ok);
                    left = left.subspan(count);
                }
                CHECK_EQ(enc.units_written(), (frames - 1) / 40);
                REQUIRE(enc.finish(stream) == E::Ok);
                std::vector<std::size_t> offsets;
                inspect(stream, pcm, depth, offsets);
                REQUIRE(offsets.size() == (frames + 319) / 320);
#ifdef _WIN32
                oracles(stream, pcm, depth, offsets);
#endif
            }
        }
    }
}

TEST_CASE("encoder", "wrap_and_multiple_intervals") {
    const auto pcm = signal(24, 65701, Pattern::Random);
    Bytes stream;
    Encoder enc({});
    REQUIRE(enc.push(pcm, stream) == E::Ok);
    REQUIRE(enc.finish(stream) == E::Ok);
    std::vector<std::size_t> offsets;
    inspect(stream, pcm, 24, offsets);
    REQUIRE(offsets.size() == 206);
    // Start a fresh decoder at each major, including the first one after wrap.
    offsets.push_back(stream.size());
    auto remaining = std::span(pcm);
    for (std::size_t i = 1; i < offsets.size(); ++i) {
        thd::Decoder decoder;
        decoder.push(std::span(stream).subspan(offsets[i - 1], offsets[i] - offsets[i - 1]));
        decoder.finish();
        thd::DecodedFrame frame;
        thd::Status status;
        while ((status = decoder.next(frame)) == thd::Status::Ok) {
            REQUIRE(!frame.concealed && !frame.gap_fill && frame.pcm.size() <= remaining.size());
            REQUIRE(std::equal(frame.pcm.begin(), frame.pcm.end(), remaining.begin()));
            remaining = remaining.subspan(frame.pcm.size());
        }
        CHECK(status == thd::Status::EndOfStream);
    }
    CHECK(remaining.empty());
}
} // namespace
