// The radio, the board and the clock of a repeater with an nRF52, for a computer
#pragma once
#include <Mesh.h>
#include <helpers/ArduinoHelpers.h>
#include <helpers/SensorManager.h>
#include <string>
#include <vector>

struct TestRadio : mesh::Radio {
  std::vector<std::string> air, coming;   // what it sent, and what it will hear
  uint32_t received = 0, sent = 0, errors = 0;
  int noise = -101;
  unsigned long until = 0;
  int recvRaw(uint8_t* to, int) override {
    if (coming.empty()) return 0;
    std::string p = coming.front();
    coming.erase(coming.begin());
    memcpy(to, p.data(), p.size());
    received++;
    return p.size();
  }
  uint32_t getEstAirtimeFor(int len) override { return 100 + 4 * len; }
  float packetScore(float, int) override { return 1; }
  bool startSendRaw(const uint8_t* p, int len) override {
    air.emplace_back((const char*)p, len);
    until = millis() + getEstAirtimeFor(len);
    sent++;
    return true;
  }
  bool isSendComplete() override { return (long)(millis() - until) >= 0; }
  void onSendFinished() override { }
  bool isInRecvMode() const override { return true; }
  int getNoiseFloor() const override { return noise; }
  float getLastSNR() const override { return 8; }
  float getLastRSSI() const override { return -80; }
  uint32_t getPacketsRecv() const { return received; }
  uint32_t getPacketsSent() const { return sent; }
  uint32_t getPacketsRecvErrors() const { return errors; }
  void resetStats() { received = sent = errors = 0; }
  void setParams(float, float, uint8_t, uint8_t) { }
  void setTxPower(int8_t) { }
  bool setRxBoostedGainMode(bool) { return true; }
  bool getRxBoostedGainMode() const { return true; }
  template <class... T> bool configSideDetectors(T...) { return true; }
};

struct TestBoard : mesh::MainBoard {
  int restarts = 0;
  uint16_t batt = 4045;
  float temp = 7.4f;
  uint16_t getBattMilliVolts() override { return batt; }
  float getMCUTemperature() override { return temp; }
  template <class T> void attachDynamicPrefs(T) { }
  const char* getManufacturerName() const override { return "Test"; }
  void reboot() override { restarts++; }
  uint8_t getStartupReason() const override { return 0; }
  bool startOTAUpdate(const char*, char* reply) override { restarts++; strcpy(reply, "OK"); return true; }
};

extern TestBoard board;
extern Stream Serial;
extern TestRadio radio_driver;
// A chip on a bad wire: each time after so many times, it is almost a year ahead
struct TestClock : VolatileRTCClock {
  int wrong_after = 0, reads = 0;
  uint32_t getCurrentTime() override {
    bool wrong = wrong_after && ++reads % wrong_after == 0;
    return VolatileRTCClock::getCurrentTime() + (wrong ? 300 * 86400 : 0);
  }
};
extern TestClock rtc_clock;
extern SensorManager sensors;
