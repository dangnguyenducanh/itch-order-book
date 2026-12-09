// itch_bench: the benchmark harness (milestone M4). One process = one variant in one mode on one file.
//
//   itch_bench FILE --variant walk|parse|ref|fast|block|nostats|binsearch|flat --mode throughput|latency|batch
//              [--limit N] [--json OUT] [--hist-csv OUT] [--map-bits K] [--level-reserve C] [--fingerprint]
//              [--lookahead D (default 8, 0 = off)] [--no-level-prefetch] [--huge]
//
// Modes (SPEC 3.4):
//   throughput  no timer inside the loop. T_wall = steady_clock around the whole walk, prefault included.
//               T_compute = T_wall minus the time spent mapping windows.
//   latency     every message is timed with rdtsc (lfence; rdtsc ... rdtscp; lfence). Histograms for all messages and
//               per type. The timer overhead (empty body) is measured first and is NOT subtracted.
//   batch       steady_clock::now() every 64 messages, value = elapsed / 64 (the owner's protocol).
//
// Run it pinned (taskset -c 2) from scripts/run_bench.sh; the harness itself does no pinning.
#include <sys/mman.h>
#include <sys/resource.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "itch/alloc_counter.hpp"
#include "itch/book.hpp"
#include "itch/count.hpp"
#include "itch/flat_map.hpp"
#include "itch/json.hpp"
#include "itch/lookahead.hpp"
#include "itch/reader.hpp"
#include "itch/ref_book.hpp"
#include "itch/timing.hpp"

#ifdef ITCH_CALLGRIND
#include <valgrind/callgrind.h>
#endif

using namespace itch;
using clk = std::chrono::steady_clock;

