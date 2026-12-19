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

#include "OtaBootSwitch.h"
#include "OtaUpdater.h"

namespace update_guard {
namespace {
constexpr char NAMESPACE[] = "upd_guard";

bool onTrial = false;
int32_t rejected = 0;

void save(const char* key, const int32_t value, const uint8_t boots) {
  nvs_handle_t handle;
  if (nvs_open(NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) {
    LOG_ERR("GUARD", "NVS open failed");
    return;
  }
  if (nvs_set_i32(handle, key, value) != ESP_OK || nvs_set_u8(handle, "boots", boots) != ESP_OK ||
      nvs_commit(handle) != ESP_OK) {
    LOG_ERR("GUARD", "NVS write failed");
  }
  nvs_close(handle);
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
  const BootDecision decision = decide(build, stored);
  onTrial = decision.onTrial;
  if (!onTrial) return;

  if (!decision.rollBack) {
    save("trial", build, decision.boots);
    LOG_INF("GUARD", "build %d on trial: boot %u of %u", static_cast<int>(build), decision.boots, MAX_TRIAL_BOOTS);
    return;
  }

  // With two app slots, the other one holds the firmware this build replaced.
  onTrial = false;
  rejected = build;
  save("rejected", build, 0);
  const esp_partition_t* previous = esp_ota_get_next_update_partition(nullptr);
  LOG_ERR("GUARD", "build %d crashed %u times; going back", static_cast<int>(build), MAX_TRIAL_BOOTS);
  if (previous && ota_boot::switchTo(previous)) esp_restart();
  LOG_ERR("GUARD", "rollback failed; staying on this build");
}

void markGood() {
  if (!onTrial) return;
  onTrial = false;
  save("proven", OtaUpdater::currentBuild(), 0);
  LOG_INF("GUARD", "build %d proven", static_cast<int>(OtaUpdater::currentBuild()));
}

bool isRejected(const int build) { return build > 0 && build == rejected; }

}  // namespace update_guard

#endif
