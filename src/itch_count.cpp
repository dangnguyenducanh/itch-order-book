// itch_count: count ITCH 5.0 messages by type over a BinaryFILE, optionally with field checksums (milestone M1).
//
//   itch_count FILE [--limit N] [--checksums] [--json OUT]        one pass, writes the counts JSON
//   itch_count FILE --bench-reps K [--bench-json OUT]             timing: frame walk (V0) vs parse only (V1)
//
// The counts JSON is deterministic (no timings), so two runs and the Python parser can be compared with cmp.
#include <sys/resource.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "itch/count.hpp"
#include "itch/reader.hpp"

using namespace itch;
using clk = std::chrono::steady_clock;

namespace {

struct Args {
  std::string file, json, bench_json;
  uint64_t limit = UINT64_MAX;
  bool checksums = false;
  int bench_reps = 0;
};

[[noreturn]] void usage() {
  std::fprintf(stderr,
               "usage: itch_count FILE [--limit N] [--checksums] [--json OUT]\n"
               "       itch_count FILE --bench-reps K [--bench-json OUT]\n");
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
    if (s == "--limit") a.limit = std::strtoull(next(), nullptr, 10);
    else if (s == "--checksums") a.checksums = true;
    else if (s == "--json") a.json = next();
    else if (s == "--bench-reps") a.bench_reps = std::atoi(next());
    else if (s == "--bench-json") a.bench_json = next();
    else if (!s.empty() && s[0] == '-') usage();
    else a.file = s;
  }
  if (a.file.empty()) usage();
  return a;
}

std::string loadavg() {  // "1min 5min 15min" from /proc/loadavg, recorded next to every timing (my resource rules)
  std::ifstream f("/proc/loadavg");
  double a = 0, b = 0, c = 0;
  f >> a >> b >> c;
  char buf[64];
  std::snprintf(buf, sizeof buf, "[%.2f, %.2f, %.2f]", a, b, c);
  return buf;
}

// Share of the file's pages that sit in the page cache right now. mincore() on a file mapping reports page cache
// residency (not whether our page table maps them), which is what decides if a pass reads from RAM or disk.
double resident_fraction(const MappedFile& f) {
  const size_t page = 4096, chunk = size_t(256) << 20;
  std::vector<unsigned char> vec(chunk / page);
  size_t resident = 0, total = 0;
  for (size_t off = 0; off < f.size(); off += chunk) {
    const size_t len = std::min(chunk, f.size() - off);
    if (::mincore(const_cast<char*>(f.data()) + off, len, vec.data()) != 0) return -1;
    const size_t pages = (len + page - 1) / page;
    for (size_t i = 0; i < pages; ++i) resident += vec[i] & 1;
    total += pages;
  }
  return total ? double(resident) / double(total) : 1.0;
}

struct Rep {
  double wall_s, compute_s, load_before_1min, resident;
  long nivcsw;
  uint64_t messages;
};

template <bool kSums>
Rep run_rep(const MappedFile& f, Counts& c) {
  c = Counts{};
  const double res = resident_fraction(f);
  const std::string load = loadavg();
  rusage r0{}, r1{};
  ::getrusage(RUSAGE_SELF, &r0);
  const auto t0 = clk::now();
  const WalkStats w = walk(f, Counter<kSums>{c});
  const double wall = std::chrono::duration<double>(clk::now() - t0).count();
  ::getrusage(RUSAGE_SELF, &r1);
  return {wall, wall - double(w.populate_ns) * 1e-9, std::atof(load.c_str() + 1), res, r1.ru_nivcsw - r0.ru_nivcsw,
          w.messages};
}

// V0: nothing but the frame walk (read length, skip). Lower bound set by memory bandwidth.
Rep run_walk(const MappedFile& f, uint64_t& sink) {
  const double res = resident_fraction(f);
  const std::string load = loadavg();
  rusage r0{}, r1{};
  ::getrusage(RUSAGE_SELF, &r0);
  uint64_t bytes = 0;
  const auto t0 = clk::now();
  const WalkStats w = walk(f, [&](const char*, uint16_t len) { bytes += len; });
  const double wall = std::chrono::duration<double>(clk::now() - t0).count();
  ::getrusage(RUSAGE_SELF, &r1);
  sink = bytes;  // keeps the loop observable
  return {wall, wall - double(w.populate_ns) * 1e-9, std::atof(load.c_str() + 1), res, r1.ru_nivcsw - r0.ru_nivcsw,
          w.messages};
}

