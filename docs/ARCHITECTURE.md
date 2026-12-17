# Architecture

CMake builds C17 and C++20 targets with MinGW-w64 GCC/G++ on Windows x64.

| Target | Responsibility |
|---|---|
| `thd_crc` | C17 CRC and parity kernels |
| `thd_core` | Elementary TrueHD framing, syntax, timing, reconstruction and presentation selection |
| `thd_matroska` | CLI-only sequential EBML and Matroska reader for one selected A_TRUEHD track |
| `thd_pcm` | WAV, RF64, Wave64 and raw PCM output |
| `thd`, `thd_shared` | Static and optional shared C API over the elementary decoder |
| `thd-cli` | Input detection, reporting and decode commands |
| `thd_decode_example` | C17 client of the static API |
| `thd_tests` | Unit, vector and differential suites |

## Decode path

The CLI reads files and stdin sequentially. It passes elementary bytes
directly or extracts them from Matroska blocks across Clusters. The reader
requires Tracks before Clusters. It skips Cues and does no seeking or muxing.
See [CLI](CLI.md) for input overrides and track selection.

`stream` frames access units and resynchronises after damage. `access_unit`
and `major_sync` parse directories and stream configuration. The parser
unwraps 16-bit timing, models FIFO occupancy and checks peak rate.
`mlp_syntax` reads restart headers, blocks and residuals. `mlp_dsp`
reconstructs samples with filters, inverse matrices and output shifts.
`decoder` assembles presentations, handles concealment and reports
lossless-check coverage. See [Decoding](DECODING.md) for verification limits.

The [C API](C_API.md) returns PCM at signed 24-bit scale. The CLI uses
the C++ core directly and routes frames through the PCM writer.
FFmpeg and ffprobe run as separate validation tools.
