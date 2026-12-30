// The board's messages on the flash chip of an nRF52840 radio.
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <Arduino.h>
#include <nrfx_qspi.h>

extern "C" {
uint32_t bbs_open(uint32_t seed);
uint32_t bbs_untidy();
void bbs_tidy();
uint32_t bbs_sweep();
uint32_t bbs_accounts();
uint32_t bbs_log_size();
uint32_t bbs_log_number();
uint32_t bbs_chip_size();
uint32_t bbs_chip_read(uint32_t at, uint8_t *to, uint32_t len);
uint32_t bbs_chip_write(uint32_t at, const uint8_t *from, uint32_t len);
uint32_t bbs_chip_erase(uint32_t at);
}

// Every request waits for its own answer, and the next one until the chip has
// really finished. MeshCore's library for this chip isn't used here: it takes any
// sign of life for the answer, also from switching the connection on, and then
// hands over bytes that haven't arrived yet.
class BbsChip {
  static const uint32_t SPARE = 16384;   // at the end, was a file system once
  uint8_t _id[3] = {};
  uint32_t _size = 0, _errors = 0;
  bool _open = false;

  static bool answered(uint32_t ms) {
    for (uint32_t i = 0; i < 200 + ms; i++) {
      if (nrf_qspi_event_check(NRF_QSPI, NRF_QSPI_EVENT_READY)) return true;
      // Reading takes less than a millisecond. For the rest, let others work
      if (i < 200) delayMicroseconds(10);
      else delay(1);
    }
    return false;
  }

  static bool ask(uint8_t code, uint8_t *answer, uint8_t len) {
    nrf_qspi_cinstr_conf_t c = {};
    c.opcode = code;
    c.length = (nrf_qspi_cinstr_len_t)(len + 1);
    c.io2_level = c.io3_level = true;   // low would mean: protect yourself, and wait
    return nrfx_qspi_cinstr_xfer(&c, NULL, answer) == NRFX_SUCCESS;
  }

  // Writing and erasing go on inside the chip after it has got its orders
  static bool idle(uint32_t ms) {
    for (uint32_t i = 0; i < 200 + ms; i++) {
      uint8_t status = 0xFF;
      if (!ask(0x05, &status, 1)) return false;
      if (!(status & 1)) return true;
      if (i < 200) delayMicroseconds(10);
      else delay(1);
    }
    return false;
  }

  // The last byte is the size, as a power of two
  bool isKnown() {
    uint8_t id[3] = {}, again[3] = {};
    if (!ask(0x9F, id, 3) || !ask(0x9F, again, 3) || memcmp(id, again, 3) != 0) return false;
    if (_size) return memcmp(id, _id, 3) == 0;
    if (id[0] == 0 || id[0] == 0xFF || id[2] < 0x11 || id[2] > 0x18) return false;
    memcpy(_id, id, 3);
    _size = 1u << id[2];
    return true;
  }

  bool open() {
    if (_open) return true;
    nrfx_qspi_config_t c = {};
    c.pins.sck_pin = g_ADigitalPinMap[PIN_QSPI_SCK];
    c.pins.csn_pin = g_ADigitalPinMap[PIN_QSPI_CS];
    c.pins.io0_pin = g_ADigitalPinMap[PIN_QSPI_IO0];
    c.pins.io1_pin = g_ADigitalPinMap[PIN_QSPI_IO1];
    c.pins.io2_pin = g_ADigitalPinMap[PIN_QSPI_IO2];
    c.pins.io3_pin = g_ADigitalPinMap[PIN_QSPI_IO3];
    c.prot_if.readoc = NRF_QSPI_READOC_FASTREAD;
    c.prot_if.writeoc = NRF_QSPI_WRITEOC_PP;
    c.prot_if.addrmode = NRF_QSPI_ADDRMODE_24BIT;
    c.phy_if.sck_freq = NRF_QSPI_FREQ_32MDIV2;
    c.phy_if.spi_mode = NRF_QSPI_MODE_0;
    for (int tries = 0; tries < 3; tries++) {
      // This waits until the connection is up. After a restart the chip may still
      // be asleep, or erasing something
      _open = true;
      if (nrfx_qspi_init(&c, NULL, NULL) == NRFX_SUCCESS && ask(0xAB, NULL, 0)) {
        delayMicroseconds(50);
        if (idle(1000) && isKnown()) return true;
      }
      close();
      _errors++;
      delay(1);
    }
    return false;
  }

