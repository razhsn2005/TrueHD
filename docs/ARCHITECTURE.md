# Architecture

CMake project, C++20 with C17 low-level kernels, built only with MinGW-w64
GCC/G++. Libraries are split along the boundaries the brief asks for, and
dependencies point one way only: the decoder never depends on the encoder,
and the renderer never depends on the bitstream.

| CMake target | Language | Contents |
|---|---|---|
| `thd_crc` | C17 | CRC-8/CRC-16/parity kernels (`src/core/crc.c`) |
| `thd_core` | C++20 | bits, sync, major sync, access units, restart/block parsing, MLP engine, decoder, encoder |
| `thd_atmos` | C++20 | Evolution frames, OAMD, object model, ADM/DAMF export |
| `thd_render` | C++20 | speaker layouts, BS.2127-based renderer |
| `thd_pcm` | C++20 | WAV/W64/RF64 read/write |
| `thd` | C17 API / C++20 impl | public C API (`include/thd/thd.h`) |
| `thd-cli` | C++20 | command-line tool |
| `thd_tests` | C++20 | unit, vector and differential tests (CTest) |

## Component diagram

```mermaid
flowchart LR
  subgraph IO["thd_pcm (PCM / container I/O)"]
    WAVR[WAV/W64/RF64 reader]
    WAVW[WAV/W64/RF64 writer]
    ADM[ADM BWF writer]
  end

  subgraph CORE["thd_core"]
    BR[bits::BitReader]
    BW[bits::BitWriter]
    CRC[crc: CRC-16 major sync / CRC-8 substream / CRC-8 restart / parity]
    SYNC[sync: AU framing, file-type detection]
    PARSE[parse: major sync, channel meaning, directory, segments]
    CH[presentation: channel assignment, presentation selection]
    TIME[timing: input/output timing, FIFO model, peak rate]
    MLPD[mlp::decode: restart hdr, block hdr, Huffman, filters, matrices]
    MLPE[mlp::encode: analysis, LPC, matrices, Huffman choice, packing]
    DEC[decoder: streaming + whole-file API]
    ENC[encoder: AU assembly, major sync, FIFO control]
  end

  subgraph ATMOS["thd_atmos"]
    EVO[evolution: EXTRA_DATA payload framing]
    OAMD[oamd: ETSI TS 103 420 syntax]
    OBJ[object model: elements, beds, ISF, dynamic objects, timeline]
    AEXP[export: ADM BWF / DAMF]
  end

  subgraph REND["thd_render"]
    LAY[layouts: BS.2051 + 5.1.2 … 9.1.6]
    PAN[BS.2127 point-source / allocentric panner]
    MIX[renderer: objects+beds -> speakers]
  end

  CLI[thd-cli: info / verify / inspect / decode / encode / render]

  BR --> PARSE
  CRC --> PARSE
  SYNC --> PARSE
  PARSE --> CH
  PARSE --> TIME
  PARSE --> MLPD
  MLPD --> DEC
  CH --> DEC
  TIME --> DEC
  BW --> ENC
  CRC --> ENC
  MLPE --> ENC
  DEC --> EVO
  EVO --> OAMD
  OAMD --> OBJ
  DEC --> OBJ
  OBJ --> AEXP
  OBJ --> MIX
  LAY --> MIX
  PAN --> MIX
  WAVR --> ENC
  DEC --> WAVW
  AEXP --> ADM
  CLI --> DEC
  CLI --> ENC
  CLI --> MIX
  CLI --> IO
```

## Target dependency diagram

```mermaid
flowchart TD
  cli[thd-cli] --> capi[thd C API]
  cli --> pcm[thd_pcm]
  capi --> core[thd_core]
  capi --> atmos[thd_atmos]
  capi --> render[thd_render]
  core --> crc[thd_crc C17]
  atmos --> core
  render --> atmos
  tests[thd_tests: unit, vectors, ffmpeg differential] -.test only.-> core
  tests -.-> atmos
  tests -.-> render
```

`thd_render` depends only on the object-model types from `thd_atmos`, never on
bitstream parsing. `thd_core` depends only on the C/C++ standard libraries.
FFmpeg is invoked as an external process by tests only; it is never linked.

## Module map (`thd_core`)

| Module | Responsibility |
|---|---|
| `bits` | MSB-first bit reader/writer over byte slices, 16-bit-word alignment helpers, bounds-checked, never panics on input data |
| `crc` | Table-driven CRCs from S1 polynomials, parity helpers, check-nibble |
| `error` | `Error` enum with byte/bit position; `Result` alias |
| `sync` | Access-unit framing: find sync, validate check nibble and length, resynchronise after damage, SMPTE timestamp header |
| `major_sync` | `MajorSyncInfo`, `FormatInfo`, `ChannelMeaning`, `SixteenChMeaning` |
| `access_unit` | `AccessUnit` view: directory, substream segment slices, EXTRA_DATA |
| `restart` | Restart header parse/write |
| `presentation` | Channel layouts per presentation (2/6/8/16), mapping to substreams |
| `timing` | Input/output timing unwrap, FIFO occupancy model, peak data-rate check |
| `mlp` | Decoding engine: parameters, Huffman, filters, matrices, lossless check |
| `decoder` | `Decoder` (push access units, pull PCM), presentation selection, error recovery |
| `encoder` | `Encoder` (push PCM, pull access units) |

## Error-handling and safety policy

- No raw pointer arithmetic on input outside `bits` and `crc`; C++ code uses `std::span`, `std::array`, `std::vector`.
- Exceptions are not thrown by the decoding path; status codes carry errors. The C API never lets an exception escape.
- All length fields are checked against the actual buffer before use; all arithmetic on bitstream-controlled values uses checked/wrapping operations explicitly, matching the format's defined integer widths.
- Resource limits: max access-unit size is 4095 words (12-bit field); max channels 16; max blocks per segment 4; allocation sizes derive only from these bounded values.
- Decoder errors are typed and positional. Streaming decoding resynchronises at the next major sync after an error and reports what was concealed (silence output for lost access units, signalled to the caller).

## Data flow — decoding

```
bytes ─► sync (AU boundaries) ─► access_unit (directory, segments, EXTRA_DATA)
      ─► per substream ≤ selected: restart/block headers ─► residuals ─► filters
      ─► inverse matrices ─► output shift ─► channel assignment ─► PCM (i32)
      └► EXTRA_DATA ─► evolution ─► OAMD ─► object timeline (aligned to AU sample index)
```

## Data flow — encoding

```
PCM i32 frames ─► per AU (40/80/160 samples) ─► presentations (downmix substreams)
  ─► analysis (LSB/shift detection, matrix choice, LPC filters)
  ─► residuals ─► Huffman parameter search ─► blocks ─► segments (+parity/CRC)
  ─► directory ─► major/minor sync ─► FIFO/peak-rate control ─► .thd
```
