# Gate E2 · Single-substream stereo compression

Branch `feat/encoder`, E1 checkpoint `f13b131`. Windows x64, GCC 16.2.0 (`x86_64-w64-mingw32`), C17/C++20, CMake 4.4.4 and FFmpeg N-126207-g21bbd98e7b-20260818.

## Encoder interface and implementation

- `src/enc/encoder.{hpp,cpp}` adds `Mode::Literal` and `Mode::Compressed`. For example, `Encoder enc({96000, 2, 24, Mode::Compressed})` consumes interleaved stereo at signed 24-bit scale. An omitted mode preserves the E1 48 kHz literal profile, including its rate rejections. Selecting either mode explicitly enables 48, 96 and 192 kHz at 16 or 24 bits.
- Compressed mode stages at most eight AUs of input. Keep the same output vector and its contents throughout encoding. Each emitted interval records the byte position of its major AU. At finish the encoder patches all declarations with the largest `ceil(128 * AU_bytes / N)` among AUs with a successor, then regenerates the major CRC. The nibble excludes the major header. A single AU uses the literal ceiling. Literal mode still publishes one AU at a time with the final one held back.
- `src/enc/bitstream.{hpp,cpp}` writes both modes. It checks predicted segment bits before alignment and final byte counts afterward. The stream uses one EA substream, identity output order, zero output shifts, variable rate, a one-AU lead and a major every eight AUs. The literal ceilings at 16/24 bits are 692/948, 602/858 and 557/813 at 48, 96 and 192 kHz respectively. The 18 Mbit/s limits in the same units are 6000, 3000 and 1500.
- `src/enc/matrix.{hpp,cpp}` tries identity, L−R and R−L with signed 24-bit headroom checks. One lift applies throughout the AU. For each block, reduce the maximum lossless q until the inverse masked sum also recovers the destination exactly. The integer add uses coefficients +1, zero bypass and zero noise.
- `src/enc/predictor.{hpp,cpp}` estimates orders 1–8 with autocorrelation and Levinson–Durbin. It quantizes signed taps to at most 16 bits and also offers exact first and second differences, order zero and the previous FIR. Each product has a signed 16-bit coefficient and a signed 32-bit sample. Eight products fit in 64 bits. Arithmetic right shift and a signed low-bit mask implement floor rounding. Reject wrap or a residual outside the quantization grid.
- `src/enc/residual.{hpp,cpp}` uses the core sign offset and VLC tables. For each legal book and width, intersect the signed offset range with the representable sample interval. A sorted sweep groups equal-length offsets and prices both sides of each change, zero and the previous offset. An inherited channel can avoid a complete update. Changed channels account for the filter fields, three flags, book, L and any 15-bit offset.
- `CMakeLists.txt` adds the three new translation units to `libthd_enc.a`. `tests/CMakeLists.txt` registers `tests/test_encoder_compress.cpp` as `encoder_compress`. BCrypt stays in the Windows test executable.

## Search and interoperability

The search compares one block, 8 plus N−8, two halves and four quarters. It tries the largest safe q, the inherited q when legal and zero where needed for feasibility. This is a bounded search with local channel choices. It prices complete candidate plans including shared q updates, alignment and parameter changes. For equal word counts it prefers fewer changes, then fewer bits and blocks. The literal candidate bounds the cost. If clearing inherited parameters would exceed an individual AU's literal byte budget, the encoder retries the staged restart interval as literals.

An initial test exposed FFmpeg PCM differences on tones starting at a restart with immediate prediction. The first block of a major now establishes at least eight unfiltered history samples. A major may update the FIR in block two, a minor in block one. Order zero can clear an active filter. FIR and inactive IIR histories advance through the core filter even at order zero. Only restarts reset them.

Every selected compressed AU, including fallback, passes through `mlp::parse_segment` and the core filter, rematrix and output functions on interval-local state. The encoder checks syntax, trim and every stereo sample including padding before publishing. The next restart receives the folded post-shift, pre-permutation accumulator from replay.

## Size comparison

Each row uses 64 AUs with eight equal sections of silence, identical random channels, opposite-phase tones, near-identical channels, tone and ramp followed by silence, isolated impulses, independent full-range white noise and low-range or aligned integers. The generator uses seed 182. The FFmpeg reference uses `-c:a truehd -strict experimental` with s16p or s32p. All six FFmpeg reference encodes decoded back to the native input bytes. Sizes include elementary framing and EOF. These ratios describe this synthetic corpus.

