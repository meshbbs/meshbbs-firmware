// The processor's connection to a flash chip, and the chip. As strict as the real
// ones: answers come late and in turn, and the chip stays busy for a while after
// writing. Whoever doesn't wait gets nonsense. Writing over something doesn't only
// clear bits, as on most chips: those by Puya, which these radios have, store what
// they are told.
#pragma once
#include <stdint.h>
#include <string.h>
#include <deque>
#include <functional>
#include <vector>

struct TheChip {
  std::vector<uint8_t> all = std::vector<uint8_t>(2 << 20, 0xFF);
  int uses = 0, misuses = 0, opened = 0, failures = 0, erased = 0;
  bool connected = false, event = false, asleep = true;

  // Time passes while somebody waits
  void wait() {
    if (_busy > 0) _busy--;
    if (_jobs.empty() || --_jobs.front().first > 0) return;
    _jobs.front().second();
    _jobs.pop_front();
    event = true;
  }
  void start(int after, std::function<void()> job) { _jobs.push_back({after, job}); }
  // One of these goes wrong without anybody saying so, which the tests look at
  bool use() {
    uses++;
    bool ok = connected && !asleep && _busy == 0;
    if (!ok) misuses++;
    return ok;
  }
  void work(int time) { _busy = time; }
  bool isBusy() const { return _busy > 0; }
  void disconnect() {
    if (!_jobs.empty()) misuses++;
    _jobs.clear();
    connected = event = false;
  }
  void powerCut() {
    _jobs.clear();
    _busy = 0;
    connected = event = false;
    asleep = true;
  }
private:
  std::deque<std::pair<int, std::function<void()>>> _jobs;
  int _busy = 0;
};
inline TheChip the_chip;

inline void delay(uint32_t) { the_chip.wait(); }
inline void delayMicroseconds(uint32_t) { the_chip.wait(); }
#define HIGH 1
#define OUTPUT 1
inline void digitalWrite(int, int) { }
inline void pinMode(int, int) { }
inline const uint32_t g_ADigitalPinMap[6] = {21, 25, 20, 24, 22, 23};
enum { PIN_QSPI_SCK, PIN_QSPI_CS, PIN_QSPI_IO0, PIN_QSPI_IO1, PIN_QSPI_IO2, PIN_QSPI_IO3 };

#define NRF_QSPI (&the_chip)
enum nrf_qspi_task_t { NRF_QSPI_TASK_ACTIVATE, NRF_QSPI_TASK_READSTART, NRF_QSPI_TASK_WRITESTART, NRF_QSPI_TASK_ERASESTART, NRF_QSPI_TASK_DEACTIVATE };
enum nrf_qspi_event_t { NRF_QSPI_EVENT_READY };
enum nrf_qspi_cinstr_len_t { NRF_QSPI_CINSTR_LEN_1B = 1, NRF_QSPI_CINSTR_LEN_9B = 9 };
enum { NRF_QSPI_READOC_FASTREAD, NRF_QSPI_WRITEOC_PP, NRF_QSPI_ADDRMODE_24BIT, NRF_QSPI_FREQ_32MDIV2, NRF_QSPI_MODE_0, NRF_QSPI_ERASE_LEN_4KB };
enum nrfx_err_t { NRFX_SUCCESS, NRFX_ERROR_TIMEOUT };
struct nrf_qspi_cinstr_conf_t { uint8_t opcode; nrf_qspi_cinstr_len_t length; bool io2_level, io3_level, wipwait, wren; };
struct nrfx_qspi_config_t {
  struct { uint8_t sck_pin, csn_pin, io0_pin, io1_pin, io2_pin, io3_pin; } pins;
  struct { int readoc, writeoc, addrmode; } prot_if;
  struct { int sck_freq, spi_mode; } phy_if;
};

inline struct { uint8_t* to; const uint8_t* from; uint32_t at, n; } the_order;
inline void nrf_qspi_read_buffer_set(TheChip*, void* to, uint32_t n, uint32_t at) { the_order = {(uint8_t*)to, nullptr, at, n}; }
inline void nrf_qspi_write_buffer_set(TheChip*, const void* from, uint32_t n, uint32_t at) { the_order = {nullptr, (const uint8_t*)from, at, n}; }
inline void nrf_qspi_erase_ptr_set(TheChip*, uint32_t at, int) { the_order = {nullptr, nullptr, at, 4096}; }
inline void nrf_qspi_event_clear(TheChip* c, nrf_qspi_event_t) { c->event = false; }
inline bool nrf_qspi_event_check(TheChip* c, nrf_qspi_event_t) { return c->event; }
inline void nrf_qspi_task_trigger(TheChip* c, nrf_qspi_task_t task) {
  auto o = the_order;
  if (task == NRF_QSPI_TASK_DEACTIVATE) c->disconnect();
  else if (task == NRF_QSPI_TASK_READSTART) c->start(30, [=] {
    if (c->use()) memcpy(o.to, &c->all[o.at], o.n);
    else memset(o.to, 0xFF, o.n);
  });
  else if (task == NRF_QSPI_TASK_WRITESTART) c->start(5, [=] {
    if (!c->use()) return;
    memcpy(&c->all[o.at], o.from, o.n);
    c->work(150);
  });
  else if (task == NRF_QSPI_TASK_ERASESTART) c->start(2, [=] {
    if (!c->use()) return;
    memset(&c->all[o.at], 0xFF, o.n);
    c->erased++;
    c->work(400);
  });
}
inline bool the_wait() {
  for (int i = 0; i < 100 && !the_chip.event; i++) the_chip.wait();
  return the_chip.event;
}
inline nrfx_err_t nrfx_qspi_init(const nrfx_qspi_config_t*, void*, void*) {
  the_chip.connected = true;
  the_chip.event = false;
  if (the_chip.failures > 0) {
    the_chip.failures--;
    return NRFX_ERROR_TIMEOUT;
  }
  the_chip.opened++;
  the_chip.start(3, [] { });
  return the_wait() ? NRFX_SUCCESS : NRFX_ERROR_TIMEOUT;
}
inline void nrfx_qspi_uninit() { the_chip.connected = the_chip.event = false; }
inline nrfx_err_t nrfx_qspi_cinstr_xfer(const nrf_qspi_cinstr_conf_t* what, const void*, void* answer) {
  auto c = *what;
  the_chip.event = false;
  the_chip.start(2, [=] {
    uint8_t a[3] = {0xFF, 0xFF, 0xFF};
    if (!the_chip.connected || !c.io2_level || !c.io3_level) the_chip.misuses++;
    else if (c.opcode == 0xAB) the_chip.asleep = false;
    else if (the_chip.asleep) ;
    else if (c.opcode == 0x05) a[0] = the_chip.isBusy();
    else if (c.opcode == 0x9F && !the_chip.isBusy()) memcpy(a, "\x85\x60\x15", 3);
    if (answer) memcpy(answer, a, c.length - 1);
  });
  bool ok = the_wait();
  the_chip.event = false;
  return ok ? NRFX_SUCCESS : NRFX_ERROR_TIMEOUT;
}
