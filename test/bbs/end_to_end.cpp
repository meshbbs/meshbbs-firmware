// The real board in real MeshCore nodes, with simulated radios and time.
// SPDX-License-Identifier: AGPL-3.0-or-later
#include <helpers/BaseChatMesh.h>
#include <helpers/SimpleMeshTables.h>
#include <helpers/StaticPoolPacketManager.h>
// Count how often the board is woken up
static int woken = 0;
extern "C" uint32_t bbs_tick(uint64_t ms, uint32_t unix_time, uint32_t quiet);
static uint32_t real_tick(uint64_t ms, uint32_t unix_time, uint32_t quiet) { woken++; return bbs_tick(ms, unix_time, quiet); }
#define bbs_tick(...) real_tick(__VA_ARGS__)
#define BBS_TICK_DECLARED
#include <helpers/bbs/BbsGuest.h>
#include <helpers/bbs/BbsScope.h>
#include <Ed25519.h>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <algorithm>
#include <map>
#include <vector>

using std::string;

FakeChip radio;

void StrHelper::strncpy(char* to, const char* from, size_t n) { snprintf(to, n, "%s", from); }

static int bad = 0;
#define CHECK(x) do { if (!(x)) { bad++; std::cout << "  line " << __LINE__ << ": " #x "\n"; } } while (0)

static unsigned long now_ms = 1000;
unsigned long millis() { return now_ms; }
struct Millis : mesh::MillisecondClock { unsigned long getMillis() override { return now_ms; } } millis_clock;
struct Rtc : mesh::RTCClock {
  uint32_t getCurrentTime() override { return 1790000000 + now_ms / 1000; }
  void setCurrentTime(uint32_t) override { }
};
struct Rng : mesh::RNG {
  uint32_t x;
  explicit Rng(uint32_t seed) : x(seed) { }
  void random(uint8_t* to, size_t n) override { while (n--) { x = x * 1103515245 + 12345; *to++ = x >> 16; } }
};
struct Board : mesh::MainBoard {
  uint16_t battery = 3900;
  uint16_t getBattMilliVolts() override { return battery; }
  const char* getManufacturerName() const override { return "simulated"; }
  void reboot() override { }
  uint8_t getStartupReason() const override { return 0; }
} the_board;

// Everybody in reach hears a packet once it is through, unless two overlapped
struct Air;
struct Chip : mesh::Radio {
  Air& air;
  std::vector<Chip*> near;
  std::function<bool(const string&)> misses;   // these don't arrive here
  std::vector<string> in;
  string out;
  unsigned long until = 0, busy_until = 0;
  int sent = 0, mistakes = 0;
  uint32_t aired = 0;
  bool sending = false, deaf = false, told = false;
  explicit Chip(Air& a);
  uint32_t getEstAirtimeFor(int len) override { return 30 + len * 3; }
  float packetScore(float, int) override { return 1; }
  int recvRaw(uint8_t* to, int) override {
    if (sending || in.empty()) return 0;
    string p = in.front();
    in.erase(in.begin());
    memcpy(to, p.data(), p.size());
    return p.size();
  }
  bool startSendRaw(const uint8_t* b, int len) override {
    if (sending) mistakes++;
    out.assign((const char*)b, len);
    sending = true;
    told = false;
    sent++;
    until = now_ms + getEstAirtimeFor(len);
    aired += getEstAirtimeFor(len);
    for (Chip* c : near) c->busy_until = std::max(c->busy_until, until);
    return true;
  }
  // Real chips say it only once
  bool isSendComplete() override {
    if (!sending || told || now_ms < until) return false;
    return told = true;
  }
  void onSendFinished() override {
    if (sending) for (Chip* c : near) if (!c->deaf && !c->sending && !(c->misses && c->misses(out))) c->in.push_back(out);
    sending = false;
  }
  bool isInRecvMode() const override { return !sending; }
  bool isReceiving() override { return now_ms < busy_until; }
  float getLastSNR() const override { return 8; }
  float getLastRSSI() const override { return -80; }
};
struct Air { std::vector<Chip*> chips; };
Chip::Chip(Air& a) : air(a) { a.chips.push_back(this); }
static void inReach(Chip& a, Chip& b) { a.near.push_back(&b); b.near.push_back(&a); }

struct Parts {
  Rtc rtc;
  Rng rng;
  StaticPoolPacketManager pool{16};
  SimpleMeshTables tables;
  explicit Parts(uint32_t seed) : rng(seed) { }
};

// A person with MeshCore's companion firmware and the app
struct Person : Parts, BaseChatMesh {
  std::vector<string> got, cli;
  string exactly;   // the last message of the board, as the app shows it
  const Person* friends[2] = {};   // whose names the app knows
  uint32_t written = 0;            // the date on the last post
  int login = -1, receipts = 0, signs = 0;   // how often the board spoke for itself
  size_t had = 0;   // messages, when the login was answered
  string status;
  uint32_t ack = 0, wait = 0;
  Person(uint32_t seed, mesh::Radio& r) : Parts(seed), BaseChatMesh(r, millis_clock, rng, rtc, pool, tables) {
    self_id = mesh::LocalIdentity(&rng);
    mesh::Mesh::begin();
  }
  void onDiscoveredContact(ContactInfo&, bool, uint8_t, const uint8_t*) override { }
  // The companion's radio knows the receipts of its last eight messages (EXPECTED_ACK_TABLE_SIZE),
  // and who they are from: if one comes by flood, MeshCore tells that person the way
  struct Sent { uint32_t ack; uint8_t to[PUB_KEY_SIZE]; } expected[8] = {};
  uint8_t wrote_to[PUB_KEY_SIZE] = {};
  int sendMessage(const ContactInfo& to, uint32_t when, uint8_t attempt, const char* text, uint32_t& receipt, uint32_t& timeout) {
    memcpy(wrote_to, to.id.pub_key, PUB_KEY_SIZE);
    return BaseChatMesh::sendMessage(to, when, attempt, text, receipt, timeout);
  }
  int next_expected = 0;
  void expect() {
    Sent& s = expected[next_expected++ % 8];
    s.ack = ack;
    memcpy(s.to, wrote_to, PUB_KEY_SIZE);
  }
  ContactInfo* processAck(const uint8_t* a) override {
    for (Sent& e : expected) {
      if (e.ack && memcmp(a, &e.ack, 4) == 0) { e.ack = 0; receipts++; return lookupContactByPubKey(e.to, PUB_KEY_SIZE); }
    }
    if (!ack || memcmp(a, &ack, 4) != 0) return nullptr;
    ack = 0;
    receipts++;
    return lookupContactByPubKey(wrote_to, PUB_KEY_SIZE);
  }
  void onContactPathUpdated(const ContactInfo&) override { }
  // As our app does: the same time and text is the same message, whichever try it was
  std::vector<std::pair<uint32_t, string>> had_already;
  int twice = 0, extra_acks = 0;
  uint8_t getExtraAckTransmitCount() const override { return extra_acks; }
  void onMessageRecv(const ContactInfo& from, mesh::Packet*, uint32_t when, const char* t) override {
    std::pair<uint32_t, string> one = {when, string((const char*)from.id.pub_key, 4) + t};
    if (std::count(had_already.begin(), had_already.end(), one)) { twice++; return; }
    had_already.push_back(one);
    got.push_back(string("PLAIN ") + t);
  }
  void onCommandDataRecv(const ContactInfo&, mesh::Packet*, uint32_t, const char* t) override { cli.push_back(t); }
  void onCLICommandRecv(const ContactInfo&, mesh::Packet*, uint32_t, const char*, char*) override { }
  void onSignedMessageRecv(const ContactInfo& from, mesh::Packet*, uint32_t when, const uint8_t* who, const char* t) override {
    if (memcmp(who, from.id.pub_key, 4) == 0) {   // the board itself
      bool own = strncmp(t, "» ", 3) == 0;
      exactly = t;
      signs += own;
      return got.push_back(own ? t + 3 : t);
    }
    for (int i = 0; i < 2; i++) {
      if (!friends[i] || memcmp(who, friends[i]->self_id.pub_key, 4) != 0) continue;
      got.push_back(string(i ? "Guest: " : "Owner: ") + t);
      written = when;
      return;
    }
    CHECK(!"a post of nobody we know");
  }
  void onChannelMessageRecv(const mesh::GroupChannel&, mesh::Packet*, uint32_t, const char*) override { }
  uint8_t onContactRequest(const ContactInfo&, uint32_t, const uint8_t*, uint8_t, uint8_t*) override { return 0; }
  void onContactResponse(const ContactInfo&, const uint8_t* d, uint8_t len) override {
    CHECK(len + 2 <= 176);   // or it doesn't fit in the frame to the phone, see the companion's out_frame
    if (len >= 13 && len <= 16 && d[4] == 0) { login = d[7]; had = got.size(); }
    else status.assign((const char*)d, len);
  }
  uint32_t calcFloodTimeoutMillisFor(uint32_t air) const override { return 500 + 16 * air; }
  uint32_t calcDirectTimeoutMillisFor(uint32_t air, uint8_t len) const override { return 500 + (6 * air + 250) * ((len & 63) + 1); }
  void onSendTimeout() override { }
  TransportKey region = {};
  void sendFloodScoped(const ContactInfo& to, mesh::Packet* pkt, uint32_t delay) override {
    uint16_t codes[2] = {region.calcTransportCode(pkt), 0};
    if (region.isNull()) sendFlood(pkt, delay);
    else sendFlood(pkt, codes, delay);
  }

  mesh::Identity known;
  ContactInfo* room() { return lookupContactByPubKey(known.pub_key, PUB_KEY_SIZE); }
  void meet(const BbsMesh& b) {
    ContactInfo c = {};
    c.id = known = b.self_id;
    c.type = ADV_TYPE_ROOM;
    c.out_path_len = OUT_PATH_UNKNOWN;
    strcpy(c.name, b.prefs.name);
    CHECK(addContact(c));
  }
};

// What stays when the power goes: the files and the flash chip
static Files files;

// The power goes, or the radio restarts
static void powerCut() {
  files.powerCut();
#ifndef BBS_FILES
  the_chip.powerCut();
  bbs_chip = BbsChip();
#endif
}
static TransportKeyStore keys;
static RegionMap regions(keys);
static TransportKey usual_region = {};
mesh::LocalIdentity radio_new_identity() { static Rng rng(now_ms); return mesh::LocalIdentity(&rng); }

// The other node in the same radio, if that is a phone's, or a repeater
static const mesh::Identity *phone = nullptr, *mast_repeater = nullptr;

struct TheBoard : Parts, BbsGuest {
  explicit TheBoard(SharedRadio& r) : Parts(99), BbsGuest(the_board, r, rng, rtc, [](mesh::Packet* asked, TransportKey& scope) {
    return bbsScopeFor(regions, usual_region, asked, scope);
  }) {
    r.setGuestOn(false);
#ifdef BBS_FILES
    keepIn(&files);
#endif
    begin(&files, phone);
    relay = mast_repeater;
  }
  string order(const char* c) { char r[160] = {}; command(c, r, sizeof(r)); return r; }
};
using BoardPtr = std::unique_ptr<TheBoard>;

struct Repeater : Parts, mesh::Mesh {
  Repeater(uint32_t seed, mesh::Radio& r) : Parts(seed), mesh::Mesh(r, millis_clock, rng, rtc, pool, tables) {
    self_id = mesh::LocalIdentity(&rng);
    mesh::Mesh::begin();
  }
  // Only passes on what belongs to this region, if it has one
  TransportKey region = {};
  bool allowPacketForward(const mesh::Packet* p) override {
    return region.isNull() || !p->isRouteFlood() || (p->hasTransportCodes() && p->transport_codes[0] == region.calcTransportCode(p));
  }
};

static bool has(const string& all, const char* part) { return all.find(part) != string::npos; }

struct World {
  Air air;
  std::vector<std::function<void()>> all;
  uint32_t now() { return 1790000000 + now_ms / 1000; }
  void pass(uint32_t ms) { while (ms--) { now_ms++; for (auto& f : all) f(); } }

  // Somebody opens the room, and gets what they missed
  string comeBack(Person& p, const char* password) {
    size_t had = p.got.size();
    CHECK(logIn(p, password) >= 2);
    CHECK(p.had == had);   // nothing came before that
    pass(30000);
    string all;
    for (; had < p.got.size(); had++) all += p.got[had] + "|";
    if (getenv("SHOW")) std::cout << "    back: " << all << "\n";
    return all;
  }
  int logIn(Person& p, const char* password) {
    p.login = -1;
    p.sendLogin(*p.room(), password, p.wait);
    pass(8000);
    return p.login;
  }
  // As the app does it: once more if there is no receipt
  string ask(Person& p, const string& text) {
    size_t had = p.got.size();
    int receipts = p.receipts;
    uint32_t when = p.rtc.getCurrentTimeUnique();
    for (int i = 0; i < 3 && p.receipts == receipts; i++) {
      p.sendMessage(*p.room(), when, i, text.c_str(), p.ack, p.wait);
      pass(9000);
    }
    CHECK(p.receipts == receipts + 1);
    pass(6000);
    string all;
    for (; had < p.got.size(); had++) all += p.got[had];
    if (getenv("SHOW")) std::cout << "    > " << text << "\n    " << all << "\n";
    return all;
  }
  string manage(Person& p, const string& text) {
    p.cli.clear();
    p.sendCommandData(*p.room(), p.rtc.getCurrentTimeUnique(), 0, TXT_TYPE_CLI_DATA, text.c_str(), p.wait);
    pass(8000);
    return p.cli.empty() ? "" : p.cli.back();
  }
};

