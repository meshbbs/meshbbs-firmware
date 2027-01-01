#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifndef HOURS_KEPT
  #define HOURS_KEPT  720    // 30 days, 38 bytes of memory each
#endif

/** \brief  Where HourStats keeps some of its hours without power: a few small files. */
class HourFiles {
public:
  static const int COUNT = 4;
  virtual bool openToRead(int file) = 0;
  virtual size_t read(uint8_t* to, size_t len) = 0;
  /** \param add  goes on after what is in it. Otherwise that stays until close() puts the new one in its place */
  virtual bool openToWrite(int file, bool add) = 0;
  virtual bool write(const uint8_t* from, size_t len) = 0;
  /** \returns  whether all of it is there. If not, the file still has what was in it before, and maybe more */
  virtual bool close() = 0;
  /** \returns  true if it isn't there any more, or never was */
  virtual bool remove(int file) = 0;
};

/**
 * \brief  What a node did in each hour: numbers only, no names, keys or texts.
 *
 *   An admin's app fetches the hours and deletes them after that. See variants/meshbbs/HOURS.md.
 *   All hours are in memory. The files get the new ones twice a day and before a restart by command,
 *   not more often, because each time wears out the flash. Each file has the hours of three days. So after a restart
 *   the last 9 to 12 days are still there.
 */
class HourStats {
public:
  static const uint32_t FIRST_HOUR = 490896;        // 2026-01-01 00:00 UTC, in hours since 1970
  static const uint32_t TICK = 20 * 1000;
  static const uint32_t SAVE_EVERY = 12 * 60 * 60 * 1000;
  static const uint32_t TRY_AGAIN = 60 * 60 * 1000;
  static const uint32_t SMALL_STEP = 120;           // seconds
  static const uint32_t SURE = 60 * 1000;
  static const int PER_FILE = 72;
  static const int8_t NO_TEMP = -128;

  /** \brief  As it is sent and saved, lowest byte first. New fields only at the end. */
  struct __attribute__((packed)) Record {
    uint16_t hour;                                  // since FIRST_HOUR
    uint8_t  minutes, restarts;
    uint16_t batt_min, batt_max;                    // mV
    int8_t   temp_min, temp_max;                    // degrees C, of the chip
    uint8_t  noise;                                 // 95 is -95 dBm, 0 is unknown
    uint16_t air_sent, air_heard;                   // seconds
    uint16_t recv_flood, recv_direct, sent_flood, sent_direct, errors, duplicates;
    uint8_t  neighbours, repeaters, clients;
    uint16_t adverts, channel, direct, posts;
  };
  static_assert(sizeof(Record) == 38, "apps rely on it");
  static_assert(HOURS_KEPT >= HourFiles::COUNT * PER_FILE, "all that is in the files has to fit");

  /** \brief  Since the start, or since somebody set them back to 0. */
  struct Totals {
    uint32_t sent_ms, heard_ms;
    uint32_t recv_flood, recv_direct, sent_flood, sent_direct, errors, duplicates, posts;
  };

  enum Kind : uint8_t { OTHER, ADVERT, CHANNEL, DIRECT };
  enum Node : uint8_t { NOBODY, REPEATER, CLIENT };

private:
  struct Heard { uint32_t key; uint16_t at; uint8_t who; };
  static const int MOST_HEARD = 200;
  static const uint16_t A_DAY = 24 * 60;   // minutes
  static const int32_t NONE = -1;
  static const int MOST_WRITTEN = PER_FILE + 24;   // records in a file

  HourFiles* _files = nullptr;
  Record _all[HOURS_KEPT];          // the oldest first, each hour once
  int _count = 0;

