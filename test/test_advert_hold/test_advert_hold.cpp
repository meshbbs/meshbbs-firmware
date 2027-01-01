#include <gtest/gtest.h>
#include <algorithm>
#include <vector>
#include "helpers/AdvertHold.h"

static const uint32_t MAY_2024 = 1715770351;   // where VolatileRTCClock starts
static const uint32_t BUILT = 1798675200;
static const uint32_t MINUTE = 60 * 1000;

// A repeater, and somebody nearby who follows the rule of BaseChatMesh::onAdvertRecv
struct Repeater {
  AdvertHold hold;
  uint32_t ms = 0, clock = MAY_2024, set_at = 0;
  uint32_t local_every = 0, next_local = 0;
  uint32_t flood_every = 0, next_flood = 0;
  uint32_t full_until = 0;          // no packet is free until then
  std::vector<uint32_t> sent;       // when, since the start
  std::vector<uint32_t> times;      // the time in each of them
  std::vector<AdvertHold::Kind> kinds;
  uint32_t last_heard = 0;
  int accepted = 0;

  void start(uint32_t shows, uint32_t from_ms = 0) {
    ms = from_ms;
    clock = shows;
    set_at = from_ms;
    sent.clear();
    times.clear();
    kinds.clear();
    accepted = 0;
    hold = AdvertHold();
    hold.begin(BUILT, ms);
    hold.announce(16000);
    next_local = ms + local_every;
    next_flood = ms + flood_every;
  }
  void setClock(uint32_t time) { clock = time; set_at = ms; }
  uint32_t now() { return clock + (ms - set_at) / 1000; }
  bool advert(uint32_t since) {
    if (since < full_until) return false;
    sent.push_back(since);
    times.push_back(now());
    if (now() > last_heard) { last_heard = now(); accepted++; }
    return true;
  }
  bool over(uint32_t every, uint32_t at) { return every && (int32_t)(ms - at) > 0; }   // as millisHasNowPassed()
  void run(uint32_t for_ms, uint32_t from) {
    for (uint32_t end = ms + for_ms; ms != end; ms += 500) {
      // As in MyMesh::loop() of the repeater
      AdvertHold::Kind kind = hold.next(now(), ms, over(local_every, next_local), over(flood_every, next_flood));
      if (kind == AdvertHold::NOTHING || !advert(ms - from)) continue;
      kinds.push_back(kind);
      bool asked = hold.isAsked();
      hold.sent(now(), ms);
      if (asked) continue;
      if (kind == AdvertHold::FLOOD) { next_flood = ms + flood_every; hold.restarted(AdvertHold::FLOOD); }
      next_local = ms + local_every;
      hold.restarted(AdvertHold::LOCAL);
    }
  }
  int floods() { return std::count(kinds.begin(), kinds.end(), AdvertHold::FLOOD); }
  void neverTheSame() {
    for (size_t i = 1; i < times.size(); i++) EXPECT_NE(times[i], times[i - 1]) << i;
  }
};

TEST(AdvertHold, WaitsForTheClock) {
  Repeater r;
  r.last_heard = BUILT + 86400;
  r.start(MAY_2024);
  r.run(90 * 1000, 0);
  EXPECT_TRUE(r.sent.empty());
  EXPECT_TRUE(r.hold.isHolding());
  r.setClock(BUILT + 2 * 86400);   // GPS
  r.run(60 * MINUTE, 0);
  ASSERT_EQ(r.sent.size(), 1u);
  EXPECT_EQ(r.sent[0], 90u * 1000);
  EXPECT_EQ(r.accepted, 1);
}

TEST(AdvertHold, KeepsTheFirstDelayIfTheClockIsRight) {
  Repeater r;
  r.start(BUILT + 5);
  r.run(60 * MINUTE, 0);
  EXPECT_EQ(r.sent, std::vector<uint32_t>{16000});
  // Also if the clock gets right before that
  r.start(MAY_2024);
  r.run(3000, 0);
  r.setClock(BUILT + 100);
  r.run(60 * MINUTE, 0);
  EXPECT_EQ(r.sent, std::vector<uint32_t>{16000});
}

