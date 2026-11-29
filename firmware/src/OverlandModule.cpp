#include "OverlandModule.h"
#include "main.h"        // getDeviceMetadata() — META? answers with its firmware_version stamp
#include "NodeDB.h"      // extern meshtastic_Position localPosition
#include "configuration.h" // extern meshtastic_LocalConfig config
#include "MeshService.h" // service->sendToMesh
#include "Channels.h"    // channels.getByIndex (convoy channel)
#include "DebugConfiguration.h" // LOG_INFO / LOG_DEBUG
#include "gps/RTC.h"     // getTime()
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#if defined(ARCH_ESP32)
#include <Wire.h> // 0.9.31: envinit sensor probe in bootMigrations
#endif

#include "meshUtils.h" // pb_decode_from_bytes (traceroute capture, 0.9.16)
#include "modules/NodeInfoModule.h" // sendOurNodeInfo (profile announce, 0.9.23)
#if !MESHTASTIC_EXCLUDE_TRACEROUTE
#include "modules/TraceRouteModule.h" // queued trace starts (item 1, 0.9.23)
#endif
#include "OutpostPrefs.h" // cross-platform prefs shim (FS file on every target since 0.9.26)
#if defined(HAS_OUTPOST_UI)
#include "graphics/OutpostUI.h" // OutpostUI::playAlertTone (alert wiring, 0.9.24)
#endif
#include "modules/Expansions.h" // Expansions::persistSignalWidgetOn (cfg-queue prefs flush, 0.9.18)
#include "mesh/RadioLibInterface.h" // band scan radio primitives (0.9.10)
#if defined(ARCH_ESP32)
#include <esp_system.h> // esp_random() for PSK generation
#endif
#if defined(HAS_SDCARD)
#include <SD.h>
#endif

#define OVL_MAGIC "OVL1:"
#define OVL_MAGIC_LEN 5

OverlandModule *OverlandModule::instance = nullptr;

// GSOD diagnostic heartbeats (0.9.28) — see OverlandModule.h.
volatile uint32_t gOutpostMainBeatMs = 0;
volatile uint32_t gOutpostTftBeatMs = 0;

OverlandModule::OverlandModule() : SinglePortModule("overland", meshtastic_PortNum_PRIVATE_APP), concurrency::OSThread("overland")
{
    instance = this;
    healOwnPublicKey();
    healFossilSelfRecord();
    loadPrefs();
    setIntervalFromNow(15000); // runOnce() every 15s for SOS/crumb/checkin timers
    LOG_INFO("Outpost module initialized\n");
}

// ---------- NodeDB self-key heal (0.8.2) ----------
// On a deck that was wiped while its LoRa region was still UNSET, NodeDB's
// constructor skips keypair generation (it only runs when a region is
// already configured), so our own NodeDB entry is created WITHOUT our
// public key — and nothing ever backfills it. The security config does
// hold the keypair, so once the region is set the router's PKI gate
// (Router::perhapsEncode) demands PKI for every self-destined packet,
// looks up the destination (us) in the NodeDB, finds no public key, and
// refuses with PKI_SEND_FAIL_PUBLIC_KEY (error 39). That silently kills
// ALL local admin writes (set_channel / set_owner / ...) from the app and
// the console, while reads keep working — the deck looks healthy but can
// never be configured. Heal it here: modules are constructed in
// setupModules(), after NodeDB has loaded from disk and long before any
// admin packet can be processed. No-op on any healthy node.
void OverlandModule::healOwnPublicKey()
{
    if (!nodeDB)
        return;
    meshtastic_NodeInfoLite *own = nodeDB->getMeshNode(nodeDB->getNodeNum());
    if (!own || !own->has_user)
        return;
    if (own->user.public_key.size == 32)
        return; // already stamped — the normal case
    if (config.security.public_key.size != 32)
        return; // no keypair in the security config to copy from
    memcpy(own->user.public_key.bytes, config.security.public_key.bytes, 32);
    own->user.public_key.size = 32;
    nodeDB->saveToDisk(SEGMENT_NODEDATABASE);
    LOG_INFO("Outpost: restored own public key into NodeDB\n");
}

// ---------- Identity heal (0.9.28, Decision 5 firmware leg) ----------
// Decision record: "App addresses the node by its on-air number, and
// the firmware heals the fossil NodeDB record." The fossil shape in
// NodeDB terms: after an identity split (a radio that ran for a
// while under a fossil node number), the database can hold this
// node's OWN identity — its name and, decisively, its public key —
// filed under that fossil number as well as under the number the
// radio runs as today, so the node and its data live under two
// numbers at once. The Lite records carry no id string to compare,
// but the public key is the cryptographic identity: an entry whose
// key is byte-identical to our own, keyed by a different number, is
// provably our ghost and never a real peer (a distinct node cannot
// hold our keypair). The heal removes exactly those entries and
// nothing else. Runs in the constructor, alongside
// healOwnPublicKey, after NodeDB has loaded.
void OverlandModule::healFossilSelfRecord()
{
    if (!nodeDB)
        return;
    NodeNum own = nodeDB->getNodeNum();
    meshtastic_NodeInfoLite *self = nodeDB->getMeshNode(own);
    if (!self || !self->has_user || self->user.public_key.size != 32)
        return; // no key of record to match against (healOwnPublicKey's case)
    bool dirty = false;
    for (size_t i = 0; i < nodeDB->getNumMeshNodes(); i++) {
        meshtastic_NodeInfoLite *n = nodeDB->getMeshNodeByIndex(i);
        if (!n || n->num == own || !n->has_user)
            continue;
        if (n->user.public_key.size == 32 &&
            memcmp(n->user.public_key.bytes, self->user.public_key.bytes, 32) == 0) {
            LOG_INFO("Outpost: removing ghost self record filed under %08x (same public key)\n",
                     (unsigned)n->num);
            nodeDB->removeNodeByNum(n->num);
            dirty = true;
            if (i)
                i--; // the array shifted under us
        }
    }
    if (dirty)
        nodeDB->saveToDisk(SEGMENT_NODEDATABASE);
}

// Room-category wire <-> code mapping lives in the rooms section below;
// loadPrefs (above it in the file) needs the encoder for its NVS restore.
static uint8_t codeFromCat(const char *cat);
// Defined with the stored-profile section below; loadPrefs (0.9.23 pick
// sets) needs it earlier.
static bool parseHex8(const char *s, uint32_t &out);

void OverlandModule::loadPrefs()
{
    OutpostPrefs p;
    if (p.begin("outpost", true)) {
        checkinIntervalMin = p.getUChar("ckin_min", 0);
        for (uint8_t i = 1; i < 8; i++) {
            char key[8], val[16] = {0};
            snprintf(key, sizeof(key), "cat%u", i);
            if (p.getString(key, val, sizeof(val)) > 0)
                roomCatCode[i] = codeFromCat(val);
        }
        p.getString("prof", profBody, sizeof(profBody));
        p.getString("paud", profAud, sizeof(profAud));
        p.getString("maud", profMedAud, sizeof(profMedAud));
        {
            // 0.9.23: PROFCFG pick sets + FRNDLIST share toggle.
            char fb[200] = {0};
            if (p.getString("pfr", fb, sizeof(fb)) > 0) {
                profFrPickN = 0;
                const char *s = fb;
                while (*s && profFrPickN < 20) {
                    uint32_t v;
                    if (parseHex8(s, v))
                        profFrPick[profFrPickN++] = v;
                    const char *c = strchr(s, ',');
                    if (!c)
                        break;
                    s = c + 1;
                }
            }
            char rb[40] = {0};
            if (p.getString("prm", rb, sizeof(rb)) > 0) {
                profRmPickN = 0;
                const char *s = rb;
                while (*s && profRmPickN < 8) {
                    profRmPick[profRmPickN++] = (uint8_t)strtoul(s, nullptr, 10);
                    const char *c = strchr(s, ',');
                    if (!c)
                        break;
                    s = c + 1;
                }
            }
            frndShare = p.getBool("flsh", false);
        }
        {
            char fb[180] = {0};
            if (p.getString("frnd", fb, sizeof(fb)) > 0)
                parseFriends(fb);
        }
        for (int i = 0; i < 2; i++) {
            char key[8], hb[sizeof(hosted[0].body)] = {0};
            snprintf(key, sizeof(key), "hpr%d", i);
            if (p.getString(key, hb, sizeof(hb)) > 0) {
                uint32_t s = profSubjectOf(hb);
                if (s) {
                    hosted[hostedCount].subject = s;
                    strlcpy(hosted[hostedCount].body, hb, sizeof(hosted[0].body));
                    hostedCount++;
                }
            }
        }
        p.end();
    }
}

void OverlandModule::savePrefs()
{
    OutpostPrefs p;
    if (p.begin("outpost", false)) {
        p.putUChar("ckin_min", checkinIntervalMin);
        p.end();
    }
}

/* ---- stored profile: store + serve (0.9.0) -------------------------------
   The radio owns the operator profile. Clients (console/app) are editors:
   they push PROFSET/PROFCFG/FRNDSET (accepted from the local API only),
   the module persists to the OutpostPrefs store and answers PROF? itself, enforcing the
   audience tiers. A body carrying for=<8hex> is a HOSTED profile, served
   on behalf of a stock-firmware node (e.g. the Drifter) that cannot run
   this module. Wire spec: docs/PROTOCOL.md. */

static bool parseHex8(const char *s, uint32_t &out)
{
    // Bounded by the string's actual end: s can point at a truncated final
    // field, and the unconditional 8-byte memcpy over-read past the NUL.
    // (Forward declaration above loadPrefs.)
    if (strnlen(s, 8) < 8)
        return false;
    char tmp[9] = {0};
    memcpy(tmp, s, 8);
    char *e = nullptr;
    unsigned long v = strtoul(tmp, &e, 16);
    if (e != tmp + 8)
        return false;
    out = (uint32_t)v;
    return true;
}

uint32_t OverlandModule::profSubjectOf(const char *body)
{
    // Profile bodies are ';'-separated (see stripMedical's guard note):
    // the hosted-subject pair is found as ";for=" or at the body start.
    const char *f = nullptr;
    if (strncmp(body, "for=", 4) == 0)
        f = body;
    else {
        const char *c = strstr(body, ";for=");
        if (c)
            f = c + 1;
    }
    uint32_t v = 0;
    return (f && parseHex8(f + 4, v)) ? v : 0;
}

void OverlandModule::parseFriends(const char *csv)
{
    friendCount = 0;
    const char *p = csv;
    while (*p && friendCount < 20) {
        uint32_t v;
        if (parseHex8(p, v))
            friendNums[friendCount++] = v;
        const char *c = strchr(p, ',');
        if (!c)
            break;
        p = c + 1;
    }
}

void OverlandModule::stripMedical(const char *in, char *out, size_t outLen)
{
    // Pair-wise rebuild without the m= pair — byte-identical to the
    // clients' encode(includeMedical=false).
    // SEPARATOR GUARD: OVL1 profile bodies are ';'-separated k=v pairs.
    // Profile pair-walks must NEVER split on ',' — commas belong to other
    // sub-formats only (FRNDSET id lists, PROFCFG aud=/med= fields,
    // waypoint lat,lon). tools/check_separators.py enforces this.
    size_t o = 0;
    const char *p = in;
    while (*p && o + 1 < outLen) {
        const char *semi = strchr(p, ';');
        size_t plen = semi ? (size_t)(semi - p) : strlen(p);
        bool isMed = (plen >= 2 && p[0] == 'm' && p[1] == '=');
        if (!isMed) {
            if (o > 0 && o + 1 < outLen)
                out[o++] = ';';
            size_t c = plen < (outLen - 1 - o) ? plen : (outLen - 1 - o);
            memcpy(out + o, p, c);
            o += c;
        }
        if (!semi)
            break;
        p = semi + 1;
    }
    out[o] = '\0';
}

void OverlandModule::profHashHex(const char *bodyNoMed, char out[9])
{
    uint32_t h = 2166136261u; // FNV-1a, same as the clients
    for (const uint8_t *p = (const uint8_t *)bodyNoMed; *p; p++) {
        h ^= *p;
        h *= 16777619u;
    }
    snprintf(out, 9, "%08x", h);
}

void OverlandModule::sendProfAck()
{
    if (!hasStoredProfile())
        return;
    char noMed[sizeof(profBody)];
    stripMedical(profBody, noMed, sizeof(noMed));
    char h[9];
    profHashHex(noMed, h);
    char body[48];
    snprintf(body, sizeof(body), "OVL1:PROFACK:%s", h);
    sendOvl(body, nodeDB->getNodeNum(), 0);
}

bool OverlandModule::tierAllows(const char *tier, uint8_t channel, uint32_t from)
{
    if (strcmp(tier, "PUBLIC") == 0)
        return true;
    // Room members: the request must arrive on a private channel
    // (full-length PSK; the public shorthand key is 1 byte).
    auto roomAllows = [&]() {
        return channel < 8 && channels.getByIndex(channel).settings.psk.size > 16;
    };
    auto friendAllows = [&]() {
        for (uint8_t i = 0; i < friendCount; i++)
            if (friendNums[i] == from)
                return true;
        return false;
    };
    if (strcmp(tier, "ROOM") == 0)
        return roomAllows();
    if (strcmp(tier, "FRIENDS") == 0)
        return friendAllows();
    // Pick tiers (0.9.23 canonification — the clients' spellings since
    // app 0.9.45; before this the firmware stored the tier string
    // truncated to 10 chars and never allowed anyone).
    if (strcmp(tier, "FRIENDS_ROOMS") == 0)
        return friendAllows() || roomAllows();
    if (strcmp(tier, "FRIENDS_PICK") == 0) {
        for (uint8_t i = 0; i < profFrPickN; i++)
            if (profFrPick[i] == from)
                return true;
        return false;
    }
    if (strcmp(tier, "ROOMS_PICK") == 0) {
        for (uint8_t i = 0; i < profRmPickN; i++)
            if (profRmPick[i] == channel)
                return roomAllows(); // a chosen room is still a PRIVATE room
        return false;
    }
    return false; // ASK / OFF never auto-serve
}

void OverlandModule::saveProfilePrefs()
{
    OutpostPrefs p;
    if (p.begin("outpost", false)) {
        p.putString("prof", profBody);
        p.putString("paud", profAud);
        p.putString("maud", profMedAud);
        {
            char fb[200] = {0};
            size_t o = 0;
            for (uint8_t i = 0; i < profFrPickN; i++)
                o += snprintf(fb + o, sizeof(fb) - o, "%s%08x", i ? "," : "", profFrPick[i]);
            p.putString("pfr", fb);
            char rb[40] = {0};
            o = 0;
            for (uint8_t i = 0; i < profRmPickN; i++)
                o += snprintf(rb + o, sizeof(rb) - o, "%s%u", i ? "," : "", profRmPick[i]);
            p.putString("prm", rb);
            p.putBool("flsh", frndShare);
        }
        char fb[200] = {0};
        size_t o = 0;
        for (uint8_t i = 0; i < friendCount; i++)
            o += snprintf(fb + o, sizeof(fb) - o, "%s%08x", i ? "," : "", friendNums[i]);
        p.putString("frnd", fb);
        for (int i = 0; i < 2; i++) {
            char key[8];
            snprintf(key, sizeof(key), "hpr%d", i);
            if (i < hostedCount)
                p.putString(key, hosted[i].body);
            else
                p.remove(key);
        }
        p.end();
    }
}

