#include "TilesTheme.h"

#include <GfxRenderer.h>
#include <HalGPIO.h>
#include <HalStorage.h>
#include <I18n.h>

#include <algorithm>
#include <string>
#include <vector>

#include "RecentBooksStore.h"
#include "components/UITheme.h"
#include "fontIds.h"

namespace {
constexpr int radius = 14;
constexpr int border = 2;
constexpr int pad = 12;
constexpr int iconSize = 48;
constexpr int stroke = 3;
constexpr int maxTileHeight = 200;
constexpr int columns = 2;

void ring(const GfxRenderer& r, int cx, int cy, int d, bool ink) {
  r.fillRoundedRect(cx - d / 2, cy - d / 2, d, d, d / 2, ink ? Color::Black : Color::White);
  const int inner = d - 2 * stroke;
  r.fillRoundedRect(cx - inner / 2, cy - inner / 2, inner, inner, inner / 2, ink ? Color::White : Color::Black);
}

// Line icons drawn from primitives: crisp at any size, no bitmap data.
bool drawLineIcon(const GfxRenderer& r, UIIcon icon, int x, int y, int s, bool ink) {
  const auto line = [&](int x1, int y1, int x2, int y2) { r.drawLine(x1, y1, x2, y2, stroke, ink); };
  switch (icon) {
    case UIIcon::Folder:
      r.drawRoundedRect(x, y + s * 3 / 10, s, s * 6 / 10, stroke, 5, ink);
      line(x, y + s * 3 / 10, x, y + s / 8);
      line(x, y + s / 8, x + s * 4 / 10, y + s / 8);
      line(x + s * 4 / 10, y + s / 8, x + s / 2, y + s * 3 / 10);
      return true;
    case UIIcon::Library: {
      const int w = s / 5;
      const int heights[] = {s * 4 / 5, s, s * 7 / 10};
      for (int i = 0; i < 3; i++) {
        const int bx = x + 2 + i * (w + s / 10);
        r.drawRect(bx, y + s - heights[i], w, heights[i], stroke, ink);
        line(bx + stroke, y + s - heights[i] + s / 6, bx + w - stroke, y + s - heights[i] + s / 6);
      }
      line(x, y + s - 1, x + s, y + s - 1);
      return true;
    }
    case UIIcon::Transfer: {
      const int a = x + s * 3 / 10;
      const int b = x + s * 7 / 10;
      const int h = s / 5;
      line(a, y + 2, a, y + s - 2);
      line(a, y + 2, a - h, y + 2 + h);
      line(a, y + 2, a + h, y + 2 + h);
      line(b, y + 2, b, y + s - 2);
      line(b, y + s - 2, b - h, y + s - 2 - h);
      line(b, y + s - 2, b + h, y + s - 2 - h);
      return true;
    }
    case UIIcon::Settings: {
      const int d = s / 4;
      const int rows[] = {y + s / 6, y + s / 2, y + s * 5 / 6};
      const int knobs[] = {x + s * 7 / 10, x + s * 3 / 10, x + s * 6 / 10};
      for (int i = 0; i < 3; i++) {
        line(x, rows[i], x + s, rows[i]);
        ring(r, knobs[i], rows[i], d, ink);
      }
      return true;
    }
    case UIIcon::Book: {
      const int mid = x + s / 2;
      r.drawRoundedRect(x, y + s / 8, s / 2 + stroke / 2, s * 3 / 4, stroke, 4, true, false, true, false, ink);
      r.drawRoundedRect(mid - stroke / 2, y + s / 8, s / 2 + stroke / 2, s * 3 / 4, stroke, 4, false, true, false, true,
                        ink);
      return true;
    }
    case UIIcon::Plugins:
    case UIIcon::Blocks: {
      const int c = s * 2 / 5;
      r.drawRoundedRect(x, y + s - c, c, c, stroke, 4, ink);
      r.drawRoundedRect(x + s - c, y + s - c, c, c, stroke, 4, ink);
      r.drawRoundedRect(x, y + s - 2 * c - 4, c, c, stroke, 4, ink);
      r.drawRoundedRect(x + s - c + 2, y + 2, c, c, stroke, 4, ink);
      return true;
    }
    default:
      return false;
  }
}
}  // namespace

