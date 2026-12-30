// The board's messages on the flash chip of an nRF52840 radio.
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <CustomLFS_QSPIFlash.h>

extern "C" {
uint32_t bbs_open(uint32_t seed);
uint32_t bbs_untidy();
void bbs_tidy();
uint32_t bbs_sweep();
uint32_t bbs_chip_size();
uint32_t bbs_chip_read(uint32_t at, uint8_t *to, uint32_t len);
uint32_t bbs_chip_write(uint32_t at, const uint8_t *from, uint32_t len);
uint32_t bbs_chip_erase(uint32_t at);
}

// MeshCore's library knows the chip and how to talk to it, but also insists on a
// file system. It gets the last 16 KB for that, which nobody uses. Everything
// before that is for the log.
class BbsChip : public CustomLFS_QSPIFlash {
  static const uint32_t SECTOR = 4096, SPARE = 4;

  static uint32_t place(const struct lfs_config *c, lfs_block_t block) {
    return ((BbsChip *)c->context)->room() + block * SECTOR;
  }
  static int fsRead(const struct lfs_config *c, lfs_block_t b, lfs_off_t off, void *to, lfs_size_t n) {
    return ((BbsChip *)c->context)->rawRead(place(c, b) + off, to, n) ? 0 : -1;
  }
  static int fsWrite(const struct lfs_config *c, lfs_block_t b, lfs_off_t off, const void *from, lfs_size_t n) {
    return ((BbsChip *)c->context)->rawWrite(place(c, b) + off, from, n) ? 0 : -1;
  }
  static int fsErase(const struct lfs_config *c, lfs_block_t b) {
    return ((BbsChip *)c->context)->rawErase(place(c, b)) ? 0 : -1;
  }
  static int fsSync(const struct lfs_config *) { return 0; }

  void _configure_lfs() override {
    static uint32_t reading[64], writing[64], looking[8];
    memset(&_lfs_config, 0, sizeof(_lfs_config));
    _lfs_config.context = this;
    _lfs_config.read = fsRead;
    _lfs_config.prog = fsWrite;
    _lfs_config.erase = fsErase;
    _lfs_config.sync = fsSync;
    _lfs_config.read_size = _lfs_config.prog_size = sizeof(reading);
    _lfs_config.block_size = SECTOR;
    _lfs_config.block_count = SPARE;
    _lfs_config.lookahead = 32;
    _lfs_config.read_buffer = reading;
    _lfs_config.prog_buffer = writing;
    _lfs_config.lookahead_buffer = looking;
  }

  // The chip hardly uses power when idle, but the processor's connection to it
  // does, for as long as it is open. So it only is while needed.
  bool _closed = false, _stay_open = false;

  bool open() {
    if (!_closed) return true;
    for (int tries = 0; tries < 3; tries++) {
      NRF_QSPI->INTENCLR = 1;
      NRF_QSPI->ENABLE = 1;
      NRF_QSPI->EVENTS_READY = 0;
      NRF_QSPI->TASKS_ACTIVATE = 1;
      if (waitForQSPIReady()) {
        NRF_QSPI->EVENTS_READY = 0;
        _closed = false;
        return true;
      }
      // Messages are worth more than power: don't try this again
      _stay_open = true;
      NRF_QSPI->ENABLE = 0;
    }
    return false;
  }

public:
  uint32_t room() const { return getFlashSize() - SPARE * SECTOR; }

  /** \brief  Nothing to read or write for now. The next time opens it again. */
  void close() {
    if (_closed || _stay_open || !_qspi_initialized) return;
    // Otherwise the chip might take noise for a command
    digitalWrite(PIN_QSPI_CS, HIGH);
    pinMode(PIN_QSPI_CS, OUTPUT);
    NRF_QSPI->INTENCLR = 1;
    NRF_QSPI->TASKS_DEACTIVATE = 1;
#ifdef NRF52_PLATFORM
    *(volatile uint32_t *)0x40029054 = 1;   // anomaly 122: it would go on using power
#endif
    NRF_QSPI->ENABLE = 0;
    _closed = true;
  }

  bool read(uint32_t at, uint8_t *to, uint32_t len) { return open() && rawRead(at, to, len); }
  bool write(uint32_t at, const uint8_t *from, uint32_t len) { return open() && rawWrite(at, from, len); }
  bool erase(uint32_t at) { return open() && rawErase(at); }
};

static BbsChip bbs_chip;

uint32_t bbs_chip_size() { return bbs_chip.room(); }
uint32_t bbs_chip_read(uint32_t at, uint8_t *to, uint32_t len) { return bbs_chip.read(at, to, len); }
uint32_t bbs_chip_write(uint32_t at, const uint8_t *from, uint32_t len) { return bbs_chip.write(at, from, len); }
uint32_t bbs_chip_erase(uint32_t at) { return bbs_chip.erase(at); }

class BbsStore {
  bool _runs = false;
public:
  /** \brief  Starts the board, also again. The chip only runs once this is called. */
  bool open(uint32_t seed) { return (_runs || (_runs = bbs_chip.begin())) && bbs_open(seed) == 1; }
  bool untidy() { return bbs_untidy(); }
  /** \brief  Erases a little of what the board has moved away from. False once nothing is left. */
  bool sweep() { return bbs_sweep() == 1; }
  void rest() { bbs_chip.close(); }
  static const bool SAVES_TOGETHER = false;
  // Every message goes to a fresh place, so there is no reason to wait
  uint32_t unsaved() const { return 0; }
  void save() { }
};
