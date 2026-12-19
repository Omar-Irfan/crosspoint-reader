#pragma once

#include <cstddef>
#include <cstdint>

#include "ReadingLog.h"

class GfxRenderer;

// Drawing helpers shared by the Reading Activity sleep screen and stats page.
namespace readingview {

constexpr int GRID_CELL = 25;

// "23 min", "1 h", "2 h 10 min".
void formatDuration(uint32_t seconds, char* buf, size_t size);
// "25m" or "1h35".
void formatShortMinutes(uint32_t seconds, char* buf, size_t size);
// "9-11 pm" for the busiest two-hour window, empty when there is too little data.
void formatPeakHours(const readinglog::Summary& summary, char* buf, size_t size);

// One day: shaded by level (0 blank, 1 light, 2 medium, 3 black) with an outline.
void drawDayCell(const GfxRenderer& renderer, int x, int y, int size, uint8_t level);

// 18 weeks, one column per week (Monday on top), shaded relative to the reader's
// typical day. Month names sit above the columns that start a month.
void drawGrid(const GfxRenderer& renderer, int left, int top, const readinglog::Summary& summary, int cell = GRID_CELL);
// "Less [] [] [] [] More", right-aligned at right.
void drawShadeKey(const GfxRenderer& renderer, int right, int y, int cell);

// A 24-hour dial: midnight on top, one spoke per hour, as long as the time read in it.
void drawHourDial(const GfxRenderer& renderer, int cx, int cy, int innerRadius, int outerRadius,
                  const readinglog::Summary& summary);

// This week, Monday to Sunday: one bar per day with its minutes above it, today in black.
void drawWeekBars(const GfxRenderer& renderer, int left, int top, int width, int barHeight,
                  const readinglog::Summary& summary);

// The last weeks as eight-point stars, one column per week; the more read, the more filled.
void drawStarGrid(const GfxRenderer& renderer, int left, int top, int cell, const readinglog::Summary& summary,
                  size_t weeks);

// The 24 hours as a rosette: midnight on top, one petal per hour, filled as far as
// the time read in it, around an eight-point star.
void drawRosette(const GfxRenderer& renderer, int cx, int cy, int innerRadius, int outerRadius,
                 const readinglog::Summary& summary);
// The sleep screen: the na'l (the Prophet's sandal) in outline. The head holds the hours
// as a rosette with today at its centre, the waist this week and the words, the foot
// the last 8 weeks of stars.
void drawNalaynScreen(const GfxRenderer& renderer, const readinglog::Summary& summary);

// An outlined box with a small label in its top-left corner; returns the label's height.
int drawCard(const GfxRenderer& renderer, int x, int y, int w, int h, const char* label);
// A box with one big value and a small label under it.
void drawStatTile(const GfxRenderer& renderer, int x, int y, int w, int h, const char* value, const char* label);

// Seconds read this week (Monday to today).
uint32_t thisWeekSeconds(const readinglog::Summary& summary);

}  // namespace readingview
