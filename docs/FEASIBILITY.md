# Technical Feasibility Report — Dolby TrueHD (MLP) Codec with Atmos

Day 1 deliverable. Written 2026-12-05. Status of evidence: everything below is
either quoted from a source in the inventory (§2) or marked as an inference.

---

## 1. Executive summary

| Area | Verdict | Why |
|---|---|---|
| External bitstream (access units, major/minor sync, substream directory, CRCs, parity, EXTRA_DATA framing, file format) | **Feasible, publicly specified** | Dolby's *TrueHD High-Level Bitstream Description* (2018) gives the syntax and CRC polynomials. |
| Internal coding (block header, decoding parameters, matrices, FIR/IIR prediction filters, Huffman codebooks, LSB bypass, noise, output shift) | **Feasible, but not from a Dolby document** | Dolby's public doc says it "does not address details of the core audio encoding and decoding algorithm". The only public sources are independent implementations (FFmpeg `mlpdec.c`, LGPL; `truehd` crate, Apache-2.0), the 1999 AES MLP paper and the (largely expired) MLP patents. Implementation must be validated bit-exact against those independent decoders on independent streams. |
| Conventional decoder (2/6/8-ch presentations) | **Feasible and verifiable** | Two independent decoders and public test vectors (FFmpeg FATE suite) exist. |
| 16-channel (Atmos) presentation audio | **Feasible and verifiable** | Substream 3 (`restart_sync_word` 0x31EC) uses the same MLP engine; its channel meaning (beds / ISF / dynamic-object count) is in Dolby's public doc. FFmpeg does not output it; verification uses the in-band `lossless_check` and, if the user supplies one, a prebuilt `truehdd` binary as an external oracle. |
| Atmos object metadata (OAMD) | **Partially feasible** | OAMD payload syntax is public in **ETSI TS 103 420** (E-AC-3 object carriage). Its use inside TrueHD is claimed by an independent reverse-engineered implementation, not by a Dolby TrueHD document. |
| Carriage of OAMD in TrueHD ("Evolution" frames in EXTRA_DATA) | **Undocumented publicly** | Only known from the reverse-engineered, Apache-2.0 `truehd` crate. Can be implemented with attribution, but cannot be called normative. Contains an `EvoProtection` structure whose semantics may block independent *encoding* (see §5.6). |
| "Recover the original objects" | **Not possible by design — clarified** | TrueHD Atmos does not carry the mixer's original objects (up to 118/128). The encoder spatially codes them into ≤16 elements. The decoder can recover exactly those transmitted elements and their metadata, losslessly. Nothing more exists in the bitstream. |
| Conventional encoder | **Feasible; interoperability verifiable with independent decoders; hardware acceptance unverifiable here** | Encoder choices are free within the syntax; validity is shown by FFmpeg and `truehd` decoding our output bit-exactly. AVR/Blu-ray acceptance needs physical hardware the user must test. |
| Atmos encoder | **Partially feasible; core parts blocked** | Spatial coding (objects → ≤16 elements) is a proprietary, undocumented Dolby algorithm. Backward-compatible 7.1/5.1/2.0 presentations are produced by Dolby's proprietary renderer. Evolution framing is reverse-engineered only. A master with ≤16 elements can be carried; the downmix presentations would come from a documented (ITU-R BS.2127) renderer, which is legal TrueHD but not Dolby-identical. |
| Renderer | **Feasible with a documented algorithm, not Dolby's** | Dolby's Object Audio Renderer is proprietary. ITU-R BS.2127 (EBU ADM Renderer) is public and handles Cartesian/allocentric object positions. |
| ADM BWF export | **Feasible** | ITU-R BS.2076, BS.2088, Dolby Atmos Master ADM Profile v1.0 are public. |
| Dolby Atmos Master File (DAMF) | **Partial** | No public spec. Layout observable only from third-party tools. |
| "Standards compliance" / certification | **Cannot be established here** | Dolby conformance bitstreams, the licensed TrueHD/Atmos specifications and certification are available only under a Dolby implementation licence. |

