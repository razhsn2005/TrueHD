# Gate E0 · Standalone TrueHD FBA encoder design

Baseline `v0.5.1` (`36bcc4c`). Windows 11 x64, GCC/MinGW-w64 `x86_64-w64-mingw32`, C17/C++20 and CMake. Produce elementary FBA with sample-exact recovery of the full input presentation, including the final partial frame. Use only project code and the toolchain at runtime. FFmpeg and ffprobe are independent test tools.

| Blu-ray-class target | Samples per AU (N) | Input precision | Layouts |
| --- | ---: | --- | --- |
| 48 kHz | 40 | 16, 24 | stereo, 5.1 back, 5.1(side), 7.1 |
| 96 kHz | 80 | 16, 24 | same four |
| 192 kHz | 160 | 16, 24 | stereo, 5.1 back, 5.1(side) |

The encoder writes elementary `.thd` only. Lower presentations use direct channel subsets. Phase 1 excludes Dolby Atmos, OAMD, 16-channel EC, DAMF, ADM BWF, fold-down downmix, undo matrices for nested presentations, DRC gain generation, DVD-Audio FBB, Matroska muxing, Dolby certification and HMAC signing. Matroska stream copy is an external interoperability test. Include profile rejection tests for 192 kHz 7.1 at both depths and apply E4 limits to every supported combination (`README.md:11-13`).

S1 refers to the 2018 *Dolby TrueHD (MLP) High-Level Bitstream Description* in `_refs/dolby/truehd_hlbd.pdf` and its local text extraction. It covers external syntax. Internal arithmetic below follows this decoder (`docs/FEASIBILITY.md:12-14`, `docs/FEASIBILITY.md:43`). `_refs/dolby/` also contains Atmos material and `_refs/vectors/` holds elementary and container references, including `truehd_5.1.raw`, `atmos.thd` and `samples/`. See `tests/vectors.hpp:36` and `docs/reports/day08a_profiles.md:9-24` for coverage. The tree has no separate `refs/`, `ROADMAP.md` or `CLAUDE.md`.

## Boundaries and file plan

Build `thd_enc` as a separate static C++20 target with a private dependency on `thd_core` (already links C17 `thd_crc`). The resulting archives are `libthd_enc.a`, `libthd_core.a` and `libthd_crc.a`. CRC sources live in `src/core/`. Keep input containers in the CLI/PCM layer. Pass fixed-format interleaved frames into an encoder instance, buffer complete AUs, finish once to trim and drain, return status and failing AU on error. The CLI links the encoder. An optional C17 `thd_enc_*` facade can live in its own archive and header. Preserve the decoder targets and the exact 14 `libthd.dll` exports declared in `include/thd/thd.h:150-178`. The existing DLL export table matches. Build graph anchors are `CMakeLists.txt:55-90` and `CMakeLists.txt:103-109`.

### File plan for E1–E4

| Role | Files |
| --- | --- |
| Share directly | `src/core/bits.hpp`, `src/core/crc.h`, `src/core/crc.c`, `src/core/crc_tables.inc`, `src/core/major_sync.hpp`, `src/core/major_sync.cpp`, `src/core/access_unit.hpp`, `src/core/presentation.hpp`, `src/core/presentation.cpp`, `src/core/mlp.hpp`, `src/core/mlp_syntax.cpp`, `src/core/mlp_dsp.hpp`, `src/core/mlp_dsp.cpp`, `src/pcm/pcm_writer.hpp`, `src/pcm/pcm_writer.cpp` |
| Read-back and verification | `src/core/access_unit.cpp`, `src/core/stream.cpp`, `src/core/parser.cpp`, `src/core/decoder.cpp`, `src/container/matroska_demux.cpp`, `tests/cli_pipe.hpp`, `tests/cli_test.hpp` |
| New E1 | `src/enc/encoder.hpp`, `src/enc/encoder.cpp`, `src/enc/bitstream.hpp`, `src/enc/bitstream.cpp`, `src/pcm/pcm_reader.hpp`, `src/pcm/pcm_reader.cpp`, `tests/test_encoder.cpp`, `tests/test_pcm_reader.cpp` |
| New E2 | `src/enc/predictor.hpp`, `src/enc/predictor.cpp`, `src/enc/residual.hpp`, `src/enc/residual.cpp`, `src/enc/matrix.hpp`, `src/enc/matrix.cpp` |
| New E3 | `src/enc/topology.hpp`, `src/enc/topology.cpp`, `tests/test_encoder_profiles.cpp` |
| New E4 | `src/enc/pacer.hpp`, `src/enc/pacer.cpp`, `tests/test_encoder_timing.cpp` |
| Future integration edits | `CMakeLists.txt`, `tests/CMakeLists.txt`, `tools/cli/main.cpp` |
| Optional API | `include/thd/thd_enc.h`, `src/enc/enc_capi.cpp` |

