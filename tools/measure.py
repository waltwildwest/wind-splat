#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Encode the public datasets and check every drawing and hold."""
import argparse
import hashlib
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
POND = ROOT / "docs" / "pond" / "koi.wsp"
SHOWA = ROOT / "docs" / "showa" / "showa.wsp"
SHOWA_SHA = "e5ffecdfd92faf9488c13b82e5ce0b8b9b552263ca26cb2599dbbbc8d2b41f8d"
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


def unpack_showa(wsp, plates):
    if hashlib.sha256(SHOWA.read_bytes()).hexdigest() != SHOWA_SHA:
        raise ValueError("Unexpected Showa stream")
    source = SHOWA.with_name("original.mjs").read_text(encoding="utf-8")
    hashes = re.findall(r'"([a-f0-9]{64})"', source)
    subprocess.run([wsp, "unpack", SHOWA, plates], check=True)
    rows = list(timeline(plates))
    if len(rows) != 48 or len(hashes) != len(rows):
        raise ValueError("Unexpected Showa drawing count")
    # Unpack reports all chosen keys. Recover the authored cut list before
    # running the encoder again. Only drawing zero was a forced cut.
    with (plates / "timeline.tsv").open("w", encoding="utf-8") as f:
        for i, (tick, hold, _, camera, path) in enumerate(rows):
            if (tick, hold) != (3*i, 3) or any(camera):
                raise ValueError(f"Unexpected Showa timeline at {i}")
            if hashlib.sha256(path.read_bytes()).hexdigest() != hashes[i]:
                raise ValueError(f"Drawing {i} differs from pre-encode hash")
            print(tick, hold, int(i == 0), *camera, path.name, sep="\t", file=f)
    print("Matched all 48 original Showa drawing hashes", flush=True)


def measure(build, out, profile, baselines, independent):
    def compare(stream, level):
        if baselines:
            subprocess.run([build / "wsp-compare", stream, level, "--whole", "--temporal"], check=True)

    wsp = build / "wsp"
    if profile != "showa" and hashlib.sha256(POND.read_bytes()).hexdigest() != POND_SHA:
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

        compare(out / "dense.wsp", "16")

    for sample, stem, width, height in [("registered", "plates", "768", "480"),
                                         ("showa", "showa", "1280", "800")]:
        if profile not in ("all", sample):
            continue
        plates = out / stem
        if sample == "registered":
            subprocess.run([build / "relief", POND, plates], check=True)
        else:
            unpack_showa(wsp, plates)
        stages = [out / f"{stem}{n}.wsp" for n in range(3, 7)]
        subprocess.run([wsp, "pack", stages[0], "--grid", width, height, "--stride", "16",
                        "--lattice", "--group", "4", "--motion", "--level", "9",
                        "--timeline", plates / "timeline.tsv"], check=True)
        for operation, source, dest in zip(("track", "tree", "accelerate"), stages, stages[1:]):
            subprocess.run([wsp, operation, source, dest, "--level", "9"], check=True)
        for stage in stages:
            verify(wsp, stage, plates, out / stage.stem)
        raw = sum(row[-1].stat().st_size for row in timeline(plates))
        print(f"{sample.title()}  {raw / stages[-1].stat().st_size:.2f}x raw / WSP6", flush=True)
        compare(stages[-1], "9")
        if independent:
            solo = [out / f"{stem}-intra{n}.wsp" for n in range(3, 7)]
            subprocess.run([wsp, "pack", solo[0], "--grid", width, height, "--stride", "16",
                            "--lattice", "--group", "1", "--motion", "--level", "9",
                            "--timeline", plates / "timeline.tsv"], check=True)
            for operation, source, dest in zip(("track", "tree", "accelerate"), solo, solo[1:]):
                subprocess.run([wsp, operation, source, dest, "--level", "9"], check=True)
            recovered = out / solo[-1].stem
            verify(wsp, solo[-1], plates, recovered)
            if not all(row[2] for row in timeline(recovered)):
                raise ValueError("Expected independent packets only")
            ratio = stages[-1].stat().st_size / solo[-1].stat().st_size
            print(f"{sample.title()}  {100*(1-ratio):.2f}% saved vs independent WSP6", flush=True)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("build", type=Path, help="Directory containing wsp, pond and relief")
    p.add_argument("--profile", choices=["ordered", "registered", "showa", "all"], default="all")
    p.add_argument("--independent", action="store_true", help="Also measure independent WSP6 packets")
    p.add_argument("--baselines", action="store_true", help="Check spatial, whole-clip and temporal controls")
    p.add_argument("--out", type=Path, help="Keep streams and records in a new directory")
    args = p.parse_args()
    build = args.build.resolve()
    if args.out is not None:
        args.out.mkdir()
        measure(build, args.out.resolve(), args.profile, args.baselines, args.independent)
    else:
        with tempfile.TemporaryDirectory(prefix="windsplat-") as folder:
            measure(build, Path(folder), args.profile, args.baselines, args.independent)


if __name__ == "__main__":
    main()
