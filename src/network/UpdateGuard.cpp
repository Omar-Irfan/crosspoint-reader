#include "UpdateGuard.h"

#if defined(CROSSPOINT_KINDLE_NATIVE)
// kindle_ota.cpp, with the rest of the Kindle updater.
#elif defined(SIMULATOR)

namespace update_guard {
void onBoot() {}
void markGood() {}
bool isRejected(int) { return false; }
void forgetSlot(const char*) {}
}  // namespace update_guard

#else

#include <Logging.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include <nvs.h>

#include <string>

#include "OtaBootSwitch.h"
#include "OtaUpdater.h"

namespace update_guard {
namespace {
constexpr char NAMESPACE[] = "upd_guard";

bool onTrial = false;
int32_t rejected = 0;

// Which build each app slot holds, recorded by the build itself when it runs.
std::string slotKey(const char* label) { return std::string("s_") + label; }

bool saveValue(const char* key, const int32_t value) {
  nvs_handle_t handle;
  if (nvs_open(NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) return false;
  const bool ok = nvs_set_i32(handle, key, value) == ESP_OK && nvs_commit(handle) == ESP_OK;
  nvs_close(handle);
  return ok;
}

int32_t loadValue(const char* key) {
  int32_t value = 0;
  nvs_handle_t handle;
  if (nvs_open(NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
    nvs_get_i32(handle, key, &value);
    nvs_close(handle);
  }
  return value;
}

bool save(const char* key, const int32_t value, const uint8_t boots) {
  nvs_handle_t handle;
  if (nvs_open(NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) {
    LOG_ERR("GUARD", "NVS open failed");
    return false;
  }
  const bool ok = nvs_set_i32(handle, key, value) == ESP_OK && nvs_set_u8(handle, "boots", boots) == ESP_OK &&
                  nvs_commit(handle) == ESP_OK;
  nvs_close(handle);
  if (!ok) LOG_ERR("GUARD", "NVS write failed");
  return ok;
}

bool crashReset() {
  switch (esp_reset_reason()) {
    case ESP_RST_PANIC:
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:
    case ESP_RST_CPU_LOCKUP:
      return true;
    default:
      return false;
  }
}

// The other slot still holds a build that ran with this guard (so it skips a rejected
// build too). Stock or older firmware, a blank slot or a half-written one never qualifies.
bool holdsGuardedBuild(const esp_partition_t* slot, const int32_t build) {
  if (!slot) return false;
  const int32_t held = loadValue(slotKey(slot->label).c_str());
  esp_app_desc_t desc{};
  return held > 0 && held != build && esp_ota_get_partition_description(slot, &desc) == ESP_OK;
}
}  // namespace

void onBoot() {
  Stored stored;
  nvs_handle_t handle;
  if (nvs_open(NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
    nvs_get_i32(handle, "proven", &stored.proven);
    nvs_get_i32(handle, "trial", &stored.trialBuild);
    nvs_get_u8(handle, "boots", &stored.boots);
    nvs_get_i32(handle, "rejected", &rejected);
    nvs_close(handle);
  }
  const int32_t build = OtaUpdater::currentBuild();
  if (const esp_partition_t* running = esp_ota_get_running_partition(); running && build > 0) {
    const std::string key = slotKey(running->label);
    if (loadValue(key.c_str()) != build) saveValue(key.c_str(), build);
  }
  const BootDecision decision = decide(build, stored, crashReset());
  onTrial = decision.onTrial;
  if (!onTrial) return;

  if (!decision.rollBack) {
    if (stored.trialBuild != build || stored.boots != decision.boots) save("trial", build, decision.boots);
    LOG_INF("GUARD", "build %d on trial: %u of %u crashes", static_cast<int>(build), decision.boots, MAX_TRIAL_BOOTS);
    return;
  }

  onTrial = false;
  const esp_partition_t* previous = esp_ota_get_next_update_partition(nullptr);
  if (!holdsGuardedBuild(previous, build)) {
    // Nothing to go back to: stop the trial rather than switch to an unknown image.
    save("proven", build, 0);
    LOG_ERR("GUARD", "build %d keeps crashing, but the other slot has no firmware to go back to",
            static_cast<int>(build));
    return;
  }
  rejected = build;
  save("rejected", build, 0);  // a later reinstall of this build starts a fresh trial
  LOG_ERR("GUARD", "build %d crashed %u times; rolling back", static_cast<int>(build), decision.boots);
  if (ota_boot::switchTo(previous)) esp_restart();
  save("proven", build, 0);
  LOG_ERR("GUARD", "rollback failed; staying on this build");
}

void markGood() {
  if (!onTrial) return;
  if (!save("proven", OtaUpdater::currentBuild(), 0)) return;  // tried again on the next call
  onTrial = false;
  LOG_INF("GUARD", "build %d proven", static_cast<int>(OtaUpdater::currentBuild()));
}

bool isRejected(const int build) { return build > 0 && build == rejected; }

void forgetSlot(const char* label) {
  if (label) saveValue(slotKey(label).c_str(), 0);
}

}  // namespace update_guard

#endif
