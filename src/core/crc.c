/* crc.c - TrueHD check-word kernels (C17). See crc.h for definitions. */
#include "crc.h"

#include "crc_tables.inc"

uint8_t thd_crc8_substream(const uint8_t *data, size_t len)
{
    uint8_t reg = (uint8_t)THD_SUBSTREAM_CRC_INIT;
    for (size_t i = 0; i < len; ++i)
        reg = (uint8_t)(thd_crc8_t163[reg] ^ data[i]);
    return reg;
}

uint16_t thd_crc16_major_sync(const uint8_t *data, size_t len)
{
    uint16_t reg = 0;
    for (size_t i = 0; i < len; ++i)
        reg = (uint16_t)(thd_crc16_t1002d[reg >> 8] ^ (uint16_t)(reg << 8) ^ data[i]);
    return reg;
}

uint32_t thd_crc_bits_generic(uint32_t poly, unsigned width, uint32_t init,
                              const uint8_t *data, size_t bit_offset, size_t bit_count)
{
    const uint32_t top = (uint32_t)1u << width;
    uint32_t reg = init & (top - 1u);
    for (size_t i = 0; i < bit_count; ++i) {
        const size_t b = bit_offset + i;
        const uint32_t bit = (uint32_t)(data[b >> 3] >> (7u - (unsigned)(b & 7u))) & 1u;
        reg = (reg << 1) | bit;
        if (reg & top)
            reg ^= poly;
    }
    return reg;
}

uint8_t thd_crc8_restart_bits(const uint8_t *data, size_t bit_offset, size_t bit_count)
{
    uint8_t reg = 0;
    size_t pos = bit_offset;
    size_t end = bit_offset + bit_count;
    /* leading unaligned bits */
    while (pos < end && (pos & 7u)) {
        reg = (uint8_t)thd_crc_bits_generic(0x11Du, 8, reg, data, pos, 1);
        ++pos;
    }
    /* aligned whole bytes */
    while (end - pos >= 8) {
        reg = (uint8_t)(thd_crc8_t11d[reg] ^ data[pos >> 3]);
        pos += 8;
    }
    /* trailing bits */
    if (pos < end)
        reg = (uint8_t)thd_crc_bits_generic(0x11Du, 8, reg, data, pos, end - pos);
    return reg;
}

uint8_t thd_xor_bytes(const uint8_t *data, size_t len)
{
    uint8_t x = 0;
    for (size_t i = 0; i < len; ++i)
        x ^= data[i];
    return x;
}

unsigned thd_xor_nibbles(const uint8_t *data, size_t len)
{
    uint8_t x = thd_xor_bytes(data, len);
    return (unsigned)((x >> 4) ^ x) & 0xFu;
}
