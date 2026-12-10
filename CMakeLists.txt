cmake_minimum_required(VERSION 3.20)
project(itch_order_book CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# -O3 -march=native: the numbers in the README are for the CPU they were measured on (no AVX-512 code anywhere).
# -g keeps symbols so callgrind can attribute cost to source lines; it does not change the generated code.
set(CMAKE_CXX_FLAGS_RELEASE "-O3 -march=native -g -DNDEBUG")
add_compile_options(-Wall -Wextra)

option(ITCH_SANITIZE "build with AddressSanitizer + UBSan" OFF)
option(ITCH_GPROF "build with -pg for gprof" OFF)
if(ITCH_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()
if(ITCH_GPROF)
  add_compile_options(-pg)
  add_link_options(-pg)
endif()

# Header-only core: everything in include/itch is inline.
add_library(itch_core INTERFACE)
target_include_directories(itch_core INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)

add_executable(itch_count src/itch_count.cpp)
target_link_libraries(itch_count PRIVATE itch_core)

# alloc_counter.cpp replaces the global operator new with a counting one. It is linked only into the programs and
# tests that report allocation counts, never into the plain library.
add_library(itch_alloc_counter STATIC src/alloc_counter.cpp)
target_link_libraries(itch_alloc_counter PUBLIC itch_core)

add_executable(itch_book src/itch_book.cpp)
target_link_libraries(itch_book PRIVATE itch_core itch_alloc_counter)

# The benchmark harness (M4). itch_bench_sections is the same program built with -DITCH_SECTIONS: it adds rdtsc
# section timers inside the book (order map, price levels) for the profile; its numbers are never benchmark numbers.
add_executable(itch_bench src/itch_bench.cpp)
target_link_libraries(itch_bench PRIVATE itch_core itch_alloc_counter)
add_executable(itch_bench_sections src/itch_bench.cpp)
target_compile_definitions(itch_bench_sections PRIVATE ITCH_SECTIONS)
target_link_libraries(itch_bench_sections PRIVATE itch_core itch_alloc_counter)

# Same benchmark with write-intent prefetch (prefetchw) for the order slot: failed attempt 2 in PERF_LOG.md.
add_executable(itch_bench_pfw src/itch_bench.cpp)
target_compile_definitions(itch_bench_pfw PRIVATE ITCH_PF_RW=1)
target_link_libraries(itch_bench_pfw PRIVATE itch_core itch_alloc_counter)

# Callgrind build: same program with client requests that switch instrumentation on at a chosen message (needs the
# valgrind headers, found under CMAKE_PREFIX_PATH or the system include path; skipped when they are missing).
find_path(VALGRIND_INCLUDE_DIR valgrind/callgrind.h)
if(VALGRIND_INCLUDE_DIR)
  add_executable(itch_bench_callgrind src/itch_bench.cpp)
  target_compile_definitions(itch_bench_callgrind PRIVATE ITCH_CALLGRIND)
  target_include_directories(itch_bench_callgrind PRIVATE ${VALGRIND_INCLUDE_DIR})
  target_link_libraries(itch_bench_callgrind PRIVATE itch_core itch_alloc_counter)
endif()

# GoogleTest and Google Benchmark: use installed copies (CMAKE_PREFIX_PATH), else download the same versions.
include(FetchContent)
find_package(GTest QUIET)
if(NOT GTest_FOUND)
  FetchContent_Declare(googletest URL https://github.com/google/googletest/archive/refs/tags/v1.17.0.tar.gz)
  FetchContent_MakeAvailable(googletest)
endif()
find_package(benchmark QUIET)
if(NOT benchmark_FOUND)
  set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
  set(BENCHMARK_ENABLE_GTEST_TESTS OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(benchmark URL https://github.com/google/benchmark/archive/refs/tags/v1.9.4.tar.gz)
  FetchContent_MakeAvailable(benchmark)
endif()

enable_testing()
add_executable(test_messages tests/test_messages.cpp)
target_link_libraries(test_messages PRIVATE itch_core GTest::gtest_main)
# add_test, not gtest_discover_tests: discovery runs the binary at build time, which crashed under ASan when
# launched from cmake -P on this host (the binary itself passes). One ctest entry per executable is enough.
add_test(NAME test_messages COMMAND test_messages)

add_executable(test_order_map tests/test_order_map.cpp)
target_link_libraries(test_order_map PRIVATE itch_core GTest::gtest_main)
add_test(NAME test_order_map COMMAND test_order_map)

add_executable(test_book tests/test_book.cpp)
target_link_libraries(test_book PRIVATE itch_core GTest::gtest_main)
add_test(NAME test_book COMMAND test_book)

add_executable(test_differential tests/test_differential.cpp)
target_link_libraries(test_differential PRIVATE itch_core GTest::gtest_main)
add_test(NAME test_differential COMMAND test_differential)

# test_alloc links the counting operator new, so it is a separate executable from the other tests.
add_executable(test_alloc tests/test_alloc.cpp)
target_link_libraries(test_alloc PRIVATE itch_core itch_alloc_counter GTest::gtest_main)
add_test(NAME test_alloc COMMAND test_alloc)

add_executable(test_scan tests/test_scan.cpp)
target_link_libraries(test_scan PRIVATE itch_core GTest::gtest_main)
add_test(NAME test_scan COMMAND test_scan)

add_executable(test_lookahead tests/test_lookahead.cpp)
target_link_libraries(test_lookahead PRIVATE itch_core GTest::gtest_main)
add_test(NAME test_lookahead COMMAND test_lookahead)

add_executable(test_timing tests/test_timing.cpp)
target_link_libraries(test_timing PRIVATE itch_core GTest::gtest_main)
add_test(NAME test_timing COMMAND test_timing)

add_test(NAME hotpath_words COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_hotpath_words.sh)

add_executable(micro_bench bench/micro_bench.cpp)
target_link_libraries(micro_bench PRIVATE itch_core benchmark::benchmark benchmark::benchmark_main)

add_executable(scan_probe bench/scan_probe.cpp)
target_link_libraries(scan_probe PRIVATE itch_core)