  Record _now;                      // the hour that is still running
  bool _running = false;            // the clock was right at least once
  bool _erased = false;
  int64_t _start = 0;               // when this node was started, as the clock says
  bool _jumps = false;              // it says something else now
  int64_t _jump = 0;                // this
  uint64_t _jumped = 0;             // since then
  uint32_t _ran = 0, _sent_ms = 0, _heard_ms = 0, _noise_sum = 0, _noise_count = 0;
  // Since the last tick. That decides for everything to which hour it belongs, or to none
  struct New {
    uint32_t adverts, channel, direct;
    uint32_t neighbours[8];         // one bit for each first byte of a key
  } _new;
  uint32_t _neighbours[8];
  Heard _heard[MOST_HEARD];
  static const int MOST_SEEN = 160; // as SimpleMeshTables
  uint32_t _seen[MOST_SEEN];        // the last packets
  uint8_t _next_seen = 0;
  Totals _last;
  uint64_t _looked = 0, _ticked = 0, _save_next = SAVE_EVERY;

  int32_t _window[HourFiles::COUNT];  // which three days are in this file
  bool _dirty[HourFiles::COUNT];      // it has hours that aren't here any more
  bool _behind[HourFiles::COUNT];     // some hours may be missing. All of them again when it's its turn
  int _written[HourFiles::COUNT];     // records in it, also those that are there twice
  bool _unsaved = false;              // something happened since they were written
  int32_t _saved = NONE;              // all up to this hour are in the files
  // The last hour that was deleted. The files get this as a record of its own, so that they don't
  // have to be written again because of it
  int32_t _forgotten = NONE;
  bool _tell = false;                 // they don't have it yet

  static Record forgotten(uint16_t hour) {
    Record r;
    memset(&r, 0, sizeof(r));         // nothing else, so that rubbish or empty flash can't pass for it
    r.hour = hour;
    r.minutes = 0xFF;
    return r;
  }

  static uint32_t sum(uint32_t a, uint32_t b, uint32_t most = 0xFFFF) { return b > most - a ? most : a + b; }
  static uint8_t larger(uint8_t a, uint8_t b) { return a > b ? a : b; }
  static uint32_t since(uint32_t was, uint32_t is) { return is < was ? is : is - was; }
  // On nRF52, millis() starts again after 4194304000. Whoever measures a packet with that just then gets
  // 28 hours too many
  static uint32_t airtime(uint32_t was, uint32_t is) {
    const uint32_t TOO_MANY = 0 - 4194304000UL;
    uint32_t ms = since(was, is);
    return ms >= TOO_MANY ? ms - TOO_MANY : ms;
  }

  void startHour() {
    memset(&_now, 0, sizeof(_now));
    _now.temp_min = _now.temp_max = NO_TEMP;
    _ran = _sent_ms = _heard_ms = _noise_sum = _noise_count = 0;
    memset(_neighbours, 0, sizeof(_neighbours));
  }

  static void addTemp(Record& r, int8_t low, int8_t high) {
    if (low == NO_TEMP) return;
    if (r.temp_min == NO_TEMP || low < r.temp_min) r.temp_min = low;
    if (r.temp_max == NO_TEMP || high > r.temp_max) r.temp_max = high;
  }
  static void addBattery(Record& r, uint16_t low, uint16_t high) {
    if (low == 0) return;
    if (r.batt_min == 0 || low < r.batt_min) r.batt_min = low;
    if (high > r.batt_max) r.batt_max = high;
  }

  /** \returns  the running hour as it is now */
  Record current() const {
    Record r = _now;
    uint32_t minutes = (_ran + 30000) / 60000;
    r.minutes = minutes > 60 ? 60 : minutes;
    r.noise = _noise_count ? (_noise_sum + _noise_count / 2) / _noise_count : 0;
    r.air_sent = sum(r.air_sent, (_sent_ms + 500) / 1000);
    r.air_heard = sum(r.air_heard, (_heard_ms + 500) / 1000);
    for (int i = 0; i < 256; i++) r.neighbours += r.neighbours < 255 && (_neighbours[i / 32] >> (i % 32) & 1);
    return r;
  }

  /** \brief  Those who didn't send an advert for 24 hours. In time, because the minutes start again after 45 days. */
  void forgetHeard(uint64_t up_ms) {
    uint16_t at = up_ms / 60000;
    for (int i = 0; i < MOST_HEARD; i++) {
      if ((uint16_t)(at - _heard[i].at) >= A_DAY) _heard[i].who = NOBODY;
    }
  }

