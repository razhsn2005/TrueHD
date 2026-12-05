# Day 4 — MLP decoding engine

**Date:** 2026-12-05 · **Toolchain:** GCC 16.2.0 (MinGW-w64), CMake, MinGW Makefiles

## Tasks completed
1. Prediction: FIR/IIR filters with shared precision, quantiser masking, history carried across blocks and reset at restart.
2. Inter-channel decorrelation / matrix reconstruction for all three substream types: 0x31EA (two generated noise channels), 0x31EB (dither-table noise), 0x31EC (masked coefficients, per-matrix scale, multi-bit LSB bypass, per-access-unit coefficient interpolation).
3. Residual and entropy decoding (Day 3) wired into reconstruction through a per-block hook.
4. Restart-state handling: defaults, seeds, filter reset, lossless accumulator.
5. Sample reconstruction: output shift (incl. negative), channel assignment to S1 output order.
6. Lossless-check verification for every substream that tops a presentation, on every decode.
7. `thd::Decoder` streaming API with presentation selection and concealment; `thd-cli decode` (raw PCM), lossless results in `verify` and `info` (with measured effective bit depth).
8. Three additional independent streams (FFmpeg sample archive: two MKV, one M2TS; MD5 checked against the archive's `md5sum`).

## Source files created
`src/core/mlp_dsp.hpp`, `src/core/mlp_dsp.cpp`, `src/core/decoder.hpp`, `src/core/decoder.cpp`, `tests/test_decoder.cpp`, `docs/DECODING.md`.

## Source files modified
`src/core/mlp.hpp` (block hook gets the bypass buffer), `src/core/mlp_syntax.cpp`, `src/core/parser.hpp/.cpp` (`on_access_unit`), `tools/cli/main.cpp`, `tests/vectors.hpp`, `tests/test_ffmpeg_diff.cpp`, `tests/CMakeLists.txt`, `CMakeLists.txt`, `tools/scripts/fetch_vectors.sh`, `docs/COMPLIANCE_MATRIX.md`.

## Tests executed (release + UBSan: 8/8 suites pass)
| Suite | New | Result |
|---|---|---|
| decoder | 5 | lossless_check on all 7 independent streams: **3 623/3 623 intervals**; 16-ch LFE = 7.1 LFE; presentation selection; chunked = whole; corruption conceals and recovers |
| ffmpeg_diff | +1 | **21 decodes bit-exact** vs FFmpeg (default, 5.1(side) and stereo requests on 7 streams; 1/2/6/7/8 channels; up to 1.1 M samples each) |

## Results
| Stream | Layout | Lossless_check | FFmpeg |
|---|---|---|---|
| truehd_5.1.raw | 5.1 / 2.0 | 213+213 | bit-exact |
| ticket-1726-monocut | mono / 2.0 | 6+6 | bit-exact |
| spdifenc-branch-padding | 2.0 (digital silence) | 2 | bit-exact |
| ff7 | 5.1 / 2.0 | 1 212+1 212 | bit-exact |
| eva | 6.1 / 5.1 / 2.0 | 221×3 | bit-exact |
| vc1 (M2TS) | 5.1 / 2.0 | 48+48 | bit-exact |
| atmos | 7.1 / 5.1 / 2.0 / 16-ch | none possible (one restart interval) | 2/6/8-ch bit-exact; 16-ch no oracle |

Performance: 23.6 s of 6.1 audio (all substreams reconstructed) decodes in 0.32 s (≈ 74× real time) on this machine, unoptimised.

## Experiments
- Filter history at restart: reset (R2) and keep (FFmpeg) produce bit-identical output on every vector. Reset kept (S1 §2.4 restart independence).

## Known bugs
None open.

## Outstanding issues (carried forward)
- **16-channel reconstruction is unverified.** The 0x31EC matrix/interpolation arithmetic follows R2 but has not been checked against any independent output. Needed: an Atmos TrueHD stream with ≥ 2 restart intervals (any real-length Atmos track), or 16-ch output from an independent decoder (e.g. a prebuilt `truehdd`, or Dolby Reference Player output supplied by the user).
- No independent vectors at 44.1/88.2/96/176.4/192 kHz or with 20-bit material.
- Zero-sample trimming (stream terminator) has no independent vector.

## Remaining technical blockers
Unchanged: no normative algorithm specification; Atmos metadata (Evolution/OAMD) not yet parsed; Dolby conformance material unavailable.

## Next day priorities (Day 5)
WAV/W64/RF64 output with correct WAVE_FORMAT_EXTENSIBLE channel masks, streaming and whole-file decode paths, all presentations at once (`--all-presentations`), sample-rate/bit-depth reporting, error reporting, timing preservation, the C API skeleton, and differential tests extended to the WAV path.
