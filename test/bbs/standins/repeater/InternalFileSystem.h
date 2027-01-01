#pragma once
#include "Adafruit_LittleFS.h"
struct InternalFiles : Files {
  bool broken = false;
  bool format() {
    if (broken) return false;
    all.clear();
    safe.clear();
    return true;
  }
};
extern InternalFiles InternalFS;
