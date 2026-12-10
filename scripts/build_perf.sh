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
if [ -d "$E" ]; then   # this host's toolchain; elsewhere plain cmake/ninja/g++ from PATH
  CMAKE=$E/bin/cmake
  CFG=(-G Ninja -DCMAKE_MAKE_PROGRAM=$E/bin/ninja -DCMAKE_CXX_COMPILER=$E/bin/x86_64-conda-linux-gnu-g++ -DCMAKE_PREFIX_PATH=$E
       "-DCMAKE_EXE_LINKER_FLAGS=-L$E/lib -Wl,-rpath,$E/lib")
else
  CMAKE=cmake
  CFG=(-G Ninja)
fi
mkdir -p build-perf
# Build the targets that exist in the tree being built: old refs (perf-v0) have no callgrind or pfw target.
build_and_copy() {  # build_and_copy BUILD_DIR SOURCE_DIR
  local want="itch_bench itch_bench_sections itch_bench_callgrind itch_bench_pfw" have="" t
  for t in $want; do
    if grep -q "add_executable($t " "$2/CMakeLists.txt"; then have="$have $t"; fi
  done
  "$CMAKE" --build "$1" -j4 --target $have
  for t in $have; do [ -f "$1/$t" ] && cp "$1/$t" "build-perf/${t}_$NAME"; done
}
if [ -z "$REF" ]; then
  build_and_copy build .
  exit 0
fi
SRC=logs/perf_src_${NAME}_$(date +%s)   # a fresh folder each time, so nothing has to be deleted
mkdir -p "$SRC"
git archive "$REF" | tar -x -C "$SRC"
"$CMAKE" -S "$SRC" -B "$SRC/build" "${CFG[@]}" -DCMAKE_BUILD_TYPE=Release > /dev/null
build_and_copy "$SRC/build" "$SRC"
