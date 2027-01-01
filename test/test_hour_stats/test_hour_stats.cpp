#include <gtest/gtest.h>
#include <map>
#include <random>
#include <string>
#include <vector>
#include "helpers/HourStats.h"

using Record = HourStats::Record;
static const uint32_t HOUR = 3600;
static const uint32_t START = (HourStats::FIRST_HOUR + 8760) * HOUR;   // 2027-01-01
static const uint32_t MAY_2024 = 1715770351;

// The flash: only what was closed is really there, and a new file only replaces the old one if it is complete
struct Files : HourFiles {
  std::map<int, std::string> disk;
  std::string open;
  int file = -1;
  size_t at = 0, most = 100000;
  int writes = 0, rewritten = 0;
  bool adds = false, broken = false;
  size_t bytes = 0;
  bool openToRead(int i) override {
    if (!disk.count(i)) return false;
    open = disk[i];
    at = 0;
    file = -1;
    return true;
  }
  size_t read(uint8_t* to, size_t len) override {
    size_t n = std::min(len, open.size() - at);
    memcpy(to, open.data() + at, n);
    at += n;
    return n;
  }
  bool openToWrite(int i, bool add) override {
    EXPECT_TRUE(!add || disk.count(i));
    file = i;
    adds = add;
    rewritten += !add;
    if (broken) return false;
    open = add ? disk[i] : "";
    return true;
  }
  bool write(const uint8_t* from, size_t len) override {
    open.append((const char*)from, len);
    bytes += len;
    return true;
  }
  bool close() override {
    if (file < 0) return true;
    size_t all = open.size();
    for (auto& f : disk) all += f.first == file ? 0 : f.second.size();
    int i = file;
    file = -1;
    if (all > most || broken) {
      if (adds) disk[i] = open.substr(0, std::max(disk[i].size(), open.size() - 50));   // a part of it
      return false;
    }
    disk[i] = open;
    writes++;
    return true;
  }
  bool no_remove = false;
  bool remove(int i) override { return !no_remove && (disk.erase(i), true); }
};

struct Node {
  Files files;
  std::unique_ptr<HourStats> h;
  uint64_t up = 0;
  uint32_t real = START, shown = 0;    // the clock of the node is so many seconds off
  int32_t off = 0;
  bool knows = true;
  HourStats::Totals total;
  int batt = 4000, temp = 20, noise = -95;
  uint32_t busy = 0;                   // so many seconds between two looks at the clock

  Node() { start(); }
  void start() {
    h.reset(new HourStats());
    h->begin(&files);
    up = 0;
    memset(&total, 0, sizeof(total));
  }
  uint32_t clock() { return knows ? real + off : MAY_2024 + up / 1000; }
  // One packet a second of each kind
  void run(uint32_t seconds) {
    for (uint32_t i = 0; i < seconds; i++) {
      real++;
      up += 1000;
      total.recv_flood++;
      total.sent_direct += 2;
      total.sent_ms += 100;
      total.heard_ms += 300;
      if (h->isDue(up) && (busy == 0 || real % busy == 0)) h->tick(clock(), knows, up, total, batt, temp, noise);
    }
  }
  void restart() { h->save(up); start(); }
  std::vector<Record> get(uint16_t from = 0, size_t most = 156) {
    std::vector<Record> all;
    uint8_t out[160];
    for (;;) {
      size_t n = h->get(from, out, most);
      EXPECT_EQ(out[0], 32);
      EXPECT_EQ(out[1], 38);
      EXPECT_EQ((n - 4) % 38, 0u);
      EXPECT_LE(n, most);
      for (size_t i = 4; i < n; i += 38) {
        Record r;
        memcpy(&r, out + i, 38);
        EXPECT_GE(r.hour, from);
        all.push_back(r);
        from = r.hour + 1;
      }
      if (out[2] == 0 && out[3] == 0) return all;
      EXPECT_GT(n, 4u);
    }
  }
  uint16_t hour() { return clock() / HOUR - HourStats::FIRST_HOUR; }
};

static void inOrder(const std::vector<Record>& all) {
  for (size_t i = 1; i < all.size(); i++) ASSERT_GT(all[i].hour, all[i - 1].hour);
  for (auto& r : all) ASSERT_LE(r.minutes, 60);
}

TEST(HourStats, OneRecordForEachHour) {
  Node n;
  n.run(HOUR - 1);
  EXPECT_TRUE(n.get().empty()) << "the hour that is still running isn't there";
  n.batt = 3900;
  n.temp = -7;
  n.noise = -101;
  n.run(3 * HOUR);
  auto all = n.get();
  ASSERT_EQ(all.size(), 3u);
  inOrder(all);
  EXPECT_EQ(all[0].hour, 8760);
  for (auto& r : all) {
    EXPECT_EQ(r.minutes, 60);
    EXPECT_NEAR(r.recv_flood, 3600, 20);
    EXPECT_NEAR(r.sent_direct, 7200, 40);
    EXPECT_NEAR(r.air_sent, 360, 2);
    EXPECT_NEAR(r.air_heard, 1080, 6);
    EXPECT_EQ(r.recv_direct, 0);
  }
  EXPECT_EQ(all[0].restarts, 1);
  EXPECT_EQ(all[1].restarts, 0);
  EXPECT_EQ(all[0].batt_min, 4000);
  EXPECT_EQ(all[1].batt_max, 3900);
  EXPECT_EQ(all[1].temp_min, -7);
  EXPECT_EQ(all[0].noise, 95);
  EXPECT_EQ(all[2].noise, 101);
}

TEST(HourStats, TheBytes) {
  Node n;
  n.run(2 * HOUR);
  uint8_t out[156];
  memset(out, 0xEE, sizeof(out));
  // Nothing newer than that, or nothing at all: an answer nevertheless
  EXPECT_EQ(n.h->get(9000, out, 156), 4u);
  EXPECT_EQ(std::string((char*)out, 4), std::string("\x20\x26\0\0", 4));
  EXPECT_EQ(out[4], 0xEE);
  n.run(6 * HOUR);
  ASSERT_EQ(n.h->get(0, out, 156), 156u);
  EXPECT_EQ(out[2], 4) << "eight are over, four are in here";
  EXPECT_EQ(out[4] | out[5] << 8, 8760);
  EXPECT_EQ(out[6], 60);
  EXPECT_EQ(out[8] | out[9] << 8, 4000);
  EXPECT_EQ(out[14], 95);
  EXPECT_NEAR(out[4 + 15] | out[4 + 16] << 8, 3600, 20);
  EXPECT_EQ(out[4 + 38] | out[4 + 39] << 8, 8761);
  ASSERT_EQ(n.h->get(8763, out, 80), 80u) << "by flood";
  EXPECT_EQ(out[2], 3);
  EXPECT_EQ(out[4] | out[5] << 8, 8763);
  EXPECT_EQ(n.get(0, 80).size(), 8u);
}

