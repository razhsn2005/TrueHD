# Gate E4 timing and stress report

Tested on Windows x64 with MinGW-w64 GCC 16.2 and CMake 4.4.4. The starting point on `feat/encoder` was the completed E3 working tree over `46db49f`. The E3 report and both completed 26-test logs were present before E4.

## API and implementation

`Encoder(config, PacingOptions{})` opts into E4. Its defaults are cadence 8, the profile peak ceiling, and automatic selection between a constant one-AU lead and earliest feasible arrivals. A positive `max_peak` can lower the ceiling. `variable_pacing = true` forces scheduled arrivals. The original `Encoder(config)` keeps its publication timing, single-AU declarations and immediate E3 rate failures. This distinction lets callers choose whether a burst may borrow lead.

* `src/enc/pacer.{hpp,cpp}` uses 64-bit sample clocks and the complete serialized AU lengths. The scheduled output grid starts at 32,767. The scheduler takes the larger of the physical and configured peak spacing, using integer ceiling division. It evicts entries whose output is due, advances to the next release if the 120,000-byte FIFO would overflow, and requires both lead and adjacent arrival spacing in 1…32,767. The declaration is the highest rounded-up field over adjacent pairs. A lone AU uses the configured ceiling, which defaults to 6,000 / 3,000 / 1,500 at 48 / 96 / 192 kHz.
* `src/enc/encoder.{hpp,cpp}` stages PCM, sizes and serialized restart intervals privately. At finish it can retry a compressed interval with additional legal split positions and a literal alternative. A different interval encoding must produce identical lossless accumulators. The retry search is bounded to these candidates. Memory use grows with input duration because the PCM and encoded data are held in memory. No temporary files are required.
* `src/enc/bitstream.{hpp,cpp}` supports 8…128 AU major spacing. Each interval starts at a major, with local AU offsets obtained by summing the stored lengths. Only input timestamps, header/directory nibbles, major flags, peak and major CRC need patching. Restart output time stays at i × N modulo 65,536. Segment CRCs and parity remain unchanged.
* Before publication the core parser checks framing, every expected major, syntax, clocks, strict delay, FIFO occupancy and rate counters. The E4 destination receives bytes only after the whole stream passes. The original PCM is never modified. The CMake changes add the pacer to `libthd_enc.a` and register `tests/test_encoder_timing.cpp`. BCrypt remains a test dependency.

## Exact boundary and recovery checks

| Test | Observed result |
| --- | --- |
| 18,000,000 bit/s | 1,875 bytes fit 40 / 80 / 160 ticks. At 1,876 bytes the scheduled gaps were 41 / 81 / 161. |
| FIFO | Sixteen 7,500-byte AUs reached exactly 120,000 bytes. One more byte advanced the last arrival to output 0's release, leaving 112,501 bytes and 600 ticks of lead. |
| Strict deadline | At 48 kHz and peak 13, steps 16,384 and 16,463 reached output 2 exactly at tick 32,847. DeadlineMissed was returned. |
| Custom peak | 500 bytes at peak 1,000 required 64 ticks. At peak 1, 256 bytes would require 32,768 ticks and returned RateLimit. |
| Cadence and settings | Accepted 8, 13 and 128. Rejected 7, 129, peak 0 and peak 6,001 at 48 kHz. |
| Size guards | Synthetic AU 1 at 8,191 bytes returned TooLarge. At 120,001 bytes it returned FifoOverflow. Both identified deadline 32,847 and 50 queued bytes. Current profiles cannot reach the 8,190-byte syntax limit using literal coding. |
| Lossless recovery | At peak 1 a 296-byte initial AU could not fit. A 32+8 split reduced it to 252 bytes and the new schedule passed with 551 ticks of minimum lead. |

## Successful streams

The independent wire checker in the timing suite reads lengths, directory entries, nibble XOR, bitwise major CRC, restart timestamps and header fields directly. It unwraps arrivals and computes occupancy from prefix sums and the fixed output grid. It checks strict deadlines, declared peak and physical rate using cross-products.

The table shows actual serialized bytes, maximum AU and FIFO bytes, hexadecimal flags, declared/configured peak in sixteenths of a bit per sample, lead in ticks and input/output wrap counts. Burst length counts full-range seeded noise AUs after a 16-AU lead-in. The 48, 96 and 192 kHz long runs cover 3.0, 2.0 and 1.5 seconds respectively.

