#!/usr/bin/env bash
# M1 results: full-day counts, the 10M-message cross-check against the independent Python parser, and the
# frame-walk / parse-only timing (5 interleaved reps). Every run is pinned to core 2 (my resource rules).
# Usage: scripts/run_m1.sh [build-dir] [python]       (defaults: build, python)
set -euo pipefail
cd "$(dirname "$0")/.."
B=${1:-build}
PY=${2:-python}
F=data/01302019.NASDAQ_ITCH50
mkdir -p results logs

# 1. Full-day counts, no checksums (the pure counting pass).
taskset -c 2 "$B/itch_count" "$F" --json results/counts_full_day.json

# 2. Cross-check on the first 10M messages: both programs write the same JSON, so cmp is the test.
taskset -c 2 "$B/itch_count" "$F" --limit 10000000 --checksums --json results/xcheck_first10M_cpp.json
taskset -c 2 "$PY" tools/itch_count.py "$F" --limit 10000000 --json results/xcheck_first10M_py.json
cmp results/xcheck_first10M_cpp.json results/xcheck_first10M_py.json && echo "xcheck: byte-identical"

# 3. Timing. Warm the page cache first so the reps measure the CPU, not the disk (fincore % is recorded per rep).
cat "$F" > /dev/null
taskset -c 2 /usr/bin/time -v "$B/itch_count" "$F" --bench-reps 5 --bench-json results/parse_timing.json
