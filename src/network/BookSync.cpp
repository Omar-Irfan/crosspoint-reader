#include "BookSync.h"

#include <ArduinoJson.h>
#include <Epub.h>
#include <HalStorage.h>
#include <LibraryBuilder.h>
#include <Logging.h>
#include <SecureHttpClient.h>
#include <base64.h>
#include <esp_random.h>
#include <lwip/sockets.h>
#include <unistd.h>
#if defined(SIMULATOR)
#include <ifaddrs.h>
#include <net/if.h>
#else
#include <WiFi.h>
#endif

#include <algorithm>
#include <memory>
#include <mutex>
#include <vector>

#include "util/BookCacheUtils.h"
#include "util/BookSyncPlan.h"
#include "util/Sha256.h"

namespace booksync {
namespace {
constexpr char TAG[] = "BSYNC";
constexpr char SERVER_FILE[] = "/.crosspoint/book_sync_server.json";  // {"id","key","linked"}
constexpr char INDEX_FILE[] = "/.crosspoint/book_sync.json";
constexpr char NOTES_FILE[] = "/.crosspoint/book_sync_deleted.txt";
constexpr size_t CHUNK = 8 * 1024;
constexpr size_t MAX_LIST = 256 * 1024;
constexpr size_t MAX_UPLOAD = 4 * 1024 * 1024;  // sent from memory; larger files are added on the Mac
constexpr uint32_t TIMEOUT_MS = 10000;
constexpr uint16_t FIND_PORT = 8766;
constexpr const char* TOPS[] = {"Books", "read", "dictionaries"};

struct Entry {
  uint32_t size = 0, modified = 0;
  std::string hash, synced;
  bool clean = true;  // false: what was made from an older version of this file may still be there
};
struct Index {
  std::map<std::string, Entry> files;
  Deletions deleted;
  bool filesMoved =
      false;  // a file came, changed or went by another way (a cable, a card reader): the book list is old
};
struct Server {
  std::string url, id, key;
  bool linked = false;
  uint32_t address = 0;  // where the Mac was last; asked as well, since a broadcast can get lost
};

std::mutex lock;  // the notes file and openBook: written by the main task, read by the sync task
std::string openBook;

// Runs `act` unless this book is on screen; a reader opening it meanwhile waits for the moment this takes.
template <typename Act>
bool unlessOpen(const std::string& name, const Act& act) {
  std::lock_guard guard(lock);
  return (openBook.empty() || openBook != "/" + name) && act();
}

bool isOpen(const std::string& name) {
  std::lock_guard guard(lock);
  return !openBook.empty() && openBook == "/" + name;
}

bool endsWith(const std::string& s, const std::string_view end) {
  return s.size() >= end.size() && s.compare(s.size() - end.size(), end.size(), end) == 0;
}

// Built by each device for itself, unfinished, or hidden.
bool skipped(const std::string& name) {
  return name.empty() || name[0] == '.' || endsWith(name, ".qidx") || endsWith(name, ".sidx") ||
         endsWith(name, ".part") || endsWith(name, ".tmp");
}

Server loadServer() {
  JsonDocument doc;
  if (!Storage.exists(SERVER_FILE) || deserializeJson(doc, Storage.readFile(SERVER_FILE).c_str())) return {};
  return {"", doc["id"] | "", doc["key"] | "", doc["linked"] | false, doc["address"] | 0u};
}

bool saveServer(const Server& server) {
  JsonDocument doc;
  doc["id"] = server.id;
  doc["key"] = server.key;
  doc["linked"] = server.linked;
  doc["address"] = server.address;
  String text;
  serializeJson(doc, text);
  return Storage.writeFile(SERVER_FILE, text);
}

std::string randomHex(const int words) {
  std::string out;
  char part[9];
  for (int i = 0; i < words; i++) {
    snprintf(part, sizeof(part), "%08lx", static_cast<unsigned long>(esp_random()));
    out += part;
  }
  return out;
}

// The broadcast address of each network this device is on, then the general one, which some computers do not hear.
std::vector<uint32_t> broadcastAddresses() {
  std::vector<uint32_t> out;
#if defined(SIMULATOR)
  ifaddrs* all = nullptr;
  if (getifaddrs(&all) == 0) {
    for (const ifaddrs* i = all; i; i = i->ifa_next) {
      if (!i->ifa_addr || !i->ifa_netmask || i->ifa_addr->sa_family != AF_INET || !(i->ifa_flags & IFF_BROADCAST))
        continue;
      out.push_back(reinterpret_cast<const sockaddr_in*>(i->ifa_addr)->sin_addr.s_addr |
                    ~reinterpret_cast<const sockaddr_in*>(i->ifa_netmask)->sin_addr.s_addr);
    }
    freeifaddrs(all);
  }
#else
  out.push_back(static_cast<uint32_t>(WiFi.localIP()) | ~static_cast<uint32_t>(WiFi.subnetMask()));
#endif
  out.push_back(htonl(INADDR_BROADCAST));
  return out;
}

// Asks the network where the library is. A linked device takes only an answer that knows its key, so on somebody else's
// Wi-Fi it says nothing about itself and follows no foreign list.
std::string findMac(Server& server, const std::function<bool()>& stop) {
  const int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (fd < 0) return "";
  const int yes = 1;
  setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
  timeval wait = {0, 300000};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
  sockaddr_in to = {};
  to.sin_family = AF_INET;
  to.sin_port = htons(FIND_PORT);
  std::vector<uint32_t> targets = broadcastAddresses();
  if (server.address) targets.push_back(server.address);
#if defined(SIMULATOR)
  if (const char* port = getenv("CROSSPOINT_SIM_LIBRARY_PORT")) {
    to.sin_port = htons(static_cast<uint16_t>(atoi(port)));
    targets = {htonl(INADDR_LOOPBACK)};
  }
#endif
  const std::string nonce = randomHex(4), question = "CPLIB1 " + server.id + " " + nonce;
  Sha256 sha;
  const std::string secret = server.key + nonce;
  sha.update(reinterpret_cast<const uint8_t*>(secret.data()), secret.size());
  const std::string proof = sha.hex();
  std::string url;
  for (int i = 0; i < 10 && url.empty() && !stop(); i++) {
#if defined(SIMULATOR)
    // Phones and some routers drop broadcasts: after two tries, ask every address of a home network one by one.
    if (i == 4 && !getenv("CROSSPOINT_SIM_LIBRARY_PORT")) {
      const std::vector<uint32_t> networks = targets;
      for (const uint32_t network : networks) {
        if ((ntohl(network) & 255) != 255 || ntohl(network) == INADDR_BROADCAST) continue;
        for (uint32_t host = 1; host < 255; host++) targets.push_back(htonl((ntohl(network) & ~255u) | host));
      }
    }
#endif
    for (const uint32_t target : targets) {
      if (i % 2) break;
      to.sin_addr.s_addr = target;
      sendto(fd, question.data(), question.size(), 0, reinterpret_cast<sockaddr*>(&to), sizeof(to));
    }
    char answer[128];
    sockaddr_in from = {};
    socklen_t size = sizeof(from);
    const int n = recvfrom(fd, answer, sizeof(answer) - 1, 0, reinterpret_cast<sockaddr*>(&from), &size);
    if (n <= 0) continue;
    answer[n] = '\0';
    unsigned port = 0;
    char given[65] = {};
    if (sscanf(answer, "CPLIB1 %5u %64s", &port, given) != 2 || !port || port > 65535) continue;
    if (server.linked && proof != given) continue;
    const uint32_t ip = ntohl(from.sin_addr.s_addr);
    char text[40];
    snprintf(text, sizeof(text), "http://%u.%u.%u.%u:%u", static_cast<unsigned>(ip >> 24),
             static_cast<unsigned>(ip >> 16 & 255), static_cast<unsigned>(ip >> 8 & 255),
             static_cast<unsigned>(ip & 255), port);
    url = text;
    server.address = from.sin_addr.s_addr;
  }
  close(fd);
  return url;
}

// A damaged index is an empty one: everything then counts as never synced, which can add a book but not delete one.
Index loadIndex() {
  Index index;
  std::string text;
  JsonDocument doc;
  if (!Storage.exists(INDEX_FILE) || !Storage.readFileToString(TAG, INDEX_FILE, 512 * 1024, text) ||
      deserializeJson(doc, text)) {
    return index;
  }
  for (JsonPairConst p : doc["files"].as<JsonObjectConst>()) {
    index.files[p.key().c_str()] = {p.value()["s"] | 0u, p.value()["m"] | 0u, p.value()["h"] | "", p.value()["y"] | "",
                                    p.value()["c"] | false};
  }
  for (JsonPairConst p : doc["deleted"].as<JsonObjectConst>()) index.deleted[p.key().c_str()] = p.value() | "";
  return index;
}

bool saveIndex(const Index& index) {
  JsonDocument doc;
  const auto files = doc["files"].to<JsonObject>();
  for (const auto& [name, e] : index.files) {
    const auto o = files[name].to<JsonObject>();
    o["s"] = e.size;
    o["m"] = e.modified;
    o["h"] = e.hash;
    o["y"] = e.synced;
    o["c"] = e.clean;
  }
  const auto deleted = doc["deleted"].to<JsonObject>();
  for (const auto& [name, hash] : index.deleted) deleted[name] = hash;
  String text;
  serializeJson(doc, text);
  const std::string tmp = std::string(INDEX_FILE) + ".tmp";
  return Storage.writeFile(tmp.c_str(), text) && Storage.replaceFile(tmp.c_str(), INDEX_FILE);
}

// Moves the notes made since the last run into the index, and only then drops them.
bool takeNotes(Index& index) {
  std::lock_guard guard(lock);
  std::string text;
  if (!Storage.exists(NOTES_FILE)) return true;
  if (!Storage.readFileToString(TAG, NOTES_FILE, 64 * 1024, text)) return false;
  size_t at = 0;
  for (size_t end; (end = text.find('\n', at)) != std::string::npos; at = end + 1) {
    const std::string name = text.substr(at, end - at);
    std::erase_if(index.files, [&](const auto& f) {  // a file added again under this name starts as a new one
      if (f.first != name && f.first.rfind(name + "/", 0) != 0) return false;
      if (!f.second.synced.empty()) index.deleted[f.first] = f.second.synced;
      return true;
    });
  }
  return saveIndex(index) && Storage.remove(NOTES_FILE);
}

std::string hashFile(const std::string& path, const std::function<bool()>& stop) {
  HalFile file;
  if (!Storage.openFileForRead(TAG, path, file)) return "";
  const auto buffer = std::make_unique<uint8_t[]>(CHUNK);
  Sha256 sha;
  size_t left = file.size();
  while (left) {
    if (stop()) return "";
    const int n = file.read(buffer.get(), std::min(left, CHUNK));
    if (n <= 0) return "";
    sha.update(buffer.get(), n);
    left -= n;
  }
  return sha.hex();
}

// Adds every file below `dir` ("Books/...") to `found`. False: the card could not be read to the end.
bool collect(const std::string& dir, Index& index, Local& found, const std::function<bool()>& stop,
             const int depth = 0) {
  std::vector<std::string> below;
  std::vector<std::pair<std::string, Entry>> files;
  {
    HalFile folder = Storage.open(("/" + dir).c_str());
    if (!folder || !folder.isDirectory()) return !Storage.exists(("/" + dir).c_str());
    char name[256];
    while (HalFile file = folder.openNextFile()) {
      if (stop()) return false;
      file.getName(name, sizeof(name));
      if (skipped(name)) continue;
      const std::string path = dir + "/" + name;
      if (file.isDirectory()) {
        if (depth < 4) below.push_back(path);
      } else {
        files.push_back({path, {static_cast<uint32_t>(file.size()), file.modificationTime(), "", ""}});
      }
    }
  }
  for (auto& [path, e] : files) {
    Entry& known = index.files[path];
    if (known.hash.empty() || known.size != e.size || known.modified != e.modified) {
      e.hash = hashFile("/" + path, stop);
      if (e.hash.empty()) return false;
      e.synced = known.synced;
      e.clean = known.hash.empty() || (known.clean && known.hash == e.hash);
      index.filesMoved = true;
      known = e;
    }
    found[path] = {known.hash, known.synced};
  }
  return std::all_of(below.begin(), below.end(),
                     [&](const std::string& d) { return collect(d, index, found, stop, depth + 1); });
}

std::string encode(const std::string& text) {
  std::string out;
  for (const unsigned char c : text) {
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '/') {
      out += static_cast<char>(c);
    } else {
      char hex[4];
      snprintf(hex, sizeof(hex), "%%%02X", c);
      out += hex;
    }
  }
  return out;
}

int request(const Server& server, const char* method, const std::string& target, const std::string& body,
            const std::function<bool(const uint8_t*, size_t)>& onData, const std::function<bool()>& stop) {
  freeink::SecureHttpClient http;
  if (!http.begin(server.url + target)) return 0;
  http.setTimeout(TIMEOUT_MS);
  http.addHeader("X-Device-Key", server.key);
  if (!body.empty()) http.addHeader("X-Encoding", "base64");
  const int status = http.sendRequest(method, reinterpret_cast<const uint8_t*>(body.data()), body.size(), onData, stop);
  return http.aborted() ? 0 : status;
}

// What a device made from the file itself: its text, layout and pictures. Reused whenever it exists, so left in place
// it would show the old version. Everything else (place, sync agreement, clippings) is the reader's and stays.
bool madeFromFile(const std::string_view name) {
  return name == "book.bin" || name == "lexicon.bin" || name == "links.bin" || name.starts_with("css_rules.cache") ||
         name.starts_with("img_") ||
         (name.ends_with(".bmp") && (name.starts_with("cover") || name.starts_with("thumb_")));
}

void forgetOldVersion(const std::string& path) {
  const std::string cache = Epub(path, "/.crosspoint").getCachePath();
  for (const char* dir : {"/sections", "/html"}) {
    if (Storage.exists((cache + dir).c_str())) Storage.removeDir((cache + dir).c_str());
  }
  // A book can have hundreds of pictures: a few names at a time, and never while the folder is being read.
  constexpr size_t BATCH = 16;
  std::vector<std::string> names;
  do {
    names.clear();
    {
      HalFile folder = Storage.open(cache.c_str());
      if (!folder || !folder.isDirectory()) return;
      char name[64];
      while (names.size() < BATCH) {
        HalFile file = folder.openNextFile();
        if (!file) break;
        file.getName(name, sizeof(name));
        if (!file.isDirectory() && madeFromFile(name)) names.push_back(name);
      }
    }
    for (const auto& name : names) {
      if (!Storage.remove((cache + "/" + name).c_str())) return;
    }
  } while (names.size() == BATCH);
}

void dropDictionaryIndex(const std::string& path) {
  const std::string stem = path.substr(0, path.rfind('.'));
  for (const char* end : {".qidx", ".sidx"}) {
    if (Storage.exists((stem + end).c_str())) Storage.remove((stem + end).c_str());
  }
}

bool download(const Server& server, const Action& a, const uint32_t size, Entry& out,
              const std::function<bool()>& stop) {
  const std::string path = "/" + a.path, part = path + ".part";
  Storage.ensureDirectoryExists(path.substr(0, path.rfind('/')).c_str());
  Sha256 sha;
  size_t got = 0;
  bool written = true;
  {
    HalFile file;
    if (!Storage.openFileForWrite(TAG, part, file)) return false;
    const int status = request(
        server, "GET", "/v1/file?path=" + encode(a.path), "",
        [&](const uint8_t* data, const size_t len) {
          written = got + len <= size && file.write(data, len) == len;
          if (written) sha.update(data, len);
          got += len;
          return written;
        },
        stop);
    file.close();
    if (status != 200) written = false;
  }
  // Checked before it takes the name of a book: a cut or damaged transfer never replaces a good file.
  if (!written || got != size || sha.hex() != a.hash ||
      !unlessOpen(a.path, [&] { return Storage.replaceFile(part.c_str(), path.c_str()); })) {
    Storage.remove(part.c_str());
    return false;
  }
  a.path.rfind("dictionaries/", 0) == 0 ? dropDictionaryIndex(path) : forgetOldVersion(path);
  HalFile file;
  if (!Storage.openFileForRead(TAG, path, file)) return false;
  out = {static_cast<uint32_t>(file.size()), file.modificationTime(), a.hash, a.hash};
  return true;
}

int upload(const Server& server, const Action& a, const std::function<bool()>& stop) {
  std::string data;
  {
    HalFile file;
    if (!Storage.openFileForRead(TAG, "/" + a.path, file) || file.size() > MAX_UPLOAD) return 0;
    data.resize(file.size());
    if (file.read(data.data(), data.size()) != static_cast<int>(data.size())) return 0;
  }
  const String body = base64::encode(reinterpret_cast<const uint8_t*>(data.data()), data.size());
  data = std::string();
  return request(
      server, "PUT", "/v1/file?path=" + encode(a.path) + "&hash=" + a.hash + "&base=" + a.base,
      std::string(body.c_str()), [](const uint8_t*, size_t) { return true; }, stop);
}
}  // namespace

