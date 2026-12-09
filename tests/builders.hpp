#pragma once
// Hand-built ITCH 5.0 payloads for the tests. Every byte is written in big-endian order, field by field, exactly as
// the spec tables list the fields. Nothing here comes from the NASDAQ file, and nothing here uses the decoders under
// test: a decoder that reads the wrong offset fails the tests instead of agreeing with its own bug.
#include <cstdint>
#include <string>

namespace tb {

class Buf {
 public:
  Buf& u8(uint8_t v) { s_.push_back(char(v)); return *this; }
  Buf& ch(char v) { return u8(uint8_t(v)); }
  Buf& be(uint64_t v, int bytes) {
    for (int i = bytes - 1; i >= 0; --i) s_.push_back(char((v >> (8 * i)) & 0xff));
    return *this;
  }
  Buf& u16(uint64_t v) { return be(v, 2); }
  Buf& u32(uint64_t v) { return be(v, 4); }
  Buf& u48(uint64_t v) { return be(v, 6); }
  Buf& u64(uint64_t v) { return be(v, 8); }
  Buf& alpha(const std::string& t, size_t n) {  // left-justified, space padded (Data Types)
    std::string x = t;
    x.resize(n, ' ');
    s_ += x;
    return *this;
  }
  const std::string& str() const { return s_; }

 private:
  std::string s_;
};

// Header: type, stock locate, tracking number, 48-bit timestamp (11 bytes).
inline Buf head(char type, uint16_t locate, uint64_t ts = 1) {
  Buf b;
  b.ch(type).u16(locate).u16(0).u48(ts);
  return b;
}

inline std::string dir(uint16_t loc, const std::string& stock) {  // R, 39 bytes
  return head('R', loc).alpha(stock, 8).ch('Q').ch('N').u32(100).ch('Y').ch('C').alpha("Z ", 2)
      .ch('P').ch('N').ch('N').ch('1').ch('N').u32(0).ch('N').str();
}
inline std::string state(uint16_t loc, const std::string& stock, char st) {  // H, 25 bytes
  return head('H', loc).alpha(stock, 8).ch(st).ch(' ').alpha("", 4).str();
}
inline std::string add(uint16_t loc, uint64_t ref, char side, uint32_t shares, uint32_t price, uint64_t ts = 1) {  // A, 36
  return head('A', loc, ts).u64(ref).ch(side).u32(shares).alpha("TEST", 8).u32(price).str();
}
inline std::string addf(uint16_t loc, uint64_t ref, char side, uint32_t shares, uint32_t price) {  // F, 40
  return head('F', loc).u64(ref).ch(side).u32(shares).alpha("TEST", 8).u32(price).alpha("GSCO", 4).str();
}
inline std::string exec(uint16_t loc, uint64_t ref, uint32_t shares) {  // E, 31
  return head('E', loc).u64(ref).u32(shares).u64(777).str();
}
inline std::string execp(uint16_t loc, uint64_t ref, uint32_t shares, uint32_t exec_price) {  // C, 36
  return head('C', loc).u64(ref).u32(shares).u64(778).ch('Y').u32(exec_price).str();
}
inline std::string cancel(uint16_t loc, uint64_t ref, uint32_t shares) {  // X, 23
  return head('X', loc).u64(ref).u32(shares).str();
}
inline std::string del(uint16_t loc, uint64_t ref) {  // D, 19
  return head('D', loc).u64(ref).str();
}
inline std::string repl(uint16_t loc, uint64_t ref, uint64_t new_ref, uint32_t shares, uint32_t price) {  // U, 35
  return head('U', loc).u64(ref).u64(new_ref).u32(shares).u32(price).str();
}

}  // namespace tb
