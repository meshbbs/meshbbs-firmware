// MeshCore's own repeater with our changes (examples/simple_repeater), on a computer: when it sends its
// adverts, what it counts in each hour, and how an admin's app gets that. The clock and the ticks are
// those of the nRF52, where the milliseconds start again after 48.5 days.
#include "../../examples/simple_repeater/MyMesh.h"
#include <helpers/AdvertDataHelpers.h>
#include <helpers/TxtDataHelpers.h>
#include <memory>
#include <vector>

static uint64_t real_ms = 0, started = 0;
static uint32_t ticks() { return (real_ms - started) * 1024 / 1000; }
unsigned long millis() { return (uint32_t)((uint64_t)ticks() * 1000 / 1024); }
uint32_t xTaskGetTickCount() { return ticks(); }

TestBoard board;
TestRadio radio_driver;
TestClock rtc_clock;
SensorManager sensors;
InternalFiles InternalFS;
Stream Serial;
void LocationProvider::sendSentence(const char*) { }   // no GPS here, but Linux can't link without it

static int failed = 0;
#define check(is, ...) do { if (!(is)) { failed++; printf("line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

struct Chance : mesh::RNG {
  uint32_t x = 12345;
  void random(uint8_t* to, size_t n) override {
    while (n--) { x = x * 1664525 + 1013904223; *to++ = x >> 24; }
  }
} chance;
struct RealMs : mesh::MillisecondClock { unsigned long getMillis() override { return real_ms; } } real_clock;
// Always at the same time after the beginning of a file of the statistics, whenever this is built
static const uint32_t THREE_DAYS = 3 * 86400;
static uint32_t realTime() { return (DateTime(__DATE__, __TIME__).unixtime() / THREE_DAYS + 14) * THREE_DAYS + 1234 + real_ms / 1000; }
struct RealTime : mesh::RTCClock {
  uint32_t getCurrentTime() override { return realTime(); }
  void setCurrentTime(uint32_t) override { }
} real_time;

// Anybody else on the air
struct Other : mesh::Mesh {
  TestRadio& radio;
  mesh::Identity peer;
  uint8_t secret[PUB_KEY_SIZE];
  uint32_t stamp = 0;
  bool repeats = false;
  std::string answer, text;
  int answers = 0;

  explicit Other(TestRadio& r) : mesh::Mesh(r, real_clock, chance, real_time, *new StaticPoolPacketManager(32), *new SimpleMeshTables()), radio(r) {
    self_id = mesh::LocalIdentity(&chance);
  }
  void talksTo(const mesh::Identity& id) { peer = id; self_id.calcSharedSecret(secret, id); }
  uint32_t next() { return stamp = std::max(stamp + 1, realTime()); }
  void go(mesh::Packet* p, bool flood) { flood ? sendFlood(p) : sendDirect(p, nullptr, 0); }

  void login(const char* password, bool flood = false) {
    uint8_t data[32];
    uint32_t t = next();
    memcpy(data, &t, 4);
    strcpy((char*)data + 4, password);
    go(createAnonDatagram(PAYLOAD_TYPE_ANON_REQ, self_id, peer, secret, data, 4 + strlen(password)), flood);
  }
  void ask(std::string question, bool flood = false) {
    uint32_t t = next();
    question.insert(0, (char*)&t, 4);
    answer.clear();
    go(createDatagram(PAYLOAD_TYPE_REQ, peer, secret, (const uint8_t*)question.data(), question.size()), flood);
  }
  void command(std::string line) {
    uint32_t t = next();
    line.insert(0, 1, (char)(TXT_TYPE_CLI_DATA << 2));
    line.insert(0, (char*)&t, 4);
    text.clear();
    go(createDatagram(PAYLOAD_TYPE_TXT_MSG, peer, secret, (const uint8_t*)line.data(), line.size()), false);
  }
  void advert(uint8_t type, const char* name, bool flood) {
    uint8_t app[MAX_ADVERT_DATA_SIZE];
    AdvertDataBuilder b(type, name);
    mesh::Packet* p = createAdvert(self_id, app, b.encodeTo(app));
    flood ? sendFlood(p) : sendZeroHop(p);
  }
  // The contact of somebody who isn't here, as BaseChatMesh::shareContactZeroHop() does it
  void shares(const char* name) {
    mesh::LocalIdentity gone(&chance);
    uint8_t app[MAX_ADVERT_DATA_SIZE];
    AdvertDataBuilder b(ADV_TYPE_CHAT, name);
    uint16_t codes[2] = {0, 0};
    sendZeroHop(createAdvert(gone, app, b.encodeTo(app)), codes);
  }
  // Something with this type. Nobody here can read it
  void something(uint8_t type) {
    mesh::Packet* p = obtainNewPacket();
    p->header = type << PH_TYPE_SHIFT;
    p->payload_len = 40;
    chance.random(p->payload, 40);
    sendFlood(p);
  }

