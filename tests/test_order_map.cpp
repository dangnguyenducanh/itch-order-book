// OrderMap tests: open addressing, linear probing, backward-shift delete, load-factor refusal.
// The tests build keys that collide on purpose (index_of is public for this) and keys whose probe runs wrap around
// the end of the table, because those are the cases where a backward-shift delete goes wrong.
#include <gtest/gtest.h>

#include <random>
#include <unordered_map>
#include <vector>

#include "itch/order_map.hpp"

using namespace itch;

namespace {

Order mk(uint64_t ref, uint32_t shares = 100) { return Order{ref, 1234, shares, 7, 'B'}; }

// The next `count` keys (counting up from `from`) whose ideal slot is `slot`.
std::vector<uint64_t> keys_at(const OrderMap<>& m, size_t slot, size_t count, uint64_t from = 1) {
  std::vector<uint64_t> k;
  for (uint64_t r = from; k.size() < count; ++r)
    if (m.index_of(r) == slot) k.push_back(r);
  return k;
}

void expect_has(OrderMap<>& m, uint64_t ref) {
  Order* o = m.find(ref);
  ASSERT_NE(o, nullptr) << "ref " << ref << " not found";
  EXPECT_EQ(o->ref, ref);
}

}  // namespace

TEST(OrderMap, InsertFindEraseRoundTrip) {
  OrderMap<> m(6);
  EXPECT_EQ(m.find(42), nullptr);
  EXPECT_EQ(m.insert(mk(42, 500)), Insert::kOk);
  Order* o = m.find(42);
  ASSERT_NE(o, nullptr);
  EXPECT_EQ(o->shares, 500u);
  EXPECT_EQ(o->price, 1234u);
  EXPECT_EQ(o->locate, 7);
  EXPECT_EQ(o->side, 'B');
  EXPECT_EQ(m.size(), 1u);
  o->shares = 400;  // the pointer is a live reference into the slot
  EXPECT_EQ(m.find(42)->shares, 400u);
  m.erase(m.find(42));
  EXPECT_EQ(m.find(42), nullptr);
  EXPECT_EQ(m.size(), 0u);
}

TEST(OrderMap, DuplicateIsRefusedAndKeepsTheFirst) {
  OrderMap<> m(6);
  ASSERT_EQ(m.insert(mk(9, 10)), Insert::kOk);
  EXPECT_EQ(m.insert(mk(9, 99)), Insert::kDuplicate);
  EXPECT_EQ(m.find(9)->shares, 10u);
  EXPECT_EQ(m.size(), 1u);
}

TEST(OrderMap, TheEmptyMarkerIsNotAUsableKey) {
  OrderMap<> m(6);
  EXPECT_EQ(m.insert(mk(kEmptyRef)), Insert::kBadRef);
  EXPECT_EQ(m.find(kEmptyRef), nullptr);  // would "match" every free slot if find tested equality before emptiness
  EXPECT_EQ(m.size(), 0u);
}

TEST(OrderMap, CollidingKeysAreAllFoundAndEraseKeepsTheRestReachable) {
  OrderMap<> m(5);  // 32 slots, 16 usable
  const auto k = keys_at(m, 10, 6);
  for (uint64_t r : k) ASSERT_EQ(m.insert(mk(r)), Insert::kOk);
  for (uint64_t r : k) expect_has(m, r);
  // Remove the one in the middle of the run, then the first, then the last: the others stay findable each time.
  m.erase(m.find(k[3]));
  EXPECT_EQ(m.find(k[3]), nullptr);
  for (size_t i : {0u, 1u, 2u, 4u, 5u}) expect_has(m, k[i]);
  m.erase(m.find(k[0]));
  for (size_t i : {1u, 2u, 4u, 5u}) expect_has(m, k[i]);
  m.erase(m.find(k[5]));
  for (size_t i : {1u, 2u, 4u}) expect_has(m, k[i]);
  EXPECT_EQ(m.size(), 3u);
}

// A key sitting in its own ideal slot, right after a collision run, must not be pulled back into the hole.
TEST(OrderMap, EraseDoesNotMoveAnEntryBeforeItsIdealSlot) {
  OrderMap<> m(5);
  const auto a = keys_at(m, 10, 2);        // occupy slots 10 and 11
  const auto b = keys_at(m, 12, 1);        // ideal slot 12, sits in slot 12
  for (uint64_t r : {a[0], a[1], b[0]}) ASSERT_EQ(m.insert(mk(r)), Insert::kOk);
  const Order* slot10 = m.find(a[0]);
  m.erase(m.find(a[0]));  // hole at 10; a[1] moves down to 10; b[0] has ideal 12 and must stay at 12
  EXPECT_EQ(m.find(a[1]), slot10) << "a[1] shifts into the hole";
  expect_has(m, b[0]);
  EXPECT_EQ(m.find(b[0]), slot10 + 2) << "b[0] keeps its ideal slot";
}

TEST(OrderMap, ProbeRunWrapsAroundTheEndOfTheTable) {
  OrderMap<> m(4);  // 16 slots
  const size_t last = 15;
  const auto k = keys_at(m, last, 3);      // slots 15, 0, 1
  const auto z = keys_at(m, 0, 1);         // ideal slot 0: lands after the wrapped ones
  for (uint64_t r : {k[0], k[1], k[2], z[0]}) ASSERT_EQ(m.insert(mk(r)), Insert::kOk);
  for (uint64_t r : {k[0], k[1], k[2], z[0]}) expect_has(m, r);
  m.erase(m.find(k[0]));  // the hole is at slot 15, the entries to shift are across the wrap
  for (uint64_t r : {k[1], k[2], z[0]}) expect_has(m, r);
  m.erase(m.find(k[1]));
  for (uint64_t r : {k[2], z[0]}) expect_has(m, r);
  EXPECT_EQ(m.size(), 2u);
}

