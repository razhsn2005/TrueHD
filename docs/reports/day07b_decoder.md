# Day 07b-2 — Short segments and presentation dependencies

## Baseline

HEAD was 36ed92c. The preceding commits were 066c6a5, e34a0ad, e5ad424
and 75b2087. The initial working tree already had changes to docs/CLI.md,
docs/C_API.md, include/thd/thd.h, src/capi/thd_capi.cpp, tests/CMakeLists.txt,
tests/test_ffmpeg_diff.cpp and tools/cli/main.cpp. Untracked files were
docs/reports/{day06_audit,day07a,day07b_abi}.md, tests/cli_test.hpp,
tests/test_capi_dll.c and tests/test_cli_pipes.cpp.

A short segment can finish with SamplesMismatch and parsed=true
(src/core/mlp_syntax.cpp:560-583). Only produced rows were refreshed, but
the frame copy used nominal length less trim. Concealment also required
every stream through the top, even for sparse masks such as 0x2
(src/core/presentation.cpp:175). A parse failure invalidated only that
stream's check in src/core/parser.cpp:87-92.

## Changes

- src/core/decoder.hpp:162 and src/core/decoder.cpp:32-53 record lower
  dependencies from the signalled mask. The top itself is always required.
  A zero mask conservatively requires all lower streams. A copy cannot
  impose additional dependencies on its source.
- src/core/decoder.cpp:105-131 propagates failures, available rows and
  check validity in substream order, including chained dependencies.
  Missing output rows are cleared. A shortfall after trim invalidates
  the open interval. The restart's saved previous interval remains intact.
- src/core/decoder.cpp:162-188 handles any additional copy requirements
  and copies only available rows into zero-initialized PCM. Both next_unit()
  and next() use this path. Missing rows count as concealment within the
  existing unit and add no timeline gap.
- docs/DECODING.md:76-77 distinguishes full and partial concealment.

## Regression tests

tests/test_decoder.cpp:6-7,49-113 builds two-substream access units with
known samples and restart checks. The new decoder cases cover

- Lines 115-143 — a full nonzero unit, 16 of 40 rows, then recovery.
  Both APIs preserve 16 rows and silence 24. The following restart records
  two unverifiable intervals and no false mismatch.
- Lines 145-167 — a failed stream 0 leaves independent stream 1 audible
  and verifiable. A dependent stream 1 is concealed and its interval
  becomes unverifiable. Failure of the top itself always mutes the frame.
- Lines 169-177 — a stricter copy mask conceals only the copy when its
  additional dependency fails.

## Read-only PCM range finding

src/core/mlp_dsp.cpp:154-165 stores the shifted int32_t directly. The
0xFFFFFF mask applies only to the XOR accumulator. src/core/decoder.cpp:182-184
copies the value without enforcing signed 24-bit bounds. Neither path
rejects nor clamps out-of-range samples. DSP math and protected-block
CRC handling were unchanged.

## Verification

Both existing trees rebuilt with `cmake --build <tree>` and ran
`ctest --test-dir <tree> -j 4 --output-on-failure` on x86_64-w64-mingw32.

| Tree | Passed | Compiler warnings | Skips | Traps | Verified intervals | Exact FFmpeg raw matches |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| build | 18/18 | 0 | 0 | 0 | 3,623 | 21/21 |
| build/mingw-debug-ubsan | 18/18 | 0 | 0 | 0 | 3,623 | 21/21 |

All suites passed in both trees. These were bits, crc, access_unit,
vectors, ffprobe_diff, ffmpeg_diff, ffmpeg_containers, cli_pipes, cli_io,
mlp_syntax, parser, decoder, capi, pcm, timeline, capi_c17, capi_dll and
c_example. The raw comparisons covered seven vectors and three requests
each. The DLL client's legacy guard had zero changed bytes.

## Deferred to Day 08

Expand coverage for 48/96/192 kHz, 16/24-bit audio, 5.1 back versus
5.1(side), and .mka demuxing. Signed 24-bit range enforcement remains open.
