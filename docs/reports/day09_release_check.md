# Day 09 release check

2026-12-17 · Windows x64 · GCC x86_64-w64-mingw32 · C17 / C++20

Baseline `3d59a78` (Day 08b follow-up), initially clean. No changes to the
public header, C API implementation, core, examples, demuxer or CLI.
The before/after inventory of file paths, lengths and write times matched
for the protected trees including vectors, tests/tmp, _out and earlier reports.

## Clock wrap and sequential Matroska

The new Windows CTest `long_streams` uses FFmpeg to encode deterministic
24-bit 5.1(side) ramps, then remuxes with `-cluster_time_limit 100` to a
file and a pipe. The pipe has a verified unknown Segment size. Counts below
use AU headers and live Cluster signatures. The initial six full-width tones
at 192 kHz passed the 18 Mbit/s check but exceeded the encoder's declared
peak. The final fixture exercises bit 0 on one ramp and uses 16 significant
bits on the other five. Both peak checks pass without warnings.

| Hz | Seconds | Samples/ch | AUs | Clock wraps | Clusters | FIFO peak bytes | Compared intervals | s24le / s32le bytes |
|---|---:|---:|---:|---:|---:|---:|---:|---|
| 192000 | 2 | 384000 | 2400 | 6 | 25 | 648 | 298 | 6912000 / 9216000 |
| 96000 | 1.5 | 144000 | 1800 | 3 | 15 | 472 | 224 | 2592000 / 3456000 |

File and stdin verify returned 0 with identical reports. All eight raw
decodes exited 0 and matched FFmpeg byte-for-byte with zero resyncs,
gap fills, discontinuities or concealment. The 24-bit output also matched
the generated source through the final 2560 and 640 samples respectively,
which lack a subsequent restart check. Tests use scoped OS temp storage.

## PCM limits

Before the fix, two PCM tests failed. A huge frame count could wrap the
sample product, cumulative bytes could overflow, and a non-seekable WAV
accepted the first block beyond its representable limit.
`src/pcm/pcm_writer.cpp:300–311` now checks scratch capacity, cumulative
bytes, header and padding, and the non-seekable RIFF limit before touching
samples or the sink. At least two bytes per frame bound the frame counter.
`src/pcm/pcm_writer.hpp:93` clarifies TooLarge. The CLI maps this to exit 4
and checks write, finalization and fclose failures (`tools/cli/main.cpp:796–805,865–870`).
FileSink uses _fseeki64 on Windows and fseeko elsewhere (writer line 258).
No 32-bit long offset was found.

Seekable WAV intentionally replaces JUNK with ds64 on close (writer line
349). The pipe retains unknown-size sentinels and refuses overflow.
The 11 PCM cases include the exact 104-byte-header limit 0xFFFFFF9E
and adjacent values, virtual lengths 0xFFFFFFF8, 0xFFFFFFFF, 0x100000000,
0x100000018 and 0x600000006, odd padding and a sample count above 32 bits.
No multi-GB writes run in CTest.

### One-shot sparse probe

Get-PSDrive C initially omitted Free in the sandbox. DriveInfo on its root
reported 39,222,575,104 bytes free before probing, with a 12 GiB gate per
file. A temporary C++20 client linked the built PCM, core and CRC archives.
It marked each file sparse via FSCTL_SET_SPARSE, opened stereo 48 kHz
32-bit PCM, used FileSink::seek(header + 2^32), credited 2^32 virtual
data bytes, wrote three actual frames and finalized. Direct reads checked
the header and all 24 tail bytes. This exercises large offsets and sizes
without a sustained 4 GiB decode or disk throughput test.

| Request | File bytes | Header fields | ffprobe pcm_s32le duration_ts |
|---|---:|---|---:|
| RF64 | 4294967424 | ds64 RIFF 4294967416, data 4294967320, samples 536870915 | 536870915 |
| W64 | 4294967448 | RIFF 4294967448, fmt 64, data 4294967344 | 536870915 |
| WAV file | 4294967424 | RF64 promotion, identical ds64 fields | 536870915 |
| WAV non-seekable sink | header only | TooLarge on attempted append after virtual 4 GiB | n/a |

Both RF64 headers had 0xFFFFFFFF in both 32-bit size slots. Wave64 data
includes its 24-byte chunk header and excludes alignment padding. Each
file was removed immediately in cleanup and absence verified. Free space
after deletion was 39,222,566,912 bytes, within 8 KiB of the start.

## Install and standalone smoke

