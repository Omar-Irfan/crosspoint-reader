
#include "AutoSync.h"

#include <ArduinoJson.h>
#include <BlePageTurner.h>
#include <Epub.h>
#include <FsHelpers.h>
#include <HalGPIO.h>
#include <HalPowerManager.h>
#include <HalStorage.h>
#include <Logging.h>
#include <TrustedTime.h>
#include <WiFi.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <vector>

#include "BookSync.h"
#include "KOReaderCredentialStore.h"
#include "KOReaderDocumentId.h"
#include "ProgressMapper.h"
#include "ReadingTimeSync.h"
#if !defined(SIMULATOR) || defined(CROSSPOINT_KINDLE_NATIVE)
#include "OtaUpdater.h"
#endif
#include "RecentBooksStore.h"
#include "WifiCredentialStore.h"
#include "network/WifiPowerSaveGuard.h"

extern HalGPIO gpio;

namespace autosync {
namespace {
constexpr char TAG[] = "ASYNC";
constexpr char PENDING_FILE[] = "/.crosspoint/sync_pending.json";
constexpr size_t MAX_BOOKS = 10;
constexpr size_t MAX_WAKE_BOOKS = 16;
constexpr uint32_t YEAR_2020 = 1577836800;  // earlier than this the clock was not set
constexpr unsigned long JOIN_TIMEOUT_MS = 15000;
constexpr unsigned long SLEEP_SEND_LIMIT_MS = 20000;
constexpr unsigned long SLEEP_UPDATE_LIMIT_MS = 240000;
constexpr uint16_t MIN_UPDATE_BATTERY_PERCENT = 30;
constexpr uint16_t MIN_BATTERY_PERCENT = 5;
constexpr uint32_t TASK_STACK = 12 * 1024;

struct Send {
  std::string bookPath;
  std::string cachePath;
  KOReaderProgress progress;
  std::string knownRemote;  // empty when nothing was agreed yet
  Agreement agreement;
  bool done = false;
};

// Owned by the loop task while running is false, by the sync task otherwise.
struct Job {
  std::string ssid, password;
  std::string bookPath, document;  // a check
  std::vector<Send> sends;         // or sends before sleep
  readingtimesync::Job readingTime;
  bool checkUpdate = false;    // at wake: is a newer release out?
  bool installUpdate = false;  // at sleep: install it
  KOReaderProgress remote{};
  KOReaderSyncClient::Error result = KOReaderSyncClient::NETWORK_ERROR;
};
// Set by the sync task once network time is in; read by the main task.
std::atomic<bool> clockSynced{false};

Job job;
std::atomic<bool> running{false};
std::atomic<bool> cancelled{false};
std::atomic<bool> placeReady{false};  // job.remote and job.result are final
bool resultWaiting = false;
std::vector<std::string> checkedBooks;  // since wake

// Every recent book's server place, fetched once at wake. Fixed before the task
// starts; the task fills entry i, then raises wakeFetched past it.
struct Fetched {
  std::string bookPath;
  KOReaderProgress remote{};
  bool ok = false;
  bool taken = false;
};
std::vector<Fetched> wake;
std::atomic<size_t> wakeFetched{0};
std::atomic<bool> updateWaiting{false};
booksync::Opened opened;     // written by the sync task, read once it has ended
bool openedWaiting = false;  // a sync ran since applyOpened()

#if !defined(SIMULATOR) || defined(CROSSPOINT_KINDLE_NATIVE)
bool stopRequested() { return cancelled; }

void runUpdate() {
  if (!job.checkUpdate && !job.installUpdate) return;
  OtaUpdater updater;
  if (updater.checkForUpdate() != OtaUpdater::OK || !updater.isUpdateNewer()) return;
  if (job.checkUpdate) {
    LOG_INF(TAG, "Update %s waits for the next sleep", updater.getLatestVersion().c_str());
    updateWaiting = true;
    return;
  }
  LOG_INF(TAG, "Installing %s", updater.getLatestVersion().c_str());
  if (updater.installUpdate(nullptr, nullptr, &stopRequested) == OtaUpdater::OK) {
    LOG_INF(TAG, "Update installed; it starts at the next wake");
    updateWaiting = false;
  }
}
#endif
std::vector<std::string> openedBooks;  // since wake

std::string documentFor(const std::string& bookPath) {
  return KOREADER_STORE.getMatchMethod() == DocumentMatchMethod::FILENAME
             ? KOReaderDocumentId::calculateFromFilename(bookPath)
             : KOReaderDocumentId::calculate(bookPath);
}

// An agreement only holds for the account, server and document it was made with.
std::string agreementKey(const std::string& bookPath) {
  return KOREADER_STORE.getBaseUrl() + "|" + KOREADER_STORE.getUsername() + "|" + documentFor(bookPath);
}

// The standard server answers an unknown document with an empty object.
bool hasPlace(const KOReaderProgress& progress) { return !progress.progress.empty() && progress.progress != "null"; }

void addUnique(std::vector<std::string>& list, const std::string& path) {
  list.erase(std::remove(list.begin(), list.end(), path), list.end());
  list.push_back(path);
  if (list.size() > MAX_BOOKS) list.erase(list.begin());
}

#if defined(CROSSPOINT_KINDLE_NATIVE)
// The Kindle joined its network itself, so the reader never saved one. Note its name (the
// password stays with the Kindle), so a wake with the Wi-Fi still off knows what to wait for.
void adoptNetwork() {
  static bool done = false;
  if (done) return;
  const std::string ssid = WiFi.SSID().c_str();
  if (ssid.empty()) return;
  done = true;
  WIFI_STORE.loadFromFile();
  if (!WIFI_STORE.hasSavedCredential(ssid)) WIFI_STORE.addCredential(ssid, "");
  if (WIFI_STORE.getLastConnectedSsid() != ssid) WIFI_STORE.setLastConnectedSsid(ssid);
}
#endif

bool prepareWifi() {
  if (WiFi.status() == WL_CONNECTED) {
#if defined(CROSSPOINT_KINDLE_NATIVE)
    adoptNetwork();
#endif
    job.ssid.clear();
    return true;
  }
  WIFI_STORE.loadFromFile();
  const auto cred = WIFI_STORE.findCredential(WIFI_STORE.getLastConnectedSsid());
  if (!cred) return false;
  job.ssid = cred->ssid;
  job.password = cred->password;
  return true;
}

bool join() {
  if (job.ssid.empty()) return WiFi.status() == WL_CONNECTED;
  WiFi.mode(WIFI_STA);
  WiFi.begin(job.ssid.c_str(), job.password.c_str());
  const unsigned long started = millis();
  while (!cancelled && millis() - started < JOIN_TIMEOUT_MS) {
    const auto status = WiFi.status();
    if (status == WL_CONNECTED) return true;
    if (status == WL_NO_SSID_AVAIL && millis() - started > 4000) break;
    delay(50);
  }
  LOG_DBG(TAG, "No WiFi; trying again later");
  return false;
}

void runJob() {
  if (join()) {
    WifiPowerSaveGuard psGuard;
    {
      KOReaderSyncSession connection;
      if (!job.document.empty()) {
        if (!cancelled) job.result = KOReaderSyncClient::getProgress(job.document, job.remote);
      }
      for (auto& send : job.sends) {
        if (cancelled) break;
        KOReaderProgress current{};
        const auto seen = KOReaderSyncClient::getProgress(send.progress.document, current);
        if (seen != KOReaderSyncClient::OK && seen != KOReaderSyncClient::NOT_FOUND) break;
        // Another device moved since we last looked: the reader settles that at
        // the next open, never by overwriting it from here.
        if (seen == KOReaderSyncClient::OK && hasPlace(current) && current.progress != send.knownRemote &&
            current.progress != send.progress.progress) {
          LOG_INF(TAG, "Server has a place this device has not seen; leaving it");
          continue;
        }
        if (cancelled) break;
        send.done = KOReaderSyncClient::updateProgress(send.progress) == KOReaderSyncClient::OK;
      }
      // Last, so the page the reader is waiting for is never held up by it.
      placeReady = true;
      for (size_t i = wakeFetched; i < wake.size() && !cancelled; i++) {
        const std::string document = documentFor(wake[i].bookPath);
        wake[i].ok =
            !document.empty() && KOReaderSyncClient::getProgress(document, wake[i].remote) == KOReaderSyncClient::OK;
        wakeFetched.store(i + 1);
      }
      if (!cancelled) readingtimesync::run(job.readingTime);
    }  // the sync connection closes before the next one opens
    if (!cancelled) booksync::run([] { return cancelled.load(); }, opened);
#if !defined(SIMULATOR)
    // The RTC is only set by hand otherwise, so a clock that came wrong stays wrong.
    if (!cancelled && job.checkUpdate && trustedtime::syncNow(3000)) clockSynced = true;
#endif
#if !defined(SIMULATOR) || defined(CROSSPOINT_KINDLE_NATIVE)
    if (!cancelled) runUpdate();
#endif
  }
  if (!job.ssid.empty()) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
  }
}

void taskEntry(void*) {
  {
    HalPowerManager::Lock fullSpeed;
    runJob();
  }
  running = false;
  vTaskDelete(nullptr);
}

bool startTask() {
  cancelled = false;
  placeReady = false;
  opened.clear();
  for (const auto& book : RECENT_BOOKS.getBooks()) {
    if (book.opened >= YEAR_2020) opened.emplace_back(book.path, book.opened);
  }
  openedWaiting = true;
  running = true;
  if (xTaskCreate(&taskEntry, "autosync", TASK_STACK, nullptr, 1, nullptr) == pdTRUE) return true;
  running = false;
  LOG_ERR(TAG, "Could not start the sync task");
  return false;
}

std::vector<std::string> loadPending() {
  std::vector<std::string> paths;
  if (!Storage.exists(PENDING_FILE)) return paths;
  JsonDocument doc;
  const String text = Storage.readFile(PENDING_FILE);
  if (deserializeJson(doc, text.c_str())) return paths;
  for (JsonVariantConst v : doc.as<JsonArrayConst>()) {
    const char* path = v.as<const char*>();
    if (path) addUnique(paths, path);
  }
  return paths;
}

void savePending(const std::vector<std::string>& paths) {
  if (paths.empty()) {
    if (Storage.exists(PENDING_FILE)) Storage.remove(PENDING_FILE);
    return;
  }
  JsonDocument doc;
  for (const auto& path : paths) doc.add(path);
  String text;
  serializeJson(doc, text);
  Storage.writeFile(PENDING_FILE, text);
}

// Fills in a send when the book's saved place differs from the agreed one.
std::optional<Send> prepareSend(const std::string& bookPath, GfxRenderer& renderer) {
  if (!Storage.exists(bookPath.c_str())) return std::nullopt;
  auto epub = std::make_shared<Epub>(bookPath, "/.crosspoint");
  uint8_t data[10];
  {
    HalFile f;
    if (!Storage.openFileForRead(TAG, epub->getCachePath() + "/progress.bin", f)) return std::nullopt;
    if (f.read(data, sizeof(data)) != static_cast<int>(sizeof(data))) return std::nullopt;
  }
  CrossPointPosition position{data[0] | data[1] << 8, data[2] | data[3] << 8, data[4] | data[5] << 8};
  position.visibleTextOffset = static_cast<uint32_t>(data[6]) | static_cast<uint32_t>(data[7]) << 8 |
                               static_cast<uint32_t>(data[8]) << 16 | static_cast<uint32_t>(data[9]) << 24;
  position.hasVisibleTextOffset = true;
  position.hasResolvedSpineIndex = true;
  position.hasMappedPage = true;

  const auto agreed = loadAgreement(epub->getCachePath(), bookPath);
  if (agreed && agreed->spineIndex == position.spineIndex && agreed->offset == position.visibleTextOffset) {
    return std::nullopt;
  }
  if (!epub->load(false, true)) return std::nullopt;
  SavedProgressPosition saved;
  {
    GfxRenderer::FrameBufferLoan loan(renderer);
    saved = ProgressMapper::toSavedProgress(epub, position);
  }
  if (saved.xpath.empty()) return std::nullopt;

  Send send;
  send.bookPath = bookPath;
  send.cachePath = epub->getCachePath();
  send.progress = makeUpload(documentFor(bookPath), bookPath, epub.get(), saved, position);
  if (send.progress.document.empty()) return std::nullopt;
  if (agreed) send.knownRemote = agreed->remote;
  send.agreement = {saved.xpath, position.spineIndex, position.visibleTextOffset};
  return send;
}
}  // namespace

