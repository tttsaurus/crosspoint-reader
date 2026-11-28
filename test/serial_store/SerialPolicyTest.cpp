#include <gtest/gtest.h>

#include "SerialPolicy.h"

using namespace SerialReader;

TEST(SerialPolicy, UsesSeparateInternalAndPsramWatermarks) {
  ResourceSnapshot enough{128 * 1024, 48 * 1024, 2 * 1024 * 1024, 512 * 1024};
  EXPECT_TRUE(Policy::admit(enough, false).allowRequested);
  enough.internalLargest = 48 * 1024 - 1;
  EXPECT_FALSE(Policy::admit(enough, false).allowRequested);
  enough.internalLargest = 48 * 1024;
  enough.psramLargest = 512 * 1024 - 1;
  EXPECT_FALSE(Policy::admit(enough, false).allowRequested);
}

TEST(SerialPolicy, AppliesHysteresisAndHardStopThresholds) {
  ResourceSnapshot between{110 * 1024, 40 * 1024, 1500 * 1024, 300 * 1024};
  EXPECT_TRUE(Policy::admit(between, true).allowPrefetch);
  EXPECT_FALSE(Policy::admit(between, false).allowPrefetch);
  between.internalFree = 96 * 1024 - 1;
  EXPECT_FALSE(Policy::admit(between, true).allowRequested);
}

TEST(SerialPolicy, EnforcesBothCacheQuotasWithoutOverflow) {
  CacheLimits limits;
  EXPECT_TRUE(Policy::canFit(limits.globalBytes - 1024, limits.perBookBytes - 1024, 1024, limits));
  EXPECT_FALSE(Policy::canFit(limits.globalBytes, 0, 1, limits));
  EXPECT_FALSE(Policy::canFit(0, limits.perBookBytes, 1, limits));
  EXPECT_FALSE(Policy::canFit(0, 0, UINT64_MAX, limits));
}

TEST(SerialPolicy, PreservesConfiguredSdReserveOrFivePercent) {
  CacheLimits limits;
  EXPECT_EQ(Policy::sdReserve(1000ULL * 1024 * 1024, limits), 64ULL * 1024 * 1024);
  EXPECT_EQ(Policy::sdReserve(100ULL * 1024 * 1024, limits), 64ULL * 1024 * 1024);
}