  // As a repeater that is asked who is there
  void onControlDataRecv(mesh::Packet* p) override {
    if (!answers_discover || (p->payload[0] & 0xF0) != 0x80) return;
    uint8_t data[6 + PUB_KEY_SIZE] = {0x90 | ADV_TYPE_REPEATER, 20};
    memcpy(&data[2], &p->payload[2], 4);
    memcpy(&data[6], self_id.pub_key, PUB_KEY_SIZE);
    sendZeroHop(createControlData(data, sizeof(data)));
  }
  bool answers_discover = false;

  MyMesh* host = nullptr;   // if it sends with the repeater's radio, as the board does
  void logTx(mesh::Packet* p, int) override { if (host) host->guestSent(p); }

  bool allowPacketForward(const mesh::Packet*) override { return repeats; }
  int searchPeersByHash(const uint8_t* hash) override { return peer.isHashMatch(hash) ? 1 : 0; }
  void getPeerSharedSecret(uint8_t* to, int) override { memcpy(to, secret, PUB_KEY_SIZE); }
  void got(uint8_t type, const uint8_t* data, size_t len) {
    if (type == PAYLOAD_TYPE_RESPONSE) { answer.assign((const char*)data + 4, len - 4); answers++; }
    if (type == PAYLOAD_TYPE_TXT_MSG) text = std::string((const char*)data + 5, len - 5).c_str();
  }
  void onPeerDataRecv(mesh::Packet*, uint8_t type, int, const uint8_t*, uint8_t* data, size_t len) override { got(type, data, len); }
  bool onPeerPathRecv(mesh::Packet*, int, const uint8_t*, uint8_t*, uint8_t, uint8_t type, uint8_t* extra, uint8_t len) override {
    got(type & 15, extra, len);
    return false;
  }
};

struct World {
  std::unique_ptr<MyMesh> rep;
  std::vector<std::unique_ptr<TestRadio>> radios;
  std::vector<std::unique_ptr<Other>> others;
  struct Advert { uint64_t since; uint32_t time; bool flood; std::string name; };
  std::vector<Advert> adverts;   // of the repeater
  TestRadio* shared = nullptr;   // really the repeater's own, so it doesn't hear that

