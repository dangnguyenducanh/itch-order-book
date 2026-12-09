// itch_book: replay an ITCH 5.0 BinaryFILE through an order book (milestones M2 and M3).
//
//   itch_book FILE --symbol AAPL [--every N] [--csv OUT] [--json OUT] [--book fast|ref] [--limit N]
//       One stock. Writes the best bid/ask after every N-th book message of that stock (A F E C X D U), plus one
//       row for the state at 09:30:00, 12:00:00 and 16:00:00, and a summary JSON.
//   itch_book FILE --all [--json OUT] [--cross-csv OUT] [--book fast|ref] [--limit N] [--map-bits K] [--level-reserve C]
//       Every stock. Writes validation counters, conservation check, map statistics, allocation counts, and with
//       --cross-csv one row per book change that left a stock locked or crossed while in trading state T.
//   itch_book FILE --diff [--limit N] [--check-every N] [--json OUT] [--map-bits K] [--level-reserve C]
//       Runs the fast and the reference book side by side and compares their full state every N messages and at
//       the end. Exit code 1 on the first difference.
//
// This is a correctness tool: its wall times are printed for information, the benchmark protocol is in M4.
#include <sys/resource.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

#include "itch/alloc_counter.hpp"
#include "itch/book.hpp"
#include "itch/compare.hpp"
#include "itch/json.hpp"
#include "itch/lookahead.hpp"
#include "itch/reader.hpp"
#include "itch/ref_book.hpp"

using namespace itch;
using clk = std::chrono::steady_clock;

namespace {

struct Args {
  std::string file, mode, symbol, csv, json, cross_csv, book = "fast";
  uint64_t limit = UINT64_MAX, every = 1000, check_every = 1000000;
  unsigned map_bits = 23;           // 8.4M slots, 201 MB, up to 4.2M live orders (the day peaks at 1.74M)
  size_t level_reserve = 4096;      // levels per side per stock: the day peaks at 3,143, plus 25% headroom
};

[[noreturn]] void usage() {
  std::fprintf(stderr,
               "usage: itch_book FILE --symbol SYM [--every N] [--csv OUT] [--json OUT] [--book fast|ref] [--limit N]\n"
               "       itch_book FILE --all [--json OUT] [--book fast|ref] [--limit N] [--map-bits K] [--level-reserve C]\n"
               "       itch_book FILE --diff [--limit N] [--check-every N] [--json OUT] [--map-bits K] [--level-reserve C]\n");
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
    auto num = [&]() { return std::strtoull(next(), nullptr, 10); };
    if (s == "--symbol") { a.mode = "symbol"; a.symbol = next(); }
    else if (s == "--all") a.mode = "all";
    else if (s == "--diff") a.mode = "diff";
    else if (s == "--every") a.every = num();
    else if (s == "--csv") a.csv = next();
    else if (s == "--cross-csv") a.cross_csv = next();
    else if (s == "--json") a.json = next();
    else if (s == "--book") a.book = next();
    else if (s == "--limit") a.limit = num();
    else if (s == "--check-every") a.check_every = num();
    else if (s == "--map-bits") a.map_bits = unsigned(num());
    else if (s == "--level-reserve") a.level_reserve = size_t(num());
    else if (!s.empty() && s[0] == '-') usage();
    else a.file = s;
  }
  if (a.file.empty() || a.mode.empty() || (a.book != "fast" && a.book != "ref") || a.every == 0 || a.check_every == 0)
    usage();
  return a;
}

std::string loadavg() {
  std::ifstream f("/proc/loadavg");
  std::string a, b, c;
  f >> a >> b >> c;
  return a + " " + b + " " + c;
}

double since(clk::time_point t0) { return std::chrono::duration<double>(clk::now() - t0).count(); }

template <class B>
B make_book(const Args& a) {
  if constexpr (std::is_same_v<B, RefBooks>) return RefBooks{};
  else return B(a.map_bits, a.level_reserve);
}

// Price(4) as dollars without floating point: 1608300 -> "160.8300".
std::string dollars(uint32_t p) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "%u.%04u", p / 10000, p % 10000);
  return buf;
}

