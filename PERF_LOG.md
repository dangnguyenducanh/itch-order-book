# PERF_LOG

Every optimisation, in the order it was made, with the profile that motivated it and the full-day before/after numbers.
Results files are under `results/`; each table below is printed by `python tools/bench_table.py <file>`. All timed
numbers are whole-day runs (368,366,634 messages) pinned to core 2 with the file in the page cache (100% resident in every
rep), five reps, configurations interleaved (A B C A B C ...), median with the min-max spread in brackets. The host is
shared (1-minute load average 13-29 during the runs, see the "conditions" tables in the result files), so the spread is
real and the last digit is not.

## How to read the profiles (what the tools can and cannot say)

`perf` is blocked on this host (`kernel.perf_event_paranoid=4`, no sudo). Two tools were used instead:

- **callgrind** (`valgrind --tool=callgrind --cache-sim=yes --branch-sim=yes`, messages 200,000,000-220,000,000 of the day,
  instrumentation switched on at message 200M so the book is the deep midday book; `scripts/run_profile.sh`, output in
  `results/profile_<step>.txt`). It counts instructions (Ir), simulates an L1 (32 KB) and a last-level cache (36 MB) and a
  simple branch predictor. It shows where instructions and misses are. It does **not** model prefetch instructions or the TLB, its
  branch predictor is much simpler than the CPU's, and it knows nothing about out-of-order overlap. So it can point at the
  wrong thing. It did once (failed attempt 1).
- **rdtsc section timers** (`-DITCH_SECTIONS`, `itch_bench_sections`): a `lfence; rdtsc ... rdtscp; lfence` pair around the
  order-map calls, the level code and the whole dispatch. One pair costs 7.05 ns here and the fences stop the CPU from
  overlapping neighbouring work, so the totals are inflated and misses look worse than they are. Used only for shares.

Every change was therefore confirmed by real whole-day timing before it was kept. callgrind simulated numbers are never
reported as speed.

## Starting point (V3, git tag `perf-v0`)

The first correct version: open-addressing order map with the order inline in the slot, sorted-vector levels scanned linearly from
the touch, no prefetch. Whole day: **12.23 M msg/s (81.7 ns/msg mean)**, per-message latency p50 145.4 ns, p99 516.5 ns,
p99.9 769.4 ns (`results/bench_full_day.json`, `V3_first_version`).

Profile of V3 (`results/profile_v0.txt`, 20M messages, 4.19 G instructions = 209 per message):

| Hot spot | Evidence |
|---|---|
| Order-map insert | 11.19 M of the 24.95 M simulated last-level read misses (44.8%) land on one line, the `slots_[i].ref` probe in `insert`: a new ref hashes to a random slot of a 201 MB table |
| Level scan loop `while (i > 0 && v[i-1].price > price) --i` | 15.1% of all instructions, 21.0% of L1 read misses, 37.1% of mispredicted conditional branches (simulated) |
| Validation bookkeeping (`after_change`, `totals`, per-stock stats) | about 7% of instructions, 10% of L1 read misses (it reads `bid.back()` and `ask.back()` of the stock after every change) |
| `switch` in `dispatch` | all 10.5 M mispredicted indirect branches (simulated); the message type is the least predictable thing in the file |
| `vector::insert/erase` + `memmove` | about 4% of instructions |

Section timers on the same window (`results/profile_v0_sections.json`, timer overhead 7.05 ns per pair included): the order
map is 100.3 ns per call (348.4 M calls), the level code 43.4 ns per call (234.2 M calls), the whole dispatch 270.8 ns per
message. The map dominates, which agrees with callgrind.

Length of the level scan (`bench/scan_probe.cpp`, `results/scan_distance.txt`, the same 20M messages, 21.3 M scans): 43.9% stop at the
touch, 58.3% within one level, 79.9% within six, 92.9% within 15; 4.4% are 16-31 levels deep and 2.8% deeper; the vectors have 32-127
levels in about 63% of the scans.

## Fix 1: prefetch the order slot a few messages ahead

**Hypothesis.** The insert miss is a latency stall: the CPU cannot start the next message's work until the slot of this one is
known. The feed is a file, so the refs of the next messages can be read early, and `__builtin_prefetch` can start the
cache-line fills well before they are needed.

**Change.** `include/itch/lookahead.hpp`. A cursor hops over the length-prefixed frames that follow the message being
handled, `depth = 8` frames ahead, and for each one prefetches the order-map slot of the ref at offset 11 (and of the new
ref at offset 19 for `U`). No branch on the message type (a type branch mispredicts; for the 1% of messages with no ref the
bytes are some other value, the "slot" is a harmless random slot, one wasted prefetch). The cursor stops 52 bytes before the
end of the file and at a zero or impossible length. `tests/test_lookahead.cpp` checks the order and count of the prefetches,
the guard (a mutation of the guard fails under ASan: a 12-byte message at the end of the buffer is read past its end), the
`U` second ref, depth 0, and that a book fed through the look-ahead ends identical to one fed without it, including the probe
statistics. `Books`/`OrderMap`/`FlatMap` got a `prefetch` method that changes no state.

