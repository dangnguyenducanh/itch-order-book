#!/usr/bin/env bash
# Callgrind profile of the fast book on a window of the day, plus the rdtsc section timers (SPEC M4).
#   scripts/run_profile.sh STEP [FROM] [TO]       STEP names the output: results/profile_STEP.txt, results/profile_STEP_sections.json
# Needs build-perf/itch_bench_callgrind_STEP and build-perf/itch_bench_sections_STEP (scripts/build_perf.sh STEP).
# callgrind simulates a cache and a branch predictor, not this CPU: it says where instructions and misses are, never how
# many nanoseconds they cost. Every fix is therefore confirmed by real timing. The callgrind run is on core 9 (not a timing core); the section-timer run is on core 2 (SEC_CORE).
# perf is blocked on this host (kernel.perf_event_paranoid=4).
set -euo pipefail
cd "$(dirname "$0")/.."
STEP=$1
FROM=${2:-200000000}
TO=${3:-220000000}
EXTRA=${EXTRA:-}   # extra itch_bench arguments, e.g. EXTRA="--lookahead 0"
E=${CONDA_ENV:-$HOME/miniconda3/envs/quant}
F=data/01302019.NASDAQ_ITCH50
mkdir -p logs/cg results
OUT=logs/cg/callgrind.$STEP.out
taskset -c 9 $E/bin/valgrind --tool=callgrind --cache-sim=yes --branch-sim=yes --instr-atstart=no \
  --callgrind-out-file=$OUT build-perf/itch_bench_callgrind_$STEP $F --variant fast --mode throughput $EXTRA \
  --limit "$TO" --profile-from "$FROM" --json logs/cg/$STEP.json 2> logs/cg/$STEP.valgrind.log
# CALLGRIND_DUMP_STATS in the program writes the profiled window to <out>.1 and the (empty) rest at exit to <out>.
PROF=$OUT.1
{
  echo "# callgrind profile of '$STEP': messages $FROM..$TO of the day, fast book (--cache-sim=yes --branch-sim=yes)."
  echo "# Ir = instructions, D1mr/DLmr = L1 / last-level data read misses (simulated), Bcm/Bim = mispredicted conditional / indirect branches."
  echo "# Inlined code is attributed to the file it came from, so 'measure' rows are the dispatch/handlers inlined into the loop."
  $E/bin/callgrind_annotate --auto=no --show=Ir,D1mr,DLmr,Bcm,Bim --threshold=97 $PROF 2>&1 | sed -E 's#/home/[^ ]*/itch-order-book/##g; s#itch::Books<itch::LinearScan, true>#Books#g; s#itch::OrderMap<true>#OrderMap#g; s#\(anonymous namespace\)::Measured \(anonymous namespace\)::measure<[^ ]*>#measure<..>#g' | cut -c1-260 | sed -n '/^Events shown/,$p'
  echo
  echo "# Hot source lines (>= 1% of Ir, or >= 3% of DLmr or Bcm); columns Ir, D1mr, DLmr, Bcm:"
  $E/bin/callgrind_annotate --auto=yes --show=Ir,D1mr,DLmr,Bcm --threshold=97 --include=. $PROF 2>&1 | PYTHONNOUSERSITE=1 $E/bin/python tools/cg_hot_lines.py
} > results/profile_$STEP.txt
taskset -c ${SEC_CORE:-2} build-perf/itch_bench_sections_$STEP $F --variant fast --mode throughput $EXTRA --limit "$TO" \
  --json results/profile_${STEP}_sections.json 2>/dev/null
echo done "$STEP"