void write_counters(Json& j, const Counters& c) {
  j.obj("counters")
      .kv("unknown_ref", c.unknown_ref).kv("over_reduction", c.over_reduction).kv("dup_add", c.dup_add)
      .kv("zero_shares", c.zero_shares).kv("bad_side", c.bad_side).kv("bad_ref", c.bad_ref)
      .kv("unknown_locate", c.unknown_locate).kv("locate_mismatch", c.locate_mismatch)
      .kv("dup_directory", c.dup_directory).kv("unknown_types", c.unknown_types)
      .kv("length_mismatch", c.length_mismatch).kv("locked_while_T", c.locked).kv("crossed_while_T", c.crossed)
      .end();
}

// Book-specific extras: only the fast book has an order map, internal checks and totals.
template <class S, bool K>
void write_extras(Json& j, const Books<S, K>& b) {
  const auto& in = b.internal;
  j.obj("internal_checks").kv("level_inconsistent", in.level_inconsistent).kv("level_overflow", in.level_overflow)
      .kv("level_realloc", in.level_realloc).end();
  const MapStats& m = b.map_stats();
  j.obj("order_map").kv("capacity", uint64_t(b.map_capacity())).kv("live_at_end", uint64_t(b.order_count()))
      .kv("peak_live", m.peak_size).kv("lookups", m.lookups)
      .kv("mean_probe_length", m.lookups ? double(m.probes) / double(m.lookups) : 0.0)
      .kv("max_probe_length", m.max_probe).end();
  j.obj("totals").kv("peak_live_orders_all_stocks", b.totals.peak_live).kv("max_ref", b.totals.max_ref)
      .kv("max_levels_one_side", uint64_t(b.totals.max_levels)).end();
}
inline void write_extras(Json&, const RefBooks&) {}

// Sums per-stock bookkeeping over every stock and checks conservation: created == ended + live, per stock.
template <class B>
void write_conservation(Json& j, const B& b) {
  SymStats sum;
  uint64_t stocks = 0, violations = 0, live_total = 0, stocks_live_at_end = 0, peak_stock = 0;
  std::string peak_name;
  for (uint32_t l = 0; l < 65536; ++l) {
    if (!b.active(static_cast<uint16_t>(l))) continue;
    ++stocks;
    const SymStats& s = b.sym_stats(static_cast<uint16_t>(l));
    const uint64_t live = b.live(static_cast<uint16_t>(l));
    sum.created += s.created;
    sum.ended_delete += s.ended_delete;
    sum.ended_replace += s.ended_replace;
    sum.ended_reduce += s.ended_reduce;
    sum.partial_reductions += s.partial_reductions;
    live_total += live;
    if (live) ++stocks_live_at_end;
    if (s.created != s.ended_delete + s.ended_replace + s.ended_reduce + live) ++violations;
    if (s.peak_live > peak_stock) {
      peak_stock = s.peak_live;
      peak_name = std::string(b.stock(static_cast<uint16_t>(l)));
    }
  }
  j.obj("conservation").kv("stocks", stocks).kv("stocks_violating", violations).kv("created_A_F_U", sum.created)
      .kv("ended_by_D", sum.ended_delete).kv("ended_by_U", sum.ended_replace).kv("ended_by_E_C_X", sum.ended_reduce)
      .kv("partial_reductions", sum.partial_reductions).kv("live_at_eof", live_total)
      .kv("stocks_with_live_orders_at_eof", stocks_live_at_end).kv("largest_per_stock_peak_live", peak_stock)
      .kv("largest_per_stock_peak_live_symbol", peak_name).end();
}

void write_run(Json& j, const Args& a, uint64_t messages, uint64_t bytes, double wall_s) {
  rusage ru{};
  ::getrusage(RUSAGE_SELF, &ru);
  j.kv("file", a.file).kv("book", a.book).kv("messages_processed", messages).kv("bytes", bytes)
      .kv("wall_s", wall_s).kv("load_avg_at_end", loadavg()).kv("peak_rss_kb", uint64_t(ru.ru_maxrss));
}