  World() {
    real_ms = started = 0;
    InternalFS = InternalFiles();
    radio_driver = TestRadio();
    board = TestBoard();
    start();
  }
  // As in main.cpp
  void start(int setup_ms = 0) {
    started = real_ms;
    rtc_clock = TestClock();
    static SimpleMeshTables* tables;
    tables = new SimpleMeshTables();
    rep.reset(new MyMesh(board, radio_driver, real_clock, chance, rtc_clock, *tables));
    IdentityStore store(InternalFS, "");
    if (!store.load("_main", rep->self_id)) {
      rep->self_id = mesh::LocalIdentity(&chance);
      store.save("_main", rep->self_id);
    }
    real_ms += setup_ms;   // the radio, the sensors
    rep->begin(&InternalFS);
    rep->announceAfterBoot(16000);
    adverts.clear();
    timed(0, 0);   // a new one sends an advert every two minutes
  }
  void timed(int minutes, int flood_hours) {
    rep->getNodePrefs()->advert_interval = minutes / 2;
    rep->getNodePrefs()->flood_advert_interval = flood_hours;
    rep->updateAdvertTimer();
    rep->updateFloodAdvertTimer();
  }
  Other& add() {
    radios.emplace_back(new TestRadio());
    others.emplace_back(new Other(*radios.back()));
    others.back()->begin();
    others.back()->talksTo(rep->self_id);
    return *others.back();
  }
  void run(uint64_t ms, int step = 20) {
    for (uint64_t end = real_ms + ms; real_ms < end; real_ms += step) {
      rep->loop();
      rtc_clock.tick();
      for (auto& o : others) o->loop();
      carry(radio_driver);
      for (auto& r : radios) carry(*r);
    }
  }
  void carry(TestRadio& from) {
    if (&from == shared && !from.isSendComplete()) return;   // nobody can repeat it before that
    for (auto& raw : from.air) {
      if (&from != &radio_driver && &from != shared) radio_driver.coming.push_back(raw);
      for (auto& r : radios) if (r.get() != &from) r->coming.push_back(raw);
      mesh::Packet p;
      if (&from != &radio_driver || !p.readFrom((const uint8_t*)raw.data(), raw.size()) || p.getPayloadType() != PAYLOAD_TYPE_ADVERT) continue;
      if (!rep->self_id.matches(p.payload)) continue;
      AdvertDataParser who(p.payload + PUB_KEY_SIZE + 4 + SIGNATURE_SIZE, p.payload_len - PUB_KEY_SIZE - 4 - SIGNATURE_SIZE);
      uint32_t time;
      memcpy(&time, p.payload + PUB_KEY_SIZE, 4);
      adverts.push_back({real_ms - started, time, p.isRouteFlood(), who.hasName() ? who.getName() : ""});
    }
    from.air.clear();
  }
  void rightClock() { rtc_clock.setCurrentTime(realTime()); }
};

static uint16_t u16(const std::string& s, size_t at) { return (uint8_t)s[at] | (uint8_t)s[at + 1] << 8; }
static uint8_t u8(const std::string& s, size_t at) { return s[at]; }
static std::string question(uint8_t what, uint16_t hour) { return {'\x42', (char)what, (char)(hour & 0xFF), (char)(hour >> 8)}; }
static uint16_t hourNow() { return realTime() / 3600 - HourStats::FIRST_HOUR; }
static void hex(const char* what, const std::string& s, size_t len) {
  printf("%s: ", what);
  for (size_t i = 0; i < len; i++) printf("%02x", (uint8_t)s[i]);
  printf("\n");
}

