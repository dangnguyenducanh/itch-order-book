// The level search policies must all return the same index as a plain brute-force definition, for every vector length
// around the block size, for prices below, between, at and above the levels, on both sides of the book.
#include <gtest/gtest.h>

#include <random>
#include <vector>

#include "itch/book.hpp"

using namespace itch;

namespace {

// Definition (book.hpp, LinearScan): the least i such that every level in [i, n) is strictly better than `price`.
// Bids are stored ascending (better = higher), asks descending (better = lower).
template <bool kBid>
size_t brute(const std::vector<Level>& v, uint32_t price) {
  size_t i = v.size();
  while (i > 0 && (kBid ? v[i - 1].price > price : v[i - 1].price < price)) --i;
  return i;
}

template <class Scan, bool kBid>
void check_all_prices(const std::vector<Level>& v) {
  const uint32_t lo = v.empty() ? 0 : std::min(v.front().price, v.back().price);
  const uint32_t hi = v.empty() ? 10 : std::max(v.front().price, v.back().price);
  for (uint32_t price = lo > 2 ? lo - 2 : 0; price <= hi + 2; ++price) {
    ASSERT_EQ(Scan::template lower<kBid>(v.data(), v.size(), price), brute<kBid>(v, price))
        << "n=" << v.size() << " price=" << price << (kBid ? " bid" : " ask");
  }
}

template <class Scan>
void check_policy() {
  std::mt19937 rng(7);
  // every length from 0 to 40 covers n < 8, n == 8, n == 9 (binary search on one element) and several blocks
  for (size_t n = 0; n <= 40; ++n) {
    for (int gap_kind = 0; gap_kind < 3; ++gap_kind) {
      std::vector<Level> bid, ask;
      uint32_t p = 100;
      for (size_t i = 0; i < n; ++i) {
        p += gap_kind == 0 ? 1 : 1 + rng() % (gap_kind == 1 ? 3 : 20);  // gaps in the prices, so "between" prices exist
        bid.push_back(Level{p, 1});
      }
      ask.assign(bid.rbegin(), bid.rend());  // descending
      check_all_prices<Scan, true>(bid);
      check_all_prices<Scan, false>(ask);
    }
  }
}

}  // namespace

TEST(Scan, LinearEqualsTheDefinition) { check_policy<LinearScan>(); }
TEST(Scan, BinaryEqualsTheDefinition) { check_policy<BinarySearch>(); }
TEST(Scan, BlockEqualsTheDefinition) { check_policy<BlockScan>(); }
