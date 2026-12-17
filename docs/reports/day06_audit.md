# Day 06 — Read-only TrueHD decoder audit

## 1. Audit metadata and working tree baseline

2026-12-17, Windows x64 (26H2 build 26320), PowerShell 7.7.0-rc.1, `D:\Apps\TrueHD`. Initial `git status` reported “nothing to commit, working tree clean”, `git diff --stat` was empty. `git branch -vv` showed only `* master 36ed92c Report the final lossless interval as unverified`. HEAD `36ed92cd6eaac3ada0fb86a3675556344e2230f4`. `git log -n 15 --oneline` returned seven commits, newest first, 36ed92c, 066c6a5, e34a0ad, e5ad424, 75b2087, dfbbc9e, 286395b.

GCC 16.2.0 (MSYS2 Rev3), G++ target x86_64-w64-mingw32, CMake 4.4.4, Git 2.55.0.windows.3, objdump 2.47.20260726, FFmpeg and ffprobe N-126207-g21bbd98e7b-20260818. Examined existing builds only. No configure, rebuild, fetch, CTest log writes or file-output runs. Binary results establish behavior of these artifacts, with no proof they were built from precisely HEAD.

All requested docs and Day 01–05 reports present. Source tree comprises `src/{core,pcm,capi}`, `include/thd`, `tools/{cli,scripts}`, `examples/c`, `tests`, `docs/reports` and parent docs. Empty `cmake/`. Root CMake and tests CMake, preset schema 6, MinGW Makefiles. Actual RelWithDebInfo is `build/`, not the preset's absent `build/mingw-release/`. Debug is `build/mingw-debug-ubsan/`. Both caches enable shared and static runtime options. Ignored assets below are filesystem sizes in bytes, no inference from filenames about PCM correctness.

| Build-relative file | RelWithDebInfo | Debug UBSan trap |
|---|---:|---:|
| thd-cli.exe | 7361492 | 6375681 |
| thd_decode_example.exe | 3092391 | 2856932 |
| libthd.a | 447506 | 633994 |
| libthd.dll | 3050497 | 2816549 |
| libthd.dll.a | 9426 | 9426 |
| libthd_core.a | 2699844 | 2640482 |
| libthd_crc.a | 12524 | 8204 |
| libthd_pcm.a | 819132 | 833126 |
| tests/thd_tests.exe | 9626938 | 7558693 |
| tests/capi_header_c17.exe | 3088030 | 2851414 |

| _refs/vectors file | Bytes | Existing tests/tmp WAV = RF64 / W64 bytes in each build |
|---|---:|---:|
| atmos.thd | 58738 | 123092 / 123008 |
| truehd_5.1.raw | 655360 | 2455406 / 2455328 |
| ticket-1726-monocut.thd | 16384 | 96792 / 96728 |
| spdifenc-branch-padding.thd | 622 | 9796 / 9728 |
| samples/ff7.thd | 3791268 | 13973246 / 13973168 |
| samples/eva.thd | 6587568 | 23841928 / 23841848 |
| samples/vc1.thd | 594340 | 4479326 / 4479248 |
| luckynight-partial.mlp | 1048576 | FBB exclusion only |

- Also in `samples/` are eva.mkv 29235496, ff7.mkv 15099622, vc1.m2ts 10485760, TrueHD.raw 3793626. In `_refs/dolby/`, truehd_hlbd.pdf / .txt 1086065 / 86074 and atmos_home.pdf / .txt 530826 / 35766. All requested vectors and references present. Only targeted text excerpts used.
- No literal `*.pcm` found. In `_out/`, .s32 stems and sizes are a16 245760, a8 163840, c_eva and ff_eva 31788960 each, cd_ff and cd_orig 57344048 each, f and o 5972160 each, d5a/a and d5a/b 18630720 each. cd_ours.raw 57344048, eva.raw 23841720. `build/California Dreamin'.thd` 21148806 and .flac 18107688 are outside the suite.
- Other `_out/` PCM containers (bytes) include cd.wav 43008232, dam.wav 13973246, dam_nofill.wav 13958126, sp.wav 9796, tr.wav 9461726, x.wav 23841928. In d5a, a16.wav 212, a20.wav and atmos71.wav 123092 each, mono.wav 96792, ff7_2.wav 4657874, ff7.w64 9315488, ff7_32.wav and ff7_32b.wav 18630926 each, eva.rf64 15894688, eva.w64 23841848, eva.wav 23841928. d5all/atmos.{2,6,8,16}ch.wav respectively 30916, 92366, 123092, 184718. d5all_eva/eva.{2,6,8}ch.w64 respectively 6812048, 20435888, 23841848.

