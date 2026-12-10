# itch-order-book

A C++20 NASDAQ TotalView-ITCH 5.0 parser and full-depth order book, replayed over one whole trading day on one core.

## 1. Project Introduction

A C++20 parser for NASDAQ TotalView-ITCH 5.0 and a full-depth order book for every listed stock. It replays one
whole trading day (2019-01-30, 368,366,634 messages, 11.25 GB) on one CPU core and reports nanoseconds per message.

The book is checked against a second, deliberately simple book (`std::map`), against an independent Python parser
and Python book, and against published message counts. Speed numbers come from a benchmark harness with pinned
cores, interleaved repetitions and the load of the shared host written next to every result.

I built it to answer one question: how fast can one CPU core turn a raw exchange feed into a correct order book for
every listed stock, and how do I prove both "fast" and "correct"? A feed handler and book builder sit under every
market-making and execution system, and their latency adds to every trading decision, so I wanted a measured answer
rather than an estimate.

The headline result: the final fast book (V4) replays the whole day at 25.83 M messages/s with a median of 33.6 ns
and a p99 of 221.4 ns per message and no heap allocation after the first add. V4 uses a replay-only look-ahead
prefetch; without it the first fast version (V3) runs at 12.2 M messages/s.

## 2. Project Overview, Features and Results

### Features

- NASDAQ TotalView-ITCH 5.0 decoding with BinaryFILE 1.00 framing: one view struct per message type, big-endian
  fields read with constant-size `memcpy` plus byte swap, frame length checked before decoding.
- Full-depth order book for every listed stock, built from `A`, `F`, `E`, `C`, `X`, `D`, `U` and `H` messages, with
  best bid/ask, per-stock conservation counters and locked/crossed counting.
- Zero-copy `mmap` reader that walks the file in 64 MiB windows.
- Order map (open addressing) and sorted-vector price levels, with a look-ahead prefetch for replay.
- Variants V0-V6 of the same replay: file walk, parse only, `std::map` reference book, first fast book, final fast
  book, and two ablations (binary search, flat array).
- Benchmark harness with pinned cores, interleaved repetitions, per-message `rdtsc` latency histograms, an allocation
  counter, and host load, page-cache residency and context switches recorded per repetition.
- Independent checks: a Python parser and Python book written from the spec, published message counts, AAPL
  reference values.

### Architecture

```mermaid
flowchart LR
  F[("daily file<br/>11.25 GB")] -->|mmap, 64 MiB windows,<br/>prefault + DONTNEED| W[window walker<br/>reader.hpp]
  W -->|2-byte length, then payload| D{dispatch on type byte<br/>book_common.hpp}
  W -.->|hops ahead 8 frames| L[look-ahead<br/>lookahead.hpp]
  L -.->|prefetch| OM
  L -.->|prefetch| LV
  D -->|A F U: insert| OM[order map<br/>ref to order, open addressing<br/>order_map.hpp]
  D -->|E C X D U: find / reduce / erase| OM
  OM -->|side, price, shares| LV[price levels per stock and side<br/>sorted vectors, best at the back<br/>book.hpp]
  D -->|H: trading state| LV
  LV --> S[stats, best bid/ask,<br/>validation counters]
```

Solid arrows are the data path, dotted arrows are the prefetches that change timing but never state. One pass, one
thread, no locks, nothing allocated after the stock directory messages.

```
include/itch/   endian.hpp messages.hpp reader.hpp          decode, one view struct per message type, file windows
                order_map.hpp book.hpp book_common.hpp      the fast book
                lookahead.hpp flat_map.hpp                  fix 1 and 2 (prefetch), ablation V6
                ref_book.hpp compare.hpp                    the oracle and the full-state comparison
                timing.hpp alloc_counter.hpp count.hpp      rdtsc and histograms, allocation counter, counts
src/            itch_count  itch_book  itch_bench           the three programs
tests/          GoogleTest files, hand-built byte builders, a random valid-feed generator
bench/          micro_bench.cpp (Google Benchmark), scan_probe.cpp
tools/          itch_count.py (independent parser), aapl_book.py, bench_matrix.py, report.py, plot_latency.py
scripts/        get_data.sh, run_m1.sh, run_m2m3.sh, run_bench.sh, run_perf_steps.sh, run_profile.sh, run_cooper.sh
results/        every number in this README, as JSON/CSV/PNG
```

### Data structures and why

