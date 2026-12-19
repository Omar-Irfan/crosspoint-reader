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
// An eight-point star (two squares turned 45 degrees to each other).
void starPoints(const int cx, const int cy, const int radius, int* xs, int* ys) {
  const int inner = radius * 765 / 1000;  // cos 45 / cos 22.5
  for (int i = 0; i < 16; ++i) dialPoint(cx, cy, i % 2 == 0 ? radius : inner, i * 22.5f, xs[i], ys[i]);
}

void drawStar(const GfxRenderer& renderer, const int cx, const int cy, const int radius, const bool filled,
              const int lineWidth = 1, const bool state = true) {
  int xs[16];
  int ys[16];
  starPoints(cx, cy, radius, xs, ys);
  if (filled) {
    renderer.fillPolygon(xs, ys, 16, state);
    return;
  }
  for (int i = 0; i < 16; ++i) renderer.drawLine(xs[i], ys[i], xs[(i + 1) % 16], ys[(i + 1) % 16], lineWidth, state);
}
}  // namespace

void drawStarGrid(const GfxRenderer& renderer, const int left, const int top, const int cell,
                  const readinglog::Summary& summary, const size_t weeks) {
  const uint16_t typical = readinglog::typicalDaySeconds(summary.seconds, summary.today - summary.startDay + 1);
  const int radius = cell / 2 - 1;
  const size_t first = readinglog::HISTORY_WEEKS - std::min(weeks, readinglog::HISTORY_WEEKS);
  for (size_t week = first; week < readinglog::HISTORY_WEEKS; ++week) {
    for (int row = 0; row < 7; ++row) {
      const uint32_t day = summary.startDay + static_cast<uint32_t>(week) * 7 + static_cast<uint32_t>(row);
      if (day > summary.today) continue;
      const int cx = left + static_cast<int>(week - first) * cell + cell / 2;
      const int cy = top + row * cell + cell / 2;
      const uint8_t level = readinglog::level(summary.seconds[day - summary.startDay], typical);
      if (level == 0) {
        renderer.fillRect(cx - 1, cy - 1, 2, 2, true);
      } else if (level == 3) {
        drawStar(renderer, cx, cy, radius, true);
      } else {
        drawStar(renderer, cx, cy, radius, false);
        if (level == 2) drawStar(renderer, cx, cy, radius * 55 / 100, true);
      }
      if (day == summary.today) drawCircle(renderer, cx, cy, radius + 2, true);
    }
  }
}

namespace {
// Days read in a row up to today. Today not read yet does not break it.
int readingStreak(const readinglog::Summary& summary) {
  uint32_t day = summary.today;
  if (secondsOn(summary, day) < readinglog::MIN_READ_DAY_SECONDS) {
    if (day == summary.startDay) return 0;
    --day;
  }
  int days = 0;
  while (secondsOn(summary, day) >= readinglog::MIN_READ_DAY_SECONDS) {
    ++days;
    if (day == summary.startDay) break;
    --day;
  }
  return days;
}
}  // namespace

void drawRosette(const GfxRenderer& renderer, const int cx, const int cy, const int innerRadius, const int outerRadius,
                 const readinglog::Summary& summary) {
  const uint32_t maxHour = std::max<uint32_t>(1, *std::max_element(summary.hourSeconds, summary.hourSeconds + 24));
  const int reach = outerRadius - innerRadius;
  for (int h = 0; h < 24; ++h) {
    const float c = h * 15.0f;
    const int length = static_cast<int>(static_cast<uint64_t>(summary.hourSeconds[h]) * reach / maxHour);
    // The petal's outline at full length, then the part read in that hour filled in.
    for (int pass = 0; pass < 2; ++pass) {
      const int len = pass == 0 ? reach : length;
      if (len < 6) continue;
      int xs[5];
      int ys[5];
      dialPoint(cx, cy, innerRadius, c - 5.0f, xs[0], ys[0]);
      dialPoint(cx, cy, innerRadius + len * 45 / 100, c - 6.5f, xs[1], ys[1]);
      dialPoint(cx, cy, innerRadius + len, c, xs[2], ys[2]);
      dialPoint(cx, cy, innerRadius + len * 45 / 100, c + 6.5f, xs[3], ys[3]);
      dialPoint(cx, cy, innerRadius, c + 5.0f, xs[4], ys[4]);
      if (pass == 1) {
        renderer.fillPolygon(xs, ys, 5, true);
      } else {
        for (int i = 0; i < 5; ++i) renderer.drawLine(xs[i], ys[i], xs[(i + 1) % 5], ys[(i + 1) % 5], true);
      }
    }
  }
  // The centre: a double eight-point star. Outside: a ring with a bead on each hour,
  // larger on the four quarters (midnight on top).
  drawStar(renderer, cx, cy, innerRadius - 3, false, 2);
  drawStar(renderer, cx, cy, innerRadius - 9, false, 1);
  const int ring = outerRadius + 9;
  drawCircle(renderer, cx, cy, ring, false);
  for (int h = 0; h < 24; ++h) {
    int x = 0;
    int y = 0;
    dialPoint(cx, cy, ring + 7, h * 15.0f, x, y);
    if (h % 6 == 0) {
      drawStar(renderer, x, y, 5, true);
    } else {
      renderer.fillRect(x - 1, y - 1, 3, 3, true);
    }
  }
}