**Bottom line.** A genuinely interoperable, bit-exact TrueHD decoder and encoder
(including lossless decoding of the 16-channel Atmos substream and OAMD parsing)
is achievable from legally available information and can be *verified against
independent implementations*. Claims of *Dolby compliance*, *certified Atmos
encoding* and *Dolby-identical rendering or spatial coding* cannot be made and
will not be made.

---

## 2. Specification inventory

Legend — **Avail**: P = public & free, PW = public but paywalled, L = licensed /
confidential, X = no document exists publicly. **Role**: N = normative for what
we use it for, I = informative, R = reverse-engineered evidence.

| # | Document | Avail | Role | What it gives us | Obtained? |
|---|---|---|---|---|---|
| S1 | Dolby, *Dolby TrueHD (MLP) High-Level Bitstream Description*, 7 Feb 2018 (36 pp) | P | N (external syntax, FBA) | access_unit, major_sync_info, format_info, flags, channel_meaning, 16ch_channel_meaning, substream directory, substream_segment, block() skeleton, restart_header field list, EXTRA_DATA, CRC polynomials (major sync x¹⁶+x⁵+x³+x²+1; substream x⁸+x⁶+x⁵+x+1 init 0xA2; restart header x⁸+x⁴+x³+x²+1), parity (XOR ^ 0xA9), timing/FIFO model, 18 Mbit/s peak, 120 000-byte FIFO, .mlp file format, SMPTE ST 339 timestamp header | Yes — via Web Archive (developer.dolby.com no longer resolves from this network). Kept in `_refs/` (not redistributed). |
| S2 | Dolby, *Dolby Atmos for the Home Theater* (white paper) | P | I | Atmos in TrueHD = "fourth substream"; 48/96 kHz, 16/24-bit for Atmos; MAT 2.0 role; OAR is in the AVR | Yes |
| S3 | DVD Forum, *DVD Specifications for Read-Only Disc, Part 4: Audio* (MLP FBB syntax and full MLP coding) | L | N for MLP/FBB | Complete MLP algorithm definitions | **No — licensed (DVD FLLC)** |
| S4 | Dolby TrueHD encoder/decoder specifications, Dolby SDK, conformance bitstreams | L | N | Normative decoding process, conformance | **No — Dolby implementation licence required** |
| S5 | Blu-ray Disc Association, *BD-ROM Part 3 Audio Visual Basic Spec* (+ UHD BD) | L | N for BD constraints | Allowed TrueHD configurations on BD, M2TS carriage with interleaved AC-3 core | **No — BDA licence** |
| S6 | ETSI TS 103 420 V1.2.1, *Backwards-compatible object audio carriage using Enhanced AC-3* | P | N for OAMD syntax in E-AC-3; R-claimed for TrueHD | `object_audio_metadata()` syntax/semantics (positions, size, gain, ramps, bed/ISF/dynamic object descriptions) | To fetch on Day 6 (free from etsi.org) |
| S7 | ETSI TS 102 366 (AC-3/E-AC-3) | P | I | EMDF container conventions used by OAMD | To fetch if needed |
| S8 | ITU-R BS.2051 (sound systems), BS.2076 (ADM), BS.2088 (BW64), BS.2125 (S-ADM), BS.2127 (ADM renderer), BS.775 (downmix) | P | N for their own domains | Speaker layouts, ADM export, renderer algorithm, stereo/5.1 downmix coefficients | To fetch Days 6–9 |
| S9 | Dolby, *Dolby Atmos Master ADM Profile v1.0* | P | N for ADM export profile | Constraints for Atmos-compatible ADM BWF | To fetch Day 9 (via archive) |
| S10 | SMPTE RDD 29 (Dolby Atmos *cinema* bitstream), SMPTE ST 2098-2 (IAB) | P / PW | I | Cinema object metadata semantics. **Not TrueHD**; used only for terminology | Not required |
| S11 | Gerzon, Craven, Stuart, Law, Wilson, *The MLP Lossless Compression System*, AES 17th Int. Conf., 1999 | PW | I | Architecture: lossless matrixing, prediction filters, entropy coding, FIFO smoothing | Not obtained; principles known |
| S12 | MLP patents (Craven/Gerzon/Law family, priority 1996–1998, e.g. WO 96/37048, WO 98/16014) | P | I | Lossless matrix and noise-shaping principles. Patents of this age are expected to have expired (not legal advice) | Optional |
| S13 | Matroska codec mapping `A_TRUEHD`, `A_MLP`; ISOBMFF `mlpa` (Dolby *TrueHD in ISO BMFF* note) | P | N for containers | Container integration | Later |
| S14 | SMPTE ST 339 | PW | N for timestamp header | Reproduced in S1 §5.4 | Via S1 |

