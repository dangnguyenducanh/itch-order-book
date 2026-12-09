// The look-ahead prefetcher (include/itch/lookahead.hpp) reads frames before the walk reaches them. A mistake there is
// either a wrong prefetch (harmless but pointless), a read past the end of the buffer (a crash on the last messages of
// the day) or an effect on the book (it must have none). These tests use a recording stand-in for the book.
#include <gtest/gtest.h>

#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "builders.hpp"
#include "itch/book.hpp"
#include "itch/lookahead.hpp"
#include "itch/reader.hpp"

using namespace itch;

namespace {

struct Recorder {
  std::vector<uint64_t> orders;
  std::vector<uint16_t> locates;
  void prefetch_order(uint64_t r) const { const_cast<Recorder*>(this)->orders.push_back(r); }
  void prefetch_levels(uint16_t l) const { const_cast<Recorder*>(this)->locates.push_back(l); }
};

// frames laid out back to back as in the file: 2-byte big-endian length, then the payload.
struct Stream {
  std::vector<std::string> msgs;
  std::unique_ptr<char[]> buf;  // exact size: reading one byte past the end is a heap overflow that ASan reports
  std::vector<size_t> start;    // offset of each payload
  size_t size = 0;
  explicit Stream(std::vector<std::string> m, bool zero_end = false) : msgs(std::move(m)) {
    for (auto& s : msgs) size += 2 + s.size();
    if (zero_end) size += 2;
    buf.reset(new char[size]);
    size_t o = 0;
    for (auto& s : msgs) {
      buf[o] = char(s.size() >> 8);
      buf[o + 1] = char(s.size() & 0xff);
      start.push_back(o + 2);
      std::memcpy(buf.get() + o + 2, s.data(), s.size());
      o += 2 + s.size();
    }
    if (zero_end) buf[o] = buf[o + 1] = 0;
  }
  const char* end() const { return buf.get() + size; }
};

}  // namespace

TEST(Lookahead, PrefetchesTheNextDepthMessagesOnceEachAndInOrder) {
  Stream s({tb::add(1, 100, 'B', 10, 5), tb::add(1, 101, 'S', 10, 6), tb::exec(1, 100, 1), tb::del(1, 101),
            tb::cancel(2, 7, 1), tb::exec(2, 8, 1), tb::del(2, 9)});
  Recorder r;
  Lookahead la(s.end(), 3);
  la.step(r, s.buf.get() + s.start[0], uint16_t(s.msgs[0].size()));  // handling message 0: messages 1,2,3 are prefetched
  EXPECT_EQ(r.orders, (std::vector<uint64_t>{101, 101, 100, 100, 101, 101}));  // two prefetches per message (r1, r2)
  la.step(r, s.buf.get() + s.start[1], uint16_t(s.msgs[1].size()));  // one new frame (message 4)
  la.step(r, s.buf.get() + s.start[2], uint16_t(s.msgs[2].size()));  // message 5
  EXPECT_EQ(r.orders.size(), 10u);
  EXPECT_EQ(r.orders[6], 7u);  // message 4 is the X for ref 7
  EXPECT_EQ(r.orders[8], 8u);  // message 5 is the E for ref 8
  EXPECT_EQ(r.locates.size(), 5u);
  EXPECT_EQ(r.locates[0], 1u);
  EXPECT_EQ(r.locates[3], 2u);
}

TEST(Lookahead, ReplaceAlsoPrefetchesTheNewRef) {
  // trailing messages keep the replace clear of the end-of-buffer guard (the last 52 bytes are never prefetched)
  Stream s({tb::add(1, 1, 'B', 1, 1), tb::repl(1, 40, 41, 5, 9), tb::del(1, 5), tb::del(1, 6)});
  Recorder r;
  Lookahead la(s.end(), 1);
  la.step(r, s.buf.get() + s.start[0], uint16_t(s.msgs[0].size()));
  EXPECT_EQ(r.orders, (std::vector<uint64_t>{40, 41}));
}