Use `tests/test_bits.cpp`, `tests/test_crc.cpp`, `tests/test_access_unit.cpp` and `tests/test_mlp_syntax.cpp` to anchor bit-level unit tests. Use `tests/test_timeline.cpp` for parser timing cases, `tests/test_pcm.cpp` for container fixtures and `tests/test_cli_pipes.cpp` for binary CLI I/O. Keep any encoder analysis and packer code under `src/enc/`.

Reuse `BitWriter::put`, `put_signed`, `align(16)` and `patch`. Validate field ranges before packing, check `error()` and patch results. Only flushed bytes are patchable. For a partial restart byte, finish a copy for CRC calculation and append the CRC at the original bit position (`src/core/bits.hpp:112-193`, `tests/test_mlp_syntax.cpp:22-40`). The existing CRC tables suffice. Mirror the parser's state transitions in the writer and use the existing DSP on scratch state to check proposed coding decisions.

### PCM reader

The existing PCM layer supplies `Format`, speaker bits, mapping and output sinks (`src/pcm/pcm_writer.hpp:20-67`, `src/pcm/pcm_writer.hpp:97-130`). Add a bounded little-endian chunk reader with 64-bit offsets, checked additions/multiplications and whole-frame reads.

- Accept RIFF/WAVE PCM tag 1 or extensible PCM GUID. Validate fmt size, valid bits, rate, channels, block alignment, byte rate and mask. Walk unknown chunks including JUNK/LIST with even-byte padding. Resolve RF64 sentinel lengths via ds64 including table entries. For W64 match RIFF/WAVE/fmt/data GUIDs, subtract the 24-byte chunk header from inclusive sizes and advance on 8-byte boundaries. Mirror `src/pcm/pcm_writer.cpp:28-56` and `src/pcm/pcm_writer.cpp:202-249`. Reject truncated chunks, incomplete frames, float, conflicting or ambiguous layouts and unsupported precision.
- Require raw rate, format and layout. Define raw order as ascending WAVE mask bits. Assume L/R for unmasked stereo and require an explicit layout for ambiguous multichannel files. Invert `map_channels` by assigning file slot k to internal slot `order[k]`. Validate a one-to-one mapping (`src/pcm/pcm_writer.cpp:121-185`).
- Normalize to signed 24-bit values in int32. Multiply signed s16le by 256, sign-extend packed s24le, and require s32le to be MSB-aligned with eight zero low bits before arithmetic shift by 8. Check all additional unused bits for narrower declared precision. Reject any precision loss. This reverses `src/pcm/pcm_writer.cpp:313-330`. FBA has no direct source-depth field (`docs/reports/day08a_profiles.md:11`).

## Wire contract

Fields below are in transmission order, MSB first. A number after a field gives its unsigned width, `sN` denotes signed two's complement. Writer choices are identified separately from parser checks.

### AU framing and integrity

1. Write `check_nibble 4 | access_unit_length 12 | input_timing 16`. Length counts all 16-bit words including this header, maximum 4095 words or 8190 bytes. Input time counts sample periods modulo 65536. A major AU carries `format_sync` at byte 4 as the first field of major_sync_info. A minor goes straight to the directory and inherits the last major. Start at a major. Lock requires a valid major CRC (`src/core/access_unit.cpp:22-70`, `src/core/stream.cpp:20-77`).
2. For each substream write `extra_substream_word 1 | restart_nonexistent 1 | crc_present 1 | reserved 1 | end_ptr 12`. Optional extra word is `gain s9 | time 3 | reserved 4`. Choose flags `0010` on majors and `0110` on minors. Each pointer counts cumulative words from just past the entire directory, including segment check bytes. Require increasing ends within the AU. The parser permits equal ends with CRC disabled. The encoder always emits a nonempty checked segment. S1 also excludes first word `0xF872` after a minor directory (`src/core/access_unit.cpp:72-114`, `_refs/dolby/truehd_hlbd.txt:1478-1495`).
3. After length, time and pointers are final, set the initially zero high nibble to `0xF XOR xor_nibbles(header) XOR xor_nibbles(directory)`. Coverage skips major_sync_info and segment bytes. The splitter requires total XOR 15 (`src/core/access_unit.cpp:93-98`, `src/core/stream.cpp:71-76`).
4. Append `substream_parity 8 | substream_CRC 8` to every segment. Both cover the same segment bytes including zero alignment and any terminator. Parity is byte XOR with 0xA9. CRC uses polynomial 0x163 and initial 0xA2. Use the direct MSB-first shift-in kernels, without final augmentation or reflection (`src/core/crc.h:25-48`, `src/core/crc.c:6-55`, `src/core/access_unit.cpp:109-127`).
5. Omit EXTRA_DATA. The region from the final end pointer to AU end is padding if its first word is zero. Otherwise the high nibble and 12-bit length must XOR by nibbles to 15, total bytes `T=2*(length+1)` must be at least 4 and fit the region. Byte T−1 equals 0xA9 XOR bytes 2 through T−2, relative to that region (`src/core/access_unit.cpp:130-153`).