// What people do, whoever and wherever they are
static void aDay(World& w, SharedRadio& radio, BoardPtr& board, Person& owner, Person& guest) {
  for (Person* p : {&owner, &guest}) { p->friends[0] = &owner; p->friends[1] = &guest; }
  // Fresh from the box: nobody there, and the chip isn't even running
  CHECK(!board->isOn());
#ifndef BBS_FILES
  CHECK(the_chip.opened == 0);
#endif
  CHECK(w.logIn(guest, "") == -1);
  // Without a password there is no admin, also not with the one everybody knows
  CHECK(has(board->order("on"), "OK, on"));
  CHECK(w.logIn(owner, "password") == 2);
  CHECK(board->order("off") == "OK, off");
  CHECK(w.logIn(guest, "") == -1);
  // Whoever switches it on hears that the door is open
  string opened = board->order("password s3cret");
  CHECK(has(opened, "OK, on. Anybody can log in") && has(opened, "guest.password <new>") && board->isOn());

  CHECK(w.logIn(owner, "s3cret") == 3);
  CHECK(has(w.ask(owner, "hello"), "REGISTER"));
  CHECK(has(w.ask(owner, "REGISTER Olive"), "sysop"));
  // Any word lets people in, but doesn't make anybody an admin, or an admin less
  CHECK(w.logIn(owner, "s3crte") == 3);
  w.pass(180000);   // logins of people without an account are limited
  // Newcomers get the owner's own words, and always hear how to join. But only
  // once: the app logs in whenever it is opened
  CHECK(w.manage(owner, "get welcome") == ">" || w.manage(owner, "get welcome") == "> ");
  CHECK(w.manage(owner, "set welcome " + string(101, 'x')) == "Error, at most 100 letters");
  CHECK(w.manage(owner, "bbs set welcome Witaj na wzgórzu! 🌞") == "OK");
  // Who gets in with a wrong word hears that it was wrong, once for each
  const string WRONG = "You're in as a guest. That password was wrong.|";
  CHECK(w.comeBack(guest, "guest") == "Witaj na wzgórzu! 🌞\nNew here? Write REGISTER and a name|" + WRONG);
  CHECK(w.comeBack(guest, "guest") == "" && w.comeBack(guest, "s3crte") == WRONG);
  w.pass(180000);
  CHECK(w.comeBack(guest, "") == "");
  CHECK(w.manage(owner, "set welcome " + string(100, 'x')) == "OK");
  CHECK(w.ask(guest, "hello") == string(100, 'x') + "\nNew here? Write REGISTER and a name");
  CHECK(w.manage(owner, "set welcome") == "OK" && !files.exists("/bbs_welcome"));
  CHECK(w.ask(guest, "hello?") == "New here? Write REGISTER and a name, like REGISTER anna");
  CHECK(w.comeBack(guest, "") == "");
  CHECK(w.manage(owner, "set welcome Witaj!") == "OK");
  owner.got.clear();
  CHECK(has(w.ask(guest, "REGISTER Gus"), "admin has to add you"));
  CHECK(has(w.ask(guest, "N"), "admin has to add you"));
  // The owner hears about it without asking, and answers with one word
  w.pass(5000);
  CHECK(owner.got.size() == 1 && has(owner.got[0], "Gus wants to read and write here. To allow it: ADD Gus guest (or permguest, user, admin). To ban: BAN Gus"));
  guest.got.clear();
  CHECK(w.ask(owner, "ADD Gus") == "Gus is a guest now, and can read and write.");
  w.pass(5000);
  CHECK(guest.got.size() == 1 && has(guest.got[0], "You're in as a guest. Just write"));
  // Both are in the room: what one writes reaches the other, in their name
  owner.got.clear();
  uint32_t wrote = w.now();
  CHECK(w.ask(guest, "Anybody on the hill today?") == "");
  w.pass(5000);
  CHECK(owner.got.size() == 1 && owner.got[0] == "Guest: Anybody on the hill today?");
  CHECK(owner.written >= wrote && owner.written <= wrote + 60);
  CHECK(has(w.ask(owner, "N"), "Nothing new"));   // so the receipt arrived
  guest.got.clear();
  int spoke = guest.signs, answered = owner.signs;
  CHECK(w.ask(owner, "M Gus See you there") == "Kept for Gus.");
  w.pass(5000);
  CHECK(guest.signs == spoke && owner.signs == answered + 1);
  CHECK(guest.got.size() == 1 && guest.got[0] == "Owner: Private: See you there\nTo answer: M Olive ...");
  // Hours later it comes when they are back, with the date it was written
  w.pass(2 * 3600000);
  guest.got.clear();
  wrote = w.now();
  CHECK(w.ask(owner, "Soup is on at six") == "");
  w.pass(3 * 3600000);
  CHECK(guest.got.empty());
  CHECK(w.comeBack(guest, "") == "Owner: Soup is on at six|");
  CHECK(guest.written >= wrote && guest.written <= wrote + 60);
  CHECK(w.comeBack(guest, "") == "");
  // With the room open, which the app says now and then, it comes at once
  guest.got.clear();
  for (int i = 0; i < 6; i++) {
    uint32_t tag;
    guest.sendRequest(*guest.room(), 2, tag, guest.wait);
    w.pass(20 * 60000);
  }
  CHECK(guest.got.empty());
  CHECK(w.ask(owner, "Soup is gone") == "");
  w.pass(5000);
  CHECK(guest.got.size() == 1 && guest.got[0] == "Owner: Soup is gone");

  // Starting over, as after tidying up, forgets nothing
  w.pass(20000);
  BbsStore again;
#ifdef BBS_FILES
  again.use(&files);
#endif
  CHECK(again.open(8));
  w.pass(5000);
  CHECK(has(w.ask(owner, "R"), "Anybody on the hill"));
  CHECK(has(w.ask(owner, "H"), ", NEWROOM. Type H cmd"));

  // Managing it from the app, and nobody else can
  CHECK(w.manage(owner, "set name Hill board") == "OK");
  CHECK(string(board->prefs.name) == "Hill board");
  CHECK(w.manage(owner, "01|get name") == "01|> Hill board");
  CHECK(w.manage(owner, "01|bbs get name") == "01|> Hill board");
  CHECK(w.manage(guest, "password mine") == "");
  // The app's page for the owner's address, which has 119 bytes and | between lines
  CHECK(w.manage(owner, "02|get owner.info") == "02|> ");
  CHECK(w.manage(owner, "set owner.info " + string(120, 'x')) == "Error, at most 119 letters");
  CHECK(w.manage(owner, "set owner.info " + string(119, 'x')) == "OK" && w.manage(owner, "03|get owner.info") == "03|> " + string(119, 'x'));
  CHECK(w.manage(owner, "set owner.info") == "OK" && !files.exists("/bbs_owner"));
  CHECK(w.manage(owner, "set owner.info Olive|olive@example.org") == "OK");
  // What a board doesn't have gets MeshCore's own words, not a list of commands
  CHECK(w.manage(owner, "04|get radio") == "04|??: radio" && w.manage(owner, "set lat 53.1") == "unknown config: lat 53.1");
  CHECK(has(w.manage(owner, "clock"), "Unknown command"));
  CHECK(w.ask(guest, ".AD") == "Available cmds: M, R, D, PING, MESH. Type H cmd to learn more, like H M");
  uint32_t tag;
  // Anybody who got in can ask who runs the board, without an account
  guest.status.clear();
  guest.sendRequest(*guest.room(), 7, tag, guest.wait);
  w.pass(5000);
  CHECK(guest.status.size() > 4 && memcmp(guest.status.data(), &tag, 4) == 0 && has(guest.status, "\nOlive|olive@example.org"));
  // As long as all of that can be, by flood and directly
  string name = board->prefs.name;
  CHECK(w.manage(owner, "set name " + string(31, 'n')) == "OK" && w.manage(owner, "set owner.info " + string(90, 'x') + "łłłłłłłłłłłłłł") == "OK");
  for (bool flood : {false, true}) {
    uint8_t way = guest.room()->out_path_len;
    if (flood) guest.room()->out_path_len = OUT_PATH_UNKNOWN;
    guest.status.clear();
    w.pass(2000);
    guest.sendRequest(*guest.room(), 7, tag, guest.wait);
    w.pass(8000);
    CHECK(guest.status.size() > 140 && mesh::validUtf8PrefixLength(guest.status.c_str() + 4, 200) == strlen(guest.status.c_str() + 4));
    CHECK(guest.status.find(string(31, 'n') + "\n" + string(90, 'x')) != string::npos);
    if (!flood) guest.room()->out_path_len = way;
  }
  CHECK(w.manage(owner, "set name " + name) == "OK" && w.manage(owner, "set owner.info Olive|olive@example.org") == "OK");
  owner.sendRequest(*owner.room(), 1, tag, owner.wait);
  w.pass(8000);
  CHECK(owner.status.size() >= 60 && (uint8_t)owner.status[4] == (3900 & 255));

  // A new password takes the old rights away, and a private board stays private
  CHECK(w.manage(owner, "password other") == "OK");
  CHECK(w.manage(owner, "set name Mine") == "");
  CHECK(!has(w.ask(owner, "H"), ", NEWROOM. Type H cmd"));
  CHECK(w.logIn(owner, "other") == 3);
  CHECK(has(w.ask(owner, "H"), ", NEWROOM. Type H cmd"));
  CHECK(w.manage(owner, "set guest.password friends") == "OK");
#ifndef BBS_FILES
  CHECK(w.manage(owner, "set save 30") == "This board saves everything at once" && w.manage(owner, "get save") == "This board saves everything at once");
#endif
  CHECK(has(w.manage(owner, "help"), "save.volts") && has(w.manage(owner, "help"), "admin page."));

  // The power goes, and comes back
  w.pass(3601000);
  powerCut();
  mesh::Identity key = board->self_id;
  int writes = files.writes;
  board.reset();
  board.reset(new TheBoard(radio));
  CHECK(board->isOn() && board->self_id.matches(key) && string(board->prefs.name) == "Hill board");
  // Whoever has an account can go on without logging in, or without the password
  CHECK(has(w.ask(guest, "R"), "Anybody on the hill"));
  CHECK(w.logIn(guest, "") == 2 && w.logIn(guest, "wrong") == -1);
  CHECK(w.logIn(guest, "friends") == 2);
  CHECK(w.logIn(owner, "other") == 3);
  CHECK(w.manage(owner, "get welcome") == "> Witaj!");
  CHECK(w.manage(owner, "get owner.info") == "> Olive|olive@example.org");
  CHECK(has(w.ask(owner, "H"), ", NEWROOM. Type H cmd"));
  CHECK(board->order("off") == "OK, off");
  powerCut();
  board.reset();
  board.reset(new TheBoard(radio));
  CHECK(!board->isOn());
  CHECK(board->order("on") == "OK, on");
  CHECK(files.writes == writes + 2);
}

// Then it keeps quiet
static void quiet(World& w, int& sent) {
  w.pass(60000);
  int before = sent;
  woken = 0;
#ifndef BBS_FILES
  int uses = the_chip.uses;
#endif
  w.pass(1800000);
  CHECK(sent == before);
  CHECK(woken >= 29 && woken <= 40);   // once a minute
#ifndef BBS_FILES
  CHECK(the_chip.uses == uses && !the_chip.connected);
  CHECK(the_chip.opened > 5 && the_chip.misuses == 0);
#endif
}

