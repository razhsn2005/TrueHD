# Day 08b — Sequential Matroska TrueHD input

## Baseline

HEAD was `36ed92c` (final lossless interval), preceded by `066c6a5`, `e34a0ad`, `e5ad424`, `75b2087`.
The working tree already contained these changes before Day 08b.

```
 M docs/CLI.md
 M docs/C_API.md
 M docs/DECODING.md
 M include/thd/thd.h
 M src/capi/thd_capi.cpp
 M src/core/decoder.cpp
 M src/core/decoder.hpp
 M src/core/presentation.cpp
 M src/core/presentation.hpp
 M tests/CMakeLists.txt
 M tests/test_decoder.cpp
 M tests/test_ffmpeg_diff.cpp
 M tools/cli/main.cpp
?? docs/reports/day06_audit.md
?? docs/reports/day07a.md
?? docs/reports/day07b_abi.md
?? docs/reports/day07b_decoder.md
?? docs/reports/day08a_profiles.md
?? tests/cli_pipe.hpp
?? tests/cli_test.hpp
?? tests/test_capi_dll.c
?? tests/test_cli_pipes.cpp
?? tests/test_profiles.cpp
```

Read-only ffprobe inventory found no MKA files. Both MKVs under `_refs/vectors/samples` have H.264 at stream 0 and TrueHD at stream 1 (Matroska TrackNumber 2). FF7 has six channels and Eva has seven.

## Implementation and limits