### Major sync

Use the 28-byte base header. The following rows concatenate in order (`src/core/major_sync.hpp:13-17`, `src/core/major_sync.cpp:102-166`).

| Bytes | Fields |
| --- | --- |
| 0–7 | `format_sync 32 = 0xF8726FBA`, `format_info 32` |
| 8–13 | `signature 16 = 0xB752`, `flags 16`, `reserved 16` |
| 14–17 | `variable_rate 1`, `peak_data_rate 15`, `substreams 4`, `reserved 2`, `extended_substream_info 2`, `substream_info 8` |
| 18–25 | `reserved 6`, control enables 2/6/8 each 1, `reserved 1`, `drc_start_up_gain s7`, 2ch dialogue/mix 6/6, 6ch dialogue/mix/source 5/6/5, 8ch dialogue/mix/source 5/6/6, `reserved 1`, `extra_channel_meaning_present 1` |
| 26–27 | `major_sync_info_CRC 16`, big-endian `thd_crc16_major_sync` over preceding 26 bytes, polynomial 0x1002D, initial 0 |

Clear reserved fields, extensions, DRC controls, gain and source formats. Proposed defaults are dialogue 31 and mix level 15 (85 dB) for each slot. If byte 25 bit 0 were set, the CRC would move past `2*((byte26>>4)+1)` extension bytes (`src/core/major_sync.cpp:64-73`, `_refs/dolby/truehd_hlbd.txt:1200-1266`). Set variable_rate for variable delivery, flags bit 15 only for constant FIFO delay, bit 11 clear for Table 10. Peak units are 1/16 bit per sample period (`src/core/major_sync.hpp:93-109`, `_refs/dolby/truehd_hlbd.txt:1085-1106`).

Use `FormatInfo::pack()`. Bits 31..28 are frequency code 0/1/2 for 48/96/192 kHz respectively. Codes 8/9/A are the decoder's 44.1 family. Bits 27/26 are multichannel types 6/8, 25..24 reserved, 23..22 modifier 2, 21..20 modifier 6, 19..15 assignment 6, 14..13 modifier 8 and 12..0 assignment 8. Clear both types and all modifiers for these profiles. See E3 for assignments (`src/core/major_sync.cpp:8-54`).

Repeat a major every 8..128 AUs. Only AUs 0 and 1 may be consecutive majors. Keep format_info, substream_info and count constant. The parser counts changes and checks spacing between observed majors (`src/core/parser.cpp:48-72`, `_refs/dolby/truehd_hlbd.txt:379-393`).

### Restart header and block grammar

Every segment begins with a restart exactly on majors. Each block starts with `0` for inherited parameters, `10` for a block header, or `11` for restart_header followed by block header. The first two bits precede the restart CRC coverage. Allowed sync words by substream are 0 → 0x31EA, 1 → 0x31EA or 0x31EB, 2 → 0x31EB, 3 → 0x31EC. The first word is therefore 0xF1EA or 0xF1EB in scope (`src/core/mlp_syntax.cpp:190-204`, `src/core/mlp_syntax.cpp:486-519`).

```text
restart_sync_word 14 | output_timing 16 | min_chan 4 | max_chan 4 | max_matrix_chan 4
noise_shift 4 | noise_seed 23 | max_shift s4 | max_lsbs 5 | max_bits 5 | max_bits_2 5
error_protect 1 | lossless_check 8 | reserved 16 | ch_assign[0..M] each 6 | restart_header_CRC 8
```

- Coded channels are inclusive `min_chan..max_chan`. The special `min_chan=max_chan+1` carries zero residual channels. Larger gaps fail. `M=max_matrix_chan` is at most 13 for EA, 15 for EB. Require a permutation of 0..M for ch_assign. EB implies noise_type true. The reserved word exposes bit 15 high-resolution timing, bit 12 heavy DRC and, when enabled, bits 11..3 signed gain and 2..0 time. Emit zero. The parser reads the four maxima without enforcing their semantics. The bounds proposed here are encoder choices. Full normative meanings of the two max_bits fields are unavailable in S1 (`src/core/mlp.hpp:58-88`, `src/core/mlp_syntax.cpp:201-234`).
- CRC covers exactly `113 + 6*(M+1)` bits starting at segment bit 2, through the last assignment. Use `thd_crc8_restart_bits`, polynomial 0x11D, initial 0. Reset state at each restart after saving the previous lossless accumulator. Defaults are presence 0xFF, blocksize 8, zero matrices, shifts, quantization and filter histories, coded channels with offset 0, book 0 and huff_lsbs 24. Reload seed (`src/core/mlp_syntax.cpp:84-110`, `src/core/mlp_syntax.cpp:235-253`).
- In a block header, read a change bit only for enabled parameters. Mask 0x01 gates replacing the presence mask with 8 bits, effective immediately. Then 0x80 gates blocksize (9 bits, 8..N), 0x40 matrix, 0x20 output shifts (s4 for 0..M, use 0..7), 0x10 quant_step_size (4 bits for **0..max_chan**). Each **min_chan..max_chan** then has a channel-change bit. When set, masks 0x08, 0x04, 0x02 gate FIR, IIR and signed 15-bit huff_offset updates, followed unconditionally by codebook 2 and huff_lsbs 5. Preserve omitted state across blocks and minors (`src/core/mlp.hpp:46-56`, `src/core/mlp_syntax.cpp:286-309`, `src/core/mlp_syntax.cpp:403-453`).
- Set error_protect=0. If set, a 16-bit length counts from its own start through block data, then an unchecked 8-bit block_header_CRC follows. After each block write last_block_in_segment, 1 only on the last. Sum block sizes to N. Limit EA to four blocks and EB to two. Pad **once** with zeros to 16 bits (`src/core/mlp_syntax.cpp:521-560`).
- Hold the last AU until EOF. Zero-fill a partial frame. Append a 32-bit terminator in every final segment after alignment, before parity/CRC. Write `0x348D3/18`, then `1/1, added_samples/13` for 1..N−1 added rows or `0/1, 0x1234/13` for exact frames. The parser recognizes this optionally and requires exact consumption. The decoder trims per presentation top (`_refs/dolby/truehd_hlbd.txt:1512-1537`, `src/core/mlp_syntax.cpp:562-581`, `src/core/decoder.cpp:173-185`).

