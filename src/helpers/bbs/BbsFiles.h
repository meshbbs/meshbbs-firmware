// The board's messages in a file, next to what MeshCore itself keeps.
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <helpers/IdentityStore.h>

// The file gets tidied up beyond this size, and then has at most two thirds of it.
// There are two of them for a moment, so the file system needs twice the space.
#ifndef BBS_LOG_BYTES
  #define BBS_LOG_BYTES  (128 * 1024)
#endif

extern "C" {
void bbs_start(uint32_t seed);
uint32_t bbs_log_size();
uint32_t bbs_compact(uint32_t most);
void bbs_space(uint32_t most);
uint32_t bbs_disk_read(uint32_t disk, uint32_t at, uint8_t* to, uint32_t len);
uint32_t bbs_disk_write(uint32_t disk, uint32_t at, const uint8_t* from, uint32_t len);
}

// 0 is the log, 1 the new one while tidying up
static File* bbs_files[2];
// Changes that a power cut would undo. Each time a file is saved, LittleFS erases
// one of the same two blocks, which MeshCore's contacts depend on too, and a flash
// chip only takes so much of that. So changes are saved together.
static uint32_t bbs_unsaved = 0;

uint32_t bbs_disk_read(uint32_t disk, uint32_t at, uint8_t* to, uint32_t len) {
  File* f = bbs_files[disk & 1];
  if (!f || at >= f->size() || !f->seek(at)) return 0;
  int n = f->read(to, len);
  return n > 0 ? n : 0;
}

uint32_t bbs_disk_write(uint32_t disk, uint32_t at, const uint8_t* from, uint32_t len) {
  File* f = bbs_files[disk & 1];
  if (!f) return 0;
  bool deletes = at < f->size();
  if (!f->seek(at)) return 0;
  uint32_t n = f->write(from, len);
  if (disk == 0) {
    bbs_unsaved++;
    // Deleted means now
    if (deletes) {
      f->flush();
      bbs_unsaved = 0;
    }
  }
  return n;
}

class BbsStore {
  static constexpr const char* LOG = "/bbs.log";
  static constexpr const char* NEW = "/bbs.new";
  FILESYSTEM* _fs = nullptr;
  bool _gave_up = false;

  bool open(int i, const char* name) {
    close(i);
    bbs_files[i] = new File(_fs->open(name, FILE_O_WRITE));
    return (bool)*bbs_files[i];
  }
  static void close(int i) {
    if (!bbs_files[i]) return;
    bbs_files[i]->close();
    delete bbs_files[i];
    bbs_files[i] = nullptr;
    if (i == 0) bbs_unsaved = 0;
  }

  // How large the log may be after tidying up
  static const uint32_t MOST = BBS_LOG_BYTES / 3 * 2;
  // The old log is there until the new one is complete
  bool tidy(uint32_t seed) {
    _fs->remove(NEW);
    bool ok = open(1, NEW) && bbs_compact(MOST);
    close(1);
    close(0);
    if (ok) {
      _fs->remove(LOG);
      _fs->rename(NEW, LOG);
    }
    _gave_up = !ok;   // rather a long log than trying forever
    if (!open(0, LOG)) return false;
    bbs_start(seed);
    bbs_space(MOST);
    return true;
  }

public:
  void use(FILESYSTEM* fs) { _fs = fs; }

  /** \brief  Starts the board, also again. */
  bool open(uint32_t seed) {
    if (!_fs) return false;
    // The power went between the last two steps of tidying up
    if (!_fs->exists(LOG) && _fs->exists(NEW)) _fs->rename(NEW, LOG);
    if (!open(0, LOG)) return false;
    bbs_start(seed);
    bbs_space(MOST);
    return !untidy() || tidy(seed);
  }
  bool untidy() { return !_gave_up && bbs_log_size() > BBS_LOG_BYTES; }
  bool sweep() { return false; }
  void rest() { }
  static const bool SAVES_TOGETHER = true;
  /** \brief  How many changes a power cut would undo. */
  uint32_t unsaved() const { return bbs_unsaved; }
  void save() {
    if (bbs_unsaved && bbs_files[0]) bbs_files[0]->flush();
    bbs_unsaved = 0;
  }
};