## 2. Current architecture and data flow

Core filenames below are relative to `src/core/`. `AccessUnitSplitter::push/next` buffers elementary bytes, hunts sync and copies framed units (stream.cpp:82–100,146–250). BitReader and C17 CRC kernels feed major sync and directory parsing. `StreamParser::next` tracks four states, invokes segment parsing and observer hooks, measures timing and FIFO (parser.cpp:11–117,120–210). `Decoder::on_block` filters shared residuals, copies rows to private workspaces, rematrixes and emits per-substream PCM (decoder.cpp:65–99). Presentation metadata selects outputs. `next_unit` builds all legal present frames, `next` returns one (decoder.cpp:189–299). C bindings wrap that decoder. CLI calls C++ directly and sends output through thd_pcm. Status is an enum with text (status.hpp:9–29, status.cpp:5–25).

## 3. Verified decoder capabilities

| Capability | Status | Evidence boundary |
|---|---|---|
| Conventional FBA reconstruction, mono through 7.1 on listed layouts | VERIFIED | Seven 48 kHz streams, §§8–9. Windows standard streams fail separately |
| Sync, integrity and recovery | PARTIAL | Synthetic and vector coverage, permissive errors in §§4–5 |
| One-pass multiple presentations | VERIFIED | Internal equality on Atmos and Eva only, test_timeline.cpp:159–205 |
| WAV, RF64, W64 and raw serialization | PARTIAL | Memory tests, historical file comparisons, fresh stdout failures |
| Other supported rates, genuine 20-bit source, real >4 GiB output | UNVERIFIED | No such case in the seven-vector matrix |
| Fourth substream and 16-channel presentation class | EXPERIMENTAL | 12 actual lanes on one vector, §7 |
| DVD-Audio FBB decode, container demux, encoding, Evolution/OAMD, object rendering | MISSING | No implementation targets, FBB negative test only |

## 4. Bitstream parsing and CRC coverage

S1 denotes `_refs/dolby/truehd_hlbd.txt`. It excludes core algorithm detail at line 189. These checks concern external syntax. They do not establish certification.

- S1:829–839,857,1077,1192–1196 agree with 12-bit AU word length (8190 bytes max), XOR nibble F excluding major info, F8726FBA, B752 and zero-initialized CRC16 0x1002D. See major_sync.cpp:64–72,102–166 and access_unit.cpp:22–98. FBB returns Unsupported during major parsing and is skipped in hunt. One to four directory entries, optional DRC update word, monotone bounded end pointers. DRC fields are read without applying gain.
- access_unit.cpp:101–154, crc.c:6–69 and crc.h:25–49 implement optional segment XOR with A9 and CRC8 0x163 initialized A2, and EXTRA_DATA zero-first-word padding or length nibble, fit and parity (S1:1542–1555,1636–1654,1665–1671). Fit permits trailing bytes. Table inspection limited to generated header and three 256-entry declarations, crc_tables.inc 5984 bytes. Tests compare independent bit-serial calculations (test_crc.cpp:33–64).
- S1:382–390,1506–1510,1530–1531,1581–1585,1623–1627 cover alignment, synchronized restarts, block limits, trim and CRC8 0x11D init zero. mlp_syntax.cpp:190–254,512–583 checks EA / EA or EB / EB / EC for streams 0–3, assignment permutation, protected data length, 16-bit padding, terminators 348D3 and 1234 or 13-bit trim, and exact exhaustion. **Protected block CRC is consumed without comparison** at line 543. S1:777,1616 mentions the field. No verified coverage rule here.
- Limits of verification matter. Wrong restart placement/type, restart CRC mismatch, excess blocks (EA 4, EB/EC 2), nonzero pad and sample mismatch are soft (mlp_syntax.cpp:154–168). The directory restart flag is tested on vectors (test_vectors.cpp:85–87), with no equivalent parser consistency check. Bad segment checks can still reach DSP. CLI verify fails counted CRC errors, while decoder reports warnings if otherwise clean. Header prechecks discard bad nibbles/major CRC before parser counters, and parity failure suppresses the separate segment CRC count (stream.cpp:37–77,182–201, parser.cpp:36–46). Zero counters alone cannot rule out discarded data.
- Parser tracks major spacing, 16-bit clock deltas, splice resets, 120000-byte FIFO threshold and 18 Mbit/s checks (parser.cpp:50–72,120–210, tools/cli/main.cpp:341–350). Equal input times bypass rate calculation. FIFO monitoring imposes no memory cap. SMPTE detection commits after 8 bytes but needs 16 at that instant (stream.cpp:148–166). An 8–15 byte initial chunk can lose timestamp recognition. Synthetic test_access_unit.cpp:277–293 pushes the complete header.

