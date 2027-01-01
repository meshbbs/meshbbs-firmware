// The board on a real radio: its settings, its own key, and the on/off switch.
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <helpers/IdentityStore.h>
#include <helpers/SimpleMeshTables.h>
#include <helpers/StaticPoolPacketManager.h>
#include <helpers/ArduinoHelpers.h>
#include <target.h>
#ifdef BBS_FILES
  #include "BbsFiles.h"
#else
  #include "BbsChip.h"
#endif
#include "BbsHeard.h"
#include "BbsMesh.h"
#include "SharedRadio.h"

extern "C" uint32_t bbs_alive();
extern RADIO_CLASS radio;   // MeshCore's, in target.cpp

class BbsGuest : public BbsMesh, SharedRadio::Ear {
public:
  /** \brief  See BbsMesh::scopeFor(). Only the host knows its regions. */
  typedef bool (*ScopeFor)(mesh::Packet* asked, TransportKey& scope);

private:
  static const uint8_t VERSION = 5;
  static constexpr const char* FILE_NAME = "/bbs_prefs";
  static constexpr const char* WELCOME_NAME = "/bbs_welcome";
  static constexpr const char* OWNER_NAME = "/bbs_owner";

  SharedRadio& _shared;
  FILESYSTEM* _fs = nullptr;
  ScopeFor _scope_for;
  bool _works = false;
  bool _low = false;
  uint32_t _checked = 0, _saved = 0, _looked = 0;
  float _bw = 250;
  uint8_t _sf = 10;
  bool _sweeping = false;
  bool _tidy = false;   // the owner wants it now
  uint32_t _swept = 0;

  BbsStore _store;
  BbsHeard _heard;

  void heard(const uint8_t* raw, int len, float snr) override {
    uint8_t extra = 0;   // 1 to 4, for 4/5 to 4/8
    ::radio.getLoRaRxHeaderInfo(&extra, nullptr);
    _heard.note(raw, len, snr, 4 + extra, millis());
  }

  // Measuring takes power too, so only once a minute, and only when it matters
  bool lowBattery() {
    if (!_looked || millis() - _looked >= 60000) {
      _looked = millis() | 1;
      uint16_t mv = _board.getBattMilliVolts();
      _low = mv > 0 && mv < prefs.low_battery;
    }
    return _low;
  }

  // Seldom while the battery is fine, and more often when the end may be near: see
  // BbsFiles.h
  void saveInTime() {
    if (!_store.unsaved()) {
      _saved = millis();
      return;
    }
    uint32_t waited = millis() - _saved;
    if (waited >= prefs.save_minutes * 60000u || (waited >= prefs.low_save_minutes * 60000u && lowBattery())) _store.save();
  }

  bool start() {
    if (!_works) _works = open();
    return _works;
  }
  bool open() {
    uint32_t seed;
    getRNG()->random((uint8_t*)&seed, sizeof(seed));
    if (!_store.open(seed)) return false;
    greet();
    bbsRandom(*getRNG(), bbs_input(), 32);
    bbs_mix(32);
    rememberAll();
    _sweeping = true;
    return true;
  }

  // Cleaning the whole chip at once would keep the radio waiting for seconds. One
  // step takes about as long as a short packet is on the air
  void sweep() {
    if (!_sweeping || millis() - _swept < 200) return;
    _swept = millis();
    _sweeping = _store.sweep();
  }

