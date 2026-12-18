#include "pcm_reader.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>

namespace thd::pcm {
namespace {

using R = ReadStatus;

bool seek(std::FILE* f, int64_t offset, int origin) {
#ifdef _WIN32
    return _fseeki64(f, offset, origin) == 0;
#else
    static_assert(sizeof(off_t) >= 8);
    return fseeko(f, offset, origin) == 0;
#endif
}

bool file_size(std::FILE* f, uint64_t& size) {
    if (!f || !seek(f, 0, SEEK_END))
        return false;
#ifdef _WIN32
    const auto end = _ftelli64(f);
#else
    const auto end = ftello(f);
#endif
    if (end < 0)
        return false;
    size = static_cast<uint64_t>(end);
    return true;
}

uint32_t little(const uint8_t* p, unsigned bytes = 4) {
    uint32_t v = 0;
    for (unsigned i = 0; i < bytes; ++i)
        v |= uint32_t{p[i]} << (8 * i);
    return v;
}

uint64_t little64(const uint8_t* p) {
    return little(p) | (uint64_t{little(p + 4)} << 32);
}

bool tag(const uint8_t* p, const char* id) {
    return std::memcmp(p, id, 4) == 0;
}

// These on-disk GUID bytes mirror the private constants in pcm_writer.cpp.
constexpr uint8_t riff_tail[] = {0x2e,0x91,0xcf,0x11,0xa5,0xd6,0x28,0xdb,0x04,0xc1,0,0};
constexpr uint8_t wave_tail[] = {0xf3,0xac,0xd3,0x11,0x8c,0xd1,0,0xc0,0x4f,0x8e,0xdb,0x8a};
constexpr uint8_t pcm_guid[] = {1,0,0,0,0,0,0x10,0,0x80,0,0,0xaa,0,0x38,0x9b,0x71};

bool wave_id(const uint8_t* p, const char* id) {
    return tag(p, id) && std::memcmp(p + 4, wave_tail, sizeof wave_tail) == 0;
}

R parse_format(const uint8_t* p, uint64_t size, Format& f) {
    const auto type = little(p, 2);
    f.channels = little(p + 2, 2);
    f.sample_rate = little(p + 4);
    f.container_bits = little(p + 14, 2);
    f.valid_bits = f.container_bits;
    if (size == 17 || (size >= 18 && little(p + 16, 2) > size - 18))
        return R::InvalidFormat;
    if (type == 0xfffe) {
        if (size < 40 || little(p + 16, 2) < 22 || std::memcmp(p + 24, pcm_guid, sizeof pcm_guid))
            return R::InvalidFormat;
        f.valid_bits = little(p + 18, 2);
        f.channel_mask = little(p + 20);
        f.force_extensible = true;
    } else if (type != 1) {
        return R::InvalidFormat;
    }
    // Bound factors before computing block_align, widen the rate product.
    if (!f.channels || f.channels > 8 || !f.sample_rate ||
        (f.container_bits != 16 && f.container_bits != 24 && f.container_bits != 32) ||
        (f.valid_bits != 16 && f.valid_bits != 24) || f.valid_bits > f.container_bits ||
        little(p + 12, 2) != f.block_align() ||
        little(p + 8) != uint64_t{f.sample_rate} * f.block_align())
        return R::InvalidFormat;
    return R::Ok;
}

struct WaveHeader {
    Format format;
    uint64_t offset = 0, bytes = 0;

