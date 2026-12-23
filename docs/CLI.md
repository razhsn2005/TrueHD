# thd-cli

Command-line front end of the codec library. Built as `build/thd-cli.exe`.

```
thd-cli info    <file|->
thd-cli verify  <file|->
thd-cli inspect <file|-> [--detailed]
thd-cli scan    <file|->
thd-cli decode  <file|-> <out|-> [options]
thd-cli decode  <file|-> <directory> --all-presentations [options]
thd-cli encode  <pcm-file> -o <file.thd> [options]
```

`-` reads binary stdin. `info` and `verify` feed parsing and reconstruction
from a single read pass, including on pipes. With `decode ... -`, stdout
contains only binary audio output and diagnostics go to stderr.
Commands that read TrueHD accept `--input-format auto|thd|mka` after the positional arguments.
The default `auto` checks the first four bytes for the EBML signature without
seeking. Use `thd` for elementary TrueHD (including SMPTE headers) or `mka`
for sequential Matroska (`.mka` or `.mkv`, one Segment, Tracks before Clusters).
M2TS still requires external extraction.

Matroska defaults to the first enabled track with `TrackType == 2` and
`CodecID == "A_TRUEHD"`. Enabled means `FlagEnabled != 0` (default `1` if absent).
`--track <num>` selects a positive decimal Matroska `TrackNumber` independently
of FFmpeg's stream index. It can select a disabled track (`FlagEnabled == 0`)
and fails if the track is missing or is not `A_TRUEHD` audio. Elementary input with `--track`
returns usage exit 2, including after auto-detection. Selected tracks with
ContentEncodings are unsupported. Diagnostics go to stderr. Container errors
return 3 for decode and 1 for the reporting commands.

## info / verify / inspect / scan

- `info` — stream configuration, every presentation with channel labels,
  Atmos signalling (Atmos content is **not** decoded or verified yet),
  timing/FIFO model, integrity counters, per-substream reconstruction results
  (lossless_check, measured peak bits and unused LSBs).
- `verify` checks structure and reconstructs all substreams. Advisory warnings
  can accompany exit 0. Protected-block header CRC and Matroska CRC are
  unchecked. The last line identifies any uncovered tail and whether the
  lossless_check could be compared: `VERIFY PASSED (structure and
  lossless_check)` or `VERIFY PASSED (structure); lossless_check UNVERIFIED
  for N substream(s)` (streams with fewer than two restart points per
  substream cannot be verified this way).
- `inspect [--detailed]` — per access unit, substream and block.
- `scan` — framing and check words only.

## encode

`encode` reads a seekable PCM file and writes elementary TrueHD. By default
it detects WAV, RF64, and W64 and reads the PCM format and speaker mask.
An explicit layout can supply a missing mask. When both are present they
must agree.

| Layout | Channels | Sample rates | Valid bits | Presentation slots 2 / 6 / 8 |
|---|---:|---|---|---|
| `stereo` | 2 | 48, 96, 192 kHz | 16, 24 | 2 / 2 / 2 |
| `5.1-side` | 6 | 48, 96, 192 kHz | 16, 24 | 2 / 6 / 6 |
| `5.1-back` | 6 | 48, 96, 192 kHz | 16, 24 | 2 / 4 / 6 |
| `7.1` | 8 | 48, 96 kHz | 16, 24 | 2 / 6 / 8 |

Lower presentations are direct subsets of the source channels. In 7.1 the
six-channel presentation includes the side pair. In 5.1 back the middle
presentation is L/R/C/LFE.

| Option | Meaning |
|---|---|
| `-o <path>` | Required output file. The CLI replaces an existing destination atomically after successful encoding. |
| `--mode literal\|compressed` | Compressed by default. Literal mode uses fixed-width samples and may exceed the delivery limits on high-rate inputs. |
| `--input-format auto\|raw` | Auto-detect a PCM container by signature. Use `raw` to force headerless PCM, including when the first bytes resemble a container signature. |
| `--rate HZ --channels N --bits WIDTH --layout NAME` | All four are required for raw input. Container inputs use these values to check the format, or to supply a missing speaker mask. |
| `--cadence 8..128` | Access units between major syncs. Default 8. |
| `--max-peak N` | Optional peak ceiling in units of 1/16 bit per sample period. Defaults to 6000, 3000 or 1500 at 48, 96 or 192 kHz respectively, each equivalent to 18 Mbit/s. |
| `--variable-pacing` | Force variable FIFO pacing. Without this flag the encoder keeps a one-AU lead when it fits and switches to variable pacing when needed. |

Raw input is signed little-endian, interleaved in ascending WAVE speaker-mask
order. Use `--bits 16`, `24` or `32`. For 32-bit raw input the low eight bits
must be zero and the encoder takes the upper 24 bits. Raw 7.1 input is
FL FR FC LFE BL BR SL SR. The `decode --format raw` output for 7.1 instead
stores the side pair before the back pair. Use WAV when cycling 7.1 PCM
between commands to preserve speaker assignments.

```powershell
thd-cli encode surround.wav -o surround.thd --cadence 128
thd-cli encode stereo.raw -o stereo.thd --input-format raw --rate 48000 --channels 2 --bits 16 --layout stereo --mode literal
thd-cli verify surround.thd
thd-cli decode surround.thd restored.wav --bits 24
```

The encoder stages PCM and encoded data in memory. A successful run reports
frames, access units, majors, the declared `peak_data_rate`, flags and byte
count on stderr. Rate and deadline failures report the AU index, byte size,
attempted arrival spacing, deadline, queued bytes and required bit rate.
Empty input and pacing failures return exit 8 and leave any existing
destination intact. Unsupported profiles and pacing settings return exit 2.
Malformed PCM and nonzero unused bits return exit 3 and 7 respectively.