namespace {
// The outline of the na'l, traced from a modern lattice rendering of the traditional
// drawing: {height, half width}, both as fractions; the widest half width is
// NAL_ASPECT of the height.
constexpr float NAL_ASPECT = 0.26f;
constexpr float NAL_ROWS[][2] = {
    {0.0000f, 0.0000f}, {0.0083f, 0.0532f}, {0.0166f, 0.1028f}, {0.0249f, 0.1489f}, {0.0332f, 0.1950f},
    {0.0415f, 0.2376f}, {0.0498f, 0.2801f}, {0.0581f, 0.3191f}, {0.0664f, 0.3582f}, {0.0747f, 0.3972f},
    {0.0830f, 0.4326f}, {0.0913f, 0.4681f}, {0.0996f, 0.5000f}, {0.1079f, 0.5319f}, {0.1162f, 0.5638f},
    {0.1245f, 0.5922f}, {0.1328f, 0.6206f}, {0.1411f, 0.6489f}, {0.1494f, 0.6773f}, {0.1577f, 0.6986f},
    {0.1661f, 0.7234f}, {0.1744f, 0.7465f}, {0.1827f, 0.7695f}, {0.1910f, 0.7908f}, {0.1993f, 0.8085f},
    {0.2076f, 0.8262f}, {0.2159f, 0.8440f}, {0.2242f, 0.8617f}, {0.2325f, 0.8777f}, {0.2408f, 0.8918f},
    {0.2491f, 0.9078f}, {0.2574f, 0.9220f}, {0.2657f, 0.9326f}, {0.2740f, 0.9468f}, {0.2823f, 0.9557f},
    {0.2906f, 0.9663f}, {0.2989f, 0.9716f}, {0.3072f, 0.9805f}, {0.3155f, 0.9858f}, {0.3238f, 0.9894f},
    {0.3321f, 0.9929f}, {0.3404f, 0.9965f}, {0.3487f, 0.9965f}, {0.3570f, 0.9965f}, {0.3653f, 0.9965f},
    {0.3736f, 0.9929f}, {0.3819f, 0.9858f}, {0.3902f, 0.9823f}, {0.3985f, 0.9770f}, {0.4068f, 0.9681f},
    {0.4151f, 0.9610f}, {0.4234f, 0.9504f}, {0.4317f, 0.9397f}, {0.4400f, 0.9255f}, {0.4483f, 0.9149f},
    {0.4566f, 0.9007f}, {0.4649f, 0.8883f}, {0.4732f, 0.8741f}, {0.4815f, 0.8617f}, {0.4899f, 0.8475f},
    {0.4982f, 0.8333f}, {0.5065f, 0.8191f}, {0.5148f, 0.8050f}, {0.5231f, 0.7908f}, {0.5314f, 0.7837f},
    {0.5397f, 0.7695f}, {0.5480f, 0.7589f}, {0.5563f, 0.7482f}, {0.5646f, 0.7376f}, {0.5729f, 0.7305f},
    {0.5812f, 0.7234f}, {0.5895f, 0.7163f}, {0.5978f, 0.7128f}, {0.6061f, 0.7092f}, {0.6144f, 0.7057f},
    {0.6227f, 0.7021f}, {0.6310f, 0.7021f}, {0.6393f, 0.7021f}, {0.6476f, 0.7057f}, {0.6559f, 0.7092f},
    {0.6642f, 0.7128f}, {0.6725f, 0.7163f}, {0.6808f, 0.7234f}, {0.6891f, 0.7305f}, {0.6974f, 0.7411f},
    {0.7057f, 0.7518f}, {0.7140f, 0.7624f}, {0.7223f, 0.7730f}, {0.7306f, 0.7837f}, {0.7389f, 0.7979f},
    {0.7472f, 0.8121f}, {0.7555f, 0.8262f}, {0.7638f, 0.8440f}, {0.7721f, 0.8617f}, {0.7804f, 0.8759f},
    {0.7887f, 0.8936f}, {0.7970f, 0.9149f}, {0.8054f, 0.9362f}, {0.8137f, 0.9574f}, {0.8220f, 0.9752f},
    {0.8303f, 0.9965f}, {0.8386f, 0.9752f}, {0.8469f, 0.9433f}, {0.8552f, 0.9131f}, {0.8635f, 0.8812f},
    {0.8718f, 0.8475f}, {0.8801f, 0.8138f}, {0.8884f, 0.7784f}, {0.8967f, 0.7411f}, {0.9050f, 0.7057f},
    {0.9133f, 0.6649f}, {0.9216f, 0.6206f}, {0.9299f, 0.5780f}, {0.9382f, 0.5319f}, {0.9465f, 0.4787f},
    {0.9548f, 0.4238f}, {0.9631f, 0.3688f}, {0.9714f, 0.3014f}, {0.9797f, 0.2305f}, {0.9880f, 0.1525f},
    {0.9963f, 0.0514f}, {1.0000f, 0.0035f}};
constexpr int NAL_ROW_COUNT = sizeof(NAL_ROWS) / sizeof(NAL_ROWS[0]);

// Half the width of the na'l, y pixels below its point; negative outside it.
float nalHalfWidth(const float y, const int height) {
  if (y < 0 || y > height) return -1.0f;
  const float f = y / height;
  int lo = 0;
  int hi = NAL_ROW_COUNT - 1;
  while (hi - lo > 1) {
    const int mid = (lo + hi) / 2;
    (NAL_ROWS[mid][0] <= f ? lo : hi) = mid;
  }
  const float span = std::max(0.0001f, NAL_ROWS[hi][0] - NAL_ROWS[lo][0]);
  const float w = NAL_ROWS[lo][1] + (NAL_ROWS[hi][1] - NAL_ROWS[lo][1]) * (f - NAL_ROWS[lo][0]) / span;
  return w * height * NAL_ASPECT;
}

// Fills the na'l shrunk by inset pixels all round: a pixel is kept when a circle of that
// radius around it fits inside the shape, so bands drawn this way are even and crisp.
void fillNal(const GfxRenderer& renderer, const int cx, const int top, const int height, const int inset,
             const bool state) {
  for (int y = 0; y <= height; ++y) {
    float half = nalHalfWidth(static_cast<float>(y), height);
    for (int dy = -inset; dy <= inset && half >= 0; ++dy) {
      const float edge = nalHalfWidth(static_cast<float>(y + dy), height);
      if (edge < 0) {
        half = -1.0f;
        break;
      }
      half = std::min(half, edge - std::sqrt(static_cast<float>(inset * inset - dy * dy)));
    }
    if (half < 0) continue;
    const int w = static_cast<int>(std::lround(half));
    renderer.fillRect(cx - w, top + y, 2 * w + 1, 1, state);
  }
}

// This week in a row: seven circles, black on the days read; today's has a second ring.
// The last days up to today, oldest first: each day's letter over the time read.
// width is the room inside the na'l's band at this height.
void drawRecentDays(const GfxRenderer& renderer, const int cx, const int cy, const int width,
                    const readinglog::Summary& summary) {
  char text[7][12];
  int widest = 0;
  for (uint32_t back = 0; back < 7; ++back) {
    const uint32_t day = summary.today - back;
    const uint16_t seconds = day >= summary.startDay ? secondsOn(summary, day) : 0;
    if (seconds < 30) {
      snprintf(text[back], sizeof(text[back]), "-");
    } else if (const uint32_t minutes = (seconds + 30) / 60; minutes < 60) {
      snprintf(text[back], sizeof(text[back]), "%lum", static_cast<unsigned long>(minutes));
    } else {  // "2:30": narrower than "2h30", so seven days fit the waist
      snprintf(text[back], sizeof(text[back]), "%lu:%02lu", static_cast<unsigned long>(minutes / 60),
               static_cast<unsigned long>(minutes % 60));
    }
    const EpdFontFamily::Style style = back == 0 ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR;
    widest = std::max(widest, renderer.getTextWidth(SMALL_FONT_ID, text[back], style));
  }
  // Seven days when every time fits its column, else the last five.
  const int days = widest + 4 <= width / 7 ? 7 : 5;
  const int spacing = std::min(width / days, widest + 16);
  const int lh = renderer.getLineHeight(SMALL_FONT_ID);
  const int letterTop = cy - lh;
  for (int i = 0; i < days; ++i) {
    const uint32_t back = static_cast<uint32_t>(days - 1 - i);
    const uint32_t day = summary.today - back;
    const int x = cx + (2 * i - (days - 1)) * spacing / 2;
    const bool today = back == 0;
    const EpdFontFamily::Style style = today ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR;
    const char* letter = DAY_LETTERS[readinglog::weekdayOfDay(day)];
    const int letterWidth = renderer.getTextWidth(SMALL_FONT_ID, letter, style);
    renderer.drawText(SMALL_FONT_ID, x - letterWidth / 2, letterTop, letter, true, style);
    if (today) renderer.fillRect(x - spacing / 2 + 5, cy + lh + 1, spacing - 10, 2, true);
    renderer.drawText(SMALL_FONT_ID, x - renderer.getTextWidth(SMALL_FONT_ID, text[back], style) / 2, cy + 1,
                      text[back], true, style);
  }
}
}  // namespace

