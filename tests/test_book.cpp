// Order book tests on hand-built message sequences. The same tests run on the fast book (Books) and the
// reference book (RefBooks) through typed tests, so a wrong expectation shows up as BOTH failing and a wrong
// implementation as only one. After every message the tests check the full depth of both sides (and the live
// order count), not just the best prices.
//
// Prices are Price(4): 1000000 = $100.0000, 1000100 = $100.0100 (one cent = 100).
#include <gtest/gtest.h>

#include <string>
#include <utility>
#include <vector>

#include "builders.hpp"
#include "itch/book.hpp"
#include "itch/flat_map.hpp"
#include "itch/ref_book.hpp"

using namespace itch;
using Levels = std::vector<Level>;

namespace {

constexpr uint32_t kP100 = 1000000, kCent = 100;  // $100.00 and one cent
constexpr uint16_t kLoc = 1, kLoc2 = 2;

template <class B>
B make_book();
template <>
Books<> make_book<Books<>>() {
  return Books<>(10, 16);  // 1024 slots, 16 levels reserved per side
}
template <>
Books<BinarySearch> make_book<Books<BinarySearch>>() {
  return Books<BinarySearch>(10, 16);
}
template <>
Books<BlockScan> make_book<Books<BlockScan>>() {
  return Books<BlockScan>(10, 16);
}
using FlatBooks = Books<LinearScan, true, FlatMap<true>>;
template <>
FlatBooks make_book<FlatBooks>() {
  return FlatBooks(10, 16);
}
template <>
RefBooks make_book<RefBooks>() {
  return RefBooks{};
}

template <class B>
class BookTest : public ::testing::Test {
 protected:
  void SetUp() override {
    feed(tb::dir(kLoc, "AAA"));
    feed(tb::dir(kLoc2, "BBB"));
  }
  void feed(const std::string& m) { dispatch(b, m.data(), static_cast<uint16_t>(m.size())); }

  Levels bids(uint16_t loc = kLoc) const { Levels v; b.levels(loc, 'B', v); return v; }
  Levels asks(uint16_t loc = kLoc) const { Levels v; b.levels(loc, 'S', v); return v; }
  // Full depth of both sides, best first, after one message.
  void expect(const Levels& want_bids, const Levels& want_asks, uint64_t want_live, uint16_t loc = kLoc) const {
    EXPECT_EQ(bids(loc), want_bids);
    EXPECT_EQ(asks(loc), want_asks);
    EXPECT_EQ(b.live(loc), want_live);
  }

  B b = make_book<B>();
};

using BookTypes = ::testing::Types<Books<>, Books<BinarySearch>, Books<BlockScan>, FlatBooks, RefBooks>;
TYPED_TEST_SUITE(BookTest, BookTypes);

}  // namespace

TYPED_TEST(BookTest, AddBidAndAskGivesTheBestPrices) {
  this->feed(tb::add(kLoc, 1, 'B', 100, kP100 - kCent));
  this->expect({{kP100 - kCent, 100}}, {}, 1);
  this->feed(tb::add(kLoc, 2, 'S', 200, kP100 + kCent));
  this->expect({{kP100 - kCent, 100}}, {{kP100 + kCent, 200}}, 2);
  Level best{};
  ASSERT_TRUE(this->b.best(kLoc, 'B', best));
  EXPECT_EQ(best, (Level{kP100 - kCent, 100}));
  ASSERT_TRUE(this->b.best(kLoc, 'S', best));
  EXPECT_EQ(best, (Level{kP100 + kCent, 200}));
  EXPECT_FALSE(this->b.best(kLoc2, 'B', best)) << "the other stock is untouched";
}

