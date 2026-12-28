// Just enough of Arduino to compile MeshCore on a computer
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
struct Stream {
  virtual ~Stream() { }
  virtual size_t write(const uint8_t*, size_t n) { return n; }
  virtual size_t readBytes(uint8_t*, size_t) { return 0; }
  void print(const char*) { }
  void print(char) { }
  void println() { }
};
