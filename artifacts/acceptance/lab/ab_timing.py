#!/usr/bin/env python3
"""Paired A/B timing: pristine baseline build vs fixed build."""
import os
import statistics
import subprocess
import sys
import time

D = "/home/dev/oiio-deps/usr/lib/x86_64-linux-gnu"
FX = "/home/dev/feedback/uid74579/build/bin"
BS = "/home/dev/uid74579-accept/oiiobase/build/bin"
CWD = "/home/dev/uid74579-accept"


def one(cmd, env):
    t0 = time.perf_counter()
    p = subprocess.run(cmd, env=env, cwd=CWD, stdout=subprocess.DEVNULL,
                       stderr=subprocess.PIPE)
    dt = time.perf_counter() - t0
    if p.returncode != 0:
        raise RuntimeError(p.stderr.decode("utf-8", "replace")[-500:])
    return dt


def measure(cmd, env, reps):
    return [one(cmd, env) for _ in range(reps)]


def main():
    reps = int(sys.argv[1]) if len(sys.argv) > 1 else 15
    env = dict(os.environ)
    env["HOME"] = "/home/dev"
    env["LD_LIBRARY_PATH"] = D
    cases = []
    for size, img in [("1k", "sky_rings16.png"), ("2k", "sky_rings2k.png")]:
        cases += [
            (f"oiiotool png->png {size}",
             [f"{BS}/oiiotool", img, "-d", "uint8", "-o", f"ab-base-{size}.png"],
             [f"{FX}/oiiotool", img, "-d", "uint8", "-o", f"ab-fix-{size}.png"]),
            (f"oiiotool png->tif {size}",
             [f"{BS}/oiiotool", img, "-d", "uint8", "-o", f"ab-base-{size}.tif"],
             [f"{FX}/oiiotool", img, "-d", "uint8", "-o", f"ab-fix-{size}.tif"]),
            (f"iconvert png->tif {size}",
             [f"{BS}/iconvert", "-d", "uint8", img, f"ab-iconv-base-{size}.tif"],
             [f"{FX}/iconvert", "-d", "uint8", img, f"ab-iconv-fix-{size}.tif"]),
        ]
    for name, base_cmd, fix_cmd in cases:
        for cmd in (base_cmd, fix_cmd):
            measure(cmd, env, 3)  # warmup
        tb, tf = [], []
        for _ in range(reps):  # alternate to balance host load
            tb.append(one(base_cmd, env))
            tf.append(one(fix_cmd, env))
        bm, fm = statistics.median(tb), statistics.median(tf)
        bmin, fmin = min(tb), min(tf)
        print(f"{name:26s} base med={bm*1000:6.1f} min={bmin*1000:6.1f} | "
              f"fix med={fm*1000:6.1f} min={fmin*1000:6.1f} | "
              f"ratio med={fm/bm:.3f} min={fmin/bmin:.3f}")


if __name__ == "__main__":
    main()