TYPED_TEST(BookTest, LevelsAreSortedBestFirstWhateverTheArrivalOrder) {
  // Bids arrive 99.97, 99.99, 99.95, 99.98 and asks 100.03, 100.01, 100.04, 100.02: insertion in the middle, at the
  // touch and behind the touch all happen.
  const uint32_t bp[] = {kP100 - 3 * kCent, kP100 - kCent, kP100 - 5 * kCent, kP100 - 2 * kCent};
  const uint32_t ap[] = {kP100 + 3 * kCent, kP100 + kCent, kP100 + 4 * kCent, kP100 + 2 * kCent};
  for (int i = 0; i < 4; ++i) {
    this->feed(tb::add(kLoc, 10 + i, 'B', 10 * (i + 1), bp[i]));
    this->feed(tb::add(kLoc, 20 + i, 'S', 10 * (i + 1), ap[i]));
  }
  this->expect({{kP100 - kCent, 20}, {kP100 - 2 * kCent, 40}, {kP100 - 3 * kCent, 10}, {kP100 - 5 * kCent, 30}},
               {{kP100 + kCent, 20}, {kP100 + 2 * kCent, 40}, {kP100 + 3 * kCent, 10}, {kP100 + 4 * kCent, 30}}, 8);
}

TYPED_TEST(BookTest, TwoOrdersAtOneLevelAggregate) {
  this->feed(tb::add(kLoc, 1, 'B', 100, kP100));
  this->feed(tb::add(kLoc, 2, 'B', 250, kP100));
  this->expect({{kP100, 350}}, {}, 2);
  this->feed(tb::del(kLoc, 1));
  this->expect({{kP100, 250}}, {}, 1) ;
  this->feed(tb::del(kLoc, 2));
  this->expect({}, {}, 0);
}

TYPED_TEST(BookTest, MpidAddBehavesLikeAdd) {
  this->feed(tb::addf(kLoc, 1, 'S', 70, kP100));
  this->expect({}, {{kP100, 70}}, 1);
}

TYPED_TEST(BookTest, PartialThenFullExecutionRemovesTheOrderAndTheEmptyLevel) {
  this->feed(tb::add(kLoc, 1, 'B', 100, kP100));
  this->feed(tb::add(kLoc, 2, 'B', 50, kP100));
  this->feed(tb::exec(kLoc, 1, 30));  // partial
  this->expect({{kP100, 120}}, {}, 2);
  this->feed(tb::exec(kLoc, 1, 70));  // takes the last 70 shares: the order is gone, order 2 remains
  this->expect({{kP100, 50}}, {}, 1);
  this->feed(tb::exec(kLoc, 2, 50));  // last order at the level: the level disappears
  this->expect({}, {}, 0);
  EXPECT_EQ(this->b.counters.unknown_ref, 0u);
  // The order is really gone: another execution for it is an unknown ref.
  this->feed(tb::exec(kLoc, 2, 1));
  EXPECT_EQ(this->b.counters.unknown_ref, 1u);
}

TYPED_TEST(BookTest, ExecutionWithPriceReducesTheRestingLevelNotTheExecutionPriceLevel) {
  this->feed(tb::add(kLoc, 1, 'S', 100, kP100 + 2 * kCent));
  this->feed(tb::add(kLoc, 2, 'S', 40, kP100 + 5 * kCent));  // a decoy level at the execution price
  this->feed(tb::execp(kLoc, 1, 60, kP100 + 5 * kCent));  // price improvement: executed at 100.05, rested at 100.02
  this->expect({}, {{kP100 + 2 * kCent, 40}, {kP100 + 5 * kCent, 40}}, 2);
  this->feed(tb::execp(kLoc, 1, 40, kP100));
  this->expect({}, {{kP100 + 5 * kCent, 40}}, 1);
}

TYPED_TEST(BookTest, PartialCancelKeepsTheOrderWithFewerShares) {
  this->feed(tb::add(kLoc, 1, 'B', 100, kP100));
  this->feed(tb::cancel(kLoc, 1, 25));
  this->expect({{kP100, 75}}, {}, 1);
  this->feed(tb::exec(kLoc, 1, 75));  // the remaining shares are 75, not 100
  this->expect({}, {}, 0);
  EXPECT_EQ(this->b.counters.over_reduction, 0u);
}

