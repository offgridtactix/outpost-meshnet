#pragma once

#include "SinglePortModule.h"
#include "concurrency/OSThread.h"
#include "mesh/generated/meshtastic/channel.pb.h" // meshtastic_Channel (cfg-queue channel payload, 0.9.18)

/**
 * OverlandModule — off-grid group-travel features for the Outpost fork.
 *
 * Listens on PRIVATE_APP (portnum 256) for payloads starting with the magic
 * "OVL1:". Any Meshtastic node forwards these as opaque packets; only
 * Outpost nodes (and the companion app) interpret them.
 *
 * Wire format (all ASCII):
 *   OVL1:SOS:<lat>,<lon>        emergency beacon (repeats until cancelled)
 *   OVL1:SOS_CANCEL             stand down a local SOS
 *   OVL1:CRUMB_ON               start local breadcrumb broadcasts (5 min)
 *   OVL1:CRUMB_OFF              stop breadcrumbs
 *   OVL1:CRUMB:<lat>,<lon>      a breadcrumb position blip
 *   OVL1:WP:<lat>,<lon>,<name>[,<CAT>]  shared waypoint; CAT =
 *                               CAMP|WATER|FUEL|VIEW|HAZ|GEN (default GEN)
 *   OVL1:OK                    "I'm OK" check-in
 *   OVL1:MSG:<text>             group text (shown by the app)
 *   OVL1:POLL:<id>:<q>:<o1>|<o2>[|<o3>|<o4>]  group poll (convoy channel)
 *   OVL1:POLLX:<id>:<minutes>  poll expiry companion (0.9.3): sent right
 *                               after POLL by the creator; at lapse the
 *                               poll closes and the creator posts the
 *                               results as a plain MSG. Clients that
 *                               don't know POLLX just show no expiry.
 *   OVL1:VOTE:<id>:<idx>        vote on a poll (0-based option index)
 *   OVL1:PROF:<!hex>:<body>    profile serve (module's own form drops
 *                               the "<": "!<hex>>:"); overheard serves
 *                               are cached in RAM for the deck UI
 *                               (0.9.21 — previously dropped entirely).
 *                               Served/announced bodies carry v=
 *                               refreshed to the serving firmware's
 *                               OUTPOST_VERSION (0.9.23).
 *   OVL1:FRNDLIST?             friends-list request (addressed); the
 *   OVL1:FRNDLIST:<body>       answer body is names only:
 *                               "mut=<0|1>;<short>=<long>;…" — answered
 *                               only when the owner enabled sharing
 *                               (0.9.23 firmware side; clients shipped
 *                               the verbs in app 0.9.45)
 *   OVL1:PROFH:<8hex>          profile hash announce (0.9.21: cached;
 *                               a mismatch marks the cached body stale)
 *   OVL1:META?                  firmware version request (0.9.11): empty
 *                               body, or "<!hex>" naming the target like
 *                               PROF?; the module answers the requester
 *                               OVL1:META:<firmware stamp> itself — the
 *                               DeviceMetadata "<base>-outpost.<ver>"
 *                               string, no client or admin key needed.
 *   OVL1:SCAN?                  band scan request (LOCAL origin only):
 *                               sweeps the region plan's channels for the
 *                               active preset measuring peak RSSI, then
 *                               answers OVL1:SCAN:BEGIN / OVL1:SCANR:<idx>,
 *                               <rssi,...> chunks / OVL1:SCAN:END (0.9.10;
 *                               full format in docs/PROTOCOL.md)
 *
 * Control packets (SOS/SOS_CANCEL/CRUMB_ON/CRUMB_OFF) are only honored when
 * they originate locally (from == our node number) — i.e. sent from the
 * companion app through this node's own radio. Mesh traffic from other nodes
 * triggers rebroadcast-assist and local alerting only.
 *
 * Written against meshtastic/firmware master (module API: SinglePortModule,
 * allocReply, service->sendToMesh, extern meshtastic_Position localPosition).
 */
class OverlandModule : public SinglePortModule, private concurrency::OSThread
{
  public:
    OverlandModule();

    // Read-only UI accessors (no behavior change; module stays headless)
    static OverlandModule *instance;
    bool isSosActive() const { return sosActive; }
    bool isCrumbEnabled() const { return crumbEnabled; }
    uint32_t getLastSosFrom() const { return lastSosSeenFrom; }
    uint32_t getLastSosSeenAt() const { return lastSosSeenAt; } // ms timestamp of last remote SOS

    // UI-driven actions (T-Deck home screen / app)
    void armSos();            // arm the local SOS beacon immediately
    void cancelSos();         // stand down the local SOS beacon
    void sendCheckin();       // one-shot OVL1:OK on the convoy channel
    void setCrumbEnabled(bool on);
    void setCheckinInterval(uint8_t minutes); // 0=off, else 30/60/120 (persisted)
    uint8_t getCheckinInterval() const { return checkinIntervalMin; }