TEST(Lookahead, NeverReadsPastTheEndOfTheBuffer) {
  // Depth far larger than the stream: the cursor must stop at the last message that lies wholly inside the buffer, and
  // the last messages are handled with nothing left to look at. Run under ASan (build-san) this is a real bounds check.
  std::vector<std::string> m;
  for (int i = 0; i < 20; ++i) m.push_back(tb::del(1, 1000 + i));
  m.push_back(tb::head('S', 0).ch('C').str());  // System Event, 12 bytes: the ref field at offset 11 would run 7 bytes past it
  Stream s(m);
  Recorder r;
  Lookahead la(s.end(), 64);
  for (size_t i = 0; i < m.size(); ++i) la.step(r, s.buf.get() + s.start[i], uint16_t(m[i].size()));
  // the short message at the very end is not prefetched: the guard wants 52 readable bytes after the cursor
  EXPECT_LE(r.orders.size(), 2 * (m.size() - 1));
  EXPECT_GT(r.orders.size(), 2u * 15);  // but the messages before it were
}

TEST(Lookahead, StopsAtAZeroLengthEndFrameAndAtAnImpossibleLength) {
  std::vector<std::string> m;
  for (int i = 0; i < 6; ++i) m.push_back(tb::add(1, 10 + i, 'B', 1, 1));
  Stream s(m, true);  // a zero-length end-of-session frame after them (and then nothing)
  // pad so the guard (52 bytes after the cursor) does not hide the zero frame: append filler after it
  std::string pad(100, 'x');
  std::unique_ptr<char[]> b(new char[s.size + pad.size()]);
  std::memcpy(b.get(), s.buf.get(), s.size);
  std::memcpy(b.get() + s.size, pad.data(), pad.size());
  Recorder r;
  Lookahead la(b.get() + s.size + pad.size(), 100);
  la.step(r, b.get() + s.start[0], uint16_t(m[0].size()));
  EXPECT_EQ(r.orders.size(), 2u * 5u) << "messages 1..5 only: the zero length ends the look-ahead";
  // an impossible length (65535) is never followed
  b[s.start[1] - 2] = char(0xff);
  b[s.start[1] - 1] = char(0xff);
  Recorder r2;
  Lookahead la2(b.get() + s.size + pad.size(), 100);
  la2.step(r2, b.get() + s.start[0], uint16_t(m[0].size()));
  EXPECT_EQ(r2.orders.size(), 0u);
}

TEST(Lookahead, DepthZeroDoesNothing) {
  Stream s({tb::add(1, 1, 'B', 1, 1), tb::del(1, 1)});
  Recorder r;
  Lookahead la(s.end(), 0);
  la.step(r, s.buf.get() + s.start[0], uint16_t(s.msgs[0].size()));
  EXPECT_TRUE(r.orders.empty());
}

TEST(Lookahead, ABookFedThroughItEndsUpIdenticalToOneFedWithout) {
  // 3000 random messages are overkill for equality; what matters is that prefetch_order / prefetch_levels do not change
  // state, including for a ref that is not in the table, a locate with no book and the empty-vector tail.
  using B = Books<>;
  B with(10, 16), without(10, 16);
  std::vector<std::string> m = {tb::dir(1, "AAA"), tb::state(1, "AAA", 'T'), tb::add(1, 1, 'B', 100, 50), tb::add(1, 2, 'S', 100, 60),
                                tb::add(9, 3, 'B', 5, 5), tb::exec(1, 1, 30), tb::repl(1, 2, 4, 70, 61), tb::del(1, 1),
                                tb::cancel(1, 4, 10), tb::del(1, 4)};
  Stream s(m);
  Lookahead la(s.end(), 8);
  for (size_t i = 0; i < m.size(); ++i) {
    const char* p = s.buf.get() + s.start[i];
    la.step(with, p, uint16_t(m[i].size()));
    dispatch(with, p, uint16_t(m[i].size()));
    dispatch(without, p, uint16_t(m[i].size()));
  }
  EXPECT_EQ(with.counters, without.counters);
  EXPECT_EQ(with.order_count(), without.order_count());
  EXPECT_EQ(with.map_stats().lookups, without.map_stats().lookups) << "prefetch must not touch the probe statistics";
  EXPECT_EQ(with.map_stats().probes, without.map_stats().probes);
}
