// The bulletin board as a node of its own, next to MeshCore's.
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// To the apps this is a room server: people log in, write to it, and whoever
// knows the admin password manages it. The board itself is the Rust library
// from MeshBBS. It speaks the language of companion apps, so this translates.
#pragma once

#include <Mesh.h>
#include <helpers/AdvertDataHelpers.h>
#include <helpers/ReplyEchoGuard.h>
#include "BbsRandom.h"
#include "BbsTime.h"
#include "SharedRadio.h"
#include "../../../examples/simple_repeater/RateLimiter.h"
#include <helpers/TransportKeyStore.h>
#include <helpers/TxtDataHelpers.h>
#include <helpers/UTF8Helpers.h>
#include <ctype.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

extern "C" {
uint8_t* bbs_input();
const uint8_t* bbs_output();
uint32_t bbs_receive(uint32_t len, uint64_t ms, uint32_t unix_time);
#ifndef BBS_TICK_DECLARED
uint32_t bbs_tick(uint64_t ms, uint32_t unix_time, uint32_t quiet);
#endif
/// How long the board can be left alone after that, in milliseconds.
uint32_t bbs_wait();
/// Somebody logged in: 1 as the owner, 2 as a user, 0 as a guest. Has to come
/// before what they write. The board then sends members what they missed.
void bbs_login(const uint8_t* key, uint32_t role);
void bbs_wrong(const uint8_t* key, uint32_t late);
/// Their app still has the room open, so new posts keep coming.
void bbs_stay(const uint8_t* key);
/// The owner's own words for newcomers are in the input.
void bbs_greet(uint32_t len);
/// Who has an account: 1 for a guest, 2 for a user, 0 for nobody. Writes the key,
/// of which bbs_account_of() needs the first 6 bytes at least.
uint32_t bbs_accounts();
uint32_t bbs_account(uint32_t i, uint8_t* key);
uint32_t bbs_account_of(uint8_t* key, uint32_t len);
/// When they last wrote something, by their own clock, or 0.
/// An app asks for messages, see meshbbs-nano's docs/SYNC.md. The question is in
/// bbs_input(), the answer in bbs_output(). Returns its length, or 0 for none.
uint32_t bbs_ask(const uint8_t* key, uint32_t len, uint32_t sent, uint32_t most, uint64_t ms, uint32_t unix_time);
/// The log of the channel that everybody has: whether there is one, start or stop it, and
/// what was heard there, with its date first, in bbs_input().
uint32_t bbs_logs();
uint32_t bbs_set_log(uint32_t on);
uint32_t bbs_channel(uint32_t n);
uint32_t bbs_set_channel(uint32_t len, uint32_t what);
uint32_t bbs_heard(uint32_t room, uint32_t len, uint64_t ms, uint32_t unix_time);
/// Private messages between two people here, which this radio overhears and can't open.
uint32_t bbs_between(uint32_t to, uint32_t from);
uint32_t bbs_overheard(uint32_t len, uint32_t what, uint64_t ms, uint32_t unix_time);
uint32_t bbs_locked(uint32_t id);
/// Random bytes in bbs_input(), for the codes that link another radio to an account.
void bbs_mix(uint32_t len);
uint32_t bbs_last_sent(const uint8_t* key);
/// None of these dates is later than now after this.
void bbs_forgive(uint32_t now);
}

#ifdef FIRMWARE_VERSION   // our build script sets it
  #define BBS_VERSION  FIRMWARE_VERSION
#else
  #define BBS_VERSION  "MeshBBS"
#endif
#ifndef BBS_OVERHEARD
  #ifdef BBS_FILES          // a phone's radio has less memory, and isn't on a mast
    #define BBS_OVERHEARD  8
  #else
    #define BBS_OVERHEARD  12 // private messages between others that wait for a receipt
  #endif
#endif
#ifndef BBS_PEOPLE
  #define BBS_PEOPLE  24    // logged in at the same time
#endif
#define BBS_STRANGERS  4    // of these, for people without an account

struct BbsPrefs {
  char name[32];
  char password[16];        // empty: nobody can log in as admin
  char guest_password[16];  // empty: everybody may log in
  // How long changes may wait to be saved, where that matters, and how long once
  // the battery is below so many millivolts
  uint8_t save_minutes, low_save_minutes;
  uint16_t low_battery;
  char user_password[16];   // empty: nobody becomes a user by logging in
  uint32_t managed;         // the date on the last command from the admin page
};

class BbsMesh : public mesh::Mesh, public SharedRadio::Home {
  static const uint8_t NO_PATH = 0xFF, FRAME = 176, FRAMES = 6;
  static const uint8_t LOGIN_OK = 0, GET_STATUS = 1, KEEP_ALIVE = 2, GET_OWNER = 7;   // see simple_room_server, simple_repeater
  // An app asks the board: see meshbbs-nano's docs/SYNC.md. More than that doesn't fit in
  // the frame from the other radio to its phone
  static const uint8_t ASK_BOARD = 0x42, ANSWER = 156, ANSWER_BY_FLOOD = 96;
  // In _news, not from the radio: something was said on a channel. Then follows its room
  static const uint8_t ON_CHANNEL = 0xFE;
  static const uint8_t CHANNELS = 5;
  static const uint8_t MEMBER = 2, ADMIN = 3;                          // see ClientACL.h
  static const uint32_t REPLY_DELAY = 300, ACK_DELAY = 200;

  struct Person {
    mesh::Identity id;
    uint8_t secret[PUB_KEY_SIZE];   // see secretOf()
    bool has_secret;
    bool user;      // knew the password for users
    uint8_t asked;  // questions in this minute
    uint8_t wrong;  // passwords in this hour
    uint8_t role, path_len, path[MAX_PATH_SIZE], hash_size;
    bool changed;   // the board doesn't know yet
    bool there;     // still has the room open, which the board doesn't know yet
    bool scoped;    // reach them within this region only
    uint8_t hint;   // 1: tell them that the password was wrong, 2: that there were too many
    uint32_t hinted;   // for which word they were told that
    TransportKey scope;
    uint32_t last_message, last_request, managed, used, minute, hour;
  } _people[BBS_PEOPLE];
  uint8_t _count = 0, _matches[BBS_PEOPLE];
  uint32_t _uses = 0;

  // Everybody can make as many keys as they like, and each login takes time and
  // an answer. As often as MeshCore's repeater, and then the same for everybody
  RateLimiter _strangers{4, 180}, _logins{20, 60};
  mesh::MeshTables& _seen;

  ReplyEchoGuard _echo;
  uint64_t _ms = 0;
  uint32_t _last_ms = 0, _ticked = 0, _rest = 0, _posts = 0, _replies = 0;
  // What the board is waiting for: receipts of its latest message
  uint32_t _acks[4] = {};
  uint8_t _next_ack = 0;
  // Receipts for the phone of this very radio
  uint32_t _home_acks[4] = {};
  uint8_t _next_home_ack = 0;
  // For the board, which is slower than the radio. Handled in loop(), where
  // there is still enough of the stack left.
  struct Frame { uint8_t len, data[FRAME]; } _msgs[FRAMES], _news[FRAMES];
  // Private messages from one person here to another. If the other radio doesn't confirm it,
  // the board keeps it and tries again later. It's locked, so nobody can read it here
  static const uint32_t WAIT_FOR_RECEIPT = 15000;
  static const uint8_t AS_IT_IS = 0x7F;   // see say()
  // How it came belongs to it, for a radio that nobody here knows a way to
  struct Overheard { uint8_t len, data[MAX_PACKET_PAYLOAD], header, path_len, path[MAX_PATH_SIZE]; bool confirmed; uint16_t codes[2]; uint32_t receipt, first; } _overheard[BBS_OVERHEARD] = {};
  // When there was a private message for anybody else, whose receipt this radio may hear too
  uint32_t _other = 0;
  // The one that this radio sent again, and what to tell the board when it's confirmed
  struct { uint8_t to, from; uint32_t receipts[4], token, when; } _again = {};
  // Receipts come over other ways too, and count once. But whoever gets the same packet again
  // much later confirms it with the same number
  struct { uint32_t number, when; } _heard_receipts[8] = {};
  uint8_t _next_receipt = 0;

