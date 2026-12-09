#!/usr/bin/env bash
# Reproduce the UID 74579 acceptance checks for the 16-bit -> 8-bit banding
# fix. Runs against the build tree in the task workspace and the lab harness
# under /home/dev/uid74579-accept (scripts and reports are mirrored in ./lab
# and ./reports).
set -euo pipefail

export HOME=/home/dev
export LD_LIBRARY_PATH=/home/dev/oiio-deps/usr/lib/x86_64-linux-gnu

REPO=/home/dev/feedback/uid74579
LAB=/home/dev/uid74579-accept
PY=python3

echo "== 1/4 incremental build =="
cmake --build "${REPO}/build" -j 16

echo "== 2/4 regression test (testsuite/dither, incl. new default 16->8) =="
ctest --test-dir "${REPO}/build" -R '^dither$' --output-on-failure

echo "== 3/4 quality / reference-equivalence / 1.1x timing gates =="
cd "${LAB}"
${PY} acceptance_check.py

echo "== 4/4 1000-image batch robustness =="
${PY} batch1000.py 1000

echo "VERIFY_OK: all acceptance gates passed"