TYPED_TEST(BookTest, CancelOfTheLastSharesRemovesTheOrder) {
  this->feed(tb::add(kLoc, 1, 'B', 100, kP100));
  this->feed(tb::cancel(kLoc, 1, 100));
  this->expect({}, {}, 0);
}

TYPED_TEST(BookTest, DeleteRemovesTheWholeRemainingOrder) {
  this->feed(tb::add(kLoc, 1, 'S', 100, kP100));
  this->feed(tb::exec(kLoc, 1, 30));
  this->expect({}, {{kP100, 70}}, 1);
  this->feed(tb::del(kLoc, 1));  // removes the 70 that remain, not the original 100
  this->expect({}, {}, 0);
}

TYPED_TEST(BookTest, ReplaceToANewPriceMovesTheOrderAndKeepsItsSide) {
  this->feed(tb::add(kLoc, 1, 'S', 100, kP100 + kCent));
  this->feed(tb::add(kLoc, 2, 'B', 100, kP100 - kCent));
  this->feed(tb::repl(kLoc, 1, 11, 80, kP100 + 3 * kCent));
  this->expect({{kP100 - kCent, 100}}, {{kP100 + 3 * kCent, 80}}, 2);
  // The old reference is gone, the new one is live.
  this->feed(tb::del(kLoc, 1));
  EXPECT_EQ(this->b.counters.unknown_ref, 1u);
  this->feed(tb::del(kLoc, 11));
  this->expect({{kP100 - kCent, 100}}, {}, 1);
}

TYPED_TEST(BookTest, ReplaceAtTheSamePriceWithANewSize) {
  this->feed(tb::add(kLoc, 1, 'B', 100, kP100));
  this->feed(tb::repl(kLoc, 1, 2, 300, kP100));
  this->expect({{kP100, 300}}, {}, 1);
}

TYPED_TEST(BookTest, ReplaceOntoAnExistingLevelAddsToIt) {
  this->feed(tb::add(kLoc, 1, 'B', 100, kP100));
  this->feed(tb::add(kLoc, 2, 'B', 40, kP100 - kCent));
  this->feed(tb::repl(kLoc, 2, 3, 60, kP100));
  this->expect({{kP100, 160}}, {}, 2);
}

TYPED_TEST(BookTest, ReplaceAfterPartialExecutionDiscardsTheOldRemainder) {
  this->feed(tb::add(kLoc, 1, 'S', 100, kP100));
  this->feed(tb::exec(kLoc, 1, 90));
  this->feed(tb::repl(kLoc, 1, 2, 500, kP100 + kCent));
  this->expect({}, {{kP100 + kCent, 500}}, 1);
}

TYPED_TEST(BookTest, ReplaceMayReuseTheSameReferenceNumber) {
  this->feed(tb::add(kLoc, 1, 'B', 100, kP100));
  this->feed(tb::repl(kLoc, 1, 1, 70, kP100 - kCent));
  this->expect({{kP100 - kCent, 70}}, {}, 1);
  EXPECT_EQ(this->b.counters.dup_add, 0u);
}

TYPED_TEST(BookTest, StocksDoNotShareLevelsOrOrders) {
  this->feed(tb::add(kLoc, 1, 'B', 100, kP100));
  this->feed(tb::add(kLoc2, 2, 'B', 7, kP100));
  this->expect({{kP100, 100}}, {}, 1, kLoc);
  this->expect({{kP100, 7}}, {}, 1, kLoc2);
  this->feed(tb::del(kLoc2, 2));
  this->expect({{kP100, 100}}, {}, 1, kLoc);
  this->expect({}, {}, 0, kLoc2);
}

TYPED_TEST(BookTest, UnknownReferenceIsCountedNotFatal) {
  this->feed(tb::add(kLoc, 1, 'B', 100, kP100));
  this->feed(tb::exec(kLoc, 99, 10));
  this->feed(tb::execp(kLoc, 99, 10, kP100));
  this->feed(tb::cancel(kLoc, 99, 10));
  this->feed(tb::del(kLoc, 99));
  this->feed(tb::repl(kLoc, 99, 100, 10, kP100));
  EXPECT_EQ(this->b.counters.unknown_ref, 5u);
  this->expect({{kP100, 100}}, {}, 1);  // nothing changed, and nothing was added by the failed replace
  this->feed(tb::del(kLoc, 100));
  EXPECT_EQ(this->b.counters.unknown_ref, 6u);
}

