// Outpost Expansion Apps — deck host (P1). See Expansions.h and
// docs/APPS.md. Canonical source; firmware/setup.sh syncs this file into
// the Meshtastic checkout (src/modules/) alongside OverlandModule.
#include "Expansions.h"
#include "OutpostPrefs.h" // FS-backed store (registry blob path, 0.9.28)
#include "OutpostRfFeed.h"
#include "modules/OverlandModule.h"
#include "modules/OverlandAlmanac.h"
#include "NodeDB.h"        // nodeDB, localPosition
#include "Channels.h"      // channels
#include "MeshService.h"   // service->sendToMesh
#include "MeshModule.h"
#include "configuration.h" // config, moduleConfig
#include "DebugConfiguration.h"
#include "gps/RTC.h" // getTime()
#include "airtime.h" // airTime->channelUtilizationPercent()

#include "mesh/MeshRadio.h" // myRegion (duty cycle)
#include "PowerStatus.h"    // powerStatus
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <math.h>
#include <vector>
#include <algorithm>

#if defined(ARCH_ESP32)
#include <Preferences.h>
#include <WiFi.h>
#include "mbedtls/sha256.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#endif
// Some ESP32 targets' frameworks ship no WiFiClientSecure (e.g. the
// ESP32-C6 Arduino package) — the store HTTPS fetch then compiles to
// its "no network" fallback while the rest of Expansions still builds.
#if defined(ARCH_ESP32) && __has_include(<WiFiClientSecure.h>)
#include <WiFiClientSecure.h>
#define EXPANSIONS_HAS_TLS 1
#endif
#if defined(HAS_SDCARD)
#include <SD.h>
#include <FS.h>
#endif

// Lua (vendored 5.4.6 in src/lua/; only base/string/table/math/utf8 are
// opened — no io, no os, no debug, no package; see Expansions.h).
extern "C" {
#include "lua/lua.h"
#include "lua/lauxlib.h"
#include "lua/lualib.h"
}

#define XLOG(...) LOG_INFO("XApps: " __VA_ARGS__)

// Catalog origin (APPS.md Part 3.4): exactly one catalog, OGT's.
static const char *CATALOG_HOST = "offgridtactix.com";
static const char *CATALOG_PATH = "/apps/catalog.json";

static void *psAlloc(size_t n)
{
#if defined(ARCH_ESP32)
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p)
        return p;
#endif
    return malloc(n);
}
static void psFree(void *p)
{
    free(p); // heap_caps memory is free()able via the Arduino allocator hooks
}

// ============================ small utilities ============================
static bool idValid(const char *id)
{
    // [a-z0-9][a-z0-9-]*, <= 32 chars (APPS.md 3.2)
    size_t n = strlen(id);
    if (!n || n > 32)
        return false;
    for (size_t i = 0; i < n; i++) {
        char c = id[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (c == '-' && i > 0);
        if (!ok)
            return false;
    }
    return true;
}

static int verCmp(const char *a, const char *b)
{
    // numeric MAJOR.MINOR.PATCH compare; missing parts read as 0
    int pa[3] = {0, 0, 0}, pb[3] = {0, 0, 0};
    sscanf(a, "%d.%d.%d", &pa[0], &pa[1], &pa[2]);
    sscanf(b, "%d.%d.%d", &pb[0], &pb[1], &pb[2]);
    for (int i = 0; i < 3; i++)
        if (pa[i] != pb[i])
            return pa[i] < pb[i] ? -1 : 1;
    return 0;
}

// ============================ JSON scanner ===============================
// Minimal pull scanner for the catalog/manifest shapes (objects, arrays,
// strings, numbers, literals). Not a general parser — just enough to walk
// known schema without a dependency.
struct Json {
    const char *p;
    void skipWs()
    {
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
            p++;
    }
    bool enter(char open) // consume '{' or '[' if present
    {
        skipWs();
        if (*p != open)
            return false;
        p++;
        return true;
    }
    // Match "key" : at this level; leaves p at the value.
    bool key(const char *want)
    {
        const char *save = p;
        skipWs();
        if (*p != '"') {
            p = save;
            return false;
        }
        p++;
        size_t wl = strlen(want);
        if (strncmp(p, want, wl) == 0 && p[wl] == '"') {
            p += wl + 1;
            skipWs();
            if (*p == ':') {
                p++;
                return true;
            }
        }
        p = save;
        return false;
    }
    bool str(char *out, size_t cap)
    {
        skipWs();
        if (*p != '"')
            return false;
        p++;
        size_t o = 0;
        while (*p && *p != '"') {
            char c = *p++;
            if (c == '\\' && *p) {
                char e = *p++;
                c = e == 'n' ? '\n' : e == 't' ? '\t' : e == 'r' ? '\r' : e;
            }
            if (o + 1 < cap)
                out[o++] = c;
        }
        if (*p == '"')
            p++;
        if (cap)
            out[o] = 0;
        return true;
    }
    bool num(double &v)
    {
        skipWs();
        char *end = nullptr;
        v = strtod(p, &end);
        if (end == p)
            return false;
        p = end;
        return true;
    }
    bool boolean(bool &v)
    {
        skipWs();
        if (strncmp(p, "true", 4) == 0) {
            v = true;
            p += 4;
            return true;
        }
        if (strncmp(p, "false", 5) == 0) {
            v = false;
            p += 5;
            return true;
        }
        return false;
    }
    // Skip any value (nested ok).
    void skipValue()
    {
        skipWs();
        if (*p == '"') {
            char tmp[4];
            str(tmp, sizeof(tmp));
            return;
        }
        if (*p == '{' || *p == '[') {
            char open = *p, close = open == '{' ? '}' : ']';
            int depth = 0;
            while (*p) {
                if (*p == '"') { // don't count brackets inside strings
                    p++;
                    while (*p && *p != '"') {
                        if (*p == '\\')
                            p++;
                        if (*p)
                            p++;
                    }
                    if (*p)
                        p++;
                    continue;
                }
                if (*p == open)
                    depth++;
                else if (*p == close) {
                    depth--;
                    p++;
                    if (depth == 0)
                        return;
                    continue;
                }
                p++;
            }
            return;
        }
        while (*p && *p != ',' && *p != '}' && *p != ']')
            p++;
    }
    // Advance within an object/array member list: true if another member
    // follows (consumes the comma), false at the closing bracket (consumed).
    bool next()
    {
        skipWs();
        if (*p == ',') {
            p++;
            return true;
        }
        if (*p == '}' || *p == ']')
            p++;
        return false;
    }
};

// ============================ sha256 =====================================
static void sha256Hex(const uint8_t *data, size_t len, char out[65])
{
#if defined(ARCH_ESP32)
    uint8_t digest[32];
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);
    mbedtls_sha256_update(&ctx, data, len);
    mbedtls_sha256_finish(&ctx, digest);
    mbedtls_sha256_free(&ctx);
    for (int i = 0; i < 32; i++)
        snprintf(out + i * 2, 3, "%02x", digest[i]);
    out[64] = 0;
#else
    (void)data;
    (void)len;
    out[0] = 0;
#endif
}

