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

# Longer conventional TrueHD streams from the FFmpeg sample archive
# (samples.ffmpeg.org/A-codecs/TrueHD). Elementary streams are extracted with
# ffmpeg (stream copy, no re-encoding).
mkdir -p "$dest/samples"
sbase="https://samples.ffmpeg.org/A-codecs/TrueHD"
curl -fsS -o "$dest/samples/ff7.mkv" "$sbase/TrueHD%20Sample%201%20(Final%20Fantasy%20VII%20Advent%20Children).mkv"
curl -fsS -o "$dest/samples/eva.mkv" "$sbase/TrueHD%20Sample%202%20(Evangelion%201.11%20You%20Are%20(Not)%20Alone).mkv"
curl -fsS -o "$dest/samples/vc1.m2ts" "$sbase/vc1-with-truehd.m2ts"
curl -fsS -o "$dest/samples/md5sum" "$sbase/md5sum"
ffmpeg -v error -i "$dest/samples/ff7.mkv" -map 0:a:0 -c copy -f truehd -y "$dest/samples/ff7.thd"
ffmpeg -v error -i "$dest/samples/eva.mkv" -map 0:a:0 -c copy -f truehd -y "$dest/samples/eva.thd"
ffmpeg -v error -i "$dest/samples/vc1.m2ts" -map 0:1 -c copy -f truehd -y "$dest/samples/vc1.thd"
