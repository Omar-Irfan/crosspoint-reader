#include "ReadingYearActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>
#include <TrustedTime.h>

#include <algorithm>
#include <cstdio>

#include "MappedInputManager.h"
#include "activities/RenderLock.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/ReadingActivityView.h"

namespace {
// ponytail: 16 px per day (27 weeks across a half); change with WEEKS_PER_HALF so the grid fits the panel width.
constexpr int CELL = 15;
// ponytail: a year has at most 54 week columns; two stacked halves of 27 keep each cell readable.
constexpr int WEEKS_PER_HALF = 27;
constexpr int HALF_GAP = 36;  // room for the month names above a half
constexpr int GRID_WIDTH = WEEKS_PER_HALF * CELL;
constexpr char MONTH_INITIALS[] = "JFMAMJJASOND";
constexpr const char* MONTH_NAMES[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                       "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
}  // namespace

void ReadingYearActivity::loadYear(const int yearNumber) {
  // Load aside, then swap under the lock so a frame in flight never sees a half-filled year.
  readinglog::YearSummary loaded;
  readinglog::loadYear(trustedtime::trustedNow(), yearNumber, loaded);
  {
    RenderLock lock(*this);
    year = loaded;
  }
  requestUpdate();
}

void ReadingYearActivity::onEnter() {
  Activity::onEnter();
  loadYear(0);
}

void ReadingYearActivity::loop() {
  if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
    finish();
  } else if (year.valid && mappedInput.wasPressed(MappedInputManager::Button::NavPrevious) &&
             year.year > year.firstYear) {
    loadYear(year.year - 1);
  } else if (year.valid && mappedInput.wasPressed(MappedInputManager::Button::NavNext) && year.year < year.lastYear) {
    loadYear(year.year + 1);
  }
}

void ReadingYearActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int width = renderer.getScreenWidth();
  char title[40];
  snprintf(title, sizeof(title), "%s %d", tr(STR_YEAR), year.year);
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, width, metrics.headerHeight}, year.valid ? title : tr(STR_YEAR));
  int y = metrics.topPadding + metrics.headerHeight + 4;
  const int boxLeft = metrics.contentSidePadding;
  const int boxWidth = width - 2 * metrics.contentSidePadding;
  constexpr int gap = 12;

  if (!year.valid) {
    renderer.drawCenteredText(UI_10_FONT_ID, renderer.getScreenHeight() / 2 - 10, tr(STR_NO_READING_YET));
  } else {
    // Grid: one column per week, Monday on top, shaded against this year's typical day.
    const int left = (width - GRID_WIDTH) / 2;
    const int halfHeight = 7 * CELL + HALF_GAP;
    const int gridBoxH = 2 * halfHeight + 14;
    renderer.drawRoundedRect(boxLeft, y, boxWidth, gridBoxH, 2, 14, true);
    const int gridTop = y + HALF_GAP;
    const uint8_t jan1Row = readinglog::weekdayOfDay(year.jan1);
    uint32_t monthSeconds[12] = {};
    uint32_t total = 0;
    int daysRead = 0;
    const uint16_t typical = readinglog::typicalDaySeconds(year.seconds, year.days);
    for (uint16_t i = 0; i < year.days; ++i) {
      const uint16_t seconds = year.seconds[i];
      const uint8_t level = readinglog::level(seconds, typical);
      if (level > 0) ++daysRead;
      total += seconds;
      int yearNumber, month, dayOfMonth;
      readinglog::civilFromDay(year.jan1 + i, yearNumber, month, dayOfMonth);
      monthSeconds[month - 1] += seconds;

      const int column = (jan1Row + i) / 7;
      const int row = (jan1Row + i) % 7;
      const int half = column / WEEKS_PER_HALF;
      const int x = left + (column % WEEKS_PER_HALF) * CELL;
      const int cy = gridTop + half * halfHeight + row * CELL;
      if (dayOfMonth == 1) renderer.drawText(SMALL_FONT_ID, x, cy - row * CELL - 22, MONTH_NAMES[month - 1]);
      readingview::drawDayCell(renderer, x, cy, CELL - 1, level);
    }
    y += gridBoxH + gap;

    // Two numbers in boxes.
    char days[12];
    char duration[32];
    snprintf(days, sizeof(days), "%d", daysRead);
    readingview::formatDuration(total, duration, sizeof(duration));
    const int tileW = (boxWidth - gap) / 2;
    constexpr int tileH = 82;
    readingview::drawStatTile(renderer, boxLeft, y, tileW, tileH, days, tr(STR_DAYS_READ));
    readingview::drawStatTile(renderer, boxLeft + tileW + gap, y, tileW, tileH, duration, tr(STR_TIME_READ));
    y += tileH + gap;

    // Monthly totals, tallest month in black.
    const int chartBoxH = renderer.getScreenHeight() - metrics.buttonHintsHeight - 12 - y;
    renderer.drawRoundedRect(boxLeft, y, boxWidth, chartBoxH, 2, 14, true);
    const int letterH = renderer.getLineHeight(UI_10_FONT_ID);
    const int baseline = y + chartBoxH - 12 - letterH - 6;
    const int chartHeight = baseline - (y + 16);
    const uint32_t maxMonth = std::max<uint32_t>(1, *std::max_element(monthSeconds, monthSeconds + 12));
    const int chartLeft = boxLeft + 14;
    const int slot = (boxWidth - 28) / 12;
    for (int m = 0; m < 12; ++m) {
      const int h = static_cast<int>(static_cast<uint64_t>(monthSeconds[m]) * chartHeight / maxMonth);
      const int x = chartLeft + m * slot;
      if (h > 0) {
        if (monthSeconds[m] == maxMonth) {
          renderer.fillRoundedRect(x, baseline - h, slot - 8, h, std::min(4, h / 2), Color::Black);
        } else {
          renderer.fillRectDither(x, baseline - h, slot - 8, h, DarkGray);
        }
      }
      const char letter[2] = {MONTH_INITIALS[m], '\0'};
      renderer.drawText(UI_10_FONT_ID, x + (slot - 8 - renderer.getTextWidth(UI_10_FONT_ID, letter)) / 2,
                        baseline + 6, letter);
    }
    renderer.drawLine(chartLeft, baseline, chartLeft + 12 * slot, baseline, true);
  }

  const auto labels =
      mappedInput.mapLabels(tr(STR_BACK), "", year.valid && year.year > year.firstYear ? tr(STR_EARLIER) : "",
                            year.valid && year.year < year.lastYear ? tr(STR_LATER) : "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer();
}
