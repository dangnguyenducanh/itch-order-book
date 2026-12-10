#!/usr/bin/env bash
# M5: black-box comparison with charles-cooper/itch-order-book on the same file, the same core, whole-process wall time.
#
# THIS SCRIPT IS FOR THE OWNER TO RUN. The agents that built this repo did not run it and did not read, copy or quote
# the cooper source: its LICENSE (commit 095ac97) grants no rights to machine-learning programs (SPEC.md risk R8,
# PROGRESS.md Decision 38). A person runs it; it needs nothing from an agent.
#
#   scripts/run_cooper.sh                 clone at the pinned commit, build with its README's g++ line, 5 interleaved reps
#   REPS=3 OUT=/tmp/x.json scripts/run_cooper.sh
#   COOPER_BIN=/path/to/program scripts/run_cooper.sh      skip clone+build, time any program that reads the file on stdin
#                                                            (this is how the script itself was tested, with a stub)
#
# Both programs are timed the same way: `/usr/bin/time` around the whole process, so ns/msg = wall / messages.
# Ours is `itch_bench --variant fast --mode throughput` (mmap windows, look-ahead prefetch); cooper reads the file on
# stdin. The I/O paths differ (mmap against read()), and that is part of what is being compared. The page cache is warmed
# by `cat` first. The cooper program is never patched: if it fails on this file, the row says "failed" and the exit status.
set -euo pipefail
cd "$(dirname "$0")/.."
REPS=${REPS:-5}
PY=${PY:-python3}
CORE=${CORE:-2}
F=${F:-data/01302019.NASDAQ_ITCH50}
OURS=${OURS:-build/itch_bench}
OUT=${OUT:-results/cooper_vs_ours.json}
MSGS=368366634                       # results/counts_full_day.json: total
COMMIT=095ac97ef46c72411a62dd9148d96d2e3ace3305
export CUDA_VISIBLE_DEVICES=""
mkdir -p logs results

if [ -z "${COOPER_BIN:-}" ]; then
  if [ ! -d third_party/itch-order-book ]; then
    mkdir -p third_party
    git clone https://github.com/charles-cooper/itch-order-book third_party/itch-order-book
  fi
  git -C third_party/itch-order-book checkout -q "$COMMIT"
  # the build line from its README: g++ -O3 -march=native -std=c++1y main.cpp bufferedreader.cpp
  (cd third_party/itch-order-book && ${CXX:-g++} -O3 -march=native -std=c++1y main.cpp bufferedreader.cpp -o a.out)
  COOPER_BIN=third_party/itch-order-book/a.out
fi

cat "$F" > /dev/null                 # warm the page cache (11 GB; the host may evict part of it, the result file records load only)
TSV=$(mktemp)
for rep in $(seq 1 "$REPS"); do
  # interleaved: ours, cooper, ours, cooper, ...
  taskset -c "$CORE" /usr/bin/time -o logs/cooper_time.txt -f "%e %M %x" "$OURS" "$F" --variant fast --mode throughput \
    > logs/cooper_ours.out 2>&1 || true
  read -r w m x < logs/cooper_time.txt; echo -e "ours\t$rep\t$w\t$m\t$x" >> "$TSV"
  taskset -c "$CORE" /usr/bin/time -o logs/cooper_time.txt -f "%e %M %x" "$COOPER_BIN" < "$F" \
    > logs/cooper_theirs.out 2>&1 || true
  read -r w m x < logs/cooper_time.txt; echo -e "cooper\t$rep\t$w\t$m\t$x" >> "$TSV"
done

"$PY" - "$TSV" "$OUT" "$MSGS" "$COMMIT" <<'PY'
import json, statistics, sys, datetime, os
tsv, out, msgs, commit = sys.argv[1], sys.argv[2], int(sys.argv[3]), sys.argv[4]
res = {"messages": msgs, "cooper_commit": commit, "core": os.environ.get("CORE", "2"),
       "load_avg_at_end": open("/proc/loadavg").read().split()[:3],
       "date": datetime.datetime.now().isoformat(timespec="seconds"), "programs": {}}
for line in open(tsv):
    name, rep, wall, rss, status = line.split()
    p = res["programs"].setdefault(name, {"reps": []})
    p["reps"].append({"rep": int(rep), "wall_s": float(wall), "peak_rss_kb": int(rss), "exit_status": int(status)})
for name, p in res["programs"].items():
    ok = [r["wall_s"] for r in p["reps"] if r["exit_status"] == 0]
    p["n_ok"], p["n_reps"] = len(ok), len(p["reps"])
    if ok:
        p["median_wall_s"], p["min_wall_s"], p["max_wall_s"] = statistics.median(ok), min(ok), max(ok)
        p["median_ns_per_msg"] = statistics.median(ok) / msgs * 1e9
        p["median_msgs_per_s"] = msgs / statistics.median(ok)
    else:
        p["failed"] = "every rep exited non-zero; see exit_status"
json.dump(res, open(out, "w"), indent=2, sort_keys=True)
print(json.dumps(res, indent=2, sort_keys=True))
PY
rm -f "$TSV"