### Residual codes and reconstruction

For each sample read bypass values in primitive matrix order, then residuals in ascending coded-channel order. Let `q=quant_step_size`, `L=huff_lsbs`, `b=L-q`, `j=codebook`, `h=huff_offset` (−16384..16383). For books 1..3 the parser requires `q<=L<=24` for EA/EB. Book 0 permits the whole 5-bit L field and consumes no low bits when b≤0. Restrict the writer to `0<=q<=15` and `q<=L<=24` for every book. Recompute offsets on a change to q or the channel (`src/core/mlp_syntax.cpp:73-82`, `src/core/mlp_syntax.cpp:302-308`, `src/core/mlp_syntax.cpp:444-479`).

```text
s = b + (j == 0 ? -1 : 2-j)
offset = wrap32(h - (j ? 7*2^b : 0) - (s >= 0 ? 2^s : 0))
residual = wrap32((symbol*2^b + low + offset)*2^q)
```

Here `^` denotes exponentiation. Book 0 has implicit symbol 0. Otherwise the VLC yields a zero-based table index. Read low as b unsigned bits, zero for b=0. Use `compute_sign_huff_offset` and `kHuffmanCodebooks[j-1][symbol]` directly. The decoder peeks up to nine bits and rejects invalid or truncated codes. The following table lists MSB-first `code/length` in decimal (`src/core/mlp_syntax.cpp:15-70`, `tests/test_mlp_syntax.cpp:15-18`).

| Book | Symbols 0..6 | From symbol 7 | Remaining seven codes |
| --- | --- | --- | --- |
| 1 | 1/9, 1/8, 1/7, 1/6, 1/5, 1/4, 1/3 | 4/3, 5/3, 6/3, 7/3 | 3/3, 5/4, 9/5, 17/6, 33/7, 65/8, 129/9 |
| 2 | same | 2/2, 3/2 | same |
| 3 | same | 1/1 | same |

#### FIR and IIR

Read order u4 (FIR 0..8, IIR 0..4, total ≤8). Zero ends the update. Otherwise read prediction shift u4, coefficient width w u5 and coefficient shift a u3. Require 1≤w≤16 and w+a≤16. Each tap is `signed(w)*2^a`. A state-present bit follows. Only IIR may carry state, with width and shift each u4 then one signed value per tap scaled by that power of two, zero for width zero. Both active filters require the same prediction shift. IIR alone supplies it. Limit updates to once per filter per channel per AU (`src/core/mlp.hpp:37-40`, `src/core/mlp_syntax.cpp:257-301`).

Use signed arithmetic right shifts (floor), 64-bit products and sums, and explicit two's-complement narrowing. The decoder wraps 64-bit arithmetic and takes low 32 bits on wrap32. Reject encoding candidates needing overflow. With newest state at index 0 and `mask(q)=~((1u<<q)-1)`, reconstruct as follows.

```text
pred = (dot(fir_state,fir_coeff) + dot(iir_state,iir_coeff)) >> shift
x = wrap32(pred + residual) & mask(q)
push FIR x
push IIR wrap32(x - pred)
```

The IIR input subtracts the **unmasked** prediction. Histories advance even at order zero. For aligned target x the inverse residual is `x - (pred & mask(q))` with a sign-extended mask. At q=2 and pred=−1 the aligned prediction is −4. Truncation toward zero would miss by four (`src/core/mlp_dsp.cpp:12-27`, `src/core/mlp_dsp.cpp:54-83`).

#### Matrix, noise and output

