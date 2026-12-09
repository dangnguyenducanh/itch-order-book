#!/usr/bin/env bash
# Everything M4 measures, in order, one job at a time on core 2 (about 3-4 hours on this host):
#   1. headline matrix V0-V6 (results/bench_full_day.json)      2. before/after step files (results/perf/*.json)
#   3. Google Benchmark micro-benchmarks (results/micro.json)   4. latency plot and histogram CSVs
# Usage: scripts/run_m4.sh [REPS] [python]      Start with: setsid nohup scripts/run_m4.sh 5 PY > logs/run_m4.log 2>&1 &
set -euo pipefail
cd "$(dirname "$0")/.."
REPS=${1:-5}
PY=${2:-python3}
export CUDA_VISIBLE_DEVICES=""
scripts/run_bench.sh "$REPS" "$PY"
scripts/run_perf_steps.sh "$REPS" "$PY"
taskset -c 2 build/micro_bench --benchmark_out=results/micro.json --benchmark_out_format=json --benchmark_repetitions=5 \
  --benchmark_report_aggregates_only=true --benchmark_min_time=0.3s > logs/micro.log 2>&1
"$PY" tools/plot_latency.py
echo "run_m4 finished $(date)"
