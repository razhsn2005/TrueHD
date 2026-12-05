// bits.hpp - MSB-first bit reader and writer (S1 3.2.1: fields are presented
// most significant bit first and may straddle word boundaries).
//
// Safety contract for BitReader: it never reads outside its span. A read that
// would cross the end returns 0, moves the position to the end and latches
// overrun(). Parsers check overrun() once per structure instead of after every
// field; any structure parsed while overrun() is set must be discarded.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace thd {

class BitReader {
public:
    BitReader() = default;
    explicit BitReader(std::span<const uint8_t> data) noexcept
        : data_(data), size_bits_(data.size() * 8) {}

    // Unsigned field of n bits, n in [0, 32]. u(0) = 0 per S1 3.2.1.
    uint32_t get(unsigned n) noexcept {
        if (n == 0)
            return 0;
        if (n > 32 || n > size_bits_ - pos_) {
            overrun_ = true;
            pos_ = size_bits_;
            return 0;
        }
        const uint32_t v = peek_unchecked(n);
        pos_ += n;
        return v;
    }

    // Two's-complement signed field of n bits, n in [1, 32].
    int32_t get_signed(unsigned n) noexcept {
        if (n == 0)
            return 0;
        const uint32_t u = get(n);
        if (n == 32)
            return static_cast<int32_t>(u);
        const uint32_t sign = 1u << (n - 1);
        return static_cast<int32_t>((u ^ sign)) - static_cast<int32_t>(sign);
    }

    bool get_bit() noexcept { return get(1) != 0; }

    // Look ahead without consuming. Returns 0 (without latching overrun) if
    // fewer than n bits remain.
    uint32_t peek(unsigned n) const noexcept {
        if (n == 0 || n > 32 || n > size_bits_ - pos_)
            return 0;
        return peek_unchecked(n);
    }

    void skip(std::size_t n) noexcept {
        if (n > size_bits_ - pos_) {
            overrun_ = true;
            pos_ = size_bits_;
        } else {
            pos_ += n;
        }
    }

    // Absolute repositioning; positions beyond the end latch overrun.
    void seek(std::size_t bit_pos) noexcept {
        if (bit_pos > size_bits_) {
            overrun_ = true;
            pos_ = size_bits_;
        } else {
            pos_ = bit_pos;
        }
    }

    // Advance to the next multiple of `granule` bits from the start of the span
    // (16 for the 16-bit word alignment used throughout TrueHD).
    void align(unsigned granule) noexcept {
        const std::size_t r = pos_ % granule;
        if (r)
            skip(granule - r);
    }

    std::size_t pos() const noexcept { return pos_; }
    std::size_t size() const noexcept { return size_bits_; }
    std::size_t left() const noexcept { return size_bits_ - pos_; }
    bool overrun() const noexcept { return overrun_; }
    std::span<const uint8_t> data() const noexcept { return data_; }

private:
    uint32_t peek_unchecked(unsigned n) const noexcept {
        // Caller guarantees 1 <= n <= 32 and pos_ + n <= size_bits_, so every
        // byte touched below lies inside data_.
        const std::size_t byte = pos_ >> 3;
        const unsigned shift = static_cast<unsigned>(pos_ & 7);
        const unsigned nbytes = (shift + n + 7) / 8; // <= 5
        uint64_t acc = 0;
        for (unsigned i = 0; i < nbytes; ++i)
            acc = (acc << 8) | data_[byte + i];
        acc >>= (nbytes * 8 - shift - n);
        const uint64_t mask = (n == 32) ? 0xFFFFFFFFull : ((1ull << n) - 1);
        return static_cast<uint32_t>(acc & mask);
    }

    std::span<const uint8_t> data_{};
    std::size_t size_bits_ = 0;
    std::size_t pos_ = 0;
    bool overrun_ = false;
};

class BitWriter {
public:
    // Append the low n bits of v, n in [0, 32]. Bits of v above n must be zero
    // for unsigned fields; this is checked and reported through error().
    void put(unsigned n, uint32_t v) {
        if (n == 0)
            return;
        if (n > 32 || (n < 32 && (v >> n) != 0)) {
            error_ = true;
            v &= (n >= 32) ? 0xFFFFFFFFu : ((1u << n) - 1);
            if (n > 32)
                n = 32;
        }
        acc_ = (acc_ << n) | v;
        acc_bits_ += n;
        while (acc_bits_ >= 8) {
            acc_bits_ -= 8;
            bytes_.push_back(static_cast<uint8_t>(acc_ >> acc_bits_));
        }
        acc_ &= (acc_bits_ ? ((1ull << acc_bits_) - 1) : 0);
    }

    // Two's-complement signed field; value must fit in n bits.
    void put_signed(unsigned n, int32_t v) {
        if (n == 0)
            return;
        if (n < 32) {
            const int64_t lo = -(int64_t{1} << (n - 1));
            const int64_t hi = (int64_t{1} << (n - 1)) - 1;
            if (v < lo || v > hi)
                error_ = true;
            put(n, static_cast<uint32_t>(v) & ((1u << n) - 1));
        } else {
            put(32, static_cast<uint32_t>(v));
        }
    }

    void put_bit(bool b) { put(1, b ? 1u : 0u); }

    // Pad with zero bits to a multiple of `granule` bits.
    void align(unsigned granule) {
        const std::size_t r = bit_count() % granule;
        if (r)
            pad(granule - r);
    }

    void pad(std::size_t n) {
        while (n >= 32) {
            put(32, 0);
            n -= 32;
        }
        put(static_cast<unsigned>(n), 0);
    }

    // Overwrite an n-bit field previously written at absolute bit position
    // `at`; the field must lie entirely in already-flushed bytes.
    bool patch(std::size_t at, unsigned n, uint32_t v) {
        if (n == 0 || n > 32 || at + n > bytes_.size() * 8)
            return false;
        for (unsigned i = 0; i < n; ++i) {
            const std::size_t b = at + i;
            const uint8_t mask = static_cast<uint8_t>(0x80u >> (b & 7));
            if ((v >> (n - 1 - i)) & 1u)
                bytes_[b >> 3] |= mask;
            else
                bytes_[b >> 3] &= static_cast<uint8_t>(~mask);
        }
        return true;
    }

    std::size_t bit_count() const noexcept { return bytes_.size() * 8 + acc_bits_; }
    bool byte_aligned() const noexcept { return acc_bits_ == 0; }
    bool error() const noexcept { return error_; }

    // Bytes written so far; only complete bytes are included.
    const std::vector<uint8_t>& bytes() const noexcept { return bytes_; }

    // Pads the final partial byte with zeros and returns all bytes.
    std::vector<uint8_t> finish() {
        align(8);
        return std::move(bytes_);
    }

private:
    std::vector<uint8_t> bytes_;
    uint64_t acc_ = 0;
    unsigned acc_bits_ = 0;
    bool error_ = false;
};

} // namespace thd
