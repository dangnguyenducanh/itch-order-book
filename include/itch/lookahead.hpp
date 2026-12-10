#pragma once
// Software prefetch of the order slot a few messages ahead of the one being handled (perf fix 1, PERF_LOG.md).
//
// Why: the callgrind profile showed that almost every Add Order (A, F, U) misses the last-level cache once, in the
// order map: the ref is hashed to a random slot of a 201 MB table (45% of all simulated LL read misses, on one line).
// The feed is a sequence we can read ahead of time: each frame starts with its own length, so hopping over the frames
// that follow the current one is cheap and sequential (the hardware prefetcher already streams the file). For each
// frame we hop over, the order ref (offset 11 in A F E C X D U, and the replacement ref at offset 19 in U) says which
// slot the handler will touch, so we ask the cache for it `depth` frames early. The handler then finds the line in L1/L2
// instead of waiting about 80 ns for DRAM. The same hop also prefetches the lines with the best levels of the stock's
// book (perf fix 2), found from the locate at offset 1.
//
// This is a replay trick: it needs the next few messages to be in memory already. A live feed handler sees only the
// messages of the packet it has received. The README says so next to the numbers.
//
// No branch on the message type: for the types that carry a ref the bytes at offset 11 ARE the ref; for the other types
// (about 1% of the day) they are some other bytes, the "slot" is a harmless random slot of the table (the hash is always
// below 2^bits, so the address is valid), and one wasted prefetch costs nothing. A branch on the type would mispredict:
// the type sequence is the least predictable thing in the file. For U the second prefetch is chosen with a select.
//
// The cursor persists between calls, so each call hops over about one new frame. Safety: a hop reads the 2-byte length
// at the cursor and the prefetch reads 19 bytes after it, always inside the file: the cursor stops kMaxMsg + 2 bytes
// before `end`, and at a zero length (end of session) or a length above 50 (the longest ITCH 5.0 message is 50 bytes;
// anything longer is garbage that the real parser will count as a bad frame).
#include <cstdint>

#include "itch/endian.hpp"

namespace itch {

class Lookahead {
 public:
  // levels = false switches the level-tail prefetch off, so the benchmark can measure the two fixes one at a time.
  Lookahead(const char* end, unsigned depth, bool levels = true) : end_(end), depth_(depth), levels_(levels) {}

  // Called with the message about to be handled, before it is handled.
  template <class B>
  void step(B& books, const char* p, uint16_t len) {
    if constexpr (requires { books.prefetch_order(uint64_t(0)); books.prefetch_levels(uint16_t(0)); }) {
      if (depth_ == 0) return;
      const char* const next = p + len;  // header of the frame after this one
      if (ahead_ == 0 || cur_ < next) {  // first call, or the cursor fell behind (after a skipped frame)
        cur_ = next;
        ahead_ = 0;
      } else {
        --ahead_;  // this message was one of the frames the cursor had already passed
      }
      while (ahead_ < depth_ && cur_ + kMaxMsg + 2 <= end_) {
        const uint16_t n = be16(cur_);
        if (n == 0 || n > kMaxMsg) break;
        const char* const m = cur_ + 2;
        const uint64_t r1 = be64(m + 11);
        const uint64_t r2 = m[0] == 'U' ? be64(m + 19) : r1;
        books.prefetch_order(r1);
        books.prefetch_order(r2);
        if (levels_) books.prefetch_levels(be16(m + 1));  // locate is at offset 1 in every message that has one
        cur_ += 2 + n;
        ++ahead_;
      }
    }
  }

 private:
  static constexpr uint16_t kMaxMsg = 50;
  const char* end_;
  unsigned depth_;
  bool levels_;
  const char* cur_ = nullptr;
  unsigned ahead_ = 0;
};

}  // namespace itch
