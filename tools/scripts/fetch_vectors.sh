#!/bin/sh
# Download the independent TrueHD/MLP test vectors from the public FFmpeg FATE
# suite into _refs/vectors (git-ignored). These streams were produced by
# commercial encoders, not by this project.
set -eu
dest="${1:-_refs/vectors}"
mkdir -p "$dest"
base="https://fate-suite.ffmpeg.org"
for f in truehd/atmos.thd truehd/spdifenc-branch-padding.thd truehd/ticket-1726-monocut.thd \
         lossless-audio/truehd_5.1.raw lossless-audio/luckynight-partial.mlp; do
  curl -fsS -o "$dest/$(basename "$f")" "$base/$f"
done
ls -l "$dest"
