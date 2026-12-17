#include "pcm_writer.hpp"

#include <algorithm>
#include <cstring>

namespace thd::pcm {

namespace {

void put_tag(std::vector<uint8_t>& v, const char* t) { v.insert(v.end(), t, t + 4); }
void put_u16(std::vector<uint8_t>& v, uint32_t x) {
    v.push_back(static_cast<uint8_t>(x));
    v.push_back(static_cast<uint8_t>(x >> 8));
}
void put_u32(std::vector<uint8_t>& v, uint32_t x) {
    for (int i = 0; i < 4; ++i)
        v.push_back(static_cast<uint8_t>(x >> (8 * i)));
}
void put_u64(std::vector<uint8_t>& v, uint64_t x) {
    for (int i = 0; i < 8; ++i)
        v.push_back(static_cast<uint8_t>(x >> (8 * i)));
}
void put_guid(std::vector<uint8_t>& v, const uint8_t (&g)[16]) { v.insert(v.end(), g, g + 16); }

// KSDATAFORMAT_SUBTYPE_PCM {00000001-0000-0010-8000-00AA00389B71}.
constexpr uint8_t kSubtypePcm[16] = {0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
                                     0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71};
// Sony Wave64 chunk GUIDs (stored in Microsoft GUID byte order).
constexpr uint8_t kW64Riff[16] = {0x72, 0x69, 0x66, 0x66, 0x2E, 0x91, 0xCF, 0x11,
                                  0xA5, 0xD6, 0x28, 0xDB, 0x04, 0xC1, 0x00, 0x00};
constexpr uint8_t kW64Wave[16] = {0x77, 0x61, 0x76, 0x65, 0xF3, 0xAC, 0xD3, 0x11,
                                  0x8C, 0xD1, 0x00, 0xC0, 0x4F, 0x8E, 0xDB, 0x8A};
constexpr uint8_t kW64Fmt[16] = {0x66, 0x6D, 0x74, 0x20, 0xF3, 0xAC, 0xD3, 0x11,
                                 0x8C, 0xD1, 0x00, 0xC0, 0x4F, 0x8E, 0xDB, 0x8A};
constexpr uint8_t kW64Data[16] = {0x64, 0x61, 0x74, 0x61, 0xF3, 0xAC, 0xD3, 0x11,
                                  0x8C, 0xD1, 0x00, 0xC0, 0x4F, 0x8E, 0xDB, 0x8A};

constexpr uint32_t kDs64PayloadBytes = 28; // riffSize, dataSize, sampleCount (64 each), tableLength (32)
constexpr uint32_t kUnknown32 = 0xFFFFFFFFu;

std::vector<uint8_t> fmt_payload(const Format& f) {
    std::vector<uint8_t> v;
    const bool ext = f.needs_extensible();
    put_u16(v, ext ? 0xFFFE : 0x0001);
    put_u16(v, f.channels);
    put_u32(v, f.sample_rate);
    put_u32(v, f.sample_rate * f.block_align());
    put_u16(v, f.block_align());
    put_u16(v, f.container_bits);
    if (ext) {
        put_u16(v, 22);
        put_u16(v, f.valid_bits);
        put_u32(v, f.channel_mask);
        put_guid(v, kSubtypePcm);
    }
    return v;
}

// RIFF LIST/INFO chunk carrying a comment (ICMT), or nothing.
std::vector<uint8_t> list_chunk(const std::string& comment) {
    std::vector<uint8_t> v;
    if (comment.empty())
        return v;
    std::vector<uint8_t> text(comment.begin(), comment.end());
    text.push_back(0);
    const uint32_t icmt = static_cast<uint32_t>(text.size());
    if (text.size() % 2)
        text.push_back(0);
    put_tag(v, "LIST");
    put_u32(v, static_cast<uint32_t>(4 + 8 + text.size()));
    put_tag(v, "INFO");
    put_tag(v, "ICMT");
    put_u32(v, icmt);
    v.insert(v.end(), text.begin(), text.end());
    return v;
}

uint64_t pad_riff(uint64_t data) { return data & 1u; }
uint64_t pad_w64(uint64_t data) { return (8 - data % 8) % 8; }

} // namespace

const char* to_string(Container c) noexcept {
    switch (c) {
    case Container::Wav: return "wav";
    case Container::W64: return "w64";
    case Container::Rf64: return "rf64";
    case Container::Raw: return "raw";
    }
    return "?";
}

const char* to_string(WriteStatus s) noexcept {
    switch (s) {
    case WriteStatus::Ok: return "ok";
    case WriteStatus::InvalidFormat: return "invalid PCM format";
    case WriteStatus::IoError: return "output I/O error";
    case WriteStatus::DataLoss: return "sample does not fit the requested bit depth (refusing to lose data)";
    case WriteStatus::NotSeekable: return "this container needs a seekable output";
    case WriteStatus::TooLarge: return "output too large for the container";
    }
    return "?";
}

bool Format::valid() const noexcept {
    if (sample_rate == 0 || channels == 0 || channels > 65535)
        return false;
    switch (container_bits) {
    case 16: return valid_bits == 16;
    case 24: return valid_bits == 20 || valid_bits == 24;
    case 32: return valid_bits == 24 || valid_bits == 32; // 24-bit data MSB-aligned either way
    default: return false;
    }
}

bool Format::needs_extensible() const noexcept {
    return force_extensible || channels > 2 || container_bits > 16 || valid_bits != container_bits ||
           channel_mask != 0;
}

uint32_t speaker_bit(ChannelLabel l) noexcept {
    using K = ChannelKind;
    switch (l.kind) {
    // S1 1.4: Lt/Rt are "also usable directly as L, R speaker feeds"; a
    // mono signal carried in two channels is encoded identically in L and R.
    case K::L: case K::Lt: return kSpkFL;
    case K::R: case K::Rt: return kSpkFR;
    case K::C: return kSpkFC;
    case K::LFE: return kSpkLFE;
    case K::Lb: return kSpkBL;
    case K::Rb: return kSpkBR;
    case K::Lsc: return kSpkFLC;
    case K::Rsc: return kSpkFRC;
    case K::Cb: return kSpkBC;
    case K::Ls: return kSpkSL; // BS.2051 SiL (S1 1.4)
    case K::Rs: return kSpkSR;
    case K::Tc: return kSpkTC;
    case K::Tfl: return kSpkTFL;
    case K::Tfc: return kSpkTFC;
    case K::Tfr: return kSpkTFR;
    case K::Tbl: return kSpkTBL;
    case K::Tbr: return kSpkTBR;
    default: return 0; // Mono handled in map_channels; others have no WAVE position
    }
}

ChannelMapping map_channels(const std::vector<ChannelLabel>& labels, bool keep_decoder_order) {
    ChannelMapping m;
    const std::size_t n = labels.size();
    m.order.resize(n);
    for (std::size_t i = 0; i < n; ++i)
        m.order[i] = static_cast<unsigned>(i);
    m.file_labels = labels;

    std::vector<uint32_t> bits(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        bits[i] = speaker_bit(labels[i]);
        if (labels[i].kind == ChannelKind::Mono)
            bits[i] = n == 1 ? uint32_t{kSpkFC} : (i == 0 ? uint32_t{kSpkFL} : (i == 1 ? uint32_t{kSpkFR} : uint32_t{0}));
    }
    uint32_t mask = 0;
    for (std::size_t i = 0; i < n; ++i) {
        if (bits[i] == 0) {
            m.reason = "channel " + to_string(labels[i]) + " has no standard WAVE speaker position";
            return m;
        }
        if (mask & bits[i]) {
            m.reason = "two channels map to the same WAVE speaker position";
            return m;
        }
        mask |= bits[i];
    }
    if (keep_decoder_order) {
        bool sorted = std::is_sorted(bits.begin(), bits.end());
        if (!sorted) {
            m.reason = "decoder channel order kept on request; it differs from WAVE mask order";
            return m;
        }
    }
    std::stable_sort(m.order.begin(), m.order.end(), [&](unsigned a, unsigned b) { return bits[a] < bits[b]; });
    for (std::size_t k = 0; k < n; ++k)
        m.file_labels[k] = labels[m.order[k]];
    m.reordered = !std::is_sorted(bits.begin(), bits.end());
    m.mask = mask;
    return m;
}

std::size_t header_size(Container c, const Format& f, const std::string& comment) {
    return build_header(c, f, 0, comment).size();
}

uint64_t max_riff_data_bytes(std::size_t header_bytes) noexcept {
    // RIFF size = header - 8 + data + pad must fit 32 bits; data size too.
    const uint64_t limit = uint64_t{0xFFFFFFFFu} - (header_bytes - 8);
    return std::min<uint64_t>(limit - 1, 0xFFFFFFFEu);
}

std::vector<uint8_t> build_header(Container c, const Format& f, uint64_t data_bytes, const std::string& comment,
                                  bool promote_to_rf64, bool streaming) {
    std::vector<uint8_t> v;
    if (c == Container::Raw)
        return v;
    const std::vector<uint8_t> fmt = fmt_payload(f);
    const uint64_t frames = f.block_align() ? data_bytes / f.block_align() : 0;

    if (c == Container::W64) {
        const uint64_t fmt_chunk = 24 + fmt.size();
        const uint64_t fmt_pad = (8 - fmt_chunk % 8) % 8;
        const uint64_t header = 16 + 8 + 16 + fmt_chunk + fmt_pad + 24;
        put_guid(v, kW64Riff);
        put_u64(v, header + data_bytes + pad_w64(data_bytes)); // whole file
        put_guid(v, kW64Wave);
        put_guid(v, kW64Fmt);
        put_u64(v, fmt_chunk);
        v.insert(v.end(), fmt.begin(), fmt.end());
        v.insert(v.end(), fmt_pad, 0);
        put_guid(v, kW64Data);
        put_u64(v, 24 + data_bytes);
        return v;
    }

    const bool rf64 = c == Container::Rf64 || promote_to_rf64;
    const std::vector<uint8_t> list = list_chunk(comment);
    const uint64_t header = 12 + (8 + kDs64PayloadBytes) + (8 + fmt.size()) + list.size() + 8;
    const uint64_t riff_size = header - 8 + data_bytes + pad_riff(data_bytes);

    put_tag(v, rf64 ? "RF64" : "RIFF");
    put_u32(v, rf64 || streaming ? kUnknown32 : static_cast<uint32_t>(riff_size));
    put_tag(v, "WAVE");
    if (rf64) {
        put_tag(v, "ds64");
        put_u32(v, kDs64PayloadBytes);
        put_u64(v, riff_size);
        put_u64(v, data_bytes);
        put_u64(v, frames);
        put_u32(v, 0); // no table entries
    } else {
        // Reserved space so the file can become RF64 in place (EBU 3306).
        put_tag(v, "JUNK");
        put_u32(v, kDs64PayloadBytes);
        v.insert(v.end(), kDs64PayloadBytes, 0);
    }
    put_tag(v, "fmt ");
    put_u32(v, static_cast<uint32_t>(fmt.size()));
    v.insert(v.end(), fmt.begin(), fmt.end());
    v.insert(v.end(), list.begin(), list.end());
    put_tag(v, "data");
    put_u32(v, rf64 || streaming ? kUnknown32 : static_cast<uint32_t>(data_bytes));
    return v;
}

// --- sinks ---------------------------------------------------------------------
bool FileSink::write(const uint8_t* data, std::size_t n) {
    return n == 0 || std::fwrite(data, 1, n, f_) == n;
}
bool FileSink::seek(uint64_t pos) {
#ifdef _WIN32
    return _fseeki64(f_, static_cast<long long>(pos), SEEK_SET) == 0;
#else
    return fseeko(f_, static_cast<off_t>(pos), SEEK_SET) == 0;
#endif
}
bool FileSink::flush() { return std::fflush(f_) == 0; }

bool MemorySink::write(const uint8_t* data, std::size_t n) {
    if (pos_ + n > bytes.size())
        bytes.resize(pos_ + n);
    std::copy(data, data + n, bytes.begin() + static_cast<std::ptrdiff_t>(pos_));
    pos_ += n;
    return true;
}
bool MemorySink::seek(uint64_t pos) {
    pos_ = static_cast<std::size_t>(pos);
    return true;
}

// --- writer --------------------------------------------------------------------
WriteStatus PcmWriter::open(ByteSink& sink, Container c, const Format& f, std::string comment) {
    if (!f.valid())
        return WriteStatus::InvalidFormat;
    if (c != Container::Wav && c != Container::Raw && !sink.seekable())
        return WriteStatus::NotSeekable;
    sink_ = &sink;
    c_ = c;
    f_ = f;
    comment_ = c == Container::W64 ? std::string() : std::move(comment);
    data_bytes_ = frames_ = 0;
    promoted_ = false;
    const auto h = build_header(c_, f_, 0, comment_, false, !sink.seekable());
    header_bytes_ = h.size();
    if (!sink_->write(h.data(), h.size()))
        return WriteStatus::IoError;
    open_ = true;
    return WriteStatus::Ok;
}

WriteStatus PcmWriter::write_frames(const int32_t* s, std::size_t frames) {
    if (!open_)
        return WriteStatus::InvalidFormat;
    const auto align = f_.block_align();
    if (frames > scratch_.max_size() / align || frames > (UINT64_MAX - data_bytes_) / align)
        return WriteStatus::TooLarge;
    // Each frame occupies at least two bytes, so the byte bound also protects frames_.
    const uint64_t next = data_bytes_ + frames * align;
    if (c_ == Container::Wav && !sink_->seekable() && next > max_riff_data_bytes(header_bytes_))
        return WriteStatus::TooLarge;
    if (c_ != Container::Raw) {
        const auto pad = c_ == Container::W64 ? pad_w64(next) : pad_riff(next);
        if (next > UINT64_MAX - header_bytes_ - pad)
            return WriteStatus::TooLarge;
    }
    const std::size_t n = frames * f_.channels;
    const unsigned bytes = f_.container_bits / 8;
    // Bits below the valid width (at 24-bit scale) that must be zero.
    const int32_t low_mask = f_.container_bits == 16 ? 0xFF : (f_.valid_bits == 20 ? 0xF : 0);
    for (std::size_t i = 0; i < n; ++i)
        if (s[i] < -(1 << 23) || s[i] >= (1 << 23) || (s[i] & low_mask))
            return WriteStatus::DataLoss;
    scratch_.resize(n * bytes);
    uint8_t* p = scratch_.data();
    for (std::size_t i = 0; i < n; ++i) {
        uint32_t u = static_cast<uint32_t>(s[i]);
        if (f_.container_bits == 16)
            u = static_cast<uint32_t>(s[i] >> 8);
        else if (f_.container_bits == 32)
            u <<= 8;
        for (unsigned k = 0; k < bytes; ++k)
            *p++ = static_cast<uint8_t>(u >> (8 * k));
    }
    if (!sink_->write(scratch_.data(), scratch_.size()))
        return WriteStatus::IoError;
    data_bytes_ += scratch_.size();
    frames_ += frames;
    return WriteStatus::Ok;
}

WriteStatus PcmWriter::close() {
    if (!open_)
        return WriteStatus::Ok;
    open_ = false;
    if (c_ == Container::Raw)
        return sink_->flush() ? WriteStatus::Ok : WriteStatus::IoError;
    const uint64_t pad = c_ == Container::W64 ? pad_w64(data_bytes_) : pad_riff(data_bytes_);
    static const uint8_t zeros[8] = {};
    if (pad && !sink_->write(zeros, static_cast<std::size_t>(pad)))
        return WriteStatus::IoError;
    if (!sink_->seekable())
        return sink_->flush() ? WriteStatus::Ok : WriteStatus::IoError;
    promoted_ = c_ == Container::Wav && data_bytes_ > max_riff_data_bytes(header_bytes_);
    const auto h = build_header(c_, f_, data_bytes_, comment_, promoted_, false);
    if (h.size() != header_bytes_)
        return WriteStatus::InvalidFormat; // cannot happen: header size is size-independent
    if (!sink_->seek(0) || !sink_->write(h.data(), h.size()) || !sink_->flush())
        return WriteStatus::IoError;
    return WriteStatus::Ok;
}

} // namespace thd::pcm