  bool _knock = false;   // a message came that the board doesn't know about
  // What an app asked, for loop() too: the board needs 2 KB of stack for some answers, and
  // all of this radio's loop has 4. If another one comes before that, its app asks again
  struct {
    bool waiting, flood;
    uint8_t len, path_len, key[PUB_KEY_SIZE], path[MAX_PATH_SIZE], text[FRAME];
    uint32_t when;
  } _question = {};
  // The same for what admins want: start or stop the log, forgive wrong clocks
  int8_t _log_wanted = -1;
  struct { bool waiting; uint8_t what, len, text[16 + 16]; } _channel = {};   // for bbs_set_channel
  uint32_t _forgive = 0;
  uint8_t _msg_first = 0, _msg_count = 0, _news_first = 0, _news_count = 0;

  static bool push(Frame* q, uint8_t first, uint8_t& count, const Frame& f) {
    if (count == FRAMES) return false;
    q[(first + count++) % FRAMES] = f;
    return true;
  }

  // Nobody if part of a key fits more than one: better no answer than one to
  // the wrong person
  Person* find(const uint8_t* key, int len) {
    Person* found = nullptr;
    for (int i = 0; i < _count; i++) {
      if (memcmp(_people[i].id.pub_key, key, len) != 0) continue;
      if (found) return nullptr;
      found = &_people[i];
    }
    return found;
  }

  static uint32_t account(const mesh::Identity& id) {
    uint8_t key[PUB_KEY_SIZE];
    memcpy(key, id.pub_key, PUB_KEY_SIZE);
    return bbs_account_of(key, PUB_KEY_SIZE);
  }

  // Whoever was quiet the longest makes room. But strangers only for strangers, so
  // there are always a few places for them, and they never take one of the others.
  Person* add(const mesh::Identity& id) {
    Person* p = find(id.pub_key, PUB_KEY_SIZE);
    if (p) return p;
    uint8_t kinds[BBS_PEOPLE];
    int members = 0;
    for (int i = 0; i < _count; i++) members += (kinds[i] = account(_people[i].id)) > 0;
    bool full = account(id) > 0 && members >= BBS_PEOPLE - BBS_STRANGERS;
    if (!full && _count < BBS_PEOPLE) {
      p = &_people[_count++];
    } else {
      // Those of the right kind first, then guests before users, and admins last
      uint32_t best = 0xFFFFFFFF;
      for (int i = 0; i < _count; i++) {
        Person& o = _people[i];
        uint32_t rank = (o.role == ADMIN ? 3 : kinds[i]) + (full && kinds[i] == 0 ? 4 : 0);
        if (p && (rank > best || (rank == best && o.used >= p->used))) continue;
        p = &o;
        best = rank;
      }
    }
    memset((void*)p, 0, sizeof(*p));
    p->id = id;
    p->path_len = NO_PATH;
    p->hash_size = 1;
    p->scoped = scopeFor(nullptr, p->scope);   // until a question says otherwise
    // What somebody recorded before the board restarted must not work again. Apps
    // write the phone's time on messages, and radios their own on a login
    p->last_message = bbs_last_sent(id.pub_key);
    p->last_request = p->last_message > 600 ? p->last_message - 600 : 0;
    // Admins don't need an account, so for commands there is one date for all. Only
    // from now on, or an admin whose clock is a bit behind another's got no answers
    p->managed = prefs.managed;
    return p;
  }

  // Takes the processor a while, so only for those who really have something to say
  const uint8_t* secretOf(Person& p) {
    if (!p.has_secret) self_id.calcSharedSecret(p.secret, p.id);
    p.has_secret = true;
    return p.secret;
  }

  // Ten questions a minute are enough for any app
  bool tooMany(Person& p) {
    uint32_t minute = _ms / 60000;
    if (p.minute != minute) p.asked = 0;
    p.minute = minute;
    if (p.asked >= 10) return true;
    p.asked++;
    return false;
  }

  void flood(mesh::Packet* pkt, uint32_t delay, uint8_t hash_size, const TransportKey* scope) {
    if (scope) {
      uint16_t codes[2] = {scope->calcTransportCode(pkt), 0};
      sendFlood(pkt, codes, delay, hash_size);
    } else {
      sendFlood(pkt, delay, hash_size);
    }
  }
  void floodTo(Person& to, mesh::Packet* pkt, uint32_t delay) { flood(pkt, delay, to.hash_size, to.scoped ? &to.scope : nullptr); }

  // Answers go through the same region, with the same kind of path
  void cameFrom(Person& p, mesh::Packet* pkt) {
    if (!pkt->isRouteFlood()) return;
    p.hash_size = pkt->getPathHashSize();
    p.scoped = scopeFor(pkt, p.scope);
  }

  void deliver(Person& to, mesh::Packet* pkt, uint32_t delay) {
    if (!pkt) return;
    if (to.path_len == NO_PATH) floodTo(to, pkt, delay);
    else sendDirect(pkt, to.path, to.path_len, delay);
  }

  // The answer to something that came by flood also says which way it took
  void answer(Person& to, mesh::Packet* asked, const uint8_t* data, size_t len) {
    answer(to, asked->isRouteFlood(), asked->path, asked->path_len, data, len);
  }
  void answer(Person& to, bool flood, const uint8_t* path, uint8_t path_len, const uint8_t* data, size_t len) {
    if (flood) {
      mesh::Packet* p = createPathReturn(to.id, secretOf(to), path, path_len, PAYLOAD_TYPE_RESPONSE, data, len);
      if (p) floodTo(to, p, REPLY_DELAY);
    } else {
      deliver(to, createDatagram(PAYLOAD_TYPE_RESPONSE, to.id, secretOf(to), data, len), REPLY_DELAY);
    }
  }

  // Between the board and this radio

  void __attribute__((noinline)) askBoard() {
    _question.waiting = false;
    Person* p = find(_question.key, PUB_KEY_SIZE);
    if (!p) return;
    // "Did you hear my message?" That may only just have come
    if (_question.len > 1 && _question.text[0] == 10 && _question.text[1] == 200) handOver(p);
    memcpy(bbs_input(), _question.text, _question.len);
    // By flood the answer also carries the way back
    size_t n = bbs_ask(p->id.pub_key, _question.len, _question.when, _question.flood ? ANSWER_BY_FLOOD : ANSWER, _ms, getRTCClock()->getCurrentTime());
    if (n == 0 || n > ANSWER) return;
    uint8_t r[4 + ANSWER];
    memcpy(r, &_question.when, 4);
    memcpy(r + 4, bbs_output(), n);
    _rest = 0;   // there may be a message to hand out now
    answer(*p, _question.flood, _question.path, _question.path_len, r, 4 + n);
  }

  // Every packet has a place of its own, also if it looks like another try of the same message.
  // It could be another message, and the board knows what to do with it
  void overhear(mesh::Packet* pkt) {
    uint8_t n = pkt->payload_len;
    const uint8_t* p = pkt->payload;
    if (_seen.wasSeen(pkt)) return;
    Overheard* to = nullptr;
    if (n >= 4 + 16 && n <= MAX_PACKET_PAYLOAD && (n - 4) % 16 == 0 && bbs_between(p[0], p[1])) {
      for (Overheard& o : _overheard) if (!to && !o.len) to = &o;
    }
    // Not for people here, or too much at once
    if (!to) return somethingElse();
    _seen.markSeen(pkt);   // it comes over other ways too, and this is not for us
    to->len = n;
    memcpy(to->data, p, n);
    to->header = pkt->header;
    memcpy(to->codes, pkt->transport_codes, 4);
    to->path_len = mesh::Packet::copyPath(to->path, pkt->path, pkt->path_len);
    to->confirmed = false;
    to->receipt = 0;
    to->first = _ms;
  }
  void somethingElse() { _other = (uint32_t)_ms | 1; }
  bool isRecent(uint32_t when) const { return when && (uint32_t)_ms - when < WAIT_FOR_RECEIPT; }

