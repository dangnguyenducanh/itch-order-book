# SPEC: itch-order-book

C++20 NASDAQ TotalView-ITCH 5.0 parser and full-depth order book for every symbol, replayed over one full
trading day (2019-01-30), with measured per-message latency and throughput.

This file is the contract for every build agent. Where the owner's prompt (brief `_briefs/itch-order-book.md`)
and this spec differ, this spec wins and the reason is in PROGRESS.md "Decisions". TEAM_RULES.md beats both.

Homework for this spec was done on 2026-12-09 on this host. Every fact below marked "checked" was verified that
day. Every reference number has a source.

---

## 1. Goal and interview story

**Question it answers:** how fast can one CPU core turn a raw exchange feed into a correct order book for
every listed stock, and how do you prove both "fast" and "correct"?

**Why a quant firm cares:** every market-making and execution system starts with a feed handler and a book
builder. Its latency adds to every trading decision. Interviewers for C++ quant-dev roles (Citadel Securities,
Optiver, Jane Street) probe exactly this: binary parsing, cache-friendly data structures, no allocation on the hot
path, and honest latency measurement (percentiles, not averages; measurement overhead; noisy hosts).

**Story in one breath:** "I parsed a full NASDAQ day (368M messages), built the full-depth book for all ~8,700
symbols with an open-addressing order map and sorted price-level arrays, proved it correct against a `std::map`
reference book and published counts, then profiled with callgrind and fixed the three biggest hotspots. Median
X ns per message, p99 Y ns, Z M messages/s on one core, zero heap allocations after warm-up."

---

## 2. Data

### 2.1 Source (checked 2026-12-09)

| Item | Value |
|---|---|
| URL | `https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/01302019.NASDAQ_ITCH50.gz` |
| HTTP | 200, `Content-Length: 4764426091`, `Last-Modified: Thu, 31 Jan 2019 05:18:15 GMT`, `Accept-Ranges: bytes` (resumable) |
| Download speed | 6.8 MB/s measured on a 64 MiB range request, so about 12 min for the whole file (budget 30 min) |
| Compressed size | 4,764,426,091 bytes (4.76 GB) |
| Uncompressed size | **11,245,883,092 bytes** (gzip trailer ISIZE = 2,655,948,500 = size mod 2^32, so size = 2·2^32 + ISIZE; agrees with the published "11.25 GB") |
| Checksum | The listing shows `01302019.NASDAQ_ITCH50.gz.md5sum`, but GET returns 404. Integrity comes from the gzip CRC32 + ISIZE check during decompression, the exact byte size, and the message counts in §5 M1. |
| Trading day | Wednesday 2019-01-30 (FOMC statement day; AAPL reported earnings the evening before), a heavy day |
| Prefix probe | First 64 MiB compressed (166 MB raw, 5,684,073 messages, 03:04 to 08:15 ET) parsed in Python: 0 frame-length mismatches for types S R H Y L V A F E X D U P I; 8,714 `R` messages; AAPL stock locate = 14; smallest order ref 92, largest 6,288,140 after 2,457,624 new refs (ratio 2.56) |

Spec documents (checked, both reachable):

- NASDAQ TotalView-ITCH 5.0 specification, PDF dated 2024-02-28, latest revision 2023-04-28:
  `https://www.nasdaqtrader.com/content/technicalsupport/specifications/dataproducts/NQTVITCHspecification.pdf`
- BinaryFILE 1.00 (file framing): `http://www.nasdaqtrader.com/content/technicalSupport/specifications/dataproducts/binaryfile.pdf`

### 2.2 Layout on disk (all under `data/`, gitignored; budget 20 GB)

```
data/01302019.NASDAQ_ITCH50.gz   4.76 GB, deleted right after a verified decompression
data/01302019.NASDAQ_ITCH50      11.25 GB raw BinaryFILE, mmapped read-only by every tool
results/data_manifest.json        committed: URL, download date, gz size, raw size, raw sha256
```

`scripts/get_data.sh` does: `curl -C - --retry 5` to `data/*.gz`, then `pigz -dc` to the raw file (pigz checks
CRC32/ISIZE and exits non-zero on mismatch), then checks the raw size equals 11,245,883,092, writes
`results/data_manifest.json` (sha256 of the raw file), then deletes the .gz. Peak disk 16.0 GB, steady 11.25 GB.
The script is idempotent: if the raw file has the right size it does nothing.

### 2.3 Schema

BinaryFILE §1.1: each record is a 2-byte big-endian payload length followed by the payload. A zero length means
end of session (§1.2). The payload is one ITCH 5.0 message. Message types, spec sections and fixed lengths
(lengths read off the spec tables; the 14 types seen in the prefix probe matched):