## 5. MLP decoding and DSP implementation

- Empirical coding rules per NOTICE:9–23 and docs/BITSTREAM.md:14–24. Three 9-bit lookup tables reject invalid or incomplete VLCs. Codebook zero uses raw bits. Signed offset, LSB count minus quantizer, residual scaling and separate matrix bypass bits are handled in mlp_syntax.cpp:17–81,403–483. FIR ≤8, IIR ≤4, combined ≤8 with common shift, coefficient constraints and optional IIR state at lines 257–309.
- Restart resets matrix, filters/history, coded-channel defaults, shifts, quantization, seed and accumulator (mlp_syntax.cpp:84–110,245–254). Hard failure clears restart and check validity for that stream. Framing loss invalidates open checks, but does not clear every history (parser.cpp:26–33,86–92). Missing major restart can reuse prior state. Use a fresh decoder per independent stream.
- mlp_dsp.cpp:12–26,54–165 uses explicit modular arithmetic, quantized prediction with residual feedback, EA generated noise pair, EB/EC table dither, ordered matrices at 18 fractional bits, destination mask and bypass reinsertion. EC uses masked scaled coefficients, multi-bit bypass, deltas and AU interpolation (mlp_syntax.cpp:346–400). Signed output shifts use unsigned left or arithmetic right, followed by ch_assign. Integer output is on a signed 24-bit scale in int32. This path does not enforce a final 24-bit range before C API delivery.
- XOR of low 24 bits shifted by channel index modulo eight folds to one byte (mlp_dsp.cpp:154–165, mlp_dsp.hpp:56–59). At restart the prior valid interval is compared for presentation tops (decoder.cpp:101–116). Collisions are possible. First restart lacks prior evidence, final interval lacks a following check. Report uses maxima of open counters, current checked flags and **first** major's stream count (decoder.cpp:319–335), so changing stream sets need separate validation.
- **Stale audio risk by inspection.** A short segment can set SamplesMismatch and still be parsed. Only produced rows are refreshed, yet build_frame copies nominal AU length less trim (decoder.cpp:81–99,130–145). Buffers persist (decoder.hpp:158–160). Prior PCM can leak into a short AU. A failed lower stream can also leave higher dependent accumulators valid even while output is concealed. No reproducer run for these paths.

## 6. Channel layouts and multichannel reconstruction

presentation.cpp:21–71,149–274 maps modifiers, standard and alternate assignments, copies and dependency masks. Best8 searches 8/6/2, Best includes 16 first. Explicit requests require present and legal, without requiring consistent metadata (decoder.cpp:32–62). Classes are capacities. Ticket's 6/8 classes deliver one C and its 2 class dual mono. Eva's 8 class delivers seven channels. Atmos offers Lt/Rt, 5.1 side, 7.1 and the fourth class. See test_parser.cpp:92–132 and §9.

Decoder/raw order for 7.1 is L R C LFE Ls Rs Lb Rb. FFmpeg native/WAVE mask order puts backs before sides (0x63F), and Eva places Cb before sides. 5.1 side uses 0x60F. Mono maps to FC, Lt/Rt to FL/FR. Duplicate or unknown positions, binaural, objects, ISF and top-side labels suppress the mask. Keep-order suppresses it only if reordering would be necessary (src/pcm/pcm_writer.cpp:121–185).

S1:1143–1187 permits sparse combinations including substream 1 alone. Decoder tests every index through top for concealment instead of using substream_mask (decoder.cpp:130–133). An unrelated damaged stream can therefore silence a valid presentation. Label-count mismatch falls back to Obj labels even on conventional audio (lines 149–155). Neither proves object content.

## 7. 16-channel and Atmos-related capabilities