### Independent implementations

| # | Implementation | Licence | Provenance | Covers | Use in this project |
|---|---|---|---|---|---|
| R1 | FFmpeg `libavcodec/mlpdec.c`, `mlp.c`, `mlpdsp.c`, `mlp_parse.c`, `mlpenc.c` | LGPL-2.1+ | Reverse-engineered | Decoder for FBA/FBB up to 8 channels (substreams 0–2); experimental encoder | **Reference decoder for differential tests** (local build N-126207, 2026-08-18). Not linked; called as an external tool in tests only. Our code is written independently — no LGPL code copied. |
| R2 | `truehd` crate 0.8.1 (2026-12-03) / `truehdd` CLI | Apache-2.0 | Reverse-engineered (author: started from FFmpeg, then a newer decoder) | All four substreams incl. 16-ch presentation, Evolution frames, OAMD (via `oamd` crate), DAMF output | **Second independent decoder**, and the only public evidence for Evolution/OAMD carriage. Optional external oracle only (a prebuilt binary supplied by the user); cannot be built here because Rust is excluded by project policy. Never a dependency. |
| R3 | Cavern (VoidXH) | Custom/OSS | Independent | Atmos rendering, E-AC-3 JOC; TrueHD support unconfirmed | Optional render comparison |
| R4 | Dolby Reference Player, Dolby Media Encoder, Dolby Atmos Renderer | Proprietary | Dolby | Reference decoding / encoding / rendering | **Never a dependency.** User may run manually and supply outputs for comparison. |

### Independent test vectors (obtained)

From the public FFmpeg FATE suite (`fate-suite.ffmpeg.org`), stored in `_refs/vectors/`:

| File | Content (per ffprobe) | Producer |
|---|---|---|
| `atmos.thd` | TrueHD + Atmos, 48 kHz, 24-bit, 7.1 + 16-ch presentation | Commercial encoder (independent of us) |
| `truehd_5.1.raw` | TrueHD 5.1(side), 48 kHz, 24-bit | Commercial encoder |
| `ticket-1726-monocut.thd` | TrueHD mono, 48 kHz | Commercial encoder |
| `spdifenc-branch-padding.thd` | TrueHD stereo, 622 bytes (edge case) | Commercial encoder |
| `luckynight-partial.mlp` | MLP (FBB, DVD-Audio), 44.1 kHz, 16-bit, stereo | Commercial encoder |

These are short. More independent material (e.g. 96/192 kHz, 16-bit, 2-substream
5.1 streams, long-duration Atmos) has to come from the user.

---

## 3. What the public Dolby document does and does not define

Defined (S1): every field of the MLP sync, major sync, `format_info`,
`flags`, `channel_meaning`, `16ch_channel_meaning`, the substream directory and
DRC extra word, segment terminators (`0x348D3`, `0x1234`), the substream parity
and CRC, `restart_sync_word` values per substream (0x31EA/0x31EB/0x31EC), the
restart header's first fields and its CRC, EXTRA_DATA framing and parity, FIFO
model, and the presentation-to-substream mapping (`substream_info`,
`extended_substream_info`).

Not defined (S1 explicitly excludes it): `block_header()` and
`block_data()` contents — i.e. decoding-parameter updates, matrix
coefficients, FIR/IIR filter coefficients and states, Huffman codebooks,
LSB bypass, quantiser step sizes, output shifts, the noise generator, the
lossless-check computation, and the contents of EXTRA_DATA `data()`.

## 4. Algorithm list (to be implemented)

Decoder (per substream, per block, all integer arithmetic):