  void countHeard() {
    _now.repeaters = _now.clients = 0;
    for (int i = 0; i < MOST_HEARD; i++) {
      if (_heard[i].who == REPEATER) _now.repeaters++;
      if (_heard[i].who == CLIENT) _now.clients++;
    }
  }

  /** \brief  The same hour twice, because of a restart or a clock that was set back. */
  static void merge(Record& r, const Record& b) {
    uint32_t minutes = r.minutes + b.minutes;
    if (r.noise == 0 || b.noise == 0) {
      r.noise += b.noise;
    } else if (minutes > 0) {
      r.noise = (r.noise * r.minutes + b.noise * b.minutes + minutes / 2) / minutes;
    }
    r.minutes = minutes > 60 ? 60 : minutes;
    r.restarts = sum(r.restarts, b.restarts, 0xFF);
    addBattery(r, b.batt_min, b.batt_max);
    addTemp(r, b.temp_min, b.temp_max);
    r.air_sent = sum(r.air_sent, b.air_sent);
    r.air_heard = sum(r.air_heard, b.air_heard);
    r.recv_flood = sum(r.recv_flood, b.recv_flood);
    r.recv_direct = sum(r.recv_direct, b.recv_direct);
    r.sent_flood = sum(r.sent_flood, b.sent_flood);
    r.sent_direct = sum(r.sent_direct, b.sent_direct);
    r.errors = sum(r.errors, b.errors);
    r.duplicates = sum(r.duplicates, b.duplicates);
    r.neighbours = larger(r.neighbours, b.neighbours);
    r.repeaters = larger(r.repeaters, b.repeaters);
    r.clients = larger(r.clients, b.clients);
    if (r.clients > MOST_HEARD - r.repeaters) r.clients = MOST_HEARD - r.repeaters;
    r.adverts = sum(r.adverts, b.adverts);
    r.channel = sum(r.channel, b.channel);
    r.direct = sum(r.direct, b.direct);
    r.posts = sum(r.posts, b.posts);
  }

  /** \brief  What came since the last time belongs to the running hour. */
  void add(const Totals& total) {
    _sent_ms += airtime(_last.sent_ms, total.sent_ms);
    _heard_ms += since(_last.heard_ms, total.heard_ms);
    _now.recv_flood = sum(_now.recv_flood, since(_last.recv_flood, total.recv_flood));
    _now.recv_direct = sum(_now.recv_direct, since(_last.recv_direct, total.recv_direct));
    _now.sent_flood = sum(_now.sent_flood, since(_last.sent_flood, total.sent_flood));
    _now.sent_direct = sum(_now.sent_direct, since(_last.sent_direct, total.sent_direct));
    _now.errors = sum(_now.errors, since(_last.errors, total.errors));
    _now.duplicates = sum(_now.duplicates, since(_last.duplicates, total.duplicates));
    _now.posts = sum(_now.posts, since(_last.posts, total.posts));
    _last = total;
  }

  static bool isFar(int64_t a, int64_t b) { return a > b + SMALL_STEP || b > a + SMALL_STEP; }

  void drop(int first, int n) {
    _count -= n;
    memmove(&_all[first], &_all[first + n], (_count - first) * sizeof(Record));
  }

  /** \brief  From a file. If an hour is there twice, the later one has all of it. */
  void put(const Record& r) {
    int at = _count;
    while (at > 0 && _all[at - 1].hour > r.hour) at--;
    if (at > 0 && _all[at - 1].hour == r.hour) {
      _all[at - 1] = r;
      return;
    }
    if (_count == HOURS_KEPT) {   // so it isn't from a file, but the newest one
      drop(0, 1);
      at--;
    }
    memmove(&_all[at + 1], &_all[at], (_count - at) * sizeof(Record));
    _all[at] = r;
    _count++;
  }

  void closeHour() {
    Record r = current();
    if (_count > 0 && _all[_count - 1].hour == r.hour) merge(r, _all[_count - 1]);
    put(r);
    if (_saved >= r.hour) _saved = r.hour - 1;   // it changed since then
  }

