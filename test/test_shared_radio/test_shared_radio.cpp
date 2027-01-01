// Two nodes on one radio, with MeshCore's own scheduler and a chip that
// complains when it is used wrongly.
#include <gtest/gtest.h>
#include "Dispatcher.cpp"
#include "helpers/StaticPoolPacketManager.cpp"
#include <helpers/bbs/BbsTime.h>
#include <helpers/bbs/SharedRadio.h>
#include <string>
#include <vector>

using namespace mesh;

static unsigned long now_ms = 1000;
struct Clock : MillisecondClock { unsigned long getMillis() override { return now_ms; } };

struct Chip : Radio {
  std::vector<std::string> air, coming;
  unsigned long until = 0;
  bool sending = false, busy = false, refuse = false;
  int mistakes = 0, loops = 0;
  uint32_t getEstAirtimeFor(int len) override { return 10 + len * 4; }
  float packetScore(float, int) override { return 1; }
  int recvRaw(uint8_t* to, int) override {
    if (sending) mistakes++;   // would end the transmission
    if (sending || coming.empty()) return 0;
    std::string p = coming.front();
    coming.erase(coming.begin());
    memcpy(to, p.data(), p.size());
    return p.size();
  }
  bool startSendRaw(const uint8_t* b, int len) override {
    if (sending) mistakes++;
    if (refuse) return false;
    air.emplace_back((const char*)b, len);
    sending = true;
    until = now_ms + getEstAirtimeFor(len);
    return true;
  }
  bool isSendComplete() override { return sending && now_ms >= until; }
  void onSendFinished() override { sending = false; }
  void loop() override { loops++; }
  void triggerNoiseFloorCalibrate(int) override { if (sending) mistakes++; }
  void resetAGC() override { if (sending) mistakes++; }
  bool isInRecvMode() const override { return !sending; }
  bool isReceiving() override { return busy; }
  float getLastSNR() const override { return 5; }
  float getLastRSSI() const override { return -90; }
};

struct Node : Dispatcher {
  std::vector<std::string> heard;
  float snr = 0;
  Node(Radio& r, MillisecondClock& c, PacketManager& m) : Dispatcher(r, c, m) { begin(); }
  DispatcherAction onRecvPacket(Packet* p) override {
    heard.emplace_back((const char*)p->payload, p->payload_len);
    snr = p->getSNR();
    return ACTION_RELEASE;
  }
  int calcRxDelay(float, uint32_t) const override { return 0; }
  float getAirtimeBudgetFactor() const override { return 0; }
  void say(const std::string& text) {
    Packet* p = obtainNewPacket();
    ASSERT_NE(p, nullptr);
    p->header = ROUTE_TYPE_FLOOD | (PAYLOAD_TYPE_RAW_CUSTOM << PH_TYPE_SHIFT);
    p->path_len = 0;
    p->payload_len = text.size();
    memcpy(p->payload, text.data(), text.size());
    sendPacket(p, 1);
  }
  bool ok() const { return _err_flags == 0; }
};

struct World {
  Clock clock;
  Chip chip;
  SharedRadio radio;
  StaticPoolPacketManager one{16}, two{16};
  Node host, guest;
  explicit World(bool hears = true, bool on = true) : radio(chip, hears), host(radio.host, clock, one), guest(radio.guest, clock, two) { radio.setGuestOn(on); }
  void pass(int ms) {
    for (int i = 0; i < ms; i++) {
      now_ms++;
      host.loop();
      if (radio.isGuestOn()) guest.loop();
    }
  }
  void arrives(const std::string& text) { chip.coming.push_back(std::string("\x3d\x00", 2) + text); }
};
using Texts = std::vector<std::string>;

TEST(SharedRadio, BothHearEverything) {
  World w;
  for (auto t : {"one", "two", "three", "four", "five"}) w.arrives(t);
  w.pass(50);
  EXPECT_EQ(w.host.heard, (Texts{"one", "two", "three", "four", "five"}));
  EXPECT_EQ(w.guest.heard, w.host.heard);
  EXPECT_EQ(w.guest.snr, 5);
}

TEST(SharedRadio, TheyTakeTurnsAndHearEachOther) {
  World w;
  for (int i = 0; i < 5; i++) {
    w.host.say("host " + std::to_string(i));
    w.guest.say("guest " + std::to_string(i));
  }
  w.pass(5000);
  EXPECT_EQ(w.chip.air.size(), 10u);
  EXPECT_EQ(w.host.heard.size(), 5u);
  EXPECT_EQ(w.guest.heard.size(), 5u);
  EXPECT_EQ(w.host.snr, 12);
  EXPECT_EQ(w.chip.mistakes, 0);
  EXPECT_TRUE(w.host.ok() && w.guest.ok());
}