- **Signalling and syntax.** S1:1168–1187,1304–1307,1581–1585, major_sync.cpp:75–99,143–154 and presentation.cpp:102–146,230–274 support extended meaning, beds, ISF labels, object counts and stream 3. The 5-bit count plus one lacks an explicit 16-channel ceiling in metadata, unlike DSP's 16 lanes. Three non-padding EXTRA_DATA blocks passed framing/parity. Payload remains opaque.
- **Experimental audio.** `./build/thd_decode_example.exe _refs/vectors/atmos.thd 16` exited 0, 12 channels at 48000 Hz, 24-bit scale, LFE plus Obj1–Obj11, 128 frames, 5120 samples, checksum 210149232, 0 comparisons, four unverified substreams. test_decoder.cpp:73–89 compares only LFE to the same engine's 7.1 LFE. No independent EC PCM or actual 16-lane result.
- **Metadata and rendering.** No Evolution framing decoder, OAMD extraction, timed position/gain model, panning or renderer. `_refs/dolby/atmos_home.txt:343–358,396–405,447` distinguishes fourth-stream carriage, spatial coding and playback rendering. It supplies no EC arithmetic oracle. Neither channel names nor a PCM file establish object rendering.

## 8. Existing test results and failures

Ran directly from repository root. Each line below is one PowerShell sequence, including the output filter. Debug flags in `build/mingw-debug-ubsan/CMakeFiles/thd_core.dir/flags.make` include `-fsanitize=undefined -fsanitize-trap=undefined`.

```powershell
foreach($s in 'bits','crc','access_unit','vectors','mlp_syntax','parser','decoder','capi','pcm','timeline'){& ./build/tests/thd_tests.exe $s | Where-Object {$_ -notmatch '^\[' -or $_ -match 'FAIL|SKIP'}; "$s exit $LASTEXITCODE"}; ./build/tests/capi_header_c17.exe; "exit $LASTEXITCODE"; ./build/thd_decode_example.exe _refs/vectors/atmos.thd best8; "exit $LASTEXITCODE"; gcc -std=c17 -pedantic-errors -Wall -Wextra -Werror -Iinclude -fsyntax-only tests/capi_header_c17.c; "exit $LASTEXITCODE"
foreach($s in 'bits','crc','access_unit','vectors','mlp_syntax','parser','decoder','capi','pcm','timeline'){& ./build/mingw-debug-ubsan/tests/thd_tests.exe $s | Where-Object {$_ -notmatch '^\[' -or $_ -match 'FAIL|SKIP'}; "$s exit $LASTEXITCODE"}; ./build/mingw-debug-ubsan/tests/capi_header_c17.exe; "exit $LASTEXITCODE"; ./build/mingw-debug-ubsan/thd_decode_example.exe _refs/vectors/atmos.thd best8; "exit $LASTEXITCODE"
```

| Per build, same results in both | Passed | Failed / skipped | Exit |
|---|---:|---:|---|
| bits, crc, access_unit, vectors | 7 + 5 + 8 + 5 | 0 / 0 | 0 each |
| mlp_syntax, parser, decoder | 7 + 5 + 6 | 0 / 0 | 0 each |
| capi, pcm, timeline | 2 + 9 + 6 | 0 / 0 | 0 each |
| capi_c17 and c_example | 1 + 1 | 0 / 0 | 0 each |

**24 direct entry runs passed, 0 failed, 0 skipped** across builds (120 registered case executions plus four standalone executions). Two ffmpeg_diff entry runs withheld, four cases per build, outside pass/skip totals. Strict C17 syntax check separately exited 0 without diagnostics. Both header programs printed `C17 API checks passed`. Both examples matched the configured pattern, 8 channels at 48000 Hz, L R C LFE Ls Rs Lb Rb, 128 frames, 5120 samples, flagged 0, checksum 218578720. No trap observed in exercised Debug paths.

