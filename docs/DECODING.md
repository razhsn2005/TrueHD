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

All substreams are reconstructed once per access unit, whichever
presentation is output. Checks cover comparable intervals of substreams
that top a presentation. Protected-block header CRC is consumed without
comparison. Matroska input is demuxed upstream by the CLI. Timing comes
from the elementary stream, including 16-bit clock wraparound.

- `Decoder::next()` returns frames of the presentation chosen in
  `DecoderOptions::presentation` (`Best8`, `Best`, `Ch2/6/8/16`), or
  `Status::Unsupported` if the stream does not signal it.
- `Decoder::next_unit()` returns every signalled presentation of an access
  unit from that single reconstruction (`DecodedUnit::frames[kind]`), each with
  its own channel count, labels (Dolby's order) and flags. The CLI's
  `--all-presentations` is built on it.

A lossless-check interval is the audio between two restart headers of a
substream. It is *compared* only when the decoder saw the whole interval.
Intervals cut by stream start, framing loss or a failed segment are
*unverifiable*, never counted as failures. `DecoderReport` exposes
`lossless_compared`, `lossless_failed`, `lossless_unverifiable` and
`substreams_lossless_unverified`.

**The final interval is never verified.** The audio after a substream's last
restart header has no later restart header, so no lossless_check covers it.
This is a property of the format, not of the decoder; it can be up to 128
access units (about 107 ms at 48 kHz). `DecoderReport::tail_unverified_units`
and `tail_unverified_samples` give its size, and the CLI never reports
"lossless verified" without naming it. Bit-exactness of the tail can only be
established by comparison with the source PCM or an independent decoder.

## Timeline

Definitions (S1 §2.7): every access unit carries `input_timing`; restart
headers carry `output_timing` (the stream-clock time of the unit's first
sample); between restarts the output time advances by one access unit
(40/80/160 sample periods).

The decoder turns this into one continuous PCM timeline:

| Situation | Detection | Output | Reported as |
|---|---|---|---|
| Normal access unit | — | `samples_per_au − zero_samples` samples | — |
| Final unit with `zero_samples` | terminator in segment | trailing padding samples removed | — |
| Undecodable required substream (segment parse failure, missing restart) | parser hard issue | silence for the affected presentation | `DecodedFrame::concealed` |
| Short required segment | fewer rows than the nominal length after trim | keep the available prefix and silence the missing rows | `DecodedFrame::concealed` |
| Units lost to damage | bytes skipped / resync since previous unit, and next restart's `output_timing` ≠ expected | silence of the measured length, if 0 < gap ≤ `max_gap_seconds` | `DecodedFrame::gap_fill` |
| Gap after damage that is negative or too long, or `fill_gaps = false` | as above | nothing inserted | `DecodedFrame::discontinuity` |
| Splice / seamless branch | `output_timing` ≠ expected at a restart **without** preceding damage | nothing inserted; output continues | `DecodedFrame::discontinuity` + `discontinuity_samples` |

Every frame carries `output_time` (unwrapped stream clock). WAV, W64 and RF64
cannot represent discontinuities, so the CLI writes the continuous timeline
above and lists each discontinuity's output sample position in its report.
Nothing is silently dropped and no timing is invented: filled gaps are
measured, never estimated, and are flagged.

## Output files

`src/pcm/pcm_writer.cpp` writes RIFF/WAVE, RF64 and Wave64 (see
`docs/CLI.md` for the container rules). Samples are the decoder's exact
24-bit-scale values. Writing to 16 bits or to 20 valid bits is allowed only
when every dropped bit is zero; otherwise the writer returns `DataLoss` and
the CLI stops (exit 7). Speaker masks are written only for channel sets
where every channel has a distinct standard WAVE position, with the samples
reordered into mask order; object channels of the 16-ch presentation never
get a mask.

## Error handling and outcomes

A segment that fails to parse invalidates its substream until the next
restart header; frames needing it are concealed. Framing errors resynchronise
at the next CRC-valid major sync and invalidate the open lossless intervals.
`DecoderReport::outcome()` classifies a decode, most severe first:
`LosslessFailure` > `Concealed` > `Warnings` (leading junk, truncated tail,
splices, check-word failures without audio loss) > `Clean`. The CLI maps
these to exit codes 12, 11, 10 and 0 (`docs/CLI.md`).

## Evidence

| Evidence | Coverage |
|---|---|
| In-band lossless_check (computed by the original encoders) | 3 623 restart intervals across 7 independent streams, all substreams that top a presentation, incl. 0x31EB matrix noise |
| Bit-exact PCM vs FFmpeg (independent decoder) | 21 presentation decodes: 1, 2, 5.1, 6.1 and 7.1 channels; 0 mismatching samples |
| WAV/W64/RF64 files read back by FFmpeg | 21 files (7 streams x 3 containers): PCM byte-identical to FFmpeg's own TrueHD decode; channel layouts identical (mono, stereo, 5.1(side), 6.1, 7.1) |
| Damage handling | Corrupted independent stream: gap filled with exactly the lost length; every other sample equals the clean decode |
| 16-ch presentation | No independent oracle: `atmos.thd` has a single restart interval and FFmpeg does not output 16-ch. Only internal consistency (16-ch LFE equals 7.1 LFE) |

## Design decisions backed by experiment

- **Filter state at restart.** R2 resets filter histories at a restart
  header; FFmpeg keeps them. Both give bit-identical output on every
  available vector (the encoders never depend on pre-restart history). The
  reset is kept because it makes restart points independently decodable,
  which S1 §2.4 requires.
- **Matrices per sample row** (R2) rather than once per access unit
  (FFmpeg): identical unless matrices change mid-unit, which no vector does.