TEST(AdvertHold, DoesNotWaitForEver) {
  Repeater r;
  r.start(MAY_2024);
  r.run(24 * 60 * MINUTE, 0);
  EXPECT_EQ(r.sent, std::vector<uint32_t>{AdvertHold::LONGEST});
  EXPECT_FALSE(r.hold.isHolding());
  // Once more when somebody sets the clock, and only once
  r.setClock(BUILT + 1000);
  r.run(24 * 60 * MINUTE, 0);
  ASSERT_EQ(r.sent.size(), 2u);
  EXPECT_EQ(r.sent[1], 24u * 60 * MINUTE);
  EXPECT_EQ(r.accepted, 2);
  EXPECT_GE(r.times[1], BUILT);
}

TEST(AdvertHold, TimedAdvertsWaitToo) {
  Repeater r;
  r.local_every = 2 * MINUTE;
  r.start(MAY_2024);
  r.run(5 * MINUTE, 0);
  EXPECT_TRUE(r.sent.empty());
  r.setClock(BUILT + 1);
  r.run(4 * MINUTE + 1500, 0);
  // Not two at once: the first one at the time when the clock is set, then every two minutes
  EXPECT_EQ(r.sent, (std::vector<uint32_t>{5 * MINUTE, 7 * MINUTE + 500, 9 * MINUTE + 1000}));
}

TEST(AdvertHold, NothingToAnnounce) {
  AdvertHold h;
  h.begin(BUILT, 0);
  EXPECT_EQ(h.next(BUILT, 20000, false, false), AdvertHold::NOTHING);
  EXPECT_FALSE(h.isHolding());
}

// Some clocks start with a date far in the future. Whoever gets that ignores all others for years
TEST(AdvertHold, NeverWithATimeInTheFuture) {
  Repeater r;
  r.local_every = 60 * MINUTE;
  r.start(3471292800);   // 2080
  r.run(24 * 60 * MINUTE, 0);
  EXPECT_TRUE(r.sent.empty());
  EXPECT_TRUE(r.hold.isHolding());
  r.setClock(BUILT + 1000);
  r.run(MINUTE, 0);
  EXPECT_EQ(r.sent.size(), 1u);
  EXPECT_EQ(r.accepted, 1);
  // Ten years are possible
  r.start(BUILT + AdvertHold::TEN_YEARS - 100);
  r.run(MINUTE, 0);
  EXPECT_EQ(r.sent.size(), 1u);
}

TEST(AdvertHold, TriesAgainIfNoPacketIsFree) {
  Repeater r;
  r.full_until = 40000;
  r.start(BUILT + 5);
  r.run(60 * MINUTE, 0);
  EXPECT_EQ(r.sent, std::vector<uint32_t>{40000});
}

// A flood is heard nearby too, so it is enough
TEST(AdvertHold, AFloodAnnouncesToo) {
  Repeater r;
  r.flood_every = 180 * MINUTE;
  r.start(MAY_2024);
  r.run(180 * MINUTE + 500, 0);
  EXPECT_EQ(r.sent, std::vector<uint32_t>{AdvertHold::LONGEST});
  r.setClock(BUILT + 1000);
  r.run(60 * MINUTE, 0);
  EXPECT_EQ(r.sent, (std::vector<uint32_t>{AdvertHold::LONGEST, 180 * MINUTE + 500}));
  EXPECT_EQ(r.floods(), 1);
}

// Two in the same second would be the same packet, and others drop the second one
TEST(AdvertHold, NeverTwoInTheSameSecond) {
  for (int before = -5; before <= 5; before++) {
    Repeater r;
    r.flood_every = 180 * MINUTE;
    r.local_every = 178 * MINUTE;
    r.start(MAY_2024);
    r.run(120 * 1000 - before * 500, 0);
    r.setClock(BUILT + 1000);
    r.run(24 * 60 * MINUTE, 0);
    r.neverTheSame();
    EXPECT_EQ(r.floods(), 8) << before;
    // Somebody sets the clock and wants a flood right after that, or first one nearby
    for (bool both : {false, true}) {
      r.start(MAY_2024);
      r.run(11 * MINUTE, 0);
      r.setClock(BUILT + 200000);
      r.run(before > 0 ? before * 500 : 0, 0);
      if (both) r.hold.ask(AdvertHold::LOCAL);
      if (both) r.run(500, 0);
      r.hold.ask(AdvertHold::FLOOD);
      r.run(5000, 0);
      r.neverTheSame();
      EXPECT_EQ(r.floods(), 1);
      // One after ten minutes, one when the clock got right, and those that were asked for. The
      // flood is enough if the other one hadn't gone out yet
      EXPECT_EQ(r.sent.size(), 2u + (before > 0) + (both && before != 1)) << before;
      EXPECT_FALSE(r.hold.isAsked());
    }
  }
  // Also if the clock stands still
  AdvertHold h;
  h.begin(BUILT, 0);
  h.sent(BUILT + 5, 1000);
  h.ask(AdvertHold::FLOOD);
  EXPECT_EQ(h.next(BUILT + 5, 2999, false, false), AdvertHold::NOTHING);
  EXPECT_EQ(h.next(BUILT + 5, 3000, false, false), AdvertHold::FLOOD);
}

