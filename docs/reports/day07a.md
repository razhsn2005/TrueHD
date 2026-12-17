# Day 07a — CLI binary I/O and output safety

2026-12-17 · `D:\Apps\TrueHD` · master at `36ed92cd6eaac3ada0fb86a3675556344e2230f4`. Initial `git status --short` showed only `?? docs/reports/day06_audit.md`. Windows x64, GCC 16.2.0 MinGW-w64 x86_64-w64-mingw32, C17/C++20, CMake 4.4.4, validation FFmpeg N-126207-g21bbd98e7b-20260818.

## Reproduction before editing and repeat after rebuilding

Used the existing RelWithDebInfo CLI. Raw stdout was captured directly from Process.StandardOutput.BaseStream into MemoryStream, with stderr read separately. The destructive baseline probe targeted only a new GUID-named copy of the 622-byte padding vector in %TEMP%. Both disposable copies were removed in finally blocks.

| Command | Before | After |
|---|---|---|
| `cmd.exe /d /c "build\thd-cli.exe verify - < _refs\vectors\atmos.thd"` | Exit 1, `[FAIL] TrueHD (FBA) major sync found` | Exit 0, `VERIFY PASSED (structure); lossless_check UNVERIFIED for 4 substream(s)` |
| `./build/thd-cli.exe decode _refs/vectors/atmos.thd - --format raw --bits 32 --presentation best8` | Exit 0, 164398 bytes, 558 extra | Exit 0, 163840 bytes, exact |
| `./build/thd-cli.exe decode $file $file` | Exit 11, input replaced with 9796-byte WAV, SHA-256 changed | Exit 4, 622 bytes, SHA-256 unchanged |

## Changes and limits

- `tools/cli/main.cpp:938–951` checks Windows binary mode on stdin for `-` and stdout for decode to `-`. Conversion failures return input/output errors. Decode reporting stays on stderr (830–889).
- `tools/cli/main.cpp:77–124,207–217,316–336` feeds parser and decoder from one 64 KiB read loop. Both must drain to NeedMoreData during input and EndOfStream after finish. Read errors, missing major sync and empty reconstruction cannot produce successful info/verify. Inspect already used one parser pass (421–423). Scan already used one splitter pass (892–934), now with a read error check. Both receive binary stdin.
- `tools/cli/main.cpp:517–563,698–719` checks weakly canonical paths, Windows case and equivalent existing files. Windows opens existing output without truncation, compares actual disk file identities (also for redirected stdin), then resizes. Creation uses exclusive wbx. Existing destinations therefore require read/write access. Errors fail closed. Both single and all-presentation output use the guard.
- `tools/cli/main.cpp:565–573,672–674,725–732,788–827` freezes sample rate, count and ordered decoder labels, checks input errors, finalizes opened writers, and checks flush and file close even when writer initialization failed. Files are left in place on error. Non-alias destinations may be overwritten at first frame and can be empty, header-only or partial. No deletion or rollback. See `docs/CLI.md:14–18,52–56,104–106`. No injected disk-full, flush or close failures.
- `tests/CMakeLists.txt:15–28` separates ffprobe_diff, ffmpeg_diff, ffmpeg_containers, cli_pipes and cli_io. `tests/test_ffmpeg_diff.cpp:42–54,63–126,159–169,178–252,255–300` checks reads, missing fixtures, exact counts, stable frame shape, EOS, full byte lengths, CLI status and successful layout probes. `tests/cli_test.hpp:12–46` centralizes warning exits and owns fresh per-run temp directories with cleanup. No fixed test output path.
- `tests/test_cli_pipes.cpp:48–94,96–172` launches real child processes with CreateProcessA, anonymous Win32 pipes and concurrent stdin feeding. No shell, text decoding, newline repair, trimming, tolerance or hash comparison for PCM. Checks both byte lengths against constants, full array equality, exit codes and 21 comparisons. `tests/test_cli_pipes.cpp:174–258` tests reports, empty input, two synthetic header changes and alias refusal.

## Build and test evidence

Commands from repository root. Both existing configured trees retained their caches. No mingw-release tree created. An initial 16-entry run passed in both trees before separating ffprobe_diff and adding the same-count change regression. Results below are for the final **17-entry** configuration.

| Command | Exit | Result |
|---|---:|---|
| `cmake --build build` | 0 | RelWithDebInfo, no compiler warnings |
| `cmake --build build/mingw-debug-ubsan` | 0 | Debug, no compiler warnings |
| `ctest --test-dir build -j 4 --output-on-failure` | 0 | 17 passed, 0 failed, 0 skipped, 9.73 s |
| `ctest --test-dir build/mingw-debug-ubsan -j 4 --output-on-failure` | 0 | 17 passed, 0 failed, 0 skipped, 79.93 s, no trap |

