#pragma once
// Message counting and field checksums over a BinaryFILE walk (milestone M1).
//
// Why checksums and not only counts: counts catch framing mistakes, but a wrong field offset (say the price read
// from byte 31 instead of 32) leaves every count intact. Summing each decoded field mod 2^64 per message type
// and comparing with an independent Python parser (tools/itch_count.py) catches wrong offsets, wrong byte order
// and wrong widths. Both programs write the same JSON, byte for byte.
#include <array>
#include <cstdint>
#include <ostream>

#include "itch/messages.hpp"
#include "itch/reader.hpp"

namespace itch {

// Which fields each type contributes to the checksum. The Python parser holds the same table.
//   timestamp, locate: every type.  ref: A F E C X D U P.  new_ref: U.
//   shares: A F E C X U P Q.        price: A F C U P Q (for C this is the execution price).
struct Sums {
  uint64_t timestamp = 0, locate = 0, ref = 0, new_ref = 0, shares = 0, price = 0;
};

struct Counts {
  uint64_t total = 0;       // frames seen, good or bad
  uint64_t mismatch = 0;    // known type but payload length differs from the spec table
  uint64_t unknown = 0;     // type byte is not one of the 23 ITCH 5.0 types
  uint64_t max_ref = 0;     // largest order reference number created (A, F ref; U new ref)
  uint32_t max_locate = 0;  // largest stock locate seen
  int last_type = -1;       // type byte of the last frame, -1 when there was none
  int last_event = -1;      // event code of the last System Event ('S') message
  std::array<uint64_t, 256> count{};  // by type byte; only frames with the right length
  std::array<Sums, 256> sums{};       // filled only when kSums
};

// Handler for walk(). kSums = false is the pure counting pass, true also decodes the fields (the "parse only"
// variant V1 of the benchmark matrix). Both read the same bytes, so the second costs only the decoding.
template <bool kSums>
struct Counter {
  Counts& c;

