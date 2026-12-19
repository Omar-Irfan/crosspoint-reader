#include "UpdateGuard.h"

#ifdef SIMULATOR

namespace update_guard {
void onBoot() {}
void markGood() {}
bool isRejected(int) { return false; }
}  // namespace update_guard

#else

#include <Logging.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include <nvs.h>

#include <cstring>

#include "OtaBootSwitch.h"
#include "OtaUpdater.h"

namespace update_guard {
namespace {
constexpr char NAMESPACE[] = "upd_guard";

bool onTrial = false;
int32_t rejected = 0;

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
      return true;
    default:
      return false;
  }
}

// The other slot holds a firmware image of this project (after an OTA or SD install,
// the one this build replaced; after a cable flash, whatever was there).
bool holdsThisFirmware(const esp_partition_t* slot) {
  esp_app_desc_t mine{};
  esp_app_desc_t other{};
  return slot && esp_ota_get_partition_description(esp_ota_get_running_partition(), &mine) == ESP_OK &&
         esp_ota_get_partition_description(slot, &other) == ESP_OK &&
         strncmp(mine.project_name, other.project_name, sizeof(mine.project_name)) == 0;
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
  if (!holdsThisFirmware(previous)) {
    // Nothing to go back to: stop the trial rather than switch to an unknown image.
    save("proven", build, 0);
    LOG_ERR("GUARD", "build %d keeps crashing, but the other slot has no firmware to go back to",
            static_cast<int>(build));
    return;
  }
  rejected = build;
  save("rejected", build, decision.boots);
  LOG_ERR("GUARD", "build %d failed %u trial boots; rolling back", static_cast<int>(build), MAX_TRIAL_BOOTS);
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

}  // namespace update_guard

#endif