- tests/CMakeLists.txt:14–37 and build/tests/CTestTestfile.cmake register 11 suites and two clients. CTest writes logs. test_main.cpp:7–35 selects suites only, returns 77 for all skipped and 0 for mixed skips without failures. ffmpeg_diff's last case launches CLI with existing tests/tmp destinations (test_ffmpeg_diff.cpp:270–280). Running it would overwrite 21 files per build. No case filter. No changes made to bypass that constraint.
- No THD_* environment overrides observed. Both caches point to `D:/Apps/TrueHD/_refs/vectors`. tests/vectors.hpp:11–54 enumerates four FATE FBA plus three extracted samples. All seven appeared in decoder output. FBB yielded zero units (test_vectors.cpp:124–131). No MKV, M2TS, samples/TrueHD.raw, California Dreamin' or _out input in this matrix. tools/scripts/fetch_vectors.sh:18–26 is optional download and stream copy, unused here.
- Four FATE FBA streams in §1 order yielded AU/major counts 128/1, 3410/214, 805/7, 40/3. Total 4383/225, zero resyncs or emitted check failures. Leading bytes 0/2358/0/0, truncated bytes 0/92/24/0. Segments 512/6820/1610/40 (8982), restarts 4/428/14/3 (449), zero failed segments or restart CRC failures. Padding vector had one splice. Parser detected 300/300 mutations (test_parser.cpp:148–169 requires ≥295). Timeline damage filled 1040 samples at [67440,68480) with equality outside. Crafted repaired-CRC damage triggered the expected lossless failure (test_timeline.cpp:76–108,122–156).
- Extra CLI probes, separate from suite totals. `./build/thd-cli.exe verify _refs/vectors/truehd_5.1.raw` exited 0, final 80 samples uncovered. `./build/thd-cli.exe verify _refs/vectors/atmos.thd` exited 0, `VERIFY PASSED (structure); lossless_check UNVERIFIED for 4 substream(s)`. **Same input via** `cmd.exe /d /c "build\thd-cli.exe verify - < _refs\vectors\atmos.thd"` **exited 1** with `[FAIL] TrueHD (FBA) major sync found`. See §§9–11.

## 9. FFmpeg differential-test methodology and limitations

Unless otherwise specified, line references here point to tests/test_ffmpeg_diff.cpp. Windows uses wrapped cmd.exe via _popen and _pclose, text capture or binary rb, whole buffers, version probes and THD_FFMPEG / THD_FFPROBE overrides (14–56,154–175). No pre-generated PCM oracle. No linked codec. Environment commands require trusted, correctly quoted paths.

1. Lines 58–122 compare ffprobe packet count against splitter AU count and default channels against the last present conventional class from first-major metadata, only four FATE files. No timing, duration, bit depth or sample identity assertion. strtoul has no parse validation.
2. Lines 125–151,172–250 decode whole inputs for Best8, Ch6 and Ch2. FFmpeg runs `ffmpeg -v error -f truehd [downmix] -i "<path>" -f s32le -` with no option, `-downmix "5.1(side)"` or `-downmix "stereo"`. Rank first-frame labels by FFmpeg mask bit with stable ties, assemble LE words, compare each to unsigned project PCM shifted left eight and interpreted as int32. **Zero mismatches required**, no hash, RMS, tolerance, trimming or padding. Energy is a non-silence guard except for the padding file. First through final returned samples included when lengths match.
3. Missing files and no-frame requests silently drop out. Unequal scalar counts print “skipped” and continue without a framework skip or failure. Only one comparison needed. No asserted EOS status, invariant frame shape, per-request reference channel count, rate, valid depth, labels, timestamps, concealment or AU boundaries. Integer division discards partial words/frames. Unknown positions tie at 64. Fixed 24-bit scaling cannot expose higher out-of-range bits. Duplicate copies and silence weaken identity evidence. No EC, isolated substreams, damaged-reference, rate-change or terminator matrix.
4. Lines 252–293 compare default CLI WAV/W64/RF64 read-back to FFmpeg's own default decode by full s32le byte-vector equality and ffprobe layout-string equality. No direct file-header equality, nondefault presentations, raw pipes or explicit depth variants. CLI return ignored even for unexpected errors, stale outputs can survive, both layout probes can fail to equal empty strings. Missing tools/vectors can skip coverage. Helpers lack explicit fread error checks (also vectors.hpp:15–26). tests/thd_test.hpp:70–84 records REQUIRE failures even inside a callback, whereas ordinary continue/return omissions are invisible. test_timeline.cpp:159–205 can pass with both files absent. test_decoder.cpp:115–133 checks broad size/channel bounds, without asserting concealment occurred.

### Fresh independent pipe comparison

