#pragma once
// The fast order book: every stock at once, full depth, no allocation after the Stock Directory messages.
//
// Data structures and why (SPEC 3.3):
//   * Orders: OrderMap (order_map.hpp), open addressing, order stored inline in the slot.
//   * Price levels: per stock and side, one contiguous vector of Level{price, qty} sorted worst to best, so the
//     best price is the LAST element. Most adds, cancels and executions land within a few ticks of the touch.
//     Scanning from the back finds them after a few compares, and inserting or erasing near the back shifts only
//     the few levels behind it. Contiguous 8-byte levels fill cache lines. Reading the best price is back().
//   * Books: one array indexed by stock locate. Locates are dense integers that start at 1 (ITCH, Architecture),
//     so there is no hash lookup by symbol name on the hot path.
//   * Allocation: level vectors reserve their capacity when the stock's R message arrives. After that an insert
//     only moves elements inside that capacity. A run that outgrows a reserve is not wrong, but it allocates, so
//     it is counted (internal.level_realloc) and the allocation counter in alloc_counter.cpp sees it too.
//
// Semantics (SPEC 3.2): remaining shares of an order = added - executed - cancelled. E and C reduce the order at
// its resting price. U removes the old order and adds a replacement with the OLD order's side and locate (the message
// carries neither). A level exists if and only if its quantity is above zero.
//
// Template parameters: Scan = how a price is found in a level vector (ablation V5 swaps it); kStats = per-stock
// bookkeeping, probe statistics and the locked/crossed check (a benchmark build can switch them off).
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "itch/book_common.hpp"
#include "itch/order_map.hpp"
#include "itch/timing.hpp"

namespace itch {

// Level search used by the fast book: scan from the back (the best price) towards the worst.
struct LinearScan {
  // `v` is sorted worst..best. Returns the index i such that every level in [i, n) is strictly better than `price`
  // and v[i-1] (if any) is not. So v[i-1].price == price means "found", otherwise `price` belongs at index i.
  template <bool kBid>
  static size_t lower(const Level* v, size_t n, uint32_t price) {
    size_t i = n;
    while (i > 0 && (kBid ? v[i - 1].price > price : v[i - 1].price < price)) --i;
    return i;
  }
};

// Ablation V5: binary search over the same sorted vector. O(log n) compares however far the price is from the
// touch, but a mispredicted branch per step, and it ignores that most prices sit within a few levels of the best.
struct BinarySearch {
  template <bool kBid>
  static size_t lower(const Level* v, size_t n, uint32_t price) {
    size_t lo = 0, hi = n;  // invariant: levels before lo are not better than `price`, levels from hi on are
    while (lo < hi) {
      const size_t mid = lo + (hi - lo) / 2;
      const bool better = kBid ? v[mid].price > price : v[mid].price < price;
      if (better) hi = mid;
      else lo = mid + 1;
    }
    return lo;
  }
};

// Failed attempt 1 (PERF_LOG.md): count the last 8 levels at once, then binary search only if all 8 are better than the price.
// It measured no faster than LinearScan (slower before the prefetch, equal after), so LinearScan stays the default. The
// text below is why it looked right on the callgrind profile.
//
// Why: the callgrind profile put the LinearScan loop at 15% of all instructions, 37% of the mispredicted conditional
// branches and 21% of the L1 data misses. The distance from the touch has a long tail (44% of scans stop at the
// touch, 80% within 6 levels, 7% go past 15 and vectors of 32-127 levels are common), and a loop whose exit depends on
// the data mispredicts about once per scan. Here the first 8 levels (64 bytes = one cache line when aligned) are all
// compared with no branch on the data: because the vector is sorted, the number of "better" levels among them IS the
// distance from the touch. Only a distance of 8 or more (about 15% of scans) takes the binary search, whose
// branches are written as selects so that it does not mispredict either.
struct BlockScan {
  static constexpr size_t kBlock = 8;
  template <bool kBid>
  static bool better(const Level& l, uint32_t price) {
    return kBid ? l.price > price : l.price < price;
  }
  template <bool kBid>
  static size_t lower(const Level* v, size_t n, uint32_t price) {
    if (n < kBlock) return LinearScan::lower<kBid>(v, n, price);  // a short vector: the plain loop is as good
    size_t closer = 0;
    for (size_t k = 1; k <= kBlock; ++k) closer += better<kBid>(v[n - k], price);  // unrolled, no branch on the data
    if (closer < kBlock) return n - closer;
    // All 8 last levels are better, so the answer is in [0, n-8]. Find the first better level in [0, n-8).
    size_t lo = 0, len = n - kBlock;
    while (len > 0) {
      const size_t half = len >> 1;
      const bool not_better = !better<kBid>(v[lo + half], price);
      lo += not_better ? half + 1 : 0;
      len = not_better ? len - half - 1 : half;
    }
    return lo;
  }
};

template <class Scan = LinearScan, bool kStats = true, class Map = OrderMap<kStats>>
class Books {
 public:
  static constexpr size_t kLocates = size_t(1) << 16;  // locate is a 16-bit field

