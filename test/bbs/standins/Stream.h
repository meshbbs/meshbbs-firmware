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
  size_t at = 0;
  explicit operator bool() const { return data; }
  using Stream::read;
  size_t write(const uint8_t* b, size_t n) override { data->append((const char*)b, n); return n; }
  size_t readBytes(uint8_t* to, size_t n) override {
    n = std::min(n, data->size() - at);
    memcpy(to, data->data() + at, n);
    at += n;
    return n;
  }
  int read(void* to, size_t n) { return readBytes((uint8_t*)to, n); }
  int available() override { return data->size() - at; }
  void close() { data = nullptr; }
};
#define FILE_O_READ "r"
#define FILE_O_WRITE "a"

struct Files {
  std::map<std::string, std::string> all;
  int writes = 0;
  bool exists(const char* name) { return all.count(name); }
  bool remove(const char* name) { return all.erase(name); }
  bool mkdir(const char*) { return true; }
  File open(const char* name, const char* how = "r", bool = false) {
    File f;
    if (*how == 'r' && !exists(name)) return f;
    if (*how != 'r') writes++;
    if (*how == 'w') all[name].clear();
    f.data = &all[name];
    return f;
  }
};
#define FILESYSTEM Files

unsigned long millis();