static void inAHandheld(bool far, bool region = false) {
  World w;
  Chip mine(w.air), theirs(w.air), middle(w.air);
  SharedRadio radio(mine, true);
  Person owner(1, radio.host), guest(2, theirs);
  phone = &owner.self_id;
  BoardPtr board(new TheBoard(radio));
  Repeater repeater(3, middle);
  TransportKey middle_region;
  if (far) { inReach(mine, middle); inReach(middle, theirs); } else inReach(mine, theirs);
  w.all = {[&] { owner.loop(); }, [&] { if (board) board->loop(62.5, 8); }, [&] { guest.loop(); }};
  if (far) w.all.push_back([&] { repeater.loop(); });
  owner.meet(*board);
  guest.meet(*board);
  if (region) {
    keys.getAutoKeyFor(1, "#test", middle_region);
    guest.region = repeater.region = usual_region = middle_region;
    regions.putRegion("test", 0)->flags = 0;
  }
  aDay(w, radio, board, owner, guest);
  if (!far) {
    // Somebody announces themselves: one check for the whole radio is enough
    int before = signatures_checked;
    guest.sendZeroHop(guest.createSelfAdvert("Gus"));
    w.pass(5000);
    CHECK(has(board->order("heard"), "CR8 8dB 0m"));
    guest.sendFlood(guest.createSelfAdvert("Gus"));
    w.pass(5000);
    CHECK(signatures_checked == before + 2);
  }
  CHECK(guest.room()->out_path_len == (far ? 1 : 0));
  // Those in direct reach: whoever announced themselves, or the repeater that passed it on
  if (far) {
    CHECK(board->order("heard") == "> nobody yet");
    if (region) guest.sendFloodScoped(*guest.room(), guest.createSelfAdvert("Gus"), 0);
    else guest.sendFlood(guest.createSelfAdvert("Gus"));
    w.pass(5000);
  }
  char who[16];
  snprintf(who, sizeof(who), "%02X CR8 8dB ", (far ? repeater.self_id : guest.self_id).pub_key[0]);
  CHECK(has(board->order("heard"), who) && !has(board->order("heard"), ","));
  quiet(w, mine.sent);
  // The phone and the board in its own radio don't need the air
  int before = mine.sent;
  CHECK(w.logIn(owner, "other") == 3);
  CHECK(w.ask(owner, "Only for those who come by") == "");
  CHECK(w.manage(owner, "get name") == "> Hill board");
  CHECK(mine.sent == before);
  CHECK(w.comeBack(guest, "friends") == "Owner: Only for those who come by|" && mine.sent > before);
  // Whom the phone in this radio writes to doesn't have to be there either. The board hears
  // what its own radio sends
  for (auto pair : {std::pair<Person*, Person*>{&owner, &guest}, {&guest, &owner}}) {
    ContactInfo n = {};
    n.id = pair.second->self_id;
    n.type = ADV_TYPE_CHAT;
    n.out_path_len = OUT_PATH_UNKNOWN;
    strcpy(n.name, "somebody");
    CHECK(pair.first->addContact(n));
  }
  theirs.deaf = true;
  CHECK(owner.sendMessage(*owner.lookupContactByPubKey(guest.self_id.pub_key, PUB_KEY_SIZE), owner.rtc.getCurrentTimeUnique(), 0, "From radio to radio", owner.ack, owner.wait) != MSG_SEND_FAILED);
  w.pass(60000);
  theirs.deaf = false;
  guest.tables = SimpleMeshTables();
  repeater.tables = SimpleMeshTables();
  w.pass(1000);
  w.logIn(guest, "friends");
  w.pass(120000);
  CHECK(std::count(guest.got.begin(), guest.got.end(), "PLAIN From radio to radio") == 1);
  CHECK(mine.mistakes == 0);
}

#ifdef BBS_FILES
// The owner only has the radio and its menu
static void fromTheMenu() {
  World w;
  Chip mine(w.air);
  SharedRadio radio(mine, true);
  Person owner(1, radio.host);
  phone = &owner.self_id;
  BoardPtr board(new TheBoard(radio));
  w.all = {[&] { owner.loop(); }, [&] { board->loop(62.5, 8); }};
  CHECK(board->toggle() && board->isOn() && strlen(board->prefs.password) == 6);
  w.pass(1000);
  owner.known = board->self_id;
  CHECK(owner.room() && owner.room()->type == ADV_TYPE_ROOM && string(owner.room()->name) == board->prefs.name);
  CHECK(w.logIn(owner, board->prefs.password) == 3);
  CHECK(has(w.ask(owner, "REGISTER Olive"), "sysop"));

  // More than fits: the oldest go, the newest stay
  for (int i = 1; i <= 150; i++) CHECK(w.ask(owner, string(80, 'x') + " number " + std::to_string(i)) == "");
  w.pass(70000);
  // Not once for every message
  CHECK(files.saves["/bbs.log"] <= 12);
  size_t size = files.all["/bbs.log"].size();
  CHECK(size > BBS_LOG_BYTES / 2 && size <= BBS_LOG_BYTES + 1000 && !files.exists("/bbs.new"));
  CHECK(has(w.ask(owner, "R"), "number 150") && !has(w.ask(owner, "R 1"), "number 1"));
  CHECK(has(w.ask(owner, "H"), ", NEWROOM. Type H cmd"));
  // The power goes between the last two steps of tidying up
  bbs_files[0]->close();
  files.rename("/bbs.log", "/bbs.new");
  string password = board->prefs.password;
  board.reset();
  board.reset(new TheBoard(radio));
  CHECK(w.logIn(owner, password.c_str()) == 3);
  CHECK(has(w.ask(owner, "R"), "number 150"));

  CHECK(board->toggle() && !board->isOn());
  CHECK(board->toggle() && password == board->prefs.password);

  // A power cut only undoes what came after the last save
  auto cut = [&](const char* text) {
    powerCut();
    BbsStore again;
    again.use(&files);
    CHECK(again.open(9));
    w.pass(3000);
    return has(w.ask(owner, "R"), text);
  };
  CHECK(w.logIn(owner, password.c_str()) == 3);
  auto post = [&](const char* text) { CHECK(w.ask(owner, text) == ""); };
  const int MINUTE = 60000;
  w.pass(61 * MINUTE);
  CHECK(w.manage(owner, "get save") == "> after 60 min, or 10 min below 3.50 V");
  post("no hurry");
  w.pass(50 * MINUTE);
  CHECK(!cut("no hurry"));
  post("in time");
  w.pass(61 * MINUTE);
  CHECK(cut("in time"));
  // A low battery makes it hurry, also with what has been waiting
  the_board.battery = 3400;
  post("nearly empty");
  w.pass(8 * MINUTE);
  CHECK(!cut("nearly empty"));
  post("low battery");
  w.pass(12 * MINUTE);
  CHECK(cut("low battery"));
  the_board.battery = 3600;
  post("waiting");
  w.pass(30 * MINUTE);
  the_board.battery = 3490;
  w.pass(2 * MINUTE);
  CHECK(cut("waiting"));
  // All three are the owner's to choose
  the_board.battery = 3600;
  CHECK(w.manage(owner, "set save.volts 3,7") == "OK" && w.manage(owner, "set save.low 3") == "OK" && w.manage(owner, "set save 120") == "OK");
  post("chosen");
  w.pass(5 * MINUTE);
  CHECK(cut("chosen"));
  the_board.battery = 3710;
  post("two hours");
  w.pass(100 * MINUTE);
  CHECK(!cut("two hours"));
  for (const char* odd : {"set save", "set save ", "set save 1h", "set save 1.5", "set save 241", "set save -1", "set save 99999999999", "set save.low x", "set save.low 300",
                          "set save.volts 37", "set save.volts 2.9", "set save.volts 3.5V", "set save.volts", "set save.volts 0"}) CHECK(w.manage(owner, odd) != "OK");
  board.reset();
  board.reset(new TheBoard(radio));
  CHECK(w.logIn(owner, password.c_str()) == 3);
  CHECK(w.manage(owner, "get save") == "> after 120 min, or 3 min below 3.70 V");
  the_board.battery = 3900;
  post("switched off");
  board->save();
  CHECK(cut("switched off"));
  CHECK(w.manage(owner, "set save 0") == "OK");
  post("at once");
  CHECK(cut("at once"));
  w.pass(700000);
  CHECK(mine.sent == 0);   // all of this without a single transmission

  // Settings from before there was a choice: 2 + 64 bytes, or one more
  for (string old : {string("\1\1"), string("\2\1")}) {
    string all = old + string(board->prefs.name, 32) + string(board->prefs.password, 16) + string(board->prefs.guest_password, 16);
    if (old[0] == 2) all += '\12';
    string name = board->prefs.name;
    board.reset();
    files.all["/bbs_prefs"] = files.safe["/bbs_prefs"] = all;
    board.reset(new TheBoard(radio));
    CHECK(board->isOn() && name == board->prefs.name && password == board->prefs.password);
    CHECK(w.logIn(owner, password.c_str()) == 3);
    CHECK(w.manage(owner, "get save") == "> after 60 min, or 10 min below 3.50 V");
  }
  // And from before commands from the admin page had a date
  CHECK(w.manage(owner, "set user.password ourhouse") == "OK");
  string before = files.all["/bbs_prefs"].substr(0, 2 + offsetof(BbsPrefs, managed));
  before[0] = 4;
  board.reset();
  files.all["/bbs_prefs"] = files.safe["/bbs_prefs"] = before;
  board.reset(new TheBoard(radio));
  CHECK(board->isOn() && string(board->prefs.user_password) == "ourhouse" && board->prefs.managed == 0);
  CHECK(w.logIn(owner, password.c_str()) == 3 && w.manage(owner, "set save 60") == "OK" && board->prefs.managed > 0);
  // Half a file is no settings at all
  string half = files.all["/bbs_prefs"].substr(0, 40);
  board.reset();
  files.all["/bbs_prefs"] = files.safe["/bbs_prefs"] = half;
  board.reset(new TheBoard(radio));
  CHECK(!board->isOn() && !board->prefs.password[0] && board->prefs.save_minutes == 60 && board->prefs.low_battery == 3500);
}
#else
static void aSlowChip(World& w, Person& guest) {
  // Should the chip not answer at once, nothing is lost
  CHECK(w.logIn(guest, "friends") == 2);
  the_chip.failures = 1;
  CHECK(w.ask(guest, "Did this arrive?") == "" && the_chip.failures == 0);
  CHECK(has(w.ask(guest, "R"), "Did this arrive?"));
  CHECK(the_chip.misuses == 0);
}
#endif
static void whoWeHear() {
  BbsHeard list;
  char r[150];
  auto hear = [&](uint8_t route, uint8_t kind, std::vector<uint8_t> rest, float snr) {
    rest.insert(rest.begin(), kind << PH_TYPE_SHIFT | route);
    list.note(rest.data(), rest.size(), snr, 5, now_ms);
    list.print(r, sizeof(r), now_ms + 125000);
    return string(r);
  };
  // Neither the way ahead nor a question says who sent it
  CHECK(hear(ROUTE_TYPE_DIRECT, PAYLOAD_TYPE_TXT_MSG, {1, 0xAA, 1, 2, 3}, 1) == "> nobody yet");
  CHECK(hear(ROUTE_TYPE_DIRECT, PAYLOAD_TYPE_CONTROL, {0, 0x80, 4, 1, 2, 3, 4, 0xBB, 0}, 1) == "> nobody yet");
  CHECK(hear(ROUTE_TYPE_DIRECT, PAYLOAD_TYPE_CONTROL, {0, 0x92, 4, 1, 2, 3, 4, 0xDE, 0xDF}, -7.5) == "> DE CR5 -7dB 2m");
  CHECK(hear(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_TXT_MSG, {2, 0x3B, 0xC1, 1, 2, 3}, 4) == "> C1 CR5 4dB 2m, DE CR5 -7dB 2m");
  for (uint8_t i = 1; i <= 12; i++) hear(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_TXT_MSG, {1, i, 1, 2, 3}, 4);
  CHECK(has(r, "> 0C ") && has(r, " 05 ") && !has(r, " 04 ") && !has(r, "DE"));
}

static void inARepeater() {
  whoWeHear();
  World w;
  Chip mast(w.air), one(w.air), two(w.air);
  SharedRadio radio(mast, false);
  Repeater repeater(3, radio.host);
  mast_repeater = &repeater.self_id;
  BoardPtr board(new TheBoard(radio));
  Person owner(1, one), guest(2, two);
  inReach(mast, one);
  inReach(mast, two);
  w.all = {[&] { repeater.loop(); }, [&] { if (board) board->loop(62.5, 8); }, [&] { owner.loop(); }, [&] { guest.loop(); }};
  owner.meet(*board);
  guest.meet(*board);
  aDay(w, radio, board, owner, guest);
  quiet(w, mast.sent);
#ifndef BBS_FILES
  aSlowChip(w, guest);
#endif
  CHECK(mast.mistakes == 0);
}