  // Checks of the book's own invariants. All should stay 0; the differential test fails if one is not.
  struct Internal {
    uint64_t level_inconsistent = 0;  // an order's level was missing or too small (never expected)
    uint64_t level_overflow = 0;      // a level quantity above 2^32-1 (Level.qty is 32 bit)
    uint64_t level_realloc = 0;       // a level vector outgrew its reserve, i.e. it allocated
  };
  struct Totals {
    uint64_t live = 0, peak_live = 0, max_ref = 0;
    uint32_t max_levels = 0;  // most levels on one side of one stock
  };

  // map_bits: the order map has 2^map_bits slots. level_reserve: levels reserved per side per stock.
  // huge_pages: see OrderMap.
  Books(unsigned map_bits, size_t level_reserve, bool huge_pages = false)
      : reserve_(level_reserve), map_(map_bits, huge_pages), books_(kLocates) {}

  Counters counters;
  Internal internal;
  Totals totals;

  // ---- handlers called by dispatch() ----------------------------------------------------------------------

  // R: the stock exists from now on. This is the only place that allocates (the reserve calls).
  void directory(uint16_t locate, std::string_view stock) {
    Book& b = books_[locate];
    if (b.active) {
      ++counters.dup_directory;
      return;
    }
    b.active = true;
    std::memcpy(b.stock, stock.data(), 8);
    b.bid.reserve(reserve_);
    b.ask.reserve(reserve_);
  }

  // Software prefetch (perf fix 1): the caller knows a few messages ahead which order ref a message will touch.
  void prefetch_order(uint64_t ref) const { map_.prefetch(ref); }

  // Same idea for the price levels: the lines that hold the best (last) levels of both sides of the stock's book.
  // Both sides, because for E C X D U the message does not say which side the order is on. A hint only.
  void prefetch_levels(uint16_t locate) const {
    const Book& b = books_[locate];
    __builtin_prefetch(b.bid.data() + b.bid.size() - 1);
    __builtin_prefetch(b.ask.data() + b.ask.size() - 1);
  }

  void trading_state(uint16_t locate, char state) { books_[locate].state = state; }

  void add(uint16_t locate, uint64_t ref, char side, uint32_t shares, uint32_t price) {
    Book& b = books_[locate];
    if (!b.active) {
      ++counters.unknown_locate;
      return;
    }
    add_order(b, locate, ref, side, shares, price);
  }

  // E, C and X: take `shares` off the order. When none remain the order and its slot are gone.
  void reduce(uint16_t locate, uint64_t ref, uint32_t shares) {
    auto* o = map_find(ref);
    if (!o) {
      ++counters.unknown_ref;
      return;
    }
    if (o->locate != locate) ++counters.locate_mismatch;
    Book& b = books_[o->locate];
    if (shares > o->shares) {
      ++counters.over_reduction;
      shares = o->shares;  // clamp: an order cannot go below zero
    }
    take_from_level(b, o->side, o->price, shares);
    o->shares -= shares;
    if (o->shares == 0) {
      map_erase(o);
      end_order(b);
      if constexpr (kStats) ++b.st.ended_reduce;
    } else if constexpr (kStats) {
      ++b.st.partial_reductions;
    }
    after_change(b);
  }