static void adverts() {
  // GPS has the time after 90 seconds, as on the P1 Pro
  World w;
  w.run(90 * 1000);
  check(w.adverts.empty(), "an advert with the wrong time");
  w.rightClock();
  w.run(3000);
  check(w.adverts.size() == 1 && w.adverts[0].time + 5 > realTime() && !w.adverts[0].flood, "not one with the right time: %zu", w.adverts.size());
  w.run(3600 * 1000);
  check(w.adverts.size() == 1, "%zu within an hour", w.adverts.size());

  // The time is right at once, and starting took 12 seconds
  World v;
  v.start(12 * 1000);
  v.rightClock();
  v.run(15 * 1000);
  check(v.adverts.empty(), "too early");
  v.run(5 * 1000);
  check(v.adverts.size() == 1, "not after 16 seconds");

  // Without the time. An admin sets it, and wants a flood right after that
  World x;
  Other& admin = x.add();
  x.run(11 * 60 * 1000);
  check(x.adverts.size() == 1 && x.adverts[0].since >= 600 * 1000, "not one after ten minutes: %zu", x.adverts.size());
  admin.login("password");
  x.run(3000);
  check(admin.answers == 1, "no answer to the login");
  admin.command("clock sync");
  x.run(900);
  check(admin.text.find("OK") == 0 && x.adverts.size() == 1, "the answer doesn't go first: '%s'", admin.text.c_str());
  admin.command("advert");
  x.run(10 * 1000);
  int floods = 0;
  for (size_t i = 1; i < x.adverts.size(); i++) {
    floods += x.adverts[i].flood;
    check(x.adverts[i].time != x.adverts[i - 1].time, "two with the same time");
    check(x.adverts[i].time + 15 > realTime(), "wrong time");
  }
  check(floods == 1, "%d floods", floods);

  // It is restarted again and again, and gets the time after a while or not at all
  World y;
  for (int i = 0; i < 20; i++) {
    y.start();
    y.run((20 + 10 * i) * 1000);
    if (i % 3) y.rightClock();
    y.run(60 * 1000);
    check(y.adverts.size() == (i % 3 ? 1 : 0), "restart %d: %zu adverts", i, y.adverts.size());
  }

  // The clock is sometimes wrong for a moment. An advert from next year would be the last one for all others
  for (int after = 3; after < 9; after++) {
    World u;
    u.timed(2, 3);
    u.run(20 * 1000);
    u.rightClock();
    rtc_clock.wrong_after = after;
    u.run(6 * 3600 * 1000, 100);
    check(u.adverts.size() > 10, "%zu adverts", u.adverts.size());
    for (auto& a : u.adverts) check(a.time < realTime() + 60, "wrong each %d times: an advert from the future", after);
  }

  // Timed ones: a flood every 12 hours, one nearby every two hours
  World z;
  z.timed(120, 12);
  z.run(30 * 1000);
  z.rightClock();
  z.run(48 * 3600ull * 1000, 100);
  int near = 0;
  floods = 0;
  for (auto& a : z.adverts) (a.flood ? floods : near)++;
  check(floods == 3 || floods == 4, "%d floods in two days", floods);
  check(near >= 19 && near <= 22, "%d nearby in two days", near);
}

