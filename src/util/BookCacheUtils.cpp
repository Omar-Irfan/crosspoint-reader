#include "BookCacheUtils.h"

#include <Epub.h>
#include <FsHelpers.h>
#include <LibraryBuilder.h>
#include <Logging.h>
#include <Xtc.h>

#include "ClippingStore.h"
#include "network/BookSync.h"

bool isBookCacheDirectoryName(const char* name) {
  if (!name) {
    return false;
  }

  constexpr char EPUB_PREFIX[] = "epub_";
  constexpr char TXT_PREFIX[] = "txt_";
  constexpr char XTC_PREFIX[] = "xtc_";

  return strncmp(name, EPUB_PREFIX, std::size(EPUB_PREFIX) - 1) == 0 ||
         strncmp(name, TXT_PREFIX, std::size(TXT_PREFIX) - 1) == 0 ||
         strncmp(name, XTC_PREFIX, std::size(XTC_PREFIX) - 1) == 0;
}

void clearBookCache(const std::string& path) {
  if (FsHelpers::hasReflowableBookExtension(path)) {
    Epub(path, "/.crosspoint").clearCache();
  } else if (FsHelpers::hasXtcExtension(path)) {
    Xtc(path, "/.crosspoint").clearCache();
  } else {
    return;
  }
  LOG_DBG("BookCache", "Done checking metadata cache for: %s", path.c_str());
}

bool removeBookFile(const std::string& path, const bool note) {
  if (!Storage.remove(path.c_str())) return false;
  if (note) booksync::noteDeleted(path);  // so that it leaves the other devices too
  // Every delete path (web /delete, WebDAV, file browser) goes through here; without
  // this the Library keeps listing the book until something else dirties the index.
  if (library::isLibraryBookFile(path)) library::markLibraryIndexDirty();
  clearBookCache(path);
  return ClippingStore::deleteForFilePath(path, "epub");
}
