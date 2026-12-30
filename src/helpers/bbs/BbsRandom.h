// Random numbers that nobody can guess, for keys and codes. MeshCore's own start from 31
// bits of radio noise, so whoever has a packet could try all of them.
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <Arduino.h>
#include <Utils.h>
#if defined(NRF52_PLATFORM)
  #include <nrf_sdm.h>
  #include <nrf_soc.h>
#elif defined(ESP32)
  #include <esp_random.h>
#endif

/** \brief  What the chip's own generator makes. Less than asked for if it takes too long. */
inline size_t bbsNoise(uint8_t* to, size_t len) {
  size_t n = 0;
#if defined(NRF52_PLATFORM)
  uint8_t bluetooth = 0;
  sd_softdevice_is_enabled(&bluetooth);
  uint32_t from = millis();
  if (bluetooth) {   // which has the generator for itself then
    while (n < len && millis() - from < 50) {
      uint8_t some = 0;
      sd_rand_application_bytes_available_get(&some);
      if (some > len - n) some = len - n;
      if (some && sd_rand_application_vector_get(to + n, some) == NRF_SUCCESS) n += some;
    }
  } else {
    NRF_RNG->CONFIG = RNG_CONFIG_DERCEN_Enabled << RNG_CONFIG_DERCEN_Pos;
    NRF_RNG->EVENTS_VALRDY = 0;
    NRF_RNG->TASKS_START = 1;
    while (n < len && millis() - from < 50) {
      if (!NRF_RNG->EVENTS_VALRDY) continue;
      NRF_RNG->EVENTS_VALRDY = 0;
      to[n++] = NRF_RNG->VALUE;
    }
    NRF_RNG->TASKS_STOP = 1;
  }
#elif defined(ESP32)
  esp_fill_random(to, len);
  n = len;
#endif
  return n;
}

/** \brief  Up to 32 bytes from everything there is, so that one bad source does no harm. */
inline void bbsRandom(mesh::RNG& rng, uint8_t* to, size_t len) {
  static uint8_t pool[32] = {};
  uint8_t all[32 + 32 + 32 + 4];
  uint32_t now = micros();
  memcpy(all, pool, 32);
  rng.random(all + 32, 64);
  bbsNoise(all + 64, 32);
  memcpy(all + 96, &now, 4);
  mesh::Utils::sha256(pool, 32, all, sizeof(all));
  // What comes out doesn't say what comes next
  all[0] = 'x';
  memcpy(all + 1, pool, 32);
  mesh::Utils::sha256(to, len < 32 ? len : 32, all, 33);
}