static void hours(bool show) {
  World w;
  Other &admin = w.add(), &guest = w.add(), &near = w.add(), &far = w.add(), &quiet = w.add(), &silent = w.add();
  silent.answers_discover = true;
  near.repeats = true;
  w.run(20 * 1000);
  w.rightClock();
  strcpy(w.rep->getNodePrefs()->guest_password, "hello");
  admin.login("password");
  w.run(3000);
  guest.login("hello");
  w.run(3000);
  check(admin.answers == 1 && guest.answers == 1, "logins: %d %d", admin.answers, guest.answers);

  // Nothing is over yet
  admin.ask(question(32, 0));
  w.run(3000);
  check(admin.answer.size() >= 4 && u8(admin.answer, 0) == 32 && u8(admin.answer, 1) == 38 && u16(admin.answer, 2) == 0, "no answer without hours");
  if (show) hex("no hours", admin.answer, 4);
  guest.ask(question(32, 0));
  w.run(3000);
  check(guest.answer.empty(), "a guest gets an answer");
  // What it doesn't know, and a code that is too short
  std::string bad[] = {"\x42", "\x42\x22too short", "\x42\x23many more", std::string("\x42\0\0\0", 4), "\x41 "};
  for (auto& q : bad) {
    admin.ask(q);
    w.run(3000);
    check(admin.answer.empty(), "an answer to rubbish");
  }

  // A minute after the next full hour, then six hours: in each of them a few things
  w.run((3600 - realTime() % 3600 + 60) * 1000ull, 100);
  uint16_t first = hourNow();
  for (int h = 0; h < 6; h++) {
    board.batt = 4000 - 10 * h;
    board.temp = h % 2 ? -3.6f : 7.4f;
    for (int i = 0; i <= h; i++) {
      far.something(PAYLOAD_TYPE_GRP_TXT);
      w.run(20 * 1000, 100);
      far.something(PAYLOAD_TYPE_TXT_MSG);
      w.run(20 * 1000, 100);
    }
    if (h == 0) w.rep->sendSelfAdvertisement(0, true);   // comes back from the other repeater
    if (h == 3) quiet.advert(ADV_TYPE_REPEATER, "Quiet", false);
    if (h == 1) near.advert(ADV_TYPE_REPEATER, "Near", false);
    if (h == 1) far.advert(ADV_TYPE_CHAT, "Far", true);
    if (h == 2) admin.advert(ADV_TYPE_CHAT, "Admin", true);
    if (h == 2) far.shares("Gone");
    if (h == 2) admin.command("discover.neighbors");
    // Somebody looks at the counters and sets them back
    radio_driver.errors += h;
    char command[160] = "clear stats", reply[200] = "";
    if (h == 2) w.rep->handleCommand(0, command, reply);
    if (h == 2) radio_driver.errors = 4;   // right after that
    w.run((3600 - realTime() % 3600 + 60) * 1000ull, 100);
  }
  admin.ask(question(32, first));
  w.run(3000);
  std::string a = admin.answer;
  check(a.size() >= 156 && u16(a, 2) == 2, "size %zu, %d follow", a.size(), a.size() > 4 ? u16(a, 2) : -1);
  if (show) hex("4 hours, 2 more", a, 156);
  for (int h = 0; h < 4 && a.size() >= 156; h++) {
    std::string r = a.substr(4 + 38 * h, 38);
    check(u16(r, 0) == first + h, "hour %d instead of %d", u16(r, 0), first + h);
    check(u8(r, 2) >= 59 && u8(r, 2) <= 60, "%d minutes", u8(r, 2));
    check(u8(r, 3) == 0, "%d restarts", u8(r, 3));
    check(u16(r, 4) == 4000 - 10 * h, "battery %d", u16(r, 4));
    check((int8_t)r[8] == (h == 0 ? 7 : -4), "hour %d: temperature %d", h, (int8_t)r[8]);
    check(u8(r, 10) == 101, "noise %d", u8(r, 10));
    int own = h + 1;
    check(u16(r, 32) == own, "hour %d: %d channel messages", h, u16(r, 32));
    check(u16(r, 34) == own + (h == 2 ? 1 : 0), "hour %d: %d private messages", h, u16(r, 34));
    int ad = h == 1 || h == 2 ? 2 : h == 0 ? 0 : 1;
    check(u16(r, 30) == ad, "hour %d: %d adverts", h, u16(r, 30));
    // Each comes from its author, and again from the other repeater, if it is a flood. What this one
    // sends itself comes back once: an advert, and the answer to a command
    int its = h == 0 || h == 2;
    int floods = 2 * own + (h > 0 && h < 3);
    check(u16(r, 15) == 2 * floods + its, "hour %d: %d floods received", h, u16(r, 15));
    check(u16(r, 25) >= floods, "hour %d: %d duplicates", h, u16(r, 25));
    check(u16(r, 19) == floods + its, "hour %d: %d floods sent", h, u16(r, 19));
    check(u16(r, 23) == (h == 2 ? 6 : h), "hour %d: %d errors", h, u16(r, 23));
    check(u8(r, 27) == (h >= 2 ? 2 : 1), "hour %d: %d neighbours", h, u8(r, 27));
    check(u8(r, 28) == (h + 1) / 2, "hour %d: %d repeaters", h, u8(r, 28));
    check(u8(r, 29) == (h > 1 ? 2 : h), "hour %d: %d clients", h, u8(r, 29));
    // About 0.27 s each, and it hears twice as many as it sends
    check(u16(r, 11) > 0 && u16(r, 13) + (h == 0) > u16(r, 11), "hour %d: airtime %d %d", h, u16(r, 11), u16(r, 13));
  }
  // The next ones, and by flood no more than two
  admin.ask(question(32, first + 4));
  w.run(3000);
  check(u16(admin.answer, 2) == 0 && u16(admin.answer, 4) == first + 4 && u16(admin.answer, 42) == first + 5, "the next ones");
  admin.ask(question(32, first), true);
  w.run(8000);
  check(admin.answer.size() >= 80 && admin.answer.size() < 118 && u16(admin.answer, 2) == 4, "by flood: size %zu", admin.answer.size());

  // Deleted, twice because the answer got lost, and with an hour from the future
  for (int i = 0; i < 2; i++) {
    admin.ask(question(33, first + 2));
    w.run(3000);
    check(u8(admin.answer, 0) == 33 && u16(admin.answer, 1) == 3, "%d left", u16(admin.answer, 1));
  }
  if (show) hex("3 left", admin.answer, 3);
  guest.ask(question(33, 0xFFFF));
  w.run(3000);
  admin.ask(question(32, 0));
  w.run(3000);
  check(u16(admin.answer, 4) == first + 3 && u16(admin.answer, 2) == 0, "a guest deleted something");

  // Restarted by command: nothing is lost, also not from the running hour
  far.something(PAYLOAD_TYPE_GRP_TXT);
  w.run(30 * 1000 - real_ms % 20000);
  w.run(600);
  far.something(PAYLOAD_TYPE_GRP_TXT);   // and right before that
  w.run(1000);
  admin.command("reboot");
  w.run(3000);
  check(board.restarts == 1, "no restart");
  w.start();
  w.run(20 * 1000);
  w.rightClock();
  admin.login("password");
  w.run(3000);
  w.run((3600 - realTime() % 3600 + 60) * 1000ull, 100);
  admin.ask(question(32, 0));
  w.run(3000);
  a = admin.answer;
  check(u16(a, 4) == first + 3 && u16(a, 4 + 3 * 38) == first + 6 && u16(a, 2) == 0, "after the restart: first %d, last %d, %d follow", u16(a, 4) - first, u16(a, 4 + 3 * 38) - first, u16(a, 2));
  std::string restarted = a;
  // It runs for a day, so it saves twice more, into the same file
  w.run(26 * 3600ull * 1000, 1000);
  admin.command("reboot");
  w.run(3000);
  w.start();
  w.run(20 * 1000);
  w.rightClock();
  uint16_t from = 0, n = 0;
  do {
    admin.ask(question(32, from));
    w.run(3000);
    if (from == 0) check(admin.answer == a.substr(0, 2) + admin.answer.substr(2, 2) + a.substr(4), "the first ones changed");
    for (int i = 0; i < 4 && u16(admin.answer, 4 + 38 * i) >= from + (n == 0) && u16(admin.answer, 4 + 38 * i) > 0; i++, n++) {
      check(n == 0 || u16(admin.answer, 4 + 38 * i) == from, "hour %d is missing", from);
      from = u16(admin.answer, 4 + 38 * i) + 1;
    }
  } while (u16(admin.answer, 2) > 0);
  check(n == 30 && from == hourNow(), "%d hours, the last one %d", n, hourNow() - from);
  // It only added to the files, except for a new one after three days
  check(InternalFS.renames == 1, "%d files were written again", InternalFS.renames);
  a = restarted;
  check(u8(a, 4 + 3 * 38 + 3) == 1 && u16(a, 4 + 3 * 38 + 32) == 2, "the hour of the restart: %d restarts, %d channel messages", u8(a, 4 + 3 * 38 + 3), u16(a, 4 + 3 * 38 + 32));
}

