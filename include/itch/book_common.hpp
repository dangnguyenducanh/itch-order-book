#pragma once
// Pieces shared by the fast book (book.hpp) and the reference book (ref_book.hpp): the price level type, the
// validation counters, per-symbol bookkeeping, and the one function that turns an ITCH frame into book calls.
//
// Both books are driven by the same dispatch(), so a difference between them can only come from the book logic
// and never from decoding.
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "itch/messages.hpp"

namespace itch {

// One price level: total remaining shares of all live orders at `price` on one side. Price(4), integer.
struct Level {
  uint32_t price;
  uint32_t qty;
  bool operator==(const Level&) const = default;
};
static_assert(sizeof(Level) == 8);

// Validation counters (SPEC 3.2). None of them aborts the run: a bad message is counted and skipped, so one
// odd message cannot hide the rest of the day. Both books keep the same set; the differential check compares them.
struct Counters {
  uint64_t unknown_ref = 0;      // E C X D U for a ref that is not live
  uint64_t over_reduction = 0;   // E C X for more shares than remain (clamped to the remaining shares)
  uint64_t dup_add = 0;          // A F U adding a ref that is already live (the add is ignored)
  uint64_t zero_shares = 0;      // A F U with 0 shares (no order is created: a level has quantity > 0)
  uint64_t bad_side = 0;         // A F with a side other than B or S
  uint64_t bad_ref = 0;          // an add with the reserved ref 2^64-1 (it marks free slots in the order map)
  uint64_t unknown_locate = 0;   // an add for a stock locate with no Stock Directory message
  uint64_t locate_mismatch = 0;  // E C X D U whose header locate differs from the locate stored with the order
  uint64_t dup_directory = 0;    // a second R for a locate that already has a book
  uint64_t unknown_types = 0;    // frames whose type byte is not an ITCH 5.0 type (skipped)
  uint64_t length_mismatch = 0;  // frames whose length differs from the spec for their type (skipped)
  uint64_t locked = 0;           // book changes that left bid == ask while the stock state was T
  uint64_t crossed = 0;          // book changes that left bid > ask while the stock state was T
  bool operator==(const Counters&) const = default;
};

// Per-symbol order bookkeeping. Conservation (SPEC 3.2): every order that is created ends in exactly one way, so
//   created == ended_delete + ended_replace + ended_reduce + live
struct SymStats {
  uint64_t created = 0;             // A + F + U (the new order of a replace)
  uint64_t ended_delete = 0;        // removed by D
  uint64_t ended_replace = 0;       // removed because a U replaced it
  uint64_t ended_reduce = 0;        // removed because E C X took the last share
  uint64_t partial_reductions = 0;  // E C X that left shares > 0
  uint64_t peak_live = 0;           // most live orders at one time
  bool operator==(const SymStats&) const = default;
};

// ITCH frame -> book call. `B` is a book type with: directory, trading_state, add, reduce, remove, replace and a
// public `counters`. Types the book does not use (S, Y, L, V, W, K, J, h, P, Q, B, I, N, O) fall through.
// The length is checked against the spec table before any field is read: a short frame would be read past its end.
template <class B>
inline void dispatch(B& b, const char* p, uint16_t len) {
  const uint8_t t = static_cast<uint8_t>(p[0]);
  const size_t want = kSize[t];
  if (want == 0) {
    ++b.counters.unknown_types;
    return;
  }
  if (len != want) {
    ++b.counters.length_mismatch;
    return;
  }
  switch (t) {
    case 'A':
    case 'F': {  // F has every field of A at the same offsets
      const AddOrder m(p);
      b.add(m.locate(), m.ref(), m.side(), m.shares(), m.price());
      break;
    }
    case 'E':
    case 'C': {  // C reduces the order at its resting price: the execution price is not needed
      const OrderExecuted m(p);
      b.reduce(m.locate(), m.ref(), m.shares());
      break;
    }
    case 'X': {
      const OrderCancel m(p);
      b.reduce(m.locate(), m.ref(), m.shares());
      break;
    }
    case 'D': {
      const OrderDelete m(p);
      b.remove(m.locate(), m.ref());
      break;
    }
    case 'U': {
      const OrderReplace m(p);
      b.replace(m.locate(), m.ref(), m.new_ref(), m.shares(), m.price());
      break;
    }
    case 'R': {
      const StockDirectory m(p);
      b.directory(m.locate(), m.stock());
      break;
    }
    case 'H': {
      const StockTradingAction m(p);
      b.trading_state(m.locate(), m.trading_state());
      break;
    }
    default:
      break;
  }
}

}  // namespace itch
