#include "BookLexicon.h"

#include <Epub.h>
#include <Logging.h>

#include "BookLexiconFormat.h"

namespace {
constexpr char ITEM[] = "META-INF/crosspoint-lexicon.bin";
}

std::string BookLexicon::prepare(const Epub& epub) {
  size_t size = 0;
  if (!epub.getItemSize(ITEM, &size) || size < bookLexicon::HEADER_SIZE) return "";
  const std::string path = epub.getCachePath() + "/lexicon.bin";
  HalFile cached;
  // A copy cut short by a power loss, or left from another build of the book, has another size.
  if (Storage.exists(path.c_str()) && Storage.openFileForRead("BLX", path, cached)) {
    const bool current = cached.size() == size;
    cached.close();
    if (current) return path;
  }
  epub.setupCacheDir();
  if (!epub.extractItemToFile(ITEM, path)) {
    LOG_ERR("BLX", "Could not extract the book's word cards");
    return "";
  }
  LOG_INF("BLX", "Extracted %u bytes of word cards", static_cast<unsigned>(size));
  return path;
}

bool BookLexicon::open(const std::string& path) {
  opened = !path.empty() && Storage.openFileForRead("BLX", path, file);
  return opened;
}

bool BookLexicon::lookup(const std::string& previous, const std::string& word, const std::string& next,
                         std::string& card) {
  if (!opened) return false;
  return bookLexicon::find(
      [this](const size_t offset, void* buffer, const size_t size) {
        return file.seek(offset) && file.read(buffer, size) == static_cast<int>(size);
      },
      bookLexicon::letters(previous.c_str()), bookLexicon::letters(word.c_str()), bookLexicon::letters(next.c_str()),
      card);
}
