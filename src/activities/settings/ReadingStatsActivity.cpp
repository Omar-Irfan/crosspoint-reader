#include "ReadingStatsActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>
#include <Memory.h>
#include <TrustedTime.h>

#include <algorithm>
#include <cstdio>

#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "ReadingYearActivity.h"
#include "util/ReadingActivityView.h"

namespace {
constexpr size_t WEEKS_SHOWN = 12;
constexpr const char* WEEKDAYS[] = {"Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"};

uint32_t secondsInHours(const readinglog::Summary& s, const int from, const int to) {
  uint32_t total = 0;
  for (int h = from; h < to; ++h) total += s.hourSeconds[h];
  return total;
}
}  // namespace

void ReadingStatsActivity::onEnter() {
  Activity::onEnter();
  readinglog::load(trustedtime::trustedNow(), summary);
  requestUpdate();
}

void ReadingStatsActivity::loop() {
  int x = 0;
  int y = 0;
  if (mappedInput.wasPressed(MappedInputManager::Button::Back) || mappedInput.wasScreenTapped(x, y)) {
    finish();
  } else if (mappedInput.wasPressed(MappedInputManager::Button::Confirm) && summary.valid) {
    if (auto activity = makeUniqueNoThrow<ReadingYearActivity>(renderer, mappedInput)) {
      startActivityForResult(std::move(activity), nullptr);
    }
  }
}

void ReadingStatsActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int width = renderer.getScreenWidth();
  const int left = metrics.contentSidePadding;
  const int right = width - metrics.contentSidePadding;
  constexpr int gap = 12;
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, width, metrics.headerHeight}, tr(STR_READING_ACTIVITY));
  int y = metrics.topPadding + metrics.headerHeight + 4;

  if (!summary.valid) {
    renderer.drawCenteredText(UI_10_FONT_ID, renderer.getScreenHeight() / 2 - 10, tr(STR_NO_READING_YET));
  } else {
    // Four numbers in boxes.
    uint32_t perWeekday[7] = {};
    uint32_t monthSeconds = 0;
    int todayYear, todayMonth, todayDay;
    readinglog::civilFromDay(summary.today, todayYear, todayMonth, todayDay);
    for (uint32_t day = summary.startDay; day <= summary.today; ++day) {
      const uint32_t s = summary.seconds[day - summary.startDay];
      perWeekday[readinglog::weekdayOfDay(day)] += s;
      int year, month, dayOfMonth;
      readinglog::civilFromDay(day, year, month, dayOfMonth);
      if (year == todayYear && month == todayMonth) monthSeconds += s;
    }
    const uint32_t* best = std::max_element(perWeekday, perWeekday + 7);
    char week[24], month[24], session[24];
    readingview::formatDuration(readingview::thisWeekSeconds(summary), week, sizeof(week));
    readingview::formatDuration(monthSeconds, month, sizeof(month));
    readingview::formatDuration(summary.sessions > 0 ? summary.totalSeconds / summary.sessions : 0, session,
                                sizeof(session));
    const int tileW = (right - left - gap) / 2;
    constexpr int tileH = 82;
    readingview::drawStatTile(renderer, left, y, tileW, tileH, week, tr(STR_THIS_WEEK));
    readingview::drawStatTile(renderer, left + tileW + gap, y, tileW, tileH, month, tr(STR_THIS_MONTH));
    y += tileH + gap;
    readingview::drawStatTile(renderer, left, y, tileW, tileH, session, tr(STR_AVERAGE_SESSION));
    readingview::drawStatTile(renderer, left + tileW + gap, y, tileW, tileH,
                              *best > 0 ? WEEKDAYS[best - perWeekday] : "-", tr(STR_BEST_DAY));
    y += tileH + gap;

    // Hours per week, oldest on the left; the current week is solid.
    constexpr int weeksH = 186;
    int top = y + readingview::drawCard(renderer, left, y, right - left, weeksH, tr(STR_LAST_12_WEEKS)) + 12;
    uint32_t weekSeconds[WEEKS_SHOWN] = {};
    uint32_t maxWeek = 1;
    for (size_t i = 0; i < WEEKS_SHOWN; ++i) {
      const size_t w = readinglog::HISTORY_WEEKS - WEEKS_SHOWN + i;
      for (size_t d = 0; d < 7; ++d) weekSeconds[i] += summary.seconds[w * 7 + d];
      maxWeek = std::max(maxWeek, weekSeconds[i]);
    }
    const int chartLeft = left + 14;
    const int chartW = right - left - 28;
    const int baseline = y + weeksH - 14;
    const int chartH = baseline - top;
    const int slot = chartW / static_cast<int>(WEEKS_SHOWN);
    for (size_t i = 0; i < WEEKS_SHOWN; ++i) {
      const int h = static_cast<int>(static_cast<uint64_t>(weekSeconds[i]) * chartH / maxWeek);
      if (h <= 0) continue;
      const int x = chartLeft + static_cast<int>(i) * slot;
      if (i + 1 == WEEKS_SHOWN) {
        renderer.fillRoundedRect(x, baseline - h, slot - 6, h, std::min(4, h / 2), Color::Black);
      } else {
        renderer.fillRectDither(x, baseline - h, slot - 6, h, DarkGray);
      }
    }
    renderer.drawLine(chartLeft, baseline, chartLeft + chartW, baseline, true);
    y += weeksH + gap;

    // When you read: four parts of the day, longest bar in black.
    const StrId names[4] = {StrId::STR_MORNING, StrId::STR_AFTERNOON, StrId::STR_EVENING, StrId::STR_NIGHT};
    const uint32_t parts[4] = {secondsInHours(summary, 5, 12), secondsInHours(summary, 12, 17),
                               secondsInHours(summary, 17, 22),
                               secondsInHours(summary, 22, 24) + secondsInHours(summary, 0, 5)};
    const uint32_t maxPart = std::max<uint32_t>(1, *std::max_element(parts, parts + 4));
    const int partsH = renderer.getScreenHeight() - metrics.buttonHintsHeight - 12 - y;
    top = y + readingview::drawCard(renderer, left, y, right - left, partsH, tr(STR_WHEN_YOU_READ)) + 10;
    const int rowH = (y + partsH - 10 - top) / 4;
    constexpr int labelWidth = 130;
    const int barLeft = left + 14 + labelWidth;
    const int barMax = right - 14 - barLeft;
    for (int i = 0; i < 4; ++i) {
      const int ry = top + i * rowH;
      const int lineH = renderer.getLineHeight(UI_10_FONT_ID);
      renderer.drawText(UI_10_FONT_ID, left + 14, ry + (rowH - lineH) / 2, I18N.get(names[i]));
      const int barWidth = static_cast<int>(static_cast<uint64_t>(parts[i]) * barMax / maxPart);
      constexpr int barH = 18;
      const int by = ry + (rowH - barH) / 2;
      if (barWidth <= 0) continue;
      if (parts[i] == maxPart) {
        renderer.fillRoundedRect(barLeft, by, barWidth, barH, barH / 2, Color::Black);
      } else {
        renderer.fillRectDither(barLeft, by, barWidth, barH, DarkGray);
      }
    }
  }

  const auto labels = mappedInput.mapLabels(tr(STR_BACK), summary.valid ? tr(STR_YEAR) : "", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer();
}