bool configured() { return loadServer().linked; }

void noteDeleted(const std::string& path) {
  const bool ours = std::any_of(std::begin(TOPS), std::end(TOPS),
                                [&](const char* top) { return path.rfind(std::string("/") + top + "/", 0) == 0; });
  if (!ours || !configured()) return;
  std::lock_guard guard(lock);
  HalFile file = Storage.open(NOTES_FILE, O_WRONLY | O_CREAT | O_APPEND);
  const std::string line = path.substr(1) + "\n";
  if (!file || file.write(line.data(), line.size()) != line.size()) LOG_ERR(TAG, "Could not note a deletion");
}

void setOpenBook(const std::string& path) {
  std::lock_guard guard(lock);
  openBook = path;
}

namespace {
void shareOpened(const Server& server, Opened& opened, const std::function<bool()>& stop) {
  std::string body, answer;
  for (const auto& [path, at] : opened) body += std::to_string(at) + "\t" + path.substr(1) + "\n";
  opened.clear();
  const int status = request(
      server, "POST", "/v1/opened", body,
      [&](const uint8_t* data, const size_t len) {
        answer.append(reinterpret_cast<const char*>(data), len);
        return answer.size() <= MAX_LIST;
      },
      stop);
  if (status != 200) return;
  for (size_t at = 0, end; (end = answer.find('\n', at)) != std::string::npos; at = end + 1) {
    const size_t tab = answer.find('\t', at);
    if (tab < end) opened.emplace_back("/" + answer.substr(tab + 1, end - tab - 1), strtoul(&answer[at], nullptr, 10));
  }
}
}  // namespace

