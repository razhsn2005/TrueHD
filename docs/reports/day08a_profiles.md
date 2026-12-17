# Day 08a elementary TrueHD profile validation

## Baseline and scope

Windows x64, GCC 16.2.0 targeting `x86_64-w64-mingw32`, C17/C++20, existing MinGW CMake trees. The incoming baseline was 18/18 per tree, 3,623 verified intervals and 21 exact raw comparisons. History newest first was `36ed92c`, `066c6a5`, `e34a0ad`, `e5ad424`, `75b2087`.

The working tree already had modifications to `docs/{CLI,C_API,DECODING}.md`, `include/thd/thd.h`, `src/capi/thd_capi.cpp`, `src/core/decoder.{cpp,hpp}`, `tests/{CMakeLists.txt,test_decoder.cpp,test_ffmpeg_diff.cpp}` and `tools/cli/main.cpp`. Untracked files were `docs/reports/{day06_audit,day07a,day07b_abi,day07b_decoder}.md` and `tests/{cli_test.hpp,test_capi_dll.c,test_cli_pipes.cpp}`. Git warned about read access to the global ignore file. No staging, commit or push.

Local FFmpeg `N-126207-g21bbd98e7b-20260818` reported experimental TrueHD encoding at 44100, 48000, 88200, 96000, 176400 and 192000 Hz with s16p and s32p. The nine layouts were mono, stereo, 2.1, 3.0, 3.1, 4.0, 4.1, 5.0(side) and 5.1(side). Explicit output layout probes failed with `Specified channel layout '5.1' is not supported by the truehd encoder` and the same diagnostic for `7.1`. Forcing the layout avoids automatic conversion.

Ignored media inventory and ffprobe found no 96/192 kHz or back 5.1 TrueHD source. The 44.1 kHz 16-bit partial MLP is outside scope. FFprobe reports 24 raw bits on the relevant TrueHD files. FBA does not directly signal source depth. Decoded low bits distinguish effective precision from output format.

## Coverage

| kHz | Input bits | 5.1 back | 5.1(side) | 7.1 |
|---:|---:|---|---|---|
| 48 | 16 | UNIT-TESTED ONLY | VERIFIED (real vector) | UNVERIFIED (no encoder/vector) |
| 48 | 24 | UNIT-TESTED ONLY | VERIFIED (FFmpeg-encoded synthetic) | VERIFIED (real vector)¹ |
| 96 | 16 | UNIT-TESTED ONLY | VERIFIED (FFmpeg-encoded synthetic) | UNVERIFIED (no encoder/vector) |
| 96 | 24 | UNIT-TESTED ONLY | VERIFIED (FFmpeg-encoded synthetic) | UNVERIFIED (no encoder/vector) |
| 192 | 16 | UNIT-TESTED ONLY | VERIFIED (FFmpeg-encoded synthetic) | Outside six-channel cap |
| 192 | 24 | UNIT-TESTED ONLY | VERIFIED (FFmpeg-encoded synthetic) | Outside six-channel cap |

¹ `atmos.thd` verifies 7.1 in the 24-bit path, including precision below 16 bits. Four zero LSBs mean it only exercises 20 significant bits. A full-precision 24-bit 7.1 source remains desirable. The three real 5.1(side) best8 presentations have eight unused LSBs. All six side cells also passed generated source comparisons.

## Code audit and fix

- `src/core/major_sync.cpp:34–53` maps codes 0/1/2 to 48/96/192 kHz and 40/80/160 samples. `parser.cpp:18,120–205` unwraps 16-bit input clocks, relates restart output timing to input, compares substream timestamps and advances by the AU sample count. FIFO accounting removes due AUs before adding compressed bytes. Peak is previous AU bytes × 8 / input sample delta × Hz. A zero delta is counted separately. The final AU has no following interval. The 18 Mbit/s ceiling corresponds to 375/187.5/93.75 compressed bits per sample period, independent of channel count. Uncompressed 96/8/24 and 192/6/24 require 18.432 and 27.648 Mbit/s respectively. These PCM rates do not determine compliance.
- `mlp.hpp:31–34,150–151` and `mlp_dsp.hpp:29` allow 160 rows and 16 output channels plus separate work space for noise. `mlp_syntax.cpp:410–413,526,592` bounds block and AU lengths. `decoder.cpp:85–125,175–185` passes the AU length through DSP and sizes frames after trim. Gap bounds scale with rate. Presentation selection has no rate-specific remapping or six-channel enforcement at 192 kHz. The matrix cap limits the test scope. CLI info/verify use the actual frequency, 120000-byte FIFO and 18 Mbit/s checks (`tools/cli/main.cpp:219–237,287–296,358–366`).
- **Reproduced layout bug.** FFmpeg 4.0 and 4.1 coded four and five channels but the six-channel assignment omitted Cb. The decoder emitted generic labels and mask zero. `src/core/presentation.cpp:208–217` now accepts Cb only for a six-channel presentation copied to eight, normal Table 10, base assignment 3 or 7, exactly the extra 0x80 bit and a matching restart count. `presentation.hpp:59–61`, `decoder.cpp:41–42` and `tools/cli/main.cpp:245,367` pass that count through for decoding and reporting. Masks are now 0x107 and 0x10F. No other production changes.
- `presentation.cpp:45–73` assigns Ls/Rs via 0x08. Table 7 has no discrete rear pair. A normal independent Table 10 assignment 0x47 yields L R C LFE Lb Rb, while 0x0F yields L R C LFE Ls Rs. The direct tests exercise metadata and writing without claiming that a stream carrying 0x47 was decoded. `pcm_writer.cpp:120–185` maps these to FL FR FC LFE BL BR (0x3F) and FL FR FC LFE SL SR (0x60F). For 7.1, raw L R C LFE Ls Rs Lb Rb becomes FL FR FC LFE BL BR SL SR (0x63F). WAV with `--keep-order` keeps decoder order and clears the unsorted 7.1 mask. FFprobe then reports unknown. Already sorted layouts keep their masks.
- `mlp_syntax.cpp:420–431,463–479` restores quantization shifts. `mlp_dsp.cpp:154–165` uses defined unsigned left shift and masks only the check accumulator. `decoder.cpp:183–185` copies reconstructed int32 samples. Neither enforces a signed 24-bit bound on output to core callers. No valid input produced an overflow. Clipping or masking could change lossless results or hide malformed audio. Kept the arithmetic unchanged. `pcm_writer.cpp:302–319` already rejects values outside [−8388608, 8388607] before packing, covered by `test_pcm.cpp:133`. It checks the low byte for 16, packs 24 little-endian and left-aligns 24 in 32. CLI raw retains decoder order and data loss exits 7 (`main.cpp:674–688,745`).