// An app on a phone: it asks the board through a radio with MeshCore's own firmware, and
// again until there is an answer. See meshbbs-nano's docs/SYNC.md
struct Phone {
  World& w;
  Person& p;
  Chip &chip, &board;
  int asked = 0, lost = 0;
  uint32_t dice = 5;
  string ask(string q) {
    q.insert(0, 1, 0x42);
    for (;;) {
      // Three in ten get lost, on the way there or back
      dice = dice * 1103515245 + 12345;
      bool there = (dice >> 16) % 100 < 16, back = !there && (dice >> 20) % 100 < 17;
      asked++;
      lost += there || back;
      p.status.clear();
      uint32_t tag, wait;
      chip.deaf = back;
      board.deaf = there;
      CHECK(p.sendRequest(*p.room(), (const uint8_t*)q.data(), q.size(), tag, wait) != MSG_SEND_FAILED);
      w.pass(6000);
      chip.deaf = board.deaf = false;
      if (p.status.size() > 4 && memcmp(p.status.data(), &tag, 4) == 0) return p.status.substr(4);
      CHECK(asked < 500);
      if (asked >= 500) return "";
    }
  }
  static uint32_t var(const string& a, size_t& at) {
    uint32_t v = 0;
    for (int i = 0; at < a.size(); i += 7) {
      uint8_t b = a[at++];
      v |= (b & 0x7Fu) << i;
      if (b < 0x80) break;
    }
    return v;
  }
  /** \brief  Every text in a room, the newest first. */
  std::vector<string> all(uint8_t room) {
    std::vector<string> texts;
    for (uint32_t to = 0;;) {
      string q = {2, (char)room, 3};
      uint32_t v = to;
      do q += (char)((v & 0x7F) | (v > 0x7F ? 0x80 : 0)); while (v >>= 7);
      q += '\0';
      string a = ask(q);
      CHECK(a[0] == 2);
      if (a[0] != 2) return texts;
      uint32_t id = 0;
      for (size_t at = 2; at < a.size();) {
        uint32_t step = var(a, at);
        if (!step) break;
        id = id ? id - step : step;
        at++;               // by whom
        var(a, at);         // when
        uint8_t n = a[at++];
        CHECK(n > 0);
        bool cut = n == 255;
        if (cut) n = a[at++];
        string text = a.substr(at, n);
        at += n;
        if (cut) {
          string more = {3};
          uint32_t v = id;
          do more += (char)((v & 0x7F) | (v > 0x7F ? 0x80 : 0)); while (v >>= 7);
          string b = ask(more + (char)n);
          CHECK(b[0] == 3);
          text += b.substr(2, (uint8_t)b[1] - n);
          CHECK(text.size() == (uint8_t)b[1]);
        }
        texts.push_back(text);
      }
      if (!a[1]) return texts;
      to = id - 1;
    }
  }
};