TEST(OrderMap, RefusesToPassLoadFactorOneHalf) {
  OrderMap<> m(4);  // 16 slots, at most 8 orders
  for (uint64_t r = 1; r <= 8; ++r) ASSERT_EQ(m.insert(mk(r)), Insert::kOk) << r;
  EXPECT_EQ(m.insert(mk(100)), Insert::kFull);
  EXPECT_EQ(m.size(), 8u);
  m.erase(m.find(3));
  EXPECT_EQ(m.insert(mk(100)), Insert::kOk) << "a freed slot makes room again";
}

TEST(OrderMap, MatchesAStandardMapUnderRandomInsertEraseFind) {
  OrderMap<> m(12);  // 4096 slots, 2048 usable
  std::unordered_map<uint64_t, uint32_t> oracle;
  std::mt19937_64 rng(12345);
  // Keys come from a small range so inserts, erases and duplicates all happen often; the size stays under the cap.
  for (int i = 0; i < 400000; ++i) {
    const uint64_t ref = rng() % 3000;
    switch (rng() % 3) {
      case 0: {
        const uint32_t sh = uint32_t(rng() % 1000 + 1);
        const Insert r = m.insert(mk(ref, sh));
        if (oracle.count(ref)) {
          ASSERT_EQ(r, Insert::kDuplicate);
        } else if (oracle.size() >= m.max_size()) {
          ASSERT_EQ(r, Insert::kFull);
        } else {
          ASSERT_EQ(r, Insert::kOk);
          oracle[ref] = sh;
        }
        break;
      }
      case 1: {
        Order* o = m.find(ref);
        auto it = oracle.find(ref);
        ASSERT_EQ(o != nullptr, it != oracle.end());
        if (o) {
          ASSERT_EQ(o->shares, it->second);
          m.erase(o);
          oracle.erase(it);
        }
        break;
      }
      default: {
        Order* o = m.find(ref);
        auto it = oracle.find(ref);
        ASSERT_EQ(o != nullptr, it != oracle.end());
        if (o) { ASSERT_EQ(o->shares, it->second); }
      }
    }
    ASSERT_EQ(m.size(), oracle.size());
  }
  // Every key still reachable at the end, and for_each visits exactly the live set.
  size_t seen = 0;
  m.for_each([&](const Order& o) {
    ++seen;
    EXPECT_TRUE(oracle.count(o.ref));
  });
  EXPECT_EQ(seen, oracle.size());
  EXPECT_GT(m.stats().max_probe, 1u) << "the test should have produced collisions";
}

TEST(OrderMap, StatsCountProbesAndPeakSize) {
  OrderMap<> m(5);
  const auto k = keys_at(m, 3, 3);  // three keys with the same ideal slot: probes 1, 2, 3
  for (uint64_t r : k) ASSERT_EQ(m.insert(mk(r)), Insert::kOk);
  EXPECT_EQ(m.stats().lookups, 3u);
  EXPECT_EQ(m.stats().probes, 1u + 2u + 3u);
  EXPECT_EQ(m.stats().max_probe, 3u);
  m.erase(m.find(k[0]));
  EXPECT_EQ(m.stats().peak_size, 3u);
  EXPECT_EQ(m.size(), 2u);
}

// ---- FlatMap (ablation V6): entry r is ref r ---------------------------------------------------------------

#include "itch/flat_map.hpp"

TEST(FlatMap, InsertFindEraseAndTheLimits) {
  FlatMap<> m(10);  // 1024 entries
  EXPECT_EQ(m.find(5), nullptr);
  EXPECT_EQ(m.insert(Order{5, 1234, 100, 7, 'S'}), Insert::kOk);
  FlatEntry* e = m.find(5);
  ASSERT_NE(e, nullptr);
  EXPECT_EQ(e->price, 1234u);
  EXPECT_EQ(e->shares, 100u);
  EXPECT_EQ(e->locate, 7);
  EXPECT_EQ(e->side, 'S');
  EXPECT_EQ(m.insert(Order{5, 1, 1, 1, 'B'}), Insert::kDuplicate);
  EXPECT_EQ(e->price, 1234u) << "a duplicate must not overwrite the first order";
  EXPECT_EQ(m.insert(Order{1024, 1, 1, 1, 'B'}), Insert::kFull) << "a ref past the array stops the run";
  EXPECT_EQ(m.insert(Order{kEmptyRef, 1, 1, 1, 'B'}), Insert::kBadRef);
  EXPECT_EQ(m.find(1 << 20), nullptr);
  EXPECT_EQ(m.size(), 1u);
  m.erase(e);
  EXPECT_EQ(m.find(5), nullptr);
  EXPECT_EQ(m.size(), 0u);
  EXPECT_EQ(m.insert(Order{5, 9, 9, 9, 'B'}), Insert::kOk) << "an erased entry can be reused";
}

TEST(FlatMap, ForEachVisitsEveryLiveOrderWithItsRef) {
  FlatMap<> m(8);
  m.insert(Order{3, 30, 3, 1, 'B'});
  m.insert(Order{200, 20, 2, 2, 'S'});
  m.erase(m.find(3));
  m.insert(Order{17, 10, 1, 3, 'B'});
  uint64_t refs = 0, n = 0;
  m.for_each([&](const Order& o) {
    refs += o.ref;
    ++n;
  });
  EXPECT_EQ(n, 2u);
  EXPECT_EQ(refs, 217u);
}