**Result** (`results/perf/p1_p2_prefetch.json`, A = before, B = after fix 1):

| Config | Throughput M msg/s (wall) | Mean ns/msg | p50 ns | p99 ns | p99.9 ns |
|---|---|---|---|---|---|
| A before | 12.11 (12.08-12.18) | 82.6 | 145.9 | 519.8 | 773.7 |
| B + order-slot prefetch | 22.75 (22.62-22.83) | 44.0 | 36.4 | 310.9 | 564.3 |

**1.9x throughput, p50 four times lower.** The profile after the fix (`results/profile_p1_sections.json`) puts the order map at
10.3 ns per call (from 100.3). Instruction count went *up* (callgrind: 5.37 G against 4.19 G for the same 20M messages, the
hop code is about 33 instructions per message) and the program got twice as fast: the cost was waiting, not work.

**Depth.** In development runs on the first 120M messages (2 interleaved reps, not a committed result) the time per message
was 64 ns at depth 1, 55 at 2, 46 at 4, 41 at 8, 41-42 at 16 and 32 (from 80 without). Depth 8 is where it stops improving.

**Caveat, stated next to every headline number.** This is a replay trick. It needs the following messages to be in memory. A
live feed handler sees only the messages of the packet it has received.

## Fix 2: prefetch the level tails as well

**Hypothesis.** After fix 1 the largest section is the price levels (28.4 ns per call in the section timers, 0.64 calls per
message). Every message touches `books_[locate]` (the two vector headers) and then the last lines of the bid and ask vectors.
That is a chain of dependent loads that hits L2/L3 for a few hundred active stocks. callgrind put 21% of the L1 read misses on
the scan loop and 10% on `after_change`.

**Change.** The same hop also calls `Books::prefetch_levels(locate)`, which prefetches the line that holds the last level of
both the bid and the ask vector of that stock (both, because `E C X D U` do not carry the side). The locate is at offset 1 of
every message.

**Result** (same file, C = after fix 2):

| Config | Throughput M msg/s (wall) | Mean ns/msg | p50 ns | p99 ns | p99.9 ns |
|---|---|---|---|---|---|
| B + order-slot prefetch | 22.75 (22.62-22.83) | 44.0 | 36.4 | 310.9 | 564.3 |
| C + level-tail prefetch | 25.48 (25.36-25.57) | 39.3 | 33.6 | 220.3 | 399.9 |

12% more throughput, and the tail moves most: **p99 311 -> 220 ns, p99.9 564 -> 400 ns**. The section timer for the level code
fell from 28.4 to 17.8 ns per call (`results/profile_final_sections.json`).

This is the final configuration: V4 in `results/bench_full_day.json` (25.83 M msg/s, 38.7 ns/msg mean, p50 33.6, p99 221.4, p99.9
400.4 ns).

## Failed attempt 1: compare the last 8 levels at once (callgrind pointed at the wrong thing)

**Hypothesis.** The scan loop was the top line of the profile: 15% of instructions and 37% of the (simulated) mispredicted
branches. A loop that exits on a data-dependent compare mispredicts about once per scan, so replace it with a branch-free
count of the 8 levels nearest the touch (the vector is sorted, so the number of better levels in that block is the distance),
and fall back to a branch-free binary search for the 15% of scans that go past 8.

**Change.** `BlockScan` in `book.hpp`, with `tests/test_scan.cpp` (all three policies against a brute-force definition for every
length 0-40, three gap patterns, both sides; two mutations of `BlockScan` fail it) and a 1M-operation differential run.

**Result** (`results/perf/x1_block_scan.json`, throughput M msg/s, mean ns/msg):

| Config | Throughput M msg/s | Mean ns/msg |
|---|---|---|
| linear scan, no prefetch | 12.26 (12.17-12.27) | 81.6 |
| block scan, no prefetch | 11.86 (11.78-11.91) | 84.3 |
| linear scan, final | 25.69 (25.46-25.76) | 38.9 |
| block scan, final | 24.75 (24.54-24.77) | 40.4 |

**Slower in both settings (3% and 4%).** The micro-benchmark (`results/micro.json`, median of 5) shows why it looked right in
isolation: for a price 40 levels from the touch the linear scan takes 15.2 ns, the block scan 2.4 ns and the binary search 1.9 ns;
at the touch the linear scan takes 0.24 ns and the block scan 0.89 ns. On the real feed 44% of scans stop at the touch and 80%
within six levels, so the cheap case dominates, and the CPU's branch predictor is far better at that loop than callgrind's
simple one. The same reason makes V5 (binary search over all levels) slower than V4: 20.97 against 25.83 M msg/s. Kept as an
ablation (`--variant block`), not as the default. Lesson: a simulated misprediction count is not a measurement.

## Failed attempt 2: write-intent prefetch (`prefetchw`) for the order slot

**Hypothesis.** The slot is usually written next (insert), so asking for the line in exclusive state should be better than a
plain read prefetch.

**Change.** Build flag `-DITCH_PF_RW=1` (`itch_bench_pfw`).

**Result** (`results/perf/x2_write_prefetch.json`, whole day, 5 interleaved reps):

