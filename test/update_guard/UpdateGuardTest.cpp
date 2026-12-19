#include <gtest/gtest.h>

#include "network/UpdateGuard.h"

using update_guard::decide;
using update_guard::MAX_TRIAL_BOOTS;
using update_guard::Stored;

TEST(UpdateGuard, ProvenBuildIsNotOnTrial) {
  const auto d = decide(140, Stored{140, 140, 2}, true);
  EXPECT_FALSE(d.onTrial);
  EXPECT_FALSE(d.rollBack);
}

TEST(UpdateGuard, UnnumberedBuildIsNeverOnTrial) {
  EXPECT_FALSE(decide(0, Stored{}, true).onTrial);
  EXPECT_FALSE(decide(-1, Stored{}, true).onTrial);
}

TEST(UpdateGuard, CountsBelongToOneBuild) {
  // Crashes counted for another build do not carry over.
  const auto d = decide(140, Stored{138, 139, 3}, true);
  EXPECT_TRUE(d.onTrial);
  EXPECT_EQ(d.boots, 1);
  EXPECT_FALSE(d.rollBack);
}

TEST(UpdateGuard, WakesAndRestartsDoNotCount) {
  // Deep-sleep wakes, software restarts and power-on are not crashes.
  Stored stored{138, 140, 2};
  for (int i = 0; i < 10; ++i) {
    const auto d = decide(140, stored, false);
    EXPECT_TRUE(d.onTrial);
    EXPECT_EQ(d.boots, 2);
    EXPECT_FALSE(d.rollBack);
  }
  EXPECT_EQ(decide(141, Stored{138, 140, 3}, false).boots, 0);
}

TEST(UpdateGuard, RollsBackOnlyAfterTheLimit) {
  Stored stored{138, 140, 0};
  for (uint8_t crash = 1; crash <= MAX_TRIAL_BOOTS; ++crash) {
    const auto d = decide(140, stored, true);
    EXPECT_EQ(d.boots, crash);
    EXPECT_FALSE(d.rollBack) << "crash " << int(crash);
    stored.boots = d.boots;
  }
  EXPECT_TRUE(decide(140, stored, true).rollBack);
}

TEST(UpdateGuard, CountDoesNotWrap) {
  const auto d = decide(140, Stored{138, 140, UINT8_MAX}, true);
  EXPECT_EQ(d.boots, UINT8_MAX);
  EXPECT_TRUE(d.rollBack);
}
