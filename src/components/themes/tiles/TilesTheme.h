#pragma once

#include "components/themes/lyra/LyraTheme.h"

// Tiles: big outlined boxes, black when selected, simple line icons.
namespace TilesMetrics {
constexpr ThemeMetrics values = [] {
  ThemeMetrics m = LyraMetrics::values;
  m.listRowHeight = 50;
  m.listWithSubtitleRowHeight = 66;
  m.listRowGap = 8;
  m.listRowRadius = 12;
  m.listInset = 20;
  m.listSidePadding = 14;
  m.listSelectionStyle = 0;  // invert fill
  m.listRowBorder = 2;
  m.wordFocusBorder = 2;
  m.headerUnderlineSize = 0;
  m.homeTopPadding = 48;
  m.homeCoverHeight = 210;
  m.homeCoverTileHeight = 236;
  m.homeMenuTopOffset = 16;
  m.menuSpacing = 16;
  m.popupFrameThickness = 2;
  m.popupCornerRadius = 12;
  m.popupTextBold = true;
  m.optionPopupSelectionVPadding = 12;
  m.controlRadius = 12;
  m.sheetRadius = 12;
  m.capsuleRadius = 12;
  return m;
}();
}  // namespace TilesMetrics

class TilesTheme : public LyraTheme {
 public:
  void drawButtonHints(GfxRenderer& renderer, const char* btn1, const char* btn2, const char* btn3,
                       const char* btn4) const override;
  void drawButtonMenu(GfxRenderer& renderer, Rect rect, int buttonCount, int selectedIndex,
                      const std::function<std::string(int index)>& buttonLabel,
                      const std::function<UIIcon(int index)>& rowIcon) const override;
  void drawRecentBookCover(GfxRenderer& renderer, Rect rect, const std::vector<RecentBook>& recentBooks,
                           const int selectorIndex, bool& coverRendered, bool& coverBufferStored, bool& bufferRestored,
                           std::function<bool()> storeCoverBuffer) const override;
};
