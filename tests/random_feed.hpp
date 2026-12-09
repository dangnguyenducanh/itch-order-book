#pragma once
// Random but self-consistent ITCH message generator for the differential and allocation tests.
//
// The generator keeps its own model of which orders are live (ref, stock, side, remaining shares), so every
// message it emits is valid at that moment: executions never exceed the remaining shares, deletes name live refs,
// a replace names a live ref. Optionally it mixes in "noise" operations that a real feed should not contain but a
// book must survive (unknown refs, over-execution, zero-share and duplicate adds); those leave the model unchanged
// or follow the documented clamp rule.
//
// Prices are drawn near a per-stock mid so that levels collect several orders, and bids and asks overlap now and
// then, which exercises the locked/crossed counters.
#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include "builders.hpp"

namespace tb {

struct FeedStats {
  uint64_t adds = 0, execs = 0, execs_price = 0, cancels = 0, deletes = 0, replaces = 0, noise = 0;
};

class RandomFeed {
 public:
  // stocks: locates 1..stocks. noise_percent: share of operations that are invalid or odd (0 = all valid).
  RandomFeed(uint64_t seed, uint16_t stocks, unsigned noise_percent = 0)
      : rng_(seed), stocks_(stocks), noise_(noise_percent) {}

  // The messages that open the day: one R and one H (state T) per stock.
  std::vector<std::string> opening() const {
    std::vector<std::string> v;
    for (uint16_t l = 1; l <= stocks_; ++l) {
      v.push_back(dir(l, "S" + std::to_string(l)));
      v.push_back(state(l, "S" + std::to_string(l), 'T'));
    }
    return v;
  }

  // Next message. `locate` receives the stock it touches.
  std::string next(uint16_t& locate) {
    FeedStats& s = stats;
    if (noise_ && rng_() % 100 < noise_) {
      ++s.noise;
      return noisy(locate);
    }
    // Keep the live set bounded: past 4000 orders only removals are generated.
    unsigned r = unsigned(rng_() % 100);
    if (live_.size() > 4000) r = 40 + r % 45;
    if (live_.empty() || r < 35) return add_msg(locate);
    const size_t i = size_t(rng_() % live_.size());
    Live& o = live_[i];
    locate = o.loc;
    if (r < 50) {  // E
      ++s.execs;
      return reduce_msg(i, 'E');
    }
    if (r < 55) {  // C
      ++s.execs_price;
      return reduce_msg(i, 'C');
    }
    if (r < 62) {  // X
      ++s.cancels;
      return reduce_msg(i, 'X');
    }
    if (r < 75) {  // D
      ++s.deletes;
      const uint64_t ref = o.ref;
      drop(i);
      return del(locate, ref);
    }
    ++s.replaces;  // U
    const uint64_t old_ref = o.ref, new_ref = next_ref_++;
    const uint32_t shares = uint32_t(rng_() % 500 + 1), price = price_for(o.loc, o.side);
    const uint16_t loc = o.loc;
    const char side = o.side;
    drop(i);
    live_.push_back({new_ref, loc, side, shares});
    return repl(loc, old_ref, new_ref, shares, price);
  }

  size_t live_orders() const { return live_.size(); }
  FeedStats stats;

 private:
  struct Live {
    uint64_t ref;
    uint16_t loc;
    char side;
    uint32_t shares;
  };

  uint32_t price_for(uint16_t loc, char side) {
    const uint32_t mid = 1000000 + uint32_t(loc) * 10000;
    // Bids mostly below the mid, asks mostly above; the -1 and +1 overlap makes a locked/crossed touch possible.
    const int k = int(rng_() % 42) - 1;
    return side == 'B' ? mid - uint32_t(100 * k) : mid + uint32_t(100 * k);
  }

  std::string add_msg(uint16_t& locate) {
    ++stats.adds;
    locate = uint16_t(rng_() % stocks_ + 1);
    const char side = (rng_() & 1) ? 'B' : 'S';
    const uint32_t shares = uint32_t(rng_() % 1000 + 1), price = price_for(locate, side);
    const uint64_t ref = next_ref_++;
    live_.push_back({ref, locate, side, shares});
    return (rng_() % 8 == 0) ? addf(locate, ref, side, shares, price) : add(locate, ref, side, shares, price);
  }

  // E, C or X on live order i: random part of the remaining shares, sometimes all of them.
  std::string reduce_msg(size_t i, char kind) {
    Live& o = live_[i];
    const bool all = rng_() % 3 == 0;
    const uint32_t sh = all ? o.shares : uint32_t(rng_() % o.shares + 1);
    const uint64_t ref = o.ref;
    const uint16_t loc = o.loc;
    const uint32_t exec_price = 900000 + uint32_t(rng_() % 200000);  // unrelated to the resting price
    o.shares -= sh;
    if (o.shares == 0) drop(i);
    if (kind == 'E') return exec(loc, ref, sh);
    if (kind == 'C') return execp(loc, ref, sh, exec_price);
    return cancel(loc, ref, sh);
  }

  std::string noisy(uint16_t& locate) {
    locate = uint16_t(rng_() % stocks_ + 1);
    const uint64_t unknown = 900000000000ull + rng_() % 1000;  // never allocated by next_ref_
    switch (rng_() % 8) {
      case 0: return exec(locate, unknown, 5);
      case 1: return cancel(locate, unknown, 5);
      case 2: return del(locate, unknown);
      case 3: return repl(locate, unknown, next_ref_++, 5, 1000000);
      case 4: return add(locate, next_ref_++, 'B', 0, 1000000);  // zero shares
      case 5: {                                                  // add with a ref that is already live
        if (live_.empty()) return add(locate, next_ref_++, 'S', 0, 1000000);
        const Live& o = live_[size_t(rng_() % live_.size())];
        locate = o.loc;
        return add(o.loc, o.ref, o.side, 10, 1000000);
      }
      case 6: {  // over-execution: more shares than remain, so the order ends (clamp rule)
        if (live_.empty()) return exec(locate, unknown, 5);
        const size_t i = size_t(rng_() % live_.size());
        const Live o = live_[i];
        locate = o.loc;
        drop(i);
        return exec(o.loc, o.ref, o.shares + 1 + uint32_t(rng_() % 50));
      }
      default: {  // header locate that disagrees with the order's stock
        if (live_.empty() || stocks_ < 2) return exec(locate, unknown, 5);
        Live& o = live_[size_t(rng_() % live_.size())];
        locate = o.loc;
        const uint16_t wrong = o.loc == stocks_ ? 1 : uint16_t(o.loc + 1);
        const uint32_t sh = 1;
        if (o.shares == 1) {
          const uint64_t ref = o.ref;
          drop(size_t(&o - live_.data()));
          return exec(wrong, ref, sh);
        }
        o.shares -= sh;
        return exec(wrong, o.ref, sh);
      }
    }
  }

  void drop(size_t i) {  // swap-remove
    live_[i] = live_.back();
    live_.pop_back();
  }

  std::mt19937_64 rng_;
  uint16_t stocks_;
  unsigned noise_;
  uint64_t next_ref_ = 1000;
  std::vector<Live> live_;
};

}  // namespace tb