  /** \returns  how many hours are over, so nothing is added to them any more */
  int finished() const {
    int n = _count;
    // Without the time, the last one might be the one that is still running
    if (!_running) return n > 0 ? n - 1 : 0;
    while (n > 0 && _all[n - 1].hour >= _now.hour) n--;
    return n;
  }

  /** \brief  The files from this hour on have something wrong. */
  void markFiles(int32_t from) {
    for (int i = 0; i < HourFiles::COUNT; i++) {
      if (_window[i] >= from / PER_FILE) _dirty[i] = true;
    }
    _tell = true;   // that might have been in one of them
  }

  void load() {
    for (int i = 0; i < HourFiles::COUNT; i++) {
      if (!_files->openToRead(i)) continue;
      uint8_t head[2];
      Record r;
      if (_files->read(head, 2) == 2 && head[0] == 'H' && head[1] == sizeof(r)) {
        size_t len;
        while ((len = _files->read((uint8_t*)&r, sizeof(r))) == sizeof(r)) {
          _written[i]++;
          int32_t window = r.hour / PER_FILE;
          Record gone = forgotten(r.hour);
          if (memcmp(&r, &gone, sizeof(r)) == 0) {
            if (r.hour > _forgotten) _forgotten = r.hour;
            continue;
          }
          if (r.minutes > 60 || (_window[i] != NONE && _window[i] != window)) continue;   // rubbish
          _window[i] = window;
          put(r);
        }
        if (len > 0) _dirty[i] = true;
      }
      _files->close();
    }
    if (_count > 0) _saved = _all[_count - 1].hour;
    int n = 0;
    while (n < _count && _all[n].hour <= _forgotten) n++;
    drop(0, n);
  }

public:
  HourStats() {
    memset(_all, 0, sizeof(_all));
    memset(_heard, 0, sizeof(_heard));
    memset(_seen, 0, sizeof(_seen));
    memset(&_last, 0, sizeof(_last));
    memset(&_new, 0, sizeof(_new));
    for (int i = 0; i < HourFiles::COUNT; i++) {
      _window[i] = NONE;
      _dirty[i] = _behind[i] = false;
      _written[i] = 0;
    }
    startHour();
  }

  void begin(HourFiles* files) {
    _files = files;
    load();
  }

  /** \brief  Somebody erased all files, so nothing is known any more. */
  void erased() {
    _count = 0;
    _running = _tell = _unsaved = false;
    _erased = true;
    memset(_heard, 0, sizeof(_heard));
    memset(_seen, 0, sizeof(_seen));
    _saved = _forgotten = NONE;
    for (int i = 0; i < HourFiles::COUNT; i++) {
      _window[i] = NONE;
      _dirty[i] = _behind[i] = false;
      _written[i] = 0;
    }
  }

  /** \brief  A packet that this node sent. If others repeat it, it isn't a new one. */
  void sent(uint32_t hash) {
    for (int i = 0; i < MOST_SEEN; i++) {
      if (_seen[i] != hash) continue;
      if ((_next_seen + MOST_SEEN - 1 - i) % MOST_SEEN < MOST_SEEN / 2) return;   // 0 is the newest one
      _seen[i] = 0;   // the others will repeat it now, so it must not be forgotten soon
    }
    isNew(hash);
  }

  /** \param hash  of the packet, the same for all repeaters */
  void received(uint32_t hash, Kind kind) {
    if (!isNew(hash)) return;
    if (kind == ADVERT) _new.adverts++;
    if (kind == CHANNEL) _new.channel++;
    if (kind == DIRECT) _new.direct++;
  }

  bool isNew(uint32_t hash) {
    for (int i = 0; i < MOST_SEEN; i++) {
      if (_seen[i] == hash) return false;
    }
    _seen[_next_seen] = hash;
    _next_seen = (_next_seen + 1) % MOST_SEEN;
    return true;
  }

  /** \brief  A repeater that this node hears without another one in between.
   *  \param first  first byte of its key. Those with the same one count once. */
  void heardDirectly(uint8_t first) { _new.neighbours[first / 32] |= 1UL << (first % 32); }

