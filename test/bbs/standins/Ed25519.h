#pragma once
#include <ed_25519.h>
struct Ed25519 {
  static bool verify(const uint8_t* sig, const uint8_t* key, const uint8_t* msg, size_t len) { return ed25519_verify(sig, msg, len, key); }
};