  // Somebody whose key begins like the board's own would never get anything otherwise
  bool isForBoard(mesh::Packet* pkt) {
    const uint8_t* p = pkt->payload;
    if (pkt->payload_len < 20 || !bbs_between(p[0], p[1])) return true;
    uint8_t data[MAX_PACKET_PAYLOAD];
    for (int i = searchPeersByHash(p + 1) - 1; i >= 0; i--) {
      if (mesh::Utils::MACThenDecrypt(secretOf(_people[_matches[i]]), data, p + 2, pkt->payload_len - 2) > 0) return true;
    }
    return false;
  }

  // The number is readable in a receipt, but not for which message it is. By flood it is
  // locked in a packet that says the way, and that one says between whom. So it only counts
  // if there is just one message that it can be for: better sent once more than lost
  void confirmed(mesh::Packet* pkt) {
    const uint8_t* p = pkt->payload;
    uint8_t n = pkt->payload_len, type = pkt->getPayloadType();
    bool way = type == PAYLOAD_TYPE_PATH;
    if (!way && type != PAYLOAD_TYPE_ACK && type != PAYLOAD_TYPE_MULTIPART) return;
    // Some radios send it twice, the first time like this
    if (type == PAYLOAD_TYPE_MULTIPART) {
      if (n < 5 || (p[0] & 0x0F) != PAYLOAD_TYPE_ACK) return;
      p++;
      n--;
    }
    // Five bytes are from a room, for an app that is still there. And a way that comes
    // directly is what the other one answers to a receipt
    if (n < 4 || (way ? n < 6 || !pkt->isRouteFlood() : n == 5)) return;
    uint32_t receipt;
    memcpy(&receipt, way ? p + 2 : p, 4);
    bool had = false, again = _again.token && isRecent(_again.when);
    for (auto& r : _heard_receipts) had |= r.number == receipt && isRecent(r.when);
    // Also those for the board itself: they come more than once too
    if (!had) _heard_receipts[_next_receipt++ % 8] = {receipt, (uint32_t)_ms | 1};
    if (!way && among(_acks, p)) return;
    if (!way && among(_again.receipts, p)) return again ? confirmedAgain() : (void)0;
    if (had) return;
    again = again && (way ? p[0] == _again.from && p[1] == _again.to : !_again.receipts[0]);
    int open = again + (!way && isRecent(_other));
    Overheard* one = nullptr;
    for (Overheard& o : _overheard) {
      if (!o.len || o.confirmed || (way && (p[0] != o.data[1] || p[1] != o.data[0]))) continue;
      open++;
      one = &o;
    }
    if (open != 1) return;
    if (again) return confirmedAgain();
    if (!one) return;
    one->confirmed = true;
    if (!way) one->receipt = receipt;
  }
  void confirmedAgain() {
    uint32_t done = _again.token;
    _again.token = 0;
    received((const uint8_t*)&done);
  }

  // One that waited long enough, or all from the person whose app asks about them
  bool __attribute__((noinline)) handOver(const Person* asks) {
    for (Overheard& o : _overheard) {
      if (!o.len || (asks ? !asks->id.isHashMatch(o.data + 1) : (uint32_t)_ms - o.first < WAIT_FOR_RECEIPT)) continue;
      uint8_t* in = bbs_input();
      uint8_t path = (o.path_len & 63) * ((o.path_len >> 6) + 1), n = o.len;
      memcpy(in, &o.receipt, 4);
      // See asItCame()
      in[4] = 6 + path;
      in[5] = o.header;
      in[6] = o.path_len;
      memcpy(in + 7, o.codes, 4);
      memcpy(in + 11, o.path, path);
      memcpy(in + 11 + path, o.data, n);
      o.len = 0;
      bbs_overheard(11 + path + n, (o.confirmed ? 1 : 0) | ((uint32_t)_ms - o.first) / 1000 << 8, _ms, getRTCClock()->getCurrentTime());
      if (!asks) return true;
    }
    return false;
  }

  void tell(const uint8_t* data, uint8_t len) {
    uint8_t* in = bbs_input();
    in[0] = '>';
    in[1] = len;
    in[2] = 0;
    memcpy(in + 3, data, len);
    _rest = 0;   // there may be something to do now
    obey(bbs_receive(len + 3, _ms, getRTCClock()->getCurrentTime()));
  }
  void done() { uint8_t ok = 0; tell(&ok, 1); }

  // One command at a time, which the board waits for
  void obey(uint32_t len) {
    if (len < 4) return;
    const uint8_t* out = bbs_output();
    uint8_t c[FRAME + 1];
    uint8_t n = out[1];
    if (n > FRAME || n + 3u > len) return;
    memcpy(c, out + 3, n);
    c[n] = 0;
    _command_len = n;
    memcpy(_command, c, n + 1);
  }
  uint8_t _command[FRAME + 1], _command_len = 0;

  void perform() {
    uint8_t n = _command_len;
    _command_len = 0;
    switch (_command[0]) {
      case 1: {   // who and what is this radio
        uint8_t f[58] = {5, ADV_TYPE_ROOM};
        uint32_t bw;
        uint8_t sf;
        radioSettings(bw, sf);
        memcpy(f + 4, self_id.pub_key, PUB_KEY_SIZE);
        memcpy(f + 52, &bw, 4);
        f[56] = sf;
        tell(f, sizeof(f));
        break;
      }
      case 2: say(n); break;
      case 4: {   // everybody known: whoever is logged in
        uint8_t f[36] = {2};
        tell(f, 5);
        for (int i = 0; i < _count; i++) {
          f[0] = 3;
          memcpy(f + 1, _people[i].id.pub_key, PUB_KEY_SIZE);
          f[33] = ADV_TYPE_CHAT;
          f[34] = (_people[i].role == ADMIN ? 1 : 0) | (_people[i].user ? 2 : 0);
          tell(f, sizeof(f));
        }
        f[0] = 4;
        tell(f, 5);
        break;
      }
      case 7: advertise(); done(); break;
      case 10:    // the next message, or that there is none
        if (_msg_count > 0) {
          Frame& f = _msgs[_msg_first];
          _msg_first = (_msg_first + 1) % FRAMES;
          _msg_count--;
          tell(f.data, f.len);
        } else {
          uint8_t none = 10;
          tell(&none, 1);
        }
        break;
      case 13: {  // the way to this person doesn't work
        Person* p = n >= 33 ? find(_command + 1, PUB_KEY_SIZE) : nullptr;
        if (p) p->path_len = NO_PATH;
        done();
        break;
      }
      default: done();
    }
  }

  // Command layout: 2, 127, attempt, number (4), key prefix (6). Something that this radio
  // overheard goes out exactly as it was, so only the right radio can open it
  void sayAgain(Person* to) {
    uint32_t id;
    memcpy(&id, _command + 3, 4);
    size_t n = to ? bbs_locked(id) : 0;
    const uint8_t* out = bbs_output();
    size_t at = n > 17 ? 17 + out[16] : n;
    mesh::Packet* pkt = n > at && n - at <= MAX_PACKET_PAYLOAD ? obtainNewPacket() : nullptr;
    if (!pkt) {
      uint8_t failed[2] = {1, 2};
      tell(failed, 2);
      return;
    }
    pkt->header = PAYLOAD_TYPE_TXT_MSG << PH_TYPE_SHIFT;
    pkt->payload_len = n - at;
    memcpy(pkt->payload, out + at, n - at);
    memcpy(_again.receipts, out, 16);
    // For the board, which only wants to hear one number
    do getRNG()->random((uint8_t*)&_again.token, 4); while (!_again.token);
    _again.to = pkt->payload[0];
    _again.from = pkt->payload[1];
    _again.when = (uint32_t)_ms | 1;
    bool known = to->path_len != NO_PATH;
    int flood = known && !(_command[2] & 1) ? -1 : asItCame(pkt, out + 17, out[16]);
    // Without any way it may still be near enough
    if (flood < 0) sendDirect(pkt, to->path, known ? to->path_len : 0, 0);
    sent(pkt, _again.token, flood > 0);
  }

