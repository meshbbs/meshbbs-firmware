// Just enough of Arduino and a file system to run MeshCore on a computer
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <string>

struct Stream {
  virtual ~Stream() { }
  virtual size_t write(uint8_t) { return 1; }
  virtual size_t write(const uint8_t*, size_t n) { return n; }
  virtual int available() { return 0; }
  virtual int read() { return -1; }
  virtual int peek() { return -1; }
  virtual void flush() { }
  void printf(const char*, ...) { }
  virtual size_t readBytes(uint8_t*, size_t) { return 0; }
  template <class T> void print(T) { }
  template <class T> void println(T) { }
  void println() { }
};

struct File : Stream {
  std::string* data = nullptr;
  std::string* safe = nullptr;   // what survives a power cut
  int* saves = nullptr;
  size_t at = 0;
  explicit operator bool() const { return data; }
  using Stream::read;
  size_t write(const uint8_t* b, size_t n) override {
    if (at + n > data->size()) data->resize(at + n);
    memcpy(&(*data)[at], b, n);
    at += n;
    return n;
  }
  bool seek(uint32_t to) { if (to > data->size()) return false; at = to; return true; }
  uint32_t size() const { return data->size(); }
  size_t readBytes(uint8_t* to, size_t n) override {
    n = std::min(n, data->size() - at);
    memcpy(to, data->data() + at, n);
    at += n;
    return n;
  }
  int read(void* to, size_t n) { return readBytes((uint8_t*)to, n); }
  int available() override { return data->size() - at; }
  void flush() override {
    if (!data || *safe == *data) return;
    *safe = *data;
    ++*saves;
  }
  void close() { flush(); data = nullptr; }
};
#define FILE_O_READ "r"
#define FILE_O_WRITE "a"

struct Files {
  std::map<std::string, std::string> all, safe;
  std::map<std::string, int> saves;
  void powerCut() { for (auto& [name, data] : all) data = safe[name]; }
  int writes = 0;
  bool exists(const char* name) { return all.count(name); }
  bool remove(const char* name) { safe.erase(name); return all.erase(name); }
  bool mkdir(const char*) { return true; }
  bool rename(const char* from, const char* to) {
    if (!exists(from)) return false;
    all[to] = all[from];
    safe[to] = safe[from];
    return remove(from);
  }
  File open(const char* name, const char* how = "r", bool = false) {
    File f;
    if (*how == 'r' && !exists(name)) return f;
    if (*how != 'r' && !strcmp(name, "/bbs_prefs")) writes++;
    if (*how == 'w') all[name].clear();
    f.data = &all[name];
    f.safe = &safe[name];
    f.saves = &saves[name];
    if (*how != 'r') f.at = f.data->size();
    return f;
  }
};
#define FILESYSTEM Files

unsigned long millis();
