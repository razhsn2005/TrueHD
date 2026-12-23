# thd 0.6.0

This release adds lossless Dolby TrueHD encoding to `thd-cli.exe`. The same
executable also decodes, verifies, and inspects TrueHD.

- Encode seekable WAV, RF64, W64, and signed little-endian raw PCM to
  elementary `.thd`. Output is published atomically after validation.
- The 22 tested profiles cover stereo, 5.1 side, and 5.1 back at 48, 96,
  and 192 kHz, plus 7.1 at 48 and 96 kHz, all at 16 or 24 bits.
- Both literal and compressed modes support direct-subset presentations.
  FIFO pacing handles short bursts, with configurable major sync cadence
  and peak ceilings. Streams that cannot meet the delivery limits fail
  with the AU index and timing diagnostics.
- The Windows x64 package includes the CLI, decoder DLL and import library,
  static decoder libraries, C header, example, and documentation.
  The decoder C API retains its 0.5.1 version and 14 exports.

See the [CLI guide](docs/CLI.md#encode) for commands and speaker order.
The encoder targets elementary FBA. Dolby Atmos/OAMD, fold-down downmix,
FBB/DVD-Audio, and container muxing are outside the encoder scope.
