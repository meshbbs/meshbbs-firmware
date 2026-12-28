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
struct CustomLFS_QSPIFlash {
  std::vector<uint8_t> all = std::vector<uint8_t>(2 << 20, 0xFF);
  lfs_config _lfs_config;
  int started = 0;
  virtual ~CustomLFS_QSPIFlash() { }
  virtual void _configure_lfs() { }
  bool begin() { started++; _configure_lfs(); return true; }
  uint32_t getFlashSize() const { return all.size(); }
  bool rawRead(uint32_t at, void* to, uint32_t n) { memcpy(to, &all[at], n); return started; }
  bool rawWrite(uint32_t at, const void* from, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) all[at + i] &= ((const uint8_t*)from)[i];
    return started;
  }
  bool rawErase(uint32_t at) { memset(&all[at], 0xFF, 4096); return started; }
};