TEST(HourStats, WhatComesBy) {
  Node n;
  n.run(20);
  auto& h = *n.h;
  h.received(1, HourStats::ADVERT);
  h.received(1, HourStats::ADVERT);     // from another repeater
  h.received(2, HourStats::CHANNEL);
  h.received(3, HourStats::CHANNEL);
  h.received(4, HourStats::DIRECT);
  h.received(5, HourStats::OTHER);
  h.sent(6);
  h.received(6, HourStats::DIRECT);     // somebody repeats what this node sent
  for (uint8_t first : {0, 7, 7, 200, 255}) h.heardDirectly(first);
  h.heardAdvert(11, HourStats::REPEATER, n.up);
  h.heardAdvert(11, HourStats::REPEATER, n.up);
  h.heardAdvert(12, HourStats::REPEATER, n.up);
  h.heardAdvert(13, HourStats::CLIENT, n.up);
  n.total.errors = 3;
  n.total.duplicates = 9;
  n.total.posts = 2;
  n.run(25 * HOUR);
  auto all = n.get();
  ASSERT_EQ(all.size(), 25u);
  auto& r = all[0];
  EXPECT_EQ(r.adverts, 1);
  EXPECT_EQ(r.channel, 2);
  EXPECT_EQ(r.direct, 1);
  EXPECT_EQ(r.neighbours, 4);
  EXPECT_EQ(r.errors, 3);
  EXPECT_EQ(r.duplicates, 9);
  EXPECT_EQ(r.posts, 2);
  EXPECT_EQ(all[1].adverts + all[1].channel + all[1].direct + all[1].neighbours + all[1].errors + all[1].posts, 0);
  // These are for 24 hours
  for (int i = 0; i < 25; i++) EXPECT_EQ(all[i].repeaters * 10 + all[i].clients, i < 24 ? 21 : 0) << i;
}

TEST(HourStats, MoreThanFits) {
  Node n;
  n.run(20);
  for (uint32_t i = 1; i <= 70000; i++) n.h->received(i, HourStats::CHANNEL);
  for (uint32_t i = 0; i < 1000; i++) n.h->heardAdvert(i, HourStats::CLIENT, n.up);
  for (int i = 0; i < 256; i++) n.h->heardDirectly(i);
  n.total.errors = 100000;
  n.run(HOUR);
  auto r = n.get()[0];
  EXPECT_EQ(r.channel, 0xFFFF);
  EXPECT_EQ(r.errors, 0xFFFF);
  EXPECT_EQ(r.clients, 200);
  EXPECT_EQ(r.neighbours, 255);
  // The oldest one makes room, not the newest
  n.run(HOUR);
  n.h->heardAdvert(5000, HourStats::REPEATER, n.up);
  n.run(HOUR);
  r = n.get().back();
  EXPECT_EQ(r.clients, 199);
  EXPECT_EQ(r.repeaters, 1);
}

TEST(HourStats, NothingWithoutTheTime) {
  Node n;
  n.knows = false;
  n.run(5 * HOUR + 600);
  n.h->received(1, HourStats::CHANNEL);
  EXPECT_TRUE(n.get().empty());
  n.run(20);
  n.knows = true;
  n.run(HOUR);
  auto all = n.get();
  ASSERT_EQ(all.size(), 1u);
  EXPECT_EQ(all[0].hour, 8765);
  EXPECT_NEAR(all[0].minutes, 49, 1);
  EXPECT_NEAR(all[0].recv_flood, 2980, 40) << "only what came since the clock is right";
  EXPECT_EQ(all[0].channel, 0);
  EXPECT_EQ(all[0].restarts, 1);
  // It loses the time for a while
  n.knows = false;
  n.run(3 * HOUR);
  EXPECT_EQ(n.get().size(), 1u);
  n.knows = true;
  n.run(HOUR);
  all = n.get();
  ASSERT_EQ(all.size(), 3u);
  EXPECT_EQ(all[2].hour, all[1].hour + 3);
}

// Hours that could be right, but the node knows better
TEST(HourStats, NotRightIsNotRight) {
  Node n;
  n.up = 20000;
  n.h->tick(START, false, n.up, n.total, 4000, 20, -95);
  n.up += 20000;
  n.h->tick(START + 5 * HOUR, false, n.up, n.total, 4000, 20, -95);
  n.h->save(n.up);
  EXPECT_TRUE(n.files.disk.empty());
  EXPECT_EQ(n.files.writes, 0);
  n.run(2 * HOUR);
  EXPECT_EQ(n.get().size(), 2u);
}

// It was busy with something else for a while
TEST(HourStats, SlowLoops) {
  Node n;
  n.busy = 600;
  n.run(3 * HOUR + 600);
  auto all = n.get();
  ASSERT_EQ(all.size(), 3u);
  EXPECT_EQ(all[1].minutes, 60);
  EXPECT_EQ(all[1].recv_flood, 3600);
}

TEST(HourStats, SomebodySetsTheCountersBack) {
  Node n;
  n.run(HOUR / 2);
  memset(&n.total, 0, sizeof(n.total));
  n.run(HOUR);
  EXPECT_NEAR(n.get()[0].recv_flood, 3600, 25);
  // And if it is told, not one is missing
  Node m;
  m.total.errors = 3;
  m.run(1010);
  HourStats::Totals before = m.total;
  memset(&m.total, 0, sizeof(m.total));
  m.h->startFrom(before, m.total);
  m.total.errors = 7;                 // more than there were before
  m.run(1);
  m.h->tick(m.clock(), true, m.up, m.total, 4000, 20, -95);
  m.run(HOUR - 1011 + 19);
  m.run(HOUR);
  int sum = 0;
  EXPECT_EQ(m.get()[0].errors, 3 + 7);
  for (auto& r : m.get()) sum += r.recv_flood;
  EXPECT_NEAR(sum, m.get().size() * 3600, 20);
}

TEST(HourStats, Forget) {
  Node n;
  n.run(10 * HOUR + 60);
  EXPECT_EQ(n.h->forget(8759), 10);
  EXPECT_EQ(n.h->forget(8763), 6);
  EXPECT_EQ(n.h->forget(8763), 6) << "the answer got lost, so the app says it again";
  EXPECT_EQ(n.get()[0].hour, 8764);
  // An hour from the future only deletes what is there now
  EXPECT_EQ(n.h->forget(60000), 0);
  EXPECT_EQ(n.h->forget(60000), 0);
  EXPECT_TRUE(n.get().empty());
  n.run(3 * HOUR);
  auto all = n.get();
  ASSERT_EQ(all.size(), 3u);
  EXPECT_EQ(all[0].hour, 8770);
  EXPECT_EQ(all[0].minutes, 60) << "the running hour stays";
}

TEST(HourStats, ForgetReachesTheFiles) {
  Node n;
  n.run(100 * HOUR);
  n.h->forget(8760 + 50);
  n.h->save(n.up);
  n.start();
  n.run(20);
  EXPECT_EQ(n.get()[0].hour, 8811);
  n.h->forget(0xFFFF);
  n.h->save(n.up);
  n.start();
  n.run(20);
  EXPECT_TRUE(n.get().empty());
}