1. Restart header: channel range, matrix channel count, noise shift/seed, max shift/LSBs/bits, error_protect, lossless check value, channel assignment. Resets decoding parameters to defaults.
2. Block header: optional updates of (a) block size, (b) matrix parameters, (c) output shifts, (d) quantiser step sizes, (e) per-channel FIR/IIR filter parameters, (f) Huffman offsets / codebook / LSB count.
3. Residual decoding: per channel, LSB bypass bits for matrix channels, then Huffman (3 fixed codebooks) or raw-LSB coding with offset.
4. Prediction filter: per channel, FIR (order ≤ 8) + IIR (order ≤ 4), combined order ≤ 8, quantised with step size; reconstruction = residual + rounded prediction.
5. Lossless inverse matrices: up to N primitive matrices, each updating one channel from a linear combination of channels plus noise channels, with optional LSB bypass re-insertion.
6. Output shift per channel, channel assignment re-ordering.
7. Lossless check: per-access-unit parity of the output samples compared with the restart header value.
8. Substream combination for presentations spanning several substreams.

Encoder: the inverse of 1–8 plus analysis (filter design via LPC, matrix
choice, Huffman parameter choice, LSB detection), block segmentation, FIFO /
peak-rate control and access-unit assembly.

Atmos: 16-channel presentation decoding (above), Evolution frame parsing,
OAMD parsing (ETSI TS 103 420), object model, metadata timing alignment,
ADM BWF export, renderer (ITU-R BS.2127).

## 5. Feasibility by requirement

1. **Bitstream infrastructure** — fully specified by S1. Verifiable by parsing the FATE vectors and checking every CRC/parity.
2. **Conventional decoder** — the core algorithm is not normatively documented. Plan: implement from the structure embodied in public independent implementations; prove correctness by bit-exact comparison of decoded PCM with FFmpeg (R1) and `truehd` (R2) on all independent vectors and every presentation. The lossless-check field in the restart header is an in-band check computed by the original encoder, which gives a third, encoder-side verification.
3. **16-channel presentation** — same engine. Differential test against R2 only (FFmpeg does not output it).
4. **Atmos metadata** — OAMD syntax from S6 (public). Carriage (Evolution frames) only from R2 (Apache-2.0, reverse-engineered). We can implement it and test it against R2's output, while labelling it non-normative.
5. **Conventional encoder** — feasible. Interop is shown by R1 and R2 decoding our output bit-exactly. Acceptance by Blu-ray authoring and AVR hardware has to be tested by the user.
6. **Atmos encoder** — four separate parts:
   - OAMD writing: feasible (S6).
   - Evolution framing: feasible only by mirroring the reverse-engineered structure. **Risk:** R2 parses an `EvoProtection` structure. If commercial decoders verify a keyed protection value, an independent encoder cannot generate it, and AVRs would reject or ignore the metadata. This cannot be resolved without Dolby documentation or hardware testing.
   - Spatial coding of >16 objects to ≤16 elements: **blocked** (proprietary, undocumented). Masters with ≤16 elements can be carried without it. A self-designed clustering algorithm could be offered, clearly labelled as non-Dolby.
   - Backward-compatible 7.1/5.1/2.0: feasible using a documented renderer (S8 BS.2127) and BS.775 downmix. Not Dolby-identical, which is expected for any encoder (the downmix is content, not syntax).
7. **Renderer** — feasible per BS.2127. Will not be called a "Dolby Atmos renderer".
8. **Hardware interoperability, Dolby conformance** — **blocked here**: needs licensed conformance streams (S4) and physical equipment.

## 6. Licensing and IP notes (not legal advice)

- Dolby, Dolby TrueHD, Dolby Atmos are trademarks. The project describes compatibility ("decodes Dolby TrueHD streams"); it makes no certification claim and uses no logos.
- The Dolby documents are copyrighted. They stay in `_refs/` (git-ignored) and are cited, not reproduced.
- FFmpeg is used only as an external test oracle. No LGPL source is copied.
- `truehd` (Apache-2.0) may be used as a test dependency. If any structure is derived from it, attribution goes in `NOTICE`.
- Core MLP patents date from 1996–1998 and are expected to have expired. Atmos-era patents (spatial coding, object metadata carriage) are likely in force. Commercial distribution of an Atmos decoder or encoder may need a Dolby licence — the user must clear this.

