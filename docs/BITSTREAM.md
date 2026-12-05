# Bitstream parsing

How `thd_core` turns bytes into access units, segments, blocks and decoder
state. Field names follow S1 (Dolby, *TrueHD High-Level Bitstream
Description*, 2018). Each layer cites its source.

## Layers

| Layer | Code | Source of the syntax | Verified by |
|---|---|---|---|
| File type, SMPTE header | `stream.cpp` | S1 §5 | synthetic test |
| Access-unit framing, check nibble, resync | `stream.cpp`, `access_unit.cpp` | S1 §3.3, §4.1 | 4 383 independent units; ffprobe unit counts |
| major_sync_info, format_info, channel_meaning, 16ch_channel_meaning | `major_sync.cpp` | S1 §4.2–4.4 | CRC on 225 independent major syncs; presentation counts vs ffprobe |
| Substream directory, segment location, parity/CRC, EXTRA_DATA framing | `access_unit.cpp` | S1 §4.5–4.8 | every independent segment |
| restart_header | `mlp_syntax.cpp` | S1 field list; DRC sub-fields from R2 | CRC on 449 independent restart headers |
| block header (decoding parameters) | `mlp_syntax.cpp` | R1 (0x31EA/0x31EB), R2 (0x31EC matrices) | exact segment length on 8 982 independent segments |
| block data: LSB bypass, Huffman / raw residuals | `mlp_syntax.cpp` | R1, R2 | same; Huffman tables cross-checked against R2's tree |
| Terminator, zero_samples | `mlp_syntax.cpp` | S1 §4.6 | synthetic test only (no independent vector ends with one) |
| Presentations, channel labels | `presentation.cpp` | S1 Tables 4–19 | ffprobe channel counts; restart-header coded channel counts |
| Timing / FIFO model | `parser.cpp` | S1 §2.6–2.7 | delays positive, FIFO ≤ 120 000 B, measured peak ≤ declared peak |

R1 = FFmpeg (LGPL), R2 = `truehd` crate (Apache-2.0). Both are reverse
engineered; see `NOTICE`. Nothing from them is copied; only bitstream facts.

## Substreams share one channel space

A presentation is decoded from substreams `0..top`. Each substream's restart
header names the channels it codes (`min_chan..max_chan`) and the number of
matrix (output) channels (`max_matrix_chan + 1`). In `atmos.thd` substream 0
codes channels 0–1, substream 1 adds 2–5, substream 2 adds 6–7 and substream 3
adds 8–11; each substream's matrices read channels coded by lower substreams.
A substream may code no channels at all (`min_chan == max_chan + 1`) and
produce its outputs purely by matrixing (seen in `ticket-1726-monocut.thd`).

## Block header (decoding parameters)

After a restart header every parameter is at its default and
`param_presence = 0xFF`. A block header then contains, each guarded by a
presence bit and a "changed" bit:

| Order | Parameter | Width |
|---|---|---|
| 1 | param_presence | 8 |
| 2 | block size | 9 (8 … samples per access unit) |
| 3 | matrix parameters | see below |
| 4 | output shift, per matrix channel | s4 |
| 5 | quantiser step, channels 0..max_chan | 4 |
| 6 | per channel min..max: FIR, IIR, huff_offset (s15), codebook (2), huff_lsbs (5) | |

Filters: order 4 bits (FIR ≤ 8, IIR ≤ 4, sum ≤ 8), shift 4, coeff_bits 5
(1–16), coeff_shift 3, coefficients s(coeff_bits) << coeff_shift; IIR only may
carry initial state (state_bits 4, state_shift 4).

Matrices, 0x31EA/0x31EB: count 4 (≤ 8); per matrix out_ch 4, frac_bits 4
(≤ 14), lsb_bypass 1, one optional s(frac_bits+2) coefficient per source
channel (`max_matrix_chan + 1`, plus two generated noise channels for
0x31EA), then a 4-bit noise shift for 0x31EB.

Matrices, 0x31EC (R2): `new_matrix`; if set, `new_matrix_config` with count
(4 bits + 1), and per matrix out_ch 4, frac_bits 4, cf_shift_code 3 (−1…6),
LSB-bypass bit count 2, dither scale 4, coefficient mask (`max_matrix_chan+1`
bits, channel 0 = LSB); then masked coefficients s(frac_bits+2). Then
`interpolation_used`; if set, optional new deltas (delta_bits 4, precision 2
per matrix, masked s(delta_bits+1) values).

Coefficients are stored with 18 fractional bits:
`value << (18 − frac_bits)` (0x31EA/0x31EB) or
`value << (18 + cf_shift − frac_bits)` (0x31EC).

## Block data

Per sample: LSB-bypass bits for each matrix, then for each coded channel an
optional Huffman symbol (codebooks 1–3, values −7…+10/+8/+7) followed by
`huff_lsbs − quant_step` raw bits; the residual is
`((symbol << lsb_bits) + lsbs + sign_huff_offset) << quant_step`.

## Segment end

After the last block (`last_block_in_segment`), pad to 16 bits. In the final
access unit, terminatorA (0x348D3), `zero_samples_indicated`, and either
`zero_samples` (13) or terminatorB (0x1234) follow. Any other leftover bits
are an error: this exact-length rule is the main test of the syntax.

## Error handling

Parsing never reads outside the segment. Hard issues (`mlp::is_hard`) stop the
segment and invalidate that substream's state until the next restart header.
Soft issues (S1 constraint violations) are counted and reported by
`thd-cli verify` and `info`.
