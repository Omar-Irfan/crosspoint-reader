#pragma once

#include <cstdint>

// Rolls back a firmware update that keeps crashing. A build that has not yet proved
// itself on this device (a minute up, or a normal sleep) is on trial, however it was
// installed; each crash or watchdog reset counts, other resets (wake, restart, power-on)
// do not. On the crash after MAX_TRIAL_BOOTS it switches back to the other app slot, if
// a build that ran with this guard is still there, and remembers the build so update
// checks skip it until a newer release. State lives in NVS, which survives crashes and
// power-off.
namespace update_guard {

constexpr uint8_t MAX_TRIAL_BOOTS = 3;
constexpr unsigned long PROVEN_UPTIME_MS = 60 * 1000;

struct Stored {
  int32_t proven = 0;      // last build that proved itself
  int32_t trialBuild = 0;  // build the boot count belongs to
  uint8_t boots = 0;
};

struct BootDecision {
  bool onTrial;
  uint8_t boots;  // crashes counted, this boot's reset included
  bool rollBack;
};

// What this boot of `build` does, given the stored state and whether the last reset was
// a crash: pure, for tests.
constexpr BootDecision decide(const int32_t build, const Stored& stored, const bool crashed) {
  if (build <= 0 || build == stored.proven) return {false, 0, false};
  const uint8_t before = stored.trialBuild == build ? stored.boots : 0;
  const uint8_t boots = crashed && before < UINT8_MAX ? static_cast<uint8_t>(before + 1) : before;
  return {true, boots, boots > MAX_TRIAL_BOOTS};
}

// Early in setup(): counts a crash of a build on trial and rolls back a crash loop.
void onBoot();
// The running firmware has proved itself; cheap to call often.
void markGood();
// A release that was rolled back on this device.
bool isRejected(int build);
// Before an installer writes the app slot with this partition label: its old build is gone.
void forgetSlot(const char* label);

}  // namespace update_guard
