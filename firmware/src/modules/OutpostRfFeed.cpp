// Outpost RF feed — non-ESP32 definition of the Router::send hook.
// On ESP32 the real counters live in Expansions.cpp (rf.stats consumer);
// headless targets without the apps host still need the symbol the
// router-tx-feed patch calls, so keep the same honest counters here.
#include "modules/OutpostRfFeed.h"
#include "configuration.h" // for ARCH_ESP32 (via architecture.h) — without
                             // it the guard below is always true in this TU
                             // and the definition duplicates Expansions.cpp's
                             // on ESP32 (link error, found by the 0.9.7
                             // T-Deck build)

#if !defined(ARCH_ESP32)

static uint32_t gTxPackets = 0;
static uint32_t gTxAirMs = 0;

void outpostRfNoteTx(uint32_t from, uint32_t airtimeMs)
{
    (void)from;
    gTxPackets++;
    gTxAirMs += airtimeMs;
}

#endif
