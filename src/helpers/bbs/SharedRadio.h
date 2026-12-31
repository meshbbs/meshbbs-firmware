// Lets two nodes live on one radio chip: MeshCore's own, and the bulletin board.
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The host is the companion or repeater, and works as if it were alone: it talks
// to the chip itself. The guest gets a copy of what the host receives, and can
// only send while the host doesn't. What one sends, the other can hear too, so a
// phone can write to the board in its own radio. That doesn't even use the air.
#pragma once

#include <Dispatcher.h>
#include <string.h>

class SharedRadio {
public:
  /** \brief  Knows which packets are from one node here to the other. */
  struct Home {
    virtual bool staysHome(const uint8_t* raw, int len, bool from_host) = 0;
  };
  Home* home = nullptr;

  /** \brief  Gets to know everything the chip receives, while the chip still knows how. */
  struct Ear {
    virtual void heard(const uint8_t* raw, int len, float snr) = 0;
  };
  Ear* ear = nullptr;

  class Port : public mesh::Radio {
    friend class SharedRadio;
    static const int MOST = 3;

    SharedRadio& _all;
    // Heard, but not picked up yet
    struct Heard { uint8_t len, raw[MAX_TRANS_UNIT]; float snr, rssi; } _heard[MOST];
    uint8_t _first = 0, _count = 0;
    // Handed over while the other one was sending
    uint8_t _held[MAX_TRANS_UNIT], _held_len = 0;
    // The latest one didn't have to go on the air
    bool _at_home = false;
    // The latest packet came from the other node, or is a copy for the guest
    bool _copied = false;
    float _snr = 0, _rssi = 0;

    bool isHost() const { return this == &_all.host; }
    bool otherSends() const { return _all._sending && _all._sending != this; }

    bool hear(const uint8_t* raw, int len, float snr, float rssi) {
      if (_count == MOST) return false;
      Heard& h = _heard[(_first + _count++) % MOST];
      h.len = len;
      memcpy(h.raw, raw, len);
      h.snr = snr;
      h.rssi = rssi;
      return true;
    }

    int pickUp(uint8_t* to, int most) {
      Heard& h = _heard[_first];
      _first = (_first + 1) % MOST;
      _count--;
      _copied = true;
      _snr = h.snr;
      _rssi = h.rssi;
      int len = h.len < most ? h.len : most;
      memcpy(to, h.raw, len);
      return len;
    }

  public:
    explicit Port(SharedRadio& all) : _all(all) { }

    void begin() override { if (isHost()) _all._chip.begin(); }

    int recvRaw(uint8_t* bytes, int sz) override {
      if (isHost() && !_all._sending) {
        int len = _all._chip.recvRaw(bytes, sz);
        if (len > 0) {
          _copied = false;
          if (_all.ear) _all.ear->heard(bytes, len, _all._chip.getLastSNR());
          if (_all._guest_on) _all.guest.hear(bytes, len, _all._chip.getLastSNR(), _all._chip.getLastRSSI());
          return len;
        }
      }
      return _count > 0 ? pickUp(bytes, sz) : 0;
    }

    uint32_t getEstAirtimeFor(int len_bytes) override { return _all._chip.getEstAirtimeFor(len_bytes); }
    float packetScore(float snr, int packet_len) override { return _all._chip.packetScore(snr, packet_len); }

    bool startSendRaw(const uint8_t* bytes, int len) override {
      if (len > MAX_TRANS_UNIT) return false;
      if (_all._guest_on && _all.home && _all.home->staysHome(bytes, len, isHost())) {
        _at_home = (isHost() ? _all.guest : _all.host).hear(bytes, len, 12, -30);
        return _at_home;
      }
      memcpy(_held, bytes, len);
      _held_len = len;
      // Otherwise it goes out as soon as the other one is done
      return otherSends() || _all.start(*this);
    }

    bool isSendComplete() override { return _at_home || (_all._sending == this && _all.isDone()); }

    // Also called when it took too long. If the host was still waiting for its
    // turn, the guest is stuck and has to stop. Never the other way round.
    void onSendFinished() override {
      if (_at_home) {
        _at_home = false;
        return;
      }
      bool waited = _held_len > 0 && otherSends();
      _held_len = 0;
      if (_all._sending == this || (waited && isHost())) _all.finish(*_all._sending);
    }

    // Looking after the chip is the host's business
    void loop() override {
      if (!isHost()) return;
      _all._chip.loop();
      // Switched off in the middle of sending: let it finish
      Port& guest = _all.guest;
      if (!_all._guest_on && _all._sending == &guest && _all.isDone()) guest.onSendFinished();
    }
    void triggerNoiseFloorCalibrate(int threshold) override { if (isHost() && !_all._sending) _all._chip.triggerNoiseFloorCalibrate(threshold); }
    void setCADEnabled(bool enable) override { if (isHost() && !_all._sending) _all._chip.setCADEnabled(enable); }
    void resetAGC() override { if (isHost() && !_all._sending) _all._chip.resetAGC(); }

    int getNoiseFloor() const override { return _all._chip.getNoiseFloor(); }
    bool isInRecvMode() const override { return otherSends() || _all._chip.isInRecvMode(); }
    bool isReceiving() override { return otherSends() || _all._chip.isReceiving(); }
    float getLastRSSI() const override { return _copied ? _rssi : _all._chip.getLastRSSI(); }
    float getLastSNR() const override { return _copied ? _snr : _all._chip.getLastSNR(); }
  };

private:
  mesh::Radio& _chip;
  Port* _sending = nullptr;
  uint8_t _sent_len = 0;
  bool _guest_on = false, _host_hears, _done = false;

  // Real chips say this only once
  bool isDone() { return _done = _done || _chip.isSendComplete(); }

  bool start(Port& p) {
    if (!_chip.startSendRaw(p._held, p._held_len)) return false;
    _sending = &p;
    _done = false;
    _sent_len = p._held_len;
    return true;
  }

  void finish(Port& p) {
    Port& other = &p == &host ? guest : host;
    bool sent = isDone();
    _chip.onSendFinished();
    _sending = nullptr;
    p._held_len = 0;
    // As loud as it gets: they are the same radio. What a repeater passes on, the guest has
    // heard before
    if (sent && _host_hears && (&other == &host || _guest_on)) other.hear(p._held, _sent_len, 12, -30);
    if (other._held_len > 0) start(other);
  }

public:
  Port host, guest;

  /**
   * \param host_hears  whether the two should hear each other. Right for a
   *    companion. A repeater would only repeat it, from the same antenna.
  */
  SharedRadio(mesh::Radio& chip, bool host_hears) : _chip(chip), _host_hears(host_hears), host(*this), guest(*this) { }

  /** \brief  While the guest is off, the host has the chip to itself. */
  void setGuestOn(bool on) {
    _guest_on = on;
    guest._count = 0;
    if (_sending != &guest) guest._held_len = 0;
  }
  bool isGuestOn() const { return _guest_on; }

  /** \brief  Only the host hears this. */
  void tellHost(const uint8_t* raw, int len) { host.hear(raw, len, 12, -30); }
};