  /** \param key  the beginning of its public key */
  void heardAdvert(uint32_t key, Node who, uint64_t up_ms) {
    uint16_t at = up_ms / 60000;
    int place = 0;
    uint32_t oldest = 0;
    for (int i = 0; i < MOST_HEARD; i++) {
      uint32_t age = _heard[i].who == NOBODY ? 0x10000 : (uint16_t)(at - _heard[i].at);
      if (_heard[i].who != NOBODY && _heard[i].key == key) {
        place = i;
        break;
      }
      if (age > oldest) {
        oldest = age;
        place = i;
      }
    }
    _heard[place].key = key;
    _heard[place].at = at;
    _heard[place].who = who;
  }

  /** \brief  Somebody set the counters back. */
  void startFrom(const Totals& before, const Totals& after) {
    add(before);
    _last = after;
  }

  bool isDue(uint64_t up_ms) const { return up_ms - _looked >= TICK; }

  /**
   * \param clock  UNIX time
   * \param is_right  whether that can be right
   * \param up_ms  since the start, never starts again
   * \param batt  mV, or 0
   * \param temp  degrees C, or NO_TEMP
   * \param noise  dBm, or 0
  */
  void tick(uint32_t clock, bool is_right, uint64_t up_ms, const Totals& total, uint16_t batt, int temp, int noise) {
    _looked = up_ms;
    forgetHeard(up_ms);
    uint32_t hour = clock / 3600 - FIRST_HOUR;   // wraps before that, so it's too large as well
    is_right = is_right && hour < 0xFFFF;
    // After a small step back, the new hour goes on
    if (_running && hour < _now.hour && clock + SMALL_STEP >= (_now.hour + FIRST_HOUR) * 3600) hour = _now.hour;
    int over = 0;   // hours that would be from the future
    while (over < _count && _all[_count - 1 - over].hour > hour) over++;
    // One wrong look at the clock would delete hours, or end this one too early. So if it doesn't fit to
    // the time that passed, it has to stay like that. What comes meanwhile is counted after that
    int64_t start = (int64_t)clock - (int64_t)(up_ms / 1000);
    if (is_right && (over > 0 || (_running && isFar(start, _start)))) {
      if (!_jumps || isFar(start, _jump)) {
        _jumps = true;
        _jump = start;
        _jumped = up_ms;
      }
      if (up_ms - _jumped < SURE) {
        saveInTime(up_ms);   // what came before that
        return;
      }
    }
    _jumps = false;

    uint32_t passed = up_ms - _ticked;
    New came = _new;
    memset(&_new, 0, sizeof(_new));
    _ticked = up_ms;
    if (_erased) {   // what came since the last tick was before that, or a part of it
      _erased = false;
      _last = total;
      return;
    }
    if (!is_right) {
      _last = total;
      saveInTime(up_ms);   // what came before that
      return;
    }
    _unsaved = true;
    _start = start;
    if (!_running) {
      startHour();
      _running = true;
      _now.hour = hour;
      _now.restarts = 1;
    } else if (hour > _now.hour) {
      closeHour();
      startHour();
      _now.hour = hour;
    } else if (hour < _now.hour) {
      _now.hour = hour;   // it was wrong before
      markFiles(hour + 1);
    }
    if (over > 0) {
      // From the time when the clock was wrong, and it was restarted since then
      markFiles(_now.hour + 1);
      drop(_count - over, over);
    }
    if (_forgotten >= _now.hour) _forgotten = _now.hour - 1;   // its file has a later hour too, so that is marked

    _ran += passed;
    add(total);
    _now.adverts = sum(_now.adverts, came.adverts);
    _now.channel = sum(_now.channel, came.channel);
    _now.direct = sum(_now.direct, came.direct);
    for (int i = 0; i < 8; i++) _neighbours[i] |= came.neighbours[i];
    addBattery(_now, batt, batt);
    int8_t t = temp > 127 ? 127 : temp < NO_TEMP ? NO_TEMP : temp;
    addTemp(_now, t, t);
    if (noise < 0) {
      _noise_sum += noise < -255 ? 255 : -noise;
      _noise_count++;
    }

    countHeard();

    saveInTime(up_ms);
  }