## Reproduction and comparisons

The Windows `profiles` suite shares the existing Win32 process and binary pipe helper extracted to `tests/cli_pipe.hpp`. Only a missing FFmpeg executable skips it. Missing ffprobe or an encoding failure fails the suite. Each run creates an exclusive OS temp directory and cleans it on exit. It generates 54 files named `<Hz>-<bits>-<layout>.thd` from the three target rates × two depths × all nine advertised layouts, each 40 ms or 48 AUs. Channel c uses 211 + 97c Hz and 0.37c radians at 94% peak, rounded to signed 16 or 24 bits. Raw s16le/s24le is piped to FFmpeg with explicit s16p/s32p. The native-width reference must equal the input. Container outputs and direct back-layout fixtures also stay in that directory.

Exploratory probes in a separate deleted temp directory generated one 192/24 side stream, nine 48/16 layout streams, two unsuccessful back/7.1 output attempts and WAV outputs for the high-rate probe and 4.0, 4.1 and 5.1(side). An initial test run identified CRLF in ffprobe metadata. Only text is normalized.

### 5.1(side) best8 PCM bytes per output

| kHz/bits | Samples/channel | s16le | s24le | s32le | FIFO bytes | Peak kbit/s |
|---|---:|---:|---:|---:|---:|---:|
| 48/16 | 1920 | 23040 | 34560 | 46080 | 404 | 3878 |
| 48/24 | 1920 | exit 7 | 34560 | 46080 | 624 | 5990 |
| 96/16 | 3840 | 46080 | 69120 | 92160 | 502 | 4819 |
| 96/24 | 3840 | exit 7 | 69120 | 92160 | 916 | 8794 |
| 192/16 | 7680 | 92160 | 138240 | 184320 | 654 | 6278 |
| 192/24 | 7680 | exit 7 | 138240 | 184320 | 1536 | 14746 |

All byte counts above matched FFmpeg exactly in binary stdout, WAV, RF64, W64 and keep-order WAV. Each 16-bit source exited 0 at all three widths. Each 24-bit source returned 7 with empty stdout for s16le. All 54 streams exercised best8 at each width and 6 and 2 against FFmpeg's corresponding downmix requests at 32 bits. The 135 successful best8 raw comparisons, 27 precision refusals and 108 additional presentation comparisons are separate from the existing cli_pipes count. Checks include direct mask and payload bytes, ffprobe rate/count/layout/width and FFmpeg readback. Back-layout unit tests also round-trip each native width and rate through all three containers and verify ffprobe reports `5.1`.

All six side streams exited 0 under a separate CLI verify pass. Input-to-output delay was one AU. The 192/24 encoder declared 9588 kbit/s and exceeded that declaration on 47 of 47 measurable intervals, producing an informational warning. The measured peak stayed below 18000. The last restart interval has no following check word.

Real-vector container tests cover best8 at 16/24/32 for `truehd_5.1.raw`, `samples/ff7.thd` and `samples/vc1.thd`, and 24/32 for `atmos.thd`. Separate raw SHA-256 comparisons matched at 16 and 24 for side and at 24 for 7.1 after pair reordering. Atmos correctly returned 7 at 16. The partial `truehd_5.1.raw` retained exit 10 with 2358 bytes skipped and a 92-byte truncated tail. Its decoded PCM still matched.

## Build and regression results

Both existing trees were rebuilt with `cmake --build <tree>` and tested with `ctest --test-dir <tree> -j 4 --output-on-failure`. No compiler warnings or UBSan traps.

| Tree | CTest | Failed | Skipped | Existing verified intervals | Existing cli_pipes exact |
|---|---:|---:|---:|---:|---:|
| build | 19/19 | 0 | 0 | 3623 | 21/21 |
| build/mingw-debug-ubsan | 19/19 | 0 | 0 | 3623 | 21/21 |

Before and after `objdump -p` import lists matched. Both CLI binaries import 13 DLLs, the normal libthd.dll 10 and the UBSan libthd.dll 11. Only KERNEL32 and Windows UCRT API sets appear. FFmpeg and ffprobe remain test tools. File names, lengths and modification times under `_refs/vectors/`, `tests/tmp/` and `_out/` were unchanged.

## Remaining reference gaps

Obtain elementary back 5.1 at all six rate/depth pairs, 7.1 at 48/16 and 96/16 and 96/24, and a full-precision 48/24 7.1 source. For independent confirmation of synthetic side results, seek 48/24 plus 96 and 192 at both depths. No Matroska work was started.