// Users get their messages without doing anything, whatever happens in between
static void aMailbox() {
  World w;
  Chip mast(w.air), one(w.air), two(w.air), many(w.air);
  SharedRadio radio(mast, false);
  Repeater repeater(3, radio.host);
  mast_repeater = &repeater.self_id;
  BoardPtr board(new TheBoard(radio));
  Person owner(1, one), user(2, two);
  Person* stranger = nullptr;
  for (Person* p : {&owner, &user}) { p->friends[0] = &owner; p->friends[1] = &user; }
  for (Chip* c : {&one, &two, &many}) inReach(mast, *c);
  w.all = {[&] { repeater.loop(); }, [&] { if (board) board->loop(62.5, 8); }, [&] { owner.loop(); }, [&] { user.loop(); }, [&] { if (stranger) stranger->loop(); }};
  auto restart = [&] {
    powerCut();
    board.reset();
    board.reset(new TheBoard(radio));
  };
  owner.meet(*board);
  user.meet(*board);
  CHECK(has(board->order("password s3cret"), "OK, on. Anybody"));
  CHECK(w.logIn(owner, "s3cret") == 3 && has(w.ask(owner, "REGISTER Olive"), "sysop"));
  CHECK(has(w.ask(owner, ".P Casa"), "Only users see it"));
  CHECK(w.manage(owner, "set user.password ourhouse") == "OK" && w.manage(owner, "get user.password") == "> ourhouse");
  CHECK(w.manage(owner, "set guest.password friends") == "OK");
  CHECK(has(w.manage(owner, "help"), "user.password") && has(w.manage(owner, "help"), "admin page."));
  // The password for users is enough, nobody has to approve them
  CHECK(w.logIn(user, "ourhouse") == 2);
  CHECK(has(w.ask(user, "REGISTER Uma"), "Just write"));
  CHECK(has(w.ask(user, "W"), "Uma in Casa"));

  // Hours after anybody did something it still comes at once
  w.pass(5 * 3600000);
  user.got.clear();
  CHECK(w.ask(owner, "Soup is on at six") == "");
  w.pass(5000);
  CHECK(user.got.size() == 1 && user.got[0] == "Owner: Soup is on at six");

  // The radio is off for a while. Nobody does anything, and it comes
  user.got.clear();
  two.deaf = true;
  CHECK(w.ask(owner, "Bring a spoon") == "");
  w.pass(1800000);
  two.deaf = false;
  w.pass(3600000);
  CHECK(user.got.size() == 1 && user.got[0] == "Owner: Bring a spoon");

  // The power goes. Nobody logs in again, and both can write and receive
  owner.got.clear();
  user.got.clear();
  CHECK(w.ask(user, "On my way") == "");
  w.pass(1200000);
  CHECK(w.ask(owner, "Hurry up") == "");
  w.pass(5000);
  CHECK(owner.got.size() == 1 && user.got.size() == 1);
  restart();
  w.pass(2000);
  CHECK(w.ask(owner, "The light was out") == "");
  w.pass(5000);
  CHECK(user.got.size() == 2 && user.got[1] == "Owner: The light was out");
  CHECK(w.ask(user, "Here too") == "");
  w.pass(5000);
  CHECK(owner.got.size() == 2 && owner.got[1] == "Guest: Here too");
  // But nobody is an admin without the password
  CHECK(w.manage(owner, "get name") == "" && w.logIn(owner, "s3cret") == 3 && w.manage(owner, "get name") != "");

  // Somebody recorded a message, and sends it again after a restart
  string raw;
  uint32_t tries = 0;
  user.sendMessage(*user.room(), user.rtc.getCurrentTimeUnique(), 0, "Said once", tries, user.wait);
  while (raw.empty()) { w.pass(1); if (two.sending) raw = two.out; }
  w.pass(8000);
  w.pass(1200000);
  CHECK(w.ask(owner, "Something newer") == "");
  w.pass(5000);
  restart();
  w.pass(5000);
  size_t had = owner.got.size();
  mast.in.push_back(raw);
  w.pass(20000);
  CHECK(owner.got.size() == had);
  CHECK(w.ask(user, "PING").find("pong") == 0);   // while the real one still gets through

  // The same with commands, which leave no message: letting somebody in who was
  // thrown out right after, and the power goes at once. Also with the login
  Person eva(50, many);
  stranger = &eva;
  eva.meet(*board);
  auto record = [&](Chip& chip, const std::function<void()>& what) {
    string raw;
    what();
    while (raw.empty()) { w.pass(1); if (chip.sending) raw = chip.out; }
    w.pass(8000);
    return raw;
  };
  w.pass(200000);
  CHECK(w.logIn(owner, "s3cret") == 3 && has(w.ask(owner, ".A Uma"), "Done"));
  CHECK(w.logIn(eva, "friends") == 2 && has(w.ask(eva, "REGISTER Eva"), "admin has to add you"));
  string came = record(two, [&] { user.sendLogin(*user.room(), "ourhouse", user.wait); });
  string let_in = record(two, [&] { user.sendMessage(*user.room(), user.rtc.getCurrentTimeUnique(), 0, "V Eva", tries, user.wait); });
  CHECK(has(w.ask(eva, "W"), "Eva in Lobby"));
  CHECK(has(w.ask(user, "BAN Eva"), "Eva is banned.") && w.ask(eva, "W") == "");
  restart();
  w.pass(5000);
  for (const string& r : {let_in, came, let_in}) {
    mast.in.push_back(r);
    w.pass(15000);
  }
  CHECK(w.logIn(owner, "s3cret") == 3 && has(w.ask(owner, "U"), "Eva banned"));
  CHECK(w.logIn(user, "ourhouse") == 2 && has(w.ask(user, "P"), "Waiting"));   // while the real one goes on
  CHECK(has(w.ask(owner, "V Uma"), "Done"));   // an ordinary user again
  stranger = nullptr;
  w.pass(200000);

  // Nor with choosing a room. Otherwise what a user writes next is for everybody
  string to_all = record(two, [&] { user.sendMessage(*user.room(), user.rtc.getCurrentTimeUnique(), 0, "C Lobby", tries, user.wait); });
  CHECK(has(w.ask(user, "C Casa"), "Casa"));
  restart();
  w.pass(5000);
  mast.in.push_back(to_all);
  w.pass(15000);
  CHECK(has(w.ask(user, "W"), "Uma in Casa"));

  // Nor from the admin page, also for an admin without an account
  Person boss(51, many);
  stranger = &boss;
  boss.meet(*board);
  w.pass(200000);
  CHECK(w.logIn(boss, "s3cret") == 3);
  string in_again = record(many, [&] { boss.sendLogin(*boss.room(), "s3cret", boss.wait); });
  string weak = record(many, [&] { boss.sendCommandData(*boss.room(), boss.rtc.getCurrentTimeUnique(), 0, TXT_TYPE_CLI_DATA, "set user.password old", boss.wait); });
  CHECK(w.logIn(owner, "s3cret") == 3 && w.manage(owner, "get user.password") == "> old");
  CHECK(w.manage(boss, "set user.password ourhouse") == "OK");
  restart();
  w.pass(5000);
  for (const string& r : {in_again, weak}) {
    mast.in.push_back(r);
    w.pass(15000);
  }
  CHECK(w.logIn(owner, "s3cret") == 3 && w.manage(owner, "get user.password") == "> ourhouse");
  CHECK(w.logIn(boss, "s3cret") == 3 && w.manage(boss, "set user.password ourhouse") == "OK");
  // Clocks that were years ahead. The owner has a way out at the radio itself
  user.sendMessage(*user.room(), 4000000000, 0, "From the future", tries, user.wait);
  boss.sendCommandData(*boss.room(), 4000000000, 0, TXT_TYPE_CLI_DATA, "set user.password ourhouse", boss.wait);
  w.pass(8000);
  CHECK(board->prefs.managed == 4000000000);
  restart();
  w.pass(5000);
  CHECK(w.logIn(boss, "s3cret") == 3 && w.manage(boss, "get name") == "");
  int receipts = user.receipts;
  user.sendMessage(*user.room(), user.rtc.getCurrentTimeUnique(), 0, "W", tries, user.wait);
  w.pass(8000);
  CHECK(user.receipts == receipts && w.logIn(user, "ourhouse") == -1);
  CHECK(has(board->order("clock"), "OK") && board->prefs.managed < 1800000000);
  CHECK(w.manage(boss, "get name") != "" && w.logIn(user, "ourhouse") == 2 && has(w.ask(user, "W"), "Uma in Casa"));
  restart();
  w.pass(5000);
  CHECK(has(w.ask(user, "W"), "Uma in Casa") && w.logIn(boss, "s3cret") == 3 && w.manage(boss, "get name") != "");
  stranger = nullptr;
  w.pass(200000);

  // Trying passwords doesn't get anybody far, also if they are known here
  for (int i = 0; i < 12; i++) CHECK(w.logIn(user, "guess") == -1);
  CHECK(w.logIn(user, "ourhouse") == -1 && w.logIn(user, "") == 2);
  w.pass(3600000);
  CHECK(w.logIn(user, "ourhouse") == 2);
  // Nor where any word gets an answer: after a few, even the right one is just a word
  CHECK(w.logIn(owner, "s3cret") == 3 && w.manage(owner, "set guest.password") == "OK");
  for (int i = 0; i < 12; i++) CHECK(w.logIn(user, "guess") == 2);
  user.got.clear();
  CHECK(w.comeBack(user, "s3cret") == "Too many wrong passwords. Try again in an hour.|" && w.comeBack(user, "s3cret") == "");
  CHECK(w.manage(owner, "set guest.password friends") == "OK");
  w.pass(3600000);

  // A crowd that doesn't belong here
  std::vector<std::unique_ptr<Person>> crowd;
  int in = 0;
  for (int i = 0; i < 40; i++) {
    crowd.emplace_back(new Person(100 + i, many));
    stranger = crowd.back().get();
    stranger->meet(*board);
    CHECK(i > 0 || w.logIn(*stranger, "") == -1);
    in += w.logIn(*stranger, "friends") >= 0;
  }
  CHECK(in >= 3 && in <= 12);
  // The old password is worth nothing once there is a new one
  w.pass(200000);
  CHECK(w.logIn(*stranger, "ourhouse") == 2);
  CHECK(w.logIn(owner, "s3cret") == 3);
  CHECK(w.manage(owner, "set user.password newhouse") == "OK");
  CHECK(has(w.ask(*stranger, "REGISTER Eve"), "admin has to add you"));
  stranger = nullptr;
  user.got.clear();
  CHECK(w.ask(owner, "Who was that?") == "");
  w.pass(5000);
  CHECK(user.got.size() == 1 && user.got[0] == "Owner: Who was that?");
  CHECK(has(w.ask(user, "W"), "Uma in Casa"));

  // One of us asks for more than anybody needs, for two hours
  w.pass(3600000);
  uint32_t before = mast.aired;
  for (int i = 0; i < 2 * 60 * 20; i++) {
    uint32_t tag;
    user.sendRequest(*user.room(), 1, tag, user.wait);
    w.pass(3000);
  }
  uint32_t used = mast.aired - before;
  CHECK(used > 60000 && used <= 36000 + 2 * 72000 + 1000);
  w.pass(1800000);
  CHECK(has(w.ask(user, "W"), "Uma in Casa"));

  // Tidying up in between loses nothing, and nobody has to come back
  auto tidy = [&] {
#ifndef BBS_FILES
    CHECK(has(board->order("tidy"), "OK, now"));
    w.pass(1);
#endif
  };
  user.got.clear();
  two.deaf = true;
  CHECK(w.ask(owner, "Last one") == "");
  w.pass(60000);
  tidy();
  two.deaf = false;
  w.pass(60000);
  CHECK(user.got.size() == 1 && user.got[0] == "Owner: Last one");
  CHECK(has(w.ask(user, "R"), "Who was that?") && has(w.ask(owner, "U"), "Uma user, 0d"));
#ifndef BBS_FILES
  // What the log has left goes in small steps, so that the radio never waits long
  auto halves = [] {
    const size_t half = ((2 << 20) - 16384) / 2;
    int n = 0;
    for (size_t at : {size_t(0), half}) n += std::any_of(&the_chip.all[at], &the_chip.all[at] + half, [](uint8_t b) { return b != 0xFF; });
    return n;
  };
  w.pass(60000);
  CHECK(halves() == 1 && !the_chip.connected);
  int before_it = the_chip.uses;
  tidy();
  CHECK(halves() == 2);
  CHECK(the_chip.uses - before_it < 300);   // looking at the whole chip alone would be 1000
  int most = 0, steps = 0;
  for (; halves() == 2 && steps < 60000; steps++) {
    int erased = the_chip.erased, uses = the_chip.uses;
    w.pass(1);
    CHECK(the_chip.erased - erased <= 1);
    most = std::max(most, the_chip.uses - uses);
  }
  CHECK(halves() == 1 && most <= 10);
  CHECK(has(w.ask(user, "R"), "Who was that?"));

  // On 2026-12-30 the real chip lost everything at every restart, before anything was
  // cleaned and after
  for (int i = 0; i < 4; i++) {
    if (i % 2) tidy();
    if (i > 1) w.pass(120000);
    restart();
    CHECK(has(w.ask(user, "R"), "Who was that?") && has(board->order("chip"), "4 accounts, 0 errors"));
  }
  // A chip that doesn't answer at all may still have everything
  std::vector<uint8_t> all = the_chip.all;
  powerCut();
  board.reset();
  the_chip.failures = 1000;
  board.reset(new TheBoard(radio));
  CHECK(!board->isOn() && the_chip.all == all);
  the_chip.failures = 0;
  restart();
  CHECK(board->isOn() && has(w.ask(user, "R"), "Who was that?"));
  string chip = board->order("chip");
  CHECK(chip.find("> chip 856015, 2048 KB, log 1 of 1016 KB in half ") == 0 && has(chip, "4 accounts, 0 errors"));
  CHECK(the_chip.misuses == 0);
#endif
  // The same messages for an app on a new phone, though three in ten packets get lost
  Phone phone{w, user, two, mast};
  string hello = phone.ask({1, 0});
  CHECK(hello[0] == 1 && hello[1] == 1 && has(hello, "Casa") && has(hello, "Lobby"));
  auto posts = phone.all(2);
  CHECK(posts.size() > 5 && std::count(posts.begin(), posts.end(), "Last one") == 1 && std::count(posts.begin(), posts.end(), "Who was that?") == 1);
  // What it writes is there once, also if only the answer got lost, and even if the
  // board restarts before the app tries again
  for (int i = 0; i < 12; i++) {
    string text = "From the app " + std::to_string(i);
    string a = phone.ask(string{4, 2, 0, (char)i, 1, 2, 3} + text);
    CHECK(a[0] == 4 && a[1] == 0);
    if (i % 3 == 0) {
      restart();
      CHECK(phone.ask(string{4, 2, 0, (char)i, 1, 2, 3} + text)[1] == 0);
    }
    w.pass(20000);
  }
  posts = phone.all(2);
  for (int i = 0; i < 12; i++) CHECK(std::count(posts.begin(), posts.end(), "From the app " + std::to_string(i)) == 1);
  CHECK(phone.lost > 4 && phone.asked < 60);
  // #Public: nothing is written down until an admin wants it, and nobody gets it unasked
  // With a region, or without one over so many repeaters
  const string PUBLIC = "8b3387e9c5cdea6ac9e5edbaa115cd72";
  auto say = [&](const string& text, const char* region = nullptr, int hops = 0, string key = "") {
    mesh::GroupChannel c = {};
    mesh::Utils::fromHex(c.secret, 16, (key.empty() ? PUBLIC : key).c_str());
    mesh::Utils::sha256(c.hash, sizeof(c.hash), c.secret, 16);
    uint32_t when = user.rtc.getCurrentTimeUnique();
    string d((const char*)&when, 4);
    d += '\0';
    d += text;
    mesh::Packet* pkt = user.createGroupDatagram(PAYLOAD_TYPE_GRP_TXT, c, (const uint8_t*)d.data(), d.size());
    CHECK(pkt != nullptr);
    if (pkt && region) {
      TransportKey key;
      keys.getAutoKeyFor(200 + region[0], (string("#") + region).c_str(), key);   // each needs its own number
      uint16_t codes[2] = {key.calcTransportCode(pkt), 0};
      user.sendFlood(pkt, codes);
    } else if (pkt) {
      user.sendFlood(pkt);
    }
    // As if other radios had passed it on
    if (pkt) for (int i = 0; i < hops; i++) pkt->path[pkt->path_len++] = 0x70 + i;
    w.pass(5000);
  };
  CHECK(w.logIn(owner, "s3cret") == 3);
  CHECK(w.manage(owner, "get public.log") == "> off");
  say("Zoe: before");
  CHECK(!has(phone.ask({1, 0}), "#Public"));
  CHECK(w.manage(owner, "set public.log on") == "OK" && w.manage(owner, "get public.log") == "> on");
  string longest = "Zoe: " + string(155, 'w');
  say("Zoe: hello out there");
  say(longest);
  string rooms = phone.ask({1, 0});
  size_t name = rooms.find("#Public");
  CHECK(name != string::npos);
  uint8_t log = 0;
  while (log < 16 && phone.ask({7, (char)log, 0, 0, 1, 0})[0] != 7) log++;
  CHECK(log == 3);
  std::vector<string> said = phone.all(log);
  CHECK(said.size() == 1 + 1 && said[1] == "Zoe: hello out there");
  // Only what belongs here. Without a region nobody can tell, but it isn't from far away
  regions.putRegion("nearby", 0)->flags = 0;
  regions.putRegion("closed", 0)->flags = REGION_DENY_FLOOD;
  size_t before_regions = said.size();
  say("Zoe: from this region", "nearby");
  say("Zoe: also from this region", "nearby", 9);
  say("Zoe: from another region", "elsewhere");
  say("Zoe: from a region that we don't pass on", "closed");
  say("Zoe: three repeaters away", nullptr, 3);
  say("Zoe: four repeaters away", nullptr, 4);
  said = phone.all(log);
  CHECK(said.size() == before_regions + 3 && std::count(said.begin(), said.end(), "Zoe: three repeaters away") == 1);
  CHECK(std::count(said.begin(), said.end(), "Zoe: from this region") == 1 && std::count(said.begin(), said.end(), "Zoe: also from this region") == 1);
  regions.removeRegion(*regions.findByName("nearby"));
  regions.removeRegion(*regions.findByName("closed"));
  restart();
  say("Zoe: after a restart");
  w.pass(7200000);
  CHECK(phone.all(log).size() == 6);
  for (Person* p : {&owner, &user}) for (const string& t : p->got) CHECK(!has(t, "Zoe"));
  CHECK(w.logIn(owner, "s3cret") == 3);
  CHECK(w.manage(owner, "set public.log off") == "OK");
  say("Zoe: nobody writes this down");
  // Channels that look like any other in the normal app, and the board remembers them
  auto key_in = [](const string& link) {
    size_t at = link.find("&secret=");
    return at == string::npos ? "" : link.substr(at + 8);
  };
  auto rooms_of = [&](const string& hello) {
    std::map<string, int> all;
    for (size_t at = 11; at + 5 < hello.size();) {
      int room = (uint8_t)hello[at], n = at + 2;
      for (int i = 0; i < 3; i++) while (hello[n++] & 0x80);
      string name = hello.substr(n + 1, (uint8_t)hello[n]);
      if (name.empty()) break;
      all[name] = room;
      at = n + 1 + name.size();
    }
    return all;
  };
  CHECK(w.manage(owner, "get channels") == "> none");
  string made = w.manage(owner, "set channel boat");
  CHECK(has(made, "OK: meshcore://channel/add?name=boat&secret=") && key_in(made).size() == 32);
  // The key comes from the name, as in every app: SHA-256, which this simulation only pretends
  uint8_t from_name[16];
  char tag_key[33] = {};
  mesh::Utils::sha256(from_name, 16, (const uint8_t*)"#test", 5);
  mesh::Utils::toHex(tag_key, from_name, 16);
  string tag = w.manage(owner, "set channel #test");
  CHECK(has(tag, "OK: meshcore://channel/add?name=%23test&secret=") && strcasecmp(key_in(tag).c_str(), tag_key) == 0);
  CHECK(w.manage(owner, "get channels") == "> boat (private), #test");
  CHECK(w.manage(owner, "get channel boat") == "> meshcore://channel/add?name=boat&secret=" + key_in(made));
  for (const char* no : {"set channel Lobby", "set channel two words", "set channel sixteen-letters!", "del channel nothing"}) CHECK(has(w.manage(owner, no), "Error, "));
  auto names = rooms_of(phone.ask({1, 0}));
  CHECK(names.count("boat") && names.count("#test") && names["boat"] != names["#test"]);
  // The app gets the key by itself, and finds what its own radio missed
  string key = phone.ask({9, (char)names["boat"]});
  char hex[33] = {};
  mesh::Utils::toHex(hex, (const uint8_t*)key.data() + 1, 16);
  CHECK(key[0] == 9 && strcasecmp(key_in(made).c_str(), hex) == 0);
  say("Zoe: who takes the boat on Sunday?", "elsewhere", 12, key_in(made));
  say("Zoe: the wrong key", nullptr, 0, "000102030405060708090a0b0c0d0e0f");
  say("Zoe: from here", nullptr, 0, tag_key);
  say("Zoe: from far away", nullptr, 9, tag_key);
  auto on = [&](const char* name) { return phone.all(names[name]); };
  CHECK(on("boat") == std::vector<string>{"Zoe: who takes the boat on Sunday?"} && on("#test") == std::vector<string>{"Zoe: from here"});
  restart();
  CHECK(on("boat").size() == 1 && on("#test").size() == 1);
  CHECK(w.logIn(owner, "s3cret") == 3);
  // Somebody had to go: a new key, and the old one is only noise
  string again = w.manage(owner, "set channel boat");
  CHECK(has(again, "OK, with a new key: ") && key_in(again).size() == 32 && key_in(again) != key_in(made));
  say("Zoe: am I still here?", nullptr, 0, key_in(made));
  say("Zoe: now it works", nullptr, 0, key_in(again));
  CHECK(on("boat").size() == 2 && !has(on("boat")[0] + on("boat")[1], "still here"));
  CHECK(has(w.manage(owner, "del channel boat"), "OK, ") && w.manage(owner, "get channels") == "> #test");
  say("Zoe: is anybody there?", nullptr, 0, key_in(again));
  CHECK(on("boat").size() == 2 && w.manage(owner, "get channel boat") == "??: no such channel");
  CHECK(has(w.manage(owner, "del channel #test"), "OK, "));
  CHECK(phone.all(log).size() == 6);
  // A second radio for the same person, though nobody lets it in: the code is enough
  Person second(7, many);
  stranger = &second;
  second.friends[0] = &owner;
  second.friends[1] = &user;
  second.meet(*board);
  CHECK(w.logIn(second, "friends") == 2);
  string answer = w.ask(user, "LINK");
  size_t from = answer.find("LINK Uma ");
  CHECK(from != string::npos);
  CHECK(has(w.ask(second, "LINK Uma 000000"), "wrong or too old"));
  CHECK(has(w.ask(second, answer.substr(from, 15)), "belongs to Uma"));
  CHECK(has(w.ask(second, "W"), "Uma in Casa"));
  had = second.got.size();
  CHECK(w.logIn(owner, "s3cret") == 3);
  w.ask(owner, "M Uma for both radios");
  w.pass(60000);
  CHECK(std::count_if(second.got.begin() + had, second.got.end(), [](const string& t) { return has(t, "for both radios"); }) == 1);
  CHECK(std::count_if(user.got.begin(), user.got.end(), [](const string& t) { return has(t, "for both radios"); }) == 1);
  w.ask(second, "written on the second one");
  w.pass(60000);
  CHECK(std::count(owner.got.begin(), owner.got.end(), "Guest: written on the second one") == 1);
  // The first one is lost. After a restart too, everything goes to the other one, and
  // people still see who writes
  CHECK(has(w.ask(second, "UNLINK 1"), "Done"));
  restart();
  second.friends[1] = &second;
  owner.friends[1] = &second;
  had = second.got.size();
  size_t lost = user.got.size();
  CHECK(w.logIn(owner, "s3cret") == 3);
  w.ask(owner, "M Uma only for the second");
  w.pass(7200000);
  CHECK(std::count_if(second.got.begin() + had, second.got.end(), [](const string& t) { return has(t, "only for the second"); }) == 1);
  CHECK(user.got.size() == lost);
  CHECK(has(w.ask(second, "W"), "Uma in Casa"));
  // The owner hears posts by themselves
  w.pass(600000);
  CHECK(std::count(owner.got.begin(), owner.got.end(), "Guest: From the app 11") == 1);
  CHECK(mast.mistakes == 0);
}