// ============================ inflate (deflate) ==========================
// Table-less canonical-Huffman decoder in the spirit of zlib's puff.c —
// packages are tiny, so clarity beats speed here.
namespace {
struct Huff {
    int16_t counts[16];   // number of codes of each length
    int16_t symbols[320]; // symbols sorted by code
};
struct BitState {
    const uint8_t *data;
    size_t len, pos = 0;
    uint32_t bitbuf = 0;
    int bitcnt = 0;
    int bits(int need)
    {
        while (bitcnt < need) {
            if (pos >= len)
                return -1;
            bitbuf |= (uint32_t)data[pos++] << bitcnt;
            bitcnt += 8;
        }
        int v = (int)(bitbuf & ((1u << need) - 1u));
        bitbuf >>= need;
        bitcnt -= need;
        return v;
    }
};
int huffDecode(BitState &s, const Huff &h)
{
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; len++) {
        int count = h.counts[len];
        code |= s.bits(1);
        if (code - first < count)
            return h.symbols[index + (code - first)];
        index += count;
        first = (first + count) << 1;
        code <<= 1;
    }
    return -1;
}
bool huffBuild(Huff &h, const uint8_t *lengths, int n)
{
    memset(h.counts, 0, sizeof(h.counts));
    for (int i = 0; i < n; i++) {
        if (lengths[i] > 15)
            return false;
        h.counts[lengths[i]]++;
    }
    if (h.counts[0] == n)
        return true; // no codes (only valid for distance w/ single-code use)
    // check over-subscription
    int left = 1;
    for (int len = 1; len <= 15; len++) {
        left <<= 1;
        left -= h.counts[len];
        if (left < 0)
            return false;
    }
    int16_t offs[16];
    offs[1] = 0;
    for (int len = 1; len < 15; len++)
        offs[len + 1] = offs[len] + h.counts[len];
    for (int i = 0; i < n; i++)
        if (lengths[i])
            h.symbols[offs[lengths[i]]++] = (int16_t)i;
    return true;
}
const uint8_t LEN_EXTRA[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
                               3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
const uint16_t LEN_BASE[29] = {3,  4,  5,  6,  7,  8,  9,  10,  11,  13,  15,  17,  19,  23,
                               27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
const uint8_t DIST_EXTRA[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6,
                                6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
const uint32_t DIST_BASE[30] = {1,    2,    3,    4,    5,    7,    9,    13,   17,   25,
                                33,   49,   65,   97,   129,  193,  257,  385,  513,  769,
                                1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};

// Inflate src into a fresh PSRAM buffer (caller frees with psFree).
// Returns nullptr on any format error or if output exceeds cap.
uint8_t *inflate(const uint8_t *src, size_t srcLen, size_t cap, size_t &outLen)
{
    outLen = 0;
    uint8_t *out = (uint8_t *)psAlloc(cap + 1);
    if (!out)
        return nullptr;
    BitState s{src, srcLen};
    bool last = false;
    while (!last) {
        int bfinal = s.bits(1);
        if (bfinal < 0)
            goto fail;
        last = bfinal != 0;
        int btype = s.bits(2);
        if (btype == 0) { // stored
            s.bitcnt = 0;
            s.bitbuf = 0;
            if (s.pos + 4 > srcLen)
                goto fail;
            uint32_t n = src[s.pos] | (src[s.pos + 1] << 8);
            uint32_t nn = src[s.pos + 2] | (src[s.pos + 3] << 8);
            s.pos += 4;
            if (n != (nn ^ 0xffffu) || s.pos + n > srcLen || outLen + n > cap)
                goto fail;
            memcpy(out + outLen, src + s.pos, n);
            s.pos += n;
            outLen += n;
            continue;
        }
        if (btype != 1 && btype != 2)
            goto fail;
        Huff lit, dist;
        if (btype == 1) { // fixed tables
            uint8_t lengths[288];
            for (int i = 0; i < 144; i++)
                lengths[i] = 8;
            for (int i = 144; i < 256; i++)
                lengths[i] = 9;
            for (int i = 256; i < 280; i++)
                lengths[i] = 7;
            for (int i = 280; i < 288; i++)
                lengths[i] = 8;
            if (!huffBuild(lit, lengths, 288))
                goto fail;
            uint8_t dl[32];
            for (int i = 0; i < 32; i++)
                dl[i] = 5;
            if (!huffBuild(dist, dl, 32))
                goto fail;
        } else { // dynamic tables
            int hlit = s.bits(5);
            int hdist = s.bits(5);
            int hclen = s.bits(4);
            if (hlit < 0 || hdist < 0 || hclen < 0)
                goto fail;
            hlit += 257;
            hdist += 1;
            hclen += 4;
            static const uint8_t ORDER[19] = {16, 17, 18, 0, 8, 7, 9, 6, 11, 5,
                                              12, 3, 13, 2, 14, 1, 15};
            uint8_t cl[19] = {0};
            for (int i = 0; i < hclen; i++) {
                int v = s.bits(3);
                if (v < 0)
                    goto fail;
                cl[ORDER[i]] = (uint8_t)v;
            }
            Huff clh;
            if (!huffBuild(clh, cl, 19))
                goto fail;
            uint8_t lengths[320];
            int n = hlit + hdist;
            for (int i = 0; i < n;) {
                int sym = huffDecode(s, clh);
                if (sym < 0)
                    goto fail;
                if (sym < 16) {
                    lengths[i++] = (uint8_t)sym;
                } else if (sym == 16) {
                    if (i == 0)
                        goto fail;
                    int rep = s.bits(2);
                    if (rep < 0)
                        goto fail;
                    rep += 3;
                    while (rep-- > 0 && i < n) {
                        lengths[i] = lengths[i - 1];
                        i++;
                    }
                } else {
                    int rep = s.bits(sym == 17 ? 3 : 7);
                    if (rep < 0)
                        goto fail;
                    rep += sym == 17 ? 3 : 11;
                    while (rep-- > 0 && i < n)
                        lengths[i++] = 0;
                }
            }
            if (!huffBuild(lit, lengths, hlit))
                goto fail;
            if (!huffBuild(dist, lengths + hlit, hdist))
                goto fail;
        }
        for (;;) {
            int sym = huffDecode(s, lit);
            if (sym < 0)
                goto fail;
            if (sym == 256)
                break;
            if (sym < 256) {
                if (outLen >= cap)
                    goto fail;
                out[outLen++] = (uint8_t)sym;
                continue;
            }
            sym -= 257;
            if (sym >= 29)
                goto fail;
            int lenExtra = s.bits(LEN_EXTRA[sym]);
            if (lenExtra < 0)
                goto fail;
            uint32_t length = LEN_BASE[sym] + (uint32_t)lenExtra;
            int dsym = huffDecode(s, dist);
            if (dsym < 0 || dsym >= 30)
                goto fail;
            int dExtra = s.bits(DIST_EXTRA[dsym]);
            if (dExtra < 0)
                goto fail;
            uint32_t d = DIST_BASE[dsym] + (uint32_t)dExtra;
            if (d > outLen || outLen + length > cap)
                goto fail;
            for (uint32_t i = 0; i < length; i++) {
                out[outLen] = out[outLen - d];
                outLen++;
            }
        }
    }
    out[outLen] = 0;
    return out;
fail:
    psFree(out);
    outLen = 0;
    return nullptr;
}

// ============================ zip reader =================================
// Enough of ZIP for .oapp packages: central directory walk, stored +
// deflate entries, path-safety enforced exactly like the validator.
struct ZipEntry {
    char name[128];
    uint32_t method = 0, compSize = 0, rawSize = 0, localOff = 0;
};
int zipList(const uint8_t *zip, size_t len, ZipEntry *entries, int maxEntries)
{
    if (len < 22)
        return -1;
    // find End Of Central Directory (search the tail)
    size_t eocd = (size_t)-1;
    size_t start = len > 65558 ? len - 65558 : 0;
    for (size_t i = len - 22 + 1; i-- > start;) {
        if (zip[i] == 0x50 && zip[i + 1] == 0x4b && zip[i + 2] == 0x05 && zip[i + 3] == 0x06) {
            eocd = i;
            break;
        }
    }
    if (eocd == (size_t)-1)
        return -1;
    auto rd16 = [&](size_t o) { return (uint32_t)(zip[o] | (zip[o + 1] << 8)); };
    auto rd32 = [&](size_t o) {
        return (uint32_t)zip[o] | ((uint32_t)zip[o + 1] << 8) | ((uint32_t)zip[o + 2] << 16) |
               ((uint32_t)zip[o + 3] << 24);
    };
    uint32_t count = rd16(eocd + 10);
    size_t cd = rd32(eocd + 16);
    int n = 0;
    for (uint32_t i = 0; i < count && n < maxEntries; i++) {
        if (cd + 46 > len || rd32(cd) != 0x02014b50u)
            return -1;
        ZipEntry &e = entries[n];
        e.method = rd16(cd + 10);
        e.compSize = rd32(cd + 20);
        e.rawSize = rd32(cd + 24);
        uint32_t nameLen = rd16(cd + 28), extraLen = rd16(cd + 30), cmtLen = rd16(cd + 32);
        e.localOff = rd32(cd + 42);
        if (nameLen >= sizeof(e.name))
            return -1;
        memcpy(e.name, zip + cd + 46, nameLen);
        e.name[nameLen] = 0;
        cd += 46 + nameLen + extraLen + cmtLen;
        n++;
    }
    return n;
}
bool zipNameSafe(const char *name)
{
    if (!name[0] || name[0] == '/' || strchr(name, '\\'))
        return false;
    // no ".." components, no drive tricks, files only (dir entries end /)
    const char *p = name;
    while (*p) {
        if (p[0] == '.' && p[1] == '.' && (p[2] == '/' || p[2] == 0))
            return false;
        const char *slash = strchr(p, '/');
        if (!slash)
            break;
        p = slash + 1;
    }
    return true;
}
// Extract one entry into a fresh PSRAM buffer (caller frees).
uint8_t *zipExtract(const uint8_t *zip, size_t len, const ZipEntry &e, size_t &outLen)
{
    outLen = 0;
    if (e.localOff + 30 > len || zip[e.localOff] != 0x50 || zip[e.localOff + 1] != 0x4b ||
        zip[e.localOff + 2] != 0x03 || zip[e.localOff + 3] != 0x04)
        return nullptr;
    uint32_t nameLen = zip[e.localOff + 26] | (zip[e.localOff + 27] << 8);
    uint32_t extraLen = zip[e.localOff + 28] | (zip[e.localOff + 29] << 8);
    size_t dataOff = e.localOff + 30 + nameLen + extraLen;
    if (dataOff + e.compSize > len || e.rawSize > 2 * 1024 * 1024)
        return nullptr;
    if (e.method == 0) {
        if (e.compSize != e.rawSize)
            return nullptr;
        uint8_t *out = (uint8_t *)psAlloc(e.rawSize + 1);
        if (!out)
            return nullptr;
        memcpy(out, zip + dataOff, e.rawSize);
        out[e.rawSize] = 0;
        outLen = e.rawSize;
        return out;
    }
    if (e.method == 8)
        return inflate(zip + dataOff, e.compSize, e.rawSize, outLen);
    return nullptr;
}
} // namespace

// ============================ engine event queue ==========================
namespace {
struct XEvent {
    enum Type : uint8_t { PACKET, CHAT, KEY, TAP, BALL, CONTROL, FIELD, LAUNCH, STOP } type = PACKET;
    uint32_t from = 0, to = 0;
    uint8_t portnum = 0, channel = 0;
    float snr = 0;
    int32_t rssi = 0;
    int8_t hops = -1;
    uint16_t bytes = 0;
    uint32_t airMs = 0, rxTime = 0;
    char key[12] = {0};
    int x = 0, y = 0;
    int cb = -1, arg = 0;
    uint32_t gen = 0;
    char text[144] = {0}; // chat text / field value / app id for LAUNCH
};
#if defined(ARCH_ESP32)
QueueHandle_t gEvents = nullptr;
SemaphoreHandle_t gFeedLock = nullptr;
#endif
void pushEvent(const XEvent &e)
{
#if defined(ARCH_ESP32)
    if (gEvents)
        xQueueSend(gEvents, &e, 0); // best-effort: a full queue drops feed first
#endif
}

// ============================ RF sampler =================================
// Session counters + a small ring of recent samples. Written from the
// radio thread (module) and Router::send (TX hook); read by the engine
// task and (lightly) the UI. Guarded by gFeedLock once created.
volatile uint32_t gRxPackets = 0, gTxPackets = 0, gTxAirMs = 0;
struct RfSample {
    uint32_t atMs = 0;
    float snr = 0;
    int32_t rssi = 0;
};
RfSample gRing[64];
uint8_t gRingHead = 0, gRingN = 0;
float gLastSnr = 0;
bool gHasSnr = false;
uint32_t gLastRxMs = 0;

void ringPush(float snr, int32_t rssi)
{
    gRing[gRingHead] = {(uint32_t)millis(), snr, rssi};
    gRingHead = (gRingHead + 1) % 64;
    if (gRingN < 64)
        gRingN++;
    gLastSnr = snr;
    gHasSnr = true;
    gLastRxMs = millis();
}
} // namespace

// Router::send hook (patches/router-tx-feed.patch). ESP32 only:
// OutpostRfFeed.cpp carries the same symbol on other targets (see
// OutpostRfFeed.h) — an unguarded definition here duplicates it on
// any non-ESP32 env that compiles both TUs (tracker-t1000-e, 0.9.23).
#if defined(ARCH_ESP32)
void outpostRfNoteTx(uint32_t from, uint32_t airtimeMs)
{
    // 0.9.15 DIAG915: this hook sits inside Router::send for every packet,
    // between encryption and the radio enqueue — exactly where the 0.9.14
    // send freeze's log tail stopped. A stats counter must never stall the
    // send path on the feed mutex: bounded take, drop the sample instead.
    bool diagOwn = nodeDB && from == nodeDB->getNodeNum();
    if (diagOwn)
        LOG_INFO("DIAG915 rfTx>");
#if defined(ARCH_ESP32)
    bool locked = !gFeedLock || xSemaphoreTake(gFeedLock, pdMS_TO_TICKS(10)) == pdTRUE;
    if (!locked) {
        LOG_INFO("DIAG915 rfTx! feed lock busy - sample dropped");
        return;
    }
#endif
    gTxPackets++;
    gTxAirMs += airtimeMs;
#if defined(ARCH_ESP32)
    if (gFeedLock)
        xSemaphoreGive(gFeedLock);
#endif
    if (diagOwn)
        LOG_INFO("DIAG915 rfTx<");
}
#endif // ARCH_ESP32 (outpostRfNoteTx — non-ESP32 lives in OutpostRfFeed.cpp)

namespace Expansions {
bool hasSnr() { return gHasSnr; }
float lastSnr() { return gLastSnr; }
uint32_t rxPackets() { return gRxPackets; }
uint32_t txPackets() { return gTxPackets; }
uint32_t txAirtimeMs() { return gTxAirMs; }
int snrSeries(float *out, int maxN)
{
    int n = 0;
#if defined(ARCH_ESP32)
    if (gFeedLock)
        xSemaphoreTake(gFeedLock, portMAX_DELAY);
#endif
    for (int i = 0; i < gRingN && n < maxN; i++) {
        const RfSample &s = gRing[(gRingHead + 64 - gRingN + i) % 64];
        out[n++] = s.snr;
    }
#if defined(ARCH_ESP32)
    if (gFeedLock)
        xSemaphoreGive(gFeedLock);
#endif
    return n;
}
bool hasNoise() { return gRingN >= 4; }
float noiseFloorDb()
{
    // Estimate from the low end of heard RSSI: decoded packets sit above
    // the floor, so the window minimum less a small margin tracks it.
    int32_t mn = 0;
    bool any = false;
#if defined(ARCH_ESP32)
    if (gFeedLock)
        xSemaphoreTake(gFeedLock, portMAX_DELAY);
#endif
    for (int i = 0; i < gRingN; i++) {
        int32_t r = gRing[i].rssi;
        if (!any || r < mn) {
            mn = r;
            any = true;
        }
    }
#if defined(ARCH_ESP32)
    if (gFeedLock)
        xSemaphoreGive(gFeedLock);
#endif
    return any ? (float)mn - 4.0f : 0.0f;
}
} // namespace Expansions

// ============================ the feed module ============================
class XAppsModule : public MeshModule
{
  public:
    XAppsModule() : MeshModule("xapps")
    {
        isPromiscuous = true; // every decoded packet, any port
        loopbackOk = true;    // + our own broadcasts (chat self-view)
    }

    // MeshModule::callModules still gates promiscuous delivery on
    // wantPacket(); the feed wants everything decoded.
    bool wantPacket(const meshtastic_MeshPacket *p) override { return true; }

  protected:
    ProcessMessage handleReceived(const meshtastic_MeshPacket &mp) override
    {
        if (mp.which_payload_variant != meshtastic_MeshPacket_decoded_tag)
            return ProcessMessage::CONTINUE;
        uint32_t own = nodeDB ? nodeDB->getNodeNum() : 0;
        uint32_t from = mp.from;
        // Chat first: any OVL1:MSG (incl. our own loopback) is live chat
        // for a running app's mesh.on_chat.
        if (mp.decoded.portnum == meshtastic_PortNum_PRIVATE_APP &&
            mp.decoded.payload.size > 9 &&
            memcmp(mp.decoded.payload.bytes, "OVL1:MSG:", 9) == 0) {
            XEvent ev;
            ev.type = XEvent::CHAT;
            ev.from = from;
            ev.to = mp.to;
            ev.channel = mp.channel;
            ev.rxTime = mp.rx_time;
            size_t tl = mp.decoded.payload.size - 9;
            if (tl >= sizeof(ev.text))
                tl = sizeof(ev.text) - 1;
            memcpy(ev.text, mp.decoded.payload.bytes + 9, tl);
            ev.text[tl] = 0;
            pushEvent(ev);
        }
        if (from == own || from == 0)
            return ProcessMessage::CONTINUE; // own traffic is not "heard"
#if defined(ARCH_ESP32)
        if (gFeedLock)
            xSemaphoreTake(gFeedLock, portMAX_DELAY);
#endif
        gRxPackets++;
        ringPush(mp.rx_snr, mp.rx_rssi);
#if defined(ARCH_ESP32)
        if (gFeedLock)
            xSemaphoreGive(gFeedLock);
#endif
        XEvent ev;
        ev.type = XEvent::PACKET;
        ev.from = from;
        ev.to = mp.to;
        ev.portnum = (uint8_t)mp.decoded.portnum;
        ev.channel = mp.channel;
        ev.snr = mp.rx_snr;
        ev.rssi = mp.rx_rssi;
        ev.hops = (mp.hop_start > 0 && mp.hop_start >= mp.hop_limit)
                      ? (int8_t)(mp.hop_start - mp.hop_limit)
                      : (int8_t)-1;
        ev.bytes = (uint16_t)mp.decoded.payload.size;
        ev.rxTime = mp.rx_time;
        // airMs stays 0: Router::iface is protected, so RX airtime uses
        // the dispatch-side estimate. TX airtime (rf.stats) is exact —
        // it is measured inside Router::send by the patch.
        pushEvent(ev);
        return ProcessMessage::CONTINUE;
    }
};

// ============================ SD helpers =================================
namespace {
bool gSdOk = false;
bool sdReady()
{
#if defined(HAS_SDCARD)
    if (gSdOk)
        return true;
    if (SD.cardType() != CARD_NONE) {
        gSdOk = true;
        return true;
    }
#endif
    return false;
}
bool readFile(const char *path, uint8_t *&out, size_t &len)
{
    out = nullptr;
    len = 0;
#if defined(HAS_SDCARD)
    File f = SD.open(path, FILE_READ);
    if (!f)
        return false;
    size_t n = f.size();
    if (n > 4 * 1024 * 1024) {
        f.close();
        return false;
    }
    out = (uint8_t *)psAlloc(n + 1);
    if (!out) {
        f.close();
        return false;
    }
    size_t got = f.read(out, n);
    f.close();
    if (got != n) {
        psFree(out);
        out = nullptr;
        return false;
    }
    out[n] = 0;
    len = n;
    return true;
#else
    (void)path;
    return false;
#endif
}
bool writeFile(const char *path, const uint8_t *data, size_t len)
{
#if defined(HAS_SDCARD)
    File f = SD.open(path, FILE_WRITE);
    if (!f)
        return false;
    size_t w = f.write(data, len);
    f.close();
    return w == len;
#else
    (void)path;
    (void)data;
    (void)len;
    return false;
#endif
}
void rmrf(const char *path)
{
#if defined(HAS_SDCARD)
    File d = SD.open(path);
    if (!d)
        return;
    if (!d.isDirectory()) {
        d.close();
        SD.remove(path);
        return;
    }
    for (;;) {
        File e = d.openNextFile();
        if (!e)
            break;
        char child[192];
        const char *nm = e.name();
        // ESP32 SD File::name() returns the full path already.
        if (nm && nm[0] == '/')
            snprintf(child, sizeof(child), "%s", nm);
        else
            snprintf(child, sizeof(child), "%s/%s", path, nm ? nm : "");
        bool isDir = e.isDirectory();
        e.close();
        if (isDir)
            rmrf(child);
        else
            SD.remove(child);
    }
    d.close();
    SD.rmdir(path);
#else
    (void)path;
#endif
}
void mkdirs(const char *path)
{
#if defined(HAS_SDCARD)
    // create each component of an absolute path
    char tmp[192];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            SD.mkdir(tmp);
            *p = '/';
        }
    }
    SD.mkdir(tmp);
#else
    (void)path;
#endif
}
} // namespace

