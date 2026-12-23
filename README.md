# thd — an independent Dolby TrueHD (MLP) codec

Research-grade Dolby TrueHD encoder and decoder (MLP, FBA syntax). The [CLI](docs/CLI.md)
reads elementary `.thd` and sequential Matroska `.mka` / `.mkv` with
`A_TRUEHD` audio from files or stdin. Use `--input-format auto|thd|mka`
and optional Matroska `--track <TrackNumber>`. The [C API](docs/C_API.md)
accepts elementary bytes. No FFmpeg or Matroska library is linked.

## Encode coverage

The `encode` command reads seekable WAV, RF64, W64 or raw PCM and writes
elementary `.thd`. The 22 tested profiles pair 16- and 24-bit PCM with
stereo, 5.1 side, and 5.1 back at 48, 96, and 192 kHz. The 7.1 layout is
tested at 48 and 96 kHz. Nested presentations preserve direct channel
subsets. The encoder defaults to lossless compression and automatically
selects FIFO pacing for bursts that exceed the constant-lead rate budget.

```powershell
thd-cli encode input.wav -o output.thd
thd-cli verify output.thd
thd-cli decode output.thd roundtrip.wav --bits 24
```

See the [CLI guide](docs/CLI.md#encode) for raw input, pacing controls and
failure diagnostics. See [release notes](RELEASE_NOTES.md) for 0.6.0.

## Decode coverage

The six target profiles pair 48, 96 and 192 kHz with 16 and 24 bits.
Generated 5.1(side) PCM passed at all six pairs. Layout targets extend
through 7.1 at 48/96 kHz and 5.1 back or side at 192 kHz.
Independent stream coverage remains incomplete (kHz/bits).

- **5.1 back** needs all six pairs. Layout and writer tests cover the mapping.
- **7.1** needs 48/16, 96/16, 96/24 and full-precision 48/24.
  The available 48/24 stream exercises 20 significant bits.
- **5.1(side)** needs 48/24, 96/16, 96/24, 192/16 and 192/24.

Outside verified scope are Atmos/OAMD decoding and rendering, experimental
16-channel EC reconstruction, FBB/DVD-Audio, DRC application,
seeking via Cues and muxing. Protected-block header CRC is read without
comparison. Matroska CRC elements are skipped.

This project is **not** affiliated with or certified by Dolby Laboratories.
"Dolby", "Dolby TrueHD" and "Dolby Atmos" are trademarks of Dolby Laboratories
and are used only to describe compatibility.

Start here:

- [docs/FEASIBILITY.md](docs/FEASIBILITY.md) — what can and cannot be built from public information
- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) — targets and data flow
- [docs/COMPLIANCE_MATRIX.md](docs/COMPLIANCE_MATRIX.md) — historical feature snapshot
- [docs/reports/](docs/reports/) — daily development reports

## Building (Windows 11 x64, MinGW-w64 GCC only)

```
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++
cmake --build build --parallel
sh tools/scripts/fetch_vectors.sh        # independent test vectors (optional)
ctest --test-dir build --output-on-failure
cmake --install build --prefix ./stage
```

Presets: `cmake --preset mingw-release` / `mingw-debug-ubsan`. Use a fresh build
directory when switching compilers. Clang, MSVC and Rust are not supported.
