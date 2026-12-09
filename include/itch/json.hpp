#pragma once
// Tiny JSON writer for the result files: nested objects, numbers, strings, bools. Keys are written in the order
// they are added, two-space indent. No escaping beyond quotes and backslashes: keys and strings here are plain ASCII.
#include <cstdint>
#include <ostream>
#include <string>
#include <vector>

namespace itch {

class Json {
 public:
  explicit Json(std::ostream& o) : o_(o) { o_ << "{"; first_.push_back(true); }
  ~Json() { end_all(); }
  Json& obj(const std::string& key) { sep(); key_(key); o_ << "{"; first_.push_back(true); return *this; }
  Json& end() { close(); return *this; }
  Json& kv(const std::string& key, uint64_t v) { sep(); key_(key); o_ << v; return *this; }
  Json& kv(const std::string& key, int64_t v) { sep(); key_(key); o_ << v; return *this; }
  Json& kv(const std::string& key, unsigned v) { return kv(key, uint64_t(v)); }
  Json& kv(const std::string& key, int v) { return kv(key, int64_t(v)); }
  Json& kv(const std::string& key, double v) { sep(); key_(key); o_ << v; return *this; }
  Json& kv(const std::string& key, bool v) { sep(); key_(key); o_ << (v ? "true" : "false"); return *this; }
  Json& kv(const std::string& key, const std::string& v) { sep(); key_(key); str(v); return *this; }
  Json& kv(const std::string& key, const char* v) { return kv(key, std::string(v)); }

 private:
  void indent() { o_ << '\n' << std::string(first_.size() * 2, ' '); }
  void sep() {
    if (!first_.back()) o_ << ',';
    first_.back() = false;
    indent();
  }
  void key_(const std::string& k) { str(k); o_ << ": "; }
  void str(const std::string& s) {
    o_ << '"';
    for (char c : s) {
      if (c == '"' || c == '\\') o_ << '\\';
      o_ << c;
    }
    o_ << '"';
  }
  void close() {
    const bool empty = first_.back();
    first_.pop_back();
    if (!empty) o_ << '\n' << std::string(first_.size() * 2, ' ');
    o_ << "}";
  }
  void end_all() {
    while (!first_.empty()) close();
    o_ << '\n';
  }
  std::ostream& o_;
  std::vector<bool> first_;
};

}  // namespace itch
