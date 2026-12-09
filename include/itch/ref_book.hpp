#pragma once
// The reference book: the same semantics as book.hpp, written the obvious way with standard containers.
//
// It exists for two jobs and is never on the fast path:
//   1. Test oracle. The differential tests and `itch_book --diff` run both books on the same messages and require
//      identical state. Two implementations that share no data structure code make a common bug unlikely.
//   2. Baseline row V2 of the benchmark matrix: what a straightforward book costs.
// It is deliberately written without sharing logic with book.hpp: orders in a hash map, each side's levels in an
// ordered tree keyed by price, quantities in 64 bits (so a 32-bit overflow in the fast book would show up).
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "itch/book_common.hpp"
#include "itch/order_map.hpp"  // the Order record

namespace itch {

class RefBooks {
 public:
  Counters counters;

  void directory(uint16_t locate, std::string_view stock) {
    Book& b = books_[locate];
    if (b.active) {
      ++counters.dup_directory;
      return;
    }
    b.active = true;
    std::memcpy(b.stock, stock.data(), 8);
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

  void reduce(uint16_t locate, uint64_t ref, uint32_t shares) {
    auto it = orders_.find(ref);
    if (it == orders_.end()) {
      ++counters.unknown_ref;
      return;
    }
    Order& o = it->second;
    if (o.locate != locate) ++counters.locate_mismatch;
    Book& b = books_[o.locate];
    if (shares > o.shares) {
      ++counters.over_reduction;
      shares = o.shares;
    }
    take(b, o.side, o.price, shares);
    o.shares -= shares;
    if (o.shares == 0) {
      orders_.erase(it);
      --b.live;
      ++b.st.ended_reduce;
    } else {
      ++b.st.partial_reductions;
    }
    check_cross(b);
  }

  void remove(uint16_t locate, uint64_t ref) {
    auto it = orders_.find(ref);
    if (it == orders_.end()) {
      ++counters.unknown_ref;
      return;
    }
    const Order o = it->second;
    if (o.locate != locate) ++counters.locate_mismatch;
    Book& b = books_[o.locate];
    take(b, o.side, o.price, o.shares);
    orders_.erase(it);
    --b.live;
    ++b.st.ended_delete;
    check_cross(b);
  }

  void replace(uint16_t locate, uint64_t ref, uint64_t new_ref, uint32_t shares, uint32_t price) {
    auto it = orders_.find(ref);
    if (it == orders_.end()) {
      ++counters.unknown_ref;
      return;
    }
    const Order o = it->second;
    if (o.locate != locate) ++counters.locate_mismatch;
    Book& b = books_[o.locate];
    take(b, o.side, o.price, o.shares);
    orders_.erase(it);
    --b.live;
    ++b.st.ended_replace;
    add_order(b, o.locate, new_ref, static_cast<char>(o.side), shares, price);
  }

  // ---- read access, same interface as Books ---------------------------------------------------------------

  bool active(uint16_t locate) const { return get(locate).active; }
  std::string_view stock(uint16_t locate) const { return {get(locate).stock, 8}; }
  char state(uint16_t locate) const { return get(locate).state; }
  uint64_t live(uint16_t locate) const { return get(locate).live; }
  const SymStats& sym_stats(uint16_t locate) const { return get(locate).st; }
  size_t order_count() const { return orders_.size(); }

  void levels(uint16_t locate, char side, std::vector<Level>& out) const {
    out.clear();
    const Book& b = get(locate);
    if (side == 'B') {
      for (const auto& [p, q] : b.bid) out.push_back(Level{p, static_cast<uint32_t>(q)});
    } else {
      for (const auto& [p, q] : b.ask) out.push_back(Level{p, static_cast<uint32_t>(q)});
    }
  }
  bool best(uint16_t locate, char side, Level& out) const {
    const Book& b = get(locate);
    if (side == 'B') {
      if (b.bid.empty()) return false;
      out = Level{b.bid.begin()->first, static_cast<uint32_t>(b.bid.begin()->second)};
    } else {
      if (b.ask.empty()) return false;
      out = Level{b.ask.begin()->first, static_cast<uint32_t>(b.ask.begin()->second)};
    }
    return true;
  }
  bool find_order(uint64_t ref, Order& out) const {
    auto it = orders_.find(ref);
    if (it == orders_.end()) return false;
    out = it->second;
    return true;
  }
  template <class F>
  void for_each_order(F&& f) const {
    for (const auto& kv : orders_) f(kv.second);
  }

 private:
  struct Book {
    std::map<uint32_t, uint64_t, std::greater<>> bid;  // best (highest) bid first
    std::map<uint32_t, uint64_t> ask;                   // best (lowest) ask first
    SymStats st;
    uint64_t live = 0;
    char stock[8] = {};
    char state = 0;
    bool active = false;
  };

  const Book& get(uint16_t locate) const {
    static const Book empty;
    auto it = books_.find(locate);
    return it == books_.end() ? empty : it->second;
  }

  void add_order(Book& b, uint16_t locate, uint64_t ref, char side, uint32_t shares, uint32_t price) {
    if (side != 'B' && side != 'S') {
      ++counters.bad_side;
      return;
    }
    if (shares == 0) {
      ++counters.zero_shares;
      return;
    }
    if (ref == kEmptyRef) {
      ++counters.bad_ref;
      return;
    }
    if (!orders_.emplace(ref, Order{ref, price, shares, locate, static_cast<uint8_t>(side)}).second) {
      ++counters.dup_add;
      return;
    }
    if (side == 'B') b.bid[price] += shares;
    else b.ask[price] += shares;
    ++b.live;
    ++b.st.created;
    if (b.live > b.st.peak_live) b.st.peak_live = b.live;
    check_cross(b);
  }

  // Remove `shares` from the level at `price`; a level at zero is erased.
  template <class M>
  static void take_level(M& m, uint32_t price, uint32_t shares) {
    auto it = m.find(price);
    it->second -= shares;
    if (it->second == 0) m.erase(it);
  }
  void take(Book& b, uint8_t side, uint32_t price, uint32_t shares) {
    if (side == 'B') take_level(b.bid, price, shares);
    else take_level(b.ask, price, shares);
  }

  void check_cross(const Book& b) {
    if (b.state == 'T' && !b.bid.empty() && !b.ask.empty()) {
      const uint32_t bb = b.bid.begin()->first, aa = b.ask.begin()->first;
      if (bb == aa) ++counters.locked;
      else if (bb > aa) ++counters.crossed;
    }
  }

  std::unordered_map<uint64_t, Order> orders_;
  std::unordered_map<uint16_t, Book> books_;  // only stocks that got an R or an H
};

}  // namespace itch
