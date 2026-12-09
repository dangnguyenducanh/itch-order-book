#!/usr/bin/env bash
# Turn logs/cg/callgrind.STEP.out.1 (the profiled window, written by run_profile.sh) into results/profile_STEP.txt.
#   scripts/annotate_profile.sh STEP [FROM] [TO]
set -euo pipefail
cd "$(dirname "$0")/.."
STEP=$1
FROM=${2:-200000000}
TO=${3:-220000000}
E=${CONDA_ENV:-$HOME/miniconda3/envs/quant}
PROF=logs/cg/callgrind.$STEP.out.1
# names are shortened for reading: absolute paths, the temp source folder of a git-archive build, the long template names
CLEAN='s#/home/[^ ]*/itch-order-book/##g; s#logs/perf_src_[A-Za-z0-9_]*/##g; s#itch::Books<itch::LinearScan, true>#Books#g; s#itch::Books<itch::LinearScan, true, OrderMap >#Books#g; s#itch::OrderMap<true>#OrderMap#g; s#\(anonymous namespace\)::BookRun<[^ ]*>#BookRun#g; s#\(anonymous namespace\)::Measured \(anonymous namespace\)::measure<[^ ]*>#measure<..>#g'
{
  echo "# callgrind profile of '$STEP': messages $FROM..$TO of the day, fast book (--cache-sim=yes --branch-sim=yes)."
  echo "# Ir = instructions, D1mr/DLmr = L1 / last-level data read misses (simulated), Bcm/Bim = mispredicted conditional / indirect branches."
  echo "# Inlined code is attributed to the file it came from, so BookRun rows are the dispatch and handlers inlined into the loop."
  echo "# callgrind ignores prefetch instructions and has a simpler branch predictor than the CPU: read it for where instructions"
  echo "# and misses are, never for how many nanoseconds they cost (PERF_LOG.md has the timed results)."
  $E/bin/callgrind_annotate --auto=no --show=Ir,D1mr,DLmr,Bcm,Bim --threshold=97 "$PROF" 2>&1 | sed -E "$CLEAN" | cut -c1-250 | sed -n '/^Events shown/,$p'
  echo
  echo "# Hot source lines (>= 1% of Ir, or >= 3% of DLmr or Bcm); columns Ir, D1mr, DLmr, Bcm:"
  $E/bin/callgrind_annotate --auto=yes --show=Ir,D1mr,DLmr,Bcm --threshold=97 --include=. "$PROF" 2>&1 \
    | PYTHONNOUSERSITE=1 $E/bin/python tools/cg_hot_lines.py | sed -E "$CLEAN"
} > results/profile_$STEP.txt
