// The board on a real radio: its settings, its own key, and the on/off switch.
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <helpers/IdentityStore.h>
#include <helpers/SimpleMeshTables.h>
#include <helpers/StaticPoolPacketManager.h>
#include <helpers/ArduinoHelpers.h>
#include <target.h>
#include "BbsChip.h"
#include "BbsMesh.h"
#include "SharedRadio.h"

extern "C" {
uint32_t bbs_open(uint32_t seed);
uint32_t bbs_untidy();
uint32_t bbs_alive();
}

class BbsGuest : public BbsMesh {
  static const uint8_t VERSION = 1;
  static constexpr const char* FILE_NAME = "/bbs_prefs";

  SharedRadio& _shared;
  FILESYSTEM* _fs = nullptr;
  bool _works = false;
  float _bw = 250;
  uint8_t _sf = 10;

  bool open() {
    uint32_t seed;
    getRNG()->random((uint8_t*)&seed, sizeof(seed));
    return bbs_open(seed) == 1;
  }

  void loadPrefs() {
    File f = _fs->open(FILE_NAME, FILE_O_READ);
    if (!f) return;
    uint8_t head[2];
    BbsPrefs p;
    if (f.read(head, 2) == 2 && head[0] == VERSION && f.read((uint8_t*)&p, sizeof(p)) == sizeof(p)) {
      prefs = p;
      prefs.name[sizeof(p.name) - 1] = prefs.password[sizeof(p.password) - 1] = prefs.guest_password[sizeof(p.guest_password) - 1] = 0;
      _shared.setGuestOn(head[1] == 1);
    }
    f.close();
  }

protected:
  void savePrefs() override {
    _fs->remove(FILE_NAME);
    File f = _fs->open(FILE_NAME, FILE_O_WRITE);
    if (!f) return;
    uint8_t head[2] = {VERSION, _shared.isGuestOn()};
    f.write(head, 2);
    f.write((uint8_t*)&prefs, sizeof(prefs));
    f.close();
  }
  void radioSettings(uint32_t& bw, uint8_t& sf) override {
    bw = _bw * 1000;
    sf = _sf;
  }

public:
  BbsGuest(mesh::MainBoard& board, SharedRadio& radio, mesh::RNG& rng, mesh::RTCClock& rtc)
    : BbsMesh(board, radio.guest, *new ArduinoMillis(), rng, rtc, *new StaticPoolPacketManager(12), *new SimpleMeshTables()), _shared(radio) { }

  void begin(FILESYSTEM* fs) {
    _fs = fs;
    IdentityStore store(*fs, "");
    if (!store.load("_bbs", self_id)) {
      do self_id = radio_new_identity();
      while (self_id.pub_key[0] == 0x00 || self_id.pub_key[0] == 0xFF);   // reserved
      store.save("_bbs", self_id);
    }
    snprintf(prefs.name, sizeof(prefs.name), "MeshBBS %02X%02X", self_id.pub_key[0], self_id.pub_key[1]);
    loadPrefs();
    _works = bbs_chip.begin() && open();
    if (!_works) _shared.setGuestOn(false);
    mesh::Mesh::begin();
  }

  bool isOn() const { return _shared.isGuestOn(); }

  /** \brief  Off means off: nothing is received, stored or sent. */
  bool turn(bool on) {
    if (on && !_works) return false;
    _shared.setGuestOn(on);
    savePrefs();
    return true;
  }

  bool hasPendingWork() const { return isOn() && BbsMesh::hasPendingWork(); }

  void loop(float bw_khz, uint8_t sf) {
    if (!isOn()) return;
    _bw = bw_khz;
    _sf = sf;
    BbsMesh::loop();
    // Tidying up takes a moment, and only happens once in a long while
    if (!BbsMesh::hasPendingWork() && (bbs_untidy() || !bbs_alive()) && !open()) turn(_works = false);
  }

  /** \brief  "bbs ..." on the radio's own console or admin page. */
  void command(const char* c, char* reply, size_t most) {
    if (strcmp(c, "on") == 0 || strcmp(c, "off") == 0) {
      bool on = c[1] == 'n';
      if (!turn(on)) snprintf(reply, most, "Error, the flash chip doesn't work");
      else snprintf(reply, most, !on ? "OK, off" : prefs.password[0] ? "OK, on" : "OK, on. To manage it from the app: bbs password <new>");
    } else if (strcmp(c, "status") == 0) {
      snprintf(reply, most, "> %s: %s", prefs.name, isOn() ? "on" : _works ? "off" : "the flash chip doesn't work");
    } else {
      manage(c, reply, most);
    }
  }
};
