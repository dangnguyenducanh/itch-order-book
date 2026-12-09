#pragma once
// Full-state comparison of two books with the read interface of Books / RefBooks (differential testing).
//
// "Equal" means: the same validation counters, and for every stock the same existence, trading state, live order
// count, per-stock bookkeeping, and the same levels at full depth on both sides; and the same set of live orders
// with the same remaining shares, price, side and locate. A bug that only shows up in one level or one order of
// one stock out of 8,700 still makes this fail.
#include <cstdint>
#include <string>
#include <vector>

#include "itch/book_common.hpp"
#include "itch/order_map.hpp"

namespace itch {

// Compare one stock. Returns "" when equal, else a short description of the first difference.
template <class A, class B>
std::string diff_stock(const A& a, const B& b, uint16_t locate, std::vector<Level>& sa, std::vector<Level>& sb) {
  const std::string loc = " (locate " + std::to_string(locate) + ")";
  if (a.active(locate) != b.active(locate)) return "active differs" + loc;
  if (!a.active(locate)) return "";
  if (a.state(locate) != b.state(locate)) return "trading state differs" + loc;
  if (a.live(locate) != b.live(locate)) return "live orders differ" + loc;
  if (!(a.sym_stats(locate) == b.sym_stats(locate))) return "per-stock bookkeeping differs" + loc;
  for (char side : {'B', 'S'}) {
    a.levels(locate, side, sa);
    b.levels(locate, side, sb);
    if (sa != sb) return std::string("levels differ on side ") + side + loc;
  }
  return "";
}

template <class A, class B>
std::string diff_books(const A& a, const B& b) {
  if (!(a.counters == b.counters)) return "validation counters differ";
  if (a.order_count() != b.order_count()) return "live order counts differ";
  std::vector<Level> sa, sb;
  for (uint32_t l = 0; l < 65536; ++l) {
    std::string d = diff_stock(a, b, static_cast<uint16_t>(l), sa, sb);
    if (!d.empty()) return d;
  }
  // Same sizes, so it is enough that every order of `a` exists identically in `b`.
  std::string bad;
  a.for_each_order([&](const Order& o) {
    if (!bad.empty()) return;
    Order other{};
    if (!b.find_order(o.ref, other) || other.price != o.price || other.shares != o.shares ||
        other.locate != o.locate || other.side != o.side)
      bad = "order " + std::to_string(o.ref) + " differs";
  });
  return bad;
}

}  // namespace itch