    // Stored operator profile (0.9.0): pushed by a client via PROFSET /
    // PROFCFG (local origin only), persisted in the OutpostPrefs store, and served by the
    // module itself in answer to PROF? — audiences enforced here.
    bool hasStoredProfile() const { return profBody[0] != '\0'; }
    const char *profileAudience() const { return profAud; }
    const char *medicalAudience() const { return profMedAud; }
    // Profile announce (0.9.23): broadcast the stored profile (non-
    // medical form, v= refreshed to this firmware's OUTPOST_VERSION)
    // plus a fresh NodeInfo, so other nodes learn our Outpost identity
    // without having to ask. Called by the module itself once after
    // boot and after every stored-profile change, and by the deck UI's
    // manual Broadcast Profile action (via queueAnnounce()).
    void announceProfile();
    bool queueAnnounce();
    bool queueProfRequest(uint32_t dest);   // OVL1:PROF?<!hex> via the outbox
    bool queueFrndListRequest(uint32_t dest); // OVL1:FRNDLIST? via the outbox
    // Friends-list sharing (0.9.23, batch item 7): whether this radio
    // answers FRNDLIST? at all. Default OFF — a list is names, but it
    // is still the owner's social graph. Persisted in NVS ("flsh").
    bool frndListShared() const { return frndShare; }
    void setFrndListShared(bool on);
    // Last FRNDLIST answer heard (RAM cache for the deck UI, like the
    // received-profile cache): body is "mut=<0|1>;<short>=<long>;…".
    const char *frndListBody(uint32_t num) const; // nullptr = none cached
    uint32_t frndListChangeCount() const { return frndListChanges; }
    uint8_t hostedProfileCount() const { return hostedCount; }
    uint32_t getProfRequestCount() const { return profReqCount; }
    uint32_t getLastProfRequestFrom() const { return lastProfReqFrom; }
    const char *storedProfileBody() const { return profBody; }

    // Received profiles (0.9.21): profiles overheard on the mesh —
    // OVL1:PROF serves and OVL1:PROFH hash announces — cached in RAM
    // keyed by node number for the deck's Nodes list and Node Detail.
    // Before 0.9.21 handleReceived had no PROF:/PROFH: branch at all,
    // so every served profile was dropped and the deck could only
    // ever render its own stored profile.
    const char *recvProfileBody(uint32_t num) const; // nullptr = none cached
    // Cache enumeration for the UI's crew rendering (0.9.27): idx in
    // [0, RECVPROF_MAX); returns nullptr past the last cached entry.
    const char *recvProfileBodyAt(uint8_t idx, uint32_t *numOut) const;
    bool recvProfileStale(uint32_t num) const;       // a PROFH announce disagrees with the cache
    uint32_t recvProfChangeCount() const { return recvProfChanges; } // UI refresh signal

    // On-device profile editor (0.9.6 deck UI): writes go through the
    // exact PROFSET/PROFCFG store path (same NVS keys, same PROFACK hash
    // semantics) as a console-pushed profile — local origin by definition.
    void uiStoreProfile(const char *body) { handleProfSet(body, true); }
    void uiSetAudiences(const char *aud, const char *med, const char *fr = nullptr, const char *rm = nullptr)
    {
        char b[256];
        int n = snprintf(b, sizeof(b), "aud=%s,med=%s", aud, med);
        // 0.9.31: a non-null fr/rm is appended even when EMPTY — the
        // deck's pick-list editor commits through here, and an emptied
        // list must clear the stored set (handleProfCfg clears on an
        // empty value), not silently preserve it. Callers that mean
        // "keep" pass nullptr (the picker path does).
        if (fr)
            n += snprintf(b + n, sizeof(b) - n, ",fr=%s", fr);
        if (rm)
            n += snprintf(b + n, sizeof(b) - n, ",rm=%s", rm);
        (void)n;
        handleProfCfg(b, true);
    }
    // Current pick sets as PROFCFG fragments (deck editor read-back).
    void profFrCsv(char *out, size_t n) const;
    void profRmCsv(char *out, size_t n) const;

