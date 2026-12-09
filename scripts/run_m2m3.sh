#!/usr/bin/env bash
# M2 + M3 results: the AAPL book (fast and reference), the all-stock book, the differential runs, the independent
# Python AAPL book, and the validation table. Correctness runs, not benchmarks: wall times are informational.
# C++ runs are pinned to core 2; the slow Python book runs at the same time on core 9 (a free core for long CPU jobs).
# Usage: scripts/run_m2m3.sh [build-dir] [python]       (defaults: build, python)
set -euo pipefail
cd "$(dirname "$0")/.."
B=${1:-build}
PY=${2:-python}
F=data/01302019.NASDAQ_ITCH50
export CUDA_VISIBLE_DEVICES=""
mkdir -p results logs

# 0. Independent Python book for AAPL (about 6 minutes), in the background.
taskset -c 9 "$PY" tools/aapl_book.py "$F" --symbol AAPL --json results/aapl_python_book.json > logs/aapl_python_book.log 2>&1 &
PYPID=$!

# 1. AAPL, whole day, both books; the BBO files must be byte-identical.
taskset -c 2 "$B/itch_book" "$F" --symbol AAPL --every 1000 --csv results/aapl_bbo.csv --json results/aapl_book_summary.json
taskset -c 2 "$B/itch_book" "$F" --symbol AAPL --every 1000 --book ref --csv results/aapl_bbo_ref.csv --json results/aapl_book_summary_ref.json
cmp results/aapl_bbo.csv results/aapl_bbo_ref.csv && echo "aapl_bbo.csv: fast and reference books byte-identical"

# 2. AAPL after exactly the first 50,000,000 messages, both books.
taskset -c 2 "$B/itch_book" "$F" --symbol AAPL --limit 50000000 --json results/aapl_first50M.json
taskset -c 2 "$B/itch_book" "$F" --symbol AAPL --limit 50000000 --book ref --json results/aapl_first50M_ref.json

# 3. Official AAPL prices for the sanity check (network; skipped if the file exists).
[ -f results/aapl_reference.json ] || "$PY" tools/aapl_reference.py --out results/aapl_reference.json

# 4. All stocks, whole day. /usr/bin/time gives the peak RSS the cap is checked against.
taskset -c 2 /usr/bin/time -v "$B/itch_book" "$F" --all --cross-csv results/locked_crossed_events.csv \
  --json results/book_stats_full_day.json 2> logs/all_fast.time
tail -n 25 logs/all_fast.time | grep -E "Maximum resident|Elapsed" || true
taskset -c 2 /usr/bin/time -v "$B/itch_book" "$F" --all --book ref --json results/book_stats_full_day_ref.json 2> logs/all_ref.time
tail -n 25 logs/all_ref.time | grep -E "Maximum resident|Elapsed" || true

# 5. Differential: fast vs reference at full depth. First 50M at every 1M, then the full day at every 1M.
taskset -c 2 "$B/itch_book" "$F" --diff --limit 50000000 --check-every 1000000 --json results/diff_first50M.json
taskset -c 2 "$B/itch_book" "$F" --diff --check-every 1000000 --json results/diff_full_day.json

wait $PYPID
"$PY" tools/check_book_results.py
