// Stands in for the real cipher in the simulation: reversible, needs the key
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>
class AES128 {
  uint8_t _key[16];
public:
  void setKey(const uint8_t* key, size_t) { memcpy(_key, key, 16); }
  void encryptBlock(uint8_t* to, const uint8_t* from) { for (int i = 0; i < 16; i++) to[i] = from[i] ^ _key[i]; }
  void decryptBlock(uint8_t* to, const uint8_t* from) { encryptBlock(to, from); }
};