// Restarted by command within an hour: nothing is lost, and there is one record
TEST(HourStats, RestartWithinAnHour) {
  Node n;
  n.run(HOUR + 600);
  for (int i = 0; i < 3; i++) {
    n.batt = 4000 + 100 * i;
    n.noise = i == 2 ? -80 : -100;
    n.run(600);
    n.h->save(n.up);
    n.start();
    n.knows = false;
    EXPECT_EQ(n.get().size(), 1u) << "without the time, nobody knows whether the last one is over";
    n.run(60);
    n.knows = true;
  }
  n.run(HOUR);
  auto all = n.get();
  ASSERT_EQ(all.size(), 2u);
  inOrder(all);
  EXPECT_EQ(all[1].restarts, 3);
  EXPECT_NEAR(all[1].minutes, 57, 2);
  EXPECT_NEAR(all[1].recv_flood, 3600 - 180, 80);
  EXPECT_EQ(all[1].batt_min, 4000);
  EXPECT_EQ(all[1].batt_max, 4200);
  EXPECT_NEAR(all[1].noise, 87, 6) << "the average of all minutes";
  // Also in the files
  n.h->save(n.up);
  auto again = all;
  n.start();
  n.run(20);
  again = n.get();
  ASSERT_EQ(again.size(), 2u);
  EXPECT_EQ(memcmp(&again[0], &all[0], 2 * 38), 0);
}

// Everything that two parts of the same hour can have
TEST(HourStats, TwoPartsOfAnHour) {
  Node n;
  n.batt = 0;
  n.temp = HourStats::NO_TEMP;
  n.noise = 0;
  for (int part = 0; part < 4; part++) {
    // Unknown, then for 5 minutes, for 20, and unknown again
    int minutes[] = { 5, 5, 20, 5 };
    if (part == 1) { n.batt = 3900; n.temp = 5; n.noise = -100; }
    if (part == 2) { n.batt = 4100; n.temp = 9; n.noise = -80; }
    if (part == 3) { n.batt = 0; n.temp = HourStats::NO_TEMP; n.noise = 0; }
    n.run(20);
    uint32_t at = 1000 * (part + 1);
    for (int i = 0; i <= part; i++) {
      n.h->received(at + 10 * i, HourStats::ADVERT);
      n.h->received(at + 10 * i + 1, HourStats::CHANNEL);
      n.h->received(at + 10 * i + 2, HourStats::DIRECT);
    }
    for (int i = 0; i < 3 - part; i++) {
      n.h->heardDirectly(i);
      n.h->heardAdvert(i, HourStats::REPEATER, n.up);
      n.h->heardAdvert(100 + i, HourStats::CLIENT, n.up);
      n.h->heardAdvert(200 + i, HourStats::CLIENT, n.up);
    }
    n.total.recv_direct = n.total.sent_flood = n.total.errors = n.total.duplicates = n.total.posts = part + 1;
    n.run(minutes[part] * 60 - 20);
    if (part < 3) n.restart();
  }
  n.run(HOUR);
  auto r = n.get()[0];
  EXPECT_EQ(r.adverts, 10);
  EXPECT_EQ(r.channel, 10);
  EXPECT_EQ(r.direct, 10);
  EXPECT_EQ(r.recv_direct, 10);
  EXPECT_EQ(r.sent_flood, 10);
  EXPECT_EQ(r.errors, 10);
  EXPECT_EQ(r.duplicates, 10);
  EXPECT_EQ(r.posts, 10);
  EXPECT_EQ(r.neighbours, 3);
  EXPECT_EQ(r.repeaters, 3);
  EXPECT_EQ(r.clients, 6);
  EXPECT_EQ(r.restarts, 4);
  EXPECT_EQ(r.batt_min, 3900);
  EXPECT_EQ(r.batt_max, 4100);
  EXPECT_EQ(r.temp_min, 5);
  EXPECT_EQ(r.temp_max, 9);
  EXPECT_EQ(r.noise, 87) << "by minutes: 100 for 10, of which 5 were unknown, and 80 for 20";
  EXPECT_NEAR(r.air_sent, 360, 4);
  EXPECT_NEAR(r.air_heard, 1080, 10);
}

// Without it, the average is only about the times when it was known
TEST(HourStats, NoiseIsUnknownAtFirst) {
  Node n;
  n.noise = 0;
  n.run(1800);
  n.noise = -90;
  n.run(1800);
  EXPECT_EQ(n.get()[0].noise, 90);
}

TEST(HourStats, ForgetAfterARestart) {
  Node n;
  n.run(3 * HOUR + 600);
  n.restart();
  n.run(20);
  EXPECT_EQ(n.h->forget(0xFFFF), 0) << "the running hour isn't one of them";
  n.run(HOUR);
  auto all = n.get();
  ASSERT_EQ(all.size(), 1u);
  EXPECT_NEAR(all[0].recv_flood, 3600, 40);
}

// Deleted hours are still in the files, but they don't come back. Also not from the older files, and not
// if one of them has to be written again
TEST(HourStats, DeletedStaysDeleted) {
  for (int hours : {10, 71, 72, 73, 150, 250, 330}) {
    for (int again = 0; again < 6; again++) {
      Node n;
      n.run(hours * HOUR + 600);
      n.restart();
      n.run(20);
      size_t all = n.get().size();
      EXPECT_EQ(n.h->forget(8760 + hours - 4), 3) << hours;
      if (again == 1) n.run(100 * HOUR);
      if (again == 2) {                   // the newest file is written again
        n.h->save(n.up);
        for (auto& f : n.files.disk) f.second += "x";
        n.start();
        n.run(20);
        n.h->save(n.up);
      }
      if (again == 3) n.files.broken = true;
      if (again == 3) n.h->save(n.up);
      if (again == 3) n.files.broken = false;
      if (again == 4) n.knows = false;
      if (again == 4) n.restart();
      if (again == 4) n.knows = true;
      if (again == 5) n.restart();
      if (again == 5) n.h->save(n.up);    // before the clock is right
      n.restart();
      n.run(20);
      auto left = n.get();
      inOrder(left);
      ASSERT_FALSE(left.empty());
      EXPECT_EQ(left[0].hour, 8760 + hours - 3) << hours << " " << again << " of " << all;
      EXPECT_EQ(left.size(), again == 1 ? 103u : 3u) << hours << " " << again;
    }
  }
}

