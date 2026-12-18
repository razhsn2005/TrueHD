#!/usr/bin/env python3
"""Compare supplied independent TrueHD vectors through read-only binary pipes."""

import argparse
from array import array
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
from threading import Thread


CONTAINERS = {".mka", ".mkv"}
SUFFIXES = CONTAINERS | {".thd", ".raw"}
GAPS = {
    "5.1": [(rate, bits) for rate in (48000, 96000, 192000) for bits in (16, 24)],
    "7.1": [(rate, bits) for rate in (48000, 96000) for bits in (16, 24)],
    "5.1(side)": [(48000, 24), (96000, 16), (96000, 24), (192000, 16), (192000, 24)],
}
LAYOUTS = {
    "L R C LFE Lb Rb": "5.1",
    "L R C LFE Ls Rs": "5.1(side)",
    "L R C LFE Ls Rs Lb Rb": "7.1",
    "L R C LFE Ls Rs Cb": "7ch",
}
REMAP = {"7.1": (0, 1, 2, 3, 6, 7, 4, 5), "7ch": (0, 1, 2, 3, 5, 6, 4)}
DOWNMIX = {"best8": [], "6": ["-downmix", "5.1(side)"], "2": ["-downmix", "stereo"]}


def run(command):
    return subprocess.run(command, stdin=subprocess.DEVNULL, capture_output=True,
                          text=True, encoding="utf-8", errors="replace")


def vint(source, is_id=False):
    first = source.read(1)
    if not first or not first[0]:
        raise ValueError("invalid or truncated EBML variable-length integer")
    width = 9 - first[0].bit_length()
    rest = source.read(width - 1)
    if len(rest) != width - 1 or (is_id and width > 4):
        raise ValueError("invalid EBML element header")
    value = int.from_bytes(first + rest, "big")
    if is_id:
        return value
    marker = 1 << (7 * width)
    return None if value == 2 * marker - 1 else value - marker


def elements(source, end, allow_unknown_segment=False):
    while source.tell() < end:
        element = vint(source, is_id=True)
        size = vint(source)
        start = source.tell()
        if size is None and not (allow_unknown_segment and element == 0x18538067):
            raise ValueError("unknown element size before Matroska Tracks")
        stop = end if size is None else start + size
        if stop > end or start > end:
            raise ValueError("EBML element exceeds its parent")
        yield element, stop
        source.seek(stop)


def matroska_tracks(path):
    # FFprobe can omit Matroska TrackNumber from stream.id. Read Tracks only,
    # then associate TrueHD entries with FFprobe streams in demuxer order.
    with path.open("rb") as source:
        for element, segment_end in elements(source, path.stat().st_size, True):
            if element != 0x18538067:
                continue
            for child, tracks_end in elements(source, segment_end):
                if child != 0x1654AE6B:
                    continue
                numbers = []
                for entry, entry_end in elements(source, tracks_end):
                    if entry != 0xAE:
                        continue
                    fields = {}
                    for field, field_end in elements(source, entry_end):
                        size = field_end - source.tell()
                        if field in (0xD7, 0x83, 0x86) and 0 < size <= 8:
                            fields[field] = source.read(size)
                    if fields.get(0x86) == b"A_TRUEHD" and fields.get(0x83, b"").lstrip(b"\0") == b"\x02":
                        number = int.from_bytes(fields.get(0xD7, b""), "big")
                        if not number or number in numbers:
                            raise ValueError("invalid or duplicate TrueHD TrackNumber")
                        numbers.append(number)
                return numbers
            break
    raise ValueError("Matroska Tracks element missing")


def streams(path, ffprobe, requested):
    container = path.suffix.lower() in CONTAINERS
    input_format = [] if container else ["-f", "truehd"]
    probe = run([ffprobe, "-v", "error", *input_format, "-show_entries",
                 "stream=index,codec_name,sample_rate,channels", "-of", "json", str(path)])
    if probe.returncode:
        raise ValueError(probe.stderr.strip() or f"ffprobe exit {probe.returncode}")
    found = [s for s in json.loads(probe.stdout).get("streams", [])
             if s.get("codec_name") == "truehd"]
    if not container:
        return [(None, s) for s in found]
    tracks = matroska_tracks(path)
    if len(tracks) != len(found):
        raise ValueError("Matroska Tracks and FFprobe disagree on the TrueHD stream count")
    if requested is not None and requested not in tracks:
        raise ValueError(f"TrackNumber {requested} is not TrueHD audio")
    return [(n, s) for n, s in zip(tracks, found) if requested is None or requested == n]


def pcm(command, scan_precision=False):
    """Hash bounded chunks of s32le while draining diagnostics concurrently."""
    digest = hashlib.sha256()
    length = combined = 0
    diagnostics = []
    with subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE) as child:
        reader = Thread(target=lambda: diagnostics.append(child.stderr.read()))
        reader.start()
        try:
            while block := child.stdout.read(256 * 1024):
                digest.update(block)
                length += len(block)
                if scan_precision:
                    samples = array("I")
                    samples.frombytes(block[:len(block) & ~3])
                    if sys.byteorder == "big":
                        samples.byteswap()
                    for sample in samples:
                        combined |= sample
        finally:
            child.stdout.close()
            reader.join()
        code = child.wait()
    return code, length, digest.hexdigest(), combined, diagnostics[0].decode("utf-8", "replace")


def counter(report, pattern):
    match = re.search(pattern, report)
    return int(match[1]) if match else None


