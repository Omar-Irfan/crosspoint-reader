#include <gtest/gtest.h>

#include "network/UpdateGuard.h"

using update_guard::decide;
using update_guard::MAX_TRIAL_BOOTS;
using update_guard::Stored;

TEST(UpdateGuard, ProvenBuildIsNotOnTrial) {
  const auto d = decide(140, Stored{140, 140, 2});
  EXPECT_FALSE(d.onTrial);
  EXPECT_FALSE(d.rollBack);
}

TEST(UpdateGuard, UnnumberedBuildIsNeverOnTrial) {
  EXPECT_FALSE(decide(0, Stored{}).onTrial);
  EXPECT_FALSE(decide(-1, Stored{}).onTrial);
}

TEST(UpdateGuard, FirstBootOfANewBuildStartsCounting) {
  // Leftover boots from another build do not count.
  const auto d = decide(140, Stored{138, 139, 3});
  EXPECT_TRUE(d.onTrial);
  EXPECT_EQ(d.boots, 1);
  EXPECT_FALSE(d.rollBack);
}

TEST(UpdateGuard, FirstGuardedBootIsOnTrial) {
  const auto d = decide(138, Stored{});
  EXPECT_TRUE(d.onTrial);
  EXPECT_EQ(d.boots, 1);
}

TEST(UpdateGuard, RollsBackOnlyAfterTheLimit) {
  Stored stored{138, 140, 0};
  for (uint8_t boot = 1; boot <= MAX_TRIAL_BOOTS; ++boot) {
    const auto d = decide(140, stored);
    EXPECT_EQ(d.boots, boot);
    EXPECT_FALSE(d.rollBack) << "boot " << int(boot);
    stored.boots = d.boots;
  }
  EXPECT_TRUE(decide(140, stored).rollBack);
}

TEST(UpdateGuard, CountDoesNotWrap) {
  const auto d = decide(140, Stored{138, 140, UINT8_MAX});
  EXPECT_EQ(d.boots, UINT8_MAX);
  EXPECT_TRUE(d.rollBack);
}
