#pragma once
// Order index: reference number -> resting order, as an open-addressing hash table.
//
// Why a hash table with the order stored inline in the slot (not a pointer to a pool):
//   * one cache miss per lookup instead of two (slot, then pool entry);
//   * no per-order allocation: the table is allocated once, before the first message.
// Why open addressing with linear probing: the next slot is the next 24 bytes, so a probe sequence walks
// forward through memory and the hardware prefetcher helps. Chaining would add a pointer chase per probe.
// Why backward-shift removal and no tombstones (Knuth, TAOCP vol. 3, section 6.4, Algorithm R): the day has about
// 158M deletes. Tombstones would pile up and lengthen every later probe; shifting keeps the table exactly as if the
// deleted key had never been inserted.
// Why not a flat array indexed by ref: the largest ref in the day is 329M, so it needs 4-5 GB. See SPEC V6.
//
// Hash: Fibonacci hashing (Knuth, TAOCP vol. 3, section 6.4): h = (ref * 2^64/phi) >> (64 - bits). Refs are mostly
// consecutive integers, which the multiplication spreads evenly over the table; the high bits are the best mixed.
#include <cstddef>
#include <cstdint>
#include <vector>

namespace itch {

// One resting order. 24 bytes with padding. `ref == kEmptyRef` marks a free slot, so no separate flag byte.
struct Order {
  uint64_t ref;
  uint32_t price;   // Price(4): four implied decimals
  uint32_t shares;  // remaining displayed shares
  uint16_t locate;  // stock locate = the book this order lives in
  uint8_t side;     // 'B' or 'S'
};
static_assert(sizeof(Order) == 24);

inline constexpr uint64_t kEmptyRef = ~uint64_t(0);

struct MapStats {
  uint64_t lookups = 0;       // find() and insert() calls
  uint64_t probes = 0;        // slots examined by them, 1 per lookup if the first slot answers
  uint64_t max_probe = 0;     // longest probe sequence
  uint64_t peak_size = 0;     // most live orders at one time
};

enum class Insert { kOk, kDuplicate, kFull, kBadRef };

template <bool kStats = true>
class OrderMap {
 public:
  // 2^bits slots. The table refuses to hold more than half of them (load factor 0.5): linear probing slows down
  // quickly past that, and a fixed table never rehashes (a rehash would allocate on the hot path).
  explicit OrderMap(unsigned bits)
      : mask_((size_t(1) << bits) - 1),
        shift_(64 - bits),
        max_size_((size_t(1) << bits) / 2),
        slots_(size_t(1) << bits, Order{kEmptyRef, 0, 0, 0, 0}) {}

  size_t size() const { return size_; }
  size_t capacity() const { return slots_.size(); }
  size_t max_size() const { return max_size_; }
  const MapStats& stats() const { return stats_; }

  // Ideal slot of a key. Public so tests can build colliding keys and keys that wrap around the table end.
  size_t index_of(uint64_t ref) const { return size_t((ref * 0x9E3779B97F4A7C15ull) >> shift_); }

  // Pointer to the order, or nullptr. The pointer stays valid until the next insert or erase.
  Order* find(uint64_t ref) {
    size_t i = index_of(ref);
    uint64_t n = 1;
    // Test "empty" first: then a lookup of kEmptyRef itself ends at the first free slot instead of matching it.
    for (;; i = (i + 1) & mask_, ++n) {
      const uint64_t r = slots_[i].ref;
      if (r == kEmptyRef) break;
      if (r == ref) {
        note(n);
        return &slots_[i];
      }
    }
    note(n);
    return nullptr;
  }
  const Order* find(uint64_t ref) const { return const_cast<OrderMap*>(this)->find(ref); }

  Insert insert(const Order& o) {
    if (o.ref == kEmptyRef) return Insert::kBadRef;
    if (size_ >= max_size_) return Insert::kFull;
    size_t i = index_of(o.ref);
    uint64_t n = 1;
    for (;; i = (i + 1) & mask_, ++n) {
      const uint64_t r = slots_[i].ref;
      if (r == kEmptyRef) break;
      if (r == o.ref) {
        note(n);
        return Insert::kDuplicate;
      }
    }
    note(n);
    slots_[i] = o;
    ++size_;
    if constexpr (kStats) {
      if (size_ > stats_.peak_size) stats_.peak_size = size_;
    }
    return Insert::kOk;
  }

  // Removes the order that `slot` points into (a pointer from find()).
  void erase(Order* slot) {
    size_t i = size_t(slot - slots_.data());
    size_t j = i;
    // Walk forward over the run of occupied slots after the hole. An entry may move into the hole only if its
    // ideal slot k is NOT in the cyclic interval (i, j]: otherwise moving it before its ideal slot would make it
    // unreachable by a lookup that starts at k.
    for (;;) {
      j = (j + 1) & mask_;
      if (slots_[j].ref == kEmptyRef) break;
      const size_t k = index_of(slots_[j].ref);
      const bool stays = (i <= j) ? (i < k && k <= j) : (i < k || k <= j);
      if (stays) continue;
      slots_[i] = slots_[j];
      i = j;
    }
    slots_[i].ref = kEmptyRef;
    --size_;
  }

  // Visits every live order, in slot order. Used by tests and the full-state comparison, never by the hot path.
  template <class F>
  void for_each(F&& f) const {
    for (const Order& o : slots_)
      if (o.ref != kEmptyRef) f(o);
  }

 private:
  void note(uint64_t n) {
    if constexpr (kStats) {
      ++stats_.lookups;
      stats_.probes += n;
      if (n > stats_.max_probe) stats_.max_probe = n;
    }
  }

  size_t mask_, shift_, max_size_, size_ = 0;
  std::vector<Order> slots_;
  MapStats stats_;
};

}  // namespace itch