// ============================ registry ===================================
namespace {
struct CatEntry {
    Expansions::AppInfo info;
    char sha256[65] = {0};
    char package[72] = {0};
    uint8_t apiMin = 1, apiMax = 1;
    bool deckOk = false;
};
std::vector<CatEntry> gCat;              // parsed catalog (cache or fetched)
std::vector<Expansions::AppInfo> gInst;  // installed apps (SD scan + FS registry)
char gStoreStatus[96] = "Open the Store to check for apps.";
Expansions::StoreState gStoreState = Expansions::STORE_IDLE;
bool gInited = false;
bool gSigWidget = true;

// ---------- Installed-apps registry store (0.9.28: FS, not NVS) ----------
// Through 0.9.27 this registry lived in raw ESP32 NVS (the "xapps"
// namespace) — inside the merged factory image's head, so every
// factory flash wiped it even after the 0.9.26 OutpostPrefs move
// saved the rest of the Outpost layer; the registry blob is
// multi-line and up to ~1 KB, over the shim's 256-byte value cap,
// so it could not ride along then. It now rides OutpostPrefs' blob
// path (/xapps_reg.blob on the filesystem partition, which factory
// images cannot reach), with a one-time NVS import on ESP32. The
// "sigw" flag takes the shim's plain typed path (its own NVS import
// rides OutpostPrefs::begin, 0.9.26).
void regImportNvsOnce(OutpostPrefs &p)
{
#if defined(ARCH_ESP32)
    if (p.hasBlob("reg"))
        return;
    Preferences nvs;
    if (!nvs.begin("xapps", true))
        return;
    String s = nvs.getString("reg", "");
    nvs.end();
    if (s.length())
        p.putBlob("reg", s.c_str(), s.length());
#endif
}

void fsLoadState()
{
    OutpostPrefs p;
    if (!p.begin("xapps", true))
        return;
    gSigWidget = p.getBool("sigw", true);
    p.end();
}
// Registry lines: id \t installedVersion \t enabled \t crashes \t widgetKind
struct NvsEntry {
    char id[33];
    bool enabled = true;
    uint8_t crashes = 0;
};
void fsLoadReg(std::vector<NvsEntry> &out)
{
    OutpostPrefs p;
    if (!p.begin("xapps", true))
        return;
    regImportNvsOnce(p);
    char blob[1024];
    size_t bn = p.getBlob("reg", blob, sizeof(blob) - 1);
    p.end();
    if (!bn)
        return;
    blob[bn] = 0;
    const char *c = blob;
    while (*c) {
        const char *nl = strchr(c, '\n');
        size_t ll = nl ? (size_t)(nl - c) : strlen(c);
        char line[96];
        if (ll >= sizeof(line))
            ll = sizeof(line) - 1;
        memcpy(line, c, ll);
        line[ll] = 0;
        NvsEntry e;
        char en[8] = "1", cr[8] = "0";
        if (sscanf(line, "%32[^\t]\t%*[^	]\t%7[^\t]\t%7[^\t]", e.id, en, cr) >= 1) {
            e.enabled = en[0] != '0';
            e.crashes = (uint8_t)atoi(cr);
            out.push_back(e);
        }
        if (!nl)
            break;
        c = nl + 1;
    }
}
void fsSaveReg()
{
    char buf[1024];
    size_t o = 0;
    for (auto &a : gInst) {
        int w = snprintf(buf + o, sizeof(buf) - o, "%s\t%s\t%d\t%u\t%s\n", a.id, a.version,
                         a.enabled ? 1 : 0, a.crashes, a.widgetKind);
        if (w < 0 || (size_t)w >= sizeof(buf) - o)
            break;
        o += (size_t)w;
    }
    buf[o] = 0;
    OutpostPrefs p;
    if (p.begin("xapps", false)) {
        p.putBlob("reg", buf, o);
        p.end();
    }
}

// Parse one manifest.json (package or installed folder) into an AppInfo.
bool parseManifest(const char *json, Expansions::AppInfo &ai, uint8_t &apiMin, uint8_t &apiMax)
{
    Json j{json};
    if (!j.enter('{'))
        return false;
    apiMin = 1;
    apiMax = 1;
    char capsJoin[160] = {0};
    for (;;) {
        if (j.key("id"))
            j.str(ai.id, sizeof(ai.id));
        else if (j.key("name"))
            j.str(ai.name, sizeof(ai.name));
        else if (j.key("version"))
            j.str(ai.version, sizeof(ai.version));
        else if (j.key("tagline"))
            j.str(ai.tagline, sizeof(ai.tagline));
        else if (j.key("author"))
            j.str(ai.author, sizeof(ai.author));
        else if (j.key("capabilities")) {
            if (j.enter('[')) {
                for (;;) {
                    char cap[24];
                    if (j.str(cap, sizeof(cap))) {
                        if (capsJoin[0])
                            strncat(capsJoin, ", ", sizeof(capsJoin) - strlen(capsJoin) - 1);
                        strncat(capsJoin, cap, sizeof(capsJoin) - strlen(capsJoin) - 1);
                    }
                    if (!j.next())
                        break;
                }
            }
        } else if (j.key("widget")) {
            if (j.enter('{')) {
                for (;;) {
                    if (j.key("kind"))
                        j.str(ai.widgetKind, sizeof(ai.widgetKind));
                    else {
                        // skip "key": value pairs generically
                        j.skipWs();
                        if (*j.p == '"') {
                            char t[8];
                            j.str(t, sizeof(t));
                            j.skipWs();
                            if (*j.p == ':') {
                                j.p++;
                                j.skipValue();
                            }
                        } else
                            j.skipValue();
                    }
                    if (!j.next())
                        break;
                }
            }
        } else if (j.key("api")) {
            if (j.enter('{')) {
                for (;;) {
                    double v;
                    if (j.key("min")) {
                        if (j.num(v))
                            apiMin = (uint8_t)v;
                    } else if (j.key("max")) {
                        if (j.num(v))
                            apiMax = (uint8_t)v;
                    } else {
                        j.skipWs();
                        if (*j.p == '"') {
                            char t[8];
                            j.str(t, sizeof(t));
                            j.skipWs();
                            if (*j.p == ':') {
                                j.p++;
                                j.skipValue();
                            }
                        } else
                            j.skipValue();
                    }
                    if (!j.next())
                        break;
                }
            }
        } else {
            // unknown key: skip "key": value
            j.skipWs();
            if (*j.p == '"') {
                char t[8];
                j.str(t, sizeof(t));
                j.skipWs();
                if (*j.p == ':') {
                    j.p++;
                    j.skipValue();
                }
            } else
                break;
        }
        if (!j.next())
            break;
    }
    snprintf(ai.caps, sizeof(ai.caps), "%s", capsJoin);
    return ai.id[0] && ai.name[0];
}

void scanInstalled()
{
    gInst.clear();
    if (!sdReady())
        return;
    std::vector<NvsEntry> nvs;
    fsLoadReg(nvs);
#if defined(HAS_SDCARD)
    File root = SD.open("/apps");
    if (!root)
        return;
    for (;;) {
        File e = root.openNextFile();
        if (!e)
            break;
        bool isDir = e.isDirectory();
        char path[128];
        snprintf(path, sizeof(path), "%s", e.name());
        e.close();
        if (!isDir)
            continue;
        // path is the full path on ESP32 SD ("/apps/<id>")
        const char *base = strrchr(path, '/');
        base = base ? base + 1 : path;
        if (!idValid(base) || base[0] == '.')
            continue;
        char mpath[160];
        snprintf(mpath, sizeof(mpath), "/apps/%s/manifest.json", base);
        uint8_t *mj = nullptr;
        size_t ml = 0;
        if (!readFile(mpath, mj, ml))
            continue;
        Expansions::AppInfo ai;
        uint8_t mn = 1, mx = 1;
        bool ok = parseManifest((const char *)mj, ai, mn, mx);
        psFree(mj);
        if (!ok || strcmp(ai.id, base) != 0)
            continue;
        ai.installed = true;
        ai.apiOk = (mn <= 1 && 1 <= mx);
        for (auto &ne : nvs)
            if (strcmp(ne.id, ai.id) == 0) {
                ai.enabled = ne.enabled;
                ai.crashes = ne.crashes;
            }
        gInst.push_back(ai);
    }
    root.close();
#endif
    std::sort(gInst.begin(), gInst.end(), [](const Expansions::AppInfo &a,
                                             const Expansions::AppInfo &b) {
        return strcmp(a.name, b.name) < 0;
    });
}

Expansions::AppInfo *findInstalled(const char *id)
{
    for (auto &a : gInst)
        if (strcmp(a.id, id) == 0)
            return &a;
    return nullptr;
}
CatEntry *findCatalog(const char *id)
{
    for (auto &c : gCat)
        if (strcmp(c.info.id, id) == 0)
            return &c;
    return nullptr;
}

// Refresh installed/update flags on catalog rows from gInst.
void mergeCatalog()
{
    for (auto &c : gCat) {
        auto *in = findInstalled(c.info.id);
        c.info.installed = in != nullptr;
        c.info.enabled = in ? in->enabled : true;
        c.info.crashes = in ? in->crashes : 0;
        c.info.updateAvail =
            in && verCmp(c.info.version, in->version) > 0 && c.info.apiOk;
        if (in)
            snprintf(c.info.installedVer, sizeof(c.info.installedVer), "%s", in->version);
        else
            c.info.installedVer[0] = 0;
    }
}

bool parseCatalog(const uint8_t *json, size_t len)
{
    (void)len;
    Json j{(const char *)json};
    if (!j.enter('{'))
        return false;
    std::vector<CatEntry> out;
    for (;;) {
        if (j.key("apps")) {
            if (!j.enter('['))
                return false;
            for (;;) {
                Json aj = j;
                if (aj.enter('{')) {
                    CatEntry ce;
                    bool havePkg = false, haveSha = false;
                    for (;;) {
                        if (aj.key("id"))
                            aj.str(ce.info.id, sizeof(ce.info.id));
                        else if (aj.key("name"))
                            aj.str(ce.info.name, sizeof(ce.info.name));
                        else if (aj.key("version"))
                            aj.str(ce.info.version, sizeof(ce.info.version));
                        else if (aj.key("tagline"))
                            aj.str(ce.info.tagline, sizeof(ce.info.tagline));
                        else if (aj.key("author"))
                            aj.str(ce.info.author, sizeof(ce.info.author));
                        else if (aj.key("package")) {
                            aj.str(ce.package, sizeof(ce.package));
                            havePkg = true;
                        } else if (aj.key("sha256")) {
                            aj.str(ce.sha256, sizeof(ce.sha256));
                            haveSha = true;
                        } else if (aj.key("size")) {
                            double v;
                            if (aj.num(v))
                                ce.info.size = (uint32_t)v;
                        } else if (aj.key("capabilities")) {
                            if (aj.enter('[')) {
                                char join[160] = {0};
                                for (;;) {
                                    char cap[24];
                                    if (aj.str(cap, sizeof(cap))) {
                                        if (join[0])
                                            strncat(join, ", ", sizeof(join) - strlen(join) - 1);
                                        strncat(join, cap, sizeof(join) - strlen(join) - 1);
                                    }
                                    if (!aj.next())
                                        break;
                                }
                                snprintf(ce.info.caps, sizeof(ce.info.caps), "%s", join);
                            }
                        } else if (aj.key("platforms")) {
                            if (aj.enter('[')) {
                                for (;;) {
                                    char pl[16];
                                    if (aj.str(pl, sizeof(pl)) && strcmp(pl, "deck") == 0)
                                        ce.deckOk = true;
                                    if (!aj.next())
                                        break;
                                }
                            }
                        } else if (aj.key("api")) {
                            if (aj.enter('{')) {
                                for (;;) {
                                    double v;
                                    if (aj.key("min")) {
                                        if (aj.num(v))
                                            ce.apiMin = (uint8_t)v;
                                    } else if (aj.key("max")) {
                                        if (aj.num(v))
                                            ce.apiMax = (uint8_t)v;
                                    } else {
                                        aj.skipWs();
                                        if (*aj.p == '"') {
                                            char t[8];
                                            aj.str(t, sizeof(t));
                                            aj.skipWs();
                                            if (*aj.p == ':') {
                                                aj.p++;
                                                aj.skipValue();
                                            }
                                        } else
                                            aj.skipValue();
                                    }
                                    if (!aj.next())
                                        break;
                                }
                            }
                        } else {
                            aj.skipWs();
                            if (*aj.p == '"') {
                                char t[8];
                                aj.str(t, sizeof(t));
                                aj.skipWs();
                                if (*aj.p == ':') {
                                    aj.p++;
                                    aj.skipValue();
                                }
                            } else
                                aj.skipValue();
                        }
                        if (!aj.next())
                            break;
                    }
                    j.p = aj.p;
                    ce.info.apiOk = ce.deckOk && ce.apiMin <= 1 && 1 <= ce.apiMax;
                    if (ce.info.id[0] && havePkg && haveSha)
                        out.push_back(ce);
                }
                if (!j.next())
                    break;
            }
        } else {
            j.skipWs();
            if (*j.p == '"') {
                char t[8];
                j.str(t, sizeof(t));
                j.skipWs();
                if (*j.p == ':') {
                    j.p++;
                    j.skipValue();
                }
            } else
                j.skipValue();
        }
        if (!j.next())
            break;
    }
    if (out.empty())
        return false;
    gCat = out;
    mergeCatalog();
    return true;
}
} // namespace