    R parse(std::FILE* file, uint64_t length);
};

R WaveHeader::parse(std::FILE* file, uint64_t length) {
    uint64_t limit = length;
    auto read = [&](uint64_t at, uint8_t* dst, std::size_t n) {
        return at <= limit && n <= limit - at && seek(file, static_cast<int64_t>(at), SEEK_SET) &&
               std::fread(dst, 1, n, file) == n;
    };
    uint8_t h[40];
    if (!read(0, h, 12))
        return R::Truncated;
    const bool wide = tag(h, "riff");
    const bool rf64 = tag(h, "RF64");
    uint64_t pos = 12, data_size = 0, sample_count = 0, table = 0;
    uint32_t entries = 0;
    if (wide) {
        if (!read(0, h, 40))
            return R::Truncated;
        if (std::memcmp(h + 4, riff_tail, sizeof riff_tail) || !wave_id(h + 24, "wave"))
            return R::InvalidFormat;
        limit = little64(h + 16);
        pos = 40;
    } else {
        if ((!rf64 && !tag(h, "RIFF")) || !tag(h + 8, "WAVE"))
            return R::InvalidFormat;
        limit = uint64_t{little(h + 4)} + 8;
        if (rf64) {
            if (little(h + 4) != UINT32_MAX)
                return R::InvalidFormat;
            limit = length;
            if (!read(pos, h, 36))
                return R::Truncated;
            const uint64_t ds_size = little(h + 4);
            entries = little(h + 32);
            if (!tag(h, "ds64") || ds_size < 28 + uint64_t{entries} * 12)
                return R::InvalidFormat;
            if (little64(h + 8) > length - 8)
                return R::Truncated;
            limit = little64(h + 8) + 8;
            data_size = little64(h + 16);
            sample_count = little64(h + 24);
            table = pos + 36;
            pos += 8 + ds_size + (ds_size & 1);
        }
    }
    if (limit > length || pos > limit)
        return R::Truncated;

    const unsigned header = wide ? 24 : 8;
    const unsigned align = wide ? 8 : 2;
    bool have_fmt = false;
    while (pos < limit) {
        if (!read(pos, h, header))
            return R::Truncated;
        pos += header;
        const bool fmt = wide ? wave_id(h, "fmt ") : tag(h, "fmt ");
        const bool data = wide ? wave_id(h, "data") : tag(h, "data");
        uint64_t size = wide ? little64(h + 16) : little(h + 4);
        if (wide) {
            if (size < header)
                return R::InvalidFormat;
            size -= header;
        } else if (rf64 && size == UINT32_MAX) {
            if (data) {
                size = data_size;
            } else {
                // ds64 table follows chunk order, including repeated IDs.
                uint8_t entry[12];
                if (!entries || !read(table, entry, 12) || std::memcmp(h, entry, 4))
                    return R::InvalidFormat;
                size = little64(entry + 4);
                table += 12;
                --entries;
            }
        }
        const auto pad = (align - size % align) % align;
        if (size > limit - pos || pad > limit - pos - size)
            return R::Truncated;
        if (fmt) {
            if (have_fmt || size < 16)
                return R::InvalidFormat;
            if (!read(pos, h, std::min<uint64_t>(size, sizeof h)))
                return R::Truncated;
            if (auto status = parse_format(h, size, format); status != R::Ok)
                return status;
            have_fmt = true;
        } else if (data) {
            if (offset || (rf64 && size != data_size))
                return R::InvalidFormat;
            offset = pos;
            bytes = size;
        }
        pos += size + pad;
    }
    if (!have_fmt || !offset || entries || (sample_count && sample_count != bytes / format.block_align()))
        return R::InvalidFormat;
    return R::Ok;
}

} // namespace

ReadStatus PcmReader::open(std::FILE* file, uint32_t explicit_mask) {
    *this = {};
    uint64_t length;
    if (!file_size(file, length))
        return R::IoError;
    WaveHeader header;
    if (auto status = header.parse(file, length); status != R::Ok)
        return status;
    auto& f = header.format;
    if (explicit_mask && f.channel_mask && explicit_mask != f.channel_mask)
        return R::InvalidLayout;
    if (!f.channel_mask)
        f.channel_mask = explicit_mask ? explicit_mask : (f.channels == 2 ? 3u : 0u);
    return prepare(file, f, header.offset, header.bytes);
}

ReadStatus PcmReader::open_raw(std::FILE* file, RawFormat raw, unsigned rate, uint32_t mask) {
    *this = {};
    unsigned width;
    switch (raw) {
    case RawFormat::S16LE: width = 16; break;
    case RawFormat::S24LE: width = 24; break;
    case RawFormat::S32LE: width = 32; break;
    default: return R::InvalidFormat;
    }
    if (!rate)
        return R::InvalidFormat;
    uint64_t length;
    if (!file_size(file, length))
        return R::IoError;
    Format f{rate, static_cast<unsigned>(std::popcount(mask)), width, std::min(width, 24u), mask};
    return prepare(file, f, 0, length);
}

ReadStatus PcmReader::prepare(std::FILE* file, Format f, uint64_t offset, uint64_t size) {
    using K = ChannelKind;
    std::vector<ChannelLabel> labels;
    for (auto k : {K::L, K::R, K::C, K::LFE, K::Ls, K::Rs, K::Lb, K::Rb})
        if (f.channel_mask & speaker_bit({k}))
            labels.push_back({k});
    if (labels.size() != f.channels || (f.channel_mask & 3) != 3)
        return R::InvalidLayout;
    auto mapping = map_channels(labels);
    if (mapping.mask != f.channel_mask || mapping.order.size() != f.channels)
        return R::InvalidLayout;
    unsigned seen = 0;
    for (auto slot : mapping.order) {
        if (slot >= f.channels || (seen & (1u << slot)))
            return R::InvalidLayout;
        seen |= 1u << slot;
    }
    if (size % f.block_align())
        return R::Truncated;
    if (!seek(file, static_cast<int64_t>(offset), SEEK_SET))
        return R::IoError;
    file_ = file;
    format_ = f;
    mapping_ = std::move(mapping);
    remaining_ = size / f.block_align();
    return R::Ok;
}

ReadStatus PcmReader::read_frames(std::span<int32_t> out, std::size_t& frames) {
    frames = 0;
    if (!file_ || out.empty() || out.size() % format_.channels)
        return R::InvalidBuffer;
    const unsigned width = format_.container_bits / 8;
    const unsigned unused = format_.container_bits - format_.valid_bits;
    const auto align = format_.block_align();
    std::array<uint8_t, 8192> buffer;
    const auto count = std::min<uint64_t>(remaining_, out.size() / format_.channels);
    std::size_t done = 0;
    while (done < count) {
        const auto batch = std::min<std::size_t>(count - done, buffer.size() / align);
        if (std::fread(buffer.data(), align, batch, file_) != batch) {
            file_ = nullptr;
            return R::IoError;
        }
        const auto* p = buffer.data();
        for (std::size_t i = 0; i < batch; ++i) {
            for (unsigned slot : mapping_.order) {
                const auto raw = little(p, width);
                p += width;
                if (raw & ((1u << unused) - 1)) {
                    file_ = nullptr;
                    return R::DataLoss;
                }
                // Left align into signed 32 bits, then sign-extend at 24-bit scale.
                out[slot] = static_cast<int32_t>(raw << (32 - format_.container_bits)) >> 8;
            }
            out = out.subspan(format_.channels);
        }
        done += batch;
    }
    frames = done;
    remaining_ -= done;
    return R::Ok;
}

} // namespace thd::pcm
