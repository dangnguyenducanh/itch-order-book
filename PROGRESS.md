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

Added by build step 1 (M1), 2026-12-09:

15. **Linking on this host**: the env's GoogleTest was built against a newer libstdc++ (6.0.36) than the compiler's own (GCC 13.4), so the link fails with `undefined reference to __cxa_call_terminate@CXXABI_1.3.15` unless `-L$ENV/lib` comes first. Configure with `-DCMAKE_EXE_LINKER_FLAGS="-L$ENV/lib -Wl,-rpath,$ENV/lib"` (host-specific, kept out of CMakeLists.txt and the README's generic commands).
16. **`add_test`, not `gtest_discover_tests`**: discovery runs the test binary at build time; under ASan that run crashed when launched from `cmake -P` (the binary passes when run directly). One ctest entry per executable is enough.
17. **ASan/UBSan runs on the big file need `ASAN_OPTIONS=detect_leaks=0`**: LeakSanitizer's exit scan crashes (DEADLYSIGNAL) with the 11 GB file mapped, after the program has finished its work. Not a leak: the output of the sanitized run is byte-identical to the normal one.
18. **Counts JSON schema** (shared by C++ and Python, `json.dumps(sort_keys=True, indent=2)` bytes): `bytes, end_of_session, frame_length_mismatches, last_system_event, last_type, max_locate, max_ref, total, truncated, types{type:{count, sum_*}}, unknown_types`. `sum_*` (checksums, mod 2^64) exist only with `--checksums` in C++; Python always writes them. Fields summed per type are in `include/itch/count.hpp` and `tools/itch_count.py` (timestamp and locate for every type; ref, new_ref, shares, price where the type has them; Cross Trade `Q` contributes its 8-byte shares). Locate was added to the sums beyond the SPEC list because it catches a wrong locate offset.
19. **Bad frames**: a frame with an unknown type byte or the wrong length for its type is counted (`total`, `unknown_types` / `frame_length_mismatches`) and skipped without decoding, in both programs.
20. **V0/V1 definitions for `parse_timing.json`**: V0 = read the 2-byte length and add it to a counter (nothing else); V1 = the checksum pass (decode every field of every message into per-type sums, no book). Wall time includes the window prefault (`madvise(MADV_POPULATE_READ)`); `compute_s` subtracts it. One discarded warm-up walk precedes the reps; reps are interleaved V0, V1, V0, V1, ...; page-cache residency is measured with `mincore()` before each rep.

## Log

### Step 1 / M1: data and parser (build agent 1, 2026-12-09)

**State found on arrival**: an earlier run had written `scripts/get_data.sh`, `include/itch/{endian,messages,reader}.hpp` (uncommitted, nothing in git but SPEC.md) and its curl download was still running (~630 MB of 4.76 GB, resumable). I kept the headers (re-checked every offset in `messages.hpp` against the spec tables and added tests that fail when an offset moves; mutating `AddOrder::kShares` from 20 to 21 fails `Messages.AddOrder`, `Messages.AddOrderMpid` and the C++/Python cross test) and let the running download finish instead of starting another.

**Built**
- `include/itch/count.hpp` (counting + checksum handler, JSON writer), `src/itch_count.cpp` (CLI, `--limit`, `--checksums`, `--json`, `--bench-reps/--bench-json`), `tools/itch_count.py` (stdlib-only independent parser, byte ranges via `int.from_bytes`), `tests/test_messages.cpp` (35 GoogleTest tests: 23 message types with a timestamp above 2^32, a price of 200,000.0000 and shares with the high bit set; header/endian tests; framing: truncated last frame, dangling byte, zero-length end frame, empty file, `--limit`, frames across 4 KiB window edges; bad-frame counting; JSON shape), `tools/test_itch_count.py` (7 pytest tests, including a byte-for-byte C++ vs Python comparison on a synthetic file with all 23 types, bad frames and a truncated tail), `bench/micro_bench.cpp` (Google Benchmark wired, one decode benchmark), `CMakeLists.txt` (`ITCH_SANITIZE`, `ITCH_GPROF`, FetchContent fallback for GoogleTest/Benchmark), `scripts/run_m1.sh`.
- Data: `scripts/get_data.sh` (curl -C -, then `pigz -dc` to a `.part` file, size check, sha256, delete the .gz). Download took 32 min (4.76 GB at about 2.3 MB/s, slower than the 6.8 MB/s of the spec probe), decompress+sha256 about 2 min. pigz exit 0 (the script runs under `set -e`), raw size exactly 11,245,883,092, `results/data_manifest.json` written, .gz deleted. raw sha256 `1d0972ffc25b35902ccc3f9069aae517da56903d5795f872902b8697315f30c3`. Disk use now 11.25 GB of the 20 GB budget.

**Commands** (host: `E=~/miniconda3/envs/quant`)
```
$E/bin/cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_MAKE_PROGRAM=$E/bin/ninja \
  -DCMAKE_CXX_COMPILER=$E/bin/x86_64-conda-linux-gnu-g++ -DCMAKE_PREFIX_PATH=$E \
  "-DCMAKE_EXE_LINKER_FLAGS=-L$E/lib -Wl,-rpath,$E/lib"          # same with -DITCH_SANITIZE=ON for build-san
$E/bin/cmake --build build -j4 && $E/bin/ctest --test-dir build   # 35 tests pass, also in build-san
PYTHONNOUSERSITE=1 $E/bin/python -m pytest tools                  # 7 pass; ITCH_COUNT_BIN=build-san/itch_count also passes
scripts/run_m1.sh build $E/bin/python                             # counts, xcheck, timing (log in logs/run_m1.log)
```

**Results (all from `results/`)**
- Full-day counts (`results/counts_full_day.json`, 4.7 s, load 42): total **368,366,634** = published. A 162,970,455, F 1,725,898, D 158,273,361, U 27,222,746, E 8,096,995, C 158,886, X 4,669,874, P 1,326,184: all equal to the published values. The other 14 types sum to 3,922,235 = published (B 116, H 8,805, I 3,684,511, J 62, L 193,769, Q 17,430, R 8,714, S 6, V 1, Y 8,821; W K h N O absent). 0 frame-length mismatches, 0 unknown types, 0 `O` messages, 6 `S`, last message `S` with event `C`, `bytes` = file size exactly. The file has **no** zero-length end-of-session frame (`end_of_session: false`), it just ends after the last `S`/`C`; that is not a truncation (`truncated: false`).
- Numbers for later steps: **max order ref 329,176,641** (A/F ref, U new ref; the 64 MiB probe had predicted about 490M), **8,714 `R` messages**, **max stock locate 8,713** (so 8,714 books with index 0 unused). New refs created A+F+U = 191,919,099, so max ref is 1.72 times the new-ref count. Flat array by ref (for V6): 329.2M entries x 12 B = 3.95 GB, x 16 B = 5.27 GB; the 6 GB cap is tight at 16 B, V6 stays a step-3 decision (it fits at 12 B only if nothing else is large).
- Cross-check (`results/xcheck_first10M_cpp.json`, `results/xcheck_first10M_py.json`, 10,000,000 messages, per-type counts plus mod-2^64 sums of timestamp, locate, ref, new_ref, shares, price): `cmp` says **byte-identical**. The Python parser took 9 s for the 10M messages. The ASan/UBSan C++ build (`ASAN_OPTIONS=detect_leaks=0`) also writes the identical file.
- Timing (`results/parse_timing.json`, `taskset -c 2`, 5 interleaved reps after a discarded warm-up pass, page cache 100% resident in every rep by `mincore`, 1-min load before each rep 41-45 on 24 cores, 107 MB peak RSS by `/usr/bin/time -v`):

  | Variant | median wall | spread (min-max) | median ns/msg | median M msg/s | median compute (wall minus prefault) |
  |---|---|---|---|---|---|
  | V0 frame walk | 3.105 s | 2.916-3.761 s | 8.43 | 118.6 | 2.598 s |
  | V1 parse only (all fields into sums) | 4.574 s | 3.951-6.667 s | 12.42 | 80.5 | 4.038 s |

  Reading: the frame walk alone moves 11.25 GB in 3.1 s (3.6 GB/s wall, 4.3 GB/s compute), so the floor for any full-day pass here is memory-bound at about 8 ns/message; decoding every field adds about 4 ns. The 6.67 s outlier rep had 4.18 s compute: the extra 2.5 s was page-mapping (prefault) time on the busy host. Involuntary context switches per rep ranged 665-8,323 (shared core 2 despite pinning).

**Acceptance for step 1**: data exact size, CRC checked, manifest committed: yes. Counts match published: yes. xcheck byte-identical: yes. `parse_timing.json`: yes. GoogleTest (23 types + framing) and pytest pass, also under ASan/UBSan: yes. Max ref, R count, max locate recorded: yes.

## Problems

- Download was slower than the spec probe (2.3 MB/s average against 6.8 MB/s); no retry needed, curl never failed.
- An early version of the build used the system `libstdc++` and failed to link GoogleTest (see Decision 15).
- LeakSanitizer crashes at exit with the 11 GB file mapped (Decision 17); worked around, not a leak.
- `pgrep -f scripts/run_m1.sh` inside an `until` loop matched its own shell, so a poll loop waited needlessly; use a pid or a results-file test instead.