// ============================ HTTPS fetch ================================
#include "ExpansionsCA.h"
namespace {
void setStoreError(const char *fmt, ...)
{
    char buf[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    snprintf(gStoreStatus, sizeof(gStoreStatus), "%s", buf);
    gStoreState = Expansions::STORE_ERROR;
}

// GET https://CATALOG_HOST<path> into a fresh PSRAM buffer (caller frees).
// Full TLS verification against EXPANSIONS_CA_BUNDLE. Returns nullptr and
// fills err on failure; httpCode set whenever a response arrived.
uint8_t *httpsGet(const char *path, size_t &outLen, int &httpCode, char *err, size_t errCap)
{
    outLen = 0;
    httpCode = 0;
#if defined(EXPANSIONS_HAS_TLS)
    WiFiClientSecure client;
    client.setCACert(EXPANSIONS_CA_BUNDLE);
    client.setTimeout(20);
    if (!client.connect(CATALOG_HOST, 443)) {
        snprintf(err, errCap, "The TLS connection failed.");
        return nullptr;
    }
    client.printf("GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: Outpost/"
#ifdef OUTPOST_VERSION
                  OUTPOST_VERSION
#else
                  "dev"
#endif
                  "\r\nAccept: */*\r\nConnection: close\r\n\r\n",
                  path, CATALOG_HOST);
    // Read the whole response (headers + body); packages cap at 1 MB.
    const size_t CAP = 1536 * 1024;
    uint8_t *buf = (uint8_t *)psAlloc(CAP);
    if (!buf) {
        snprintf(err, errCap, "Out of memory.");
        client.stop();
        return nullptr;
    }
    size_t n = 0;
    uint32_t lastData = millis();
    while (millis() - lastData < 20000) {
        size_t avail = client.available();
        if (avail) {
            if (n + avail > CAP) {
                snprintf(err, errCap, "The response was too large.");
                psFree(buf);
                client.stop();
                return nullptr;
            }
            int r = client.read(buf + n, avail);
            if (r > 0) {
                n += (size_t)r;
                lastData = millis();
            }
        } else if (!client.connected()) {
            break;
        } else {
            delay(5);
        }
    }
    client.stop();
    if (n == 0) {
        snprintf(err, errCap, "No response from the server.");
        psFree(buf);
        return nullptr;
    }
    // Status line
    if (n < 12 || memcmp(buf, "HTTP/", 5) != 0) {
        snprintf(err, errCap, "The server sent a bad response.");
        psFree(buf);
        return nullptr;
    }
    httpCode = atoi((const char *)buf + 9);
    // Header/body split
    size_t hdrEnd = (size_t)-1;
    for (size_t i = 0; i + 3 < n; i++)
        if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' && buf[i + 3] == '\n') {
            hdrEnd = i + 4;
            break;
        }
    if (hdrEnd == (size_t)-1) {
        snprintf(err, errCap, "The server sent bad headers.");
        psFree(buf);
        return nullptr;
    }
    bool chunked = false;
    {
        // case-insensitive search for "chunked" within the header block
        for (size_t i = 0; i + 7 < hdrEnd; i++) {
            if (strncasecmp((const char *)buf + i, "chunked", 7) == 0) {
                chunked = true;
                break;
            }
        }
    }
    uint8_t *body = buf + hdrEnd;
    size_t bodyLen = n - hdrEnd;
    if (chunked) {
        // De-chunk in place.
        size_t rp = 0, wp = 0;
        bool ok = true;
        while (rp < bodyLen) {
            // chunk-size line
            size_t lineEnd = rp;
            while (lineEnd + 1 < bodyLen && !(body[lineEnd] == '\r' && body[lineEnd + 1] == '\n'))
                lineEnd++;
            if (lineEnd + 1 >= bodyLen) {
                ok = false;
                break;
            }
            char szbuf[12];
            size_t sl = lineEnd - rp;
            if (sl >= sizeof(szbuf)) {
                ok = false;
                break;
            }
            memcpy(szbuf, body + rp, sl);
            szbuf[sl] = 0;
            uint32_t csize = strtoul(szbuf, nullptr, 16);
            rp = lineEnd + 2;
            if (csize == 0)
                break;
            if (rp + csize > bodyLen) {
                ok = false;
                break;
            }
            memmove(body + wp, body + rp, csize);
            wp += csize;
            rp += csize + 2; // data + CRLF
        }
        if (!ok) {
            snprintf(err, errCap, "The server sent a bad chunked body.");
            psFree(buf);
            return nullptr;
        }
        bodyLen = wp;
    }
    // Compact: move body to the buffer start so the caller owns one block.
    memmove(buf, body, bodyLen);
    buf[bodyLen] = 0;
    outLen = bodyLen;
    return buf;
#else
    (void)path;
    snprintf(err, errCap, "No network on this target.");
    return nullptr;
#endif
}

// ------------------------- store worker tasks ---------------------------
void fetchTask(void *)
{
    char err[64] = {0};
    size_t len = 0;
    int code = 0;
    uint8_t *body = httpsGet(CATALOG_PATH, len, code, err, sizeof(err));
    if (body && code == 200) {
        mkdirs("/apps");
        if (writeFile("/apps/catalog.json", body, len) && parseCatalog(body, len)) {
            snprintf(gStoreStatus, sizeof(gStoreStatus), "The catalog is up to date.");
            gStoreState = Expansions::STORE_READY;
        } else {
            setStoreError("Catalog download was garbled — try again");
        }
    } else {
        if (!gCat.empty()) {
            snprintf(gStoreStatus, sizeof(gStoreStatus), "Refresh failed (%s) — showing the last catalog.",
                     body ? "HTTP error" : err);
            gStoreState = Expansions::STORE_READY;
        } else {
            setStoreError("Couldn't reach the catalog (%s)", body ? "HTTP error" : err);
        }
    }
    if (body)
        psFree(body);
#if defined(ARCH_ESP32)
    vTaskDelete(nullptr);
#endif
}

char gInstallId[33] = {0};
void installTask(void *)
{
    char id[33];
    snprintf(id, sizeof(id), "%s", gInstallId);
    CatEntry *ce = findCatalog(id);
    if (!ce) {
        setStoreError("That app is no longer in the catalog");
#if defined(ARCH_ESP32)
        vTaskDelete(nullptr);
#endif
        return;
    }
    char path[96];
    snprintf(path, sizeof(path), "/apps/%s", ce->package);
    char err[64] = {0};
    size_t len = 0;
    int code = 0;
    uint8_t *pkg = httpsGet(path, len, code, err, sizeof(err));
    if (!pkg || code != 200) {
        setStoreError("Download failed (%s)", pkg ? "HTTP error" : err);
        if (pkg)
            psFree(pkg);
#if defined(ARCH_ESP32)
        vTaskDelete(nullptr);
#endif
        return;
    }
    // Integrity gate (APPS.md 3.3/10.1): size + sha256 before extraction.
    if (len != ce->info.size) {
        setStoreError("Download size mismatch — nothing installed");
        psFree(pkg);
#if defined(ARCH_ESP32)
        vTaskDelete(nullptr);
#endif
        return;
    }
    char hex[65];
    sha256Hex(pkg, len, hex);
    if (strcmp(hex, ce->sha256) != 0) {
        setStoreError("Download failed its integrity check — nothing installed");
        psFree(pkg);
#if defined(ARCH_ESP32)
        vTaskDelete(nullptr);
#endif
        return;
    }
    // Unzip into a staging folder, then swap into place.
    ZipEntry entries[32];
    int ne = zipList(pkg, len, entries, 32);
    bool ok = ne > 0;
    bool haveManifest = false, haveEntry = false;
    char entryName[32] = "main.lua";
    if (ok) {
        for (int i = 0; i < ne && ok; i++) {
            const char *nm = entries[i].name;
            size_t nl = strlen(nm);
            if (nl && nm[nl - 1] == '/')
                continue; // directory entry
            if (!zipNameSafe(nm))
                ok = false;
            if (strcmp(nm, "manifest.json") == 0)
                haveManifest = true;
        }
    }
    // The manifest inside must name this app and its entry point.
    if (ok && haveManifest) {
        for (int i = 0; i < ne; i++) {
            if (strcmp(entries[i].name, "manifest.json") != 0)
                continue;
            size_t ml = 0;
            uint8_t *mj = zipExtract(pkg, len, entries[i], ml);
            if (!mj) {
                ok = false;
                break;
            }
            Expansions::AppInfo ai;
            uint8_t mn, mx;
            if (!parseManifest((const char *)mj, ai, mn, mx) || strcmp(ai.id, id) != 0)
                ok = false;
            // entry point: "entry":"X" (default main.lua), package root only
            const char *ep = strstr((const char *)mj, "\"entry\"");
            if (ep) {
                const char *q1 = strchr(ep + 7, '"');
                const char *q2 = q1 ? strchr(q1 + 1, '"') : nullptr;
                if (q1 && q2 && (size_t)(q2 - q1 - 1) < sizeof(entryName)) {
                    memcpy(entryName, q1 + 1, q2 - q1 - 1);
                    entryName[q2 - q1 - 1] = 0;
                }
            }
            psFree(mj);
            break;
        }
    }
    if (ok) {
        for (int i = 0; i < ne; i++)
            if (strcmp(entries[i].name, entryName) == 0)
                haveEntry = true;
        ok = haveEntry;
    }
    if (!ok) {
        setStoreError("That package is malformed — nothing installed");
        psFree(pkg);
#if defined(ARCH_ESP32)
        vTaskDelete(nullptr);
#endif
        return;
    }
    const char *STG = "/apps/.staging";
    rmrf(STG);
    mkdirs(STG);
    bool wrote = true;
    for (int i = 0; i < ne && wrote; i++) {
        const char *nm = entries[i].name;
        size_t nl = strlen(nm);
        if (nl && nm[nl - 1] == '/')
            continue;
        size_t fl = 0;
        uint8_t *data = zipExtract(pkg, len, entries[i], fl);
        if (!data) {
            wrote = false;
            break;
        }
        char dest[192];
        snprintf(dest, sizeof(dest), "%s/%s", STG, nm);
        // create parent dirs for assets/ entries
        char dirpart[192];
        snprintf(dirpart, sizeof(dirpart), "%s", dest);
        char *slash = strrchr(dirpart, '/');
        if (slash) {
            *slash = 0;
            mkdirs(dirpart);
        }
        wrote = writeFile(dest, data, fl);
        psFree(data);
    }
    psFree(pkg);
    if (!wrote) {
        rmrf(STG);
        setStoreError("Couldn't write to the SD card — nothing installed");
#if defined(ARCH_ESP32)
        vTaskDelete(nullptr);
#endif
        return;
    }
    char target[96];
    snprintf(target, sizeof(target), "/apps/%s", id);
    rmrf(target);
#if defined(HAS_SDCARD)
    if (!SD.rename(STG, target)) {
        // Filesystem refused the dir rename: recreate from staging by copy.
        mkdirs(target);
        File d = SD.open(STG);
        bool copied = true;
        if (d) {
            for (;;) {
                File e = d.openNextFile();
                if (!e)
                    break;
                char src[192], dst[192];
                snprintf(src, sizeof(src), "%s", e.name());
                const char *base = strrchr(src, '/');
                base = base ? base + 1 : src;
                snprintf(dst, sizeof(dst), "%s/%s", target, base);
                bool isDir = e.isDirectory();
                e.close();
                if (isDir)
                    continue; // launch packages are flat (validator: Lua at root)
                uint8_t *fb = nullptr;
                size_t fl2 = 0;
                if (!readFile(src, fb, fl2) || !writeFile(dst, fb, fl2))
                    copied = false;
                if (fb)
                    psFree(fb);
                if (!copied)
                    break;
            }
            d.close();
        }
        rmrf(STG);
        if (!copied) {
            setStoreError("Install failed while copying — check the card");
#if defined(ARCH_ESP32)
            vTaskDelete(nullptr);
#endif
            return;
        }
    }
#endif
    // Preserve enable state across an update; new installs start enabled;
    // a new version clears the crash counter (it is a different build).
    bool wasEnabled = true;
    if (auto *old = findInstalled(id))
        wasEnabled = old->enabled;
    scanInstalled();
    if (auto *in = findInstalled(id)) {
        in->enabled = wasEnabled;
        in->crashes = 0;
    }
    fsSaveReg();
    mergeCatalog();
    snprintf(gStoreStatus, sizeof(gStoreStatus), "Installed %s %s.", ce->info.name, ce->info.version);
    gStoreState = Expansions::STORE_READY;
    XLOG("installed %s %s\n", id, ce->info.version);
#if defined(ARCH_ESP32)
    vTaskDelete(nullptr);
#endif
}
} // namespace

// ============================ public store API ===========================
namespace Expansions {
void registerModule()
{
    new XAppsModule();
}

void init()
{
    if (gInited)
        return;
    gInited = true;
#if defined(ARCH_ESP32)
    if (!gEvents)
        gEvents = xQueueCreate(32, sizeof(XEvent));
    if (!gFeedLock)
        gFeedLock = xSemaphoreCreateMutex();
#endif
    fsLoadState();
    scanInstalled();
    // Offline browse: seed the store from the cached catalog on the card.
    uint8_t *cj = nullptr;
    size_t cl = 0;
    if (readFile("/apps/catalog.json", cj, cl)) {
        if (parseCatalog(cj, cl)) {
            snprintf(gStoreStatus, sizeof(gStoreStatus), "Showing the last catalog — open Store to refresh.");
            gStoreState = STORE_READY;
        }
        psFree(cj);
    }
}

bool sdPresent() { return sdReady(); }

bool wifiUp()
{
#if defined(ARCH_ESP32)
    return WiFi.status() == WL_CONNECTED;
#else
    return false;
#endif
}

StoreState storeState() { return gStoreState; }
const char *storeStatus() { return gStoreStatus; }

void storeRefresh()
{
    if (gStoreState == STORE_FETCHING || gStoreState == STORE_INSTALLING)
        return;
    if (!sdReady()) {
        setStoreError("No SD card — apps live on the card");
        return;
    }
    if (!wifiUp()) {
        setStoreError("Store needs Wi-Fi — turn it on in SETUP → Connectivity");
        return;
    }
    snprintf(gStoreStatus, sizeof(gStoreStatus), "Fetching the catalog…");
    gStoreState = STORE_FETCHING;
#if defined(ARCH_ESP32)
    xTaskCreate(fetchTask, "xappsFetch", 8192, nullptr, 1, nullptr);
#endif
}

void storeInstall(const char *id)
{
    if (gStoreState == STORE_FETCHING || gStoreState == STORE_INSTALLING)
        return;
    CatEntry *ce = findCatalog(id);
    if (!ce)
        return;
    if (!ce->deckOk) {
        setStoreError("That app isn't made for the deck");
        return;
    }
    if (ce->apiMin > 1) {
        setStoreError("Needs a newer Outpost — update the firmware first");
        return;
    }
    if (ce->apiMax < 1) {
        setStoreError("That app targets an older Outpost");
        return;
    }
    if (!sdReady()) {
        setStoreError("No SD card — apps live on the card");
        return;
    }
    if (!wifiUp()) {
        setStoreError("Store needs Wi-Fi — turn it on in SETUP → Connectivity");
        return;
    }
    snprintf(gInstallId, sizeof(gInstallId), "%s", id);
    snprintf(gStoreStatus, sizeof(gStoreStatus), "Downloading %s…", ce->info.name);
    gStoreState = STORE_INSTALLING;
#if defined(ARCH_ESP32)
    xTaskCreate(installTask, "xappsInst", 10240, nullptr, 1, nullptr);
#endif
}

int catalogCount() { return (int)gCat.size(); }
const AppInfo *catalogApp(int i)
{
    return (i >= 0 && i < (int)gCat.size()) ? &gCat[i].info : nullptr;
}
int installedCount() { return (int)gInst.size(); }
const AppInfo *installedApp(int i)
{
    return (i >= 0 && i < (int)gInst.size()) ? &gInst[i] : nullptr;
}

void removeApp(const char *id)
{
    if (appRunning() && strcmp(runningAppId(), id) == 0) {
        setStoreError("Close the app before removing it");
        return;
    }
    char path[96];
    snprintf(path, sizeof(path), "/apps/%s", id);
    rmrf(path);
    scanInstalled();
    fsSaveReg();
    mergeCatalog();
    snprintf(gStoreStatus, sizeof(gStoreStatus), "Removed %s.", id);
    if (gStoreState == STORE_ERROR)
        gStoreState = gCat.empty() ? STORE_IDLE : STORE_READY;
    XLOG("removed %s\n", id);
}

void setEnabled(const char *id, bool en)
{
    if (auto *in = findInstalled(id)) {
        in->enabled = en;
        if (en)
            in->crashes = 0; // re-enable = fresh start (APPS.md 5.2)
        fsSaveReg();
        mergeCatalog();
    }
}

int updateCount()
{
    int n = 0;
    for (auto &c : gCat)
        if (c.info.updateAvail)
            n++;
    return n;
}

bool signalWidgetOn() { return gSigWidget; }
void setSignalWidgetOn(bool on)
{
    // RAM only (0.9.18): the SETUP toggle runs on the LVGL task, and no
    // flash write belongs there anymore — the OverlandModule cfg queue
    // calls persistSignalWidgetOn() from its drain to land the value.
    gSigWidget = on;
}
void persistSignalWidgetOn()
{
    // 0.9.28: FS store like the registry (was raw NVS — see fsSaveReg).
    OutpostPrefs p;
    if (p.begin("xapps", false)) {
        p.putBool("sigw", gSigWidget);
        p.end();
    }
}
const char *signalWidgetApp()
{
    for (auto &a : gInst)
        if (a.enabled && strcmp(a.widgetKind, "signal") == 0)
            return a.id;
    return nullptr;
}
} // namespace Expansions

// ============================ Lua engine =================================
#include "input/InputBroker.h"
#include "Observer.h"
#include <map>
#include <string>