  // A radio that gets this by flood tells the sender which way it came, and the sender uses
  // that from then on. So a flood must not begin here: it goes on where it was, as if the
  // repeater in this radio had passed it on just now. And what came directly goes on directly
  // Layout: header, length of the path, transport codes (4), path
  // \returns  1 by flood, 0 directly, and -1 if it isn't on its way, because there is none
  int asItCame(mesh::Packet* pkt, const uint8_t* way, uint8_t len) {
    if (len < 6 || !mesh::Packet::isValidPathLen(way[1])) return -1;
    uint8_t size = (way[1] >> 6) + 1, count = way[1] & 63, route = way[0] & PH_ROUTE_MASK;
    const uint8_t* path = way + 6;
    if (len != 6 + size * count) return -1;
    if (route == ROUTE_TYPE_DIRECT || route == ROUTE_TYPE_TRANSPORT_DIRECT) {
      // The first one that could be this repeater, as MeshCore sees it
      uint8_t from = 0;
      for (uint8_t i = 0; relay && !from && i < count; i++) if (relay->isHashMatch(path + i * size, size)) from = i + 1;
      sendDirect(pkt, path + from * size, (way[1] & 0xC0) | (count - from), 0);
      return 0;
    }
    if (!relay || count == 63 || (count + 1) * size > MAX_PATH_SIZE) return -1;
    pkt->path_len = mesh::Packet::copyPath(pkt->path, path, way[1]);
    relay->copyHashTo(pkt->path + count * size, size);
    pkt->setPathHashCount(count + 1);
    // In the same region, if the repeater here knows it, or else in its usual one
    pkt->header |= route;
    memcpy(pkt->transport_codes, way + 2, 4);
    TransportKey scope;
    bool scoped = scopeFor(pkt, scope);
    uint16_t code = scoped ? scope.calcTransportCode(pkt) : 0;
    pkt->header = (pkt->header & ~PH_ROUTE_MASK) | (scoped ? ROUTE_TYPE_TRANSPORT_FLOOD : ROUTE_TYPE_FLOOD);
    pkt->transport_codes[0] = code;
    pkt->transport_codes[1] = 0;
    _seen.markSeen(pkt);
    sendPacket(pkt, 1, 0);
    return 1;
  }

  // Command layout: 2, type, attempt, time (4), key prefix (6), text. Somebody's
  // post is of the signed type, and says whose it is before the text (4)
  void say(uint8_t n) {
    bool post = _command[1] == TXT_TYPE_SIGNED_PLAIN;
    bool again = _command[1] == AS_IT_IS;
    uint8_t start = again ? 12 : post ? 17 : 13;
    Person* to = n > start ? find(_command + 7, 6) : nullptr;
    // Somebody with an account for whom there was no more space here
    uint8_t key[PUB_KEY_SIZE] = {};
    memcpy(key, _command + 7, 6);
    if (!to && n > start && bbs_account_of(key, 6)) to = remember(key);
    if (again) return sayAgain(to);
    size_t text = n > start ? n - start : 0;
    uint8_t d[9 + FRAME];
    memcpy(d, _command + 3, 4);
    d[4] = TXT_TYPE_SIGNED_PLAIN << 2 | (_command[2] & 3);
    memcpy(d + 5, post ? _command + 13 : self_id.pub_key, 4);
    memcpy(d + 9, _command + start, text);
    mesh::Packet* pkt = to ? createDatagram(PAYLOAD_TYPE_TXT_MSG, to->id, secretOf(*to), d, 9 + text) : nullptr;
    if (!pkt) {
      uint8_t failed[2] = {1, 2};
      tell(failed, 2);
      return;
    }
    uint32_t ack;
    mesh::Utils::sha256((uint8_t*)&ack, 4, d, 9 + text, to->id.pub_key, PUB_KEY_SIZE);
    bool flood = to->path_len == NO_PATH;
    deliver(*to, pkt, 0);
    sent(pkt, ack, flood);
  }

  // It's in the queue of the radio now
  void sent(const mesh::Packet* pkt, uint32_t ack, bool flood) {
    _acks[_next_ack++ % 4] = ack;
    uint32_t air = _radio->getEstAirtimeFor(pkt->getRawLength());
    uint32_t wait = flood ? 500 + 16 * air : 500 + (6 * air + 250) * (pkt->getPathHashCount() + 1);
    uint8_t f[10] = {6, flood};
    memcpy(f + 2, &ack, 4);
    memcpy(f + 6, &wait, 4);
    _replies++;
    tell(f, sizeof(f));
  }

  static bool among(const uint32_t (&acks)[4], const uint8_t* ack) {
    for (uint32_t a : acks) if (a != 0 && memcmp(&a, ack, 4) == 0) return true;
    return false;
  }

  // Between the phone of this radio and the board. Part of a key isn't enough to
  // be sure, so this looks at the signature, which takes the key they share.
  bool staysHome(const uint8_t* raw, int len, bool from_host) override {
    mesh::Packet pkt;
    if (!_host || !pkt.readFrom(raw, len) || pkt.getPathHashCount() > 0) return false;
    const uint8_t* p = pkt.payload;
    const mesh::Identity& to = from_host ? (const mesh::Identity&)self_id : *_host;
    uint8_t secret[PUB_KEY_SIZE], data[MAX_PACKET_PAYLOAD];
    int skip = 2;
    switch (pkt.getPayloadType()) {
      case PAYLOAD_TYPE_ACK:
        return pkt.payload_len >= 4 && among(from_host ? _acks : _home_acks, p);
      case PAYLOAD_TYPE_ANON_REQ:
        skip = 1 + PUB_KEY_SIZE;
        if (!from_host || pkt.payload_len <= skip || !to.isHashMatch(p) || !_host->matches(p + 1)) return false;
        self_id.calcSharedSecret(secret, *_host);
        break;
      case PAYLOAD_TYPE_PATH:
      case PAYLOAD_TYPE_REQ:
      case PAYLOAD_TYPE_RESPONSE:
      case PAYLOAD_TYPE_TXT_MSG: {
        Person* owner = find(_host->pub_key, PUB_KEY_SIZE);
        if (!owner || pkt.payload_len <= skip || !to.isHashMatch(p)) return false;
        memcpy(secret, secretOf(*owner), PUB_KEY_SIZE);
        break;
      }
      default: return false;
    }
    return mesh::Utils::MACThenDecrypt(secret, data, p + skip, pkt.payload_len - skip) > 0;
  }

  bool received(const uint8_t* ack) {
    for (uint32_t& a : _acks) {
      if (a == 0 || memcmp(&a, ack, 4) != 0) continue;
      a = 0;
      Frame f = {5, {0x82}};
      memcpy(f.data + 1, ack, 4);
      // This one may not get lost
      if (!push(_news, _news_first, _news_count, f)) _news[_news_first] = f;
      return true;
    }
    return false;
  }

  // From the mesh

