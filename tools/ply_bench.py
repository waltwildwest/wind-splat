#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Measure fixed SH0 PLY exports of the public samples. Requires NumPy.

Optional reference tools are supplied by the caller. No downloads. The float
control preserves arbitrary field bits. The native adapter rejects PLYs outside
the two samples’ representable domains. Neither accepts arbitrary PLY schemas.
"""
import argparse
from collections import Counter
from hashlib import sha256
from pathlib import Path
import re
import struct
import subprocess
import tempfile

import numpy as np

from measure import timeline

DOCS = Path(__file__).resolve().parents[1] / "docs"
SAMPLES = {"showa": (DOCS / "showa/showa.wsp", 16), "ordered": (DOCS / "pond/koi.wsp", 32)}
FIELDS = ("x y z scale_0 scale_1 scale_2 rot_0 rot_1 rot_2 rot_3 "
          "opacity f_dc_0 f_dc_1 f_dc_2").split()


def header(n):
    lines = ["ply", "format binary_little_endian 1.0", f"element vertex {n}"]
    lines += ["property float " + name for name in FIELDS]
    return ("\n".join(lines) + "\nend_header\n").encode("ascii")


def export(raw, stride):
    """A fixed, explicit forward mapping for these two samples only."""
    b = np.frombuffer(raw, dtype=np.uint8).reshape(-1, stride)
    v = np.empty((len(b), 14), dtype="<f4")
    if stride == 32:
        v[:, :6] = b[:, :24].copy().view("<f4")
        q = b[:, 28:].astype(np.float64) - 128
        rgba = b[:, 24:28]
    else:
        # Express the web renderer's relief in units of 512 pixels. Rotate
        # local Z to the shading normal, then orient the ellipse in its plane.
        r = b[:, :6].copy().view("<u2").astype(np.float64)
        v[:, :2] = (r[:, :2] / 16 - [640, 384]) / 512
        v[:, 2] = (32000 - r[:, 2]) * (94 / 2350) / 512
        v[:, 3:6] = b[:, [8, 9, 11]] / (30 * 512)
        x, y = ((b[:, 6:8].astype(np.float64) - 128) * .037).T
        w = 1 + np.sqrt(1 + x*x + y*y)
        a = (b[:, 10].astype(np.float64) - 127.5) / (2 * 40.58)
        c, s = np.cos(a), np.sin(a)
        q = np.column_stack((w*c, x*s-y*c, x*c+y*s, w*s))
        rgba = b[:, 12:]
    v[:, 3:6] = np.log(v[:, 3:6].astype(np.float64))
    v[:, 6:10] = q / np.linalg.norm(q, axis=1, keepdims=True)
    opacity = np.clip(rgba[:, 3] / 255, 1e-6, 1 - 1e-6)
    v[:, 10] = np.log(opacity / (1 - opacity))
    v[:, 11:14] = (rgba[:, :3] / 255 - .5) / 0.28209479177387814
    if not np.isfinite(v).all():
        raise ValueError("Nonfinite PLY export")
    return header(len(v)), v


def wrap(h, payload):
    """Map bytes, including the original header, to ordinary WSP2 records."""
    u = np.frombuffer(payload, dtype="<u4").reshape(-1, 14)
    prefix = struct.pack("<II", len(u), len(h)) + h
    positions = np.zeros((len(u), 8), dtype="<u4")
    positions[:, :6] = u[:, :6]
    return (prefix + bytes(-len(prefix) % 32) + positions.tobytes()
            + u[:, 6:].tobytes())


def unwrap(raw):
    n, size = struct.unpack_from("<II", raw)
    start = ((8 + size + 31) // 32) * 32
    if len(raw) != start + n * 64:
        raise ValueError("Invalid control size")
    u = np.frombuffer(raw, dtype="<u4", offset=start).reshape(2, n, 8)
    return raw[8:size+8] + np.column_stack((u[0, :, :6], u[1])).tobytes()


def native_from_ply(ply, stride):
    """Invert only the two known grids. Refuse anything that changes a bit."""
    h, sep, data = ply.partition(b"end_header\n")
    if not sep or not data or len(data) % 56 or h+sep != header(len(data)//56):
        raise ValueError("Expected a canonical 14-float header and payload")
    v = np.frombuffer(data, dtype="<f4").reshape(-1, 14).astype(np.float64)
    if not np.isfinite(v).all():
        raise ValueError("Nonfinite value")
    b = np.zeros((len(v), stride), dtype=np.uint8)
    with np.errstate(over="raise", invalid="raise", divide="raise"):
        scales = np.exp(v[:, 3:6])
        if stride == 16:
            r = np.column_stack((16 * (v[:, :2] * 512 + [640, 384]),
                                 32000 - v[:, 2] * (512 * 2350 / 94)))
            b[:, :6] = np.rint(r).astype("<u2").view(np.uint8)
            w, x, y, z = v[:, 6:10].T
            nz = 1 - 2 * (x*x + y*y)
            b[:, 6] = np.rint(128 + 2 * (x*z + w*y) / (nz * .037))
            b[:, 7] = np.rint(128 + 2 * (y*z - w*x) / (nz * .037))
            b[:, [8, 9, 11]] = np.rint(scales * (30 * 512))
            b[:, 10] = np.rint(127.5 + 2 * 40.58 * np.arctan2(z, w))
            rgba = b[:, 12:]
        else:
            b[:, :12] = v[:, :3].copy().astype("<f4").view(np.uint8)
            b[:, 12:24] = scales.copy().astype("<f4").view(np.uint8)
            b[:, 28:] = [255, 128, 128, 128]  # The procedural pair is isotropic.
            rgba = b[:, 24:28]
        rgba[:, :3] = np.rint(255 * (.5 + .28209479177387814 * v[:, 11:]))
        rgba[:, 3] = np.rint(255 / (1 + np.exp(-v[:, 10])))
    raw = b.tobytes()
    rebuilt, records = export(raw, stride)
    if rebuilt + records.tobytes() != ply:
        raise ValueError("PLY is outside the exact sample subset")
    return raw


def repack(args, tmp, rows, stride):
    """This path really starts with PLY, and checks PLY after decoding."""
    wsp = args.build / "wsp"
    with (tmp / "native.tsv").open("w", encoding="ascii") as f:
        for i, (tick, hold, _, _, _) in enumerate(rows):
            raw = native_from_ply(unwrap((tmp / f"frame{i}.bin").read_bytes()), stride)
            dest = tmp / f"native{i}.bin"
            dest.write_bytes(raw)
            print(tick, hold, int(i == 0), 0, 0, 0, 0, dest.name, file=f)
    if stride == 16:
        stages = [tmp / f"native{k}.wsp" for k in range(3, 7)]
        run(wsp, "pack", stages[0], "--grid", "1280", "800", "--stride", "16",
            "--lattice", "--group", "4", "--motion", "--level", "9",
            "--timeline", tmp / "native.tsv")
        for op, a, b in zip(("track", "tree", "accelerate"), stages, stages[1:]):
            run(wsp, op, a, b, "--level", "9")
        out = stages[-1]
    else:
        out = tmp / "native2.wsp"
        run(wsp, "pack", out, "--level", "16", "--group", "12", "--timeline", tmp / "native.tsv")
    run(wsp, "unpack", out, tmp / "restored")
    decoded = list(timeline(tmp / "restored"))
    if len(decoded) != len(rows):
        raise ValueError("Native drawing count changed")
    for i, (a, b) in enumerate(zip(decoded, rows)):
        ply = unwrap((tmp / f"frame{i}.bin").read_bytes())
        h, v = export(a[-1].read_bytes(), stride)
        if h + v.tobytes() != ply or a[:2] != b[:2]:
            raise ValueError("Native adapter failed the PLY check")
    return out.stat().st_size


def morton(v):
    # Also give SPZ a locality-friendly input. It gets the new order for free.
    p = v[:, :3].astype(np.float64)
    extent = np.ptp(p, axis=0)
    cells = np.rint(1023 * (p - p.min(axis=0)) / np.where(extent > 0, extent, 1)).astype(np.uint32)
    code = np.zeros(len(v), dtype=np.uint32)
    for j in range(10):
        for k in range(3):
            code |= ((cells[:, k] >> j) & 1) << (3*j + k)
    return v[np.argsort(code, kind="stable")]


def run(*args):
    result = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if result.returncode:
        raise RuntimeError(f"{args[0]} exited {result.returncode}\n"
                           + result.stdout.decode(errors="replace")[-1500:])


def references(args, directory, h, v, totals):
    # Each official encoder writes a standalone file per drawing. A complete
    # decode checks the vertex count. None of these counts imply equal quality.
    for name in ("spz", "spz_morton", "sog"):
        sog = name == "sog"
        if (sog and not args.sog) or (not sog and not args.spz):
            continue
        path = directory / "input.ply"
        target = directory / ("clip.sog" if sog else "clip.spz")
        decoded = directory / "out.ply"
        path.write_bytes(h + (morton(v) if name == "spz_morton" else v).tobytes())
        if sog:
            run(args.sog, "--gpu", "cpu", "--max-workers", "0", "-q", path, target)
            run(args.sog, "--gpu", "cpu", "--max-workers", "0", "-q", target, decoded)
        else:
            run(args.spz / "ply_to_spz", path, target)
            run(args.spz / "spz_to_ply", target, decoded)
        with decoded.open("rb") as fp:
            vertex = re.search(rb"(?m)^element vertex (\d+)\s*$", fp.read(8192))
        if not vertex or int(vertex.group(1)) != len(v) or target.stat().st_size == 0:
            raise ValueError(f"{name}: decoded vertex count or file size invalid")
        totals[name] += target.stat().st_size
        target.unlink()
        decoded.unlink()


def bench(args, name, tmp):
    sample, stride = SAMPLES[name]
    source = tmp / "source"
    run(args.build / "wsp", "unpack", sample, source)
    rows = list(timeline(source))
    if args.limit:
        rows = rows[:args.limit]
    totals = Counter()
    digest = sha256()
    with (tmp / "control.tsv").open("w", encoding="ascii") as f:
        for i, (tick, hold, _, _, path) in enumerate(rows):
            raw = path.read_bytes()
            h, v = export(raw, stride)
            payload = v.tobytes()
            digest.update(h)
            digest.update(payload)
            totals.update({"points": len(v), "ply": len(h) + len(payload), "raw": len(raw)})
            dst = tmp / f"frame{i}.bin"
            dst.write_bytes(wrap(h, payload))
            print(tick, hold, int(i == 0), 0, 0, 0, 0, dst.name, file=f)
            references(args, tmp, h, v, totals)
            if i == 0 or (i + 1) % 12 == 0:
                print(name, i + 1, "of", len(rows), dict(totals), flush=True)
    # One full WSP2 stream. Padding is charged when encoded, never counted in
    # the PLY denominator. No changes to float bits or incoming record order.
    control = tmp / "float.wsp"
    run(args.build / "wsp", "pack", control, "--level", "16", "--group", "12",
        "--timeline", tmp / "control.tsv")
    run(args.build / "wsp", "unpack", control, tmp / "decoded")
    check = sha256()
    decoded = list(timeline(tmp / "decoded"))
    if len(decoded) != len(rows):
        raise ValueError("Control drawing count changed")
    for actual, expected in zip(decoded, rows):
        h, v = export(expected[-1].read_bytes(), stride)
        restored = unwrap(actual[-1].read_bytes())
        if restored != h + v.tobytes() or actual[:2] != expected[:2]:
            raise ValueError("Float control differs from input")
        check.update(restored)
    if check.digest() != digest.digest():
        raise ValueError("Float control differs across passes")
    totals["wsp2_float"] = control.stat().st_size
    if args.repack:
        totals["wsp_from_ply"] = repack(args, tmp, rows, stride)
    if not args.limit:
        totals["wsp_native"] = sample.stat().st_size
    print(f"{name}, {len(rows)} drawings, PLY SHA-256 {digest.hexdigest()}")
    for k, n in totals.items():
        ratio = "" if k in ("points", "raw", "ply") else f"  PLY / bytes = {totals['ply']/n:.3f}x"
        print(f"{k:>16s} {n:12d}{ratio}", flush=True)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("build", type=Path, help="Directory containing wsp")
    p.add_argument("--profile", choices=["all", *SAMPLES], default="all")
    p.add_argument("--spz", type=Path, help="Folder with ply_to_spz and spz_to_ply")
    p.add_argument("--sog", type=Path, help="Path to PlayCanvas splat-transform")
    p.add_argument("--repack", action="store_true",
                   help="Also test the exact inverse of these two exports through native WSP")
    p.add_argument("--limit", type=int, help="Smoke test only, using the first N drawings")
    args = p.parse_args()
    if args.limit is not None and args.limit < 1:
        p.error("--limit must be positive")
    for name in SAMPLES if args.profile == "all" else [args.profile]:
        with tempfile.TemporaryDirectory(prefix="wsp-ply-") as path:
            bench(args, name, Path(path))


if __name__ == "__main__":
    main()