Baseline install produced an empty manifest. `CMakeLists.txt:111–124`
adds relative GNUInstallDirs destinations, including static dependencies
and conditional shared artifacts. No CMake config package existed.
`cmake --install build --prefix <temporary-prefix>` installed 14 files.

- `bin/` contains thd-cli.exe, thd_decode_example.exe and libthd.dll.
- `lib/` contains libthd.a, libthd_core.a, libthd_crc.a and libthd.dll.a.
- `include/thd/` contains thd.h.
- `share/doc/thd/` contains README.md, NOTICE and docs/{CLI,C_API,DECODING,ARCHITECTURE}.md.
  Source-tree links to other material require the repository.

All manifest entries stayed under the prefix. No new root entries or
Program Files/thd appeared. From staged bin with PATH limited to System32
and Windows, info returned 0 on both inputs.

| Input | Decode exit | 24-bit WAV | Samples/ch |
|---|---:|---|---:|
| atmos.thd | 0 | 123092 bytes, 8 channels | 5120 |
| samples/ff7.mkv, track 2 | 10 | 13973246 bytes, 6 channels | 776280 |

FF7 skipped 2358 bytes before sync as expected, with 2424 matching intervals
and no resyncs or gaps. Atmos has no complete restart interval. The installed
example, a freshly linked static C17 example and strict C17 DLL test against
the staged header/import library all exited 0. The legacy 168-byte guard
remained intact with the 184-byte current report. Temporary staging was removed.

## Final checks

Each tree ran `cmake --build <tree>` and `ctest --test-dir <tree> -j 4 --output-on-failure`.
Zero compiler warnings, failures, skips or UBSan traps.

| Tree | Passed | Seconds | Long test seconds | Independent intervals | cli_pipes | Remux MKA | Original MKV | Long PCM |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| build (RelWithDebInfo) | 22/22 | 108.53 | 1.82 | 3623 | 21/21 | 21/21 | 6/6 | 8/8 |
| build/mingw-debug-ubsan | 22/22 | 184.98 | 11.73 | 3623 | 21/21 | 21/21 | 6/6 | 8/8 |

`objdump -p` showed only KERNEL32.dll and UCRT API sets in all four binaries.
The two DLL export lists match the existing 14-symbol API including
thd_report_init and thd_report_init_sized.

| Build | Binary | Format | Third-party imports | thd_* exports |
|---|---|---|---:|---:|
| RelWithDebInfo | thd-cli.exe | pei-x86-64 | 0 | 0 |
| RelWithDebInfo | libthd.dll | pei-x86-64 | 0 | 14 |
| Debug UBSan | thd-cli.exe | pei-x86-64 | 0 | 0 |
| Debug UBSan | libthd.dll | pei-x86-64 | 0 | 14 |

## Documentation and remaining evidence

README now distinguishes layout targets from generated and independent
coverage. CLI, ARCHITECTURE, C_API and DECODING describe the current targets,
input selection, writer behavior, ABI and verification limits. BITSTREAM,
FEASIBILITY and the historical COMPLIANCE_MATRIX were reviewed and left
unchanged. The matrix's simulated-only large-file entry predates this probe.
NOTICE identifies knowledge sources and external FFmpeg validation. It lists
no unused runtime dependency. There is no FFmpeg or Matroska runtime linkage.
No standalone project license file was found. Confirm distribution terms
before public release.

The 13-file read-only inventory matched prior reports. No new vector was found.
Generated 5.1(side) passed all six rate/depth pairs. Targets extend to 7.1
at 48/96 kHz and 5.1 back or side at 192 kHz. Independent gaps in kHz/bits:

- 5.1 back at 48/16, 48/24, 96/16, 96/24, 192/16 and 192/24.
- 7.1 at 48/16, 96/16, 96/24 and full-precision 48/24 (Atmos exercises 20 bits).
- 5.1(side) at 48/24, 96/16, 96/24, 192/16 and 192/24.

Atmos/OAMD, 16-channel EC validation, FBB/DVD-Audio, encoding, DRC,
seeking/Cues and muxing remain outside scope. Protected-block CRC is
consumed without verification. Matroska CRC elements are skipped.

## Release suggestion

Use v0.5.1 to match thd_version() 0x000501. CMake project metadata still
says 0.1.0 and was outside the install-only change. Suggested commands
after review and staging, not executed:

```powershell
git commit -m "Harden PCM size handling, verify long streams and install release artifacts"; if ($LASTEXITCODE -eq 0) { git tag -a v0.5.1 -m "TrueHD decoder 0.5.1" }
```
