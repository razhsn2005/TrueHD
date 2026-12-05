/*
 * crc.h - TrueHD check-word kernels (C17).
 *
 * Every check word in the FBA syntax is defined by Dolby's TrueHD High-Level
 * Bitstream Description (2018, "S1") as the remainder of the covered bits,
 * taken as a polynomial with a register preloaded to a constant, modulo a
 * generator polynomial. Concretely, S1 4.6.7 gives the bit-serial algorithm
 *
 *     reg = init
 *     for each bit:  reg = (reg << 1) + bit;  if (reg & 2^W) reg ^= P
 *
 * with no trailing zero augmentation. All functions here compute exactly that,
 * byte-at-a-time where the covered region is byte-aligned.
 */
#ifndef THD_CORE_CRC_H
#define THD_CORE_CRC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* substream_CRC (S1 4.6.7): P = x^8+x^6+x^5+x+1, init 0xA2, over all bytes of
 * the substream_segment() expansion. */
#define THD_SUBSTREAM_CRC_INIT 0xA2u
uint8_t thd_crc8_substream(const uint8_t *data, size_t len);

/* major_sync_info_CRC (S1 4.2.10): P = x^16+x^5+x^3+x^2+1, init 0, over all
 * bytes of major_sync_info() preceding the CRC field. */
uint16_t thd_crc16_major_sync(const uint8_t *data, size_t len);

/* restart_header_CRC (S1 4.7.2): P = x^8+x^4+x^3+x^2+1, init 0, over the
 * restart header fields, which are not byte aligned. bit_offset counts from
 * the MSB of data[0]. */
uint8_t thd_crc8_restart_bits(const uint8_t *data, size_t bit_offset, size_t bit_count);

/* Generic bit-serial remainder, used for verification and odd alignments.
 * poly includes the x^width term; width in [1, 16]. */
uint32_t thd_crc_bits_generic(uint32_t poly, unsigned width, uint32_t init,
                              const uint8_t *data, size_t bit_offset, size_t bit_count);

/* Byte-wise XOR of data (parity checks in S1 4.6.6 and 4.8.5 XOR this with 0xA9). */
uint8_t thd_xor_bytes(const uint8_t *data, size_t len);
#define THD_PARITY_CONSTANT 0xA9u

/* XOR of all 4-bit nibbles of data (check_nibble, S1 4.1.1; result must be 0xF). */
unsigned thd_xor_nibbles(const uint8_t *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* THD_CORE_CRC_H */