double median(std::vector<double> v) {
  std::sort(v.begin(), v.end());
  const size_t n = v.size();
  return n % 2 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

void print_variant(std::ostream& o, const char* name, const char* what, const std::vector<Rep>& reps, bool last) {
  std::vector<double> wall, comp, rate;
  for (const Rep& r : reps) {
    wall.push_back(r.wall_s);
    comp.push_back(r.compute_s);
    rate.push_back(double(r.messages) / r.wall_s);
  }
  const uint64_t n = reps.front().messages;
  const double mw = median(wall);
  o << "    \"" << name << "\": {\n      \"what\": \"" << what << "\",\n      \"messages\": " << n << ",\n";
  o << "      \"median_wall_s\": " << mw << ",\n      \"median_compute_s\": " << median(comp) << ",\n";
  o << "      \"median_ns_per_msg\": " << mw * 1e9 / double(n) << ",\n";
  o << "      \"median_msgs_per_s\": " << median(rate) << ",\n";
  o << "      \"min_wall_s\": " << *std::min_element(wall.begin(), wall.end()) << ",\n";
  o << "      \"max_wall_s\": " << *std::max_element(wall.begin(), wall.end()) << ",\n      \"reps\": [\n";
  for (size_t i = 0; i < reps.size(); ++i) {
    const Rep& r = reps[i];
    o << "        {\"wall_s\": " << r.wall_s << ", \"compute_s\": " << r.compute_s
      << ", \"msgs_per_s\": " << double(r.messages) / r.wall_s << ", \"load_1min_before\": " << r.load_before_1min
      << ", \"page_cache_resident\": " << r.resident << ", \"involuntary_ctx_switches\": " << r.nivcsw << "}"
      << (i + 1 < reps.size() ? ",\n" : "\n");
  }
  o << "      ]\n    }" << (last ? "\n" : ",\n");
}

int bench(const Args& a) {
  MappedFile f(a.file);
  std::vector<Rep> walk_reps, parse_reps;
  uint64_t sink = 0;
  Counts c;
  // One discarded pass first: warms caches, branch predictors and the page cache for the whole file.
  run_walk(f, sink);
  // Interleaved (walk, parse, walk, parse, ...) so a load spike hits both variants, not just one.
  for (int i = 0; i < a.bench_reps; ++i) {
    walk_reps.push_back(run_walk(f, sink));
    parse_reps.push_back(run_rep<true>(f, c));
    std::fprintf(stderr, "rep %d: walk %.3f s, parse %.3f s, load %s\n", i, walk_reps.back().wall_s,
                 parse_reps.back().wall_s, loadavg().c_str());
  }
  rusage ru{};
  ::getrusage(RUSAGE_SELF, &ru);
  uint64_t chk = 0;  // printed so the parse pass cannot be optimised away
  for (const Sums& s : c.sums) chk += s.timestamp + s.ref + s.shares + s.price;
  std::ostream* o = &std::cout;
  std::ofstream file;
  if (!a.bench_json.empty()) {
    file.open(a.bench_json);
    o = &file;
  }
  *o << "{\n  \"file\": \"" << a.file << "\",\n  \"reps\": " << a.bench_reps
     << ",\n  \"core_pinning\": \"run under taskset -c 2\",\n  \"load_after\": " << loadavg()
     << ",\n  \"peak_rss_kb\": " << ru.ru_maxrss << ",\n  \"parse_checksum\": " << chk << ",\n  \"walk_bytes\": " << sink
     << ",\n  \"variants\": {\n";
  print_variant(*o, "V0_walk", "read the 2-byte length and skip: memory-bandwidth floor", walk_reps, false);
  print_variant(*o, "V1_parse", "decode every field of every message into per-type sums, no book", parse_reps, true);
  *o << "  }\n}\n";
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  const Args a = parse_args(argc, argv);
  try {
    if (a.bench_reps > 0) return bench(a);
    MappedFile f(a.file);
    Counts c;
    WalkStats w;
    const auto t0 = clk::now();
    w = a.checksums ? walk(f, Counter<true>{c}, a.limit) : walk(f, Counter<false>{c}, a.limit);
    const double s = std::chrono::duration<double>(clk::now() - t0).count();
    std::fprintf(stderr, "%llu messages in %.3f s (%.1f M msg/s), %llu bytes, load %s\n", (unsigned long long)c.total, s,
                 double(c.total) / s * 1e-6, (unsigned long long)w.bytes, loadavg().c_str());
    if (!a.json.empty()) {
      std::ofstream o(a.json);
      write_json(o, c, w, a.checksums);
    } else {
      write_json(std::cout, c, w, a.checksums);
    }
  } catch (const std::exception& e) {
    std::fprintf(stderr, "error: %s\n", e.what());
    return 1;
  }
  return 0;
}