// Whoever types it gets it, whatever the clock shows
TEST(AdvertHold, SomebodyAsks) {
  for (uint32_t clock : {MAY_2024, 3471292800u, BUILT + 5}) {
    Repeater r;
    r.flood_every = r.local_every = 180 * MINUTE;
    r.start(clock);
    r.run(3000, 0);
    r.hold.ask(AdvertHold::FLOOD);
    r.hold.ask(AdvertHold::LOCAL);
    r.run(3000, 0);
    EXPECT_EQ(r.sent, std::vector<uint32_t>{3000});
    EXPECT_EQ(r.floods(), 1);
    // That was the announcement too, if the clock was right. The timers go on as before
    r.run(60 * 1000, 0);
    EXPECT_EQ(r.sent.size(), 1u);
    EXPECT_EQ(r.next_flood, 180 * MINUTE);
  }
}

// After 25 days, a timer that is over looks like one that isn't
TEST(AdvertHold, TheClockIsWrongForWeeks) {
  Repeater r;
  r.flood_every = 180 * MINUTE;
  r.start(3471292800);   // 2080
  r.run(30 * 24 * 60 * MINUTE, 0);
  EXPECT_TRUE(r.sent.empty());
  r.setClock(BUILT + 1000);
  r.run(MINUTE, 0);
  EXPECT_EQ(r.floods(), 1);
  // But not if it was switched off
  r.start(3471292800);
  r.run(200 * MINUTE, 0);
  r.flood_every = 0;
  r.hold.restarted(AdvertHold::FLOOD);
  r.setClock(BUILT + 1000);
  r.run(MINUTE, 0);
  EXPECT_EQ(r.floods(), 0);
}

// GPS can also give a wrong time later
TEST(AdvertHold, StopsIfTheClockGoesWrong) {
  Repeater r;
  r.local_every = 60 * MINUTE;
  r.start(BUILT + 5);
  r.run(5000, 0);
  r.setClock(3471292800);   // 2080, before the first advert
  r.run(5 * 60 * MINUTE, 0);
  EXPECT_TRUE(r.sent.empty());
  r.setClock(BUILT + 20000);
  r.run(63 * MINUTE, 0);
  EXPECT_EQ(r.sent.size(), 2u);
  // And after that
  r.setClock(3471292800);
  r.run(5 * 60 * MINUTE, 0);
  EXPECT_EQ(r.sent.size(), 2u);
  r.setClock(BUILT + 50000);
  r.run(61 * MINUTE, 0);
  EXPECT_GE(r.sent.size(), 3u);
  EXPECT_EQ(r.accepted, (int)r.sent.size());
}

