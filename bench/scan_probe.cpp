// scan_probe: how far from the touch does a level search stop, and how long are the level vectors? (PERF_LOG.md, "Starting point")
//
//   scan_probe FILE FROM TO     counts every level search (add and take, both sides) for messages FROM..TO of the day, with the
//                               book built up from message 1. Prints one row per distance bucket.
//
// Distance d = number of levels that are strictly better than the searched price = n - i in LinearScan::lower. Buckets: 0..15
// exactly, then 16-31, 32-63, 64-127, 128-255, 256+. The same buckets for the length of the vector that was searched.
// A probe, not a benchmark: it wraps the scan policy with counters.
#include <cstdio>
#include <cstdlib>

#include "itch/book.hpp"
#include "itch/reader.hpp"

using namespace itch;

namespace {
uint64_t g_dist[21], g_len[21], g_calls;
int bucket(size_t v) {
  if (v < 16) return int(v);
  const int b = 15 + (63 - __builtin_clzll(v)) - 3;  // 16-31 -> 16, 32-63 -> 17, ...
  return b > 20 ? 20 : b;
}
struct CountingScan {
  template <bool kBid>
  static size_t lower(const Level* v, size_t n, uint32_t price) {
    const size_t i = LinearScan::lower<kBid>(v, n, price);
    ++g_dist[bucket(n - i)];
    ++g_len[bucket(n)];
    ++g_calls;
    return i;
  }
};
const char* label(int b) {
  static const char* big[] = {"16-31", "32-63", "64-127", "128-255", "256+"};
  static char small[8][4];
  if (b >= 16) return big[b - 16];
  std::snprintf(small[b & 7], 4, "%d", b);
  return small[b & 7];
}
}  // namespace

int main(int argc, char** argv) {
  if (argc != 4) {
    std::fprintf(stderr, "usage: scan_probe FILE FROM TO\n");
    return 2;
  }
  MappedFile f(argv[1]);
  const uint64_t from = std::strtoull(argv[2], nullptr, 10), to = std::strtoull(argv[3], nullptr, 10);
  uint64_t n = 0;
  Books<CountingScan, false> b(23, 4096);
  walk(f, [&](const char* p, uint16_t len) {
    if (++n == from) {  // forget the build-up: only the window counts
      for (auto& x : g_dist) x = 0;
      for (auto& x : g_len) x = 0;
      g_calls = 0;
    }
    dispatch(b, p, len);
  }, to);
  std::printf("level searches in messages %llu..%llu: %llu\n", (unsigned long long)from, (unsigned long long)to, (unsigned long long)g_calls);
  std::printf("bucket  distance_share  distance_cumulative  vector_length_share\n");
  uint64_t cum = 0;
  for (int i = 0; i < 21; ++i) {
    if (!g_dist[i] && !g_len[i]) continue;
    cum += g_dist[i];
    std::printf("%-7s %13.2f%% %18.1f%% %19.2f%%\n", label(i), 100.0 * double(g_dist[i]) / double(g_calls),
                100.0 * double(cum) / double(g_calls), 100.0 * double(g_len[i]) / double(g_calls));
  }
  return 0;
}