bool enabled() { return KOREADER_STORE.getAutoSync() && KOREADER_STORE.hasCredentials(); }

std::optional<Agreement> loadAgreement(const std::string& cachePath, const std::string& bookPath) {
  const std::string path = cachePath + "/sync.json";
  if (!Storage.exists(path.c_str())) return std::nullopt;
  JsonDocument doc;
  const String text = Storage.readFile(path.c_str());
  if (deserializeJson(doc, text.c_str())) return std::nullopt;
  if (agreementKey(bookPath) != (doc["key"] | "")) return std::nullopt;
  Agreement agreement;
  agreement.remote = doc["remote"] | "";
  agreement.spineIndex = doc["spine"] | -1;
  agreement.offset = doc["offset"] | 0u;
  return agreement;
}

void saveAgreement(const std::string& cachePath, const std::string& bookPath, const Agreement& agreement) {
  JsonDocument doc;
  doc["key"] = agreementKey(bookPath);
  doc["remote"] = agreement.remote;
  doc["spine"] = agreement.spineIndex;
  doc["offset"] = agreement.offset;
  String text;
  serializeJson(doc, text);
  if (!Storage.writeFile((cachePath + "/sync.json").c_str(), text)) LOG_ERR(TAG, "Could not save the agreed place");
}

void noteOpened(const std::string& bookPath) { addUnique(openedBooks, bookPath); }