void drawNalaynScreen(const GfxRenderer& renderer, const readinglog::Summary& summary) {
  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight();
  const int cx = width / 2;
  char value[32];
  char line[64];

  // The na'l: a bold band and a fine line inside it.
  constexpr int TOP = 12;
  const int nalHeight = height - 2 * TOP;
  fillNal(renderer, cx, TOP, nalHeight, 0, true);
  fillNal(renderer, cx, TOP, nalHeight, 12, false);
  fillNal(renderer, cx, TOP, nalHeight, 17, true);
  fillNal(renderer, cx, TOP, nalHeight, 19, false);
  auto at = [&](const float fraction) { return TOP + static_cast<int>(nalHeight * fraction); };

  // The head: the hours as a rosette, today's minutes at its centre.
  const int roseY = at(0.30f);
  constexpr int STAR = 72;
  drawRosette(renderer, cx, roseY, STAR, 106, summary);
  formatShortMinutes(summary.seconds[summary.today - summary.startDay], value, sizeof(value));
  constexpr int font = NOTOSANS_16_FONT_ID;
  const int valueHeight = renderer.getLineHeight(font);
  const int textTop = roseY - (valueHeight + renderer.getLineHeight(SMALL_FONT_ID)) / 2 + 2;
  renderer.drawCenteredText(font, textTop, value, true, EpdFontFamily::BOLD);
  renderer.drawCenteredText(SMALL_FONT_ID, textTop + valueHeight - 4, tr(STR_TODAY));

  // The waist: the last days, this week, the streak and the favourite time.
  const int daysY = at(0.50f);
  const int daysBottom = daysY + renderer.getLineHeight(SMALL_FONT_ID) + 5;  // the narrower edge of the row
  const int daysWidth = 2 * (static_cast<int>(nalHalfWidth(static_cast<float>(daysBottom - TOP), nalHeight)) - 24);
  drawRecentDays(renderer, cx, daysY, daysWidth, summary);
  int y = daysBottom + 8;
  auto centred = [&](const int font, const char* text, const bool bold) {
    renderer.drawCenteredText(font, y, text, true, bold ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
    y += renderer.getLineHeight(font);
  };
  formatDuration(thisWeekSeconds(summary), value, sizeof(value));
  snprintf(line, sizeof(line), "%s  ·  %s", tr(STR_THIS_WEEK), value);
  centred(UI_10_FONT_ID, line, true);
  const int streak = readingStreak(summary);
  if (streak > 0) {
    if (streak == 1) {
      snprintf(line, sizeof(line), "%s", tr(STR_STREAK_ONE));
    } else {
      snprintf(line, sizeof(line), tr(STR_STREAK_FORMAT), streak);
    }
    centred(SMALL_FONT_ID, line, false);
  }
  formatPeakHours(summary, value, sizeof(value));
  if (value[0] != '\0') {
    y += 6;
    centred(SMALL_FONT_ID, tr(STR_FAVOURITE_TIME), false);
    centred(UI_10_FONT_ID, value, true);
  }

  // The foot: the last 8 weeks of stars.
  constexpr int CELL = 18;
  constexpr size_t RECENT_WEEKS = 8;
  const int gridWidth = static_cast<int>(RECENT_WEEKS) * CELL;
  drawStarGrid(renderer, cx - gridWidth / 2, at(0.715f), CELL, summary, RECENT_WEEKS);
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