void OverlandModule::handleProfSet(const char *body, bool isLocal)
{
    if (!isLocal || !body || !*body)
        return; // owner-pushed only — never accepted off the air
    uint32_t subj = profSubjectOf(body);
    if (subj && subj != nodeDB->getNodeNum()) {
        int slot = -1;
        for (int i = 0; i < hostedCount; i++)
            if (hosted[i].subject == subj)
                slot = i;
        if (slot < 0)
            slot = hostedCount < 2 ? hostedCount++ : 0; // full: replace slot 0
        hosted[slot].subject = subj;
        strlcpy(hosted[slot].body, body, sizeof(hosted[slot].body));
        saveProfilePrefs();
        LOG_INFO("Outpost: hosted profile stored for %08x\n", subj);
        return;
    }
    // 0.9.31: never truncate silently — the store grew to 384, and if
    // a body still exceeds it the sender believes the save landed
    // (the ACK below still sends), so the loss must at least be on
    // the record. (Pre-0.9.31 the 208 cap could eat a body's tail —
    // m= rides last, rig= second-to-last in both encoders' order.)
    if (strlen(body) >= sizeof(profBody))
        LOG_WARN("Outpost: profile body truncated (%u >= %u)\n", (unsigned)strlen(body),
                 (unsigned)sizeof(profBody));
    strlcpy(profBody, body, sizeof(profBody));
    saveProfilePrefs();
    sendProfAck();
    LOG_INFO("Outpost: profile stored on radio\n");
    announceProfile(); // 0.9.23: a stored-profile change announces itself
}

void OverlandModule::handleProfCfg(const char *body, bool isLocal)
{
    if (!isLocal || !body)
        return;
    // Field parser (0.9.23): PROFCFG is comma-separated key=value, but
    // the fr=/rm= pick sets are themselves comma-separated lists, so a
    // naive split-on-comma destroys them. Fields are located by their
    // key at a boundary (body start or right after a comma); a value
    // runs until the next boundary key or end of body. aud=/med= values
    // never contain commas or key-like text; an fr= value is hex+commas
    // (",rm=" / ",aud=" / ",med=" can never appear inside it — 'r' is
    // not a hex digit and the others contain '='), an rm= value is
    // digits+commas (",fr=" can't appear — 'r' again). Absent fields
    // keep their stored values (the pre-0.9.23 semantics).
    static const char *keys[4] = {"aud=", "med=", "fr=", "rm="};
    const char *valAt[4] = {nullptr, nullptr, nullptr, nullptr};
    size_t valLen[4] = {0, 0, 0, 0};
    for (int k = 0; k < 4; k++) {
        size_t kl = strlen(keys[k]);
        const char *p = body;
        while (p && *p) {
            if (strncmp(p, keys[k], kl) == 0 && (p == body || p[-1] == ',')) {
                valAt[k] = p + kl;
                break;
            }
            p = strchr(p, ',');
            if (p)
                p++;
        }
    }
    for (int k = 0; k < 4; k++) {
        if (!valAt[k])
            continue;
        const char *end = body + strlen(body);
        for (int j = 0; j < 4; j++) {
            if (j == k || !valAt[j])
                continue;
            const char *keyStart = valAt[j] - strlen(keys[j]);
            if (keyStart > valAt[k] && keyStart - 1 < end)
                end = keyStart - 1; // the comma before the next key
        }
        valLen[k] = (size_t)(end - valAt[k]);
    }
    auto takeTier = [&](int k, char *out, size_t n) {
        if (!valAt[k])
            return;
        size_t c = valLen[k] < n - 1 ? valLen[k] : n - 1;
        memcpy(out, valAt[k], c);
        out[c] = '\0';
    };
    takeTier(0, profAud, sizeof(profAud));
    takeTier(1, profMedAud, sizeof(profMedAud));
    if (valAt[2]) { // fr= — csv of 8hex node numbers (may be empty = clear)
        profFrPickN = 0;
        const char *s = valAt[2];
        const char *end = valAt[2] + valLen[2];
        while (s < end && profFrPickN < 20) {
            uint32_t v;
            if ((size_t)(end - s) >= 8 && parseHex8(s, v))
                profFrPick[profFrPickN++] = v;
            const char *c = (const char *)memchr(s, ',', (size_t)(end - s));
            if (!c)
                break;
            s = c + 1;
        }
    }
    if (valAt[3]) { // rm= — csv of channel indexes (may be empty = clear)
        profRmPickN = 0;
        const char *s = valAt[3];
        const char *end = valAt[3] + valLen[3];
        while (s < end && profRmPickN < 8) {
            profRmPick[profRmPickN++] = (uint8_t)strtoul(s, nullptr, 10);
            const char *c = (const char *)memchr(s, ',', (size_t)(end - s));
            if (!c)
                break;
            s = c + 1;
        }
    }
    saveProfilePrefs();
    sendProfAck();
}

void OverlandModule::profFrCsv(char *out, size_t n) const
{
    size_t o = 0;
    out[0] = '\0';
    for (uint8_t i = 0; i < profFrPickN && o + 10 < n; i++)
        o += snprintf(out + o, n - o, "%s%08x", i ? "," : "", profFrPick[i]);
}

void OverlandModule::profRmCsv(char *out, size_t n) const
{
    size_t o = 0;
    out[0] = '\0';
    for (uint8_t i = 0; i < profRmPickN && o + 4 < n; i++)
        o += snprintf(out + o, n - o, "%s%u", i ? "," : "", profRmPick[i]);
}

void OverlandModule::setFrndListShared(bool on)
{
    if (frndShare == on)
        return;
    frndShare = on;
    saveProfilePrefs();
}

void OverlandModule::handleFrndSet(const char *body, bool isLocal)
{
    if (!isLocal)
        return;
    parseFriends(body ? body : "");
    saveProfilePrefs();
}

void OverlandModule::handleFrndListReq(const meshtastic_MeshPacket &mp)
{
    // OVL1:FRNDLIST? (0.9.23 firmware side, batch item 7): answer with
    // the names-only body the clients defined in app 0.9.45 —
    // "mut=<0|1>;<short>=<long>;…" over OUR stored friend set (the
    // FRNDSET a client pushed, or the deck's own). mut=1 when the
    // requester is itself in the set. Sharing is opt-in (frndShare,
    // default OFF): an unanswered request is the privacy-preserving
    // outcome, and clients already render "not shared" for silence.
    if (!frndShare)
        return;
    uint32_t from = getFrom(&mp);
    char body[400];
    bool mut = false;
    for (uint8_t i = 0; i < friendCount; i++)
        if (friendNums[i] == from)
            mut = true;
    int n = snprintf(body, sizeof(body), "OVL1:FRNDLIST:mut=%d", mut ? 1 : 0);
    for (uint8_t i = 0; i < friendCount && n < (int)sizeof(body) - 44; i++) {
        auto *nd = nodeDB->getMeshNode(friendNums[i]);
        if (!nd || !nd->has_user)
            continue;
        char sh[24] = {0}, lg[40] = {0};
        strlcpy(sh, nd->user.short_name, sizeof(sh));
        strlcpy(lg, nd->user.long_name, sizeof(lg));
        for (char *p = sh; *p; p++)
            if (*p == ';' || *p == '=')
                *p = ' ';
        for (char *p = lg; *p; p++)
            if (*p == ';' || *p == '=')
                *p = ' ';
        n += snprintf(body + n, sizeof(body) - n, ";%s=%s", sh, lg);
    }
    sendOvl(body, from, mp.channel);
}

void OverlandModule::frndListStore(uint32_t num, const char *body)
{
    int slot = -1, oldest = 0;
    for (int i = 0; i < 6; i++) {
        if (frndLists[i].num == num) {
            slot = i;
            break;
        }
        if (frndLists[i].atMs < frndLists[oldest].atMs)
            oldest = i;
    }
    if (slot < 0)
        slot = oldest;
    frndLists[slot].num = num;
    strlcpy(frndLists[slot].body, body, sizeof(frndLists[slot].body));
    frndLists[slot].atMs = millis();
    frndListChanges++;
}

const char *OverlandModule::frndListBody(uint32_t num) const
{
    for (int i = 0; i < 6; i++)
        if (frndLists[i].num == num && frndLists[i].body[0])
            return frndLists[i].body;
    return nullptr;
}

void OverlandModule::handleProfRequest(const meshtastic_MeshPacket &mp, const char *body)
{
    uint32_t target;
    if (!body || !parseHex8(body, target))
        return;
    uint32_t from = getFrom(&mp);
    bool mine = (target == nodeDB->getNodeNum());
    const char *stored = nullptr;
    if (mine)
        stored = hasStoredProfile() ? profBody : nullptr;
    else
        for (int i = 0; i < hostedCount; i++)
            if (hosted[i].subject == target)
                stored = hosted[i].body;
    if (!stored)
        return;
    if (!tierAllows(profAud, mp.channel, from)) {
        if (mine && strcmp(profAud, "ASK") == 0) {
            profReqCount++;
            lastProfReqFrom = from;
            LOG_INFO("Outpost: profile request logged (ASK) from %08x\n", from);
        }
        return;
    }
    char served[sizeof(profBody) + 24];
    if (tierAllows(profMedAud, mp.channel, from))
        strlcpy(served, stored, sizeof(served));
    else
        stripMedical(stored, served, sizeof(served));
    // 0.9.23: the served body carries THIS firmware's version in v= —
    // a client-pushed body may predate the flash or carry a stale v=.
    // v= is envelope metadata (excluded from the clients' PROF hash),
    // and the stored body / PROFACK hash are deliberately untouched.
    injectVersion(served, served, sizeof(served));
    char full[sizeof(profBody) + 64];
    snprintf(full, sizeof(full), "OVL1:PROF:!%08x>:%s", target, served);
    sendOvl(full, from, mp.channel);
}

void OverlandModule::injectVersion(const char *in, char *out, size_t outLen)
{
#ifdef OUTPOST_VERSION
    const char *ver = OUTPOST_VERSION;
#else
    const char *ver = "";
#endif
    if (!ver || !*ver) {
        if (out != in)
            strlcpy(out, in, outLen);
        return;
    }
    // Pair-wise rebuild (';' separated — never split on ','): an
    // existing v= pair is replaced in place, otherwise v= is appended.
    char tmp[280];
    size_t o = 0;
    bool seen = false;
    const char *p = in;
    while (*p && o + 1 < sizeof(tmp)) {
        const char *semi = strchr(p, ';');
        size_t plen = semi ? (size_t)(semi - p) : strlen(p);
        bool isV = (plen >= 2 && p[0] == 'v' && p[1] == '=');
        if (o > 0 && o + 1 < sizeof(tmp))
            tmp[o++] = ';';
        if (isV) {
            seen = true;
            int w = snprintf(tmp + o, sizeof(tmp) - o, "v=%s", ver);
            o += (w > 0) ? (size_t)w : 0;
        } else {
            size_t c = plen < (sizeof(tmp) - 1 - o) ? plen : (sizeof(tmp) - 1 - o);
            memcpy(tmp + o, p, c);
            o += c;
        }
        if (!semi)
            break;
        p = semi + 1;
    }
    if (!seen && o + 1 < sizeof(tmp)) {
        int w = snprintf(tmp + o, sizeof(tmp) - o, "%sv=%s", o ? ";" : "", ver);
        o += (w > 0) ? (size_t)w : 0;
    }
    tmp[o < sizeof(tmp) ? o : sizeof(tmp) - 1] = '\0';
    strlcpy(out, tmp, outLen);
}

void OverlandModule::announceProfile()
{
    // Broadcast announce (0.9.23, batch item 4): the non-medical body
    // in the module's own serve form, v= refreshed, on channel 0 —
    // plus a fresh NodeInfo so the Meshtastic identity (owner name)
    // travels with it. Before this, a deck NEVER announced: other
    // nodes rendered it under its raw !id with no role (item 15)
    // until someone explicitly asked with PROF?.
    if (!hasStoredProfile())
        return;
    char served[sizeof(profBody) + 24];
    stripMedical(profBody, served, sizeof(served));
    injectVersion(served, served, sizeof(served));
    char full[sizeof(profBody) + 64];
    snprintf(full, sizeof(full), "OVL1:PROF:!%08x>:%s", nodeDB->getNodeNum(), served);
    sendOvl(full, 0xFFFFFFFF, 0);
    if (nodeInfoModule)
        nodeInfoModule->sendOurNodeInfo();
    LOG_INFO("Outpost: profile announced\n");
}

/* ---- received profiles: intake + cache (0.9.21) -------------------------
   The Nov 7 diagnosis: handleReceived dispatched PROFSET / PROFCFG /
   FRNDSET / PROF? but had NO branch for incoming PROF: serves or
   PROFH: announces — an overheard profile evaporated, so the deck's
   Nodes list and Node Detail could only render the radio's own
   stored profile. The cache below is RAM-only (feed/DM discipline):
   bounded, keyed by node number, LRU-evicted. No new wire traffic is
   originated here — a stale mark is display state; re-requesting a
   profile stays the UI's PROF? path, exactly as the protocol has it. */

void OverlandModule::profHashableForm(const char *in, char *out, size_t outLen)
{
    // Pair-wise rebuild without the m= / rig= / v= pairs — the PROFH
    // hash form (docs/PROTOCOL.md: FNV-1a over the non-medical
    // encoding with rig= and v= excluded like m=). NOT the PROFACK
    // form: sendProfAck hashes the stripMedical output and that path
    // is deliberately untouched. Same separator guard as stripMedical:
    // bodies are ';'-separated, never split on ','.
    // 0.9.27: the operators key (op=, mutual-confirmation counterpart
    // of rig=) is deliberately NOT dropped here, unlike rig=. Firmware
    // that predates op= does not drop it either (it is an ordinary
    // pair to them), so dropping it only here would make 0.9.27 and
    // older nodes compute different hashes for the same body and mark
    // each other's profiles stale forever. Keeping op= in the hash
    // also means an operators-only edit re-announces as a hash change,
    // so peers refetch and crew confirmation propagates.
    size_t o = 0;
    const char *p = in;
    while (*p && o + 1 < outLen) {
        const char *semi = strchr(p, ';');
        size_t plen = semi ? (size_t)(semi - p) : strlen(p);
        const char *eq = (const char *)memchr(p, '=', plen);
        size_t klen = eq ? (size_t)(eq - p) : plen;
        bool drop = (klen == 1 && p[0] == 'm') || (klen == 1 && p[0] == 'v') ||
                    (klen == 3 && strncmp(p, "rig", 3) == 0);
        if (!drop) {
            if (o > 0 && o + 1 < outLen)
                out[o++] = ';';
            size_t c = plen < (outLen - 1 - o) ? plen : (outLen - 1 - o);
            memcpy(out + o, p, c);
            o += c;
        }
        if (!semi)
            break;
        p = semi + 1;
    }
    out[o] = '\0';
}