// What a repeater passes on, its guest has heard before. And a repeater would only repeat its guest
TEST(SharedRadio, ARepeaterAndItsGuestDoNotHearEachOther) {
  World w(false);
  w.guest.say("hello");
  w.host.say("advert");
  w.pass(1000);
  EXPECT_EQ(w.chip.air.size(), 2u);
  EXPECT_TRUE(w.host.heard.empty());
  EXPECT_TRUE(w.guest.heard.empty());
}

TEST(SharedRadio, SwitchedOffItIsAsIfNobodyWereThere) {
  World w(true, false);
  w.guest.say("not a word");
  w.host.say("just me");
  w.arrives("news");
  w.pass(1000);
  EXPECT_EQ(w.chip.air.size(), 1u);
  EXPECT_EQ(w.host.heard, (Texts{"news"}));
  EXPECT_TRUE(w.guest.heard.empty());
  EXPECT_EQ(w.chip.loops, 1000);
}

TEST(SharedRadio, SwitchingOffWhileSendingLeavesTheRadioFree) {
  World w;
  w.guest.say(std::string(100, 'x'));
  w.pass(20);
  ASSERT_TRUE(w.chip.sending);
  w.radio.setGuestOn(false);
  w.host.say("still works");
  w.pass(3000);
  EXPECT_EQ(w.chip.air.size(), 2u);
  EXPECT_EQ(w.chip.mistakes, 0);
  EXPECT_FALSE(w.chip.sending);
}

TEST(SharedRadio, AStuckGuestDoesNotSilenceTheHost) {
  World w;
  w.guest.say("stuck");
  w.pass(5);
  ASSERT_TRUE(w.chip.sending);
  w.chip.until = now_ms + 1000000;   // the chip never reports the end
  w.radio.setGuestOn(false);
  w.host.say("first");
  w.pass(6000);
  w.host.say("second");
  w.pass(1000);
  EXPECT_EQ(w.chip.air.back().substr(2), "second");
  EXPECT_FALSE(w.chip.sending);
}

TEST(SharedRadio, TheGuestNeverCutsTheHostOff) {
  World w;
  w.chip.busy = true;
  w.guest.say("hi");
  w.pass(3900);          // the guest is about to lose its patience
  w.chip.busy = false;
  w.host.say(std::string(180, 'h'));
  w.pass(5);
  w.chip.until = now_ms + 1000;
  w.pass(900);
  EXPECT_TRUE(w.chip.sending);
  EXPECT_EQ(w.chip.air.back().size(), 182u);
  w.pass(3000);
  EXPECT_TRUE(w.host.ok());
}

// Whatever happens in whatever order: no packet of the host is lost, and the
// chip is never disturbed
TEST(SharedRadio, AnyOrder) {
  unsigned x = 12345;
  auto rnd = [&](int n) { x = x * 1103515245 + 12345; return (int)((x >> 16) % n); };
  World w;
  int host = 0, guest = 0, came = 0;
  for (int i = 0; i < 300000; i++) {
    int what = rnd(5000);
    if (what == 0) { w.host.say("h" + std::string(rnd(150), 'h')); host++; }
    if (what == 1) { w.guest.say("g" + std::string(rnd(150), 'g')); guest++; }
    if (what == 2 && !w.chip.sending) { w.arrives("a" + std::to_string(came++)); }
    if (what == 3) w.chip.busy = !w.chip.busy;
    if (what < 50) w.chip.busy = false;
    w.pass(1);
  }
  w.chip.busy = false;
  w.pass(20000);
  EXPECT_GT(host, 20);
  EXPECT_EQ(w.chip.air.size(), size_t(host + guest));
  EXPECT_EQ(w.host.heard.size(), size_t(came + guest));
  EXPECT_EQ(w.guest.heard.size(), size_t(came + host));
  EXPECT_EQ(w.chip.mistakes, 0);
}

// On the nRF52 the milliseconds start again earlier. The board's dates must not jump ahead by 28 hours
TEST(BbsTime, WhenTheMillisecondsStartAgain) {
  const uint32_t NRF52 = (uint32_t)((((uint64_t)1 << 32) * 1000) / 1024);
  EXPECT_EQ(NRF52, 4194304000u);
  for (uint32_t end : {0u, NRF52}) {
    EXPECT_EQ(bbs_passed(1000, 1000, end), 0u);
    EXPECT_EQ(bbs_passed(0, 5000, end), 5000u);
    EXPECT_EQ(bbs_passed(end - 1, 0, end), 1u);
    EXPECT_EQ(bbs_passed(end - 300, 200, end), 500u);
  }
  // 200 days, looking at the clock every now and then
  uint64_t real = 0, ours = 0;
  uint32_t last = 0;
  while (real < 200ull * 86400 * 1000) {
    real += 100 + real % 7000;
    uint32_t now = real % NRF52;
    ours += bbs_passed(last, now, NRF52);
    last = now;
  }
  EXPECT_EQ(ours, real);
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
