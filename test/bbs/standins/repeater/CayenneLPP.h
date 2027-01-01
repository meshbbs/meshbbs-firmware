#pragma once
#include <stdint.h>
struct CayenneLPP {
  uint8_t none[1] = {0};
  explicit CayenneLPP(int) { }
  void reset() { }
  uint8_t* getBuffer() { return none; }
  uint8_t getSize() { return 0; }
  uint8_t addVoltage(uint8_t, float) { return 0; }
  uint8_t addTemperature(uint8_t, float) { return 0; }
  uint8_t addGPS(uint8_t, float, float, float) { return 0; }
};