namespace {
struct LuaMem {
    size_t used = 0;
    size_t cap = 512 * 1024; // APPS.md 5.2 per-app ceiling
};
void *luaAlloc(void *ud, void *ptr, size_t osize, size_t nsize)
{
    LuaMem *m = (LuaMem *)ud;
    if (nsize == 0) {
        if (ptr) {
            m->used -= osize;
#if defined(ARCH_ESP32)
            heap_caps_free(ptr);
#else
            free(ptr);
#endif
        }
        return nullptr;
    }
    if (!ptr) {
        if (m->used + nsize > m->cap)
            return nullptr;
        void *p = psAlloc(nsize);
        if (p)
            m->used += nsize;
        return p;
    }
    if (m->used - osize + nsize > m->cap)
        return nullptr;
#if defined(ARCH_ESP32)
    void *p = heap_caps_realloc(ptr, nsize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p)
        p = heap_caps_realloc(ptr, nsize, MALLOC_CAP_8BIT);
#else
    void *p = realloc(ptr, nsize);
#endif
    if (p)
        m->used = m->used - osize + nsize;
    return p;
}

// ---- frames ----
Expansions::Frame *gFramePool[2] = {nullptr, nullptr};
int gFramePub = 0; // index of the published frame
#if defined(ARCH_ESP32)
SemaphoreHandle_t gFrameLock = nullptr;
#endif
bool gFrameDirty = false;
uint32_t gFrameGenCtr = 0;

Expansions::Frame &buildFrame() { return *gFramePool[1 - gFramePub]; }
void resetFrame(Expansions::Frame &f)
{
    uint32_t gen = f.gen;
    f = Expansions::Frame();
    f.gen = gen;
}
void publishFrame()
{
    if (!gFrameDirty || !gFramePool[0])
        return;
#if defined(ARCH_ESP32)
    if (gFrameLock)
        xSemaphoreTake(gFrameLock, portMAX_DELAY);
#endif
    gFramePub = 1 - gFramePub;
    gFramePool[gFramePub]->gen = ++gFrameGenCtr;
    resetFrame(*gFramePool[1 - gFramePub]);
    gFrameDirty = false;
#if defined(ARCH_ESP32)
    if (gFrameLock)
        xSemaphoreGive(gFrameLock);
#endif
}

// ---- callback registry (per launch; ids monotonic, purged on redraw) ----
struct CbEntry {
    int id;
    int ref;
};
std::vector<CbEntry> gCbs;
int gNextCb = 1;
int registerCb(lua_State *L, int idx)
{
    lua_pushvalue(L, idx);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    int id = gNextCb++;
    gCbs.push_back({id, ref});
    return id;
}
int findCbRef(int id)
{
    for (auto &e : gCbs)
        if (e.id == id)
            return e.ref;
    return LUA_NOREF;
}
void purgeCbs(lua_State *L)
{
    if (!L)
        return;
    for (auto &e : gCbs)
        luaL_unref(L, LUA_REGISTRYINDEX, e.ref);
    gCbs.clear();
}

// ---- engine state ----
struct XTimer {
    int id = 0;
    int ref = LUA_NOREF;
    uint32_t interval = 0, nextDue = 0;
    bool repeat = false, active = false;
};
struct Engine {
    lua_State *L = nullptr;
    LuaMem mem;
    char appId[33] = {0};
    char appName[40] = {0};
    bool running = false;
    int cbSample = LUA_NOREF, cbPacket = LUA_NOREF, cbChat = LUA_NOREF;
    int cbKey = LUA_NOREF, cbTap = LUA_NOREF, cbBall = LUA_NOREF;
    int cbPos = LUA_NOREF;
    XTimer timers[16];
    int nextTimerId = 1;
    bool pingPending = false;
    uint32_t pingTarget = 0, pingSentMs = 0;
    int pingRef = LUA_NOREF;
    uint32_t chatTokens = 3, chatRefillMs = 0;
    double lastLat = 0, lastLon = 0;
    bool lastPosValid = false;
    uint32_t lastPosCheckMs = 0, lastIdleMs = 0;
    std::map<std::string, std::string> store;
    bool storeDirty = false;
    std::vector<std::string> pkgFiles; // *.lua basenames in the app folder
};
Engine gEng;
volatile bool gStopReq = false;
char gLastError[128] = "";
#if defined(ARCH_ESP32)
TaskHandle_t gEngTask = nullptr;
#endif

uint32_t nowMs() { return (uint32_t)millis(); }

// ---- slice watchdog (APPS.md 5.2: hook budget + wall-clock kill) ----
uint32_t gDispatchStartMs = 0;
void sliceHook(lua_State *L, lua_Debug *)
{
    if (nowMs() - gDispatchStartMs > 240)
        luaL_error(L, "app exceeded its time slice");
}

// ---- crash accounting ----
void recordCrash(const char *what)
{
    snprintf(gLastError, sizeof(gLastError), "%s", what);
    if (auto *in = findInstalled(gEng.appId)) {
        in->crashes++;
        if (in->crashes >= 3) {
            in->enabled = false;
            snprintf(gLastError, sizeof(gLastError),
                     "%s crashed 3 times — disabled; tap to re-enable", in->name);
        }
        fsSaveReg();
        mergeCatalog();
    }
    XLOG("app %s crashed: %s\n", gEng.appId, what);
}

// Protected call with the slice clock armed; any Lua error is a crash.
bool protectedCall(lua_State *L, int nargs)
{
    gDispatchStartMs = nowMs();
    int rc = lua_pcall(L, nargs, 0, 0);
    if (rc != LUA_OK) {
        const char *msg = lua_tostring(L, -1);
        char buf[128];
        snprintf(buf, sizeof(buf), "%.100s", msg ? msg : "unknown error");
        lua_pop(L, 1);
        recordCrash(buf);
        gStopReq = true;
        return false;
    }
    return true;
}
bool callRef(lua_State *L, int ref, int nargs)
{
    if (ref == LUA_NOREF || ref == LUA_REFNIL)
        return true;
    lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
    if (!lua_isfunction(L, -1)) {
        lua_pop(L, 1 + nargs);
        return true;
    }
    // move the function below the args the caller already pushed
    lua_insert(L, -1 - nargs);
    return protectedCall(L, nargs);
}

// ---- store.* persistence: /apps/<id>/data/store.dat ----
// File lines: esc(key) TAB typed-value. Typed value: s<raw> / i<dec> /
// f<%.17g> / b<0|1> / T<sub-entries>. Sub-entries: esc(subkey) US enc RS.
std::string escStr(const char *s, size_t n)
{
    std::string out;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '%' || c == '\t' || c == '\n' || c == '\r' || c == 0x01 || c == 0x02) {
            char b[4];
            snprintf(b, sizeof(b), "%%%02X", c);
            out += b;
        } else
            out += (char)c;
    }
    return out;
}
std::string unescStr(const char *s, size_t n)
{
    std::string out;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '%' && i + 2 < n) {
            auto hv = [](char c) -> int {
                if (c >= '0' && c <= '9')
                    return c - '0';
                if (c >= 'A' && c <= 'F')
                    return c - 'A' + 10;
                if (c >= 'a' && c <= 'f')
                    return c - 'a' + 10;
                return -1;
            };
            int hi = hv(s[i + 1]), lo = hv(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out += (char)(hi * 16 + lo);
                i += 2;
                continue;
            }
        }
        out += s[i];
    }
    return out;
}
bool encodeValue(lua_State *L, int idx, std::string &out)
{
    int t = lua_type(L, idx);
    if (t == LUA_TSTRING) {
        size_t n;
        const char *s = lua_tolstring(L, idx, &n);
        out = "s";
        out += escStr(s, n);
        return true;
    }
    if (t == LUA_TNUMBER) {
        char b[32];
        if (lua_isinteger(L, idx)) {
            snprintf(b, sizeof(b), "i%lld", (long long)lua_tointeger(L, idx));
        } else {
            snprintf(b, sizeof(b), "f%.17g", lua_tonumber(L, idx));
        }
        out = b;
        return true;
    }
    if (t == LUA_TBOOLEAN) {
        out = lua_toboolean(L, idx) ? "b1" : "b0";
        return true;
    }
    if (t == LUA_TTABLE) {
        // flat tables with string keys only (APPS.md Part 6 store rule)
        out = "T";
        bool first = true;
        lua_pushnil(L);
        while (lua_next(L, idx < 0 ? idx - 1 : idx)) {
            if (lua_type(L, -2) != LUA_TSTRING) {
                lua_pop(L, 2);
                return false;
            }
            std::string sub;
            if (!encodeValue(L, -1, sub) || sub[0] == 'T') {
                lua_pop(L, 2);
                return false;
            }
            size_t kn;
            const char *ks = lua_tolstring(L, -2, &kn);
            if (!first)
                out += '\x02';
            first = false;
            out += escStr(ks, kn);
            out += '\x01';
            out += sub;
            lua_pop(L, 1);
        }
        return true;
    }
    return false;
}
void decodeValue(lua_State *L, const std::string &enc)
{
    if (enc.empty()) {
        lua_pushnil(L);
        return;
    }
    char kind = enc[0];
    const char *body = enc.c_str() + 1;
    if (kind == 's') {
        std::string s = unescStr(body, strlen(body));
        lua_pushlstring(L, s.c_str(), s.size());
    } else if (kind == 'i') {
        lua_pushinteger(L, strtoll(body, nullptr, 10));
    } else if (kind == 'f') {
        lua_pushnumber(L, strtod(body, nullptr));
    } else if (kind == 'b') {
        lua_pushboolean(L, body[0] == '1');
    } else if (kind == 'T') {
        lua_newtable(L);
        std::string all(body);
        size_t pos = 0;
        while (pos < all.size()) {
            size_t rs = all.find('\x02', pos);
            std::string ent = all.substr(pos, rs == std::string::npos ? rs : rs - pos);
            size_t us = ent.find('\x01');
            if (us != std::string::npos) {
                std::string k = unescStr(ent.c_str(), us);
                lua_pushlstring(L, k.c_str(), k.size());
                decodeValue(L, ent.substr(us + 1));
                lua_settable(L, -3);
            }
            if (rs == std::string::npos)
                break;
            pos = rs + 1;
        }
    } else
        lua_pushnil(L);
}
void storeSave()
{
#if defined(HAS_SDCARD)
    if (!gEng.storeDirty)
        return;
    gEng.storeDirty = false;
    std::string all;
    for (auto &kv : gEng.store) {
        all += escStr(kv.first.c_str(), kv.first.size());
        all += '\t';
        all += kv.second;
        all += '\n';
    }
    char dir[96], path[112];
    snprintf(dir, sizeof(dir), "/apps/%s/data", gEng.appId);
    mkdirs(dir);
    snprintf(path, sizeof(path), "%s/store.dat", dir);
    writeFile(path, (const uint8_t *)all.data(), all.size());
#endif
}
void storeLoad()
{
    gEng.store.clear();
    gEng.storeDirty = false;
    char path[112];
    snprintf(path, sizeof(path), "/apps/%s/data/store.dat", gEng.appId);
    uint8_t *data = nullptr;
    size_t len = 0;
    if (!readFile(path, data, len))
        return;
    std::string all((const char *)data, len);
    psFree(data);
    size_t pos = 0;
    while (pos < all.size()) {
        size_t nl = all.find('\n', pos);
        std::string line = all.substr(pos, nl == std::string::npos ? nl : nl - pos);
        size_t tab = line.find('\t');
        if (tab != std::string::npos) {
            std::string key = unescStr(line.c_str(), tab);
            gEng.store[key] = line.substr(tab + 1);
        }
        if (nl == std::string::npos)
            break;
        pos = nl + 1;
    }
}
size_t storeBytes()
{
    size_t n = 0;
    for (auto &kv : gEng.store)
        n += kv.first.size() + kv.second.size() + 2;
    return n;
}
} // namespace

// ============================ Lua bindings ===============================
namespace {
uint32_t parseColor(lua_State *L, int idx, uint32_t dflt)
{
    if (!lua_isstring(L, idx))
        return dflt;
    const char *s = lua_tostring(L, idx);
    if (!s)
        return dflt;
    if (s[0] == '#')
        return Expansions::COL_LITERAL | (strtoul(s + 1, nullptr, 16) & 0xFFFFFFu);
    if (strcmp(s, "amber") == 0)
        return Expansions::COL_PAL_AMBER;
    if (strcmp(s, "green") == 0)
        return Expansions::COL_PAL_GREEN;
    if (strcmp(s, "red") == 0)
        return Expansions::COL_PAL_RED;
    if (strcmp(s, "dim") == 0)
        return Expansions::COL_PAL_DIM;
    if (strcmp(s, "panel") == 0)
        return Expansions::COL_PAL_PANEL;
    return Expansions::COL_PAL_TEXT;
}
bool optColor(lua_State *L, int tbl, const char *field, uint32_t &out)
{
    if (!lua_istable(L, tbl))
        return false;
    lua_getfield(L, tbl, field);
    bool has = lua_isstring(L, -1);
    if (has)
        out = parseColor(L, -1, Expansions::COL_PAL_TEXT);
    lua_pop(L, 1);
    return has;
}
Expansions::Cmd *newCmd(Expansions::CmdType t)
{
    Expansions::Frame &f = buildFrame();
    if (f.count >= 56)
        return nullptr;
    Expansions::Cmd *c = &f.cmds[f.count++];
    *c = Expansions::Cmd();
    c->type = t;
    gFrameDirty = true;
    return c;
}
void setCmdText(Expansions::Cmd *c, const char *s)
{
    snprintf(c->text, sizeof(c->text), "%s", s ? s : "");
}

// ---- ui.* ----
int l_uiSize(lua_State *L)
{
    lua_pushinteger(L, 320);
    lua_pushinteger(L, 240);
    return 2;
}
int l_uiClear(lua_State *L)
{
    Expansions::Frame &f = buildFrame();
    resetFrame(f);
    purgeCbs(L); // a redraw retires the previous frame's controls
    f.hasBg = true;
    f.bg = parseColor(L, 1, Expansions::COL_PAL_BG);
    gFrameDirty = true;
    return 0;
}
int l_uiTitle(lua_State *L)
{
    snprintf(buildFrame().title, sizeof(buildFrame().title), "%s", luaL_checkstring(L, 1));
    gFrameDirty = true;
    return 0;
}
int l_uiStatus(lua_State *L)
{
    snprintf(buildFrame().status, sizeof(buildFrame().status), "%s", luaL_checkstring(L, 1));
    gFrameDirty = true;
    return 0;
}
int l_uiToast(lua_State *L)
{
    snprintf(buildFrame().toast, sizeof(buildFrame().toast), "%s", luaL_checkstring(L, 1));
    gFrameDirty = true;
    return 0;
}
int l_uiText(lua_State *L)
{
    Expansions::Cmd *c = newCmd(Expansions::C_TEXT);
    if (!c)
        return 0;
    c->x = (int)luaL_checknumber(L, 1);
    c->y = (int)luaL_checknumber(L, 2);
    setCmdText(c, luaL_checkstring(L, 3));
    c->color = Expansions::COL_PAL_TEXT;
    if (lua_istable(L, 4)) {
        uint32_t col;
        if (optColor(L, 4, "color", col))
            c->color = col;
        lua_getfield(L, 4, "size");
        if (lua_isnumber(L, -1))
            c->fontSize = (int)lua_tonumber(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, 4, "align");
        if (lua_isstring(L, -1)) {
            const char *a = lua_tostring(L, -1);
            c->align = strcmp(a, "center") == 0 ? 1 : strcmp(a, "right") == 0 ? 2 : 0;
        }
        lua_pop(L, 1);
    }
    return 0;
}
int l_uiRect(lua_State *L)
{
    Expansions::Cmd *c = newCmd(Expansions::C_RECT);
    if (!c)
        return 0;
    c->x = (int)luaL_checknumber(L, 1);
    c->y = (int)luaL_checknumber(L, 2);
    c->w = (int)luaL_checknumber(L, 3);
    c->h = (int)luaL_checknumber(L, 4);
    uint32_t col;
    if (optColor(L, 5, "fill", col)) {
        c->fill = col;
        c->hasFill = true;
    }
    if (optColor(L, 5, "stroke", col))
        c->color = col;
    return 0;
}
int l_uiLine(lua_State *L)
{
    Expansions::Cmd *c = newCmd(Expansions::C_LINE);
    if (!c)
        return 0;
    c->x = (int)luaL_checknumber(L, 1);
    c->y = (int)luaL_checknumber(L, 2);
    c->w = (int)luaL_checknumber(L, 3); // x2
    c->h = (int)luaL_checknumber(L, 4); // y2
    if (lua_istable(L, 5)) {
        uint32_t col;
        if (optColor(L, 5, "color", col))
            c->color = col;
        lua_getfield(L, 5, "width");
        if (lua_isnumber(L, -1))
            c->fontSize = (int)lua_tonumber(L, -1); // reuse: line width
        lua_pop(L, 1);
    }
    return 0;
}
int l_uiCircle(lua_State *L)
{
    Expansions::Cmd *c = newCmd(Expansions::C_CIRCLE);
    if (!c)
        return 0;
    c->x = (int)luaL_checknumber(L, 1);
    c->y = (int)luaL_checknumber(L, 2);
    c->w = (int)luaL_checknumber(L, 3); // radius
    uint32_t col;
    if (optColor(L, 4, "fill", col)) {
        c->fill = col;
        c->hasFill = true;
    }
    if (optColor(L, 4, "stroke", col))
        c->color = col;
    return 0;
}
int l_uiChart(lua_State *L)
{
    Expansions::Cmd *c = newCmd(Expansions::C_CHART);
    if (!c)
        return 0;
    Expansions::Frame &f = buildFrame();
    luaL_checktype(L, 1, LUA_TTABLE);
    for (int s = 0; s < 2; s++) {
        float *dst = s == 0 ? f.chartA : f.chartB;
        uint8_t &cnt = s == 0 ? c->chartN : c->chartN2;
        cnt = 0;
        lua_rawgeti(L, 1, s + 1);
        if (lua_istable(L, -1)) {
            int n = (int)luaL_len(L, -1);
            int stride = n > 96 ? (n + 95) / 96 : 1;
            for (int i = 1; i <= n && cnt < 96; i += stride) {
                lua_rawgeti(L, -1, i);
                dst[cnt++] = (float)lua_tonumber(L, -1);
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
    }
    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "min");
        if (lua_isnumber(L, -1))
            c->chartMin = (float)lua_tonumber(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, 2, "max");
        if (lua_isnumber(L, -1))
            c->chartMax = (float)lua_tonumber(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, 2, "fill");
        c->chartFill = lua_toboolean(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, 2, "dashed2");
        c->chartDashed2 = lua_toboolean(L, -1);
        lua_pop(L, 1);
    }
    return 0;
}
int l_uiList(lua_State *L)
{
    Expansions::Cmd *c = newCmd(Expansions::C_LIST);
    if (!c)
        return 0;
    Expansions::Frame &f = buildFrame();
    luaL_checktype(L, 1, LUA_TTABLE);
    c->itemOff = f.listPoolN;
    int n = (int)luaL_len(L, 1);
    for (int i = 1; i <= n && f.listPoolN < 48; i++) {
        lua_rawgeti(L, 1, i);
        const char *s = lua_tostring(L, -1);
        snprintf(f.listPool[f.listPoolN], sizeof(f.listPool[0]), "%s", s ? s : "");
        f.listPoolN++;
        c->itemCount++;
        lua_pop(L, 1);
    }
    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "on_select");
        if (lua_isfunction(L, -1))
            c->cb = registerCb(L, -1);
        lua_pop(L, 1);
    }
    return 0;
}
int l_uiButton(lua_State *L)
{
    Expansions::Cmd *c = newCmd(Expansions::C_BUTTON);
    if (!c)
        return 0;
    setCmdText(c, luaL_checkstring(L, 1));
    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "on_tap");
        if (lua_isfunction(L, -1))
            c->cb = registerCb(L, -1);
        lua_pop(L, 1);
    }
    return 0;
}
int l_uiField(lua_State *L)
{
    Expansions::Cmd *c = newCmd(Expansions::C_FIELD);
    if (!c)
        return 0;
    setCmdText(c, luaL_checkstring(L, 1));
    snprintf(c->text2, sizeof(c->text2), "%s", luaL_optstring(L, 2, ""));
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "on_submit");
        if (lua_isfunction(L, -1))
            c->cb = registerCb(L, -1);
        lua_pop(L, 1);
    }
    return 0;
}
int setCbSlot(lua_State *L, int &slot)
{
    luaL_checktype(L, 1, LUA_TFUNCTION);
    if (slot != LUA_NOREF && slot != LUA_REFNIL)
        luaL_unref(L, LUA_REGISTRYINDEX, slot);
    lua_pushvalue(L, 1);
    slot = luaL_ref(L, LUA_REGISTRYINDEX);
    return 0;
}
int l_uiOnKey(lua_State *L) { return setCbSlot(L, gEng.cbKey); }
int l_uiOnTap(lua_State *L) { return setCbSlot(L, gEng.cbTap); }
int l_uiOnBall(lua_State *L) { return setCbSlot(L, gEng.cbBall); }
int l_uiExit(lua_State *)
{
    gStopReq = true;
    return 0;
}