## 7. Language and toolchain decision

**Revised 2026-12-05 by user directive** (supersedes the Day 1 draft that proposed Rust).

| Item | Choice |
|---|---|
| Primary language | **C++20** (codec engine, parser, encoder, decoder, Atmos, renderer, CLI) |
| Secondary language | **C17** for low-level, ABI-sensitive components: CRC/parity kernels and the public C API header |
| Compilers | **GCC / G++ (MinGW-w64)** only — verified: GCC 16.2.0, MSYS2 UCRT64, target `x86_64-w64-mingw32` |
| Build system | **CMake** (≥ 3.24), generator `MinGW Makefiles`, compilers selected explicitly |
| Version control | Git |
| Target | Windows 11 x64 first; source kept portable to Linux/macOS GCC |
| Forbidden | Rust/Cargo, MSVC, Visual Studio C++ compiler, Clang/LLVM, any Rust-based dependency or build step |

How the requirements that motivated Rust are met in C++20/C17:

- *Memory safety on hostile input*: all bitstream access goes through a bounds-checked `BitReader` that never reads past its span (it latches an overrun flag instead); container sizes derive only from bounded bitstream fields; no raw pointer arithmetic outside `bits` and `crc`; `std::span`/`std::array` instead of pointer+length in C++ code.
- *Integer-overflow policy*: sample arithmetic uses `int64_t` accumulators with explicit, documented wrap/clip points matching the format; GCC `-ftrapv`-style checks are replaced by explicit range checks plus a UBSan trap build (`-fsanitize=undefined -fsanitize-trap=undefined`, supported by MinGW GCC).
- *Fuzzing*: libFuzzer is Clang-only and therefore excluded. A self-contained mutation fuzzer harness (`tests/fuzz/`) built with GCC drives the decoder; AFL++ (`afl-g++-fast` GCC plugin mode) can be used on Linux.
- *C API*: `include/thd/thd.h` is plain C17, `extern "C"`, opaque handles, no exceptions across the boundary.
- *Static runtime*: executables are linked with `-static` so they run outside the MSYS2 shell without `libstdc++-6.dll`/`libgcc_s_seh-1.dll`.

Independent oracle impact: the `truehd`/`truehdd` crates (R2) can no longer be built here, because that would need Rust. FFmpeg (R1) stays the primary differential oracle. The in-band `lossless_check` value in every restart header (computed by the original encoder) is used as a second, encoder-side bit-exactness check, which also covers the 16-channel substream that FFmpeg does not output. If the user supplies a prebuilt `truehdd.exe`, the test suite can use it as an optional external oracle; it is never a build dependency.

Build:

```
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Do not reuse a build directory configured with another compiler; CMake caches the compiler choice. The top-level `CMakeLists.txt` refuses to configure with any compiler other than GNU.

## 8. Findings since Day 1

- **Day 3 — 16-channel syntax.** The 0x31EC substream uses a matrix syntax that S1 does not describe and FFmpeg does not implement (masked coefficients with per-matrix scale, multi-bit LSB bypass, per-access-unit coefficient interpolation). It was taken from R2's source. R2's comments show it was derived from **disassembly of a commercial decoder**. Bitstream facts used for interoperability are generally treated as non-copyrightable, and reverse engineering for interoperability is permitted in many jurisdictions, but this is a legal question for the user. No R2 code is copied; see `NOTICE`.
- **Day 3 — shared channel space.** Substreams of a presentation build on each other (`atmos.thd`: substream 1 codes channels 2–5 and matrixes them with channels 0–1 of substream 0, and so on up to 12 channels in substream 3). This is why decoding presentation *P* means decoding substreams 0..top(*P*).
- **Day 3 — 0x31EB noise table.** Matrices in 0x31EB/0x31EC substreams can add noise from a 256-entry table that no Dolby document publishes. The table appears in R1 and R2. Day 4 will use it with attribution and confirm it through lossless_check.