Ran the following native commands per row and request, with PowerShell System.Diagnostics.Process redirecting stdout.BaseStream to MemoryStream and stderr separately. Template substitutions below fully specify the native arguments. No media written. Compared entire byte arrays via `[Linq.Enumerable]::SequenceEqual[byte]`. Separately checked a diagnostic inverse of Windows newline expansion using a Latin1 byte-preserving round trip on CLI bytes only, replacing each CR LF pair with LF once. This diagnostic does **not** count as a raw pass.

```text
ffprobe -v error -f truehd -select_streams a:0 -count_packets -show_entries stream=sample_rate,channels,channel_layout,nb_read_packets -of csv=p=0 "_refs/vectors/$v"
./build/thd-cli.exe decode _refs/vectors/$v - --format raw --bits 32 --presentation $k
ffmpeg.exe -v error -f truehd $d -i _refs/vectors/$v $a -f s32le -
```

In order, k = best8, 6, 2 and d = empty, `-downmix "5.1(side)"`, `-downmix stereo`. Only two best8 requests needed an FFmpeg channel permutation into decoder order. For Atmos, a = `-af "pan=8c|c0=c0|c1=c1|c2=c2|c3=c3|c4=c6|c5=c7|c6=c4|c7=c5"`. For Eva, a = `-af "pan=7c|c0=c0|c1=c1|c2=c2|c3=c3|c4=c5|c5=c6|c6=c4"`. Otherwise empty. All 7 ffprobe and 21 FFmpeg exits 0, all probes 48000 Hz. CLI exit shown applies to each request. Each byte-count pair is observed CLI / reference.

| v | Probe layout, packets | CLI exit | best8 bytes | 6 bytes | 2 bytes |
|---|---|---:|---:|---:|---:|
| atmos.thd | 7.1, 128 | 0 | 164398/163840 | 123451/122880 | 41188/40960 |
| truehd_5.1.raw | 5.1(side), 3410 | 10 | 3276233/3273600 | 3276233/3273600 | 1092257/1091200 |
| ticket-1726-monocut.thd | mono, 805 | 10 | 128800/128800 | 128800/128800 | 257600/257600 |
| spdifenc-branch-padding.thd | stereo, 40 | 10 | 12800/12800 | 12800/12800 | 12800/12800 |
| samples/ff7.thd | 5.1(side), 19407 | 0 | 18652590/18630720 | 18652590/18630720 | 6221032/6210240 |
| samples/eva.thd | 6.1, 28383 | 0 | 31826885/31788960 | 27275588/27247680 | 9092565/9082560 |
| samples/vc1.thd | 5.1(side), 6221 | 0 | 5977881/5972160 | 5977881/5972160 | 1993065/1990720 |

Raw stdout **6 equal, 15 different, 0 skipped**. All 21 equal after the diagnostic reversal. This isolates a transport defect, including successful exit codes with corrupt output. The comparison used CLI streaming, separate from the original in-memory suite.

## 10. PCM output correctness

- src/pcm/pcm_writer.cpp:41–79,105–119,297–322 validates each call before writing. Signed 24-bit range required. 16-bit requires eight zero LSBs then shifts right eight, 20-in-24 requires four zero LSBs, 24 writes three bytes, 32 shifts left eight. Little-endian interleaved, no clipping or dithering. API also allows 24 valid bits in 32, CLI declares 32. DataLoss can leave a valid prefix on disk.
- Lines 188–249,253–263,278–295,325–343 implement raw without headers, PCM or EXTENSIBLE fmt, RIFF even padding, INFO/ICMT, reserved JUNK promoted to RF64 ds64, 64-bit sizes and sample count, Wave64 GUIDs and eight-byte alignment. Nonseekable WAV uses FFFFFFFF sizes, RF64/W64 require seek. FileSink checks fwrite, _fseeki64 and fflush. Seekable close patches header. Real large-file and disk failure paths remain unverified. test_pcm.cpp:37–47,194–252 uses MemorySink, virtual 5 GiB and a fake pipe.
- Standard files use rb/wb. **Windows stdin/stdout remain in text mode** (tools/cli/main.cpp:56–62,629–643,855–864), consistent with §§8–9. Header bytes are also at risk. Generic writer size products and counters lack overflow guards, Format accepts channel counts whose block alignment exceeds 16 bits, and byte rate can wrap (pcm_writer.hpp:23–35, pcm_writer.cpp:47–48,105–112,300–321). Normal decoder dimensions are far smaller. MemorySink seek plus unchecked pos+n is another caller-contract risk (265–274).

## 11. C API and CLI status

