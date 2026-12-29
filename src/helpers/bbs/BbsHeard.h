// Who is in direct reach, how loud, and which coding rate they send with.
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <Packet.h>
#include <stdio.h>
#include <string.h>

class BbsHeard {
  static const int MOST = 8;
  struct Station { uint8_t id, coding_rate; int8_t snr; uint32_t at; } _list[MOST];
  int _count = 0;

public:
  /** \brief  Whoever passed a packet on last is the one we hear. Others only say who they are when they announce themselves or are asked. */
  void note(const uint8_t* raw, int len, float snr, uint8_t coding_rate, uint32_t ms) {
    mesh::Packet p;
    if (len > 255 || !p.readFrom(raw, len)) return;
    uint8_t id, kind = p.getPayloadType();
    if (p.getPathHashCount() > 0) {
      if (!p.isRouteFlood()) return;   // that is the way ahead, not where it has been
      id = p.path[p.getPathByteLen() - p.getPathHashSize()];
    } else if (kind == PAYLOAD_TYPE_ADVERT && p.payload_len > 0) {
      id = p.payload[0];
    } else if (kind == PAYLOAD_TYPE_CONTROL && p.payload_len > 6 && (p.payload[0] & 0xF0) == 0x90) {
      id = p.payload[6];   // an answer to "discover.neighbors"
    } else {
      return;
    }
    // The latest comes first, and pushes out the oldest
    int i = 0;
    while (i < _count && _list[i].id != id) i++;
    if (i == _count && _count < MOST) _count++;
    if (i == MOST) i--;
    memmove(_list + 1, _list, i * sizeof(Station));
    _list[0] = {id, coding_rate, (int8_t)snr, ms};
  }

  /** \brief  Like "DE CR8 1dB 3m, 3B CR5 -7dB 12m" */
  void print(char* to, size_t most, uint32_t ms) const {
    size_t n = snprintf(to, most, _count ? "> " : "> nobody yet");
    for (int i = 0; i < _count; i++) {
      const Station& s = _list[i];
      char one[40];
      size_t len = snprintf(one, sizeof(one), "%s%02X CR%u %ddB %um", i ? ", " : "", s.id, s.coding_rate, s.snr, (unsigned)((ms - s.at) / 60000));
      if (n + len >= most) return;
      memcpy(to + n, one, len + 1);
      n += len;
    }
  }
};
