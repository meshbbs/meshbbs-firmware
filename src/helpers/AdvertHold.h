#pragma once

#include <stdint.h>

/**
 * \brief  Decides when a node sends an advert, and holds back those that others would ignore.
 *
 *   Many boards forget the time at a reset or without power, and get it back from GPS or from
 *   somebody who sends 'clock sync'. Other nodes ignore an advert that isn't newer than the last one
 *   they have (see BaseChatMesh::onAdvertRecv), so one with such a time costs airtime for nothing.
 *
 *   A node without GPS might never get the time. So after LONGEST it announces itself nevertheless,
 *   for those who don't know it yet, and once more as soon as somebody sets the clock.
 *
 *   Some clocks show a time far in the future instead. With that no advert goes out by itself:
 *   others would ignore all those that come after it.
 *
 *   And if one that was right jumps, it has to stay like that for a minute first. A manual advert always
 *   goes out.
 *
 *   Two adverts in the same second are the same packet, also if only one of them is a flood (see
 *   Packet::calculatePacketHash). Others would drop the second one, so it waits for the next second.
 */
class AdvertHold {
public:
  enum Kind : uint8_t { NOTHING, LOCAL, FLOOD };

  static const uint32_t LONGEST = 10 * 60 * 1000;
  static const uint32_t SURE = 60 * 1000;
  static const uint32_t TEN_YEARS = 10UL * 365 * 86400;   // as GpsGuard

private:
  uint32_t _earliest = 0, _start = 0, _delay = 0;
  uint32_t _last_clock = 0, _last_ms = 0;
  bool _any = false;       // these two are valid
  bool _known = false;     // the clock is right, as far as anybody can tell
  bool _ahead = false;     // it shows a time far in the future
  uint32_t _began = 0;     // when this node was started, as the clock said when it was right
  uint32_t _jump = 0;      // what it says now instead
  uint32_t _jumped = 0;    // since then
  bool _any_right = false, _jumps = false;
  bool _over = false;      // LONGEST is over
  bool _ready = false;     // the delay is over
  bool _pending = false;   // there is an advert to come
  bool _sent = false;      // it was sent with the wrong time
  bool _local = false, _flood = false;   // these timers are over. Kept, because after 25 days a timer
                                         // that is over looks like one that isn't
  Kind _asked = NOTHING;

  static bool isFar(uint32_t a, uint32_t b) { return a - b + 120 > 240; }

  // One that was right is months ahead for a moment. Others would ignore all adverts after that one until
  // then, so it has to stay like that for a while
  void checkJump(uint32_t began, uint32_t now_ms) {
    if (_any_right && isFar(began, _began)) {
      if (!_jumps || isFar(began, _jump)) {
        _jumps = true;
        _jump = began;
        _jumped = now_ms;
      }
      if (now_ms - _jumped < SURE) return;
    }
    _began = began;
    _any_right = true;
    _jumps = false;
  }

public:
  /** \param earliest  no clock that is right can show an earlier time, e.g. when the firmware was built
   *  \param now_ms  here and below: starts again after 2^32 and not before, so not millis() on nRF52 */
  void begin(uint32_t earliest, uint32_t now_ms) {
    _earliest = earliest;
    _start = now_ms;
  }

  /** \brief  One advert to announce this node, not before 'delay_ms' after begin(). */
  void announce(uint32_t delay_ms) { _delay = delay_ms; _pending = true; }

  /** \brief  Somebody wants one now, whatever the clock shows. A flood is heard nearby as well. */
  void ask(Kind kind) { if (kind > _asked) _asked = kind; }
  bool isAsked() const { return _asked != NOTHING; }

  /** \brief  The timer for this kind starts again, or was switched off. */
  void restarted(Kind kind) { (kind == FLOOD ? _flood : _local) = false; }

  /** \returns  whether that can be the time, as far as anybody can tell */
  bool isRight(uint32_t clock) const { return clock >= _earliest && clock <= _earliest + TEN_YEARS; }

  /** \returns  true as long as no advert should be sent by itself */
  bool isHolding() const { return _jumps || (!_known && (!_over || _ahead)); }

  /**
   * \param clock  UNIX time, as far as this node knows
   * \param local_due, flood_due  whether these timers are over
   * \returns  what to send now. Call sent() when that worked, otherwise it is the same next time.
  */
  Kind next(uint32_t clock, uint32_t now_ms, bool local_due, bool flood_due) {
    uint32_t passed = now_ms - _start;
    _ahead = clock > _earliest + TEN_YEARS;   // each time, because GPS can also get it wrong later
    _known = isRight(clock);
    if (_known) checkJump(clock - now_ms / 1000, now_ms);
    else _jumps = false;
    // One that is wrong doesn't get right by going on, only if somebody sets it
    if (clock < _earliest && clock + 120 > _earliest) _earliest = clock + 120;
    _over = _over || passed >= LONGEST;   // for good, although the milliseconds start again some day
    _ready = _ready || passed >= _delay;
    _local = _local || local_due;
    _flood = _flood || flood_due;

    // The second check is for a clock that stands still
    if (_any && clock == _last_clock && now_ms - _last_ms < 2000) return NOTHING;
    if (isAsked()) return _asked;
    if (isHolding()) return NOTHING;
    if (_flood) return FLOOD;
    bool announces = _pending && _ready && (_known || !_sent);
    return announces || _local ? LOCAL : NOTHING;
  }

  /** \param clock  the time in the advert */
  void sent(uint32_t clock, uint32_t now_ms) {
    _any = true;
    _last_clock = clock;
    _last_ms = now_ms;
    _asked = NOTHING;
    _sent = true;
    if (_known) _pending = false;   // otherwise once more with the right time
  }
};
