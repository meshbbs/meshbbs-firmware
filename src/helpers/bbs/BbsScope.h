// Which region an answer belongs to, by the same rule as MeshCore's servers.
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <helpers/RegionMap.h>
#include <helpers/RoutingPolicy.h>

inline bool bbsScopeFor(RegionMap& map, const TransportKey& usual, mesh::Packet* asked, TransportKey& scope) {
  RegionEntry* r = NULL;
  if (asked && asked->getRouteType() == ROUTE_TYPE_TRANSPORT_FLOOD) {
    r = map.findMatch(asked, REGION_DENY_FLOOD);
  } else if (asked && asked->getRouteType() == ROUTE_TYPE_FLOOD && !(map.getWildcard().flags & REGION_DENY_FLOOD)) {
    r = &map.getWildcard();
  }
  bool open = r && r->isWildcard();
  bool known = r && !open && map.getTransportKeysFor(*r, &scope, 1) > 0;
  switch (mesh::chooseReplyScope(known, open, !usual.isNull())) {
    case mesh::REPLY_SCOPE_REQUEST: return true;
    case mesh::REPLY_SCOPE_DEFAULT: scope = usual; return true;
    default: return false;
  }
}