OverlandModule::RecvProf *OverlandModule::recvProfFind(uint32_t num)
{
    for (uint8_t i = 0; i < recvProfN; i++)
        if (recvProfs[i].num == num)
            return &recvProfs[i];
    return nullptr;
}

void OverlandModule::recvProfStore(uint32_t num, const char *body)
{
    RecvProf *rp = recvProfFind(num);
    if (!rp) {
        if (recvProfN < RECVPROF_MAX) {
            rp = &recvProfs[recvProfN++];
        } else {
            rp = &recvProfs[0]; // evict the least recently heard
            for (uint8_t i = 1; i < recvProfN; i++)
                if (recvProfs[i].atMs < rp->atMs)
                    rp = &recvProfs[i];
        }
        rp->num = num;
        rp->annHash[0] = '\0';
    }
    strlcpy(rp->body, body, sizeof(rp->body));
    char form[sizeof(rp->body)];
    profHashableForm(rp->body, form, sizeof(form));
    profHashHex(form, rp->hash);
    rp->atMs = millis();
    recvProfChanges++;
    LOG_INFO("Outpost: profile cached for %08x\n", num);
}

void OverlandModule::handleReceivedProfile(const meshtastic_MeshPacket &mp, const char *body)
{
    // body: what follows "PROF:". Two subject-prefix shapes are in
    // the wild — PROTOCOL's "<!hex>:" and this module's own serve
    // form "!hex>:" — then the ';'-separated kv body. Without a
    // prefix, a for= pair (hosted serve) or the sender names the
    // subject.
    if (!body || !*body)
        return;
    uint32_t subject = 0;
    const char *b = body;
    if (b[0] == '!' || b[0] == '<') {
        const char *hex = b + 1;
        if (b[0] == '<') {
            if (hex[0] != '!')
                return;
            hex++;
        }
        uint32_t v;
        if (parseHex8(hex, v) && hex[8] == '>' && hex[9] == ':') {
            subject = v;
            b = hex + 10;
        }
    }
    if (!subject)
        subject = profSubjectOf(b);
    if (!subject)
        subject = getFrom(&mp);
    if (subject == nodeDB->getNodeNum())
        return; // our own serve looped back — the stored profile is the truth
    if (!*b)
        return;
    recvProfStore(subject, b);
}

void OverlandModule::handleProfAnnounce(const meshtastic_MeshPacket &mp, const char *body)
{
    // body: what follows "PROFH:" — the 8-hex FNV-1a hash of the
    // SENDER's non-medical profile encoding. Record it; the cached
    // body (if any) reads stale while the announced hash disagrees.
    uint32_t v;
    if (!body || !parseHex8(body, v))
        return;
    uint32_t from = getFrom(&mp);
    if (from == nodeDB->getNodeNum())
        return;
    RecvProf *rp = recvProfFind(from);
    if (!rp) {
        if (recvProfN >= RECVPROF_MAX)
            return; // full of bodies — worth more than a bare hash
        rp = &recvProfs[recvProfN++];
        rp->num = from;
        rp->body[0] = '\0';
        rp->hash[0] = '\0';
    }
    char h[9];
    snprintf(h, sizeof(h), "%08x", v);
    if (strcmp(rp->annHash, h) != 0) {
        strlcpy(rp->annHash, h, sizeof(rp->annHash));
        rp->atMs = millis();
        recvProfChanges++;
    }
}

const char *OverlandModule::recvProfileBody(uint32_t num) const
{
    for (uint8_t i = 0; i < recvProfN; i++)
        if (recvProfs[i].num == num && recvProfs[i].body[0])
            return recvProfs[i].body;
    return nullptr;
}

const char *OverlandModule::recvProfileBodyAt(uint8_t idx, uint32_t *numOut) const
{
    if (idx >= recvProfN || !recvProfs[idx].body[0])
        return nullptr;
    if (numOut)
        *numOut = recvProfs[idx].num;
    return recvProfs[idx].body;
}

bool OverlandModule::recvProfileStale(uint32_t num) const
{
    for (uint8_t i = 0; i < recvProfN; i++)
        if (recvProfs[i].num == num)
            return recvProfs[i].annHash[0] && recvProfs[i].hash[0] &&
                   strcasecmp(recvProfs[i].annHash, recvProfs[i].hash) != 0;
    return false;
}

void OverlandModule::handleMetaRequest(const meshtastic_MeshPacket &mp, const char *body)
{
    // OVL1:META? — firmware version reporting (0.9.11). Stock remote paths
    // can't serve this (AdminModule's get_device_metadata is admin-gated),
    // so the module answers itself, client attached or not. The body is
    // empty (the request was addressed to this radio) or "<!hex>" naming
    // the target, mirroring PROF?; a named request for another node stays
    // unanswered. Reply: OVL1:META:<DeviceMetadata firmware stamp>.
    if (body && body[0] != '\0') {
        uint32_t target;
        if (strncmp(body, "<!", 2) != 0 || !parseHex8(body + 2, target))
            return;
        if (target != nodeDB->getNodeNum())
            return;
    }
    char full[48];
    snprintf(full, sizeof(full), "OVL1:META:%s", getDeviceMetadata().firmware_version);
    sendOvl(full, getFrom(&mp), mp.channel);
}

uint32_t OverlandModule::sendOvl(const char *body, uint32_t dest, uint8_t channel)
{
    // Unsolicited send: allocDataPacket() (from SinglePortModule) pre-inits a
    // fresh packet with portnum = PRIVATE_APP. allocReply() is NOT suitable
    // here — it only returns a packet while handling an incoming request.
    meshtastic_MeshPacket *p = allocDataPacket();
    if (!p)
        return 0;
    size_t len = strlen(body);
    if (len >= sizeof(p->decoded.payload.bytes))
        len = sizeof(p->decoded.payload.bytes) - 1;
    memcpy(p->decoded.payload.bytes, body, len);
    p->decoded.payload.size = len;
    p->to = dest; // 0xFFFFFFFF = NODENUM_BROADCAST by default
    p->channel = channel;
    p->want_ack = false;
    uint32_t id = p->id; // assigned at alloc; read before sendToMesh frees it
    p->priority = meshtastic_MeshPacket_Priority_DEFAULT;
    // DIAG915: sendToMesh runs the whole send synchronously in the caller's
    // task (loopback module dispatch + encode + radio enqueue).
    LOG_INFO("DIAG915 sendOvl> dest=%08x ch=%u id=%u", dest, channel, id);
    service->sendToMesh(p, RX_SRC_LOCAL, true); // ccToPhone so the app sees it
    LOG_INFO("DIAG915 sendOvl< id=%u", id);
    return id;
}

bool OverlandModule::getMyLatLon(double &lat, double &lon)
{
    if (localPosition.latitude_i == 0 && localPosition.longitude_i == 0)
        return false; // no fix yet
    lat = localPosition.latitude_i / 1e7;
    lon = localPosition.longitude_i / 1e7;
    return true;
}

uint8_t OverlandModule::convoyChannel()
{
    // First enabled secondary channel (1-7) with a name = the convoy channel.
    for (uint8_t i = 1; i < 8; i++) {
        meshtastic_Channel &ch = channels.getByIndex(i);
        if (ch.role == meshtastic_Channel_Role_SECONDARY && ch.settings.name[0] != '\0')
            return i;
    }
    return 0;
}

const char *OverlandModule::convoyName()
{
    uint8_t ch = convoyChannel();
    if (ch == 0)
        return nullptr;
    return channels.getByIndex(ch).settings.name;
}

// ---------- rooms (0.8.0) ----------

// Room-category codes (persisted per channel slot in NVS). Codes 1-3 are
// the original 0.8.0 assignments and never change meaning; 4-12 extend the
// table to the full canonical category set (console/app parity, 0.9.11).
// Code 0 = unset: reads as GENERAL, the locked cross-client fallback for
// an absent category (console 0.9.70 / app 0.9.32).
static const char *catFromCode(uint8_t code)
{
    switch (code) {
    case 1:
        return "CONVOY";
    case 2:
        return "BASECAMP";
    case 3:
        return "TRAIL";
    case 4:
        return "GENERAL";
    case 5:
        return "LOCAL";
    case 6:
        return "OUTPOST";
    case 7:
        return "EVENT";
    case 8:
        return "HUNTING";
    case 9:
        return "EXPEDITION";
    case 10:
        return "RESCUE";
    case 11:
        return "FLEET";
    case 12:
        return "FLOTILLA";
    default:
        return "GENERAL"; // 0 (unset) and anything unrecognized
    }
}

static uint8_t codeFromCat(const char *cat)
{
    if (!cat)
        return 0;
    static const char *names[] = {"",        "CONVOY", "BASECAMP", "TRAIL",  "GENERAL", "LOCAL", "OUTPOST",
                                  "EVENT",   "HUNTING", "EXPEDITION", "RESCUE", "FLEET",  "FLOTILLA"};
    for (uint8_t i = 1; i < sizeof(names) / sizeof(names[0]); i++)
        if (strcmp(cat, names[i]) == 0)
            return i;
    return 0; // unrecognized -> unset -> reads back as GENERAL
}

const char *OverlandModule::roomCategory(uint8_t idx) const
{
    if (idx > 7)
        return "GENERAL";
    return catFromCode(roomCatCode[idx]);
}

bool OverlandModule::slotFree(uint8_t idx) const
{
    if (idx < 1 || idx > 7)
        return false;
    return channels.getByIndex(idx).role == meshtastic_Channel_Role_DISABLED;
}

uint8_t OverlandModule::firstFreeSlot() const
{
    for (uint8_t i = 1; i < 8; i++)
        if (slotFree(i))
            return i;
    return 0;
}

void OverlandModule::storeRoomCat(uint8_t idx, const char *cat)
{
    if (idx < 1 || idx > 7)
        return;
    uint8_t before = roomCatCode[idx];
    roomCatCode[idx] = codeFromCat(cat);
    OutpostPrefs p;
    if (p.begin("outpost", false)) {
        char key[8];
        snprintf(key, sizeof(key), "cat%u", idx);
        p.putString(key, catFromCode(roomCatCode[idx]));
        p.end();
    }
    // Room category in the protocol (0.9.28, Decision 6): a real
    // change is announced on the room channel so every member's deck
    // files the same category. Change-gated — re-filing the value we
    // already hold (including our own loopback) never re-announces.
    if (roomCatCode[idx] != before && !slotFree(idx))
        sendRoomCat(idx);
}

// OVL1:RCAT:<CAT> on the room's own channel (0.9.28, Decision 6).
void OverlandModule::sendRoomCat(uint8_t idx)
{
    if (idx < 1 || idx > 7)
        return;
    char body[40];
    snprintf(body, sizeof(body), "OVL1:RCAT:%s", roomCategory(idx));
    sendOvl(body, 0xFFFFFFFF, idx);
}

// One-time 0.9.28 boot migrations (runOnce, first tick).
void OverlandModule::bootMigrations()
{
    // AUTOMATIC DEVICE TELEMETRY ON BY DEFAULT (0.9.28 head item):
    // every Outpost node broadcasts its device telemetry (battery,
    // voltage, channel utilization, airtime) on the stock cadence, so
    // the fleet's passive nodes show battery in the clients without
    // anyone visiting each node to flip a hidden stock setting. This
    // one-time migration turns it ON for the existing fleet at first
    // 0.9.28 boot; the "telinit" flag then makes any later deliberate
    // user OFF permanent — the migration never runs again. Device
    // metrics only: position stays under the GPS privacy ladder and
    // the environment/power/health telemetry families stay opt-in.
    // The interval follows stock: an unset interval is stamped 1800
    // so the deck's Telemetry screen shows the real cadence (stock's
    // Default machinery resolves 0 to the same 1800 s).
    OutpostPrefs p;
    if (p.begin("outpost", false)) {
        if (!p.getBool("telinit", false)) {
            moduleConfig.telemetry.device_telemetry_enabled = true;
            if (moduleConfig.telemetry.device_update_interval == 0)
                moduleConfig.telemetry.device_update_interval = 1800;
            nodeDB->saveToDisk(SEGMENT_MODULECONFIG);
            p.putBool("telinit", true);
            LOG_INFO("Outpost: automatic device telemetry enabled (one-time 0.9.28 migration)\n");
        }
#if defined(ARCH_ESP32)
        // ENVIRONMENT TELEMETRY AUTO-ENABLE (0.9.31): the 0.9.28
        // migration left environment measurement opt-in, and the
        // environment module gates even its I2C sensor scan on that
        // flag — so a sensor plugged into a node (field case: an
        // AHT20 on the Indicator, 2026-11-18) was never detected at
        // all until the owner found a hidden stock toggle. Probe the
        // known sensor addresses once: if one answers and measurement
        // is off, turn it on, save, and stamp "envinit" so a later
        // deliberate OFF is permanent (telinit discipline). No sensor
        // -> no stamp, so later boots keep probing for an
        // attach-later sensor. The saved flag makes the module's own
        // boot scan register the sensor; that scan may already have
        // run this boot, in which case readings start next boot.
        if (!p.getBool("envinit", false)) {
            if (moduleConfig.telemetry.environment_measurement_enabled) {
                p.putBool("envinit", true);
            } else {
                static const uint8_t envAddr[] = {0x38, 0x40, 0x44, 0x45, 0x5C, 0x5D, 0x62, 0x76, 0x77};
                for (size_t i = 0; i < sizeof(envAddr); i++) {
                    Wire.beginTransmission(envAddr[i]);
                    if (Wire.endTransmission() == 0) {
                        moduleConfig.telemetry.environment_measurement_enabled = true;
                        nodeDB->saveToDisk(SEGMENT_MODULECONFIG);
                        p.putBool("envinit", true);
                        LOG_INFO("Outpost: environment sensor at 0x%02x - environment telemetry enabled "
                                 "(one-time 0.9.31 migration)\n",
                                 envAddr[i]);
                        break;
                    }
                }
            }
        }
#endif
        p.end();
    }
}

