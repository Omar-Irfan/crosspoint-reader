#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

// What a device has to do so that it and the Mac's library hold the same books. No storage or network in here, so every
// case that could lose a book is tested on the computer (test/book_sync_plan).
namespace booksync {

struct RemoteFile {
  bool live = false;
  std::string hash;
  uint32_t size = 0;
};
using Remote = std::map<std::string, RemoteFile>;

struct LocalFile {
  std::string hash;    // of the file on the card
  std::string synced;  // of the version last seen the same on both sides; empty: never synced
};
using Local = std::map<std::string, LocalFile>;

// Written at the moment the reader presses Delete, never worked out from a file that is not there.
using Deletions = std::map<std::string, std::string>;  // path -> hash that was deleted

enum class Op : uint8_t {
  Download,      // fetch the library's version (replaces an older one here)
  Upload,        // send this device's version; base = its synced hash
  RemoveLocal,   // deleted elsewhere
  RemoveRemote,  // deleted here
  MarkSynced,    // already the same: only remember it
  Forget,        // the deletion is known on both sides
};

struct Action {
  Op op;
  std::string path;
  std::string hash;  // the version the action is about
  std::string base;  // Upload only
};

// False unless the list is whole: header, the promised number of rows, the end line. A list cut short must not be used.
bool parseList(std::string_view text, Remote& out);

// Small, quick actions first, then downloads, then uploads.
std::vector<Action> plan(const Remote& remote, const Local& local, const Deletions& deletions);

}  // namespace booksync