std::ostream& open_out(const std::string& path, std::ofstream& f) {
  if (path.empty()) return std::cout;
  f.open(path);
  if (!f) throw std::runtime_error("cannot write " + path);
  return f;
}

// ---- --symbol ----------------------------------------------------------------------------------------------

constexpr uint64_t kSec = 1000000000ull;
constexpr uint64_t kMarkTs[3] = {34200 * kSec, 43200 * kSec, 57600 * kSec};  // 09:30:00, 12:00:00, 16:00:00
constexpr const char* kMarkName[3] = {"09:30", "12:00", "16:00"};

struct Bbo {
  bool has_bid = false, has_ask = false;
  Level bid{}, ask{};
  uint64_t live = 0;
};

template <class B>
Bbo read_bbo(const B& b, uint16_t loc) {
  Bbo r;
  r.has_bid = b.best(loc, 'B', r.bid);
  r.has_ask = b.best(loc, 'S', r.ask);
  r.live = b.live(loc);
  return r;
}

void write_bbo_json(Json& j, const std::string& key, const Bbo& r) {
  j.obj(key);
  if (r.has_bid) j.kv("bid", dollars(r.bid.price)).kv("bid_size", uint64_t(r.bid.qty));
  if (r.has_ask) j.kv("ask", dollars(r.ask.price)).kv("ask_size", uint64_t(r.ask.qty));
  if (r.has_bid && r.has_ask) j.kv("mid", double(uint64_t(r.bid.price) + r.ask.price) / 20000.0);
  j.kv("live_orders", r.live).end();
}

