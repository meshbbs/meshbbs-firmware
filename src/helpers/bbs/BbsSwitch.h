// What a radio's own screen shows and does. See BbsGuest.
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

struct BbsStatus {
  bool on;
  const char* name;
  const char* password;
};
BbsStatus bbs_status();
/** \returns  false if there is no place for the messages. */
bool bbs_toggle();
