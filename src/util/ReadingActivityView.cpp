#include "ReadingActivityView.h"

#include <GfxRenderer.h>
#include <I18n.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "fontIds.h"

namespace readingview {
namespace {
constexpr const char* MONTHS[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
constexpr const char* DAY_LETTERS[] = {"M", "T", "W", "T", "F", "S", "S"};
constexpr uint32_t MIN_PEAK_DATA_SECONDS = 3 * 3600;
constexpr float DEG = 3.14159265f / 180.0f;
// ponytail: day letters and hour labels are English, like MONTHS; translate if a UI language needs it.

int hour12(const int hour) { return hour % 12 == 0 ? 12 : hour % 12; }

// Start hour of the busiest two-hour window, or -1 with too little data.
int peakHour(const readinglog::Summary& summary) {
  uint32_t total = 0;
  for (const uint32_t s : summary.hourSeconds) total += s;
  if (total < MIN_PEAK_DATA_SECONDS) return -1;
  int best = 0;
  uint32_t bestSeconds = 0;
  for (int h = 0; h < 24; ++h) {
    const uint32_t window = summary.hourSeconds[h] + summary.hourSeconds[(h + 1) % 24];
    if (window > bestSeconds) {
      bestSeconds = window;
      best = h;
    }
  }
  return best;
}

uint16_t secondsOn(const readinglog::Summary& summary, const uint32_t day) {
  if (day < summary.startDay || day > summary.today) return 0;
  return summary.seconds[day - summary.startDay];
}

// A point on the dial: degrees clockwise from the top.
void dialPoint(const int cx, const int cy, const int radius, const float degrees, int& x, int& y) {
  x = cx + static_cast<int>(std::lround(radius * std::sin(degrees * DEG)));
  y = cy - static_cast<int>(std::lround(radius * std::cos(degrees * DEG)));
}

void drawCircle(const GfxRenderer& renderer, const int cx, const int cy, const int radius, const bool dotted) {
  int px = 0;
  int py = 0;
  dialPoint(cx, cy, radius, 0, px, py);
  for (int d = 4; d <= 360; d += 4) {
    int x = 0;
    int y = 0;
    dialPoint(cx, cy, radius, static_cast<float>(d), x, y);
    if (dotted) {
      renderer.drawPixel(x, y, true);
    } else {
      renderer.drawLine(px, py, x, y, true);
    }
    px = x;
    py = y;
  }
}

}  // namespace

// "25m" or "1h35", short enough to sit above a day's bar.
void formatShortMinutes(const uint32_t seconds, char* buf, const size_t size) {
  const uint32_t minutes = (seconds + 30) / 60;
  if (minutes < 60) {
    snprintf(buf, size, "%lum", static_cast<unsigned long>(minutes));
  } else {
    snprintf(buf, size, "%luh%02lu", static_cast<unsigned long>(minutes / 60),
             static_cast<unsigned long>(minutes % 60));
  }
}

void formatDuration(const uint32_t seconds, char* buf, const size_t size) {
  const uint32_t minutes = (seconds + 30) / 60;
  if (minutes < 60) {
    snprintf(buf, size, "%lu min", static_cast<unsigned long>(minutes));
  } else if (minutes % 60 == 0) {
    snprintf(buf, size, "%lu h", static_cast<unsigned long>(minutes / 60));
  } else {
    snprintf(buf, size, "%lu h %lu min", static_cast<unsigned long>(minutes / 60),
             static_cast<unsigned long>(minutes % 60));
  }
}

void formatPeakHours(const readinglog::Summary& summary, char* buf, const size_t size) {
  buf[0] = '\0';
  const int best = peakHour(summary);
  if (best < 0) return;
  const int end = (best + 2) % 24;
  const bool sameHalf = (best < 12) == (end < 12) && end != 0;
  if (sameHalf) {
    snprintf(buf, size, "%d-%d %s", hour12(best), hour12(end), best < 12 ? "am" : "pm");
  } else {
    snprintf(buf, size, "%d %s-%d %s", hour12(best), best < 12 ? "am" : "pm", hour12(end), end < 12 ? "am" : "pm");
  }
}

uint32_t thisWeekSeconds(const readinglog::Summary& summary) {
  uint32_t total = 0;
  for (uint32_t day = summary.today - readinglog::weekdayOfDay(summary.today); day <= summary.today; ++day) {
    total += secondsOn(summary, day);
  }
  return total;
}

void drawDayCell(const GfxRenderer& renderer, const int x, const int y, const int size, const uint8_t level) {
  switch (level) {
    case 1:
      renderer.fillRectDither(x, y, size, size, LightGray);
      break;
    case 2:
      renderer.fillRectDither(x, y, size, size, DarkGray);
      break;
    case 3:
      renderer.fillRect(x, y, size, size, true);
      break;
    default:
      break;
  }
  renderer.drawRect(x, y, size, size, true);
}

void drawGrid(const GfxRenderer& renderer, const int left, const int top, const readinglog::Summary& summary,
              const int cell) {
  const uint16_t typical = readinglog::typicalDaySeconds(summary.seconds, summary.today - summary.startDay + 1);
  int lastLabelRight = left - 1000;
  for (size_t week = 0; week < readinglog::HISTORY_WEEKS; ++week) {
    const int x = left + static_cast<int>(week) * cell;
    for (int row = 0; row < 7; ++row) {
      const uint32_t day = summary.startDay + static_cast<uint32_t>(week) * 7 + static_cast<uint32_t>(row);
      if (day > summary.today) continue;  // the rest of this week has not happened
      const int y = top + row * cell;
      const int size = cell - 3;
      drawDayCell(renderer, x, y, size, readinglog::level(summary.seconds[day - summary.startDay], typical));
      if (day == summary.today) renderer.drawRect(x - 2, y - 2, size + 4, size + 4, true);
    }
    // A month name above the first column that holds the 1st..7th of a month.
    int year, month, dayOfMonth;
    readinglog::civilFromDay(summary.startDay + static_cast<uint32_t>(week) * 7 + 6, year, month, dayOfMonth);
    if (dayOfMonth <= 7 && x > lastLabelRight) {
      const char* name = MONTHS[month - 1];
      renderer.drawText(SMALL_FONT_ID, x, top - 24, name);
      lastLabelRight = x + renderer.getTextWidth(SMALL_FONT_ID, name) + 6;
    }
  }
}

void drawShadeKey(const GfxRenderer& renderer, const int right, const int y, const int cell) {
  const int size = cell - 6;
  const char* more = tr(STR_MORE);
  const char* less = tr(STR_LESS);
  int x = right - renderer.getTextWidth(SMALL_FONT_ID, more);
  renderer.drawText(SMALL_FONT_ID, x, y, more);
  const int cellTop = y + (renderer.getLineHeight(SMALL_FONT_ID) - size) / 2;
  for (int level = 3; level >= 0; --level) {
    x -= size + 5;
    drawDayCell(renderer, x, cellTop, size, static_cast<uint8_t>(level));
  }
  x -= renderer.getTextWidth(SMALL_FONT_ID, less) + 6;
  renderer.drawText(SMALL_FONT_ID, x, y, less);
}

void drawHourDial(const GfxRenderer& renderer, const int cx, const int cy, const int innerRadius, const int outerRadius,
                  const readinglog::Summary& summary) {
  drawCircle(renderer, cx, cy, outerRadius + 3, true);
  drawCircle(renderer, cx, cy, innerRadius - 4, false);

  const uint32_t maxHour = std::max<uint32_t>(1, *std::max_element(summary.hourSeconds, summary.hourSeconds + 24));
  const int reach = outerRadius - innerRadius;
  for (int h = 0; h < 24; ++h) {
    const int length = static_cast<int>(static_cast<uint64_t>(summary.hourSeconds[h]) * reach / maxHour);
    const float from = h * 15.0f + 2.0f;
    const float to = h * 15.0f + 13.0f;
    if (length < 2) {
      int x = 0;
      int y = 0;
      dialPoint(cx, cy, innerRadius, h * 15.0f + 7.5f, x, y);
      renderer.fillRect(x - 1, y - 1, 3, 3, true);
      continue;
    }
    int xs[5];
    int ys[5];
    dialPoint(cx, cy, innerRadius, from, xs[0], ys[0]);
    dialPoint(cx, cy, innerRadius + length, from, xs[1], ys[1]);
    dialPoint(cx, cy, innerRadius + length, h * 15.0f + 7.5f, xs[2], ys[2]);
    dialPoint(cx, cy, innerRadius + length, to, xs[3], ys[3]);
    dialPoint(cx, cy, innerRadius, to, xs[4], ys[4]);
    renderer.fillPolygon(xs, ys, 5, true);
  }

  // Midnight on top, noon at the bottom.
  const int lineHeight = renderer.getLineHeight(SMALL_FONT_ID);
  const int labelRadius = outerRadius + 8;
  renderer.drawText(SMALL_FONT_ID, cx - renderer.getTextWidth(SMALL_FONT_ID, "12am") / 2, cy - labelRadius - lineHeight,
                    "12am");
  renderer.drawText(SMALL_FONT_ID, cx - renderer.getTextWidth(SMALL_FONT_ID, "12pm") / 2, cy + labelRadius, "12pm");
  renderer.drawText(SMALL_FONT_ID, cx + labelRadius, cy - lineHeight / 2, "6am");
  renderer.drawText(SMALL_FONT_ID, cx - labelRadius - renderer.getTextWidth(SMALL_FONT_ID, "6pm"), cy - lineHeight / 2,
                    "6pm");
}

void drawWeekBars(const GfxRenderer& renderer, const int left, const int top, const int width, const int barHeight,
                  const readinglog::Summary& summary) {
  const uint32_t monday = summary.today - readinglog::weekdayOfDay(summary.today);
  uint32_t maxDay = 30 * 60;  // a short week still draws short bars
  for (uint32_t d = 0; d < 7; ++d) maxDay = std::max<uint32_t>(maxDay, secondsOn(summary, monday + d));

  const int slot = width / 7;
  const int barWidth = slot * 3 / 5;
  const int labelHeight = renderer.getLineHeight(SMALL_FONT_ID);
  const int baseline = top + labelHeight + barHeight;
  char label[16];
  for (uint32_t d = 0; d < 7; ++d) {
    const uint32_t day = monday + d;
    const int x = left + static_cast<int>(d) * slot + (slot - barWidth) / 2;
    const int centre = x + barWidth / 2;
    if (day <= summary.today) {
      const uint16_t seconds = secondsOn(summary, day);
      const int h = static_cast<int>(static_cast<uint64_t>(seconds) * barHeight / maxDay);
      if (h <= 0) {
        // nothing read: the baseline alone
      } else if (day == summary.today) {
        renderer.fillRect(x, baseline - h, barWidth, h, true);
      } else {
        renderer.fillRectDither(x, baseline - h, barWidth, h, DarkGray);
        renderer.drawRect(x, baseline - h, barWidth, h, true);
      }
      if (seconds >= 60) {
        formatShortMinutes(seconds, label, sizeof(label));
        renderer.drawText(SMALL_FONT_ID, centre - renderer.getTextWidth(SMALL_FONT_ID, label) / 2,
                          baseline - h - labelHeight - 2, label);
      }
    }
    const EpdFontFamily::Style style = day == summary.today ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR;
    renderer.drawText(UI_10_FONT_ID, centre - renderer.getTextWidth(UI_10_FONT_ID, DAY_LETTERS[d], style) / 2,
                      baseline + 6, DAY_LETTERS[d], true, style);
  }
  renderer.drawLine(left, baseline, left + width, baseline, true);
}

namespace {
// ponytail: weekday and month names are English, like MONTHS; translate if a UI language needs it.
constexpr const char* WEEKDAYS_CAPS[] = {"MONDAY", "TUESDAY", "WEDNESDAY", "THURSDAY", "FRIDAY", "SATURDAY", "SUNDAY"};
constexpr const char* MONTHS_CAPS[] = {"JANUARY", "FEBRUARY", "MARCH",     "APRIL",   "MAY",      "JUNE",
                                       "JULY",    "AUGUST",   "SEPTEMBER", "OCTOBER", "NOVEMBER", "DECEMBER"};
constexpr const char* MONTHS_SHORT_CAPS[] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                                             "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};
constexpr const char* EN_DASH = "\xE2\x80\x93";
#if defined(CROSSPOINT_KINDLE_NATIVE)
constexpr int CALENDAR_WEEKS = 5;  // the page is shorter; five rows keep the X4's row height
#else
constexpr int CALENDAR_WEEKS = 6;
#endif

// "25m", "1h35", or whole hours ("10h") from ten hours up, to fit a calendar cell.
void formatCellMinutes(const uint32_t seconds, char* buf, const size_t size) {
  const uint32_t minutes = (seconds + 30) / 60;
  if (minutes < 600) {
    formatShortMinutes(seconds, buf, size);
  } else {
    snprintf(buf, size, "%luh", static_cast<unsigned long>(minutes / 60));
  }
}

// Text placed by its baseline, in the given colour.
void textAt(const GfxRenderer& renderer, const int font, const int x, const int baseline, const char* text,
            const bool black, const int8_t tracking = 0) {
  renderer.drawText(font, x, baseline - renderer.getFontAscenderSize(font), text, black, EpdFontFamily::REGULAR,
                    BidiUtils::BidiBaseDir::AUTO, tracking);
}

int widthOf(const GfxRenderer& renderer, const int font, const char* text, const int8_t tracking = 0) {
  return renderer.getTextAdvanceX(font, text, EpdFontFamily::REGULAR, tracking);
}

// Spaced capitals ("READ TODAY"): the renderer leaves spaces out of tracking, so each word
// is drawn on its own and the gap between words gets the tracking on both sides.
int spacedText(const GfxRenderer& renderer, const int font, const int x, const int baseline, const char* text,
               const bool black, const int8_t tracking, const bool draw = true) {
  const int gap = renderer.getSpaceWidth(font) + 2 * tracking;
  char word[32];
  int pos = x;
  const char* p = text;
  while (*p) {
    const char* end = strchr(p, ' ');
    const size_t len = end ? static_cast<size_t>(end - p) : strlen(p);
    snprintf(word, sizeof(word), "%.*s", static_cast<int>(len), p);
    if (draw) textAt(renderer, font, pos, baseline, word, black, tracking);
    pos += widthOf(renderer, font, word, tracking);
    if (!end) break;
    pos += gap;
    p = end + 1;
  }
  return pos - x;
}

void textCentredAt(const GfxRenderer& renderer, const int font, const int cx, const int baseline, const char* text,
                   const bool black) {
  textAt(renderer, font, cx - widthOf(renderer, font, text) / 2, baseline, text, black);
}

// A five-point star.
void fillStar(const GfxRenderer& renderer, const int cx, const int cy, const int radius, const bool black) {
  int xs[10];
  int ys[10];
  for (int k = 0; k < 10; ++k) {
    const float r = k % 2 == 0 ? static_cast<float>(radius) : radius * 0.45f;
    const float a = (-90.0f + k * 36.0f) * DEG;
    xs[k] = cx + static_cast<int>(std::lround(r * std::cos(a)));
    ys[k] = cy + static_cast<int>(std::lround(r * std::sin(a)));
  }
  renderer.fillPolygon(xs, ys, 10, black);
}

// Icons for the three figures, 15 x 16 with the top-left corner at x, y.
void drawWeekIcon(const GfxRenderer& renderer, const int x, const int y) {
  for (int k = 0; k < 3; ++k) renderer.fillRect(x + k * 5, y + 9 - k * 4, 4, 6 + k * 4, true);
}

void drawFlameIcon(const GfxRenderer& renderer, const int x, const int y) {
  const int outerX[] = {x + 6, x + 11, x + 12, x + 9, x + 3, x, x + 1, x + 4};
  const int outerY[] = {y, y + 7, y + 11, y + 15, y + 15, y + 11, y + 7, y + 9};
  renderer.fillPolygon(outerX, outerY, 8, true);
  const int innerX[] = {x + 6, x + 8, x + 7, x + 5, x + 4};
  const int innerY[] = {y + 8, y + 11, y + 14, y + 14, y + 11};
  renderer.fillPolygon(innerX, innerY, 5, false);
}

void drawClockIcon(const GfxRenderer& renderer, const int x, const int y) {
  renderer.fillRoundedRect(x, y + 1, 15, 15, 7, Color::Black);
  renderer.fillRoundedRect(x + 2, y + 3, 11, 11, 5, Color::White);
  renderer.drawLine(x + 7, y + 8, x + 7, y + 3, 2, true);
  renderer.drawLine(x + 7, y + 8, x + 10, y + 10, 2, true);
}

// Today's time, always the same size, centred on cx: "14m" or "1h45".
void drawTodayTime(const GfxRenderer& renderer, const int cx, const int baseline, const uint32_t seconds) {
  const uint32_t minutes = (seconds + 30) / 60;
  char first[8];
  char second[8] = "";
  const char* unit = "m";
  if (minutes < 60) {
    snprintf(first, sizeof(first), "%lu", static_cast<unsigned long>(minutes));
  } else {
    snprintf(first, sizeof(first), "%lu", static_cast<unsigned long>(minutes / 60));
    snprintf(second, sizeof(second), "%02lu", static_cast<unsigned long>(minutes % 60));
    unit = "h";
  }
  constexpr int GAP = 4;
  const int firstW = widthOf(renderer, HERO_DIGITS_FONT_ID, first);
  const int unitW = widthOf(renderer, HERO_UNITS_FONT_ID, unit);
  const int secondW = second[0] ? widthOf(renderer, HERO_DIGITS_FONT_ID, second) : 0;
  int x = cx - (firstW + GAP + unitW + (second[0] ? GAP + secondW : 0)) / 2;
  textAt(renderer, HERO_DIGITS_FONT_ID, x, baseline, first, false);
  x += firstW + GAP;
  textAt(renderer, HERO_UNITS_FONT_ID, x, baseline, unit, false);
  if (second[0]) textAt(renderer, HERO_DIGITS_FONT_ID, x + unitW + GAP, baseline, second, false);
}

struct Figure {
  void (*icon)(const GfxRenderer&, int, int);
  char value[24];
  const char* label;
};

// Three white cards on the band, each as wide as its words, the meaning under the value.
void drawFigures(const GfxRenderer& renderer, const int left, const int width, const int top, const Figure* figures) {
  constexpr int GAP = 8;
  constexpr int HEIGHT = 48;
  constexpr int ICON = 20;  // icon and the space after it
  int need[3];
  int total = 0;
  for (int i = 0; i < 3; ++i) {
    need[i] = std::max(widthOf(renderer, SMALL_FONT_ID, figures[i].label),
                       ICON + widthOf(renderer, SMALL_BOLD_FONT_ID, figures[i].value)) +
              16;
    total += need[i];
  }
  const int room = width - 2 * GAP;
  const bool fits = total <= room;
  const int spare = fits ? (room - total) / 3 : 0;
  int x = left;
  for (int i = 0; i < 3; ++i) {
    const int w = fits ? need[i] + spare : room / 3;
    renderer.fillRoundedRect(x, top, w, HEIGHT, 10, Color::White);
    const int valueW = ICON + widthOf(renderer, SMALL_BOLD_FONT_ID, figures[i].value);
    const int vx = x + (w - valueW) / 2;
    figures[i].icon(renderer, vx, top + 8);
    textAt(renderer, SMALL_BOLD_FONT_ID, vx + ICON, top + 21, figures[i].value, true);
    const std::string label = renderer.truncatedText(SMALL_FONT_ID, figures[i].label, w - 8);
    textCentredAt(renderer, SMALL_FONT_ID, x + w / 2, top + 41, label.c_str(), true);
    x += w + GAP;
  }
}

// The band: the date, today's time, a bar against the daily average, and three figures.
void drawTodayBand(const GfxRenderer& renderer, const readinglog::Summary& summary, const int width, const int height) {
  constexpr int MARGIN = 24;
  const int left = MARGIN;
  const int right = width - MARGIN;
  const int inner = right - left - 8;
  renderer.fillRect(0, 0, width, height, true);

  int year = 0;
  int month = 0;
  int dayOfMonth = 0;
  readinglog::civilFromDay(summary.today, year, month, dayOfMonth);
  char text[48];
  textAt(renderer, SMALL_BOLD_FONT_ID, left + 4, 44, WEEKDAYS_CAPS[readinglog::weekdayOfDay(summary.today)], false, 3);
  snprintf(text, sizeof(text), "%d %s", dayOfMonth, MONTHS_CAPS[month - 1]);
  const int dateW = spacedText(renderer, SMALL_FONT_ID, 0, 44, text, false, 2, false);
  spacedText(renderer, SMALL_FONT_ID, right - 4 - dateW, 44, text, false, 2);

  const uint32_t today = secondsOn(summary, summary.today);
  drawTodayTime(renderer, width / 2, 198, today);

  // The bar: today's time, with a tick at the average of the four weeks before.
  const size_t todayIndex = summary.today - summary.startDay;
  const uint32_t average = readinglog::averageDaySeconds(summary.seconds, todayIndex, 28);
  const uint32_t scale = std::max<uint32_t>({average * 8 / 5, today * 108 / 100, 1});
  constexpr int BAR_Y = 214;
  renderer.fillRect(left + 4, BAR_Y + 3, inner, 1, false);
  const int filled = std::max(4, static_cast<int>(static_cast<uint64_t>(inner) * today / scale));
  renderer.fillRoundedRect(left + 4, BAR_Y, filled, 7, 3, Color::White);
  const char* readToday = tr(STR_SLEEP_READ_TODAY);
  const int readTodayW = spacedText(renderer, SMALL_BOLD_FONT_ID, left + 4, BAR_Y + 32, readToday, false, 2);
  if (average >= 30) {
    const int tick = left + 4 + static_cast<int>(static_cast<uint64_t>(inner) * average / scale);
    renderer.fillRect(tick - 1, BAR_Y - 6, 2, 19, false);
    char avg[16];
    formatShortMinutes(average, avg, sizeof(avg));
    snprintf(text, sizeof(text), tr(STR_SLEEP_AVERAGE), avg);
    const int labelW = widthOf(renderer, SMALL_FONT_ID, text);
    const int minX = left + 4 + readTodayW + 16;
    const int labelX = std::min(std::max(tick - labelW / 2, minX), right - 4 - labelW);
    textAt(renderer, SMALL_FONT_ID, labelX, BAR_Y + 32, text, false);
  }

  Figure figures[3] = {{drawWeekIcon, "", tr(STR_SLEEP_THIS_WEEK)},
                       {drawFlameIcon, "", tr(STR_SLEEP_STREAK)},
                       {drawClockIcon, "", tr(STR_SLEEP_FAVOURITE_TIME)}};
  formatShortMinutes(thisWeekSeconds(summary), figures[0].value, sizeof(figures[0].value));
  const int streak = readinglog::readingStreak(summary.seconds, todayIndex);
  if (streak == 1) {
    snprintf(figures[1].value, sizeof(figures[1].value), "%s", tr(STR_SLEEP_DAY_ONE));
  } else {
    snprintf(figures[1].value, sizeof(figures[1].value), tr(STR_SLEEP_DAYS_FORMAT), streak);
  }
  char peak[24];
  formatPeakHours(summary, peak, sizeof(peak));
  if (peak[0] == '\0') {
    snprintf(figures[2].value, sizeof(figures[2].value), "%s", EN_DASH);
  } else {
    // "9-11 pm" with an en dash.
    const char* dash = strchr(peak, '-');
    snprintf(figures[2].value, sizeof(figures[2].value), "%.*s%s%s", static_cast<int>(dash - peak), peak, EN_DASH,
             dash + 1);
  }
  drawFigures(renderer, left, right - left, 256, figures);
}

// One day of the calendar. An hour or more is black; today has a bold frame; the bar
// under the time is full at two hours.
void drawCalendarDay(const GfxRenderer& renderer, const int x, const int y, const int w, const int h,
                     const uint32_t day, const uint32_t seconds, const bool isToday, const bool isBest) {
  const uint32_t minutes = (seconds + 30) / 60;
  const bool strong = minutes >= 60 && !isToday;
  const bool ink = !strong;  // text colour: black, or white on a black day
  if (strong) {
    renderer.fillRoundedRect(x, y, w, h, 7, Color::Black);
  } else if (minutes > 0 || isToday) {
    renderer.drawRoundedRect(x, y, w, h, isToday ? 2 : 1, 7, true);
  }
  int year = 0;
  int month = 0;
  int dayOfMonth = 0;
  readinglog::civilFromDay(day, year, month, dayOfMonth);
  char text[12];
  if (dayOfMonth == 1) {
    textAt(renderer, SMALL_BOLD_FONT_ID, x + 6, y + 18, MONTHS_SHORT_CAPS[month - 1], ink);
  } else {
    snprintf(text, sizeof(text), "%d", dayOfMonth);
    textAt(renderer, SMALL_FONT_ID, x + 6, y + 18, text, ink);
  }
  if (minutes == 0) return;
  if (isBest) fillStar(renderer, x + w - 10, y + 11, 6, ink);
  formatCellMinutes(seconds, text, sizeof(text));
  textCentredAt(renderer, SMALL_BOLD_FONT_ID, x + w / 2, y + h - 18, text, ink);
  const int track = w - 12;
  const int bar = std::max(4, static_cast<int>(static_cast<uint64_t>(track) * std::min<uint32_t>(minutes, 120) / 120));
  if (!strong) renderer.fillRect(x + 6, y + h - 10, track, 1, true);
  renderer.fillRoundedRect(x + 6, y + h - 12, bar, 5, 2, ink ? Color::Black : Color::White);
}

// The last six weeks, Monday first, newest at the bottom, each week's total at the end.
void drawCalendar(const GfxRenderer& renderer, const readinglog::Summary& summary, const int width, const int top,
                  const int bottom) {
  constexpr int MARGIN = 24;
  constexpr int HEADER = 28;
  const int left = MARGIN;
  const float cellW = (width - 2 * MARGIN) / 8.0f;
  const float rowH = static_cast<float>(bottom - top - HEADER) / CALENDAR_WEEKS;
  auto colX = [&](const int col) { return left + cellW * col; };
  for (int col = 0; col < 7; ++col) {
    textCentredAt(renderer, SMALL_BOLD_FONT_ID, static_cast<int>(colX(col) + cellW / 2), top + 18, DAY_LETTERS[col],
                  true);
  }
  textCentredAt(renderer, SMALL_BOLD_FONT_ID, static_cast<int>(colX(7) + cellW / 2), top + 18, tr(STR_SLEEP_WEEK),
                true);
  renderer.fillRect(left, top + HEADER, width - 2 * MARGIN, 2, true);

  const uint32_t monday = summary.today - readinglog::weekdayOfDay(summary.today);
  const uint32_t first = monday - (CALENDAR_WEEKS - 1) * 7;
  uint32_t best = first;
  for (uint32_t day = first; day <= summary.today; ++day) {
    if (secondsOn(summary, day) > secondsOn(summary, best)) best = day;
  }
  for (int week = 0; week < CALENDAR_WEEKS; ++week) {
    const int y = top + HEADER + static_cast<int>(std::lround(rowH * week));
    if (week > 0) {
      for (int x = left; x < width - MARGIN; x += 3) renderer.drawPixel(x, y, true);
    }
    uint32_t total = 0;
    for (int col = 0; col < 7; ++col) {
      const uint32_t day = first + week * 7 + col;
      if (day > summary.today) break;
      const uint32_t seconds = secondsOn(summary, day);
      total += seconds;
      drawCalendarDay(renderer, static_cast<int>(std::lround(colX(col) + 3)), y + 5,
                      static_cast<int>(std::lround(cellW - 6)), static_cast<int>(std::lround(rowH - 10)), day, seconds,
                      day == summary.today, day == best);
    }
    if (total < 30) continue;
    char text[16];
    formatShortMinutes(total, text, sizeof(text));
    const int cx = static_cast<int>(colX(7) + cellW / 2) + 2;
    const int baseline = y + static_cast<int>(rowH / 2) + 6;
    if (week == CALENDAR_WEEKS - 1) {
      const int pillW = widthOf(renderer, SMALL_BOLD_FONT_ID, text) + 16;
      renderer.fillRoundedRect(cx - pillW / 2, baseline - 20, pillW, 28, 14, Color::Black);
      textCentredAt(renderer, SMALL_BOLD_FONT_ID, cx, baseline, text, false);
    } else {
      textCentredAt(renderer, SMALL_BOLD_FONT_ID, cx, baseline, text, true);
    }
  }
}

// What the cells mean, along the bottom.
void drawCalendarKey(const GfxRenderer& renderer, const int left, const int baseline) {
  int x = left;
  const char* labels[] = {tr(STR_SLEEP_KEY_READ), tr(STR_SLEEP_KEY_HOUR), tr(STR_SLEEP_KEY_BEST)};
  for (int i = 0; i < 3; ++i) {
    if (i == 0) renderer.drawRoundedRect(x, baseline - 13, 16, 16, 1, 3, true);
    if (i == 1) renderer.fillRoundedRect(x, baseline - 13, 16, 16, 3, Color::Black);
    if (i == 2) fillStar(renderer, x + 8, baseline - 5, 8, true);
    textAt(renderer, SMALL_FONT_ID, x + 22, baseline, labels[i], true);
    x += 22 + widthOf(renderer, SMALL_FONT_ID, labels[i]) + 22;
  }
}
}  // namespace

void drawCalendarScreen(const GfxRenderer& renderer, const readinglog::Summary& summary) {
  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight();
  constexpr int BAND = 314;
  drawTodayBand(renderer, summary, width, BAND);
  drawCalendar(renderer, summary, width, BAND + 14, height - 40);
  drawCalendarKey(renderer, 28, height - 14);
}

int drawCard(const GfxRenderer& renderer, const int x, const int y, const int w, const int h, const char* label) {
  renderer.drawRoundedRect(x, y, w, h, 2, 14, true);
  renderer.drawText(SMALL_FONT_ID, x + 14, y + 10, label, true, EpdFontFamily::BOLD);
  return renderer.getLineHeight(SMALL_FONT_ID) + 10;
}

void drawStatTile(const GfxRenderer& renderer, const int x, const int y, const int w, const int h, const char* value,
                  const char* label) {
  renderer.drawRoundedRect(x, y, w, h, 2, 14, true);
  const int valueH = renderer.getLineHeight(NOTOSANS_16_FONT_ID);
  const int labelH = renderer.getLineHeight(SMALL_FONT_ID);
  const int top = y + (h - valueH - labelH) / 2;
  const auto fitted = renderer.truncatedText(NOTOSANS_16_FONT_ID, value, w - 24, EpdFontFamily::BOLD);
  renderer.drawText(NOTOSANS_16_FONT_ID, x + 14, top, fitted.c_str(), true, EpdFontFamily::BOLD);
  renderer.drawText(SMALL_FONT_ID, x + 14, top + valueH, label);
}

}  // namespace readingview
