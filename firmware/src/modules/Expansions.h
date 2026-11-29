#pragma once
// Outpost Expansion Apps — deck host (P1, firmware 0.9.4).
//
// Implements docs/APPS.md on the T-Deck: a sandboxed Lua 5.4 runtime
// (vendored in src/lua/, no io/os/debug/package libs), the Sandbox API v1
// surface (ui/mesh/rf/pos/node/store/time/sensors/log), the RF packet
// sampler behind rf.* + the Home signal widget, and the SETUP ->
// EXPANSIONS store (catalog fetch over the deck's Wi-Fi, sha256-verified
// .oapp installs to SD /apps/<id>/). Apps never see keys, config, the
// filesystem or the network — those functions simply do not exist here.
//
// Threading: a low-priority FreeRTOS task runs Lua; the UI composites
// frames on the TFT task from the double-buffered Frame below; radio
// threads only enqueue events. LVGL is never touched off the TFT task.
#include <stdint.h>
#include <stddef.h>

namespace Expansions {

// Construct the promiscuous feed module (called once from Modules.cpp).
void registerModule();

// ---------- registry / store (UI-facing, TFT-task safe reads) ----------
struct AppInfo {
    char id[33] = {0};
    char name[40] = {0};
    char version[16] = {0};
    char tagline[112] = {0};
    char author[24] = {0};
    uint32_t size = 0;          // package bytes (catalog entries)
    bool installed = false;
    char installedVer[16] = {0}; // installed version when it differs (update rows)
    bool enabled = true;
    uint8_t crashes = 0;
    bool updateAvail = false;   // catalog version > installed version
    bool apiOk = true;          // api range covers host level 1 + deck platform
    char widgetKind[16] = {0};  // manifest widget declaration ("" = none)
    char caps[160] = {0};       // capabilities, ", "-joined, for the Get screen
};

void init(); // lazy one-time setup (SD registry scan); called by UI + runtime
bool sdPresent();
bool wifiUp();

enum StoreState : uint8_t {
    STORE_IDLE = 0,   // nothing fetched yet this session (cache may exist)
    STORE_FETCHING,   // catalog download in flight
    STORE_READY,      // catalog list below is current (fetched or cached)
    STORE_ERROR,      // last op failed; storeStatus() says why
    STORE_INSTALLING  // a package download/install is in flight
};
StoreState storeState();
const char *storeStatus();    // short human line for the store screen
void storeRefresh();          // async: fetch catalog (needs Wi-Fi + SD)
void storeInstall(const char *id); // async: download + verify + install/update
int catalogCount();
const AppInfo *catalogApp(int i);   // store segment rows (catalog merged w/ installed state)
int installedCount();
const AppInfo *installedApp(int i); // installed segment rows
void removeApp(const char *id);     // deletes the app folder incl. its data
void setEnabled(const char *id, bool en); // enabling resets the crash counter
int updateCount();                  // badge for the SETUP row

// ---------- runtime ----------
bool appRunning();
const char *runningAppId();   // "" when none
const char *runningAppName(); // "" when none
void launchApp(const char *id);
void stopApp();               // user close: not a crash, counter untouched
const char *lastError();      // last crash/disable line for the Apps screen

// ---------- frame exchange (engine -> UI) ----------
// Colors: top byte 0xAA = literal 0xRRGGBB follows in low 24 bits;
// the PAL_* codes resolve against the UI palette at composite time.
constexpr uint32_t COL_LITERAL = 0xAA000000u;
constexpr uint32_t COL_PAL_TEXT = 0xBB000001u;
constexpr uint32_t COL_PAL_DIM = 0xBB000002u;
constexpr uint32_t COL_PAL_AMBER = 0xBB000003u;
constexpr uint32_t COL_PAL_GREEN = 0xBB000004u;
constexpr uint32_t COL_PAL_RED = 0xBB000005u;
constexpr uint32_t COL_PAL_PANEL = 0xBB000006u;
constexpr uint32_t COL_PAL_BG = 0xBB000007u;

enum CmdType : uint8_t {
    C_TEXT = 1, C_RECT, C_LINE, C_CIRCLE, C_CHART, C_LIST, C_BUTTON, C_FIELD
};
struct Cmd {
    CmdType type = C_TEXT;
    int x = 0, y = 0, w = 0, h = 0;      // line: w/h = x2/y2; circle: w = radius
    uint32_t color = COL_PAL_TEXT;      // text/line/stroke color
    uint32_t fill = 0;                  // rect/circle fill (0 = no fill)
    bool hasFill = false;
    int fontSize = 0;                   // text: 0 = default 14
    uint8_t align = 0;                  // text: 0 left, 1 center, 2 right
    int cb = -1;                        // callback id (button/list/field), -1 none
    char text[128] = {0};               // text / button label / field label
    char text2[96] = {0};               // field value
    // chart scalars; the series live in the frame-level chart pools
    uint8_t chartN = 0, chartN2 = 0;
    float chartMin = 0, chartMax = 0;
    bool chartFill = false, chartDashed2 = false;
    // list rows live in the frame-level list pool: [itemOff, itemOff+itemCount)
    uint8_t itemOff = 0, itemCount = 0;
};
struct Frame {
    uint32_t gen = 0;
    uint32_t bg = COL_PAL_BG;           // ui.clear color
    bool hasBg = false;
    char title[64] = {0};
    char status[96] = {0};
    char toast[96] = {0};               // transient; cleared on next frame
    uint8_t count = 0;
    Cmd cmds[56];
    // Frame-level payload pools (one chart + one list per frame is the
    // API's shape; series/rows are bulky so they don't live in Cmd).
    float chartA[96] = {0}, chartB[96] = {0};
    char listPool[48][96] = {};
    uint8_t listPoolN = 0;
};
// Acquire the newest complete frame (nullptr if none yet). The pointer
// stays valid until releaseFrame(); rendering must be quick.
const Frame *acquireFrame();
void releaseFrame();

// ---------- input (UI -> engine) ----------
void postKey(const char *key);              // "a", "left", "enter", ...
void postTap(int x, int y);                 // logical canvas coords
void postBall(int dx, int dy);              // trackball steps
void postControl(int cb, int arg);          // button tap / list select (arg = 1-based idx)
void postField(int cb, const char *text);   // field submit

// ---------- RF feed / home widgets ----------
bool hasSnr();
float lastSnr();
bool hasNoise();
float noiseFloorDb();
uint32_t rxPackets();
uint32_t txPackets();
uint32_t txAirtimeMs();
int snrSeries(float *out, int maxN);        // recent SNR samples, oldest first
// The app claiming the Home "signal" widget slot (installed + enabled +
// declares widget kind "signal"), or nullptr. Tap on that slot launches it.
const char *signalWidgetApp();
bool signalWidgetOn(); // D2: widget ships ON; toggled in SETUP (Display)
void setSignalWidgetOn(bool on); // RAM only since 0.9.18 — persistence is separate
void persistSignalWidgetOn();    // write the current value to the FS store (cfg-queue drain calls this)

// Mesh status widget figures are read from NodeDB/airTime by the UI
// directly; Sun & position uses the native Almanac — neither needs us.

} // namespace Expansions