| Piece | Choice | Why |
|---|---|---|
| File | `mmap` once, walk in 64 MiB windows: `madvise(WILLNEED)` ahead, touch one byte per 4 KiB page to prefault, `MADV_DONTNEED` behind | Zero copy. Prefaulting takes page-fault spikes out of per-message latency. Dropping old windows keeps peak RSS honest (67 MB for the walk). |
| Decoding | `memcpy` of a constant size into a fixed-width integer, then `__builtin_bswap16/32/64` | Casting to a packed struct is undefined behaviour (alignment, strict aliasing). A constant-size `memcpy` compiles to one unaligned load. Each message struct has `constexpr` offsets with a comment citing the ITCH section, and a `static_assert` that offsets plus the last field equal the message size. |
| Order map | Open addressing, linear probing, power-of-two size (2^23 slots, 201 MB), the order stored inline in a 24-byte slot `{u64 ref; u32 price; u32 shares; u16 locate; u8 side}`; Fibonacci hash `h = (ref * 0x9E3779B97F4A7C15) >> (64 - k)`; delete by backward shift, no tombstones | One cache miss per lookup instead of two. No tombstones, so probe lengths do not grow over the day. Refs are dense-ish but the largest is 329M, so a flat array needs 3.9 GB (V6 does that and is slower: 18.7 against 25.8 M msg/s). The table refuses to pass load 0.5. The day peaks at 1,742,866 live orders (load 0.21); mean probe length 1.23, maximum 15 over 390 million lookups. |
| Price levels | Per stock and side, a `std::vector<Level{u32 price; u32 qty}>` sorted so that the best price is at the back; linear scan from the back; insert and erase shift only the tail | Most adds, cancels and executions land within a few ticks of the touch: 43.9% of level searches stop at the touch, 79.9% within six levels (`results/scan_distance.txt`). Eight-byte levels fill cache lines. Binary search (V5) is 19% slower on this feed. Capacity is reserved when the stock's directory message arrives (4,096 per side; the deepest side of the day has 3,143 levels), so the hot path never allocates. |
| Books | `std::vector<Book>` indexed by stock locate | Locates are dense (max 8,713). No symbol string lookup on the hot path. |
| Level quantity | `Q(s, side, p) = sum of rem(o)` over live orders; a level exists if and only if `Q > 0` | Keeps "full depth" simple. It does not keep queue order (no FIFO position within a level). |
| Reference book | `unordered_map` of orders, `std::map` of levels | Obviously correct and slow. The test oracle and baseline V2. Never in the fast path. |

### Method

**Framing** (BinaryFILE 1.00 section 1.1). Each record is `len = be16(p)` followed by `len` payload bytes; the next
record starts at `p + 2 + len`. Before decoding, `len` must equal the fixed size of the message type; a wrong length or an unknown type
is counted and skipped, never decoded, never fatal.

**Fields** (ITCH 5.0 section 1 and Data Types). All integers are big-endian and unsigned. The timestamp is 48 bits:
`ts = (be16(p+5) << 32) | be32(p+7)` nanoseconds since midnight. A price is a `uint32` with four implied decimals, so
dollars = `price / 10^4`; prices stay integer inside the book (max 200,000.0000 = `0x77359400`).

**Book semantics** (ITCH 1.3, 1.4). For an order `o`, remaining shares are
`rem(o) = shares_added - sum(executed E, C) - sum(cancelled X)`. At `rem(o) = 0` the order is removed; `D` removes it
whatever is left. `C` (executed with price) reduces the order at its resting price: the execution price is never put in the book. `U`
(replace) removes the original order and inserts a new one with the new ref, size and price and the original side and
stock. Best bid is `max{p : Q(s, B, p) > 0}`, best ask is `min{p : Q(s, S, p) > 0}`. Locked or crossed means
`bid >= ask`, counted after each book change while the stock's last trading state is `T`.

**Conservation** per stock: `#A + #F + #U (new orders) = #D + #U (old orders replaced) + #(removed by E/C/X) + live at the end`.
Each order created ends in exactly one way. The fast and reference books both check this, and both give the same counters.

**Linear probing cost.** For a table at load `a`, Knuth (TAOCP vol. 3, section 6.4) gives an expected
`(1 + 1/(1-a))/2` probes for a successful search and `(1 + 1/(1-a)^2)/2` for an unsuccessful one. At the day's peak
load `a = 1,742,866 / 8,388,608 = 0.208` that is 1.13 and 1.30 (formula, not measured). The measured mean over all
lookups is 1.23 (`results/book_stats_full_day.json`, `order_map.mean_probe_length`), between the two as it should be
for a mix of inserts and finds at a load that is lower most of the day.

**Latency.** For each message: `lfence; rdtsc` before, `rdtscp; lfence` after, add one to `hist[t1 - t0]`. The TSC
is invariant on this CPU; ticks are converted with a frequency calibrated against `steady_clock` over 200 ms. A
percentile is the nearest rank on the histogram, `p_q = min{x : F(x) >= q}`. The histogram has one-tick bins up to
2^17 ticks plus an overflow bin that keeps the maximum, and is allocated before the first message. The timer pair
perturbs what it times (the `lfence` stops overlap with neighbouring work), which is why throughput is a separate run
without timers. A rep's maximum is dominated by preemption.