// It was some days ahead when it was saved, and later these days really come
TEST(HourStats, TheDaysThatItShowedBefore) {
  Node n;
  n.run(3 * HOUR);
  n.off = 100 * HOUR;
  n.run(5 * HOUR);
  n.h->save(n.up);
  n.off = 0;
  n.run(100);
  n.h->save(n.up);
  size_t before = n.files.bytes;
  n.run(60);
  n.h->save(n.up);
  EXPECT_EQ(n.files.bytes - before, 38u) << "only the running hour, nothing is written again";
  n.run(130 * HOUR);
  auto all = n.get();
  n.restart();
  n.run(20);
  auto again = n.get();
  ASSERT_EQ(again.size(), all.size());
  EXPECT_EQ(memcmp(&again[0], &all[0], all.size() * 38), 0);
  // Each restart adds the running hour once
  for (int i = 0; i < 5; i++) {
    n.restart();
    n.run(20);
    before = n.files.bytes;
    n.h->save(n.up);
    EXPECT_EQ(n.files.bytes - before, 38u);
  }
}

// Only the running hour was saved while the clock was ahead. It doesn't come back when that time comes
TEST(HourStats, TheRunningHourWasAhead) {
  for (int test : {1, 30, 100, -1, -30, -100}) {
    int ahead = abs(test);
    Node n;
    n.run(3 * HOUR + 600);
    n.off = ahead * HOUR;
    n.run(300);
    n.h->save(n.up);
    n.off = 0;
    if (test < 0) n.start();          // and restarted before the clock got right
    n.run(HOUR);
    size_t here = n.get().size();
    n.h->save(n.up);
    Node later;                       // it was off until then
    later.files = n.files;
    later.real = n.real + (ahead + 2) * HOUR;
    later.start();
    later.run(20);
    EXPECT_EQ(later.get().size(), here + 1) << test << ": and the hour in which it was switched off";
  }
}

// Hours were deleted, and then the clock is set back a few hours. Those that were deleted before that stay
// deleted, wherever a file ends
TEST(HourStats, DeletedAndSetBack) {
  for (int real_hours = 60; real_hours < 85; real_hours++) {
    for (int ahead : {1, 3, 4, 20}) {
      Node n;
      n.run(real_hours * HOUR + 60);
      n.h->save(n.up);
      n.off = ahead * HOUR;
      n.run(2 * HOUR);
      n.h->forget(0xFFFF);
      n.h->save(n.up);
      n.off = 0;
      n.run(100);
      n.restart();
      n.run(20);
      for (auto& r : n.get()) EXPECT_GE(r.hour, 8760 + real_hours + 2) << real_hours << " " << ahead;
      n.run(3 * HOUR);
      EXPECT_EQ(n.get().size(), 3u) << real_hours << " " << ahead;
    }
  }
}

// Only some were deleted, and the clock is set back over the end of a file
TEST(HourStats, SomeDeletedAndSetBack) {
  for (int hours = 20; hours < 30; hours++) {
    for (int back = 1; back < 4; back++) {
      Node n;
      n.off = back * HOUR;
      n.run(hours * HOUR + 60);
      n.h->save(n.up);
      n.h->forget(8760 + 12);
      n.h->save(n.up);
      n.off = 0;
      n.run(100);
      n.restart();
      n.run(20);
      auto all = n.get();
      ASSERT_FALSE(all.empty());
      EXPECT_EQ(all[0].hour, 8773) << hours << " " << back;
    }
  }
}

// The clock jumps weeks ahead, it is saved, and the clock is set right again. The files have all hours, also
// those that came just before the jump and have the wrong file for the time after it
TEST(HourStats, AheadForAWhile) {
  for (int hours : {4, 20, 23, 24, 25, 26, 27, 60, 95, 96, 97, 98, 99}) {
    for (int ahead : {60, 100, 220, 289, 360, 700, 2000}) {
      Node n;
      n.run((hours - 3) * HOUR + 60);
      n.h->save(n.up);
      n.run(3 * HOUR);
      n.off = ahead * HOUR;
      n.run(100);
      n.h->save(n.up);
      n.off = 0;
      n.run(100);
      n.h->save(n.up);
      auto before = n.get();
      n.restart();
      n.run(20);
      auto after = n.get();
      ASSERT_EQ(before.size(), (size_t)hours) << ahead;
      ASSERT_EQ(after.size(), before.size()) << hours << " " << ahead;
      for (int i = 0; i < hours; i++) EXPECT_EQ(after[i].hour, 8760 + i) << hours << " " << ahead;
    }
  }
}

// A file with something wrong is removed, because all of its hours were deleted. Then the clock is set back
// into its last hour, so it is needed again
TEST(HourStats, BackToAFileThatIsGone) {
  Node n;
  n.off = 2 * HOUR;
  n.run(21 * HOUR + 60);
  n.h->save(n.up);
  n.off = 0;
  n.run(100);                // so it has two hours too many
  n.off = 24 * HOUR;
  n.run(100);
  n.h->forget(0xFFFF);
  n.h->save(n.up);
  EXPECT_EQ(n.files.disk.size(), 1u);
  n.off = 2 * HOUR;
  n.run(1800);
  n.restart();
  n.run(2 * HOUR);
  auto all = n.get();
  ASSERT_GE(all.size(), 1u);
  EXPECT_EQ(all[0].hour, 8783);
  EXPECT_GE(all[0].minutes, 55) << "also those before the restart";
}

// The flash doesn't work just when a file has to go. It goes later, or those hours would come back
TEST(HourStats, RemovedLater) {
  Node n;
  n.run(21 * HOUR);
  n.off = 100 * HOUR;
  n.run(HOUR);
  n.h->save(n.up);
  EXPECT_EQ(n.files.disk.size(), 2u);
  n.off = 0;
  n.run(100);
  n.files.no_remove = true;
  n.h->save(n.up);
  EXPECT_EQ(n.files.disk.size(), 2u);
  n.files.no_remove = false;
  n.run(HOUR + 60);
  EXPECT_EQ(n.files.disk.size(), 1u);
}

// Never more than there is room for, also if it was restarted and then heard others
TEST(HourStats, AtMost200) {
  Node n;
  n.run(20);
  for (int part = 0; part < 2; part++) {
    for (uint32_t i = 0; i < 200; i++) n.h->heardAdvert(1000 * part + i, (i < 150) == (part == 0) ? HourStats::REPEATER : HourStats::CLIENT, n.up);
    n.run(100);
    if (part == 0) n.restart();
  }
  n.run(HOUR);
  EXPECT_EQ(n.get()[0].repeaters, 150);
  EXPECT_EQ(n.get()[0].clients, 50);
}

// The clock is wrong for days, and then the power goes. What was before that is safe, and the flash isn't
// written again and again
TEST(HourStats, SavesWithoutTheClock) {
  Node n;
  n.run(5 * HOUR + 60);
  n.knows = false;
  n.files.broken = true;
  n.run(7 * HOUR);
  EXPECT_EQ(n.files.writes, 0);
  n.files.broken = false;
  n.run(2 * HOUR);
  EXPECT_EQ(n.files.writes, 1) << "it tries again";
  n.run(100 * HOUR);
  EXPECT_EQ(n.files.writes, 1);
  n.h->forget(8761);
  n.run(13 * HOUR);
  EXPECT_EQ(n.files.writes, 2) << "what was deleted";
  n.restart();
  n.knows = true;
  n.run(20);
  auto all = n.get();
  ASSERT_EQ(all.size(), 4u);
  EXPECT_EQ(all[0].hour, 8762);
}

