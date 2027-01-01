#pragma once

#include <stdint.h>

// Where millis() starts again. On the nRF52 it is made from ticks, 1024 a second, so that is after
// 48.5 days already, and not at 2^32. See MonotonicMillis in ArduinoHelpers.h. 0 is 2^32
#if defined(NRF52_PLATFORM)
  #define BBS_MILLIS_END  4194304000u
#else
  #define BBS_MILLIS_END  0u
#endif

/** \returns  how many milliseconds passed between two looks at millis(), also if it started again */
inline uint32_t bbs_passed(uint32_t from, uint32_t to, uint32_t end = BBS_MILLIS_END) {
  return to < from ? end - from + to : to - from;
}
