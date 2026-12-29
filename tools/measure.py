#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Recreate both public datasets, encode, and check every drawing and hold."""
import argparse
import hashlib
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
POND = ROOT / "docs" / "pond" / "koi.wsp"
POND_SHA = "9839d9b9f502f01bb45587f879813fb4ce158c538278bd44db6c098660b7718d"


def timeline(folder):
    for text in (folder / "timeline.tsv").read_text(encoding="utf-8").splitlines():
        tick, hold, key, x, y, z, w, name = text.split(maxsplit=7)
        yield (int(tick), int(hold), int(key), tuple(map(float, (x, y, z, w))), folder / name)


def verify(wsp, stream, original, target):
    subprocess.run([wsp, "verify", stream], check=True)
    subprocess.run([wsp, "unpack", stream, target], check=True)
    reference, observed = list(timeline(original)), list(timeline(target))
    if not reference or len(reference) != len(observed):
        raise ValueError(f"{stream.name} drawing count changed")
    for i, (a, b) in enumerate(zip(reference, observed)):
        # A forced cut must remain a key. Extra keys are legal.
        if a[:2] != b[:2] or a[3] != b[3] or a[2] > b[2]:
            raise ValueError(f"{stream.name} timing or camera mismatch at drawing {i}")
        if a[4].read_bytes() != b[4].read_bytes():
            raise ValueError(f"{stream.name} record mismatch at drawing {i}")
    print(f"{stream.name:<18} {stream.stat().st_size:>12,} bytes"
          f"   {len(observed)} exact drawings, {sum(row[1] for row in observed)} ticks", flush=True)


def measure(build, out, profile):
    wsp = build / "wsp"
    if hashlib.sha256(POND.read_bytes()).hexdigest() != POND_SHA:
        raise ValueError("Unexpected published koi file")
    if profile in ("all", "ordered"):
        fresh, draws = out / "generated.wsp", out / "draws"
        subprocess.run([build / "pond", "make", fresh], check=True)
        subprocess.run([wsp, "unpack", fresh, draws], check=True)
        sizes = []
        for name, group in [("independent", "1"), ("dense", "12")]:
            result = out / (name + ".wsp")
            subprocess.run([wsp, "pack", result, "--level", "16", "--group", group,
                            "--timeline", draws / "timeline.tsv"], check=True)
            verify(wsp, result, draws, out / name)
            sizes.append(result.stat().st_size)
        raw = sum(row[-1].stat().st_size for row in timeline(draws))
        print(f"Ordered  {raw / sizes[1]:.2f}x raw / stream, "
              f"{100 * (1 - sizes[1] / sizes[0]):.2f}% saved vs independent", flush=True)

    if profile in ("all", "registered"):
        plates = out / "plates"
        # This second source is projected and resampled. The lossless comparison
        # starts with these 16-byte records. See examples/relief.cpp.
        subprocess.run([build / "relief", POND, plates], check=True)
        stages = [out / f"plates{n}.wsp" for n in range(3, 7)]
        subprocess.run([wsp, "pack", stages[0], "--grid", "768", "480", "--stride", "16",
                        "--lattice", "--group", "4", "--motion", "--level", "9",
                        "--timeline", plates / "timeline.tsv"], check=True)
        for operation, source, dest in zip(("track", "tree", "accelerate"), stages, stages[1:]):
            subprocess.run([wsp, operation, source, dest, "--level", "9"], check=True)
        for stage in stages:
            verify(wsp, stage, plates, out / stage.stem)
        raw = sum(row[-1].stat().st_size for row in timeline(plates))
        print(f"Registered  {raw / stages[-1].stat().st_size:.2f}x raw / WSP6", flush=True)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("build", type=Path, help="Directory containing wsp, pond and relief")
    p.add_argument("--profile", choices=["ordered", "registered", "all"], default="all")
    p.add_argument("--out", type=Path, help="Keep streams and records in a new directory")
    args = p.parse_args()
    build = args.build.resolve()
    if args.out is not None:
        args.out.mkdir()
        measure(build, args.out.resolve(), args.profile)
    else:
        with tempfile.TemporaryDirectory(prefix="windsplat-") as folder:
            measure(build, Path(folder), args.profile)


if __name__ == "__main__":
    main()
