#include "BookshelfActivity.h"

#include <Bitmap.h>
#include <Epub.h>
#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <I18n.h>
#include <LibraryBuilder.h>
#include <LibraryIndexFile.h>
#include <Memory.h>

#include <algorithm>
#include <unordered_set>

#include "CrossPointSettings.h"
#include "RecentBooksStore.h"
#include "components/UITheme.h"
#include "fontIds.h"

namespace {
constexpr int radius = 12;
constexpr int pad = 6;
constexpr int gap = 10;
constexpr size_t MAX_BOOKS = 500;

}  // namespace

void BookshelfActivity::onEnter() {
  RenderLock lock(*this);
  Activity::onEnter();
  loadBooks();
  coversPage = 0;
  makeCovers(0);
  // Launched from Home with Confirm still down: ignore that release.
  confirmHeld = mappedInput.isPressed(MappedInputManager::Button::Confirm);
  requestUpdate(true);
}

// Recently opened books first, then the rest of the library by title.
void BookshelfActivity::loadBooks() {
  books.clear();
  if (RECENT_BOOKS.pruneMissing()) RECENT_BOOKS.saveToFile();
  std::unordered_set<std::string> seen;
  for (const auto& book : RECENT_BOOKS.getBooks()) {
    if (books.size() >= MAX_BOOKS) break;
    books.push_back({book.path, book.title});
    seen.insert(book.path);
  }

  const bool readMetadata = SETTINGS.libraryUseMetadata != 0;
  library::LibraryIndexFile index;
  if (library::isLibraryIndexDirty() || !index.open(library::libraryIndexPath()) ||
      index.header().metadataEnabled != readMetadata) {
    index.close();
    GUI.drawPopup(renderer, tr(STR_LIBRARY_REBUILDING));
    library::BuildStats stats;
    if (!library::buildLibraryIndex("/", stats, readMetadata) || !index.open(library::libraryIndexPath())) {
      LOG_ERR("SHELF", "cannot open library index");
      return;
    }
  }
  const uint16_t count = index.bookCount();
  for (uint16_t row = 0; row < count && books.size() < MAX_BOOKS; row++) {
    const uint16_t ordinal = index.ordinalForRow(library::SortOrder::TitleAsc, row);
    library::ClixRecord record{};
    std::string path;
    if (ordinal == 0xFFFF || !index.readRecord(ordinal, record) || !index.readPath(record, path)) continue;
    if (seen.count(path)) continue;
    std::string title;
    if (!index.readTitle(record, title) || title.empty()) index.readName(record, title);
    books.push_back({std::move(path), std::move(title)});
  }
  index.close();
}

// Covers are made here, on the loop task, never while drawing: opening an EPUB is too
// big for the render stack. Each book is tried once per visit.
void BookshelfActivity::makeCovers(const int page) {
  const int height = coverHeight();
  const int last = std::min(slotCount(), (page + 1) * PER_PAGE);
  for (int slot = page * PER_PAGE; slot < last; slot++) {
    Book& book = books[slot];
    if (!book.thumb.empty() || book.noCover || !FsHelpers::hasEpubExtension(book.path)) continue;
    auto epub = makeUniqueNoThrow<Epub>(book.path, "/.crosspoint");
    if (!epub) {
      LOG_ERR("SHELF", "OOM: cover EPUB");
      return;
    }
    std::string thumb = epub->getThumbBmpPath(height);
    if (!Storage.exists(thumb.c_str())) {
      if (epub->load(false, true)) {
        epub->generateThumbBmp(height);
      } else {
        epub->generateThumbBmpFromSource(height);
      }
    }
    if (Storage.exists(thumb.c_str())) {
      book.thumb = std::move(thumb);
    } else {
      book.noCover = true;
    }
  }
}

void BookshelfActivity::move(const int delta) {
  const int count = slotCount();
  if (count == 0) return;
  selected = ((selected + delta) % count + count) % count;
  if (const int page = selected / PER_PAGE; page != coversPage) {
    // Covers first, so a new page is drawn once.
    RenderLock lock(*this);  // render reads book.thumb
    coversPage = page;
    makeCovers(page);
  }
  requestUpdate();
}

void BookshelfActivity::loop() {
  if (confirmHeld) {
    if (!mappedInput.isPressed(MappedInputManager::Button::Confirm)) confirmHeld = false;
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    onGoHome(HomeMenuItem::LIBRARY);
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    if (selected < slotCount()) onSelectBook(books[selected].path);
    return;
  }
  navigator.onPressAndContinuous({MappedInputManager::Button::Left}, [this] { move(-1); });
  navigator.onPressAndContinuous({MappedInputManager::Button::Right}, [this] { move(1); });
  navigator.onPressAndContinuous({MappedInputManager::Button::Up}, [this] { move(-COLUMNS); });
  navigator.onPressAndContinuous({MappedInputManager::Button::Down}, [this] { move(COLUMNS); });
}

