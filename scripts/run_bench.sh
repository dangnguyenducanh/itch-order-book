#!/usr/bin/env bash
# M4 headline matrix (SPEC section 7): V0-V6 on the whole day, interleaved reps pinned to core 2.
#   scripts/run_bench.sh [REPS] [python]       writes results/bench_full_day.json (rewritten after every rep)
# Needs build-perf/itch_bench_v0 (the first correct version, git tag perf-v0 plus harness) and build-perf/itch_bench_final
# (scripts/build_perf.sh final HEAD). V7 (charles-cooper) is milestone M5, not here.
# Order inside a rep: throughput runs first, then latency (rdtsc per message), then batch-64; every configuration once per rep.
set -euo pipefail
cd "$(dirname "$0")/.."
REPS=${1:-5}
PY=${2:-python3}
export CUDA_VISIBLE_DEVICES=""
mkdir -p results logs/hist
N=build-perf/itch_bench
"$PY" tools/bench_matrix.py --out results/bench_full_day.json --reps "$REPS" --core 2 --hist-dir logs/hist \
  --run V0_walk:${N}_final:walk:throughput \
  --run V1_parse:${N}_final:parse:throughput \
  --run V2_ref_book:${N}_final:ref:throughput \
  --run V3_first_version:${N}_v0:fast:throughput \
  --run V4_fast:${N}_final:fast:throughput \
  --run V5_binary_search:${N}_final:binsearch:throughput \
  --run V6_flat_array:${N}_final:flat:throughput \
  --run V2_ref_book:${N}_final:ref:latency \
  --run V3_first_version:${N}_v0:fast:latency \
  --run V4_fast:${N}_final:fast:latency \
  --run V5_binary_search:${N}_final:binsearch:latency \
  --run V6_flat_array:${N}_final:flat:latency \
  --run V4_fast:${N}_final:fast:batch \
  --run V2_ref_book:${N}_final:ref:batch
