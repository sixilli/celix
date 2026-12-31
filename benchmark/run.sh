#!/usr/bin/env sh
# Recreates the cx vs hx startup benchmark on Linux / macOS.
# Run from the repository root:
#   sh benchmark/run.sh
set -eu

CX="${CX:-build/release/cx}"
HX="${HX:-$(command -v hx || true)}"
RUNS="${RUNS:-40}"
WARMUP="${WARMUP:-3}"

if [ ! -x "$CX" ]; then
    CX="$(command -v cx || true)"
fi
if [ -z "$CX" ] || [ ! -x "$CX" ]; then
    echo "cx binary not found; build release first or set CX=/path/to/cx" >&2
    exit 1
fi
if [ -z "$HX" ] || [ ! -x "$HX" ]; then
    echo "hx not found on PATH; install Helix or set HX=/path/to/hx" >&2
    exit 1
fi

mkdir -p build/benchmark
PTY_BENCH="build/benchmark/pty_bench"
UNAME_S="$(uname -s)"
if [ "$UNAME_S" = "Darwin" ]; then
    cc -O2 -Wall -Wextra benchmark/pty_bench.c -o "$PTY_BENCH"
else
    cc -O2 -Wall -Wextra benchmark/pty_bench.c -lutil -o "$PTY_BENCH"
fi

echo "cx: $CX"
echo "hx: $HX"
echo ""
echo "=== PTY Time to First Rendered Frame (n=$RUNS, warmup=$WARMUP) ==="
printf "cx (empty):       "; "$PTY_BENCH" -n "$RUNS" -w "$WARMUP" -m "NOR" -- "$CX"
printf "hx (empty):       "; "$PTY_BENCH" -n "$RUNS" -w "$WARMUP" -m "NOR" -- "$HX"
printf "cx (LICENSE):     "; "$PTY_BENCH" -n "$RUNS" -w "$WARMUP" -m "Apache License" -- "$CX" LICENSE
printf "hx (LICENSE):     "; "$PTY_BENCH" -n "$RUNS" -w "$WARMUP" -m "Apache License" -- "$HX" LICENSE
printf "cx (command.c):   "; "$PTY_BENCH" -n "$RUNS" -w "$WARMUP" -m "editor/command.h" -- "$CX" src/editor/command.c
printf "hx (command.c):   "; "$PTY_BENCH" -n "$RUNS" -w "$WARMUP" -m "editor/command.h" -- "$HX" src/editor/command.c
printf "cx (README.md):   "; "$PTY_BENCH" -n "$RUNS" -w "$WARMUP" -m "selection-first" -- "$CX" README.md
printf "hx (README.md):   "; "$PTY_BENCH" -n "$RUNS" -w "$WARMUP" -m "selection-first" -- "$HX" README.md

if [ -x "build/release/startup_bench" ]; then
    echo ""
    echo "=== Process Exit Floor (--version, n=50) ==="
    build/release/startup_bench -n 50 "$CX" --version
    build/release/startup_bench -n 50 "$HX" --version
fi