## decode

| Option | Meaning |
|---|---|
| `--presentation best8\|best\|2\|6\|8\|16` | Presentation to output. `best8` (default): largest 2/6/8-ch presentation, what a legacy decoder plays. `best`: largest including 16-ch. A number selects one presentation; exit 6 if it is not in the stream. |
| `--all-presentations` | Decode every presentation in **one pass** (each access unit is reconstructed once) and write `<dir>/<stem>.<2ch\|6ch\|8ch\|16ch>.<ext>`. Presentations signalled as copies of a smaller one are identical to it and are not written; this is reported. |
| `--format wav\|w64\|rf64\|raw` | Container. Default: from the output extension (`.wav`, `.w64`, `.rf64`, `.raw`/`.pcm`), otherwise `wav`. |
| `--bits 16\|20\|24\|32` | 16 = 16-bit container; 20 = 20 valid bits in a 24-bit container; 24 = 24-bit (default); 32 = 24-bit data MSB-aligned in a 32-bit container, declared as 32 valid bits. The decoder's output is 24-bit; narrower outputs are written only if every dropped bit is zero; otherwise decoding stops with exit 7 (nothing is truncated or dithered). |
| `--keep-order` | Keep the decoder's channel order (Dolby's order for the presentation). If that differs from WAVE speaker-mask order, no speaker mask is written. |
| `--no-gap-fill` | Do not insert silence for audio lost to damage; report the timeline jump instead. |
| `--max-gap SECONDS` | Largest gap that is filled (default 10). |
| `--require-verified` | Exit 13 if any substream's lossless_check could not be compared. |

### Containers and channel layout

Decode refuses an output path that aliases the input (including links).
Other existing output files are overwritten when their first frame arrives.
On error, a file may be empty, header-only or contain a partial decode.
The CLI does not automatically delete it. If sample rate, channel count,
labels or order change, decoding stops before writing the changed frame.

- **WAV**: RIFF/WAVE. A `JUNK` chunk of the size of an RF64 `ds64` chunk is
  reserved; if the data exceeds the 4 GiB RIFF limit the file is converted
  to RF64 in place when it is closed (EBU Tech 3306). On a pipe, sizes are
  written as `0xFFFFFFFF` (unknown). The writer refuses a block that would
  exceed the RIFF limit including header overhead and padding (exit 4).
- **RF64**: always RF64 with a `ds64` chunk (64-bit RIFF size, data size,
  sample count). Requires seekable output.
- **W64**: Sony Wave64 (64-bit chunk sizes, GUID chunk IDs). Needs a
  seekable output.
- **raw**: headerless little-endian PCM in decoder channel order.
- `WAVE_FORMAT_EXTENSIBLE` is used when there are more than two channels, a
  container wider than 16 bits, valid bits different from the container, or
  a speaker mask.
- **Speaker mask**: written only if every channel has a distinct standard
  WAVE speaker position. The channels are then stored in mask order (for
  example 7.1 becomes FL FR FC LFE BL BR SL SR; Dolby's Ls/Rs are the side
  pair, Lb/Rb the back pair). Lt/Rt are stored as FL/FR (Dolby's bitstream
  description says they are usable directly as L/R feeds). Binaural signals,
  top-side, wide, surround-direct, LFE2 channels and every channel of the
  16-ch presentation (objects, ISF, beds mixed with objects) get **no mask**
  (`dwChannelMask = 0`) and keep the decoder order.
- The actual channel order and the presentation are written to a `LIST/INFO`
  `ICMT` comment in WAV and RF64 (shown by ffprobe as `comment`), and to the
  decode report. W64 has no comment chunk.

### Timeline

One output file is one continuous PCM timeline:

- each access unit contributes its samples (fewer in a final unit with
  `zero_samples`);
- an access unit whose substreams cannot be decoded becomes silence
  (concealed);
- access units lost to damage are replaced by silence of the measured length
  (from the next restart header's output timing), up to `--max-gap`;
- splices (a timing jump at a clean restart point) are **not** filled; the
  output continues directly and the report lists the output sample position
  of each discontinuity. WAV cannot carry this timing; the C/C++ API exposes
  it per frame.

### Exit codes

| Code | Meaning |
|---|---|
| 0 | Clean: decoded, no damage, every comparable lossless_check passed (see the `result:` line for whether checks were comparable) |
| 2 | Usage error |
| 3 | Input cannot be opened or read |
| 4 | Output aliases input, cannot be checked, created, written, flushed or closed |
| 5 | No Dolby TrueHD (FBA) stream found |
| 6 | Requested presentation unavailable, or sample rate, channel count, labels or order changed mid-stream |
| 7 | Samples do not fit the requested `--bits` (nothing was truncated) |
| 8 | Encoding failed, including empty PCM or an AU that cannot meet the delivery limits |
| 10 | Warnings: audio intact, but leading junk, a truncated tail or splices |
| 11 | Concealment: silence substituted for damaged or lost audio |
| 12 | A lossless_check failed: the output is not the encoded audio |
| 13 | With `--require-verified`: some substream had no comparable lossless_check |

The final stderr line is `result: <outcome>, <lossless status> (exit N)`.
The lossless status always names the final interval that no lossless_check
can cover, for example `lossless verified except the final 6 sample(s)`.
`--require-verified` does not fail on that tail (no decoder can verify it);
to prove a whole file bit-exact, compare against the source PCM.