Higher substreams see the shared **filtered, pre-matrix** rows. Each substream rematrices its private copy. Apply primitives sequentially in place. Allow one matrix update per AU. EA/EB use count u4 (0..8), then per primitive output u4 ≤M, fraction f u4 ≤14 and bypass width u1. For each source, a presence bit selects a signed (f+2)-bit value v or zero. Store `C=v*2^(18-f)`. EA has sources 0..M+2. EB has 0..M followed by matrix_noise_shift u4 per primitive (`src/core/decoder.cpp:90-104`, `src/core/mlp.hpp:108-115`, `src/core/mlp_syntax.cpp:312-340`).

- EA generates two sources per sample. With seed z and `r=(z>>7)&0xffff`, use signed low bytes of `z>>15` and r times `2^noise_shift`. Advance to `((z<<16) XOR r XOR (r<<5)) & 0x7fffff`.
- EB fills D entries once per AU, D the least power of two ≥N. Each entry is `kDitherTable[t]` with `t=(z>>15)&255`, then `z=((z<<8) XOR t XOR (t<<5)) & 0x7fffff`. For zero-based primitive k and AU sample n, a nonzero matrix_noise_shift m adds `dither[((count-k)*(2*n+1)+n)&(D-1)] * 2^(11+m)` to the dot product. Choose zero EA noise coefficients and zero EB m.
- Compute `row[out]=wrap32((wrap32(acc>>18) & mask(q[out])) + bypass)`, where acc is the coefficient dot product including any noise. Bypass follows masking. Output v is the row value shifted left by output_shift with unsigned 32-bit wrap (negative shift decodes as arithmetic right and warns). Write v to `ch_assign[c]` (`src/core/mlp_dsp.cpp:86-139`, `src/core/mlp_dsp.cpp:150-165`).
- For each substream accumulate from zero over all reconstructed samples, including padded rows. XOR `(uint32(v)&0xffffff) << (c&7)` using the **pre-permutation index** c and **post-shift value** v. Write XOR of the accumulator's four bytes into the **next** restart's lossless_check. Use zero for the first. Only valid preceding intervals of presentation tops compare. The final interval requires external PCM comparison (`src/core/mlp_dsp.hpp:55-60`, `src/core/mlp_syntax.cpp:245-253`, `src/core/decoder.cpp:134-150`, `src/core/decoder.cpp:363-375`).

## E1 · Literal stereo at 48 kHz

Use one EA substream, min/max/M = 0/1/1, identity assignment, seed 0x123456, noise_shift and max_shift zero, all three 5-bit maxima 24. Start with majors every eight AUs. Use one 40-frame block, no filters or matrices, default book 0, h=0 and L=24. Set q=8 on both 16-bit channels and retain q=0 for 24-bit. Write each signed source sample plus `2^(depth-1)` as **unsigned** depth bits, interleaved L,R. Reconstruction restores the 24-bit domain. The existing literal fixture illustrates the 24-bit case (`tests/test_decoder.cpp:50-76`).

| Non-audio bits inside the checked segment | 16-bit | 24-bit |
| --- | ---: | ---: |
| Major prefix 11 + restart (113 fixed + 12 assignment + 8 CRC) | 135 | 135 |
| Presence unchanged, size change + 9-bit 40, matrix and output unchanged, q change flag, two channel flags clear | 16 | 16 |
| Explicit q values | 8 | 0 |
| Last=1 and alignment | 1 + 0 | 1 + 8 |
| Major total | 160 | 160 |
| Minor total (inherit prefix 0, last=1, 14 pad) | 16 | 16 |

Audio is `40*2*depth/8` bytes. Major overhead is 4 header + 28 major + 2 directory + 20 inside segment + 2 checks = 56 bytes. Minor overhead is 4 + 2 + 2 + 2 = 10. Add 4 bytes to the final AU of either kind.

| Depth | Audio B | Major B (words) | Minor B (words) | Final major / minor B | Eight-AU mean B, excluding terminator | Mean bit/s |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 16 | 160 | 216 (108) | 170 (85) | 220 / 174 | 175.75 | 1,687,200 |
| 24 | 240 | 296 (148) | 250 (125) | 300 / 254 | 255.75 | 2,455,200 |

For K>0 AUs, total bytes are `K*(audio+10)+46*ceil(K/8)+4`. Use output `i*40`, input `i*40-40`, each modulo 65536. A major's directory word is `0x205B` at 16 bits or `0x2083` at 24 bits. A minor's is `0x6052` or `0x607A`. Add two words to the final directory pointer. FIFO peak is at most 300 bytes. When K > 1 the measured peak is the ordinary major size ×9600 bit/s. Declare peak fields 692 and 948 respectively even for a single terminal AU, which has no measured pair. Reject empty PCM without emitting an AU. Set flags 0x8000, variable_rate=1, format_info=0x00008001, substream_info=0x14. Require byte-exact source recovery, valid checks and clean framing before E2.

## E2 · Compression search