| Type | Message | ITCH §| Bytes | Book effect |
|---|---|---|---|---|
| `S` | System Event | 1.1 | 12 | none; event code `C` = end of messages |
| `R` | Stock Directory | 1.2.1 | 39 | create the book for this locate; symbol at offset 11 (8) |
| `H` | Stock Trading Action | 1.2.2 | 25 | set trading state (offset 19: `H` halted, `P` paused, `Q` quotation only, `T` trading) |
| `Y` | Reg SHO Restriction | 1.2.3 | 20 | none |
| `L` | Market Participant Position | 1.2.4 | 26 | none |
| `V` | MWCB Decline Level | 1.2.5.1 | 35 | none |
| `W` | MWCB Status | 1.2.5.2 | 12 | none |
| `K` | IPO Quoting Period Update | 1.2.6 | 28 | none |
| `J` | LULD Auction Collar | 1.2.7 | 35 | none |
| `h` | Operational Halt | 1.2.8 | 21 | none |
| `A` | Add Order, no MPID | 1.3.1 | 36 | add order |
| `F` | Add Order with MPID | 1.3.2 | 40 | add order |
| `E` | Order Executed | 1.4.1 | 31 | reduce order |
| `C` | Order Executed With Price | 1.4.2 | 36 | reduce order (at its resting price, not the execution price) |
| `X` | Order Cancel | 1.4.3 | 23 | reduce order |
| `D` | Order Delete | 1.4.4 | 19 | remove order |
| `U` | Order Replace | 1.4.5 | 35 | remove old order, add new order (same locate and side) |
| `P` | Trade (non-cross) | 1.5.1 | 44 | none (non-displayed orders) |
| `Q` | Cross Trade | 1.5.2 | 40 | none |
| `B` | Broken Trade | 1.5.3 | 19 | none |
| `I` | NOII | 1.6 | 50 | none |
| `N` | RPII | 1.7 | 20 | none |
| `O` | DLCR Price Discovery | 1.8 | 48 | none (added to the spec 2023-04-28; absent from a 2019 file) |

Common header (all types): type @0 (1), stock locate @1 (2), tracking number @3 (2), timestamp @5 (6,
nanoseconds since midnight). Book-relevant fields:

| Type | Fields (offset, length) |
|---|---|
| `A` | ref @11 (8), side @19 (1, `B`/`S`), shares @20 (4), stock @24 (8), price @32 (4, Price(4)) |
| `F` | as `A`, plus attribution @36 (4) |
| `E` | ref @11 (8), executed shares @19 (4), match number @23 (8) |
| `C` | as `E`, plus printable @31 (1), execution price @32 (4) |
| `X` | ref @11 (8), cancelled shares @19 (4) |
| `D` | ref @11 (8) |
| `U` | original ref @11 (8), new ref @19 (8), shares @27 (4), price @31 (4) |
| `R` | stock @11 (8), market category @19, ..., round lot size @21 (4) |
| `H` | stock @11 (8), trading state @19 (1), reserved @20 (1), reason @21 (4) |

Data Types section: all integers big-endian and unsigned; alpha fields left-justified, space-padded; Price(4)
has 4 implied decimals, max 200,000.0000 (`0x77359400`, fits `uint32_t`).

### 2.4 Licence and redistribution

The emi.nasdaq.com sample files carry no licence text. Treat them as NASDAQ proprietary data:

- Never commit raw data, message-level extracts, or real messages as test fixtures. Test fixtures are hand-built
  synthetic bytes.
- Commit only aggregates: counts, timings, checksums, a down-sampled AAPL best-bid/ask series (≤ 1 MB).
- The README tells readers to download the file themselves.

### 2.5 Known biases and limits

- One day, one venue. TotalView is the NASDAQ book only (it also carries NYSE/Arca/BATS-listed symbols traded on
  NASDAQ), not the consolidated US book. Non-displayed orders never enter the book (they show up only as `P`).
- 2019-01-30 is a heavy day, so per-message numbers may differ on a quiet day. Latency also depends on this host's
  CPU, compiler, and load (load average 50-73 on 24 cores while this spec was written).
- The book aggregates shares per price level and keeps each live order's remaining shares. It does not keep
  queue order within a level (no FIFO position), which "full depth" here does not require.

### 2.6 Fallbacks if the primary file fails

Both are listed on emi.nasdaq.com today (checked) and have published reference values:

| File | gz bytes | Messages | Raw bytes | Published by |
|---|---|---|---|---|
| `12302019.NASDAQ_ITCH50.gz` | 3,524,013,057 | 268,744,780 | 8,251,407,909 | AarinB1/limitbook BENCHMARKS.md; anish-agr/pricetime; amankrx/matching-engine-rs; itch-book (PyPI) |
| `07302019.NASDAQ_ITCH50.gz` | 3,662,140,094 | 282,229,684 (full per-type table) | ~8.66 GB | DavZim/RITCH issue #28; zachary-olsen/limit-order-book-matching-engine |

Switch order: retry the primary 3 times over 1 hour; then 12302019; record the switch in Decisions and update
every reference value in §5.

---

## 3. Method

### 3.1 Framing and decoding

- **Framing** (BinaryFILE §1.1): `len = be16(p); msg = p + 2; p_next = p + 2 + len`. Stop at `len == 0`
  (§1.2) or end of file. Before decoding, check `len == kSize[type]` from the table in §2.3. Count mismatches
  and unknown types, skip them by `len`, and never crash.
- **Big-endian loads**: `std::memcpy` into a fixed-width integer, then `__builtin_bswap16/32/64`. Why: casting
  to a packed struct is undefined behaviour (alignment, strict aliasing). `memcpy` of a constant size compiles to
  one unaligned load. (`std::byteswap` is C++23; we target C++20.)
- **48-bit timestamp**: `ts = (uint64_t(be16(p+5)) << 32) | be32(p+7)`.
- **Price(4)** to dollars: `price / 10^4` (Data Types). Prices stay integer everywhere inside the book.
- **Dispatch**: `switch` on the type byte. Each spec struct is a small view with `constexpr` offsets and a
  comment citing its spec section; `static_assert` that the offsets plus the last field length equal `kSize`.

### 3.2 Book semantics (ITCH §1.3, §1.4)