// The flash is full just when it should be saved. It tries again an hour later, but not all the time
TEST(HourStats, TriesAgainSoon) {
  Node n;
  n.run(11 * HOUR);
  n.files.broken = true;
  n.run(HOUR + 60);
  n.files.broken = false;
  n.run(HOUR - 600);
  EXPECT_EQ(n.files.writes, 0) << "not all the time";
  n.run(1200);
  EXPECT_EQ(n.files.writes, 1);
  n.run(11 * HOUR);
  EXPECT_EQ(n.files.writes, 1);
  n.run(2 * HOUR);
  EXPECT_EQ(n.files.writes, 3) << "and then every 12 hours again. In two files, because a day of these three was left";
}

TEST(HourStats, Erased) {
  Node n;
  n.run(20 * HOUR);
  n.h->forget(8762);
  n.files.disk.clear();
  n.h->erased();
  EXPECT_TRUE(n.get().empty());
  n.restart();
  EXPECT_TRUE(n.files.disk.empty()) << "nothing is brought back";
  n.run(3 * HOUR);
  n.h->heardAdvert(1, HourStats::REPEATER, n.up);
  n.h->heardDirectly(1);
  n.h->received(77, HourStats::CHANNEL);
  n.total.recv_flood += 5000;
  n.files.disk.clear();
  n.h->erased();
  n.run(3 * HOUR);
  n.restart();
  n.run(20);
  auto all = n.get();
  ASSERT_EQ(all.size(), 3u) << "it goes on after that";
  EXPECT_EQ(all[0].hour, 8783);
  EXPECT_EQ(all[0].repeaters + all[0].neighbours + all[0].channel, 0) << "nothing from before";
  EXPECT_LE(all[0].recv_flood, 3600);
}

// Twenty-four hours are twenty-four hours, for everybody
TEST(HourStats, ADay) {
  for (int minute = 0; minute < 60; minute += 7) {
    Node n;
    n.run(minute * 60 + 20);
    n.h->heardAdvert(1, HourStats::REPEATER, n.up);
    n.h->heardAdvert(2, HourStats::CLIENT, n.up);
    n.run(26 * HOUR);
    auto all = n.get();
    int last = 0;
    for (auto& x : all) last += x.repeaters;
    EXPECT_EQ(last, 24) << minute << ": at the end of each hour, for a day";
  }
  // And never again, also when the minutes start again after 45 days
  Node n;
  n.run(20);
  n.h->heardAdvert(1, HourStats::REPEATER, n.up);
  n.run(50 * 24 * HOUR);
  int seen = 0;
  for (auto& r : n.get()) seen += r.repeaters;
  EXPECT_EQ(seen, 0);
  // Also if it had no time until then
  for (int days : {44, 45, 46, 47}) {
    Node m;
    m.knows = false;
    m.run(3600);
    m.h->heardAdvert(1, HourStats::REPEATER, m.up);
    m.run(days * 24 * HOUR + 12 * HOUR);
    m.knows = true;
    m.run(3 * HOUR);
    for (auto& r : m.get()) EXPECT_EQ(r.repeaters, 0) << days;
  }
}

// A packet went out just when the milliseconds started again, so somebody measured 28 hours for it
TEST(HourStats, MillisStartAgain) {
  Node n;
  n.run(1010);
  n.total.sent_ms += 100663296 + 60 * 1000;
  n.run(HOUR);
  EXPECT_NEAR(n.get()[0].air_sent, 420, 4);
  // But at SF12 / 7.8 kHz, one packet can take minutes
  Node m;
  m.run(1010);
  m.total.sent_ms += 300 * 1000;
  m.run(HOUR);
  EXPECT_NEAR(m.get()[0].air_sent, 660, 4);
}

// The clock is wrong for one or two looks. Nothing gets lost by that, and no hour is made up
TEST(HourStats, OneWrongLook) {
  for (int off : {-5 * 24, -30, -1, 2, 30, 300 * 24}) {
    for (int looks : {1, 2}) {
      Node n;
      n.run(200 * HOUR + 1800);
      n.off = off * HOUR;
      n.run(20 * looks);
      n.off = 0;
      n.run(3 * HOUR);
      n.restart();
      n.off = off < 0 ? off * HOUR : 0;    // also as the first one after a restart
      n.run(20 * looks);
      n.off = 0;
      n.run(HOUR);
      auto all = n.get();
      ASSERT_EQ(all.size(), 204u) << off << " " << looks;
      uint32_t received = 0;
      for (size_t i = 0; i < all.size(); i++) {
        EXPECT_EQ(all[i].hour, 8760 + i) << off << " " << looks;
        received += all[i].recv_flood;
        EXPECT_GE(all[i].minutes, i == 203 ? 59 : 60) << off << " " << looks << " " << i;
      }
      EXPECT_NEAR(received, 204 * 3600, 150) << off << " " << looks;
    }
  }
  // An hour ahead in the middle of one. That isn't over because of it, so nobody can delete it
  {
    Node n;
    n.run(10 * HOUR + 900);
    n.off = HOUR;
    n.run(40);
    EXPECT_EQ(n.get().size(), 10u);
    n.off = 0;
    HourStats::Totals before = n.total;   // and somebody sets the counters back just then
    memset(&n.total, 0, sizeof(n.total));
    n.h->startFrom(before, n.total);
    n.run(20);
    EXPECT_EQ(n.h->forget(0xFFFF), 0);
    n.run(HOUR);
    ASSERT_EQ(n.get().size(), 1u);
    EXPECT_EQ(n.get()[0].minutes, 60);
    EXPECT_NEAR(n.get()[0].recv_flood, 3600, 20);
  }
  // Just when it should be saved, and then the power goes. The files still have what was saved before
  for (int ahead : {30, 72, 200, 288, 576}) {
    Node n;
    n.run(204 * HOUR - 20);
    n.off = ahead * HOUR;
    n.run(40);
    n.off = 0;
    n.run(200);
    n.start();
    n.run(20);
    EXPECT_GE(n.get().size(), 190u) << ahead;
  }
  // Each time another one, or one that can't be right in between
  for (int between : {0, 1}) {
    Node n;
    n.run(200 * HOUR);
    for (int i = 0; i < 12; i++) {
      n.off = (i % 4 == 3 ? -7 * 24 : -2) * HOUR;
      if (between) n.off = -2 * HOUR;
      n.knows = !between || i % 3;
      n.run(20);
    }
    n.off = 0;
    n.knows = true;
    n.run(HOUR);
    EXPECT_EQ(n.get().size(), 201u) << between;
  }
  // Always another one, for days. What was there before that is saved all the same
  {
    Node n;
    n.run(9 * HOUR);
    for (int i = 0; i < 48 * 60; i++) {
      n.off = (i % 2 + 1) * 48 * HOUR;
      n.run(60);
    }
    EXPECT_GE(n.files.writes, 1);
    n.start();
    n.run(20);
    EXPECT_GE(n.get().size(), 9u);
    EXPECT_EQ(n.get()[8].hour, 8768);
  }
  // Not in a row
  Node n;
  n.run(100 * HOUR);
  for (int i = 0; i < 90; i++) {
    n.off = i % 3 ? -48 * HOUR : 0;
    n.run(20);
  }
  n.off = 0;
  n.run(HOUR);
  EXPECT_EQ(n.get().size(), 101u);
  // But if it stays like that, it counts
  n.off = -48 * HOUR;
  n.run(60);
  EXPECT_EQ(n.get().size(), 101u);
  n.run(20);
  EXPECT_EQ(n.get().size(), 53u);
}

