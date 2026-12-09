// Tests of the measurement code itself: a benchmark whose percentiles are wrong is worse than none.
#include <gtest/gtest.h>

#include "itch/timing.hpp"

using namespace itch;

TEST(Histogram, NearestRankPercentilesOfOneToHundred) {
  Histogram h(1000);
  for (uint64_t v = 1; v <= 100; ++v) h.add(v);
  EXPECT_EQ(h.count(), 100u);
  EXPECT_EQ(h.percentile(0.5), 50u);    // the 50th of 100 sorted values
  EXPECT_EQ(h.percentile(0.99), 99u);   // the 99th
  EXPECT_EQ(h.percentile(0.999), 100u); // ceil(0.999 * 100) = 100th
  EXPECT_EQ(h.percentile(1.0), 100u);
  EXPECT_EQ(h.max(), 100u);
  EXPECT_DOUBLE_EQ(h.mean(), 50.5);
}

TEST(Histogram, RepeatedValuesAndTheTail) {
  Histogram h(1000);
  for (int i = 0; i < 990; ++i) h.add(10);
  for (int i = 0; i < 9; ++i) h.add(500);
  h.add(900);
  EXPECT_EQ(h.percentile(0.5), 10u);
  EXPECT_EQ(h.percentile(0.99), 10u);    // 990 of 1000 samples are <= 10, so rank 990 is still 10
  EXPECT_EQ(h.percentile(0.995), 500u);  // rank 995
  EXPECT_EQ(h.percentile(0.999), 500u);  // rank 999
  EXPECT_EQ(h.percentile(1.0), 900u);
}

TEST(Histogram, OverflowBinKeepsTheMaxAndEmptyIsZero) {
  Histogram h(16);
  EXPECT_EQ(h.percentile(0.5), 0u);
  for (int i = 0; i < 99; ++i) h.add(3);
  h.add(123456789);  // far past the last bin
  EXPECT_EQ(h.percentile(0.5), 3u);
  EXPECT_EQ(h.percentile(1.0), 123456789u) << "a value in the overflow bin reports the exact max, not the bin index";
  EXPECT_EQ(h.max(), 123456789u);
}

TEST(Tsc, CountsUpAndCalibratesToAPlausibleFrequency) {
  const uint64_t a = tsc_begin();
  const uint64_t b = tsc_end();
  EXPECT_GT(b, a);
  const double hz = calibrate_tsc_hz(50);
  EXPECT_GT(hz, 5e8);  // 0.5 GHz .. 10 GHz: catches a wrong unit, not a wrong CPU
  EXPECT_LT(hz, 1e10);
}
