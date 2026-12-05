# Feature-Compliance Matrix

Status keys:

- **NI** not implemented
- **PI** partially implemented
- **IU** implemented, unverified (only self-tests)
- **IV** implemented and verified against an independent implementation or independent vectors
- **AD** awaiting authoritative documentation (blocked: no public spec)
- **AL** blocked by licensing
- **AR** awaiting reference-vector verification
- **AI** awaiting independent interoperability testing (hardware / licensed tools)

Source keys refer to `docs/FEASIBILITY.md` §2.

Last updated: Day 5 (2026-12-05). Toolchain: C++20/C17, MinGW-w64 GCC 16.2, CMake.

"Independent vectors" = the four FBA streams from the FFmpeg FATE suite (`atmos.thd`, `truehd_5.1.raw`, `ticket-1726-monocut.thd`, `spdifenc-branch-padding.thd`) plus three Blu-ray streams from the FFmpeg sample archive (`ff7`, `eva`, `vc1`), all produced by commercial encoders.

| # | Feature | Spec source | Status | Evidence / blocker |
|---|---|---|---|---|
| 1 | Bit reader / writer | — | IV (reader) / IU (writer) | Reader parses all independent vectors; writer round-trip tested on 20 000 random fields and used to build synthetic units |
| 2 | MLP sync, check nibble, access_unit_length, input_timing | S1 §4.1 | IV | 4 383 units across the independent vectors frame with no resync; per-file unit counts equal ffprobe packet counts |
| 3 | Major sync (format_sync, format_info, signature, flags, rate, substreams) | S1 §4.2 | IV (syntax) / PI (semantics) | All fields parsed; sampling rate matches ffprobe; presentation semantics are Day 3 |
| 4 | Major sync CRC-16 | S1 §4.2.10 | IV | All 225 major syncs in the independent vectors verify |
| 5 | channel_meaning (2/6/8-ch) | S1 §4.3 | IU | Parsed; values not yet cross-checked against another implementation |
| 6 | 16ch_channel_meaning | S1 §4.4 | IU (consistent) | `atmos.thd`: 12 channels = LFE + 11 objects, matching the 12 channels coded by substream 3; no independent tool reports these fields |
| 7 | Substream directory, DRC extra word | S1 §4.5 | IV (directory) / IU (DRC word) | End pointers and restart_nonexistent consistent on every independent unit; no vector uses the DRC word |
| 8 | Substream segment, terminators, zero_samples | S1 §4.6 | IV (segments) / IU (terminators) | 8 982 independent segments end exactly at their boundary; no independent vector contains a terminator |
| 9 | Substream parity / CRC-8 | S1 §4.6 | IV | Every segment with crc_present verifies on all independent vectors; S1 bit-serial algorithm confirmed |
| 10 | Restart header (incl. CRC) | S1 §4.7 + R2 (DRC sub-fields) | IV | 449 independent restart headers, all CRCs verify, including 0x31EC |
| 11 | EXTRA_DATA framing + parity | S1 §4.8 | IV (limited) | Length nibble and parity verify on the 3 EXTRA_DATA instances in `atmos.thd`; payload not parsed |
| 12 | .mlp/.thd file format, SMPTE timestamp header | S1 §5 | IV (plain) / IU (SMPTE) | No independent SMPTE-header vector |
| 13 | Timing: input/output timing, FIFO model, peak-rate check | S1 §2.7 | IV (consistency) | Delays positive; FIFO ≤ 120 000 B; measured peak rate ≤ declared peak on all vectors; splice points detected |
| 14 | Block header / decoding parameters | AD (R1/R2 only) | IV (syntax) | Exact-length parse of every independent segment incl. 0x31EC; not normative |
| 15 | Huffman residual decoding, LSB bypass | AD (R1/R2 only) | IV (syntax) | As row 14; codebooks match the R2 tree |
| 16 | FIR/IIR prediction filters | AD (R1/R2 only) | IV | 3 623 lossless_check intervals; bit-exact vs FFmpeg on 21 decodes |
| 17 | Lossless matrices, noise generation | AD (R1/R2 only) | IV (0x31EA/0x31EB) / IU (0x31EC) | 0x31EA noise channels and 0x31EB dither table verified by lossless_check (matrix noise shifts 6–9 in use); 0x31EC matrices/interpolation have no independent check yet |
| 18 | Output shift, channel assignment | AD (R1/R2 only) | IV | Lossless_check + FFmpeg; channel identity confirmed by matching FFmpeg's side/back channel placement |
| 19 | Lossless check | AD (R1/R2 only) | IV | 3 623/3 623 intervals match on independent streams |
| 20 | 2-ch presentation decode | — | IV | Bit-exact vs FFmpeg on 7 streams; lossless_check of substream 0 |
| 21 | 6-ch presentation decode | — | IV | Bit-exact vs FFmpeg (5.1 and mono-in-6ch); lossless_check |
| 22 | 8-ch presentation decode | — | IV | Bit-exact vs FFmpeg for 7.1 (`atmos.thd`) and 6.1 (`eva`); lossless_check of `eva` substream 2 |
| 23 | 16-ch presentation decode (substream 3) | S1 + R2 | IU / AR | Decodes; plausible levels; LFE equals 7.1 LFE. **Unverified**: only one Atmos vector, with a single restart interval (no lossless_check comparison possible) and no independent 16-ch decoder available |
| 24 | Multi-substream combined presentations | S1 Tables 14–16 | IV (up to 8-ch) | All vectors build presentations across substreams (0+1, 0+1+2); bit-exact vs FFmpeg |
| 25 | 44.1/48/88.2/96/176.4/192 kHz | S1 Table 3 | IV (48 kHz) / IU (others) | All rates are parsed and decoded (rate only changes the access-unit length); only 48 kHz FBA streams are available as independent vectors |
| 26 | 16/20/24-bit | — | IV (16-in-24, 24) / IU (20) | Decoder output is 24-bit; 16-bit and 20-in-24 output written only when lossless. FF7/Eva (16-bit material) written as 16-bit files are bit-exact vs FFmpeg. No 20-bit independent vector |
| 27 | Streaming decoder API | — | IV | `thd::Decoder` push/next/next_unit; chunked = whole; output bit-exact vs FFmpeg |
| 28 | Error recovery / resync | S1 §2.8 | IU | Resync, concealment, measured gap fill (timeline preserved, all undamaged samples identical to the clean decode), lost intervals marked unverifiable; tested by corrupting independent vectors. No independently damaged reference streams |
| 29 | MLP FBB (DVD-Audio) syntax | S3 (L) | NI | Out of scope. FBB streams are detected and skipped, never mis-parsed (tested on `luckynight-partial.mlp`) |
| 30 | Evolution frames (EXTRA_DATA payload) | AD (R2 only) | NI | Reverse-engineered only |
| 31 | OAMD parsing | S6 | NI | Applicability to TrueHD per R2 |
| 32 | Object model / metadata timeline | — | NI | |
| 33 | Recovery of original (pre-spatial-coding) objects | — | **Not possible** | Not present in the bitstream |
| 34 | ADM BWF export | S8, S9 | NI | |
| 35 | DAMF export | AD | NI | No public spec |
| 36 | Conventional encoder (MLP coding, AU assembly) | S1 + engine | NI | |
| 37 | Encoder downmix presentations (2-ch, 6-ch substreams) | S8 BS.775 | NI | |
| 38 | Encoder FIFO / peak-rate control | S1 §2.7 | NI | |
| 39 | Atmos encoder: OAMD writing | S6 | NI | |
| 40 | Atmos encoder: Evolution framing | AD | NI | `EvoProtection` semantics unknown — possible hard blocker |
| 41 | Atmos encoder: spatial coding (>16 objects) | AD / AL | NI | Proprietary Dolby algorithm |
| 42 | Atmos encoder: backward-compatible presentations | S8 | NI | Via BS.2127 renderer (not Dolby-identical) |
| 43 | Renderer (BS.2127-based), layouts 5.1 … 9.1.6 | S8 | NI | |
| 44 | CLI | — | PI | `info`, `verify`, `inspect`, `scan`, `decode` (WAV/W64/RF64/raw, all presentations, exit codes). Encode/render: later days |
| 45 | C API | — | PI (decoder) | `include/thd/thd.h`: opaque handle, versioned structs, frames, labels, report; static lib + DLL; C17 header test and C example run in CTest; bit-exact vs C++ decoder. No encoder/renderer API yet |
| 46 | Fuzzing | — | NI | |
| 47 | Dolby conformance suite | S4 | AL | Licensed |
| 48 | Hardware (AVR / BD player) interoperability | — | AI | Needs user's equipment |
| 49 | WAV output (RIFF, WAVE_FORMAT_EXTENSIBLE, masks) | Microsoft WAVE / EXTENSIBLE | IV | Byte-level header tests; FFmpeg reads back bit-exact with correct layout on all 7 vectors |
| 50 | RF64 output (ds64, in-place promotion from WAV) | EBU Tech 3306 | IV (small) / IU (> 4 GiB) | Header fields tested; FFmpeg reads back bit-exact. Sizes above 4 GiB tested by simulated sizes only (no multi-GB fixture) |
| 51 | W64 output | Sony Wave64 | IV (small) / IU (> 4 GiB) | GUIDs, 64-bit sizes, 8-byte alignment tested; FFmpeg reads back bit-exact |
| 52 | All-presentations single-pass decode | — | IV | Each presentation equals its individual decode; 2/6/8-ch outputs bit-exact vs FFmpeg |
| 53 | Timeline: splices, gaps, zero_samples, concealment | S1 §2.7 | IU | Splice vector: discontinuity reported, not filled; damage: measured fill. zero_samples has no independent vector |
| 54 | Error/exit-code reporting | — | IU | Exit codes 0/2–7/10–13 documented; lossless failure reproduced by a crafted bit change with repaired parity/CRC |
