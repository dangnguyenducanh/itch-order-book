#pragma once
// Ablation V6: the order index as a flat array indexed directly by reference number. No hash, no probing, no
// collisions: ref r lives at entry r.
//
// Why it is only an ablation: the day's largest ref is 329,176,641 (M1), so the array needs 329M entries. At 12 bytes
// that is 3.95 GB, against 201 MB for the hash map. It fits the 6 GB cap on this day; a day with refs near 2^32 would
// not. Pages that no ref ever reaches are never touched, because the array is an anonymous mmap (zero pages on demand),
// so peak RSS is about the share of the ref range that the day used.
//
// An entry has no ref field (the index is the ref) and is empty when shares == 0: a live order always has shares > 0,
// the book never inserts zero-share orders. Freshly mapped memory is all zero, so the array needs no initialisation.
//
// The interface is the one Books uses from OrderMap: find, insert, erase, size, capacity, stats, for_each.
#include <sys/mman.h>

#include <cstddef>
#include <cstdint>
#include <stdexcept>

#include "itch/order_map.hpp"

namespace itch {

struct FlatEntry {
  uint32_t price;
  uint32_t shares;  // 0 = no order
  uint16_t locate;
  uint8_t side;
};
static_assert(sizeof(FlatEntry) == 12);

template <bool kStats = true>
class FlatMap {
 public:
  // 2^bits entries (virtual size 12 * 2^bits; only touched pages use memory). Refs at or past that are refused.
  // huge_pages: madvise(MADV_HUGEPAGE) on the array (a ref range that is used densely and in order is a good fit for 2 MiB pages).
  explicit FlatMap(unsigned bits, bool huge_pages = false) : cap_(size_t(1) << bits) {
    void* m = ::mmap(nullptr, cap_ * sizeof(FlatEntry), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (m == MAP_FAILED) throw std::runtime_error("mmap of the flat order array failed");
    if (huge_pages) ::madvise(m, cap_ * sizeof(FlatEntry), MADV_HUGEPAGE);
    a_ = static_cast<FlatEntry*>(m);
  }
  ~FlatMap() {
    if (a_) ::munmap(a_, cap_ * sizeof(FlatEntry));
  }
  FlatMap(FlatMap&& o) noexcept : cap_(o.cap_), size_(o.size_), a_(o.a_), stats_(o.stats_) { o.a_ = nullptr; }
  FlatMap(const FlatMap&) = delete;
  FlatMap& operator=(const FlatMap&) = delete;

  size_t size() const { return size_; }
  size_t capacity() const { return cap_; }
  const MapStats& stats() const { return stats_; }

  void prefetch(uint64_t ref) const {
    if (ref < cap_) __builtin_prefetch(&a_[ref], 1);
  }

  FlatEntry* find(uint64_t ref) {
    if (ref >= cap_) return nullptr;
    FlatEntry* e = &a_[ref];
    return e->shares ? e : nullptr;
  }
  const FlatEntry* find(uint64_t ref) const { return const_cast<FlatMap*>(this)->find(ref); }

  Insert insert(const Order& o) {
    if (o.ref == kEmptyRef) return Insert::kBadRef;
    if (o.ref >= cap_) return Insert::kFull;  // a ref past the array: stop the run, as the hash map does when full
    FlatEntry* e = &a_[o.ref];
    if (e->shares) return Insert::kDuplicate;
    *e = FlatEntry{o.price, o.shares, o.locate, o.side};
    ++size_;
    if constexpr (kStats) {
      if (size_ > stats_.peak_size) stats_.peak_size = size_;
    }
    return Insert::kOk;
  }

  void erase(FlatEntry* e) {
    e->shares = 0;
    --size_;
  }

  // Visits every live order (tests only: it scans the whole array).
  template <class F>
  void for_each(F&& f) const {
    for (size_t r = 0; r < cap_; ++r)
      if (a_[r].shares) f(Order{r, a_[r].price, a_[r].shares, a_[r].locate, a_[r].side});
  }

 private:
  size_t cap_, size_ = 0;
  FlatEntry* a_ = nullptr;
  MapStats stats_;
};

}  // namespace itch