Both builds use -Wall -Wextra and project warnings. Debug CLI and test flags include `-fsanitize=undefined -fsanitize-trap=undefined`. Full builds include thd-cli, thd_decode_example, libthd.a and libthd.dll. Both Testing/Temporary/LastTest.log files show 69 registered cases passed in 15 thd_tests suites, zero case skips/failures, plus capi_c17 and c_example. Counts per suite are bits 7, crc 5, access_unit 8, vectors 5, ffprobe_diff 2, ffmpeg_diff 1, ffmpeg_containers 1, cli_pipes 1, cli_io 4, mlp_syntax 7, parser 5, decoder 6, capi 2, pcm 9 and timeline 6. Both decoder runs reported 3623 verified restart intervals.

Additional direct checks, all exits 0 (clients repeated outside CTest, excluded from totals).

```powershell
foreach($d in 'build','build/mingw-debug-ubsan'){& "./$d/tests/capi_header_c17.exe"; "header $LASTEXITCODE"; & "./$d/thd_decode_example.exe" _refs/vectors/atmos.thd best8; "example $LASTEXITCODE"; objdump -p "$d/thd-cli.exe" | Select-String 'file format|DLL Name:' | ForEach-Object {$_.Line}; "objdump $LASTEXITCODE"}; gcc -std=c17 -pedantic-errors -Wall -Wextra -Werror -Iinclude -fsyntax-only tests/capi_header_c17.c; "gcc $LASTEXITCODE"
```

Both C17 clients printed `C17 API checks passed`. Examples returned eight channels at 48000 Hz, 128 frames, 5120 samples, checksum 218578720. Strict C17 syntax check had no diagnostics.

## Raw binary differential results

Both final CTest logs yielded identical RAW rows. Commands executed by cli_pipes are `thd-cli.exe decode <path> - --format raw --bits 32 --presentation <request>` and `ffmpeg -v error -f truehd [downmix] -i <path> [pan] -f s32le -`. For best8 the reference used default decode and only reordered Atmos to 0,1,2,3,6,7,4,5 and Eva to 0,1,2,3,5,6,4 via pan. For 6 and 2 the input downmix options were 5.1(side) and stereo respectively. Exit 10 was required for the three known warnings, 0 elsewhere. **21/21 exact per build**.

| Vector under _refs/vectors | Request | CLI exit | CLI bytes | FFmpeg exit | FFmpeg bytes | Match |
|---|---|---:|---:|---:|---:|---|
| atmos.thd | best8 | 0 | 163840 | 0 | 163840 | exact |
| atmos.thd | 6 | 0 | 122880 | 0 | 122880 | exact |
| atmos.thd | 2 | 0 | 40960 | 0 | 40960 | exact |
| truehd_5.1.raw | best8 | 10 | 3273600 | 0 | 3273600 | exact |
| truehd_5.1.raw | 6 | 10 | 3273600 | 0 | 3273600 | exact |
| truehd_5.1.raw | 2 | 10 | 1091200 | 0 | 1091200 | exact |
| ticket-1726-monocut.thd | best8 | 10 | 128800 | 0 | 128800 | exact |
| ticket-1726-monocut.thd | 6 | 10 | 128800 | 0 | 128800 | exact |
| ticket-1726-monocut.thd | 2 | 10 | 257600 | 0 | 257600 | exact |
| spdifenc-branch-padding.thd | best8 | 10 | 12800 | 0 | 12800 | exact |
| spdifenc-branch-padding.thd | 6 | 10 | 12800 | 0 | 12800 | exact |
| spdifenc-branch-padding.thd | 2 | 10 | 12800 | 0 | 12800 | exact |
| samples/ff7.thd | best8 | 0 | 18630720 | 0 | 18630720 | exact |
| samples/ff7.thd | 6 | 0 | 18630720 | 0 | 18630720 | exact |
| samples/ff7.thd | 2 | 0 | 6210240 | 0 | 6210240 | exact |
| samples/eva.thd | best8 | 0 | 31788960 | 0 | 31788960 | exact |
| samples/eva.thd | 6 | 0 | 27247680 | 0 | 27247680 | exact |
| samples/eva.thd | 2 | 0 | 9082560 | 0 | 9082560 | exact |
| samples/vc1.thd | best8 | 0 | 5972160 | 0 | 5972160 | exact |
| samples/vc1.thd | 6 | 0 | 5972160 | 0 | 5972160 | exact |
| samples/vc1.thd | 2 | 0 | 1990720 | 0 | 1990720 | exact |