    // Band scan (0.9.10): RSSI sweep across the region plan's channels for
    // the active preset (plan derived by RadioLibInterface from the same
    // inputs the firmware configures the radio with). Started on-device
    // (uiStartBandScan) or by a LOCAL OVL1:SCAN? request — never by mesh
    // traffic. The sweep runs in runOnce in small batches and yields to
    // the mesh: it aborts (radio restored first) if a transmission queues
    // up, an RX interrupt pends, or SOS arms. Results stay in RAM for the
    // deck screen and, for wire-requested scans, are answered with
    // OVL1:SCAN:BEGIN / OVL1:SCANR / OVL1:SCAN:END (see PROTOCOL.md).
    enum BandScanState : uint8_t { SCAN_IDLE = 0, SCAN_RUNNING, SCAN_DONE, SCAN_ABORTED, SCAN_BUSY };
    bool uiStartBandScan(); // false when the radio is busy or a scan runs
    BandScanState bandScanState() const { return scanState; }
    uint16_t bandScanChannels() const { return scanCount; }
    uint16_t bandScanProgress() const { return scanIdx; }
    int8_t bandScanRssi(uint16_t i) const { return i < scanCount ? scanRssi[i] : (int8_t)-128; }
    float bandScanFreqMHz(uint16_t i) const { return scanStartMHz + i * scanStepMHz; }
    int32_t bandScanHome() const { return scanHome; }         // plan idx of our channel, -1 = none
    int32_t bandScanNoiseFloor() const { return scanNoise; }  // home-channel floor at scan start

    // UI feed (0.9.0 deck UI): ring of recent Overland traffic, fed from
    // handleReceived (display-only — no wire behavior change). Own chat
    // sends via sendChatMessage are recorded too. Since 0.9.13 the feed
    // also files plain TEXT_MESSAGE_APP channel broadcasts — that is
    // what companion clients actually send as room chat.
    enum FeedKind : uint8_t { FEED_MSG = 1, FEED_OK, FEED_POLL, FEED_VOTE, FEED_WP, FEED_SOS, FEED_BULL };
    struct FeedEntry {
        uint32_t from = 0;
        uint8_t channel = 0;
        uint8_t kind = 0; // FeedKind
        uint32_t time = 0; // rx epoch seconds (envelope rx_time, else getTime(); 0 = no RTC yet)
        char text[64] = {0};
        // Packet-envelope metadata (0.9.3): captured at receipt for chat
        // rendering + (from, packetId) dedupe. packetId 0 = unknown/local.
        uint32_t packetId = 0;
        float snr = 0;
        int32_t rssi = 0;
        int8_t hops = -1; // hop_start - hop_limit; -1 = unknown
        // Check-in stamp (0.9.28): the sender's filed position at the
        // moment a check-in (FEED_OK) was filed, snapshotted from
        // NodeDB at receipt — render-side only, mirroring the app
        // (0.9.66) and console (0.9.110) stamps. 0/0 = no filed
        // position; the stamp then shows the time alone. The wire
        // format is unchanged.
        int32_t latI = 0;
        int32_t lonI = 0;
    };
    static constexpr uint8_t FEED_MAX = 12;
    uint8_t feedCount() const { return feedN; }
    const FeedEntry *feedEntry(uint8_t i) const; // 0 = oldest, nullptr if out of range
    // Render-side check-in stamp (0.9.28): "Nov 17, 1:42 PM" plus the
    // sender's filed position when the entry carries one. Returns
    // false for non-check-in entries and entries with no clock.
    bool feedStamp(const FeedEntry &e, char *out, size_t n) const;

    // Direct messages (0.9.16): addressed OVL1:MSG (the Outpost DM
    // wire) and addressed plain texts, filed per peer for the deck's
    // Direct Message screen. RAM ring like the feed; own sends are
    // recorded by sendDirectMessage, incoming ones by handleReceived.
    // Addressed MSGs are filed here INSTEAD of the channel feed — a
    // DM is not room traffic and never belonged in the Public room.
    struct DmEntry {
        uint32_t peer = 0;
        bool own = false;
        uint32_t time = 0; // epoch seconds (envelope rx_time, else getTime())
        uint32_t packetId = 0;
        char text[64] = {0};
    };
    static constexpr uint8_t DM_MAX = 16;
    uint8_t dmCount() const { return dmN; }
    const DmEntry *dmEntry(uint8_t i) const; // 0 = oldest, nullptr if out of range
    uint32_t dmChangeCount() const { return dmChanges; } // UI refresh signal
    void clearHistory();                                // feed + DM rings (deck "Clear Chat History")

    // Traceroute capture (0.9.16): the last RouteDiscovery response
    // addressed to this node, decoded for the deck Tools screen. The
    // stock TraceRouteModule still owns requests and its own result
    // handling; this is a passive display copy taken in handleReceived.
    bool hasTraceResult() const { return traceValid; }
    uint32_t traceResultFrom() const { return traceFrom; }
    uint32_t traceResultAtMs() const { return traceAtMs; } // millis() when captured
    const meshtastic_RouteDiscovery &traceResult() const { return lastTrace; }

