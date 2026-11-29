#pragma once
// Outpost RF feed hook — called from Router::send (see
// patches/router-tx-feed.patch) so the Expansion Apps host can keep
// honest rf.stats() TX counters (every transmission incl. relays and
// DMs, which module loopback never sees). Implemented in Expansions.cpp
// on ESP32; OutpostRfFeed.cpp carries the counters on other targets.
// Arguments are primitives on purpose: Router.cpp must not depend on the
// apps host's headers.
#include <stdint.h>

void outpostRfNoteTx(uint32_t from, uint32_t airtimeMs);