// It is saved again and again: somebody restarts it all the time, or the clock stands still
TEST(HourStats, FilesDoNotGrow) {
  Node n;
  n.run(HOUR);
  size_t most = 0;
  for (int i = 0; i < 500; i++) {
    n.run(100);
    n.restart();
    for (auto& f : n.files.disk) most = std::max(most, f.second.size());
  }
  EXPECT_LE(most, 2u + 98 * 38);
  EXPECT_LT(n.files.rewritten, 12);
  n.run(HOUR);
  auto all = n.get();
  ASSERT_GE(all.size(), 14u);
  for (size_t i = 1; i < 14; i++) EXPECT_EQ(all[i].minutes, 60) << i;
}

// The same packet again after many others, as long as the mesh knows it too
TEST(HourStats, TheSameAgain) {
  Node n;
  n.run(20);
  for (int i = 0; i < 160; i++) n.h->received(1000 + i, HourStats::CHANNEL);
  for (int i = 0; i < 160; i++) n.h->received(1000 + i, HourStats::CHANNEL);
  n.run(HOUR);
  EXPECT_EQ(n.get()[0].channel, 160);
}

// It sends something again after a long time, and others repeat that. It isn't a new one
TEST(HourStats, SentAgain) {
  for (int others : {0, 60, 130, 159}) {
    Node n;
    n.run(20);
    n.h->sent(7);
    for (int i = 0; i < others; i++) n.h->received(1000 + i, HourStats::OTHER);
    n.h->sent(7);
    for (int i = 0; i < 70; i++) n.h->received(5000 + i, HourStats::OTHER);
    n.h->received(7, HourStats::DIRECT);
    n.run(HOUR);
    EXPECT_EQ(n.get()[0].direct, 0) << others;
  }
  // What it passes on at once takes only one place
  Node n;
  n.run(20);
  for (int i = 0; i < 160; i++) {
    n.h->received(1000 + i, HourStats::DIRECT);
    n.h->sent(1000 + i);
  }
  for (int i = 0; i < 160; i++) n.h->received(1000 + i, HourStats::DIRECT);
  n.run(HOUR);
  EXPECT_EQ(n.get()[0].direct, 160);
}

// The time gets lost in the middle of an hour. What was heard until then belongs to it, and nothing later
TEST(HourStats, HeardWithoutTheTime) {
  Node n;
  n.run(1800);
  n.h->heardAdvert(1, HourStats::REPEATER, n.up);
  n.run(60);
  n.knows = false;
  n.h->heardAdvert(2, HourStats::REPEATER, n.up);
  n.h->heardAdvert(3, HourStats::CLIENT, n.up);
  n.run(30 * HOUR);
  n.h->heardAdvert(4, HourStats::REPEATER, n.up);
  n.h->heardAdvert(5, HourStats::REPEATER, n.up);
  n.knows = true;
  n.run(HOUR);
  auto all = n.get();
  ASSERT_EQ(all.size(), 2u);
  EXPECT_EQ(all[0].repeaters, 1);
  EXPECT_EQ(all[0].clients, 0);
  EXPECT_EQ(all[1].repeaters, 2);
}

// The clock was ahead, and the app deleted those hours. The real ones that come after that stay
TEST(HourStats, DeletedWhileTheClockWasAhead) {
  for (int restart = 0; restart < 3; restart++) {
    Node n;
    n.run(3 * HOUR);
    n.off = 50 * HOUR;
    n.run(5 * HOUR);
    EXPECT_EQ(n.h->forget(0xFFFF), 0);
    if (restart == 1) n.restart();
    if (restart == 2) n.h->save(n.up);
    n.off = 0;
    n.run(10 * HOUR);
    size_t here = n.get().size();
    EXPECT_GE(here, 10u);
    n.restart();
    n.run(20);
    EXPECT_EQ(n.get().size(), here) << restart;
    n.run(60 * HOUR);
    n.restart();
    n.run(20);
    EXPECT_EQ(n.get().size(), here + 60) << restart;
  }
}

// The files only grow by what is new, whatever happened before
TEST(HourStats, OnlyWhatIsNewIsWritten) {
  Node n;
  n.run(30 * HOUR);
  n.h->forget(8760 + 10);
  n.h->save(n.up);
  n.run(2 * HOUR);
  size_t before = n.files.bytes;
  n.h->save(n.up);
  EXPECT_EQ(n.files.bytes - before, 3u * 38) << "and the running one";
  n.h->save(n.up);
  EXPECT_EQ(n.files.bytes - before, 4u * 38);
  n.h->forget(8760 + 12);
  n.h->save(n.up);
  EXPECT_EQ(n.files.bytes - before, 6u * 38) << "and up to where they are deleted";
  n.h->save(n.up);
  EXPECT_EQ(n.files.bytes - before, 7u * 38);
  for (int i = 0; i < 10; i++) n.restart();
  n.run(20);
  EXPECT_LE(n.files.bytes - before, 8u * 38) << "it didn't run in between, so there is nothing to add";
  EXPECT_EQ(n.get()[0].hour, 8773);
  // The app has everything, and then the same file begins again
  n.run(HOUR);
  n.h->forget(0xFFFF);
  n.h->save(n.up);
  n.run(3 * HOUR);
  n.h->save(n.up);
  n.start();
  n.run(20);
  EXPECT_EQ(n.get().size(), 3u);
}

// Three days begin with an hour that isn't over yet
TEST(HourStats, RestartInANewFile) {
  for (int hours = 0; hours < 80; hours++) {
    Node n;
    n.run(hours * HOUR + 1200);
    n.restart();
    n.run(HOUR);
    auto all = n.get();
    ASSERT_EQ(all.size(), hours + 1u);
    EXPECT_NEAR(all.back().recv_flood, 3600, 60) << hours;
  }
}

