#pragma once

#include "pcm_writer.hpp"

#include <span>

namespace thd::pcm {

enum class RawFormat { S16LE, S24LE, S32LE };
enum class ReadStatus { Ok, InvalidFormat, InvalidLayout, Truncated, IoError, DataLoss, InvalidBuffer };

// Borrows a seekable binary FILE until the next open or destruction.
// A successful read with zero frames means EOF. Discard the batch on error.
class PcmReader {
public:
    ReadStatus open(std::FILE* file, uint32_t explicit_mask = 0);
    ReadStatus open_raw(std::FILE* file, RawFormat raw, unsigned rate, uint32_t mask);
    ReadStatus read_frames(std::span<int32_t> interleaved, std::size_t& frames);

    const Format& format() const noexcept { return format_; }
    uint64_t frames_remaining() const noexcept { return remaining_; }

private:
    ReadStatus prepare(std::FILE* file, Format format, uint64_t offset, uint64_t size);
    std::FILE* file_ = nullptr;
    Format format_{};
    ChannelMapping mapping_;
    uint64_t remaining_ = 0;
};

} // namespace thd::pcm
