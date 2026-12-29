#pragma once
#include <Identity.h>
mesh::LocalIdentity radio_new_identity();
struct FakeChip {
  int getLoRaRxHeaderInfo(uint8_t* cr, bool*) { *cr = 4; return 0; }
};
#define RADIO_CLASS FakeChip
