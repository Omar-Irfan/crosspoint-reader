#include "ReadingTimeSync.h"

#include <ArduinoJson.h>
#include <HalStorage.h>
#include <Logging.h>
#include <base64.h>
#include <esp_random.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "KOReaderCredentialStore.h"
#include "KOReaderSyncClient.h"
#include "util/ReadingLog.h"

namespace readingtimesync {
namespace {
constexpr const char* TAG = "RTIME";
constexpr const char* STATE_FILE = "/.crosspoint/reading_time_sync.json";
constexpr size_t DAYS_PER_UPLOAD = 20;  // server limit
constexpr uint32_t DAY_2000 = 10957;    // 2000-01-01 as days since 1970
constexpr size_t HISTORY_BYTES = 92;    // server's reading-day bitmap
constexpr size_t MAX_RESPONSE = 256 * 1024;

struct State {
  std::string id;  // names this log on the server
  std::string key;
  uint32_t sentSessions = 0;
  uint32_t sentDay = 0;
  uint32_t until = 0;
};

std::string accountKey() { return KOREADER_STORE.getBaseUrl() + "|" + KOREADER_STORE.getUsername(); }

bool saveState(const State& state) {
  JsonDocument doc;
  doc["id"] = state.id;
  doc["key"] = state.key;
  doc["sentSessions"] = state.sentSessions;
  doc["sentDay"] = state.sentDay;
  doc["until"] = state.until;
  String text;
  serializeJson(doc, text);
  return Storage.writeFile(STATE_FILE, text);
}

State loadState() {
  State state;
  if (Storage.exists(STATE_FILE)) {
    JsonDocument doc;
    const String text = Storage.readFile(STATE_FILE);
    if (!deserializeJson(doc, text.c_str())) {
      state.id = doc["id"] | "";
      state.key = doc["key"] | "";
      state.sentSessions = doc["sentSessions"] | 0u;
      state.sentDay = doc["sentDay"] | 0u;
      state.until = doc["until"] | 0u;
    }
  }
  if (state.key != accountKey()) {  // another account knows none of this
    state.key = accountKey();
    state.sentSessions = state.sentDay = state.until = 0;
  }
  if (state.id.empty()) {
    char id[32];
    snprintf(id, sizeof(id), "crosspoint-%08lx%08lx", static_cast<unsigned long>(esp_random()),
             static_cast<unsigned long>(esp_random()));
    state.id = id;
    // An id the card did not keep must not be used: the next one would upload the same log again.
    if (!saveState(state)) state.id.clear();
  }
  return state;
}

std::string dateOf(const uint32_t day) {
  int year, month, dayOfMonth;
  readinglog::civilFromDay(day, year, month, dayOfMonth);
  char text[16];
  snprintf(text, sizeof(text), "%04d-%02d-%02d", year, month, dayOfMonth);
  return text;
}

uint32_t dayOf(const char* date) {
  int year, month, dayOfMonth;
  if (!date || sscanf(date, "%d-%d-%d", &year, &month, &dayOfMonth) != 3) return 0;
  return readinglog::dayFromCivil(year, month, dayOfMonth);
}

void addTotals(JsonDocument& doc, const readinglog::DeviceLog& log) {
  uint32_t weekday[7] = {};
  uint8_t history[HISTORY_BYTES] = {};
  const uint32_t lastDay = log.days.back().day;
  uint32_t run = 0, longest = 0, previous = 0;
  for (const auto& d : log.days) {
    weekday[readinglog::weekdayOfDay(d.day)] += d.seconds;
    const uint32_t back = lastDay - d.day;
    if (back < 730) history[back / 8] |= static_cast<uint8_t>(1u << (back % 8));
    run = previous != 0 && d.day == previous + 1 ? run + 1 : 1;
    longest = std::max(longest, run);
    previous = d.day;
  }
  doc["v"] = 5;
  doc["sessions"] = log.sessions;
  doc["seconds"] = log.totalSeconds;
  doc["pages"] = 0;
  doc["completed"] = 0;
  auto parts = doc["tod"].to<JsonArray>();
  for (const uint32_t s : log.partSeconds) parts.add(s);
  auto weekdays = doc["dow"].to<JsonArray>();
  for (const uint32_t s : weekday) weekdays.add(s);
  doc["anchor_day"] = lastDay > DAY_2000 ? lastDay - DAY_2000 : 0;
  doc["history_b64"] = base64::encode(history, sizeof(history));
  doc["streak"] = longest;
}
}  // namespace

Job prepare(const bool fetch) {
  Job job;
  // Only CrossPoint's own service has these endpoints.
  if (!KOREADER_STORE.supportsRichProgress()) return job;
  const State state = loadState();
  if (state.id.empty()) return job;
  job.fetch = fetch;
  job.since = state.until;

  readinglog::DeviceLog log;
  if (readinglog::loadOwn(log) && log.sessions != state.sentSessions) {
    job.sessions = log.sessions;
    job.lastDay = log.days.back().day;
    auto it = std::find_if(log.days.begin(), log.days.end(), [&](const auto& d) { return d.day >= state.sentDay; });
    do {
      JsonDocument doc;
      doc["device_id"] = state.id;
      doc["device"] = "CrossPoint";
      addTotals(doc, log);
      auto daily = doc["daily"].to<JsonArray>();
      for (size_t n = 0; n < DAYS_PER_UPLOAD && it != log.days.end(); ++n, ++it) {
        auto item = daily.add<JsonObject>();
        item["date"] = dateOf(it->day);
        item["seconds"] = it->seconds;
      }
      serializeJson(doc, job.uploads.emplace_back());
    } while (it != log.days.end());
  }
  job.active = fetch || !job.uploads.empty();
  return job;
}

void run(Job& job) {
  if (!job.active) return;
  job.uploaded = !job.uploads.empty();
  for (const auto& body : job.uploads) {
    std::string response;
    const int code = KOReaderSyncClient::request("PUT", "/api/v1/stats/global", body, response);
    if (code < 200 || code >= 300) {
      LOG_ERR(TAG, "Reading time upload failed: %d", code);
      job.uploaded = false;
      break;
    }
  }
  if (!job.fetch) return;
  const int code =
      KOReaderSyncClient::request("GET", "/api/v1/stats/global?since=" + std::to_string(job.since), "", job.fetched);
  if (code < 200 || code >= 300 || job.fetched.size() > MAX_RESPONSE) job.fetched.clear();
}

bool finish(Job& job) {
  if (!job.active) return false;
  job.active = false;
  State state = loadState();
  if (state.id.empty()) return false;
  bool changed = false;
  bool othersSaved = false;
  if (job.uploaded) {
    state.sentSessions = job.sessions;
    state.sentDay = job.lastDay;
    changed = true;
    LOG_INF(TAG, "Reading time sent");
  }

  JsonDocument doc;
  if (!job.fetched.empty() && !deserializeJson(doc, job.fetched) && doc["devices"].is<JsonArrayConst>()) {
    auto others = readinglog::loadOthers();
    const bool firstAnswer = job.since == 0;
    std::vector<readinglog::DeviceLog> received;
    for (JsonObjectConst device : doc["devices"].as<JsonArrayConst>()) {
      readinglog::DeviceLog log;
      log.id = device["device_id"] | "";
      if (log.id.empty() || log.id == state.id) continue;
      const JsonObjectConst stats = device["stats"];
      log.sessions = stats["sessions"] | 0u;
      log.totalSeconds = stats["seconds"] | 0u;
      for (size_t i = 0; i < readinglog::DAY_PARTS; ++i) log.partSeconds[i] = stats["tod"][i] | 0u;
      for (JsonObjectConst item : stats["daily"].as<JsonArrayConst>()) {
        const uint32_t day = dayOf(item["date"]);
        if (day) log.days.push_back({day, item["seconds"] | 0u});
      }
      received.push_back(std::move(log));
    }
    // A first answer is complete, so it replaces whatever was kept before, the
    // history a copied card was set up with included.
    const bool replace = firstAnswer && !received.empty();
    if (replace) others.clear();
    bool updated = replace;
    for (auto& log : received) updated |= readinglog::mergeDevice(others, std::move(log));
    if (!updated || readinglog::saveOthers(others)) {
      // Until another device has answered once, keep asking for everything.
      if (!others.empty() && (replace || !firstAnswer)) state.until = doc["until"] | state.until;
      changed = true;
      othersSaved = updated;
      if (updated) LOG_INF(TAG, "Reading time of %u other device(s) updated", static_cast<unsigned>(received.size()));
    }
  }
  if (changed && !saveState(state)) LOG_ERR(TAG, "Could not save the reading time state");
  return othersSaved;
}

}  // namespace readingtimesync