def check_stream(path, track, stream, cli, ffmpeg):
    cli_options = ["--input-format", "thd"]
    ff_options = ["-f", "truehd"]
    if track is not None:
        cli_options = ["--input-format", "mka", "--track", str(track)]
        ff_options = []
    verify = run([cli, "verify", str(path), *cli_options])
    intervals = re.findall(r"lossless_check substream \d+: (\d+)/(\d+) intervals match", verify.stdout)
    counts = [sum(int(pair[i]) for pair in intervals) for i in (0, 1)]
    resyncs = counter(verify.stdout, r": (\d+) resyncs")
    skipped = counter(verify.stdout, r": (\d+) skipped")
    trailing = counter(verify.stdout, r": (\d+) trailing bytes")
    rate = int(stream.get("sample_rate") or 0)
    name = f"{path} [track {track}]" if track is not None else str(path)
    print(f"{name} | verify={verify.returncode} | intervals={counts[0]}/{counts[1]} | "
          f"resyncs={resyncs} skipped={skipped} trailing={trailing}")
    if verify.returncode:
        print((verify.stdout + verify.stderr).strip())

    profile = None
    valid = verify.returncode == 0 and resyncs == 0
    for request, downmix in DOWNMIX.items():
        code, size, digest, used, log = pcm(
            [cli, "decode", str(path), "-", "--format", "raw", "--bits", "32",
             "--presentation", request, *cli_options], scan_precision=request == "best8")
        if request != "best8" and code == 6 and "presentation is not signalled" in log:
            print(f"  {request}: unavailable")
            continue
        labels_match = re.search(r"channels \(file order\): ([^\r\n\[]+)", log)
        labels = labels_match[1].strip() if labels_match else ""
        channels = len(labels.split())
        layout = LAYOUTS.get(labels, labels or "?")
        if code not in (0, 10) or not channels or not size or size % (channels * 4):
            print(f"  {request}: decode failed (exit {code})\n{log.strip()}")
            valid = False
            continue
        filters = []
        if layout in REMAP:
            mapping = "|".join(f"c{i}=c{c}" for i, c in enumerate(REMAP[layout]))
            filters = ["-af", f"pan={channels}c|{mapping}"]
        ref_code, ref_size, ref_digest, _, ref_log = pcm(
            [ffmpeg, "-nostdin", "-v", "error", *ff_options, *downmix, "-i", str(path),
             "-map", f"0:{stream['index']}", *filters, "-c:a", "pcm_s32le", "-f", "s32le", "-"])
        exact = ref_code == 0 and (size, digest) == (ref_size, ref_digest)
        valid &= exact
        precision = ""
        if request == "best8":
            # PCM carries 24 bits left-aligned. The lowest set bit across all
            # samples identifies the number of significant bits exercised.
            used >>= 8
            bits = 25 - (used & -used).bit_length() if used else 0
            band = "<=16" if bits <= 16 else "17..20" if bits <= 20 else "21..23" if bits < 24 else "24"
            precision = f", {bits} significant bits ({band})"
            profile = (layout, rate, bits)
        status = "exact" if exact else f"DIFFERENT (FFmpeg exit {ref_code}, {ref_size} bytes, {ref_digest})"
        print(f"  {request}: {rate} Hz, {channels} ch, {layout}{precision} | "
              f"decode={code} | {size} bytes | SHA-256 {digest} | {status}")
        if ref_log:
            print(f"    {ref_log.strip()}")
    return valid, profile


def main():
    parser = argparse.ArgumentParser(description=__doc__, epilog=(
        "Requires FFmpeg and FFprobe on PATH (or THD_FFMPEG / THD_FFPROBE). "
        "Gap status assumes independently sourced inputs and uses best8 precision."))
    parser.add_argument("--cli", required=True, type=Path)
    parser.add_argument("--track", type=int, help="select this Matroska TrackNumber; elementary files are still checked")
    parser.add_argument("inputs", type=Path, nargs="+")
    args = parser.parse_args()
    if args.track is not None and args.track <= 0:
        parser.error("--track must be positive")
    if not args.cli.is_file():
        parser.error(f"CLI not found: {args.cli}")
    paths = set()
    for item in args.inputs:
        if item.is_dir():
            paths.update(p.resolve() for p in item.rglob("*") if p.suffix.lower() in SUFFIXES and p.is_file())
        elif item.is_file() and item.suffix.lower() in SUFFIXES:
            paths.add(item.resolve())
        else:
            parser.error(f"missing or unsupported input: {item}")
    if not paths:
        parser.error("no .thd, .raw, .mka or .mkv inputs found")

    cli = str(args.cli.resolve())
    ffmpeg = os.environ.get("THD_FFMPEG", "ffmpeg")
    ffprobe = os.environ.get("THD_FFPROBE", "ffprobe")
    verified = set()
    failed = checked = 0
    for path in sorted(paths):
        try:
            for track, stream in streams(path, ffprobe, args.track):
                checked += 1
                valid, profile = check_stream(path, track, stream, cli, ffmpeg)
                if valid:
                    verified.add(profile)
                else:
                    failed += 1
        except (OSError, ValueError) as error:
            print(f"{path}: {error}", file=sys.stderr)
            failed += 1

    print("\nLayout     kHz/bits  Independent gap")
    closed = 0
    for layout, cells in GAPS.items():
        for rate, bits in cells:
            covered = (layout, rate, bits) in verified
            closed += covered
            status = "CLOSED" if covered else "STILL OPEN"
            print(f"{layout:10} {rate // 1000:3}/{bits:<2}   {status}")
    print(f"{closed}/{sum(map(len, GAPS.values()))} gaps closed; {checked} streams checked; {failed} errors")
    return int(bool(failed) or not checked)


if __name__ == "__main__":
    sys.exit(main())