// It says that it restarts, and then it doesn't
TEST(HourStats, SavedButNotRestarted) {
  Node n;
  n.run(HOUR + 600);
  n.h->save(n.up);
  n.run(3 * HOUR);
  auto all = n.get();
  ASSERT_EQ(all.size(), 4u);
  EXPECT_NEAR(all[1].recv_flood, 3600, 25);
  n.h->save(n.up);
  n.start();
  n.run(20);
  auto again = n.get();
  ASSERT_EQ(again.size(), 4u);
  EXPECT_EQ(memcmp(&again[0], &all[0], 4 * 38), 0);
}

TEST(HourStats, PowerCut) {
  Node n;
  n.run(40 * HOUR + 60);
  n.start();
  n.run(20);
  auto all = n.get();
  ASSERT_EQ(all.size(), 37u) << "it was saved after 36 hours, and then the next one had just begun";
  EXPECT_EQ(all[36].minutes, 0);
  n.run(2 * HOUR);
  all = n.get();
  inOrder(all);
  ASSERT_EQ(all.size(), 39u);
  EXPECT_EQ(all[37].hour, 8800);
  // Whenever it started and whenever the power goes: never more than 12 hours
  for (int from = 0; from < 3600; from += 700) {
    for (int after = 0; after < 14; after++) {
      Node m;
      m.real += from;
      m.run(20 * HOUR + after * HOUR + 1234);
      m.start();
      m.run(20);
      m.run(HOUR);
      uint32_t sum = 0;
      for (auto& r : m.get()) sum += r.recv_flood;
      EXPECT_GE(sum + 12 * HOUR + HOUR + 60, (21 + after) * HOUR + 1234) << from << " " << after;
    }
  }
}

// The flash doesn't take anything for a while. What is in it stays, and later all of it is there
TEST(HourStats, FlashThatDoesNotWrite) {
  for (int what = 0; what < 3; what++) {
    Node n;
    n.run(100 * HOUR);
    n.h->save(n.up);
    n.files.broken = what > 0;
    if (what == 2) n.files.most = 0;
    n.run(30 * HOUR);
    n.h->forget(8760 + 5);
    n.h->save(n.up);
    Files left = n.files;
    n.start();
    n.run(20);
    auto all = n.get();
    inOrder(all);
    EXPECT_GE(all.size(), what ? 100u : 124u) << what;
    // It gets better before it is restarted
    Node m;
    m.run(100 * HOUR);
    m.h->save(m.up);
    m.files.broken = true;
    m.run(30 * HOUR);
    m.files.broken = false;
    m.h->save(m.up);
    m.start();
    m.run(20);
    all = m.get();
    EXPECT_EQ(all.size(), 130u);
  }
}

// The clock is wrong for hours. What comes in then belongs to no hour, whatever it is
TEST(HourStats, WhatComesWithoutTheTimeIsNotCounted) {
  Node n;
  n.run(HOUR / 2);
  n.knows = false;
  for (int i = 0; i < 5; i++) {
    n.h->received(100 + i, HourStats::CHANNEL);
    n.h->heardDirectly(i);
    n.run(HOUR);
  }
  n.knows = true;
  n.run(HOUR);
  auto all = n.get();
  ASSERT_EQ(all.size(), 2u);
  EXPECT_EQ(all[0].channel + all[1].channel, 0);
  EXPECT_EQ(all[0].neighbours + all[1].neighbours, 0);
  EXPECT_NEAR(all[0].recv_flood, 1800, 40);
}

// A packet just before the hour is over: all that it changes is in the same hour
TEST(HourStats, NothingIsSplit) {
  for (int before = 0; before < 60; before += 5) {
    Node n;
    n.real += 7;                          // so that the hour ends between two looks at the clock
    n.run(HOUR - 7 - before);
    uint32_t others = n.total.recv_flood;
    n.total.recv_flood += 1000;
    for (int i = 0; i < 1000; i++) n.h->received(5000 + i, HourStats::CHANNEL);
    n.h->heardDirectly(9);
    n.run(2 * HOUR);
    auto all = n.get();
    int with = all[0].channel ? 0 : 1;
    EXPECT_EQ(all[with].channel, 1000) << before;
    EXPECT_EQ(all[with].neighbours, 1) << before;
    EXPECT_GE(all[with].recv_flood, 4500) << before;
    EXPECT_LE(all[1 - with].recv_flood, 3700) << before << " " << others;
  }
}

TEST(HourStats, ASmallCorrection) {
  Node n;
  n.off = 115;                      // a bit ahead, so its hour is over too early
  n.run(HOUR - 100);
  EXPECT_EQ(n.get().size(), 1u);
  n.h->forget(0xFFFF);              // and the app has it already
  n.off = 0;
  n.run(HOUR + 160);
  auto all = n.get();
  ASSERT_EQ(all.size(), 1u) << "the hour before doesn't begin again";
  EXPECT_EQ(all[0].hour, 8761);
  EXPECT_EQ(all[0].minutes, 60);
}

TEST(HourStats, TheClockWasAhead) {
  for (int hours : {1, 5, 24 * 40}) {
    Node n;
    n.run(4 * HOUR + 1800);
    n.off = hours * HOUR;
    n.run(6 * HOUR);
    n.h->save(n.up);
    EXPECT_EQ(n.get().back().hour, 8769 + hours);
    n.off = 0;
    n.run(100);
    auto all = n.get();
    inOrder(all);
    for (auto& r : all) EXPECT_LT(r.hour, n.hour()) << hours;
    n.run(3 * HOUR);
    all = n.get();
    inOrder(all);
    EXPECT_EQ(all.back().hour, n.hour() - 1);
    EXPECT_EQ(all[3].hour, 8763);
    // And they don't come back from the files
    n.h->save(n.up);
    n.start();
    n.run(20);
    auto again = n.get();
    ASSERT_EQ(again.size(), all.size()) << hours;
    EXPECT_EQ(again.back().hour, all.back().hour);
    // Also when the time comes that it showed then, or if it was off until then
    Node off;
    off.files = n.files;
    off.real = n.real + 20 * HOUR;
    off.start();
    off.run(20);
    if (hours <= 5) EXPECT_EQ(off.get().back().hour, all.back().hour + (off.get().size() - all.size())) << hours;
    EXPECT_LE(off.get().size(), all.size() + 1);
    n.run(16 * HOUR);
    all = n.get();
    inOrder(all);
    for (auto& r : all) {
      // The hour of the correction has what came then, and what came when it only seemed to be then
      if (r.hour > 8770) EXPECT_LE(r.recv_flood, 3600 + 40) << hours << " " << r.hour;
    }
  }
  // Each time that the clock was ahead, not only the first time, and nothing real gets lost
  {
    Node n;
    n.run(500 * HOUR);
    for (int i = 0; i < 40; i++) {
      n.off = (100 + 20 * i) * HOUR;
      n.run(20 * HOUR);
      n.off = 0;
      n.run(20);
    }
    n.off = 0;
    EXPECT_GE(n.get().size(), 499u);
  }
  // It was restarted before the clock got right
  Node n;
  n.off = 100 * HOUR;
  n.run(5 * HOUR);
  n.h->save(n.up);
  n.start();
  n.off = 0;
  n.run(2 * HOUR);
  auto all = n.get();
  inOrder(all);
  ASSERT_EQ(all.size(), 2u);
  EXPECT_EQ(all[0].hour, 8765);
}