    // Heard Neighbor Info reports (0.9.16): the firmware keeps no
    // neighbor store (the stock module only logs them), so the deck
    // Tools > Neighbors view runs on the last few reports this module
    // has heard this session, one per reporting node.
    struct NeighborReport {
        uint32_t from = 0;
        uint32_t atMs = 0;
        meshtastic_NeighborInfo info = meshtastic_NeighborInfo_init_zero;
    };
    uint8_t neighborReportCount() const { return nbrReportN; }
    const NeighborReport *neighborReport(uint8_t i) const { return i < nbrReportN ? &nbrReports[i] : nullptr; }
    bool sendChatMessage(const char *text, uint8_t channel); // plain TEXT_MESSAGE_APP (0.9.23; was OVL1:MSG)
    bool sendBulletin(const char *text, uint8_t channel);    // OVL1:BULL on a channel (BASECAMP lead)
    bool sendDirectMessage(const char *text, uint32_t dest); // addressed plain text (0.9.23; OVL1:MSG still received)
    bool requestPosition(uint32_t dest); // addressed POSITION_APP want-response ping

    // UI outbox (0.9.17): the queue* twins of the senders above, for the
    // deck UI. The LVGL task only enqueues a bounded copy and returns —
    // the actual radio commit runs later in drainOutbox() on this
    // module's own thread, so a send can never freeze the screen again
    // (the 0.9.14–0.9.16 text-send hang: the whole commit, encode
    // included, ran synchronously on the LVGL task). Return = accepted
    // into the outbox; the senders' own validation re-runs at drain.
    bool queueChatMessage(const char *text, uint8_t channel);
    bool queueBulletin(const char *text, uint8_t channel);
    bool queueDirectMessage(const char *text, uint32_t dest);
    bool queueSendPoll(const char *question, const char * const options[], uint8_t optCount, uint16_t expiryMin);
    bool queueVote(const char *pollId, uint8_t idx);
    bool queuePositionRequest(uint32_t dest);
    // 0.9.23 item 1: queue a stock traceroute start onto this thread.
    // The deck UI used to call TraceRouteModule::startTraceRoute
    // directly on the LVGL task, where its focus/notify + router send
    // path froze the deck (same defect class as the 0.9.17 send
    // freeze the outbox was built to cure).
    bool queueTraceRoute(uint32_t dest);

    // Config-commit queue (0.9.18): the cfg* twins of the deck SETUP
    // saves. A SETUP commit (MeshService::reloadConfig, NodeDB::
    // saveProto, SD backup/restore, factory reset) ends in flash writes
    // under the FS spiLock, whose waits are UNBOUNDED (Lock.cpp takes
    // with portMAX_DELAY; the tree's own MessageStore warns contention
    // "will hang until watchdog reset"). Run synchronously on the LVGL
    // task, any contention froze the lit screen — field-proven by the
    // 0.9.14 Screen Off freeze and the 0.9.17 GPS toggle freeze. The
    // UI now mutates the config structs in place (labels stay truthful)
    // and enqueues only the COMMIT here; drainCfgQueue() (runOnce, this
    // module's thread) executes it. Consecutive reload/uiconfig ops
    // coalesce at drain into one commit over the union of their
    // segment masks; a reboot a handler used to arm after its save is
    // carried on the op and armed by the drain only once that commit
    // has completed. Return = accepted into the queue.
    bool queueCfgReload(uint32_t segmentMask, uint32_t armRebootMs = 0);
    bool queueCfgUiConfig();
    bool queueCfgChannelSave(const meshtastic_Channel &ch); // editor: setChannel + onConfigChanged + save
    // Room creation: the same channel commit, plus the room category
    // store (createRoom runs on the LVGL task too).
    bool queueCfgRoomChannel(const meshtastic_Channel &ch, uint8_t catSlot, uint8_t catCode);
    bool queueCfgOwnerApply(); // reloadOwner(true) + persist DEVICESTATE|NODEDATABASE
    bool queueCfgBackupSd();
    bool queueCfgRestoreSd(); // arms the established reboot at drain, only on success
    bool queueCfgResetNodes();
    bool queueCfgFactoryReset(bool full, uint32_t armRebootMs);
    // Deferred NVS micro-write flushes (the state already changed in
    // RAM on the UI side; only the Preferences write moves here).
    bool queueCfgPrefsNight(bool on);
    bool queueCfgPrefsWake(bool on); // 0.9.21: Wake on New Text persist (CFGP_WAKE)
    bool queueCfgPrefsDash(const char *ord, uint8_t offMask); // 0.9.24: Home dashboard layout persist (CFGP_DASH)
    bool queueCfgPrefsSigWidget();
    bool queueCfgPrefsTcal(bool on, const float m[6]);
    bool queueCfgPrefsModule(); // this module's savePrefs() (check-in interval)