// ---- mesh.* ----
int l_meshMe(lua_State *L)
{
    lua_pushinteger(L, (lua_Integer)(nodeDB ? nodeDB->getNodeNum() : 0));
    return 1;
}
int l_meshRooms(lua_State *L)
{
    lua_newtable(L);
    int out = 0;
    for (int i = 0; i < 8; i++) {
        const auto &ch = channels.getByIndex(i);
        if (i > 0 && ch.role == meshtastic_Channel_Role_DISABLED)
            continue;
        lua_newtable(L);
        lua_pushinteger(L, i);
        lua_setfield(L, -2, "index");
        char nm[24];
        if (ch.settings.name[0])
            snprintf(nm, sizeof(nm), "%s", ch.settings.name);
        else
            snprintf(nm, sizeof(nm), i == 0 ? "Public Mesh" : "ch %d", i);
        lua_pushstring(L, nm);
        lua_setfield(L, -2, "name");
        lua_pushboolean(L, ch.settings.psk.size > 16);
        lua_setfield(L, -2, "private");
        lua_rawseti(L, -2, ++out);
    }
    return 1;
}
int l_meshSendChat(lua_State *L)
{
    lua_Integer target = luaL_checkinteger(L, 1);
    const char *text = luaL_checkstring(L, 2);
    uint32_t now = nowMs();
    uint32_t refill = (now - gEng.chatRefillMs) / 5000;
    if (refill) {
        gEng.chatTokens = std::min<uint32_t>(3, gEng.chatTokens + refill);
        gEng.chatRefillMs += refill * 5000;
    }
    if (gEng.chatTokens == 0) {
        lua_pushnil(L);
        lua_pushstring(L, "rate"); // host cap: burst 3, then 1 per 5 s
        return 2;
    }
    auto *m = OverlandModule::instance;
    bool ok = false;
    if (m) {
        if (target >= 0 && target <= 7)
            ok = m->sendChatMessage(text, (uint8_t)target);
        else
            ok = m->sendDirectMessage(text, (uint32_t)target);
    }
    if (!ok) {
        lua_pushnil(L);
        lua_pushstring(L, "send");
        return 2;
    }
    gEng.chatTokens--;
    lua_pushboolean(L, 1);
    return 1;
}
int l_meshOnChat(lua_State *L) { return setCbSlot(L, gEng.cbChat); }
int finishPing(lua_State *L, bool got, uint32_t rttMs); // fwd (engine section)
int l_meshPing(lua_State *L)
{
    lua_Integer target = luaL_checkinteger(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    if (gEng.pingPending) {
        // Exactly-once per probe (APPS-P0 item 6): a second probe while
        // one is outstanding completes immediately with no result.
        lua_pushvalue(L, 2);
        lua_newtable(L);
        protectedCall(L, 1);
        return 0;
    }
    lua_pushvalue(L, 2);
    gEng.pingRef = luaL_ref(L, LUA_REGISTRYINDEX);
    gEng.pingTarget = (uint32_t)target;
    gEng.pingSentMs = nowMs();
    gEng.pingPending = true;
    auto *m = OverlandModule::instance;
    if (!m || !m->requestPosition((uint32_t)target))
        finishPing(L, false, 0);
    return 0;
}

// ---- rf.* ----
int l_rfOnSample(lua_State *L) { return setCbSlot(L, gEng.cbSample); }
int l_rfOnPacket(lua_State *L) { return setCbSlot(L, gEng.cbPacket); }
int l_rfStats(lua_State *L)
{
    lua_newtable(L);
    lua_pushinteger(L, (lua_Integer)gRxPackets);
    lua_setfield(L, -2, "rx_packets");
    lua_pushinteger(L, (lua_Integer)gTxPackets);
    lua_setfield(L, -2, "tx_packets");
    lua_pushinteger(L, (lua_Integer)gTxAirMs);
    lua_setfield(L, -2, "tx_airtime_ms");
    if (airTime) {
        lua_pushnumber(L, airTime->channelUtilizationPercent());
        lua_setfield(L, -2, "chan_util_pct");
    }
    if (myRegion) {
        lua_pushnumber(L, myRegion->dutyCycle);
        lua_setfield(L, -2, "duty_limit_pct");
    }
    return 1;
}
int l_rfNoiseFloor(lua_State *L)
{
    if (!Expansions::hasNoise()) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushnumber(L, Expansions::noiseFloorDb());
    return 1;
}

// ---- pos.* ----
bool pushPosTable(lua_State *L)
{
    if (localPosition.latitude_i == 0 && localPosition.longitude_i == 0) {
        lua_pushnil(L);
        return false;
    }
    lua_newtable(L);
    lua_pushnumber(L, localPosition.latitude_i / 1e7);
    lua_setfield(L, -2, "lat");
    lua_pushnumber(L, localPosition.longitude_i / 1e7);
    lua_setfield(L, -2, "lon");
    lua_pushinteger(L, localPosition.altitude);
    lua_setfield(L, -2, "alt_m");
    lua_pushinteger(L, localPosition.ground_speed);
    lua_setfield(L, -2, "speed_kmh");
    double course = localPosition.ground_track;
    if (course > 360.0)
        course /= 1e5; // proto carries 1e5-scaled degrees
    lua_pushnumber(L, course);
    lua_setfield(L, -2, "course");
    lua_pushinteger(L, localPosition.sats_in_view);
    lua_setfield(L, -2, "sats");
    lua_pushinteger(L, localPosition.fix_type);
    lua_setfield(L, -2, "fix");
    return true;
}
int l_posGet(lua_State *L)
{
    pushPosTable(L);
    return 1;
}
int l_posOnUpdate(lua_State *L) { return setCbSlot(L, gEng.cbPos); }
bool ownLatLon(double &lat, double &lon)
{
    if (localPosition.latitude_i == 0 && localPosition.longitude_i == 0)
        return false;
    lat = localPosition.latitude_i / 1e7;
    lon = localPosition.longitude_i / 1e7;
    return true;
}
int l_posBearing(lua_State *L)
{
    double lat, lon;
    if (!ownLatLon(lat, lon)) {
        lua_pushnil(L);
        return 1;
    }
    double tlat = luaL_checknumber(L, 1), tlon = luaL_checknumber(L, 2);
    double dlon = (tlon - lon) * M_PI / 180.0;
    double p1 = lat * M_PI / 180.0, p2 = tlat * M_PI / 180.0;
    double y = sin(dlon) * cos(p2);
    double x = cos(p1) * sin(p2) - sin(p1) * cos(p2) * cos(dlon);
    double brg = atan2(y, x) * 180.0 / M_PI;
    if (brg < 0)
        brg += 360.0;
    lua_pushnumber(L, brg);
    return 1;
}
int l_posDistance(lua_State *L)
{
    double lat, lon;
    if (!ownLatLon(lat, lon)) {
        lua_pushnil(L);
        return 1;
    }
    double tlat = luaL_checknumber(L, 1), tlon = luaL_checknumber(L, 2);
    double dp = (tlat - lat) * M_PI / 180.0, dl = (tlon - lon) * M_PI / 180.0;
    double a = sin(dp / 2) * sin(dp / 2) +
               cos(lat * M_PI / 180.0) * cos(tlat * M_PI / 180.0) * sin(dl / 2) * sin(dl / 2);
    lua_pushnumber(L, 6371000.0 * 2.0 * atan2(sqrt(a), sqrt(1 - a)));
    return 1;
}

// ---- node.* ----
bool profVal(const char *body, const char *key, char *out, size_t cap)
{
    out[0] = 0;
    if (!body)
        return false;
    size_t kl = strlen(key);
    for (const char *p = body; *p;) {
        if (strncmp(p, key, kl) == 0 && p[kl] == '=') {
            const char *v = p + kl + 1;
            const char *e = strchr(v, ',');
            size_t vl = e ? (size_t)(e - v) : strlen(v);
            if (vl >= cap)
                vl = cap - 1;
            memcpy(out, v, vl);
            out[vl] = 0;
            return true;
        }
        const char *c = strchr(p, ',');
        if (!c)
            break;
        p = c + 1;
    }
    return false;
}
const char *kindLabelOf(const char *code)
{
    if (!code || !code[0])
        return "Person";
    if (!strcmp(code, "RIG"))
        return "Vehicle";
    if (!strcmp(code, "OUT"))
        return "Outpost";
    if (!strcmp(code, "BASE"))
        return "Basecamp";
    if (!strcmp(code, "RPT"))
        return "Repeater";
    if (!strcmp(code, "STA"))
        return "Station";
    if (!strcmp(code, "TRK"))
        return "Tracker";
    return nullptr;
}
void pushNodeTable(lua_State *L, const meshtastic_NodeInfoLite *nd)
{
    lua_newtable(L);
    lua_pushinteger(L, (lua_Integer)nd->num);
    lua_setfield(L, -2, "num");
    char nm[48];
    if (nd->has_user && nd->user.long_name[0])
        snprintf(nm, sizeof(nm), "%s", nd->user.long_name);
    else
        snprintf(nm, sizeof(nm), "!%08x", nd->num);
    lua_pushstring(L, nm);
    lua_setfield(L, -2, "name");
    if (nd->has_user && nd->user.short_name[0]) {
        lua_pushstring(L, nd->user.short_name);
        lua_setfield(L, -2, "short");
    }
    lua_pushnumber(L, nd->snr);
    lua_setfield(L, -2, "snr");
    lua_pushinteger(L, (lua_Integer)nd->last_heard);
    lua_setfield(L, -2, "last_heard");
    if (nd->has_position && (nd->position.latitude_i || nd->position.longitude_i)) {
        lua_pushnumber(L, nd->position.latitude_i / 1e7);
        lua_setfield(L, -2, "lat");
        lua_pushnumber(L, nd->position.longitude_i / 1e7);
        lua_setfield(L, -2, "lon");
    }
    // Node Type is public profile data; the deck only *knows* kinds for
    // nodes whose profile it stores (itself + hosted profiles). For the
    // own node the stored body is reachable; others omit kind.
    if (nodeDB && nd->num == nodeDB->getNodeNum() && OverlandModule::instance &&
        OverlandModule::instance->hasStoredProfile()) {
        char k[8];
        if (profVal(OverlandModule::instance->storedProfileBody(), "k", k, sizeof(k))) {
            const char *lab = kindLabelOf(k);
            if (lab) {
                lua_pushstring(L, lab);
                lua_setfield(L, -2, "kind");
            }
        }
    }
}
int l_nodeList(lua_State *L)
{
    lua_newtable(L);
    if (!nodeDB)
        return 1;
    uint32_t idx = 0;
    int out = 0;
    while (const auto *nd = nodeDB->readNextMeshNode(idx)) {
        if (!nd->num || out >= 48)
            continue;
        pushNodeTable(L, nd);
        lua_rawseti(L, -2, ++out);
    }
    return 1;
}
int l_nodeGet(lua_State *L)
{
    lua_Integer num = luaL_checkinteger(L, 1);
    const auto *nd = nodeDB ? nodeDB->getMeshNode((uint32_t)num) : nullptr;
    if (!nd) {
        lua_pushnil(L);
        return 1;
    }
    pushNodeTable(L, nd);
    return 1;
}

// ---- store.* ----
int l_storeGet(lua_State *L)
{
    const char *key = luaL_checkstring(L, 1);
    auto it = gEng.store.find(key);
    if (it == gEng.store.end()) {
        lua_pushnil(L);
        return 1;
    }
    decodeValue(L, it->second);
    return 1;
}
int l_storeSet(lua_State *L)
{
    const char *key = luaL_checkstring(L, 1);
    if (lua_isnil(L, 2)) {
        gEng.store.erase(key);
        gEng.storeDirty = true;
        storeSave();
        return 0;
    }
    std::string enc;
    if (!encodeValue(L, 2, enc)) {
        XLOG("app %s: store.set rejected an unsupported value\n", gEng.appId);
        return 0;
    }
    gEng.store[key] = enc;
    if (storeBytes() > 256 * 1024) { // per-app quota (APPS.md Part 6)
        gEng.store.erase(key);
        XLOG("app %s: store quota exceeded\n", gEng.appId);
        return 0;
    }
    gEng.storeDirty = true;
    storeSave();
    return 0;
}
int l_storeDel(lua_State *L)
{
    gEng.store.erase(luaL_checkstring(L, 1));
    gEng.storeDirty = true;
    storeSave();
    return 0;
}
int l_storeKeys(lua_State *L)
{
    lua_newtable(L);
    int i = 0;
    for (auto &kv : gEng.store) {
        lua_pushstring(L, kv.first.c_str());
        lua_rawseti(L, -2, ++i);
    }
    return 1;
}

// ---- time.* ----
int l_timeNow(lua_State *L)
{
    lua_pushinteger(L, (lua_Integer)getTime());
    return 1;
}
int l_timeLocal(lua_State *L)
{
    uint32_t e = getTime();
    int y, mo, d;
    OutpostAlmanac::ymdFromEpoch(e, y, mo, d);
    lua_newtable(L);
    lua_pushinteger(L, (e / 3600) % 24);
    lua_setfield(L, -2, "h");
    lua_pushinteger(L, (e / 60) % 60);
    lua_setfield(L, -2, "m");
    lua_pushinteger(L, e % 60);
    lua_setfield(L, -2, "s");
    lua_pushinteger(L, y);
    lua_setfield(L, -2, "y");
    lua_pushinteger(L, mo);
    lua_setfield(L, -2, "mo");
    lua_pushinteger(L, d);
    lua_setfield(L, -2, "d");
    return 1;
}
int addTimer(lua_State *L, bool repeat)
{
    lua_Integer ms = luaL_checkinteger(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    if (ms < 10)
        ms = 10;
    for (auto &t : gEng.timers) {
        if (t.active)
            continue;
        lua_pushvalue(L, 2);
        t.ref = luaL_ref(L, LUA_REGISTRYINDEX);
        t.id = gEng.nextTimerId++;
        t.interval = (uint32_t)ms;
        t.nextDue = nowMs() + (uint32_t)ms;
        t.repeat = repeat;
        t.active = true;
        lua_pushinteger(L, t.id);
        return 1;
    }
    lua_pushnil(L);
    return 1;
}
int l_timeEvery(lua_State *L) { return addTimer(L, true); }
int l_timeAfter(lua_State *L) { return addTimer(L, false); }
int l_timeCancel(lua_State *L)
{
    lua_Integer id = luaL_checkinteger(L, 1);
    for (auto &t : gEng.timers)
        if (t.active && t.id == (int)id) {
            luaL_unref(L, LUA_REGISTRYINDEX, t.ref);
            t.active = false;
        }
    return 0;
}
int l_timeSun(lua_State *L)
{
    double lat = luaL_checknumber(L, 1), lon = luaL_checknumber(L, 2);
    uint32_t e = (uint32_t)luaL_checkinteger(L, 3);
    int y, mo, d;
    OutpostAlmanac::ymdFromEpoch(e, y, mo, d);
    auto st = OutpostAlmanac::sunRiseSet(lat, lon, y, mo, d);
    if (!st.valid) {
        lua_pushnil(L);
        return 1;
    }
    uint32_t dayStart = e - (e % 86400);
    lua_newtable(L);
    lua_pushinteger(L, (lua_Integer)(dayStart + (uint32_t)st.riseMin * 60));
    lua_setfield(L, -2, "rise");
    lua_pushinteger(L, (lua_Integer)(dayStart + (uint32_t)st.setMin * 60));
    lua_setfield(L, -2, "set");
    lua_pushinteger(L, (lua_Integer)(dayStart + (uint32_t)((st.riseMin + st.setMin) / 2) * 60));
    lua_setfield(L, -2, "solar_noon");
    return 1;
}
int l_timeMoon(lua_State *L)
{
    uint32_t e = (uint32_t)luaL_checkinteger(L, 1);
    double ph = OutpostAlmanac::moonPhase(e);
    lua_newtable(L);
    lua_pushnumber(L, ph);
    lua_setfield(L, -2, "phase");
    lua_pushnumber(L, (1.0 - cos(2.0 * M_PI * ph)) / 2.0);
    lua_setfield(L, -2, "illum");
    return 1;
}

// ---- sensors.* / log.* ----
int l_sensorsEnv(lua_State *L)
{
    // This firmware base keeps no persistent own-environment reading for
    // the host to serve (env metrics are transient telemetry), so the
    // honest answer is nil — the API explicitly allows it.
    lua_pushnil(L);
    return 1;
}
int l_sensorsBattery(lua_State *L)
{
    if (!powerStatus || !powerStatus->getHasBattery()) {
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    lua_pushinteger(L, powerStatus->getBatteryChargePercent());
    lua_setfield(L, -2, "pct");
    lua_pushnumber(L, powerStatus->getBatteryVoltageMv() / 1000.0);
    lua_setfield(L, -2, "volts");
    lua_pushboolean(L, powerStatus->getIsCharging());
    lua_setfield(L, -2, "charging");
    return 1;
}
int logCommon(lua_State *L, const char *lvl)
{
    const char *s = luaL_optstring(L, 1, "");
    LOG_INFO("XApps[%s] %s: %.180s\n", gEng.appId, lvl, s);
    return 0;
}
int l_logD(lua_State *L) { return logCommon(L, "d"); }
int l_logI(lua_State *L) { return logCommon(L, "i"); }
int l_logW(lua_State *L) { return logCommon(L, "w"); }
int l_print(lua_State *L)
{
    // print() routes to the host log like log.i (base print would write
    // to stdout, which on the deck is the serial console only).
    int n = lua_gettop(L);
    std::string all;
    for (int i = 1; i <= n; i++) {
        const char *s = luaL_tolstring(L, i, nullptr);
        if (i > 1)
            all += "\t";
        all += s ? s : "?";
        lua_pop(L, 1);
    }
    LOG_INFO("XApps[%s] print: %.180s\n", gEng.appId, all.c_str());
    return 0;
}
int l_require(lua_State *L)
{
    const char *name = luaL_checkstring(L, 1);
    // Intra-package modules only (APPS.md Part 6): the name must be a
    // plain module name AND the file must have shipped in the package.
    for (const char *p = name; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '-'))
            return luaL_error(L, "bad module name");
    bool shipped = false;
    for (auto &f : gEng.pkgFiles)
        if (f == name)
            shipped = true;
    if (!shipped)
        return luaL_error(L, "module '%s' is not in this package", name);
    lua_getfield(L, LUA_REGISTRYINDEX, "xapps.loaded");
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setfield(L, LUA_REGISTRYINDEX, "xapps.loaded");
    }
    lua_getfield(L, -1, name);
    if (!lua_isnil(L, -1))
        return 1;
    lua_pop(L, 1);
    char path[128];
    snprintf(path, sizeof(path), "/apps/%s/%s.lua", gEng.appId, name);
    uint8_t *src = nullptr;
    size_t sl = 0;
    if (!readFile(path, src, sl))
        return luaL_error(L, "module '%s' unreadable", name);
    int rc = luaL_loadbufferx(L, (const char *)src, sl, name, "t");
    psFree(src);
    if (rc != LUA_OK)
        return lua_error(L);
    lua_call(L, 0, 1);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        lua_pushboolean(L, 1);
    }
    lua_pushvalue(L, -1);
    lua_setfield(L, -3, name);
    return 1;
}
} // namespace

