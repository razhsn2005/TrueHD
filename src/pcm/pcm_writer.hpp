// pcm_writer.hpp - PCM file output: RIFF/WAVE, Sony Wave64 and RF64 (EBU
// Tech 3306), with WAVE_FORMAT_EXTENSIBLE and speaker masks.
//
// Input samples are the decoder's native representation: signed integers at
// 24-bit scale (value range [-2^23, 2^23)). The writer never discards
// information: writing to a narrower container (16 bits, or 20 valid bits in
// a 24-bit container) requires the dropped low bits of every sample to be
// zero; otherwise write_frames() fails with WriteStatus::DataLoss.
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "presentation.hpp"

namespace thd::pcm {

enum class Container : uint8_t { Wav, W64, Rf64, Raw }; // Raw: headerless little-endian PCM
const char* to_string(Container c) noexcept;

struct Format {
    unsigned sample_rate = 48000;
    unsigned channels = 2;
    unsigned container_bits = 24;  // 16, 24 or 32
    // 16 (in 16), 20 or 24 (in 24), 24 or 32 (in 32). For a 32-bit container
    // the 24-bit samples are MSB-aligned; declaring 32 valid bits is lossless
    // and avoids FFmpeg reading "32-bit container, 24 valid" as pcm_f24le.
    unsigned valid_bits = 24;
    uint32_t channel_mask = 0;     // dwChannelMask; 0 = no speaker assignment
    bool force_extensible = false; // use WAVE_FORMAT_EXTENSIBLE even if not required

    bool valid() const noexcept;
    unsigned block_align() const noexcept { return channels * (container_bits / 8); }
    // WAVE_FORMAT_EXTENSIBLE is required for > 2 channels, > 16-bit
    // containers, valid bits != container bits, or any channel mask.
    bool needs_extensible() const noexcept;
};

// --- Channel layout mapping --------------------------------------------------
// WAVE speaker-position bits (dwChannelMask).
enum : uint32_t {
    kSpkFL = 0x1, kSpkFR = 0x2, kSpkFC = 0x4, kSpkLFE = 0x8, kSpkBL = 0x10, kSpkBR = 0x20,
    kSpkFLC = 0x40, kSpkFRC = 0x80, kSpkBC = 0x100, kSpkSL = 0x200, kSpkSR = 0x400, kSpkTC = 0x800,
    kSpkTFL = 0x1000, kSpkTFC = 0x2000, kSpkTFR = 0x4000, kSpkTBL = 0x8000, kSpkTBC = 0x10000,
    kSpkTBR = 0x20000,
};

// WAVE speaker bit for a decoder channel label, or 0 when the label has no
// standard WAVE speaker position (objects, ISF, Tsl/Tsr, Lw/Rw, Lsd/Rsd,
// LFE2, binaural signals).
uint32_t speaker_bit(ChannelLabel l) noexcept;

struct ChannelMapping {
    uint32_t mask = 0;               // 0 = written without speaker assignment
    std::vector<unsigned> order;     // file channel k = decoder channel order[k]
    std::vector<ChannelLabel> file_labels; // labels in file order
    bool reordered = false;
    std::string reason;              // why no mask, if mask == 0
};

// Mapping for a list of decoder channel labels. A mask is used only when
// every channel has a distinct standard speaker position; the file channels
// are then in ascending mask-bit order, as WAVE_FORMAT_EXTENSIBLE requires.
// Otherwise (or when keep_decoder_order is set) the decoder order is kept and
// the mask is 0 (no speaker assignment).
ChannelMapping map_channels(const std::vector<ChannelLabel>& labels, bool keep_decoder_order = false);

// --- Headers -------------------------------------------------------------------
// Size of the header for a given container/format/comment. It does not depend
// on the data size, so a header can be rewritten in place after writing.
std::size_t header_size(Container c, const Format& f, const std::string& comment);

// Build the header for `data_bytes` of sample data. For Container::Wav the
// header reserves a JUNK chunk the size of an RF64 ds64 chunk; when
// `promote_to_rf64` is set the same space is written as RF64 instead
// (EBU Tech 3306 §3.3). `streaming` writes unknown sizes (0xFFFFFFFF) for a
// non-seekable WAV output.
std::vector<uint8_t> build_header(Container c, const Format& f, uint64_t data_bytes, const std::string& comment,
                                  bool promote_to_rf64 = false, bool streaming = false);

// Largest data size a RIFF/WAVE file with this header can describe.
uint64_t max_riff_data_bytes(std::size_t header_bytes) noexcept;

// --- Writer ----------------------------------------------------------------------
enum class WriteStatus : uint8_t {
    Ok,
    InvalidFormat,
    IoError,
    DataLoss,     // a sample does not fit the requested container/valid bits
    NotSeekable,  // W64/RF64 need a seekable output to finalise sizes
    TooLarge,     // size overflow or non-seekable WAV beyond the RIFF limit
};
const char* to_string(WriteStatus s) noexcept;

class ByteSink {
public:
    virtual ~ByteSink() = default;
    virtual bool write(const uint8_t* data, std::size_t n) = 0;
    virtual bool seekable() const = 0;
    virtual bool seek(uint64_t pos) = 0;   // absolute
    virtual bool flush() { return true; }
};

class FileSink final : public ByteSink {
public:
    explicit FileSink(std::FILE* f, bool seekable) : f_(f), seekable_(seekable) {}
    bool write(const uint8_t* data, std::size_t n) override;
    bool seekable() const override { return seekable_; }
    bool seek(uint64_t pos) override;
    bool flush() override;

private:
    std::FILE* f_;
    bool seekable_;
};

class MemorySink final : public ByteSink {
public:
    bool write(const uint8_t* data, std::size_t n) override;
    bool seekable() const override { return true; }
    bool seek(uint64_t pos) override;
    std::vector<uint8_t> bytes;

private:
    std::size_t pos_ = 0;
};

class PcmWriter {
public:
    WriteStatus open(ByteSink& sink, Container c, const Format& f, std::string comment = {});
    // Write interleaved frames (channels values each) at 24-bit scale.
    WriteStatus write_frames(const int32_t* samples, std::size_t frames);
    // Finalise sizes (rewrites the header in place when seekable).
    WriteStatus close();

    uint64_t frames_written() const noexcept { return frames_; }
    uint64_t data_bytes() const noexcept { return data_bytes_; }
    bool promoted_to_rf64() const noexcept { return promoted_; }
    // For tests: pretend `bytes` of data were already written (no I/O), to
    // exercise size handling near the 4 GiB boundaries.
    void debug_add_virtual_data(uint64_t bytes) noexcept { data_bytes_ += bytes; }

private:
    ByteSink* sink_ = nullptr;
    Container c_ = Container::Wav;
    Format f_{};
    std::string comment_;
    std::size_t header_bytes_ = 0;
    uint64_t data_bytes_ = 0;
    uint64_t frames_ = 0;
    bool promoted_ = false;
    bool open_ = false;
    std::vector<uint8_t> scratch_;
};

} // namespace thd::pcm
