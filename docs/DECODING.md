# Decoding

`thd::Decoder` (`src/core/decoder.hpp`) turns a byte stream into PCM frames,
one per access unit. It drives `StreamParser` and runs the reconstruction
arithmetic of `src/core/mlp_dsp.cpp` from parser callbacks.

## Pipeline per access unit

For every substream `j` in order, and for every block of its segment:

1. **Residuals** are parsed into a buffer shared by all substreams of the
   access unit (`mlp_syntax.cpp`).
2. **Prediction filter** (`filter_block`), per coded channel, in the shared
   buffer: `pred = (Σ fir[k]·x[n−1−k] + Σ iir[k]·e[n−1−k]) >> shift`,
   `x[n] = (pred + residual) & ~(2^quant − 1)`, `e[n] = x[n] − pred`.
3. **Copy** of the block's rows to substream `j`'s private work buffer, so
   that higher substreams still see the pre-matrix values (they matrix the
   same lower channels themselves).
4. **Noise sources**: 0x31EA generates two noise channels per sample from a
   23-bit generator; 0x31EB/0x31EC regenerate a dither table at the start of
   each access unit (`kDitherTable`, 256 entries, from R2).
5. **Lossless matrices** (`rematrix_block`), in order, in place, per sample:
   `acc = Σ x[c]·coeff[c]` (18 fractional bits) `+ noise + interpolation`,
   `x[out] = ((acc >> 18) & ~(2^quant[out] − 1)) + bypassed_lsbs`.
   0x31EC adds `((Σ x[c]·delta[c]) >> 18) · n · ((2^16 / N) · 4)` for sample
   `n` of `N`, and adds the deltas to the coefficients at the end of the unit.
6. **Output** (`output_block`): `y = x << output_shift` (arithmetic right
   shift if negative), placed in output lane `ch_assign[c]`. The lossless
   accumulator gets `(y & 0xFFFFFF) << (c & 7)`.

At the next restart header of the substream, `fold(accumulator)` (XOR of
its four bytes) must equal the header's `lossless_check`.

## Presentations and verification

All substreams are reconstructed in every access unit, whichever
presentation is output. The lossless check of every substream that tops a
presentation is therefore verified on every decode, and `thd-cli verify`
reports it per substream.

`DecoderOptions::presentation` selects the output: `Best8` (largest 2/6/8-ch,
what a legacy decoder plays), `Best` (including 16-ch), or a specific one.
Output channels are in S1 order for that presentation (`DecodedFrame::labels`).

## Error handling

A segment that fails to parse marks its substream invalid until the next
restart header. If any substream needed by the selected presentation is
invalid, the frame is output as silence with `concealed = true`, keeping the
timeline intact. Framing errors resynchronise at the next CRC-valid major
sync (see `BITSTREAM.md`).

## Evidence

| Evidence | Coverage |
|---|---|
| In-band lossless_check (computed by the original encoders) | 3 623 restart intervals across 7 independent streams, all substreams that top a presentation, incl. 0x31EB matrix noise |
| Bit-exact PCM vs FFmpeg (independent decoder) | 21 presentation decodes: 1, 2, 5.1, 6.1 and 7.1 channels; 0 mismatching samples |
| 16-ch presentation | No independent oracle: `atmos.thd` has a single restart interval and FFmpeg does not output 16-ch. Only internal consistency (16-ch LFE equals 7.1 LFE) |

## Design decisions backed by experiment

- **Filter state at restart.** R2 resets filter histories at a restart
  header; FFmpeg keeps them. Both give bit-identical output on every
  available vector (the encoders never depend on pre-restart history). The
  reset is kept because it makes restart points independently decodable,
  which S1 §2.4 requires.
- **Matrices per sample row** (R2) rather than once per access unit
  (FFmpeg): identical unless matrices change mid-unit, which no vector does.
