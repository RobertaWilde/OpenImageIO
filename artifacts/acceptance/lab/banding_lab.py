#!/usr/bin/env python3
"""Banding acceptance lab for the UID 74579 16->8 bit conversion task.

Generates a smooth 16-bit "sky with concentric rings" gradient, loads 8-bit
conversion outputs, and computes banding / reference-deviation / timing
metrics.  Uses only numpy + Pillow (available under the default dev HOME).
"""
from __future__ import annotations

import argparse
import json
import math
import os
import subprocess
import sys
import time
from pathlib import Path

import numpy as np
from PIL import Image, ImageFilter


def make_sky16(path: Path, size: int = 1024, channels: int = 1,
               seed: int = 20261209) -> Path:
    """Write a smooth 16-bit radial-ring 'sky' gradient.

    The radial luminance is a monotone half-cosine ramp that traverses the
    full 16-bit range slowly, so naive rounding to 8 bits produces wide
    concentric contour bands (the reported 'ring banding').
    """
    rng = np.random.default_rng(seed)
    axis = np.arange(size, dtype=np.float64)
    yy, xx = np.meshgrid(axis, axis, indexing="ij")
    cx = size * (0.5 + rng.uniform(-0.02, 0.02))
    cy = size * (0.46 + rng.uniform(-0.02, 0.02))
    radius = np.sqrt((xx - cx) ** 2 + (yy - cy) ** 2)
    r_max = size * 0.72
    t = np.clip(radius / r_max, 0.0, 1.0)
    # Half-cosine ease: bright glow at centre, dark at the outer edge.
    radial = 0.5 + 0.5 * np.cos(np.pi * t)
    # Slow vertical sky drift so the image feels like a sky, not a chart.
    vertical = yy / max(1, size - 1)

    if channels == 1:
        value = np.clip(radial * 0.92 + 0.04 + 0.04 * (1.0 - vertical),
                        0.0, 1.0)
        arr16 = np.round(value * 65535.0).astype(np.uint16)
        Image.frombytes("I;16", (size, size), arr16.tobytes()).save(path)
    else:
        # RGB sky: warm glow core, cooler blue outer sky, each channel a
        # smooth ramp so every channel shows contour bands.
        top = np.array([0.10, 0.22, 0.45])      # deep blue zenith
        horizon = np.array([0.98, 0.72, 0.45])  # warm horizon
        base = top[None, None, :] * (1 - vertical[..., None]) \
            + horizon[None, None, :] * vertical[..., None]
        glow_gain = np.array([0.55, 0.45, 0.30])
        rgb = base + radial[..., None] * glow_gain[None, None, :]
        rgb = np.clip(rgb, 0.0, 1.0)
        arr16 = np.round(rgb * 65535.0).astype(">u2")  # big-endian RGB? no
        # Pillow has no RGB;16 mode, so write three 16-bit planes as a
        # multi-page TIFF? Instead caller uses the C++ generator for RGB.
        raise NotImplementedError("RGB16 is produced by sky_gen C++ tool")
    return path


def load_image(path: Path) -> np.ndarray:
    im = Image.open(path)
    im.load()
    arr = np.asarray(im)
    return arr


def make_slow_bands16(path: Path, size: int = 512,
                      lo8: int = 96, hi8: int = 160) -> Path:
    """Worst-case banding fixture: a slow radial ramp confined to a narrow
    8-bit window (only ``hi8-lo8`` output levels across the image), so naive
    rounding produces wide, unmistakable concentric bands.
    """
    axis = np.arange(size, dtype=np.float64)
    yy, xx = np.meshgrid(axis, axis, indexing="ij")
    cx = cy = (size - 1) / 2.0
    radius = np.sqrt((xx - cx) ** 2 + (yy - cy) ** 2)
    t = np.clip(radius / (size * 0.72), 0.0, 1.0)
    # Linear ramp across the narrow 8-bit window -> evenly spaced wide rings.
    level8 = lo8 + (hi8 - lo8) * t
    val16 = np.round(level8 / 255.0 * 65535.0).astype(np.uint16)
    Image.frombytes("I;16", (size, size), val16.tobytes()).save(path)
    return path