template <class B>
int run_symbol(const Args& a) {
  B books = make_book<B>(a);
  MappedFile f(a.file);
  std::ofstream csv_file;
  std::ostream* csv = nullptr;
  if (!a.csv.empty()) {
    csv_file.open(a.csv);
    if (!csv_file) throw std::runtime_error("cannot write " + a.csv);
    csv = &csv_file;
    *csv << "timestamp_ns,bid,bid_size,ask,ask_size,live_orders,mark\n";
  }
  char want[8];  // the symbol as it appears in the R message: left-justified, space padded (Data Types)
  std::memset(want, ' ', 8);
  std::memcpy(want, a.symbol.data(), std::min<size_t>(8, a.symbol.size()));

  int target = -1;  // stock locate of the symbol, known once its R message has been seen
  uint64_t book_msgs = 0, last_ts = 0, mid_samples = 0, mid_min2 = UINT64_MAX, mid_max2 = 0;
  int next_mark = 0;
  Bbo at_mark[3];
  bool mark_seen[3] = {false, false, false};

  auto row = [&](uint64_t ts, const Bbo& r, const char* mark) {
    if (!csv) return;
    *csv << ts << ',';
    if (r.has_bid) *csv << dollars(r.bid.price) << ',' << r.bid.qty; else *csv << ',';
    *csv << ',';
    if (r.has_ask) *csv << dollars(r.ask.price) << ',' << r.ask.qty; else *csv << ',';
    *csv << ',' << r.live << ',' << mark << '\n';
  };

  const auto t0 = clk::now();
  const WalkStats w = walk(f, [&](const char* p, uint16_t len) {
    const uint8_t t = static_cast<uint8_t>(p[0]);
    if (len != kSize[t]) {  // unknown type or wrong length: let dispatch count it, never read its fields
      dispatch(books, p, len);
      return;
    }
    const Msg m(p);
    if (t == 'R' && target < 0 && std::memcmp(StockDirectory(p).stock().data(), want, 8) == 0) target = m.locate();
    if (target < 0) return;
    const uint64_t ts = m.timestamp();
    last_ts = ts;
    // State "at" a clock time = state before the first message stamped at or after it.
    while (next_mark < 3 && ts >= kMarkTs[next_mark]) {
      at_mark[next_mark] = read_bbo(books, static_cast<uint16_t>(target));
      mark_seen[next_mark] = true;
      row(ts, at_mark[next_mark], kMarkName[next_mark]);
      ++next_mark;
    }
    if (m.locate() != target) return;
    dispatch(books, p, len);
    if (t != 'A' && t != 'F' && t != 'E' && t != 'C' && t != 'X' && t != 'D' && t != 'U') return;
    ++book_msgs;
    if (ts >= kMarkTs[0] && ts < kMarkTs[2]) {  // regular session: track the mid for the sanity check
      const Bbo r = read_bbo(books, static_cast<uint16_t>(target));
      if (r.has_bid && r.has_ask) {
        const uint64_t mid2 = uint64_t(r.bid.price) + r.ask.price;
        ++mid_samples;
        if (mid2 < mid_min2) mid_min2 = mid2;
        if (mid2 > mid_max2) mid_max2 = mid2;
      }
    }
    if (book_msgs % a.every == 0) row(ts, read_bbo(books, static_cast<uint16_t>(target)), "");
  }, a.limit);
  const double wall = since(t0);
  if (target < 0) throw std::runtime_error("symbol not found in any Stock Directory message: " + a.symbol);

  std::ofstream jf;
  std::ostream& jo = open_out(a.json, jf);
  Json j(jo);
  write_run(j, a, w.messages, w.bytes, wall);
  j.kv("symbol", a.symbol).kv("locate", target).kv("every", a.every).kv("book_messages_for_symbol", book_msgs)
      .kv("last_symbol_message_ts_ns", last_ts);
  write_bbo_json(j, "final_bbo", read_bbo(books, static_cast<uint16_t>(target)));
  for (int k = 0; k < 3; ++k)
    if (mark_seen[k]) write_bbo_json(j, std::string("bbo_at_") + kMarkName[k], at_mark[k]);
  const SymStats& s = books.sym_stats(static_cast<uint16_t>(target));
  j.obj("orders").kv("created_A_F_U", s.created).kv("partial_reductions", s.partial_reductions)
      .kv("peak_live", s.peak_live).kv("live_at_end", books.live(static_cast<uint16_t>(target)))
      .kv("ended_by_D", s.ended_delete).kv("ended_by_U", s.ended_replace).kv("ended_by_E_C_X", s.ended_reduce).end();
  j.obj("regular_session_mid").kv("samples", mid_samples);
  if (mid_samples) j.kv("min", double(mid_min2) / 20000.0).kv("max", double(mid_max2) / 20000.0);
  j.end();
  write_counters(j, books.counters);
  std::fprintf(stderr, "%s: locate %d, %llu book messages, %llu live at end, %.1f s\n", a.symbol.c_str(), target,
               (unsigned long long)book_msgs, (unsigned long long)books.live(static_cast<uint16_t>(target)), wall);
  return 0;
}

// ---- --all -------------------------------------------------------------------------------------------------