// Base64 encode (standard or URL-safe alphabet, always with padding) —
// matches the companion app's android.util.Base64 output for these sizes.
static size_t b64Encode(char *out, size_t outLen, const uint8_t *in, size_t inLen, bool urlSafe)
{
    static const char stdTab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    static const char urlTab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    const char *tab = urlSafe ? urlTab : stdTab;
    size_t need = ((inLen + 2) / 3) * 4 + 1;
    if (outLen < need)
        return 0;
    size_t o = 0;
    for (size_t i = 0; i < inLen; i += 3) {
        uint32_t v = in[i] << 16;
        int rem = inLen - i;
        if (rem > 1)
            v |= in[i + 1] << 8;
        if (rem > 2)
            v |= in[i + 2];
        out[o++] = tab[(v >> 18) & 63];
        out[o++] = tab[(v >> 12) & 63];
        out[o++] = rem > 1 ? tab[(v >> 6) & 63] : '=';
        out[o++] = rem > 2 ? tab[v & 63] : '=';
    }
    out[o] = '\0';
    return o;
}

bool OverlandModule::createRoom(const char *name, const char *cat, bool isPublic, uint8_t slot,
                                char *inviteOut, size_t inviteLen)
{
    if (!name || !inviteOut || inviteLen == 0)
        return false;
    if (!slotFree(slot)) {
        LOG_INFO("Outpost: createRoom failed — slot %u not free\n", slot);
        return false;
    }
    // Sanitize the room name: printable ASCII, no '"' or '\' (it goes into
    // JSON unescaped, mirroring the app's field hygiene). Cap 24 like the app.
    char clean[25];
    size_t j = 0;
    for (size_t i = 0; name[i] && j < sizeof(clean) - 1; i++) {
        char c = name[i];
        if (c >= 0x20 && c < 0x7f && c != '"' && c != '\\')
            clean[j++] = c;
    }
    clean[j] = '\0';
    // trim trailing spaces
    while (j > 0 && clean[j - 1] == ' ')
        clean[--j] = '\0';
    if (clean[0] == '\0')
        return false;

    // PSK: public = 1-byte 0x01 default-key shorthand; private = 32 random bytes.
    uint8_t psk[32];
    size_t pskLen;
    if (isPublic) {
        psk[0] = 0x01;
        pskLen = 1;
    } else {
        pskLen = 32;
#if defined(ARCH_ESP32)
        for (size_t i = 0; i < pskLen; i += 4) {
            uint32_t r = esp_random();
            memcpy(psk + i, &r, pskLen - i < 4 ? pskLen - i : 4);
        }
#else
        for (size_t i = 0; i < pskLen; i++)
            psk[i] = (uint8_t)random(256);
#endif
    }

    // Write the channel through the same path AdminModule uses for
    // set_channel: setChannel -> onConfigChanged -> reloadConfig(disk save).
    meshtastic_Channel ch = {};
    ch.index = slot;
    ch.has_settings = true;
    ch.role = meshtastic_Channel_Role_SECONDARY;
    // Channel names on-device are capped at 11 chars (name[12]); the full
    // room name (<=24) still travels in the invite code.
    strncpy(ch.settings.name, clean, 11);
    ch.settings.psk.size = pskLen;
    memcpy(ch.settings.psk.bytes, psk, pskLen);
    // 0.9.18: createRoom runs on the caller's task — from the deck UI
    // that is the LVGL task, and the channel commit is the same flash
    // class as every SETUP save, so it rides the cfg queue and lands at
    // the next drain (a scheduler pass away). The invite below is
    // computed from the request itself, not from the committed state,
    // so it is unaffected by the deferral.
    uint8_t catCode = codeFromCat(cat);
    if (!queueCfgRoomChannel(ch, slot, catCode))
        return false;

    // Invite: OUTPOST: + base64url(JSON{name, idx, psk(std b64), pub, cat})
    char pskB64[48];
    if (b64Encode(pskB64, sizeof(pskB64), psk, pskLen, false) == 0)
        return false;
    char json[160];
    int jl = snprintf(json, sizeof(json), "{\"name\":\"%s\",\"idx\":%u,\"psk\":\"%s\",\"pub\":%s,\"cat\":\"%s\"}",
                      clean, slot, pskB64, isPublic ? "true" : "false", catFromCode(catCode));
    if (jl <= 0 || (size_t)jl >= sizeof(json))
        return false;
    char env[224];
    if (b64Encode(env, sizeof(env), (const uint8_t *)json, (size_t)jl, true) == 0)
        return false;
    int il = snprintf(inviteOut, inviteLen, "OUTPOST:%s", env);
    if (il <= 0 || (size_t)il >= inviteLen)
        return false;
    tripLog("ROOM", clean);
    LOG_INFO("Outpost: room '%s' [%s] created on channel %u (%s)\n", clean, catFromCode(catCode),
             slot, isPublic ? "public" : "private");
    return true;
}

bool OverlandModule::inviteForChannel(uint8_t idx, char *inviteOut, size_t inviteLen)
{
    // 0.9.23 item 2 (Share Room): rebuild the createRoom envelope from
    // the live channel. The on-device channel name is the 11-char
    // truncated form — that is what a joiner gets as the room name,
    // matching what the radio itself calls the room everywhere else.
    if (!inviteOut || inviteLen == 0 || idx >= 8)
        return false;
    const auto &ch = channels.getByIndex(idx);
    if (idx > 0 && ch.role == meshtastic_Channel_Role_DISABLED)
        return false;
    if (!ch.has_settings || ch.settings.psk.size == 0)
        return false;
    bool isPublic = ch.settings.psk.size <= 1;
    char pskB64[48];
    if (b64Encode(pskB64, sizeof(pskB64), ch.settings.psk.bytes, ch.settings.psk.size, false) == 0)
        return false;
    char json[160];
    int jl = snprintf(json, sizeof(json), "{\"name\":\"%s\",\"idx\":%u,\"psk\":\"%s\",\"pub\":%s,\"cat\":\"%s\"}",
                      ch.settings.name, idx, pskB64, isPublic ? "true" : "false", roomCategory(idx));
    if (jl <= 0 || (size_t)jl >= sizeof(json))
        return false;
    char env[224];
    if (b64Encode(env, sizeof(env), (const uint8_t *)json, (size_t)jl, true) == 0)
        return false;
    int il = snprintf(inviteOut, inviteLen, "OUTPOST:%s", env);
    return il > 0 && (size_t)il < inviteLen;
}

// ---------- UI-driven actions ----------

void OverlandModule::armSos()
{
    if (sosActive)
        return;
    sosActive = true;
    lastSosTx = 0; // transmit immediately in runOnce
    tripLog("SOS_ARM", "");
    LOG_INFO("Outpost: SOS ARMED from UI\n");
}

void OverlandModule::cancelSos()
{
    if (!sosActive)
        return;
    sosActive = false;
    // 0.9.17: called from the LVGL task — the state flip above is the
    // immediate part; the cancel packet rides the outbox (channel 0,
    // matching the beacon) instead of committing synchronously here.
    OutboxEntry e;
    e.kind = OB_RAW;
    e.dest = 0xFFFFFFFF;
    e.channel = 0;
    strlcpy(e.text, "OVL1:SOS_CANCEL", sizeof(e.text));
    obEnqueue(e);
    tripLog("SOS_CANCEL", "");
    LOG_INFO("Outpost: SOS cancelled from UI\n");
}

void OverlandModule::sendCheckin()
{
    // 0.9.17: UI-called — queue the OVL1:OK like every other UI send.
    OutboxEntry e;
    e.kind = OB_RAW;
    e.dest = 0xFFFFFFFF;
    e.channel = convoyChannel();
    strlcpy(e.text, "OVL1:OK", sizeof(e.text));
    obEnqueue(e);
    tripLog("CHECKIN", "");
    LOG_INFO("Outpost: check-in sent\n");
}

void OverlandModule::setCrumbEnabled(bool on)
{
    crumbEnabled = on;
    if (on)
        lastCrumbTx = 0;
    LOG_INFO("Outpost: breadcrumbs %s\n", on ? "enabled" : "disabled");
}

void OverlandModule::setCheckinInterval(uint8_t minutes)
{
    // Clamp to the supported set: 0=off, else 30/60/120.
    if (minutes != 0 && minutes != 30 && minutes != 60 && minutes != 120)
        return;
    checkinIntervalMin = minutes;
    lastCheckinTx = 0;
    // 0.9.18: the only caller is the deck UI (LVGL task) — the persist
    // rides the cfg queue like every other SETUP commit. Fall back to
    // the direct write only if the queue is somehow full.
    if (!queueCfgPrefsModule())
        savePrefs();
    LOG_INFO("Outpost: check-in interval %u min\n", minutes);
}

// ---------- trip log (SD card CSV) ----------

void OverlandModule::tripLog(const char *event, const char *detail)
{
#if defined(HAS_SDCARD)
    static bool sdFailed = false;
    if (sdFailed)
        return;
    double lat = 0, lon = 0;
    getMyLatLon(lat, lon);
    uint32_t t = getTime(); // epoch seconds, 0 if no time yet
    char line[160];
    snprintf(line, sizeof(line), "%u,%.6f,%.6f,%s,%s\n", t, lat, lon, event, detail ? detail : "");
    // Lazily ensure the directory exists; skip silently if SD is absent.
    File f = SD.open("/outpost/triplog.csv", FILE_APPEND);
    if (!f) {
        SD.mkdir("/outpost");
        f = SD.open("/outpost/triplog.csv", FILE_APPEND);
    }
    if (!f) {
        sdFailed = true; // don't spam; retry next boot
        return;
    }
    f.print(line);
    f.close();
#else
    (void)event;
    (void)detail;
#endif
}

// ---------- waypoints ----------

static bool validCat(const char *cat)
{
    static const char *cats[] = {"CAMP", "WATER", "FUEL", "VIEW", "HAZ", "GEN", nullptr};
    for (int i = 0; cats[i]; i++)
        if (strcmp(cat, cats[i]) == 0)
            return true;
    return false;
}

void OverlandModule::storeWaypoint(uint32_t from, double lat, double lon, const char *name, const char *cat)
{
    Waypoint w;
    strncpy(w.name, name, sizeof(w.name) - 1);
    w.name[sizeof(w.name) - 1] = '\0';
    strncpy(w.cat, (cat && validCat(cat)) ? cat : "GEN", sizeof(w.cat) - 1);
    w.cat[sizeof(w.cat) - 1] = '\0';
    w.lat = lat;
    w.lon = lon;
    w.from = from;
    if (waypointCount < MAX_WAYPOINTS) {
        waypoints[waypointCount++] = w;
    } else {
        // ring: overwrite oldest
        memmove(&waypoints[0], &waypoints[1], sizeof(Waypoint) * (MAX_WAYPOINTS - 1));
        waypoints[MAX_WAYPOINTS - 1] = w;
    }
    char detail[48];
    snprintf(detail, sizeof(detail), "%s [%s]", w.name, w.cat);
    tripLog("WAYPOINT", detail);
    LOG_INFO("Outpost: stored waypoint '%s' [%s] (%.6f, %.6f) from %08x\n", w.name, w.cat, lat, lon, from);
}

void OverlandModule::handleWaypoint(const meshtastic_MeshPacket &mp, const char *body)
{
    // body: OVL1:WP:<lat>,<lon>,<name>[,<CAT>]
    double lat, lon;
    char name[24] = {0};
    char cat[8] = {0};
    const char *p = body + OVL_MAGIC_LEN + 3;
    int n = sscanf(p, "%lf,%lf,%23[^,\n],%7s", &lat, &lon, name, cat);
    if (n >= 3) {
        storeWaypoint(getFrom(&mp), lat, lon, name, n == 4 ? cat : "GEN");
    }
}

// ---------- polls ----------

OverlandModule::Poll *OverlandModule::findPoll(const char *id)
{
    for (uint8_t i = 0; i < pollCount; i++)
        if (strncmp(polls[i].id, id, sizeof(polls[i].id)) == 0)
            return &polls[i];
    return nullptr;
}

void OverlandModule::storePoll(uint32_t from, const char *id, const char *question,
                               const char * const options[], uint8_t optCount, uint8_t channel)
{
    if (findPoll(id))
        return; // already have it
    Poll *pl;
    if (pollCount < MAX_POLLS) {
        pl = &polls[pollCount++];
    } else {
        // ring: overwrite oldest
        memmove(&polls[0], &polls[1], sizeof(Poll) * (MAX_POLLS - 1));
        pl = &polls[MAX_POLLS - 1];
    }
    memset(pl, 0, sizeof(*pl));
    strncpy(pl->id, id, sizeof(pl->id) - 1);
    strncpy(pl->question, question, sizeof(pl->question) - 1);
    pl->optCount = optCount > 4 ? 4 : optCount;
    for (uint8_t i = 0; i < pl->optCount; i++)
        strncpy(pl->options[i], options[i], sizeof(pl->options[i]) - 1);
    pl->from = from;
    pl->seenAt = millis();
    pl->channel = channel;
    // A POLLX that beat its POLL here was parked: apply it, anchored at
    // this poll's arrival (closest known point to its creation).
    for (auto &pe : pendingExp) {
        if (pe.minutes && strncmp(pe.id, pl->id, sizeof(pl->id)) == 0) {
            pl->expiresMs = pl->seenAt + (uint32_t)pe.minutes * 60000UL;
            pe.minutes = 0;
            break;
        }
    }
    pollChanges++;
    LOG_INFO("Outpost: stored poll %s (%u options) from %08x\n", pl->id, pl->optCount, from);
}

bool OverlandModule::pollExpired(const Poll &pl) const
{
    // Unsigned subtraction: correct across millis() wrap for spans < 24.8d.
    return pl.expiresMs != 0 && (int32_t)(millis() - pl.expiresMs) >= 0;
}

uint8_t OverlandModule::activePollCount(uint8_t channel) const
{
    uint8_t n = 0;
    for (uint8_t i = 0; i < pollCount; i++)
        if (polls[i].channel == channel && !pollExpired(polls[i]))
            n++;
    return n;
}

void OverlandModule::handlePollX(const char *body)
{
    // body: OVL1:POLLX:<id>:<minutes>
    const char *p = body + OVL_MAGIC_LEN + 6;
    char id[8] = {0};
    unsigned minutes = 0;
    if (sscanf(p, "%7[^:]:%u", id, &minutes) != 2 || minutes == 0 || minutes > 10080)
        return;
    Poll *pl = findPoll(id);
    if (pl) {
        if (!pl->expiresMs) {
            pl->expiresMs = pl->seenAt + (uint32_t)minutes * 60000UL;
            pollChanges++;
        }
        return;
    }
    // POLL not seen yet — park the expiry for storePoll to pick up.
    PendingExpiry *slot = &pendingExp[0];
    for (auto &pe : pendingExp)
        if (!pe.minutes || (int32_t)(millis() - pe.atMs) > 600000)
            slot = &pe;
    strncpy(slot->id, id, sizeof(slot->id) - 1);
    slot->id[sizeof(slot->id) - 1] = 0;
    slot->minutes = (uint16_t)minutes;
    slot->atMs = millis();
}