  void loadPrefs() {
    File f = _fs->open(FILE_NAME, FILE_O_READ);
    if (!f) return;
    uint8_t head[2];
    BbsPrefs p = prefs;
    // Versions 1 and 2 had the names and passwords only, or saved by other rules
    size_t least = offsetof(BbsPrefs, save_minutes);
    if (f.read(head, 2) == 2 && head[0] >= 1 && head[0] <= VERSION) {
      size_t size = head[0] < 3 ? least : head[0] < 4 ? offsetof(BbsPrefs, user_password) : head[0] < 5 ? offsetof(BbsPrefs, managed) : sizeof(p);
      if (f.read((uint8_t*)&p, size) != (int)size) p = prefs;
      else _shared.setGuestOn(head[1] == 1);
      prefs = p;
      prefs.name[sizeof(p.name) - 1] = prefs.password[sizeof(p.password) - 1] = prefs.guest_password[sizeof(p.guest_password) - 1] = prefs.user_password[sizeof(p.user_password) - 1] = 0;
    }
    f.close();
  }

  // The owner's own words. Not with the settings, so that older versions can still
  // read those
  void loadText(const char* name, char* text, size_t room) {
    File f = _fs->open(name, FILE_O_READ);
    if (!f) return;
    int n = f.read((uint8_t*)text, room - 1);
    text[n > 0 ? n : 0] = 0;
    f.close();
  }
  void saveText(const char* name, const char* text) {
    _fs->remove(name);
    if (!text[0]) return;
    File f = _fs->open(name, FILE_O_WRITE);
    if (!f) return;
    f.write((uint8_t*)text, strlen(text));
    f.close();
  }

protected:
  void logTx(mesh::Packet* pkt, int len) override { if (on_sent) on_sent(pkt); }
  void saveWelcome() override { saveText(WELCOME_NAME, welcome); }
  void saveOwnerInfo() override { saveText(OWNER_NAME, owner_info); }
  void savePrefs() override {
    _fs->remove(FILE_NAME);
    File f = _fs->open(FILE_NAME, FILE_O_WRITE);
    if (!f) return;
    uint8_t head[2] = {VERSION, _shared.isGuestOn()};
    f.write(head, 2);
    f.write((uint8_t*)&prefs, sizeof(prefs));
    f.close();
  }
  bool savesTogether() override { return BbsStore::SAVES_TOGETHER; }
  bool scopeFor(mesh::Packet* asked, TransportKey& scope) override { return _scope_for(asked, scope); }
  void radioSettings(uint32_t& bw, uint8_t& sf) override {
    bw = _bw * 1000;
    sf = _sf;
  }

public:
  BbsGuest(mesh::MainBoard& board, SharedRadio& radio, mesh::RNG& rng, mesh::RTCClock& rtc, ScopeFor scope_for)
    : BbsMesh(board, radio.guest, *new ArduinoMillis(), rng, rtc, *new StaticPoolPacketManager(12), *new SimpleMeshTables()), _shared(radio), _scope_for(scope_for) { }

  /** \brief  Gets to know everything that the board sends. */
  void (*on_sent)(const mesh::Packet* pkt) = nullptr;

#ifdef BBS_FILES
  /** \brief  Where the messages go. Comes before begin(). */
  void keepIn(FILESYSTEM* fs) { _store.use(fs); }
#endif

  /**
   * \param phone  the other node in this radio, if it is for a phone. What the
   *    two say to each other then doesn't go on the air.
  */
  void begin(FILESYSTEM* fs, const mesh::Identity* phone = nullptr) {
    _fs = fs;
    _host = phone;
    _shared.home = phone ? this : nullptr;
    IdentityStore store(*fs, "");
    if (!store.load("_bbs", self_id)) {
      do self_id = radio_new_identity();
      while (self_id.pub_key[0] == 0x00 || self_id.pub_key[0] == 0xFF);   // reserved
      store.save("_bbs", self_id);
    }
    prefs.save_minutes = 60;
    prefs.low_save_minutes = 10;
    prefs.low_battery = 3500;
    snprintf(prefs.name, sizeof(prefs.name), "MeshBBS %02X%02X", self_id.pub_key[0], self_id.pub_key[1]);
    loadPrefs();
    loadText(WELCOME_NAME, welcome, sizeof(welcome));
    loadText(OWNER_NAME, owner_info, sizeof(owner_info));
    _shared.ear = this;
    if (isOn() && !start()) _shared.setGuestOn(false);
    if (!isOn()) _store.rest();
    mesh::Mesh::begin();
  }