  // Most of what is on the air is for others. The node next door already deals
  // with it, so don't spend power on it twice, least of all on signatures.
  mesh::DispatcherAction onRecvPacket(mesh::Packet* pkt) override {
    bool mine = false;
    confirmed(pkt);
    switch (pkt->getPayloadType()) {
      case PAYLOAD_TYPE_ACK:
      case PAYLOAD_TYPE_MULTIPART:
        for (uint32_t a : _acks) mine |= a != 0;
        break;
      case PAYLOAD_TYPE_PATH:
      case PAYLOAD_TYPE_REQ:
      case PAYLOAD_TYPE_TXT_MSG:
      case PAYLOAD_TYPE_ANON_REQ:
        mine = pkt->payload_len > 0 && self_id.isHashMatch(pkt->payload);
        if (pkt->getPayloadType() != PAYLOAD_TYPE_TXT_MSG) break;
        mine = mine && isForBoard(pkt);
        if (mine) somethingElse();   // the board's receipt for it comes back over other repeaters
        else overhear(pkt);
        break;
      case PAYLOAD_TYPE_GRP_TXT: {
        mesh::GroupChannel c;
        // Of a private channel all, of the others only what belongs here
        mine = pkt->payload_len > 0 && (channelsBy(pkt->payload, &c, 1, true) > 0 || (channelsBy(pkt->payload, &c, 1, false) > 0 && isFromHere(pkt)));
        break;
      }
    }
    // Before anything is calculated. The same login often comes several times,
    // over different ways, and only counts once
    if (mine && pkt->getPayloadType() == PAYLOAD_TYPE_ANON_REQ && pkt->payload_len > 1 + PUB_KEY_SIZE && !_seen.wasSeen(pkt)) {
      mesh::Identity from(pkt->payload + 1);
      bool host = _host && from.matches(*_host);
      uint32_t now = _ms / 1000 + 1000;
      if (!host && ((account(from) == 0 && !_strangers.allow(now)) || !_logins.allow(now))) return ACTION_RELEASE;
    }
    return mine ? mesh::Mesh::onRecvPacket(pkt) : ACTION_RELEASE;
  }
  // Waiting for a better copy only matters to those who pass it on
  int calcRxDelay(float, uint32_t) const override { return 0; }

  int searchPeersByHash(const uint8_t* hash) override {
    int n = 0;
    for (int i = 0; i < _count; i++) {
      if (_people[i].id.isHashMatch(hash)) _matches[n++] = i;
    }
    return n;
  }
  void getPeerSharedSecret(uint8_t* to, int i) override { memcpy(to, secretOf(_people[_matches[i]]), PUB_KEY_SIZE); }

  void onAnonDataRecv(mesh::Packet* pkt, const uint8_t* secret, const mesh::Identity& sender, uint8_t* data, size_t len) override {
    if (pkt->getPayloadType() != PAYLOAD_TYPE_ANON_REQ || len < 9) return;
    data[len] = 0;
    uint32_t when;
    memcpy(&when, data, 4);
    const char* password = (const char*)data + 8;
    Person* p = find(sender.pub_key, PUB_KEY_SIZE);
    // Somebody we know has time to try many. After a few they have to wait
    uint32_t hour = _ms / 3600000;
    if (p && p->hour != hour) p->wrong = 0;
    if (p) p->hour = hour;
    bool guess = password[0] && !(p && p->wrong >= 10);
    if (password[0] && !guess && !isOpen()) return;
    uint8_t role;
    bool user = false, missed = false;
    if (guess && prefs.password[0] && strcmp(password, prefs.password) == 0) role = ADMIN;
    else if (guess && prefs.user_password[0] && strcmp(password, prefs.user_password) == 0) {
      role = MEMBER;
      user = true;
    } else if (!password[0] && p) role = p->role;
    else if (isOpen()) {
      // Without a guest password any word will do, since people try "guest" or
      // "hello". It still counts as a guess, or somebody could go on forever
      role = p ? p->role : MEMBER;
      missed = guess;
    } else if (strcmp(password, prefs.guest_password) == 0) role = MEMBER;
    else {
      if (p) p->wrong++;
      return;   // as MeshCore does: no answer
    }
    p = add(sender);
    if (when <= p->last_request) return;   // an old one, played again
    memcpy(p->secret, secret, PUB_KEY_SIZE);
    p->has_secret = true;
    p->role = role;
    p->user |= user;
    p->wrong += missed;
    // Who got in with a wrong word should know, but only once for each: apps log in
    // with the same one again and again
    uint32_t word = 0;
    p->hint = (missed || (password[0] && !guess)) && role != ADMIN ? (guess ? 1 : 2) : 0;
    if (p->hint) mesh::Utils::sha256((uint8_t*)&word, 4, &p->hint, 1, (const uint8_t*)password, strlen(password));
    if (p->hint && word == p->hinted) p->hint = 0;
    p->hinted = word;
    p->last_request = when;
    p->used = ++_uses;
    cameFrom(*p, pkt);
    if (pkt->isRouteFlood()) p->path_len = NO_PATH;
    p->changed = true;

    uint8_t r[13] = {};
    uint32_t now = getRTCClock()->getCurrentTimeUnique();
    memcpy(r, &now, 4);
    r[4] = LOGIN_OK;
    r[6] = role == ADMIN;
    r[7] = role;
    getRNG()->random(r + 8, 4);
    r[12] = 1;
    answer(*p, pkt, r, sizeof(r));
  }

  void onPeerDataRecv(mesh::Packet* pkt, uint8_t type, int i, const uint8_t*, uint8_t* data, size_t len) override {
    Person& p = _people[_matches[i]];
    cameFrom(p, pkt);
    uint32_t when;
    memcpy(&when, data, 4);
    data[len] = 0;
    if (type == PAYLOAD_TYPE_TXT_MSG && len > 5) {
      onText(pkt, p, when, data, len);
    } else if (type == PAYLOAD_TYPE_REQ && len >= 5 && when > p.last_request) {
      p.last_request = when;
      p.used = ++_uses;
      if (data[4] == ASK_BOARD) {
        if (_question.waiting) return;
        _question.waiting = true;
        _question.flood = pkt->isRouteFlood();
        _question.when = when;
        _question.path_len = mesh::Packet::copyPath(_question.path, pkt->path, pkt->path_len);
        memcpy(_question.key, p.id.pub_key, PUB_KEY_SIZE);
        _question.len = len - 5 < FRAME ? len - 5 : FRAME;
        memcpy(_question.text, data + 5, _question.len);
        return;
      }
      if (tooMany(p)) return;
      if (data[4] == GET_STATUS) {
        uint8_t r[4 + sizeof(Stats)];
        memcpy(r, &when, 4);
        Stats s = stats();
        memcpy(r + 4, &s, sizeof(s));
        answer(p, pkt, r, sizeof(r));
      } else if (data[4] == GET_OWNER) {
        // Who runs this board, for anybody who got in, also without an account: they should
        // know who can read what they write. As a repeater answers it
        // What doesn't fit in the frame from the other radio to its phone is cut off, and by
        // flood the way needs some of the space too
        char r[4 + ANSWER + 1];
        size_t most = sizeof(r) - 4;
        if (pkt->isRouteFlood() && pkt->getPathByteLen() > 0) most -= pkt->getPathByteLen();
        memcpy(r, &when, 4);
        snprintf(r + 4, most, "%.23s\n%s\n%s", BBS_VERSION, prefs.name, owner_info);
        answer(p, pkt, (const uint8_t*)r, 4 + mesh::validUtf8PrefixLength(r + 4, most - 1));
      } else if (data[4] == KEEP_ALIVE) {
        p.there = true;
        if (!pkt->isRouteDirect() || p.path_len == NO_PATH) return;
        if (len < 9) memset(data + 5, 0, 4);
        uint32_t ack;
        mesh::Utils::sha256((uint8_t*)&ack, 4, data, 9, p.id.pub_key, PUB_KEY_SIZE);
        mesh::Packet* a = createAck(ack);
        if (a) {
          a->payload[a->payload_len++] = 0;   // nothing waiting
          sendDirect(a, p.path, p.path_len, REPLY_DELAY);
        }
      }
    }
  }