void OverlandModule::sweepPolls()
{
    uint32_t now = millis();
    for (auto &pe : pendingExp) // drop stale parked expiries (>10 min)
        if (pe.minutes && (int32_t)(now - pe.atMs) > 600000)
            pe.minutes = 0;
    for (int i = 0; i < pollCount;) {
        Poll &pl = polls[i];
        if (!pollExpired(pl)) {
            i++;
            continue;
        }
        // Lapsed: the creator posts the results as a plain chat message —
        // that message is the only thing that survives the poll.
        if (pl.from == nodeDB->getNodeNum()) {
            char line[216];
            int n = snprintf(line, sizeof(line), "Poll closed: %s", pl.question);
            for (uint8_t k = 0; k < pl.optCount && n > 0 && (size_t)n < sizeof(line) - 28; k++)
                n += snprintf(line + n, sizeof(line) - n, "%s%s %u", k ? " \xc2\xb7 " : " \xe2\x80\x94 ",
                              pl.options[k], pl.votes[k]);
            sendChatMessage(line, pl.channel);
        }
        LOG_INFO("Outpost: poll %s expired, closed\n", pl.id);
        memmove(&polls[i], &polls[i + 1], sizeof(Poll) * (pollCount - i - 1));
        pollCount--;
        pollChanges++;
    }
}

// Strip chars that would break the wire format; cap length.
static void cleanField(char *dst, size_t dstSize, const char *src, size_t maxLen)
{
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 1 < dstSize && j < maxLen; i++) {
        char c = src[i];
        if (c == ':' || c == '|' || c == ';' || c == '\n' || c == '\r')
            continue;
        dst[j++] = c;
    }
    dst[j] = '\0';
}

bool OverlandModule::sendPoll(const char *question, const char * const options[], uint8_t optCount,
                              uint16_t expiryMin)
{
    if (!question || !options || optCount < 2 || optCount > 4)
        return false;
    char q[64], o[4][24];
    cleanField(q, sizeof(q), question, 60);
    if (q[0] == '\0')
        return false;
    for (uint8_t i = 0; i < optCount; i++) {
        cleanField(o[i], sizeof(o[i]), options[i], 20);
        if (o[i][0] == '\0')
            return false;
    }
    // 6 lowercase hex chars
    uint32_t r = (uint32_t)random(0x1000000);
    char id[8];
    snprintf(id, sizeof(id), "%06x", r);
    char body[200];
    int n = snprintf(body, sizeof(body), "OVL1:POLL:%s:%s:", id, q);
    for (uint8_t i = 0; i < optCount && n > 0 && (size_t)n < sizeof(body) - 25; i++) {
        n += snprintf(body + n, sizeof(body) - n, "%s%s", i ? "|" : "", o[i]);
    }
    if (n <= 0 || (size_t)n >= sizeof(body))
        return false;
    sendOvl(body, 0xFFFFFFFF, convoyChannel());
    // Store our own poll so the UI shows it with live results.
    const char *opts[4] = {o[0], o[1], o[2], o[3]};
    storePoll(nodeDB->getNodeNum(), id, q, opts, optCount, convoyChannel());
    if (expiryMin) {
        // Expiry rides a companion packet: POLL's in-band format is frozen
        // (app/console parsers split on ':'), and unknown verbs are ignored
        // by old clients — they just see a poll with no expiry.
        char xbody[48];
        snprintf(xbody, sizeof(xbody), "OVL1:POLLX:%s:%u", id, expiryMin);
        sendOvl(xbody, 0xFFFFFFFF, convoyChannel());
        Poll *pl = findPoll(id);
        if (pl)
            pl->expiresMs = millis() + (uint32_t)expiryMin * 60000UL;
    }
    tripLog("POLL", id);
    LOG_INFO("Outpost: poll %s sent\n", id);
    return true;
}

bool OverlandModule::sendVote(const char *pollId, uint8_t idx)
{
    if (!pollId)
        return false;
    Poll *pl = findPoll(pollId);
    if (!pl || idx >= pl->optCount || pollExpired(*pl))
        return false; // voting locks at lapse
    char body[48];
    snprintf(body, sizeof(body), "OVL1:VOTE:%s:%u", pl->id, idx);
    sendOvl(body, 0xFFFFFFFF, convoyChannel());
    // Count our own vote locally for live results.
    if (pl->votes[idx] < 255)
        pl->votes[idx]++;
    pollChanges++;
    LOG_INFO("Outpost: voted %s -> %u\n", pl->id, idx);
    return true;
}

void OverlandModule::handlePoll(const meshtastic_MeshPacket &mp, const char *body)
{
    // body: OVL1:POLL:<id>:<question>:<o1>|<o2>[|<o3>|<o4>]
    const char *p = body + OVL_MAGIC_LEN + 5;
    char id[8] = {0}, question[64] = {0};
    // id: up to next ':'
    const char *c1 = strchr(p, ':');
    if (!c1 || (size_t)(c1 - p) >= sizeof(id))
        return;
    memcpy(id, p, c1 - p);
    // question: up to next ':'
    const char *c2 = strchr(c1 + 1, ':');
    if (!c2 || (size_t)(c2 - (c1 + 1)) >= sizeof(question))
        return;
    memcpy(question, c1 + 1, c2 - (c1 + 1));
    // options: '|' separated
    const char *opts[4];
    char optbuf[4][24];
    uint8_t n = 0;
    const char *s = c2 + 1;
    while (*s && n < 4) {
        const char *bar = strchr(s, '|');
        size_t len = bar ? (size_t)(bar - s) : strlen(s);
        if (len == 0 || len >= sizeof(optbuf[n]))
            return; // malformed
        memcpy(optbuf[n], s, len);
        optbuf[n][len] = '\0';
        opts[n] = optbuf[n];
        n++;
        if (!bar)
            break;
        s = bar + 1;
    }
    if (n < 2)
        return;
    storePoll(getFrom(&mp), id, question, opts, n, mp.channel);
}

void OverlandModule::handleVote(const meshtastic_MeshPacket &mp, const char *body)
{
    // body: OVL1:VOTE:<id>:<idx>
    const char *p = body + OVL_MAGIC_LEN + 5;
    char id[8] = {0};
    unsigned idx = 99;
    if (sscanf(p, "%7[^:]:%u", id, &idx) != 2)
        return;
    (void)mp;
    Poll *pl = findPoll(id);
    if (!pl || idx >= pl->optCount || pollExpired(*pl))
        return; // votes landing after lapse don't count
    if (pl->votes[idx] < 255)
        pl->votes[idx]++;
    pollChanges++;
    LOG_INFO("Outpost: vote on %s -> %u (now %u)\n", id, idx, pl->votes[idx]);
}

// ---------- UI feed + UI send helpers (0.9.0) ----------

bool OverlandModule::feedHasPacket(uint32_t from, uint32_t packetId) const
{
    if (!packetId)
        return false; // id 0 = unknown/local: never deduped
    for (uint8_t i = 0; i < feedN; i++) {
        const FeedEntry *e = feedEntry(i);
        if (e && e->from == from && e->packetId == packetId)
            return true;
    }
    return false;
}

// Alert wiring (0.9.24): the SETUP Alerts / Ring Tone rows write the
// stock device-ui fields (uiconfig.alert_enabled / ring_tone_id) that
// nothing read while the stock UI owned them. Filed arrivals call this
// after the dedupe check, so each genuinely new text/SOS sounds once.
void OverlandModule::alertArrived()
{
#if defined(HAS_OUTPOST_UI)
    if (uiconfig.alert_enabled)
        OutpostUI::playAlertTone(uiconfig.ring_tone_id);
#endif
}

void OverlandModule::feedPush(uint32_t from, uint8_t channel, uint8_t kind, const char *text,
                              uint32_t packetId, uint32_t rxEpoch, float snr, int32_t rssi,
                              int8_t hops, int32_t latI, int32_t lonI)
{
    LOG_INFO("DIAG915 feedPush> from=%08x ch=%u kind=%u id=%u", from, channel, kind, packetId);
    if (feedHasPacket(from, packetId)) {
        LOG_INFO("DIAG915 feedPush< dupe");
        return; // same packet via a second path (relay copy / local loopback)
    }
    FeedEntry &e = feed[feedHead];
    e.from = from;
    e.channel = channel;
    e.kind = kind;
    e.time = rxEpoch ? rxEpoch : getTime();
    strlcpy(e.text, text ? text : "", sizeof(e.text));
    e.packetId = packetId;
    e.snr = snr;
    e.rssi = rssi;
    e.hops = hops;
    e.latI = latI;
    e.lonI = lonI;
    feedHead = (feedHead + 1) % FEED_MAX;
    if (feedN < FEED_MAX)
        feedN++;
    if ((kind == FEED_MSG || kind == FEED_SOS) && from != nodeDB->getNodeNum())
        alertArrived();
    LOG_INFO("DIAG915 feedPush<");
}

const OverlandModule::FeedEntry *OverlandModule::feedEntry(uint8_t i) const
{
    if (i >= feedN)
        return nullptr;
    return &feed[(feedHead + FEED_MAX - feedN + i) % FEED_MAX];
}