  void operator()(const char* p, uint16_t len) {
    ++c.total;
    const uint8_t t = static_cast<uint8_t>(p[0]);
    c.last_type = t;
    const size_t want = kSize[t];
    if (want == 0) {
      ++c.unknown;
      return;
    }
    if (len != want) {  // never decode a frame whose length disagrees with the spec: offsets may run past it
      ++c.mismatch;
      return;
    }
    ++c.count[t];
    const Msg m(p);
    const uint16_t loc = m.locate();
    if (loc > c.max_locate) c.max_locate = loc;
    if constexpr (kSums) {
      Sums& s = c.sums[t];
      s.timestamp += m.timestamp();
      s.locate += loc;
    }
    switch (t) {
      case 'A':
      case 'F': {
        const AddOrder a(p);  // F has the same offsets for every field A has
        const uint64_t ref = a.ref();
        if (ref > c.max_ref) c.max_ref = ref;
        if constexpr (kSums) {
          Sums& s = c.sums[t];
          s.ref += ref;
          s.shares += a.shares();
          s.price += a.price();
        }
        break;
      }
      case 'U': {
        const OrderReplace u(p);
        const uint64_t nr = u.new_ref();
        if (nr > c.max_ref) c.max_ref = nr;
        if constexpr (kSums) {
          Sums& s = c.sums[t];
          s.ref += u.ref();
          s.new_ref += nr;
          s.shares += u.shares();
          s.price += u.price();
        }
        break;
      }
      case 'E':
        if constexpr (kSums) {
          const OrderExecuted e(p);
          Sums& s = c.sums[t];
          s.ref += e.ref();
          s.shares += e.shares();
        }
        break;
      case 'C':
        if constexpr (kSums) {
          const OrderExecutedPrice e(p);
          Sums& s = c.sums[t];
          s.ref += e.ref();
          s.shares += e.shares();
          s.price += e.price();
        }
        break;
      case 'X':
        if constexpr (kSums) {
          const OrderCancel x(p);
          Sums& s = c.sums[t];
          s.ref += x.ref();
          s.shares += x.shares();
        }
        break;
      case 'D':
        if constexpr (kSums) c.sums[t].ref += OrderDelete(p).ref();
        break;
      case 'P':
        if constexpr (kSums) {
          const Trade tr(p);
          Sums& s = c.sums[t];
          s.ref += tr.ref();
          s.shares += tr.shares();
          s.price += tr.price();
        }
        break;
      case 'Q':
        if constexpr (kSums) {
          const CrossTrade q(p);
          Sums& s = c.sums[t];
          s.shares += q.shares();
          s.price += q.price();
        }
        break;
      case 'S':
        c.last_event = static_cast<uint8_t>(SystemEvent(p).event_code());
        break;
      default:
        break;
    }
  }
};

// Printable type bytes as themselves, anything else as 0xNN, so the JSON stays plain ASCII.
inline void put_char(std::ostream& o, int c) {
  if (c < 0) {
    o << "null";
  } else if (c >= 0x21 && c <= 0x7e && c != '"' && c != '\\') {
    o << '"' << static_cast<char>(c) << '"';
  } else {
    static const char* hex = "0123456789abcdef";
    o << "\"0x" << hex[c >> 4] << hex[c & 15] << '"';
  }
}

inline bool has_ref(int t) { return t == 'A' || t == 'F' || t == 'E' || t == 'C' || t == 'X' || t == 'D' || t == 'U' || t == 'P'; }
inline bool has_shares(int t) { return t == 'A' || t == 'F' || t == 'E' || t == 'C' || t == 'X' || t == 'U' || t == 'P' || t == 'Q'; }
inline bool has_price(int t) { return t == 'A' || t == 'F' || t == 'C' || t == 'U' || t == 'P' || t == 'Q'; }

// Same bytes as Python's json.dumps(obj, sort_keys=True, indent=2) + "\n" for the object built in
// tools/itch_count.py. Keys are written in ASCII order by hand.
inline void write_json(std::ostream& o, const Counts& c, const WalkStats& w, bool with_sums) {
  o << "{\n";
  o << "  \"bytes\": " << w.bytes << ",\n";
  o << "  \"end_of_session\": " << (w.end_of_session ? "true" : "false") << ",\n";
  o << "  \"frame_length_mismatches\": " << c.mismatch << ",\n";
  o << "  \"last_system_event\": ";
  put_char(o, c.last_event);
  o << ",\n  \"last_type\": ";
  put_char(o, c.last_type);
  o << ",\n  \"max_locate\": " << c.max_locate << ",\n";
  o << "  \"max_ref\": " << c.max_ref << ",\n";
  o << "  \"total\": " << c.total << ",\n";
  o << "  \"truncated\": " << (w.truncated ? "true" : "false") << ",\n";
  o << "  \"types\": {";
  bool first = true;
  for (int t = 0; t < 256; ++t) {
    if (c.count[t] == 0) continue;
    o << (first ? "\n    " : ",\n    ");
    first = false;
    put_char(o, t);
    o << ": {\n      \"count\": " << c.count[t];
    if (with_sums) {
      const Sums& s = c.sums[t];
      // keys in ASCII order: sum_locate, sum_new_ref, sum_price, sum_ref, sum_shares, sum_timestamp
      o << ",\n      \"sum_locate\": " << s.locate;
      if (t == 'U') o << ",\n      \"sum_new_ref\": " << s.new_ref;
      if (has_price(t)) o << ",\n      \"sum_price\": " << s.price;
      if (has_ref(t)) o << ",\n      \"sum_ref\": " << s.ref;
      if (has_shares(t)) o << ",\n      \"sum_shares\": " << s.shares;
      o << ",\n      \"sum_timestamp\": " << s.timestamp;
    }
    o << "\n    }";
  }
  o << (first ? "},\n" : "\n  },\n");
  o << "  \"unknown_types\": " << c.unknown << "\n}\n";
}

}  // namespace itch
