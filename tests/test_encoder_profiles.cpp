#include "encoder.hpp"
#include "parser.hpp"
#include "pcm_reader.hpp"
#include "thd_test.hpp"
#ifdef _WIN32
#include "cli_pipe.hpp"
#include "cli_test.hpp"
#include <bcrypt.h>
#endif

#include <algorithm>
#include <cmath>
#include <memory>
#include <random>

namespace {
using namespace thd::enc;
using Samples = std::vector<int32_t>;
using Bytes = std::vector<uint8_t>;
using E = EncodeStatus;
using K = thd::ChannelKind;
using std::to_string;

struct Profile {
    Layout layout;
    const char* name;
    unsigned mask, channels, middle, streams, info, a6, a8;
};
constexpr Profile profiles[] = {
    {Layout::Stereo, "stereo", 3, 2, 2, 1, 0x14, 1, 1},
    {Layout::Surround51Side, "5.1(side)", 0x60f, 6, 6, 2, 0x3c, 15, 15},
    {Layout::Surround51Back, "5.1", 0x3f, 6, 4, 3, 0x7c, 7, 0x47},
    {Layout::Surround71, "7.1", 0x63f, 8, 6, 3, 0x7c, 15, 0x4f},
};

Samples signal(unsigned n, unsigned frames, unsigned channels, unsigned depth) {
    Samples samples(frames * channels);
    const int scale = depth == 16 ? 256 : 241; // odd multiplier exercises all 24 bits
    for (unsigned i = 0; i < frames; ++i) {
        const auto au = i / n;
        for (unsigned c = 0; c < channels; ++c) {
            int x = 0;
            if (au == 0 && i == 2 + 4 * c)
                x = (c % 2 ? -1 : 1) * (30001 - int(c) * 301);
            if (au >= 1 && au < 7)
                x = static_cast<int>(12001 * std::sin(0.037 * i + 0.41 * (c / 2))) + int(c * 37);
            if (au >= 8 && au < 15)
                x = (int(i - 8 * n) - 240) * (7 + int(c / 2)) + int(c) * 11;
            samples[i * channels + c] = x * scale;
        }
    }
    samples.back() = -101 * scale;
    return samples;
}

struct Observations final : thd::ParseObserver {
    unsigned stream = 0, eb_splits = 0;
    unsigned lifts[3]{}, fir[3]{};
    bool major = false;