  void remove(uint16_t locate, uint64_t ref) {
    auto* o = map_find(ref);
    if (!o) {
      ++counters.unknown_ref;
      return;
    }
    if (o->locate != locate) ++counters.locate_mismatch;
    Book& b = books_[o->locate];
    take_from_level(b, o->side, o->price, o->shares);
    map_erase(o);
    end_order(b);
    if constexpr (kStats) ++b.st.ended_delete;
    after_change(b);
  }

  // U: the old order disappears completely, then an order with the replacement ref, size and price takes its place.
  // Erase first, so a replace that reuses the same ref number also works.
  void replace(uint16_t locate, uint64_t ref, uint64_t new_ref, uint32_t shares, uint32_t price) {
    auto* o = map_find(ref);
    if (!o) {
      ++counters.unknown_ref;
      return;
    }
    if (o->locate != locate) ++counters.locate_mismatch;
    const uint16_t loc = o->locate;
    const char side = static_cast<char>(o->side);
    Book& b = books_[loc];
    take_from_level(b, side, o->price, o->shares);
    map_erase(o);
    end_order(b);
    if constexpr (kStats) ++b.st.ended_replace;
    add_order(b, loc, new_ref, side, shares, price);
  }

  // ---- read access (tests, comparison, the CLI) -----------------------------------------------------------

  bool active(uint16_t locate) const { return books_[locate].active; }
  std::string_view stock(uint16_t locate) const { return {books_[locate].stock, 8}; }
  char state(uint16_t locate) const { return books_[locate].state; }
  uint64_t live(uint16_t locate) const { return books_[locate].live; }
  const SymStats& sym_stats(uint16_t locate) const { return books_[locate].st; }
  size_t order_count() const { return map_.size(); }
  const MapStats& map_stats() const { return map_.stats(); }
  size_t map_capacity() const { return map_.capacity(); }

  // Levels of one side, best first (the same order as the reference book).
  void levels(uint16_t locate, char side, std::vector<Level>& out) const {
    const Book& b = books_[locate];
    const std::vector<Level>& v = side == 'B' ? b.bid : b.ask;
    out.assign(v.rbegin(), v.rend());
  }
  bool best(uint16_t locate, char side, Level& out) const {
    const Book& b = books_[locate];
    const std::vector<Level>& v = side == 'B' ? b.bid : b.ask;
    if (v.empty()) return false;
    out = v.back();
    return true;
  }
  bool find_order(uint64_t ref, Order& out) const {
    const auto* o = map_.find(ref);
    if (!o) return false;
    out = Order{ref, o->price, o->shares, o->locate, o->side};  // the flat map keeps no ref inside the entry
    return true;
  }
  template <class F>
  void for_each_order(F&& f) const {
    map_.for_each(f);
  }

 private:
  struct Book {
    std::vector<Level> bid;  // ascending price: best (highest) bid last
    std::vector<Level> ask;  // descending price: best (lowest) ask last
    SymStats st;
    uint64_t live = 0;
    char stock[8] = {};
    char state = 0;  // last trading state from H; 0 until one arrives
    bool active = false;
  };

