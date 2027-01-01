#pragma once

#include <BoardConfig.h>

// True when touch is the main way to drive the board. The Kindle has a touch panel, but it is
// used like an X4: touch only selects things and turns pages, and the buttons do the rest.
inline bool touchFirst() {
#if defined(CROSSPOINT_KINDLE_NATIVE)
  return false;
#else
  return BoardConfig::hasTouch();
#endif
}
