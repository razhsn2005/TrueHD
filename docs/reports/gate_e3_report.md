# Gate E3 direct-subset TrueHD encoder

**All 22 profiles passed** on Windows x64 with MinGW-w64 GCC 16.2, CMake 4.4.4 and FFmpeg N-126207-g21bbd98e7b-20260818. The checkpoint was `46db49f` on `feat/encoder`. Both builds produced identical size and peak measurements.

## Changes

* `src/enc/topology.{hpp,cpp}` defines the four masks, speaker permutations, coded ranges, EA and EB limits and major assignments. `CMakeLists.txt` adds the object to `libthd_enc.a`.
* `src/enc/encoder.{hpp,cpp}` adds a fifth layout field to the aggregate configuration, defaulting to stereo. Each substream has its own parameter history and lossless accumulator over outputs 0 through M. The encoder parses every staged nested AU and replays all segments through the core filter, private rematrix and output routines. Every row, including padding, must equal its source prefix.
* `src/enc/matrix.{hpp,cpp}` supports two- and four-column local inputs. The last local pair can use either direction of integer difference lifting. Only the highest stream may lift. In `src/core/decoder.cpp:90-103`, the next presentation inherits filtered samples **before** the private matrix runs. An L−R column shared with another presentation would leak through unchanged. Identity is therefore required below the top. Stream 0 can lift L/R in stereo, stream 1 can lift Ls/Rs in side 5.1 and stream 2 can lift Lb/Rb in back 5.1 and 7.1.
* `src/enc/bitstream.{hpp,cpp}` writes all directory entries before any segment. End pointers are cumulative word counts. Checks cover the complete directory and each segment separately. Every final segment contains the aligned trim marker. The writer rejects a minor starting with 0xF872 after its directory. EB uses zero matrix noise shift and at most two blocks. EA allows four. Quantization changes cover 0 through max_chan with zero inherited steps. All output shifts are zero.
* `tests/test_encoder_profiles.cpp` and `tests/CMakeLists.txt` add the profile suite. BCrypt stays test-only. The public header, decoder, container, CLI, examples and reference files are unchanged.

## Presentation checks

| Input | WAVE mask | Coded ranges | 2 / 6 / 8 slot counts | Full decoder order |
| --- | --- | --- | --- | --- |
| Stereo | 0x003 | EA 0–1 | 2 / 2 / 2 | L R |
| Side 5.1 | 0x60F | EA 0–1, EA 2–5 | 2 / 6 / 6 | L R C LFE Ls Rs |
| Back 5.1 | 0x03F | EA 0–1, EA 2–3, EB 4–5 | 2 / 4 / 6 | L R C LFE Lb Rb |
| 7.1 | 0x63F | EA 0–1, EA 2–5, EB 6–7 | 2 / 6 / 8 | L R C LFE Ls Rs Lb Rb |

Per build, the compressed suite covered 22 profiles at N−1, 8N+7, 16N and 16N+1 frames with N = sample rate / 1200. The 88 streams contained 946 AUs, 2,064 segments and 176 majors. All 528 slot descriptions were checked at their actual major, including copy flags, masks, labels, dialogue and mix levels. The parser checked identity assignments through M, EA/EB sync, CRC, end pointers, common clock stamps, block limits, inherited quantization, first-block FIR reset, final trim and absence of syntax issues.

* `thd-cli verify` passed on all 88 compressed streams with zero resyncs, skipped or trailing bytes, constraint issues, concealments and units over rate. The completed lossless intervals per substream were 0, 1, 1 and 2 respectively, totaling 192 comparisons. The 22 single-AU streams had only the expected warning per substream about no completed interval. Longer streams required verified decode. Source comparisons covered the final interval even when no subsequent restart carried its check.
* FFmpeg copied each stream to Matroska and extracted with `-c:a copy -bsf:a setts=pts=N:dts=N`. All 88 extracted payloads matched byte for byte and by SHA-256. On each of the three inputs, both decoders matched source length, samples and SHA-256 for all three presentations at native depth and signed 32-bit little-endian with low eight bits zero. That gives 1,584 paired comparisons per build. All 132 standalone CLI suffix decodes from AU 8 of the 16-AU streams matched at both widths.
* FFmpeg used stereo selection for slot 2, side 5.1 selection for six-channel middle slots and full decoding for the remaining outputs. Back 5.1's 3.1 comparison projected lanes 0–3 of the full FFmpeg output. Full 7.1 used permutation 0,1,2,3,6,7,4,5. Separate 24-bit extensible WAV tests for 0x63F and 0x03F passed through PcmReader, encoding, CLI raw and seekable WAV decode, and WAV reread. Channel-specific impulses and masks matched.
* The parser counted 390 / 468 / 468 active lifting primitives and 2,728 / 3,338 / 428 active FIR channel-blocks on streams 0 / 1 / 2. There were 198 two-block EB segments and none with more than two blocks. Each 16-AU profile with EB exercised a split.

## Rate limits and failures

The input and output clocks stay N samples apart. Each major is patched at finish with the maximum `ceil(128 × AU bytes / N)` over AUs with a following arrival and a new major CRC. For a lone AU the declaration uses the ordinary literal major ceiling capped at the legal field maximum. The actual size guard also checks the last AU. Multi-stream bytes stay in memory until success, so memory usage grows with encoded length. A failure preserves the caller's vector and exposes the zero-based AU index, bytes and required peak. Supported literal profiles cannot reach the 8,190-byte syntax guard. The tighter fixed-spacing limit is 1,875 bytes.