1. Retain the literal path as a cost bound. For each candidate block and channel, OR unsigned sample patterns and count trailing zeros, capped at 15 (all zero permits 15). Test lower q where matrix or residual constraints require it. Never discard a nonzero bit.
2. Try reversible integer lifting before prediction. For example encode `A'=A-B`, B unchanged, decode A with the primitive `A'+B` at f=0. Invert a sequence in reverse order. For fractional lifts use the exact decoder floor and mask, and require sample-by-sample inverse equality. Reject out-of-range intermediates or split-dependent changes that violate the AU update limit.
3. Estimate FIR orders 1..8 from autocorrelation via Levinson–Durbin, with order zero always available. Stop on zero energy, singular or unstable estimates. Quantize taps for legal shifts and widths, replay from actual histories using the integer predictor and compare reconstructed samples. Floating point only proposes taps. Start with IIR disabled. Carry the chosen histories across blocks and AUs.
4. For each book and b=0..24−q let `u=residual/2^q`, `A=offset(h=0)` and S be 1,18,16,15 for books 0..3. Intersect signed-15 h with `[max(u)-A-S*2^b+1, min(u)-A]`. For each feasible h, `t=u-A-h`, `symbol=t>>b`, `low=t mod 2^b`. Minimize total VLC lengths plus b per sample and parameter bits. Evaluate only endpoints, previous h and both sides of symbol transitions to avoid scanning equivalent offsets. Reject invalid symbols. Count an explicit offset update when reverting to zero.
5. Compare whole blocks and legal partitions with minimum eight rows. Keep separate candidate parameter states, histories and remaining update allowances. Count change flags, coefficient/state bits, bypass, last flags, word padding, checks and directory. Replay the winner through the same writer and decoder DSP and check predicted size and PCM before advancing state. Break ties deterministically in favor of fewer changes.

## E3 · Nested presentations

Substream 0 always supplies 2ch. For substream_info bits 3..2, 0 is illegal, 1 copies 2ch, 2 selects stream 1 and 3 selects 0+1. Bits 6..4 equal to 0 are illegal, 1 copies 2ch, 2/3 copy 6ch with masks 2/3, 4..7 select their binary stream masks with top 2. Clear bit 7 and low two bits. A legal slot needs its top index below the substream count. Copies inherit labels. The 2ch modifier maps 0..3 to stereo, Lt/Rt, binaural, mono. For surround content modifiers mean unspecified, no surround encoding, EX/IIx, IIz. Table 7 bits 0..4 add L/R, C, LFE, Ls/Rs, Tfl/Tfr. Table 10 also offers Lb/Rb at bit 6. Flag 11 would select Table 11 with bits 5..12 reserved. Cap label counts at six and eight (`src/core/presentation.cpp:16-72`, `src/core/presentation.cpp:149-235`).

| Input | WAVE mask | Streams / substream_info | Assignment 6 / 8 | Coded min..max and M by stream | Best output in decoder order |
| --- | --- | --- | --- | --- | --- |
| 2.0 | 0x003 | 1 / 0x14 | 0x01 / 0x01 | 0..1 M1 | L R |
| 5.1(side) | 0x60F | 2 / 0x3C | 0x0F / 0x0F | 0..1 M1 → 2..5 M5 | L R C LFE Ls Rs |
| 5.1 back | 0x03F | 3 / 0x7C | 0x07 / 0x47 | 0..1 M1 → 2..3 M3 → 4..5 M5 | L R C LFE Lb Rb |
| 7.1 | 0x63F | 3 / 0x7C | 0x0F / 0x4F | 0..1 M1 → 2..5 M5 → 6..7 M7 | L R C LFE Ls Rs Lb Rb |

Use EA → EA → EB as needed. For each stream, write identity `ch_assign[c]=c` for every output index from 0 through M, including lower-stream columns. Write the same output clock in every restart and fold the preceding interval's separate lossless accumulator for each presentation top. Keep matrices disabled in nested streams, and give each coded channel exactly one owner. Higher streams read the lower streams' filtered columns from the shared buffer. Their private rematrix and output steps cannot alter those columns (`src/core/mlp_syntax.cpp:201-253`, `src/core/decoder.cpp:90-125`, `src/core/mlp_dsp.cpp:150-165`).

For 5.1 back, Table 7 cannot represent Lb/Rb. Substream 1 carries C and LFE and provides 3.1 using assignment `0x07`. Substream 2 adds Lb and Rb with assignment `0x47`. The 8ch slot thus carries six channels with the original back labels. For 5.1(side), substream 1 ends in Ls/Rs and the 8ch slot copies the 6ch slot.

For 7.1, the 2ch/6ch/8ch slots output L R, L R C LFE Ls Rs, and L R C LFE Ls Rs Lb Rb respectively. The local independent `atmos.thd` reference confirms coded ranges 0–1, 2–5 and 6–7, with identity assignments for those three streams. CLI raw preserves decoder order. WAV, RF64 and W64 use ascending speaker-mask order by default, so 7.1 becomes L R C LFE Lb Rb Ls Rs. Default WAVE masks are shown above. With `--keep-order`, the unsorted 7.1 WAVE output keeps decoder order and clears its mask (`src/core/presentation.cpp:43-72`, `src/pcm/pcm_writer.cpp:121-185`, `tools/cli/main.cpp:725-747`, `tests/test_pcm.cpp:318-333`).

