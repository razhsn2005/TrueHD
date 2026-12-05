# Day 3 — Complete structural TrueHD parser

**Date:** 2026-12-05 · **Toolchain:** GCC 16.2.0 (MinGW-w64), CMake, MinGW Makefiles

## Tasks completed
1. Major/minor sync parsing (Day 2) integrated into a full `StreamParser`.
2. Restart header parsing with CRC, including the DRC sub-fields of the reserved word, for 0x31EA, 0x31EB and 0x31EC substreams.
3. Block parsing: block header (all decoding parameters), filters, matrices (both syntaxes), output shift, quantiser steps, channel parameters; block data with LSB bypass, Huffman and raw residuals; `error_protect` length check; padding; terminators and `zero_samples`.
4. Substream directory parsing (Day 2) and per-substream state carried across access units.
5. Timing: unwrapped input timing, output timing from restart headers plus running counter, splice/branch detection, FIFO occupancy model, peak data rate per S1 §2.7.
6. Presentation and channel identification (S1 Tables 4–19), including the 16-channel presentation (loudspeaker feeds / ISF / dynamic objects).
7. Structural validation: S1 constraints (restart placement, major-sync interval, blocks per segment, sync word per substream, output-timing agreement) reported as hard errors or warnings.
8. CLI: `thd-cli info`, `verify`, `inspect [--detailed]`, `scan`.

## Source files created
`src/core/mlp.hpp`, `src/core/mlp_syntax.cpp`, `src/core/presentation.hpp`, `src/core/presentation.cpp`, `src/core/parser.hpp`, `src/core/parser.cpp`, `tests/test_mlp_syntax.cpp`, `tests/test_parser.cpp`, `docs/BITSTREAM.md`, `NOTICE`.

## Source files modified
`CMakeLists.txt`, `tests/CMakeLists.txt`, `tests/test_ffmpeg_diff.cpp`, `tools/cli/main.cpp`, `docs/FEASIBILITY.md` (§8), `docs/COMPLIANCE_MATRIX.md`.

## Algorithms implemented
- Full MLP substream syntax walk (see `docs/BITSTREAM.md`), with Huffman decoding via 9-bit lookup tables.
- `sign_huff_offset` derivation; residual reconstruction `((sym << lsb) + lsbs + offset) << quant`.
- 0x31EC matrix syntax: coefficient masks, per-matrix scale, interpolation deltas (parsing and storage at 18 fractional bits).
- FIFO model and peak-rate measurement per S1 §2.7.

## Tests executed (release and UBSan builds: 7/7 suites pass)
| Suite | New cases | What it shows |
|---|---|---|
| mlp_syntax | 7 | Huffman codebooks prefix-free and fully decodable; synthetic segment with restart header (writer-side CRC), raw and Huffman residuals parses to exact values; CRC mismatch, terminator, truncation at every length, trailing data, missing restart all handled |
| parser | 5 | all independent vectors parse completely; presentation channel lists; chunked = whole; 300 random corruptions all detected, no crash; 100 kB garbage yields nothing |
| ffmpeg_diff | +1 | largest 2/6/8-ch presentation channel count equals ffprobe's on all four vectors |

## Results on independent vectors
| File | Segments | Blocks | Restart hdrs (CRC ok) | Parse failures | Delay (samples) | Notes |
|---|---|---|---|---|---|---|
| atmos.thd | 512 | 516 | 4 (4) | 0 | 40–57 | 4 substreams incl. 0x31EC; 16-ch = LFE + 11 objects; measured peak 7 653 kbit/s ≤ declared 7 662 |
| truehd_5.1.raw | 6 820 | 7 248 | 428 (428) | 0 | 40–49 | |
| ticket-1726-monocut.thd | 1 610 | 1 624 | 14 (14) | 0 | 40–83 | substream 1 codes no channels (matrix-only) |
| spdifenc-branch-padding.thd | 40 | 43 | 3 (3) | 0 | 40–3 640 | one splice (timing restarts) |

## Development findings (fixed)
- The first parse failed on all 0x31EC segments: its matrix syntax differs. It was resolved by reading R2's source (no guessing). Provenance is recorded in `NOTICE` and `FEASIBILITY.md` §8.
- The channel-range check was too strict: `min_chan = max_chan + 1` (no coded channels) is legal and occurs in independent streams.
- An output-timing jump at a restart is a splice, not an error. It is now a warning, and the FIFO model resets there.

## Known bugs
None open.

## Outstanding issues (carried forward)
- No independent vector with a stream terminator, `error_protect`, DRC words, SMPTE header, or rates other than 48 kHz.
- `block_header_CRC` (with `error_protect`) is read but not verified: its coverage is unpublished.
- Bit depth is not signalled; it will be measured from decoded samples (Day 4/5).

## Remaining technical blockers
- Core algorithm: still no normative source; the syntax is now verified empirically on all available independent streams.
- Atmos object metadata (EXTRA_DATA payload) and Evolution framing: not yet parsed (Day 6).
- Provenance: the 16-channel syntax comes from a reverse-engineered (disassembly-derived) open-source decoder; the user must judge the legal position.

## Next day priorities (Day 4)
Filter arithmetic, matrix arithmetic for all three substream types (incl. 0x31EC interpolation), noise generation and the 0x31EB table, output shift, channel assignment, lossless-check verification for every substream and every restart interval, and bit-exact comparison with FFmpeg for the 2/6/8-ch presentations.
