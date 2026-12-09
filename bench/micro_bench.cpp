// Google Benchmark micro-benchmarks (M4): the pieces of the hot path in isolation. They explain the full-day numbers, they
// are not a substitute for them: a micro-benchmark runs on warm caches and one table, the day does not.
//
//   decode             decode one Add Order (four fields)
//   level_scan/*       the three level-search policies for a price D levels from the touch, in a 64-level vector
//   map_find_hot       order-map lookup of a ref that is in L1 (the cost of the code, no memory wait)
//   map_find_cold      lookup of random refs in a 201 MB table, without and with the prefetch issued 8 lookups ahead
//   map_insert_erase   insert then erase of consecutive refs (the day's pattern: ascending refs, hashed to random slots)
//
// Run pinned: taskset -c 2 build/micro_bench --benchmark_out=results/micro.json --benchmark_out_format=json
#include <benchmark/benchmark.h>

#include <cstring>
#include <random>
#include <vector>

#include "itch/book.hpp"
#include "itch/messages.hpp"
#include "itch/order_map.hpp"

namespace {
// One Add Order ('A') payload, big-endian, built by hand (no real data).
const char* add_order() {
  static char b[36] = {};
  b[0] = 'A';
  b[10] = 5;   // timestamp low byte
  b[18] = 7;   // ref low byte
  b[19] = 'B';
  b[23] = 100;  // shares low byte
  b[35] = 1;    // price low byte
  return b;
}
}  // namespace

static void BM_decode_add_order(benchmark::State& s) {
  const char* p = add_order();
  for (auto _ : s) {
    benchmark::DoNotOptimize(p);  // the compiler must not hoist the decode out of the loop
    itch::AddOrder a(p);
    benchmark::DoNotOptimize(a.ref() + a.shares() + a.price() + a.timestamp());
  }
}
BENCHMARK(BM_decode_add_order);

// ---- level scan: 64 bid levels (prices 1000..1063 ascending, best last); the query is `d` levels below the touch --------
template <class Scan>
static void BM_level_scan(benchmark::State& s) {
  std::vector<itch::Level> v;
  for (uint32_t i = 0; i < 64; ++i) v.push_back({1000 + i, 1});
  const size_t d = size_t(s.range(0));
  // a bid at 1063 - d is d levels below the best (price 1063 - d is level 63 - d; "better" levels are the d above it)
  uint32_t price = 1063 - uint32_t(d);
  for (auto _ : s) {
    benchmark::DoNotOptimize(price);
    benchmark::DoNotOptimize(Scan::template lower<true>(v.data(), v.size(), price));
  }
}
BENCHMARK_TEMPLATE(BM_level_scan, itch::LinearScan)->Arg(0)->Arg(3)->Arg(12)->Arg(40);
BENCHMARK_TEMPLATE(BM_level_scan, itch::BlockScan)->Arg(0)->Arg(3)->Arg(12)->Arg(40);
BENCHMARK_TEMPLATE(BM_level_scan, itch::BinarySearch)->Arg(0)->Arg(3)->Arg(12)->Arg(40);

// ---- order map ---------------------------------------------------------------------------------------------------------
static void BM_map_find_hot(benchmark::State& s) {
  itch::OrderMap<false> m(23);
  for (uint64_t r = 1; r <= 64; ++r) m.insert(itch::Order{r, 1, 1, 1, 'B'});
  uint64_t r = 1;
  for (auto _ : s) {
    benchmark::DoNotOptimize(m.find(r));
    r = r % 64 + 1;
  }
}
BENCHMARK(BM_map_find_hot);

// 1.5M live orders (the day's typical load) in a 2^23-slot table, then random lookups of live refs: every lookup goes to a
// random line of a 201 MB table. Arg(0): plain. Arg(8): prefetch the slot of the ref 8 lookups ahead.
static void BM_map_find_cold(benchmark::State& s) {
  const size_t ahead = size_t(s.range(0));
  itch::OrderMap<false> m(23);
  const uint64_t live = 1500000;
  for (uint64_t r = 1; r <= live; ++r) m.insert(itch::Order{r, 1, 1, 1, 'B'});
  std::mt19937_64 rng(1);
  std::vector<uint64_t> q(1 << 16);
  for (auto& x : q) x = 1 + rng() % live;
  size_t i = 0;
  for (auto _ : s) {
    if (ahead) m.prefetch(q[(i + ahead) & (q.size() - 1)]);
    benchmark::DoNotOptimize(m.find(q[i & (q.size() - 1)]));
    ++i;
  }
}
BENCHMARK(BM_map_find_cold)->Arg(0)->Arg(8);

static void BM_map_insert_erase(benchmark::State& s) {
  itch::OrderMap<false> m(23);
  const uint64_t keep = 1500000;  // a window of live orders slides along the refs, as in the day
  for (uint64_t r = 1; r <= keep; ++r) m.insert(itch::Order{r, 1, 1, 1, 'B'});
  uint64_t next = keep + 1, oldest = 1;
  for (auto _ : s) {
    m.insert(itch::Order{next++, 1, 1, 1, 'B'});
    m.erase(m.find(oldest++));
  }
}
BENCHMARK(BM_map_insert_erase);