void run(const std::function<bool()>& stop, Opened& opened) {
  Opened mine;
  mine.swap(opened);
  Server server = loadServer();
  if (server.id.size() != 16 || server.key.size() != 64) {
    server = {"", randomHex(2), randomHex(8), false};
    if (!saveServer(server)) return;
  }
  const uint32_t before = server.address;
  server.url = findMac(server, stop);
  if (server.url.empty() || stop()) {
    LOG_INF(TAG, "The Mac is not on this network");
    return;
  }
  const auto ignore = [](const uint8_t*, size_t) { return true; };
  std::string text;
  const int status = request(
      server, "GET", "/v1/list", "",
      [&](const uint8_t* data, const size_t len) {
        text.append(reinterpret_cast<const char*>(data), len);
        return text.size() <= MAX_LIST;
      },
      stop);
  if (status == 401) {
#if defined(__ANDROID__)
    const char* name = "Phone";
#elif defined(CROSSPOINT_KINDLE_NATIVE)
    const char* name = "Kindle";
#else
    const char* name = "Xteink";
#endif
#if defined(SIMULATOR)
    if (const char* given = getenv("CROSSPOINT_SIM_DEVICE_NAME")) name = given;
#endif
    request(server, "POST", "/v1/pair?id=" + server.id + "&name=" + std::string(name), "", ignore, stop);
    LOG_INF(TAG, "Asked the Mac to be linked");
    return;
  }
  Remote remote;
  if (status != 200 || !parseList(text, remote)) {
    LOG_DBG(TAG, "The Mac did not answer (%d)", status);
    return;
  }
  if (!server.linked || server.address != before) {
    server.linked = true;
    saveServer(server);
  }
  shareOpened(server, mine, stop);
  opened.swap(mine);
  Index index = loadIndex();
  Local local;
  if (!takeNotes(index)) return;
  const bool whole =
      std::all_of(std::begin(TOPS), std::end(TOPS), [&](const char* top) { return collect(top, index, local, stop); });
  if (whole && std::erase_if(index.files, [&](const auto& e) { return !local.count(e.first); }))
    index.filesMoved = true;
  if (index.filesMoved) library::markLibraryIndexDirty();
  for (auto& [name, e] : index.files) {  // replaced by a cable, or by a release that left the old text and cover behind
    if (e.clean || stop()) continue;
    e.clean = name.rfind("dictionaries/", 0) == 0 || unlessOpen(name, [&] {
                forgetOldVersion("/" + name);
                return true;
              });
  }
  saveIndex(index);
  if (!whole) return;

  int done = 0, left = 0;
  bool booksChanged = false;
  for (const auto& a : plan(remote, local, index.deleted)) {
    if (stop()) {
      left++;
      continue;
    }
    bool ok = false;
    switch (a.op) {
      case Op::MarkSynced:
        index.files[a.path].synced = a.hash;
        ok = true;
        break;
      case Op::Forget:
        index.deleted.erase(a.path);
        ok = true;
        break;
      case Op::RemoveRemote: {
        const int answer = request(
            server, "POST", "/v1/delete?path=" + encode(a.path) + "&hash=" + a.hash, "",
            [](const uint8_t*, size_t) { return true; }, stop);
        ok = answer == 200 || answer == 409;  // 409: a newer version is there; the next run fetches it
        if (ok) index.deleted.erase(a.path);
        break;
      }
      case Op::RemoveLocal:
        ok = unlessOpen(a.path, [&] { return removeBookFile("/" + a.path, /*note=*/false); });
        if (ok) index.files.erase(a.path);
        booksChanged |= ok;
        break;
      case Op::Download: {
        if (isOpen(a.path)) break;
        Entry e;
        ok = download(server, a, remote.at(a.path).size, e, stop);
        if (ok) index.files[a.path] = e;
        booksChanged |= ok;
        break;
      }
      case Op::Upload: {
        const int answer = upload(server, a, stop);
        ok = answer == 200 || answer == 409;  // 409: ours is kept on the Mac, its version comes next
        if (answer == 410) {                  // not one of the library's books; the Mac has kept a copy
          ok = unlessOpen(a.path, [&] { return removeBookFile("/" + a.path, /*note=*/false); });
          if (ok) index.files.erase(a.path);
          booksChanged |= ok;
        }
        if (answer == 200) index.files[a.path].synced = a.hash;
        break;
      }
    }
    if (ok) index.deleted.erase(local.count(a.path) ? a.path : std::string());
    LOG_INF(TAG, "%s op %d %s", ok ? "Did" : "Could not do", static_cast<int>(a.op), a.path.c_str());
    ok ? done++ : left++;
    saveIndex(index);
  }
  if (booksChanged) library::markLibraryIndexDirty();
  if (!stop()) request(server, "POST", "/v1/report?left=" + std::to_string(left), "", ignore, stop);
  LOG_INF(TAG, "Book sync: %d done, %d left", done, left);
}

}  // namespace booksync