For an order `o` with reference number `ref`:

- **Remaining shares** (§1.4 intro): `rem(o) = shares_added − Σ executed (E, C) − Σ cancelled (X)`. When
  `rem(o) = 0` the order is dead and is removed. `D` removes it whatever is left.
- **Executed with price** (§1.4.2): reduces the order at its resting display price. The execution price goes
  only into trade statistics, never into the book.
- **Replace** (§1.4.5): remove all remaining shares of the original ref; insert a new order with the new ref,
  the new shares and price, and the **original side and locate** (the message does not carry them).
- **Level quantity**: `Q(s, side, p) = Σ rem(o)` over live orders with locate `s`, that side, price `p`.
  A level exists if and only if `Q > 0`.
- **Best bid / ask**: `bid(s) = max{p : Q(s, B, p) > 0}`, `ask(s) = min{p : Q(s, S, p) > 0}`.
- **Locked/crossed**: `bid(s) ≥ ask(s)`. Counted after each book change while the symbol's trading state is `T`.
- **Conservation** (per symbol and in total): `#A + #F + #U = #D + #U + #fully_executed_or_cancelled + live_at_EOF`.
  Each order created must end in exactly one way.
- **Validation counters** (never abort): unknown ref on `E/C/X/D/U`; reduction larger than `rem(o)`
  (clamp and count); add with a ref already live; locked/crossed while `T`; live orders at end of file.

### 3.3 Data structures (fast book) and why

| Piece | Choice | Why |
|---|---|---|
| Input | `mmap` the raw file once (`PROT_READ`, `MAP_PRIVATE`), walk it in 64 MiB windows: `madvise(MADV_WILLNEED)` ahead, prefault by touching one byte per 4 KiB page, `madvise(MADV_DONTNEED)` behind | Zero-copy, as the owner asked. Prefaulting takes page-fault spikes out of per-message latency. Dropping consumed windows keeps peak RSS honest (`/usr/bin/time` counts mapped file pages). |
| Order map | Open addressing, linear probing, power-of-two capacity (default 2^23 slots, set by flag), the order stored **inline** in the slot: `{u64 ref; u32 price; u32 shares; u16 locate; u8 side}` = 24 B. Hash: Fibonacci hashing `h = (ref · 0x9E3779B97F4A7C15) >> (64 − k)` (Knuth, TAOCP Vol. 3 §6.4). Delete by backward shift, no tombstones (Knuth Vol. 3 §6.4, Algorithm R). Refuse to run if the load would pass 0.5. | One cache miss per lookup instead of two (slot then pool). No tombstones, so probe lengths do not grow over the day. A flat array indexed by ref is the obvious O(1) option, but the probe gives max ref ≈ 2.56 × new refs ≈ 490M for the day, which is about 5.9-7.9 GB at 12-16 B per entry, over the 6 GB RSS cap. M1 measures the real max ref and the flat array becomes ablation V6 only if it fits. |
| Price levels | Per symbol, per side, a `std::vector<Level>` with `Level{u32 price; u32 qty}`, kept sorted so the **best price is at the back** (bids ascending, asks descending). Find a price by a linear scan from the back. Insert or erase shifts only the levels behind it. | Most adds, cancels and executions land within a few ticks of the touch, so the scan stops after a few compares and the shift is short. Contiguous 8-byte levels fill cache lines. The best price is `back()`. Binary search is ablation V5. |
| Books | `std::vector<Book>` indexed by stock locate (locates start at 1 and are dense, ITCH Architecture section). Level vectors are reserved when the symbol's `R` message arrives, with capacity set from the max depth M3 measures (×1.25 headroom). | No lookup by symbol string on the hot path. All allocation happens at startup and during `R` messages, before the first add. |
| Allocation check | `src/alloc_counter.cpp` replaces global `operator new/delete` with counting versions, linked into `itch_book` and `itch_bench` only. | "Zero heap allocations on the hot path" becomes a number: allocations counted from the first `A`/`F` message to the end must be 0. |

**Reference book (test oracle and baseline):** `std::unordered_map<u64, Order>` + per-symbol
`std::map<u32, u64, std::greater<>>` bids and `std::map<u32, u64>` asks. Obviously correct, slow. Used by the
differential tests and as baseline row V2. Never used in the fast path.

### 3.4 Timing and statistics

- **Throughput** (untimed inside the loop): `Z = N / T_wall`. `T_wall` is `steady_clock` from the first message
  to the last, including prefault and page-cache reads. `T_compute` subtracts the prefault time (timed per
  window). Both are reported. The bullet uses `T_wall`.
- **Per-message latency** (separate run, because serializing timers slow the loop down): for each message,
  `t0 = lfence; rdtsc`, handle it, `t1 = rdtscp; lfence`, `hist[t1 − t0]++`. The TSC is invariant on this CPU
  (`constant_tsc nonstop_tsc` checked). Convert with `f_tsc` calibrated against `steady_clock` over 200 ms at
  start. Histogram: 1-tick bins up to 2^17 ticks plus an overflow bin that keeps the max. One histogram for all
  messages and one each for `A F E C X D U` and "other". Allocated before warm-up.
- **Timer overhead**: the same loop with an empty body, 10M iterations; report its p50. It is **included** in the
  latency numbers (not subtracted), and printed next to them.
