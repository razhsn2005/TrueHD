# Day 5 — Conventional decoder completion

**Date:** 2026-12-05 · **Toolchain:** GCC/G++ 16.2.0 (MinGW-w64, `x86_64-w64-mingw32`), CMake 4.4.4, MinGW Makefiles. No Rust, MSVC or Clang.

## Starting point (audit of e34a0ad)
The tree matched the Day 4 report. Gaps found against today's requirements:
units lost during resynchronisation were silently dropped from the timeline;
splices were counted but not exposed per frame; a missing presentation
produced 0-channel "concealed" frames instead of an error. All three are fixed.

## Tasks completed
1. **PCM output**: RIFF/WAVE, RF64 (ds64; in-place promotion of WAV beyond 4 GiB via a reserved JUNK chunk), Sony Wave64, raw. WAVE_FORMAT_EXTENSIBLE when required; PCM subformat GUID; speaker masks only for channel sets with distinct standard WAVE positions, samples reordered into mask order; no mask (0) for object/ISF/unmappable channels. 16-bit, 20-in-24, 24-bit and 24-in-32 output, refusing any output that would drop non-zero bits. Channel order and presentation recorded in a LIST/INFO comment (WAV/RF64).
2. **All-presentations decoding**: `Decoder::next_unit()` returns every signalled presentation from one reconstruction; CLI `--all-presentations` writes `<stem>.<2ch|6ch|8ch|16ch>.<ext>`; copies of smaller presentations are reported, not duplicated.
3. **Timing**: documented timeline model (DECODING.md): concealed units → silence; units lost to damage → measured gap fill (flagged), bounded by `max_gap_seconds`; splices → not filled, reported with output sample positions; zero_samples trimmed; output time per frame.
4. **Error reporting**: `DecoderReport` with outcome classes (LosslessFailure > Concealed > Warnings > Clean), framing vs data vs concealment vs lossless counters; CLI exit codes 0, 2–7, 10–13 (docs/CLI.md); final line states whether lossless checks were comparable.
5. **C API**: `include/thd/thd.h` (C17/C++20), opaque handle, versioned structs, frames with flags and timing, channel labels, report; static `libthd.a` and self-contained `libthd.dll` exporting exactly the 13 API functions; C17 example.

## Defect found and fixed
Framing loss did not invalidate open lossless-check intervals: after a resync, the next restart compared an accumulator that was missing the lost units and reported false lossless **failures** (2 on a damaged FF7 stream). Now any framing loss marks the intervals unverifiable; regression test `timeline.damage_gap_is_filled_and_measured`.

## Files created
`src/pcm/pcm_writer.hpp`, `src/pcm/pcm_writer.cpp`, `include/thd/thd.h`, `src/capi/thd_capi.cpp`, `examples/c/thd_decode_example.c`, `tests/test_pcm.cpp`, `tests/test_timeline.cpp`, `tests/test_capi.cpp`, `tests/capi_header_c17.c`, `docs/CLI.md`, `docs/C_API.md`, `docs/reports/day05.md`.

## Files modified
`CMakeLists.txt` (thd_pcm, thd, thd_shared, example), `tests/CMakeLists.txt`, `src/core/decoder.hpp/.cpp` (next_unit, timeline, report, Unsupported), `src/core/parser.hpp/.cpp` (lossless invalidation on framing loss), `tools/cli/main.cpp` (decode rewrite, exit codes, help, verify wording), `tests/test_ffmpeg_diff.cpp` (file read-back test, cmd.exe quoting), `docs/DECODING.md`, `docs/COMPLIANCE_MATRIX.md`, `README.md`.

## Test results
| Build | Suites | Result | Time |
|---|---|---|---|
| Release (`build/`) | 13 (bits, crc, access_unit, vectors, ffmpeg_diff, mlp_syntax, parser, decoder, capi, pcm, timeline, capi_c17, c_example) | 13/13 pass | 21 s |
| Debug + UBSan trap (`build/mingw-debug-ubsan`) | same 13 | 13/13 pass, no traps | 221 s |

New coverage: WAV/W64/RF64 header bytes, EXTENSIBLE fields, masks, 16/20/24/32-bit serialisation and data-loss guards, odd-size padding, ds64 fields, 4 GiB boundary and 5 GiB sizes (simulated), non-seekable outputs, channel mapping rules, splice, damage gap fill (all undamaged samples identical to the clean decode: 1 040 samples filled at 67 440–68 480), truncation, crafted lossless failure, single-pass all-presentations equivalence, missing presentation, C API from C17 and C++20.