// What the board keeps for somebody or from them, as their app gets it
struct Entry { uint32_t id; int from, to, state; uint32_t receipt; };
static string number(uint32_t v) {
  string q;
  do q += (char)((v & 0x7F) | (v > 0x7F ? 0x80 : 0)); while (v >>= 7);
  return q;
}
static std::vector<Entry> queue(Phone& phone) {
  std::vector<Entry> all;
  for (uint32_t to = 0;;) {
    string a = phone.ask(string{2, (char)200, 0} + number(to));
    CHECK(a[0] == 2);
    uint32_t id = 0;
    for (size_t at = 2; at < a.size();) {
      uint32_t step = Phone::var(a, at);
      if (!step) break;
      Entry e = {id = id ? id - step : step, (uint8_t)a[at], (uint8_t)a[at + 1], (uint8_t)a[at + 2], 0};
      at += 3;
      Phone::var(a, at);
      memcpy(&e.receipt, a.data() + at + 1, 4);
      at += 5;
      all.push_back(e);
    }
    if (a[0] != 2 || a[1] == 0 || id < 2) return all;
    to = id - 1;
  }
}

// Private messages go from radio to radio, and nobody uses the board on purpose. It only
// keeps what it overheard, until the other one has it
static void letters(bool neighbours) {
  World w;
  Chip mast(w.air), one(w.air), two(w.air), far(w.air);
  SharedRadio radio(mast, false);
  Repeater repeater(3, radio.host);
  mast_repeater = &repeater.self_id;
  BoardPtr board(new TheBoard(radio));
  Person bob(1, one), anna(2, two), stranger(8, far);
  for (Person* p : {&bob, &anna}) { p->friends[0] = &bob; p->friends[1] = &anna; }
  for (Chip* c : {&one, &two, &far}) inReach(mast, *c);
  if (neighbours) inReach(one, two);
  w.all = {[&] { repeater.loop(); }, [&] { if (board) board->loop(62.5, 8); }, [&] { bob.loop(); }, [&] { anna.loop(); }, [&] { stranger.loop(); }};
  auto restart = [&] {
    powerCut();
    board.reset();
    board.reset(new TheBoard(radio));
  };
  for (Person* p : {&bob, &anna, &stranger}) p->meet(*board);
  CHECK(has(board->order("password s3cret"), "OK, on. Anybody"));
  CHECK(w.logIn(bob, "s3cret") == 3 && has(w.ask(bob, "REGISTER Bob"), "sysop"));
  CHECK(w.manage(bob, "set user.password ourhouse") == "OK");
  CHECK(w.logIn(anna, "ourhouse") == 2 && has(w.ask(anna, "REGISTER Anna"), "Just write"));
  auto contact = [](Person& of, Person& who) {
    ContactInfo* c = of.lookupContactByPubKey(who.self_id.pub_key, PUB_KEY_SIZE);
    if (c) return c;
    ContactInfo n = {};
    n.id = who.self_id;
    n.type = ADV_TYPE_CHAT;
    n.out_path_len = OUT_PATH_UNKNOWN;
    strcpy(n.name, "somebody");
    CHECK(of.addContact(n));
    return of.lookupContactByPubKey(who.self_id.pub_key, PUB_KEY_SIZE);
  };
  contact(bob, anna);
  contact(anna, bob);
  // As an app does it: a few tries, the last one by flood. Returns whether the radio confirmed
  string numbers;   // of all receipts that would have done
  auto write = [&](Person& from, Person& to, const string& text) {
    numbers.clear();
    int had = from.receipts;
    uint32_t when = from.rtc.getCurrentTimeUnique();
    for (int i = 0; i < 4 && from.receipts == had; i++) {
      if (i == 3) contact(from, to)->out_path_len = OUT_PATH_UNKNOWN;
      CHECK(from.sendMessage(*contact(from, to), when, i, text.c_str(), from.ack, from.wait) != MSG_SEND_FAILED);
      numbers += string((const char*)&from.ack, 4);
      from.expect();
      from.ack = 0;
      w.pass(6000);
    }
    return from.receipts > had;
  };
  auto off = [&](Person& p, Chip& c) { c.deaf = true; p.tables = SimpleMeshTables(); };
  auto times = [&](Person& p, const string& text) { return std::count(p.got.begin(), p.got.end(), "PLAIN " + text); };
  w.pass(3 * 3600000);

  // Both are there. The board has nothing to do, now or later
  int before = mast.sent;
  CHECK(write(bob, anna, "Are you there?") && write(anna, bob, "Yes, I am here"));
  int used = mast.sent - before;
  w.pass(5 * 3600000);
  CHECK(times(anna, "Are you there?") == 1 && times(bob, "Yes, I am here") == 1);
  CHECK(mast.sent == before + used);

  // Anna's radio is off, and nobody does anything. It arrives, once, and Bob's radio knows
  off(anna, two);
  int receipts = bob.receipts;
  CHECK(!write(bob, anna, "Bring a spoon, please"));
  w.pass(1800000);
  two.deaf = false;
  w.pass(4000000);
  // The board can't know that the first and the last try are the same message
  CHECK(times(anna, "Bring a spoon, please") == 1 && bob.receipts == receipts + 2);
  w.pass(10 * 3600000);
  CHECK(times(anna, "Bring a spoon, please") == 1);
  // The other way round, as long as a message can be, and the board restarts in between
  off(bob, one);
  string longest = string(150, 'x') + " the end";
  CHECK(!write(anna, bob, longest));
  w.pass(60000);
  restart();
  w.pass(1800000);
  one.deaf = false;
  w.pass(4000000);
  CHECK(times(bob, longest) == 1);
  // At the first sign of life it comes at once
  off(anna, two);
  for (string t : {"One", "Two", "Something longer than that", "Four"}) CHECK(!write(bob, anna, t));
  w.pass(600000);
  two.deaf = false;
  anna.got.clear();
  CHECK(w.logIn(anna, "") == 2);
  w.pass(60000);
  // In which order doesn't matter, because the app goes by the time that is in them
  std::sort(anna.got.begin(), anna.got.end());
  CHECK(anna.got == (std::vector<string>{"PLAIN Four", "PLAIN One", "PLAIN Something longer than that", "PLAIN Two"}));
  // Bob doesn't hear the receipt, but the board does: it's there, so nobody sends it again
  before = mast.sent;
  if (!neighbours) {
    CHECK(bob.sendMessage(*contact(bob, anna), bob.rtc.getCurrentTimeUnique(), 0, "Did you get this?", bob.ack, bob.wait) != MSG_SEND_FAILED);
    w.pass(300);
    one.deaf = true;
    w.pass(20000);
    one.deaf = false;
    int until_now = mast.sent;
    w.pass(5 * 3600000);
    CHECK(times(anna, "Did you get this?") == 1 && mast.sent == until_now);
  }

  // Now with our app, which says what it has
  Phone hers{w, anna, two, mast}, his{w, bob, one, mast};
  CHECK(has(hers.ask({1, 0, 1}), "Lobby") && has(his.ask({1, 0, 1}), "Lobby"));
  CHECK(!has(hers.ask({1, 0, 1}), "Queue"));
  // Her radio has it, but not her app yet
  CHECK(write(bob, anna, "Is your phone near?"));
  w.pass(30000);
  std::vector<Entry> waits = queue(hers);
  CHECK(has(hers.ask({1, 0, 1}), "Queue") && waits.size() == 1);
  CHECK(waits.size() == 1 && waits[0].from == 0 && waits[0].to == 1 && (waits[0].state & 1) == 1);
  CHECK(queue(his).size() == 1);
  before = mast.sent;
  w.pass(5 * 3600000);
  CHECK(mast.sent == before);
  // The radio went off before the phone came. The app asks for it, and gets it from the radio
  anna.got.clear();
  anna.had_already.clear();   // the phone never got it
  anna.tables = SimpleMeshTables();
  uint32_t id = waits.empty() ? 0 : waits[0].id;
  hers.ask(string{2, (char)200, 8, 0, 1} + string((const char*)&id, 4));
  w.pass(60000);
  CHECK(times(anna, "Is your phone near?") == 1);
  // Bob can't take it away from her. She can, and then he knows that she has it
  CHECK(his.ask(string{11, 1} + number(id))[1] == 0 && queue(hers).size() == 1);
  hers.ask(string{11, 1} + number(id));
  waits = queue(his);
  CHECK(queue(hers).empty() && waits.size() == 1 && waits[0].id == id && waits[0].state == 4);
  his.ask(string{14, 1} + number(id));
  CHECK(queue(his).empty());

  // His app had no receipt, and asks
  off(anna, two);
  CHECK(!write(bob, anna, "Call me"));
  // To whom, how many seconds ago the first try was, and the receipts
  auto did_you_hear = [&](int seconds, const string& text) {
    char tries = numbers.size() / 4;
    return string{10, (char)200, 1, (char)seconds, 0, 0, 0, tries, (char)(4 + (5 + text.size() + 15) / 16 * 16), tries} + numbers;
  };
  string question = did_you_hear(100, "Call me");
  uint32_t receipt;
  memcpy(&receipt, numbers.data(), 4);
  w.pass(20000);
  CHECK(queue(his).size() == 4);   // so short that the board can't know that it's one message
  CHECK(his.ask(question)[1] == 0 && his.ask(question)[1] == 0);
  waits = queue(his);
  // One entry for each try, and all of them say which message it is
  CHECK(waits.size() == 4);
  for (const Entry& e : waits) CHECK(e.receipt == receipt && e.state == 2);
  // The board didn't hear this one, so he has to send it again
  mast.deaf = true;
  bob.sendMessage(*contact(bob, anna), bob.rtc.getCurrentTimeUnique(), 0, "The board is asleep", bob.ack, bob.wait);
  w.pass(20000);
  mast.deaf = false;
  numbers = string((const char*)&bob.ack, 4);
  CHECK(his.ask(did_you_hear(20, "The board is asleep"))[1] == 7 && queue(his).size() == 4);
  CHECK(his.ask(string{10, (char)200, 9, 1, 0, 0, 0, 1, 20, 1, 1, 2, 3, 4})[1] == 4);
  // Nor does the way of the receipt matter, now that everybody knows its number
  two.deaf = false;
  w.pass(5 * 3600000);
  CHECK(times(anna, "Call me") == 1);
  waits = queue(hers);
  CHECK(waits.size() == 1 && waits[0].state == 3);
  hers.ask(string{11, 1} + number(waits.empty() ? 0 : waits[0].id));
  his.ask(string{14, 1} + number(waits.empty() ? 0 : waits[0].id));
  CHECK(queue(his).empty());

  // The first message from somebody whom her radio doesn't know: it hears it, can't open it,
  // and ignores it from then on, also from the board
  CHECK(anna.removeContact(*contact(anna, bob)));
  uint32_t date = bob.rtc.getCurrentTimeUnique();
  for (int i = 0; i < 4; i++) {
    CHECK(bob.sendMessage(*contact(bob, anna), date, i, "Hello, we have never met", bob.ack, bob.wait) != MSG_SEND_FAILED);
    w.pass(6000);
  }
  w.pass(20000);
  waits = queue(hers);
  CHECK(!waits.empty());
  // Her app gets his key, adds him, and asks for it
  string radios = hers.ask({13, 0});
  CHECK(radios[1] == 1 && radios.compare(2, 32, string((const char*)bob.self_id.pub_key, 32)) == 0);
  contact(anna, bob);
  string wanted = {2, (char)200, 8, 0, (char)waits.size()};
  for (const Entry& e : waits) wanted += string((const char*)&e.id, 4);
  hers.ask(wanted);
  w.pass(120000);
  CHECK(times(anna, "Hello, we have never met") == 0);
  // So his app sends a new try. That gets through at once
  waits = queue(his);
  CHECK(!waits.empty() && std::all_of(waits.begin(), waits.end(), [](const Entry& e) { return e.state & 8; }));
  CHECK(bob.sendMessage(*contact(bob, anna), date, 4, "Hello, we have never met", bob.ack, bob.wait) != MSG_SEND_FAILED);
  w.pass(30000);
  CHECK(times(anna, "Hello, we have never met") == 1);
  for (const Entry& e : queue(hers)) hers.ask(string{11, 1} + number(e.id));
  waits = queue(his);
  CHECK(!waits.empty() && std::all_of(waits.begin(), waits.end(), [](const Entry& e) { return e.state == 4; }));
  for (const Entry& e : waits) his.ask(string{14, 1} + number(e.id));
  CHECK(queue(his).empty());

  // Somebody makes up packets that look as if they were from Bob, to fill up the board
  off(anna, two);
  for (int i = 0; i < 60; i++) {
    mesh::Packet* pkt = stranger.obtainNewPacket();
    pkt->header = PAYLOAD_TYPE_TXT_MSG << PH_TYPE_SHIFT;
    pkt->payload_len = 4 + 16 * 3;
    stranger.rng.random(pkt->payload, pkt->payload_len);
    pkt->payload[0] = anna.self_id.pub_key[0];
    pkt->payload[1] = bob.self_id.pub_key[0];
    stranger.sendFlood(pkt);
    w.pass(20000);
  }
  CHECK(queue(his).size() <= 20);
  // A real one still gets through, because his app says that it is one
  CHECK(!write(bob, anna, "This one is real"));
  CHECK(his.ask(did_you_hear(100, "This one is real"))[1] == 0);
  two.deaf = false;
  anna.got.clear();
  uint32_t aired = mast.aired;
  w.pass(24 * 3600000);
  CHECK(times(anna, "This one is real") == 1 && anna.got.size() == 1);
  CHECK(mast.aired - aired < 24 * 3600000 / 100);
#ifndef BBS_FILES
  // Nothing of it can be read on the chip
  string chip((const char*)the_chip.all.data(), the_chip.all.size());
  for (const char* text : {"spoon", "the end", "Something longer", "Call me", "is real"}) CHECK(!has(chip, text));
  CHECK(has(chip, "Anna"));
#endif
}