// ============================ engine lifecycle ===========================
namespace {
int finishPing(lua_State *L, bool got, uint32_t rttMs)
{
    if (!gEng.pingPending)
        return 0;
    int ref = gEng.pingRef;
    gEng.pingPending = false;
    gEng.pingRef = LUA_NOREF;
    if (ref == LUA_NOREF || ref == LUA_REFNIL)
        return 0;
    lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
    luaL_unref(L, LUA_REGISTRYINDEX, ref);
    if (!lua_isfunction(L, -1)) {
        lua_pop(L, 1);
        return 0;
    }
    lua_newtable(L);
    if (got) {
        lua_pushinteger(L, (lua_Integer)rttMs);
        lua_setfield(L, -2, "ms");
    }
    // stack is [fn, table] — already in call order
    protectedCall(L, 1);
    return 0;
}

const char *portTypeName(uint8_t p)
{
    switch (p) {
    case meshtastic_PortNum_TEXT_MESSAGE_APP:
    case meshtastic_PortNum_TEXT_MESSAGE_COMPRESSED_APP:
        return "chat";
    case meshtastic_PortNum_POSITION_APP:
        return "position";
    case meshtastic_PortNum_NODEINFO_APP:
        return "nodeinfo";
    case meshtastic_PortNum_TELEMETRY_APP:
        return "telemetry";
    case meshtastic_PortNum_PRIVATE_APP:
        return "OVL1";
    case meshtastic_PortNum_ROUTING_APP:
        return "routing";
    default:
        return "other";
    }
}

void dispatchPacket(const XEvent &ev)
{
    lua_State *L = gEng.L;
    if (!L)
        return;
    if (gEng.cbSample != LUA_NOREF) {
        lua_newtable(L);
        lua_pushinteger(L, (lua_Integer)(ev.rxTime ? ev.rxTime : getTime()));
        lua_setfield(L, -2, "t");
        lua_pushnumber(L, ev.snr);
        lua_setfield(L, -2, "snr");
        lua_pushinteger(L, ev.rssi);
        lua_setfield(L, -2, "rssi");
        if (Expansions::hasNoise()) {
            lua_pushnumber(L, Expansions::noiseFloorDb());
            lua_setfield(L, -2, "noise");
        }
        callRef(L, gEng.cbSample, 1);
        if (gStopReq)
            return;
    }
    if (gEng.cbPacket != LUA_NOREF) {
        lua_newtable(L);
        lua_pushinteger(L, (lua_Integer)ev.from);
        lua_setfield(L, -2, "from");
        lua_pushstring(L, portTypeName(ev.portnum));
        lua_setfield(L, -2, "type");
        lua_pushnumber(L, ev.snr);
        lua_setfield(L, -2, "snr");
        lua_pushinteger(L, ev.rssi);
        lua_setfield(L, -2, "rssi");
        lua_pushinteger(L, ev.hops < 0 ? 0 : ev.hops);
        lua_setfield(L, -2, "hops");
        lua_pushinteger(L, ev.bytes);
        lua_setfield(L, -2, "bytes");
        uint32_t air = ev.airMs;
        if (!air) {
            // Estimate on-air time for the decoded payload length.
            air = (uint32_t)(ev.bytes * 4 + 12);
        }
        lua_pushinteger(L, (lua_Integer)air);
        lua_setfield(L, -2, "air_ms");
        callRef(L, gEng.cbPacket, 1);
        if (gStopReq)
            return;
    }
    // Ping completion AFTER the feed callbacks for the same packet
    // (APPS-P0 item 6 ordering).
    if (gEng.pingPending && ev.from == gEng.pingTarget &&
        ev.portnum == meshtastic_PortNum_POSITION_APP)
        finishPing(L, true, nowMs() - gEng.pingSentMs);
}

void dispatchChat(const XEvent &ev)
{
    lua_State *L = gEng.L;
    if (!L || gEng.cbChat == LUA_NOREF)
        return;
    lua_newtable(L);
    lua_pushinteger(L, (lua_Integer)ev.from);
    lua_setfield(L, -2, "from");
    uint32_t own = nodeDB ? nodeDB->getNodeNum() : 0;
    if (ev.to == 0xFFFFFFFFu || ev.to == 0) {
        lua_pushinteger(L, ev.channel);
        lua_setfield(L, -2, "room");
    } else if (ev.to == own) {
        lua_pushboolean(L, 1);
        lua_setfield(L, -2, "dm");
    } else {
        lua_pushinteger(L, ev.channel);
        lua_setfield(L, -2, "room");
    }
    lua_pushstring(L, ev.text);
    lua_setfield(L, -2, "text");
    lua_pushinteger(L, (lua_Integer)(ev.rxTime ? ev.rxTime : getTime()));
    lua_setfield(L, -2, "time");
    callRef(L, gEng.cbChat, 1);
}

void doTeardown()
{
    if (gEng.L) {
        storeSave(); // flush before the id goes away
        lua_close(gEng.L);
        gEng.L = nullptr;
    }
    gEng.store.clear();
    gCbs.clear();
    gEng.running = false;
    gEng.cbSample = gEng.cbPacket = gEng.cbChat = gEng.cbKey = gEng.cbTap = gEng.cbBall =
        gEng.cbPos = LUA_NOREF;
    for (auto &t : gEng.timers)
        t.active = false;
    gEng.pingPending = false;
    gStopReq = false;
    // Publish one blank frame so the run screen never shows a dead app.
    Expansions::Frame &f = buildFrame();
    resetFrame(f);
    snprintf(f.title, sizeof(f.title), "%s", gEng.appName);
    snprintf(f.status, sizeof(f.status), "%s", gLastError);
    gFrameDirty = true;
    publishFrame();
    gEng.appId[0] = 0;
    gEng.appName[0] = 0;
}

void registerNamespaces(lua_State *L)
{
    static const luaL_Reg uiFns[] = {
        {"size", l_uiSize},     {"clear", l_uiClear},   {"title", l_uiTitle},
        {"status", l_uiStatus}, {"toast", l_uiToast},   {"text", l_uiText},
        {"rect", l_uiRect},     {"line", l_uiLine},     {"circle", l_uiCircle},
        {"chart", l_uiChart},   {"list", l_uiList},     {"button", l_uiButton},
        {"field", l_uiField},   {"on_key", l_uiOnKey},  {"on_tap", l_uiOnTap},
        {"on_ball", l_uiOnBall}, {"exit", l_uiExit},    {nullptr, nullptr}};
    static const luaL_Reg meshFns[] = {{"me", l_meshMe},
                                       {"rooms", l_meshRooms},
                                       {"send_chat", l_meshSendChat},
                                       {"on_chat", l_meshOnChat},
                                       {"ping", l_meshPing},
                                       {nullptr, nullptr}};
    static const luaL_Reg rfFns[] = {{"on_sample", l_rfOnSample},
                                     {"on_packet", l_rfOnPacket},
                                     {"stats", l_rfStats},
                                     {"noise_floor", l_rfNoiseFloor},
                                     {nullptr, nullptr}};
    static const luaL_Reg posFns[] = {{"get", l_posGet},
                                      {"on_update", l_posOnUpdate},
                                      {"bearing_to", l_posBearing},
                                      {"distance_m", l_posDistance},
                                      {nullptr, nullptr}};
    static const luaL_Reg nodeFns[] = {
        {"list", l_nodeList}, {"get", l_nodeGet}, {nullptr, nullptr}};
    static const luaL_Reg storeFns[] = {{"get", l_storeGet},
                                        {"set", l_storeSet},
                                        {"del", l_storeDel},
                                        {"keys", l_storeKeys},
                                        {nullptr, nullptr}};
    static const luaL_Reg timeFns[] = {{"now", l_timeNow},
                                       {"local", l_timeLocal},
                                       {"every", l_timeEvery},
                                       {"after", l_timeAfter},
                                       {"cancel", l_timeCancel},
                                       {"sun", l_timeSun},
                                       {"moon", l_timeMoon},
                                       {nullptr, nullptr}};
    static const luaL_Reg sensorsFns[] = {
        {"env", l_sensorsEnv}, {"battery", l_sensorsBattery}, {nullptr, nullptr}};
    static const luaL_Reg logFns[] = {
        {"d", l_logD}, {"i", l_logI}, {"w", l_logW}, {nullptr, nullptr}};
    struct {
        const char *name;
        const luaL_Reg *fns;
    } ns[] = {{"ui", uiFns},     {"mesh", meshFns},   {"rf", rfFns},
              {"pos", posFns},   {"node", nodeFns},   {"store", storeFns},
              {"time", timeFns}, {"sensors", sensorsFns}, {"log", logFns}};
    for (auto &e : ns) {
        lua_newtable(L);
        luaL_setfuncs(L, e.fns, 0);
        lua_setglobal(L, e.name);
    }
}

bool doLaunch(const char *id)
{
    Expansions::AppInfo *in = findInstalled(id);
    if (!in) {
        snprintf(gLastError, sizeof(gLastError), "That app is not installed");
        return false;
    }
    if (!in->enabled) {
        snprintf(gLastError, sizeof(gLastError), "%s is disabled — enable it to run", in->name);
        return false;
    }
    // Entry point from the installed manifest (default main.lua).
    char entry[32] = "main.lua";
    {
        char mpath[128];
        snprintf(mpath, sizeof(mpath), "/apps/%s/manifest.json", id);
        uint8_t *mj = nullptr;
        size_t ml = 0;
        if (readFile(mpath, mj, ml)) {
            const char *ep = strstr((const char *)mj, "\"entry\"");
            if (ep) {
                const char *q1 = strchr(ep + 7, '"');
                const char *q2 = q1 ? strchr(q1 + 1, '"') : nullptr;
                if (q1 && q2 && (size_t)(q2 - q1 - 1) < sizeof(entry)) {
                    memcpy(entry, q1 + 1, q2 - q1 - 1);
                    entry[q2 - q1 - 1] = 0;
                }
            }
            psFree(mj);
        }
    }
    char spath[128];
    snprintf(spath, sizeof(spath), "/apps/%s/%s", id, entry);
    uint8_t *src = nullptr;
    size_t sl = 0;
    if (!readFile(spath, src, sl) || sl > 512 * 1024) {
        snprintf(gLastError, sizeof(gLastError), "Couldn't read %s", entry);
        if (src)
            psFree(src);
        return false;
    }
    snprintf(gEng.appId, sizeof(gEng.appId), "%s", id);
    snprintf(gEng.appName, sizeof(gEng.appName), "%s", in->name);
    gEng.mem = LuaMem();
    gEng.chatTokens = 3;
    gEng.chatRefillMs = nowMs();
    gEng.lastPosValid = false;
    // Whitelist for require(): the .lua files that shipped in the package.
    gEng.pkgFiles.clear();
#if defined(HAS_SDCARD)
    {
        char dir[96];
        snprintf(dir, sizeof(dir), "/apps/%s", id);
        File d = SD.open(dir);
        if (d) {
            for (;;) {
                File e = d.openNextFile();
                if (!e)
                    break;
                const char *nm = e.name();
                e.close();
                if (!nm)
                    continue;
                const char *base = strrchr(nm, '/');
                base = base ? base + 1 : nm;
                size_t bl = strlen(base);
                if (bl > 4 && strcmp(base + bl - 4, ".lua") == 0) {
                    std::string mod(base, bl - 4);
                    if (mod != "main")
                        gEng.pkgFiles.push_back(mod);
                }
            }
            d.close();
        }
    }
#endif
    storeLoad();
    lua_State *L = lua_newstate(luaAlloc, &gEng.mem);
    if (!L) {
        psFree(src);
        snprintf(gLastError, sizeof(gLastError), "Out of memory starting Lua.");
        return false;
    }
    gEng.L = L;
    // Standard libraries: exactly the APPS.md 5.1 set.
    luaL_requiref(L, "_G", luaopen_base, 1);
    lua_pop(L, 1);
    luaL_requiref(L, "string", luaopen_string, 1);
    lua_pop(L, 1);
    luaL_requiref(L, "table", luaopen_table, 1);
    lua_pop(L, 1);
    luaL_requiref(L, "math", luaopen_math, 1);
    lua_pop(L, 1);
    luaL_requiref(L, "utf8", luaopen_utf8, 1);
    lua_pop(L, 1);
    // The boundary is structural: these globals do not exist (Part 6).
    for (const char *bad : {"dofile", "loadfile", "load", "loadstring", "os", "io", "debug",
                            "package", "coroutine", "collectgarbage"}) {
        lua_pushnil(L);
        lua_setglobal(L, bad);
    }
    lua_pushinteger(L, 1);
    lua_setglobal(L, "OUTPOST_API");
    lua_pushcfunction(L, l_print);
    lua_setglobal(L, "print");
    lua_pushcfunction(L, l_require);
    lua_setglobal(L, "require");
    lua_sethook(L, sliceHook, LUA_MASKCOUNT, 500);
    registerNamespaces(L);
    gEng.running = true;
    gStopReq = false;
    char chunkName[40];
    snprintf(chunkName, sizeof(chunkName), "@%s", entry);
    int rc = luaL_loadbufferx(L, (const char *)src, sl, chunkName, "t"); // source only, never bytecode
    psFree(src);
    if (rc != LUA_OK) {
        const char *msg = lua_tostring(L, -1);
        char buf[128];
        snprintf(buf, sizeof(buf), "%.100s", msg ? msg : "load error");
        recordCrash(buf);
        doTeardown();
        return false;
    }
    if (!protectedCall(L, 0)) { // top-level run registers callbacks + draws
        doTeardown();
        return false;
    }
    publishFrame();
    XLOG("launched %s (%s)\n", gEng.appId, gEng.appName);
    return !gStopReq;
}

// Key dedupe: the deck keyboard reaches apps via the InputBroker AND via
// LVGL key events forwarded by the app screen — identical keys inside
// 40 ms are the same physical press seen twice.
char gLastKey[12] = "";
uint32_t gLastKeyMs = 0;
bool keyIsDup(const char *k)
{
    uint32_t now = nowMs();
    bool dup = strcmp(gLastKey, k) == 0 && now - gLastKeyMs < 40;
    snprintf(gLastKey, sizeof(gLastKey), "%s", k);
    gLastKeyMs = now;
    return dup;
}

void handleEvent(const XEvent &ev)
{
    lua_State *L = gEng.L;
    switch (ev.type) {
    case XEvent::LAUNCH:
        if (gEng.running)
            doTeardown();
        doLaunch(ev.text);
        break;
    case XEvent::STOP:
        if (gEng.running)
            doTeardown();
        break;
    case XEvent::PACKET:
        if (gEng.running)
            dispatchPacket(ev);
        break;
    case XEvent::CHAT:
        if (gEng.running)
            dispatchChat(ev);
        break;
    case XEvent::KEY:
        if (gEng.running && L && !keyIsDup(ev.key)) {
            lua_pushstring(L, ev.key);
            callRef(L, gEng.cbKey, 1);
        }
        break;
    case XEvent::TAP:
        if (gEng.running && L) {
            lua_pushinteger(L, ev.x);
            lua_pushinteger(L, ev.y);
            callRef(L, gEng.cbTap, 2);
        }
        break;
    case XEvent::BALL:
        if (gEng.running && L) {
            lua_pushinteger(L, ev.x);
            lua_pushinteger(L, ev.y);
            callRef(L, gEng.cbBall, 2);
        }
        break;
    case XEvent::CONTROL: {
        if (!gEng.running || !L)
            break;
        int ref = findCbRef(ev.cb);
        if (ref == LUA_NOREF)
            break; // stale control from a previous frame — dropped by design
        lua_pushinteger(L, ev.arg);
        callRef(L, ref, 1);
        break;
    }
    case XEvent::FIELD: {
        if (!gEng.running || !L)
            break;
        int ref = findCbRef(ev.cb);
        if (ref == LUA_NOREF)
            break;
        lua_pushstring(L, ev.text);
        callRef(L, ref, 1);
        break;
    }
    }
    if (gStopReq && gEng.running)
        doTeardown();
    else if (gEng.running)
        publishFrame();
}

void engineTask(void *)
{
    for (;;) {
        uint32_t wait = portMAX_DELAY;
        if (gEng.running) {
            wait = 100; // 100 ms housekeeping cadence while an app runs
            uint32_t now = nowMs();
            for (auto &t : gEng.timers)
                if (t.active) {
                    uint32_t d = (int32_t)(t.nextDue - now) > 0 ? t.nextDue - now : 0;
                    if (d < wait)
                        wait = d;
                }
        }
        XEvent ev;
#if defined(ARCH_ESP32)
        TickType_t ticks = wait == portMAX_DELAY ? portMAX_DELAY : pdMS_TO_TICKS(wait);
        if (xQueueReceive(gEvents, &ev, ticks) == pdTRUE)
            handleEvent(ev);
#endif
        if (!gEng.running)
            continue;
        lua_State *L = gEng.L;
        uint32_t now = nowMs();
        // timers
        for (auto &t : gEng.timers) {
            if (!t.active || (int32_t)(now - t.nextDue) < 0)
                continue;
            if (t.repeat)
                t.nextDue = now + t.interval;
            else
                t.active = false;
            callRef(L, t.ref, 0);
            if (gStopReq) {
                doTeardown();
                break;
            }
        }
        if (!gEng.running)
            continue;
        // ping timeout: the host declares it (APPS-P0 item 6)
        if (gEng.pingPending && now - gEng.pingSentMs > 12000)
            finishPing(L, false, 0);
        // idle RF samples: the feed's heartbeat when the channel is quiet
        if (gEng.cbSample != LUA_NOREF && now - gEng.lastIdleMs > 1500 &&
            now - gLastRxMs > 1500) {
            gEng.lastIdleMs = now;
            lua_newtable(L);
            lua_pushinteger(L, (lua_Integer)getTime());
            lua_setfield(L, -2, "t");
            if (Expansions::hasNoise()) {
                lua_pushnumber(L, Expansions::noiseFloorDb());
                lua_setfield(L, -2, "noise");
            }
            callRef(L, gEng.cbSample, 1);
        }
        // own-position updates
        if (gEng.cbPos != LUA_NOREF && now - gEng.lastPosCheckMs > 1000) {
            gEng.lastPosCheckMs = now;
            double lat, lon;
            if (ownLatLon(lat, lon)) {
                bool moved = !gEng.lastPosValid ||
                             fabs(lat - gEng.lastLat) > 0.00045 || fabs(lon - gEng.lastLon) > 0.00045;
                if (moved) {
                    gEng.lastLat = lat;
                    gEng.lastLon = lon;
                    gEng.lastPosValid = true;
                    if (pushPosTable(L))
                        callRef(L, gEng.cbPos, 1);
                    else
                        lua_pop(L, 1);
                }
            }
        }
        if (gStopReq && gEng.running)
            doTeardown();
        else if (gEng.running)
            publishFrame();
    }
}

// InputBroker feed: trackball steps + keyboard chars, straight from the
// deck's input hub (the same source device-ui's indevs consume).
struct XInputObs {
    XInputObs() : obs(this, &XInputObs::onInput) {}
    CallbackObserver<XInputObs, const InputEvent *> obs;
    int onInput(const InputEvent *e)
    {
        if (!gEng.running || !e)
            return 0;
        switch (e->inputEvent) {
        case INPUT_BROKER_LEFT:
            Expansions::postBall(-1, 0);
            break;
        case INPUT_BROKER_RIGHT:
            Expansions::postBall(1, 0);
            break;
        case INPUT_BROKER_UP:
            Expansions::postBall(0, -1);
            break;
        case INPUT_BROKER_DOWN:
            Expansions::postBall(0, 1);
            break;
        case INPUT_BROKER_ANYKEY: {
            unsigned char c = e->kbchar;
            if (c == '\r' || c == '\n')
                Expansions::postKey("enter");
            else if (c == 0x08 || c == 0x7f)
                Expansions::postKey("backspace");
            else if (c == 0x1b)
                Expansions::postKey("esc");
            else if (c >= 0x20 && c < 0x7f) {
                char s[2] = {(char)c, 0};
                Expansions::postKey(s);
            }
            break;
        }
        default:
            break;
        }
        return 0;
    }
};
XInputObs gInputObs;
bool gInputSubscribed = false;

void ensureEngine()
{
    Expansions::init();
#if defined(ARCH_ESP32)
    if (!gFrameLock)
        gFrameLock = xSemaphoreCreateMutex();
    if (!gFramePool[0]) {
        for (int i = 0; i < 2; i++) {
            void *mem = psAlloc(sizeof(Expansions::Frame));
            gFramePool[i] = new (mem) Expansions::Frame();
        }
    }
    if (!gInputSubscribed && inputBroker) {
        gInputObs.obs.observe(inputBroker); // Observable::addObserver is private by design
        gInputSubscribed = true;
    }
    if (!gEngTask)
        xTaskCreate(engineTask, "xappsLua", 20480, nullptr, 1, &gEngTask);
#endif
}
} // namespace