  void add_order(Book& b, uint16_t locate, uint64_t ref, char side, uint32_t shares, uint32_t price) {
    if (side != 'B' && side != 'S') {
      ++counters.bad_side;
      return;
    }
    if (shares == 0) {
      ++counters.zero_shares;
      return;
    }
    switch (map_insert(Order{ref, price, shares, locate, static_cast<uint8_t>(side)})) {
      case Insert::kOk:
        break;
      case Insert::kDuplicate:
        ++counters.dup_add;
        return;
      case Insert::kBadRef:
        ++counters.bad_ref;
        return;
      case Insert::kFull:
        // Past load factor 0.5 the table would slow down and the run is no longer a fair measurement: stop.
        throw std::runtime_error("order map full: raise the map size (--map-bits)");
    }
    ITCH_SEC_BEGIN(2);
    if (side == 'B') level_add<true>(b.bid, price, shares);
    else level_add<false>(b.ask, price, shares);
    ITCH_SEC_END(2);
    ++b.live;
    if constexpr (kStats) {
      ++b.st.created;
      if (b.live > b.st.peak_live) b.st.peak_live = b.live;
      if (++totals.live > totals.peak_live) totals.peak_live = totals.live;
      if (ref > totals.max_ref) totals.max_ref = ref;
    }
    after_change(b);
  }

  void end_order(Book& b) {
    --b.live;
    if constexpr (kStats) --totals.live;
  }

  // A level changed. Count it if the touch is now locked or crossed while the stock is in state T (trading).
  void after_change(const Book& b) {
    if constexpr (kStats) {
      if (b.state == 'T' && !b.bid.empty() && !b.ask.empty()) {
        const uint32_t bb = b.bid.back().price, aa = b.ask.back().price;
        if (bb == aa) ++counters.locked;
        else if (bb > aa) ++counters.crossed;
      }
    }
  }

  template <bool kBid>
  void level_add(std::vector<Level>& v, uint32_t price, uint32_t shares) {
    const size_t i = Scan::template lower<kBid>(v.data(), v.size(), price);
    if (i > 0 && v[i - 1].price == price) {
      uint32_t& q = v[i - 1].qty;
      if constexpr (kStats) {
        if (__builtin_add_overflow(q, shares, &q)) {
          ++internal.level_overflow;
          q = UINT32_MAX;
        }
      } else {
        q += shares;
      }
      return;
    }
    if (v.size() == v.capacity()) ++internal.level_realloc;  // the insert below allocates
    v.insert(v.begin() + static_cast<ptrdiff_t>(i), Level{price, shares});
    if constexpr (kStats) {
      if (v.size() > totals.max_levels) totals.max_levels = static_cast<uint32_t>(v.size());
    }
  }

  template <bool kBid>
  void level_sub(std::vector<Level>& v, uint32_t price, uint32_t shares) {
    const size_t i = Scan::template lower<kBid>(v.data(), v.size(), price);
    if (i == 0 || v[i - 1].price != price) {
      ++internal.level_inconsistent;
      return;
    }
    Level& l = v[i - 1];
    if (l.qty <= shares) {
      if (l.qty < shares) ++internal.level_inconsistent;
      v.erase(v.begin() + static_cast<ptrdiff_t>(i - 1));  // quantity zero: the level ceases to exist
    } else {
      l.qty -= shares;
    }
  }

  void take_from_level(Book& b, uint8_t side, uint32_t price, uint32_t shares) {
    ITCH_SEC_BEGIN(2);
    if (side == 'B') level_sub<true>(b.bid, price, shares);
    else level_sub<false>(b.ask, price, shares);
    ITCH_SEC_END(2);
  }

  // Order map calls, wrapped only so the profile build (-DITCH_SECTIONS) can time them as section 1.
  auto* map_find(uint64_t ref) {
    ITCH_SEC_BEGIN(1);
    auto* o = map_.find(ref);
    ITCH_SEC_END(1);
    return o;
  }
  Insert map_insert(const Order& o) {
    ITCH_SEC_BEGIN(1);
    const Insert r = map_.insert(o);
    ITCH_SEC_END(1);
    return r;
  }
  template <class Slot>
  void map_erase(Slot* o) {
    ITCH_SEC_BEGIN(1);
    map_.erase(o);
    ITCH_SEC_END(1);
  }

  size_t reserve_;
  Map map_;
  std::vector<Book> books_;
};

}  // namespace itch
