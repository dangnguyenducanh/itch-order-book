#!/usr/bin/env bash
# Build itch_bench (and the sections build) into build-perf/, so two versions can be run side by side.
#   scripts/build_perf.sh NAME          builds the working tree (./build) and copies the binaries
#   scripts/build_perf.sh NAME REF      exports git REF with `git archive` into logs/perf_src_NAME_<time> and builds that
# Binaries: build-perf/itch_bench_NAME and build-perf/itch_bench_sections_NAME.
set -euo pipefail
cd "$(dirname "$0")/.."
NAME=$1
REF=${2:-}
E=${CONDA_ENV:-$HOME/miniconda3/envs/quant}
mkdir -p build-perf
if [ -z "$REF" ]; then
  $E/bin/cmake --build build -j4 --target itch_bench itch_bench_sections itch_bench_callgrind itch_bench_pfw
  cp build/itch_bench "build-perf/itch_bench_$NAME"
  cp build/itch_bench_sections "build-perf/itch_bench_sections_$NAME"
  cp build/itch_bench_callgrind "build-perf/itch_bench_callgrind_$NAME"
  cp build/itch_bench_pfw "build-perf/itch_bench_pfw_$NAME"
  exit 0
fi
SRC=logs/perf_src_${NAME}_$(date +%s)   # a fresh folder each time, so nothing has to be deleted
mkdir -p "$SRC"
git archive "$REF" | tar -x -C "$SRC"
$E/bin/cmake -S "$SRC" -B "$SRC/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_MAKE_PROGRAM=$E/bin/ninja \
  -DCMAKE_CXX_COMPILER=$E/bin/x86_64-conda-linux-gnu-g++ -DCMAKE_PREFIX_PATH=$E \
  "-DCMAKE_EXE_LINKER_FLAGS=-L$E/lib -Wl,-rpath,$E/lib" > /dev/null
$E/bin/cmake --build "$SRC/build" -j4 --target itch_bench itch_bench_sections itch_bench_callgrind itch_bench_pfw
cp "$SRC/build/itch_bench" "build-perf/itch_bench_$NAME"
cp "$SRC/build/itch_bench_sections" "build-perf/itch_bench_sections_$NAME"
cp "$SRC/build/itch_bench_callgrind" "build-perf/itch_bench_callgrind_$NAME"
cp "$SRC/build/itch_bench_pfw" "build-perf/itch_bench_pfw_$NAME" 2>/dev/null || true   # older refs have no pfw target
