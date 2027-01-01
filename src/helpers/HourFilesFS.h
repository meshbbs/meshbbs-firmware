#pragma once

#include <helpers/HourStats.h>
#include <helpers/IdentityStore.h>   // for FILESYSTEM

/** \brief  The files of HourStats on the file system of the node. */
class HourFilesFS : public HourFiles {
  FILESYSTEM* _fs;
  File* _file = nullptr;     // only while one is open
  int _open = 0, _to = 0;
  size_t _size = 0;
  bool _writes = false, _add = false, _failed = false;

  static const int NEW = COUNT;   // added to the number of a file until it is complete

  static const char* nameOf(int file) {
    static const char* names[2 * COUNT] = { "/hours0", "/hours1", "/hours2", "/hours3", "/hours0.new", "/hours1.new", "/hours2.new", "/hours3.new" };
    return names[file];
  }

  File openFile(int file, bool to_write, bool add) {
#if defined(NRF52_PLATFORM) || defined(STM32_PLATFORM)
    return _fs->open(nameOf(file), to_write ? FILE_O_WRITE : FILE_O_READ);   // writes at the end
#elif defined(RP2040_PLATFORM)
    return _fs->open(nameOf(file), !to_write ? "r" : add ? "a" : "w");
#else
    return to_write ? _fs->open(nameOf(file), add ? "a" : "w", true) : _fs->open(nameOf(file));
#endif
  }

  bool start(int file, bool to_write, bool add) {
    if (_file) close();
    _file = new File(openFile(file, to_write, add));
    _open = file;
    _writes = to_write;
    if (*_file) return true;
    delete _file;
    _file = nullptr;
    return false;
  }

public:
  explicit HourFilesFS(FILESYSTEM* fs) : _fs(fs) {
    for (int i = 0; i < COUNT; i++) {
      if (!_fs->exists(nameOf(NEW + i))) continue;
      // The power went: either before the new one was complete, or after the old one was removed
      if (_fs->exists(nameOf(i))) remove(NEW + i);
      else _fs->rename(nameOf(NEW + i), nameOf(i));
    }
  }

  bool openToRead(int file) override { return _fs->exists(nameOf(file)) && start(file, false, false); }

  size_t read(uint8_t* to, size_t len) override {
    int n = _file ? _file->read(to, len) : 0;
    return n > 0 ? n : 0;
  }

  bool openToWrite(int file, bool add) override {
    _size = 0;
    _failed = false;
    if (add && openToRead(file)) {
      _size = _file->size();
      close();
    }
    if (!add) remove(NEW + file);   // it might not have got its name the last time
    _add = add;
    _to = file;
    return start(add ? file : NEW + file, true, add);
  }

  bool write(const uint8_t* from, size_t len) override {
    size_t n = _file ? _file->write(from, len) : 0;
    _size += n;
    _failed = _failed || n != len;
    return n == len;
  }

  // Some file systems only find out now that they are full
  bool close() override {
    if (!_file) return false;
    _file->close();
    delete _file;
    _file = nullptr;
    if (!_writes) return true;
    size_t expected = _size;
    int written = _open;
    bool ok = !_failed && start(written, false, false) && _file->size() == expected;
    if (_file) close();
    if (_add) return ok;
    if (!ok) {
      remove(written);
      return false;
    }
#if defined(ESP32)
    _fs->remove(nameOf(_to));   // all others do that in one step
#endif
    return _fs->rename(nameOf(written), nameOf(_to));
  }

  // Also one that didn't get its name, or it would be brought back the next time
  bool remove(int file) override {
    bool ok = !_fs->exists(nameOf(file)) || _fs->remove(nameOf(file));
    return file < NEW ? remove(NEW + file) && ok : ok;
  }
};