All 17 admissible 16-AU literal streams passed parsing and CLI verification. The other five returned `RateLimit` on AU 0 (96 kHz 7.1 at 24 bits and both 192 kHz six-channel layouts at both depths). Eight silent AUs followed by seeded full-range 192 kHz side 5.1 24-bit noise returned `RateLimit` at AU 8 in compressed mode. The original destination byte remained intact after push and finish. Unsupported 192 kHz 7.1 at both depths, inconsistent channel counts, invalid layout, rate and depth failed before consuming input.

## Profile measurements

The table uses the 16-AU impulse, correlated tone, ramp and silence fixture. Ratio is E3 bytes as a percentage of raw input. The rate column converts the declared peak field to Mbit/s. FFmpeg's experimental TrueHD encoder advertised stereo and side 5.1 among the requested layouts. All 12 reference encodes decoded back to the input. Dashes indicate unsupported encoder layouts.

| Layout | kHz | Bits | Raw B | E3 B | E3/raw | Peak field | Mbit/s | FFmpeg B |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| stereo | 48 | 16 | 2560 | 538 | 21.0% | 288 | 0.864 | 1446 |
| stereo | 48 | 24 | 3840 | 798 | 20.8% | 384 | 1.152 | 2658 |
| stereo | 96 | 16 | 5120 | 660 | 12.9% | 144 | 0.864 | 2728 |
| stereo | 96 | 24 | 7680 | 1166 | 15.2% | 256 | 1.536 | 5106 |
| stereo | 192 | 16 | 10240 | 1066 | 10.4% | 178 | 2.136 | 5414 |
| stereo | 192 | 24 | 15360 | 2072 | 13.5% | 312 | 3.744 | 10482 |
| 5.1(side) | 48 | 16 | 7680 | 1560 | 20.3% | 1024 | 3.072 | 4302 |
| 5.1(side) | 48 | 24 | 11520 | 2828 | 24.5% | 1677 | 5.031 | 8008 |
| 5.1(side) | 96 | 16 | 15360 | 2286 | 14.9% | 672 | 4.032 | 8264 |
| 5.1(side) | 96 | 24 | 23040 | 4710 | 20.4% | 1248 | 7.488 | 15630 |
| 5.1(side) | 192 | 16 | 30720 | 4118 | 13.4% | 698 | 8.376 | 17006 |
| 5.1(side) | 192 | 24 | 46080 | 9090 | 19.7% | 1357 | 16.284 | 32092 |
| 5.1 back | 48 | 16 | 7680 | 1742 | 22.7% | 1050 | 3.150 | — |
| 5.1 back | 48 | 24 | 11520 | 3040 | 26.4% | 1716 | 5.148 | — |
| 5.1 back | 96 | 16 | 15360 | 2508 | 16.3% | 692 | 4.152 | — |
| 5.1 back | 96 | 24 | 23040 | 5002 | 21.7% | 1264 | 7.584 | — |
| 5.1 back | 192 | 16 | 30720 | 4474 | 14.6% | 717 | 8.604 | — |
| 5.1 back | 192 | 24 | 46080 | 9552 | 20.7% | 1367 | 16.404 | — |
| 7.1 | 48 | 16 | 10240 | 2178 | 21.3% | 1408 | 4.224 | — |
| 7.1 | 48 | 24 | 15360 | 3984 | 25.9% | 2343 | 7.029 | — |
| 7.1 | 96 | 16 | 20480 | 3318 | 16.2% | 1044 | 6.264 | — |
| 7.1 | 96 | 24 | 30720 | 6792 | 22.1% | 1879 | 11.274 | — |

## Build and binary checks

Ran `cmake -S . -B <tree>`, `cmake --build <tree> -j 6` and `ctest --test-dir <tree> -j 4 --output-on-failure` in both trees. Counts come from the completed CTest logs, including the required-output match for `c_example`.

| Tree | Configuration | Passed | Failed | Skipped | encoder_profiles time |
| --- | --- | ---: | ---: | ---: | ---: |
| `build` | RelWithDebInfo | 26 | 0 | 0 | 158.21 s |
| `build/mingw-debug-ubsan` | Debug, UBSan trap mode | 26 | 0 | 0 | 171.52 s |

No UBSan traps occurred. E1 literal, PCM reader and E2 compression tests all passed. A separate compilation of the four changed encoder translation units and all three encoder test sources with the generated flags and `-Werror` passed without warnings in each configuration.

### objdump -p

All four images reported `file format pei-x86-64` and imported only `KERNEL32.dll` and UCRT API sets. Common `api-ms-win-crt-*-l1-1-0.dll` imports were convert, environment, heap, locale, private, runtime, stdio, string and utility.

| Image | DLL imports | Additional UCRT sets | Decoder exports |
| --- | ---: | --- | ---: |
| Both thd-cli.exe builds | 13 each | filesystem, math, time | 0 |
| RelWithDebInfo libthd.dll | 10 | none | 14 |
| Debug libthd.dll | 11 | filesystem | 14 |

Both DLLs reported `Export Address Table 0000000e`. The sets of names matched the declarations in `include/thd/thd.h` at `46db49f` exactly.

```text
thd_decoder_channel_label
thd_decoder_create
thd_decoder_destroy
thd_decoder_finish
thd_decoder_get_report
thd_decoder_next
thd_decoder_options_init
thd_decoder_push
thd_frame_init
thd_report_init
thd_report_init_sized
thd_status_string
thd_version
thd_version_string
```