TYPED_TEST(BookTest, OverExecutionIsClampedAndCounted) {
  this->feed(tb::add(kLoc, 1, 'B', 100, kP100));
  this->feed(tb::add(kLoc, 2, 'B', 50, kP100));
  this->feed(tb::exec(kLoc, 1, 130));  // 30 more than the order has
  EXPECT_EQ(this->b.counters.over_reduction, 1u);
  this->expect({{kP100, 50}}, {}, 1);  // order 1 is gone, order 2 untouched: the level did not go negative
  this->feed(tb::cancel(kLoc, 2, 51));
  EXPECT_EQ(this->b.counters.over_reduction, 2u);
  this->expect({}, {}, 0);
}

TYPED_TEST(BookTest, BadAddsAreCountedAndIgnored) {
  this->feed(tb::add(kLoc, 1, 'B', 100, kP100));
  this->feed(tb::add(kLoc, 1, 'B', 5, kP100 - kCent));  // ref already live
  EXPECT_EQ(this->b.counters.dup_add, 1u);
  this->feed(tb::add(kLoc, 2, 'B', 0, kP100));  // zero shares: no order, no level
  EXPECT_EQ(this->b.counters.zero_shares, 1u);
  this->feed(tb::add(kLoc, 3, 'X', 10, kP100));  // not B or S
  EXPECT_EQ(this->b.counters.bad_side, 1u);
  this->feed(tb::add(77, 4, 'B', 10, kP100));  // locate 77 never had a Stock Directory message
  EXPECT_EQ(this->b.counters.unknown_locate, 1u);
  this->feed(tb::add(kLoc, ~uint64_t(0), 'B', 10, kP100));  // reserved ref
  EXPECT_EQ(this->b.counters.bad_ref, 1u);
  this->expect({{kP100, 100}}, {}, 1);
  EXPECT_EQ(this->b.order_count(), 1u);
}

TYPED_TEST(BookTest, ReplaceWithZeroSharesRemovesTheOldOrderAndAddsNothing) {
  this->feed(tb::add(kLoc, 1, 'B', 100, kP100));
  this->feed(tb::repl(kLoc, 1, 2, 0, kP100));
  this->expect({}, {}, 0);
  EXPECT_EQ(this->b.counters.zero_shares, 1u);
}

TYPED_TEST(BookTest, HeaderLocateThatDisagreesWithTheOrderIsCounted) {
  this->feed(tb::add(kLoc, 1, 'B', 100, kP100));
  this->feed(tb::exec(kLoc2, 1, 10));  // wrong stock in the header: the order's own locate wins
  EXPECT_EQ(this->b.counters.locate_mismatch, 1u);
  this->expect({{kP100, 90}}, {}, 1, kLoc);
}

TYPED_TEST(BookTest, LockedAndCrossedAreCountedOnlyWhileTheStockIsInStateT) {
  this->feed(tb::add(kLoc, 1, 'B', 100, kP100));
  this->feed(tb::add(kLoc, 2, 'S', 100, kP100));  // locked, but no trading state yet
  EXPECT_EQ(this->b.counters.locked, 0u);
  EXPECT_EQ(this->b.counters.crossed, 0u);
  this->feed(tb::state(kLoc, "AAA", 'T'));
  this->feed(tb::add(kLoc, 3, 'B', 10, kP100 + kCent));  // bid 100.01 above ask 100.00: crossed
  EXPECT_EQ(this->b.counters.crossed, 1u);
  EXPECT_EQ(this->b.counters.locked, 0u);
  this->feed(tb::del(kLoc, 3));  // back to bid 100.00 = ask 100.00: locked
  EXPECT_EQ(this->b.counters.locked, 1u);
  this->feed(tb::state(kLoc, "AAA", 'H'));  // halted: no longer counted
  this->feed(tb::add(kLoc, 4, 'B', 10, kP100 + kCent));
  EXPECT_EQ(this->b.counters.crossed, 1u);
}

