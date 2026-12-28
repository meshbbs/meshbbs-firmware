// Stands in for the real hash in the simulation: good enough to tell things apart
#pragma once
#include <stddef.h>
#include <stdint.h>
class SHA256 {
  uint64_t _h = 14695981039346656037ull;
public:
  void update(const void* data, size_t len) {
    for (size_t i = 0; i < len; i++) _h = (_h ^ ((const uint8_t*)data)[i]) * 1099511628211ull;
  }
  void finalize(void* hash, size_t len) {
    for (size_t i = 0; i < len; i++) {
      _h = (_h ^ (_h >> 29)) * 0xBF58476D1CE4E5B9ull + i;
      ((uint8_t*)hash)[i] = _h >> 56;
    }
  }
  void resetHMAC(const void* key, size_t len) { update(key, len); }
  void finalizeHMAC(const void* key, size_t key_len, void* hash, size_t len) { update(key, key_len); finalize(hash, len); }
};
