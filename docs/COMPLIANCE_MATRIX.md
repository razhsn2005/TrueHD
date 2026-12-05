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

Last updated: Day 1 (2026-12-05). Nothing is implemented yet. Toolchain: C++20/C17, MinGW-w64 GCC, CMake.

| # | Feature | Spec source | Status | Evidence / blocker |
|---|---|---|---|---|
| 1 | Bit reader / writer | — | NI | |
| 2 | MLP sync, check nibble, access_unit_length, input_timing | S1 §4.1 | NI | |
| 3 | Major sync (format_sync, format_info, signature, flags, rate, substreams) | S1 §4.2 | NI | |
| 4 | Major sync CRC-16 | S1 §4.2.10 | NI | |
| 5 | channel_meaning (2/6/8-ch) | S1 §4.3 | NI | |
| 6 | 16ch_channel_meaning | S1 §4.4 | NI | |
| 7 | Substream directory, DRC extra word | S1 §4.5 | NI | |
| 8 | Substream segment, terminators, zero_samples | S1 §4.6 | NI | |
| 9 | Substream parity / CRC-8 | S1 §4.6 | NI | |
| 10 | Restart header (incl. CRC) | S1 §4.7 (partial) + R1/R2 | NI | Fields after `max_matrix_chan` only partly in S1 |
| 11 | EXTRA_DATA framing + parity | S1 §4.8 | NI | |
| 12 | .mlp/.thd file format, SMPTE timestamp header | S1 §5 | NI | |
| 13 | Timing: input/output timing, FIFO model, peak-rate check | S1 §2.7 | NI | |
| 14 | Block header / decoding parameters | AD (R1/R2 only) | NI | Not in any public Dolby doc |
| 15 | Huffman residual decoding, LSB bypass | AD (R1/R2 only) | NI | |
| 16 | FIR/IIR prediction filters | AD (R1/R2 only) | NI | |
| 17 | Lossless matrices, noise generation | AD (R1/R2 only) | NI | |
| 18 | Output shift, channel assignment | AD (R1/R2 only) | NI | |
| 19 | Lossless check | AD (R1/R2 only) | NI | |
| 20 | 2-ch presentation decode | — | NI | |
| 21 | 6-ch presentation decode | — | NI | |
| 22 | 8-ch presentation decode | — | NI | |
| 23 | 16-ch presentation decode (substream 3) | S1 + R2 | NI | |
| 24 | Multi-substream combined presentations | S1 Tables 14–16 | NI | No independent vector yet |
| 25 | 44.1/48/88.2/96/176.4/192 kHz | S1 Table 3 | NI | Only 48 kHz and 44.1 kHz (FBB) vectors available |
| 26 | 16/20/24-bit | — | NI | |
| 27 | Streaming decoder API | — | NI | |
| 28 | Error recovery / resync | S1 §2.8 | NI | |
| 29 | MLP FBB (DVD-Audio) syntax | S3 (L) | NI | Out of scope; FBB parsing only if time allows |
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
| 44 | CLI | — | NI | |
| 45 | C API | — | NI | |
| 46 | Fuzzing | — | NI | |
| 47 | Dolby conformance suite | S4 | AL | Licensed |
| 48 | Hardware (AVR / BD player) interoperability | — | AI | Needs user's equipment |