// The flash gets full while the hours are saved. Those that were there before stay
// The board sends with the same radio. That counts as sent, and not as heard when somebody repeats it
static void guest() {
  World w;
  Other& admin = w.add();
  Other& board = w.add();
  Other& other = w.add();
  other.repeats = true;
  w.rep->guest = &board;
  board.host = w.rep.get();
  w.shared = &board.radio;
  w.run(20 * 1000);
  w.rightClock();
  admin.login("password");
  w.run((3600 - realTime() % 3600 + 60) * 1000ull);
  uint32_t ms = w.rep->getTotalAirTime(), flood = w.rep->getNumSentFlood(), direct = w.rep->getNumSentDirect();
  for (int i = 0; i < 40; i++) {
    board.something(PAYLOAD_TYPE_TXT_MSG);
    w.run(20 * 1000);
    if (i % 4 == 0) board.advert(ADV_TYPE_ROOM, "Board", false);
    w.run(20 * 1000);
  }
  ms = w.rep->getTotalAirTime() - ms + board.getTotalAirTime();
  flood = w.rep->getNumSentFlood() - flood + 40;
  direct = w.rep->getNumSentDirect() - direct + 10;
  w.run(3600 * 1000, 100);
  admin.ask(question(32, 0));
  w.run(3000);
  const std::string& a = admin.answer;
  int at = 4 + (u16(a, 0) >> 8 ? (a.size() >= 4 + 2 * 38 ? 38 : 0) : 0);
  check(u16(a, at + 19) == flood && u16(a, at + 21) == direct, "sent %d by flood and %d direct, not %u and %u", u16(a, at + 19), u16(a, at + 21), flood, direct);
  check(abs(u16(a, at + 11) - (int)(ms + 500) / 1000) <= 1 && ms > 10000, "%d seconds, not %u ms", u16(a, at + 11), ms);
  check(u16(a, at + 34) == 0, "%d private messages heard", u16(a, at + 34));
}