## E4 · Sliding FIFO and input timing

S1 §2.7 transfers each AU instantaneously, removes it at output time, limits the FIFO to 120000 bytes and caps delivery at 18,000,000 bit/s except for the last AU (`_refs/dolby/truehd_hlbd.txt:435-477`). Use 64-bit sample clocks and full serialized byte lengths B, including all checks, headers, padding and terminators.

- The parser starts at raw input time and adds unsigned 16-bit differences. A delta >0x8000 increments nonmonotonic, zero has a separate counter. At a restart, output is unwrapped input plus the **signed** 16-bit difference of output and input stamps. All substreams must agree. Minors advance output by N. A discontinuous restart clears the parser FIFO. The CLI's delay check also accepts equality, so enforce the strict deadline independently. Require `1 <= O[i]-I[i] <= 32767` and strictly increasing arrivals. Store both clocks modulo 65536 (`src/core/parser.cpp:120-180`).
- At arrival evict all queued entries with output ≤arrival, then enqueue this entire AU. Peak occupancy must stay ≤120000. For each adjacent pair use `dt=I[i+1]-I[i]`. The decoder measures `8*B[i]/dt` bits per sample, compares against the current major's peak/16 with tolerance 1e−9 and multiplies by Fs for the hard cap. A zero interval skips both tests. Check `8*B[i]*Fs <= 18000000*dt` and `128*B[i] <= peak_data_rate*dt` with 64-bit integers. Require zero violations, including across major boundaries (`src/core/parser.cpp:182-211`).

### Scheduling algorithm

Plan finalized AU sizes before emitting timing-dependent fields. Fix `O[i]=i*N`. Use a deque of (output,bytes) and a running byte count. Start with the largest unambiguous lead for variable pacing. An equivalent global clock offset is harmless.

```text
earliest = O[i] - 32767
if i > 0:
    step = ceil(8 * B[i-1] * Fs / 18000000)
    earliest = max(earliest, I[i-1] + step)
evict entries due at or before earliest
while queued_bytes + B[i] > 120000:
    earliest = front.output
    evict entries due at or before earliest
I[i] = earliest
require I[i] < O[i] and (i == 0 or 1 <= I[i]-I[i-1] <= 32767)
enqueue (O[i], B[i])
```

Every earlier output is fixed, so delaying an arrival beyond the earliest feasible tick cannot improve a subsequent deadline. For a smaller configured peak P also require `step >= ceil(128*B[i-1]/P)`. With the full cap, P ceilings are 6000, 3000 and 1500 respectively. Compute the actual declaration as the maximum `ceil(128*B[i]/dt)` over measured pairs. For a lone AU use the profile ceiling. Reuse a one-AU constant lead when the entire stream fits that schedule. Set flags accordingly. Use a sizing pass plus deterministic replay on seekable input or a private spool for streaming input. Rebuild major CRCs and check nibbles after final timing and peak selection. Check the completed stream with the parser before publishing.

At 1200 AUs/s the sustained allowance is 1875 bytes/AU before integer timing effects. An isolated larger AU can consume accumulated lead. Uncompressed 96/8/24 and 192/6/24 already need 18.432 and 27.648 Mbit/s before framing. The 192 kHz six-channel 16-bit path also exceeds the cap at 18.432 Mbit/s before framing. On AU length overflow or a missed deadline retry smaller lossless candidates over the affected buffered interval and recompute the schedule. If none fits, fail with rate/size status, AU index, size, deadline and occupancy. Discard staged output. Preserve the original PCM and profile.

## Verification and exit criteria

`thd-cli verify` requires framed FBA, no resyncs, clean framing checks including restart CRC, exact segment parses, valid cadence, matching output clocks, nonnegative delay, monotone input, FIFO and physical rate bounds, consistent presentations, passing comparable lossless intervals and zero concealed frames. It compares **first major** metadata to **last collected** restart channel counts for present non-copy slots. Absent conventional slots are skipped. The metadata check imposes no fold-down rule and cannot test speaker identity or subset PCM. Check all intended slots at every major in encoder tests (`tools/cli/main.cpp:211-217`, `tools/cli/main.cpp:370-456`).

Skipped bytes, truncated tails, soft syntax issues, timeline discontinuity, declared peak excess and missing comparisons can produce warnings with exit 0. Soft issues include sync placement, wrong restart type, repeated filter/matrix updates, negative output shift, excess blocks, nonzero padding and sample count mismatch. Restart CRC also has its own hard CLI check. Require zero issues, zero skipped bytes, strictly positive input intervals, strict arrival, no format changes and matching final terminators. Expect no comparable interval for a single restart. Use `--require-verified` on longer cases and compare every sample including the uncovered tail (`src/core/mlp_syntax.cpp:154-170`, `tools/cli/main.cpp:461-471`, `tools/cli/main.cpp:935-938`).