  bool isOn() const { return _shared.isGuestOn(); }

  /** \brief  Off means off: nothing is received, stored or sent. */
  bool turn(bool on) {
    if (on && !start()) return false;
    _shared.setGuestOn(on);
    if (!on) {
      _store.save();
      _store.rest();
    }
    savePrefs();
    return true;
  }

  bool hasPendingWork() const { return isOn() && (_tidy || _sweeping || BbsMesh::hasPendingWork()); }

  void loop(float bw_khz, uint8_t sf) {
    if (!isOn()) return;
    _bw = bw_khz;
    _sf = sf;
    BbsMesh::loop();
#ifndef BBS_FILES
    if (_tidy) {
      _tidy = false;
      uint32_t from = millis();
      bbs_tidy();
      if (!open()) return (void)turn(_works = false);
      bbs_chip.tidied = millis() - from;
    }
#endif
    if (!BbsMesh::isBusy()) sweep();
    if (!BbsMesh::isBusy()) _store.rest();
    saveInTime();
    if (millis() - _checked < 60000 || _tidy || _sweeping || BbsMesh::isBusy()) return;
    _checked = millis();
    // Tidying up takes a moment, and only happens once in a long while
    if ((_store.untidy() || !bbs_alive()) && !open()) turn(_works = false);
  }

  /** \brief  The radio is about to restart or switch off. */
  void save() { _store.save(); }

  /** \brief  The switch in a radio's own menu. The phone gets to know the board at once. */
  bool toggle() {
    if (isOn()) return turn(false);
    if (!prefs.password[0]) snprintf(prefs.password, sizeof(prefs.password), "%06u", (unsigned)getRNG()->nextInt(0, 1000000));
    if (!turn(true)) return false;
    uint8_t raw[MAX_TRANS_UNIT];
    uint8_t n = card(raw);
    if (n) _shared.tellHost(raw, n);
    return true;
  }

  /** \brief  "bbs ..." on the radio's own console or admin page. */
  void command(const char* c, char* reply, size_t most) {
    bool open_door = !prefs.password[0];
    if (strcmp(c, "on") == 0 || strcmp(c, "off") == 0) {
      bool on = c[1] == 'n';
      if (!turn(on)) snprintf(reply, most, "Error, the flash chip doesn't work");
      else snprintf(reply, most, !on ? "OK, off" : !prefs.password[0] ? "OK, on. To manage it from the app: bbs password <new>" : !isOpen() ? "OK, on" :
        "OK, on. Anybody can log in, but only those you let in can read and write. To ask for a password: bbs set guest.password <new>");
    } else if (strcmp(c, "status") == 0) {
      snprintf(reply, most, "> %s: %s", prefs.name, isOn() ? "on" : "off");
#ifndef BBS_FILES
    } else if (strcmp(c, "chip") == 0 && isOn()) {
      _store.print(reply, most);
    } else if (strcmp(c, "tidy") == 0 && isOn()) {
      // Happens by itself when the chip is nearly full. The radio hears nothing
      // meanwhile, so this is to find out how long that is
      _tidy = true;
      snprintf(reply, most, "OK, now. How long it took: bbs chip");
#endif
    } else if (strcmp(c, "clock") == 0 && isOn()) {
      bool ok = forgive();
      if (ok) savePrefs();
      snprintf(reply, most, ok ? "OK, whoever had a wrong clock can write again" : "Error, set this radio's clock first");
    } else if (strcmp(c, "heard") == 0) {
      _heard.print(reply, most, millis());
    } else {
      if (manage(c, reply, most)) savePrefs();
      // With its first password the board has an owner, and can start
      if (open_door && prefs.password[0] && !isOn()) command("on", reply, most);
    }
  }
};