  void tryAgain(uint64_t up_ms) {
    _save_next = up_ms + TRY_AGAIN;
    _unsaved = true;
  }

  void saveInTime(uint64_t up_ms) {
    if (_unsaved && up_ms >= _save_next) save(up_ms);
  }

  /** \brief  Also the running hour, as it is now. If it goes on, it is there twice, and the later one counts. */
  void save(uint64_t up_ms) {
    if (!_files) return;
    _save_next = up_ms + SAVE_EVERY;
    _unsaved = false;
    bool extra = _running;
    Record last = current();
    if (extra && _count > 0 && _all[_count - 1].hour == last.hour) merge(last, _all[_count - 1]);
    int32_t newest = extra ? last.hour / PER_FILE : _count > 0 ? _all[_count - 1].hour / PER_FILE : NONE;

    for (int i = 0; i < HourFiles::COUNT; i++) {
      // The newest three days that belong into this file
      int32_t window = newest == NONE ? NONE : newest - (newest - i + HourFiles::COUNT) % HourFiles::COUNT;
      // The running hour is there once more after each time
      bool all = _dirty[i] || _behind[i] || _window[i] != window || _written[i] >= MOST_WRITTEN;
      int from = 0;
      while (from < _count && (_all[from].hour / PER_FILE < window || (!all && _all[from].hour <= _saved))) from++;
      int to = from;
      while (to < _count && _all[to].hour / PER_FILE == window) to++;
      bool with_last = extra && last.hour / PER_FILE == window;
      bool tells = _tell && _forgotten != NONE && window == newest;
      if (from == to && !with_last && !tells) {
        if (_dirty[i] || _window[i] != window) _behind[i] = true;   // maybe the clock is ahead now
        _dirty[i] = _dirty[i] && !_files->remove(i);
        if (_dirty[i]) tryAgain(up_ms);
        continue;
      }
      bool ok = _files->openToWrite(i, !all);
      if (ok) {
        const uint8_t head[2] = { 'H', sizeof(Record) };
        if (all) ok = _files->write(head, 2);
        if ((all && _forgotten != NONE || tells) && ok) {
          Record gone = forgotten(_forgotten);
          ok = _files->write((const uint8_t*)&gone, sizeof(gone));
        }
        for (int j = from; j < to && ok; j++) ok = _files->write((const uint8_t*)&_all[j], sizeof(Record));
        if (with_last && ok) ok = _files->write((const uint8_t*)&last, sizeof(Record));
        ok = _files->close() && ok;
      }
      _written[i] = (all ? 0 : _written[i]) + tells + (to - from) + with_last;
      _window[i] = window;
      _dirty[i] = !ok;   // the next time all of it again
      _behind[i] = false;
      if (!ok) tryAgain(up_ms);
    }
    if (_count > 0) _saved = _all[_count - 1].hour;
    _tell = false;
  }

  /** \returns  length of the answer: number of the question, size of a record, how many follow, records */
  size_t get(uint16_t from, uint8_t* to, size_t most) const {
    int end = finished(), first = 0;
    while (first < end && _all[first].hour < from) first++;
    int n = (most - 4) / sizeof(Record);
    if (n > end - first) n = end - first;
    uint16_t follow = end - first - n;
    to[0] = 32;
    to[1] = sizeof(Record);
    to[2] = follow & 0xFF;
    to[3] = follow >> 8;
    memcpy(&to[4], &_all[first], n * sizeof(Record));
    return 4 + n * sizeof(Record);
  }

  /** \brief  Deletes the hours that are here up to this one. Those that come later stay, whatever the number was.
   *  \returns  how many are left */
  uint16_t forget(uint16_t up_to) {
    int end = finished(), n = 0;
    while (n < end && _all[n].hour <= up_to) n++;
    if (n > 0) {
      _forgotten = _all[n - 1].hour;
      _tell = _unsaved = true;
      drop(0, n);
    }
    return end - n;
  }
};
