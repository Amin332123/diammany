#!/bin/sh
# Test like a weak old computer: only 2 CPU cores, capped memory.
# Usage: scripts/run_constrained.sh MODEL.gguf
#
# Every step's exit status is checked: a failing test makes this
# script fail. (No `cmd | tail` pipelines — POSIX sh has no pipefail,
# so output is captured to a temp file and the status checked first.)
set -eu

if [ "$#" -ne 1 ]; then
  echo "usage: run_constrained.sh MODEL.gguf" >&2
  exit 2
fi
# Absolutise the model path against the caller's folder before cd.
MODEL="$1"
case "$MODEL" in
  /*) ;;
  *) MODEL="$PWD/$MODEL" ;;
esac
cd "$(dirname "$0")/.."

# Preflight: inputs must exist, with a clear message if not.
if [ ! -f "$MODEL" ]; then
  echo "ERROR: model not found: $MODEL" >&2
  exit 1
fi
if [ ! -x ./build/engine_tests ]; then
  echo "ERROR: ./build/engine_tests not found. Build first:" >&2
  echo "  cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build" >&2
  exit 1
fi
if [ -x ./build/diammany ]; then
  BIN=./build/diammany
elif [ -x ./build/engine-core ]; then
  BIN=./build/engine-core
else
  echo "ERROR: neither ./build/diammany nor ./build/engine-core found." >&2
  exit 1
fi

# Pin to 2 cores when possible; on a single-core or cpuset-restricted
# machine (exactly the weak hardware this targets) run unpinned and
# say so, instead of failing.
TASKSET=""
CORES="$(nproc 2>/dev/null || echo 1)"
case "$CORES" in *[!0-9]*|'') CORES=1 ;; esac
if command -v taskset >/dev/null 2>&1 && [ "$CORES" -ge 2 ]; then
  TASKSET="taskset -c 0,1"
else
  echo "NOTE: cannot pin to 2 cores here (cores: $CORES); running unpinned."
fi

LOG="$(mktemp)"
trap 'rm -f "$LOG"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

echo "== hardware of this machine =="
nproc 2>/dev/null || true
grep -m1 "model name" /proc/cpuinfo 2>/dev/null || echo "(CPU model unknown)"
if command -v free >/dev/null 2>&1; then
  free -h > "$LOG" 2>/dev/null || true
  head -2 "$LOG" 2>/dev/null || true
fi

echo "== unit tests on 2 cores =="
# $TASKSET is intentionally word-split ("" or "taskset -c 0,1").
# shellcheck disable=SC2086
if $TASKSET ./build/engine_tests tests/fixtures "$MODEL" > "$LOG" 2>&1; then
  tail -3 "$LOG"
else
  _status=$?
  cat "$LOG" >&2
  echo "ERROR: unit tests FAILED under constraint (exit $_status)." >&2
  exit "$_status"
fi

echo "== generation on 2 cores, 1GB address-space cap =="
# ulimit -v is not POSIX but dash/bash on Linux both support it.
# shellcheck disable=SC2086,SC3045
( ulimit -v 1048576; $TASKSET "$BIN" -m "$MODEL" --chat \
    -p "What is the capital of France? One short sentence." -n 40 \
    --threads 2 --ctx 512 --stats )

echo "== longer decode on 2 cores =="
# shellcheck disable=SC2086
$TASKSET "$BIN" -m "$MODEL" -p "The capital of France is" \
  -n 64 --threads 2 --ctx 512 --stats
echo "== constrained run passed =="