void startCheck(const std::string& bookPath) {
#if defined(BOARD_HAS_PSRAM) || defined(SIMULATOR)
  // Boards without PSRAM cannot fit TLS beside an open book; they still send at sleep.
  if (running || !enabled() || bleturner::holdsHeap()) return;
  if (std::find(checkedBooks.begin(), checkedBooks.end(), bookPath) != checkedBooks.end()) return;
  for (size_t i = 0; i < wakeFetched; i++) {
    if (wake[i].bookPath == bookPath && wake[i].ok) return;
  }
  addUnique(checkedBooks, bookPath);
  resultWaiting = false;
  readingtimesync::finish(job.readingTime);
  job = Job{};
  if (!prepareWifi()) return;
  job.bookPath = bookPath;
  job.document = documentFor(bookPath);
  if (job.document.empty()) return;
  job.readingTime = readingtimesync::prepare(true);
  resultWaiting = startTask();
#else
  (void)bookPath;
#endif
}

std::optional<KOReaderProgress> takeResult(const std::string& bookPath) {
  if (!running) readingtimesync::finish(job.readingTime);
  for (size_t i = 0, n = wakeFetched; i < n; i++) {
    auto& f = wake[i];
    if (f.bookPath != bookPath || f.taken || !f.ok) continue;
    f.taken = true;
    if (hasPlace(f.remote)) return std::move(f.remote);
    return std::nullopt;
  }
  if (!resultWaiting || (running && !placeReady) || job.bookPath != bookPath) return std::nullopt;
  resultWaiting = false;
  if (job.result == KOReaderSyncClient::NETWORK_ERROR) {
    checkedBooks.erase(std::remove(checkedBooks.begin(), checkedBooks.end(), bookPath), checkedBooks.end());
  }
  if (job.result != KOReaderSyncClient::OK || !hasPlace(job.remote)) return std::nullopt;
  return std::move(job.remote);
}