## Other checks

- Both builds, `decode - - --format raw --bits 32 --presentation best8` matched file-input CLI and FFmpeg. Atmos exit 0, 163840 bytes. truehd_5.1.raw exit 10, 3273600 bytes. Tests explicitly checked CR, LF and Ctrl-Z bytes occur in both encoded inputs and reference outputs.
- Both builds, `info -` and `verify -` matched filename invocations, exit 0. Info excludes the path line from comparison. Atmos showed 128 AUs, one major, 0/0 checks and four unverified substreams. The 5.1 vector showed 3410 AUs, 214 majors, 213/213 per stream and final 80 samples uncovered. Both commands exited 1 on empty stdin with no false pass.
- Both builds refused same path, uppercase filename, dot component and hardlink with exit 4. All copies remained byte-identical. No separate symlink test. In-memory concatenations changed either Lt/Rt to L/R or 48 to 44.1 kHz with recomputed major CRC. Both returned 6 and exactly 12800 bytes of pre-change audio.
- Per build, in-memory decoder comparisons showed 21 zero-mismatch rows. FFprobe counts and channel checks covered four FATE files. All 21 temporary default WAV/W64/RF64 files yielded identical s32le and matching layouts against independent FFmpeg decode. Temp directories cleaned up.
- Extra RelWithDebInfo probes (outside full-run totals) used the following one-line sequence. Scan and inspect matched file input at 129 and 649 lines respectively, exit 0 each way. The intentionally unavailable FFmpeg probe produced one skip and exit 77.

```powershell
foreach($mode in 'scan','inspect'){$file=& ./build/thd-cli.exe $mode _refs/vectors/atmos.thd; $a=$LASTEXITCODE; $pipe=cmd.exe /d /c "build\thd-cli.exe $mode - < _refs\vectors\atmos.thd"; "$mode $a $LASTEXITCODE $($pipe.Count) lines match $(($pipe -join '`n') -ceq ($file -join '`n'))"}; $env:THD_FFMPEG='thd-nonexistent-ffmpeg.exe'; ./build/tests/thd_tests.exe cli_pipes; "unavailable ffmpeg exit $LASTEXITCODE"
```

Decode exit mapping remains 0 clean, 2 usage, 3 input, 4 output, 5 no stream, 6 presentation/format, 7 depth loss, 10 warning, 11 concealment, 12 lossless failure, 13 required comparison unavailable (`tools/cli/main.cpp:501–513,875–889`). Additional release probes below used `./build/thd-cli.exe decode` followed by the listed arguments, with binary stdout captured separately.

| Arguments | Exit | Bytes |
|---|---:|---:|
| `_refs/vectors/atmos.thd - --bad` | 2 | 0 |
| `build/nonexistent-07a.thd -` | 3 | 0 |
| `_refs/vectors/atmos.thd - --format rf64` | 4 | 0 |
| `_refs/vectors/luckynight-partial.mlp -` | 5 | 0 |
| `_refs/vectors/truehd_5.1.raw - --presentation 16` | 6 | 0 |
| `_refs/vectors/atmos.thd - --bits 16 --format raw` | 7 | 0 |
| `_out/ff7_damaged.thd - --format raw` | 11 | 13973040 |
| `_refs/vectors/atmos.thd - --require-verified --format raw` | 13 | 122880 |

Exit 12 mapping checked by inspection and underlying outcome by `tests/test_timeline.cpp:122–156`. No direct CLI exit 12 probe.

## Standalone check and scope

Both objdump runs above reported pei-x86-64 and the same 13 DLLs. KERNEL32.dll plus `api-ms-win-crt-<name>-l1-1-0.dll` for convert, environment, filesystem, heap, locale, math, private, runtime, stdio, string, time and utility. Zero FFmpeg/libav or MinGW runtime DLL imports. FFmpeg and ffprobe remain test-only.

Before/after path, size, UTC modification ticks and SHA-256 matched for all 21 files in each build's tests/tmp and all 43 files under _out. Source tests/tmp remained absent. Day 06 report SHA-256 unchanged. No edits to core, C API, public headers, PCM writer, examples or NOTICE.

**Deferred to Day 07b or later** — thd_report_init ABI and old-sized DLL client, stale PCM on short segments, substream_mask concealment and dependent-accumulator invalidation, protected block CRC semantics (mlp_syntax.cpp:543), writer size arithmetic, FIFO/gap caps, atoi/atof, exit 13 precedence and broader documentation drift. No Day 07b work started.
