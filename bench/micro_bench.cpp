// Google Benchmark micro-benchmarks. M1 only wires the harness with the decode cost; later steps add the map and
// level benchmarks next to it.
#include <benchmark/benchmark.h>

#include <cstring>

#include "itch/messages.hpp"

namespace {
// One Add Order ('A') payload, big-endian, built by hand (no real data).
const char* add_order() {
  static char b[36] = {};
  b[0] = 'A';
  b[10] = 5;                                  // timestamp low byte
  b[18] = 7;                                  // ref low byte
  b[19] = 'B';
  b[23] = 100;                                // shares low byte
  b[35] = 1;                                  // price low byte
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
