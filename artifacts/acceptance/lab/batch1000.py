#!/usr/bin/env python3
"""Batch robustness gate: convert 1000 distinct 16-bit images through the
fixed oiiotool/iconvert default paths and validate every output."""
from __future__ import annotations

import json
import os
import subprocess
import sys
import time
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path("/home/dev/uid74579-accept/batch1000")
SRC = ROOT / "src"
OUT = ROOT / "out"
FX = Path("/home/dev/feedback/uid74579/build/bin")
DEPS = "/home/dev/oiio-deps/usr/lib/x86_64-linux-gnu"
N = int(sys.argv[1]) if len(sys.argv) > 1 else 1000


def write_source(index: int) -> Path:
    size = 256 + (index % 4) * 32  # 256..352, varied dimensions
    rng = np.random.default_rng(1000 + index)
    axis = np.arange(size, dtype=np.float64)
    yy, xx = np.meshgrid(axis, axis, indexing="ij")
    cx = size * (0.3 + 0.4 * rng.random())
    cy = size * (0.3 + 0.4 * rng.random())
    r = np.sqrt((xx - cx) ** 2 + (yy - cy) ** 2) / (size * 0.75)
    r = np.clip(r, 0, 1)
    phase = rng.random() * 6.28
    value = 0.5 + 0.5 * np.cos(np.pi * r + phase * 0.0)
    value = np.clip(value * (0.7 + 0.3 * rng.random()) + 0.05, 0, 1)
    arr16 = np.round(value * 65535).astype(np.uint16)
    path = SRC / f"sky_{index:04d}.png"
    Image.frombytes("I;16", (size, size), arr16.tobytes()).save(path,
                                                                 compress_level=1)
    return path


def main() -> int:
    SRC.mkdir(parents=True, exist_ok=True)
    OUT.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ)
    env["HOME"] = "/home/dev"
    env["LD_LIBRARY_PATH"] = DEPS

    t_gen = time.perf_counter()
    sources = [write_source(i) for i in range(N)]
    gen_s = time.perf_counter() - t_gen

    failures = []
    valid = 0
    t0 = time.perf_counter()
    for i, src in enumerate(sources):
        use_oiiotool = (i % 2 == 0)
        ext = "png" if (i % 3 == 0) else "tif"
        dst = OUT / f"out_{i:04d}.{ext}"
        if use_oiiotool:
            cmd = [str(FX / "oiiotool"), str(src), "-d", "uint8",
                   "-o", str(dst)]
        else:
            cmd = [str(FX / "iconvert"), "-d", "uint8", str(src), str(dst)]
        proc = subprocess.run(cmd, env=env, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE)
        if proc.returncode != 0:
            failures.append({"i": i, "tool": "oiiotool" if use_oiiotool
                              else "iconvert", "rc": proc.returncode,
                              "err": proc.stderr.decode("utf-8", "replace")[-300:]})
            continue
        try:
            with Image.open(dst) as im:
                im.load()
                if im.size != (Image.open(src).size):
                    failures.append({"i": i, "reason": f"size mismatch {im.size}"})
                    continue
                if im.mode not in ("L", "RGB", "I"):
                    failures.append({"i": i, "reason": f"bad mode {im.mode}"})
                    continue
            valid += 1
        except Exception as exc:  # noqa: BLE001
            failures.append({"i": i, "reason": f"unreadable output: {exc}"})
    batch_s = time.perf_counter() - t0
    report = {
        "n": N, "valid": valid, "failures": len(failures),
        "gen_seconds": round(gen_s, 2),
        "batch_seconds": round(batch_s, 2),
        "ms_per_image": round(1000.0 * batch_s / N, 2),
        "failure_details": failures[:10],
        "pass": valid == N and not failures,
    }
    (ROOT / "batch1000-report.json").write_text(
        json.dumps(report, ensure_ascii=False, indent=2) + "\n")
    print(json.dumps({k: v for k, v in report.items()
                      if k != "failure_details"}, ensure_ascii=False, indent=2))
    if failures:
        print("first failures:", json.dumps(failures[:3], ensure_ascii=False))
    return 0 if report["pass"] else 1


if __name__ == "__main__":
    sys.exit(main())