namespace {

struct Args {
  std::string file, variant, mode = "throughput", json, hist_csv;
  uint64_t limit = UINT64_MAX;
  unsigned map_bits = 0;  // 0 = the variant's default: 23 for the hash map (8.4M slots), 29 for the flat array (537M entries)
  size_t level_reserve = 4096;
  bool fingerprint = false;
  uint64_t profile_from = 0;  // itch_bench_callgrind only: start callgrind instrumentation at this message number
  unsigned lookahead = 8;     // book variants: prefetch the order slot of the message this many frames ahead (0 = off)
  bool levels = true;         // book variants: the look-ahead also prefetches the level tails (--no-level-prefetch: only order slots)
  bool huge = false;          // book variants: 2 MiB pages for the order map
};

[[noreturn]] void usage() {
  std::fprintf(stderr,
               "usage: itch_bench FILE --variant walk|parse|ref|fast|block|nostats|binsearch|flat --mode throughput|latency|batch\n"
               "                  [--limit N] [--json OUT] [--hist-csv OUT] [--map-bits K] [--level-reserve C] [--fingerprint]\n                  [--lookahead D (default 8, 0 = off)] [--no-level-prefetch] [--huge]\n");
  std::exit(2);
}

Args parse_args(int argc, char** argv) {
  Args a;
  for (int i = 1; i < argc; ++i) {
    std::string s = argv[i];
    auto next = [&]() -> const char* {
      if (i + 1 >= argc) usage();
      return argv[++i];
    };
    if (s == "--variant") a.variant = next();
    else if (s == "--mode") a.mode = next();
    else if (s == "--limit") a.limit = std::strtoull(next(), nullptr, 10);
    else if (s == "--json") a.json = next();
    else if (s == "--hist-csv") a.hist_csv = next();
    else if (s == "--map-bits") a.map_bits = unsigned(std::strtoul(next(), nullptr, 10));
    else if (s == "--level-reserve") a.level_reserve = std::strtoull(next(), nullptr, 10);
    else if (s == "--fingerprint") a.fingerprint = true;
    else if (s == "--lookahead") a.lookahead = unsigned(std::strtoul(next(), nullptr, 10));
    else if (s == "--huge") a.huge = true;
    else if (s == "--no-level-prefetch") a.levels = false;
    else if (s == "--profile-from") a.profile_from = std::strtoull(next(), nullptr, 10);
    else if (!s.empty() && s[0] == '-') usage();
    else a.file = s;
  }
  if (a.file.empty() || a.variant.empty() || (a.mode != "throughput" && a.mode != "latency" && a.mode != "batch")) usage();
  return a;
}

// AnonHugePages of this process in kB, from /proc/self/smaps_rollup: how much of our memory the kernel really backs
// with 2 MiB pages (a madvise(MADV_HUGEPAGE) request can be refused when memory is fragmented).
uint64_t anon_huge_kb() {
  std::ifstream f("/proc/self/smaps_rollup");
  std::string line;
  while (std::getline(f, line))
    if (line.rfind("AnonHugePages:", 0) == 0) return std::strtoull(line.c_str() + 14, nullptr, 10);
  return 0;
}

std::string loadavg() {
  std::ifstream f("/proc/loadavg");
  std::string a, b, c;
  f >> a >> b >> c;
  return a + " " + b + " " + c;
}

// Share of the file's pages that the kernel holds in the page cache right now (mincore), 0-100.
double resident_pct(const MappedFile& f) {
  const size_t pages = (f.size() + 4095) / 4096;
  std::vector<unsigned char> v(pages);
  if (::mincore(const_cast<char*>(f.data()), f.size(), v.data()) != 0) return -1.0;
  size_t n = 0;
  for (unsigned char c : v) n += c & 1;
  return pages ? 100.0 * double(n) / double(pages) : 100.0;
}

// ---- the variants ----------------------------------------------------------------------------------------------
// Each is a functor handed to walk(): operator()(payload, length). `first_add_allocs` is the allocation counter at the
// first A/F message, so allocations after warm-up = total at the end minus that.

// V0: read nothing but the length that walk() already read.
struct WalkOnly {
  uint64_t bytes = 0;
  void operator()(const char*, uint16_t len) { bytes += len; }
  static constexpr bool kBook = false;
};

// V1: decode every field of every message into checksums, no book (the same pass as itch_count --checksums).
struct ParseOnly {
  Counts counts;
  Counter<true> counter{counts};
  void operator()(const char* p, uint16_t len) { counter(p, len); }
  static constexpr bool kBook = false;
};

// V2-V6: a book behind the one dispatch() every book uses.
template <class B>
struct BookRun {
  B books;
  bool seen_add = false;
  uint64_t first_add_allocs = 0;
  Lookahead ahead;
  template <class... A>
  explicit BookRun(const Args& a, const MappedFile& f, A&&... x)
      : books(std::forward<A>(x)...), ahead(f.data() + f.size(), a.lookahead, a.levels) {}
  void operator()(const char* p, uint16_t len) {
    if (!seen_add && (p[0] == 'A' || p[0] == 'F')) {  // warm-up ends: no allocation is allowed from here on
      seen_add = true;
      first_add_allocs = allocation_count();
    }
    ITCH_SEC_BEGIN(0);
    ahead.step(books, p, len);
    dispatch(books, p, len);
    ITCH_SEC_END(0);
  }
  static constexpr bool kBook = true;
};

// ---- measurement -------------------------------------------------------------------------------------------------

constexpr int kTypes = 8;  // A F E C X D U other
constexpr const char* kTypeName[kTypes] = {"A", "F", "E", "C", "X", "D", "U", "other"};
struct TypeIndex {
  uint8_t idx[256];
  TypeIndex() {
    std::memset(idx, 7, sizeof idx);
    const char* names = "AFECXDU";
    for (int i = 0; i < 7; ++i) idx[static_cast<uint8_t>(names[i])] = static_cast<uint8_t>(i);
  }
};

struct Measured {
  WalkStats walk;
  double wall_s = 0;
  std::unique_ptr<Histogram> all;                    // latency mode: ticks per message
  std::vector<std::unique_ptr<Histogram>> per_type;  // latency mode
  std::unique_ptr<Histogram> batch;                  // batch mode: ns per 64 messages
  uint64_t overhead_p50 = 0, overhead_p99 = 0;       // timer overhead in ticks (empty body)
  double tsc_hz = 0;
};

constexpr uint64_t kBatch = 64;

template <class H>
Measured measure(const Args& a, const MappedFile& f, H& h) {
  Measured m;
  if (a.mode == "latency") {
    m.tsc_hz = calibrate_tsc_hz();
    m.all = std::make_unique<Histogram>();
    for (int i = 0; i < kTypes; ++i) m.per_type.push_back(std::make_unique<Histogram>());
    {  // timer overhead: the loop below with an empty body, 10M iterations
      Histogram scratch;
      for (int i = 0; i < 10000000; ++i) {
        const uint64_t t0 = tsc_begin();
        const uint64_t t1 = tsc_end();
        scratch.add(t1 - t0);
      }
      m.overhead_p50 = scratch.percentile(0.5);
      m.overhead_p99 = scratch.percentile(0.99);
    }
    const TypeIndex ti;
    Histogram* all = m.all.get();
    Histogram* per[kTypes];
    for (int i = 0; i < kTypes; ++i) per[i] = m.per_type[i].get();
    const auto t0 = clk::now();
    m.walk = walk(f, [&](const char* p, uint16_t len) {
      const uint64_t c0 = tsc_begin();
      h(p, len);
      const uint64_t c1 = tsc_end();
      all->add(c1 - c0);
      per[ti.idx[static_cast<uint8_t>(p[0])]]->add(c1 - c0);
    }, a.limit);
    m.wall_s = std::chrono::duration<double>(clk::now() - t0).count();
  } else if (a.mode == "batch") {
    m.batch = std::make_unique<Histogram>(size_t(1) << 20);
    Histogram* hist = m.batch.get();
    uint64_t n = 0;
    auto prev = clk::now();
    const auto t0 = prev;
    m.walk = walk(f, [&](const char* p, uint16_t len) {
      h(p, len);
      if (++n % kBatch == 0) {
        const auto now = clk::now();
        hist->add(uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(now - prev).count()));
        prev = now;
      }
    }, a.limit);
    m.wall_s = std::chrono::duration<double>(clk::now() - t0).count();
  } else if (a.profile_from) {
#ifdef ITCH_CALLGRIND
    // Callgrind runs with --instr-atstart=no: the book is built up at near-native speed from message 1, and only the
    // messages from profile_from to limit are instrumented, so the profile shows a deep midday book, not the quiet
    // pre-market. The counter below exists only in this build.
    uint64_t n = 0;
    const auto t0 = clk::now();
    m.walk = walk(f, [&](const char* p, uint16_t len) {
      if (++n == a.profile_from) CALLGRIND_START_INSTRUMENTATION;
      h(p, len);
    }, a.limit);
    CALLGRIND_STOP_INSTRUMENTATION;
    CALLGRIND_DUMP_STATS;
    m.wall_s = std::chrono::duration<double>(clk::now() - t0).count();
#else
    throw std::runtime_error("--profile-from needs the itch_bench_callgrind build");
#endif
  } else {
    const auto t0 = clk::now();
    m.walk = walk(f, [&](const char* p, uint16_t len) { h(p, len); }, a.limit);
    m.wall_s = std::chrono::duration<double>(clk::now() - t0).count();
  }
  return m;
}