  void onText(mesh::Packet* pkt, Person& p, uint32_t when, uint8_t* data, size_t len) {
    uint8_t kind = data[4] >> 2;
    char* text = (char*)data + 5;
    size_t n = strlen(text);
    if (when < p.last_message || !mesh::isValidUtf8TextAndPadding(data + 5, len - 5) || _echo.matches(data, 5 + n)) return;
    bool again = when == p.last_message;
    p.last_message = when;
    p.used = ++_uses;
    if (kind == TXT_TYPE_PLAIN) {
      Frame f = {(uint8_t)(16 + (n < FRAME - 16u ? n : FRAME - 16u)), {16}};
      memcpy(f.data + 4, p.id.pub_key, 6);
      f.data[10] = pkt->isRouteFlood() ? pkt->path_len : 0xFF;
      memcpy(f.data + 12, &when, 4);
      memcpy(f.data + 16, text, f.len - 16);
      // Without a receipt the app tries again, so only what is kept gets one
      if (!again && !push(_msgs, _msg_first, _msg_count, f)) {
        p.last_message = when - 1;
        return;
      }
      _knock = true;
      if (!again) _posts++;
      uint32_t ack;
      mesh::Utils::sha256((uint8_t*)&ack, 4, data, 5 + n, p.id.pub_key, PUB_KEY_SIZE);
      if (_host && p.id.matches(*_host)) _home_acks[_next_home_ack++ % 4] = ack;
      deliver(p, createAck(ack), ACK_DELAY);
    } else if ((kind == TXT_TYPE_CLI_DATA || kind == TXT_TYPE_CLI_COMMAND) && p.role == ADMIN && !again) {
      // Something recorded must not bring back an old password after a restart
      if (when <= p.managed) return;
      uint8_t r[5 + 160] = {};
      if (manage(text, (char*)r + 5, sizeof(r) - 5)) {
        if (when > prefs.managed) prefs.managed = when;
        savePrefs();
      }
      if (!r[5]) return;
      uint32_t now = getRTCClock()->getCurrentTimeUnique();
      if (now == when) now++;
      memcpy(r, &now, 4);
      r[4] = TXT_TYPE_CLI_DATA << 2;
      size_t all = 5 + strlen((char*)r + 5);
      _echo.note(r, all);
      deliver(p, createDatagram(PAYLOAD_TYPE_TXT_MSG, p.id, secretOf(p), r, all), REPLY_DELAY);
    }
  }

  bool onPeerPathRecv(mesh::Packet* pkt, int i, const uint8_t*, uint8_t* path, uint8_t path_len, uint8_t extra_type, uint8_t* extra, uint8_t extra_len) override {
    Person& p = _people[_matches[i]];
    cameFrom(p, pkt);
    p.path_len = mesh::Packet::copyPath(p.path, path, path_len);
    if (extra_type == PAYLOAD_TYPE_ACK && extra_len >= 4) received(extra);
    return false;
  }

  void onAckRecv(mesh::Packet* pkt, uint32_t ack) override {
    if (received((uint8_t*)&ack)) pkt->markDoNotRetransmit();
  }

  // #Public is the same channel everywhere, but the log is for the people around here. So
  // only what is sent to one of our regions, and if it doesn't say any, what came over a
  // few repeaters at most
  static const uint8_t NEAR = 3;
  bool isFromHere(mesh::Packet* pkt) {
    if (pkt->getRouteType() == ROUTE_TYPE_TRANSPORT_FLOOD && pkt->transport_codes[0]) {
      TransportKey ours;
      return scopeFor(pkt, ours) && ours.calcTransportCode(pkt) == pkt->transport_codes[0];
    }
    return !pkt->isRouteFlood() || pkt->getPathHashCount() <= NEAR;
  }

  // The channels that an admin wants the board to remember, none unless they say so. Those
  // that only users see, or the others
  int channelsBy(const uint8_t* hash, mesh::GroupChannel found[], int most, bool hidden) {
    int count = 0;
    for (uint32_t i = 0; i < CHANNELS && count < most; i++) {
      uint32_t is = bbs_channel(i);
      if (!is || (is >> 8 & 1) != hidden) continue;
      mesh::GroupChannel& c = found[count];
      memset(c.secret, 0, sizeof(c.secret));
      memcpy(c.secret, bbs_output(), 16);
      mesh::Utils::sha256(c.hash, sizeof(c.hash), c.secret, 16);
      count += memcmp(hash, c.hash, sizeof(c.hash)) == 0;
    }
    return count;
  }
  int searchChannelsByHash(const uint8_t* hash, mesh::GroupChannel found[], int most) override {
    int count = channelsBy(hash, found, most, true);
    return count + channelsBy(hash, found + count, most - count, false);
  }
  void onGroupDataRecv(mesh::Packet* pkt, uint8_t type, const mesh::GroupChannel& channel, uint8_t* data, size_t len) override {
    // The date, what kind of text, and "name: text"
    if (type != PAYLOAD_TYPE_GRP_TXT || len < 6 || (data[4] >> 2) != 0) return;
    for (uint32_t i = 0; i < CHANNELS; i++) {
      uint32_t is = bbs_channel(i);
      if (!is || memcmp(channel.secret, bbs_output(), 16) != 0 || (!(is >> 8 & 1) && !isFromHere(pkt))) continue;
      size_t n = len - 5 < FRAME - 6 ? len - 5 : FRAME - 6;
      Frame f = {(uint8_t)(6 + n), {ON_CHANNEL, (uint8_t)is}};
      memcpy(f.data + 2, data, 4);
      memcpy(f.data + 6, data + 5, n);
      push(_news, _news_first, _news_count, f);
      return;
    }
  }

  // "channel <name>" from an admin. With a # in front the key comes from the name, as in
  // every app. Any other gets a new key, and only users of the board see it
  void setChannel(const char* name, char* reply, size_t most) {
    size_t n = strlen(name);
    bool open = name[0] == '#';
    uint8_t what = open ? 1 : 2;
    if (n > 16) n = 16;   // which is too long, and the board says so
    if (open) mesh::Utils::sha256(_channel.text, 16, (const uint8_t*)name, n);
    else bbsRandom(*getRNG(), _channel.text, 16);
    memcpy(_channel.text + 16, name, n);
    memcpy(bbs_input(), _channel.text, 16 + n);
    uint32_t there = bbs_set_channel(16 + n, what + 16);
    if (!there) {
      snprintf(reply, most, "Error, 1 to 15 letters without spaces, a name of its own, and %u channels at most", CHANNELS - 1);
      return;
    }
    _channel.what = what;
    _channel.len = 16 + n;
    _channel.waiting = true;
    int at = snprintf(reply, most, there == 2 && !open ? "OK, with a new key: " : "OK: ");
    linkTo(_channel.text, name, n, reply + at, most - at);
  }
  // What the MeshCore app takes, also as a QR code
  static void linkTo(const uint8_t* key, const char* name, size_t n, char* to, size_t most) {
    size_t at = snprintf(to, most, "meshcore://channel/add?name=");
    for (size_t i = 0; i < n && at + 4 + 8 + 32 < most; i++) {
      bool plain = isalnum((unsigned char)name[i]) || name[i] == '-' || name[i] == '_' || name[i] == '.';
      at += snprintf(to + at, most - at, plain ? "%c" : "%%%02X", (unsigned char)name[i]);
    }
    if (at + 8 + 32 >= most) return;
    at += snprintf(to + at, most - at, "&secret=");
    for (int i = 0; i < 16; i++) at += snprintf(to + at, most - at, "%02x", key[i]);
  }
  void getChannel(const char* name, char* reply, size_t most) {
    size_t at = snprintf(reply, most, *name ? "??: no such channel" : "> none");
    bool any = false;
    for (uint32_t i = 0; i < CHANNELS; i++) {
      uint32_t is = bbs_channel(i), n = is >> 16;
      const char* here = (const char*)bbs_output() + 16;
      if (!is) continue;
      if (*name && strlen(name) == n && strncasecmp(name, here, n) == 0) {
        at = snprintf(reply, most, "> ");
        linkTo(bbs_output(), here, n, reply + at, most - at);
        return;
      } else if (!*name && (!any || at < most)) {
        at = any ? at : 0;
        at += snprintf(reply + at, most - at, "%s%.*s%s", any ? ", " : "> ", (int)n, here, is >> 8 & 1 ? " (private)" : "");
        any = true;
      }
    }
  }

  // For the statistics: only what goes through the network, never what it says
  void logRxRaw(float snr, float rssi, const uint8_t raw[], int len) override {
    Frame f = {(uint8_t)(len + 3 < FRAME ? len + 3 : FRAME), {0x88, (uint8_t)(int8_t)(snr * 4), (uint8_t)(int8_t)rssi}};
    memcpy(f.data + 3, raw, f.len - 3);
    push(_news, _news_first, _news_count, f);
  }