  // After a failure, whatever is still on its way must not arrive later
  bool perform(nrf_qspi_task_t task, uint32_t ms) {
    nrf_qspi_event_clear(NRF_QSPI, NRF_QSPI_EVENT_READY);
    nrf_qspi_task_trigger(NRF_QSPI, task);
    if (answered(ms) && (task == NRF_QSPI_TASK_READSTART || idle(ms))) return true;
    close();
    _errors++;
    return false;
  }

public:
  uint32_t room() { return _size || open() ? _size - SPARE : 0; }

  /** \brief  Nothing to read or write for now. The next time opens it again.
   *
   *  The chip hardly uses power when idle, but the processor's connection to it
   *  does, for as long as it is open. */
  void close() {
    if (!_open) return;
    _open = false;
    // Otherwise the chip might take noise for a command
    digitalWrite(PIN_QSPI_CS, HIGH);
    pinMode(PIN_QSPI_CS, OUTPUT);
    nrf_qspi_task_trigger(NRF_QSPI, NRF_QSPI_TASK_DEACTIVATE);
#ifdef NRF52_PLATFORM
    *(volatile uint32_t *)0x40029054 = 1;   // anomaly 122: it would go on using power
#endif
    nrfx_qspi_uninit();
  }

  bool read(uint32_t at, uint8_t *to, uint32_t len) {
    if (!open()) return false;
    nrf_qspi_read_buffer_set(NRF_QSPI, to, len, at);
    return perform(NRF_QSPI_TASK_READSTART, 100);
  }
  bool write(uint32_t at, const uint8_t *from, uint32_t len) {
    if (!open()) return false;
    nrf_qspi_write_buffer_set(NRF_QSPI, from, len, at);
    return perform(NRF_QSPI_TASK_WRITESTART, 100);
  }
  bool erase(uint32_t at) {
    if (!open()) return false;
    nrf_qspi_erase_ptr_set(NRF_QSPI, at, NRF_QSPI_ERASE_LEN_4KB);
    return perform(NRF_QSPI_TASK_ERASESTART, 2000);
  }

  // How long tidying took the last time, in ms
  uint32_t tidied = 0;

  /** \brief  How the chip and the log on it are doing, and how much of the stack was never used. */
  void print(char *to, size_t most) {
#ifdef NRF52_PLATFORM
    unsigned stack = uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t);
#else
    unsigned stack = 0;
#endif
    snprintf(to, most, "> chip %02X%02X%02X, %u KB, log %u of %u KB in half %u, moved %u times, last %u ms, %u accounts, %u errors, stack left %u", _id[0], _id[1], _id[2],
      (unsigned)(_size / 1024), (unsigned)(bbs_log_size() + 1023) / 1024, (unsigned)(room() / 2048), (unsigned)(bbs_log_number() + 1) % 2,
      (unsigned)bbs_log_number() - 1, (unsigned)tidied, (unsigned)bbs_accounts(), (unsigned)_errors, stack);
  }
};

static BbsChip bbs_chip;

uint32_t bbs_chip_size() { return bbs_chip.room(); }
uint32_t bbs_chip_read(uint32_t at, uint8_t *to, uint32_t len) { return bbs_chip.read(at, to, len); }
uint32_t bbs_chip_write(uint32_t at, const uint8_t *from, uint32_t len) { return bbs_chip.write(at, from, len); }
uint32_t bbs_chip_erase(uint32_t at) { return bbs_chip.erase(at); }

class BbsStore {
public:
  /** \brief  Starts the board, also again. The chip only runs once this is called. */
  bool open(uint32_t seed) { return bbs_open(seed) == 1; }
  bool untidy() { return bbs_untidy(); }
  /** \brief  Erases a little of what the board has moved away from. False once nothing is left. */
  bool sweep() { return bbs_sweep() == 1; }
  void rest() { bbs_chip.close(); }
  void print(char* to, size_t most) { bbs_chip.print(to, most); }
  static const bool SAVES_TOGETHER = false;
  // Every message goes to a fresh place, so there is no reason to wait
  uint32_t unsaved() const { return 0; }
  void save() { }
};
