// "Zero heap allocations on the hot path" as a test: count calls to operator new (src/alloc_counter.cpp) around a
// long stream of book messages. Everything the test itself allocates (the books, the pre-built messages) is done
// before the counter is read.
#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>

#include "itch/alloc_counter.hpp"
#include "itch/book.hpp"
#include "random_feed.hpp"

using namespace itch;

namespace {

std::vector<std::string> make_stream(size_t n) {
  tb::RandomFeed feed(7, 4);
  std::vector<std::string> msgs = feed.opening();
  const size_t opening = msgs.size();
  for (size_t i = 0; i < n; ++i) {
    uint16_t loc;
    msgs.push_back(feed.next(loc));
  }
  EXPECT_GT(feed.stats.replaces, n / 20);  // the stream includes replaces, which erase and insert in the order map
  (void)opening;
  return msgs;
}

}  // namespace

TEST(Alloc, TheCounterSeesOperatorNew) {
  const uint64_t before = allocation_count();
  auto p = std::make_unique<int>(5);
  std::vector<int> v(100);
  EXPECT_GE(allocation_count() - before, 2u);
  EXPECT_EQ(*p + int(v.size()), 105);
}

TEST(Alloc, NoAllocationBetweenTheFirstAddAndTheEnd) {
  const std::vector<std::string> msgs = make_stream(400000);
  Books<> books(14, 256);  // allocates: order map and level reserves
  size_t i = 0;
  auto feed = [&](const std::string& m) { dispatch(books, m.data(), static_cast<uint16_t>(m.size())); };
  for (; i < 8; ++i) feed(msgs[i]);  // the opening R and H messages: allocation is allowed here
  const uint64_t before = allocation_count();
  for (; i < msgs.size(); ++i) feed(msgs[i]);
  EXPECT_EQ(allocation_count() - before, 0u);
  EXPECT_EQ(books.internal.level_realloc, 0u);
  EXPECT_GT(books.totals.max_levels, 20u) << "the stream really did build depth";
}

// Negative control: with a reserve that is too small the same stream must allocate, and the test must notice.
TEST(Alloc, OutgrowingTheLevelReserveAllocatesAndIsDetected) {
  const std::vector<std::string> msgs = make_stream(100000);
  Books<> books(14, 2);
  size_t i = 0;
  auto feed = [&](const std::string& m) { dispatch(books, m.data(), static_cast<uint16_t>(m.size())); };
  for (; i < 8; ++i) feed(msgs[i]);
  const uint64_t before = allocation_count();
  for (; i < msgs.size(); ++i) feed(msgs[i]);
  EXPECT_GT(allocation_count() - before, 0u);
  EXPECT_GT(books.internal.level_realloc, 0u);
}
