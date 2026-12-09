# PROGRESS

Append-only log per milestone: what was built, exact commands, measured numbers (with load average), decisions, problems.

## Decisions

Made by the spec writer on 2026-12-09 (see SPEC.md for details).

1. **Data file**: `01302019.NASDAQ_ITCH50.gz` (orchestrator note). Checked reachable today: HTTP 200, 4,764,426,091 bytes, resumable. Download to `data/`, decompress with pigz, check the raw size is 11,245,883,092 bytes, then delete the .gz (peak 16.0 GB of the 20 GB budget).
2. **No md5 available**: the listed `.md5sum` returns 404. Integrity = gzip CRC32/ISIZE + exact size + sha256 in `results/data_manifest.json` + exact match with published message counts.
3. **Independent cross-check parser**: our own stdlib-only `tools/itch_count.py`, written from the spec, not from our C++. ZhexiongLiu/Nasdaq-ITCH-5.0 is Python 2 and computes VWAP, so it does not fit. The cross-check compares counts and per-type field checksums (byte-identical JSON), which is stronger than counts alone.
4. **Order index = open-addressing hash map with the order inline in the slot** (Fibonacci hash, linear probing, backward-shift delete). A 64 MiB prefix probe gives max ref ≈ 2.56 × new refs, so about 490M for the day; a flat array by ref would need ~5.9-7.9 GB, over the 6 GB cap. The flat array becomes ablation V6 only if M1's measured max ref says it fits.
5. **Price levels = sorted `std::vector` per side, best price at the back, linear scan from the touch.** Binary search is ablation V5. Level vectors are reserved at `R` (stock directory) time, so the hot path never allocates.
6. **Reference book with `std::map`/`unordered_map`** serves as the test oracle (differential tests) and baseline row V2. It is never in the fast path.
7. **Latency protocol**: the bullet's median and p99 come from per-message rdtsc timing (timer overhead measured and stated, not subtracted), in a separate run from throughput. The owner's batch protocol (steady_clock every 64 messages) is reported next to it, labelled as a 64-message mean whose tail is shorter. Reason: p99 of 64-message means is not a per-message p99, and the bullet says per message.
8. **Windowed mmap**: mmap once, prefault each 64 MiB window, `MADV_DONTNEED` behind. Latency is always measured on warm pages (orchestrator note) and peak RSS stays meaningful.
9. **Profiler**: `perf` is blocked (`perf_event_paranoid=4`), so callgrind (`--cache-sim=yes --branch-sim=yes`) plus rdtsc section timers; every fix is confirmed by real timing. The CV bullet will say "callgrind", not "perf".
10. **Zero-allocation definition**: counting global `operator new/delete`; allocations from the first `A`/`F` message to the end of file must be 0.
11. **charles-cooper baseline is consent-gated**: its LICENSE (commit `095ac97`, "add copilot poison") withholds all rights from machine-learning programs. Agents never read, copy or quote its source. The black-box clone/build/run in M5 happens only after the owner records consent here; otherwise M5 reports "not run (licence)" and shows its published 61 ns (2012 i7-3820) as context only.
12. **Data never committed**: test fixtures are synthetic hand-built bytes; `results/` holds only aggregates and a down-sampled AAPL BBO series (≤ 1 MB).
13. **Toolchain**: GCC 13.4 from the `quant` env (no clang on the host), C++20, Release flags `-O3 -march=native -g`; tests also built with ASan/UBSan. GoogleTest 1.18.0 and Google Benchmark 1.10.0 from the env.
14. **Build split**: 4 steps (M1 | M2+M3 | M4 | M5+M6), see SPEC.md §10.

## Log

(none yet)

## Problems

(none yet)
