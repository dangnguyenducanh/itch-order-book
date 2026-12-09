#pragma once
// Big-endian loads for ITCH 5.0 fields ("Data Types": all integers are big-endian, unsigned).
//
// Why memcpy + bswap and not a cast to a packed struct: casting a char buffer to a wider type breaks alignment
// and strict-aliasing rules (undefined behaviour). memcpy of a constant size compiles to one unaligned mov,
// and __builtin_bswap compiles to one bswap/movbe. std::byteswap would do the same but is C++23.
#include <cstdint>
#include <cstring>

namespace itch {

inline uint16_t be16(const char* p) {
  uint16_t v;
  std::memcpy(&v, p, 2);
  return __builtin_bswap16(v);
}

inline uint32_t be32(const char* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  return __builtin_bswap32(v);
}

inline uint64_t be64(const char* p) {
  uint64_t v;
  std::memcpy(&v, p, 8);
  return __builtin_bswap64(v);
}

// 6-byte timestamp (nanoseconds since midnight). A day is 8.64e13 ns, so it needs more than 32 bits.
inline uint64_t be48(const char* p) { return (uint64_t(be16(p)) << 32) | be32(p + 2); }

}  // namespace itch
