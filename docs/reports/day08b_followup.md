# Day 08b follow-up

Baseline `375b498` had a clean working tree. Both existing trees use GCC targeting `x86_64-w64-mingw32`.

## Cluster boundaries

- `src/container/matroska_demux.cpp:70–72` already identifies all eight Segment children that close an unknown-size Cluster. They are SeekHead (0x114D9B74), Info (0x1549A966), Cluster (0x1F43B675), Tracks (0x1654AE6B), Cues (0x1C53BB6B), Attachments (0x1941A469), Chapters (0x1043A770) and Tags (0x1254C367).
- At lines 109–111, added Segment (0x18538067) and EBML (0x1A45DFA3) to the Cluster close condition. Both already failed dispatch. The stack now drops the unknown-size Cluster before the existing second-header or multiple-Segment errors at lines 128–132.
- Lines 114–115 already reject an unknown ID with unknown size in either parent as `illegal unknown element size` when its header completes.
- In RFC 9559 Matroska, EBML IDs encode no level bit. Without a schema, a custom four-byte ID could belong to the Segment or the open Cluster. The demuxer keeps the Cluster open and skips exactly the declared payload within the parent limit.

## Selection and tests

`docs/CLI.md:23–28` now spells out first-enabled selection (`TrackType == 2`, `CodecID == "A_TRUEHD"`, `FlagEnabled != 0`, default 1). Explicit `--track <num>` uses a positive decimal Matroska TrackNumber, permits `FlagEnabled == 0`, fails for missing or non-TrueHD audio selections, and returns usage exit 2 for elementary input, including auto-detection.

- `tests/test_mka.cpp:68` checks zero emitted bytes with no Cluster and with a Timestamp-only Cluster. Both Segment sizes and both Cluster sizes run with whole-file, one-byte and seven-byte feeds.
- `tests/test_mka.cpp:78` checks a sized custom element containing a decoy block before EOF, another block in the same Cluster, or a second Cluster. It also covers unknown-size custom elements under both parents and rejection of a second Segment or EBML header.

Both CLIs ran against temporary inputs under `build` without FFmpeg. No crashes or Matroska errors occurred. The selected track had no access units or TrueHD major sync. No CLI change was needed.

| Input | info | verify | decode to WAV |
|---|---:|---:|---:|
| A_TRUEHD, no Cluster | 1 | 1 | 5 |
| A_TRUEHD, Timestamp-only Cluster | 1 | 1 | 5 |
| Empty elementary .thd | 1 | 1 | 5 |

## Verification

Ran `cmake --build <tree>` and `ctest --test-dir <tree> -j 4 --output-on-failure`.

| Tree | Passed | Seconds | Compiler warnings | Failures | Skips | UBSan traps |
|---|---:|---:|---:|---:|---:|---:|
| `build` | 21/21 | 135.69 | 0 | 0 | 0 | 0 |
| `build/mingw-debug-ubsan` | 21/21 | 227.79 | 0 | 0 | 0 | 0 |

`objdump -p` showed only `KERNEL32.dll` and 12 `api-ms-win-crt-*-l1-1-0.dll` imports for each `thd-cli.exe`. Both unchanged `libthd.dll` binaries retain 14 exports.
