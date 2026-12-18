# Gate E1 · Literal stereo encoder and PCM input

Branch `feat/encoder`, base `v0.5.1` (`36bcc4c`). Tested on Windows 11 x64 with MinGW-w64 GCC 16.2.0 (`x86_64-w64-mingw32`), C17/C++20, CMake 4.4.4 and FFmpeg N-126207-g21bbd98e7b-20260818.

## Deliverables

- `src/enc/encoder.{hpp,cpp}` accepts interleaved L/R signed integers at 24-bit scale. The configuration admits 48 kHz stereo at 16 or 24 bits. Each push validates the complete batch before consuming it. It appends complete elementary AUs to the caller's byte vector and holds the last AU for `finish()`. Empty input returns `Empty` and produces zero bytes.
- `src/enc/bitstream.{hpp,cpp}` packs one literal EA substream using core bit I/O, format packing and CRC routines. `libthd_enc.a` contains `bitstream.cpp.obj` and `encoder.cpp.obj`. Its private CMake dependency on `thd_core` supplies `thd_crc` transitively.
- `src/pcm/pcm_reader.{hpp,cpp}` joins `thd_pcm`. The reader borrows a seekable binary FILE, uses 64-bit file positions, checks sizes against remaining bounds before addition and reads whole frames through an 8192-byte buffer. A read error invalidates the handle for subsequent reads. The caller retains ownership.
- `CMakeLists.txt` and `tests/CMakeLists.txt` add the archive, reader, and two test suites. Windows BCrypt supplies SHA-256 in the test executable only. The decoder DLL and CLI retain their existing target dependencies.

## Wire checks

One 40-frame block per AU, major every eight AUs. A major carries a 28-byte FBA header, stereo assignment `0x00008001`, flags `0x8000`, substream info `0x14` and a 125-bit restart CRC input beginning at segment bit 2. The restart receives the folded XOR of the preceding interval's 24-bit samples. The first value is zero. Output advances by 40 samples per AU with a one-AU input lead, both modulo 65536.

| Depth | q | Audio bytes | Peak field | Major bytes / directory | Minor bytes / directory | Final major / minor bytes |
| --- | --- | --- | --- | --- | --- | --- |
| 16 | 8 explicit | 160 | 692 | 216 / `205B` | 170 / `6052` | 220 / 174 |
| 24 | 0 inherited | 240 | 948 | 296 / `2083` | 250 / `607A` | 300 / 254 |

For K = ceil(frames / 40), the tests check `K*(audio+10) + 46*ceil(K/8) + 4` bytes. The final directory pointer grows by two words. The terminator follows 16-bit alignment and precedes segment parity and CRC. It carries the exact number of added zero frames or the fixed `0x1234` suffix. A 400-frame stream occupies 1796 bytes at 16 bits and 2596 bytes at 24 bits.

## Test evidence per build

`tests/test_encoder.cpp` crosses two depths with silence, impulses, signed extrema, alternating signs and seeded random samples at 1, 39, 40, 41, 320, 321, 360 and 400 frames. These 80 streams contain 410 AUs and 110 major offsets. Additional checks cover unsupported configurations, malformed batches, lost precision, empty input and repeated finish.

- All 80 streams passed `thd-cli verify` with zero resyncs, skipped or trailing bytes, concealment, parser issues and rate violations. All 30 streams with K > 8 passed one complete interval each with zero warnings. The other 50 emitted exactly the CLI's expected warning about the absence of a complete restart interval. Only `decode` enforces `--require-verified`. The tests pass the flag to both commands for K > 8 and check the interval count explicitly.
- At native width and s32le, 160 CLI/FFmpeg comparisons checked source bytes and SHA-256 equality using the forced TrueHD demuxer. The s32le comparison includes every low byte. CLI decoding from all 110 major offsets at both widths recovered the exact corresponding suffixes, including the unverified tail.
- FFmpeg stream copy produced 80 Matroska streams in memory. CLI demux and decode matched the source at both widths. Extraction recovered all 80 elementary streams byte-for-byte and by SHA-256. The extraction command used `-bsf:a setts=pts=N:dts=N` to assign distinct packet timestamps.
- A separate 65,701-frame random 24-bit case crossed the clock wrap. It checked 1643 AUs and reconstructed all 206 restart intervals separately using fresh core decoders.

`tests/test_pcm_reader.cpp` covers PCM tag 1, extensible PCM, RF64 with a sentinel JUNK table entry, W64, odd and even unknown chunks, all three raw widths, and 7.1 mask permutation. Rejection cases cover truncated or overflowing lengths, missing or conflicting speaker masks, incomplete frames, float, invalid GUIDs, alignment, rate, valid precision and nonzero unused bits. A 3073-frame WAV at each depth crossed both the internal read buffer and the caller's batch boundary. The encoded bytes matched direct input.

## Builds and ABI

For each existing tree, ran `cmake -S . -B <tree>`, `cmake --build <tree> -j 6` and `ctest --test-dir <tree> -j 4 --output-on-failure`. After extending the test cases, rebuilt and reran both affected suites.

| Tree | Configuration | Full CTest | Final encoder and reader rerun |
| --- | --- | --- | --- |
| `build` | RelWithDebInfo | 24/24 in 179.24 s | 2/2 |
| `build/mingw-debug-ubsan` | Debug, undefined behavior trap mode | 24/24 in 269.97 s | 2/2 |

Both builds completed with zero compiler warnings, failed tests, skips or sanitizer traps.

### objdump -p

All four images report `file format pei-x86-64`. Each imports `KERNEL32.dll` and the indicated UCRT API sets. The common UCRT imports have the form `api-ms-win-crt-<name>-l1-1-0.dll` for convert, environment, heap, locale, private, runtime, stdio, string and utility.

| Image | DLL imports | Additional UCRT sets | thd_* exports |
| --- | ---: | --- | ---: |
| RelWithDebInfo thd-cli.exe | 13 | filesystem, math, time | 0 |
| Debug thd-cli.exe | 13 | filesystem, math, time | 0 |
| RelWithDebInfo libthd.dll | 10 | none | 14 |
| Debug libthd.dll | 11 | filesystem | 14 |

Both DLLs report `Export Address Table 0000000e` and `[Name Pointer/Ordinal] Table 0000000e`. The following names match the 14 public declarations at `36bcc4c` exactly, in DLL ordinal order.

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
