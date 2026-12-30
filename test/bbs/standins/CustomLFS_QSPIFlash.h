// A flash chip as strict as a real one: writing only clears bits
#pragma once
#include <stdint.h>
#include <string.h>
#include <vector>
typedef uint32_t lfs_block_t, lfs_off_t, lfs_size_t;
struct lfs_config {
  void* context;
  int (*read)(const lfs_config*, lfs_block_t, lfs_off_t, void*, lfs_size_t);
  int (*prog)(const lfs_config*, lfs_block_t, lfs_off_t, const void*, lfs_size_t);
  int (*erase)(const lfs_config*, lfs_block_t);
  int (*sync)(const lfs_config*);
  uint32_t read_size, prog_size, block_size, block_count, lookahead;
  void *read_buffer, *prog_buffer, *lookahead_buffer;
};
inline struct { uint32_t INTENCLR, ENABLE, EVENTS_READY, TASKS_ACTIVATE, TASKS_DEACTIVATE; } the_qspi, *NRF_QSPI = &the_qspi;
#define PIN_QSPI_CS 25
#define HIGH 1
#define OUTPUT 1
inline void digitalWrite(int, int) { }
inline void pinMode(int, int) { }
struct CustomLFS_QSPIFlash {
  bool _qspi_initialized = false;
  int uses = 0, misuses = 0, opened = 0, failures = 0, erased = 0;
  bool use() { uses++; if (!the_qspi.ENABLE) misuses++; return the_qspi.ENABLE; }
  bool waitForQSPIReady() {
    bool ok = the_qspi.ENABLE && the_qspi.TASKS_ACTIVATE;
    the_qspi.TASKS_ACTIVATE = 0;
    if (failures > 0) { failures--; return false; }
    opened += ok;
    return ok;
  }
  std::vector<uint8_t> all = std::vector<uint8_t>(2 << 20, 0xFF);
  lfs_config _lfs_config;
  int started = 0;
  virtual ~CustomLFS_QSPIFlash() { }
  virtual void _configure_lfs() { }
  bool begin() { started++; the_qspi.ENABLE = 1; _qspi_initialized = true; _configure_lfs(); return true; }
  uint32_t getFlashSize() const { return all.size(); }
  bool rawRead(uint32_t at, void* to, uint32_t n) { memcpy(to, &all[at], n); return use(); }
  bool rawWrite(uint32_t at, const void* from, uint32_t n) {
    if (!use()) return false;
    for (uint32_t i = 0; i < n; i++) all[at + i] &= ((const uint8_t*)from)[i];
    return true;
  }
  bool rawErase(uint32_t at) { if (!use()) return false; memset(&all[at], 0xFF, 4096); erased++; return true; }
};