| Gate | Inputs / stresses | Required observations |
| --- | --- | --- |
| E1 | Both stereo depths, silence, impulses, signed extrema, alternating signs, random low bits, lengths 1, N−1, N, N+1, 8N, 8N+1, multiple intervals | Exact size formula, sample count, all checks, standalone decode from each major |
| E2 | Correlated and independent channels, ramps, negative odd predictions, silence transitions, ties, book boundaries, b=0, q=15, split minima, FIR resets | Integer replay equals input, cost matches written bits, exercise all four books and literal fallback |
| E3 | All 22 target rate/depth/layout combinations, channel-specific impulses and tones, every input container and raw width, aligned s32 and invalid low bits | Match masks, labels, permutations, copies, all lower source subsets and best8. Reject 192/7.1 and malformed input |
| E4 | Multiple clock wraps, 8 and 128 AU gaps, bursts near 120000 bytes, exact rate boundary, oversize AUs and sustained incompressible input | Independent FIFO replay, clean success or deterministic rate failure with no partial artifact |
| ABI | Existing decoder tests including `tests/test_capi_dll.c:28-64`, compare export names with baseline via `objdump -p` | Exactly the original 14 exports |

Run each successful case at its input depth and in s32le with the expected low zero bits. Use fresh paths and force the TrueHD demuxer for short elementary inputs. Check rate, sample count, labels and masks separately from PCM bytes. Capture binary stdout with the process harness when testing pipes. Use `ffprobe` for the best presentation's layout and rate. The commands below show the 24-bit case's s32le comparison and stream copy.

```powershell
thd-cli verify out.thd
thd-cli decode out.thd p8.raw --presentation 8 --format raw --bits 32
ffmpeg -v error -f truehd -i out.thd -map 0:a:0 -c:a pcm_s32le -f s32le ff8.raw
ffmpeg -v error -f truehd -i out.thd -map 0:a:0 -c:a copy roundtrip.mka
thd-cli verify roundtrip.mka
thd-cli decode roundtrip.mka p8-mka.raw --presentation 8 --format raw --bits 32
ffmpeg -v error -i roundtrip.mka -map 0:a:0 -c:a copy -bsf:a setts=pts=N:dts=N -f truehd extracted.thd
Get-FileHash -Algorithm SHA256 out.thd,extracted.thd
```

| Input | Expected channel counts with CLI `--presentation 2 / 6 / 8` | FFmpeg PCM oracle |
| --- | --- | --- |
| 2.0 | 2 / 2 / 2 | Stereo for all requests |
| 5.1(side) | 2 / 6 / 6 | `-downmix stereo`, `-downmix "5.1(side)"`, default |
| 5.1 back | 2 / 4 / 6 | `-downmix stereo`, project L/R/C/LFE from full decode, default |
| 7.1 | 2 / 6 / 8 | `-downmix stereo`, `-downmix "5.1(side)"`, default with pair swap |

Put FFmpeg's decoder selection options before `-i`. For 5.1 back, the tested FFmpeg build returned six channels for `-downmix 3.1`. Select lanes 0–3 from the full decode and compare with CLI's independently decoded 3.1 output and the source subset. For eight channels, reorder FFmpeg to CLI raw order with indices `0,1,2,3,6,7,4,5`. Check byte length and SHA-256 against the source projection and between decoders for every request, on elementary, Matroska and extracted elementary inputs. Stream copy checks the compressed payload hash. PCM hashes require decoding. The extraction-only `setts` normalizes packet timestamps to avoid duplicate DTS diagnostics on short Matroska files. Validate FIFO timing separately from container packet timestamps (`tests/test_ffmpeg_diff.cpp:131-242`, `tests/test_profiles.cpp:140-179`, `tests/test_mka_diff.cpp:54-76`).

### E0 in-memory checks

Ten-AU literal fixtures used majors at 0 and 8, distinct alternating signed values per channel and a one-unit perturbation to exercise nonzero lossless checks. The checks covered all 22 rate/depth/layout combinations with seven trimmed rows. Existing `thd-cli` and FFmpeg recovered the expected presentation PCM, including after Matroska stream copy, and extraction reproduced the elementary bytes. The 5.1 back cases were retested with the 3.1 middle presentation and the FFmpeg projection described above. Short high-rate cases were delivered with an initial lead, which fits bursts even when repeated literal AUs exceed the sustained budget.

Stereo at 48 kHz also passed at 1, 40, 320, 321 and 400 frames at both depths. Three-second literal stereo fixtures at 96 and 192 kHz passed 449 restart comparisons each, with zero units over the declared peak and exact final PCM. These exercised 16-bit clock wrap and constant lead. The PCM reader, compression search, general pacer and hardware playback remain implementation and interoperability work.