// Nothing is wrong with the time itself, but it is months ahead or behind just when an advert is due. That
// has to stay like that for a minute. If it does, somebody set the clock
TEST(AdvertHold, MonthsAheadForAMoment) {
  const uint32_t MONTHS = 100 * 86400;
  for (uint32_t off : {MONTHS, 0 - MONTHS, 200u, 0 - 200u}) {
    for (uint32_t seconds : {1, 30, 59}) {
      Repeater r;
      r.local_every = 600 * MINUTE;
      r.start(BUILT + 200 * 86400, 500);   // so the seconds of both don't change together
      for (size_t round = 1; round < 4; round++) {   // the same again each time
        r.run(10 * MINUTE, 500);
        EXPECT_EQ(r.sent.size(), round);
        r.setClock(r.now() + off);
        r.next_local = r.ms - 1;
        r.run(seconds * 1000, 500);
        EXPECT_EQ(r.sent.size(), round) << off << " " << seconds;
        r.setClock(r.now() - off);
        r.run(2000, 500);
        EXPECT_EQ(r.sent.size(), round + 1) << off << " " << seconds << ": at once when it is right again";
      }
      EXPECT_EQ(r.accepted, 4);
      for (uint32_t time : r.times) EXPECT_LT(time - (BUILT + 200 * 86400), 40 * 60u);
    }
  }
  // It stays like that
  Repeater r;
  r.local_every = 60 * MINUTE;
  r.start(BUILT + 1000);
  r.run(59 * MINUTE, 0);
  r.setClock(r.now() + MONTHS);
  r.run(MINUTE - 1000, 0);
  EXPECT_EQ(r.sent.size(), 1u);
  r.run(3 * MINUTE, 0);
  EXPECT_EQ(r.sent.size(), 2u);
  // Each time another one
  for (uint32_t i = 0; i < 400; i++) {
    r.setClock(BUILT + MONTHS + (i % 2 ? 1 : 2) * MONTHS);
    r.run(30 * 1000, 0);
  }
  EXPECT_EQ(r.sent.size(), 2u);
  // It jumps, and then it shows a time that can't be right. After ten minutes the adverts go on
  Repeater x;
  x.local_every = 60 * MINUTE;
  x.start(BUILT + 1000);
  x.run(20 * MINUTE, 0);
  x.setClock(x.now() + MONTHS);
  x.run(30 * 1000, 0);
  x.setClock(BUILT - 200 * 86400);
  x.run(130 * MINUTE, 0);
  EXPECT_EQ(x.sent.size(), 3u);
  // And the time from before that has to show for a minute again
  x.next_local = x.ms - 1;
  x.setClock(BUILT + 1000 + 200 * 60 + MONTHS);
  x.run(50 * 1000, 0);
  EXPECT_EQ(x.sent.size(), 3u);
  x.run(20 * 1000, 0);
  EXPECT_EQ(x.sent.size(), 4u);
  // But an admin can always send one
  r.hold.ask(AdvertHold::FLOOD);
  r.run(3000, 0);
  EXPECT_EQ(r.sent.size(), 3u);
}

// A clock that is a bit too early goes on, but that doesn't make it right
TEST(AdvertHold, GettingOlderIsNotGettingRight) {
  Repeater r;
  r.start(BUILT - 3600);
  r.run(5 * 60 * MINUTE, 0);
  EXPECT_EQ(r.sent, std::vector<uint32_t>{AdvertHold::LONGEST});
  EXPECT_FALSE(r.hold.isRight(r.now()));
  r.setClock(BUILT + 86400);
  r.run(MINUTE, 0);
  EXPECT_EQ(r.sent.size(), 2u);
  EXPECT_TRUE(r.hold.isRight(r.now()));
}

// It is restarted again and again. Whoever is nearby gets each new name, and nothing is sent in vain
TEST(AdvertHold, SeveralRestartsWithGps) {
  Repeater r;
  uint32_t real = BUILT + 86400;
  for (int i = 0; i < 20; i++) {
    r.start(MAY_2024);
    uint32_t until_fix = (20 + 7 * i) * 1000;
    r.run(until_fix, 0);
    real += until_fix / 1000;
    r.setClock(real);
    r.run(MINUTE, 0);
    real += 60;
    ASSERT_EQ(r.sent.size(), 1u) << i;
    EXPECT_EQ(r.accepted, 1) << i;
  }
  // Without the time for less than ten minutes: nothing at all
  for (int i = 0; i < 20; i++) {
    r.start(MAY_2024);
    r.run(9 * MINUTE, 0);
    EXPECT_TRUE(r.sent.empty());
  }
}

// The milliseconds start again after 49 days
TEST(AdvertHold, MillisecondsStartAgain) {
  Repeater r;
  uint32_t from = 0u - 5000;
  r.start(MAY_2024, from);
  r.run(AdvertHold::LONGEST + MINUTE, from);
  EXPECT_EQ(r.sent, std::vector<uint32_t>{AdvertHold::LONGEST});
  // And after that it doesn't hold anything again
  r.hold.next(MAY_2024, from + 1, false, false);
  EXPECT_FALSE(r.hold.isHolding());
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