void BookshelfActivity::drawSlot(const int slot, const int x, const int y, const int w, const int h,
                                 const int coverHeight, const bool selected) {
  const bool ink = !selected;
  if (selected) renderer.fillRoundedRect(x, y, w, h, radius, Color::Black);

  const int labelY = y + pad + coverHeight + 6;
  const int labelW = w - 2 * pad;
  const Book& book = books[slot];
  const Rect coverRect{x + pad, y + pad, w - 2 * pad, coverHeight};
  bool drawn = false;
  if (!book.thumb.empty()) {
    HalFile file;
    if (Storage.openFileForRead("SHELF", book.thumb, file)) {
      Bitmap bitmap(file);
      if (bitmap.parseHeaders() == BmpReaderError::Ok) {
        const int cw = std::min(bitmap.getWidth(), coverRect.width);
        const Rect fitted{coverRect.x + (coverRect.width - cw) / 2, coverRect.y, cw, coverHeight};
        // Bitmaps only add ink: clear the slot so a light cover shows on the black selection.
        renderer.fillRect(fitted.x, fitted.y, fitted.width, fitted.height, false);
        drawn = BaseTheme::drawCoverThumbFill(renderer, bitmap, fitted);
        if (drawn) renderer.drawRect(fitted.x, fitted.y, fitted.width, fitted.height, true);
      }
      file.close();
    }
  }
  if (!drawn) {
    // No cover: a plain card with the title on it.
    renderer.fillRoundedRect(coverRect.x, coverRect.y, coverRect.width, coverRect.height, 8, Color::White);
    renderer.drawRoundedRect(coverRect.x, coverRect.y, coverRect.width, coverRect.height, 2, 8, true);
    UITheme::drawCenteredWrappedText(
        renderer, Rect{coverRect.x + 8, coverRect.y + 8, coverRect.width - 16, coverRect.height - 16}, UI_10_FONT_ID,
        book.title.c_str(), 5, true, EpdFontFamily::BOLD);
  }
  const std::string label = renderer.truncatedText(UI_10_FONT_ID, book.title.c_str(), labelW);
  const int lw = renderer.getTextWidth(UI_10_FONT_ID, label.c_str());
  renderer.drawText(UI_10_FONT_ID, x + (w - lw) / 2, labelY, label.c_str(), ink);
}

namespace {
struct ShelfLayout {
  int left, top, slotW, slotH, coverHeight;
};
ShelfLayout shelfLayout(const GfxRenderer& renderer, const int columns, const int rows) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect content = UITheme::getContentArea(renderer);
  const int left = content.x + metrics.contentSidePadding;
  const int width = content.width - 2 * metrics.contentSidePadding;
  const int top = metrics.topPadding + metrics.headerHeight + 4;
  const int bottom = renderer.getScreenHeight() - metrics.buttonHintsHeight - 8;
  const int slotW = (width - gap * (columns - 1)) / columns;
  const int slotH = (bottom - top - gap * (rows - 1)) / rows;
  const int coverHeight = slotH - 2 * pad - 6 - renderer.getLineHeight(UI_10_FONT_ID);
  return {left, top, slotW, slotH, coverHeight};
}
}  // namespace

int BookshelfActivity::coverHeight() const { return shelfLayout(renderer, COLUMNS, ROWS).coverHeight; }

void BookshelfActivity::render(RenderLock&&) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect content = UITheme::getContentArea(renderer);
  const int pageHeight = renderer.getScreenHeight();
  renderer.clearScreen();

  const int page = selected / PER_PAGE;
  const int pages = (slotCount() + PER_PAGE - 1) / PER_PAGE;
  char subtitle[16] = "";
  if (pages > 1) snprintf(subtitle, sizeof(subtitle), "%d/%d", page + 1, pages);
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, renderer.getScreenWidth(), metrics.headerHeight},
                 tr(STR_LIBRARY), pages > 1 ? subtitle : nullptr);

  const auto [left, top, slotW, slotH, coverHeight] = shelfLayout(renderer, COLUMNS, ROWS);

  if (books.empty()) {
    UITheme::drawCenteredText(renderer, content, UI_12_FONT_ID, pageHeight / 2, tr(STR_LIBRARY_EMPTY));
  }
  const int first = page * PER_PAGE;
  const int last = std::min(slotCount(), first + PER_PAGE);
  for (int slot = first; slot < last; slot++) {
    const int i = slot - first;
    drawSlot(slot, left + (i % COLUMNS) * (slotW + gap), top + (i / COLUMNS) * (slotH + gap), slotW, slotH, coverHeight,
             slot == selected);
  }

  const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_OPEN), tr(STR_DIR_LEFT), tr(STR_DIR_RIGHT));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer();
}