// FNV-1a over the whole book state: per stock the live count and every level of both sides. Two variants that were
// fed the same messages must print the same fingerprint (a quick check that an optimisation did not change results).
template <class B>
uint64_t fingerprint(const B& b) {
  uint64_t h = 1469598103934665603ull;
  auto mix = [&](uint64_t v) {
    for (int i = 0; i < 8; ++i) {
      h ^= (v >> (8 * i)) & 0xff;
      h *= 1099511628211ull;
    }
  };
  std::vector<Level> lv;
  mix(b.order_count());
  for (uint32_t l = 0; l < 65536; ++l) {
    if (!b.active(static_cast<uint16_t>(l))) continue;
    mix(l);
    mix(b.live(static_cast<uint16_t>(l)));
    for (char side : {'B', 'S'}) {
      b.levels(static_cast<uint16_t>(l), side, lv);
      mix(lv.size());
      for (const Level& x : lv) mix((uint64_t(x.price) << 32) | x.qty);
    }
  }
  return h;
}
inline std::string hex(uint64_t v) {
  char buf[24];
  std::snprintf(buf, sizeof buf, "%016llx", (unsigned long long)v);
  return buf;
}

void write_hist(Json& j, const std::string& key, const Histogram& h, double hz) {
  const double ns = 1e9 / hz;
  j.obj(key).kv("count", h.count()).kv("mean_ns", h.mean() * ns).kv("p50_ns", double(h.percentile(0.5)) * ns)
      .kv("p99_ns", double(h.percentile(0.99)) * ns).kv("p999_ns", double(h.percentile(0.999)) * ns)
      .kv("max_ns", double(h.max()) * ns).kv("p50_ticks", h.percentile(0.5)).kv("p99_ticks", h.percentile(0.99))
      .kv("p999_ticks", h.percentile(0.999)).kv("max_ticks", h.max()).end();
}