| Layout | kHz/bits | Cadence | AUs | Burst | Bytes | Max AU | Max FIFO | Flags | Peak/cap | Lead | Wraps I/O |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- | ---: | ---: | ---: |
| Stereo retry | 48/24 | 8 | 2 | 0 | 268 | 252 | 268 | 0000 | 1/1 | 551–32767 | 0/0 |
| Stereo literal | 48/16 | 8 | 1 | 0 | 220 | 220 | 220 | 8000 | 6000/6000 | 40–40 | 0/0 |
| Stereo capped | 48/24 | 8 | 25 | 0 | 6438 | 300 | 6438 | 0000 | 882/900 | 32764–32767 | 0/0 |
| 5.1 back | 48/16 | 128 | 3600 | 0 | 83532 | 150 | 150 | 8000 | 480/6000 | 40–40 | 3/2 |
| 7.1 | 96/24 | 128 | 2400 | 68 | 186568 | 1960 | 118982 | 0000 | 2995/3000 | 4859–32767 | 3/2 |
| 5.1(side) | 192/16 | 8 | 112 | 68 | 133402 | 2006 | 119094 | 0000 | 1493/1500 | 9712–32767 | 1/0 |
| 5.1 back | 192/24 | 8 | 112 | 58 | 170814 | 2988 | 119928 | 0000 | 1500/1500 | 5050–32767 | 1/0 |
| 5.1(side) | 192/24 | 8 | 1800 | 58 | 213142 | 2964 | 119582 | 0000 | 1500/1500 | 5054–32767 | 4/4 |
| 7.1 forced | 96/24 | 13 | 40 | 0 | 1336 | 166 | 1336 | 0000 | 266/1500 | 32767–32767 | 0/0 |

Both 192 kHz 24-bit bursts reached the legal field ceiling of 1,500. The back layout left 72 bytes of FIFO space. Forced variable mode on the sparse 7.1 sequence used the full lead throughout, with flag 15 clear as requested.

## Sustained noise rejection

All three compressed white-noise streams returned DeadlineMissed. The zero-based failing index identifies the missed arrival. The byte count belongs to that AU. Required bit rate describes the preceding transfer at the last strictly legal arrival. The queue was empty after eviction at the attempted arrival. Each failure preserved the two-byte destination sentinel and reported zero published units, including on a repeated finish.

| kHz / layout / depth | Input AUs | Failed AU | AU bytes | Attempted dt | Deadline | Queued bytes | Required bit/s |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 192 / 5.1(side) / 24 | 152 | 116 | 2896 | 248 | 51327 | 0 | 27458371 |
| 192 / 5.1 back / 16 | 1568 | 1456 | 2034 | 166 | 265727 | 0 | 18300074 |
| 96 / 7.1 / 24 | 1568 | 1456 | 2032 | 83 | 149247 | 0 | 18413038 |

## Oracles per build

* Nine successful streams, 8,092 AUs and 311 majors. `thd-cli verify` reported zero skipped or trailing bytes, resyncs, syntax issues, concealed units and rate violations. The suite checked 663 completed per-substream lossless intervals. Only the one- and two-AU streams lacked a complete interval. They produced the expected unverified-interval warning. All longer CLI decodes used `--require-verified`.
* Nine FFmpeg Matroska stream copies and extractions with `-bsf:a setts=pts=N:dts=N` preserved elementary bytes and SHA-256. Elementary, Matroska and extracted inputs each passed all three slots at native depth and s32le, totaling 162 paired CLI/FFmpeg comparisons against the source. The 3.1 comparison used lanes 0–3 of full back 5.1. Full 7.1 used permutation 0,1,2,3,6,7,4,5. All 42 standalone CLI checks starting at later majors passed.

## Build and ABI

Ran `cmake -S . -B <tree>`, `cmake --build <tree> -j 6` and `ctest --test-dir <tree> -j 4 --output-on-failure`. The two trees ran sequentially.

| Tree | Configuration | Passed | Failed | Skipped | Total time |
| --- | --- | ---: | ---: | ---: | ---: |
| `build` | RelWithDebInfo | 27 | 0 | 0 | 167.01 s |
| `build/mingw-debug-ubsan` | Debug UBSan trap | 27 | 0 | 0 | 779.44 s |

Both builds completed with zero compiler warnings and zero sanitizer traps. All E1–E3 suites passed. The timing measurements and rejection diagnostics matched across builds.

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