**Repetitions.** At least 5 per row, rows interleaved (A B C A B C ...) so that a slow minute of the host hits all of them,
pinned with `taskset -c 2`, the page cache topped up before each run, and the load average, residency, involuntary
context switches and peak RSS recorded per repetition. Medians and min-max are reported, never the best run.

### Results

Whole day, 368,366,634 messages, one thread pinned to core 2 of an Intel Core Ultra 9 285K (P-core), file fully in
the page cache, GCC 13.4 `-O3 -march=native`. Five interleaved repetitions per row; the throughput column is the
median with the min-max in brackets, the other columns are medians. The 1-minute load average on the shared 24-core
host was 12-28 during these runs.

| Variant | What it does | Throughput M msg/s (min-max) | Mean ns/msg | p50 ns | p99 ns | p99.9 ns | Batch-64 p50 / p99 ns | Peak RSS MB | Allocations after first add |
|---|---|---|---|---|---|---|---|---|---|
| V0 walk | read the 2-byte length of each frame and skip (memory floor) | 115.09 (110.98-121.10) | 8.7 | - | - | - | - | 67 | - |
| V1 parse | decode every field of every message into checksums, no book | 93.34 (92.88-95.04) | 10.7 | - | - | - | - | 67 | - |
| V2 ref book | `std::map` + `unordered_map` reference book | 3.88 (3.71-3.92) | 257.7 | 215.4 | 1554.5 | 2087.3 | 252.3 / 488.7 | 214 | 250,946,831 |
| V3 first version | fast book, first correct version (no prefetch) | 12.23 (11.98-12.41) | 81.7 | 145.4 | 516.5 | 769.4 | - | 341 | 0 |
| **V4 fast** | **fast book, final** (look-ahead prefetch of order slot and level tails) | **25.83 (24.98-26.12)** | **38.7** | **33.6** | **221.4** | **400.4** | **36.0 / 64.8** | 341 | **0** |
| V5 binary search | V4 with binary search over all price levels | 20.97 (20.89-21.24) | 47.7 | 41.2 | 261.5 | 415.6 | - | 341 | 0 |
| V6 flat array | V4 with a flat array indexed by ref (3.9 GB) | 18.71 (18.11-18.79) | 53.4 | 35.3 | 346.2 | 1569.7 | - | 3906 | 0 |
| V7 charles-cooper | black-box baseline | not run, see [below](#comparison-with-charles-cooperitch-order-book-not-run) | | | | | | | |

Produced by `scripts/run_bench.sh 5 python` (writes `results/bench_full_day.json`); the table is printed by
`python tools/report.py results`. Ratios in the text are computed from this table: V4 is 2.1 times V3 and 6.7 times V2
in throughput.

How to read the columns:

- **Throughput** is `N / T_wall` over the whole run, first message to last, with no timers inside the loop. Wall time
  includes the page-mapping of each 64 MiB window; the compute-only figure is in `results/bench_full_day.json`
  (`msgs_per_s_compute`, 26.7 M msg/s for V4).
- **Mean, p50, p99, p99.9** come from a separate run with an `rdtsc` pair around every message
  (`itch_bench --mode latency`), one histogram bin per TSC tick (0.27 ns). The pair costs **7.05 ns** (p50, measured
  with an empty body) and is **inside** every latency number, not subtracted. Subtracting it would give a median of
  about 26.5 ns; I report the unsubtracted figure.
- **What the latency run times**: the look-ahead step, the message-type and length check, and the book call. It does
  not time the 2-byte length read and the window handling of the file walk (the whole walk, V0, costs 8.7 ns per
  message). The mean in the latency run is therefore not the same thing as the mean in the throughput column.
- **Batch-64** is a second protocol: `steady_clock` every 64 messages, value = elapsed / 64. It is a
  mean over 64 messages, so its tail (p99 64.8 ns) is far shorter than the per-message tail (p99 221.4 ns). Do not
  compare the two p99 figures.
- **Maximum latency** of a repetition is 1-3 ms (a preemption or a page fault on a shared host). It is in the JSON, not in the table.
- **Allocations after first add** counts calls of the global `operator new` from the first `A` message to the end of
  the file, by a counting replacement (`src/alloc_counter.cpp`). 0 in all five repetitions of V3-V6.

#### The look-ahead is a replay trick

V4 is fast partly because it reads the following messages while it handles the current one, and prefetches the cache
lines they will need (`include/itch/lookahead.hpp`). A replay of a file can do that. A live feed handler sees only
the packet it has received, so it can do it only for the messages in that packet. **V3 is the number to compare with
a live handler: 12.2 M msg/s, p50 145 ns.** V4 answers a different question: how fast can this machine rebuild the
book when the data is already in memory.

#### Key plot

![per-message latency, V2 against V4](results/latency_hist.png)

Per-message latency, log-log. The repetition whose p50 is closest to the median is drawn. Made by
`python tools/plot_latency.py`; vertical lines are the p50, p99 and p99.9 of V4. The timer overhead of 7.05 ns is
included; the load is in the conditions table below.

#### V4 latency by message type (median of 5 repetitions)

| Type | Messages | p50 ns | p99 ns | p99.9 ns |
|---|---|---|---|---|
| A add | 162,970,455 | 32.0 | 187.7 | 387.9 |
| F add with MPID | 1,725,898 | 38.5 | 300.0 | 604.4 |
| E executed | 8,096,995 | 29.8 | 192.6 | 358.1 |
| C executed with price | 158,886 | 29.8 | 181.8 | 357.0 |
| X cancel | 4,669,874 | 29.8 | 186.1 | 384.1 |
| D delete | 158,273,361 | 34.7 | 218.7 | 386.3 |
| U replace | 27,222,746 | 58.1 | 288.7 | 458.5 |
| other types (no book change) | 5,248,419 | 33.6 | 226.3 | 2053.1 |
| all | 368,366,634 | 33.6 | 221.4 | 400.4 |

`python tools/report.py per-type`. A replace is the slowest, as expected for a delete plus an add (my reading, not measured separately).

#### Conditions

`python tools/report.py conditions` prints one row per run (reps ok, load at start, page-cache residency, involuntary
context switches). Summary: 5 of 5 repetitions completed for every row; the 1-minute load average at the start of a
repetition was 12.3 to 27.7; the data file was 100% resident in the page cache at the start of every repetition
(measured with `mincore`, topped up with `cat` when it was not); involuntary context switches per run (median) are
between 79 (V1) and 5,227 (V2 latency) even with pinning (V4 throughput: 362).
TSC 3.686 GHz, invariant. Runs were done on 2026-12-10, 05:33-06:22 (local time of the host).

Headline (V4, final): 368.4 M messages (`results/counts_full_day.json`, `python tools/report.py counts`); 33.6 ns per
message median and 221.4 ns p99, 25.8 M messages/s on one thread, and zero heap allocations after the first add
(`results/bench_full_day.json`, `python tools/report.py results`). Three caveats go with these numbers: the median
includes a 7.05 ns timer pair, the 25.8 M msg/s uses the replay-only look-ahead (12.2 M msg/s without it), and the
profiler was callgrind because `perf` is blocked on the host.

### Correctness

Fast is only interesting if the book is right. Four independent checks:

1. **Published counts** (`build/itch_count`, `results/counts_full_day.json`). All equal to the published values
   (`python tools/report.py counts`):

   | Quantity | Measured | Published | Equal |
   |---|---|---|---|
   | all messages | 368,366,634 | 368,366,634 | yes |
   | type A | 162,970,455 | 162,970,455 | yes |
   | type F | 1,725,898 | 1,725,898 | yes |
   | type D | 158,273,361 | 158,273,361 | yes |
   | type U | 27,222,746 | 27,222,746 | yes |
   | type E | 8,096,995 | 8,096,995 | yes |
   | type C | 158,886 | 158,886 | yes |
   | type X | 4,669,874 | 4,669,874 | yes |
   | type P | 1,326,184 | 1,326,184 | yes |
   | the other 14 types together | 3,922,235 | 3,922,235 | yes |

   0 frame-length mismatches, 0 unknown types, last message `S` with event `C` (end of messages). Max order ref
   329,176,641, 8,714 stock directory messages, max stock locate 8,713. The file has no zero-length end-of-session
   frame; it ends after the last `S`.
2. **Independent parser.** `tools/itch_count.py` (standard library only, written from the spec, not from the C++)
   and `itch_count --checksums` write counts plus per-type sums of timestamp, locate, ref, new ref, shares and price
   for the first 10,000,000 messages. `cmp` says the two JSON files are byte-identical
   (`results/xcheck_first10M_cpp.json`, `results/xcheck_first10M_py.json`; `scripts/run_m1.sh`).
3. **Reference book.** `include/itch/ref_book.hpp` is a `std::unordered_map` of orders plus a `std::map` of levels,
   sharing no logic with the fast book. `itch_book --diff` runs both in lockstep over the whole day and compares the
   counters, every stock at full depth and every live order at 369 checkpoints (every 1M messages and the end): all
   equal (`results/diff_full_day.json`, 368 s). The differential test also runs 3 seeds of 1M random valid operations
   plus 400k with 8% invalid operations, comparing the touched stock after every operation.
4. **Whole-day invariants** (`results/book_stats_full_day.json`): 0 unknown refs, 0 over-reductions, 0 duplicate
   adds, **0 live orders at the end of the file**, and for each of the 8,713 stocks `created = ended + live`
   (created 191,919,099 = D 158,273,361 + U 27,222,746 + E/C/X 6,422,992 + 0 live).

AAPL against published and external values (`python tools/report.py validation`, `scripts/run_m2m3.sh`):

| Check | Expected | Measured | Result |
|---|---|---|---|
| after 50M messages: live orders | 39,387 | 39,387 | ok |
| after 50M messages: best bid / ask | 160.83 / 160.87 | 160.83 / 160.87 | ok |
| partial reductions by E/C/X (whole day) | 27,684 | 27,684 | ok |
| live orders at end of file | 0 | 0 | ok |
| orders created A+F+U | 875,930 | **875,938** | differs by 8 |
| peak live orders | 42,768 | **42,774** | differs by 6 |
| mid at 16:00:00 against the official close | 165.25 (Yahoo, split-adjusted) | 165.255 | ok (limit 0.10) |
| every mid 09:30-16:00 within [low - 0.50, high + 0.50] | [159.73, 166.65] | [160.24, 166.14] | ok |

34 of 36 checks in `results/validation_book.json` pass; the two that do not are the two "differs" rows. Three
implementations (the fast book, the `std::map` book, a stdlib Python book) agree on 875,938 and 42,774, and a scan
of the raw file counts exactly 875,938 `A`+`F`+`U` messages for AAPL. So I believe the published figure leaves out
8 messages. A scan finds 8 AAPL adds priced far from the market ($4,286 to $199,999.99, entered between 07:00 and
16:03); a program that caps prices would drop exactly 8 orders. That is a hypothesis: I did not run their code.

**Locked and crossed books.** While a stock is in trading state `T`, the book was locked or crossed after 2 + 61
book changes in the whole day (`results/locked_crossed_events.csv`). All 63 are `C` messages in two stocks right
after a halt resumed (PHUN after an LULD pause, SXTC likewise), which is a re-opening auction: orders pile up while
the stock is paused and the book stays crossed until the cross trades them out. None for AAPL. The reference book and
the Python book see the same.

The tests: 192 GoogleTest tests in 8 programs (35 message and framing, 11 order map, 122 book tests that run every
hand-built sequence on each book and scan policy, 8 differential, 6 look-ahead, 3 scan, 3 allocation, 4 timing), a grep
check that keeps `new`, `malloc`, `push_back` and `std::map` out of the hot-path headers, and 9 pytest tests. A fresh
clone builds and passes all of them; they also pass under ASan and UBSan. Mutation checks were done by hand:
for example "erase always shifts the entry", "replace forces side B" and "no clamp on over-execution" each make
`test_order_map` or `test_book` and `test_differential` fail.

### How it got from 12 to 26 M messages per second

Details, hypotheses and profile evidence are in [PERF_LOG.md](PERF_LOG.md). `perf` is blocked on this host
(`kernel.perf_event_paranoid=4`), so the profiles are callgrind (`--cache-sim=yes --branch-sim=yes`, messages
200M-220M of the day) and `rdtsc` section timers. callgrind simulates a cache and a simple branch predictor, not this
CPU, and ignores prefetch instructions. Every change was confirmed with a whole-day timing before it was kept.

| Step | Evidence that motivated it | Change | Whole day before to after | File |
|---|---|---|---|---|
| Start (V3) | 11.19 M of the 24.95 M simulated last-level read misses (45%) are one line, the `slots_[i].ref` probe in the order map insert; section timers: order map 100.3 ns per call | none | 12.11 M msg/s, 82.6 ns, p50 145.9 ns | `results/profile_v0.txt`, `profile_v0_sections.json` |
| Fix 1: prefetch the order slot 8 messages ahead | the miss is a latency stall on a random slot of a 201 MB table; the next refs are readable early | `lookahead.hpp` | 12.11 to 22.75 M msg/s; p50 145.9 to 36.4 ns; p99 519.8 to 310.9 ns; order map 100.3 to 10.4 ns per call | `results/perf/p1_p2_prefetch.json` |
| Fix 2: prefetch the level tails too | after fix 1 the level code is the largest section (28.4 ns per call) | also prefetch the last line of both level vectors of the stock | 22.75 to 25.48 M msg/s; p99 310.9 to 220.3 ns; level code 43.4 (V3) to 17.8 ns per call | same file, `results/profile_final_sections.json` |

Instruction count went up with fix 1 (callgrind: 5.37 G against 4.19 G for the same 20M messages, 59 more per message; the
hop itself costs 33 of them, `results/profile_p1.txt`) and the program got twice as fast: the time was waiting, not work. Fix 1 and 2 are both
replay-only. The prefetch depth was chosen in development runs on the first 120M messages: 64 ns per message at
depth 1, 55 at 2, 46 at 4, 41 at 8, 41-42 at 16 and 32; depth 8 is where it stops improving (not a committed result file).

I planned three profile-driven fixes; **two helped**. The third hotspot callgrind
showed was the level scan, and the fix for it was slower (next section).

### What didn't work

Numbers are whole-day medians of 5 interleaved repetitions unless noted; files under `results/perf/`.

1. **Scanning 8 levels at once instead of a loop (callgrind pointed at the wrong thing).** The scan loop was the top line of the
   profile: 15% of instructions and 37% of the simulated mispredicted branches. A branch-free count of the 8 levels nearest
   the touch with a binary-search fallback looked right: for a price 40 levels from the touch the micro-benchmark gives
   15.2 ns (linear) against 2.4 ns (block). On the real feed it was **3-4% slower** in both settings (with prefetch
   25.69 to 24.75 M msg/s; without 12.26 to 11.86; `x1_block_scan.json`). Reason: 44% of scans stop at the touch, where
   linear costs 0.24 ns and block 0.89 ns, and the CPU's predictor is much better at that loop than callgrind's. The same logic makes
   V5 (binary search over everything) 19% slower than V4. A simulated misprediction count is not a measurement.
2. **Write-intent prefetch (`prefetchw`).** The slot is written next, so asking for it exclusive should help. It
   gave **10.98 M msg/s, worse than no prefetch at all** (12.2): 91.0 ns per message against 38.6 with the plain read
   prefetch (`x2_write_prefetch.json`). I do not know why and have no counter to find out.
3. **2 MiB pages for the order map** (`madvise(MADV_HUGEPAGE)`): 25.61 to 25.85 M msg/s with the final prefetch, 12.22
   to 12.47 without: within the spread. The kernel gave only about 50 MB of the 201 MB table huge pages (median
   `AnonHugePages` 51,200 kB), so this is a weak test. After the prefetch exists, the page walk is hidden by the prefetch too
   (`x3_huge_pages.json`). Off.
4. **Validation bookkeeping compiled out**: 25.85 to 27.19 M msg/s (**5% faster**). Not adopted for the headline: the
   validation numbers come from the build with bookkeeping on, and the benchmark should run the code that was validated.
   It is a real cost and it is stated here (`x4_validation_bookkeeping.json`).
5. **A flat array indexed by ref (V6)** fits this day (329 M refs x 12 B = 3.9 GB, peak RSS 3,906 MB) and gives the same
   book, but runs at 18.71 M msg/s with the worst tail (p99.9 1,570 ns). I did not verify the cause (first touch of 4 KiB
   pages is my guess). It fits only because this day's largest ref is 329 M.
6. **A micro-benchmark that misled.** `BM_map_find_cold` (random lookups in the 201 MB table) takes 2.3 ns with or
   without prefetch, because independent lookups overlap in the out-of-order core. In the book each message depends on the
   previous one, so the miss is exposed. The prefetch is only visible in the whole-day run (`results/micro.json`).
7. **Small changes that did nothing** (development runs on the first 120M messages, 3-4 reps, about 1 ns of noise, no
   committed result files): prefetching the second line of each slot, padding the slot to 32 B, prefetching the second
   line of `Book`, prefetching 512 or 2048 bytes ahead in the file, a hand-written shift loop for level insert and erase,
   reordering `Book` fields, profile-guided optimisation, depth 12 against 8.
8. **Wrong-tool incidents** (no numbers, they cost time): the first callgrind profile was empty because the script
   annotated the wrong dump file; LeakSanitizer crashes at exit with an 11 GB file mapped; sanitized binaries die on
   about half the runs on this kernel unless run under `setarch -R`; a published AAPL figure did not match ours, which
   needed two more independent implementations to be sure it was not our bug (see Correctness).

### Where the time goes now

V4 takes 38.7 ns per message on average. The frame walk alone (V0) is 8.7 ns per message and decoding every field
(V1) 10.7, so the book adds about 28 ns. The rest is a mix of the unpredictable `switch` on the message type, the level scan
and vector shifts for messages that land far from the touch, the bookkeeping (about 2 ns by the ablation above) and the memory the prefetch does not cover.
The p99 of 221 ns is of the order of one DRAM round trip on this loaded host; that is an unverified guess, since
there is no hardware counter to check it. Section timers (`results/profile_*_sections.json`) have 7 ns of overhead per
timed section and stop the CPU from overlapping work, so they give shares, not costs.

### Comparison with charles-cooper/itch-order-book (not run)

I planned a same-machine comparison with
[charles-cooper/itch-order-book](https://github.com/charles-cooper/itch-order-book). **I did not run it.** Its
licence file contains a clause added in commit `095ac97` that withholds all rights from machine-learning programs.
Because of that clause I did not clone, build, run, read or quote that code, and `results/cooper_vs_ours.json`
does not exist. The decision is in `PROGRESS.md` (Decision 38).

What is available instead:

- `scripts/run_cooper.sh`, for me to run. It clones the pinned commit into `third_party/`,
  builds it with the g++ line from its README, runs it and `itch_bench` five times each, interleaved, pinned to one
  core, timing the whole process with `/usr/bin/time`, and writes `results/cooper_vs_ours.json`. It was tested only with
  a stub that reads standard input in place of the program (`COOPER_BIN=...`), so the clone and build lines are untested.
  If their program fails on this file the script records the exit status and does not patch it.
- Their published figure for context only: about 61 ns per message (16 M msg/s) on a 2012 Core i7-3820. That is a
  different CPU, decade and day, so **it is not comparable** with the table above and it is not a V7 row.
- What its README says about the design, as a reason to expect a different cost profile (as recorded in SPEC.md when
  the project was specified; I did not re-read it, and nothing here was verified by running it):
  it keeps only the aggregate quantity per price level, with no per-order queue, and reads from standard input. Our book also keeps no queue
  position, but it does keep every live order (needed for `E`, `C`, `X`, `D`, `U` by reference number) in a hash map.
  Whole-process wall time would also include `read()` copies from the pipe or file, where ours uses `mmap`.

Other published numbers, different machines and days, also not comparable: itch-book (PyPI) 58 ns per message on the
2019-12-30 file, amankrx/matching-engine-rs 88 ns on the same file, VedantShuklaaa/lobster 92 ns per command for the top
500 symbols on this day's file. Ours is a 2024 desktop P-core and a replay with look-ahead.

## 3. Tech Stack, APIs, and Other Resources

### Languages, libraries and tools

- C++20 (GCC 13 used), CMake 3.20+, Ninja, with `-O3 -march=native` for the benchmarks.
- GoogleTest 1.18 for tests and Google Benchmark 1.10 for micro-benchmarks (found with `CMAKE_PREFIX_PATH`, otherwise
  downloaded by CMake).
- valgrind (callgrind) for profiles, `pigz` and `curl` for the data download, `taskset` for core pinning.
- Python 3.11 with numpy, matplotlib, pytest and yfinance (versions pinned in `requirements.txt`) for the independent
  parser, the Python book, plots and tests.
- AddressSanitizer and UndefinedBehaviorSanitizer through `-DITCH_SANITIZE=ON`.

### External APIs

- Yahoo daily price data through `yfinance`, used once to fetch the AAPL bar above. Nothing else needs the network
  except the data download.

### Datasets

- **Source**: `https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/01302019.NASDAQ_ITCH50.gz`, a NASDAQ sample file with no
  licence text, 4.76 GB compressed and 11.25 GB decompressed (2019-01-30, 368,366,634 messages). Treat it as NASDAQ
  proprietary data: it is not in this repository, nor is any message extract. Test fixtures are synthetic bytes built
  by hand. `results/` holds only aggregates and a down-sampled AAPL best bid/ask series (79 KB).
  The raw file's SHA-256 is in `results/data_manifest.json` (`1d0972ff...`); NASDAQ publishes no checksum, so integrity
  rests on the gzip CRC and size check, that SHA-256, and the exact match of the message counts with the published ones.
- **AAPL reference values**: the Yahoo daily AAPL bar for 2019-01-30, fetched with `tools/aapl_reference.py` (through
  `yfinance`) and stored in `results/aapl_reference.json`.

### Specifications, papers and prior work

- NASDAQ TotalView-ITCH 5.0 specification (PDF, 2024-02-28 edition, latest revision 2023-04-28):
  https://www.nasdaqtrader.com/content/technicalsupport/specifications/dataproducts/NQTVITCHspecification.pdf
- BinaryFILE 1.00 (file framing, section 1.1-1.2):
  http://www.nasdaqtrader.com/content/technicalSupport/specifications/dataproducts/binaryfile.pdf
- Sample files: https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/
- D. Knuth, The Art of Computer Programming vol. 3, section 6.4 (hashing: Fibonacci hashing, linear probing, Algorithm R
  deletion).
- Published counts and AAPL figures used as references: VedantShuklaaa/lobster README ("Pass 1" and "Pass 2" results),
  intrepidkarthi/orderbook `docs/ITCH.md` section 6, PIYUSH-KUMAR1809/market-data-parser v2 (live orders at the end of file).
  Yahoo daily AAPL bar for 2019-01-30 via `tools/aapl_reference.py` (`results/aapl_reference.json`).
- Google Benchmark https://github.com/google/benchmark, GoogleTest https://github.com/google/googletest, valgrind callgrind.
- charles-cooper/itch-order-book https://github.com/charles-cooper/itch-order-book (not run, see above).
- Other published numbers, different machines and days, listed under the cooper comparison above: itch-book (PyPI),
  amankrx/matching-engine-rs, VedantShuklaaa/lobster.

## 4. Getting Started: Setup and Running Instructions

### Prerequisites

Needs a C++20 compiler (GCC 13 used), CMake 3.20+, Ninja, GoogleTest 1.18 and Google Benchmark 1.10 (found with
`CMAKE_PREFIX_PATH`, otherwise downloaded by CMake), valgrind for the profiles, `pigz` and `curl`, Python 3.11.

### Install, build and test

```
pip install -r requirements.txt
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
ctest --test-dir build --output-on-failure
python -m pytest tools
```

### Reproduce the results

```
# data: downloads 4.76 GB, decompresses to data/ (11.25 GB), checks CRC and size, writes results/data_manifest.json
scripts/get_data.sh

# M1: counts and the cross-check against the Python parser (results/counts_full_day.json, xcheck_*, parse_timing.json)
scripts/run_m1.sh build python
# M2, M3: AAPL book, all-stock book, differential runs, validation table (results/aapl_*, book_stats_*, diff_*, validation_book.json)
scripts/run_m2m3.sh build python

# M4: the benchmark matrix and the step-by-step optimisation files (hours; start it with setsid nohup, pin cores yourself)
scripts/build_perf.sh v0 perf-v0        # the first version, kept side by side in build-perf/
scripts/build_perf.sh final HEAD
scripts/run_m4.sh 5 python              # results/bench_full_day.json, results/perf/*.json, results/micro.json, results/latency_hist.png
scripts/run_profile.sh v0 | p1 | final  # callgrind and section timers (see PERF_LOG.md)

python tools/report.py                  # every table in this README
```

### Notes

If linking GoogleTest fails with `undefined reference to __cxa_call_terminate@CXXABI_1.3.15` (a conda GoogleTest built
against a newer libstdc++ than the compiler), add `-DCMAKE_EXE_LINKER_FLAGS="-L<env>/lib -Wl,-rpath,<env>/lib"` to the cmake line.

The scripts pin to core 2 for timing (`taskset -c 2`) and use other cores for slow checks; change `-c` to any quiet core of your
machine. `-march=native` ties the binary to the CPU it was built on; there is no AVX-512 code. Debug builds with
sanitizers: add `-DITCH_SANITIZE=ON` (run the binaries under `setarch -R`, and `ASAN_OPTIONS=detect_leaks=0` on the full file).

## 5. How to Contribute and Report Issues

Open issues and pull requests at https://github.com/dangnguyenducanh/itch-order-book.

Before a pull request, run the checks the repository already uses:

```
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
ctest --test-dir build --output-on-failure   # 8 GoogleTest programs and the hot-path word check
python -m pytest tools                       # Python-side tests
```

For a change in the book or the reader, also run the build with `-DITCH_SANITIZE=ON` (binaries under `setarch -R`).
If a change moves a measured number, rerun the matching script from section 4 and compare with
`python tools/report.py` so that the tables in this README, `results/` and the commands stay in step. The repository
has no separate linter configuration.

## 6. Conclusion and License

I built a parser and book that replay a full NASDAQ day at 25.8 M messages/s on one core, and I checked the book
against a second book, an independent Python parser and book, published counts and AAPL reference values. The
speed-up from 12 to 26 M messages/s came from prefetching the order slot and the level tails, found with callgrind
and confirmed by whole-day timing; the replay-only look-ahead is the part a live feed handler cannot copy.

The limits, as measured and stated above:

- **One day, one venue.** TotalView is the NASDAQ book only, not the consolidated US book. Non-displayed orders never enter
  the book (they appear only as `P` trades). 2019-01-30 was a heavy day (an FOMC day), so per-message numbers differ on a quiet day.
- **Book model.** Orders are tracked by reference number and aggregated by price level; there is no FIFO queue position
  within a level, and no matching engine.
- **Timing limits.** A shared 24-core host (load 13-28 here), one CPU model, `powersave` governor, no `perf`. The numbers say what this
  machine does on this day; I would expect other CPUs to differ in absolute terms. The look-ahead is replay-only. The latency run times the look-ahead,
  the type check and the book call, not the length read and window handling of the walk. The rdtsc pair adds 7.05 ns to every figure. Maximum latencies
  of 1-3 ms per run come from preemption or page faults on the shared host.
- **Page cache.** The host did not keep the 11.25 GB file in cache for long; each repetition started 100% resident
  (measured, topped up by `cat`), but a cold file would make V0-V4 disk-bound.
- **Out of scope**: matching engine, MoldUDP64 / SoupBinTCP sessions, multi-threading, other venues, more than one day.
- **Open items from this README**: the comparison with charles-cooper/itch-order-book was not run; the causes I could not
  check (`prefetchw`, the flat array's tail, the p99 of 221 ns) stay guesses.

The project is released under the MIT licence, see [LICENSE](LICENSE). The NASDAQ data file keeps NASDAQ's terms and is
not redistributed, and GoogleTest, Google Benchmark and the other libraries and papers above keep their own licences.