template <class H>
int run(const Args& a, H& h, const MappedFile& f, auto&& after) {
  const std::string load0 = loadavg();
  const double resident0 = resident_pct(f);
  Measured m = measure(a, f, h);
  const uint64_t allocs_end = allocation_count();  // before anything below allocates (strings, streams)
  const std::string load1 = loadavg();
  rusage ru{};
  ::getrusage(RUSAGE_SELF, &ru);

  std::ofstream jf;
  std::ostream* jo = &std::cout;
  if (!a.json.empty()) {
    jf.open(a.json);
    if (!jf) throw std::runtime_error("cannot write " + a.json);
    jo = &jf;
  }
  Json j(*jo);
  const double n = double(m.walk.messages);
  const double compute_s = m.wall_s - double(m.walk.populate_ns) * 1e-9;
  j.kv("variant", a.variant).kv("mode", a.mode).kv("file", a.file).kv("limit", a.limit == UINT64_MAX ? uint64_t(0) : a.limit)
      .kv("messages", m.walk.messages).kv("bytes", m.walk.bytes).kv("wall_s", m.wall_s)
      .kv("populate_s", double(m.walk.populate_ns) * 1e-9).kv("compute_s", compute_s)
      .kv("msgs_per_s_wall", n / m.wall_s).kv("msgs_per_s_compute", n / compute_s)
      .kv("ns_per_msg_wall", m.wall_s * 1e9 / n).kv("ns_per_msg_compute", compute_s * 1e9 / n)
      .kv("peak_rss_kb", uint64_t(ru.ru_maxrss)).kv("nivcsw", uint64_t(ru.ru_nivcsw)).kv("nvcsw", uint64_t(ru.ru_nvcsw))
      .kv("minor_faults", uint64_t(ru.ru_minflt)).kv("major_faults", uint64_t(ru.ru_majflt))
      .kv("load_avg_start", load0).kv("load_avg_end", load1).kv("file_resident_pct_start", resident0)
      .kv("map_bits", a.map_bits).kv("level_reserve", uint64_t(a.level_reserve)).kv("lookahead", uint64_t(a.lookahead)).kv("level_prefetch", a.levels)
      .kv("huge_pages_requested", a.huge).kv("anon_huge_kb", anon_huge_kb());
  if constexpr (H::kBook) {
    j.obj("allocations").kv("total_at_end", allocs_end).kv("first_add_seen", h.seen_add)
        .kv("after_first_add", h.seen_add ? allocs_end - h.first_add_allocs : uint64_t(0)).end();
    const Counters& c = h.books.counters;
    j.obj("book_check").kv("live_orders_at_end", uint64_t(h.books.order_count()))
        .kv("error_counters_sum", c.unknown_ref + c.over_reduction + c.dup_add + c.zero_shares + c.bad_side + c.bad_ref +
                                      c.unknown_locate + c.locate_mismatch + c.unknown_types + c.length_mismatch)
        .kv("unknown_ref", c.unknown_ref).kv("locked_while_T", c.locked).kv("crossed_while_T", c.crossed).end();
    if (a.fingerprint) j.kv("book_fingerprint", hex(fingerprint(h.books)));
  }
  if (m.all) {
    j.kv("tsc_hz", m.tsc_hz).kv("timer_overhead_p50_ticks", m.overhead_p50)
        .kv("timer_overhead_p50_ns", double(m.overhead_p50) * 1e9 / m.tsc_hz)
        .kv("timer_overhead_p99_ns", double(m.overhead_p99) * 1e9 / m.tsc_hz);
    write_hist(j, "latency_all", *m.all, m.tsc_hz);
    for (int i = 0; i < kTypes; ++i) write_hist(j, std::string("latency_") + kTypeName[i], *m.per_type[i], m.tsc_hz);
  }
  if (m.batch) {  // value per message = elapsed / 64
    const Histogram& b = *m.batch;
    j.obj("batch64").kv("batches", b.count()).kv("mean_ns", b.mean() / double(kBatch))
        .kv("p50_ns", double(b.percentile(0.5)) / double(kBatch)).kv("p99_ns", double(b.percentile(0.99)) / double(kBatch))
        .kv("p999_ns", double(b.percentile(0.999)) / double(kBatch)).kv("max_ns", double(b.max()) / double(kBatch)).end();
  }
  after(j);
  if (m.all && !a.hist_csv.empty()) {
    std::ofstream c(a.hist_csv);
    if (!c) throw std::runtime_error("cannot write " + a.hist_csv);
    c << "ticks,all,A,F,E,C,X,D,U,other\n";  // one row per tick value that any histogram has seen; the last row is the overflow bin
    for (size_t t = 0; t < m.all->size(); ++t) {
      if (!m.all->bin(t)) continue;
      c << t << ',' << m.all->bin(t);
      for (int i = 0; i < kTypes; ++i) c << ',' << m.per_type[i]->bin(t);
      c << '\n';
    }
  }
  std::fprintf(stderr, "%s %s: %llu messages, wall %.2f s, %.1f M msg/s, resident %.1f%%, load %s\n", a.variant.c_str(),
               a.mode.c_str(), (unsigned long long)m.walk.messages, m.wall_s, n / m.wall_s / 1e6, resident0, load1.c_str());
  return 0;
}

