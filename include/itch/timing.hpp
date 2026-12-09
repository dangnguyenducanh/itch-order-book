#pragma once
// Timing helpers for the benchmark (SPEC 3.4): the cycle counter, its calibration, and a fixed-size histogram.
//
// Why rdtsc and not steady_clock per message: clock_gettime through the vDSO costs about 20 ns, as much as the
// message itself. rdtsc is a few cycles. The TSC on this CPU is invariant (constant_tsc, nonstop_tsc in
// /proc/cpuinfo), so it ticks at one fixed rate whatever the core clock does, and one calibration is enough.
#include <x86intrin.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <vector>

namespace itch {

// lfence before rdtsc: the counter must not be read before the earlier instructions have finished.
// rdtscp waits for earlier instructions on its own; the lfence after it keeps later instructions from starting
// before the counter was read. (Intel SDM; "How to Benchmark Code Execution Times on Intel IA-32 and IA-64".)
inline uint64_t tsc_begin() {
  _mm_lfence();
  return __rdtsc();
}
inline uint64_t tsc_end() {
  unsigned aux;
  const uint64_t t = __rdtscp(&aux);
  _mm_lfence();
  return t;
}

// TSC ticks per second, measured against steady_clock over `ms` milliseconds.
inline double calibrate_tsc_hz(int ms = 200) {
  using clk = std::chrono::steady_clock;
  const auto t0 = clk::now();
  const uint64_t c0 = tsc_begin();
  while (std::chrono::duration_cast<std::chrono::milliseconds>(clk::now() - t0).count() < ms) {
  }
  const uint64_t c1 = tsc_end();
  const auto t1 = clk::now();
  return double(c1 - c0) / std::chrono::duration<double>(t1 - t0).count();
}

// Histogram of unsigned values: one bin per unit up to `bins`, plus one overflow bin that still keeps the max.
// All memory is allocated in the constructor, so adding a sample never allocates (the benchmark must not).
class Histogram {
 public:
  explicit Histogram(size_t bins = size_t(1) << 17) : bins_(bins + 1, 0) {}

  void add(uint64_t v) {
    ++bins_[std::min<uint64_t>(v, bins_.size() - 1)];
    ++count_;
    sum_ += v;
    if (v > max_) max_ = v;
  }

  uint64_t count() const { return count_; }
  uint64_t max() const { return max_; }
  double mean() const { return count_ ? double(sum_) / double(count_) : 0.0; }
  size_t size() const { return bins_.size(); }
  uint64_t bin(size_t i) const { return bins_[i]; }

  // Nearest-rank percentile (SPEC 3.4): p_q = min{x : F(x) >= q}. A value in the overflow bin reports the max.
  uint64_t percentile(double q) const {
    if (!count_) return 0;
    const uint64_t need = std::max<uint64_t>(1, uint64_t(q * double(count_) + 0.999999999));
    uint64_t seen = 0;
    for (size_t i = 0; i < bins_.size(); ++i) {
      seen += bins_[i];
      if (seen >= need) return i + 1 == bins_.size() ? max_ : i;
    }
    return max_;
  }

 private:
  std::vector<uint64_t> bins_;
  uint64_t count_ = 0, sum_ = 0, max_ = 0;
};

// Optional section timers for the profile build (-DITCH_SECTIONS). In a normal build every macro is empty, so the
// hot path carries no trace of them. A section timer costs about two rdtsc, so the totals are inflated by that
// overhead; the profile reports it next to them.
#ifdef ITCH_SECTIONS
struct SectionTotals {
  uint64_t ticks[8] = {};
  uint64_t calls[8] = {};
};
inline SectionTotals g_sections;
#define ITCH_SEC_BEGIN(id) const uint64_t itch_sec_t##id = ::itch::tsc_begin()
#define ITCH_SEC_END(id)                                              \
  do {                                                                \
    ::itch::g_sections.ticks[id] += ::itch::tsc_end() - itch_sec_t##id; \
    ++::itch::g_sections.calls[id];                                   \
  } while (0)
#else
#define ITCH_SEC_BEGIN(id) ((void)0)
#define ITCH_SEC_END(id) ((void)0)
#endif

}  // namespace itch