  // Same layout as simple_room_server, which the apps know
  struct Stats {
    uint16_t batt_milli_volts, curr_tx_queue_len;
    int16_t noise_floor, last_rssi;
    uint32_t n_packets_recv, n_packets_sent, total_air_time_secs, total_up_time_secs;
    uint32_t n_sent_flood, n_sent_direct, n_recv_flood, n_recv_direct;
    uint16_t err_events;
    int16_t last_snr;
    uint16_t n_direct_dups, n_flood_dups, n_posted, n_post_push;
  };
  Stats stats() const {
    Stats s = {};
    s.batt_milli_volts = _board.getBattMilliVolts();
    s.curr_tx_queue_len = _mgr->getOutboundTotal();
    s.noise_floor = _radio->getNoiseFloor();
    s.last_rssi = _radio->getLastRSSI();
    s.n_recv_flood = getNumRecvFlood();
    s.n_recv_direct = getNumRecvDirect();
    s.n_packets_recv = s.n_recv_flood + s.n_recv_direct;
    s.n_sent_flood = getNumSentFlood();
    s.n_sent_direct = getNumSentDirect();
    s.n_packets_sent = s.n_sent_flood + s.n_sent_direct;
    s.total_air_time_secs = getTotalAirTime() / 1000;
    s.total_up_time_secs = _ms / 1000;
    s.err_events = _err_flags;
    s.last_snr = _radio->getLastSNR() * 4;
    s.n_posted = _posts;
    s.n_post_push = _replies;
    return s;
  }

  /** \returns  "3.5" or "3,5" as 3500, and -1 for anything that isn't quite a number */
  static int thousandths(const char* s) {
    if (*s < '0' || *s > '9') return -1;
    int n = 0;
    while (*s >= '0' && *s <= '9' && n < 1000) n = n * 10 + *s++ - '0';
    n *= 1000;
    if (*s == '.' || *s == ',') {
      s++;
      for (int unit = 100; unit && *s >= '0' && *s <= '9'; unit /= 10) n += (*s++ - '0') * unit;
    }
    return *s ? -1 : n;
  }
  static bool set(char* to, size_t room, const char* value, char* reply, size_t most) {
    bool fits = strlen(value) < room;
    if (fits) strcpy(to, value);
    snprintf(reply, most, fits ? "OK" : "Error, at most %u letters", (unsigned)room - 1);
    return fits;
  }

protected:
  mesh::MainBoard& _board;
  // The other node in this radio, if somebody uses it to write to the board
  const mesh::Identity* _host = nullptr;

  /** \brief  Everything somebody needs to add the board to their contacts. */
  uint8_t card(uint8_t* raw) {
    mesh::Packet* pkt = advert();
    if (!pkt) return 0;
    pkt->header = (pkt->header & ~PH_ROUTE_MASK) | ROUTE_TYPE_FLOOD;
    pkt->path_len = 0;
    uint8_t n = pkt->writeTo(raw);
    releasePacket(pkt);
    return n;
  }

  /**
   * \brief  The region for an answer to this packet, or for everything else if there is none.
   * \returns  false if it should go out without one.
  */
  virtual bool scopeFor(mesh::Packet* asked, TransportKey& scope) = 0;
  /** \brief  Bandwidth in Hz and spreading factor, to know what a message costs. */
  virtual void radioSettings(uint32_t& bw, uint8_t& sf) = 0;
  /** \brief  `prefs` changed: keep them. */
  virtual void savePrefs() = 0;
  virtual void saveWelcome() = 0;
  virtual void saveOwnerInfo() = 0;
  // Everything together, also receipts and answers to logins, gets 2% of the
  // time. MeshCore's own node has a budget of its own.
  float getAirtimeBudgetFactor() const override { return 49; }
  unsigned long getDutyCycleWindowMs() const override { return 1800000; }

  Person* remember(const uint8_t* key) {
    Person* p = add(mesh::Identity(key));
    if (p->role == 0) p->role = MEMBER;
    return p;
  }

  /** \brief  The board knows its members, so nobody has to log in again after a restart. Users first. */
  void rememberAll() {
    uint8_t key[PUB_KEY_SIZE];
    for (uint32_t kind = 2; kind > 0; kind--) {
      for (uint32_t i = 0; i < bbs_accounts(); i++) {
        if (_count >= BBS_PEOPLE - BBS_STRANGERS) return;
        if (bbs_account(i, key) == kind) remember(key);
      }
    }
  }

  /** \brief  Has to be said again whenever the board starts. */
  void greet() {
    size_t n = strlen(welcome);
    memcpy(bbs_input(), welcome, n);
    bbs_greet(n);
  }
  /** \brief  Whether changes wait to be saved together, so that it matters for how long. */
  virtual bool savesTogether() = 0;

public:
  BbsPrefs prefs = {};
  char welcome[101] = {};   // for newcomers. Empty: the usual words
  char owner_info[120] = {};   // as the app sends it, with | between lines
  // The repeater in the same radio, if it passes on packets
  const mesh::Identity* relay = nullptr;

  BbsMesh(mesh::MainBoard& board, mesh::Radio& radio, mesh::MillisecondClock& ms, mesh::RNG& rng, mesh::RTCClock& rtc, mesh::PacketManager& mgr, mesh::MeshTables& tables)
    : mesh::Mesh(radio, ms, rng, rtc, mgr, tables), _seen(tables), _board(board) { }

  /** \brief  Announces the board to everybody in reach. Only when somebody asks for it. */
  void advertise() {
    mesh::Packet* pkt = advert();
    TransportKey scope;
    bool scoped = scopeFor(nullptr, scope);
    if (pkt) flood(pkt, 0, 1, scoped ? &scope : nullptr);
  }

  /** \returns  true if everybody can log in. Reading and writing still takes an admin's approval. */
  bool isOpen() const { return !prefs.guest_password[0]; }

  /**
   * \brief  Somebody wrote with a clock that was far ahead, and now that it is right
   *   everything from them looks old. After this it counts again.
   * \returns  false if this radio's own clock was never set, so it can't tell
  */
  bool forgive() {
    const uint32_t LONG_AGO = 1790000000;   // September 2026
    uint32_t now = getRTCClock()->getCurrentTime();
    if (now < LONG_AGO) return false;
    now--;   // what they send in this very second is new
    auto limit = [now](uint32_t& date) { if (date > now) date = now; };
    limit(prefs.managed);
    for (int i = 0; i < _count; i++) {
      limit(_people[i].managed);
      limit(_people[i].last_message);
      limit(_people[i].last_request);
    }
    _forgive = now;
    return true;
  }