- `CMakeLists.txt:103–108` builds a private static library for the CLI and tests. `src/container/matroska_demux.hpp:9,16` defines track metadata and a push/finish interface with caller-owned elementary output. It has no core or external library dependencies.
- `src/container/matroska_demux.cpp:27,70,81,108,189,247,316` covers lacing, Segment-level boundaries, closing masters, element dispatch, value decoding, incremental reads and EOF. The reader implements the sequential subset of [RFC 9559](https://www.rfc-editor.org/rfc/rfc9559.html#section-10.3). It tracks absolute parent ends, accepts Matroska IDs of 1–4 bytes with maximum 4, and accepts size widths through the declared maximum of 1–8. Only Segment and Cluster may use unknown sizes. A recognized Segment child ends an unknown Cluster. EOF requires a complete element boundary and no unfinished sized parent. A second Segment or any trailing byte after a sized Segment fails.
- Limits on declared payloads are 64 KiB for EBML, 1 MiB for Info, 16 MiB for Tracks and 16 MiB per selected block. Parsed strings have a 256-byte limit and numbers an 8-byte limit. The reader consumes skipped payloads directly from input chunks, retaining only the track VINT for unselected blocks. It checks every selected lace before appending contiguous audio. Unrecognized elements with known lengths, CRCs, indexes, attachments, BlockGroup siblings and CodecPrivate are skipped. CRC values and unselected lace contents are not validated. TimestampScale is parsed, while timing and gap handling remain elementary-stream driven.
- `tools/cli/main.cpp:49,82,143,261,370,475,650,847,943,964,987–1032` and `docs/CLI.md:17–28` cover common options and input. A four-byte probe is replayed without seeking, followed by 64 KiB reads. Default selection uses the first enabled A_TRUEHD audio track. Explicit positive decimal TrackNumber can select disabled audio. Selected ContentEncodings fail. Track diagnostics use stderr, with zero for absent audio fields. Elementary input with --track returns 2. Container errors return 3 for decode or 1 for reports. The Windows alias and format guards remain at `tools/cli/main.cpp:571,591,756,782`.
- `tests/CMakeLists.txt:3,15,23–26` registers the new suites. Test remuxes and synthetic streams use unique OS temporary directories with scoped cleanup.

## Tests

| Synthetic suite in tests/test_mka.cpp | Coverage | Result |
|---|---|---|
| :57 | Whole, 1-byte and 7-byte feeds, sized and unknown masters, consecutive Clusters, none, Xiph with two 255 bytes, fixed and signed EBML +2/−2/0 | Pass |
| :68 | Multiple tracks, explicit 200, disabled track, encodings, BlockGroup siblings, SimpleBlock, Void, CRC and unknown elements | Pass |
| :85 | TimestampScale, Audio, CodecPrivate, declared widths, zero TrackNumber | Pass |
| :104 | WebM, missing audio, early Cluster, short headers/blocks, lace count and size errors, parent overruns, trailing bytes and oversized declarations | Pass |

`tests/test_mka_diff.cpp:20,44,74,107` compares raw stdout with both the elementary CLI and FFmpeg decoding the container. The three columns below are exact s32le byte counts. The existing cli_pipes FFmpeg speaker permutations apply to best8 for Atmos and Eva. The 6 and 2 requests use FFmpeg 5.1(side) and stereo downmix options.

| Source / container | best8 | 6 | 2 | Container CLI exit |
|---|---:|---:|---:|---:|
| atmos.thd → MKA | 163840 | 122880 | 40960 | 0 |
| truehd_5.1.raw → MKA | 3273600 | 3273600 | 1091200 | 0 |
| ticket-1726-monocut.thd → MKA | 128800 | 128800 | 257600 | 0 |
| spdifenc-branch-padding.thd → MKA | 12800 | 12800 | 12800 | 10 |
| samples/ff7.thd → MKA | 18630720 | 18630720 | 6210240 | 0 |
| samples/eva.thd → MKA | 31788960 | 27247680 | 9082560 | 0 |
| samples/vc1.thd → MKA | 5972160 | 5972160 | 1990720 | 0 |
| samples/ff7.mkv | 18630720 | 18630720 | 6210240 | 10 |
| samples/eva.mkv | 31788960 | 27247680 | 9082560 | 10 |

All 21 remux and 6 original MKV comparisons matched. FF7 and Eva skipped 2358 and 9666 bytes respectively before sync, with no resyncs or truncated tails. The padding fixture retains its elementary warning. The raw and monocut fixtures return 10 as elementary inputs and 0 after remux. The alias test returned 4 and preserved the entire temporary MKA.

| 5.1(side) input | --bits 16 | --bits 24 | --bits 32 |
|---|---|---|---|
| 48, 96, 192 kHz × 16-bit | Exact, exit 0 | Exact | Exact |
| 48, 96, 192 kHz × 24-bit | Refused, exit 7 | Exact | Exact |

All 15 successful profile outputs matched both references. Native width also matched the generated PCM.

| atmos.thd stdin case | decode best8 | info / verify / inspect / scan |
|---|---|---|
| Direct FFmpeg copy mux into CLI, unknown Segment and sized Cluster | 163840 bytes exact | All four stdout matches, exit 0 |
| Same mux with Cluster size VINT changed to unknown, Segment still unknown | 163840 bytes exact | All four stdout matches, exit 0 |

The installed FFmpeg emitted an 8-byte unknown Segment size and a 3-byte Cluster size of 33169. The second test preserves VINT width and feeds the modified stream through a binary stdin pipe.

## Build and binary checks

Ran `cmake --build <tree>` and `ctest --test-dir <tree> -j 4 --output-on-failure` in each existing tree. The 19 baseline suites and both new suites passed with zero compiler warnings, failures, skips or UBSan traps.

| Tree | CTest | Seconds | Verified intervals | Existing cli_pipes | MKA / MKV exact |
|---|---:|---:|---:|---:|---:|
| build (RelWithDebInfo) | 21/21 | 135.64 | 3623 | 21/21 | 21/21 and 6/6 |
| build/mingw-debug-ubsan (Debug, trap enabled) | 21/21 | 238.47 | 3623 | 21/21 | 21/21 and 6/6 |

`objdump -p` identified all four binaries as pei-x86-64. All imports were KERNEL32.dll and api-ms-win-crt-*-l1-1-0.dll. There were no FFmpeg, libav, Matroska, EBML or MinGW runtime DLL imports.

| Binary | RelWithDebInfo imported DLLs | Debug imported DLLs | Named exports per tree |
|---|---:|---:|---:|
| thd-cli.exe | 13 | 13 | 0 |
| libthd.dll | 10 | 11 | 14 |

Both DLLs retained the same exports in ordinal order.

```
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

Before and after snapshots of paths, modification timestamps and raw Git blob hashes matched for 93 files across include/thd, src/capi, src/core, src/pcm, examples, _refs/vectors, tests/tmp, _out and prior reports. No commit or push.

## Remaining gaps

Real 5.1 back, 96 kHz 7.1 and 48 kHz/16-bit 7.1 vectors, full-precision 24-bit 7.1 and long-duration files beyond 4 GiB remain unverified. Seeking, muxing and Atmos/OAMD processing remain outside this reader.