void TilesTheme::drawButtonHints(GfxRenderer& renderer, const char* btn1, const char* btn2, const char* btn3,
                                 const char* btn4) const {
  if (gpio.hasTouch()) return;

  const auto orientation = renderer.getOrientation();
  renderer.setOrientation(GfxRenderer::Orientation::Portrait);

  const int pageHeight = renderer.getScreenHeight();
  constexpr int width = 80;
  constexpr int height = 36;
  constexpr int stub = 10;
  constexpr int narrow[] = {58, 146, 254, 342};
  constexpr int wide[] = {65, 157, 291, 383};
  const int* positions = renderer.getScreenWidth() >= 528 ? wide : narrow;
  const char* labels[] = {btn1, btn2, btn3, btn4};
  const bool grayscale = renderer.getRenderMode() != GfxRenderer::BW && !renderer.grayPlanesAreAbsolute();

  for (int i = 0; i < 4; i++) {
    const int x = positions[i];
    const bool full = labels[i] != nullptr && labels[i][0] != '\0';
    const int h = full ? height : stub;
    const int y = pageHeight - h - 4;
    renderer.fillRoundedRect(x, y, width, h, 8, grayscale ? Color::Black : Color::White);
    if (grayscale) continue;
    renderer.drawRoundedRect(x, y, width, h, border, 8, true);
    if (full) drawHintLabel(renderer, SMALL_FONT_ID, labels[i], x, width, y, h);
  }

  renderer.setOrientation(orientation);
}

void TilesTheme::drawButtonMenu(GfxRenderer& renderer, Rect rect, int buttonCount, int selectedIndex,
                                const std::function<std::string(int index)>& buttonLabel,
                                const std::function<UIIcon(int index)>& rowIcon) const {
  if (buttonCount <= 0) return;
  const auto& m = TilesMetrics::values;
  const int gap = m.menuSpacing;
  const int left = rect.x + m.contentSidePadding;
  const int width = rect.width - 2 * m.contentSidePadding;
  const int tileWidth = (width - gap * (columns - 1)) / columns;
  const int rows = (buttonCount + columns - 1) / columns;
  const int bottom = renderer.getScreenHeight() - m.buttonHintsHeight - gap;
  const int tileHeight = std::min(maxTileHeight, (bottom - rect.y - gap * (rows - 1)) / rows);
  const int labelHeight = renderer.getLineHeight(UI_12_FONT_ID);

  for (int i = 0; i < buttonCount; i++) {
    const int col = i % columns;
    const int row = i / columns;
    // A lone last tile spans the full width.
    const bool spans = i == buttonCount - 1 && col == 0;
    const int x = left + col * (tileWidth + gap);
    const int y = rect.y + row * (tileHeight + gap);
    const int w = spans ? width : tileWidth;
    const bool selected = i == selectedIndex;

    if (selected) {
      renderer.fillRoundedRect(x, y, w, tileHeight, radius, Color::Black);
    } else {
      renderer.drawRoundedRect(x, y, w, tileHeight, border, radius, true);
    }

    const int blockHeight = iconSize + pad + labelHeight;
    const int iconY = y + (tileHeight - blockHeight) / 2;
    const int iconX = x + (w - iconSize) / 2;
    const UIIcon icon = rowIcon ? rowIcon(i) : UIIcon::None;
    drawLineIcon(renderer, icon, iconX, iconY, iconSize, !selected);

    const std::string label =
        renderer.truncatedText(UI_12_FONT_ID, buttonLabel(i).c_str(), w - 2 * pad, EpdFontFamily::BOLD);
    const int labelWidth = renderer.getTextWidth(UI_12_FONT_ID, label.c_str(), EpdFontFamily::BOLD);
    renderer.drawText(UI_12_FONT_ID, x + (w - labelWidth) / 2, iconY + iconSize + pad, label.c_str(), !selected,
                      EpdFontFamily::BOLD);
  }
}

