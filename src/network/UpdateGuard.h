#pragma once

#include <cstdint>

// Takes a firmware update back when it keeps crashing. A build that has not yet proved
// itself on this device (a minute up, or a normal sleep) is on trial, however it was
// installed; each of its boots counts. A crash loop that reaches the limit switches back
// to the other app slot (the firmware it replaced) and remembers the build, so automatic
// updates never take it again. State lives in NVS, which survives crashes and power-off.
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
  uint8_t boots;  // trial boots counted, this one included
  bool rollBack;
};

// What this boot of `build` does, given the stored state: pure, for tests.
constexpr BootDecision decide(const int32_t build, const Stored& stored) {
  if (build <= 0 || build == stored.proven) return {false, 0, false};
  const uint8_t before = stored.trialBuild == build ? stored.boots : 0;
  const uint8_t boots = before < UINT8_MAX ? static_cast<uint8_t>(before + 1) : UINT8_MAX;
  return {true, boots, boots > MAX_TRIAL_BOOTS};
}

// First thing in setup(): counts a trial boot and rolls back a crash loop.
void onBoot();
// The running firmware has proved itself; cheap to call often.
void markGood();
// A release that was rolled back on this device.
bool isRejected(int build);

}  // namespace update_guard