| Hz | Bits | Raw bytes | E1 literal bytes | E2 bytes | FFmpeg bytes | E2 / raw | Saved vs literal |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 48000 | 16 | 10240 | 11252 | 5472 | 7482 | 53.4% | 51.4% |
| 48000 | 24 | 15360 | 16372 | 7750 | 11496 | 50.5% | 52.7% |
| 96000 | 16 | 20480 | 21492 | 9340 | 13820 | 45.6% | 56.5% |
| 96000 | 24 | 30720 | 31732 | 13876 | 21912 | 45.2% | 56.3% |
| 192000 | 16 | 40960 | 41972 | 16456 | 26532 | 40.2% | 60.8% |
| 192000 | 24 | 61440 | 62452 | 25506 | 42640 | 41.5% | 59.2% |
| Total | | 179200 | 185272 | 78400 | 123882 | 43.8% | 57.7% |

The 96/192 kHz literal columns use E1 syntax scaled to 80/160 frames. The original E1 encoder supported 40 frames only.

## Test evidence per build

- Unit cases cover q=15 on zero input, negative odd prediction (−1 aligned at q=2 becomes −4), signed overflow and divisibility, filter orders, order-zero cost, matrix overflow and masked inversion, b=0, both signed offset limits, retaining the cheaper prior coding, unsupported configurations and a deliberately wrong plan length rejected before appending bytes.
- A parser observer inspected all blocks of the six compressed 64-AU streams. Books 0/1/2/3 occurred in 1038/134/43/121 channel-blocks. There were 96 lifted blocks, 412 FIR channel-blocks, 12 active-to-zero FIR transitions inside intervals, 104 split AUs, 48 q=15 and 607 b=0 channel-blocks. There were 51 literal blocks. All 48 white-noise AUs individually exercised literal coding.
- The 12 profile streams plus 42 compressed boundary cases (1, N−1, N, N+1, 8N, 8N+1, 10N frames) and two long compressed streams give 56 E2 oracle streams. The long 24-bit cases use sparse impulses across 144000 frames at 96 kHz and 384000 frames at 192 kHz. They cross the modulo clock repeatedly and pass 224 and 299 comparable intervals respectively.
- On every stream, parser and CLI checks covered sizes, integrity, terminal padding, clock continuity, zero resyncs, zero skipped or trailing bytes, zero syntax issues, zero concealed frames and zero units above either rate bound. All 26 streams with K > 8 passed exact interval-count checks and strict CLI decode. The other 30 had only the expected single-restart warning because the final interval has no following lossless check.
- At native depth and s32le, 112 comparisons required both decoders to recover the source bytes and agree by SHA-256. The tests decoded all 150 major offsets in the 54 shorter streams at both widths, including offset zero. All 56 FFmpeg Matroska copies decoded through the CLI at both widths and extracted with `-c:a copy -bsf:a setts=pts=N:dts=N` to the original elementary bytes and SHA-256.

## Build and ABI evidence

Ran `cmake -S . -B <tree>`, `cmake --build <tree> -j 6` and `ctest --test-dir <tree> -j 4 --output-on-failure` on the two existing trees.

| Tree | Configuration | Passed | Failed | Skipped | Time |
| --- | --- | ---: | ---: | ---: | ---: |
| `build` | RelWithDebInfo | 25 | 0 | 0 | 129.53 s |
| `build/mingw-debug-ubsan` | Debug, UBSan trap mode | 25 | 0 | 0 | 218.22 s |

The final builds had zero compiler warnings and zero sanitizer traps. The original E1 encoder and PCM reader suites passed in both trees.

### objdump -p

All four images reported `file format pei-x86-64` and imported only `KERNEL32.dll` and UCRT API sets. Common `api-ms-win-crt-*-l1-1-0.dll` imports were convert, environment, heap, locale, private, runtime, stdio, string and utility.

| Image | DLL imports | Additional UCRT sets | Decoder exports |
| --- | ---: | --- | ---: |
| Both thd-cli.exe builds | 13 each | filesystem, math, time | 0 |
| RelWithDebInfo libthd.dll | 10 | none | 14 |
| Debug libthd.dll | 11 | filesystem | 14 |

Both DLLs reported `Export Address Table 0000000e`. The sets of names matched the declarations in `include/thd/thd.h` at `f13b131` exactly.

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