TEST(HourStats, ClocksThatCannotBe) {
  Node n;
  for (uint32_t clock : {0u, MAY_2024, (HourStats::FIRST_HOUR + 0xFFFF) * HOUR, 0xFFFFFFFFu}) {
    for (int i = 0; i < 10; i++) {
      n.up += 20000;
      n.h->tick(clock, true, n.up, n.total, 0, HourStats::NO_TEMP, 0);
      EXPECT_TRUE(n.get().empty());
    }
  }
  n.h->save(n.up);
  EXPECT_TRUE(n.files.disk.empty());
  n.run(HOUR);
  EXPECT_EQ(n.get().size(), 1u);
}

TEST(HourStats, UnknownStaysUnknown) {
  Node n;
  n.batt = 0;
  n.temp = HourStats::NO_TEMP;
  n.noise = 0;
  n.run(1800);
  n.h->save(n.up);
  n.start();
  n.run(HOUR);
  auto r = n.get()[0];
  EXPECT_EQ(r.batt_min, 0);
  EXPECT_EQ(r.batt_max, 0);
  EXPECT_EQ(r.temp_min, -128);
  EXPECT_EQ(r.temp_max, -128);
  EXPECT_EQ(r.noise, 0);
}

TEST(HourStats, ThirtyDaysAndNineAfterARestart) {
  Node n;
  n.run(800 * HOUR);
  auto all = n.get();
  ASSERT_EQ(all.size(), 720u);
  EXPECT_EQ(all.back().hour, 8760 + 799);
  EXPECT_LE(n.files.writes, 2 * 800 / 24 + 12) << "about twice a day";
  for (int extra = 0; extra < 100; extra += 7) {
    n.run(7 * HOUR);
    Files copy = n.files;
    n.h->save(n.up);
    n.start();
    n.run(20);
    all = n.get();
    inOrder(all);
    EXPECT_GE(all.size(), 9u * 24) << extra;
    EXPECT_LE(all.size(), 12u * 24 + 1) << extra;
    EXPECT_GE(all.back().hour, n.hour() - 1);
  }
}

TEST(HourStats, FullFlash) {
  Node n;
  n.files.most = 2 * 38 * 72;
  n.run(400 * HOUR);
  EXPECT_EQ(n.get().size(), 400u);
  n.files.most = 100000;
  n.run(13 * HOUR);
  n.h->save(n.up);
  n.start();
  n.run(20);
  auto all = n.get();
  inOrder(all);
  EXPECT_GE(all.size(), 9u * 24) << "as soon as there is space, all of it is there";
}

TEST(HourStats, RubbishAfterWhatIsRight) {
  for (int len : {1, 2, 37, 38, 39, 76, 500}) {
    for (char c : {'\0', '\x55', '\xFF'}) {
      Node n;
      n.run(4 * HOUR);
      n.restart();
      for (auto& f : n.files.disk) f.second += std::string(len, c);
      n.start();
      n.run(5 * HOUR);
      auto all = n.get();
      n.restart();
      n.run(20);
      auto again = n.get();
      inOrder(again);
      ASSERT_GE(again.size(), 9u) << len << " " << (int)c;
      EXPECT_EQ(memcmp(&again[again.size() - 5], &all[all.size() - 5], 5 * 38), 0) << len << " " << (int)c;
    }
  }
}

TEST(HourStats, TemperaturesThatCannotBe) {
  Node n;
  n.temp = 1000;
  n.run(HOUR);
  n.temp = -1000;
  n.run(2 * HOUR);
  auto all = n.get();
  EXPECT_EQ(all[0].temp_max, 127);
  EXPECT_EQ(all[2].temp_min, -128);
  EXPECT_EQ(all[2].temp_max, -128);
}

TEST(HourStats, RubbishInTheFiles) {
  std::mt19937 rnd(1);
  for (int i = 0; i < 300; i++) {
    Node n;
    n.run(4 * HOUR);
    n.h->save(n.up);
    for (int k = 0; k < 4; k++) {
      std::string s = rnd() % 2 ? std::string("H\x26", 2) : "";
      for (int j = rnd() % 3000; j > 0; j--) s += (char)rnd();
      if (rnd() % 3) n.files.disk[k] = s;
    }
    n.start();
    n.run(20);
    inOrder(n.get());
    n.run(3 * HOUR);
    auto all = n.get();
    inOrder(all);
    ASSERT_GE(all.size(), 3u);
    EXPECT_EQ(all.back().hour, n.hour() - 1);
    // From now on everything is right in the files too
    all.erase(all.begin(), all.end() - 3);
    n.restart();
    n.run(20);
    auto again = n.get();
    inOrder(again);
    ASSERT_GE(again.size(), 3u) << i;
    EXPECT_EQ(memcmp(&again[again.size() - 3], &all[0], 3 * 38), 0) << i;
  }
}

// Half a year with everything that happens. What came in while it ran is all there, only a power cut
// loses something, and at most 12 hours
TEST(HourStats, AllTogether) {
  for (int seed = 0; seed < 8; seed++) {
    std::mt19937 rnd(seed);
    Node n;
    std::map<int, uint32_t> phone;     // the app: one record for each hour, the newest counts
    uint32_t came = 0, lost = 0, since_save = 0;
    for (int day = 0; day < 180; day++) {
      for (int part = 0; part < 4; part++) {
        uint32_t s = 3000 + rnd() % 36000;
        n.run(s);
        came += s;
        since_save = std::min<uint32_t>(since_save + s, 13 * HOUR);
        switch (rnd() % 12) {
          case 0: n.h->save(n.up); since_save = 0; n.start(); break;
          case 1: lost += since_save; since_save = 0; n.start(); break;
          case 2: {
            // It starts without the time
            n.h->save(n.up);
            n.start();
            n.knows = false;
            uint32_t w = rnd() % 2000;
            n.run(w);
            n.knows = true;
            break;
          }
          case 3: case 4: case 5: {
            for (auto& r : n.get()) phone[r.hour] = r.recv_flood;
            if (!phone.empty() && rnd() % 3) n.h->forget(phone.rbegin()->first);
            break;
          }
        }
      }
    }
    n.run(HOUR);
    came += HOUR;
    auto all = n.get();
    inOrder(all);
    for (auto& r : all) phone[r.hour] = r.recv_flood;
    uint32_t sum = 0;
    for (auto& p : phone) {
      sum += p.second;
      EXPECT_LE(p.second, 3600u + 40) << seed;
    }
    EXPECT_LE(sum, came) << seed;
    // The running hour, and at each restart up to one tick and the end of a second
    EXPECT_GE(sum + lost + HOUR + 180 * 4 * 25, came) << seed;
  }
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
