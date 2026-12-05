# Day 1 — Technical research and feasibility

**Date:** 2026-12-05

## Tasks completed
- Retrieved and read the Dolby TrueHD High-Level Bitstream Description (2018). The original host (developer.dolby.com) does not resolve from this network; the Web Archive copy was used.
- Retrieved the Dolby Atmos for the Home Theater white paper.
- Identified the licensed documents that are not available (DVD-Audio Part 4, Dolby TrueHD specs/SDK/conformance, BD-ROM Part 3).
- Identified ETSI TS 103 420 as the public source for OAMD syntax.
- Surveyed independent implementations: FFmpeg (LGPL, local build present, has `truehd` decoder and experimental encoder), `truehd`/`truehdd` crates (Apache-2.0, decode 16-ch presentation + OAMD, reverse-engineered).
- Downloaded five independent test vectors from the FFmpeg FATE suite, including a TrueHD Atmos stream.
- Chose Rust; designed the workspace architecture.
- Wrote the feasibility report, specification inventory, architecture and compliance matrix.

## Source files created
None (documentation only, as required for Day 1).

## Documents created
- `docs/FEASIBILITY.md`, `docs/ARCHITECTURE.md`, `docs/COMPLIANCE_MATRIX.md`, `README.md`, `.gitignore`

## Tests executed
`ffprobe` identification of the five FATE vectors (see FEASIBILITY §2).

## Key findings
1. The public Dolby doc covers the external structure completely and excludes the core coding algorithm.
2. The core algorithm can only be implemented from independent reverse-engineered sources and must be proven bit-exact against them.
3. TrueHD Atmos carries ≤16 spatially coded elements, not the original objects; "recovering original objects" is impossible by design.
4. OAMD carriage in TrueHD (Evolution frames) is known only from reverse engineering; it includes a protection structure of unknown semantics, which may block independent Atmos *encoding*.
5. Spatial coding and Dolby's renderer are proprietary and undocumented.

## Blockers
- Rust toolchain not installed (needs user approval).
- Licensed Dolby specs and conformance streams unavailable.
- Only short independent vectors; no 96/192 kHz or 16-bit TrueHD vectors yet.

## Next day priorities (Day 2)
Workspace, bit reader/writer, CRC/parity, sync detection, access-unit structures, unit tests.