void startWakeSync() {
#if defined(BOARD_HAS_PSRAM) || defined(SIMULATOR)
  if (running || !wake.empty() || bleturner::holdsHeap()) return;
  if (enabled()) {
    for (const auto& book : RECENT_BOOKS.getBooks()) wake.push_back(Fetched{book.path});
    // Books never opened here too: another device may be reading one.
    if (HalFile folder = Storage.open("/Books"); folder && folder.isDirectory()) {
      char name[256];
      while (HalFile file = folder.openNextFile()) {
        if (wake.size() >= MAX_WAKE_BOOKS) break;
        file.getName(name, sizeof(name));
        const std::string path = std::string("/Books/") + name;
        if (file.isDirectory() || name[0] == '.' || !FsHelpers::hasEpubExtension(path)) continue;
        if (std::none_of(wake.begin(), wake.end(), [&](const Fetched& f) { return f.bookPath == path; })) {
          wake.push_back(Fetched{path});
        }
      }
    }
  }
  job = Job{};
  if (!prepareWifi()) {
    wake.clear();
    return;
  }
  job.readingTime = readingtimesync::prepare(true);
  job.checkUpdate = true;
  if (!startTask()) wake.clear();
  LOG_INF(TAG, "Fetching %u book(s) at wake", static_cast<unsigned>(wake.size()));
#endif
}

