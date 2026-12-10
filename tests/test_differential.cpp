// Differential tests: the fast book (open-addressing order map, sorted level vectors) against the reference book
// (hash map of orders, ordered tree of levels) on random message streams. After every message the touched stock
// is compared at full depth (all levels, both sides, live count, bookkeeping) and the validation counters are
// compared; every 1000 messages every stock and every live order is compared.
#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "itch/book.hpp"
#include "itch/compare.hpp"
#include "itch/flat_map.hpp"
#include "itch/ref_book.hpp"
#include "random_feed.hpp"

using namespace itch;

namespace {

struct RunResult {
  tb::FeedStats stats;
  Counters counters;
  uint64_t max_levels = 0;
};

// Returns a failure message, or "" when both books agreed after every operation.
// Order-map size per book type: the hash map needs room for the generator's live orders, the flat array for every ref.
template <class B>
struct Bits {
  static constexpr unsigned value = 14;
};
using FlatBooks = Books<LinearScan, true, FlatMap<true>>;
template <>
struct Bits<FlatBooks> {
  static constexpr unsigned value = 22;  // refs grow to about 1.1M in a 1M-operation run
};

template <class FastBook = Books<>>
std::string run_feed(uint64_t seed, int ops, unsigned noise_percent, RunResult& out) {
  const uint16_t stocks = 5;
  FastBook fast(Bits<FastBook>::value, 128);  // 16384 slots: room for the 4000-order cap of the generator
  RefBooks ref;
  tb::RandomFeed feed(seed, stocks, noise_percent);
  auto both = [&](const std::string& m) {
    dispatch(fast, m.data(), static_cast<uint16_t>(m.size()));
    dispatch(ref, m.data(), static_cast<uint16_t>(m.size()));
  };
  for (const std::string& m : feed.opening()) both(m);
  std::vector<Level> sa, sb;
  for (int i = 0; i < ops; ++i) {
    uint16_t loc = 0;
    const std::string m = feed.next(loc);
    both(m);
    const std::string at = " at operation " + std::to_string(i) + ", seed " + std::to_string(seed);
    std::string d = diff_stock(fast, ref, loc, sa, sb);
    if (!d.empty()) return d + at;
    if (!(fast.counters == ref.counters)) return "counters differ" + at;
    if (fast.order_count() != feed.live_orders()) return "live orders differ from the generator's model" + at;
    if (i % 1000 == 999) {
      d = diff_books(fast, ref);
      if (!d.empty()) return d + at;
    }
  }
  const std::string d = diff_books(fast, ref);
  if (fast.internal.level_inconsistent || fast.internal.level_overflow) return "internal check failed";
  out.stats = feed.stats;
  out.counters = fast.counters;
  out.max_levels = fast.totals.max_levels;
  return d;
}

void expect_exercised(const RunResult& r) {  // a test that never reaches the interesting paths proves nothing
  EXPECT_GT(r.stats.adds, 10000u);
  EXPECT_GT(r.stats.execs, 1000u);
  EXPECT_GT(r.stats.execs_price, 1000u);
  EXPECT_GT(r.stats.cancels, 1000u);
  EXPECT_GT(r.stats.deletes, 1000u);
  EXPECT_GT(r.stats.replaces, 1000u);
  EXPECT_GT(r.max_levels, 10u);
  EXPECT_GT(r.counters.locked + r.counters.crossed, 0u) << "the price bands overlap, so some touches must cross";
}

}  // namespace

class Differential : public ::testing::TestWithParam<uint64_t> {};

TEST_P(Differential, OneMillionValidOperations) {
  RunResult r;
  EXPECT_EQ(run_feed(GetParam(), 1000000, 0, r), "");
  expect_exercised(r);
  EXPECT_EQ(r.counters.unknown_ref, 0u);
  EXPECT_EQ(r.counters.over_reduction, 0u);
  EXPECT_EQ(r.counters.dup_add, 0u);
}

INSTANTIATE_TEST_SUITE_P(Seeds, Differential, ::testing::Values(1u, 2u, 3u));

// Ablation V6 (flat array indexed by ref) likewise.
TEST(DifferentialVariants, FlatArrayOrderIndexEqualsTheReference) {
  RunResult r;
  EXPECT_EQ(run_feed<FlatBooks>(8, 1000000, 0, r), "");
  expect_exercised(r);
}

// Failed attempt 1 (block scan over the last 8 levels, then binary search) likewise: kept as an ablation, so it stays tested.
TEST(DifferentialVariants, BlockScanLevelsEqualTheReference) {
  RunResult r;
  EXPECT_EQ(run_feed<Books<BlockScan>>(9, 1000000, 0, r), "");
  expect_exercised(r);
  EXPECT_GT(r.max_levels, 9u) << "the binary-search branch needs vectors longer than one 8-level block";
}

// Ablation V5 (binary search over the levels) must give the same books as the linear scan and the reference.
TEST(DifferentialVariants, BinarySearchLevelsEqualTheReference) {
  RunResult r;
  EXPECT_EQ(run_feed<Books<BinarySearch>>(7, 1000000, 0, r), "");
  expect_exercised(r);
}

TEST(DifferentialNoise, InvalidOperationsAreCountedIdenticallyByBothBooks) {
  RunResult r;
  EXPECT_EQ(run_feed(99, 400000, 8, r), "");
  expect_exercised(r);
  EXPECT_GT(r.counters.unknown_ref, 100u);
  EXPECT_GT(r.counters.over_reduction, 100u);
  EXPECT_GT(r.counters.dup_add, 100u);
  EXPECT_GT(r.counters.zero_shares, 100u);
  EXPECT_GT(r.counters.locate_mismatch, 100u);
}

// The comparison itself must be able to fail: corrupt one book and check it is noticed.
TEST(DifferentialNoise, TheComparisonDetectsADifferenceInOneLevel) {
  Books<> fast(10, 16);
  RefBooks ref;
  auto both = [&](const std::string& m) {
    dispatch(fast, m.data(), static_cast<uint16_t>(m.size()));
    dispatch(ref, m.data(), static_cast<uint16_t>(m.size()));
  };
  both(tb::dir(1, "AAA"));
  both(tb::add(1, 1, 'B', 100, 1000000));
  both(tb::add(1, 2, 'S', 100, 1000100));
  EXPECT_EQ(diff_books(fast, ref), "");
  const std::string m = tb::add(1, 3, 'B', 5, 999900);  // only the fast book sees this one
  dispatch(fast, m.data(), static_cast<uint16_t>(m.size()));
  EXPECT_NE(diff_books(fast, ref), "");
}