// Anna is behind another repeater, which ignores what it passed on already. A new try of the
// same message gets through, and Bob's app sends one when a message waits for long
static void behindAnother() {
  World w;
  Chip mast(w.air), one(w.air), hill(w.air), two(w.air);
  SharedRadio radio(mast, false);
  Repeater repeater(3, radio.host), other(4, hill);
  mast_repeater = &repeater.self_id;
  BoardPtr board(new TheBoard(radio));
  Person bob(1, one), anna(2, two);
  for (Person* p : {&bob, &anna}) { p->friends[0] = &bob; p->friends[1] = &anna; }
  inReach(mast, one);
  inReach(mast, hill);
  inReach(hill, two);
  w.all = {[&] { repeater.loop(); }, [&] { other.loop(); }, [&] { if (board) board->loop(62.5, 8); }, [&] { bob.loop(); }, [&] { anna.loop(); }};
  for (Person* p : {&bob, &anna}) p->meet(*board);
  CHECK(has(board->order("password s3cret"), "OK, on. Anybody"));
  CHECK(w.logIn(bob, "s3cret") == 3 && has(w.ask(bob, "REGISTER Bob"), "sysop"));
  CHECK(w.manage(bob, "set user.password ourhouse") == "OK");
  CHECK(w.logIn(anna, "ourhouse") == 2 && has(w.ask(anna, "REGISTER Anna"), "Just write"));
  for (auto pair : {std::pair<Person*, Person*>{&bob, &anna}, {&anna, &bob}}) {
    ContactInfo n = {};
    n.id = pair.second->self_id;
    n.type = ADV_TYPE_CHAT;
    n.out_path_len = OUT_PATH_UNKNOWN;
    strcpy(n.name, "somebody");
    CHECK(pair.first->addContact(n));
  }
  auto send = [&](const string& text, uint32_t when, int first, int tries) {
    ContactInfo* c = bob.lookupContactByPubKey(anna.self_id.pub_key, PUB_KEY_SIZE);
    int had = bob.receipts;
    for (int i = first; i < first + tries && bob.receipts == had; i++) {
      if (i >= 3) c->out_path_len = OUT_PATH_UNKNOWN;
      bob.sendMessage(*c, when, i, text.c_str(), bob.ack, bob.wait);
      w.pass(9000);
    }
    return bob.receipts > had;
  };
  auto times = [&](const string& text) { return std::count(anna.got.begin(), anna.got.end(), "PLAIN " + text); };
  CHECK(send("Can you hear me?", bob.rtc.getCurrentTimeUnique(), 0, 4) && times("Can you hear me?") == 1);
  two.deaf = true;
  uint32_t when = bob.rtc.getCurrentTimeUnique();
  CHECK(!send("Two hills away, that is far", when, 0, 4));
  w.pass(600000);
  two.deaf = false;
  // It's so quiet here that the other repeater never forgets it
  w.pass(12 * 3600000);
  CHECK(times("Two hills away, that is far") == 0);
  // The same message once more, as try number 4
  send("Two hills away, that is far", when, 4, 1);
  w.pass(60000);
  CHECK(times("Two hills away, that is far") == 1);
  w.pass(12 * 3600000);
  CHECK(times("Two hills away, that is far") == 1);
}

// Radios that only know each other, with MeshCore's usual app: no app says what it has
struct Neighbourhood {
  World w;
  Chip mast{w.air};
  SharedRadio radio{mast, false};
  Repeater repeater{3, radio.host};
  BoardPtr board;
  std::vector<std::unique_ptr<Chip>> chips;
  std::vector<std::unique_ptr<Repeater>> hills;
  std::vector<std::unique_ptr<Person>> people;
  Neighbourhood() {
    mast_repeater = &repeater.self_id;
    board.reset(new TheBoard(radio));
    w.all = {[&] { repeater.loop(); }, [&] { board->loop(62.5, 8); }, [&] { for (auto& h : hills) h->loop(); }, [&] { for (auto& p : people) p->loop(); }};
    CHECK(has(board->order("password s3cret"), "OK, on. Anybody") && board->order("set user.password ourhouse") == "OK");
  }
  Chip& chip() { chips.emplace_back(new Chip(w.air)); return *chips.back(); }
  Person& person(uint32_t seed, Chip& c) { people.emplace_back(new Person(seed, c)); return *people.back(); }
  void join(Person& p, const char* name) {
    p.meet(*board);
    CHECK(w.logIn(p, "ourhouse") == 2 && has(w.ask(p, string("REGISTER ") + name), "Just write"));
  }
  void restart() {
    powerCut();
    board.reset();
    board.reset(new TheBoard(radio));
  }
  ContactInfo* contact(Person& of, Person& who) {
    if (!of.lookupContactByPubKey(who.self_id.pub_key, PUB_KEY_SIZE)) {
      ContactInfo n = {};
      n.id = who.self_id;
      n.type = ADV_TYPE_CHAT;
      n.out_path_len = OUT_PATH_UNKNOWN;
      strcpy(n.name, "somebody");
      CHECK(of.addContact(n));
    }
    return of.lookupContactByPubKey(who.self_id.pub_key, PUB_KEY_SIZE);
  }
  // A single try, and whether the radio of the sender got a receipt
  bool write(Person& from, Person& to, const string& text, uint32_t wait = 8000, int attempt = 0) {
    contact(to, from);
    int had = from.receipts;
    uint32_t when = from.rtc.getCurrentTimeUnique();
    CHECK(from.sendMessage(*contact(from, to), when, attempt, text.c_str(), from.ack, from.wait) != MSG_SEND_FAILED);
    from.expect();
    from.ack = 0;
    w.pass(wait);
    return from.receipts > had;
  }
  long times(Person& p, const string& text) { return std::count(p.got.begin(), p.got.end(), "PLAIN " + text); }
};
static int kind(const string& raw) { return (raw[0] >> PH_TYPE_SHIFT) & PH_TYPE_MASK; }

// Others talk at the same time, and their receipts are not for what the board keeps
static void crowd() {
  Neighbourhood n;
  Chip &one = n.chip(), &two = n.chip(), &three = n.chip(), &four = n.chip(), &far = n.chip();
  Person &bob = n.person(1, one), &anna = n.person(2, two), &zoe = n.person(8, three), &max = n.person(9, four);
  for (Chip* c : {&one, &two, &three, &four, &far}) inReach(n.mast, *c);
  inReach(three, four);
  n.hills.emplace_back(new Repeater(4, far));
  n.join(bob, "Bob");
  n.join(anna, "Anna");
  n.w.pass(180000);
  zoe.meet(*n.board);
  CHECK(n.w.logIn(zoe, "") == 2);
  CHECK(n.write(zoe, max, "Hello") && n.write(zoe, max, "They know the way now") && n.write(bob, anna, "Hello Anna"));
  auto off = [&] { two.deaf = true; anna.tables = SimpleMeshTables(); };
  // Anna is off, and what Max confirms has nothing to do with her
  off();
  CHECK(!n.write(bob, anna, "Come at 5pm tomorrow, please", 1000) && n.write(zoe, max, "Are you there?"));
  // Nor while the board sends it again
  for (int i = 0; i < 30; i++) CHECK(n.write(zoe, max, "Number " + std::to_string(i), 3000));
  // Another message, although it looks like another try of the first one
  CHECK(!n.write(bob, anna, "Come at 6pm tomorrow, please", 20000));
  // And somebody writes to the board, whose own receipt comes back over a repeater
  CHECK(!n.write(bob, anna, "So short", 500));
  n.w.ask(zoe, "PING");
  n.w.pass(1800000);
  two.deaf = false;
  n.w.pass(5 * 3600000);
  for (const char* t : {"Come at 5pm tomorrow, please", "Come at 6pm tomorrow, please", "So short"}) CHECK(n.times(anna, t) == 1);
  // Two messages, of which Anna gets the second one only. Its receipt comes by flood, and
  // over the other repeater once more
  n.contact(bob, anna)->out_path_len = OUT_PATH_UNKNOWN;
  two.misses = [&](const string& raw) { return kind(raw) == PAYLOAD_TYPE_TXT_MSG && bob.next_expected % 2 == 1; };
  if (bob.next_expected % 2) n.write(anna, bob, "Only to count"), bob.next_expected++;
  n.write(bob, anna, "The first of the two messages", 2500);
  two.misses = nullptr;
  CHECK(n.write(bob, anna, "And this is the second one of them", 20000));
  CHECK(n.times(anna, "And this is the second one of them") == 1);
  anna.tables = SimpleMeshTables();
  n.w.pass(3 * 3600000);
  CHECK(n.times(anna, "The first of the two messages") == 1);
  // Or the first one only, whose receipt comes when the second one is on its way already
  ContactInfo* her = n.contact(bob, anna);
  her->out_path_len = OUT_PATH_UNKNOWN;
  n.write(bob, anna, "Two in a row, one", 1);
  for (int i = 0; i < 5000 && !n.times(anna, "Two in a row, one"); i++) n.w.pass(1);
  her->out_path_len = OUT_PATH_UNKNOWN;
  two.misses = [&](const string& raw) { return kind(raw) == PAYLOAD_TYPE_TXT_MSG; };
  n.write(bob, anna, "And another one which is longer than that", 20000);
  two.misses = nullptr;
  CHECK(n.times(anna, "Two in a row, one") == 1 && n.times(anna, "And another one which is longer than that") == 0);
  anna.tables = SimpleMeshTables();
  n.w.pass(5 * 3600000);
  CHECK(n.times(anna, "And another one which is longer than that") == 1);
  // The same if they look alike
  her->out_path_len = OUT_PATH_UNKNOWN;
  n.write(bob, anna, "Take 2 spoons and a fork", 1);
  for (int i = 0; i < 5000 && !n.times(anna, "Take 2 spoons and a fork"); i++) n.w.pass(1);
  her->out_path_len = OUT_PATH_UNKNOWN;
  two.misses = [&](const string& raw) { return kind(raw) == PAYLOAD_TYPE_TXT_MSG; };
  n.write(bob, anna, "Take 3 spoons and a fork", 20000);
  two.misses = nullptr;
  CHECK(n.times(anna, "Take 2 spoons and a fork") == 1 && n.times(anna, "Take 3 spoons and a fork") == 0);
  anna.tables = SimpleMeshTables();
  n.w.pass(5 * 3600000);
  CHECK(n.times(anna, "Take 3 spoons and a fork") == 1);
  // A receipt that comes over two ways is one receipt, also if the messages look alike
  two.misses = [&](const string& raw) { return kind(raw) == PAYLOAD_TYPE_TXT_MSG; };
  her->out_path_len = OUT_PATH_UNKNOWN;
  n.write(bob, anna, "Bring 2 spoons and a fork", 3000);
  two.misses = nullptr;
  her->out_path_len = OUT_PATH_UNKNOWN;
  CHECK(n.write(bob, anna, "Bring 3 spoons and a fork", 20000));
  CHECK(n.times(anna, "Bring 3 spoons and a fork") == 1);
  anna.tables = SimpleMeshTables();
  n.w.pass(5 * 3600000);
  CHECK(n.times(anna, "Bring 2 spoons and a fork") == 1);
  // Both write at the same time. Bob didn't hear Anna, but his radio answers to her receipt,
  // which looks as if it came from her message
  n.contact(bob, anna)->out_path_len = n.contact(anna, bob)->out_path_len = OUT_PATH_UNKNOWN;
  one.misses = [&](const string& raw) { return kind(raw) == PAYLOAD_TYPE_TXT_MSG; };
  n.write(anna, bob, "From Anna, whom Bob can't hear", 700);
  CHECK(n.write(bob, anna, "From Bob, at nearly the same time", 20000));
  one.misses = nullptr;
  bob.tables = SimpleMeshTables();
  n.w.pass(3 * 3600000);
  CHECK(n.times(anna, "From Bob, at nearly the same time") == 1 && n.times(bob, "From Anna, whom Bob can't hear") == 1);
  // If all is quiet, a receipt is enough, also if only the first half of a double one arrives
  int before = n.mast.sent;
  anna.extra_acks = 1;
  n.write(anna, bob, "So that both know the way");
  n.write(bob, anna, "So that both know the way");
  n.w.pass(60000);
  n.mast.misses = [&](const string& raw) { return kind(raw) == PAYLOAD_TYPE_ACK; };
  n.write(bob, anna, "Only half a receipt");
  n.w.pass(60000);
  n.mast.misses = nullptr;
  before = n.mast.sent;
  n.w.pass(5 * 3600000);
  CHECK(n.mast.sent == before && n.times(anna, "Only half a receipt") == 1);
  // Anna's receipt for the board comes twice, and the second one isn't for what Bob writes to Max
  n.join(max, "Max");
  n.write(max, bob, "So that Bob knows the way");
  n.write(bob, max, "So that Max knows the way");
  n.w.pass(60000);
  four.deaf = true;
  n.w.logIn(anna, "ourhouse");
  anna.friends[0] = max.friends[0] = &bob;
  anna.got.clear();
  auto is_there = [&] { return std::any_of(anna.got.begin(), anna.got.end(), [](const string& t) { return has(t, "From the board"); }); };
  // A receipt that comes once more, over another way and a moment later
  string copy;
  auto keep = [&](int what) { copy.clear(); n.mast.misses = [&, what](const string& raw) { if (kind(raw) == what && copy.empty()) copy = raw; return false; }; };
  auto once_more = [&] { CHECK(!copy.empty()); n.mast.misses = nullptr; n.mast.in.push_back(copy); n.w.pass(20000); };
  n.w.ask(bob, "M Anna From the board");
  n.w.pass(60000);
  anna.got.clear();
  two.deaf = true;
  n.w.ask(bob, "M Anna From the board");
  n.w.pass(60000);
  two.deaf = false;
  anna.extra_acks = 0;
  keep(PAYLOAD_TYPE_ACK);
  anna.room()->out_path_len = OUT_PATH_UNKNOWN;   // so that both learn the way
  CHECK(n.w.logIn(anna, "") == 2);
  for (int i = 0; i < 500 && copy.empty(); i++) n.w.pass(10);
  CHECK(is_there());
  n.write(bob, max, "Max is off just now", 1000);
  once_more();
  four.deaf = false;
  max.tables = SimpleMeshTables();
  n.w.pass(5 * 3600000);
  CHECK(n.times(max, "Max is off just now") == 1);
  keep(PAYLOAD_TYPE_PATH);
  her->out_path_len = OUT_PATH_UNKNOWN;
  CHECK(n.write(bob, anna, "By flood, so there is a way back", 3000));
  two.deaf = true;
  her->out_path_len = OUT_PATH_UNKNOWN;
  n.write(bob, anna, "And the next one is lost", 1000);
  once_more();
  two.deaf = false;
  anna.tables = SimpleMeshTables();
  n.w.pass(5 * 3600000);
  CHECK(n.times(anna, "And the next one is lost") == 1);
  // While it waits for a receipt, the radio may not sleep, but the chip can be cleaned
  n.write(bob, anna, "One more", 2000);
  CHECK(n.board->hasPendingWork() && !n.board->isBusy());
  n.w.pass(20000);
  CHECK(!n.board->hasPendingWork());
  CHECK(n.mast.mistakes == 0);
}

