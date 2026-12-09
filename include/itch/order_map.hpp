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
#include <sys/mman.h>

#include <cstddef>
#include <cstdint>
#include <stdexcept>

// Prefetch hint: 0 = read, 1 = "about to write" (prefetchw). The slot is usually written next (insert), so write intent
// looked right, but it measured as no help at all on this CPU while the plain read prefetch halved the run time
// (PERF_LOG.md, failed attempt 2). Build with -DITCH_PF_RW=1 to repeat the experiment.
#ifndef ITCH_PF_RW
#define ITCH_PF_RW 0
#endif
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
  //
  // huge_pages: ask the kernel for 2 MiB pages for the table (madvise MADV_HUGEPAGE; THP is in `madvise` mode on this
  // host). A lookup goes to a random slot of a 201 MB table; with 4 KiB pages that is a TLB miss and a page-table walk
  // on top of the cache miss, with 2 MiB pages the table needs only 96 TLB entries. The kernel may still refuse and
  // fall back to small pages; the benchmark reads AnonHugePages from /proc to report what it really got.
  explicit OrderMap(unsigned bits, bool huge_pages = false)
      : mask_((size_t(1) << bits) - 1), shift_(64 - bits), max_size_((size_t(1) << bits) / 2) {
    constexpr size_t kHuge = size_t(2) << 20;
    bytes_ = (sizeof(Order) << bits) + kHuge;  // slack so the table can start on a 2 MiB boundary
    void* m = ::mmap(nullptr, bytes_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED) throw std::runtime_error("mmap of the order map failed");
    base_ = m;
    slots_ = reinterpret_cast<Order*>((reinterpret_cast<uintptr_t>(m) + kHuge - 1) & ~(uintptr_t(kHuge) - 1));
    if (huge_pages) ::madvise(slots_, sizeof(Order) << bits, MADV_HUGEPAGE);
    for (size_t i = 0; i <= mask_; ++i) slots_[i] = Order{kEmptyRef, 0, 0, 0, 0};  // touches every page now, not on the hot path
  }
  ~OrderMap() {
    if (base_) ::munmap(base_, bytes_);
  }
  OrderMap(OrderMap&& o) noexcept
      : mask_(o.mask_), shift_(o.shift_), max_size_(o.max_size_), size_(o.size_), base_(o.base_), bytes_(o.bytes_),
        slots_(o.slots_), stats_(o.stats_) {
    o.base_ = nullptr;
  }
  OrderMap(const OrderMap&) = delete;
  OrderMap& operator=(const OrderMap&) = delete;

  size_t size() const { return size_; }
  size_t capacity() const { return mask_ + 1; }
  size_t max_size() const { return max_size_; }
  const MapStats& stats() const { return stats_; }

  // Ideal slot of a key. Public so tests can build colliding keys and keys that wrap around the table end.
  size_t index_of(uint64_t ref) const { return size_t((ref * 0x9E3779B97F4A7C15ull) >> shift_); }

  // Start loading the slot a later find()/insert() of `ref` will start at. A hint only: no state changes, and the
  // address is inside the table for any ref (the hash is always below 2^bits), so it cannot fault.
  void prefetch(uint64_t ref) const { __builtin_prefetch(&slots_[index_of(ref)], ITCH_PF_RW); }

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
    size_t i = size_t(slot - slots_);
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
    for (size_t i = 0; i <= mask_; ++i)
      if (slots_[i].ref != kEmptyRef) f(slots_[i]);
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
  void* base_ = nullptr;  // what mmap returned (for munmap)
  size_t bytes_ = 0;
  Order* slots_ = nullptr;  // base_ rounded up to a 2 MiB boundary
  MapStats stats_;
};

}  // namespace itch
