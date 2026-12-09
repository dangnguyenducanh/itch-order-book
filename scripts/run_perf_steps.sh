#!/usr/bin/env bash
# Before/after numbers for every optimisation in PERF_LOG.md (SPEC M4): whole day, interleaved reps on core 2, one JSON per
# step in results/perf/. Fixes that helped and attempts that did not are measured the same way.
#   scripts/run_perf_steps.sh [REPS] [python]
# Binaries (scripts/build_perf.sh): build-perf/itch_bench_v0 = the first correct version (before any fix),
# build-perf/itch_bench_final = the final version, build-perf/itch_bench_pfw_final = final with write-intent prefetch.
set -euo pipefail
cd "$(dirname "$0")/.."
REPS=${1:-5}
PY=${2:-python3}
export CUDA_VISIBLE_DEVICES=""
mkdir -p results/perf logs/hist_perf
N=build-perf/itch_bench
M="$PY tools/bench_matrix.py --core 2 --reps $REPS --hist-dir logs/hist_perf"

# Fix 1 and fix 2 in one interleaved matrix: A = before, B = + order-slot prefetch, C = + level-tail prefetch (final).
$M --out results/perf/p1_p2_prefetch.json \
  --run A_before:${N}_v0:fast:throughput \
  --run B_slot_prefetch:${N}_final:fast:throughput:"--no-level-prefetch" \
  --run C_slot_and_level_prefetch:${N}_final:fast:throughput \
  --run A_before:${N}_v0:fast:latency \
  --run B_slot_prefetch:${N}_final:fast:latency:"--no-level-prefetch" \
  --run C_slot_and_level_prefetch:${N}_final:fast:latency

# Failed attempt 1: block scan of the last 8 levels. Without prefetch (where the profile found the scan) and with it.
$M --out results/perf/x1_block_scan.json \
  --run linear_noprefetch:${N}_final:fast:throughput:"--lookahead 0" \
  --run block_noprefetch:${N}_final:block:throughput:"--lookahead 0" \
  --run linear_final:${N}_final:fast:throughput \
  --run block_final:${N}_final:block:throughput

# Failed attempt 2: write-intent prefetch (prefetchw) of the order slot.
$M --out results/perf/x2_write_prefetch.json \
  --run read_prefetch:${N}_final:fast:throughput \
  --run write_prefetch:${N}_pfw_final:fast:throughput

# Neutral attempt 3: 2 MiB pages for the order map, without and with the prefetch.
$M --out results/perf/x3_huge_pages.json \
  --run small_noprefetch:${N}_final:fast:throughput:"--lookahead 0" \
  --run huge_noprefetch:${N}_final:fast:throughput:"--lookahead 0 --huge" \
  --run small_final:${N}_final:fast:throughput \
  --run huge_final:${N}_final:fast:throughput:"--huge"

# Neutral attempt 4: the validation bookkeeping compiled out (kStats = false).
$M --out results/perf/x4_validation_bookkeeping.json \
  --run with_bookkeeping:${N}_final:fast:throughput \
  --run without_bookkeeping:${N}_final:nostats:throughput