// Bob and Anna are on two sides of the hill with the board. What the board sends again must
// not make their radios believe in a way that doesn't exist
static void ways(bool region) {
  Neighbourhood n;
  // Bob writes to another region than the usual one, and the hill passes on nothing else
  TransportKey ours, usual;
  if (region) {
    keys.getAutoKeyFor(1, "#test", ours);
    keys.getAutoKeyFor(2, "#usual", usual);
    usual_region = usual;
    regions.putRegion("test", 0)->flags = 0;
    regions.putRegion("usual", 0)->flags = 0;
  }
  Chip &one = n.chip(), &low = n.chip(), &hill = n.chip(), &two = n.chip();
  Person &bob = n.person(1, one), &anna = n.person(2, two);
  inReach(one, low);
  inReach(low, n.mast);
  inReach(n.mast, hill);
  inReach(hill, two);
  n.hills.emplace_back(new Repeater(4, low));
  n.hills.emplace_back(new Repeater(5, hill));
  if (region) bob.region = anna.region = n.hills[0]->region = n.hills[1]->region = ours;
  n.join(bob, "Bob");
  n.join(anna, "Anna");
  n.w.pass(60000);
  ContactInfo *her = n.contact(bob, anna), *him = n.contact(anna, bob);
  // Whatever others say makes the repeaters forget
  auto forget = [&] {
    for (auto& h : n.hills) h->tables = SimpleMeshTables();
    n.repeater.tables = SimpleMeshTables();
    anna.tables = SimpleMeshTables();
  };
  CHECK(n.write(bob, anna, "Hello") && her->out_path_len == 3 && n.write(bob, anna, "Directly"));
  for (bool restarted : {false, true}) {
    // By flood. The board doesn't know a way to Anna after a restart
    two.deaf = true;
    her->out_path_len = OUT_PATH_UNKNOWN;
    string text = restarted ? "By flood, and a restart" : "By flood", direct = text + " and then directly";
    CHECK(!n.write(bob, anna, text));
    n.w.pass(20000);
    if (restarted) n.restart();
    forget();
    two.deaf = false;
    n.w.pass(3 * 3600000);
    CHECK(n.times(anna, text) == 1);
    // Bob's radio still knows the right way, or none
    CHECK(her->out_path_len == 3 || her->out_path_len == OUT_PATH_UNKNOWN);
    if (restarted) CHECK(her->out_path_len == 3 && her->out_path[0] == n.hills[0]->self_id.pub_key[0] && her->out_path[1] == n.repeater.self_id.pub_key[0]);
    CHECK(n.write(bob, anna, "Does it still work?") && n.write(bob, anna, "And once more"));
    CHECK(her->out_path_len == 3);
    // What came directly goes on directly
    two.deaf = true;
    CHECK(!n.write(bob, anna, direct));
    n.w.pass(20000);
    if (restarted) n.restart();
    forget();
    two.deaf = false;
    n.w.pass(3 * 3600000);
    CHECK(n.times(anna, direct) == 1 && her->out_path_len == 3 && him->out_path_len == 3);
  }
  CHECK(n.mast.mistakes == 0);
}

// The key of Anna's radio begins like the one of the board. One in 256 people is like that
static void sameFirstByte() {
  Neighbourhood n;
  Chip &one = n.chip(), &two = n.chip();
  inReach(n.mast, one);
  inReach(n.mast, two);
  uint32_t seed = 100;
  for (;; seed++) {
    Rng rng(seed);
    if (mesh::LocalIdentity(&rng).pub_key[0] == n.board->self_id.pub_key[0]) break;
  }
  Person &bob = n.person(1, one), &anna = n.person(seed, two);
  CHECK(anna.self_id.pub_key[0] == n.board->self_id.pub_key[0]);
  n.join(bob, "Bob");
  n.join(anna, "Anna");
  two.deaf = true;
  CHECK(!n.write(bob, anna, "Can you hear me?"));
  // What he writes to the board is not for her
  CHECK(n.w.ask(bob, "PING") != "");
  n.w.pass(1800000);
  two.deaf = false;
  anna.got.clear();
  n.w.pass(5 * 3600000);
  CHECK(n.times(anna, "Can you hear me?") == 1);
  int before = n.mast.sent;
  n.w.pass(12 * 3600000);
  CHECK(n.mast.sent == before);
}

// Anna has the usual app, and her radio doesn't know Bob: it can't open what he writes, and says
// nothing. So the board tells her once how to add him
static void aStranger() {
  Neighbourhood n;
  Chip &one = n.chip(), &two = n.chip();
  inReach(n.mast, one);
  inReach(n.mast, two);
  Person &bob = n.person(1, one), &anna = n.person(2, two);
  n.join(bob, "Bob");
  n.join(anna, "Anna");
  Phone his{n.w, bob, one, n.mast};
  CHECK(has(his.ask({1, 0, 1}), "Lobby"));
  n.w.pass(3 * 3600000);
  anna.got.clear();
  int confirmed = bob.receipts;
  string text, numbers;
  uint32_t date, times_sent[2] = {};
  auto send = [&](int attempt) {
    times_sent[attempt > 0] = n.w.now();
    n.contact(bob, anna)->out_path_len = OUT_PATH_UNKNOWN;
    CHECK(bob.sendMessage(*n.contact(bob, anna), date, attempt, text.c_str(), bob.ack, bob.wait) != MSG_SEND_FAILED);
    numbers += string((const char*)&bob.ack, 4);
    bob.expect();
    bob.ack = 0;
    n.w.pass(6000);
  };
  // Nothing confirms it, and his app says that it is real
  auto write = [&](const char* what) {
    text = what;
    numbers.clear();
    date = bob.rtc.getCurrentTimeUnique();
    for (int i = 0; i < 4; i++) send(i);
    n.w.pass(20000);
    CHECK(bob.receipts == confirmed && n.times(anna, text) == 0);
    uint32_t now = n.w.now();
    string a = his.ask(string{10, (char)200, 1, (char)(now - times_sent[0]), 0, (char)(now - times_sent[1]), 0, 4, (char)(4 + (5 + text.size() + 15) / 16 * 16), 4} + numbers);
    CHECK(a[0] == 10 && a[1] == 0);
  };
  write("Hello, we have never met");
  CHECK(anna.got.empty());
  n.w.pass(5 * 3600000);
  string key, link = "meshcore://contact/add?name=Bob&public_key=";
  for (int i = 0; i < 32; i++) { char hex[3]; snprintf(hex, 3, "%02x", bob.self_id.pub_key[i]); key += hex; }
  if (getenv("SHOW")) for (const string& s : anna.got) std::cout << "    " << s << "\n";
  CHECK(anna.got.size() == 2 && has(anna.got[0], "Bob wants to write to you") && anna.got[1] == link + key + "&type=1");
  // She has to copy it, so there is nothing else in it
  CHECK(!anna.got.empty() && anna.exactly == anna.got.back());
  // She adds him. Her radio ignores what it heard already, so it takes a new try from his app
  n.contact(anna, bob);
  send(4);
  n.w.pass(20000);
  CHECK(n.times(anna, text) == 1 && bob.receipts == confirmed + 1);
  // The receipt came by flood, where only his radio can read it. So his app says what it's for
  std::vector<Entry> waits = queue(his);
  CHECK(!waits.empty());
  for (const Entry& e : waits) {
    CHECK(memcmp(&e.receipt, numbers.data(), 4) == 0 && e.state == 2);
    his.ask(string{11, 1} + number(e.id));
  }
  // That was all
  int before = n.mast.sent;
  n.w.pass(12 * 3600000);
  CHECK(n.mast.sent == before);
  // She knows how it works, so she doesn't hear it again, also if she deletes him
  CHECK(anna.removeContact(*n.contact(anna, bob)));
  confirmed = bob.receipts;
  write("Why did you delete me?");
  before = n.mast.sent;
  n.w.pass(12 * 3600000);
  CHECK(n.mast.sent > before + 8 && anna.got.size() == 3 && n.mast.mistakes == 0);
}

int main(int argc, char** argv) {
  string what = argc > 1 ? argv[1] : "";
  if (what == "handheld") inAHandheld(false);
  else if (what == "far") inAHandheld(true);
  else if (what == "region") inAHandheld(true, true);
  else if (what == "repeater") inARepeater();
  else if (what == "mailbox") aMailbox();
  else if (what == "letters") letters(false);
  else if (what == "neighbours") letters(true);
  else if (what == "behind") behindAnother();
  else if (what == "crowd") crowd();
  else if (what == "ways") ways(false);
  else if (what == "regions") ways(true);
  else if (what == "samebyte") sameFirstByte();
  else if (what == "stranger") aStranger();
#ifdef BBS_FILES
  else if (what == "menu") fromTheMenu();
#endif
  else return 2;
  std::cout << (bad ? "FAIL " : "ok   ") << what << "\n";
  return bad != 0;
}