// ============================ public runtime API =========================
namespace Expansions {
bool appRunning() { return gEng.running; }
const char *runningAppId() { return gEng.appId; }
const char *runningAppName() { return gEng.appName; }
const char *lastError() { return gLastError; }

void launchApp(const char *id)
{
    ensureEngine();
    XEvent ev;
    ev.type = XEvent::LAUNCH;
    snprintf(ev.text, sizeof(ev.text), "%s", id);
    pushEvent(ev);
}
void stopApp()
{
    XEvent ev;
    ev.type = XEvent::STOP;
    pushEvent(ev);
}
const Frame *acquireFrame()
{
    if (!gFramePool[0])
        return nullptr;
#if defined(ARCH_ESP32)
    if (gFrameLock)
        xSemaphoreTake(gFrameLock, portMAX_DELAY);
#endif
    return gFramePool[gFramePub];
}
void releaseFrame()
{
#if defined(ARCH_ESP32)
    if (gFrameLock)
        xSemaphoreGive(gFrameLock);
#endif
}
void postKey(const char *key)
{
#if defined(ARCH_ESP32)
    // gEvents exists only on ESP32 (see its definition); pushEvent
    // no-ops elsewhere, so the queue check must be guarded the same
    // way (0.9.23 — headless nRF52 envs that sweep this TU in, e.g.
    // tracker-t1000-e, failed to compile here).
    if (!gEvents)
        return;
#endif
    XEvent ev;
    ev.type = XEvent::KEY;
    snprintf(ev.key, sizeof(ev.key), "%s", key);
    pushEvent(ev);
}
void postTap(int x, int y)
{
    XEvent ev;
    ev.type = XEvent::TAP;
    ev.x = x;
    ev.y = y;
    pushEvent(ev);
}
void postBall(int dx, int dy)
{
    XEvent ev;
    ev.type = XEvent::BALL;
    ev.x = dx;
    ev.y = dy;
    pushEvent(ev);
}
void postControl(int cb, int arg)
{
    XEvent ev;
    ev.type = XEvent::CONTROL;
    ev.cb = cb;
    ev.arg = arg;
    pushEvent(ev);
}
void postField(int cb, const char *text)
{
    XEvent ev;
    ev.type = XEvent::FIELD;
    ev.cb = cb;
    snprintf(ev.text, sizeof(ev.text), "%s", text ? text : "");
    pushEvent(ev);
}
} // namespace Expansions