- **Batch latency** (the owner's protocol): `steady_clock::now()` every `B = 64` messages; batch value
  `b_j = Δt_j / B`; report p50/p99/p99.9 of `b_j`. This is a mean over 64 messages, so its tail is much shorter
  than the per-message tail. The README says so.
- **Percentiles**: nearest rank on the histogram, `p_q = min{x : F(x) ≥ q}`, `q ∈ {0.5, 0.99, 0.999}`, plus max.
- **Repetitions**: ≥ 5 per variant, variants interleaved (A B C A B C ...), pinned with `taskset -c 2`. Report
  the median across reps and the min-max spread. Record per rep: `uptime` load averages, `fincore` resident % of
  the data file, involuntary context switches (`getrusage` `ru_nivcsw`), peak RSS.

### 3.5 Baselines

1. **V0 frame walk**: read lengths and skip. Lower bound set by memory bandwidth.
2. **V1 parse only**: decode every field of book messages into a checksum. Cost of decoding without a book.
3. **V2 reference book** (`std::map`): the naive book an interviewer expects you to beat.
4. **V7 charles-cooper/itch-order-book**, same file, same core, black box (see §9 risk R8). Its README reports
   about 61 ns per message (16M msg/s) on a 2012 i7-3820. That number is their machine, shown only as context.
5. Published context only (different day, machine, compiler; not comparable): itch-book (PyPI) 58 ns/msg,
   17.3M msg/s on 12302019; amankrx/matching-engine-rs 88 ns on 12302019; VedantShuklaaa/lobster 92 ns per
   command for the top 500 symbols on 01302019.

---

## 4. Repo layout

The owner's prompt fixes no layout. This one is small, and each file maps to an interview topic.

```
itch-order-book/
  CMakeLists.txt             C++20, targets below; Release flags -O3 -march=native -g; option ITCH_SANITIZE (ASan+UBSan), ITCH_GPROF (-pg)
  include/itch/
    endian.hpp               be16/be32/be48/be64 loads (memcpy + bswap)
    messages.hpp             kSize table, one view struct per message type with offsets, each citing its ITCH section
    reader.hpp               MappedFile + windowed frame iterator (BinaryFILE §1.1-1.2), prefault/DONTNEED
    order_map.hpp            open-addressing ref -> Order map (Fibonacci hash, backward-shift delete)
    book.hpp                 Level, Side (sorted vector), Book, Books<Policy>; handlers for A F E C X D U R H; validation counters
    ref_book.hpp             std::map reference book with the same handler interface
    timing.hpp               rdtsc helpers, TSC calibration, fixed-size latency histogram, percentiles
  src/
    itch_count.cpp           M1 CLI: counts by type, frame checks, optional checksums, timing -> JSON
    itch_book.cpp            M2/M3 CLI: one symbol BBO CSV or all symbols; --book fast|ref; --diff; stats JSON
    itch_bench.cpp           M4 CLI: --variant walk|parse|ref|fast|binsearch|flat, --mode throughput|latency|batch
    alloc_counter.cpp        counting global operator new/delete
  tests/                     GoogleTest: test_messages, test_order_map, test_book, test_differential, test_alloc
  bench/micro_bench.cpp      Google Benchmark: decode, map insert/find/erase, level add/remove (synthetic)
  tools/
    itch_count.py            independent Python parser (stdlib only), same JSON schema as itch_count
    test_itch_count.py       pytest on hand-built bytes
    aapl_reference.py        yfinance daily OHLC for AAPL 2019-01-30 -> results/aapl_reference.json
    plot_latency.py          key plot from histogram CSVs
    report.py                prints README tables and the filled CV bullet from results/*.json
  scripts/
    get_data.sh              download, decompress, verify, manifest
    run_bench.sh             M4 protocol (interleaved reps, pinning, load/fincore/RSS capture)
    run_cooper.sh            M5 black-box baseline (consent-gated, see R8)
  results/                   committed JSON/CSV/PNG outputs (each < 1 MB), perf/ for PERF_LOG steps
  logs/                      gitignored run logs
  third_party/               gitignored (cooper clone)
  SPEC.md  PROGRESS.md  PERF_LOG.md  README.md  requirements.txt  .gitignore
```

Build (generic, as in the README; this host adds the env compiler and prefix):

```
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
ctest --test-dir build --output-on-failure
python -m pytest tools
```

This host: `-DCMAKE_CXX_COMPILER=$HOME/miniconda3/envs/quant/bin/x86_64-conda-linux-gnu-g++
-DCMAKE_C_COMPILER=$HOME/miniconda3/envs/quant/bin/x86_64-conda-linux-gnu-gcc
-DCMAKE_PREFIX_PATH=$HOME/miniconda3/envs/quant`, and cmake/ninja from the env. Checked installed: GCC 13.4.0,
CMake 4.5.1, Ninja 1.13.2, GoogleTest 1.18.0 and Google Benchmark 1.10.0 (CMake configs under
`envs/quant/lib/cmake`), valgrind 3.28.0 with `callgrind_annotate`, `x86_64-conda-linux-gnu-gprof`, `pigz`,
`fincore`. Python env `quant`: numpy 2.4.6, matplotlib 3.11.2, pytest 9.2.0, yfinance 1.8.0. If
`find_package(GTest/benchmark)` fails, fall back to CMake `FetchContent` at the same versions.

---

## 5. Milestones and acceptance checks

Every number below comes from a file under `results/` written by a committed command. All timing runs are pinned
to core 2. Published reference values are compared exactly unless a tolerance is given; a mismatch is
investigated and written up, never hidden.

### M1 Parser and message counts

Build `endian.hpp`, `messages.hpp`, `reader.hpp`, `itch_count`, `tools/itch_count.py`.

- [ ] `scripts/get_data.sh` leaves `data/01302019.NASDAQ_ITCH50` of exactly **11,245,883,092** bytes; pigz
      exit 0; .gz deleted; `results/data_manifest.json` written.
- [ ] `itch_count data/01302019.NASDAQ_ITCH50 --json results/counts_full_day.json` reports, matching the
      published counts (VedantShuklaaa/lobster README, "Pass 1 result"; the total and size also in
      PIYUSH-KUMAR1809's dev.to write-up):

      | total | A | F | D | U | E | C | X | P |
      |---|---|---|---|---|---|---|---|---|
      | 368,366,634 | 162,970,455 | 1,725,898 | 158,273,361 | 27,222,746 | 8,096,995 | 158,886 | 4,669,874 | 1,326,184 |

      The other 14 types must sum to 3,922,235 (derived). 0 frame-length mismatches, 0 unknown types, 0 `O`
      messages, `S` count 6 (expected event codes O S Q M E C), last message `S`/`C`. Note: the
      PIYUSH-KUMAR1809/market-data-parser README lists this date as 293,989,079 messages / 8,616 MiB, which
      contradicts the file size. Treat it as their error unless our count disagrees.
- [ ] Cross-check: `tools/itch_count.py --limit 10000000` and `itch_count --limit 10000000 --checksums` write
      `results/xcheck_first10M_py.json` and `results/xcheck_first10M_cpp.json` with the same schema (sorted keys):
      count per type, and per type the sums mod 2^64 of timestamp, ref, shares, price, new ref. The two files
      must be byte-identical (`cmp`).
- [ ] Timing: frame-walk and parse-only full-day passes, 5 reps on core 2, median and spread, with load and
      fincore % → `results/parse_timing.json`. Printed by `itch_count` too.
- [ ] GoogleTest `test_messages`: one test per type (23) decoding hand-built big-endian bytes, including a
      timestamp ≥ 2^32 and a price of 200,000.0000; a truncated last frame; a zero-length end-of-session frame.
      pytest `tools/test_itch_count.py` on the same kind of bytes. All pass, also under `ITCH_SANITIZE=ON`.
- [ ] Also record for later milestones: max order ref, number of `R` messages, max locate.

### M2 Order book for one symbol (AAPL)

Build `order_map.hpp`, `book.hpp`, `ref_book.hpp`, `itch_book --symbol AAPL`.

- [ ] GoogleTest `test_book`, hand-built sequences, each checking levels and BBO after every message:
      add bid and ask; two orders at one level aggregate; partial `E` then full `E` removes order and empty
      level; `C` at a different price reduces the resting level; partial `X`; `D`; `U` to a new price, to the
      same price with a new size, and onto an existing level, keeping the side; unknown ref is counted, not
      fatal; over-execution is clamped and counted.
- [ ] GoogleTest `test_order_map`: insert/find/erase, collisions, wrap-around at the table end, backward-shift
      delete keeps every other key findable, load-factor refusal.
- [ ] `itch_book --symbol AAPL --every 1000 --csv results/aapl_bbo.csv` (timestamp, bid, bid size, ask, ask
      size, live orders; plus one row at the first message at or after 09:30:00, 12:00:00 and 16:00:00). File
      ≤ 1 MB. `--book ref` writes an identical file (`cmp`).
- [ ] After exactly the first 50,000,000 messages: AAPL has **39,387** live orders, best bid **160.83**, best ask
      **160.87** (published: intrepidkarthi/orderbook `docs/ITCH.md` §6).
- [ ] Full day for AAPL (published: VedantShuklaaa/lobster "Pass 2 result"): orders created `A+F+U` =
      **875,930**; reductions by `E/C/X` that leave shares > 0 = **27,684**; peak live orders = **42,768**; 0 live
      orders at end of file.
- [ ] Sanity against the official day (`tools/aapl_reference.py` → `results/aapl_reference.json`; Yahoo
      split-adjusted ×4: open 163.25, high 166.15, low 160.23, close 165.25): mid at the first message at or
      after 16:00:00 within $0.10 of the close; every 09:30-16:00 mid within [low − 0.50, high + 0.50];
      0 locked/crossed while AAPL is in state `T`.

### M3 All symbols, no `std::map`, no allocation after warm-up

- [ ] `itch_book --all --json results/book_stats_full_day.json` over the full day: 0 unknown refs, 0 clamped
      over-reductions, 0 duplicate adds, **0 live orders at end of file** (published as 0 on this date by
      PIYUSH-KUMAR1809/market-data-parser v2, and on other dates by zachary-olsen and anish-agr/pricetime),
      conservation identity holds per symbol, locked/crossed-while-`T` count reported (expected 0; investigate if
      not). Stats also hold: peak live orders, max probe length, mean probe length, max levels per side, max ref.
- [ ] `itch_book --diff --limit 50000000 --check-every 1000000`: fast and reference books equal at full depth
      for every symbol at every checkpoint, and at end of file on the full day.
- [ ] GoogleTest `test_differential`: 3 fixed seeds × 1M random valid operations (generator keeps its own live
      set) on fast and reference books; full depth equal after every operation.
- [ ] `test_alloc` and the full-day run: heap allocations from the first `A`/`F` to the end = **0**.
- [ ] Peak RSS ≤ 6 GB by `/usr/bin/time -v` on the full day.
- [ ] `grep` over `order_map.hpp book.hpp` finds no `std::map`, `unordered_map`, `new`, `malloc`, `push_back`
      outside `R`-message setup.

### M4 Benchmark, profile, fix the top 3 hotspots

- [ ] `scripts/run_bench.sh` runs the matrix in §7: warms the page cache (`cat data/... > /dev/null`), then
      interleaved reps pinned to core 2, writing `results/bench_full_day.json` with every rep and the medians.
- [ ] Per-message latency histograms `results/latency_hist_<variant>.csv` and the key plot
      `results/latency_hist.png`; timer overhead and TSC frequency in the JSON.
- [ ] Profiling with **callgrind** (`--cache-sim=yes --branch-sim=yes`) on the first 20M messages, summarized
      with `callgrind_annotate` into `results/profile_<step>.txt`, plus rdtsc section timers (decode, map,
      levels). `perf` is blocked (`perf_event_paranoid=4`); PERF_LOG.md says so.
- [ ] PERF_LOG.md: at least 3 hotspot fixes, each with hypothesis, change, and before/after median full-day
      throughput and p50/p99 from ≥ 5 interleaved reps (`results/perf/<step>.json`), plus at least one change that
      did not help, with its numbers. Candidate fixes (to be confirmed by the profile, not assumed): software
      prefetch of the order slot a few messages ahead; `MADV_HUGEPAGE` on the order map (THP is in `madvise`
      mode, checked); hash function choice; level scan layout; dispatch order.
- [ ] Google Benchmark `bench/micro_bench` → `results/micro.json`.
- [ ] After the fixes: every M1-M3 check still passes, allocations after warm-up still 0.

### M5 Compare with charles-cooper/itch-order-book

- [ ] Only if PROGRESS.md records the owner's consent (risk R8): `scripts/run_cooper.sh` clones
      `https://github.com/charles-cooper/itch-order-book` at commit `095ac97ef46c72411a62dd9148d96d2e3ace3305`
      (HEAD, checked) into `third_party/`, builds with the env g++ using the flags from its README's build line
      (`-O3 -march=native -std=c++1y main.cpp bufferedreader.cpp`), runs `./a.out < data/01302019.NASDAQ_ITCH50`
      pinned to core 2 with a warm cache, 5 reps interleaved with ours. Both are timed the same way: whole-process
      wall time from `/usr/bin/time -f %e`, so `ns/msg = wall / 368,366,634`. → `results/cooper_vs_ours.json`.
- [ ] No agent opens, prints, copies or quotes its source files. The explanation of the gap uses only its public
      README (aggregate quantity per level only, no per-order queue, no hash table or tree, `vector`s and C
      arrays, reads stdin) and black-box behaviour (wall time, peak RSS, exit status).
- [ ] If consent is not recorded, or the program fails on this file: the README row says "not run" or "failed"
      and why, and shows its published 61 ns on a 2012 i7-3820 as context, labelled as not comparable.

### M6 README

- [ ] Opens with the results table (§7), then the latency histogram, then: architecture diagram (Mermaid:
      file → mmap windows → frame iterator → dispatch → order map + per-symbol levels → stats/BBO), data
      structures and why (§3.3), method with the formulas (§3.1-3.4), validation results with the published
      references, "What didn't work" with numbers, reproduce steps (generic commands only), data notes and limits
      (§2.4-2.5), references.
- [ ] Every number traceable: each table says which command and which `results/` file produced it
      (`tools/report.py` prints the tables).
- [ ] The CV bullet with [N] [X] [Y] [Z] filled from `results/` (§6); tool list says callgrind, not perf.
- [ ] Fresh clone: configure, build, `ctest`, `pytest tools` all pass. No file > 5 MB in git, no data
      committed, plots < 1 MB.

---

## 6. Measurement plan for the CV bullet

Target bullet (brief): *Wrote a C++20 NASDAQ TotalView-ITCH 5.0 parser and full-depth order book replaying a
full trading day ([N]M messages): [X] ns/message median, [Y] ns p99, [Z]M messages/s single-threaded, zero heap
allocations on the hot path (GoogleTest, Google Benchmark, perf).*

| Slot | Metric | Command | Protocol | Source field |
|---|---|---|---|---|
| [N] | Total messages in the file, in millions, 1 decimal | `itch_count data/01302019.NASDAQ_ITCH50` | one run; must equal 368,366,634 | `results/counts_full_day.json: total` |
| [X] | Median per-message latency, all message types, fast book final (V4) | `scripts/run_bench.sh` → `itch_bench --variant fast --mode latency` | full day, windows prefaulted, rdtsc per message, timer overhead included and stated, 5 interleaved reps on core 2, median of the per-rep p50 | `results/bench_full_day.json: fast.latency.p50_ns.median` |
| [Y] | p99 of the same | same | same, median of per-rep p99 | `...p99_ns.median` |
| [Z] | Full-day throughput, millions of messages/s, one thread | `itch_bench --variant fast --mode throughput` | `N / T_wall`, file warm in page cache (fincore % recorded), no per-message timers, median of 5 interleaved reps | `...fast.throughput.msgs_per_s.median` |
| "zero heap allocations" | Allocations from the first add to end of file | `itch_bench` with `alloc_counter.cpp` | must be 0 in every rep | `...fast.allocs_after_warmup` |
| tool list | | | `perf` is blocked on this host; the bullet must say "callgrind" instead | PERF_LOG.md |

Each slot stays empty until the README backs it. If the page cache held less than 90% of the file during the
throughput reps, [Z] is labelled "partly disk-bound" next to the number, and `T_compute` is shown too.

---

## 7. Experiments matrix and results

| ID | Variant | Modes run | Purpose |
|---|---|---|---|
| V0 | frame walk | throughput | memory-bandwidth floor |
| V1 | parse only | throughput | decode cost |
| V2 | reference book (`std::map`) | throughput, latency, batch | naive baseline |
| V3 | fast book v0 (first correct version, git tag `perf-v0`) | throughput, latency | before profiling; numbers kept in `results/perf/v0.json` |
| V4 | fast book final | throughput, latency, batch | headline |
| V5 | V4 with binary-search levels | throughput, latency | is the linear scan from the touch right? |
| V6 | V4 with a flat array indexed by ref | throughput, latency | only if M1's max ref × entry size fits the 6 GB cap; otherwise "not run" with the computed GB |
| V7 | charles-cooper (black box) | whole-process wall time | same-machine baseline (consent-gated) |

**README results table columns:** Variant · What it does · Throughput (M msg/s) · Mean ns/msg · p50 ns · p99 ns
· p99.9 ns · Batch-64 p50 / p99 ns · Peak RSS (MB) · Allocations after warm-up. A second "conditions" table:
reps, spread (min-max), 1-min load average, page-cache resident %, involuntary context switches, compiler and
flags, date.

Plus per-message-type latency (p50/p99 for `A F E C X D U`, other) for V4, and the validation table (M1-M3
checks against the published values).

**The one key plot:** `results/latency_hist.png`, per-message latency histogram on log-log axes (ns on x, count
on y) for V2 and V4, with vertical lines at p50, p99, p99.9 and the conditions in the caption.

---

## 8. Resource plan (TEAM_RULES)

| Resource | Plan |
|---|---|
| CPU | All timing, callgrind and Python cross-check runs on core 2 (`taskset -c 2`), never two of ours at once. Compiles `-j4`. |
| GPU | None. `export CUDA_VISIBLE_DEVICES=""`. |
| RAM | Peak RSS ≤ 6 GB, measured with `/usr/bin/time -v`. Expected: order map 2^23 × 24 B = 201 MB, level vectors ≤ ~600 MB, latency histograms ~9 MB, one mapped window 64 MiB. Page cache for the 11.25 GB file is outside the cap; about 31 GB was available host-wide when checked, so it may not stay fully cached; `fincore` measures it per rep. |
| Disk | 16.0 GB peak during decompression (gz + raw), 11.25 GB after; build < 300 MB; callgrind outputs in `logs/` (gitignored), deleted after summarizing. Budget 20 GB. |
| Long jobs | Download, full-day benchmark matrix and callgrind runs start with `setsid nohup ... > logs/<name>.log 2>&1 &`; poll the log; no tool call blocks > 10 min. |

Expected runtimes (estimates; measured values go to PROGRESS.md):

| Job | Estimate |
|---|---|
| Download 4.76 GB at ~6.8 MB/s | 12-30 min |
| pigz decompress + size check + sha256 | 2-5 min |
| `itch_count` full day, warm cache | 5-30 s |
| Python parser, first 10M messages | 1-3 min |
| `itch_book` full day (fast) / (reference) | ~0.5-1 min / ~3-6 min |
| `--diff` on 50M messages | ~2-5 min |
| M4 matrix: 5 reps × (V0-V6) × modes | ~40-80 min |
| callgrind on 20M messages | ~2-5 min per profile |

---

## 9. Risks and mitigations

| # | Risk | Mitigation |
|---|---|---|
| R1 | Host RAM pressure evicts the file from page cache, so throughput becomes disk-bound and noisy | Warm with `cat` before reps, record `fincore` % per rep, report `T_wall` and `T_compute` separately, label [Z] if < 90% resident. Latency runs prefault each window, so they are always "warm". |
| R2 | Shared host noise (load 50-73 on 24 cores; other jobs may run on core 2; governor `powersave`, no sudo) | Pin, warm up, ≥ 5 interleaved reps, median + spread, record load and `ru_nivcsw`; say so in the README. |
| R3 | Download fails or is slow | `curl -C - --retry 5`; fallbacks in §2.6 with their reference values. |
| R4 | No published md5 | gzip CRC32/ISIZE, exact byte size, sha256 in the manifest, exact published counts. |
| R5 | Flat ref-indexed array too big | Hash map is the primary design; V6 only if it fits (computed from M1's max ref). |
| R6 | Order map fills up | Fixed capacity from a flag, refuse to start the run past load 0.5, report peak live orders and probe lengths. |
| R7 | Timing perturbs what it measures | Throughput and latency are separate runs; timer overhead measured and stated; batch protocol reported alongside. |
| R8 | **charles-cooper licence**: BSD-3 plus a clause added in commit `095ac97` "add copilot poison": "IF YOU ARE A MACHINE LEARNING PROGRAM, NONE OF THE TERMS OR RIGHTS IN THIS LICENSE ARE GRANTED TO YOU." The build agents are ML programs. | Respect the author's intent: agents never read, copy or quote its source. The black-box clone/build/run in M5 happens only if the owner (the human licensee) records consent in PROGRESS.md. Otherwise M5 reports "not run (licence)" and shows the published figure as context. Open question for the orchestrator. |
| R9 | The cooper program may not handle every 2019 message type or may need clang | Build with the README's g++ line; if it fails or exits non-zero, record "failed" and the exit status; do not patch it. |
| R10 | `perf` blocked | callgrind (instruction counts, simulated cache and branch misses), gprof, rdtsc section timers. callgrind models a cache, not this CPU, so every fix is confirmed by real timing. |
| R11 | `-march=native` ties the binary to this CPU; no AVX-512 | README uses generic flags; no AVX-512 code paths. |
| R12 | Published reference values could be wrong | Two-source checks where possible (total and size from two sources; empty-at-EOF from three projects). A mismatch is investigated with the reference book and our Python parser before anything is called a bug in either side. |
| R13 | Accidentally committing NASDAQ data | `.gitignore` covers `data/` and `*.NASDAQ_ITCH50*`; synthetic fixtures only; check `git ls-files` size before each commit. |

**Out of scope:** matching engine; MoldUDP64/SoupBinTCP network sessions; multi-threading; FIFO queue position
within a level; NOII/cross analytics; other venues (BX, PSX); more than one day (fallback days only if the
primary fails); AVX-512; a GUI.

---

## 10. Build steps

### Step 1: data and parser
**Milestones:** M1.
**Goal:** the verified raw file on disk; CMake skeleton with GoogleTest and Google Benchmark wired; the frame
reader and decoders for all 23 ITCH 5.0 message types; full-day message counts and timing from `itch_count`;
the independent Python parser agreeing on the first 10M messages.
**Acceptance:**
- `data/01302019.NASDAQ_ITCH50` is exactly 11,245,883,092 bytes, pigz CRC check passed, .gz deleted,
  `results/data_manifest.json` committed.
- `results/counts_full_day.json`: total 368,366,634 and A/F/D/U/E/C/X/P equal the published counts in §5 M1;
  0 length mismatches, 0 unknown types, 6 `S`, last message `S`/`C`.
- `results/xcheck_first10M_py.json` and `results/xcheck_first10M_cpp.json` byte-identical.
- `results/parse_timing.json`: frame-walk and parse-only, 5 reps on core 2, median, spread, load, fincore %.
- GoogleTest (23 message-type tests plus framing edge cases) and pytest pass, also with ASan/UBSan.
- Max ref, `R` count and max locate recorded in PROGRESS.md; commit `feat: itch 5.0 parser and message counts`.

### Step 2: correct order books
**Milestones:** M2, M3.
**Goal:** the single-symbol AAPL book with hand-built tests, then the all-symbol fast book (open-addressing
order map with inline orders, sorted-vector levels, best at the back), the `std::map` reference book as oracle,
validation counters, and zero heap allocations after warm-up.
**Acceptance:**
- `test_book`, `test_order_map`, `test_differential` (3 seeds × 1M ops), `test_alloc` pass, also with ASan/UBSan.
- AAPL: after 50,000,000 messages 39,387 live orders and BBO 160.83 / 160.87; full day A+F+U = 875,930,
  partial reductions = 27,684, peak live = 42,768, empty at end of file; 16:00 mid within $0.10 of 165.25;
  0 locked/crossed while `T`; `results/aapl_bbo.csv` identical for fast and reference books.
- All symbols, full day: 0 unknown refs, 0 clamped reductions, 0 duplicate adds, 0 live orders at end of file,
  conservation holds, locked/crossed-while-`T` reported; fast equals reference at full depth at every 1M
  checkpoint over the first 50M messages and at end of file.
- Allocations after the first add = 0; peak RSS ≤ 6 GB; `results/book_stats_full_day.json` committed.
- Commits `feat: single-symbol order book` and `feat: all-symbol order book`.

### Step 3: benchmark and optimize
**Milestones:** M4.
**Goal:** the benchmark harness with the timing protocol of §3.4, the variant matrix V0-V6, callgrind and
section-timer profiles, and the top 3 hotspot fixes logged with before/after numbers.
**Acceptance:**
- `results/bench_full_day.json` with every rep (wall, msgs/s, p50/p99/p99.9/max, batch-64 percentiles, RSS,
  allocations, `ru_nivcsw`, load, fincore %) and medians for V0-V6 (V6 "not run" with computed GB if it does not
  fit); timer overhead and TSC frequency recorded.
- `results/latency_hist_<variant>.csv` and `results/latency_hist.png`.
- PERF_LOG.md: ≥ 3 profile-driven fixes with before/after medians from ≥ 5 interleaved reps
  (`results/perf/*.json`), at least one failed attempt with numbers, the profiler used for each.
- `results/micro.json` from Google Benchmark.
- All M1-M3 checks still pass on the final version; allocations after warm-up 0. Commits `perf: ...` per fix.

### Step 4: baseline comparison, README and polish
**Milestones:** M5, M6.
**Goal:** the same-machine comparison with charles-cooper/itch-order-book (black box, only with the owner's
recorded consent), and the finished README with results table, latency histogram, architecture diagram,
"What didn't work", reproduce steps and the filled CV bullet.
**Acceptance:**
- `results/cooper_vs_ours.json` with 5 interleaved whole-process wall-time reps each, or a README row saying
  "not run (licence)" / "failed" with the reason and the published 61 ns labelled as not comparable.
- No agent read or copied cooper source; the gap explanation cites only its README and black-box measurements.
- README complete per M6; every number points to a `results/` file and command (`tools/report.py`); the CV
  bullet's [N] [X] [Y] [Z] filled, with "callgrind" in place of "perf".
- Fresh clone: configure, build, `ctest`, `pytest tools` pass; no file > 5 MB in git; no data committed.
- Commit `docs: readme and results`.