// Check-in stamp text (0.9.28): the app's format ("Nov 17, 1:42 PM",
// plus the filed position when the entry carries one), computed with
// the deck's own clock convention — plain UTC epoch math like
// fmtClock, no libc timezone state. Civil date from epoch days via
// Howard Hinnant's algorithm.
bool OverlandModule::feedStamp(const FeedEntry &e, char *out, size_t n) const
{
    if (e.kind != FEED_OK || !e.time || !out || n < 16)
        return false;
    uint32_t days = e.time / 86400;
    uint32_t secs = e.time % 86400;
    uint32_t z = days + 719468;
    uint32_t era = z / 146097;
    uint32_t doe = z - era * 146097;
    uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    uint32_t mp = (5 * doy + 2) / 153;
    uint32_t day = doy - (153 * mp + 2) / 5 + 1;
    uint32_t mon = mp < 10 ? mp + 3 : mp - 9; // 1..12
    static const char *MON[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                  "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    uint32_t hh = secs / 3600, mm = (secs / 60) % 60;
    uint32_t h12 = hh % 12 ? hh % 12 : 12;
    if (e.latI != 0 || e.lonI != 0)
        snprintf(out, n, "%s %u, %u:%02u %s  %.5f, %.5f", MON[mon - 1], (unsigned)day,
                 (unsigned)h12, (unsigned)mm, hh < 12 ? "AM" : "PM", e.latI / 1e7,
                 e.lonI / 1e7);
    else
        snprintf(out, n, "%s %u, %u:%02u %s", MON[mon - 1], (unsigned)day, (unsigned)h12,
                 (unsigned)mm, hh < 12 ? "AM" : "PM");
    return true;
}

// ---------- direct messages (0.9.16) ----------
// Same ring discipline as the feed, keyed by peer instead of channel.
// All work here is bounded array writes — safe from any caller thread
// on the 0.9.15 rule (no locks, no waits, no allocation).

bool OverlandModule::dmHasPacket(uint32_t peer, bool own, uint32_t packetId) const
{
    if (!packetId)
        return false;
    for (uint8_t i = 0; i < dmN; i++) {
        const DmEntry *e = dmEntry(i);
        if (e && e->peer == peer && e->own == own && e->packetId == packetId)
            return true;
    }
    return false;
}

void OverlandModule::dmPush(uint32_t peer, bool own, const char *text, uint32_t packetId, uint32_t rxEpoch)
{
    if (dmHasPacket(peer, own, packetId))
        return; // same packet via a second path (direct send + local loopback)
    DmEntry &e = dm[dmHead];
    e.peer = peer;
    e.own = own;
    e.time = rxEpoch ? rxEpoch : getTime();
    e.packetId = packetId;
    strlcpy(e.text, text ? text : "", sizeof(e.text));
    dmHead = (dmHead + 1) % DM_MAX;
    if (dmN < DM_MAX)
        dmN++;
    dmChanges++;
    if (!own)
        alertArrived();
}

const OverlandModule::DmEntry *OverlandModule::dmEntry(uint8_t i) const
{
    if (i >= dmN)
        return nullptr;
    return &dm[(dmHead + DM_MAX - dmN + i) % DM_MAX];
}

void OverlandModule::clearHistory()
{
    feedHead = 0;
    feedN = 0;
    dmHead = 0;
    dmN = 0;
    dmChanges++;
}

uint32_t OverlandModule::sendText(const char *text, uint32_t dest, uint8_t channel)
{
    // Genuine TEXT_MESSAGE_APP transport (0.9.23): deck texts used to be
    // wrapped as OVL1:MSG on PRIVATE_APP, which stock clients render
    // nowhere and ExternalNotificationModule never chimes for (it keys
    // on TEXT_MESSAGE_APP only — the OPD1 tracker stayed silent for
    // deck texts while console/app texts chimed). A plain text packet
    // is what every other client sends as chat; the module's own feed
    // files it on loopback (and the senders file it directly below).
    meshtastic_MeshPacket *p = allocDataPacket();
    if (!p)
        return 0;
    p->decoded.portnum = meshtastic_PortNum_TEXT_MESSAGE_APP;
    size_t len = strlen(text);
    if (len >= sizeof(p->decoded.payload.bytes))
        len = sizeof(p->decoded.payload.bytes) - 1;
    memcpy(p->decoded.payload.bytes, text, len);
    p->decoded.payload.size = len;
    p->to = dest;
    p->channel = channel;
    p->want_ack = false;
    uint32_t id = p->id;
    p->priority = meshtastic_MeshPacket_Priority_DEFAULT;
    service->sendToMesh(p, RX_SRC_LOCAL, true); // ccToPhone so the app sees it
    return id;
}

bool OverlandModule::sendChatMessage(const char *text, uint8_t channel)
{
    if (!text || !*text)
        return false;
    char body[216];
    int n = 0;
    for (const char *p = text; *p && n < (int)sizeof(body) - 1; p++)
        body[n++] = (*p == '\n' || *p == '\r') ? ' ' : *p;
    body[n] = '\0';
    if (n <= 0)
        return false;
    LOG_INFO("DIAG915 sendChat> ch=%u", channel);
    uint32_t id = sendText(body, 0xFFFFFFFF, channel);
    // Own sends carry their real packet id; feed time falls back to getTime().
    feedPush(nodeDB->getNodeNum(), channel, FEED_MSG, body, id);
    LOG_INFO("DIAG915 sendChat< id=%u", id);
    return true;
}

bool OverlandModule::sendBulletin(const char *text, uint8_t channel)
{
    if (!text || !*text)
        return false;
    char body[216];
    int n = snprintf(body, sizeof(body), "OVL1:BULL:");
    for (const char *p = text; *p && n < (int)sizeof(body) - 1; p++)
        body[n++] = (*p == '\n' || *p == '\r') ? ' ' : *p;
    body[n] = '\0';
    if (n <= 10) // nothing after "OVL1:BULL:"
        return false;
    LOG_INFO("DIAG915 sendBull> ch=%u", channel);
    uint32_t id = sendOvl(body, 0xFFFFFFFF, channel);
    feedPush(nodeDB->getNodeNum(), channel, FEED_BULL, body + 10, id);
    LOG_INFO("DIAG915 sendBull< id=%u", id);
    return true;
}

bool OverlandModule::sendDirectMessage(const char *text, uint32_t dest)
{
    if (!text || !*text || !dest || dest == 0xFFFFFFFFu)
        return false;
    char body[216];
    int n = 0;
    for (const char *p = text; *p && n < (int)sizeof(body) - 1; p++)
        body[n++] = (*p == '\n' || *p == '\r') ? ' ' : *p;
    body[n] = '\0';
    if (n <= 0)
        return false;
    // Addressed plain text (0.9.23, same transport change as room
    // chat): stock clients and notification modules treat it as a DM;
    // OVL1:MSG addressed packets are still RECEIVED and filed (the
    // app's DM wire), so mixed fleets keep working both ways.
    uint32_t id = sendText(body, dest, 0);
    if (id)
        dmPush(dest, true, body, id); // own DM, filed for the deck thread
    return id != 0;
}

bool OverlandModule::requestPosition(uint32_t dest)
{
    // Stock position-request path: an addressed POSITION_APP packet with
    // want_response set — MeshModule hands it to the peer's PositionModule,
    // whose allocReply() answers with its position.
    meshtastic_MeshPacket *p = allocDataPacket();
    if (!p)
        return false;
    p->decoded.portnum = meshtastic_PortNum_POSITION_APP;
    p->decoded.payload.size = 0;
    p->decoded.want_response = true;
    p->to = dest;
    p->channel = 0;
    service->sendToMesh(p, RX_SRC_LOCAL, true);
    return true;
}

// ---------- UI outbox (0.9.17) ----------
// The deck UI's sends used to run the whole radio commit — loopback
// module dispatch, Router::send, perhapsEncode and the radio enqueue —
// synchronously on the LVGL task, so any block in that chain froze the
// lit screen until the watchdog reset the deck (field-proven on
// 0.9.14/0.9.16; the captured logs die inside perhapsEncode, after
// CryptoEngine::setKey, before the TX hook). The outbox moves every
// UI-originated commit onto this module's own thread: the queue* calls
// below copy the request into a bounded ring and return immediately;
// drainOutbox() (runOnce) performs the real send through the unchanged
// synchronous senders, DIAG915 brackets and all. If the encode block
// ever recurs it now stalls the module thread, not the screen.
//
// Ring discipline matches the feed/DM stores: bounded array writes, no
// locks, no waits. Single producer (LVGL task) + single consumer
// (runOnce) keep FIFO order, hence per-channel send order.

bool OverlandModule::obEnqueue(const OutboxEntry &e)
{
    if (obN >= OUTBOX_MAX)
        return false; // full: caller keeps its composer text and can retry
    outbox[obHead] = e;
    obHead = (obHead + 1) % OUTBOX_MAX;
    obN++;
    LOG_INFO("DIAG917 obEnq kind=%u n=%u", e.kind, obN);
    setIntervalFromNow(0); // wake runOnce to drain promptly (stock idiom)
    return true;
}

bool OverlandModule::queueChatMessage(const char *text, uint8_t channel)
{
    if (!text || !*text)
        return false;
    OutboxEntry e;
    e.kind = OB_CHAT;
    e.channel = channel;
    strlcpy(e.text, text, sizeof(e.text));
    return obEnqueue(e);
}

bool OverlandModule::queueBulletin(const char *text, uint8_t channel)
{
    if (!text || !*text)
        return false;
    OutboxEntry e;
    e.kind = OB_BULL;
    e.channel = channel;
    strlcpy(e.text, text, sizeof(e.text));
    return obEnqueue(e);
}

bool OverlandModule::queueDirectMessage(const char *text, uint32_t dest)
{
    if (!text || !*text || !dest || dest == 0xFFFFFFFFu)
        return false;
    OutboxEntry e;
    e.kind = OB_DM;
    e.dest = dest;
    strlcpy(e.text, text, sizeof(e.text));
    return obEnqueue(e);
}

bool OverlandModule::queueSendPoll(const char *question, const char * const options[], uint8_t optCount,
                                   uint16_t expiryMin)
{
    if (!question || !*question || !options || optCount < 2 || optCount > 4)
        return false;
    OutboxEntry e;
    e.kind = OB_POLL;
    e.expiryMin = expiryMin;
    e.optCount = optCount;
    strlcpy(e.text, question, sizeof(e.text));
    for (uint8_t i = 0; i < optCount; i++) {
        if (!options[i])
            return false;
        strlcpy(e.opts[i], options[i], sizeof(e.opts[i]));
    }
    return obEnqueue(e);
}

bool OverlandModule::queueVote(const char *pollId, uint8_t idx)
{
    if (!pollId || !*pollId)
        return false;
    OutboxEntry e;
    e.kind = OB_VOTE;
    e.idx = idx;
    strlcpy(e.text, pollId, sizeof(e.text));
    return obEnqueue(e);
}

bool OverlandModule::queuePositionRequest(uint32_t dest)
{
    if (!dest || dest == 0xFFFFFFFFu)
        return false;
    OutboxEntry e;
    e.kind = OB_POSREQ;
    e.dest = dest;
    return obEnqueue(e);
}

bool OverlandModule::queueAnnounce()
{
    OutboxEntry e;
    e.kind = OB_ANNOUNCE;
    return obEnqueue(e);
}

bool OverlandModule::queueTraceRoute(uint32_t dest)
{
    if (!dest || dest == 0xFFFFFFFFu)
        return false;
    OutboxEntry e;
    e.kind = OB_TRACE;
    e.dest = dest;
    return obEnqueue(e);
}

bool OverlandModule::queueProfRequest(uint32_t dest)
{
    if (!dest || dest == 0xFFFFFFFFu)
        return false;
    OutboxEntry e;
    e.kind = OB_RAW;
    e.dest = 0xFFFFFFFF; // PROF? is a broadcast ask naming its target
    e.channel = 0;
    snprintf(e.text, sizeof(e.text), "OVL1:PROF?<!%08x>", dest);
    return obEnqueue(e);
}

bool OverlandModule::queueFrndListRequest(uint32_t dest)
{
    if (!dest || dest == 0xFFFFFFFFu)
        return false;
    OutboxEntry e;
    e.kind = OB_RAW;
    e.dest = dest; // FRNDLIST? is addressed, like the other friend verbs
    e.channel = 0;
    strlcpy(e.text, "OVL1:FRNDLIST?", sizeof(e.text));
    return obEnqueue(e);
}

void OverlandModule::drainOutbox()
{
    if (!obN)
        return;
    LOG_INFO("DIAG917 obDrain n=%u", obN);
    while (obN) {
        OutboxEntry e = outbox[obTail]; // copy out before releasing the slot
        obTail = (obTail + 1) % OUTBOX_MAX;
        obN--;
        switch (e.kind) {
        case OB_CHAT:
            sendChatMessage(e.text, e.channel);
            break;
        case OB_BULL:
            sendBulletin(e.text, e.channel);
            break;
        case OB_DM:
            sendDirectMessage(e.text, e.dest);
            break;
        case OB_RAW:
            sendOvl(e.text, e.dest, e.channel);
            break;
        case OB_POLL: {
            const char *opts[4] = {e.opts[0], e.opts[1], e.opts[2], e.opts[3]};
            sendPoll(e.text, opts, e.optCount, e.expiryMin);
            break;
        }
        case OB_VOTE:
            sendVote(e.text, e.idx);
            break;
        case OB_POSREQ:
            requestPosition(e.dest);
            break;
        case OB_ANNOUNCE:
            announceProfile();
            break;
        case OB_TRACE:
#if !MESHTASTIC_EXCLUDE_TRACEROUTE
            if (traceRouteModule)
                traceRouteModule->startTraceRoute(e.dest);
#endif
            break;
        }
    }
}

// ---------- config-commit queue (0.9.18) ----------
// The send outbox's sibling, for SETUP saves. Every deck SETUP commit
// used to run synchronously on the LVGL task: reloadConfig/saveProto
// end in NodeDB::saveToDisk, whose SafeFile writes take the FS spiLock
// with portMAX_DELAY — an UNBOUNDED wait (Lock.cpp), three times per
// segment save — while the tree's own MessageStore warns that spiLock
// contention "will hang until watchdog reset". The 0.9.14 Screen Off
// freeze was this class; on 0.9.17 the GPS toggle (a bare gps_mode
// flip + reloadConfig(SEGMENT_CONFIG) at OutpostUI onGpsToggle) froze
// the deck the same way, while the identical console write on the
// radio thread worked — GPS was never the problem, the commit's
// thread was. So: handlers mutate the config structs in place (their
// labels read the staged values truthfully) and enqueue only the
// commit; drainCfgQueue() executes it here, on the module thread,
// where a stall costs a save, never the screen.
//
// Coalescing: reloadConfig masks and uiconfig saves accumulate while
// draining and flush as ONE commit (union of masks) before the first
// non-coalescible op and again at the end — stepping the modem preset
// or the brightness through five values costs one disk save, not
// five. Reboot arming rides the ops: the drain sets rebootAtMsec only
// AFTER the carrying op's commit completes (for a coalesced run, the
// largest requested delay wins), so the established delays and the BT
// notice's "last thing on screen" property survive the move.
//
// Ring discipline matches the send outbox: SPSC, bounded writes, no
// locks, no waits. Producer = the LVGL task only.

bool OverlandModule::cfgEnqueue(const CfgEntry &e)
{
    if (cfgN >= CFGQ_MAX)
        return false; // full: callers fall back rather than lose the setting silently
    cfgq[cfgHead] = e;
    cfgHead = (cfgHead + 1) % CFGQ_MAX;
    cfgN++;
    LOG_INFO("DIAG918 cfgEnq kind=%u n=%u", e.kind, cfgN);
    setIntervalFromNow(0); // wake runOnce to drain promptly (stock idiom)
    return true;
}

bool OverlandModule::queueCfgReload(uint32_t segmentMask, uint32_t armRebootMs)
{
    CfgEntry e;
    e.kind = CFG_RELOAD;
    e.mask = segmentMask;
    e.armRebootMs = armRebootMs;
    return cfgEnqueue(e);
}

bool OverlandModule::queueCfgUiConfig()
{
    CfgEntry e;
    e.kind = CFG_UICONFIG;
    return cfgEnqueue(e);
}

bool OverlandModule::queueCfgChannelSave(const meshtastic_Channel &ch)
{
    CfgEntry e;
    e.kind = CFG_CHANNEL;
    e.channel = ch;
    return cfgEnqueue(e);
}

bool OverlandModule::queueCfgRoomChannel(const meshtastic_Channel &ch, uint8_t catSlot, uint8_t catCode)
{
    CfgEntry e;
    e.kind = CFG_CHANNEL;
    e.channel = ch;
    e.chanCatSlot = catSlot;
    e.chanCatCode = catCode;
    return cfgEnqueue(e);
}

bool OverlandModule::queueCfgOwnerApply()
{
    CfgEntry e;
    e.kind = CFG_OWNER;
    return cfgEnqueue(e);
}

bool OverlandModule::queueCfgBackupSd()
{
    CfgEntry e;
    e.kind = CFG_BACKUP_SD;
    return cfgEnqueue(e);
}

bool OverlandModule::queueCfgRestoreSd()
{
    CfgEntry e;
    e.kind = CFG_RESTORE_SD;
    e.armRebootMs = 2000; // established delay — armed at drain, only on success
    e.armOnSuccess = true;
    return cfgEnqueue(e);
}

bool OverlandModule::queueCfgResetNodes()
{
    CfgEntry e;
    e.kind = CFG_RESET_NODES;
    return cfgEnqueue(e);
}

bool OverlandModule::queueCfgFactoryReset(bool full, uint32_t armRebootMs)
{
    CfgEntry e;
    e.kind = CFG_FACTORY;
    e.full = full;
    e.armRebootMs = armRebootMs;
    return cfgEnqueue(e);
}

bool OverlandModule::queueCfgPrefsNight(bool on)
{
    CfgEntry e;
    e.kind = CFG_PREFS;
    e.prefsMask = CFGP_NIGHT;
    e.prefsNight = on;
    return cfgEnqueue(e);
}

bool OverlandModule::queueCfgPrefsWake(bool on)
{
    CfgEntry e;
    e.kind = CFG_PREFS;
    e.prefsMask = CFGP_WAKE;
    e.prefsWake = on;
    return cfgEnqueue(e);
}

bool OverlandModule::queueCfgPrefsDash(const char *ord, uint8_t offMask)
{
    CfgEntry e;
    e.kind = CFG_PREFS;
    e.prefsMask = CFGP_DASH;
    strlcpy(e.prefsDashOrd, ord ? ord : "", sizeof(e.prefsDashOrd));
    e.prefsDashOff = offMask;
    return cfgEnqueue(e);
}

bool OverlandModule::queueCfgPrefsSigWidget()
{
    CfgEntry e;
    e.kind = CFG_PREFS;
    e.prefsMask = CFGP_SIGW;
    return cfgEnqueue(e);
}

bool OverlandModule::queueCfgPrefsTcal(bool on, const float m[6])
{
    CfgEntry e;
    e.kind = CFG_PREFS;
    e.prefsMask = CFGP_TCAL;
    e.prefsTcalOn = on;
    for (int i = 0; i < 6; i++)
        e.prefsTcalM[i] = m[i];
    return cfgEnqueue(e);
}

bool OverlandModule::queueCfgPrefsModule()
{
    CfgEntry e;
    e.kind = CFG_PREFS;
    e.prefsMask = CFGP_MODULE;
    return cfgEnqueue(e);
}

void OverlandModule::execCfgPrefs(const CfgEntry &e)
{
    if (e.prefsMask & CFGP_MODULE)
        savePrefs(); // check-in interval (OutpostPrefs store)
#if defined(ARCH_ESP32)
    // The three UI-owned micro-writes, flushed with their staged
    // values — namespaces/keys identical to their old UI-side writes
    // (OutpostUI toggleNight / tcalPersist, Expansions sig widget).
    // 0.9.26: these write through OutpostPrefs, so on ESP32 they land
    // in the FS-backed store like the rest of the "outpost" namespace
    // (they were raw NVS Preferences before).
    if (e.prefsMask & CFGP_NIGHT) {
        OutpostPrefs p;
        if (p.begin("outpost", false)) {
            p.putBool("night", e.prefsNight);
            p.end();
        }
    }
    if (e.prefsMask & CFGP_WAKE) {
        OutpostPrefs p;
        if (p.begin("outpost", false)) {
            p.putBool("wake_txt", e.prefsWake);
            p.end();
        }
    }
    if (e.prefsMask & CFGP_TCAL) {
        OutpostPrefs p;
        if (p.begin("outpost", false)) {
            p.putBool("tcal_on", e.prefsTcalOn);
            const char *keys[6] = {"tcal_a", "tcal_b", "tcal_c", "tcal_d", "tcal_e", "tcal_f"};
            for (int i = 0; i < 6; i++)
                p.putFloat(keys[i], e.prefsTcalM[i]);
            p.end();
        }
    }
    if (e.prefsMask & CFGP_DASH) {
        OutpostPrefs p;
        if (p.begin("outpost", false)) {
            p.putString("dash_ord", e.prefsDashOrd);
            p.putUChar("dash_off", e.prefsDashOff);
            p.end();
        }
    }
    if (e.prefsMask & CFGP_SIGW)
        Expansions::persistSignalWidgetOn(); // writes the current RAM value
#else
    (void)e;
#endif
}

void OverlandModule::drainCfgQueue()
{
    if (!cfgN)
        return;
    // Coalescing accumulator for CFG_RELOAD / CFG_UICONFIG runs.
    uint32_t pendMask = 0;
    bool pendUi = false;
    uint32_t pendArm = 0; // largest reboot delay requested by the merged run
    auto flush = [&]() {
        if (!pendMask && !pendUi)
            return;
        LOG_INFO("DIAG918 cfg> mask=%x ui=%u", pendMask, pendUi ? 1 : 0);
        if (pendUi && nodeDB) // == OutpostUI::saveUiConfig(), on this thread
            nodeDB->saveProto(uiconfigFileName, meshtastic_DeviceUIConfig_size, &meshtastic_DeviceUIConfig_msg,
                              &uiconfig);
        if (pendMask && service)
            service->reloadConfig((int)pendMask);
        LOG_INFO("DIAG918 cfg<");
        if (pendArm)
            rebootAtMsec = millis() + pendArm; // armed only now: the commit completed
        pendMask = 0;
        pendUi = false;
        pendArm = 0;
    };
    while (cfgN) {
        CfgEntry e = cfgq[cfgTail]; // copy out before releasing the slot
        cfgTail = (cfgTail + 1) % CFGQ_MAX;
        cfgN--;
        if (e.kind == CFG_RELOAD) {
            pendMask |= e.mask;
            if (e.armRebootMs > pendArm)
                pendArm = e.armRebootMs;
            continue;
        }
        if (e.kind == CFG_UICONFIG) {
            pendUi = true;
            continue;
        }
        flush(); // ordered barrier: a heavy op never jumps a pending save
        LOG_INFO("DIAG918 cfg> kind=%u", e.kind);
        bool ok = true;
        switch (e.kind) {
        case CFG_CHANNEL:
            // The AdminModule::handleSetChannel save path, verbatim shape.
            channels.setChannel(e.channel);
            channels.onConfigChanged();
            if (service)
                service->reloadConfig(SEGMENT_CHANNELS);
            if (e.chanCatSlot >= 1 && e.chanCatSlot <= 7)
                storeRoomCat(e.chanCatSlot, catFromCode(e.chanCatCode));
            break;
        case CFG_OWNER:
            if (service) {
                service->reloadOwner(true);
                service->reloadConfig(SEGMENT_DEVICESTATE | SEGMENT_NODEDATABASE);
            }
            break;
        case CFG_BACKUP_SD:
            ok = nodeDB && nodeDB->backupPreferences(meshtastic_AdminMessage_BackupLocation_SD);
            break;
        case CFG_RESTORE_SD:
            ok = nodeDB && nodeDB->restorePreferences(meshtastic_AdminMessage_BackupLocation_SD);
            break;
        case CFG_RESET_NODES:
            if (nodeDB)
                nodeDB->resetNodes(0);
            break;
        case CFG_FACTORY:
            if (nodeDB)
                nodeDB->factoryReset(e.full);
            break;
        case CFG_PREFS:
            execCfgPrefs(e);
            break;
        default:
            break;
        }
        LOG_INFO("DIAG918 cfg<");
        if (e.armRebootMs && (!e.armOnSuccess || ok))
            rebootAtMsec = millis() + e.armRebootMs;
    }
    flush();
}

// ---------- SOS ----------

void OverlandModule::handleSos(const meshtastic_MeshPacket &mp, const char *body)
{
    uint32_t from = getFrom(&mp);
    uint32_t now = millis();

    // Locally-originated SOS (companion app via this node's radio): arm the beacon.
    if (from == nodeDB->getNodeNum()) {
        sosActive = true;
        lastSosTx = 0; // transmit immediately in runOnce
        LOG_INFO("Outpost: SOS ARMED locally\n");
        return;
    }

    // Remote SOS: flood-assist — rebroadcast once per sender per 10 minutes so
    // sparse mesh punches the beacon through, then alert locally.
    if (from != lastSosSeenFrom || (now - lastSosSeenAt) > 600000) {
        lastSosSeenFrom = from;
        lastSosSeenAt = now;
        sendOvl(body); // rebroadcast as-is (channel 0, public)
        LOG_INFO("Outpost: SOS rebroadcast-assist for node %08x\n", from);
    }
}

// ---------- band scan (0.9.10) ----------
// A sweep is ~6 s for US LongFast (104 channels x 50 ms dwell, sampled 6
// per runOnce tick). While it runs this radio cannot hear other channels
// and must not transmit off-frequency, so mesh traffic always wins: the
// scan starts only on an idle radio and aborts the moment a transmission
// queues, an RX interrupt pends, or SOS arms. The radio is restored to
// its home channel before any result is reported.

bool OverlandModule::uiStartBandScan()
{
    startBandScan(false);
    return scanState == SCAN_RUNNING;
}

void OverlandModule::startBandScan(bool wireReply)
{
    RadioLibInterface *ri = RadioLibInterface::instance;
    if (scanState == SCAN_RUNNING) {
        if (wireReply)
            sendOvl("OVL1:SCAN:BUSY", nodeDB->getNodeNum(), 0);
        return; // never disturb a running sweep
    }
    if (!ri || !ri->bandScanIdle() || ri->bandScanChannelCount() == 0) {
        scanState = SCAN_BUSY;
        if (wireReply)
            sendOvl("OVL1:SCAN:BUSY", nodeDB->getNodeNum(), 0);
        LOG_INFO("Outpost: band scan requested but radio busy\n");
        return;
    }
    uint16_t n = ri->bandScanChannelCount();
    scanCount = n > SCAN_MAX ? SCAN_MAX : n;
    scanStartMHz = ri->bandScanChannelFreq(0);
    scanStepMHz = scanCount > 1 ? ri->bandScanChannelFreq(1) - scanStartMHz : 0;
    scanHome = ri->bandScanHomeIndex();
    scanNoise = ri->getNoiseFloor();
    for (uint16_t i = 0; i < scanCount; i++)
        scanRssi[i] = -128;
    scanIdx = 0;
    scanWireReply = wireReply;
    scanState = SCAN_RUNNING;
    if (wireReply) {
        char body[96];
        snprintf(body, sizeof(body), "OVL1:SCAN:BEGIN:%u,%ld,%ld,%ld,%ld", (unsigned)scanCount,
                 lroundf(scanStartMHz * 1000.0f), lroundf(scanStepMHz * 1000.0f), (long)scanHome,
                 (long)scanNoise);
        sendOvl(body, nodeDB->getNodeNum(), 0);
    }
    LOG_INFO("Outpost: band scan started (%u channels)\n", (unsigned)scanCount);
}

void OverlandModule::stepBandScan()
{
    RadioLibInterface *ri = RadioLibInterface::instance;
    if (!ri) {
        finishBandScan(true);
        return;
    }
    // Mesh traffic takes precedence — abort before sampling more.
    if (sosActive || ri->isSending() || ri->bandScanTxQueued() || ri->isIRQPending()) {
        finishBandScan(true);
        return;
    }
    uint16_t batch = scanCount - scanIdx;
    if (batch > 6)
        batch = 6;
    for (uint16_t k = 0; k < batch; k++) {
        int16_t peak = -128;
        if (!ri->bandScanSample(bandScanFreqMHz(scanIdx), 50, peak)) {
            finishBandScan(true);
            return;
        }
        scanRssi[scanIdx] = (int8_t)peak;
        scanIdx++;
    }
    if (scanIdx >= scanCount)
        finishBandScan(false);
}

void OverlandModule::finishBandScan(bool aborted)
{
    RadioLibInterface *ri = RadioLibInterface::instance;
    if (ri)
        ri->bandScanRestore(); // home frequency + normal receive, always
    scanState = aborted ? SCAN_ABORTED : SCAN_DONE;
    LOG_INFO("Outpost: band scan %s (%u/%u channels)\n", aborted ? "aborted" : "done",
             (unsigned)scanIdx, (unsigned)scanCount);
    if (!scanWireReply)
        return;
    scanWireReply = false;
    // Chunked results: 36 CSV values per packet keeps every body < 200 B.
    for (uint16_t base = 0; base < scanIdx; base += 36) {
        char body[232];
        int o = snprintf(body, sizeof(body), "OVL1:SCANR:%u", (unsigned)base);
        uint16_t end = base + 36 < scanIdx ? base + 36 : scanIdx;
        for (uint16_t i = base; i < end && o > 0 && (size_t)o < sizeof(body) - 6; i++)
            o += snprintf(body + o, sizeof(body) - (size_t)o, ",%d", (int)scanRssi[i]);
        sendOvl(body, nodeDB->getNodeNum(), 0);
    }
    char tail[48];
    snprintf(tail, sizeof(tail), "OVL1:SCAN:END:%u,%d", (unsigned)scanIdx, aborted ? 1 : 0);
    sendOvl(tail, nodeDB->getNodeNum(), 0);
}

// ---------- receive ----------

bool OverlandModule::wantPacket(const meshtastic_MeshPacket *p)
{
    if (SinglePortModule::wantPacket(p))
        return true; // PRIVATE_APP — the OVL wire
    // Room chat: the companion clients (app typed chat, console chat) send
    // room texts as plain TEXT_MESSAGE_APP channel traffic, NOT wrapped
    // in OVL1:MSG on PRIVATE_APP — only the watch-relay path wraps chat.
    // Accept port 1 too, or this module (and with it the deck's feed)
    // never sees the room's actual conversation (0.9.13).
    if (p->which_payload_variant == meshtastic_MeshPacket_decoded_tag &&
        p->decoded.portnum == meshtastic_PortNum_TEXT_MESSAGE_APP)
        return true;
    // Traceroute results (0.9.16): observe RouteDiscovery responses
    // addressed to us so the deck Tools screen can show the route. The
    // TraceRouteModule still owns the exchange; we only copy the result.
    // Neighbor Info reports (0.9.16): observed for the deck Tools
    // screen — the firmware keeps no neighbor store of its own.
    return p->which_payload_variant == meshtastic_MeshPacket_decoded_tag &&
           (p->decoded.portnum == meshtastic_PortNum_TRACEROUTE_APP ||
            p->decoded.portnum == meshtastic_PortNum_NEIGHBORINFO_APP);
}

void OverlandModule::nbrPush(const meshtastic_NeighborInfo &info, uint32_t from)
{
    // One slot per reporting node; a fresh report replaces its old one.
    for (uint8_t i = 0; i < nbrReportN; i++) {
        if (nbrReports[i].from == from) {
            nbrReports[i].info = info;
            nbrReports[i].atMs = millis();
            return;
        }
    }
    uint8_t slot;
    if (nbrReportN < NBR_MAX) {
        slot = nbrReportN++;
    } else { // full: evict the stalest report
        slot = 0;
        for (uint8_t i = 1; i < nbrReportN; i++)
            if (nbrReports[i].atMs < nbrReports[slot].atMs)
                slot = i;
    }
    nbrReports[slot].from = from;
    nbrReports[slot].info = info;
    nbrReports[slot].atMs = millis();
}

ProcessMessage OverlandModule::handleReceived(const meshtastic_MeshPacket &mp)
{
    // DIAG915 (0.9.15): bracket dispatch of locally-originated packets —
    // the 0.9.14 send freeze died inside the own-send handling chain.
    bool diagLocal = (mp.from == 0) || (getFrom(&mp) == nodeDB->getNodeNum());
    if (diagLocal)
        LOG_INFO("DIAG915 ovlHR> port=%u ch=%u id=%u", mp.decoded.portnum, mp.channel, mp.id);
    // Traceroute result capture (0.9.16): a RouteDiscovery response
    // addressed to this node is the finished route — keep a decoded
    // copy for the deck Tools screen. Bounded pb decode, no allocation.
    if (mp.decoded.portnum == meshtastic_PortNum_TRACEROUTE_APP) {
        if (mp.to == nodeDB->getNodeNum() && mp.decoded.payload.size) {
            meshtastic_RouteDiscovery rd = meshtastic_RouteDiscovery_init_zero;
            if (pb_decode_from_bytes(mp.decoded.payload.bytes, mp.decoded.payload.size,
                                     &meshtastic_RouteDiscovery_msg, &rd) &&
                (rd.route_count > 0 || rd.route_back_count > 0)) { // responses carry a route; requests do not
                lastTrace = rd;
                traceFrom = getFrom(&mp);
                traceAtMs = millis();
                traceValid = true;
            }
        }
        return ProcessMessage::CONTINUE;
    }
    // Neighbor Info capture (0.9.16): keep the report for the deck
    // Tools screen. Observation only — the packet flows on untouched.
    if (mp.decoded.portnum == meshtastic_PortNum_NEIGHBORINFO_APP && mp.decoded.payload.size) {
        meshtastic_NeighborInfo ni = meshtastic_NeighborInfo_init_zero;
        if (pb_decode_from_bytes(mp.decoded.payload.bytes, mp.decoded.payload.size, &meshtastic_NeighborInfo_msg,
                                 &ni))
            nbrPush(ni, getFrom(&mp));
        return ProcessMessage::CONTINUE;
    }
    // Plain-text room chat (0.9.13): file channel broadcasts into the UI
    // feed before the OVL magic gate below drops them. This is the fix
    // for decks chirping on room texts (the stock text path notifies)
    // while their Conversations list — rendered from this feed — showed
    // "No traffic yet": the packets were never dropped by the feed, they
    // never reached this module at all. Addressed texts (DMs) are not
    // room traffic and stay entirely with the stock text path. We never
    // consume the packet (CONTINUE): TextMessageModule and the phone
    // relay still process it exactly as before.
    if (mp.decoded.portnum == meshtastic_PortNum_TEXT_MESSAGE_APP && isBroadcast(mp.to)) {
        char tbuf[232];
        size_t tl = mp.decoded.payload.size < sizeof(tbuf) - 1 ? mp.decoded.payload.size : sizeof(tbuf) - 1;
        memcpy(tbuf, mp.decoded.payload.bytes, tl);
        tbuf[tl] = '\0';
        int8_t hops = (mp.hop_start > 0 && mp.hop_start >= mp.hop_limit) ? (int8_t)(mp.hop_start - mp.hop_limit)
                                                                         : (int8_t)-1;
        feedPush(getFrom(&mp), mp.channel, FEED_MSG, tbuf, mp.id, mp.rx_time, mp.rx_snr, mp.rx_rssi, hops);
        if (diagLocal)
            LOG_INFO("DIAG915 ovlHR< text");
        return ProcessMessage::CONTINUE;
    }
    // Addressed plain texts (0.9.16): stock-client DMs. Incoming ones
    // (to us) and our own outgoing ones (looped back with from == us)
    // file into the per-peer DM store for the deck's Direct Message
    // screen; they are not room traffic and never enter the feed.
    if (mp.decoded.portnum == meshtastic_PortNum_TEXT_MESSAGE_APP && !isBroadcast(mp.to)) {
        char tbuf[232];
        size_t tl = mp.decoded.payload.size < sizeof(tbuf) - 1 ? mp.decoded.payload.size : sizeof(tbuf) - 1;
        memcpy(tbuf, mp.decoded.payload.bytes, tl);
        tbuf[tl] = '\0';
        uint32_t from = getFrom(&mp);
        if (mp.to == nodeDB->getNodeNum() && from != nodeDB->getNodeNum())
            dmPush(from, false, tbuf, mp.id, mp.rx_time);
        else if (from == nodeDB->getNodeNum())
            dmPush(mp.to, true, tbuf, mp.id, mp.rx_time);
        return ProcessMessage::CONTINUE;
    }

    const char *body = (const char *)mp.decoded.payload.bytes;
    size_t len = mp.decoded.payload.size;
    if (len <= OVL_MAGIC_LEN || strncmp(body, OVL_MAGIC, OVL_MAGIC_LEN) != 0) {
        if (diagLocal)
            LOG_INFO("DIAG915 ovlHR< skip");
        return ProcessMessage::CONTINUE; // not ours
    }

    // Make a null-terminated copy for parsing.
    char buf[232];
    size_t copyLen = len < sizeof(buf) - 1 ? len : sizeof(buf) - 1;
    memcpy(buf, body, copyLen);
    buf[copyLen] = '\0';

    uint32_t from = getFrom(&mp);
    // Local origin — the gate for the owner-pushed verbs (PROFSET /
    // PROFCFG / FRNDSET, SOS_CANCEL, CRUMB on/off, SCAN?). Two shapes:
    // (1) our own node number — our transmissions looped back locally;
    // (2) raw sender 0 — a packet injected by a locally attached client
    // (console/app over PhoneAPI). MeshService::handleToRadio forcibly
    // zeroes p.from ("clients can't assign nodenums") and nothing
    // restamps it before module dispatch, so raw 0 IS the local-API
    // signature; an over-the-air packet always carries a real sender
    // number, so 0 can never arrive from the mesh. getFrom() above folds
    // 0 into our number, and this test keeps the gate correct on the raw
    // field regardless of that helper's semantics. (The deck's own UI
    // calls the handlers directly with isLocal=true and never comes
    // through here.) Before 0.9.13 the raw-0 arm was not tested at this
    // shared computation at all.
    bool isLocal = (mp.from == 0) || (from == nodeDB->getNodeNum());
    const char *sub = buf + OVL_MAGIC_LEN;

    // UI feed (deck screens): record display-worthy traffic with the
    // packet envelope's metadata (0.9.3) — rx time, SNR/RSSI, hops away.
    // Display-only; the dispatch below is unchanged. feedPush dedupes on
    // (from, packet id), so relay copies and local loopbacks show once.
    int8_t envHops = (mp.hop_start > 0 && mp.hop_start >= mp.hop_limit)
                         ? (int8_t)(mp.hop_start - mp.hop_limit)
                         : (int8_t)-1;
    if (strncmp(sub, "MSG:", 4) == 0) {
        if (!isBroadcast(mp.to) && mp.to != 0) {
            // Addressed OVL1:MSG = a Direct Message (0.9.16): file it
            // with its peer, never in a channel feed. Incoming: peer is
            // the sender. Outgoing (local loopback): peer is the dest.
            if (mp.to == nodeDB->getNodeNum()) {
                if (from != nodeDB->getNodeNum())
                    dmPush(from, false, sub + 4, mp.id, mp.rx_time);
            } else if (from == nodeDB->getNodeNum()) {
                dmPush(mp.to, true, sub + 4, mp.id, mp.rx_time);
            }
            // Addressed to a third party: relay traffic, not ours.
        } else {
            feedPush(from, mp.channel, FEED_MSG, sub + 4, mp.id, mp.rx_time, mp.rx_snr, mp.rx_rssi,
                     envHops);
        }
    } else if (strcmp(sub, "OK") == 0) {
        // 0.9.28: snapshot the sender's then-current filed position
        // into the entry (the render-side check-in stamp; the wire is
        // unchanged). Own check-ins take the same path via loopback,
        // so our own filed position stamps ours, like the clients.
        int32_t la = 0, lo = 0;
        meshtastic_NodeInfoLite *sn = nodeDB->getMeshNode(from);
        if (sn && sn->has_position) {
            la = sn->position.latitude_i;
            lo = sn->position.longitude_i;
        }
        feedPush(from, mp.channel, FEED_OK, "check-in", mp.id, mp.rx_time, mp.rx_snr, mp.rx_rssi,
                 envHops, la, lo);
    } else if (strncmp(sub, "POLL:", 5) == 0) {
        char q[64] = {0};
        const char *p1 = strchr(sub + 5, ':');
        if (p1) {
            const char *p2 = strchr(p1 + 1, ':');
            size_t ql = p2 ? (size_t)(p2 - (p1 + 1)) : strlen(p1 + 1);
            if (ql >= sizeof(q))
                ql = sizeof(q) - 1;
            memcpy(q, p1 + 1, ql);
        }
        feedPush(from, mp.channel, FEED_POLL, q, mp.id, mp.rx_time, mp.rx_snr, mp.rx_rssi, envHops);
    } else if (strncmp(sub, "VOTE:", 5) == 0) {
        feedPush(from, mp.channel, FEED_VOTE, "vote", mp.id, mp.rx_time, mp.rx_snr, mp.rx_rssi,
                 envHops);
    } else if (strncmp(sub, "WP:", 3) == 0) {
        char nm[64] = {0};
        const char *c1 = strchr(sub + 3, ',');
        const char *c2 = c1 ? strchr(c1 + 1, ',') : nullptr;
        if (c2) {
            const char *c3 = strchr(c2 + 1, ',');
            size_t nl = c3 ? (size_t)(c3 - (c2 + 1)) : strlen(c2 + 1);
            if (nl >= sizeof(nm))
                nl = sizeof(nm) - 1;
            memcpy(nm, c2 + 1, nl);
        }
        feedPush(from, mp.channel, FEED_WP, nm, mp.id, mp.rx_time, mp.rx_snr, mp.rx_rssi, envHops);
    } else if (strncmp(sub, "SOS:", 4) == 0) {
        feedPush(from, mp.channel, FEED_SOS, "SOS beacon", mp.id, mp.rx_time, mp.rx_snr, mp.rx_rssi,
                 envHops);
    } else if (strcmp(sub, "SOS_CANCEL") == 0) {
        feedPush(from, mp.channel, FEED_SOS, "SOS cancelled", mp.id, mp.rx_time, mp.rx_snr,
                 mp.rx_rssi, envHops);
    } else if (strncmp(sub, "BULL:", 5) == 0) {
        feedPush(from, mp.channel, FEED_BULL, sub + 5, mp.id, mp.rx_time, mp.rx_snr, mp.rx_rssi,
                 envHops);
    }

    if (strncmp(sub, "SOS:", 4) == 0) {
        handleSos(mp, buf);
    } else if (strcmp(sub, "SOS_CANCEL") == 0) {
        if (isLocal) {
            sosActive = false;
            LOG_INFO("Outpost: SOS cancelled locally\n");
        }
    } else if (strcmp(sub, "CRUMB_ON") == 0) {
        if (isLocal) {
            crumbEnabled = true;
            lastCrumbTx = 0;
            LOG_INFO("Outpost: breadcrumbs enabled\n");
        }
    } else if (strcmp(sub, "CRUMB_OFF") == 0) {
        if (isLocal) {
            crumbEnabled = false;
            LOG_INFO("Outpost: breadcrumbs disabled\n");
        }
    } else if (strncmp(sub, "CRUMB:", 6) == 0) {
        // Remote breadcrumb — the app renders the track; nothing to do here.
    } else if (strncmp(sub, "WP:", 3) == 0) {
        handleWaypoint(mp, buf);
    } else if (strcmp(sub, "OK") == 0) {
        LOG_INFO("Outpost: check-in OK from %08x\n", from);
    } else if (strncmp(sub, "RCAT:", 5) == 0) {
        // Room category in the protocol (0.9.28, Decision 6): a room
        // member announces the room's category on the room channel.
        // File it for that slot when it differs from ours; the
        // announce in storeRoomCat is change-gated, so a room
        // converges on one category and can never storm.
        if (mp.channel >= 1 && mp.channel <= 7 && codeFromCat(sub + 5) != 0 &&
            codeFromCat(sub + 5) != roomCatCode[mp.channel])
            storeRoomCat(mp.channel, sub + 5);
    } else if (strcmp(sub, "RCAT?") == 0) {
        if (mp.channel >= 1 && mp.channel <= 7)
            sendRoomCat(mp.channel);
    } else if (strncmp(sub, "POLLX:", 6) == 0) {
        handlePollX(buf);
    } else if (strncmp(sub, "POLL:", 5) == 0) {
        handlePoll(mp, buf);
    } else if (strncmp(sub, "VOTE:", 5) == 0) {
        handleVote(mp, buf);
    } else if (strncmp(sub, "PROFH:", 6) == 0) {
        handleProfAnnounce(mp, sub + 6); // 0.9.21: hash announce -> received-profile cache
    } else if (strncmp(sub, "PROF:", 5) == 0) {
        handleReceivedProfile(mp, sub + 5); // 0.9.21: overheard serve -> received-profile cache
    } else if (strncmp(sub, "PROFSET:", 8) == 0) {
        handleProfSet(sub + 8, isLocal);
    } else if (strncmp(sub, "PROFCFG:", 8) == 0) {
        handleProfCfg(sub + 8, isLocal);
    } else if (strncmp(sub, "FRNDSET:", 8) == 0) {
        handleFrndSet(sub + 8, isLocal);
    } else if (strcmp(sub, "FRNDLIST?") == 0) {
        handleFrndListReq(mp); // 0.9.23: names-only answer, opt-in sharing
    } else if (strncmp(sub, "FRNDLIST:", 9) == 0) {
        frndListStore(from, sub + 9); // 0.9.23: cache for the deck UI
    } else if (strncmp(sub, "PROF?", 5) == 0) {
        // Wire body after "PROF?" is "<!hex>": skip the "<!" too (sub + 7)
        // so handleProfRequest's parseHex8 sees the bare hex target. The
        // pre-0.9.11 dispatch passed sub + 5 and every request was
        // rejected — the module never answered a PROF? in the field.
        handleProfRequest(mp, sub + 7); // the module answers from its stored profile
    } else if (strncmp(sub, "META?", 5) == 0) {
        handleMetaRequest(mp, sub + 5); // body: "" or "<!hex>" like PROF?
    } else if (strcmp(sub, "SCAN?") == 0) {
        if (isLocal)
            startBandScan(true); // a scan ties up THIS radio — local origin only
    }
    // OVL1:MSG needs no module action beyond the UI feed recorded above.

    if (diagLocal)
        LOG_INFO("DIAG915 ovlHR<");
    return ProcessMessage::CONTINUE; // let other modules (phone relay) see it too
}

int32_t OverlandModule::runOnce()
{
    uint32_t now = millis();
    double lat, lon;

    // GSOD diagnostic heartbeat (0.9.28, ESP32): stamp the main-side
    // beat and, once a minute, log both beats — if the TFT side's age
    // grows unbounded, the wedge is in the display task; if this line
    // stops, it is here. DIAGNOSTIC ONLY (see the changelog).
    gOutpostMainBeatMs = now;
#if defined(ARCH_ESP32)
    {
        static uint32_t lastMainHbLog = 0;
        if (now - lastMainHbLog >= 60000) {
            lastMainHbLog = now;
            LOG_INFO("DIAG928 HB main up=%lus tftAge=%lums\n", (unsigned long)(now / 1000),
                     (unsigned long)(now - gOutpostTftBeatMs));
        }
    }
#endif

    if (!bootMigrated) {
        bootMigrated = true;
        bootMigrations(); // 0.9.28 one-time migrations (telemetry default)
    }

    drainCfgQueue(); // 0.9.18: UI-originated config commits land here, on this thread
    drainOutbox();   // 0.9.17: UI-originated sends commit here, on this thread

    sweepPolls(); // close lapsed polls (creator posts results as a MSG)

    if (!bootAnnounced && now > 30000) {
        bootAnnounced = true; // once per boot, after the radio settles
        if (hasStoredProfile())
            announceProfile(); // 0.9.23 item 4: announce on boot
    }

    if (!roomCatsAnnounced && now > 45000) {
        roomCatsAnnounced = true; // 0.9.28: one RCAT per filed room at boot
        for (uint8_t i = 1; i < 8; i++)
            if (roomCatCode[i] != 0 && !slotFree(i))
                sendRoomCat(i);
    }

    if (scanState == SCAN_RUNNING) {
        stepBandScan(); // aborts itself if the mesh needs the radio
        return 25;      // keep stepping promptly until done or aborted
    }

    if (sosActive && (now - lastSosTx) >= SOS_REPEAT_MS) {
        char body[80];
        if (getMyLatLon(lat, lon))
            snprintf(body, sizeof(body), "OVL1:SOS:%.6f,%.6f", lat, lon);
        else
            snprintf(body, sizeof(body), "OVL1:SOS:0,0"); // no fix — still beacon
        sendOvl(body); // SOS stays on channel 0 (public) by design
        lastSosTx = now;
        LOG_INFO("Outpost: SOS beacon sent\n");
    }

    if (crumbEnabled && !sosActive && (now - lastCrumbTx) >= CRUMB_INTERVAL_MS) {
        if (getMyLatLon(lat, lon)) {
            char body[80];
            snprintf(body, sizeof(body), "OVL1:CRUMB:%.6f,%.6f", lat, lon);
            sendOvl(body, 0xFFFFFFFF, convoyChannel());
            lastCrumbTx = now;
            tripLog("CRUMB", "");
            LOG_DEBUG("Outpost: breadcrumb sent\n");
        } else {
            lastCrumbTx = now; // no fix — don't spin
        }
    }

    if (checkinIntervalMin && !sosActive &&
        (lastCheckinTx == 0 || (now - lastCheckinTx) >= (uint32_t)checkinIntervalMin * 60000UL)) {
        sendOvl("OVL1:OK", 0xFFFFFFFF, convoyChannel());
        lastCheckinTx = now;
        tripLog("CHECKIN", "auto");
        LOG_INFO("Outpost: scheduled check-in sent\n");
    }

    return 15000; // ms until next runOnce
}