template <class B>
int run_all(const Args& a) {
  B books = make_book<B>(a);
  MappedFile f(a.file);
  uint64_t allocs_at_first_add = 0, first_add_msg = 0, n = 0, directories = 0, late_directories = 0;
  bool seen_add = false;
  std::ofstream cross_file;
  if (!a.cross_csv.empty()) {
    cross_file.open(a.cross_csv);
    if (!cross_file) throw std::runtime_error("cannot write " + a.cross_csv);
    cross_file << "message_number,timestamp_ns,type,symbol,locate,bid,ask,kind\n";
  }
  uint64_t cross_seen = 0;
  // The prefetching look-ahead of the benchmark (it only issues hints), so the whole-day validation runs the same path.
  Lookahead ahead(f.data() + f.size(), 8);
  const auto t0 = clk::now();
  const WalkStats w = walk(f, [&](const char* p, uint16_t len) {
    ++n;
    const char t = p[0];
    if ((t == 'A' || t == 'F') && !seen_add) {  // warm-up ends here: from now on no allocation is allowed
      seen_add = true;
      allocs_at_first_add = allocation_count();
      first_add_msg = n;
    }
    if (t == 'R') {
      ++directories;
      if (seen_add) ++late_directories;
    }
    ahead.step(books, p, len);
    dispatch(books, p, len);
    if (cross_file.is_open() && books.counters.locked + books.counters.crossed != cross_seen) {
      cross_seen = books.counters.locked + books.counters.crossed;
      const uint16_t loc = Msg(p).locate();  // the header locate; books keyed by it for A F, and U has the order's own
      Bbo r = read_bbo(books, loc);
      std::string sym(books.stock(loc));
      while (!sym.empty() && sym.back() == ' ') sym.pop_back();
      cross_file << n << ',' << Msg(p).timestamp() << ',' << t << ',' << sym << ',' << loc << ','
                 << (r.has_bid ? dollars(r.bid.price) : "") << ',' << (r.has_ask ? dollars(r.ask.price) : "") << ','
                 << (r.has_bid && r.has_ask && r.bid.price == r.ask.price ? "locked" : "crossed") << '\n';
    }
  }, a.limit);
  const uint64_t allocs_end = allocation_count();
  const double wall = since(t0);

  std::ofstream jf;
  std::ostream& jo = open_out(a.json, jf);
  Json j(jo);
  write_run(j, a, w.messages, w.bytes, wall);
  j.kv("map_bits", a.map_bits).kv("level_reserve", uint64_t(a.level_reserve));
  j.obj("allocations").kv("total_at_end", allocs_end).kv("first_add_message_number", first_add_msg)
      .kv("after_first_add", seen_add ? allocs_end - allocs_at_first_add : uint64_t(0))
      .kv("stock_directory_messages", directories).kv("stock_directory_after_first_add", late_directories).end();
  write_counters(j, books.counters);
  write_extras(j, books);
  write_conservation(j, books);
  std::fprintf(stderr, "%llu messages in %.1f s, allocations after first add: %llu\n", (unsigned long long)w.messages, wall,
               (unsigned long long)(seen_add ? allocs_end - allocs_at_first_add : 0));
  return 0;
}

// ---- --diff ------------------------------------------------------------------------------------------------

int run_diff(const Args& a) {
  Books<> fast(a.map_bits, a.level_reserve);
  RefBooks ref;
  MappedFile f(a.file);
  uint64_t n = 0, checkpoints = 0, failed_at = 0;
  std::string why;
  Lookahead ahead(f.data() + f.size(), 8);  // the fast book runs behind the benchmark's prefetching look-ahead
  const auto t0 = clk::now();
  const WalkStats w = walk(f, [&](const char* p, uint16_t len) {
    if (!why.empty()) return;  // stop doing work after the first difference
    ++n;
    ahead.step(fast, p, len);
    dispatch(fast, p, len);
    dispatch(ref, p, len);
    if (n % a.check_every == 0) {
      ++checkpoints;
      why = diff_books(fast, ref);
      if (!why.empty()) failed_at = n;
    }
  }, a.limit);
  if (why.empty()) {  // end of the run (end of file when no --limit)
    ++checkpoints;
    why = diff_books(fast, ref);
    if (!why.empty()) failed_at = n;
  }
  const double wall = since(t0);
  std::ofstream jf;
  std::ostream& jo = open_out(a.json, jf);
  Json j(jo);
  write_run(j, a, w.messages, w.bytes, wall);
  j.kv("check_every", a.check_every).kv("checkpoints_compared", checkpoints).kv("equal", why.empty())
      .kv("first_difference", why).kv("first_difference_at_message", failed_at)
      .kv("live_orders_at_end", uint64_t(fast.order_count()));
  std::fprintf(stderr, "%llu messages, %llu checkpoints, %s, %.1f s\n", (unsigned long long)w.messages,
               (unsigned long long)checkpoints, why.empty() ? "books equal" : ("DIFFERENT: " + why).c_str(), wall);
  return why.empty() ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  const Args a = parse_args(argc, argv);
  try {
    if (a.mode == "diff") return run_diff(a);
    if (a.mode == "symbol") return a.book == "fast" ? run_symbol<Books<>>(a) : run_symbol<RefBooks>(a);
    return a.book == "fast" ? run_all<Books<>>(a) : run_all<RefBooks>(a);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "error: %s\n", e.what());
    return 1;
  }
}