    // Convoy channel: first enabled secondary channel (1-7) with a name, else 0.
    uint8_t convoyChannel();
    const char *convoyName(); // name of that channel, or nullptr

    // Rooms (0.8.0): a room = a secondary channel + a category tag stored
    // locally in NVS (the category also travels inside invite codes).
    // Categories: CONVOY | BASECAMP | TRAIL. Unset defaults to CONVOY.
    const char *roomCategory(uint8_t idx) const;
    // Store a room's category tag (NVS). Public since 0.9.23: the
    // deck UI's invite-join path files the category from the invite
    // it just wrote as a channel.
    void storeRoomCat(uint8_t idx, const char *cat);
    bool slotFree(uint8_t idx) const;   // channel slot 1-7 currently DISABLED
    uint8_t firstFreeSlot() const;      // first free slot 1-7, or 0 if full
    // Create a room on-device: writes the channel via channels.setChannel +
    // onConfigChanged + service->reloadConfig(SEGMENT_CHANNELS) (the same
    // path AdminModule uses), stores the category, and writes the invite
    // code ("OUTPOST:" + base64url(JSON{name,idx,psk,pub,cat}), matching the
    // companion app's format) into inviteOut. Returns false on bad input,
    // busy slot, or a too-small invite buffer.
    bool createRoom(const char *name, const char *cat, bool isPublic, uint8_t slot,
                    char *inviteOut, size_t inviteLen);
    // 0.9.23 item 2: the invite code for an EXISTING joined room
    // (Share Room in the chat Options). Same OUTPOST: envelope as
    // createRoom, built from the live channel + stored category.
    bool inviteForChannel(uint8_t idx, char *inviteOut, size_t inviteLen);

    struct Waypoint {
        char name[24];
        char cat[8]; // CAMP|WATER|FUEL|VIEW|HAZ|GEN
        double lat, lon;
        uint32_t from;
    };
    const Waypoint *getWaypoints(uint8_t &count) const { count = waypointCount; return waypoints; }

    struct Poll {
        char id[8];          // 6 lowercase hex chars
        char question[64];
        char options[4][24];
        uint8_t optCount;
        uint8_t votes[4];
        uint32_t from;
        uint32_t seenAt;     // millis() when received
        uint8_t channel = 0; // channel the poll lives on
        uint32_t expiresMs = 0; // millis() deadline (POLLX); 0 = no expiry
    };
    static constexpr uint8_t MAX_POLLS = 6;
    const Poll *getPolls(uint8_t &count) const { count = pollCount; return polls; }
    bool sendPoll(const char *question, const char * const options[], uint8_t optCount,
                  uint16_t expiryMin = 0);
    bool sendVote(const char *pollId, uint8_t idx);
    bool pollExpired(const Poll &pl) const;      // expiry set and lapsed
    uint8_t activePollCount(uint8_t channel) const; // live polls on a channel
    uint32_t pollChangeCount() const { return pollChanges; } // UI refresh signal

  protected:
    virtual ProcessMessage handleReceived(const meshtastic_MeshPacket &mp) override;
    // PRIVATE_APP (the OVL wire) plus TEXT_MESSAGE_APP: companion clients
    // send room chat as plain channel text, and the deck UI's feed is
    // built from this module — without accepting port 1 the deck never
    // files the room's actual conversation (0.9.13).
    virtual bool wantPacket(const meshtastic_MeshPacket *p) override;
    virtual int32_t runOnce() override;

  private:
    static constexpr uint32_t SOS_REPEAT_MS = 60000;   // re-beacon every 60s
    static constexpr uint32_t CRUMB_INTERVAL_MS = 300000; // breadcrumb every 5 min
    static constexpr uint8_t MAX_WAYPOINTS = 20;

    bool sosActive = false;
    bool crumbEnabled = false;
    uint8_t checkinIntervalMin = 0; // persisted in the OutpostPrefs store ("outpost"/"ckin_min")
    uint32_t lastSosTx = 0;
    uint32_t lastCrumbTx = 0;
    uint32_t lastCheckinTx = 0;
    uint32_t lastSosSeenFrom = 0; // flood-assist: who we already rebroadcast for
    uint32_t lastSosSeenAt = 0;

    Waypoint waypoints[MAX_WAYPOINTS];
    uint8_t waypointCount = 0;

    Poll polls[MAX_POLLS];
    uint8_t pollCount = 0;

    uint8_t roomCatCode[8] = {0}; // per channel idx: 0=unset (reads GENERAL), 1=CONVOY, 2=BASECAMP,
                                  // 3=TRAIL, 4=GENERAL, 5=LOCAL, 6=OUTPOST, 7=EVENT, 8=HUNTING,
                                  // 9=EXPEDITION, 10=RESCUE, 11=FLEET, 12=FLOTILLA (see catFromCode)

