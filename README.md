# thd — an independent Dolby TrueHD (MLP) codec

Research-grade, independently written decoder and encoder for the Dolby TrueHD
(MLP, FBA syntax) bitstream, including the 16-channel (Atmos) presentation and
object audio metadata.

This project is **not** affiliated with or certified by Dolby Laboratories.
"Dolby", "Dolby TrueHD" and "Dolby Atmos" are trademarks of Dolby Laboratories
and are used only to describe compatibility.

Start here:

- [docs/FEASIBILITY.md](docs/FEASIBILITY.md) — what can and cannot be built from public information
- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) — crates, modules, data flow
- [docs/COMPLIANCE_MATRIX.md](docs/COMPLIANCE_MATRIX.md) — status of every feature, with evidence
- [docs/reports/](docs/reports/) — daily development reports

## Building (Windows 11 x64, MinGW-w64 GCC only)

```
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++
cmake --build build --parallel
sh tools/scripts/fetch_vectors.sh        # independent test vectors (optional)
ctest --test-dir build --output-on-failure
```

Presets: `cmake --preset mingw-release` / `mingw-debug-ubsan`. Use a fresh build
directory when switching compilers. Clang, MSVC and Rust are not supported.