void tick() {
  if (!running) readingtimesync::finish(job.readingTime);
}

bool applyOpened(const bool addNew) {
  if (running || !openedWaiting) return false;
  openedWaiting = false;
  // Away from the Mac, a place another device sent says the same: it was reading that book then.
  for (size_t i = 0; i < wakeFetched; i++) {
    const auto& f = wake[i];
    if (!f.ok || f.taken || !hasPlace(f.remote) || f.remote.timestamp < YEAR_2020 || f.remote.timestamp > UINT32_MAX) {
      continue;
    }
    const auto at = static_cast<uint32_t>(f.remote.timestamp);
    const auto& recent = RECENT_BOOKS.getBooks();
    const auto known = std::find_if(recent.begin(), recent.end(), [&](const auto& b) { return b.path == f.bookPath; });
    if (known != recent.end() ? at <= known->opened : !RECENT_BOOKS.isNews(f.bookPath, at)) continue;
    const auto agreed = loadAgreement(Epub(f.bookPath, "/.crosspoint").getCachePath(), f.bookPath);
    if (agreed && agreed->remote == f.remote.progress) continue;  // this device sent it
    opened.emplace_back(f.bookPath, at);
  }
  // Oldest first: each book not in the list yet must be newer than all before it.
  std::sort(opened.begin(), opened.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
  const int64_t now = trustedtime::trustedNow();
  bool changed = false;
  for (const auto& [path, at] : opened) {
    if (at < YEAR_2020 || (now && at > now + 86400)) continue;
    changed |= RECENT_BOOKS.openedElsewhere(path, at);
    if (!addNew || !RECENT_BOOKS.isNews(path, at) || !FsHelpers::hasReflowableBookExtension(path) ||
        !Storage.exists(path.c_str())) {
      continue;
    }
    auto epub = makeUniqueNoThrow<Epub>(path, "/.crosspoint");
    if (!epub || !epub->load(true, true)) continue;
    RECENT_BOOKS.addElsewhere({path, epub->getTitle(), epub->getAuthor(), epub->getThumbBmpPath(), at});
    changed = true;
  }
  opened.clear();
  if (changed) LOG_INF(TAG, "Another device opened a book; it is first now");
  return changed;
}

void stop() {
  if (!running) {
    readingtimesync::finish(job.readingTime);
    return;
  }
  cancelled = true;
  const unsigned long started = millis();
  while (running) {
    // Dropping the link makes a request that is already out fail at once.
    if (!job.ssid.empty() && millis() - started > 300) WiFi.disconnect(false);
    delay(20);
  }
  readingtimesync::finish(job.readingTime);
}

bool sleepReadingTimeArrived = false;

bool takeClockSynced() { return clockSynced.exchange(false); }

bool readingTimeArrivedAtSleep() { return sleepReadingTimeArrived; }

bool sendBeforeSleep(GfxRenderer& renderer) {
  sleepReadingTimeArrived = false;
  stop();
#if defined(CROSSPOINT_KINDLE_NATIVE)
  // An update needs no account, so it must not wait for one.
  if (!enabled() && !updateWaiting) return true;
  const bool places = enabled();
#else
  if (!enabled()) return true;
  constexpr bool places = true;
#endif
  auto books = places ? loadPending() : std::vector<std::string>{};
  const size_t previouslyPending = books.size();
  for (const auto& path : openedBooks) {
    if (places) addUnique(books, path);
  }
  openedBooks.clear();
  // Books read before signing in (or before this device synced at all) were never queued:
  // offer every recent book; prepareSend skips the ones the server already agrees with.
  // The last one read goes last, so the server times keep the order.
  const auto& recent = RECENT_BOOKS.getBooks();
  for (auto it = recent.rbegin(); places && it != recent.rend(); ++it) addUnique(books, it->path);
  job = Job{};
  // Fetch too: another device may have read since this one woke.
  if (places) job.readingTime = readingtimesync::prepare(true);
  for (const auto& path : books) {
    if (auto send = prepareSend(path, renderer)) job.sends.push_back(std::move(*send));
  }
  books.clear();
  for (const auto& send : job.sends) books.push_back(send.bookPath);
  // Written first, so a flat battery or a failed join only delays the send.
  if (!books.empty() || previouslyPending) savePending(books);
  job.installUpdate = updateWaiting && powerManager.getBatteryPercentage() >= MIN_UPDATE_BATTERY_PERCENT;
  if (books.empty() && !job.readingTime.active && !job.installUpdate) return true;
  if (powerManager.getBatteryPercentage() < MIN_BATTERY_PERCENT || !prepareWifi()) return true;

  if (!startTask()) return true;
  bool buttonWasUp = false;
  bool wake = false;
  const unsigned long started = millis();
  const unsigned long limit = job.installUpdate ? SLEEP_UPDATE_LIMIT_MS : SLEEP_SEND_LIMIT_MS;
  while (running && millis() - started < limit) {
    gpio.update();
    const bool down = gpio.isPressed(HalGPIO::BTN_POWER);
    if (!down) buttonWasUp = true;
    if (down && buttonWasUp) {
      wake = true;
      break;
    }
    delay(20);
  }
  if (running) {
    cancelled = true;
    // The chip is about to reset either way; the unsent list is already on the card.
    return !wake;
  }

  books.clear();
  for (const auto& send : job.sends) {
    if (send.done) {
      saveAgreement(send.cachePath, send.bookPath, send.agreement);
    } else {
      books.push_back(send.bookPath);
    }
  }
  LOG_INF(TAG, "Sent %u place(s), %u waiting", static_cast<unsigned>(job.sends.size() - books.size()),
          static_cast<unsigned>(books.size()));
  savePending(books);
  applyOpened(false);
  sleepReadingTimeArrived = readingtimesync::finish(job.readingTime);
  return !wake;
}

KOReaderProgress makeUpload(const std::string& documentHash, const std::string& bookPath, Epub* epub,
                            const SavedProgressPosition& saved, const CrossPointPosition& position) {
  KOReaderProgress progress{};
  progress.document = documentHash;
  progress.progress = saved.xpath;
  progress.percentage = saved.percentage;

  // Rich position for server profiles that explicitly support the CrossPoint extension.
  // The HTTP client enforces the same boundary before serializing the extension.
  if (KOREADER_STORE.supportsRichProgress()) {
    KOReaderRichPosition pos;
    const float pct = std::clamp(saved.percentage, 0.0f, 1.0f);
    pos.pctQ = static_cast<uint32_t>(pct * 1000000.0f + 0.5f);
    pos.spineIndex = static_cast<uint16_t>(position.spineIndex);
    pos.pageNumber = static_cast<uint16_t>(position.pageNumber);
    pos.totalPages = static_cast<uint16_t>(position.totalPages > 0 ? position.totalPages : 1);
    if (position.hasParagraphIndex) pos.paragraphIndex = position.paragraphIndex;
    pos.xpath = saved.xpath;
    progress.position = std::move(pos);
  }

  // Optionally include document metadata (KOReader PR #15306)
  if (KOREADER_STORE.getSendMetadata()) {
    KOReaderMetadata meta;
    const auto lastSlash = bookPath.rfind('/');
    meta.filename = (lastSlash != std::string::npos) ? bookPath.substr(lastSlash + 1) : bookPath;
    if (epub) {
      meta.title = epub->getTitle();
      meta.authors = epub->getAuthor();
      if (KOREADER_STORE.supportsExtendedMetadata()) {
        Epub::SyncMetadata syncMetadata;
        if (epub->loadSyncMetadata(syncMetadata)) {
          meta.isbn = std::move(syncMetadata.isbn);
          meta.asin = std::move(syncMetadata.asin);
          meta.series = std::move(syncMetadata.series);
          meta.seriesIndex = syncMetadata.seriesIndex;
        } else {
          LOG_DBG("KOSync", "Could not read extended EPUB metadata; sending core metadata only");
        }
      }
    } else {
      LOG_ERR("KOSync", "Epub unavailable for metadata; sending filename only");
    }
    // Plugin sidecar fields ("<book>.meta.json", written at download time via
    // the catalog sidecar mechanism or /api/plugin-fs) ride along so a custom
    // sync server can route progress by a service book id.
    // A missing sidecar (the common case) leaves extraJson empty.
    Storage.readFileToString("KOSync", bookPath + ".meta.json", 2 * 1024, meta.extraJson);
    progress.metadata = std::move(meta);
  }
  return progress;
}

}  // namespace autosync