    // Stored profile state (NVS keys: prof, paud, maud, frnd, hpr0, hpr1,
    // pfr, prm, flsh)
    char profBody[384] = {0};   // full PROF kv body, medical (m=) included (208 -> 384 in 0.9.31: the encoders budget 190 but a body still over budget after their drops silently lost its tail here)
    // Audience tiers (0.9.23 canonification): PUBLIC | FRIENDS | ROOM |
    // ASK | OFF plus the pick tiers the clients shipped in app 0.9.45 —
    // FRIENDS_ROOMS (friends + private rooms), FRIENDS_PICK (only the
    // fr= node set), ROOMS_PICK (only the rm= channel set). 16 chars:
    // "FRIENDS_ROOMS" + NUL did not fit the old 10-char field at all,
    // so a client-pushed pick tier was silently truncated on store.
    char profAud[16] = "ASK";
    char profMedAud[16] = "ASK";
    uint32_t profFrPick[20] = {0}; // PROFCFG fr= set (FRIENDS_PICK)
    uint8_t profFrPickN = 0;
    uint8_t profRmPick[8] = {0}; // PROFCFG rm= set: channel indexes (ROOMS_PICK)
    uint8_t profRmPickN = 0;
    bool frndShare = false; // FRNDLIST? answers enabled (item 7 toggle)
    struct HostedProf { uint32_t subject; char body[384]; };
    HostedProf hosted[2] = {};
    uint8_t hostedCount = 0;
    uint32_t friendNums[20] = {0};
    uint8_t friendCount = 0;
    bool bootAnnounced = false; // runOnce: one announce shortly after boot
    bool bootMigrated = false;  // runOnce: 0.9.28 one-time boot migrations ran
    bool roomCatsAnnounced = false; // runOnce: boot RCAT announces sent (0.9.28)
    void bootMigrations();          // 0.9.28: telemetry default-on migration (see .cpp)
    void sendRoomCat(uint8_t idx);  // 0.9.28: OVL1:RCAT announce on a room channel
    // FRNDLIST answer cache (RAM, one entry per peer, tiny LRU)
    struct FrndListEntry { uint32_t num = 0; char body[400] = {0}; uint32_t atMs = 0; };
    FrndListEntry frndLists[6] = {};
    uint32_t frndListChanges = 0;
    void handleFrndListReq(const meshtastic_MeshPacket &mp);
    void frndListStore(uint32_t num, const char *body);
    void injectVersion(const char *in, char *out, size_t outLen);
    uint32_t sendText(const char *text, uint32_t dest, uint8_t channel);
    uint32_t profReqCount = 0;    // PROF? requests logged under ASK (RAM)
    uint32_t lastProfReqFrom = 0;

    // Received-profile cache (0.9.21): RAM only, like the feed/DM
    // rings — a profile is a snapshot its owner re-serves on ask, so
    // nothing here earns an NVS write. Bounded at 24 nodes; a new node
    // evicts the least recently heard entry.
    struct RecvProf {
        uint32_t num = 0;
        char body[384] = {0};
        char hash[9] = {0};    // PROFH-form hash of the cached body
        char annHash[9] = {0}; // last PROFH announce heard for this node
        uint32_t atMs = 0;
    };
    static constexpr uint8_t RECVPROF_MAX = 24;
    RecvProf recvProfs[RECVPROF_MAX];
    uint8_t recvProfN = 0;
    uint32_t recvProfChanges = 0; // bumps on store/announce (UI refresh signal)
    RecvProf *recvProfFind(uint32_t num);
    void recvProfStore(uint32_t num, const char *body);
    void handleReceivedProfile(const meshtastic_MeshPacket &mp, const char *body);
    void handleProfAnnounce(const meshtastic_MeshPacket &mp, const char *body);
    void profHashableForm(const char *in, char *out, size_t outLen);

    FeedEntry feed[FEED_MAX];
    uint8_t feedHead = 0; // next write slot
    uint8_t feedN = 0;
    void feedPush(uint32_t from, uint8_t channel, uint8_t kind, const char *text,
                  uint32_t packetId = 0, uint32_t rxEpoch = 0, float snr = 0, int32_t rssi = 0,
                  int8_t hops = -1, int32_t latI = 0, int32_t lonI = 0);
    bool feedHasPacket(uint32_t from, uint32_t packetId) const; // (from,id) dedupe
    void alertArrived(); // 0.9.24: incoming text/SOS alert tone (uiconfig gate, UI targets only)