    void on_access_unit(const thd::AccessUnitInfo& au, unsigned) override {
        stream = 0;
        major = au.is_major_sync;
    }
    void on_substream(unsigned index, thd::mlp::SubstreamState&, thd::mlp::SampleBuffer&,
                      thd::mlp::BypassBuffer&, const thd::mlp::SegmentInfo& info) override {
        if (index == 2 && info.blocks.size() == 2)
            ++eb_splits;
        ++stream;
    }
    void on_block(thd::mlp::SubstreamState& st, thd::mlp::SampleBuffer&, const thd::mlp::BypassBuffer&,
                  unsigned pos, unsigned count) override {
        REQUIRE(stream < 3 && count >= 8);
        for (unsigned c = 0; c < st.rh.min_chan; ++c)
            CHECK(!st.quant_step[c] && !st.output_shift[c]);
        for (unsigned c = st.rh.min_chan; c <= st.rh.max_chan; ++c) {
            CHECK(!st.ch[c].iir.order && !st.output_shift[c]);
            if (major && pos == 0)
                CHECK(!st.ch[c].fir.order);
            fir[stream] += st.ch[c].fir.order != 0;
        }
        for (unsigned k = 0; k < st.matrix.count; ++k) {
            CHECK(st.matrix.out_ch[k] >= st.rh.min_chan && st.matrix.out_ch[k] <= st.rh.max_chan);
            CHECK(!st.matrix.noise_shift[k] && !st.matrix.frac_bits[k] && !st.matrix.bypass_bits[k]);
            for (unsigned c = 0; c < st.matrix.coeff[k].size(); ++c)
                if (c < st.rh.min_chan || c > st.rh.max_chan)
                    CHECK(!st.matrix.coeff[k][c]);
            ++lifts[stream];
        }
    }
};

void metadata(const thd::MajorSyncInfo& m, const Profile& p, unsigned rate) {
    CHECK_EQ(thd::sampling_rate_hz(m.format_info.audio_sampling_frequency), rate);
    CHECK_EQ(m.format_info_raw & 0x0fffffff, (p.a6 << 15) | p.a8);
    CHECK(m.substreams == p.streams && m.substream_info == p.info && m.flags == 0x8000 && m.variable_rate);
    const auto& meaning = m.channel_meaning;
    CHECK(meaning.dialogue_norm_2ch == 31 && meaning.dialogue_norm_6ch == 31 && meaning.dialogue_norm_8ch == 31);
    CHECK(meaning.mix_level_2ch == 15 && meaning.mix_level_6ch == 15 && meaning.mix_level_8ch == 15);
    CHECK(!meaning.control_enabled_2ch && !meaning.control_enabled_6ch && !meaning.control_enabled_8ch);
    const auto slots = thd::describe_presentations(m);
    const unsigned counts[] = {2, p.middle, p.channels};
    const K labels[] = {K::L,K::R,K::C,K::LFE,K::Ls,K::Rs,K::Lb,K::Rb};
    for (unsigned k = 0; k < 3; ++k) {
        const auto& slot = slots[k];
        const unsigned top = std::min(k, p.streams - 1);
        REQUIRE(slot.present && slot.legal && slot.consistent && slot.channels.size() == counts[k]);
        CHECK(slot.top_substream == top && slot.substream_mask == (2u << top) - 1 && slot.copy == (k > top));
        for (unsigned c = 0; c < counts[k]; ++c) {
            const unsigned lane = p.layout == Layout::Surround51Back && c >= 4 ? c + 2 : c;
            CHECK(slot.channels[c].kind == labels[lane]);
        }
    }
}

void inspect(const Bytes& bytes, const Profile& p, unsigned rate, unsigned frames,
             Observations& obs, unsigned& peak, std::size_t& restart) {
    const auto initial_lifts = std::to_array(obs.lifts);
    thd::StreamParser parser;
    parser.set_observer(&obs);
    parser.push(bytes);
    parser.finish();
    thd::ParsedAccessUnit u;
    const unsigned n = rate / 1200, count = (frames + n - 1) / n;
    unsigned measured = 0;
    for (unsigned i = 0; i < count; ++i) {
        REQUIRE(parser.next(u) == thd::Status::Ok);
        const auto& a = u.au.info;
        REQUIRE(a.all_checks_ok() && !a.extra.present && a.substreams == p.streams);
        CHECK_EQ(a.input_timing, static_cast<uint16_t>(i*n - n));
        CHECK_EQ(u.output_time - static_cast<int64_t>(u.input_time), n);
        CHECK_EQ(a.is_major_sync, i % 8 == 0);
        if (a.is_major_sync) {
            metadata(a.major, p, rate);
            if (i == 0)
                peak = a.major.peak_data_rate;
            CHECK_EQ(a.major.peak_data_rate, peak);
            if (i == 8)
                restart = u.au.stream_offset;
        } else {
            CHECK(u.au.bytes[a.start] != 0xf8 || u.au.bytes[a.start+1] != 0x72);
        }
        if (i + 1 < count)
            measured = std::max<unsigned>(measured, (128 * a.length_bytes + n - 1) / n);
        unsigned first = 0;
        for (unsigned j = 0; j < p.streams; ++j) {
            const auto& seg = u.seg[j];
            REQUIRE(seg.parsed && seg.issues.empty() && !seg.blocks.empty());
            CHECK(seg.blocks.size() <= (j == 2 ? 2u : 4u));
            CHECK(seg.terminator == (i + 1 == count));
            CHECK_EQ(seg.zero_samples, seg.terminator ? count*n - frames : 0);
            CHECK(a.dir[j].crc_present && a.dir[j].restart_nonexistent != a.is_major_sync);
            CHECK_EQ(a.start + 2 * a.dir[j].end_ptr, a.seg[j].offset + a.seg[j].length + 2);
            CHECK(seg.has_restart == a.is_major_sync);
            if (a.is_major_sync) {
                const auto& h = seg.restart;
                const unsigned outputs = j == 0 ? 2 : j == 1 ? p.middle : p.channels;
                CHECK(h.crc_ok() && h.noise_type() == (j == 2));
                CHECK_EQ(h.sync_word, j == 2 ? 0x31eb : 0x31ea);
                CHECK_EQ(h.output_timing, static_cast<uint16_t>(i*n));
                CHECK(h.min_chan == first && h.max_chan == outputs - 1 && h.max_matrix_chan == outputs - 1);
                for (unsigned c = 0; c < outputs; ++c)
                    CHECK_EQ(h.ch_assign[c], c);
                first = outputs;
            }
        }
    }
    for (unsigned j = 0; j + 1 < p.streams; ++j)
        CHECK_EQ(obs.lifts[j], initial_lifts[j]);
    CHECK(parser.next(u) == thd::Status::EndOfStream);
    CHECK_EQ(parser.stats().samples, frames);
    const auto& t = parser.stats().timing;
    CHECK(!t.rate_over_declared && !t.rate_over_limit && !t.output_timing_mismatch_substreams);
    CHECK(peak > 0 && peak <= 240000 / n);
    if (count > 1)
        CHECK_EQ(peak, measured);
}

TEST_CASE("encoder_profiles", "reject_invalid_profiles_and_rate_overflow") {
    for (Config cfg : {Config{192000,8,16,Mode::Compressed,Layout::Surround71},
                       Config{192000,8,24,Mode::Literal,Layout::Surround71},
                       Config{48000,6,24,Mode::Compressed,Layout::Surround71},
                       Config{48000,2,24,Mode::Compressed,Layout::Surround51Side},
                       Config{48000,6,24,Mode::Literal,static_cast<Layout>(99)},
                       Config{44100,6,24,Mode::Literal,Layout::Surround51Back},
                       Config{96000,6,20,Mode::Compressed,Layout::Surround51Side}}) {
        Encoder enc(cfg);
        Bytes out;
        CHECK(enc.status() == E::Unsupported && enc.push(Samples(16), out) == E::Unsupported);
        CHECK(out.empty());
    }
    for (auto mode : {Mode::Compressed, Mode::Literal}) {
        Encoder enc({192000,6,24,mode,Layout::Surround51Side});
        Bytes out{42};
        Samples samples(160 * 6 * 18);
        std::mt19937 rng(123);
        for (unsigned i = 160*6*8; i < samples.size(); ++i)
            samples[i] = int(rng() & 0xffffff) - 8388608;
        CHECK(enc.push(samples, out) == E::RateLimit);
        REQUIRE(enc.failed_unit().has_value());
        CHECK_EQ(enc.failed_unit()->index, mode == Mode::Compressed ? 8u : 0u);
        CHECK(enc.failed_unit()->bytes > 1875 && enc.failed_unit()->peak > 1500);
        CHECK(enc.finish(out) == E::RateLimit && out == Bytes{42});
    }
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

void oracles(const Profile& p, const Samples& pcm, unsigned depth, unsigned n,
             const Bytes& stream, std::size_t restart) {
    const auto frames = pcm.size() / p.channels;
    const unsigned intervals = static_cast<unsigned>((frames - 1) / (8*n));
    verify(stream, p.streams, intervals);
    const auto mk = run(ff + "-f truehd -i - -map 0:a:0 -c:a copy -f matroska -", stream);
    REQUIRE(!mk.code && !mk.bytes.empty());
    const auto ext = run(ff + "-i - -map 0:a:0 -c:a copy -bsf:a setts=pts=N:dts=N -f truehd -", mk.bytes);
    REQUIRE(!ext.code && ext.bytes == stream && sha256(ext.bytes) == sha256(stream));
    for (unsigned bits : {depth, 32u}) {
        const unsigned width = bits / 8;
        for (unsigned slot : {2u, 6u, 8u}) {
            const unsigned channels = slot == 2 ? 2 : slot == 6 ? p.middle : p.channels;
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
                Bytes projected;
                for (std::size_t i = 0; i < frames; ++i) {
                    for (unsigned c = 0; c < channels; ++c) {
                        const unsigned lane = channels == 8 && c >= 4 ? c ^ 2 : c;
                        const auto start = other.bytes.begin() + (i * lanes + lane) * width;
                        projected.insert(projected.end(), start, start + width);
                    }
                }
                REQUIRE(projected == local.bytes && sha256(projected) == digest);
            }
            if (frames == 16*n) {
                REQUIRE(restart > 0 && restart < stream.size());
                const auto suffix = run(decode, Bytes(stream.begin() + restart, stream.end()));
                CHECK(!suffix.code && suffix.bytes == Bytes(expected.begin() + 8*n*channels*width, expected.end()));
            }
        }
    }
}

void benchmark(const Profile& p, const Samples& pcm, unsigned rate, unsigned depth,
               std::size_t size, unsigned peak) {
    const auto raw = reference(pcm, p.channels, p.channels, depth);
    std::size_t other = 0;
    if (p.layout == Layout::Stereo || p.layout == Layout::Surround51Side) {
        const auto format = "-f s" + to_string(depth) + "le ";
        const auto layout = "-ch_layout " + thdtest::pipe::quote(p.name) + " ";
        const auto encoded = run(ff + format + "-ar " + to_string(rate) + " " + layout +
                                 "-i - -c:a truehd -strict experimental " + layout + "-sample_fmt " +
                                 (depth == 16 ? "s16p" : "s32p") + " -f truehd -", raw);
        REQUIRE(!encoded.code && !encoded.bytes.empty());
        const auto decoded = run(ff + "-f truehd -i - " + format + "-", encoded.bytes);
        other = encoded.bytes.size();
        if (decoded.code || decoded.bytes != raw)
            std::printf("FFREF mismatch %s %u %u\n", p.name, rate, depth);
    }
    std::printf("E3ROW %s %u %u %zu %zu %u %zu\n", p.name, rate, depth, raw.size(), size, peak, other);
}
#endif

TEST_CASE("encoder_profiles", "all_direct_subsets") {
    Observations obs;
    unsigned tested = 0, rejected = 0;
    for (const auto& p : profiles) {
        for (unsigned rate : {48000u, 96000u, 192000u}) {
            if (rate == 192000 && p.channels == 8)
                continue;
            const unsigned n = rate / 1200;
            for (unsigned depth : {16u, 24u}) {
                ++tested;
                const bool too_fast = (rate == 192000 && p.channels == 6) ||
                                      (rate == 96000 && p.channels == 8 && depth == 24);
                for (unsigned frames : {n-1, 8*n+7, 16*n, 16*n+1}) {
                    auto pcm = signal(n, frames, p.channels, depth);
                    Encoder enc({rate, p.channels, depth, Mode::Compressed, p.layout});
                    Bytes bytes;
                    unsigned peak = 0;
                    std::size_t restart = 0;
                    const auto splits = obs.eb_splits;
                    std::printf("profile %s %u %u %u\n", p.name, rate, depth, frames);
                    std::fflush(stdout);
                    const auto input = std::span(pcm);
                    const auto cut = (n - 2) * p.channels;
                    REQUIRE(enc.push(input.first(cut), bytes) == E::Ok);
                    REQUIRE(enc.push(input.subspan(cut), bytes) == E::Ok);
                    if (p.streams > 1)
                        CHECK(bytes.empty());
                    REQUIRE(enc.finish(bytes) == E::Ok);
                    inspect(bytes, p, rate, frames, obs, peak, restart);
                    if (frames == 16*n && p.streams == 3)
                        CHECK(obs.eb_splits > splits);
#ifdef _WIN32
                    oracles(p, pcm, depth, n, bytes, restart);
                    REQUIRE(thdtest::ctx().failures == 0);
                    if (frames == 16*n)
                        benchmark(p, pcm, rate, depth, bytes.size(), peak);
#endif
                    if (frames != 16*n)
                        continue;
                    Encoder literal({rate, p.channels, depth, Mode::Literal, p.layout});
                    Bytes raw;
                    const auto status = literal.push(pcm, raw);
                    if (too_fast) {
                        ++rejected;
                        CHECK(status == E::RateLimit && raw.empty());
                        REQUIRE(literal.failed_unit() && literal.failed_unit()->index == 0);
                    } else {
                        REQUIRE(status == E::Ok && literal.finish(raw) == E::Ok);
#ifdef _WIN32
                        verify(raw, p.streams, 1);
#endif
                        Observations plain;
                        inspect(raw, p, rate, frames, plain, peak, restart);
                    }
                }
            }
        }
    }
    std::printf("E3FEATURE lifts %u %u %u FIR %u %u %u EB %u\n", obs.lifts[0], obs.lifts[1], obs.lifts[2],
                obs.fir[0], obs.fir[1], obs.fir[2], obs.eb_splits);
    CHECK(tested == 22 && rejected == 5 && obs.eb_splits > 0);
    for (unsigned i = 0; i < 3; ++i)
        CHECK(obs.lifts[i] && obs.fir[i]);
}

#ifdef _WIN32
TEST_CASE("encoder_profiles", "wave_speaker_identity") {
    using namespace thd::pcm;
    for (const auto& p : {profiles[2], profiles[3]}) {
        const auto* layout = topology(p.layout);
        REQUIRE(layout && layout->wave_mask == p.mask);
        const auto expected = signal(40, 327, p.channels, 24);
        Samples wave(expected.size());
        for (unsigned slot = 0; slot < p.channels; ++slot) {
            const unsigned c = p.channels == 8 && slot >= 4 ? slot ^ 2 : slot;
            CHECK_EQ(layout->wave_to_decoder(slot), c);
            CHECK_EQ(layout->decoder_to_wave(c), slot);
            for (unsigned i = 0; i < 327; ++i)
                wave[i * p.channels + slot] = expected[i * p.channels + c];
        }

        thdtest::ScratchDir dir;
        REQUIRE(!dir.path.empty());
        const auto source = (dir.path / "source.wav").string();
        const auto decoded = (dir.path / "decoded.wav").string();
        PcmWriter writer;
        MemorySink sink;
        REQUIRE(writer.open(sink, Container::Wav, {48000, p.channels, 24, 24, p.mask, true}) == WriteStatus::Ok);
        REQUIRE(writer.write_frames(wave.data(), 327) == WriteStatus::Ok && writer.close() == WriteStatus::Ok);
        using File = std::unique_ptr<std::FILE, decltype(&std::fclose)>;
        File file(std::fopen(source.c_str(), "w+b"), std::fclose);
        REQUIRE(file && std::fwrite(sink.bytes.data(), 1, sink.bytes.size(), file.get()) == sink.bytes.size());
        std::rewind(file.get());
        PcmReader reader;
        Samples samples(expected.size());
        std::size_t count;
        REQUIRE(reader.open(file.get()) == ReadStatus::Ok && reader.format().channel_mask == p.mask);
        REQUIRE(reader.read_frames(samples, count) == ReadStatus::Ok && count == 327 && samples == expected);
        Encoder enc({48000, p.channels, 24, Mode::Compressed, p.layout});
        Bytes bytes;
        REQUIRE(enc.push(samples, bytes) == E::Ok && enc.finish(bytes) == E::Ok);
        const auto raw = run(cli + " decode - - --format raw --bits 24 --require-verified", bytes);
        CHECK(!raw.code && raw.bytes == reference(expected, p.channels, p.channels, 24));
        REQUIRE(!run(cli + " decode - " + thdtest::pipe::quote(decoded) +
                     " --format wav --bits 24 --require-verified", bytes).code);
        File output(std::fopen(decoded.c_str(), "rb"), std::fclose);
        REQUIRE(output && reader.open(output.get()) == ReadStatus::Ok);
        CHECK(reader.format().channel_mask == p.mask && reader.frames_remaining() == 327);
        std::fill(samples.begin(), samples.end(), 0);
        REQUIRE(reader.read_frames(samples, count) == ReadStatus::Ok && count == 327 && samples == expected);
    }
}
#endif

} // namespace