void TilesTheme::drawRecentBookCover(GfxRenderer& renderer, Rect rect, const std::vector<RecentBook>& recentBooks,
                                     const int selectorIndex, bool& coverRendered, bool& coverBufferStored,
                                     bool& bufferRestored, std::function<bool()> storeCoverBuffer) const {
  const auto& m = TilesMetrics::values;
  const int x = rect.x + m.contentSidePadding;
  const int y = rect.y;
  const int w = rect.width - 2 * m.contentSidePadding;
  const int h = rect.height;
  const int coverH = m.homeCoverHeight;
  const int coverX = x + pad;
  const int coverY = y + (h - coverH) / 2;
  static int coverW = coverH * 3 / 5;

  if (recentBooks.empty()) {
    renderer.drawRoundedRect(x, y, w, h, border, radius, true);
    UITheme::drawCenteredText(renderer, Rect{x, y, w, h}, UI_12_FONT_ID, y + h / 2 - renderer.getLineHeight(UI_12_FONT_ID),
                              tr(STR_NO_OPEN_BOOK), true, EpdFontFamily::BOLD);
    UITheme::drawCenteredText(renderer, Rect{x, y, w, h}, UI_10_FONT_ID, y + h / 2 + 4, tr(STR_START_READING));
    return;
  }

  const RecentBook& book = recentBooks[0];
  if (!coverRendered) {
    bool hasCover = false;
    if (!book.coverBmpPath.empty()) {
      HalFile file;
      if (Storage.openFileForRead("HOME", UITheme::getCoverThumbPath(book.coverBmpPath, coverH), file)) {
        Bitmap bitmap(file);
        if (bitmap.parseHeaders() == BmpReaderError::Ok) {
          coverW = bitmap.getWidth();
          hasCover = drawCoverThumbFill(renderer, bitmap, Rect{coverX, coverY, coverW, coverH});
        }
        file.close();
      }
    }
    if (!hasCover) drawCoverPlaceholder(renderer, Rect{coverX, coverY, coverW, coverH});
    renderer.drawRect(coverX, coverY, coverW, coverH, true);
    coverBufferStored = storeCoverBuffer();
    coverRendered = coverBufferStored;
  }

  // The cover is kept in a snapshot; paint the card around it so it is not reloaded on every move.
  const bool selected = selectorIndex == 0;
  if (selected) {
    const int right = coverX + coverW;
    renderer.fillRoundedRect(x, y, w, coverY - y, radius, true, true, false, false, Color::Black);
    renderer.fillRoundedRect(x, coverY + coverH, w, y + h - coverY - coverH, radius, false, false, true, true,
                             Color::Black);
    renderer.fillRect(x, coverY, coverX - x, coverH, true);
    renderer.fillRect(right, coverY, x + w - right, coverH, true);
  } else {
    renderer.drawRoundedRect(x, y, w, h, border, radius, true);
  }

  const int textX = coverX + coverW + pad + 4;
  const int textW = x + w - pad - textX;
  const bool ink = !selected;
  const int smallH = renderer.getLineHeight(SMALL_FONT_ID);
  const int titleH = renderer.getLineHeight(UI_12_FONT_ID);
  const auto titleLines = renderer.wrappedText(UI_12_FONT_ID, book.title.c_str(), textW, 4, EpdFontFamily::BOLD);
  const int authorH = book.author.empty() ? 0 : renderer.getLineHeight(UI_10_FONT_ID) + 8;
  const int blockH = smallH + 10 + titleH * static_cast<int>(titleLines.size()) + authorH;
  int ty = y + (h - blockH) / 2;

  renderer.drawText(SMALL_FONT_ID, textX, ty, tr(STR_CONTINUE_READING), ink);
  ty += smallH + 10;
  for (const auto& line : titleLines) {
    renderer.drawText(UI_12_FONT_ID, textX, ty, line.c_str(), ink, EpdFontFamily::BOLD);
    ty += titleH;
  }
  if (!book.author.empty()) {
    const auto author = renderer.truncatedText(UI_10_FONT_ID, book.author.c_str(), textW);
    renderer.drawText(UI_10_FONT_ID, textX, ty + 8, author.c_str(), ink);
  }
}
