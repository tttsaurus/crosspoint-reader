#include <gtest/gtest.h>

#include "FileWriteBudget.h"

TEST(SerialFileBudget, BoundsAppendAndAllowsHeaderOverwrite) {
  FileWriteBudget budget;
  budget.set(1024);
  EXPECT_TRUE(budget.admit(1000, 24));
  EXPECT_TRUE(budget.admit(0, 20));
  EXPECT_FALSE(budget.admit(1000, 25));
  EXPECT_TRUE(budget.wasRejected());
}
TEST(SerialFileBudget, RejectsOverflowAndResetsOnlyExplicitly) {
  FileWriteBudget budget;
  budget.set(1024);
  EXPECT_FALSE(budget.admit(UINT64_MAX, SIZE_MAX));
  EXPECT_TRUE(budget.wasRejected());
  budget.set(0);
  EXPECT_FALSE(budget.wasRejected());
  EXPECT_TRUE(budget.admit(UINT64_MAX, SIZE_MAX));
}