static void full() {
  // A new file doesn't get its name. The next one isn't added to that
  InternalFS = InternalFiles();
  HourFilesFS files(&InternalFS);
  for (bool works : {false, true}) {
    InternalFS.no_rename = !works;
    files.openToWrite(0, false);
    files.write((const uint8_t*)"what is new", 11);
    check(files.close() == works, "it says %d", !works);
  }
  check(InternalFS.all["/hours0"] == "what is new", "'%s'", InternalFS.all["/hours0"].c_str());
  // And what isn't needed any more doesn't come back
  InternalFS.no_rename = true;
  files.openToWrite(0, false);
  files.write((const uint8_t*)"older", 5);
  files.close();
  files.remove(0);
  InternalFS.no_rename = false;
  HourFilesFS later(&InternalFS);
  check(InternalFS.all.empty(), "%zu files are left", InternalFS.all.size());
  for (size_t left = 0; left < 300; left += 13) {
    World w;
    Other& admin = w.add();
    w.run(20 * 1000);
    w.rightClock();
    admin.login("password");
    w.run(13 * 3600ull * 1000, 1000);   // saved after 12 hours
    uint16_t from = hourNow() - 13;
    // The clock was ahead, so the file has to be written again
    rtc_clock.setCurrentTime(realTime() + 5 * 3600);
    w.run(100 * 1000);
    rtc_clock.setCurrentTime(realTime());
    w.run(100 * 1000);
    flash_left = left;
    admin.command("reboot");
    w.run(3000);
    flash_left = 1 << 30;
    for (auto& f : InternalFS.all) check(f.first.find(".new") == std::string::npos, "%zu bytes were left, and it left a part", left);
    // The power went while one was written, or before it got its name
    std::string name = InternalFS.exists("/hours0") ? "/hours0" : InternalFS.exists("/hours1") ? "/hours1" : InternalFS.exists("/hours2") ? "/hours2" : "/hours3";
    if (left % 2) InternalFS.all[name + ".new"] = "a part";
    else InternalFS.rename(name.c_str(), (name + ".new").c_str());
    w.start();
    w.run(20 * 1000);
    w.rightClock();
    w.run(20 * 1000);
    admin.login("password");
    w.run(3000);
    admin.ask(question(32, 0));
    w.run(3000);
    check(admin.answer.size() >= 156 && u16(admin.answer, 4) == from && u16(admin.answer, 2) >= 8, "%zu bytes were left: %d hours", left, u16(admin.answer, 2) + 4);
    for (auto& f : InternalFS.all) check(f.first.find(".new") == std::string::npos, "%s is still there", f.first.c_str());
  }
}