def to_float01(arr: np.ndarray) -> np.ndarray:
    if arr.dtype == np.uint16:
        return arr.astype(np.float64) / 65535.0
    if arr.dtype == np.uint8:
        return arr.astype(np.float64) / 255.0
    return arr.astype(np.float64)


def flat_run_fraction(img8: np.ndarray, run_len: int = 8,
                      sample_rows: int = 17) -> float:
    """Fraction of pixels lying in long constant runs along scanlines.

    Naive quantization of a smooth gradient yields long identical runs
    (the visible bands); dithering breaks runs into short fragments.
    """
    if img8.ndim == 2:
        chans = [img8]
    else:
        chans = [img8[..., c] for c in range(img8.shape[2])]
    h, w = chans[0].shape
    rows = np.linspace(h // 4, 3 * h // 4, sample_rows).astype(int)
    total = 0
    long_runs = 0
    for ch in chans:
        for r in rows:
            line = ch[r]
            changes = np.flatnonzero(np.diff(line)) + 1
            bounds = np.concatenate(([0], changes, [w]))
            lengths = np.diff(bounds)
            for start, length in zip(bounds[:-1], lengths):
                total += int(length)
                if length >= run_len:
                    long_runs += int(length)
    return long_runs / max(1, total)


def contour_ring_score(img8: np.ndarray) -> float:
    """Coherent concentric-contour energy along the central horizontal ray.

    Measures the total step magnitude of the middle scanline after a light
    smoothing that suppresses 1-pixel dither noise but keeps real contour
    steps.  High values mean visible staircase rings.
    """
    if img8.ndim == 2:
        chans = [img8]
    else:
        chans = [img8[..., c] for c in range(img8.shape[2])]
    scores = []
    for ch in chans:
        line = ch[ch.shape[0] // 2].astype(np.float64)
        smoothed = np.convolve(line, np.ones(3) / 3.0, mode="same")
        steps = np.abs(np.diff(smoothed))
        # Contour steps are ~1 level; dither averages out under the 3-tap.
        scores.append(float(np.mean(steps >= 0.6)))
    return float(np.mean(scores))


def floyd_steinberg_ref(src16: np.ndarray) -> np.ndarray:
    """Independent high-quality dither reference (error diffusion) -> uint8."""
    f = to_float01(src16).copy() * 255.0
    if f.ndim == 2:
        planes = [f]
        stacked = False
    else:
        planes = [f[..., c] for c in range(f.shape[2])]
    out_planes = []
    for plane in planes:
        a = plane.copy()
        h, w = a.shape
        q = np.floor(a + 0.5)
        for y in range(h):
            for x in range(w):
                old = a[y, x]
                new = min(255.0, max(0.0, round(old)))
                err = old - new
                a[y, x] = new
                if x + 1 < w:
                    a[y, x + 1] += err * 7 / 16
                if y + 1 < h:
                    if x - 1 >= 0:
                        a[y + 1, x - 1] += err * 3 / 16
                    a[y + 1, x] += err * 5 / 16
                    if x + 1 < w:
                        a[y + 1, x + 1] += err * 1 / 16
        out_planes.append(np.clip(np.round(a), 0, 255).astype(np.uint8))
    if src16.ndim == 2:
        return out_planes[0]
    return np.stack(out_planes, axis=-1)


def psnr_mae(a: np.ndarray, b: np.ndarray) -> tuple[float, float]:
    a = a.astype(np.float64)
    b = b.astype(np.float64)
    mae = float(np.mean(np.abs(a - b)))
    mse = float(np.mean((a - b) ** 2))
    psnr = float("inf") if mse == 0 else float(10 * math.log10(255.0 ** 2 / mse))
    return psnr, mae


def blur_rmse_vs_ideal(out8: np.ndarray, src16: np.ndarray,
                       sigma: float = 3.0) -> float:
    """RMSE of Gaussian-blurred output against blurred continuous ideal."""
    ideal = np.round(to_float01(src16) * 255.0)
    if out8.ndim == 2:
        ob = np.asarray(Image.fromarray(out8).filter(ImageFilter.GaussianBlur(sigma)))
        ib = np.asarray(Image.fromarray(ideal.astype(np.uint8)).filter(
            ImageFilter.GaussianBlur(sigma))) if ideal.dtype != np.uint8 else \
            np.asarray(Image.fromarray(ideal.astype(np.uint8)).filter(
                ImageFilter.GaussianBlur(sigma)))
        return float(np.sqrt(np.mean((ob.astype(np.float64) - ib.astype(np.float64)) ** 2)))
    vals = []
    for c in range(out8.shape[2]):
        ob = np.asarray(Image.fromarray(out8[..., c]).filter(
            ImageFilter.GaussianBlur(sigma))).astype(np.float64)
        ic = np.clip(ideal[..., c], 0, 255).astype(np.uint8)
        ib = np.asarray(Image.fromarray(ic).filter(
            ImageFilter.GaussianBlur(sigma))).astype(np.float64)
        vals.append(np.sqrt(np.mean((ob - ib) ** 2)))
    return float(np.mean(vals))


def analyze(out_path: Path, src_path: Path, ref8: np.ndarray | None = None) -> dict:
    out = load_image(out_path)
    src = load_image(src_path)
    metrics = {
        "output": str(out_path),
        "shape": list(out.shape),
        "dtype": str(out.dtype),
        "flat_run_frac_8": round(flat_run_fraction(out), 4),
        "contour_ring_score": round(contour_ring_score(out), 4),
        "blur_rmse": round(blur_rmse_vs_ideal(out, src), 4),
    }
    if ref8 is not None:
        if out.shape != ref8.shape:
            metrics["ref_shape_mismatch"] = list(ref8.shape)
        else:
            psnr, mae = psnr_mae(out, ref8)
            metrics["vs_fs_ref_psnr_db"] = round(psnr, 2)
            metrics["vs_fs_ref_mae_levels"] = round(mae, 4)
    return metrics


def time_command(cmd: list[str], runs: int = 11, warmup: int = 2,
                 env: dict | None = None, cwd: Path | None = None) -> dict:
    times = []
    last_rc = 0
    for i in range(runs + warmup):
        t0 = time.perf_counter()
        proc = subprocess.run(cmd, env=env, cwd=cwd,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        dt = time.perf_counter() - t0
        last_rc = proc.returncode
        if proc.returncode != 0:
            return {"ok": False, "rc": proc.returncode,
                    "stderr": proc.stderr.decode("utf-8", "replace")[-2000:],
                    "cmd": cmd}
        if i >= warmup:
            times.append(dt)
    arr = np.array(times)
    return {"ok": True, "rc": last_rc, "runs": runs,
            "median_s": round(float(np.median(arr)), 4),
            "min_s": round(float(arr.min()), 4),
            "mean_s": round(float(arr.mean()), 4), "times_s": [round(float(t), 4) for t in times]}


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("command", choices=["gen", "gen-slow", "analyze", "fsref"])
    ap.add_argument("--src", type=Path)
    ap.add_argument("--out", type=Path)
    ap.add_argument("--size", type=int, default=1024)
    ap.add_argument("--ref-out", type=Path)
    ap.add_argument("--json-out", type=Path)
    args = ap.parse_args()

    if args.command == "gen":
        path = args.src or Path("sky_rings16.tif")
        make_sky16(path, size=args.size, channels=1)
        print(f"wrote {path}")
        return 0
    if args.command == "gen-slow":
        path = args.src or Path("slow_bands16.tif")
        make_slow_bands16(path, size=args.size)
        print(f"wrote {path}")
        return 0
    if args.command == "fsref":
        src = load_image(args.src)
        ref = floyd_steinberg_ref(src)
        Image.fromarray(ref, mode="L" if ref.ndim == 2 else "RGB").save(args.ref_out)
        print(f"wrote {args.ref_out}")
        return 0
    if args.command == "analyze":
        ref8 = None
        if args.ref_out and args.ref_out.exists():
            ref8 = load_image(args.ref_out)
        m = analyze(args.out, args.src, ref8)
        text = json.dumps(m, ensure_ascii=False, indent=2)
        print(text)
        if args.json_out:
            args.json_out.write_text(text + "\n")
        return 0
    return 2


if __name__ == "__main__":
    sys.exit(main())