**ABI.** include/thd/thd.h:36–89,98–110,119–175 provides extern C, import/export macros, opaque per-instance decoder, sized structs, const input and borrowed const PCM/labels until next pull or destruction. Serialize a handle, separate handles own their state. No concurrency test. src/capi/thd_capi.cpp:22–35,63–141,144–231 initializes defaults, validates size and choice, copies push data, drains after finish, maps OK/need/end to 0/1/2 and argument/allocation/presentation/size/internal errors to −1 through −5. Allocating entry points catch exceptions. No explicit post-finish push rejection, reset or all-presentations C pull. C17 and C++ tests link static thd, no DLL client test.

**P0 ABI risk by inspection.** Compared `git show 066c6a5:include/thd/thd.h` with current lines 143–148. The former report ends at presentation_missing. The two appended uint64 fields enlarge it by 16 bytes here. get_report bounds its copy (thd_capi.cpp:186–195,224–227), but exported thd_report_init zeroes **current sizeof** and writes that size (80–85). A 0.5.0 binary following docs/C_API.md:31–34,90–95 against the newer DLL can overwrite its smaller buffer before the getter. tests/capi_header_c17.c:51–66 supplies full storage with a manually reduced size, bypassing that initializer. No mixed-version execution attempted.

**CLI.** tools/cli/main.cpp:27–53,488–500,531–599,686–813,855–864 implements info, verify, inspect [--detailed], scan and decode. Decode uses 64 KiB chunks, stderr report, --presentation, --all-presentations (skips copies), --format, --bits, --keep-order, --no-gap-fill, --max-gap and --require-verified. Decode codes 0 clean, 2 usage, 3 input, 4 output, 5 no stream, 6 missing presentation/channel count change, 7 data loss, 10 warnings, 11 concealment, 12 mismatch, 13 no comparison for some checked stream. Code 13 can override 10/11 and does not require verified tails. Other commands use 0/1 apart from usage.

- Output opened with wb without overwrite or input-alias guard. A matching path can truncate the input. Failed writer open can leave FILE unclosed until process exit, fclose errors ignored, no rollback (635–650,731–741). Same channel count with changed rate/labels reuses old header and order (607–621,653–671). Numeric atoi/atof parsing is permissive.
- info and verify run separate parser and decoder passes (69–86,155–172,194,282,303,373). A consumed stdin cannot replay, even with binary mode corrected. These loops ignore ferror and non-OK drain distinctions. verify permits warnings and zero comparisons, and can reach its success wording with no second-pass data (382–405). scan can return 0 with zero units (845–850).
- All-presentations discontinuity positions use emitted_samples_ which advances only in next, while this mode calls next_unit. Positions can stay zero and storage stops at 64 (decoder.cpp:265–268,283–299). Example client ignores push/write/read failures and some early exits omit output close (examples/c/thd_decode_example.c:27–36,49–73,108–118).

## 12. External dependencies and standalone-executable assessment

`foreach($f in 'thd-cli.exe','thd_decode_example.exe','libthd.dll'){objdump -p "build/$f" | Select-String 'file format|DLL Name| thd_'; "exit $LASTEXITCODE"}` returned 0 for each, all **pei-x86-64**. For compactness U(x) expands exactly to `api-ms-win-crt-x-l1-1-0.dll`. Common imports are KERNEL32.dll plus U(convert), U(environment), U(heap), U(locale), U(private), U(runtime), U(stdio), U(string), U(utility).

| Image | Additional imports | Total |
|---|---|---:|
| thd-cli.exe | U(filesystem), U(math), U(time) | 13 |
| thd_decode_example.exe | U(math) | 11 |
| libthd.dll | none | 10 |

Only Windows system/UCRT imports observed. No FFmpeg/libav*, libgcc_s_seh-1.dll, libstdc++-6.dll, libwinpthread-1.dll or other external runtime import. Neither EXE imports libthd.dll. DLL named exports match the 13 declarations (thd.h:150–175). This is static PE inspection of the three primary images, without a clean-host deployment test.