    DmEntry dm[DM_MAX];
    uint8_t dmHead = 0; // next write slot
    uint8_t dmN = 0;
    uint32_t dmChanges = 0; // bumps on every filed DM (UI refresh signal)
    void dmPush(uint32_t peer, bool own, const char *text, uint32_t packetId = 0, uint32_t rxEpoch = 0);
    bool dmHasPacket(uint32_t peer, bool own, uint32_t packetId) const; // (peer,own,id) dedupe

    // UI outbox storage (0.9.17): bounded SPSC ring with the same
    // discipline as the feed/DM rings — bounded array writes, no locks,
    // no waits. Producer = the LVGL task (the queue* calls); consumer =
    // runOnce via drainOutbox(). Single producer + single consumer, so
    // per-channel FIFO order is preserved end to end.
    enum ObKind : uint8_t { OB_CHAT, OB_BULL, OB_DM, OB_RAW, OB_POLL, OB_VOTE, OB_POSREQ, OB_ANNOUNCE, OB_TRACE };
    struct OutboxEntry {
        uint8_t kind = OB_CHAT;
        uint8_t channel = 0;
        uint32_t dest = 0xFFFFFFFF;
        char text[216] = {0}; // message text / poll question / vote poll id / raw OVL body (OB_RAW)
        char opts[4][24] = {}; // poll options (OB_POLL only)
        uint8_t optCount = 0;  // OB_POLL
        uint8_t idx = 0;       // OB_VOTE: option index
        uint16_t expiryMin = 0; // OB_POLL
    };
    static constexpr uint8_t OUTBOX_MAX = 8;
    OutboxEntry outbox[OUTBOX_MAX];
    volatile uint8_t obHead = 0; // next write slot (producer)
    volatile uint8_t obTail = 0; // next drain slot (consumer)
    volatile uint8_t obN = 0;    // entries waiting
    bool obEnqueue(const OutboxEntry &e); // producer side; wakes runOnce
    void drainOutbox();                   // consumer side (runOnce only)

    // Config-commit queue storage (0.9.18): same SPSC ring discipline
    // as the send outbox — bounded array writes, no locks, no waits.
    // Producer = the LVGL task (the queueCfg* calls); consumer =
    // runOnce via drainCfgQueue(), which runs BEFORE drainOutbox() so a
    // channel created in the same breath as a send to it exists first.
    enum CfgKind : uint8_t {
        CFG_RELOAD,     // service->reloadConfig(mask) — coalescible
        CFG_UICONFIG,   // nodeDB->saveProto(uiconfig) — coalescible
        CFG_CHANNEL,    // channels.setChannel + onConfigChanged + reloadConfig(SEGMENT_CHANNELS)
        CFG_OWNER,      // reloadOwner(true) + reloadConfig(SEGMENT_DEVICESTATE|SEGMENT_NODEDATABASE)
        CFG_BACKUP_SD,  // nodeDB->backupPreferences(SD)
        CFG_RESTORE_SD, // nodeDB->restorePreferences(SD); reboot arm only on success
        CFG_RESET_NODES,
        CFG_FACTORY,    // nodeDB->factoryReset(full)
        CFG_PREFS       // deferred NVS micro-write flush (prefsMask picks which)
    };
    enum CfgPrefsBit : uint8_t { CFGP_NIGHT = 1, CFGP_SIGW = 2, CFGP_TCAL = 4, CFGP_MODULE = 8, CFGP_WAKE = 16, CFGP_DASH = 32 };
    struct CfgEntry {
        uint8_t kind = CFG_RELOAD;
        uint32_t mask = 0;        // CFG_RELOAD: segment mask
        uint32_t armRebootMs = 0; // arm rebootAtMsec this long after the commit completes
        bool armOnSuccess = false; // CFG_RESTORE_SD: arm only when the op reports success
        bool full = false;         // CFG_FACTORY: full (true) vs configuration-only reset
        meshtastic_Channel channel = meshtastic_Channel_init_zero; // CFG_CHANNEL payload
        uint8_t chanCatSlot = 0;   // CFG_CHANNEL (room create): also store this category…
        uint8_t chanCatCode = 0;   // …(roomCatCode value) on that slot at drain; slot 0 = none
        uint8_t prefsMask = 0;     // CFG_PREFS: CfgPrefsBit set
        bool prefsNight = false;   // CFGP_NIGHT value
        bool prefsWake = true;     // CFGP_WAKE value (0.9.21 Wake on New Text)
        bool prefsTcalOn = false;  // CFGP_TCAL value…
        float prefsTcalM[6] = {1, 0, 0, 0, 1, 0}; // …and its correction affine
        char prefsDashOrd[8] = {}; // CFGP_DASH: block ids in display order, e.g. "01234"
        uint8_t prefsDashOff = 0;  // CFGP_DASH: hidden-block bitmask
    };
    static constexpr uint8_t CFGQ_MAX = 12;
    CfgEntry cfgq[CFGQ_MAX];
    volatile uint8_t cfgHead = 0; // next write slot (producer)
    volatile uint8_t cfgTail = 0; // next drain slot (consumer)
    volatile uint8_t cfgN = 0;    // entries waiting
    bool cfgEnqueue(const CfgEntry &e); // producer side; wakes runOnce
    void drainCfgQueue();               // consumer side (runOnce only)
    void execCfgPrefs(const CfgEntry &e);

