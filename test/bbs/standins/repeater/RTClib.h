// The calendar, as much of it as MeshCore uses
#pragma once
#include <stdint.h>
#include <string.h>
#include <time.h>
class DateTime {
  uint32_t _t;
  tm parts() const { time_t t = _t; tm x; gmtime_r(&t, &x); return x; }
public:
  explicit DateTime(uint32_t t = 0) : _t(t) { }
  DateTime(uint16_t y, uint8_t m, uint8_t d, uint8_t hh = 0, uint8_t mm = 0, uint8_t ss = 0) {
    tm x{};
    x.tm_year = y - 1900; x.tm_mon = m - 1; x.tm_mday = d; x.tm_hour = hh; x.tm_min = mm; x.tm_sec = ss;
    _t = timegm(&x);
  }
  DateTime(const char* date, const char* time) {
    tm x{};
    strptime(date, "%b %d %Y", &x);
    strptime(time, "%H:%M:%S", &x);
    _t = timegm(&x);
  }
  uint32_t unixtime() const { return _t; }
  int year() const { return parts().tm_year + 1900; }
  int month() const { return parts().tm_mon + 1; }
  int day() const { return parts().tm_mday; }
  int hour() const { return parts().tm_hour; }
  int minute() const { return parts().tm_min; }
  int second() const { return parts().tm_sec; }
};