// Somebody erases everything at the serial port
static void erased() {
  // It can't be erased, so nothing is gone
  {
    World w;
    Other& admin = w.add();
    w.run(20 * 1000);
    w.rightClock();
    admin.login("password");
    w.run(5 * 3600ull * 1000, 1000);
    char command[160] = "erase", reply[200] = "";
    InternalFS.broken = true;
    w.rep->handleCommand(0, command, reply);
    InternalFS.broken = false;
    check(!strstr(reply, "OK"), "'%s'", reply);
    admin.ask(question(32, 0));
    w.run(3000);
    check(admin.answer.size() >= 156 && u16(admin.answer, 2) == 1, "the hours are gone: %d", u16(admin.answer, 2));
  }
  World w;
  Other& admin = w.add();
  w.run(20 * 1000);
  w.rightClock();
  admin.login("password");
  w.run(5 * 3600ull * 1000, 1000);
  char command[160] = "erase", reply[200] = "";
  w.rep->handleCommand(0, command, reply);
  check(strstr(reply, "OK"), "'%s'", reply);
  strcpy(command, "reboot");
  w.rep->handleCommand(0, command, reply);
  for (auto& f : InternalFS.all) check(f.first.find("/hours") != 0, "%s is there again", f.first.c_str());
}

static void prove(bool show) {
  World w;
  Other &admin = w.add(), &guest = w.add();
  w.run(1000);
  w.rightClock();
  strcpy(w.rep->getNodePrefs()->guest_password, "hello");
  admin.login("password");
  guest.login("hello");
  w.run(3000);
  std::string code = "0123456789abcdef";
  admin.ask("\x42\x22" + code);
  w.run(3000);
  check(admin.answer.size() >= 65 && u8(admin.answer, 0) == 34, "no signature");
  std::string message = std::string("MeshBBS owner 1", 16) + std::string((const char*)w.rep->self_id.pub_key, 32) + code;
  check(message.size() == 64, "%zu bytes", message.size());
  check(w.rep->self_id.verify((const uint8_t*)admin.answer.data() + 1, (const uint8_t*)message.data(), 64), "the signature is wrong");
  message[63]++;
  check(!w.rep->self_id.verify((const uint8_t*)admin.answer.data() + 1, (const uint8_t*)message.data(), 64), "it fits another code");
  if (show) {
    hex("public key", std::string((const char*)w.rep->self_id.pub_key, 32), 32);
    hex("code", code, 16);
    hex("signature, with 22 in front", admin.answer, 65);
  }
  guest.ask("\x42\x22" + code);
  w.run(3000);
  check(guest.answer.empty(), "for a guest too");
}

// Two months. The milliseconds start again after 48.5 days
static void months() {
  World w;
  Other& admin = w.add();
  w.run(20 * 1000);
  w.rightClock();
  uint64_t last = 0;
  for (int day = 0; day < 60; day++) {
    w.run(86400 * 1000ull, 1000);
    int off = (int)(rtc_clock.getCurrentTime() - realTime());
    check(abs(off) < 60, "day %d: the clock is %d s off", day, off);
  }
  admin.login("password");
  w.run(3000);
  uint16_t from = 0;
  int n = 0;
  for (;;) {
    admin.ask(question(32, from));
    w.run(3000);
    if (admin.answer.size() < 42) break;
    int here = u16(admin.answer, 2) > 0 ? 4 : 0;
    for (size_t at = 4; at + 38 <= admin.answer.size() && u16(admin.answer, at) >= from && (here || u16(admin.answer, at) > 0); at += 38) {
      uint16_t hour = u16(admin.answer, at);
      check(n == 0 || hour == from, "hour %d is missing", from);
      check(u8(admin.answer, at + 2) == 60, "hour %d ran for %d minutes", hour, u8(admin.answer, at + 2));
      from = hour + 1;
      n++;
    }
    if (u16(admin.answer, 2) == 0) break;
  }
  check(n == 720, "%d hours", n);
  check(from == hourNow(), "the last one is %d hours old", hourNow() - from);
}

int main(int argc, char** argv) {
  std::string what = argc > 1 ? argv[1] : "all";
  if (what == "adverts" || what == "all") adverts();
  if (what == "hours" || what == "all") hours(false);
  if (what == "guest" || what == "all") guest();
  if (what == "prove" || what == "all") prove(false);
  if (what == "full" || what == "all") full();
  if (what == "erased" || what == "all") erased();
  if (what == "months" || what == "all") months();
  if (what == "hex") { hours(true); prove(true); }
  printf("%s   %s\n", failed ? "FAILED" : "ok", what.c_str());
  return failed > 0;
}