  /**
   * \brief  What an admin can type in the app, or the owner on the radio itself.
   * \returns  true if it did something, and didn't only answer. Then savePrefs() has to follow.
  */
  bool manage(const char* c, char* reply, size_t most) {
    // Apps may put "xx|" in front, and want it back
    if (strlen(c) > 3 && c[2] == '|') {
      memcpy(reply, c, 3);
      reply += 3;
      most -= 3;
      c += 3;
    }
    while (*c == ' ') c++;
    // How it has to be written on the radio's own page, so people do it here too
    if (strncmp(c, "bbs ", 4) == 0) c += 4;
    bool changed = false;
    if (strncmp(c, "password ", 9) == 0 && c[9]) {
      changed = set(prefs.password, sizeof(prefs.password), c + 9, reply, most);
      // Whoever came in with the old one is a member from now on
      for (int i = 0; changed && i < _count; i++) {
        if (_people[i].role != ADMIN) continue;
        _people[i].role = MEMBER;
        _people[i].changed = true;
      }
    } else if (strncmp(c, "set guest.password", 18) == 0 && (c[18] == ' ' || !c[18])) {
      changed = set(prefs.guest_password, sizeof(prefs.guest_password), c[18] ? c + 19 : "", reply, most);
    } else if (strcmp(c, "get guest.password") == 0) {
      snprintf(reply, most, "> %s", prefs.guest_password);
    } else if (strncmp(c, "set user.password", 17) == 0 && (c[17] == ' ' || !c[17])) {
      changed = set(prefs.user_password, sizeof(prefs.user_password), c[17] ? c + 18 : "", reply, most);
      // Accounts stay. But who hasn't made one yet needs the new password for it
      for (int i = 0; changed && i < _count; i++) _people[i].user = false;
    } else if (strcmp(c, "get user.password") == 0) {
      snprintf(reply, most, "> %s", prefs.user_password);
    } else if (strncmp(c, "set name ", 9) == 0 && c[9]) {
      changed = set(prefs.name, sizeof(prefs.name), c + 9, reply, most);
    } else if (strcmp(c, "get name") == 0) {
      snprintf(reply, most, "> %s", prefs.name);
    } else if (strncmp(c, "set welcome", 11) == 0 && (c[11] == ' ' || !c[11])) {
      if (set(welcome, sizeof(welcome), c[11] ? c + 12 : "", reply, most)) {
        greet();
        saveWelcome();
        changed = true;
      }
    } else if (strcmp(c, "get welcome") == 0) {
      snprintf(reply, most, "> %s", welcome);
    } else if (strncmp(c, "set owner.info", 14) == 0 && (c[14] == ' ' || !c[14])) {
      if (set(owner_info, sizeof(owner_info), c[14] ? c + 15 : "", reply, most)) {
        saveOwnerInfo();
        changed = true;
      }
    } else if (strcmp(c, "get owner.info") == 0) {
      snprintf(reply, most, "> %s", owner_info);
    } else if (strcmp(c, "set public.log on") == 0 || strcmp(c, "set public.log off") == 0) {
      _log_wanted = c[16] == 'n';
      changed = true;
      snprintf(reply, most, "OK");
    } else if (strncmp(c, "set channel ", 12) == 0) {
      setChannel(c + 12, reply, most);
      changed = _channel.waiting;
    } else if (strncmp(c, "del channel ", 12) == 0) {
      size_t n = strlen(c + 12) < 16 ? strlen(c + 12) : 16;
      memcpy(_channel.text + 16, c + 12, n);
      memcpy(bbs_input(), _channel.text, 16 + n);
      changed = _channel.waiting = bbs_set_channel(16 + n, 16) > 0;
      _channel.what = 0;
      _channel.len = 16 + n;
      snprintf(reply, most, changed ? "OK, what is there stays until it is too old" : "Error, no such channel");
    } else if (strcmp(c, "get channels") == 0) {
      getChannel("", reply, most);
    } else if (strncmp(c, "get channel ", 12) == 0) {
      getChannel(c + 12, reply, most);
    } else if (strcmp(c, "get public.log") == 0) {
      snprintf(reply, most, "> %s", (_log_wanted < 0 ? bbs_logs() : _log_wanted) ? "on" : "off");
    } else if ((strncmp(c, "set save", 8) == 0 || strcmp(c, "get save") == 0) && !savesTogether()) {
      snprintf(reply, most, "This board saves everything at once");
    } else if (strncmp(c, "set save ", 9) == 0 || strncmp(c, "set save.low ", 13) == 0) {
      bool low = c[8] == '.';
      int minutes = thousandths(c + (low ? 13 : 9));
      changed = minutes >= 0 && minutes <= 240000 && minutes % 1000 == 0;
      if (changed) (low ? prefs.low_save_minutes : prefs.save_minutes) = minutes / 1000;
      snprintf(reply, most, changed ? "OK" : "Error, 0 to 240 minutes");
    } else if (strncmp(c, "set save.volts ", 15) == 0) {
      int mv = thousandths(c + 15);
      changed = mv >= 3000 && mv <= 4200;
      if (changed) prefs.low_battery = mv;
      snprintf(reply, most, changed ? "OK" : "Error, 3.0 to 4.2 volts");
    } else if (strcmp(c, "get save") == 0) {
      snprintf(reply, most, "> after %u min, or %u min below %u.%02u V", prefs.save_minutes, prefs.low_save_minutes,
               prefs.low_battery / 1000, prefs.low_battery % 1000 / 10);
    } else if (strcmp(c, "advert") == 0) {
      advertise();
      changed = true;
      snprintf(reply, most, "OK - Advert sent");
    } else if (strcmp(c, "ver") == 0) {
      snprintf(reply, most, "MeshBBS");
    } else if (strcmp(c, "help") == 0) {
      snprintf(reply, most, "Board: password, advert, get/set name, welcome, owner.info, user.password, guest.password, public.log, save, save.low, save.volts, channel. Radio: admin page.");
    // The app's pages ask for more than a board has, and show whatever comes back.
    // So this is what MeshCore says to something it doesn't know
    } else if (strncmp(c, "get ", 4) == 0) {
      snprintf(reply, most, "??: %s", c + 4);
    } else if (strncmp(c, "set ", 4) == 0) {
      snprintf(reply, most, "unknown config: %s", c + 4);
    } else {
      snprintf(reply, most, "Unknown command. For a list: help");
    }
    return changed;
  }

  /** \brief  True while something still has to be done, so not a good time to sleep. */
  bool hasPendingWork() const {
    for (const Overheard& o : _overheard) if (o.len) return true;
    return isBusy();
  }
  /** \brief  The same, but not if it only waits for a receipt. That leaves time for the chip. */
  bool isBusy() const {
    return _question.waiting || _log_wanted >= 0 || _channel.waiting || _forgive || _command_len > 0 || _knock || _news_count > 0 || _msg_count > 0 || _mgr->getOutboundTotal() > 0;
  }

  void loop() {
    mesh::Mesh::loop();
    for (int i = 0; i < _count; i++) {
      Person& p = _people[i];
      if (!p.changed && !p.there) continue;
      if (p.changed) bbs_login(p.id.pub_key, p.role == ADMIN ? 1 : p.user ? 2 : 0);
      else bbs_stay(p.id.pub_key);
      if (p.hint) bbs_wrong(p.id.pub_key, p.hint == 2);
      p.hint = 0;
      p.changed = p.there = false;
      _rest = 0;   // it may have something for them
    }
    uint32_t ms = _ms_now();
    _ms += bbs_passed(_last_ms, ms);
    _last_ms = ms;
    if (_log_wanted >= 0) {
      bbs_set_log(_log_wanted);
      _log_wanted = -1;
    }
    if (_channel.waiting) {
      memcpy(bbs_input(), _channel.text, _channel.len);
      bbs_set_channel(_channel.len, _channel.what);
      _channel.waiting = false;
    }
    if (_forgive) bbs_forgive(_forgive);
    _forgive = 0;
    if (_command_len > 0) {
      perform();
    } else if (_question.waiting) {
      askBoard();
    } else if (_knock) {
      _knock = false;
      uint8_t waiting = 0x83;
      tell(&waiting, 1);
    } else if (_news_count > 0) {
      Frame& f = _news[_news_first];
      _news_first = (_news_first + 1) % FRAMES;
      _news_count--;
      if (f.data[0] == ON_CHANNEL) {
        memcpy(bbs_input(), f.data + 2, f.len - 2);
        bbs_heard(f.data[1], f.len - 2, _ms, getRTCClock()->getCurrentTime());
      } else {
        tell(f.data, f.len);
      }
    } else if (handOver(nullptr)) {
      _rest = 0;
    } else if (ms - _ticked >= _rest) {
      _ticked = ms;
      obey(bbs_tick(_ms, getRTCClock()->getCurrentTime(), 1));
      _rest = bbs_wait();
    }
  }

private:
  mesh::Packet* advert() {
    uint8_t d[MAX_ADVERT_DATA_SIZE];
    AdvertDataBuilder b(ADV_TYPE_ROOM, prefs.name);
    return createAdvert(self_id, d, b.encodeTo(d));
  }
  uint32_t _ms_now() { return futureMillis(0); }
};