## FFmpeg comparison (exact)
- PCM, decoder vs FFmpeg TrueHD decoder: **21/21 decodes, 0 mismatching samples** (7 streams × default/5.1(side)/stereo requests).
- Files written by `thd-cli`, read back by FFmpeg vs FFmpeg's own TrueHD decode: **21/21 byte-identical** (7 streams × WAV/W64/RF64); channel layouts identical: 7.1, 5.1(side) ×3, mono, stereo, 6.1.
- C17 example on `eva.thd` (6.1, 1 135 320 samples): 0 mismatches vs FFmpeg.
- 16-bit (FF7, Eva) and 24-in-32 files: byte-identical after FFmpeg read-back.

## Demonstrations (ffprobe)
```
eva.wav : pcm_s24le 48000 Hz 7 ch layout=6.1 format=wav  comment="thd-cli: Dolby TrueHD 8-ch presentation; channels in file order: L R C LFE Cb Ls Rs"
eva.w64 : pcm_s24le 48000 Hz 7 ch layout=6.1 format=w64
eva.rf64: pcm_s16le 48000 Hz 7 ch layout=6.1 format=wav (RF64)  [--bits 16, lossless for this 16-bit material]
atmos --all-presentations: 2ch stereo | 6ch 5.1(side) | 8ch 7.1 | 16ch 12 ch, layout unknown (mask 0, object channels)
```
C example (`build/thd_decode_example.exe eva.thd best8`):
```
presentation 2: 7 channels at 48000 Hz, 24-bit samples: L R C LFE Ls Rs Cb
frames 28383, samples 1135320, flagged frames 0, checksum -15073264128
access units 28383, lossless_check 663 compared / 0 failed, 0 substream(s) unverified
measured: peak needs 22 bits, 8 unused LSBs; outcome: clean
```

## Status by feature
| Feature | Status |
|---|---|
| WAV, EXTENSIBLE, masks | Implemented, independently verified (FFmpeg read-back) |
| RF64, W64 | Implemented; verified for small files; > 4 GiB only by simulated sizes |
| 16-bit and 24-bit output | Independently verified |
| 20-in-24 output | Implemented, unverified (no 20-bit vector) |
| All-presentations decode | Implemented, verified (2/6/8-ch vs FFmpeg) |
| 16-ch presentation output | Implemented, **unverified** (unchanged from Day 4); written without speaker mask |
| Timeline (gap fill, splice reporting) | Implemented, unverified against an external reference (behaviour tested on corrupted independent streams) |
| zero_samples trimming | Implemented, unverified (no vector with a terminator) |
| Exit codes / report | Implemented, tested |
| C API | Implemented (decoder only), tested |
| Sample rates other than 48 kHz | Implemented, unverified |

## Remaining limitations
- 16-channel (0x31EC) reconstruction remains unverified; needs a longer Atmos stream or an independent 16-ch decode.
- No independent vectors at 44.1/88.2/96/176.4/192 kHz, with 20-bit material, or with a stream terminator.
- RF64/W64 above 4 GiB tested by simulated sizes only.
- WAV cannot represent splices; they are reported, and exposed per frame in the APIs.
- Container input (MKV, M2TS with interleaved AC-3) is not demultiplexed yet.
- FFmpeg (this build) reads a 32-bit container with 24 valid bits as `pcm_f24le`; `--bits 32` therefore declares 32 valid bits (lossless). The writer API still supports 24-in-32.
- The C API covers decoding only.
- Atmos metadata, rendering, and encoding are not started (Days 6–9).

## Next day priorities (Day 6)
Atmos-specific parsing: EXTRA_DATA Evolution framing, OAMD (ETSI TS 103 420), object model and metadata timeline aligned to the 16-ch audio; continued search for independent Atmos material to verify the 16-ch path.

## Addendum — final-interval reporting (0.5.1)

Investigation of a user-reported 2-sample mismatch (`California Dreamin'.thd`,
produced by an external encoder) found an encoder bug: in the final access
unit the encoder set `quant_step[0] = 2` for a channel written by an
L−R → L matrix, and the decoder-side destination mask removed one 16-bit LSB
from two samples. FFmpeg decodes the stream identically to this decoder.

It also exposed an over-claim here: `lossless verified` was printed although
the final interval (after the last restart header) is never covered by any
lossless_check. Fixed: `DecoderReport` / `thd_report` gain
`tail_unverified_units` / `tail_unverified_samples`; `decode`, `verify` and
`info` name the unverified tail (for that stream: 1 access unit, 6 samples,
which contain both wrong samples). New test
`decoder.final_interval_is_reported_unverified` checks the tail size against an
independent count on all 7 vectors; the C17 test checks that a 0.5.0-sized
report struct is still accepted and not overrun. Release and UBSan: 13/13.