    meshtastic_RouteDiscovery lastTrace = meshtastic_RouteDiscovery_init_zero;
    uint32_t traceFrom = 0;
    uint32_t traceAtMs = 0;
    bool traceValid = false;

    // Heard Neighbor Info reports (0.9.16): storage half. The struct,
    // the count and the accessor live in the public section above (the
    // deck Tools screen reads them); see the note there.
    static constexpr uint8_t NBR_MAX = 6;
    NeighborReport nbrReports[NBR_MAX];
    uint8_t nbrReportN = 0;
    void nbrPush(const meshtastic_NeighborInfo &info, uint32_t from);

    // Poll expiry (0.9.3): POLLX may beat its POLL here — park it briefly.
    struct PendingExpiry { char id[8]; uint16_t minutes; uint32_t atMs; };
    PendingExpiry pendingExp[4] = {};
    uint32_t pollChanges = 0; // bumps on store/vote/expire (UI refresh signal)
    void handlePollX(const char *body);
    void sweepPolls(); // runOnce: close lapsed polls, post results if ours
    void parseFriends(const char *csv);
    uint32_t profSubjectOf(const char *body);
    void handleProfSet(const char *body, bool isLocal);
    void handleProfCfg(const char *body, bool isLocal);
    void handleFrndSet(const char *body, bool isLocal);
    void handleProfRequest(const meshtastic_MeshPacket &mp, const char *body);
    void handleMetaRequest(const meshtastic_MeshPacket &mp, const char *body);    bool tierAllows(const char *tier, uint8_t channel, uint32_t from);
    void stripMedical(const char *in, char *out, size_t outLen);
    void profHashHex(const char *bodyNoMed, char out[9]);
    void sendProfAck();
    void saveProfilePrefs();

    // Band scan state (RAM only; a scan is a snapshot, not a record)
    static constexpr uint16_t SCAN_MAX = 256; // widest plan: 208 slots (125 kHz BW in a 26 MHz region)
    BandScanState scanState = SCAN_IDLE;
    bool scanWireReply = false; // answer with OVL1 result chunks when done
    uint16_t scanCount = 0;     // channels in the plan snapshot
    uint16_t scanIdx = 0;       // next channel to sample (= progress)
    float scanStartMHz = 0;     // center freq of channel 0
    float scanStepMHz = 0;      // channel spacing of the plan
    int32_t scanHome = -1;
    int32_t scanNoise = -120;
    int8_t scanRssi[SCAN_MAX];
    void startBandScan(bool wireReply);
    void stepBandScan();             // runOnce: sample the next batch
    void finishBandScan(bool aborted); // restore the radio, then report

    uint32_t sendOvl(const char *body, uint32_t dest = 0xFFFFFFFF, uint8_t channel = 0); // returns packet id
    bool getMyLatLon(double &lat, double &lon);
    void handleSos(const meshtastic_MeshPacket &mp, const char *body);
    void handleWaypoint(const meshtastic_MeshPacket &mp, const char *body);
    void handlePoll(const meshtastic_MeshPacket &mp, const char *body);
    void handleVote(const meshtastic_MeshPacket &mp, const char *body);
    void storeWaypoint(uint32_t from, double lat, double lon, const char *name, const char *cat);
    void storePoll(uint32_t from, const char *id, const char *question,
                   const char * const options[], uint8_t optCount, uint8_t channel);
    Poll *findPoll(const char *id);
    void tripLog(const char *event, const char *detail);
    void loadPrefs();
    void savePrefs();
    void healOwnPublicKey(); // 0.8.2: repair a keyless own NodeDB entry (see .cpp)
    void healFossilSelfRecord(); // 0.9.28: Decision 5 firmware leg (see .cpp)
};

// GSOD diagnostic heartbeats (0.9.28, ESP32 UI targets): millis() of
// each side's last beat — the module thread stamps gOutpostMainBeatMs
// from runOnce, the TFT task stamps gOutpostTftBeatMs from the UI
// tick. Each side's heartbeat log line reports the OTHER side's beat
// age, so a wedge names its task in the serial log (and the task
// watchdog, subscribed by both tasks, panics into the coredump if a
// beat stops past its timeout). Defined in OverlandModule.cpp.
extern volatile uint32_t gOutpostMainBeatMs;
extern volatile uint32_t gOutpostTftBeatMs;