| Config | Throughput M msg/s | Mean ns/msg |
|---|---|---|
| read prefetch (final) | 25.91 (25.38-26.13) | 38.6 |
| write-intent prefetch | 10.98 (10.80-11.02) | 91.0 |

**It is worse than no prefetch at all** (V3: 12.2 M msg/s, 81.7 ns). The same showed up in development runs on the first 120M messages
(about 90 ns with write intent, 80 with no prefetch, 46 with the read prefetch).

Kept as the read prefetch. I do not know why `prefetchw` hurts on this core and have no counter to find out (perf is
blocked); I only know the measurement.

## Neutral attempt 3: 2 MiB pages for the order map

**Hypothesis.** 201 MB of table with 4 KiB pages is 49,000 pages, far more than the TLB holds; every random slot is a page walk on top
of the cache miss, and callgrind does not model the TLB.

**Change.** `OrderMap(bits, huge_pages)`: `mmap` plus `madvise(MADV_HUGEPAGE)` (THP is in `madvise` mode here); the benchmark reads
`AnonHugePages` from `/proc/self/smaps_rollup` to say what the kernel really gave (`--huge`).

**Result** (`results/perf/x3_huge_pages.json`):

| Config | Throughput M msg/s | Mean ns/msg |
|---|---|---|
| 4 KiB pages, no prefetch | 12.22 (11.76-12.31) | 81.8 |
| 2 MiB pages, no prefetch | 12.47 (11.81-12.83) | 80.2 |
| 4 KiB pages, final | 25.61 (25.25-25.79) | 39.0 |
| 2 MiB pages, final | 25.85 (25.61-25.92) | 38.7 |

Within the spread in both settings (about 2% and 1%). On this busy host the kernel gave only 50 MB of the 201 MB table huge pages (median
`AnonHugePages` 51,200 kB), so this is a weak test of the idea. In development runs on the first 120M messages, before the prefetch
existed, the same switch looked like a 4-5 ns gain; after the prefetch it was gone, because the prefetch also hides the page
walk (a prefetch does the walk early). Off by default.

## Neutral attempt 4: validation bookkeeping compiled out

**Hypothesis.** The per-stock counters, the probe statistics and the locked/crossed check are 7% of the instructions and read two
extra lines per change.

**Change.** `Books<..., kStats = false>` (`--variant nostats`).

**Result** (`results/perf/x4_validation_bookkeeping.json`): 25.85 -> 27.19 M msg/s (38.7 -> 36.8 ns/msg), **5%**. Not adopted for the
headline: the validation results (conservation, locked/crossed, probe length) come from the build with bookkeeping on, and the
benchmark should run the code that was validated. It is a real cost and the table says so.

## Other attempts, measured only in development runs

First 120M messages, 3-4 interleaved reps on core 2 (about 1 ns of noise, no committed result files; they are reproducible with
the flags noted). None of them changed the time beyond noise, so none is in the code:

- Prefetch the second cache line of each slot (a 24-byte slot straddles two lines 25% of the time), and padding the slot to 32 bytes:
  0 and +1.5 ns.
- Prefetch the second line of the `Book` struct, and the line before the level tail: -0.5 and -0.8 ns (noise).
- Prefetch 512 or 2048 bytes ahead in the file: -0.5 ns (noise).
- Hand-written shift loop for level insert/erase instead of `std::vector::insert` (which calls `memmove`): +0.5 ns.
- Re-ordering `Book` so that the hot fields share one 64-byte line: 0.
- Profile-guided optimisation (`-fprofile-use` from a 60M-message training run): -0.5 ns, noise.
- Depth 12 against 8 with both prefetches: -0.5 ns, noise.

## Where the time goes now (V4)

Whole day, one core: 38.7 ns per message mean. The frame walk alone (V0, same file, same core) is 8.7 ns per message and decoding
every field (V1) 10.7 ns, so the book adds about 28 ns. The remaining time is a mix of: the message-type `switch` (an
unpredictable indirect branch), the level scan and the vector shifts for the messages that land far from the touch, the
bookkeeping (about 2 ns), and the memory the prefetch does not cover (the p99 of 221 ns is of the order of one DRAM round trip on this loaded
host; not verified, there is no counter to check it). Without a hardware counter I cannot split it further; I did not try to.

The micro-benchmarks in `results/micro.json` are not the explanation of the full-day numbers. `BM_map_find_cold` (random lookups in a 201
MB table) takes 2.3 ns with or without prefetch, because independent lookups overlap in the out-of-order core: in the micro-benchmark
the misses are overlapped by the loop structure, in the book each message's work depends on the previous one. This is why the
prefetch is only visible in the whole-day run.

## V6: flat array indexed by ref

3.9 GB of entries at 12 bytes (329 M refs), peak RSS 3,906 MB (cap 6 GB), same results as the hash map (differential test, whole-day
counters). 18.71 M msg/s against 25.83 for the hash map with prefetch, and the worst tail of all variants (p99.9 1,570 ns, probably the first touch of each 4 KiB page of the array, not verified). It fits only because this day's largest ref is 329,176,641; the hash map needs 201 MB for any ref range.