#ifdef ITCH_SECTIONS
// Profile build: print the section totals (0 = dispatch call, 1 = order map, 2 = price levels).
void print_sections(Json& j) {
  const double hz = calibrate_tsc_hz();
  uint64_t o[2];
  {  // cost of one BEGIN/END pair (empty section), so the reader can subtract it
    uint64_t sum = 0;
    for (int i = 0; i < 10000000; ++i) {
      const uint64_t t0 = tsc_begin();
      sum += tsc_end() - t0;
    }
    o[0] = sum / 10000000;
  }
  const char* names[3] = {"dispatch_total", "order_map", "price_levels"};
  for (int s = 0; s < 3; ++s) {
    j.obj(std::string("section_") + names[s]).kv("calls", g_sections.calls[s]).kv("ticks", g_sections.ticks[s])
        .kv("ns_per_call", g_sections.calls[s] ? double(g_sections.ticks[s]) / double(g_sections.calls[s]) * 1e9 / hz : 0.0)
        .end();
  }
  j.kv("section_pair_overhead_ticks", o[0]).kv("section_pair_overhead_ns", double(o[0]) * 1e9 / hz);
}
#endif

}  // namespace

int main(int argc, char** argv) {
  Args a = parse_args(argc, argv);
  if (a.map_bits == 0) a.map_bits = a.variant == "flat" ? 29 : 23;
  try {
    MappedFile f(a.file);
    [[maybe_unused]] auto none = [](Json&) {};
    auto go = [&](auto& h) {
#ifdef ITCH_SECTIONS
      return run(a, h, f, print_sections);
#else
      return run(a, h, f, none);
#endif
    };
    if (a.variant == "walk") {
      WalkOnly h;
      return go(h);
    }
    if (a.variant == "parse") {
      ParseOnly h;
      return go(h);
    }
    if (a.variant == "ref") {
      BookRun<RefBooks> h(a, f);
      return go(h);
    }
    // "fast" is always the current final configuration; the other names are ablations of one choice each.
    if (a.variant == "fast") {
      BookRun<Books<LinearScan, true>> h(a, f, a.map_bits, a.level_reserve, a.huge);
      return go(h);
    }
    if (a.variant == "block") {  // failed attempt 1: compare the last 8 levels at once, then binary search
      BookRun<Books<BlockScan, true>> h(a, f, a.map_bits, a.level_reserve, a.huge);
      return go(h);
    }
    if (a.variant == "nostats") {  // the book without the validation bookkeeping (kStats = false)
      BookRun<Books<LinearScan, false>> h(a, f, a.map_bits, a.level_reserve, a.huge);
      return go(h);
    }
    if (a.variant == "flat") {  // V6: flat array indexed by ref
      BookRun<Books<LinearScan, true, FlatMap<true>>> h(a, f, a.map_bits, a.level_reserve, a.huge);
      return go(h);
    }
    if (a.variant == "binsearch") {  // V5: binary search over all levels
      BookRun<Books<BinarySearch, true>> h(a, f, a.map_bits, a.level_reserve, a.huge);
      return go(h);
    }
    usage();
  } catch (const std::exception& e) {
    std::fprintf(stderr, "error: %s\n", e.what());
    return 1;
  }
}
