#pragma once
// Heap allocation counter. Linking src/alloc_counter.cpp replaces the global operator new, so every C++ allocation
// of the program (std::vector growth included) is counted. This turns the claim "no heap allocation on the hot
// path" into a number: read the counter before and after a stretch of messages and the difference must be 0.
#include <cstdint>

namespace itch {

// Total calls to any operator new since the program started. Defined in src/alloc_counter.cpp.
uint64_t allocation_count();

}  // namespace itch