TYPED_TEST(BookTest, WrongLengthAndUnknownTypeAreCountedAndSkipped) {
  std::string bad = tb::add(kLoc, 1, 'B', 100, kP100);
  bad.pop_back();  // 35 bytes, spec says 36
  this->feed(bad);
  this->feed(std::string(10, 'Z'));  // 'Z' is not an ITCH 5.0 type
  EXPECT_EQ(this->b.counters.length_mismatch, 1u);
  EXPECT_EQ(this->b.counters.unknown_types, 1u);
  this->expect({}, {}, 0);
}

TYPED_TEST(BookTest, SecondDirectoryMessageIsCounted) {
  this->feed(tb::dir(kLoc, "AAA"));
  EXPECT_EQ(this->b.counters.dup_directory, 1u);
}

TYPED_TEST(BookTest, PerStockBookkeepingSatisfiesConservation) {
  this->feed(tb::add(kLoc, 1, 'B', 100, kP100));
  this->feed(tb::add(kLoc, 2, 'B', 100, kP100));
  this->feed(tb::add(kLoc, 3, 'S', 100, kP100 + kCent));
  this->feed(tb::exec(kLoc, 1, 40));          // partial
  this->feed(tb::exec(kLoc, 1, 60));          // fully executed
  this->feed(tb::cancel(kLoc, 2, 10));        // partial
  this->feed(tb::repl(kLoc, 2, 4, 90, kP100));  // order 2 ends by replace, order 4 created
  this->feed(tb::del(kLoc, 3));
  const SymStats& s = this->b.sym_stats(kLoc);
  EXPECT_EQ(s.created, 4u);
  EXPECT_EQ(s.ended_reduce, 1u);
  EXPECT_EQ(s.ended_replace, 1u);
  EXPECT_EQ(s.ended_delete, 1u);
  EXPECT_EQ(s.partial_reductions, 2u);
  EXPECT_EQ(s.peak_live, 3u);
  EXPECT_EQ(s.created, s.ended_reduce + s.ended_replace + s.ended_delete + this->b.live(kLoc));
}

// ---- fast book only -------------------------------------------------------------------------------------

TEST(FastBook, OutgrowingTheLevelReserveIsCountedAndStillCorrect) {
  Books<> b(10, 4);  // 4 levels reserved per side
  auto feed = [&](const std::string& m) { dispatch(b, m.data(), static_cast<uint16_t>(m.size())); };
  feed(tb::dir(kLoc, "AAA"));
  for (uint32_t i = 0; i < 6; ++i) feed(tb::add(kLoc, 1 + i, 'B', 10, kP100 - i * kCent));
  EXPECT_GE(b.internal.level_realloc, 1u) << "the 5th level does not fit the reserve of 4";
  Levels v;
  b.levels(kLoc, 'B', v);
  ASSERT_EQ(v.size(), 6u);
  EXPECT_EQ(v.front(), (Level{kP100, 10}));
  EXPECT_EQ(v.back(), (Level{kP100 - 5 * kCent, 10}));
  EXPECT_EQ(b.internal.level_inconsistent, 0u);
}

TEST(FastBook, MapFullStopsTheRun) {
  Books<> b(4, 4);  // order map of 16 slots: 8 orders at most
  auto feed = [&](const std::string& m) { dispatch(b, m.data(), static_cast<uint16_t>(m.size())); };
  feed(tb::dir(kLoc, "AAA"));
  for (uint64_t r = 1; r <= 8; ++r) feed(tb::add(kLoc, r, 'B', 10, kP100));
  EXPECT_THROW(feed(tb::add(kLoc, 9, 'B', 10, kP100)), std::runtime_error);
}