CMakeLists.txt:7–27,33–52,55–105 enforces GNU and Windows MinGW, strict C17/C++20. THD_STATIC_RUNTIME defaults on for EXEs. DLL independently gets -static on MinGW. Generated link.txt files confirm -static and DLL -shared -static, no separate -static-libgcc or -static-libstdc++ switches. Static archive users need transitive core and CRC archives plus C++ linkage (build/CMakeFiles/thd_decode_example.dir/linkLibs.rsp). No FFmpeg runtime code path found. Preserve NOTICE:3–23, Dolby trademark and non-affiliation statements, public HLBD credit, FFmpeg LGPL-2.1-or-later reference role and Apache-2.0 truehd crate attribution including disassembly provenance and dither table credit (mlp_dsp.cpp:31–35).

## 13. Historical claims, bugs, risks and prioritized next steps

| Claim | Verdict | Evidence and scope |
|---|---|---|
| Conventional reconstruction passed 3623/3623 lossless checks | **VERIFIED** | Both runs printed `total lossless_check intervals verified: 3623`. test_decoder.cpp:47–70 selects Best and sums comparisons, checks zero failures and concealment, only requires positive total. In §1 order, Atmos 0×4, 5.1 213×2, ticket 6×2, padding 2, ff7 1212×2, Eva 221×3, vc1 48×2. Six files contribute. No FBB or tail guarantee. |
| 21 bit-exact comparisons up to eight channels | **VERIFIED** as a historical in-memory result | docs/reports/day04.md:24–25 and day05.md:36–37 agree with existing build/Testing/Temporary/LastTest.log:141–161,186 showing 21 zero-mismatch rows across seven files and three requests, maximum eight channels. Lines 164–184 are a separate 21 container read-backs. Neither historical run is counted as fresh. §9 corroborates sample content after reversing text translation and disproves universal CLI pipe equality. |
| 16-channel Atmos-related output explored, independent verification outstanding | **VERIFIED** | day04.md:47, §7, decoder and timeline tests show 12 transmitted lanes and self-consistency only. Actual EC reconstruction correctness remains **UNVERIFIED**. |

Earlier ignored logs are mixed. _out/fd.txt records three energy failures despite zero mismatches, _out/ffd.txt seven container read failures. Current code exempts padding silence and wraps Windows commands. The existing CTest log records four differential cases with zero failures. No inference of a fresh container pass or independent validation of the Day 05 California Dreamin' encoder diagnosis.

**Documentation drift.** README.md:3–5 overstates encoding and object metadata. docs/ARCHITECTURE.md:10–16,91–104,115–131 includes planned targets, PCM reader, CLI→C API, positional errors and hard resource limits absent from the build. docs/FEASIBILITY.md §7 describes a missing tests/fuzz harness. Day 01 language choice was superseded by dfbbc9e. COMPLIANCE_MATRIX.md rows 2–10 and BITSTREAM.md:12–18 counts refer to the four-file subset. DECODING.md:58 gives 2.7 seconds for 128 AUs, actually 128×40/48000 ≈ 0.107 seconds. CLI.md:26–30 omits newer tail wording, line 66 overgeneralizes mask suppression to every 16-class layout (mapping is label-based), and exit 6 checks count only for layout changes. CMake project version 0.1.0 differs from API 0.5.1. C_API.md's compatibility assurance needs the initializer qualification above.

| Priority | Action for Day 07+ |
|---|---|
| P0 | First reproduce §§8–9 as binary standard-stream regressions, fix Windows binary mode and one-pass stdin verification. Protect source paths against output aliasing. |
| P0 | Address report overwrite in older DLL clients with size-aware initialization and an actual old-sized client regression. Reject or conceal short segments before stale PCM escapes. Validate current rate, labels and dependency masks. |
| P1 | Split read-only comparisons from file tests, enforce expected vector/request counts, exact lengths, EOS, rate/layout, checked process status and fresh outputs. Add malformed restart, CRC, sparse dependency, chunked SMPTE, format-change and real large-file tests. Obtain multi-restart EC material and independent PCM before promoting that path. Keep undocumented CRC semantics explicitly unresolved. |
| P1 | Bound queued input, FIFO and gap allocations. Audit helper preconditions including get_signed widths above 32, zero alignment, patch offset addition and generic CRC widths ≥32 (bits.hpp:38–45,79–82,152–155,168–177, crc.c:22–31). No invalid shift demonstrated on current bounded decoder calls. |
| P2 | Correct capability, version and tail documentation, improve CLI error and splice diagnostics, document static linking and overwrite behavior. |

For each change, inspect and reproduce first, fix narrowly, build with MinGW-w64 GCC/CMake, test release and UBSan trap, reference-compare complete PCM and document evidence. No Day 07 changes made.
