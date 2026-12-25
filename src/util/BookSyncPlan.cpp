#include "BookSyncPlan.h"

#include <algorithm>
#include <charconv>

namespace booksync {
namespace {
std::string_view take(std::string_view& text, const char end) {
  const size_t at = text.find(end);
  const std::string_view part = text.substr(0, at);
  text = at == std::string_view::npos ? std::string_view{} : text.substr(at + 1);
  return part;
}

bool number(const std::string_view text, uint32_t& out) {
  const auto result = std::from_chars(text.data(), text.data() + text.size(), out);
  return result.ec == std::errc{} && result.ptr == text.data() + text.size() && !text.empty();
}

// The library only names files in these two folders; anything else would write where a book does not belong.
bool safePath(const std::string_view path) {
  if (path.rfind("Books/", 0) != 0 && path.rfind("read/", 0) != 0 && path.rfind("dictionaries/", 0) != 0) return false;
  if (path.back() == '/' || path.find("//") != std::string_view::npos) return false;
  return path.find("/.") == std::string_view::npos && path.find('\\') == std::string_view::npos;
}
}  // namespace

bool parseList(std::string_view text, Remote& out) {
  out.clear();
  std::string_view header = take(text, '\n');
  uint32_t rev = 0, rows = 0;
  if (take(header, '\t') != "rev" || !number(take(header, '\t'), rev) || !number(take(header, '\t'), rows))
    return false;
  Remote files;
  for (uint32_t i = 0; i < rows; i++) {
    std::string_view line = take(text, '\n');
    const std::string_view state = take(line, '\t');
    RemoteFile file;
    file.live = state == "live";
    if (!file.live && state != "gone") return false;
    file.hash = take(line, '\t');
    if (file.hash.size() != 64 || !number(take(line, '\t'), file.size) || line.empty() || !safePath(line)) return false;
    files.emplace(std::string(line), std::move(file));
  }
  if (take(text, '\n') != "end" || files.size() != rows) return false;
  out = std::move(files);
  return true;
}

std::vector<Action> plan(const Remote& remote, const Local& local, const Deletions& deletions) {
  std::vector<Action> actions;
  for (const auto& [path, hash] : deletions) {
    if (local.count(path)) continue;  // added again since: treated as a file below
    const auto there = remote.find(path);
    // A newer version that this reader never saw is not what was deleted: it is downloaded below.
    const bool same = there != remote.end() && there->second.live && there->second.hash == hash;
    actions.push_back({same ? Op::RemoveRemote : Op::Forget, path, hash, ""});
  }
  for (const auto& [path, file] : remote) {
    const auto here = local.find(path);
    if (here == local.end()) {
      const auto deleted = deletions.find(path);
      if (file.live && (deleted == deletions.end() || deleted->second != file.hash)) {
        actions.push_back({Op::Download, path, file.hash, ""});
      }
      continue;
    }
    const LocalFile& mine = here->second;
    const bool changedHere = mine.hash != mine.synced;
    if (!file.live) {
      // Only the version that was deleted goes. One this device changed, or added anew, is a new book.
      if (!changedHere) {
        actions.push_back({Op::RemoveLocal, path, mine.hash, ""});
      } else {
        actions.push_back({Op::Upload, path, mine.hash, mine.synced});
      }
    } else if (mine.hash == file.hash) {
      if (changedHere) actions.push_back({Op::MarkSynced, path, mine.hash, ""});
    } else if (changedHere && mine.synced == file.hash) {
      actions.push_back({Op::Upload, path, mine.hash, mine.synced});
    } else if (changedHere) {
      // Both sides differ and neither is known to be older: the library keeps a copy of ours, then we take its version.
      actions.push_back({Op::Upload, path, mine.hash, mine.synced});
      actions.push_back({Op::Download, path, file.hash, ""});
    } else {
      actions.push_back({Op::Download, path, file.hash, ""});
    }
  }
  for (const auto& [path, mine] : local) {
    if (!remote.count(path)) actions.push_back({Op::Upload, path, mine.hash, ""});
  }
  // A conflict's upload has to come before its download, so it counts as a download here.
  const auto rank = [&](const Action& a) {
    if (a.op == Op::Download) return 1;
    if (a.op != Op::Upload) return 0;
    const bool conflict = std::any_of(actions.begin(), actions.end(),
                                      [&](const Action& b) { return b.op == Op::Download && b.path == a.path; });
    return conflict ? 1 : 2;
  };
  std::vector<std::pair<int, size_t>> order;
  for (size_t i = 0; i < actions.size(); i++) order.emplace_back(rank(actions[i]), i);
  std::sort(order.begin(), order.end());
  std::vector<Action> sorted;
  sorted.reserve(actions.size());
  for (const auto& [_, i] : order) sorted.push_back(std::move(actions[i]));
  return sorted;
}

}  // namespace booksync
