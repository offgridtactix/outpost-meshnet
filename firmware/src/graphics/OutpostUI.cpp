// Outpost UI (T-Deck, LVGL v9, standalone): seven tab screens (Home, Nodes,
// Chat, SOS, Rooms, Profile, Setup) sharing a bottom tab bar, plus tool
// sub-screens. Plain LVGL objects loaded with lv_screen_load_anim().
// Since 0.9.0 this is a full takeover — no stock device-ui fallback.

// Whole-file guard (0.9.23): headless envs whose src_filter sweeps in
// all of src/ (e.g. tracker-t1000-e) have no LVGL — compile this TU to
// nothing there instead of failing on lvgl.h.
#ifdef HAS_OUTPOST_UI

#include "OutpostUI.h"
#include "modules/OverlandModule.h"
#include "modules/Expansions.h"
#include "NodeDB.h"
#include "Channels.h"
#include "MeshService.h"
#include "PowerStatus.h"
#if !MESHTASTIC_EXCLUDE_TRACEROUTE
#include "modules/TraceRouteModule.h" // traceRouteModule (0.9.16 Tools)
#endif
#include "mesh/generated/meshtastic/apponly.pb.h" // meshtastic_ChannelSet (channel QR, 0.9.16)
#include <pb_encode.h>
#include <ctype.h>
#include "modules/OutpostFieldGuide.h"
#include "modules/OverlandAlmanac.h"
#include "graphics/view/TFT/Themes.h"
#include "gps/RTC.h"
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <FS.h>
#include <SD.h>

#if defined(ARCH_ESP32)
#include "modules/OutpostPrefs.h" // 0.9.26: UI prefs live in the FS-backed store (was raw NVS Preferences)
#include "esp_heap_caps.h"
#include "esp_task_wdt.h" // 0.9.28: GSOD diagnostic (TFT task watchdog subscription)
#endif

#if defined(HAS_I2S)
#include "main.h" // brings AudioThread.h + the audioThread extern, in the include order the base expects (0.9.24)
#endif

extern uint32_t rebootAtMsec; // main.h — the stock "reboot soon" trigger

// Last touch press's raw (panel sample, pre-transform) and mid
// (post-transform, pre-TOUCHCAL correction) coordinates, defined in
// LGFXDriver.h and written by touchpad_read on each press edge. The
// Touch Test result lines read them beside the delivered point. MUST
// stay at global scope: inside the namespaces below, the same
// declaration would name different (internal) variables.
extern volatile int16_t gOvlTouchLastRawX, gOvlTouchLastRawY, gOvlTouchLastMidX, gOvlTouchLastMidY;
// Weak fallbacks (Indicator ms2): the LGFXDriver.h definitions exist
// only where the build patches in the touch log (T-Deck envs since the
// 0.9.12 patcher gating); on other OutpostUI targets nothing defines
// these, and the Touch Test's reads failed to link. Weak definitions
// here yield to the driver's strong ones where present; elsewhere the
// stage values stay -1 (no raw/mid kept) and only delivered points show.
volatile int16_t gOvlTouchLastRawX __attribute__((weak)) = -1;
volatile int16_t gOvlTouchLastRawY __attribute__((weak)) = -1;
volatile int16_t gOvlTouchLastMidX __attribute__((weak)) = -1;
volatile int16_t gOvlTouchLastMidY __attribute__((weak)) = -1;

// Runtime backlight setter published by the device-ui LGFXDriver on
// T-Deck builds (OUTPOST_PATCH_BRIGHT, 0.9.16): stock applies
// uiconfig.screen_brightness inside TFTView, which never runs under
// the takeover. Weak fallback (same pattern as the touch globals
// above): on targets whose driver header is unpatched the pointer
// stays null and the Brightness control still writes the stock
// uiconfig field — it just cannot move the panel at runtime there.
void (*gOutpostSetBrightness)(uint8_t) __attribute__((weak)) = nullptr;

// Screen-timeout setter published by the LGFXDriver constructors on
// T-Deck builds (OUTPOST_PATCH_SCREENTIMEOUT, 0.9.23 item 11): the
// driver's blanking timeout is a compile-time 30 s default that stock
// refreshes from its own settings UI — which never runs under the
// takeover, so the deck blanked at ~30 s whatever SETUP said. The UI
// pushes config.display.screen_on_secs through this hook (tick keeps
// it in sync, so SETUP cycles and console writes both land). Weak
// null fallback on unpatched targets, same pattern as brightness.
void (*gOutpostSetScreenTimeout)(uint16_t) __attribute__((weak)) = nullptr;

extern uint32_t shutdownAtMsec; // main.h — the stock "shutdown soon" trigger

namespace OutpostUI {
namespace {

// ---------- palette (night-mode aware) ----------
bool night = false;
uint32_t cBg() { return 0xff000000; } // 0.9.26: pure black, day and night (owner's call). Only the
// background changed — cPanel and the rest of the palette are untouched, so
// the SETUP tabs keep their fill and edge against it.
uint32_t cPanel() { return night ? 0xff140402 : 0xff161c14; }
uint32_t cAccent() { return night ? 0xffFF2A1A : 0xffFFB300; }
uint32_t cText() { return night ? 0xffff8a7a : 0xffe8e6d9; }
uint32_t cDim() { return night ? 0xff7a3a32 : 0xff9a9a8a; }
uint32_t cRed() { return night ? 0xffff2a1a : 0xffe53935; }
uint32_t cGreen() { return night ? 0xffff2a1a : 0xff7cfc00; }
uint32_t cCyan() { return night ? 0xff7a3a32 : 0xff4dd0e1; }

// Per-node shortname chip color (0.9.30): deterministic from the node
// number — the same node gets the same color on the deck, the
// Indicator, and every other Outpost client — using the Android app's
// badge palette. The own node keeps the accent amber. (0.9.23 painted
// every non-own chip flat 0x4dd0e1; the owner, 2026-11-18: "shouldnt they
// be different colors?")
uint32_t nodeChipColor(uint32_t nodeNum, bool own)
{
    if (own)
        return cAccent();
    static const uint32_t pal[10] = {0xe53935, 0xfb8c00, 0xfdd835, 0x43a047, 0x00acc1,
                                     0x1e88e5, 0x5e35b1, 0x8e24aa, 0xec407a, 0x9e9e9e};
    uint32_t h = nodeNum * 2654435761u; // Knuth multiplicative hash — spreads sequential node numbers
    return pal[(h >> 24) % 10];
}

// Chip label color for a chip background: dark text on light chips,
// white on dark ones (the palette's deep colors made the old fixed
// dark text unreadable).
uint32_t nodeChipTextColor(uint32_t chip)
{
    uint32_t r = (chip >> 16) & 0xff, g = (chip >> 8) & 0xff, b = chip & 0xff;
    uint32_t lum = (r * 299 + g * 587 + b * 114) / 1000;
    return lum >= 140 ? 0xff101408 : 0xffffffff;
}

void styleScreen(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, lv_color_hex(cBg()), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);
    // Indicator ms2: layout is authored at 320x240; on a larger canvas
    // (480x480) scale the screen root about its top-left so it fills
    // the panel. LVGL routes pointer input through the same transform,
    // so touch stays registered with the visuals. No-op at 320x240.
    lv_display_t *disp = lv_obj_get_display(scr);
    int32_t dw = lv_display_get_horizontal_resolution(disp);
    int32_t dh = lv_display_get_vertical_resolution(disp);
    if (dw > 320 && dh > 240) {
        lv_obj_set_style_transform_pivot_x(scr, 0, LV_PART_MAIN);
        lv_obj_set_style_transform_pivot_y(scr, 0, LV_PART_MAIN);
        lv_obj_set_style_transform_scale_x(scr, dw * 256 / 320, LV_PART_MAIN);
        lv_obj_set_style_transform_scale_y(scr, dh * 256 / 240, LV_PART_MAIN);
    }
}

lv_obj_t *mkLabel(lv_obj_t *parent, const char *txt, int x, int y, int w,
                  uint32_t color, const lv_font_t *font = nullptr)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, txt);
    lv_obj_set_pos(l, x, y);
    lv_obj_set_width(l, w);
    lv_obj_set_style_text_color(l, lv_color_hex(color), LV_PART_MAIN);
    if (font)
        lv_obj_set_style_text_font(l, font, LV_PART_MAIN);
    return l;
}

lv_obj_t *mkButton(lv_obj_t *parent, const char *txt, int x, int y, int w, int h,
                   lv_event_cb_t cb, void *data, uint32_t bg, uint32_t fg)
{
    lv_obj_t *b = lv_btn_create(parent);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), LV_PART_MAIN);
    lv_obj_set_style_radius(b, 8, LV_PART_MAIN);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, txt);
    lv_obj_center(l);
    lv_obj_set_style_text_color(l, lv_color_hex(fg), LV_PART_MAIN);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_16, LV_PART_MAIN);
    if (cb)
        lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, data);
    return b;
}

// 0.9.26: the SETUP-tab treatment for the plain-object list rows
// (Nodes / Rooms / CHAT). The pale bottom edge on the SETUP category
// buttons is the LVGL default theme's button shadow: the device-ui's
// generated UI re-inits lv_theme_default with dark=false
// (meshtastic-device-ui/generated/ui_320x240/ui.c), so styles.btn
// carries a button shadow — grey, width LV_DPX(3), opa 50, offset_y
// LV_DPX(4) (lvgl lv_theme_default.c, styles.btn init). Plain lv_obj
// rows receive styles.card instead, which has no shadow — hence no
// edge. Reproduce the shadow set locally. The rows stay plain objects
// (the 0.9.6/0.9.7 sliced-glyph history rules out lv_btn for them);
// fill (cPanel) and radius (8, as mkButton sets) already match at the
// call sites.
void styleTabRow(lv_obj_t *row)
{
    lv_obj_set_style_shadow_color(row, lv_palette_main(LV_PALETTE_GREY), LV_PART_MAIN);
    lv_obj_set_style_shadow_width(row, LV_DPX(3), LV_PART_MAIN);
    lv_obj_set_style_shadow_opa(row, LV_OPA_50, LV_PART_MAIN);
    lv_obj_set_style_shadow_offset_y(row, LV_DPX(4), LV_PART_MAIN);
}

// ---------- screens ----------
lv_obj_t *sHome = nullptr, *sPolls = nullptr, *sPollNew = nullptr;
lv_obj_t *sAlmanac = nullptr, *sGuide = nullptr, *sGuideText = nullptr;
lv_obj_t *sRoomNew = nullptr, *sRoomInvite = nullptr;
lv_obj_t *sTouchTest = nullptr;
lv_obj_t *sBandScan = nullptr; // 0.9.10
lv_obj_t *sBtNotice = nullptr; // 0.9.11: Bluetooth-apply restart notice
lv_obj_t *btNoticeLabel = nullptr;
lv_obj_t *sNodes = nullptr, *sNodeDetail = nullptr, *sRooms = nullptr;
lv_obj_t *sFriendsView = nullptr; // 0.9.23 item 7
lv_obj_t *sChat = nullptr, *sSos = nullptr, *sProfile = nullptr, *sSetup = nullptr;
lv_obj_t *sProfText = nullptr, *sProfPick = nullptr, *sMap = nullptr; // 0.9.6: profile editor + map plot
// Expansions screens (0.9.4): store/installed list, app runner, RF mini-view
lv_obj_t *sApps = nullptr, *sAppRun = nullptr, *sAppInfo = nullptr;
lv_obj_t *appsBody = nullptr, *appsStatus = nullptr;
lv_obj_t *appsSegStoreBtn = nullptr, *appsSegInstBtn = nullptr;
bool appsStoreSeg = true;   // Apps screen segment: true = Store, false = Installed
uint32_t appsSigSeen = 0;   // tick() change detection for the Apps screen
lv_obj_t *appRunTitle = nullptr, *appRunBody = nullptr, *appRunStatus = nullptr;
lv_obj_t *appRunCanvas = nullptr, *appFieldPanel = nullptr, *taAppField = nullptr;
uint32_t appRunGen = 0;     // last composited frame generation
int appFieldCb = -1;        // callback id of the field being edited
lv_obj_t *appInfoBody = nullptr;
// Home widget deck (0.9.4): three glance columns in the old strip slot
lv_obj_t *deckSigVal = nullptr, *deckMeshVal = nullptr, *deckSunVal = nullptr;
// Scrollable Home dashboard (0.9.24): the blocks live in homeScroll and
// are stacked by layoutHomeBlocks() per the SETUP > Dashboard prefs.
lv_obj_t *homeScroll = nullptr, *homeRoomPanel = nullptr, *homeTiles1 = nullptr, *homeTiles2 = nullptr;
lv_obj_t *homeDeckPanel = nullptr;
lv_obj_t *deckMeshVal2 = nullptr, *deckSunVal2 = nullptr;
lv_obj_t *deckSigSpark = nullptr;
lv_point_precise_t deckSparkPts[24];
// band-scan state (0.9.10) — declared up here: the night-mode rebuild
// (below) deletes the screen and must null these out.
lv_obj_t *scanStatus = nullptr, *scanDetail = nullptr, *scanGraph = nullptr;
lv_obj_t *scanFloorLine = nullptr, *scanPeakMark = nullptr;
lv_obj_t *scanBars[156] = {};
uint16_t scanBarsBuilt = 0;
uint32_t scanSigSeen = 0xFFFFFFFF;
// touch-test state (0.8.1 diagnostic screen)
lv_obj_t *touchReadout = nullptr, *touchStats = nullptr;
lv_obj_t *touchTargets[9] = {};
lv_obj_t *touchMarkers[16] = {};
uint8_t touchMarkerIdx = 0;
uint32_t touchCount = 0;
uint8_t touchHitMask = 0;
// Persistent per-target results (0.9.7): each target keeps the numbers of
// its CLOSEST tap in a label beside it, so one photo of the screen shows
// the whole 9-point error field at once (the calibration fit input).
lv_obj_t *touchResults[9] = {};
long touchBestD2[9];
// (The gOvlTouchLast* stage globals the result lines read are
// declared at file scope above — they must live outside these
// namespaces to name the LGFXDriver definitions.)
lv_obj_t *convoyLabel = nullptr, *statusLabel = nullptr, *crumbBtnLabel = nullptr;
lv_obj_t *ckinLabel = nullptr, *pollsBody = nullptr, *almanacBody = nullptr;
lv_obj_t *guideBody = nullptr, *guideTextLabel = nullptr;
lv_obj_t *taQuestion = nullptr, *taOpts[4] = {nullptr, nullptr, nullptr, nullptr};
lv_obj_t *taRoomName = nullptr, *roomCatLabel = nullptr, *roomPrivLabel = nullptr;
lv_obj_t *roomSlotLabel = nullptr, *roomMsgLabel = nullptr;
lv_obj_t *roomInfoLabel = nullptr, *roomInviteLabel = nullptr;
lv_obj_t *roomInviteTitle = nullptr; // 0.9.23: "ROOM CREATED" vs "SHARE ROOM"
// tab-screen widgets (0.9.0)
lv_obj_t *nodesBody = nullptr, *nodesTitle = nullptr;
lv_obj_t *detailTitle = nullptr, *detailBody = nullptr, *detailNote = nullptr;
lv_obj_t *roomsBody = nullptr;
// Rooms nav (0.9.13): the header button + tab bar are registered once at
// build, but the conversation rows are rebuilt by every refreshRooms() —
// the row objects and the static controls are kept here so refreshRooms
// can re-register the screen's nav group WITH the live rows. Until now
// the rows were never in the group at all, so trackball focus cycled
// New Room -> tabs and could never reach a conversation.
lv_obj_t *roomsNewBtn = nullptr;
lv_obj_t *roomsTabs[7] = {}; // TAB_COUNT entries; the enum is declared below
lv_obj_t *roomRowObjs[8] = {};
uint8_t roomRowCount = 0;
lv_obj_t *chatBody = nullptr, *chatTitle = nullptr, *chatChLabel = nullptr, *taChat = nullptr;
lv_obj_t *chatPollsLabel = nullptr; // chat action-row Polls button label (badge)
// Room action row (0.9.5): three slots whose order + lead follow the open
// room's Category (emphasis only — nothing is ever hidden or disabled).
lv_obj_t *chatActBtn[3] = {};
lv_obj_t *chatActLabel[3] = {};
lv_obj_t *chatSendLabel = nullptr;
// Options collapse (0.9.19): the header's action buttons live behind a
// single Options button; session-only state, collapsed on chat entry.
lv_obj_t *chatOptsBtn = nullptr, *chatPollsBtn = nullptr;
lv_obj_t *chatSwitchBtn = nullptr, *chatShareBtn = nullptr; // 0.9.23 item 2: Options row 2
bool chatOptsOpen = false;
// Unified CHAT list (0.9.23 item 3): the CHAT tab's home screen —
// rooms + DM conversations in one list. Filter cycles All / Rooms /
// DMs. (The dead-tree teardown below also nulls these.)
lv_obj_t *sChatList = nullptr, *chatListBody = nullptr, *chatListFilterLabel = nullptr;
lv_obj_t *chatListFilterBtn = nullptr;
uint8_t dmUnreadN(uint32_t peer); // unread store, defined below
void refreshChatList();           // defined with the CHAT list below
lv_obj_t *chatListTabs[7] = {};
lv_obj_t *chatListRowObjs[24] = {};
uint8_t chatListRowCount = 0;
uint8_t chatListFilter = 0; // 0 All, 1 Rooms, 2 DMs
// APPS hub (0.9.23 item 8): the old ROOMS tab's screen.
lv_obj_t *sAppsHub = nullptr;
// Nodes search collapse (0.9.23, Nov 9 batch): the search field is
// hidden until the header's Find button drops it down.
lv_obj_t *nodesSearchBtn = nullptr;
bool nodesSearchOpen = false;
// Home room picklist (0.9.23 item 19): -1 = show the convoy room.
int homePickCh = -1;
// Home notice tap target (0.9.23 item 18), painted by paintHomeNotice.
bool homeNoticeValid = false, homeNoticeIsDm = false;
uint32_t homeNoticePeer = 0;
uint8_t homeNoticeCh = 0;
// DM invite join (0.9.23 item 16): latest invite text in the open
// DM thread + its button.
lv_obj_t *dmJoinBtn = nullptr;
char dmInviteText[256] = "";
// Channel-editor GPS privacy staging (0.9.23 item 9).
uint32_t chanPrecStage = 0;
lv_obj_t *chanPrecLabel = nullptr;
void applyChatOpts();          // defined with the chat screen below
void clearUnreadChat(uint8_t ch); // unread store, defined below
void clearUnreadDm(uint32_t peer);
// Unread store (0.9.19): one state feeds the Home notice and the
// CHAT tab badge. Registry of badge labels, one per built tab bar.
uint8_t unreadCh[8] = {};
struct DmUnreadEnt {
    uint32_t peer = 0;
    uint8_t n = 0;
};
DmUnreadEnt unreadDm[8] = {};
lv_obj_t *chatBadges[20] = {};
uint8_t chatBadgeN = 0;
lv_obj_t *homeNotice = nullptr; // Home unread line (always laid out)
void paintBadges();
void paintHomeNotice();
void unreadTick();
uint8_t chatAct[3] = {};  // ACT_* id per row slot, set by refreshChat
bool chatBullMode = false; // composer posts a bulletin (BASECAMP lead action)
uint8_t chatBullCh = 0xFF; // channel the bulletin mode belongs to
enum : uint8_t { ACT_CHECKIN, ACT_CRUMB, ACT_SKY, ACT_BULL };
lv_obj_t *pollDurLabel = nullptr;   // poll-new duration cycle button label
uint8_t pollExpIdx = 0;             // index into POLL_EXP_MIN below
lv_obj_t *setupGpsLabel = nullptr;  // SETUP: per-channel GPS precision readout
extern int stagedRole;              // role stage-then-Apply (defined with SETUP below)
extern lv_obj_t *setupRoleBtn, *setupRoleApplyBtn;
lv_obj_t *sosState = nullptr, *sosHeard = nullptr, *sosPos = nullptr, *sosMed = nullptr;
lv_obj_t *sosArmBtn = nullptr, *sosArmLabel = nullptr;
lv_obj_t *profileBody = nullptr;
lv_obj_t *profSavedLabel = nullptr; // header "Saved" confirmation (0.9.6 editor)
// profile editor widgets (0.9.6)
lv_obj_t *profTextTitle = nullptr, *profTextHint = nullptr, *taProfText = nullptr;
lv_obj_t *profPickTitle = nullptr, *profPickSub = nullptr, *profPickBody = nullptr;
lv_obj_t *profOptBtns[14] = {};
// map plot widgets (0.9.6)
lv_obj_t *mapPlot = nullptr, *mapNote = nullptr;
struct MapDot { int x, y; uint32_t num; bool own; char lbl[8]; };
MapDot mapDots[40];
int mapDotCount = 0;
lv_obj_t *taOwnerLong = nullptr, *taOwnerShort = nullptr;
lv_obj_t *setupRegionLabel = nullptr, *setupBtLabel = nullptr, *setupPosLabel = nullptr;
lv_obj_t *setupPairLabel = nullptr, *setupPinLabel = nullptr; // BT pairing rows (0.9.23)
lv_obj_t *sBtPin = nullptr, *taBtPin = nullptr, *btPinNote = nullptr;
lv_obj_t *setupScrLabel = nullptr, *setupNightLabel = nullptr, *aboutLabel = nullptr;
lv_obj_t *setupWakeLabel = nullptr; // SETUP: Wake on New Text toggle (0.9.21)
lv_obj_t *setupSigLabel = nullptr, *setupAppsLabel = nullptr; // SETUP: Expansions rows
uint32_t detailNum = 0;                    // node shown on the detail screen
uint32_t lastFeedSig = 0, lastNodeSig = 0; // tick() change detection
// new-room form state
uint8_t roomCatIdx = 0;    // index into ROOM_CATS (canonical order); 0 = GENERAL, the create default
bool roomPublic = false;
uint8_t roomSlot = 0;      // 0 = no free slot

void showPolls(lv_event_t *e);
void showRoomNew(lv_event_t *e);
void showTouchTest(lv_event_t *e);
void showBandScan(lv_event_t *e);
void refreshBandScan();
void showApps(lv_event_t *e);
void showMap(lv_event_t *e);
void showAppRun();
void refreshPolls();
void refreshHome();
// Stock-parity screens (0.9.16)
void showWifi(lv_event_t *e);
void showFixedPos(lv_event_t *e);
void showResetScr(lv_event_t *e);
void showChanList(lv_event_t *e);
void showTools(lv_event_t *e);
void showAdvList(lv_event_t *e);
void showDash(lv_event_t *e); // 0.9.24: SETUP > Dashboard
void layoutHomeBlocks();      // 0.9.24: restack Home per the dashboard prefs
void showDm(uint32_t peer);
void showQr(lv_event_t *e);
void showTouchCal(lv_event_t *e);
void showPinSet(lv_event_t *e);
void showLockScr();
void onLockNow(lv_event_t *e);
void refreshTools();
void refreshDm();

void goBack(lv_event_t *)
{
    if (sHome)
        lv_screen_load_anim(sHome, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ---------- trackball / keyboard navigation (0.8.2) ----------
// These screens are touch-first, which locks the user out completely when
// the touch panel misbehaves (the home screen had NO trackball/keyboard
// handlers at all). On the T-Deck the trackball + keyboard reach LVGL via
// device-ui's ENCODER/KEYPAD indevs, which share ONE focus group holding
// device-ui's own objects — so on Outpost screens the encoder appeared
// dead: focus cycled through invisible device-ui objects. Fix: each
// nav-enabled Outpost screen owns an LVGL group with its buttons; while
// such a screen is active, tick() points both indevs at that group and
// restores device-ui's group on exit. LVGL then moves a visible focus
// highlight on trackball roll and fires the same CLICKED callbacks touch
// uses on trackball press / Enter.
struct NavScreen {
    lv_obj_t *scr = nullptr;
    lv_group_t *grp = nullptr;
    lv_obj_t *first = nullptr;
    lv_obj_t *objs[40] = {}; // 0.9.16: SETUP's grown row list needs 37
    uint8_t count = 0;
    // 0.9.28 tab-focus fix: the screen's tab buttons + which one is
    // this screen's own tab, so entry focus can be kept on it.
    lv_obj_t *tabs[7] = {};
    lv_obj_t *activeTab = nullptr;
};
// buildTabBar -> navRegister handoff (same builder, sequential): the
// tab set of the screen currently being built.
lv_obj_t *pendingTabs[7] = {};
lv_obj_t *pendingActiveTab = nullptr;
NavScreen navScreens[36];
uint8_t navScreenCount = 0;
lv_group_t *navOrigGroup = nullptr;
bool navSwapped = false;

void navStyle(lv_obj_t *b)
{
    // The single focus indicator for every nav-registered control: a 3 px
    // accent border on all four sides. Outline and shadow are forced off
    // so the device-ui theme can never draw a second box beside it.
    lv_obj_set_style_border_width(b, 3, LV_PART_MAIN | LV_STATE_FOCUSED);
    lv_obj_set_style_border_color(b, lv_color_hex(cAccent()), LV_PART_MAIN | LV_STATE_FOCUSED);
    lv_obj_set_style_border_opa(b, LV_OPA_COVER, LV_PART_MAIN | LV_STATE_FOCUSED);
    lv_obj_set_style_border_side(b, LV_BORDER_SIDE_FULL, LV_PART_MAIN | LV_STATE_FOCUSED);
    lv_obj_set_style_outline_width(b, 0, LV_PART_MAIN | LV_STATE_FOCUSED);
    lv_obj_set_style_shadow_width(b, 0, LV_PART_MAIN | LV_STATE_FOCUSED);
    // The theme's blue outline rides LV_STATE_FOCUS_KEY, not FOCUSED
    // (0.9.9: also zeroed at the theme level — see NOFOCUSOUTLINE).
    lv_obj_set_style_outline_width(b, 0, LV_PART_MAIN | LV_STATE_FOCUS_KEY);
    lv_obj_set_style_shadow_width(b, 0, LV_PART_MAIN | LV_STATE_FOCUS_KEY);
}

void navRegister(lv_obj_t *scr, lv_obj_t *const *objs, uint8_t n, lv_obj_t *first)
{
    if (!scr || n == 0)
        return;
    NavScreen *ns = nullptr;
    for (uint8_t i = 0; i < navScreenCount; i++)
        if (navScreens[i].scr == scr)
            ns = &navScreens[i];
    if (!ns) {
        if (navScreenCount >= 36)
            return;
        ns = &navScreens[navScreenCount++];
        ns->scr = scr;
        ns->grp = lv_group_create();
    }
    ns->count = 0;
    for (uint8_t i = 0; i < n && i < 40; i++) {
        if (!objs[i])
            continue;
        lv_group_add_obj(ns->grp, objs[i]); // moves the obj out of any other group
        navStyle(objs[i]);
        ns->objs[ns->count++] = objs[i];
    }
    ns->first = first ? first : (ns->count ? ns->objs[0] : nullptr);
    if (pendingActiveTab) {
        for (int t = 0; t < 7; t++)
            ns->tabs[t] = pendingTabs[t];
        ns->activeTab = pendingActiveTab;
        pendingActiveTab = nullptr;
    }
}

lv_indev_t *navFindIndev(lv_indev_type_t type)
{
    for (lv_indev_t *d = lv_indev_get_next(nullptr); d; d = lv_indev_get_next(d))
        if (lv_indev_get_type(d) == type)
            return d;
    return nullptr;
}

// Point the indevs back at device-ui's group immediately (used before a
// rebuild deletes the screens/groups they may currently reference).
void navDetach()
{
    if (!navSwapped)
        return;
    lv_indev_t *enc = navFindIndev(LV_INDEV_TYPE_ENCODER);
    lv_indev_t *kbd = navFindIndev(LV_INDEV_TYPE_KEYPAD);
    if (enc && navOrigGroup)
        lv_indev_set_group(enc, navOrigGroup);
    if (kbd && navOrigGroup)
        lv_indev_set_group(kbd, navOrigGroup);
    navSwapped = false;
}

// Drop every nav group (night-mode rebuild deletes all Outpost screens).
// Objects are detached first so neither side points at freed memory.
void navReset()
{
    navDetach();
    for (uint8_t i = 0; i < navScreenCount; i++) {
        NavScreen &ns = navScreens[i];
        for (uint8_t j = 0; j < ns.count; j++)
            if (ns.objs[j])
                lv_group_remove_obj(ns.objs[j]);
        if (ns.grp)
            lv_group_delete(ns.grp);
        ns = NavScreen();
    }
    navScreenCount = 0;
    navOrigGroup = nullptr;
}

// ---------- On-screen keyboard (0.9.28) ----------
// Keyboard-less targets (the Indicator variant declares
// USE_VIRTUAL_KEYBOARD; the T-Deck has a physical keyboard and never
// compiles this in): every Outpost text field raises a shared LVGL
// keyboard when focused — before this, Indicator text entry was
// impossible (no keyboard existed anywhere in the UI). The keyboard
// docks at the bottom of the authored 320x240 stage; a field it
// would cover is lifted above it while the keyboard is up and
// restored on close. Close = the keyboard's confirm/close key
// (READY/CANCEL events); leaving the screen hides it too (navApply).
lv_obj_t *oskScr = nullptr; // screen the keyboard is open on (any build)
#ifdef USE_VIRTUAL_KEYBOARD
lv_obj_t *oskKb = nullptr;
lv_obj_t *oskTa = nullptr;
int32_t oskTaY = 0;
bool oskTaMoved = false;

void oskHide()
{
    if (oskTa && oskTaMoved)
        lv_obj_set_y(oskTa, oskTaY);
    oskTaMoved = false;
    oskTa = nullptr;
    oskScr = nullptr;
    if (oskKb) {
        LOG_INFO("OSK930 hide"); // 0.9.30 diagnostics: who closed it shows in the serial log
        lv_obj_delete(oskKb);
        oskKb = nullptr;
    }
}

void oskDoneEvt(lv_event_t *e)
{
    lv_event_code_t c = lv_event_get_code(e);
    if (c == LV_EVENT_READY || c == LV_EVENT_CANCEL)
        oskHide();
}

void oskShow(lv_obj_t *ta)
{
    if (oskKb && oskTa == ta)
        return;
    oskHide();
    lv_obj_t *scr = lv_obj_get_screen(ta);
    oskKb = lv_keyboard_create(scr);
    lv_keyboard_set_textarea(oskKb, ta);
    const char *acc = lv_textarea_get_accepted_chars(ta);
    if (acc && acc[0] && strspn(acc, "0123456789.-") == strlen(acc))
        lv_keyboard_set_mode(oskKb, LV_KEYBOARD_MODE_NUMBER);
    lv_obj_set_size(oskKb, 320, 118);
    // 0.9.31: position in AUTHORED coords, never lv_obj_align against
    // the screen — Outpost screens are full-resolution objects carrying
    // a style transform (the authored 320x240 stage is scaled by it),
    // so BOTTOM_MID resolved against the 480x480 screen and rendered
    // the keyboard at (120, 724), entirely off the Indicator's panel:
    // the keyboard "never worked" in 0.9.28-0.9.30 even though every
    // tap raised it. set_pos speaks authored coords like every other
    // object on the stage (sibling sweep: this was the only
    // screen-level align in the UI).
    lv_obj_set_pos(oskKb, 0, 240 - 118);
    lv_obj_set_style_bg_color(oskKb, lv_color_hex(cPanel()), LV_PART_MAIN);
    lv_obj_set_style_bg_color(oskKb, lv_color_hex(cBg()), LV_PART_ITEMS);
    lv_obj_set_style_text_color(oskKb, lv_color_hex(cText()), LV_PART_ITEMS);
    lv_obj_add_event_cb(oskKb, oskDoneEvt, LV_EVENT_ALL, nullptr);
    oskTa = ta;
    oskScr = scr;
    lv_area_t a;
    lv_obj_get_coords(ta, &a);
    const int32_t kbTop = 240 - 118;
    if (a.y2 >= kbTop) {
        oskTaY = lv_obj_get_y(ta);
        lv_obj_set_y(ta, oskTaY - (a.y2 - kbTop + 4));
        oskTaMoved = true;
    }
    lv_obj_move_foreground(oskKb);
    LOG_INFO("OSK930 show ta=%p", (void *)ta); // 0.9.30 diagnostics
}

void oskTaFocusEvt(lv_event_t *e)
{
    LOG_INFO("OSK930 focus"); // 0.9.30 diagnostics
    oskShow(lv_event_get_target_obj(e));
}

// 0.9.30: CLICKED raises the keyboard too. FOCUSED alone proved
// unreliable on the Indicator's touch path (0.9.28 shipped, field
// report 2026-11-18: tapping fields raised nothing) — a tap always
// produces CLICKED, and oskShow is idempotent, so the two triggers
// together cannot double-open it.
void oskTaClickEvt(lv_event_t *e)
{
    LOG_INFO("OSK930 click"); // 0.9.30 diagnostics
    oskShow(lv_event_get_target_obj(e));
}

// Attach at every textarea creation site (audit, 0.9.28): chat + DM
// compose, profile text editor, owner name fields, room name, node
// search, channel name/PSK, Wi-Fi SSID/PSK, fixed-position lat/lon,
// BT + settings PINs, poll question/options, the advanced-field
// editor and the expansion-app field editor.
void kbAttach(lv_obj_t *ta)
{
    if (ta) {
        lv_obj_add_event_cb(ta, oskTaFocusEvt, LV_EVENT_FOCUSED, nullptr);
        lv_obj_add_event_cb(ta, oskTaClickEvt, LV_EVENT_CLICKED, nullptr); // 0.9.30: tap trigger
    }
}
#else
void oskHide() {}
void kbAttach(lv_obj_t *) {}
#endif

// Runs every TFT loop from tick(): keep the encoder/keypad indevs pointed
// at the active Outpost screen's nav group, or back at device-ui's group.
void navApply()
{
    lv_obj_t *act = lv_scr_act();
    NavScreen *ns = nullptr;
    for (uint8_t i = 0; i < navScreenCount; i++)
        if (navScreens[i].scr == act)
            ns = &navScreens[i];
    // 0.9.30: hide the keyboard only when a KNOWN Outpost screen other
    // than the keyboard's own is the active one. The 0.9.28 check hid
    // it on any lv_scr_act() mismatch — on the Indicator that mismatch
    // can fire on the same tick the keyboard opens (display plumbing),
    // deleting it before a single frame showed (field report
    // 2026-11-18: fields raise nothing). An unmatched active screen
    // now leaves the keyboard alone; READY/CANCEL and the next
    // oskShow still clean it up.
    if (oskScr && ns && act != oskScr)
        oskHide(); // the keyboard's screen is no longer showing
    lv_indev_t *enc = navFindIndev(LV_INDEV_TYPE_ENCODER);
    if (!enc)
        return;
    lv_indev_t *kbd = navFindIndev(LV_INDEV_TYPE_KEYPAD);
    if (ns) {
        if (lv_indev_get_group(enc) != ns->grp) {
            if (!navOrigGroup)
                navOrigGroup = lv_indev_get_group(enc);
            lv_indev_set_group(enc, ns->grp);
            if (kbd)
                lv_indev_set_group(kbd, ns->grp);
            if (ns->first)
                lv_group_focus_obj(ns->first);
            // 0.9.28: entry focus that lands on a tab button must land
            // on THIS screen's tab. Field defect: the Profile screen
            // registered the HOME tab as its entry focus, so the box
            // sat on a tab that wasn't open (and read as a bug).
            if (ns->activeTab && ns->first != ns->activeTab) {
                for (int t = 0; t < 7; t++)
                    if (ns->first == ns->tabs[t]) {
                        lv_group_focus_obj(ns->activeTab);
                        break;
                    }
            }
            navSwapped = true;
        }
    } else if (navSwapped) {
        navDetach();
    }
}

// ---------- NVS ----------
void loadNight()
{
#if defined(ARCH_ESP32)
    OutpostPrefs p;
    if (p.begin("outpost", true)) {
        night = p.getBool("night", false);
        p.end();
    }
#endif
}

void applyNightTheme()
{
    // Device-ui chrome follows via its theme system (3rd column added by patch).
    Themes::set(night ? Themes::eRed : Themes::eDark);
}

void parityScreensTeardown(); // 0.9.16: defined after the parity screens

void toggleNight(lv_event_t *)
{
    night = !night;
    // 0.9.18: the persist rides the module's cfg queue (drained off
    // this task); the direct write remains only as a queue-full /
    // no-module fallback.
    auto *nm = OverlandModule::instance;
    if (!nm || !nm->queueCfgPrefsNight(night)) {
#if defined(ARCH_ESP32)
        OutpostPrefs p;
        if (p.begin("outpost", false)) {
            p.putBool("night", night);
            p.end();
        }
#endif
    }
    applyNightTheme();
    // Rebuild home so the palette swaps immediately.
    if (sHome) {
        navReset(); // detach + drop nav groups before their objects die
        lv_obj_del(sHome);
        sHome = nullptr;
        for (auto pp : {&sPolls, &sPollNew, &sAlmanac, &sGuide, &sGuideText, &sRoomNew, &sRoomInvite,
                        &sNodes, &sNodeDetail, &sFriendsView, &sRooms, &sChat, &sSos, &sProfile, &sSetup,
                        &sApps, &sAppRun, &sAppInfo, &sProfText, &sProfPick, &sMap, &sBtNotice,
                        &sChatList, &sAppsHub, &sBtPin})
            if (*pp) { lv_obj_del(*pp); *pp = nullptr; }
        btNoticeLabel = nullptr;
        if (sTouchTest) { lv_obj_del(sTouchTest); sTouchTest = nullptr; }
        if (sBandScan) { lv_obj_del(sBandScan); sBandScan = nullptr; }
        parityScreensTeardown(); // 0.9.16 screens, defined with them below
        scanStatus = scanDetail = scanGraph = scanFloorLine = scanPeakMark = nullptr;
        for (auto &b : scanBars) b = nullptr;
        scanBarsBuilt = 0;
        scanSigSeen = 0xFFFFFFFF;
        for (auto &t : touchTargets) t = nullptr;
        for (auto &mk : touchMarkers) mk = nullptr;
        for (auto &r : touchResults) r = nullptr;
        touchReadout = touchStats = nullptr;
        touchMarkerIdx = 0;
        convoyLabel = statusLabel = crumbBtnLabel = ckinLabel = nullptr;
        homeNotice = nullptr; // rebuilt with Home; unread store survives
        chatBadgeN = 0;       // badge labels die with their tab bars
        pollsBody = almanacBody = guideBody = guideTextLabel = nullptr;
        taQuestion = nullptr;
        for (auto &t : taOpts) t = nullptr;
        taRoomName = roomCatLabel = roomPrivLabel = roomSlotLabel = roomMsgLabel = nullptr;
        roomInfoLabel = roomInviteLabel = nullptr;
        roomInviteTitle = nullptr;
        appsBody = appsStatus = appsSegStoreBtn = appsSegInstBtn = nullptr;
        appRunTitle = appRunBody = appRunStatus = appRunCanvas = nullptr;
        appFieldPanel = taAppField = nullptr;
        appInfoBody = nullptr;
        deckSigVal = deckMeshVal = deckSunVal = deckSigSpark = nullptr;
        deckMeshVal2 = deckSunVal2 = nullptr;
        homeScroll = homeRoomPanel = homeTiles1 = homeTiles2 = homeDeckPanel = nullptr;
        appRunGen = 0;
        nodesBody = nodesTitle = detailTitle = detailBody = detailNote = nullptr;
        roomsBody = chatBody = chatTitle = chatChLabel = taChat = nullptr;
        roomsNewBtn = nullptr;
        chatListBody = chatListFilterLabel = chatListFilterBtn = nullptr;
        for (auto &t : chatListTabs) t = nullptr;
        for (auto &r : chatListRowObjs) r = nullptr;
        chatListRowCount = 0;
        nodesSearchBtn = nullptr;
        nodesSearchOpen = false;
        homePickCh = -1;
        homeNoticeValid = false;
        dmJoinBtn = nullptr;
        dmInviteText[0] = '\0';
        chanPrecLabel = nullptr;
        for (auto &t : roomsTabs) t = nullptr;
        for (auto &r : roomRowObjs) r = nullptr;
        roomRowCount = 0;
        chatPollsLabel = pollDurLabel = setupGpsLabel = nullptr;
        chatActBtn[0] = chatActBtn[1] = chatActBtn[2] = nullptr;
        chatActLabel[0] = chatActLabel[1] = chatActLabel[2] = nullptr;
        chatSendLabel = nullptr;
        chatOptsBtn = chatPollsBtn = nullptr;
        chatSwitchBtn = chatShareBtn = nullptr;
        chatOptsOpen = false;
        chatBullMode = false;
        chatBullCh = 0xFF;
        sosState = sosHeard = sosPos = sosMed = sosArmBtn = sosArmLabel = nullptr;
        profileBody = nullptr;
        profSavedLabel = profTextTitle = profTextHint = taProfText = nullptr;
        profPickTitle = profPickSub = profPickBody = nullptr;
        for (auto &pb : profOptBtns) pb = nullptr;
        mapPlot = mapNote = nullptr;
        mapDotCount = 0;
        taOwnerLong = taOwnerShort = nullptr;
        setupRegionLabel = setupBtLabel = setupPosLabel = nullptr;
        setupPairLabel = setupPinLabel = nullptr;
        taBtPin = btPinNote = nullptr;
        setupRoleBtn = setupRoleApplyBtn = nullptr;
        stagedRole = -1;
        setupScrLabel = setupNightLabel = aboutLabel = nullptr;
        setupWakeLabel = nullptr;
        setupSigLabel = setupAppsLabel = nullptr;
        lv_screen_load_anim(homeScreen(), LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
    }
}

// ---------- home actions ----------
void onSos(lv_event_t *)
{
    auto *m = OverlandModule::instance;
    if (!m)
        return;
    if (m->isSosActive())
        m->cancelSos();
    else
        m->armSos();
}

void onCheckin(lv_event_t *)
{
    if (OverlandModule::instance)
        OverlandModule::instance->sendCheckin();
}

void onCrumb(lv_event_t *)
{
    auto *m = OverlandModule::instance;
    if (m)
        m->setCrumbEnabled(!m->isCrumbEnabled());
}

void onCkinCycle(lv_event_t *)
{
    auto *m = OverlandModule::instance;
    if (!m)
        return;
    // off -> 30 -> 60 -> 120 -> off
    uint8_t cur = m->getCheckinInterval();
    uint8_t nxt = cur == 0 ? 30 : cur == 30 ? 60 : cur == 60 ? 120 : 0;
    m->setCheckinInterval(nxt);
}

// ---------- polls ----------
void onVote(lv_event_t *e)
{
    auto *m = OverlandModule::instance;
    if (!m)
        return;
    // user_data packs poll index (high) + option index (low)
    uintptr_t d = (uintptr_t)lv_event_get_user_data(e);
    uint8_t pi = (d >> 8) & 0xff, oi = d & 0xff;
    uint8_t n = 0;
    const auto *polls = m->getPolls(n);
    if (pi < n)
        m->queueVote(polls[pi].id, oi); // 0.9.17: outbox enqueue (was sendVote)
    refreshPolls();
}

// Creator-set poll lifetime (0.9.3): cycles on the duration button and
// rides the POLLX companion packet; "never" = the pre-0.9.3 behavior.
const uint16_t POLL_EXP_MIN[8] = {0, 15, 30, 60, 120, 360, 720, 1440};
const char *POLL_EXP_TXT[8] = {"Never", "15 min", "30 min", "1 hour", "2 hours", "6 hours", "12 hours", "24 hours"};

void refreshPollDurLabel()
{
    if (pollDurLabel) {
        char b[32];
        snprintf(b, sizeof(b), "Closes: %s", POLL_EXP_TXT[pollExpIdx]);
        lv_label_set_text(pollDurLabel, b);
    }
}

void onPollDurCycle(lv_event_t *)
{
    pollExpIdx = (pollExpIdx + 1) % 8;
    refreshPollDurLabel();
}

void onPollSend(lv_event_t *)
{
    auto *m = OverlandModule::instance;
    if (!m)
        return;
    char q[64];
    snprintf(q, sizeof(q), "%s", lv_textarea_get_text(taQuestion));
    const char *opts[4];
    char obuf[4][24];
    uint8_t n = 0;
    for (int i = 0; i < 4; i++) {
        const char *t = lv_textarea_get_text(taOpts[i]);
        if (t && t[0]) {
            snprintf(obuf[n], sizeof(obuf[n]), "%s", t);
            opts[n] = obuf[n];
            n++;
        }
    }
    if (m->queueSendPoll(q, opts, n, POLL_EXP_MIN[pollExpIdx])) { // 0.9.17: outbox enqueue (was sendPoll)
        for (int i = 0; i < 4; i++)
            lv_textarea_set_text(taOpts[i], "");
        lv_textarea_set_text(taQuestion, "");
        showPolls(nullptr);
    }
}

void buildPollNew()
{
    sPollNew = lv_obj_create(NULL);
    styleScreen(sPollNew);
    // Budget (240 tall): title y6 -> 26; question y28 h30 -> 58;
    // options y62 + i*29, h27 -> last ends 176; duration y180 h26 -> 206;
    // Send/Cancel y210 h26 -> 236.
    mkLabel(sPollNew, "NEW POLL", 10, 6, 300, cAccent(), &lv_font_montserrat_16);
    taQuestion = lv_textarea_create(sPollNew);
    kbAttach(taQuestion);
    lv_obj_set_pos(taQuestion, 10, 28);
    lv_obj_set_size(taQuestion, 300, 30);
    lv_textarea_set_placeholder_text(taQuestion, "Question");
    lv_textarea_set_one_line(taQuestion, true);
    for (int i = 0; i < 4; i++) {
        taOpts[i] = lv_textarea_create(sPollNew);
        kbAttach(taOpts[i]);
        lv_obj_set_pos(taOpts[i], 10, 62 + i * 29);
        lv_obj_set_size(taOpts[i], 300, 27);
        char ph[16];
        snprintf(ph, sizeof(ph), "Option %d%s", i + 1, i < 2 ? " *" : "");
        lv_textarea_set_placeholder_text(taOpts[i], ph);
        lv_textarea_set_one_line(taOpts[i], true);
    }
    lv_obj_t *bDur = mkButton(sPollNew, "", 10, 180, 300, 26, onPollDurCycle, nullptr, cPanel(), cText());
    pollDurLabel = lv_obj_get_child(bDur, 0);
    refreshPollDurLabel();
    mkButton(sPollNew, "Send poll", 10, 210, 145, 26, onPollSend, nullptr, cAccent(), 0xff000000);
    mkButton(sPollNew, "Cancel", 165, 210, 145, 26, [](lv_event_t *) { showPolls(nullptr); }, nullptr, cPanel(),
             cText());
}

void showPollNew(lv_event_t *)
{
    if (!sPollNew)
        buildPollNew();
    // re-apply palette (cheap; screens are few)
    lv_obj_set_style_bg_color(sPollNew, lv_color_hex(cBg()), LV_PART_MAIN);
    lv_screen_load_anim(sPollNew, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

void buildPolls()
{
    sPolls = lv_obj_create(NULL);
    styleScreen(sPolls);
    mkLabel(sPolls, "POLLS", 10, 8, 200, cAccent(), &lv_font_montserrat_16);
    lv_obj_t *navNew = mkButton(sPolls, "New", 220, 4, 90, 30, showPollNew, nullptr, cPanel(), cText());
    lv_obj_t *navBack = mkButton(sPolls, "Back", 10, 204, 90, 30, goBack, nullptr, cPanel(), cText());
    // Only the static buttons join the nav group — vote buttons are rebuilt
    // by refreshPolls() and must never be group members (dangling pointers).
    lv_obj_t *navObjs[] = {navNew, navBack};
    navRegister(sPolls, navObjs, 2, navBack);
    pollsBody = lv_obj_create(sPolls);
    lv_obj_set_pos(pollsBody, 0, 40);
    lv_obj_set_size(pollsBody, 320, 160);
    lv_obj_set_style_bg_opa(pollsBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_opa(pollsBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(pollsBody, 0, LV_PART_MAIN);
}

void refreshPolls()
{
    if (!pollsBody)
        return;
    lv_obj_clean(pollsBody);
    auto *m = OverlandModule::instance;
    uint8_t n = 0;
    const auto *polls = m ? m->getPolls(n) : nullptr;
    if (!n) {
        mkLabel(pollsBody, "No polls yet.\nCreate one to ask the group.", 10, 10, 300, cDim());
        return;
    }
    int y = 0;
    for (uint8_t pi = 0; pi < n; pi++) {
        const auto &pl = polls[pi];
        char title[80];
        snprintf(title, sizeof(title), "%.60s", pl.question);
        mkLabel(pollsBody, title, 10, y, 300, cText(), &lv_font_montserrat_16);
        y += 24;
        if (pl.expiresMs) {
            char eb[40];
            if (m->pollExpired(pl)) {
                // Lapsed: voting is locked; the module sweep deletes the
                // poll and the creator's results MSG replaces it.
                mkLabel(pollsBody, "Closed. Results posted in chat.", 10, y, 300, cDim());
                y += 26;
                continue;
            }
            uint32_t leftMin = (pl.expiresMs - millis()) / 60000 + 1;
            if (leftMin >= 60)
                snprintf(eb, sizeof(eb), "Closes in %uh %02um", leftMin / 60, leftMin % 60);
            else
                snprintf(eb, sizeof(eb), "Closes in %um", leftMin);
            mkLabel(pollsBody, eb, 10, y, 300, cDim());
            y += 18;
        }
        uint8_t total = 0;
        for (uint8_t i = 0; i < pl.optCount; i++)
            total += pl.votes[i];
        for (uint8_t i = 0; i < pl.optCount; i++) {
            // text bar: filled proportionally (10 cells)
            int fill = total ? (pl.votes[i] * 10 / total) : 0;
            char bar[64];
            char cells[12];
            for (int c = 0; c < 10; c++)
                cells[c] = c < fill ? '#' : '-';
            cells[10] = 0;
            snprintf(bar, sizeof(bar), "[%s] %u %.18s", cells, pl.votes[i], pl.options[i]);
            lv_obj_t *b = lv_btn_create(pollsBody);
            lv_obj_set_pos(b, 10, y);
            lv_obj_set_size(b, 300, 26);
            lv_obj_set_style_bg_color(b, lv_color_hex(cPanel()), LV_PART_MAIN);
            lv_obj_set_style_radius(b, 6, LV_PART_MAIN);
            lv_obj_t *l = lv_label_create(b);
            lv_label_set_text(l, bar);
            lv_obj_set_style_text_color(l, lv_color_hex(cText()), LV_PART_MAIN);
            lv_obj_align(l, LV_ALIGN_LEFT_MID, 8, 0);
            lv_obj_add_event_cb(b, onVote, LV_EVENT_CLICKED, (void *)(uintptr_t)((pi << 8) | i));
            y += 30;
        }
        y += 8;
    }
}

void showPolls(lv_event_t *)
{
    if (!sPolls)
        buildPolls();
    lv_obj_set_style_bg_color(sPolls, lv_color_hex(cBg()), LV_PART_MAIN);
    refreshPolls();
    lv_screen_load_anim(sPolls, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ---------- almanac ----------
void buildAlmanac()
{
    sAlmanac = lv_obj_create(NULL);
    styleScreen(sAlmanac);
    mkLabel(sAlmanac, "SKY", 10, 8, 200, cAccent(), &lv_font_montserrat_16);
    lv_obj_t *navBack = mkButton(sAlmanac, "Back", 10, 204, 90, 30, goBack, nullptr, cPanel(), cText());
    lv_obj_t *navObjs[] = {navBack};
    navRegister(sAlmanac, navObjs, 1, navBack);
    almanacBody = lv_obj_create(sAlmanac);
    lv_obj_set_pos(almanacBody, 0, 40);
    lv_obj_set_size(almanacBody, 320, 160);
    lv_obj_set_style_bg_opa(almanacBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_opa(almanacBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(almanacBody, 0, LV_PART_MAIN);
}

void showAlmanac(lv_event_t *)
{
    if (!sAlmanac)
        buildAlmanac();
    lv_obj_set_style_bg_color(sAlmanac, lv_color_hex(cBg()), LV_PART_MAIN);
    lv_obj_clean(almanacBody);
    double lat = localPosition.latitude_i / 1e7, lon = localPosition.longitude_i / 1e7;
    uint32_t epoch = getTime();
    if ((localPosition.latitude_i == 0 && localPosition.longitude_i == 0) || epoch < 946684800) {
        mkLabel(almanacBody, "Needs a GPS fix and time. Wait for satellites.", 10, 10, 300, cDim());
    } else {
        int y, mo, d;
        OutpostAlmanac::ymdFromEpoch(epoch, y, mo, d);
        auto st = OutpostAlmanac::sunRiseSet(lat, lon, y, mo, d);
        auto ni = OutpostAlmanac::astroDark(lat, lon, y, mo, d);
        double mph = OutpostAlmanac::moonPhase(epoch);
        char buf[5][48], line[160];
        int yy = 10;
        if (st.valid) {
            OutpostAlmanac::fmtTime(buf[0], sizeof(buf[0]), st.riseMin);
            OutpostAlmanac::fmtTime(buf[1], sizeof(buf[1]), st.setMin);
            snprintf(line, sizeof(line), "Sunrise %s UTC\nSunset  %s UTC", buf[0], buf[1]);
            mkLabel(almanacBody, line, 10, yy, 300, cText());
            yy += 44;
            OutpostAlmanac::fmtTime(buf[2], sizeof(buf[2]), st.riseMin + 60);
            OutpostAlmanac::fmtTime(buf[3], sizeof(buf[3]), st.setMin - 60);
            snprintf(line, sizeof(line), "Golden: %s-%s, %s-%s UTC", buf[0], buf[2], buf[3], buf[1]);
            mkLabel(almanacBody, line, 10, yy, 300, cText());
            yy += 24;
        } else {
            mkLabel(almanacBody, "Polar day or night: the sun doesn't rise or set today.", 10, yy, 300, cText());
            yy += 44;
        }
        snprintf(line, sizeof(line), "Moon: %s (%.0f%%)", OutpostAlmanac::moonName(mph), mph * 100);
        mkLabel(almanacBody, line, 10, yy, 300, cText());
        yy += 24;
        if (ni.valid && !ni.allNight) {
            OutpostAlmanac::fmtTime(buf[0], sizeof(buf[0]), ni.darkStartMin);
            OutpostAlmanac::fmtTime(buf[1], sizeof(buf[1]), ni.darkEndMin);
            snprintf(line, sizeof(line), "Astro dark: %s-%s UTC", buf[0], buf[1]);
        } else if (ni.allNight) {
            snprintf(line, sizeof(line), "Astro dark: all night");
        } else {
            snprintf(line, sizeof(line), "Astro dark: none tonight");
        }
        mkLabel(almanacBody, line, 10, yy, 300, cText());
        // One-line gloss for the enthusiast terms (copy standard D21).
        mkLabel(almanacBody, "Golden = golden hour.\nAstro dark = full darkness. All times UTC.", 10, 128,
                300, cDim(), &lv_font_montserrat_12);
    }
    lv_screen_load_anim(sAlmanac, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ---------- field guide ----------
void onGuideTopic(lv_event_t *e)
{
    uintptr_t idx = (uintptr_t)lv_event_get_user_data(e);
    if (idx >= OUTPOST_GUIDE_COUNT)
        return;
    if (!sGuideText) {
        sGuideText = lv_obj_create(NULL);
        styleScreen(sGuideText);
        lv_obj_t *navBack = mkButton(sGuideText, "Back", 10, 204, 90, 30, goBack, nullptr, cPanel(), cText());
        lv_obj_t *navObjs[] = {navBack};
        navRegister(sGuideText, navObjs, 1, navBack);
        guideTextLabel = lv_label_create(sGuideText);
        lv_obj_set_pos(guideTextLabel, 10, 10);
        lv_obj_set_size(guideTextLabel, 300, 190);
        lv_label_set_long_mode(guideTextLabel, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_style_text_color(guideTextLabel, lv_color_hex(cText()), LV_PART_MAIN);
    }
    lv_obj_set_style_bg_color(sGuideText, lv_color_hex(cBg()), LV_PART_MAIN);
    // PROGMEM -> RAM (strip ** markers for clean display)
    char title[64], body[2200];
    strncpy_P(title, OUTPOST_GUIDE_TOPICS[idx].title, sizeof(title) - 1);
    strncpy_P(body, OUTPOST_GUIDE_TOPICS[idx].body, sizeof(body) - 1);
    title[sizeof(title) - 1] = body[sizeof(body) - 1] = 0;
    // crude markdown strip: remove "**"
    char clean[2300], *d = clean;
    for (char *s = body; *s && (size_t)(d - clean) < sizeof(clean) - 1; s++) {
        if (s[0] == '*' && s[1] == '*') { s++; continue; }
        *d++ = *s;
    }
    *d = 0;
    char full[2400];
    snprintf(full, sizeof(full), "%s\n\n%s", title, clean);
    lv_label_set_text(guideTextLabel, full);
    lv_screen_load_anim(sGuideText, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

void buildGuide()
{
    sGuide = lv_obj_create(NULL);
    styleScreen(sGuide);
    mkLabel(sGuide, "FIELD GUIDE", 10, 8, 200, cAccent(), &lv_font_montserrat_16);
    lv_obj_t *navBack = mkButton(sGuide, "Back", 10, 204, 90, 30, goBack, nullptr, cPanel(), cText());
    lv_obj_t *navTouch = mkButton(sGuide, "Touch Test", 110, 204, 110, 30, showTouchTest, nullptr, cPanel(), cText());
    lv_obj_t *navScan = mkButton(sGuide, "Band Scan", 228, 204, 82, 30, showBandScan, nullptr, cPanel(), cText());
    lv_obj_set_style_text_font(lv_obj_get_child(navScan, 0), &lv_font_montserrat_14, LV_PART_MAIN);
    guideBody = lv_obj_create(sGuide);
    lv_obj_set_pos(guideBody, 0, 40);
    lv_obj_set_size(guideBody, 320, 160);
    lv_obj_set_style_bg_opa(guideBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_opa(guideBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(guideBody, 0, LV_PART_MAIN);
    lv_obj_t *navTopics[OUTPOST_GUIDE_COUNT] = {};
    for (uint8_t i = 0; i < OUTPOST_GUIDE_COUNT; i++) {
        char title[64];
        strncpy_P(title, OUTPOST_GUIDE_TOPICS[i].title, sizeof(title) - 1);
        title[sizeof(title) - 1] = 0;
        lv_obj_t *b = lv_btn_create(guideBody);
        lv_obj_set_pos(b, 10, i * 38);
        lv_obj_set_size(b, 300, 32);
        lv_obj_set_style_bg_color(b, lv_color_hex(cPanel()), LV_PART_MAIN);
        lv_obj_set_style_radius(b, 8, LV_PART_MAIN);
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, title);
        lv_obj_set_style_text_color(l, lv_color_hex(cText()), LV_PART_MAIN);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_16, LV_PART_MAIN);
        lv_obj_align(l, LV_ALIGN_LEFT_MID, 10, 0);
        lv_obj_add_event_cb(b, onGuideTopic, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
        navTopics[i] = b;
    }
    // Nav order puts Touch test first: the hardware-only path
    // Home -> Guide -> Touch Test must be short when touch is dead.
    lv_obj_t *navObjs[OUTPOST_GUIDE_COUNT + 3];
    navObjs[0] = navTouch;
    navObjs[1] = navScan;
    for (uint8_t i = 0; i < OUTPOST_GUIDE_COUNT; i++)
        navObjs[2 + i] = navTopics[i];
    navObjs[OUTPOST_GUIDE_COUNT + 2] = navBack;
    navRegister(sGuide, navObjs, OUTPOST_GUIDE_COUNT + 3, navTouch);
}

void showGuide(lv_event_t *)
{
    if (!sGuide)
        buildGuide();
    lv_obj_set_style_bg_color(sGuide, lv_color_hex(cBg()), LV_PART_MAIN);
    lv_screen_load_anim(sGuide, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ---------- touch test (0.8.1 diagnostic) ----------
// 3x3 target grid; every registered touch drops a crosshair marker at the
// reported coordinates and prints (x,y) + nearest-target delta, so panel
// offsets can be MEASURED on hardware instead of guessed. Delivered
// coordinates pass the TOUCHCAL correction in LGFXDriver.h (v2 affine +
// the 0.9.9 v3 bilinear residual fit, measured with this test on 0.9.7);
// this screen now measures the residual after correction. Grid inset
// (0.9.9): every circle clears every screen edge by >= 34 px — the old
// bottom row (y=190) rendered half-clipped and crowded the Done button.
const int TOUCH_TX[9] = {48, 160, 272, 48, 160, 272, 48, 160, 272};
const int TOUCH_TY[9] = {52, 52, 52, 118, 118, 118, 184, 184, 184};
const char *TOUCH_TN[9] = {"TL", "TC", "TR", "ML", "C", "MR", "BL", "BC", "BR"};
const int TOUCH_TR = 14; // target radius (28 px diameter)

void refreshTouchStats()
{
    if (!touchStats)
        return;
    uint8_t hits = 0;
    for (int i = 0; i < 9; i++)
        if (touchHitMask & (1 << i))
            hits++;
    char buf[64];
    snprintf(buf, sizeof(buf), "Targets hit: %u/9 · Touches: %lu", hits, (unsigned long)touchCount);
    lv_label_set_text(touchStats, buf);
}

void onTouchPoint(lv_event_t *)
{
    lv_indev_t *indev = lv_indev_active();
    if (!indev)
        return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    touchCount++;
    // nearest target + signed delta from its center
    int best = 0, bdx = 0, bdy = 0;
    long bestD2 = -1;
    for (int i = 0; i < 9; i++) {
        int dx = (int)p.x - TOUCH_TX[i], dy = (int)p.y - TOUCH_TY[i];
        long d2 = (long)dx * dx + (long)dy * dy;
        if (bestD2 < 0 || d2 < bestD2) {
            bestD2 = d2;
            best = i;
            bdx = dx;
            bdy = dy;
        }
    }
    bool hit = bestD2 <= (long)TOUCH_TR * TOUCH_TR;
    if (hit) {
        touchHitMask |= (1 << best);
        lv_obj_set_style_bg_color(touchTargets[best], lv_color_hex(0xff1d5c38), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(touchTargets[best], LV_OPA_COVER, LV_PART_MAIN);
    }
    // Persistent result line for the nearest target (0.9.7): the CLOSEST
    // tap wins, so re-tapping a target refines its line instead of
    // erasing the field. All nine lines stay on screen together — one
    // photo captures the full calibration field.
    if (touchResults[best] && (touchBestD2[best] < 0 || bestD2 < touchBestD2[best])) {
        touchBestD2[best] = bestD2;
        char rb[80];
        snprintf(rb, sizeof(rb), "%s %d,%d %+d,%+d\nr=%d,%d m=%d,%d", TOUCH_TN[best], (int)p.x, (int)p.y, bdx,
                 bdy, (int)gOvlTouchLastRawX, (int)gOvlTouchLastRawY, (int)gOvlTouchLastMidX,
                 (int)gOvlTouchLastMidY);
        lv_label_set_text(touchResults[best], rb);
        lv_obj_set_style_text_color(touchResults[best], lv_color_hex(hit ? 0xff37d67a : 0xffff5533),
                                    LV_PART_MAIN);
    }
    // crosshair marker from the pool (recycled round-robin)
    uint32_t mc = hit ? 0xff37d67a : 0xffff5533;
    lv_obj_t *mk = touchMarkers[touchMarkerIdx];
    if (!mk) {
        mk = lv_obj_create(sTouchTest);
        lv_obj_set_size(mk, 20, 20);
        lv_obj_set_style_radius(mk, LV_RADIUS_CIRCLE, LV_PART_MAIN);
        lv_obj_set_style_border_width(mk, 2, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(mk, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_pad_all(mk, 0, LV_PART_MAIN);
        lv_obj_remove_flag(mk, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(mk, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t *dot = lv_obj_create(mk);
        lv_obj_set_size(dot, 4, 4);
        lv_obj_center(dot);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, LV_PART_MAIN);
        lv_obj_set_style_border_width(dot, 0, LV_PART_MAIN);
        lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(dot, LV_OBJ_FLAG_SCROLLABLE);
        touchMarkers[touchMarkerIdx] = mk;
    }
    touchMarkerIdx = (touchMarkerIdx + 1) % 16;
    lv_obj_set_style_border_color(mk, lv_color_hex(mc), LV_PART_MAIN);
    lv_obj_set_style_bg_color(lv_obj_get_child(mk, 0), lv_color_hex(mc), LV_PART_MAIN);
    lv_obj_set_pos(mk, (int)p.x - 10, (int)p.y - 10);
    lv_obj_move_foreground(mk);
    // readout: numeric coords + hit/miss with delta from the target center
    char buf[96];
    if (hit)
        snprintf(buf, sizeof(buf), "#%lu x=%d y=%d  HIT %s  dx=%+d dy=%+d", (unsigned long)touchCount,
                 (int)p.x, (int)p.y, TOUCH_TN[best], bdx, bdy);
    else
        snprintf(buf, sizeof(buf), "#%lu x=%d y=%d  miss, near %s dx=%+d dy=%+d",
                 (unsigned long)touchCount, (int)p.x, (int)p.y, TOUCH_TN[best], bdx, bdy);
    lv_label_set_text(touchReadout, buf);
    refreshTouchStats();
}

void buildTouchTest()
{
    sTouchTest = lv_obj_create(NULL);
    styleScreen(sTouchTest);
    lv_obj_add_flag(sTouchTest, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(sTouchTest, LV_OBJ_FLAG_SCROLLABLE);
    touchReadout = mkLabel(sTouchTest, "Tap each target — coordinates show here.", 6, 2, 308, cText());
    for (int i = 0; i < 9; i++) {
        lv_obj_t *t = lv_obj_create(sTouchTest);
        lv_obj_set_pos(t, TOUCH_TX[i] - TOUCH_TR, TOUCH_TY[i] - TOUCH_TR);
        lv_obj_set_size(t, TOUCH_TR * 2, TOUCH_TR * 2);
        lv_obj_set_style_radius(t, LV_RADIUS_CIRCLE, LV_PART_MAIN);
        lv_obj_set_style_border_color(t, lv_color_hex(cAccent()), LV_PART_MAIN);
        lv_obj_set_style_border_width(t, 2, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(t, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_pad_all(t, 0, LV_PART_MAIN);
        lv_obj_remove_flag(t, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(t, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t *dot = lv_obj_create(t);
        lv_obj_set_size(dot, 4, 4);
        lv_obj_center(dot);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, LV_PART_MAIN);
        lv_obj_set_style_bg_color(dot, lv_color_hex(cAccent()), LV_PART_MAIN);
        lv_obj_set_style_border_width(dot, 0, LV_PART_MAIN);
        lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(dot, LV_OBJ_FLAG_SCROLLABLE);
        touchTargets[i] = t;
    }
    // Result labels in the gaps beside the target rows (0.9.7): row 0's
    // above its targets, row 1's below its targets, row 2's above its
    // targets — clear of the circles, the stats line and the Done
    // button. Format once tapped, two lines:
    // "TM 172,58 +12,+4" (target, landed x,y, dx, dy), then
    // "r=<raw x,y> m=<mid x,y>" — that tap's panel-raw sample and its
    // pre-correction point, from the LGFXDriver stage globals.
    for (int i = 0; i < 9; i++) {
        int row = i / 3;
        int lx = TOUCH_TX[i] - 56;
        if (lx < 0)
            lx = 0;
        if (lx > 208)
            lx = 208;
        int ly = row == 0 ? 22 : (row == 1 ? 136 : 154);
        lv_obj_t *rl = lv_label_create(sTouchTest);
        lv_obj_set_pos(rl, lx, ly);
        lv_obj_set_width(rl, 112);
        lv_obj_set_height(rl, 30); // two lines: landed/delta + r=/m= stages
        lv_label_set_long_mode(rl, LV_LABEL_LONG_MODE_CLIP);
        lv_obj_set_style_text_align(rl, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
        lv_obj_set_style_text_font(rl, &lv_font_montserrat_12, LV_PART_MAIN);
        lv_obj_set_style_text_color(rl, lv_color_hex(cDim()), LV_PART_MAIN);
        char ib[16];
        snprintf(ib, sizeof(ib), "%s --", TOUCH_TN[i]);
        lv_label_set_text(rl, ib);
        touchResults[i] = rl;
        touchBestD2[i] = -1;
    }
    touchStats = mkLabel(sTouchTest, "", 6, 216, 200, cDim());
    // large, forgiving exit hitbox in the bottom-right corner
    lv_obj_t *navDone = mkButton(sTouchTest, "Done", 218, 206, 98, 32, goBack, nullptr, cAccent(), 0xff000000);
    // Hardware exit: with the Done button focused, a trackball press leaves
    // the test even when touch is completely dead.
    lv_obj_t *navObjs[] = {navDone};
    navRegister(sTouchTest, navObjs, 1, navDone);
    lv_obj_add_event_cb(sTouchTest, onTouchPoint, LV_EVENT_PRESSED, nullptr);
}

void showTouchTest(lv_event_t *)
{
    if (!sTouchTest)
        buildTouchTest();
    lv_obj_set_style_bg_color(sTouchTest, lv_color_hex(cBg()), LV_PART_MAIN);
    // fresh run each entry: clear markers, target fills, counters
    for (auto &mk : touchMarkers)
        if (mk) {
            lv_obj_del(mk);
            mk = nullptr;
        }
    touchMarkerIdx = 0;
    touchCount = 0;
    touchHitMask = 0;
    for (int i = 0; i < 9; i++) {
        touchBestD2[i] = -1;
        if (touchResults[i]) {
            char ib[16];
            snprintf(ib, sizeof(ib), "%s --", TOUCH_TN[i]);
            lv_label_set_text(touchResults[i], ib);
            lv_obj_set_style_text_color(touchResults[i], lv_color_hex(cDim()), LV_PART_MAIN);
        }
    }
    for (int i = 0; i < 9; i++) {
        lv_obj_set_style_bg_opa(touchTargets[i], LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_border_color(touchTargets[i], lv_color_hex(cAccent()), LV_PART_MAIN);
    }
    lv_label_set_text(touchReadout, "Tap each target — coordinates show here.");
    refreshTouchStats();
    lv_screen_load_anim(sTouchTest, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ---------- band scan (0.9.10) ----------
// Bar view of the module's band sweep: one bar per plan channel (plans
// wider than the pool are shown as per-group peak bars), bar height =
// peak RSSI over the channel's dwell. Home channel in cyan, the single
// strongest channel gets the accent color plus a "v" peak marker above
// its bar. A thin line marks the home channel's noise floor.
void onBandRescan(lv_event_t *)
{
    if (OverlandModule::instance)
        OverlandModule::instance->uiStartBandScan();
    scanSigSeen = 0xFFFFFFFF; // force a redraw on the next tick
}

void buildBandScan()
{
    sBandScan = lv_obj_create(NULL);
    styleScreen(sBandScan);
    mkLabel(sBandScan, "BAND SCAN", 10, 8, 200, cAccent(), &lv_font_montserrat_16);
    scanStatus = mkLabel(sBandScan, "", 10, 30, 300, cDim(), &lv_font_montserrat_12);
    scanGraph = lv_obj_create(sBandScan);
    lv_obj_set_pos(scanGraph, 10, 50);
    lv_obj_set_size(scanGraph, 300, 118);
    lv_obj_set_style_bg_opa(scanGraph, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_opa(scanGraph, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(scanGraph, 0, LV_PART_MAIN);
    lv_obj_remove_flag(scanGraph, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(scanGraph, LV_OBJ_FLAG_CLICKABLE);
    scanFloorLine = lv_obj_create(scanGraph);
    lv_obj_set_size(scanFloorLine, 300, 1);
    lv_obj_set_style_bg_color(scanFloorLine, lv_color_hex(cText()), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scanFloorLine, LV_OPA_40, LV_PART_MAIN);
    lv_obj_set_style_border_width(scanFloorLine, 0, LV_PART_MAIN);
    lv_obj_remove_flag(scanFloorLine, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(scanFloorLine, LV_OBJ_FLAG_HIDDEN);
    scanPeakMark = mkLabel(scanGraph, "v", 0, 0, 12, cAccent(), &lv_font_montserrat_12);
    lv_obj_add_flag(scanPeakMark, LV_OBJ_FLAG_HIDDEN);
    scanDetail = mkLabel(sBandScan, "", 10, 172, 300, cText(), &lv_font_montserrat_12);
    lv_label_set_long_mode(scanDetail, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_t *navBack = mkButton(sBandScan, "Back", 10, 204, 90, 30, goBack, nullptr, cPanel(), cText());
    lv_obj_t *navRescan = mkButton(sBandScan, "Rescan", 110, 204, 110, 30, onBandRescan, nullptr, cPanel(), cText());
    lv_obj_t *navObjs[] = {navBack, navRescan};
    navRegister(sBandScan, navObjs, 2, navRescan);
    scanBarsBuilt = 0;
}

void refreshBandScan()
{
    auto *m = OverlandModule::instance;
    if (!m || !scanGraph)
        return;
    auto st = m->bandScanState();
    uint16_t count = m->bandScanChannels();
    uint16_t prog = m->bandScanProgress();
    uint32_t sig = ((uint32_t)st << 24) ^ ((uint32_t)prog << 10) ^ count;
    if (sig == scanSigSeen)
        return;
    scanSigSeen = sig;

    char buf[128];
    if (st == OverlandModule::SCAN_RUNNING)
        snprintf(buf, sizeof(buf), "Scanning... %u of %u channels", (unsigned)prog, (unsigned)count);
    else if (st == OverlandModule::SCAN_DONE)
        snprintf(buf, sizeof(buf), "Done — %u channels. Bars = peak RSSI per channel.", (unsigned)count);
    else if (st == OverlandModule::SCAN_ABORTED)
        snprintf(buf, sizeof(buf), "Stopped early — the mesh needed the radio (%u of %u).", (unsigned)prog,
                 (unsigned)count);
    else if (st == OverlandModule::SCAN_BUSY)
        snprintf(buf, sizeof(buf), "Radio busy — try again in a moment.");
    else
        snprintf(buf, sizeof(buf), "Press Rescan to sweep the band.");
    lv_label_set_text(scanStatus, buf);

    if (count == 0) {
        lv_label_set_text(scanDetail, "");
        return;
    }
    // Display bars: pool-capped; wide plans aggregate by peak per group.
    uint16_t nDisp = count > 156 ? 156 : count;
    uint16_t grp = (count + nDisp - 1) / nDisp;
    nDisp = (count + grp - 1) / grp;
    while (scanBarsBuilt < nDisp) {
        lv_obj_t *bar = lv_obj_create(scanGraph);
        lv_obj_set_style_border_width(bar, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_all(bar, 0, LV_PART_MAIN);
        lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE);
        scanBars[scanBarsBuilt++] = bar;
    }
    for (uint16_t i = nDisp; i < scanBarsBuilt; i++)
        lv_obj_add_flag(scanBars[i], LV_OBJ_FLAG_HIDDEN);

    const int32_t floorDb = m->bandScanNoiseFloor();
    const int32_t home = m->bandScanHome();
    int peakVal = -128;
    uint16_t peakIdx = 0;
    for (uint16_t i = 0; i < count; i++) {
        int8_t v = m->bandScanRssi(i);
        if (i < prog && v > peakVal) {
            peakVal = v;
            peakIdx = i;
        }
    }
    const float pitch = 300.0f / nDisp;
    for (uint16_t d = 0; d < nDisp; d++) {
        uint16_t i0 = d * grp;
        uint16_t i1 = i0 + grp < count ? i0 + grp : count;
        int v = -128;
        bool sampled = i0 < prog;
        bool isHome = home >= (int32_t)i0 && home < (int32_t)i1;
        for (uint16_t i = i0; i < i1 && i < prog; i++) {
            int8_t r = m->bandScanRssi(i);
            if (r > v)
                v = r;
        }
        int h = 1;
        if (sampled && v > -128) {
            h = (v + 126) * 110 / 82; // -126 dBm -> 0, -44 dBm -> 110
            if (h < 1)
                h = 1;
            if (h > 110)
                h = 110;
        }
        lv_obj_t *bar = scanBars[d];
        lv_obj_remove_flag(bar, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_pos(bar, (int)(d * pitch), 118 - h);
        lv_obj_set_size(bar, pitch > 2 ? (int)pitch - 1 : 1, h);
        uint32_t col = cDim();
        if (isHome)
            col = cCyan();
        else if (sampled && peakVal > -128 && v == peakVal)
            col = cAccent();
        lv_obj_set_style_bg_color(bar, lv_color_hex(col), LV_PART_MAIN);
    }
    // Noise floor line + peak marker
    if (floorDb > -126 && floorDb < -44) {
        int fy = 118 - (int)((floorDb + 126) * 110 / 82);
        lv_obj_set_pos(scanFloorLine, 0, fy);
        lv_obj_remove_flag(scanFloorLine, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(scanFloorLine, LV_OBJ_FLAG_HIDDEN);
    }
    if (peakVal > -128) {
        uint16_t pd = peakIdx / grp;
        int ph = (peakVal + 126) * 110 / 82;
        if (ph > 110)
            ph = 110;
        lv_obj_set_pos(scanPeakMark, (int)(pd * pitch) - 2, 118 - ph - 14);
        lv_obj_remove_flag(scanPeakMark, LV_OBJ_FLAG_HIDDEN);
        snprintf(buf, sizeof(buf), "Peak ch %u · %.1f MHz · %d dBm", (unsigned)peakIdx,
                 (double)m->bandScanFreqMHz(peakIdx), peakVal);
        char line2[160];
        if (home >= 0)
            snprintf(line2, sizeof(line2), "%s\nHome ch %ld · %.1f MHz · %d dBm · Floor %ld dBm", buf,
                     (long)home, (double)m->bandScanFreqMHz((uint16_t)home),
                     (int)m->bandScanRssi((uint16_t)home), (long)floorDb);
        else
            snprintf(line2, sizeof(line2), "%s\nFloor %ld dBm (home channel not in plan)", buf, (long)floorDb);
        lv_label_set_text(scanDetail, line2);
    } else {
        lv_obj_add_flag(scanPeakMark, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(scanDetail, st == OverlandModule::SCAN_RUNNING ? "Listening..." : "");
    }
}

void showBandScan(lv_event_t *)
{
    if (!sBandScan)
        buildBandScan();
    lv_obj_set_style_bg_color(sBandScan, lv_color_hex(cBg()), LV_PART_MAIN);
    // First visit (no results yet): start a sweep right away.
    auto *m = OverlandModule::instance;
    if (m && m->bandScanChannels() == 0 && m->bandScanState() == OverlandModule::SCAN_IDLE)
        m->uiStartBandScan();
    scanSigSeen = 0xFFFFFFFF;
    refreshBandScan();
    lv_screen_load_anim(sBandScan, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ---------- new room (0.8.0) ----------
// The full canonical category set in canonical order (console/app parity,
// 0.9.11 — the deck previously offered only CONVOY/BASECAMP/TRAIL).
// ROOM_CATS holds the wire values; labels differ only for HUNTING, which
// displays as "Hunting/Fishing" everywhere (the wire stays HUNTING).
const char *ROOM_CATS[] = {"GENERAL", "LOCAL",     "TRAIL",   "OUTPOST", "BASECAMP", "EVENT",
                           "HUNTING", "EXPEDITION", "RESCUE",  "FLEET",   "CONVOY",   "FLOTILLA"};
const char *ROOM_CAT_LABELS[] = {"GENERAL", "LOCAL",     "TRAIL",   "OUTPOST", "BASECAMP", "EVENT",
                                 "Hunting/Fishing", "EXPEDITION", "RESCUE",  "FLEET",   "CONVOY",   "FLOTILLA"};
constexpr uint8_t ROOM_CAT_COUNT = sizeof(ROOM_CATS) / sizeof(ROOM_CATS[0]);

void refreshRoomForm()
{
    char buf[48];
    snprintf(buf, sizeof(buf), "Category: %s", ROOM_CAT_LABELS[roomCatIdx]);
    lv_label_set_text(roomCatLabel, buf);
    lv_label_set_text(roomPrivLabel, roomPublic ? "Public (Default Key)" : "Private (New Key)");
    if (roomSlot)
        snprintf(buf, sizeof(buf), "Channel Slot: %u", roomSlot);
    else
        snprintf(buf, sizeof(buf), "Channel Slot: Full");
    lv_label_set_text(roomSlotLabel, buf);
}

void onRoomCat(lv_event_t *)
{
    roomCatIdx = (roomCatIdx + 1) % ROOM_CAT_COUNT;
    refreshRoomForm();
}

void onRoomPriv(lv_event_t *)
{
    roomPublic = !roomPublic;
    refreshRoomForm();
}

void onRoomSlot(lv_event_t *)
{
    auto *m = OverlandModule::instance;
    if (!m)
        return;
    // step to the next free slot (wrapping); stays 0 when all slots are full
    for (uint8_t step = 1; step <= 7; step++) {
        uint8_t cand = (roomSlot + step - 1) % 7 + 1;
        if (m->slotFree(cand)) {
            roomSlot = cand;
            break;
        }
    }
    refreshRoomForm();
}

void buildRoomInvite()
{
    sRoomInvite = lv_obj_create(NULL);
    styleScreen(sRoomInvite);
    roomInviteTitle = mkLabel(sRoomInvite, "ROOM CREATED", 10, 8, 300, cAccent(), &lv_font_montserrat_16);
    roomInfoLabel = mkLabel(sRoomInvite, "", 10, 32, 300, cText());
    mkLabel(sRoomInvite, "Invite code — type it exactly into the app or console:", 10, 54, 300, cDim());
    roomInviteLabel = lv_label_create(sRoomInvite);
    lv_obj_set_pos(roomInviteLabel, 10, 76);
    lv_obj_set_size(roomInviteLabel, 300, 118);
    lv_label_set_long_mode(roomInviteLabel, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_color(roomInviteLabel, lv_color_hex(cText()), LV_PART_MAIN);
    lv_obj_t *navQr = mkButton(sRoomInvite, "QR Code", 10, 204, 145, 30, showQr, (void *)(uintptr_t)0,
                               cPanel(), cText());
    lv_obj_t *navDone = mkButton(sRoomInvite, "Done", 165, 204, 145, 30, goBack, nullptr, cAccent(), 0xff000000);
    lv_obj_t *navObjs[] = {navQr, navDone};
    navRegister(sRoomInvite, navObjs, 2, navDone);
}

void onRoomCreate(lv_event_t *)
{
    auto *m = OverlandModule::instance;
    if (!m)
        return;
    if (!roomSlot) {
        lv_label_set_text(roomMsgLabel, "No free channel slots (1-7 full).");
        return;
    }
    const char *name = lv_textarea_get_text(taRoomName);
    static char invite[256];
    if (!m->createRoom(name, ROOM_CATS[roomCatIdx], roomPublic, roomSlot, invite, sizeof(invite))) {
        lv_label_set_text(roomMsgLabel, "Create failed — name empty or slot busy.");
        return;
    }
    if (!sRoomInvite)
        buildRoomInvite();
    lv_obj_set_style_bg_color(sRoomInvite, lv_color_hex(cBg()), LV_PART_MAIN);
    if (roomInviteTitle)
        lv_label_set_text(roomInviteTitle, "ROOM CREATED");
    char info[64];
    snprintf(info, sizeof(info), "%.24s  ·  Slot %u  ·  %s  ·  %s", name, roomSlot,
             ROOM_CATS[roomCatIdx], roomPublic ? "Public" : "Private");
    lv_label_set_text(roomInfoLabel, info);
    lv_label_set_text(roomInviteLabel, invite);
    lv_screen_load_anim(sRoomInvite, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
    if (sHome)
        refreshHome(); // new room may now be the displayed convoy
}

void buildRoomNew()
{
    sRoomNew = lv_obj_create(NULL);
    styleScreen(sRoomNew);
    mkLabel(sRoomNew, "NEW ROOM", 10, 8, 300, cAccent(), &lv_font_montserrat_16);
    taRoomName = lv_textarea_create(sRoomNew);
    kbAttach(taRoomName);
    lv_obj_set_pos(taRoomName, 10, 32);
    lv_obj_set_size(taRoomName, 300, 32);
    lv_textarea_set_placeholder_text(taRoomName, "Room Name");
    lv_textarea_set_one_line(taRoomName, true);
    lv_textarea_set_max_length(taRoomName, 24);
    lv_obj_t *b;
    b = mkButton(sRoomNew, "", 10, 70, 300, 28, onRoomCat, nullptr, cPanel(), cText());
    roomCatLabel = lv_obj_get_child(b, 0);
    b = mkButton(sRoomNew, "", 10, 102, 300, 28, onRoomPriv, nullptr, cPanel(), cText());
    roomPrivLabel = lv_obj_get_child(b, 0);
    b = mkButton(sRoomNew, "", 10, 134, 300, 28, onRoomSlot, nullptr, cPanel(), cText());
    roomSlotLabel = lv_obj_get_child(b, 0);
    roomMsgLabel = mkLabel(sRoomNew, "", 10, 168, 300, cDim());
    mkButton(sRoomNew, "Create", 10, 204, 145, 30, onRoomCreate, nullptr, cAccent(), 0xff000000);
    mkButton(sRoomNew, "Cancel", 165, 204, 145, 30, goBack, nullptr, cPanel(), cText());
}

void showRoomNew(lv_event_t *)
{
    auto *m = OverlandModule::instance;
    if (!sRoomNew)
        buildRoomNew();
    lv_obj_set_style_bg_color(sRoomNew, lv_color_hex(cBg()), LV_PART_MAIN);
    // fresh form state each visit
    roomCatIdx = 0;
    roomPublic = false;
    roomSlot = m ? m->firstFreeSlot() : 0;
    lv_textarea_set_text(taRoomName, "");
    lv_label_set_text(roomMsgLabel, roomSlot ? "" : "No free channel slots (1-7 full).");
    refreshRoomForm();
    lv_screen_load_anim(sRoomNew, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ---------- tab bar + main tab screens (0.9.0) ----------
// Every main screen carries the same bottom tab bar (y=208, h=32); content
// lives in the 320x208 above it. Tab buttons are built once per screen and
// join the nav group; rows inside the scrollable lists are touch-only —
// the same rule as poll vote buttons, because rebuilt rows must never be
// nav-group members (dangling pointers).
enum { TAB_HOME, TAB_NODES, TAB_CHAT, TAB_SOS, TAB_ROOMS, TAB_PROFILE, TAB_SETUP, TAB_COUNT };
// TAB_ROOMS is the APPS hub since 0.9.23 (item 8, decided 2026-11-10):
// the enumerator keeps its historical name; the tab label is "APPS"
// and showTab routes it to the hub. Room management lives in SETUP.
const char *TAB_NAMES[TAB_COUNT] = {"HOME", "NODES", "CHAT", "SOS", "APPS", "PROFILE", "SETUP"};
// Tab spans sized from measured LVGL advance widths (montserrat_12,
// letter_space -1): HOME 36, NODES 41, CHAT 31, ROOMS 44, PROFILE 48,
// SETUP 37 px of text; SOS is montserrat_16 at 33 px. Every span below
// leaves >= 4 px of slack around its text (buttons inset 1 px per side).
// The old spans were sized for a ~10 px font: every label overflowed.
const int TAB_X[TAB_COUNT + 1] = {0, 44, 94, 132, 170, 222, 278, 320};

OverlandModule *mod()
{
    return OverlandModule::instance;
}

void showNodes();
void showChat();
void showChatList(); // 0.9.23 item 3: unified conversation list (CHAT tab home)
void showSos();
void showRooms();
void showProfile();
void showSetup();
void showAppsHub(); // 0.9.23 item 8: APPS tab hub

void showTab(int idx)
{
    switch (idx) {
    case TAB_HOME:
        lv_screen_load_anim(homeScreen(), LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
        break;
    case TAB_NODES:
        showNodes();
        break;
    case TAB_CHAT:
        showChatList(); // 0.9.23 item 3: CHAT opens on the unified list
        break;
    case TAB_SOS:
        showSos();
        break;
    case TAB_ROOMS:
        showAppsHub(); // 0.9.23 item 8: the ROOMS tab is now the APPS hub
        break;
    case TAB_PROFILE:
        showProfile();
        break;
    case TAB_SETUP:
        showSetup();
        break;
    }
}

void onTab(lv_event_t *e)
{
    showTab((int)(uintptr_t)lv_event_get_user_data(e));
}

void buildTabBar(lv_obj_t *scr, int active, lv_obj_t **out)
{
    for (int i = 0; i < TAB_COUNT; i++) {
        lv_obj_t *b = lv_btn_create(scr);
        lv_obj_set_pos(b, TAB_X[i] + 1, 208);
        lv_obj_set_size(b, TAB_X[i + 1] - TAB_X[i] - 2, 32);
        lv_obj_set_style_radius(b, 4, LV_PART_MAIN);
        lv_obj_set_style_pad_hor(b, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(b, 0, LV_PART_MAIN);
        // Exactly ONE focus indicator (the nav accent border): kill the
        // theme's shadow/outline on focus so no second box can appear.
        lv_obj_set_style_shadow_width(b, 0, LV_PART_MAIN | LV_STATE_FOCUSED);
        lv_obj_set_style_outline_width(b, 0, LV_PART_MAIN | LV_STATE_FOCUSED);
        lv_obj_set_style_shadow_width(b, 0, LV_PART_MAIN | LV_STATE_FOCUS_KEY);
        lv_obj_set_style_outline_width(b, 0, LV_PART_MAIN | LV_STATE_FOCUS_KEY);
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, TAB_NAMES[i]);
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_CLIP);
        lv_obj_center(l);
        if (i == TAB_SOS) {
            lv_obj_set_style_bg_color(b, lv_color_hex(cRed()), LV_PART_MAIN);
            lv_obj_set_style_text_color(l, lv_color_hex(0xffffffff), LV_PART_MAIN);
            lv_obj_set_style_text_font(l, &lv_font_montserrat_16, LV_PART_MAIN);
        } else {
            // Explicit small font: the display default (~14) overflowed
            // every span (PROFILE alone needs 63 px at 14).
            lv_obj_set_style_text_font(l, &lv_font_montserrat_12, LV_PART_MAIN);
            lv_obj_set_style_text_letter_space(l, -1, LV_PART_MAIN);
            if (i == active) {
                // Active state = panel bg + accent text + a 3 px accent
                // BAR across the top (a state marker, not a box outline).
                lv_obj_set_style_bg_color(b, lv_color_hex(cPanel()), LV_PART_MAIN);
                lv_obj_set_style_text_color(l, lv_color_hex(cAccent()), LV_PART_MAIN);
                lv_obj_set_style_border_color(b, lv_color_hex(cAccent()), LV_PART_MAIN);
                lv_obj_set_style_border_side(b, LV_BORDER_SIDE_TOP, LV_PART_MAIN);
                lv_obj_set_style_border_width(b, 3, LV_PART_MAIN);
            } else {
                lv_obj_set_style_bg_color(b, lv_color_hex(cBg()), LV_PART_MAIN);
                lv_obj_set_style_text_color(l, lv_color_hex(cDim()), LV_PART_MAIN);
            }
        }
        // 0.9.28 tab-focus fix: pin the FOCUSED state's bg/text to the
        // tab's own MAIN colors. The device-ui theme otherwise paints
        // the focused tab's interior black (field photos: the focused
        // tab rendered as a black box); with this, focus on a tab is
        // the nav accent border only — the fill never changes.
        lv_obj_set_style_bg_color(b, lv_obj_get_style_bg_color(b, LV_PART_MAIN),
                                  LV_PART_MAIN | LV_STATE_FOCUSED);
        lv_obj_set_style_bg_color(b, lv_obj_get_style_bg_color(b, LV_PART_MAIN),
                                  LV_PART_MAIN | LV_STATE_FOCUS_KEY);
        lv_obj_set_style_text_color(l, lv_obj_get_style_text_color(l, LV_PART_MAIN),
                                    LV_PART_MAIN | LV_STATE_FOCUSED);
        lv_obj_set_style_text_color(l, lv_obj_get_style_text_color(l, LV_PART_MAIN),
                                    LV_PART_MAIN | LV_STATE_FOCUS_KEY);
        lv_obj_add_event_cb(b, onTab, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
        out[i] = b;
        if (i == TAB_CHAT) {
            // Unread badge (0.9.19): total unread across all
            // conversations, fed by the same store as the Home
            // notice. Labels don't take clicks, so the tab's own
            // CLICKED handling is untouched. Hidden at zero.
            lv_obj_t *bd = lv_label_create(b);
            lv_label_set_text(bd, "");
            lv_obj_set_style_bg_color(bd, lv_color_hex(cRed()), LV_PART_MAIN);
            lv_obj_set_style_bg_opa(bd, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_set_style_text_color(bd, lv_color_hex(0xffffffff), LV_PART_MAIN);
            lv_obj_set_style_text_font(bd, &lv_font_montserrat_12, LV_PART_MAIN);
            lv_obj_set_style_radius(bd, 7, LV_PART_MAIN);
            lv_obj_set_style_pad_left(bd, 3, LV_PART_MAIN);
            lv_obj_set_style_pad_right(bd, 3, LV_PART_MAIN);
            lv_obj_align(bd, LV_ALIGN_TOP_RIGHT, 2, -2);
            lv_obj_add_flag(bd, LV_OBJ_FLAG_HIDDEN);
            if (chatBadgeN < 20)
                chatBadges[chatBadgeN++] = bd;
        }
    }
    paintBadges(); // sync the fresh tab bar with the current total
    // 0.9.28: hand this screen's tab set to its navRegister (below).
    for (int i = 0; i < TAB_COUNT && i < 7; i++)
        pendingTabs[i] = out[i];
    pendingActiveTab = (active >= 0 && active < TAB_COUNT) ? out[active] : nullptr;
}

// ---------- shared helpers for the tab screens ----------

// Node display name: long name, else !hex; the own node reads "You".
void nodeName(uint32_t num, char *out, size_t n)
{
    if (nodeDB && num == nodeDB->getNodeNum()) {
        snprintf(out, n, "You");
        return;
    }
    const auto *nd = nodeDB ? nodeDB->getMeshNode(num) : nullptr;
    if (nd && nd->has_user && nd->user.long_name[0])
        snprintf(out, n, "%s", nd->user.long_name);
    else
        snprintf(out, n, "!%08x", num);
}

void fmtDur(uint32_t secs, char *out, size_t n)
{
    if (secs < 60)
        snprintf(out, n, "%us", secs);
    else if (secs < 3600)
        snprintf(out, n, "%um", secs / 60);
    else if (secs < 86400)
        snprintf(out, n, "%uh", secs / 3600);
    else
        snprintf(out, n, "%ud", secs / 86400);
}

void fmtAge(uint32_t thenEpoch, char *out, size_t n)
{
    uint32_t now = getTime();
    if (!thenEpoch || !now || now < thenEpoch) {
        snprintf(out, n, "--");
        return;
    }
    fmtDur(now - thenEpoch, out, n);
}

void fmtClock(uint32_t epoch, char *out, size_t n)
{
    if (!epoch) {
        snprintf(out, n, "--:--");
        return;
    }
    snprintf(out, n, "%02u:%02u", (epoch / 3600) % 24, (epoch / 60) % 60);
}

uint32_t feedSig()
{
    auto *m = mod();
    if (!m)
        return 0;
    uint8_t cnt = m->feedCount();
    const auto *e = cnt ? m->feedEntry(cnt - 1) : nullptr;
    // Poll changes ride along so the chat header badge tracks arrivals,
    // votes and expiries even when the feed itself didn't change (POLLX).
    return (uint32_t)cnt * 1000003u ^ (e ? (e->time * 31u ^ e->from ^ (uint8_t)e->text[0]) : 0) ^
           (m->pollChangeCount() * 2654435761u);
}

uint32_t nodeSig()
{
    if (!nodeDB)
        return 0;
    uint32_t idx = 0, sum = nodeDB->getNumMeshNodes();
    while (const auto *nd = nodeDB->readNextMeshNode(idx))
        sum += nd->last_heard;
    // 0.9.21: received-profile arrivals/staleness refresh the list and
    // the detail screen too — a profile landing is a node change.
    auto *m = mod();
    if (m)
        sum ^= m->recvProfChangeCount() * 2246822519u;
    return sum;
}

// The room Chat talks to. UI-side selection (persisted in the UI's NVS),
// defaulting to the module's convoy channel.
uint8_t chatCh = 0;
bool chatChReady = false;

uint8_t chatChannel()
{
    if (!chatChReady) {
        chatChReady = true;
        chatCh = mod() ? mod()->convoyChannel() : 0;
#if defined(ARCH_ESP32)
        OutpostPrefs p;
        if (p.begin("outpost", true)) {
            chatCh = (uint8_t)p.getUChar("chat_ch", chatCh);
            p.end();
        }
#endif
        if (chatCh > 7)
            chatCh = 0;
    }
    return chatCh;
}

void setChatChannel(uint8_t ch)
{
    chatCh = ch;
    chatChReady = true;
#if defined(ARCH_ESP32)
    OutpostPrefs p;
    if (p.begin("outpost", false)) {
        p.putUChar("chat_ch", ch);
        p.end();
    }
#endif
}

// Display name for a channel slot: stored name, else "Public Mesh"/"ch N".
void channelName(uint8_t idx, char *out, size_t n)
{
    const char *nm = channels.getByIndex(idx).settings.name;
    if (nm && nm[0])
        snprintf(out, n, "%s", nm);
    else if (idx == 0)
        snprintf(out, n, "Public Mesh");
    else
        snprintf(out, n, "ch %u", idx);
}

const OverlandModule::FeedEntry *latestOnChannel(uint8_t ch)
{
    auto *m = mod();
    if (!m)
        return nullptr;
    for (int i = (int)m->feedCount() - 1; i >= 0; i--) {
        const auto *e = m->feedEntry((uint8_t)i);
        if (e && e->channel == ch)
            return e;
    }
    return nullptr;
}

// One-line rendering of a feed entry: "SENDER: text" for MSG, short
// system-style lines for the other kinds.
void feedLine(const OverlandModule::FeedEntry *e, char *out, size_t n)
{
    char who[44];
    nodeName(e->from, who, sizeof(who));
    switch (e->kind) {
    case OverlandModule::FEED_MSG:
        snprintf(out, n, "%s: %.56s", who, e->text);
        break;
    case OverlandModule::FEED_OK:
        snprintf(out, n, "%s - check-in", who);
        break;
    case OverlandModule::FEED_POLL:
        snprintf(out, n, "%s - poll: %.48s", who, e->text);
        break;
    case OverlandModule::FEED_VOTE:
        snprintf(out, n, "%s - voted", who);
        break;
    case OverlandModule::FEED_WP:
        snprintf(out, n, "%s - waypoint: %.42s", who, e->text);
        break;
    case OverlandModule::FEED_SOS:
        snprintf(out, n, "%s - %.56s", who, e->text);
        break;
    case OverlandModule::FEED_BULL:
        snprintf(out, n, "Bulletin: %.56s", e->text);
        break;
    default:
        snprintf(out, n, "%s", e->text);
        break;
    }
}

// Extract a "k=v" pair value from a stored profile body (';'-joined pairs).
// SEPARATOR GUARD: OVL1 profile bodies are ';'-separated — profile
// pair-walks must NEVER split on ',' (the 0.9.5 field bug: the first
// value swallowed the whole body). tools/check_separators.py enforces.
bool profPair(const char *body, const char *key, char *out, size_t n)
{
    out[0] = 0;
    if (!body)
        return false;
    size_t kl = strlen(key);
    for (const char *p = body; *p;) {
        if (strncmp(p, key, kl) == 0 && p[kl] == '=') {
            const char *v = p + kl + 1;
            const char *e = strchr(v, ';');
            size_t vl = e ? (size_t)(e - v) : strlen(v);
            if (vl >= n)
                vl = n - 1;
            memcpy(out, v, vl);
            out[vl] = 0;
            return true;
        }
        const char *c = strchr(p, ';');
        if (!c)
            break;
        p = c + 1;
    }
    return false;
}

// ---------- profile rendering helpers (0.9.21) ----------
// The taxonomy label maps live with the Profile screen below; the
// Nodes list and Node Detail render through them too.
const char *nodeKindLabel(const char *k);
const char *vehicleTypeLabel(const char *vt);
const char *trackerTypeLabel(const char *tt);
const char *categoryLabel(const char *a);

// Battery percentages clamp to 0..100 at every render site (the owner's
// standing rule): a radio reporting 101 (Meshtastic's external-power
// code) shows "100%", never "101%" and never "PWR".
int clampBatt(int v)
{
    return v < 0 ? 0 : v > 100 ? 100 : v;
}

// Hardware model numbers render as product names, never raw codes.
const char *modelName(uint32_t hw)
{
    if (hw == 0) // meshtastic_HardwareModel_UNSET: never "Hardware #0" (0.9.23 item 5)
        return "Unknown";
    switch (hw) {
    case meshtastic_HardwareModel_T_DECK:
        return "T-Deck";
    case meshtastic_HardwareModel_RAK4631:
        return "RAK4631";
    case meshtastic_HardwareModel_HELTEC_MESH_NODE_T114:
        return "T114";
    case meshtastic_HardwareModel_SENSECAP_INDICATOR:
        return "Indicator";
    case meshtastic_HardwareModel_TRACKER_T1000_E:
        return "T1000-E";
    case meshtastic_HardwareModel_SEEED_SOLAR_NODE:
        return "Solar Node";
    case meshtastic_HardwareModel_HELTEC_V4:
        return "Heltec V4";
    default: {
        static char unk[20];
        snprintf(unk, sizeof(unk), "Hardware #%lu", (unsigned long)hw);
        return unk;
    }
    }
}

// Role words (locked vocabulary): Outpost names appear ONLY on
// Outpost nodes; foreign nodes keep the stock words. The role value
// is meshtastic_Config_DeviceConfig_Role (User.role, wire tag 7; an
// absent value reads CLIENT). Returns nullptr for values the table
// does not rename — the caller falls back to the other table.
const char *outpostRoleWord(int role)
{
    switch (role) {
    case meshtastic_Config_DeviceConfig_Role_CLIENT:
        return "Scout";
    case meshtastic_Config_DeviceConfig_Role_CLIENT_MUTE:
        return "Quiet Listener";
    case meshtastic_Config_DeviceConfig_Role_ROUTER:
        return "Sentinel";
    case meshtastic_Config_DeviceConfig_Role_REPEATER:
        return "Sentinel · Pure Repeater";
    case meshtastic_Config_DeviceConfig_Role_TRACKER:
        return "Drifter";
    case meshtastic_Config_DeviceConfig_Role_SENSOR:
        return "Station";
    case meshtastic_Config_DeviceConfig_Role_CLIENT_HIDDEN:
        return "Stealth";
    case meshtastic_Config_DeviceConfig_Role_LOST_AND_FOUND:
        return "Lost and Found Beacon";
    case meshtastic_Config_DeviceConfig_Role_ROUTER_LATE:
        return "Sentinel · Late Relay";
    case meshtastic_Config_DeviceConfig_Role_CLIENT_BASE:
        return "Favorites-Only Relay"; // "Homestead" needs the composed evidence: self-only here,
                                       // remote via a filed k=OUT profile (roleWordFor, 0.9.28)
    default:
        return nullptr;
    }
}

const char *stockRoleWord(int role)
{
    switch (role) {
    case meshtastic_Config_DeviceConfig_Role_CLIENT:
        return "Client";
    case meshtastic_Config_DeviceConfig_Role_CLIENT_MUTE:
        return "Client Mute";
    case meshtastic_Config_DeviceConfig_Role_ROUTER:
        return "Router";
    case meshtastic_Config_DeviceConfig_Role_ROUTER_CLIENT:
        return "Router Client";
    case meshtastic_Config_DeviceConfig_Role_REPEATER:
        return "Repeater";
    case meshtastic_Config_DeviceConfig_Role_TRACKER:
        return "Tracker";
    case meshtastic_Config_DeviceConfig_Role_SENSOR:
        return "Sensor";
    case meshtastic_Config_DeviceConfig_Role_TAK:
        return "TAK";
    case meshtastic_Config_DeviceConfig_Role_CLIENT_HIDDEN:
        return "Client Hidden";
    case meshtastic_Config_DeviceConfig_Role_LOST_AND_FOUND:
        return "Lost and Found";
    case meshtastic_Config_DeviceConfig_Role_TAK_TRACKER:
        return "TAK Tracker";
    case meshtastic_Config_DeviceConfig_Role_ROUTER_LATE:
        return "Router Late";
    case meshtastic_Config_DeviceConfig_Role_CLIENT_BASE:
        return "Client Base";
    default:
        return nullptr;
    }
}

int derivedRoleIdx();     // defined with SETUP below
extern bool deckHsIntent; // defined with SETUP below

// This radio's own role word: the composed derivation (Rover /
// Homestead) exists only here — remote nodes cannot be composed.
void selfRoleWord(char *out, size_t n)
{
    static const char *RN[5] = {"Scout", "Sentinel", "Drifter", "Rover", "Homestead"};
    int d = derivedRoleIdx();
    if (d >= 0) {
        snprintf(out, n, "%s", RN[d]);
        return;
    }
    if (config.device.role == meshtastic_Config_DeviceConfig_Role_CLIENT_BASE && deckHsIntent) {
        snprintf(out, n, "Homestead"); // applied, fixed position still pending (SETUP wording)
        return;
    }
    const char *w = outpostRoleWord((int)config.device.role);
    snprintf(out, n, "%s", w ? w : "Custom");
}

// The console-card identity line for a profile body:
// "<handle> · <Type> · <Activity> · <Role> · Party <p>" — the handle
// and party segments drop out when absent or not wanted (Node Detail
// prints Handle on its own line). Basecamp displays when a station
// profile is OUT + Temporary (the locked flag-pair rule).
void profileLine(const char *body, const char *roleWord, bool withHandleParty, char *out, size_t n)
{
    char h[40] = "", k[8] = "", a[4] = "", vt[8] = "", tt[4] = "", tp[4] = "", p[24] = "";
    profPair(body, "h", h, sizeof(h));
    profPair(body, "k", k, sizeof(k));
    profPair(body, "a", a, sizeof(a));
    profPair(body, "vt", vt, sizeof(vt));
    profPair(body, "tt", tt, sizeof(tt));
    profPair(body, "tp", tp, sizeof(tp));
    profPair(body, "p", p, sizeof(p));
    const char *kind = nodeKindLabel(k);
    if (!strcmp(k, "OUT") && tp[0] == 'T')
        kind = "Basecamp";
    // Profile label symbols (0.9.28): the deck has no color emoji;
    // where the LVGL symbol font carries a close equivalent of the
    // clients' emoji label set it prefixes the kind word — Basecamp
    // (camp/home) and Station (broadcast). Kinds without a close
    // glyph stay plain.
    const char *kindSym = "";
    if (!strcmp(k, "OUT") && tp[0] == 'T')
        kindSym = LV_SYMBOL_HOME " ";
    else if (!strcmp(k, "STA"))
        kindSym = LV_SYMBOL_WIFI " ";
    const char *act = nullptr;
    if (!strcmp(k, "RIG"))
        act = vt[0] ? vehicleTypeLabel(vt) : nullptr;
    else if (!strcmp(k, "TRK"))
        act = tt[0] ? trackerTypeLabel(tt) : nullptr;
    else
        act = a[0] ? categoryLabel(a) : nullptr;
    int o = 0;
    out[0] = '\0';
    if (withHandleParty && h[0])
        o += snprintf(out + o, n - (size_t)o, "%s · ", h);
    o += snprintf(out + o, n - (size_t)o, "%s%s", kindSym, kind);
    if (act)
        o += snprintf(out + o, n - (size_t)o, " · %s", act);
    if (roleWord && roleWord[0])
        o += snprintf(out + o, n - (size_t)o, " · %s", roleWord);
    if (withHandleParty && p[0])
        o += snprintf(out + o, n - (size_t)o, " · Party %s", p);
}

// The profile that renders for a node: remotes read the module's
// received-profile cache (0.9.21); the self row reads the radio's own
// NVS-stored body, like the Profile screen does.
const char *profileBodyFor(const meshtastic_NodeInfoLite *nd, uint32_t own)
{
    auto *m = mod();
    if (!m)
        return nullptr;
    if (nd->num == own)
        return m->hasStoredProfile() ? m->storedProfileBody() : nullptr;
    return m->recvProfileBody(nd->num);
}

// The filed profile body for any node number: the radio's own store
// for this node, the received-profile cache for everyone else.
const char *profBodyForNum(uint32_t num, uint32_t own)
{
    auto *m = mod();
    if (!m)
        return nullptr;
    if (num == own)
        return m->hasStoredProfile() ? m->storedProfileBody() : nullptr;
    return m->recvProfileBody(num);
}

// Mutual confirmation (0.9.27): does the operators list (op=) in a
// rig profile body name node num? The op value's commas are the
// sub-format's own separators (an id list, like FRNDSET's) — the
// pair itself was already isolated by profPair without splitting on
// them.
bool profOpsContain(const char *rigBody, uint32_t num)
{
    char ops[40] = "";
    if (!rigBody || !profPair(rigBody, "op", ops, sizeof(ops)) || !ops[0])
        return false;
    char want[12];
    snprintf(want, sizeof(want), "%08x", num);
    for (const char *p = ops; *p;) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        if (len == 8 && strncasecmp(p, want, 8) == 0)
            return true;
        if (!comma)
            break;
        p = comma + 1;
    }
    return false;
}

// The role word that renders for a node: composed derivation for the
// self node, the Outpost table for Outpost-evident nodes (a cached
// profile is the evidence), the stock table for foreign nodes.
void roleWordFor(const meshtastic_NodeInfoLite *nd, uint32_t own, bool hasProfile, char *out, size_t n)
{
    if (nd->num == own) {
        selfRoleWord(out, n);
        return;
    }
    int role = nd->has_user ? (int)nd->user.role : 0;
    // Rover is a vehicle CLIENT (0.9.27): a remote node whose filed
    // profile is a RIG (vehicle) profile reads "Rover" — the same
    // classification the Android app's isRoverNode makes, and its
    // deviceRoleLabel now agrees. (The composed position-based
    // Rover stays self-only: a remote node's position config never
    // rides NodeInfo, so the profile is the only remote evidence.)
    if (role == meshtastic_Config_DeviceConfig_Role_CLIENT) {
        char kk[8] = "";
        const char *pb = profBodyForNum(nd->num, own);
        if (pb && profPair(pb, "k", kk, sizeof(kk)) && !strcmp(kk, "RIG")) {
            snprintf(out, n, "Rover");
            return;
        }
    }
    // Homestead is the stationary CLIENT_BASE counterpart (0.9.28,
    // parity with the app fix of the same batch): a remote wire-12
    // node whose filed profile is an Outpost/Basecamp profile (k=OUT,
    // either permanence) reads "Homestead" — the role word this deck
    // already gives its own CLIENT_BASE. An unprofiled wire-12 node
    // keeps the stock word ("Favorites-Only Relay"): the profile is
    // the only remote evidence the node is an Outpost homestead
    // rather than a stock favorites-only base.
    if (role == meshtastic_Config_DeviceConfig_Role_CLIENT_BASE) {
        char kk[8] = "";
        const char *pb = profBodyForNum(nd->num, own);
        if (pb && profPair(pb, "k", kk, sizeof(kk)) && !strcmp(kk, "OUT")) {
            snprintf(out, n, "Homestead");
            return;
        }
    }
    const char *w = hasProfile ? outpostRoleWord(role) : stockRoleWord(role);
    if (!w)
        w = stockRoleWord(role);
    snprintf(out, n, "%s", w ? w : "Client");
}

// ---------- nodes ----------
void showNodeDetail();

void onNodeRow(lv_event_t *e)
{
    detailNum = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    showNodeDetail();
}

// Node list filter + search (0.9.16, stock parity): the stock list
// filters by channel/hops/position/known and searches by name; the
// deck modes map to the data NodeDB actually carries.
uint8_t nodesFilterMode = 0; // 0 All, 1 Online, 2 Has Position, 3 Direct, 4 Via Relay, 5 No Info
lv_obj_t *taNodeSearch = nullptr;
lv_obj_t *nodesFilterLabel = nullptr;
const char *NODE_FILTERS[6] = {"All", "Online", "Has Position", "Direct", "Via Relay", "No Info"};

bool ciContains(const char *hay, const char *needle)
{
    if (!hay || !needle || !*needle)
        return true;
    size_t nl = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nl && p[i] && tolower((uint8_t)p[i]) == tolower((uint8_t)needle[i]))
            i++;
        if (i == nl)
            return true;
    }
    return false;
}

bool nodePassesFilter(const meshtastic_NodeInfoLite *nd, uint32_t own, const char *q)
{
    switch (nodesFilterMode) {
    case 1:
        if (nd->num != own && sinceLastSeen(nd) >= 7200)
            return false;
        break;
    case 2:
        if (!nd->has_position || (nd->position.latitude_i == 0 && nd->position.longitude_i == 0))
            return false;
        break;
    case 3:
        if (!nd->has_hops_away || nd->hops_away != 0)
            return false;
        break;
    case 4:
        if (!nd->has_hops_away || nd->hops_away == 0)
            return false;
        break;
    case 5:
        if (nd->has_user && nd->user.long_name[0])
            return false;
        break;
    default:
        break;
    }
    if (q && *q) {
        char hex[12];
        snprintf(hex, sizeof(hex), "!%08x", nd->num);
        bool hit = (nd->has_user && nd->user.long_name[0] && ciContains(nd->user.long_name, q)) ||
                   (nd->has_user && nd->user.short_name[0] && ciContains(nd->user.short_name, q)) ||
                   ciContains(hex, q);
        if (!hit)
            return false;
    }
    return true;
}

void refreshNodes(); // defined below; the filter cycler calls it early

void onNodesFilter(lv_event_t *)
{
    nodesFilterMode = (nodesFilterMode + 1) % 6;
    refreshNodes();
}

// Search collapse toggle (0.9.23, Nov 9 batch item): open drops
// the field under the header and shrinks the list; closing clears
// the query (and so the filter) and gives the row back.
void onNodesSearchToggle(lv_event_t *)
{
    nodesSearchOpen = !nodesSearchOpen;
    if (!taNodeSearch || !nodesBody)
        return;
    if (nodesSearchOpen) {
        lv_obj_remove_flag(taNodeSearch, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_pos(nodesBody, 0, 68);
        lv_obj_set_size(nodesBody, 320, 136);
    } else {
        lv_textarea_set_text(taNodeSearch, "");
        lv_obj_add_flag(taNodeSearch, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_pos(nodesBody, 0, 36);
        lv_obj_set_size(nodesBody, 320, 168);
    }
    refreshNodes();
}

void refreshNodes()
{
    if (!nodesBody)
        return;
    lv_obj_clean(nodesBody);
    if (nodesFilterLabel) {
        char fl[24];
        snprintf(fl, sizeof(fl), "Filter: %s", NODE_FILTERS[nodesFilterMode]);
        lv_label_set_text(nodesFilterLabel, fl);
    }
    const char *q = taNodeSearch ? lv_textarea_get_text(taNodeSearch) : "";
    uint32_t own = nodeDB ? nodeDB->getNodeNum() : 0;
    uint32_t idx = 0, shown = 0, total = 0;
    int y = 2;
    if (nodeDB) {
        // Canonical iteration: readNextMeshNode walks the valid entries.
        while (const auto *nd = nodeDB->readNextMeshNode(idx)) {
            if (!nd->num)
                continue;
            total++;
            if (!nodePassesFilter(nd, own, q))
                continue;
            shown++;
            // Row geometry (0.9.7): a PLAIN object, not a button. A
            // lv_btn lays its children out inside its PADDED content
            // area (theme pad eats the top of the 44 px box), so the
            // 0.9.6 offsets overflowed the content box and the telemetry
            // line was sliced mid-glyph at the row boundary on every
            // row. Pad 0 on a plain object makes (0,0) the row's own
            // top-left corner, and label heights are pinned to the real
            // LVGL font line heights (Montserrat 14 = 16, 12 = 15):
            // name (8,4) h16 -> bottom 20; telemetry (8,24) h15 ->
            // bottom 39; 5 px clear inside the 44 px row.
            //
            // Profile rows (0.9.21): when a profile is known for the
            // node — overheard and cached by the module for remotes,
            // the radio's own stored body for the self row — the row
            // grows to 58 px: line 2 carries the console-card identity
            // line (Handle · Type · Activity · Role · Party) and a
            // third line carries the telemetry footer (battery
            // clamped, SNR, hops, heard-ago, model name). Rows are
            // laid out by a running y, so heights mix freely; the
            // 136 px body scrolls, as it already did.
            char nm[44], line1[80];
            if (nd->has_user && nd->user.long_name[0])
                snprintf(nm, sizeof(nm), "%s", nd->user.long_name);
            else
                snprintf(nm, sizeof(nm), "!%08x", nd->num);
            // 0.9.23: the short name renders as a solid chip beside
            // the name (below), not as a parenthetical in the text.
            snprintf(line1, sizeof(line1), "%.40s%s", nm, nd->num == own ? " - YOU" : "");
            const char *prof = profileBodyFor(nd, own);
            char roleWord[32] = "";
            roleWordFor(nd, own, prof != nullptr, roleWord, sizeof(roleWord));
            char line2[160], line3[120];
            bool tall = false;
            if (prof) {
                tall = true;
                profileLine(prof, roleWord, true, line2, sizeof(line2));
                char age[12];
                fmtDur(sinceLastSeen(nd), age, sizeof(age));
                bool hasBatt = nd->has_device_metrics && nd->device_metrics.has_battery_level;
                if (nd->num == own) {
                    int batt = (powerStatus && powerStatus->getHasBattery())
                                   ? powerStatus->getBatteryChargePercent()
                                   : -1;
                    if (batt >= 0)
                        snprintf(line3, sizeof(line3), "Batt %d%% · %s", clampBatt(batt),
                                 modelName(nd->user.hw_model));
                    else
                        snprintf(line3, sizeof(line3), "%s", modelName(nd->user.hw_model));
                } else if (hasBatt && nd->has_hops_away)
                    snprintf(line3, sizeof(line3), "Batt %d%% · SNR %.1f · %u hop%s · heard %s ago · %s",
                             clampBatt((int)nd->device_metrics.battery_level), nd->snr, nd->hops_away,
                             nd->hops_away == 1 ? "" : "s", age, modelName(nd->user.hw_model));
                else if (hasBatt)
                    snprintf(line3, sizeof(line3), "Batt %d%% · SNR %.1f · heard %s ago · %s",
                             clampBatt((int)nd->device_metrics.battery_level), nd->snr, age,
                             modelName(nd->user.hw_model));
                else if (nd->has_hops_away)
                    snprintf(line3, sizeof(line3), "SNR %.1f · %u hop%s · heard %s ago · %s", nd->snr,
                             nd->hops_away, nd->hops_away == 1 ? "" : "s", age, modelName(nd->user.hw_model));
                else
                    snprintf(line3, sizeof(line3), "SNR %.1f · heard %s ago · %s", nd->snr, age,
                             modelName(nd->user.hw_model));
            } else if (nd->num == own) {
                int batt = (powerStatus && powerStatus->getHasBattery()) ? powerStatus->getBatteryChargePercent()
                                                                          : -1;
                if (batt >= 0)
                    snprintf(line2, sizeof(line2), "This radio · Batt %d%% · %s", clampBatt(batt),
                             modelName(nd->user.hw_model));
                else
                    snprintf(line2, sizeof(line2), "This radio · %s", modelName(nd->user.hw_model));
            } else {
                char age[12];
                fmtDur(sinceLastSeen(nd), age, sizeof(age));
                bool hasBatt = nd->has_device_metrics && nd->device_metrics.has_battery_level;
                if (nd->has_hops_away)
                    snprintf(line2, sizeof(line2), "SNR %.1f dB  -  %u hop%s  -  heard %s ago", nd->snr,
                             nd->hops_away, nd->hops_away == 1 ? "" : "s", age);
                else
                    snprintf(line2, sizeof(line2), "SNR %.1f dB  -  heard %s ago", nd->snr, age);
                size_t l = strlen(line2);
                if (hasBatt)
                    l += snprintf(line2 + l, sizeof(line2) - l, "  -  Batt %d%%",
                                  clampBatt((int)nd->device_metrics.battery_level));
                snprintf(line2 + l, sizeof(line2) - l, "  -  %s", modelName(nd->user.hw_model));
            }
            lv_obj_t *row = lv_obj_create(nodesBody);
            lv_obj_set_pos(row, 10, y);
            lv_obj_set_size(row, 300, tall ? 58 : 44);
            lv_obj_set_style_bg_color(row, lv_color_hex(cPanel()), LV_PART_MAIN);
            lv_obj_set_style_bg_color(row, lv_color_hex(0xff1e2418), LV_PART_MAIN | LV_STATE_PRESSED);
            lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_PART_MAIN);
            // 0.9.25: suppress the theme's default plain-object border —
            // every other panel in this UI sets border_opa TRANSP, and
            // without it the device-ui theme draws its light border
            // around the card (the white outline in the 0.9.24 field
            // photos). The Rooms and CHAT-list rows share this fix.
            lv_obj_set_style_border_opa(row, LV_OPA_TRANSP, LV_PART_MAIN);
            lv_obj_set_style_radius(row, 8, LV_PART_MAIN); // 0.9.26: match the SETUP tabs (mkButton radius)
            styleTabRow(row); // 0.9.26: the tabs' theme-button shadow (see styleTabRow)
            lv_obj_set_style_pad_all(row, 0, LV_PART_MAIN);
            lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(row, onNodeRow, LV_EVENT_CLICKED, (void *)(uintptr_t)nd->num);
            // Geometry package (0.9.7): explicit fonts, pinned label
            // heights, DOTS long mode — list rows never wrap.
            lv_obj_t *l1 = lv_label_create(row);
            lv_label_set_text(l1, line1);
            lv_obj_set_height(l1, 16);
            lv_label_set_long_mode(l1, LV_LABEL_LONG_MODE_DOTS);
            lv_obj_set_style_text_font(l1, &lv_font_montserrat_14, LV_PART_MAIN);
            lv_obj_set_style_text_color(l1, lv_color_hex(nd->num == own ? cAccent() : cText()), LV_PART_MAIN);
            // Shortname chip (0.9.23, Nov 14 directive — the Android
            // treatment): solid badge-color chip, dark text, name
            // label starts after it.
            int nameX = 8;
            if (nd->has_user && nd->user.short_name[0]) {
                lv_point_t ts;
                lv_text_get_size(&ts, nd->user.short_name, &lv_font_montserrat_12, 0, 0, LV_COORD_MAX,
                                 LV_TEXT_FLAG_NONE);
                int chipW = (int)ts.x + 10;
                lv_obj_t *chip = lv_obj_create(row);
                lv_obj_set_pos(chip, 8, 4);
                lv_obj_set_size(chip, chipW, 16);
                lv_obj_set_style_bg_color(chip, lv_color_hex(nodeChipColor(nd->num, nd->num == own)),
                                          LV_PART_MAIN);
                lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, LV_PART_MAIN);
                lv_obj_set_style_border_opa(chip, LV_OPA_TRANSP, LV_PART_MAIN);
                lv_obj_set_style_radius(chip, 3, LV_PART_MAIN);
                lv_obj_set_style_pad_all(chip, 0, LV_PART_MAIN);
                lv_obj_remove_flag(chip, LV_OBJ_FLAG_SCROLLABLE);
                lv_obj_t *cl = lv_label_create(chip);
                lv_label_set_text(cl, nd->user.short_name);
                lv_obj_set_style_text_font(cl, &lv_font_montserrat_12, LV_PART_MAIN);
                lv_obj_set_style_text_color(
                    cl, lv_color_hex(nodeChipTextColor(nodeChipColor(nd->num, nd->num == own))), LV_PART_MAIN);
                lv_obj_center(cl);
                nameX = 8 + chipW + 6;
            }
            lv_obj_set_pos(l1, nameX, 4);
            lv_obj_set_width(l1, 292 - nameX);
            lv_obj_t *l2 = lv_label_create(row);
            lv_label_set_text(l2, line2);
            lv_obj_set_pos(l2, 8, tall ? 22 : 24);
            lv_obj_set_width(l2, 284);
            lv_obj_set_height(l2, 15);
            lv_label_set_long_mode(l2, LV_LABEL_LONG_MODE_DOTS);
            lv_obj_set_style_text_font(l2, &lv_font_montserrat_12, LV_PART_MAIN);
            lv_obj_set_style_text_color(l2, lv_color_hex(cDim()), LV_PART_MAIN);
            if (tall) {
                lv_obj_t *l3 = lv_label_create(row);
                lv_label_set_text(l3, line3);
                lv_obj_set_pos(l3, 8, 40);
                lv_obj_set_width(l3, 284);
                lv_obj_set_height(l3, 15);
                lv_label_set_long_mode(l3, LV_LABEL_LONG_MODE_DOTS);
                lv_obj_set_style_text_font(l3, &lv_font_montserrat_12, LV_PART_MAIN);
                lv_obj_set_style_text_color(l3, lv_color_hex(cDim()), LV_PART_MAIN);
            }
            // Stride == row height + 8 (0.9.29): the old +2/0 tiling
            // let styleTabRow's drop shadow bleed across the gap and
            // the cards read as one wall of text; 8 px of body shows
            // between cards. The body scrolls; a partial row at the
            // fold is accepted.
            y += tall ? 66 : 52;
        }
    }
    if (!shown)
        mkLabel(nodesBody, total ? "No nodes match the filter." : "No nodes heard yet.", 10, 10, 300, cDim());
    char t[48];
    if (nodesFilterMode || (q && *q))
        snprintf(t, sizeof(t), "NODES - %lu OF %lu", (unsigned long)shown, (unsigned long)total);
    else
        snprintf(t, sizeof(t), "NODES - %lu", (unsigned long)total);
    lv_label_set_text(nodesTitle, t);
}

void buildNodes()
{
    sNodes = lv_obj_create(NULL);
    styleScreen(sNodes);
    nodesTitle = mkLabel(sNodes, "NODES", 10, 6, 104, cAccent(), &lv_font_montserrat_14);
    lv_obj_set_height(nodesTitle, 18); // 0.9.29: pin one line — content height let "KNOWN" wrap over the first card
    lv_label_set_long_mode(nodesTitle, LV_LABEL_LONG_MODE_DOTS);
    // Filter cycler (0.9.16): All / Online / Has Position / Direct /
    // Via Relay / No Info, applied live by refreshNodes. (0.9.23:
    // narrower + 12pt so the header also carries the search toggle.)
    lv_obj_t *bFilter = mkButton(sNodes, "", 118, 4, 92, 28, onNodesFilter, nullptr, cPanel(), cText());
    nodesFilterLabel = lv_obj_get_child(bFilter, 0);
    lv_obj_set_style_text_font(nodesFilterLabel, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_set_width(nodesFilterLabel, 84);
    lv_label_set_long_mode(nodesFilterLabel, LV_LABEL_LONG_MODE_DOTS);
    // Search toggle (0.9.23, Nov 9 batch): the search field is no
    // longer always open — Find drops it down under the header and
    // the list reclaims the row while it is closed.
    nodesSearchBtn = mkButton(sNodes, "Find", 214, 4, 40, 28, onNodesSearchToggle, nullptr, cPanel(), cText());
    lv_obj_set_style_text_font(lv_obj_get_child(nodesSearchBtn, 0), &lv_font_montserrat_12, LV_PART_MAIN);
    // Map entry in the NODES header (0.9.6) — the cross-client rule:
    // the map is findable from the Nodes screen and from Home.
    lv_obj_t *bMap = mkButton(sNodes, "Map", 258, 4, 52, 28, showMap, nullptr, cPanel(), cText());
    lv_obj_set_style_text_font(lv_obj_get_child(bMap, 0), &lv_font_montserrat_12, LV_PART_MAIN);
    // Search row (0.9.16): name / short name / !hex substring, live.
    // Hidden until Find opens it (0.9.23).
    taNodeSearch = lv_textarea_create(sNodes);
    kbAttach(taNodeSearch);
    lv_obj_set_pos(taNodeSearch, 10, 36);
    lv_obj_set_size(taNodeSearch, 300, 28);
    lv_textarea_set_one_line(taNodeSearch, true);
    lv_textarea_set_max_length(taNodeSearch, 24);
    lv_textarea_set_placeholder_text(taNodeSearch, "Search nodes");
    lv_obj_add_event_cb(taNodeSearch, [](lv_event_t *) { refreshNodes(); }, LV_EVENT_VALUE_CHANGED, nullptr);
    lv_obj_add_flag(taNodeSearch, LV_OBJ_FLAG_HIDDEN);
    nodesBody = lv_obj_create(sNodes);
    lv_obj_set_pos(nodesBody, 0, 36);
    lv_obj_set_size(nodesBody, 320, 168);
    lv_obj_set_style_bg_opa(nodesBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_opa(nodesBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(nodesBody, 0, LV_PART_MAIN);
    // Always-visible scrollbar: it is the signal that more rows wait
    // below the fold (0.9.7).
    lv_obj_set_scrollbar_mode(nodesBody, LV_SCROLLBAR_MODE_ACTIVE);
    lv_obj_t *tabs[TAB_COUNT];
    buildTabBar(sNodes, TAB_NODES, tabs);
    lv_obj_t *navObjs[] = {taNodeSearch, bFilter, nodesSearchBtn, bMap, tabs[0], tabs[1], tabs[2],
                           tabs[3],      tabs[4], tabs[5],         tabs[6]};
    navRegister(sNodes, navObjs, 11, bFilter);
}

void showNodes()
{
    if (!sNodes)
        buildNodes();
    lv_obj_set_style_bg_color(sNodes, lv_color_hex(cBg()), LV_PART_MAIN);
    refreshNodes();
    lastNodeSig = nodeSig();
    lv_screen_load_anim(sNodes, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ---------- node detail ----------
void onReqPos(lv_event_t *)
{
    auto *m = mod();
    if (!m || !detailNum)
        return;
    if (nodeDB && detailNum == nodeDB->getNodeNum()) {
        lv_label_set_text(detailNote, "This is your radio.");
        return;
    }
    if (m->queuePositionRequest(detailNum)) // 0.9.17: outbox enqueue (was requestPosition)
        lv_label_set_text(detailNote, "Position requested. The reply lands as a position update.");
}

void refreshNodeDetail()
{
    if (!sNodeDetail)
        return;
    const auto *nd = nodeDB ? nodeDB->getMeshNode(detailNum) : nullptr;
    uint32_t own = nodeDB ? nodeDB->getNodeNum() : 0;
    char title[56], body[768], age[12];
    if (!nd) {
        snprintf(title, sizeof(title), "Unknown node");
        snprintf(body, sizeof(body), "!%08x\n(no longer in the node list)", detailNum);
    } else {
        // Title (0.9.21): "Long (SHORT)" — the short name moves up
        // here and out of the body, buying lines for the profile box.
        if (nd->has_user && nd->user.long_name[0]) {
            if (nd->user.short_name[0])
                snprintf(title, sizeof(title), "%.36s (%s)", nd->user.long_name, nd->user.short_name);
            else
                snprintf(title, sizeof(title), "%.40s", nd->user.long_name);
        } else
            snprintf(title, sizeof(title), "!%08x", nd->num);
        fmtDur(sinceLastSeen(nd), age, sizeof(age));
        // Heard / SNR / Hops share one line (0.9.21 compression).
        int o = snprintf(body, sizeof(body), "!%08x\nHeard: %s ago · SNR: %.1f dB", nd->num, age, nd->snr);
        if (nd->has_hops_away)
            o += snprintf(body + o, sizeof(body) - o, " · Hops: %u", nd->hops_away);
        if (nd->has_position && (nd->position.latitude_i || nd->position.longitude_i))
            o += snprintf(body + o, sizeof(body) - o, "\nPosition: %.6f, %.6f", nd->position.latitude_i / 1e7,
                          nd->position.longitude_i / 1e7);
        else
            o += snprintf(body + o, sizeof(body) - o, "\nPosition: —");
        if (nd->has_device_metrics && nd->device_metrics.has_battery_level)
            o += snprintf(body + o, sizeof(body) - o, "\nBattery: %d%%",
                          clampBatt((int)nd->device_metrics.battery_level));
        o += snprintf(body + o, sizeof(body) - o, "\nHardware: %s", modelName(nd->user.hw_model));
        // Profile box (0.9.21): the same profile that renders in the
        // Nodes list — Handle first, then the identity line, then the
        // free fields — read from the module's received-profile cache
        // for remotes and the NVS store for this radio. The body
        // label scrolls, so a full box never reaches the buttons.
        const char *prof = profileBodyFor(nd, own);
        if (prof) {
            char h[40] = "", p[24] = "", cu[64] = "", st[64] = "", med[128] = "", roleWord[32] = "";
            profPair(prof, "h", h, sizeof(h));
            profPair(prof, "p", p, sizeof(p));
            profPair(prof, "cu", cu, sizeof(cu));
            profPair(prof, "st", st, sizeof(st));
            profPair(prof, "m", med, sizeof(med));
            roleWordFor(nd, own, true, roleWord, sizeof(roleWord));
            char ident[160];
            profileLine(prof, roleWord, false, ident, sizeof(ident));
            o += snprintf(body + o, sizeof(body) - o, "\nProfile:");
            if (h[0])
                o += snprintf(body + o, sizeof(body) - o, "\nHandle: %s", h);
            o += snprintf(body + o, sizeof(body) - o, "\n%s", ident);
            if (p[0])
                o += snprintf(body + o, sizeof(body) - o, "\nParty: %s", p);
            if (cu[0])
                o += snprintf(body + o, sizeof(body) - o, "\nCurrently: %s", cu);
            if (st[0])
                o += snprintf(body + o, sizeof(body) - o, "\nStatus: %s", st);
            if (med[0])
                o += snprintf(body + o, sizeof(body) - o, "\nMedical: %s", med);
            // Rig link + crew (0.9.27, mutual confirmation): a profile's
            // rig= is a claim — it renders CONFIRMED only when the rig's
            // filed profile names this node in its op= list, and is
            // marked unconfirmed otherwise (including when the rig has
            // filed nothing). A Vehicle profile renders its crew from
            // the received-profile cache under the same rule per member.
            {
                char rigHex[12] = "", kindK[8] = "";
                profPair(prof, "k", kindK, sizeof(kindK));
                if (profPair(prof, "rig", rigHex, sizeof(rigHex)) && rigHex[0]) {
                    uint32_t rigNum = (uint32_t)strtoul(rigHex, nullptr, 16);
                    char rigName[48];
                    nodeName(rigNum, rigName, sizeof(rigName));
                    bool conf = profOpsContain(profBodyForNum(rigNum, own), nd->num);
                    o += snprintf(body + o, sizeof(body) - o,
                                  conf ? "\nRig: %s" : "\nRig (unconfirmed): %s", rigName);
                }
                if (!strcmp(kindK, "RIG")) {
                    char crew[180] = "";
                    size_t co = 0;
                    bool ownFiled = false;
                    if (auto *mm = mod()) {
                        for (uint8_t i = 0; i < 24; i++) {
                            uint32_t pnum = 0;
                            const char *pb = mm->recvProfileBodyAt(i, &pnum);
                            if (!pb)
                                break;
                            char prig[12] = "", ph[40] = "";
                            if (!profPair(pb, "rig", prig, sizeof(prig)) || !prig[0])
                                continue;
                            if ((uint32_t)strtoul(prig, nullptr, 16) != nd->num)
                                continue;
                            if (pnum == own)
                                ownFiled = true;
                            if (!profPair(pb, "h", ph, sizeof(ph)) || !ph[0])
                                snprintf(ph, sizeof(ph), "!%08x", pnum);
                            bool conf = profOpsContain(prof, pnum);
                            co += snprintf(crew + co, sizeof(crew) - co, "%s%s%s", co ? ", " : "", ph,
                                           conf ? "" : " (unconfirmed)");
                            if (co >= sizeof(crew) - 24)
                                break;
                        }
                    }
                    // The deck's OWN stored profile is its filing too:
                    // when it claims this rig, the deck itself is crew
                    // even before its announce is heard. A received
                    // entry for the deck's own number wins — it was
                    // already filed by the loop above.
                    if (nd->num != own && !ownFiled) {
                        const char *ob = profBodyForNum(own, own);
                        char orig[12] = "";
                        if (ob && profPair(ob, "rig", orig, sizeof(orig)) && orig[0] &&
                            (uint32_t)strtoul(orig, nullptr, 16) == nd->num) {
                            char ph[40] = "";
                            if (!profPair(ob, "h", ph, sizeof(ph)) || !ph[0])
                                snprintf(ph, sizeof(ph), "!%08x", own);
                            bool conf = profOpsContain(prof, own);
                            co += snprintf(crew + co, sizeof(crew) - co, "%s%s%s", co ? ", " : "",
                                           ph, conf ? "" : " (unconfirmed)");
                        }
                    }
                    if (crew[0])
                        o += snprintf(body + o, sizeof(body) - o, "\nCrew: %s", crew);
                }
            }
            auto *m = mod();
            if (m && nd->num != own && m->recvProfileStale(nd->num))
                o += snprintf(body + o, sizeof(body) - o, "\nProfile may be out of date (update announced)");
        }
    }
    lv_label_set_text(detailTitle, title);
    lv_label_set_text(detailBody, body);
    lv_obj_scroll_to_y(detailBody, 0, LV_ANIM_OFF);
}

void onDetailMsg(lv_event_t *)
{
    if (nodeDB && detailNum == nodeDB->getNodeNum()) {
        lv_label_set_text(detailNote, "This is your radio.");
        return;
    }
    showDm(detailNum);
}

void onDetailTrace(lv_event_t *)
{
#if !MESHTASTIC_EXCLUDE_TRACEROUTE
    if (nodeDB && detailNum == nodeDB->getNodeNum()) {
        lv_label_set_text(detailNote, "This is your radio.");
        return;
    }
    // 0.9.23 item 1: the start runs on the module thread via the
    // outbox — calling TraceRouteModule::startTraceRoute directly on
    // this LVGL task froze the deck (its focus/notify + router send
    // path is the 0.9.17 send-freeze defect class). The result still
    // lands under Tools, Trace Route.
    auto *m = mod();
    if (m && m->queueTraceRoute(detailNum))
        lv_label_set_text(detailNote, "Traceroute started. The route lands under Tools, Trace Route.");
    else
        lv_label_set_text(detailNote, "Traceroute could not start (radio busy).");
#endif
}

void onDetailProfReq(lv_event_t *)
{
    // 0.9.23 item 5: "Request OUTPOST Profile" — the deck-side twin of
    // the app button (renamed there from "Request Profile"). Queued
    // onto the module thread like every other send.
    if (nodeDB && detailNum == nodeDB->getNodeNum()) {
        lv_label_set_text(detailNote, "This is your radio.");
        return;
    }
    auto *m = mod();
    if (m && m->queueProfRequest(detailNum))
        lv_label_set_text(detailNote, "Profile requested. It fills in here when the node answers.");
    else
        lv_label_set_text(detailNote, "Profile request could not be queued.");
}

void onDetailFriends(lv_event_t *); // 0.9.23 item 7: friends-list view (below)

void buildNodeDetail()
{
    sNodeDetail = lv_obj_create(NULL);
    styleScreen(sNodeDetail);
    detailTitle = mkLabel(sNodeDetail, "", 10, 6, 300, cAccent(), &lv_font_montserrat_16);
    // 0.9.28 fitment: the title is single-line with ellipsis — a long
    // node name used to WRAP and its second line overprinted the
    // node-number line at y=32 (the 0.9.25 Home room-line defect
    // class: a wrapping title over a fixed-position subline).
    lv_label_set_long_mode(detailTitle, LV_LABEL_LONG_MODE_DOTS);
    detailBody = mkLabel(sNodeDetail, "", 10, 32, 300, cText());
    lv_label_set_long_mode(detailBody, LV_LABEL_LONG_MODE_WRAP);
    // 0.9.21: the body is a bounded scroll region — with the profile
    // box a full detail can run 11+ lines, and an unbounded label
    // would grow down over the note and the action buttons. 0.9.23:
    // the region shrinks (32..104) to make room for the second
    // action row; it scrolls, so nothing is lost.
    lv_obj_set_height(detailBody, 72);
    lv_obj_add_flag(detailBody, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(detailBody, LV_SCROLLBAR_MODE_AUTO);
    detailNote = mkLabel(sNodeDetail, "", 10, 108, 300, cDim());
    lv_label_set_long_mode(detailNote, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_height(detailNote, 30);
    // Action rows (0.9.16, extended 0.9.23 items 5+7): row 1 Message /
    // Request Position / Trace; row 2 Request OUTPOST Profile (the
    // renamed profile ask) and Friends (the node's shared friends
    // list, FRNDLIST). Back is the Nodes tab, as everywhere.
    // 0.9.28 fitment: the row is rebalanced to the labels' real
    // widths — "Request Position" at montserrat_14 needs ~136 px and
    // overflowed its 118 px button, sliding under the focused Message
    // button's outline. Labels CLIP rather than spill.
    lv_obj_t *bMsg = mkButton(sNodeDetail, "Message", 10, 142, 84, 30, onDetailMsg, nullptr, cPanel(), cText());
    lv_obj_t *bReq = mkButton(sNodeDetail, "Request Position", 98, 142, 142, 30, onReqPos, nullptr,
                              cPanel(), cText());
    lv_obj_set_style_text_font(lv_obj_get_child(bReq, 0), &lv_font_montserrat_14, LV_PART_MAIN);
    lv_label_set_long_mode(lv_obj_get_child(bReq, 0), LV_LABEL_LONG_MODE_CLIP);
    lv_obj_t *bTrace = mkButton(sNodeDetail, "Trace", 244, 142, 66, 30, onDetailTrace, nullptr, cPanel(), cText());
    lv_obj_t *bProf = mkButton(sNodeDetail, "Request OUTPOST Profile", 10, 176, 196, 30, onDetailProfReq, nullptr,
                               cPanel(), cText());
    lv_obj_set_style_text_font(lv_obj_get_child(bProf, 0), &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_t *bFrnd = mkButton(sNodeDetail, "Friends", 210, 176, 100, 30, onDetailFriends, nullptr, cPanel(), cText());
    lv_obj_t *tabs[TAB_COUNT];
    buildTabBar(sNodeDetail, TAB_NODES, tabs);
    lv_obj_t *navObjs[] = {bMsg, bReq, bTrace, bProf, bFrnd, tabs[0], tabs[1], tabs[2], tabs[3], tabs[4], tabs[5], tabs[6]};
    navRegister(sNodeDetail, navObjs, 12, bMsg);
}

void showNodeDetail()
{
    if (!sNodeDetail)
        buildNodeDetail();
    lv_obj_set_style_bg_color(sNodeDetail, lv_color_hex(cBg()), LV_PART_MAIN);
    lv_label_set_text(detailNote, "");
    refreshNodeDetail();
    lv_screen_load_anim(sNodeDetail, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ---------- friends-list view (0.9.23 item 7) ----------
// Shows the FRNDLIST body a node shared with this radio (names only:
// "mut=<0|1>;<short>=<long>;…"). Refresh asks again via FRNDLIST?.
// Silence means the node does not share its list (sharing is opt-in
// on the serving side) — the empty state says exactly that.
lv_obj_t *friendsTitle = nullptr, *friendsBody = nullptr;
uint32_t friendsNum = 0;

void refreshFriendsView()
{
    if (!sFriendsView)
        return;
    char title[64];
    const auto *nd = nodeDB ? nodeDB->getMeshNode(friendsNum) : nullptr;
    if (nd && nd->has_user && nd->user.long_name[0])
        snprintf(title, sizeof(title), "Friends of %.40s", nd->user.long_name);
    else
        snprintf(title, sizeof(title), "Friends of !%08x", friendsNum);
    lv_label_set_text(friendsTitle, title);
    auto *m = mod();
    const char *body = m ? m->frndListBody(friendsNum) : nullptr;
    if (!body) {
        lv_label_set_text(friendsBody,
                          "No friends list received from this node yet.\n\n"
                          "Tap Refresh to ask. If the node has not turned on "
                          "friends-list sharing, it will not answer — that is "
                          "the privacy-preserving default.");
        return;
    }
    // Render "mut=<0|1>;SHORT=LONG;…" as readable lines.
    char out[640];
    int o = 0;
    bool mutual = strncmp(body, "mut=1", 5) == 0;
    o += snprintf(out + o, sizeof(out) - o, "%s\n", mutual ? "You are in their friend set." : "You are not in their friend set.");
    const char *p = strchr(body, ';');
    while (p && o < (int)sizeof(out) - 48) {
        p++;
        const char *semi = strchr(p, ';');
        int len = semi ? (int)(semi - p) : (int)strlen(p);
        if (len <= 0)
            break;
        const char *eq = strchr(p, '=');
        if (eq && eq < p + len)
            o += snprintf(out + o, sizeof(out) - o, "\n%.*s — %.*s", (int)(eq - p), p, (int)(p + len - eq - 1), eq + 1);
        else
            o += snprintf(out + o, sizeof(out) - o, "\n%.*s", len, p);
        p = semi;
    }
    if (o == 0)
        snprintf(out, sizeof(out), "Their friend set is empty.");
    lv_label_set_text(friendsBody, out);
}

void onFriendsRefresh(lv_event_t *)
{
    auto *m = mod();
    if (m)
        m->queueFrndListRequest(friendsNum);
}

void onFriendsBack(lv_event_t *)
{
    showNodeDetail();
}

void buildFriendsView()
{
    sFriendsView = lv_obj_create(NULL);
    styleScreen(sFriendsView);
    friendsTitle = mkLabel(sFriendsView, "", 10, 6, 300, cAccent(), &lv_font_montserrat_16);
    lv_label_set_long_mode(friendsTitle, LV_LABEL_LONG_MODE_DOTS); // 0.9.28: same wrap-over-body class as detailTitle
    friendsBody = mkLabel(sFriendsView, "", 10, 34, 300, cText());
    lv_label_set_long_mode(friendsBody, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_height(friendsBody, 128);
    lv_obj_add_flag(friendsBody, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(friendsBody, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_t *bRef = mkButton(sFriendsView, "Refresh", 10, 170, 140, 32, onFriendsRefresh, nullptr, cPanel(), cText());
    lv_obj_t *bBack = mkButton(sFriendsView, "Back", 170, 170, 140, 32, onFriendsBack, nullptr, cPanel(), cText());
    lv_obj_t *tabs[TAB_COUNT];
    buildTabBar(sFriendsView, TAB_NODES, tabs);
    lv_obj_t *navObjs[] = {bRef, bBack, tabs[0], tabs[1], tabs[2], tabs[3], tabs[4], tabs[5], tabs[6]};
    navRegister(sFriendsView, navObjs, 9, bRef);
}

void showFriendsView(uint32_t num)
{
    friendsNum = num;
    if (!sFriendsView)
        buildFriendsView();
    lv_obj_set_style_bg_color(sFriendsView, lv_color_hex(cBg()), LV_PART_MAIN);
    refreshFriendsView();
    lv_screen_load_anim(sFriendsView, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

void onDetailFriends(lv_event_t *)
{
    if (nodeDB && detailNum == nodeDB->getNodeNum()) {
        lv_label_set_text(detailNote, "This is your radio — your friends are under Profile.");
        return;
    }
    showFriendsView(detailNum);
}

// ---------- map (0.9.6; basemap tiles 0.9.19) ----------
// Own node centered (the group centroid when this radio has no fix),
// north-up. With a tile pack on the SD card the plot runs at true
// Web-Mercator scale over the basemap; without one it falls back to
// the original schematic plot, auto-scaled to the farthest plotted
// node with labeled distance rings. Positions plot exactly as
// broadcast — a fuzzed position stays fuzzed; the plot invents no
// precision.

bool mapHasPts = false;
double mapScaleM = 500; // meters from center to plot edge
char mapRingTxt[3][12] = {"", "", ""};
// Zoom + follow (0.9.16, stock parity): zoom steps scale the plot;
// Follow keeps the center on this radio's own fix when it has one,
// off centers on the group centroid (the pre-0.9.16 fallback center).
uint8_t mapZoomIdx = 0;
bool mapFollow = true;
lv_obj_t *mapFollowLabel = nullptr;
const double MAP_ZOOM_F[4] = {1.0, 1.7, 2.8, 4.5};

// Basemap tiles use the stock contract (device-ui MapTileSettings):
// 256 px PNGs at <prefix>/<style><z>/<x>/<y>.png on the SD card,
// slippy-map (EPSG:3857) numbering; prefix "/maps" with a style
// directory, or the legacy flat "/map". Tiles load through an LVGL
// FS driver on letter 'S' — the same letter and Arduino-SD backing
// the stock UI registers — decoded by LVGL's lodepng. Loads are
// read-only and happen only inside the map draw pass, never in an
// input handler; a missing tile leaves the dark panel field.
const uint8_t MAP_TILE_ZOOM[4] = {11, 12, 13, 14}; // per zoom step
bool mapTileMode = false;
struct MapTileRef {
    int dx, dy;
    char path[96];
};
MapTileRef mapTiles[8];
int mapTileCount = 0;
bool mapTileProbed = false;
bool mapTilesPresent = false;
char mapTilePrefix[8] = "/maps";
char mapTileStyle[24] = "";

struct MapTileFile {
    File file;
};
void *mapTileFsOpen(lv_fs_drv_t *, const char *path, lv_fs_mode_t mode)
{
    if (mode != LV_FS_MODE_RD)
        return nullptr;
    File f = SD.open(path, FILE_READ);
    if (!f)
        return nullptr;
    return new MapTileFile{f};
}
lv_fs_res_t mapTileFsClose(lv_fs_drv_t *, void *file_p)
{
    auto *lf = static_cast<MapTileFile *>(file_p);
    lf->file.close();
    delete lf;
    return LV_FS_RES_OK;
}
lv_fs_res_t mapTileFsRead(lv_fs_drv_t *, void *file_p, void *buf, uint32_t btr, uint32_t *br)
{
    int n = static_cast<MapTileFile *>(file_p)->file.read((uint8_t *)buf, btr);
    if (n < 0) {
        *br = 0;
        return LV_FS_RES_UNKNOWN;
    }
    *br = (uint32_t)n;
    return LV_FS_RES_OK;
}
lv_fs_res_t mapTileFsSeek(lv_fs_drv_t *, void *file_p, uint32_t pos, lv_fs_whence_t whence)
{
    return static_cast<MapTileFile *>(file_p)->file.seek(pos, (SeekMode)whence) ? LV_FS_RES_OK : LV_FS_RES_UNKNOWN;
}
lv_fs_res_t mapTileFsTell(lv_fs_drv_t *, void *file_p, uint32_t *pos_p)
{
    *pos_p = static_cast<MapTileFile *>(file_p)->file.position();
    return LV_FS_RES_OK;
}
bool mapTileFsRegistered = false;
void mapTileFsInit()
{
    if (mapTileFsRegistered)
        return;
    mapTileFsRegistered = true;
    if (lv_fs_get_drv('S'))
        return; // the stock tile service registered it first
    static lv_fs_drv_t drv;
    lv_fs_drv_init(&drv);
    drv.letter = 'S';
    drv.cache_size = 50 * 1024;
    drv.open_cb = mapTileFsOpen;
    drv.close_cb = mapTileFsClose;
    drv.read_cb = mapTileFsRead;
    drv.seek_cb = mapTileFsSeek;
    drv.tell_cb = mapTileFsTell;
    lv_fs_drv_register(&drv);
}

// Resolve the tile root: prefer the "osm" style, else the first
// style directory under /maps, else the legacy flat /map layout.
bool mapTileProbe()
{
    mapTileProbed = true;
    mapTilesPresent = false;
    if (SD.cardType() == CARD_NONE)
        return false;
    mapTileFsInit();
    if (SD.exists("/maps/osm")) {
        snprintf(mapTilePrefix, sizeof(mapTilePrefix), "/maps");
        snprintf(mapTileStyle, sizeof(mapTileStyle), "osm/");
        mapTilesPresent = true;
        return true;
    }
    if (SD.exists("/map")) {
        snprintf(mapTilePrefix, sizeof(mapTilePrefix), "/map");
        mapTileStyle[0] = '\0';
        mapTilesPresent = true;
        return true;
    }
    File root = SD.open("/maps");
    if (root && root.isDirectory()) {
        File e;
        while ((e = root.openNextFile())) {
            bool isDir = e.isDirectory();
            if (isDir) {
                const char *nm = e.name();
                const char *base = strrchr(nm, '/');
                base = base ? base + 1 : nm;
                if (strlen(base) < sizeof(mapTileStyle) - 1) {
                    snprintf(mapTilePrefix, sizeof(mapTilePrefix), "/maps");
                    snprintf(mapTileStyle, sizeof(mapTileStyle), "%s/", base);
                    mapTilesPresent = true;
                }
            }
            e.close();
            if (mapTilesPresent)
                break;
        }
        root.close();
    }
    return mapTilesPresent;
}

void mapWorldPx(double lat, double lon, int z, double &wx, double &wy)
{
    double size = 256.0 * (double)(1 << z);
    if (lat > 85.0511)
        lat = 85.0511;
    if (lat < -85.0511)
        lat = -85.0511;
    double latRad = lat * 3.14159265 / 180.0;
    wx = (lon + 180.0) / 360.0 * size;
    wy = (1.0 - log(tan(latRad) + 1.0 / cos(latRad)) / 3.14159265) / 2.0 * size;
}

void mapFmtDist(double m, char *out, size_t n)
{
    if (m < 1000)
        snprintf(out, n, "%.0f m", m);
    else if (m < 10000)
        snprintf(out, n, "%.1f km", m / 1000.0);
    else
        snprintf(out, n, "%.0f km", m / 1000.0);
}

void refreshMap()
{
    if (!mapPlot)
        return;
    struct Pt {
        double lat, lon;
        uint32_t num;
        bool own;
        char lbl[8];
    };
    Pt pts[40];
    int np = 0;
    uint32_t own = nodeDB ? nodeDB->getNodeNum() : 0;
    bool ownFix = (localPosition.latitude_i != 0 || localPosition.longitude_i != 0);
    double clat = ownFix ? localPosition.latitude_i / 1e7 : 0;
    double clon = ownFix ? localPosition.longitude_i / 1e7 : 0;
    double slat = 0, slon = 0;
    char ownShort[8] = "YOU";
    char noPos[220] = "";
    size_t no = 0;
    int noPosMore = 0;
    uint32_t idx = 0;
    if (nodeDB) {
        while (const auto *nd = nodeDB->readNextMeshNode(idx)) {
            if (!nd->num)
                continue;
            if (nd->num == own && nd->has_user && nd->user.short_name[0])
                snprintf(ownShort, sizeof(ownShort), "%s", nd->user.short_name);
            if (nd->num == own && ownFix)
                continue; // own dot comes from localPosition below (freshest)
            if (nd->has_position && (nd->position.latitude_i || nd->position.longitude_i)) {
                if (np < 40) {
                    Pt &p = pts[np];
                    p.lat = nd->position.latitude_i / 1e7;
                    p.lon = nd->position.longitude_i / 1e7;
                    p.num = nd->num;
                    p.own = nd->num == own;
                    if (nd->has_user && nd->user.short_name[0])
                        snprintf(p.lbl, sizeof(p.lbl), "%s", nd->user.short_name);
                    else
                        snprintf(p.lbl, sizeof(p.lbl), "%04x", (unsigned)(nd->num & 0xffff));
                    slat += p.lat;
                    slon += p.lon;
                    np++;
                }
            } else if (nd->num != own) {
                // 0.9.23 (Nov 14 footer-overflow fix): the "No
                // position:" list is scoped to FAVORITED nodes only
                // (own is covered by the GPS-fix line) and capped —
                // overflow collapses to "+N more" instead of eating
                // the whole footer.
                if (nodeDB->isFavorite(nd->num)) {
                    char nm[44];
                    nodeName(nd->num, nm, sizeof(nm));
                    if (no < sizeof(noPos) - 48)
                        no += snprintf(noPos + no, sizeof(noPos) - no, "%s%.40s", no ? ", " : "", nm);
                    else
                        noPosMore++;
                }
            }
        }
    }
    if (ownFix && np < 40) {
        Pt &p = pts[np];
        p.lat = localPosition.latitude_i / 1e7;
        p.lon = localPosition.longitude_i / 1e7;
        p.num = own;
        p.own = true;
        snprintf(p.lbl, sizeof(p.lbl), "%s", ownShort);
        np++;
    }
    if ((!mapFollow || !ownFix) && np) {
        // Centroid over every plotted point. slat/slon accumulated the
        // heard nodes; the own point rides pts[np-1] when a fix exists.
        double tlat = slat, tlon = slon;
        int tn = np;
        if (ownFix) {
            tlat += localPosition.latitude_i / 1e7;
            tlon += localPosition.longitude_i / 1e7;
        } else {
            tn = np;
        }
        clat = tlat / tn;
        clon = tlon / tn;
    }
    mapHasPts = np > 0;
    if (!mapTileProbed)
        mapTileProbe();
    mapTileMode = mapTilesPresent && np > 0;
    mapTileCount = 0;
    mapDotCount = 0;
    if (mapTileMode) {
        // True-scale plot over the basemap: 1 screen px = 1 world px
        // at the step's tile zoom, so dots stay glued to the tiles.
        int z = MAP_TILE_ZOOM[mapZoomIdx];
        double mPerPx = 156543.03392 * cos(clat * 3.14159265 / 180.0) / (double)(1 << z);
        mapScaleM = mPerPx * 62;
        for (int r = 0; r < 3; r++)
            mapFmtDist(mPerPx * (62 * (r + 1) / 3), mapRingTxt[r], sizeof(mapRingTxt[r]));
        double cwx, cwy;
        mapWorldPx(clat, clon, z, cwx, cwy);
        for (int i = 0; i < np; i++) {
            double wx, wy;
            mapWorldPx(pts[i].lat, pts[i].lon, z, wx, wy);
            MapDot &d = mapDots[mapDotCount];
            d.x = 150 + (int)lround(wx - cwx);
            d.y = 70 + (int)lround(wy - cwy);
            d.num = pts[i].num;
            d.own = pts[i].own;
            snprintf(d.lbl, sizeof(d.lbl), "%s", pts[i].lbl);
            mapDotCount++;
        }
        double wx0 = cwx - 150, wy0 = cwy - 70;
        int maxT = (1 << z) - 1;
        int tx0 = (int)floor(wx0 / 256.0), ty0 = (int)floor(wy0 / 256.0);
        for (int ty = ty0; ty * 256.0 < wy0 + 140 && mapTileCount < 8; ty++) {
            for (int tx = tx0; tx * 256.0 < wx0 + 300 && mapTileCount < 8; tx++) {
                if (tx < 0 || ty < 0 || tx > maxT || ty > maxT)
                    continue;
                MapTileRef &t = mapTiles[mapTileCount];
                t.dx = (int)lround(tx * 256.0 - wx0);
                t.dy = (int)lround(ty * 256.0 - wy0);
                snprintf(t.path, sizeof(t.path), "S:%s/%s%d/%d/%d.png", mapTilePrefix, mapTileStyle, z, tx, ty);
                mapTileCount++;
            }
        }
    } else {
        double kx = 111320.0 * cos(clat * 3.14159265 / 180.0), ky = 110540.0;
        double maxd = 0;
        for (int i = 0; i < np; i++) {
            double dx = (pts[i].lon - clon) * kx, dy = (pts[i].lat - clat) * ky;
            double d = sqrt(dx * dx + dy * dy);
            if (d > maxd)
                maxd = d;
        }
        mapScaleM = (maxd > 50 ? maxd * 1.2 : 500) / MAP_ZOOM_F[mapZoomIdx];
        for (int r = 0; r < 3; r++)
            mapFmtDist(mapScaleM * (r + 1) / 3, mapRingTxt[r], sizeof(mapRingTxt[r]));
        for (int i = 0; i < np; i++) {
            double dx = (pts[i].lon - clon) * kx, dy = (pts[i].lat - clat) * ky;
            MapDot &d = mapDots[mapDotCount];
            d.x = 150 + (int)lround(dx / mapScaleM * 62);
            d.y = 70 - (int)lround(dy / mapScaleM * 62);
            d.num = pts[i].num;
            d.own = pts[i].own;
            snprintf(d.lbl, sizeof(d.lbl), "%s", pts[i].lbl);
            mapDotCount++;
        }
    }
    char note[280];
    size_t o = 0;
    if (!mapHasPts)
        o += snprintf(note + o, sizeof(note) - o, "No positions heard yet.");
    else {
        if (!ownFix)
            o += snprintf(note + o, sizeof(note) - o, "No GPS fix — centered on the group. ");
        if (noPos[0]) {
            o += snprintf(note + o, sizeof(note) - o, "No position: %s", noPos);
            if (noPosMore)
                o += snprintf(note + o, sizeof(note) - o, " +%d more", noPosMore);
        } else
            o += snprintf(note + o, sizeof(note) - o, "Every heard node has a position.");
    }
    if (!mapTilesPresent)
        // Distinct blank-map notice (0.9.23, Nov 9 batch): an empty
        // plot with no tiles on the card must SAY so, not just sit
        // there unexplained.
        o += snprintf(note + o, sizeof(note) - o, "%sNo map tiles on SD card.", o ? " " : "");
    if (mapTileMode) {
        // Credit follows the pack on the card: the starter pack is
        // OpenTopoMap; other style folders get the plain OSM credit.
        if (strcmp(mapTileStyle, "opentopomap/") == 0)
            o += snprintf(note + o, sizeof(note) - o,
                          " Tiles: \xc2\xa9 OpenStreetMap contributors, style \xc2\xa9 OpenTopoMap (CC-BY-SA).");
        else
            o += snprintf(note + o, sizeof(note) - o, " Tiles: \xc2\xa9 OpenStreetMap contributors.");
    }
    if (mapNote)
        lv_label_set_text(mapNote, note);
    if (mapFollowLabel)
        lv_label_set_text(mapFollowLabel, mapFollow ? "Follow: ON" : "Follow: OFF");
    lv_obj_invalidate(mapPlot);
}

void onMapDraw(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_target_obj(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    if (!layer)
        return;
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    lv_draw_rect_dsc_t rd;
    lv_draw_rect_dsc_init(&rd);
    rd.bg_color = lv_color_hex(cPanel());
    rd.bg_opa = LV_OPA_COVER;
    rd.radius = 6;
    lv_draw_rect(layer, &rd, &a);
    if (mapTileMode) {
        // Basemap first; rings, dots and labels draw over it below.
        lv_draw_image_dsc_t id;
        lv_draw_image_dsc_init(&id);
        if (nightModeOn())
            id.opa = 160; // keep tiles from glaring through the night theme
        for (int i = 0; i < mapTileCount; i++) {
            id.src = mapTiles[i].path;
            lv_area_t ta = {a.x1 + mapTiles[i].dx, a.y1 + mapTiles[i].dy, a.x1 + mapTiles[i].dx + 255,
                            a.y1 + mapTiles[i].dy + 255};
            lv_draw_image(layer, &id, &ta);
        }
    }
    int cx = a.x1 + 150, cy = a.y1 + 70;
    if (!mapHasPts) {
        lv_draw_label_dsc_t ld;
        lv_draw_label_dsc_init(&ld);
        ld.font = &lv_font_montserrat_14;
        ld.color = lv_color_hex(cDim());
        ld.text = "No positions heard yet.";
        lv_area_t ta = {a.x1 + 10, cy - 8, a.x2 - 10, cy + 10};
        lv_draw_label(layer, &ld, &ta);
        return;
    }
    for (int r = 1; r <= 3; r++) {
        int rad = 62 * r / 3;
        lv_draw_arc_dsc_t ad;
        lv_draw_arc_dsc_init(&ad);
        ad.center.x = cx;
        ad.center.y = cy;
        ad.radius = rad;
        ad.start_angle = 0;
        ad.end_angle = 360;
        ad.color = lv_color_hex(cDim());
        ad.width = 1;
        ad.opa = LV_OPA_60;
        lv_draw_arc(layer, &ad);
        lv_draw_label_dsc_t ld;
        lv_draw_label_dsc_init(&ld);
        ld.font = &lv_font_montserrat_12;
        ld.color = lv_color_hex(cDim());
        ld.text = mapRingTxt[r - 1];
        lv_area_t ta = {cx + 3, cy - rad - 7, cx + 83, cy - rad + 9};
        lv_draw_label(layer, &ld, &ta);
    }
    for (int i = 0; i < mapDotCount; i++) {
        const MapDot &d = mapDots[i];
        int px = a.x1 + d.x, py = a.y1 + d.y;
        lv_draw_rect_dsc_t dd;
        lv_draw_rect_dsc_init(&dd);
        dd.bg_color = lv_color_hex(nodeChipColor(d.num, d.own));
        dd.bg_opa = LV_OPA_COVER;
        dd.radius = LV_RADIUS_CIRCLE;
        lv_area_t da = {px - 4, py - 4, px + 3, py + 3};
        lv_draw_rect(layer, &dd, &da);
        // Shortname chip (0.9.23, Nov 14 directive): the label sits
        // on a solid chip in the dot's badge color with dark text —
        // bare amber text was unreadable over light topo tiles.
        lv_point_t ts;
        lv_text_get_size(&ts, d.lbl, &lv_font_montserrat_12, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        lv_draw_rect_dsc_t cd;
        lv_draw_rect_dsc_init(&cd);
        cd.bg_color = lv_color_hex(nodeChipColor(d.num, d.own));
        cd.bg_opa = LV_OPA_COVER;
        cd.radius = 3;
        lv_area_t ca = {px + 6, py - 8, px + 9 + (int)ts.x, py + 7};
        lv_draw_rect(layer, &cd, &ca);
        lv_draw_label_dsc_t ld;
        lv_draw_label_dsc_init(&ld);
        ld.font = &lv_font_montserrat_12;
        ld.color = lv_color_hex(nodeChipTextColor(nodeChipColor(d.num, d.own)));
        ld.text = d.lbl;
        lv_area_t ta = {px + 8, py - 7, px + 60, py + 9};
        lv_draw_label(layer, &ld, &ta);
    }
}

void onMapTap(lv_event_t *e)
{
    lv_indev_t *indev = lv_indev_active();
    if (!indev || !mapPlot)
        return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    lv_area_t a;
    lv_obj_get_coords(mapPlot, &a);
    int rx = p.x - a.x1, ry = p.y - a.y1;
    int best = -1, bestD = 20 * 20;
    for (int i = 0; i < mapDotCount; i++) {
        int dx = rx - mapDots[i].x, dy = ry - mapDots[i].y;
        int dd = dx * dx + dy * dy;
        if (dd < bestD) {
            bestD = dd;
            best = i;
        }
    }
    if (best >= 0) {
        detailNum = mapDots[best].num;
        showNodeDetail();
    }
}

void onMapFollow(lv_event_t *)
{
    mapFollow = !mapFollow;
    refreshMap();
}

void onMapZoomIn(lv_event_t *)
{
    if (mapZoomIdx < 3)
        mapZoomIdx++;
    refreshMap();
}

void onMapZoomOut(lv_event_t *)
{
    if (mapZoomIdx > 0)
        mapZoomIdx--;
    refreshMap();
}

void buildMap()
{
    sMap = lv_obj_create(NULL);
    styleScreen(sMap);
    mkLabel(sMap, "MAP", 10, 6, 130, cAccent(), &lv_font_montserrat_16);
    // Follow toggle + zoom steppers (0.9.16) replace the Back button;
    // the tab bar below remains the way back, as on every screen.
    lv_obj_t *bFollow = mkButton(sMap, "", 146, 4, 76, 28, onMapFollow, nullptr, cPanel(), cText());
    mapFollowLabel = lv_obj_get_child(bFollow, 0);
    lv_obj_set_style_text_font(mapFollowLabel, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_t *bZmOut = mkButton(sMap, "-", 228, 4, 40, 28, onMapZoomOut, nullptr, cPanel(), cText());
    lv_obj_t *bZmIn = mkButton(sMap, "+", 272, 4, 40, 28, onMapZoomIn, nullptr, cPanel(), cText());
    mapPlot = lv_obj_create(sMap);
    lv_obj_set_pos(mapPlot, 10, 36);
    lv_obj_set_size(mapPlot, 300, 140);
    lv_obj_set_style_bg_opa(mapPlot, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_opa(mapPlot, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(mapPlot, 0, LV_PART_MAIN);
    lv_obj_remove_flag(mapPlot, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(mapPlot, onMapDraw, LV_EVENT_DRAW_MAIN, nullptr);
    lv_obj_add_event_cb(mapPlot, onMapTap, LV_EVENT_CLICKED, nullptr);
    mapNote = mkLabel(sMap, "", 10, 182, 300, cDim(), &lv_font_montserrat_12);
    lv_label_set_long_mode(mapNote, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_t *tabs[TAB_COUNT];
    buildTabBar(sMap, TAB_NODES, tabs);
    lv_obj_t *navObjs[] = {bFollow, bZmOut, bZmIn, tabs[0], tabs[1], tabs[2], tabs[3], tabs[4], tabs[5], tabs[6]};
    navRegister(sMap, navObjs, 10, bFollow);
}

void showMap(lv_event_t *)
{
    if (!sMap)
        buildMap();
    lv_obj_set_style_bg_color(sMap, lv_color_hex(cBg()), LV_PART_MAIN);
    mapTileProbe(); // re-scan per visit: catches a card inserted since boot
    refreshMap();
    lv_screen_load_anim(sMap, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ---------- rooms ----------
void onRoomRow(lv_event_t *e)
{
    setChatChannel((uint8_t)(uintptr_t)lv_event_get_user_data(e));
    showChat();
}

void refreshRooms()
{
    if (!roomsBody)
        return;
    lv_obj_clean(roomsBody);
    roomRowCount = 0;
    auto *m = mod();
    uint8_t active = chatChannel();
    int y = 2;
    for (uint8_t idx = 0; idx < 8; idx++) {
        const auto &ch = channels.getByIndex(idx);
        if (idx > 0 && ch.role == meshtastic_Channel_Role_DISABLED)
            continue;
        char nm[24];
        channelName(idx, nm, sizeof(nm));
        bool priv = ch.settings.psk.size > 16;
        // Row geometry (0.9.7): identical padding-proof construction
        // to the Nodes rows — plain object, pad 0, pinned label heights
        // (Montserrat 14 = 16, 12 = 15): name (8,4) h16 -> bottom 20;
        // traffic (8,24) h15 -> bottom 39 inside the 44 px row. (0.9.6
        // used a padded lv_btn at 46 px with the same sliced-glyph bug.)
        lv_obj_t *row = lv_obj_create(roomsBody);
        lv_obj_set_pos(row, 10, y);
        lv_obj_set_size(row, 300, 44);
        lv_obj_set_style_bg_color(row, lv_color_hex(cPanel()), LV_PART_MAIN);
        lv_obj_set_style_bg_color(row, lv_color_hex(0xff1e2418), LV_PART_MAIN | LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_opa(row, LV_OPA_TRANSP, LV_PART_MAIN); // 0.9.25: theme border off (see Nodes rows)
        lv_obj_set_style_radius(row, 8, LV_PART_MAIN); // 0.9.26: SETUP-tab treatment (see Nodes rows)
        styleTabRow(row);
        lv_obj_set_style_pad_all(row, 0, LV_PART_MAIN);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, onRoomRow, LV_EVENT_CLICKED, (void *)(uintptr_t)idx);
        if (roomRowCount < 8)
            roomRowObjs[roomRowCount++] = row;
        // Line 1 = the room name only; all metadata lives on line 2.
        lv_obj_t *l1 = lv_label_create(row);
        lv_label_set_text(l1, nm);
        lv_obj_set_pos(l1, 8, 4);
        lv_obj_set_width(l1, 284);
        lv_obj_set_height(l1, 16);
        lv_label_set_long_mode(l1, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_text_font(l1, &lv_font_montserrat_14, LV_PART_MAIN);
        lv_obj_set_style_text_color(l1, lv_color_hex(idx == active ? cAccent() : cText()), LV_PART_MAIN);
        const auto *e = latestOnChannel(idx);
        char traf[96];
        if (e)
            feedLine(e, traf, sizeof(traf));
        else
            snprintf(traf, sizeof(traf), "No traffic yet.");
        char line2[128];
        if (idx == 0)
            snprintf(line2, sizeof(line2), "PUBLIC · PRIMARY · %.80s", traf);
        else
            snprintf(line2, sizeof(line2), "%s · CH %u · %s · %.72s", priv ? "PRIVATE" : "PUBLIC", idx,
                     m ? m->roomCategory(idx) : "CONVOY", traf);
        lv_obj_t *l2 = lv_label_create(row);
        lv_label_set_text(l2, line2);
        lv_obj_set_pos(l2, 8, 24);
        lv_obj_set_width(l2, 284);
        lv_obj_set_height(l2, 15);
        lv_label_set_long_mode(l2, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_text_font(l2, &lv_font_montserrat_12, LV_PART_MAIN);
        lv_obj_set_style_text_color(l2, lv_color_hex(cDim()), LV_PART_MAIN);
        // Stride == row height + 8, same as Nodes (0.9.29).
        y += 52;
    }
    // Re-register the screen's nav group WITH the rows just built
    // (0.9.13): buildRooms registered only {New Room, tabs}, so the
    // trackball could never focus a conversation — the rows are the
    // screen's whole point. navRegister replaces the screen's set;
    // LVGL removes the cleaned rows from the group itself. Order:
    // header button, rows top-to-bottom, tab bar. 1 + 8 + 7 = 16,
    // inside NavScreen's 20-object cap.
    if (roomsNewBtn) {
        lv_obj_t *navObjs[16];
        uint8_t n = 0;
        navObjs[n++] = roomsNewBtn;
        for (uint8_t i = 0; i < roomRowCount; i++)
            navObjs[n++] = roomRowObjs[i];
        for (uint8_t i = 0; i < TAB_COUNT; i++)
            if (roomsTabs[i])
                navObjs[n++] = roomsTabs[i];
        navRegister(sRooms, navObjs, n, roomsNewBtn);
    }
}

void buildRooms()
{
    sRooms = lv_obj_create(NULL);
    styleScreen(sRooms);
    mkLabel(sRooms, "CONVERSATIONS", 10, 8, 180, cAccent(), &lv_font_montserrat_16);
    // Header geometry (0.9.13): the button was x=226 w=84 — right edge
    // at 310, only 10 px off the screen edge, and mkButton's label is
    // wider than the theme's padded content box of an 84 px button, so
    // the unclipped label rendered past the button's right edge and the
    // pair read as hanging off the screen (field photo, 2026-10-29).
    // Now: x=202 w=100 ends at 302 (18 px margin), and the label gets
    // an explicit width + DOTS long mode so it can never spill again.
    lv_obj_t *bNew = mkButton(sRooms, "New Room", 202, 4, 100, 28, showRoomNew, nullptr, cPanel(), cText());
    roomsNewBtn = bNew;
    if (lv_obj_t *nl = lv_obj_get_child(bNew, 0)) {
        lv_obj_set_width(nl, 92);
        lv_label_set_long_mode(nl, LV_LABEL_LONG_MODE_DOTS);
    }
    roomsBody = lv_obj_create(sRooms);
    lv_obj_set_pos(roomsBody, 0, 34);
    // 176 tall (was 170) so the 4th tiled row's text (bottom at body
    // y=173) clears the window exactly like the Nodes body (0.9.7);
    // the tab bar is a later sibling and draws over the overlap.
    lv_obj_set_size(roomsBody, 320, 176);
    lv_obj_set_style_bg_opa(roomsBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_opa(roomsBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(roomsBody, 0, LV_PART_MAIN);
    lv_obj_set_scrollbar_mode(roomsBody, LV_SCROLLBAR_MODE_ACTIVE);
    lv_obj_t *tabs[TAB_COUNT];
    buildTabBar(sRooms, TAB_SETUP, tabs); // 0.9.23: room management lives under SETUP now
    for (uint8_t i = 0; i < TAB_COUNT; i++)
        roomsTabs[i] = tabs[i];
    // Static set for now; refreshRooms() re-registers with the rows.
    lv_obj_t *navObjs[] = {bNew, tabs[0], tabs[1], tabs[2], tabs[3], tabs[4], tabs[5], tabs[6]};
    navRegister(sRooms, navObjs, 8, bNew);
}

void showRooms()
{
    if (!sRooms)
        buildRooms();
    lv_obj_set_style_bg_color(sRooms, lv_color_hex(cBg()), LV_PART_MAIN);
    refreshRooms();
    lastFeedSig = feedSig();
    lv_screen_load_anim(sRooms, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ---------- unified CHAT list (0.9.23 item 3) ----------
// The CHAT tab opens here: every conversation in one list — rooms
// (slot order, traffic preview from the feed) and DM threads (one
// row per peer, most recent first). The full item-3 sort set (12h /
// 24h traffic averages) and the Room Category secondary filter are
// NOT in this pass; the filter cycles All / Rooms / DMs. A DM whose
// latest message is a room invite previews as "Room invite" — the
// raw OUTPOST: payload never renders as list text (the deck twin of
// the app 0.9.46 preview fix).
void onChatListDmRow(lv_event_t *e)
{
    showDm((uint32_t)(uintptr_t)lv_event_get_user_data(e));
}

void onChatListFilter(lv_event_t *)
{
    chatListFilter = (uint8_t)((chatListFilter + 1) % 3);
    refreshChatList();
}

void refreshChatList()
{
    if (!chatListBody)
        return;
    lv_obj_clean(chatListBody);
    chatListRowCount = 0;
    auto *m = mod();
    if (chatListFilterLabel)
        lv_label_set_text(chatListFilterLabel,
                          chatListFilter == 0 ? "All" : chatListFilter == 1 ? "Rooms" : "DMs");
    int y = 2;
    auto addRow = [&](const char *l1txt, uint32_t l1color, const char *l2txt, lv_event_cb_t cb,
                      void *ud) {
        lv_obj_t *row = lv_obj_create(chatListBody);
        lv_obj_set_pos(row, 10, y);
        lv_obj_set_size(row, 300, 44);
        lv_obj_set_style_bg_color(row, lv_color_hex(cPanel()), LV_PART_MAIN);
        lv_obj_set_style_bg_color(row, lv_color_hex(0xff1e2418), LV_PART_MAIN | LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_opa(row, LV_OPA_TRANSP, LV_PART_MAIN); // 0.9.25: theme border off (see Nodes rows)
        lv_obj_set_style_radius(row, 8, LV_PART_MAIN); // 0.9.26: SETUP-tab treatment (see Nodes rows)
        styleTabRow(row);
        lv_obj_set_style_pad_all(row, 0, LV_PART_MAIN);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, cb, LV_EVENT_CLICKED, ud);
        if (chatListRowCount < 24)
            chatListRowObjs[chatListRowCount++] = row;
        lv_obj_t *l1 = lv_label_create(row);
        lv_label_set_text(l1, l1txt);
        lv_obj_set_pos(l1, 8, 4);
        lv_obj_set_width(l1, 284);
        lv_obj_set_height(l1, 16);
        lv_label_set_long_mode(l1, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_text_font(l1, &lv_font_montserrat_14, LV_PART_MAIN);
        lv_obj_set_style_text_color(l1, lv_color_hex(l1color), LV_PART_MAIN);
        lv_obj_t *l2 = lv_label_create(row);
        lv_label_set_text(l2, l2txt);
        lv_obj_set_pos(l2, 8, 24);
        lv_obj_set_width(l2, 284);
        lv_obj_set_height(l2, 15);
        lv_label_set_long_mode(l2, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_text_font(l2, &lv_font_montserrat_12, LV_PART_MAIN);
        lv_obj_set_style_text_color(l2, lv_color_hex(cDim()), LV_PART_MAIN);
        y += 52; // row height + 8, same as Nodes (0.9.29)
    };
    if (chatListFilter != 2) {
        uint8_t active = chatChannel();
        for (uint8_t idx = 0; idx < 8; idx++) {
            const auto &ch = channels.getByIndex(idx);
            if (idx > 0 && ch.role == meshtastic_Channel_Role_DISABLED)
                continue;
            char nm[24];
            channelName(idx, nm, sizeof(nm));
            char l1[64];
            if (unreadCh[idx])
                snprintf(l1, sizeof(l1), "%s  ·  %u new", nm, unreadCh[idx]);
            else
                snprintf(l1, sizeof(l1), "%s", nm);
            const auto *e = latestOnChannel(idx);
            char traf[96];
            if (e)
                feedLine(e, traf, sizeof(traf));
            else
                snprintf(traf, sizeof(traf), "No traffic yet.");
            char l2[128];
            bool priv = ch.settings.psk.size > 16;
            if (idx == 0)
                snprintf(l2, sizeof(l2), "PUBLIC · PRIMARY · %.80s", traf);
            else
                snprintf(l2, sizeof(l2), "%s · CH %u · %s · %.72s", priv ? "PRIVATE" : "PUBLIC", idx,
                         m ? m->roomCategory(idx) : "CONVOY", traf);
            addRow(l1, idx == active ? cAccent() : cText(), l2, onRoomRow, (void *)(uintptr_t)idx);
        }
    }
    if (chatListFilter != 1 && m) {
        // Latest DM entry per peer, most recent first.
        uint32_t peers[8] = {};
        const OverlandModule::DmEntry *latest[8] = {};
        int np = 0;
        int n = m->dmCount();
        for (int i = 0; i < n; i++) {
            const auto *d = m->dmEntry(i);
            if (!d)
                continue;
            int slot = -1;
            for (int j = 0; j < np; j++)
                if (peers[j] == d->peer)
                    slot = j;
            if (slot < 0 && np < 8) {
                slot = np++;
                peers[slot] = d->peer;
            }
            if (slot >= 0)
                latest[slot] = d; // entries arrive oldest-first; last write wins
        }
        // Insertion sort by time, descending (np <= 8).
        for (int i = 1; i < np; i++) {
            uint32_t p = peers[i];
            const auto *e = latest[i];
            int j = i - 1;
            while (j >= 0 && latest[j]->time < e->time) {
                peers[j + 1] = peers[j];
                latest[j + 1] = latest[j];
                j--;
            }
            peers[j + 1] = p;
            latest[j + 1] = e;
        }
        for (int i = 0; i < np; i++) {
            char nm[40];
            nodeName(peers[i], nm, sizeof(nm));
            char l1[72];
            uint8_t un = dmUnreadN(peers[i]);
            if (un)
                snprintf(l1, sizeof(l1), "%s  ·  %u new", nm, un);
            else
                snprintf(l1, sizeof(l1), "%s", nm);
            char l2[128];
            const char *t = latest[i]->text;
            if (strncmp(t, "OUTPOST:", 8) == 0)
                snprintf(l2, sizeof(l2), "DM · Room invite — open to join");
            else
                snprintf(l2, sizeof(l2), "DM · %s: %.72s", latest[i]->own ? "You" : nm, t);
            addRow(l1, cText(), l2, onChatListDmRow, (void *)(uintptr_t)peers[i]);
        }
    }
    if (y == 2)
        mkLabel(chatListBody, "No conversations yet.", 10, 10, 300, cDim());
    // Nav: filter button + first rows + tabs, inside the 20 cap.
    {
        lv_obj_t *navObjs[20];
        uint8_t nn = 0;
        if (chatListFilterBtn)
            navObjs[nn++] = chatListFilterBtn;
        for (uint8_t i = 0; i < chatListRowCount && nn < 13; i++)
            navObjs[nn++] = chatListRowObjs[i];
        for (uint8_t i = 0; i < TAB_COUNT && nn < 20; i++)
            if (chatListTabs[i])
                navObjs[nn++] = chatListTabs[i];
        navRegister(sChatList, navObjs, nn, navObjs[0]);
    }
}

void buildChatList()
{
    sChatList = lv_obj_create(NULL);
    styleScreen(sChatList);
    mkLabel(sChatList, "CHAT", 10, 8, 120, cAccent(), &lv_font_montserrat_16);
    chatListFilterBtn = mkButton(sChatList, "", 202, 4, 100, 28, onChatListFilter, nullptr, cPanel(), cText());
    chatListFilterLabel = lv_obj_get_child(chatListFilterBtn, 0);
    if (chatListFilterLabel) {
        lv_obj_set_width(chatListFilterLabel, 92);
        lv_label_set_long_mode(chatListFilterLabel, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_text_font(chatListFilterLabel, &lv_font_montserrat_14, LV_PART_MAIN);
    }
    chatListBody = lv_obj_create(sChatList);
    lv_obj_set_pos(chatListBody, 0, 34);
    lv_obj_set_size(chatListBody, 320, 176);
    lv_obj_set_style_bg_opa(chatListBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_opa(chatListBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(chatListBody, 0, LV_PART_MAIN);
    lv_obj_set_scrollbar_mode(chatListBody, LV_SCROLLBAR_MODE_ACTIVE);
    lv_obj_t *tabs[TAB_COUNT];
    buildTabBar(sChatList, TAB_CHAT, tabs);
    for (uint8_t i = 0; i < TAB_COUNT; i++)
        chatListTabs[i] = tabs[i];
}

void showChatList()
{
    if (!sChatList)
        buildChatList();
    lv_obj_set_style_bg_color(sChatList, lv_color_hex(cBg()), LV_PART_MAIN);
    refreshChatList();
    lastFeedSig = feedSig();
    lv_screen_load_anim(sChatList, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ---------- APPS hub (0.9.23 item 8) ----------
// The ROOMS tab is now this hub; room management lives in
// SETUP > Rooms (the old Conversations screen, reached from SETUP
// and from here), rooms are used from the CHAT list.
void buildAppsHub()
{
    sAppsHub = lv_obj_create(NULL);
    styleScreen(sAppsHub);
    mkLabel(sAppsHub, "APPS", 10, 8, 200, cAccent(), &lv_font_montserrat_16);
    struct Ent {
        const char *label;
        lv_event_cb_t cb;
    };
    const Ent ents[5] = {
        {"Tools", showTools},
        {"Advanced Tools", showAdvList},
        {"Expansion Apps", showApps},
        {"Manage Rooms", [](lv_event_t *) { showRooms(); }},
        {"App & Widget Settings", [](lv_event_t *) { showSetup(); }},
    };
    lv_obj_t *navObjs[12];
    uint8_t nn = 0;
    for (int i = 0; i < 5; i++) {
        lv_obj_t *b = mkButton(sAppsHub, ents[i].label, 10, 40 + i * 34, 300, 30, ents[i].cb, nullptr,
                               cPanel(), cText());
        if (nn < 5)
            navObjs[nn++] = b;
    }
    lv_obj_t *tabs[TAB_COUNT];
    buildTabBar(sAppsHub, TAB_ROOMS, tabs);
    for (uint8_t i = 0; i < TAB_COUNT && nn < 12; i++)
        navObjs[nn++] = tabs[i];
    navRegister(sAppsHub, navObjs, nn, navObjs[0]);
}

void showAppsHub()
{
    if (!sAppsHub)
        buildAppsHub();
    lv_obj_set_style_bg_color(sAppsHub, lv_color_hex(cBg()), LV_PART_MAIN);
    lv_screen_load_anim(sAppsHub, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ---------- unread tracking (0.9.19) ----------
// No per-conversation unread state existed on the deck (checked the
// module and the UI) — this store is the single one, and it feeds
// both surfaces: the Home notice and the CHAT tab badge. Arrivals are
// detected by scanning the module's feed/DM rings for entries whose
// (from, packetId, time) identity has not been seen; the seen set
// (32) is larger than both rings combined (12 + 16), so an entry
// still in its ring is never counted twice. Own sends never count;
// the conversation currently on screen is marked seen without
// counting (it renders live). Display-only: no alert changes.
struct SeenKey {
    uint32_t from = 0, packetId = 0, time = 0;
};
SeenKey unreadSeen[32] = {};
uint8_t unreadSeenNext = 0;
bool unreadRecentDm = false; // kind of the most recent unread conversation
uint8_t unreadRecentCh = 0;
uint32_t unreadRecentPeer = 0;
bool wakePending = false; // Wake on New Text request (0.9.21), consumed by the TFT poll
bool wakeTextOn();        // SETUP toggle state, defined with SETUP below
extern uint32_t dmPeer; // defined with the DM screen below
extern lv_obj_t *sDm;

bool seenBefore(uint32_t from, uint32_t packetId, uint32_t t)
{
    for (auto &k : unreadSeen)
        if (k.from == from && k.packetId == packetId && k.time == t)
            return true;
    return false;
}
void markSeen(uint32_t from, uint32_t packetId, uint32_t t)
{
    unreadSeen[unreadSeenNext] = {from, packetId, t};
    unreadSeenNext = (unreadSeenNext + 1) % 32;
}
uint8_t dmUnreadN(uint32_t peer)
{
    for (auto &d : unreadDm)
        if (d.peer == peer)
            return d.n;
    return 0;
}
int unreadTotal()
{
    int s = 0;
    for (auto c : unreadCh)
        s += c;
    for (auto &d : unreadDm)
        s += d.n;
    return s;
}

void paintBadges()
{
    int total = unreadTotal();
    char b[8];
    snprintf(b, sizeof(b), "%d", total > 99 ? 99 : total);
    for (int i = 0; i < chatBadgeN; i++) {
        if (!chatBadges[i])
            continue;
        if (total > 0) {
            lv_label_set_text(chatBadges[i], b);
            lv_obj_remove_flag(chatBadges[i], LV_OBJ_FLAG_HIDDEN);
        } else
            lv_obj_add_flag(chatBadges[i], LV_OBJ_FLAG_HIDDEN);
    }
}

void paintHomeNotice()
{
    if (!homeNotice)
        return;
    if (unreadTotal() == 0) {
        lv_label_set_text(homeNotice, "");
        homeNoticeValid = false;
        return;
    }
    // Most recent unread conversation; if it has since been read,
    // fall back to the first conversation still holding unread.
    char name[40], txt[84];
    int n = 0;
    bool dm = false;
    uint32_t peer = 0;
    uint8_t ch = 0;
    if (unreadRecentDm && dmUnreadN(unreadRecentPeer) > 0) {
        dm = true;
        peer = unreadRecentPeer;
        n = dmUnreadN(peer);
    } else if (!unreadRecentDm && unreadCh[unreadRecentCh] > 0) {
        ch = unreadRecentCh;
        n = unreadCh[ch];
    } else {
        for (int i = 0; i < 8 && n == 0; i++)
            if (unreadCh[i]) {
                ch = (uint8_t)i;
                n = unreadCh[i];
            }
        for (int i = 0; i < 8 && n == 0; i++)
            if (unreadDm[i].n) {
                dm = true;
                peer = unreadDm[i].peer;
                n = unreadDm[i].n;
            }
    }
    if (dm)
        nodeName(peer, name, sizeof(name));
    else
        channelName(ch, name, sizeof(name));
    snprintf(txt, sizeof(txt), "%d new message%s \xe2\x80\x94 %.30s", n, n == 1 ? "" : "s", name);
    lv_label_set_text(homeNotice, txt);
    // 0.9.23 item 18: the notice is tappable — it deep-links into
    // exactly this conversation.
    homeNoticeValid = true;
    homeNoticeIsDm = dm;
    homeNoticePeer = peer;
    homeNoticeCh = ch;
}

void refreshUnreadSurfaces()
{
    paintBadges();
    paintHomeNotice();
}

void clearUnreadChat(uint8_t ch)
{
    if (ch < 8 && unreadCh[ch]) {
        unreadCh[ch] = 0;
        refreshUnreadSurfaces();
    }
}
void clearUnreadDm(uint32_t peer)
{
    for (auto &d : unreadDm)
        if (d.peer == peer && d.n) {
            d.n = 0;
            refreshUnreadSurfaces();
        }
}

void unreadTick()
{
    auto *m = mod();
    if (!m)
        return;
    static uint32_t lastFs = 0xFFFFFFFF, lastDc = 0xFFFFFFFF;
    uint32_t fs = feedSig(), dc = m->dmChangeCount();
    if (fs == lastFs && dc == lastDc)
        return;
    lastFs = fs;
    lastDc = dc;
    lv_obj_t *act = lv_scr_act();
    int viewCh = (sChat && act == sChat) ? (int)chatChannel() : -1;
    uint32_t viewPeer = (sDm && act == sDm) ? dmPeer : 0;
    uint32_t own = nodeDB ? nodeDB->getNodeNum() : 0;
    bool changed = false;
    for (uint8_t i = 0; i < m->feedCount(); i++) {
        const auto *e = m->feedEntry(i);
        if (!e || e->kind != OverlandModule::FEED_MSG || e->from == own)
            continue;
        if (seenBefore(e->from, e->packetId, e->time))
            continue;
        markSeen(e->from, e->packetId, e->time);
        if ((int)e->channel == viewCh)
            continue; // on screen now — read as it renders
        if (e->channel < 8 && unreadCh[e->channel] < 255) {
            unreadCh[e->channel]++;
            unreadRecentDm = false;
            unreadRecentCh = e->channel;
            changed = true;
        }
    }
    for (uint8_t i = 0; i < m->dmCount(); i++) {
        const auto *d = m->dmEntry(i);
        if (!d || d->own)
            continue;
        if (seenBefore(d->peer, d->packetId, d->time))
            continue;
        markSeen(d->peer, d->packetId, d->time);
        if (d->peer == viewPeer)
            continue;
        DmUnreadEnt *slot = nullptr, *freeSlot = nullptr;
        for (auto &u : unreadDm) {
            if (u.peer == d->peer)
                slot = &u;
            else if (!u.peer && !freeSlot)
                freeSlot = &u;
        }
        if (!slot && freeSlot) {
            freeSlot->peer = d->peer;
            freeSlot->n = 0;
            slot = freeSlot;
        }
        if (slot && slot->n < 255) {
            slot->n++;
            unreadRecentDm = true;
            unreadRecentPeer = d->peer;
            changed = true;
        }
    }
    if (changed) {
        refreshUnreadSurfaces();
        // Wake on New Text (0.9.21): raise the wake request — the
        // scan above is deduped, so this fires once per new text,
        // never on a re-render. The TFT poll performs the physical
        // wake if the display is asleep; if it is already awake the
        // poll just drops the request (the badges above cover it).
        if (wakeTextOn())
            wakePending = true;
    }
}

// ---------- chat ----------
void refreshChat()
{
    if (!chatBody)
        return;
    uint8_t ch = chatChannel();
    char nm[24];
    channelName(ch, nm, sizeof(nm));
    auto *m = mod();
    const char *cat = m ? m->roomCategory(ch) : "CONVOY";
    // Two-line header (0.9.6): line 1 = name + Category, line 2 = the
    // channel. The old one-line title wrapped its second line under the
    // action row (the "CH 1 cut off" field photo).
    char t[64];
    snprintf(t, sizeof(t), "%.24s [%s]", nm, cat);
    lv_label_set_text(chatTitle, t);
    if (chatChLabel) {
        snprintf(t, sizeof(t), "CH %u", ch);
        lv_label_set_text(chatChLabel, t);
        // Header layout (0.9.19): the channel label hugs the room name
        // on the same line; the name ellipsizes (DOTS) so the label and
        // the Options button at x=224 always stay on screen.
        lv_point_t sz;
        lv_text_get_size(&sz, t, &lv_font_montserrat_12, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        int maxName = 224 - 8 - 10 - (int)sz.x - 6;
        lv_text_get_size(&sz, lv_label_get_text(chatTitle), &lv_font_montserrat_14, 0, 0, LV_COORD_MAX,
                         LV_TEXT_FLAG_NONE);
        int w = (int)sz.x < maxName ? (int)sz.x : maxName;
        if (w < 40)
            w = 40;
        lv_obj_set_width(chatTitle, w);
        lv_obj_set_pos(chatChLabel, 10 + w + 6, 6);
    }
    if (ch != chatBullCh) { // bulletin mode belongs to one room only
        chatBullMode = false;
        chatBullCh = ch;
    }
    lv_textarea_set_placeholder_text(taChat, chatBullMode ? "Bulletin" : "Message");
    // Active-poll badge on the header Polls button while any poll is live
    // on this channel (spec: icon + count at the top of the room).
    if (chatPollsLabel) {
        uint8_t np = m ? m->activePollCount(ch) : 0;
        char pb[24];
        snprintf(pb, sizeof(pb), np ? "Polls (%u)" : "Polls", np);
        lv_label_set_text(chatPollsLabel, pb);
        lv_obj_set_style_text_color(chatPollsLabel, lv_color_hex(np ? cAccent() : cText()), LV_PART_MAIN);
    }
    // Room emphasis (0.9.5): the action row's order and lead follow the
    // room's Category — CONVOY leads with check-ins (driving), TRAIL with
    // crumbs (waypoints/nav), BASECAMP with bulletins. Emphasis only:
    // every action stays reachable in every room. Polls is NOT in this
    // row (0.9.6): the header Polls button is its single entry — the row
    // slot duplicated the same showPolls() call.
    {
        uint8_t acts[3];
        if (!strcmp(cat, "BASECAMP")) {
            acts[0] = ACT_BULL;
            acts[1] = ACT_CHECKIN;
            acts[2] = ACT_CRUMB;
        } else if (!strcmp(cat, "TRAIL")) {
            acts[0] = ACT_CRUMB;
            acts[1] = ACT_CHECKIN;
            acts[2] = ACT_SKY;
        } else { // CONVOY
            acts[0] = ACT_CHECKIN;
            acts[1] = ACT_CRUMB;
            acts[2] = ACT_SKY;
        }
        static const char *ACT_TXT[4] = {"Check-in", "Footprints", "Sky", "Bulletin"};
        for (int i = 0; i < 3; i++) {
            chatAct[i] = acts[i];
            if (!chatActBtn[i])
                continue;
            bool lead = i == 0;
            lv_label_set_text(chatActLabel[i], ACT_TXT[acts[i]]);
            // 0.9.28: "Footprints" measures ~78 px at montserrat_14 and
            // overflows the 72 px action button — that slot's label
            // runs at 12 (the other words fit at 14 and keep it).
            lv_obj_set_style_text_font(chatActLabel[i],
                                       acts[i] == ACT_CRUMB ? &lv_font_montserrat_12
                                                            : &lv_font_montserrat_14,
                                       LV_PART_MAIN);
            lv_obj_set_style_bg_color(chatActBtn[i], lv_color_hex(lead ? cAccent() : cPanel()),
                                      LV_PART_MAIN);
            lv_obj_set_style_text_color(chatActLabel[i],
                                        lv_color_hex(lead ? 0xff000000 : cText()), LV_PART_MAIN);
            if (acts[i] == ACT_CRUMB && !lead && m && m->isCrumbEnabled())
                lv_obj_set_style_text_color(chatActLabel[i], lv_color_hex(cGreen()), LV_PART_MAIN);
            if (acts[i] == ACT_BULL && chatBullMode) // armed: red label on the accent fill
                lv_obj_set_style_text_color(chatActLabel[i], lv_color_hex(cRed()), LV_PART_MAIN);
        }
        if (chatSendLabel)
            lv_label_set_text(chatSendLabel, chatBullMode ? "Post" : "Send");
    }
    lv_obj_clean(chatBody);
    uint32_t own = nodeDB ? nodeDB->getNodeNum() : 0;
    int y = 2;
    bool any = false;
    if (m) {
        for (uint8_t i = 0; i < m->feedCount(); i++) {
            const auto *e = m->feedEntry(i);
            if (!e || e->channel != ch)
                continue;
            any = true;
            if (e->kind == OverlandModule::FEED_POLL) {
                // In-thread footprint: ONE compact link-style line that
                // opens the poll; the poll itself lives on the Polls
                // screen and its results land back here as a plain MSG.
                lv_obj_t *b = lv_btn_create(chatBody);
                lv_obj_set_pos(b, 6, y);
                lv_obj_set_size(b, 296, 22);
                lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, LV_PART_MAIN);
                lv_obj_set_style_border_opa(b, LV_OPA_TRANSP, LV_PART_MAIN);
                lv_obj_set_style_shadow_width(b, 0, LV_PART_MAIN);
                lv_obj_set_style_pad_all(b, 0, LV_PART_MAIN);
                lv_obj_t *l = lv_label_create(b);
                char pl2[96];
                snprintf(pl2, sizeof(pl2), "> Poll: %.52s - tap to open", e->text);
                lv_label_set_text(l, pl2);
                lv_obj_set_style_text_font(l, &lv_font_montserrat_14, LV_PART_MAIN);
                lv_obj_set_style_text_color(l, lv_color_hex(cAccent()), LV_PART_MAIN);
                lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);
                lv_obj_add_event_cb(b, showPolls, LV_EVENT_CLICKED, nullptr);
                y += 26;
                continue;
            }
            char line[128], age[12], full[148];
            feedLine(e, line, sizeof(line));
            fmtAge(e->time, age, sizeof(age));
            // MSG rows drop the (age) suffix — the meta line below carries
            // the clock time now; other kinds keep it.
            if (e->kind == OverlandModule::FEED_MSG)
                snprintf(full, sizeof(full), "%s", line);
            else
                snprintf(full, sizeof(full), "%s  (%s)", line, age);
            lv_obj_t *l = mkLabel(chatBody, full, 6, y, 296, cDim(), &lv_font_montserrat_14);
            if (e->kind == OverlandModule::FEED_MSG)
                lv_obj_set_style_text_color(l, lv_color_hex(e->from == own ? cGreen() : cText()),
                                            LV_PART_MAIN);
            lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
            lv_obj_update_layout(l);
            y += lv_obj_get_height(l);
            if (e->kind == OverlandModule::FEED_MSG) {
                // Meta line (0.9.3): clock time + envelope facts. Received:
                // HH:MM, SNR/RSSI when the packet carried them, hops away
                // (0 renders "direct"). Own sends: time + delivery state.
                char clk[8], meta[96];
                fmtClock(e->time, clk, sizeof(clk));
                if (e->from == own) {
                    snprintf(meta, sizeof(meta), "%s - sent", clk);
                } else {
                    int n2 = snprintf(meta, sizeof(meta), "%s", clk);
                    if (e->snr != 0 || e->rssi != 0)
                        n2 += snprintf(meta + n2, sizeof(meta) - n2, " - SNR %.1f - RSSI %d", e->snr,
                                       (int)e->rssi);
                    if (e->hops > 0)
                        n2 += snprintf(meta + n2, sizeof(meta) - n2, " - %d hop%s", e->hops,
                                       e->hops == 1 ? "" : "s");
                    else if (e->hops == 0)
                        n2 += snprintf(meta + n2, sizeof(meta) - n2, " - direct");
                }
                mkLabel(chatBody, meta, 6, y, 296, cDim(), &lv_font_montserrat_12);
                y += 17;
            }
            if (e->kind == OverlandModule::FEED_OK) {
                // Check-in stamp (0.9.28): the check-in's time + the
                // sender's filed position at receipt, under the
                // check-in line — mirroring app 0.9.66 / console
                // 0.9.110. Session-scoped like the feed itself.
                char stamp[96];
                auto *mm = mod();
                if (mm && mm->feedStamp(*e, stamp, sizeof(stamp))) {
                    lv_obj_t *sl = mkLabel(chatBody, stamp, 6, y, 296, cDim(), &lv_font_montserrat_12);
                    lv_label_set_long_mode(sl, LV_LABEL_LONG_MODE_CLIP);
                    y += 16;
                }
            }
            y += 4;
        }
    }
    if (!any)
        mkLabel(chatBody, "No messages yet on this room.", 10, 8, 300, cDim(), &lv_font_montserrat_14);
    lv_obj_update_layout(chatBody);
    lv_obj_scroll_to_y(chatBody, LV_COORD_MAX, LV_ANIM_OFF);
}

void onRoomAction(lv_event_t *e)
{
    uint8_t slot = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    if (slot > 2)
        return;
    switch (chatAct[slot]) {
    case ACT_CHECKIN:
        onCheckin(nullptr);
        break;
    case ACT_CRUMB:
        onCrumb(nullptr);
        refreshChat();
        break;
    case ACT_SKY:
        showAlmanac(nullptr);
        break;
    case ACT_BULL: // arm/disarm: the composer + Send become the bulletin post
        chatBullMode = !chatBullMode;
        refreshChat();
        break;
    }
    chatOptsOpen = false; // choosing an action collapses the row (0.9.19)
    applyChatOpts();
}

// Options collapse (0.9.19): the action row shows only while Options
// is open; collapsed, the message list takes the reclaimed rows.
// 0.9.23 item 2: a second Options row (Switch Room / Share Room)
// joins the first; the message list shrinks further while open.
void applyChatOpts()
{
    for (int i = 0; i < 3; i++)
        if (chatActBtn[i]) {
            if (chatOptsOpen)
                lv_obj_remove_flag(chatActBtn[i], LV_OBJ_FLAG_HIDDEN);
            else
                lv_obj_add_flag(chatActBtn[i], LV_OBJ_FLAG_HIDDEN);
        }
    if (chatPollsBtn) {
        if (chatOptsOpen)
            lv_obj_remove_flag(chatPollsBtn, LV_OBJ_FLAG_HIDDEN);
        else
            lv_obj_add_flag(chatPollsBtn, LV_OBJ_FLAG_HIDDEN);
    }
    for (auto *b : {chatSwitchBtn, chatShareBtn})
        if (b) {
            if (chatOptsOpen)
                lv_obj_remove_flag(b, LV_OBJ_FLAG_HIDDEN);
            else
                lv_obj_add_flag(b, LV_OBJ_FLAG_HIDDEN);
        }
    if (chatBody) {
        lv_obj_set_pos(chatBody, 0, chatOptsOpen ? 90 : 36);
        lv_obj_set_size(chatBody, 320, chatOptsOpen ? 70 : 124);
    }
}

void onChatSwitchRoom(lv_event_t *)
{
    chatOptsOpen = false;
    applyChatOpts();
    showChatList(); // pick another conversation; the list is the switcher
}

void onChatShareRoom(lv_event_t *)
{
    chatOptsOpen = false;
    applyChatOpts();
    auto *m = mod();
    static char invite[256];
    if (!m || !m->inviteForChannel(chatChannel(), invite, sizeof(invite)))
        return;
    if (!sRoomInvite)
        buildRoomInvite();
    lv_obj_set_style_bg_color(sRoomInvite, lv_color_hex(cBg()), LV_PART_MAIN);
    if (roomInviteTitle)
        lv_label_set_text(roomInviteTitle, "SHARE ROOM");
    char nm[24];
    channelName(chatChannel(), nm, sizeof(nm));
    char info[80];
    snprintf(info, sizeof(info), "%.24s  ·  Slot %u  ·  %s", nm, chatChannel(), m->roomCategory(chatChannel()));
    lv_label_set_text(roomInfoLabel, info);
    lv_label_set_text(roomInviteLabel, invite);
    lv_screen_load_anim(sRoomInvite, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

void onChatOptions(lv_event_t *)
{
    chatOptsOpen = !chatOptsOpen;
    applyChatOpts();
}

void onChatPolls(lv_event_t *e)
{
    chatOptsOpen = false;
    applyChatOpts();
    showPolls(e);
}

void onChatSend(lv_event_t *)
{
    auto *m = mod();
    if (!m || !taChat)
        return;
    // DIAG915 (0.9.15): bracket the send call. 0.9.17: this is now an
    // outbox enqueue — the radio commit itself runs on the module
    // thread (drainOutbox), so ok means "accepted", and the DIAG915
    // sendChat/sendOvl brackets fire from the drain when it commits.
    LOG_INFO("DIAG915 uiSend> bull=%d ch=%u", chatBullMode ? 1 : 0, chatChannel());
    bool ok = chatBullMode ? m->queueBulletin(lv_textarea_get_text(taChat), chatChannel())
                           : m->queueChatMessage(lv_textarea_get_text(taChat), chatChannel());
    LOG_INFO("DIAG915 uiSend< ok=%d", ok ? 1 : 0);
    if (ok) {
        lv_textarea_set_text(taChat, "");
        chatBullMode = false;
        refreshChat();
        lastFeedSig = feedSig();
    }
}

void buildChat()
{
    sChat = lv_obj_create(NULL);
    styleScreen(sChat);
    // One-line header (0.9.19): room name, channel label hugging it on
    // the same line (positioned by refreshChat), Options far right.
    chatTitle = mkLabel(sChat, "", 10, 4, 120, cAccent(), &lv_font_montserrat_14);
    lv_label_set_long_mode(chatTitle, LV_LABEL_LONG_MODE_DOTS);
    chatChLabel = mkLabel(sChat, "", 140, 6, 60, cDim(), &lv_font_montserrat_12);
    chatOptsBtn = mkButton(sChat, "Options", 224, 4, 86, 28, onChatOptions, nullptr, cPanel(), cText());
    // Action row (0.9.5; behind Options since 0.9.19): three Category
    // slots + Polls — labels/order/lead set per room Category by
    // refreshChat. Shown only while Options is open (applyChatOpts).
    for (int i = 0; i < 3; i++) {
        chatActBtn[i] = mkButton(sChat, "", 10 + i * 76, 36, 72, 24, onRoomAction,
                                 (void *)(uintptr_t)i, cPanel(), cText());
        chatActLabel[i] = lv_obj_get_child(chatActBtn[i], 0);
        lv_obj_set_style_text_font(chatActLabel[i], &lv_font_montserrat_14, LV_PART_MAIN);
    }
    chatPollsBtn = mkButton(sChat, "Polls", 238, 36, 72, 24, onChatPolls, nullptr, cPanel(), cText());
    chatPollsLabel = lv_obj_get_child(chatPollsBtn, 0);
    lv_obj_set_style_text_font(chatPollsLabel, &lv_font_montserrat_14, LV_PART_MAIN);
    // Options row 2 (0.9.23 item 2): Switch Room + Share Room — the
    // two room-level actions every room chat needs, previously
    // unreachable from inside a room.
    chatSwitchBtn = mkButton(sChat, "Switch Room", 10, 62, 148, 24, onChatSwitchRoom, nullptr, cPanel(), cText());
    chatShareBtn = mkButton(sChat, "Share Room", 162, 62, 148, 24, onChatShareRoom, nullptr, cPanel(), cText());
    chatBody = lv_obj_create(sChat);
    lv_obj_set_pos(chatBody, 0, 36);
    lv_obj_set_size(chatBody, 320, 124);
    lv_obj_set_style_bg_opa(chatBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_opa(chatBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(chatBody, 0, LV_PART_MAIN);
    taChat = lv_textarea_create(sChat);
    kbAttach(taChat);
    lv_obj_set_pos(taChat, 10, 164);
    lv_obj_set_size(taChat, 218, 32);
    lv_textarea_set_one_line(taChat, true);
    lv_textarea_set_max_length(taChat, 120);
    lv_obj_t *bSend = mkButton(sChat, "Send", 236, 164, 74, 32, onChatSend, nullptr, cAccent(), 0xff000000);
    chatSendLabel = lv_obj_get_child(bSend, 0);
    lv_obj_t *tabs[TAB_COUNT];
    buildTabBar(sChat, TAB_CHAT, tabs);
    applyChatOpts(); // starts collapsed
    lv_obj_t *navObjs[] = {taChat,        bSend,        chatOptsBtn,   chatActBtn[0],  chatActBtn[1],
                           chatActBtn[2], chatPollsBtn, chatSwitchBtn, chatShareBtn,   tabs[0],
                           tabs[1],       tabs[2],      tabs[3],       tabs[4],        tabs[5],
                           tabs[6]};
    navRegister(sChat, navObjs, 16, taChat);
}

void showChat()
{
    if (!sChat)
        buildChat();
    lv_obj_set_style_bg_color(sChat, lv_color_hex(cBg()), LV_PART_MAIN);
    chatOptsOpen = false; // entering a chat starts collapsed (0.9.19)
    applyChatOpts();
    clearUnreadChat(chatChannel()); // opening the conversation reads it
    refreshChat();
    lastFeedSig = feedSig();
    lv_screen_load_anim(sChat, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ---------- SOS ----------
void refreshSos()
{
    if (!sSos)
        return;
    auto *m = mod();
    bool active = m && m->isSosActive();
    lv_label_set_text(sosState, active ? "SOS ACTIVE - beaconing every 60s" : "SOS is off");
    lv_obj_set_style_text_color(sosState, lv_color_hex(active ? cRed() : cDim()), LV_PART_MAIN);
    lv_label_set_text(sosArmLabel, active ? "CANCEL SOS" : "ARM SOS");
    lv_obj_set_style_bg_color(sosArmBtn, lv_color_hex(active ? cPanel() : cRed()), LV_PART_MAIN);
    lv_obj_set_style_text_color(sosArmLabel, lv_color_hex(active ? cRed() : 0xffffffff), LV_PART_MAIN);
    char buf[128];
    uint32_t from = m ? m->getLastSosFrom() : 0;
    if (from) {
        char who[44];
        nodeName(from, who, sizeof(who));
        snprintf(buf, sizeof(buf), "Heard SOS from %s (!%08x)", who, from);
    } else
        snprintf(buf, sizeof(buf), "No SOS heard.");
    lv_label_set_text(sosHeard, buf);
    if (localPosition.latitude_i || localPosition.longitude_i)
        snprintf(buf, sizeof(buf), "Position: %.6f, %.6f", localPosition.latitude_i / 1e7,
                 localPosition.longitude_i / 1e7);
    else
        snprintf(buf, sizeof(buf), "Position: No GPS fix");
    lv_label_set_text(sosPos, buf);
    // The stored medical note is the device owner's own — printing it here
    // is the owner reading their own screen.
    char med[88];
    if (m && profPair(m->storedProfileBody(), "m", med, sizeof(med)))
        snprintf(buf, sizeof(buf), "Medical: %.80s", med);
    else
        snprintf(buf, sizeof(buf), "Medical: none stored on radio");
    lv_label_set_text(sosMed, buf);
}

void buildSos()
{
    sSos = lv_obj_create(NULL);
    styleScreen(sSos);
    mkLabel(sSos, "SOS", 10, 4, 200, cRed(), &lv_font_montserrat_28);
    sosState = mkLabel(sSos, "", 10, 42, 300, cDim(), &lv_font_montserrat_14);
    sosHeard = mkLabel(sSos, "", 10, 66, 300, cText());
    sosPos = mkLabel(sSos, "", 10, 88, 300, cText());
    sosMed = mkLabel(sSos, "", 10, 110, 300, cDim());
    lv_label_set_long_mode(sosMed, LV_LABEL_LONG_MODE_WRAP);
    sosArmBtn = lv_btn_create(sSos);
    lv_obj_set_pos(sosArmBtn, 10, 152);
    lv_obj_set_size(sosArmBtn, 300, 44);
    lv_obj_set_style_radius(sosArmBtn, 10, LV_PART_MAIN);
    sosArmLabel = lv_label_create(sosArmBtn);
    lv_obj_center(sosArmLabel);
    lv_obj_set_style_text_font(sosArmLabel, &lv_font_montserrat_28, LV_PART_MAIN);
    lv_obj_add_event_cb(sosArmBtn, onSos, LV_EVENT_CLICKED, nullptr);
    lv_obj_t *tabs[TAB_COUNT];
    buildTabBar(sSos, TAB_SOS, tabs);
    lv_obj_t *navObjs[] = {sosArmBtn, tabs[0], tabs[1], tabs[2], tabs[3], tabs[4], tabs[5], tabs[6]};
    navRegister(sSos, navObjs, 8, sosArmBtn);
}

void showSos()
{
    if (!sSos)
        buildSos();
    lv_obj_set_style_bg_color(sSos, lv_color_hex(cBg()), LV_PART_MAIN);
    refreshSos();
    lv_screen_load_anim(sSos, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ---------- profile ----------
// Node Type label maps — taxonomy parity with the console (0.9.17-0.9.24)
// and docs/PROTOCOL.md, incl. the L (Leisure) category and AIR vehicles
// the pickers gained on 2026-10-22.
const char *nodeKindLabel(const char *k)
{
    if (!k || !k[0])
        return "Person";
    if (!strcmp(k, "RIG"))
        return "Vehicle";
    if (!strcmp(k, "OUT"))
        return "Outpost";
    if (!strcmp(k, "BASE"))
        return "Basecamp";
    if (!strcmp(k, "RPT"))
        return "Repeater";
    if (!strcmp(k, "STA"))
        return "Station";
    if (!strcmp(k, "TRK"))
        return "Tracker";
    return k;
}

const char *vehicleTypeLabel(const char *vt)
{
    struct { const char *code, *label; } T[] = {
        {"CAR", "Car"},   {"OFF", "Offroader"}, {"OVL", "Overlander"}, {"CAM", "Camper / RV"},
        {"VAN", "Van"},   {"MOTO", "Motorcycle"}, {"UTV", "UTV / Side-by-Side"}, {"TRL", "Trailer"},
        {"REC", "Recovery Vehicle"}, {"MED", "Medical Vehicle"}, {"BOAT", "Boat"},   {"AIR", "Aircraft"},
    };
    for (auto &r : T)
        if (!strcmp(vt, r.code))
            return r.label;
    return vt;
}

const char *trackerTypeLabel(const char *tt)
{
    if (!strcmp(tt, "P"))
        return "Person";
    if (!strcmp(tt, "A"))
        return "Animal";
    if (!strcmp(tt, "V"))
        return "Vehicle";
    if (!strcmp(tt, "O"))
        return "Object";
    return tt;
}

const char *categoryLabel(const char *a)
{
    struct { const char *code, *label; } T[] = {
        {"O", "Offroader / Overlander"}, {"C", "Camper / RVer"}, {"E", "Explorer / Traveler"}, {"H", "Hiker"},
        {"U", "Hunting / Fishing"},      {"A", "Hunting / Fishing"}, // A = legacy read alias of U (merged)
        {"R", "First Responder"},        {"L", "Leisure"},
    };
    for (auto &r : T)
        if (!strcmp(a, r.code))
            return r.label;
    return a;
}

// Audience wire codes render as words, never raw codes (console parity).
const char *audienceLabel(const char *code)
{
    if (!code || !code[0])
        return "—";
    if (!strcmp(code, "PUBLIC"))
        return "Public";
    if (!strcmp(code, "FRIENDS"))
        return "Friends";
    if (!strcmp(code, "FRIENDS_ROOMS"))
        return "Friends & Private Rooms";
    if (!strcmp(code, "FRIENDS_PICK"))
        return "Specific Friends Only";
    if (!strcmp(code, "ROOM"))
        return "Room";
    if (!strcmp(code, "ROOMS_PICK"))
        return "Specific Private Rooms Only";
    if (!strcmp(code, "ASK"))
        return "Ask";
    if (!strcmp(code, "OFF"))
        return "Off";
    return code;
}

// ----- profile fields: one model drives the row list AND the editor -----
enum : uint8_t {
    PF_HANDLE, PF_KIND, PF_CATEGORY, PF_VTYPE, PF_TTYPE, PF_PERM, PF_PARTY,
    PF_VMAKE, PF_VMODEL, PF_VCOLOR, PF_MODS, PF_GEAR, PF_ASSIST, PF_RIGTYPE,
    PF_SITENAME, PF_NIGHTS, PF_TRAILHEAD, PF_ROUTE, PF_RETURN, PF_POWER,
    PF_ANTENNA, PF_SERVICE, PF_RIGLINK, PF_OPS, PF_MEDICAL, PF_AUD, PF_MEDAUD,
    PF_FRPICK, PF_RMPICK, PF_COUNT
};
struct ProfFieldDef {
    const char *key;
    const char *label;
    uint8_t maxLen;
    const char *hint;
};
static const ProfFieldDef PROF_DEFS[PF_COUNT] = {
    {"h", "Handle", 20, "Your call sign or name, e.g. Alex Rivers."},
    {"k", "Node Type", 0, ""},
    {"a", "Category", 0, ""},
    {"vt", "Vehicle Type", 0, ""},
    {"tt", "Tracker Type", 0, ""},
    {"tp", "Permanence", 0, ""},
    {"p", "Party", 24, "Who is with you, e.g. 2 adults, 1 dog."},
    {"vm", "Vehicle Make", 16, ""},
    {"vmo", "Vehicle Model", 16, ""},
    {"vc", "Vehicle Color", 12, ""},
    {"mo", LV_SYMBOL_SETTINGS " Mods", 40, "e.g. 33-inch tires, 2 in lift."},
    {"g", "Gear", 8, "Letters: w = winch, s = straps, j = jack, e.g. wsj."},
    {"ca", "Can Assist", 0, ""},
    {"rt", "Rig Type", 16, "e.g. Roof tent, Trailer, Camper shell."},
    {"sn", "Site Name", 20, ""},
    {"ns", "Nights", 4, "e.g. 3."},
    {"th", "Trailhead", 24, ""},
    {"pr", "Planned Route", 40, ""},
    {"er", "Expected Return", 16, "e.g. 6 pm."},
    {"pw", "Power Source", 16, "e.g. Solar, Shore, Generator."},
    {"ah", "Antenna Height", 8, "e.g. 25 ft."},
    {"sv", "Services", 16, ""},
    {"rig", "Rig Link", 8, "Node ID of your rig, 8 hex digits, e.g. 1a2b3c4d."},
    {"op", "Operators", 35,
     "Node IDs of this rig's operators, 8 hex digits each, comma-separated. A person's rig link only shows as "
     "confirmed when this rig names them here."},
    {"m", "Medical", 80, "Allergies, conditions, medications. Shared only per the medical audience."},
    {"", "Audience", 0, ""},
    {"", "Medical Audience", 0, ""},
    {"", "Friends Pick List", 179,
     "Node numbers (8 hex), comma-separated. Only these friends get the profile when the audience is "
     "Specific Friends Only."},
    {"", "Rooms Pick List", 23,
     "Channel indexes, comma-separated, e.g. 0,2. Only these private rooms get the profile when the "
     "audience is Specific Private Rooms Only."},
};

bool profIsEnumField(uint8_t field)
{
    return field == PF_KIND || field == PF_CATEGORY || field == PF_VTYPE || field == PF_TTYPE ||
           field == PF_PERM || field == PF_ASSIST || field == PF_AUD || field == PF_MEDAUD;
}

// Set (or, with an empty value, remove) one k=v pair in a ';'-joined body.
void profSetKey(char *body, size_t cap, const char *key, const char *val)
{
    char tmp[336];
    tmp[0] = 0;
    size_t o = 0;
    bool done = false;
    size_t kl = strlen(key);
    for (const char *p = body; *p;) {
        const char *semi = strchr(p, ';');
        size_t plen = semi ? (size_t)(semi - p) : strlen(p);
        const char *eq = (const char *)memchr(p, '=', plen);
        size_t kln = eq ? (size_t)(eq - p) : plen;
        if (kln == kl && strncmp(p, key, kl) == 0) {
            done = true;
            if (val && *val)
                o += snprintf(tmp + o, sizeof(tmp) - o, "%s%s=%s", o ? ";" : "", key, val);
        } else {
            o += snprintf(tmp + o, sizeof(tmp) - o, "%s%.*s", o ? ";" : "", (int)plen, p);
        }
        if (!semi)
            break;
        p = semi + 1;
    }
    if (!done && val && *val)
        snprintf(tmp + o, sizeof(tmp) - o, "%s%s=%s", o ? ";" : "", key, val);
    strlcpy(body, tmp, cap);
}

// Wire hygiene for edited values: no ';', '=' or ',' (PROTOCOL sanitization).
void profSanitize(char *v)
{
    char *d = v;
    for (char *s = v; *s; s++) {
        char c = *s;
        if (c == ';' || c == '=' || c == ',' || c == '\n' || c == '\r')
            continue;
        *d++ = c;
    }
    *d = 0;
    while (d > v && d[-1] == ' ')
        *--d = 0;
}

// Which keys survive a Node Type change: senders omit kind-foreign keys,
// so the editor drops them instead of leaving a stale mix on the wire.
bool profKeyKeptForKind(const char *kind, const char *key)
{
    if (!strcmp(key, "h") || !strcmp(key, "p") || !strcmp(key, "v") || !strcmp(key, "for") ||
        !strcmp(key, "k"))
        return true;
    if (!kind[0]) // Person
        return !strcmp(key, "a") || !strcmp(key, "vm") || !strcmp(key, "vmo") || !strcmp(key, "vc") ||
               !strcmp(key, "mo") || !strcmp(key, "g") || !strcmp(key, "ca") || !strcmp(key, "rt") ||
               !strcmp(key, "sn") || !strcmp(key, "ns") || !strcmp(key, "th") || !strcmp(key, "pr") ||
               !strcmp(key, "er") || !strcmp(key, "m") || !strcmp(key, "rig");
    if (!strcmp(kind, "RIG"))
        return !strcmp(key, "vt") || !strcmp(key, "vm") || !strcmp(key, "vmo") || !strcmp(key, "vc") ||
               !strcmp(key, "mo") || !strcmp(key, "op");
    if (!strcmp(kind, "TRK"))
        return !strcmp(key, "tt");
    return !strcmp(key, "tp") || !strcmp(key, "pw") || !strcmp(key, "ah") || !strcmp(key, "sv");
}

void profFilterBody(char *body, size_t cap, bool (*keep)(const char *, const char *), const char *ctx)
{
    char tmp[336];
    tmp[0] = 0;
    size_t o = 0;
    for (const char *p = body; *p;) {
        const char *semi = strchr(p, ';');
        size_t plen = semi ? (size_t)(semi - p) : strlen(p);
        const char *eq = (const char *)memchr(p, '=', plen);
        size_t kln = eq ? (size_t)(eq - p) : plen;
        char kb[8];
        if (kln >= sizeof(kb))
            kln = sizeof(kb) - 1;
        memcpy(kb, p, kln);
        kb[kln] = 0;
        if (keep(ctx, kb))
            o += snprintf(tmp + o, sizeof(tmp) - o, "%s%.*s", o ? ";" : "", (int)plen, p);
        if (!semi)
            break;
        p = semi + 1;
    }
    strlcpy(body, tmp, cap);
}

// Person detail keys belong to one Category each; a category change
// drops the other categories' detail keys.
bool profDetailKeptForCat(const char *cat, const char *key)
{
    bool detail = !strcmp(key, "vm") || !strcmp(key, "vmo") || !strcmp(key, "vc") || !strcmp(key, "mo") ||
                  !strcmp(key, "g") || !strcmp(key, "ca") || !strcmp(key, "rt") || !strcmp(key, "sn") ||
                  !strcmp(key, "ns") || !strcmp(key, "th") || !strcmp(key, "pr") || !strcmp(key, "er");
    if (!detail)
        return true;
    if (!strcmp(cat, "O"))
        return !strcmp(key, "vm") || !strcmp(key, "vmo") || !strcmp(key, "vc") || !strcmp(key, "mo") ||
               !strcmp(key, "g") || !strcmp(key, "ca");
    if (!strcmp(cat, "C"))
        return !strcmp(key, "rt") || !strcmp(key, "sn") || !strcmp(key, "ns");
    if (!strcmp(cat, "H"))
        return !strcmp(key, "th") || !strcmp(key, "pr") || !strcmp(key, "er");
    return false;
}

void openProfText(uint8_t field);
void openProfPick(uint8_t field);
void showProfile();

void onProfRow(lv_event_t *e)
{
    uint8_t field = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    if (profIsEnumField(field))
        openProfPick(field);
    else
        openProfText(field);
}

// One tappable field row: standard text color, montserrat_12, DOTS —
// labels take the menu text color; accent is titles/lead only, dim is
// help only (owner's label discipline).
void profBtnRow(int y, uint8_t field, const char *text)
{
    lv_obj_t *b = lv_btn_create(profileBody);
    lv_obj_set_pos(b, 10, y);
    lv_obj_set_size(b, 300, 26);
    lv_obj_set_style_bg_color(b, lv_color_hex(cPanel()), LV_PART_MAIN);
    lv_obj_set_style_radius(b, 6, LV_PART_MAIN);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_set_width(l, 284);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_set_style_text_color(l, lv_color_hex(cText()), LV_PART_MAIN);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, 8, 0);
    lv_obj_add_event_cb(b, onProfRow, LV_EVENT_CLICKED, (void *)(uintptr_t)field);
}

void profInfoRow(int y, const char *text)
{
    lv_obj_t *l = mkLabel(profileBody, text, 10, y + 3, 300, cDim(), &lv_font_montserrat_12);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
}

// Rebuilt profile screen (0.9.6): discrete rows in a scrollable body —
// every stored key decodes to a human row, every row opens the editor.
// Node Type comes BEFORE Category (console order).
void refreshProfile()
{
    if (!profileBody)
        return;
    lv_obj_clean(profileBody);
    lv_obj_scroll_to_y(profileBody, 0, LV_ANIM_OFF);
    auto *m = mod();
    bool stored = m && m->hasStoredProfile();
    char sb[400] = "";
    if (stored)
        snprintf(sb, sizeof(sb), "%s", m->storedProfileBody());
    char k[8] = "", ar[4] = "", vt[8] = "", tt[4] = "", tp[4] = "", v[96];
    profPair(sb, "k", k, sizeof(k));
    profPair(sb, "a", ar, sizeof(ar));
    profPair(sb, "vt", vt, sizeof(vt));
    profPair(sb, "tt", tt, sizeof(tt));
    profPair(sb, "tp", tp, sizeof(tp));
    bool person = k[0] == 0, vehicle = !strcmp(k, "RIG"), tracker = !strcmp(k, "TRK");
    bool station = !strcmp(k, "OUT") || !strcmp(k, "BASE") || !strcmp(k, "RPT") || !strcmp(k, "STA");
    int y = 2;
    char row[180];
    auto textRow = [&](uint8_t field) {
        profPair(sb, PROF_DEFS[field].key, v, sizeof(v));
        snprintf(row, sizeof(row), "%s: %s", PROF_DEFS[field].label, v[0] ? v : "—");
        profBtnRow(y, field, row);
        y += 30;
    };
    if (!stored) {
        profInfoRow(y, "No profile stored on this radio yet.");
        y += 20;
    }
    textRow(PF_HANDLE);
    {
        int o = snprintf(row, sizeof(row), "Node Type: %s", nodeKindLabel(k));
        if (vehicle && vt[0])
            o += snprintf(row + o, sizeof(row) - o, " - %s", vehicleTypeLabel(vt));
        if (station && (tp[0] == 'T' || tp[0] == 'P'))
            o += snprintf(row + o, sizeof(row) - o, " - %s", tp[0] == 'T' ? "Temporary" : "Permanent");
        if (tracker && tt[0])
            o += snprintf(row + o, sizeof(row) - o, " - %s", trackerTypeLabel(tt));
        profBtnRow(y, PF_KIND, row);
        y += 30;
    }
    if (person) {
        snprintf(row, sizeof(row), "Category: %s", ar[0] ? categoryLabel(ar) : "—");
        profBtnRow(y, PF_CATEGORY, row);
        y += 30;
    }
    if (vehicle) {
        snprintf(row, sizeof(row), "Vehicle Type: %s", vt[0] ? vehicleTypeLabel(vt) : "—");
        profBtnRow(y, PF_VTYPE, row);
        y += 30;
    }
    if (tracker) {
        snprintf(row, sizeof(row), "Tracker Type: %s", tt[0] ? trackerTypeLabel(tt) : "—");
        profBtnRow(y, PF_TTYPE, row);
        y += 30;
    }
    if (station) {
        snprintf(row, sizeof(row), "Permanence: %s",
                 tp[0] == 'T' ? "Temporary" : tp[0] == 'P' ? "Permanent" : "—");
        profBtnRow(y, PF_PERM, row);
        y += 30;
    }
    textRow(PF_PARTY);
    if (vehicle || (person && ar[0] == 'O')) {
        char vm[32] = "", vmo[32] = "", vc[20] = "";
        profPair(sb, "vm", vm, sizeof(vm));
        profPair(sb, "vmo", vmo, sizeof(vmo));
        profPair(sb, "vc", vc, sizeof(vc));
        // 0.9.31: the decoded "Vehicle: <make> <model> · <color>"
        // summary line that used to render here is gone — it repeated
        // the three editable rows directly below it on the same screen
        // (field report, 2026-11-18). The vehicle info shows once, as
        // the editable fields.
        textRow(PF_VMAKE);
        textRow(PF_VMODEL);
        textRow(PF_VCOLOR);
        textRow(PF_MODS);
    }
    if (vehicle) {
        // Operators (0.9.27): the rig side of rig-link mutual
        // confirmation — only a Vehicle profile carries op=.
        textRow(PF_OPS);
    }
    if (person && ar[0] == 'O') {
        // Gear flags decode to words for display; the editor edits letters.
        profPair(sb, "g", v, sizeof(v));
        char gd[64] = "";
        if (strchr(v, 'w'))
            snprintf(gd + strlen(gd), sizeof(gd) - strlen(gd), "%sWinch", gd[0] ? " · " : "");
        if (strchr(v, 's'))
            snprintf(gd + strlen(gd), sizeof(gd) - strlen(gd), "%sStraps", gd[0] ? " · " : "");
        if (strchr(v, 'j'))
            snprintf(gd + strlen(gd), sizeof(gd) - strlen(gd), "%sJack", gd[0] ? " · " : "");
        snprintf(row, sizeof(row), "Gear: %s", gd[0] ? gd : (v[0] ? v : "—"));
        profBtnRow(y, PF_GEAR, row);
        y += 30;
        profPair(sb, "ca", v, sizeof(v));
        snprintf(row, sizeof(row), "Can Assist: %s", v[0] ? "On" : "Off");
        profBtnRow(y, PF_ASSIST, row);
        y += 30;
    }
    if (person && ar[0] == 'C') {
        textRow(PF_RIGTYPE);
        textRow(PF_SITENAME);
        textRow(PF_NIGHTS);
    }
    if (person && ar[0] == 'H') {
        textRow(PF_TRAILHEAD);
        textRow(PF_ROUTE);
        textRow(PF_RETURN);
    }
    if (station) {
        textRow(PF_POWER);
        textRow(PF_ANTENNA);
        textRow(PF_SERVICE);
    }
    if (person) {
        textRow(PF_RIGLINK);
        textRow(PF_MEDICAL);
    }
    snprintf(row, sizeof(row), "Audience: %s", audienceLabel(m ? m->profileAudience() : ""));
    profBtnRow(y, PF_AUD, row);
    y += 30;
    snprintf(row, sizeof(row), "Medical Audience: %s", audienceLabel(m ? m->medicalAudience() : ""));
    profBtnRow(y, PF_MEDAUD, row);
    y += 30;
    {
        // Pick-list editors (0.9.31): shown when either audience is a
        // PICK tier — the lists themselves live in PROFCFG fr=/rm=
        // (module pick sets), not in the profile body.
        const char *audNow = m ? m->profileAudience() : "";
        const char *medNow = m ? m->medicalAudience() : "";
        if (!strcmp(audNow, "FRIENDS_PICK") || !strcmp(medNow, "FRIENDS_PICK")) {
            char csv[192] = "";
            if (m)
                m->profFrCsv(csv, sizeof(csv));
            if (strlen(csv) > 60) {
                int cnt = 1;
                for (const char *q = csv; *q; q++)
                    if (*q == ',')
                        cnt++;
                snprintf(row, sizeof(row), "Friends Pick List: %d nodes", cnt);
            } else
                snprintf(row, sizeof(row), "Friends Pick List: %s", csv[0] ? csv : "—");
            profBtnRow(y, PF_FRPICK, row);
            y += 30;
        }
        if (!strcmp(audNow, "ROOMS_PICK") || !strcmp(medNow, "ROOMS_PICK")) {
            char csv[40] = "";
            if (m)
                m->profRmCsv(csv, sizeof(csv));
            snprintf(row, sizeof(row), "Rooms Pick List: %s", csv[0] ? csv : "—");
            profBtnRow(y, PF_RMPICK, row);
            y += 30;
        }
    }
    snprintf(row, sizeof(row), "Hosted Profiles: %u", m ? m->hostedProfileCount() : 0);
    profInfoRow(y, row);
    y += 20;
    uint32_t reqs = m ? m->getProfRequestCount() : 0;
    uint32_t lastReq = m ? m->getLastProfRequestFrom() : 0;
    if (lastReq)
        snprintf(row, sizeof(row), "Profile Requests: %lu (last !%08x)", (unsigned long)reqs, lastReq);
    else
        snprintf(row, sizeof(row), "Profile Requests: %lu", (unsigned long)reqs);
    profInfoRow(y, row);
}

bool profJustSaved = false; // set by the editor; showProfile surfaces it once

void buildProfile()
{
    sProfile = lv_obj_create(NULL);
    styleScreen(sProfile);
    // One-line title + dim subtitle (0.9.6 rebuild): the old two-line
    // title wrapped into the body and the blob overran the footer.
    mkLabel(sProfile, "OPERATOR PROFILE", 10, 6, 206, cAccent(), &lv_font_montserrat_16);
    profSavedLabel = mkLabel(sProfile, "", 224, 8, 86, cGreen(), &lv_font_montserrat_12);
    lv_obj_set_style_text_align(profSavedLabel, LV_TEXT_ALIGN_RIGHT, LV_PART_MAIN);
    mkLabel(sProfile, "On this radio", 10, 26, 300, cDim(), &lv_font_montserrat_12);
    // The Node Type definition lives under the title as dim help text.
    lv_obj_t *def = mkLabel(sProfile, "Node Type represents who or what this node is used for.", 10, 41,
                            300, cDim(), &lv_font_montserrat_12);
    lv_label_set_long_mode(def, LV_LABEL_LONG_MODE_WRAP);
    profileBody = lv_obj_create(sProfile);
    lv_obj_set_pos(profileBody, 0, 76);
    lv_obj_set_size(profileBody, 320, 108);
    lv_obj_set_style_bg_opa(profileBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_opa(profileBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(profileBody, 0, LV_PART_MAIN);
    mkLabel(sProfile, "Tap a row to edit it. Changes save to this radio.", 10, 188, 300, cDim(),
            &lv_font_montserrat_12);
    lv_obj_t *tabs[TAB_COUNT];
    buildTabBar(sProfile, TAB_PROFILE, tabs);
    navRegister(sProfile, tabs, TAB_COUNT, tabs[TAB_PROFILE]);
}

void showProfile()
{
    if (!sProfile)
        buildProfile();
    lv_obj_set_style_bg_color(sProfile, lv_color_hex(cBg()), LV_PART_MAIN);
    refreshProfile();
    if (profSavedLabel)
        lv_label_set_text(profSavedLabel, profJustSaved ? "Saved" : "");
    profJustSaved = false;
    lv_screen_load_anim(sProfile, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ----- on-device profile editor (0.9.6) -----
// Text fields open a popup editor whose textarea is PREFILLED with the
// current value (never blank — standing rule); enums open a list
// picker. Both screens own nav groups and are driven by the physical
// keyboard + focus nav, so editing never needs the touch panel. The
// picker's option buttons are a static pool (relabeled per open) so
// they can be nav-group members without dangling. Writes go through
// OverlandModule's own profile store — same NVS + hash semantics as a
// console PROFSET — and land back here with a "Saved" confirmation.
uint8_t profEditField = 0;
struct ProfOpt {
    const char *code;
    const char *label;
};
const ProfOpt *profPickOpts = nullptr;
uint8_t profPickCount = 0;

static const ProfOpt KIND_OPTS[] = {{"", "Person"}, {"RIG", "Vehicle"}, {"OUT", "Outpost"},
                                    {"BASE", "Basecamp"}, {"RPT", "Repeater"}, {"STA", "Station"},
                                    {"TRK", "Tracker"}};
static const ProfOpt CAT_OPTS[] = {{"", "Not Set"}, {"O", "Offroader / Overlander"}, {"C", "Camper / RVer"},
                                   {"E", "Explorer / Traveler"}, {"H", "Hiker"}, {"U", "Hunting / Fishing"},
                                   {"R", "First Responder"}, {"L", "Leisure"}};
static const ProfOpt VT_OPTS[] = {{"", "Not Set"}, {"CAR", "Car"}, {"OFF", "Offroader"}, {"OVL", "Overlander"},
                                  {"CAM", "Camper / RV"}, {"VAN", "Van"}, {"MOTO", "Motorcycle"},
                                  {"UTV", "UTV / Side-by-Side"}, {"TRL", "Trailer"}, {"REC", "Recovery Vehicle"},
                                  {"MED", "Medical Vehicle"}, {"BOAT", "Boat"}, {"AIR", "Aircraft"}};
static const ProfOpt TT_OPTS[] = {{"", "Not Set"}, {"P", "Person"}, {"A", "Animal"}, {"V", "Vehicle"},
                                  {"O", "Object"}};
static const ProfOpt TP_OPTS[] = {{"", "Not Set"}, {"T", "Temporary"}, {"P", "Permanent"}};
static const ProfOpt AUD_OPTS[] = {{"PUBLIC", "Public"},
                                   {"FRIENDS", "Friends"},
                                   {"FRIENDS_ROOMS", "Friends & Private Rooms"},
                                   {"FRIENDS_PICK", "Specific Friends Only"},
                                   {"ROOM", "Room"},
                                   {"ROOMS_PICK", "Specific Private Rooms Only"},
                                   {"ASK", "Ask"},
                                   {"OFF", "Off"}};
static const ProfOpt BOOL_OPTS[] = {{"", "Off"}, {"1", "On"}};

void onProfEditBack(lv_event_t *)
{
    showProfile();
}

// Operators values (0.9.27) are the one profile field whose commas
// are data (a list of 8-hex node IDs), so the blanket profSanitize
// comma strip must not touch them. Normalize instead: hex digits and
// commas only, lowercase, whole 8-hex entries only, at most 4 entries
// (4*8 + 3 commas = the field's 35-char cap exactly).
void profNormalizeOps(char *v)
{
    char clean[96];
    size_t c = 0;
    for (char *s = v; *s && c + 1 < sizeof(clean); s++) {
        char ch = *s;
        if (ch >= 'A' && ch <= 'F')
            ch += 'a' - 'A';
        if ((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || ch == ',')
            clean[c++] = ch;
    }
    clean[c] = '\0';
    char out[40] = "";
    size_t o = 0;
    int kept = 0;
    for (char *p = clean; *p && kept < 4;) {
        char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        if (len == 8) {
            if (o)
                out[o++] = ',';
            memcpy(out + o, p, 8);
            o += 8;
            out[o] = '\0';
            kept++;
        }
        if (!comma)
            break;
        p = comma + 1;
    }
    strcpy(v, out);
}

// Pick-list normalizer (0.9.31): comma-separated 8-hex node IDs —
// profNormalizeOps' discipline at FRIENDS_PICK scale (up to
// maxEntries entries; the ops list caps at 4). Invalid entries drop.
void profNormalizeHexList(char *v, int maxEntries)
{
    char clean[192];
    snprintf(clean, sizeof(clean), "%s", v);
    char out[192] = "";
    size_t o = 0;
    int kept = 0;
    for (char *p = clean; *p && kept < maxEntries;) {
        char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        if (len == 8) {
            bool hex = true;
            for (int i = 0; i < 8; i++) {
                char c = p[i];
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
                    hex = false;
            }
            if (hex) {
                if (o)
                    out[o++] = ',';
                for (int i = 0; i < 8; i++) {
                    char c = p[i];
                    out[o++] = (c >= 'A' && c <= 'F') ? (char)(c + 32) : c;
                }
                out[o] = '\0';
                kept++;
            }
        }
        if (!comma)
            break;
        p = comma + 1;
    }
    strcpy(v, out);
}

// Rooms-pick normalizer (0.9.31): comma-separated channel indexes,
// valid range 0-7, at most 8 entries, duplicates dropped.
void profNormalizeChanList(char *v)
{
    char clean[64];
    snprintf(clean, sizeof(clean), "%s", v);
    bool seen[8] = {false};
    char out[24] = "";
    size_t o = 0;
    for (char *p = clean; *p;) {
        char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        if (len >= 1 && len <= 2) {
            int n = 0;
            bool digits = true;
            for (size_t i = 0; i < len; i++) {
                if (p[i] < '0' || p[i] > '9')
                    digits = false;
                else
                    n = n * 10 + (p[i] - '0');
            }
            if (digits && n <= 7 && !seen[n]) {
                seen[n] = true;
                if (o)
                    out[o++] = ',';
                out[o++] = (char)('0' + n);
                out[o] = '\0';
            }
        }
        if (!comma)
            break;
        p = comma + 1;
    }
    strcpy(v, out);
}

void onProfTextOk(lv_event_t *)
{
    auto *m = mod();
    if (!m || !taProfText)
        return;
    char val[192];
    snprintf(val, sizeof(val), "%s", lv_textarea_get_text(taProfText));
    if (profEditField == PF_FRPICK) {
        // Pick sets live in PROFCFG, not the body (0.9.31): commit
        // through uiSetAudiences with the fr= fragment present (an
        // emptied list clears the set — uiSetAudiences appends fr=
        // whenever the pointer is non-null).
        profNormalizeHexList(val, 20);
        m->uiSetAudiences(m->profileAudience(), m->medicalAudience(), val, nullptr);
        profJustSaved = true;
        showProfile();
        return;
    }
    if (profEditField == PF_RMPICK) {
        profNormalizeChanList(val);
        m->uiSetAudiences(m->profileAudience(), m->medicalAudience(), nullptr, val);
        profJustSaved = true;
        showProfile();
        return;
    }
    if (profEditField == PF_OPS)
        profNormalizeOps(val);
    else
        profSanitize(val);
    if ((int)strlen(val) > PROF_DEFS[profEditField].maxLen)
        val[PROF_DEFS[profEditField].maxLen] = 0;
    char body[400] = "";
    if (m->hasStoredProfile())
        snprintf(body, sizeof(body), "%s", m->storedProfileBody());
    profSetKey(body, sizeof(body), PROF_DEFS[profEditField].key, val);
    m->uiStoreProfile(body);
    profJustSaved = true;
    showProfile();
}

void buildProfText()
{
    sProfText = lv_obj_create(NULL);
    styleScreen(sProfText);
    profTextTitle = mkLabel(sProfText, "", 10, 8, 300, cAccent(), &lv_font_montserrat_16);
    profTextHint = mkLabel(sProfText, "", 10, 32, 300, cDim(), &lv_font_montserrat_12);
    lv_label_set_long_mode(profTextHint, LV_LABEL_LONG_MODE_DOTS);
    taProfText = lv_textarea_create(sProfText);
    kbAttach(taProfText);
    lv_obj_set_pos(taProfText, 10, 54);
    lv_obj_set_size(taProfText, 300, 36);
    lv_textarea_set_one_line(taProfText, true);
    lv_obj_t *bOk = mkButton(sProfText, "OK", 10, 204, 145, 30, onProfTextOk, nullptr, cAccent(), 0xff000000);
    lv_obj_t *bCancel = mkButton(sProfText, "Cancel", 165, 204, 145, 30, onProfEditBack, nullptr, cPanel(),
                                 cText());
    lv_obj_t *navObjs[] = {taProfText, bOk, bCancel};
    navRegister(sProfText, navObjs, 3, taProfText);
}

void openProfText(uint8_t field)
{
    if (!sProfText)
        buildProfText();
    lv_obj_set_style_bg_color(sProfText, lv_color_hex(cBg()), LV_PART_MAIN);
    profEditField = field;
    auto *m = mod();
    char cur[192] = "";
    if (m && field == PF_FRPICK)
        m->profFrCsv(cur, sizeof(cur));
    else if (m && field == PF_RMPICK)
        m->profRmCsv(cur, sizeof(cur));
    else if (m && m->hasStoredProfile())
        profPair(m->storedProfileBody(), PROF_DEFS[field].key, cur, sizeof(cur));
    lv_label_set_text(profTextTitle, PROF_DEFS[field].label);
    lv_label_set_text(profTextHint, PROF_DEFS[field].hint);
    lv_textarea_set_max_length(taProfText, PROF_DEFS[field].maxLen);
    lv_textarea_set_text(taProfText, cur); // prefilled with the current value
    lv_screen_load_anim(sProfText, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

void onProfOpt(lv_event_t *e)
{
    auto *m = mod();
    if (!m || !profPickOpts)
        return;
    uint8_t idx = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    if (idx >= profPickCount)
        return;
    const char *code = profPickOpts[idx].code;
    if (profEditField == PF_AUD) {
        m->uiSetAudiences(code, m->medicalAudience());
    } else if (profEditField == PF_MEDAUD) {
        m->uiSetAudiences(m->profileAudience(), code);
    } else {
        char body[400] = "";
        if (m->hasStoredProfile())
            snprintf(body, sizeof(body), "%s", m->storedProfileBody());
        profSetKey(body, sizeof(body), PROF_DEFS[profEditField].key, code);
        if (profEditField == PF_KIND)
            profFilterBody(body, sizeof(body), profKeyKeptForKind, code);
        else if (profEditField == PF_CATEGORY)
            profFilterBody(body, sizeof(body), profDetailKeptForCat, code);
        m->uiStoreProfile(body);
    }
    profJustSaved = true;
    showProfile();
}

void buildProfPick()
{
    sProfPick = lv_obj_create(NULL);
    styleScreen(sProfPick);
    profPickTitle = mkLabel(sProfPick, "", 10, 8, 300, cAccent(), &lv_font_montserrat_16);
    profPickSub = mkLabel(sProfPick, "", 10, 30, 300, cDim(), &lv_font_montserrat_12);
    lv_label_set_long_mode(profPickSub, LV_LABEL_LONG_MODE_DOTS);
    profPickBody = lv_obj_create(sProfPick);
    lv_obj_set_pos(profPickBody, 0, 52);
    lv_obj_set_size(profPickBody, 320, 146);
    lv_obj_set_style_bg_opa(profPickBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_opa(profPickBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(profPickBody, 0, LV_PART_MAIN);
    for (int i = 0; i < 14; i++) {
        lv_obj_t *b = lv_btn_create(profPickBody);
        lv_obj_set_pos(b, 10, i * 30);
        lv_obj_set_size(b, 300, 26);
        lv_obj_set_style_bg_color(b, lv_color_hex(cPanel()), LV_PART_MAIN);
        lv_obj_set_style_radius(b, 6, LV_PART_MAIN);
        lv_obj_t *l = lv_label_create(b);
        lv_obj_set_width(l, 284);
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_12, LV_PART_MAIN);
        lv_obj_align(l, LV_ALIGN_LEFT_MID, 8, 0);
        lv_obj_add_event_cb(b, onProfOpt, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
        profOptBtns[i] = b;
    }
    lv_obj_t *bCancel = mkButton(sProfPick, "Cancel", 10, 204, 145, 30, onProfEditBack, nullptr, cPanel(),
                                 cText());
    lv_obj_t *navObjs[15];
    for (int i = 0; i < 14; i++)
        navObjs[i] = profOptBtns[i];
    navObjs[14] = bCancel;
    navRegister(sProfPick, navObjs, 15, profOptBtns[0]);
}

void openProfPick(uint8_t field)
{
    if (!sProfPick)
        buildProfPick();
    lv_obj_set_style_bg_color(sProfPick, lv_color_hex(cBg()), LV_PART_MAIN);
    profEditField = field;
    auto *m = mod();
    char sb[400] = "", code[12] = "";
    if (m && m->hasStoredProfile())
        snprintf(sb, sizeof(sb), "%s", m->storedProfileBody());
    const ProfOpt *opts = nullptr;
    uint8_t n = 0;
    switch (field) {
    case PF_KIND:
        opts = KIND_OPTS;
        n = sizeof(KIND_OPTS) / sizeof(KIND_OPTS[0]);
        profPair(sb, "k", code, sizeof(code));
        break;
    case PF_CATEGORY:
        opts = CAT_OPTS;
        n = sizeof(CAT_OPTS) / sizeof(CAT_OPTS[0]);
        profPair(sb, "a", code, sizeof(code));
        break;
    case PF_VTYPE:
        opts = VT_OPTS;
        n = sizeof(VT_OPTS) / sizeof(VT_OPTS[0]);
        profPair(sb, "vt", code, sizeof(code));
        break;
    case PF_TTYPE:
        opts = TT_OPTS;
        n = sizeof(TT_OPTS) / sizeof(TT_OPTS[0]);
        profPair(sb, "tt", code, sizeof(code));
        break;
    case PF_PERM:
        opts = TP_OPTS;
        n = sizeof(TP_OPTS) / sizeof(TP_OPTS[0]);
        profPair(sb, "tp", code, sizeof(code));
        break;
    case PF_ASSIST:
        opts = BOOL_OPTS;
        n = sizeof(BOOL_OPTS) / sizeof(BOOL_OPTS[0]);
        profPair(sb, "ca", code, sizeof(code));
        break;
    case PF_AUD:
        opts = AUD_OPTS;
        n = sizeof(AUD_OPTS) / sizeof(AUD_OPTS[0]);
        snprintf(code, sizeof(code), "%s", m ? m->profileAudience() : "ASK");
        break;
    case PF_MEDAUD:
        opts = AUD_OPTS;
        n = sizeof(AUD_OPTS) / sizeof(AUD_OPTS[0]);
        snprintf(code, sizeof(code), "%s", m ? m->medicalAudience() : "ASK");
        break;
    default:
        return;
    }
    profPickOpts = opts;
    profPickCount = n;
    lv_label_set_text(profPickTitle, PROF_DEFS[field].label);
    lv_label_set_text(profPickSub,
                      field == PF_KIND ? "Node Type represents who or what this node is used for." : "");
    int curIdx = 0;
    for (int i = 0; i < 14; i++) {
        lv_obj_t *b = profOptBtns[i];
        if (!b)
            continue;
        if (i < n) {
            lv_obj_remove_flag(b, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_state(b, LV_STATE_DISABLED);
            bool cur = !strcmp(opts[i].code, code);
            if (cur)
                curIdx = i;
            lv_obj_t *l = lv_obj_get_child(b, 0);
            lv_label_set_text(l, opts[i].label);
            lv_obj_set_style_bg_color(b, lv_color_hex(cur ? cAccent() : cPanel()), LV_PART_MAIN);
            lv_obj_set_style_text_color(l, lv_color_hex(cur ? 0xff000000 : cText()), LV_PART_MAIN);
        } else {
            lv_obj_add_flag(b, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_state(b, LV_STATE_DISABLED);
        }
    }
    lv_obj_scroll_to_y(profPickBody, 0, LV_ANIM_OFF);
    lv_screen_load_anim(sProfPick, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
    if (profOptBtns[curIdx])
        lv_group_focus_obj(profOptBtns[curIdx]);
}

// ---------- setup ----------
// Writes land in LocalConfig and persist via service->reloadConfig — the
// same path AdminModule::saveChanges uses for remote writes. Region and
// Bluetooth only take effect after a reboot (noted on screen); the rest
// apply immediately.
const char *regionName(int r)
{
    switch (r) {
    case meshtastic_Config_LoRaConfig_RegionCode_UNSET:
        return "UNSET";
    case meshtastic_Config_LoRaConfig_RegionCode_US:
        return "US";
    case meshtastic_Config_LoRaConfig_RegionCode_EU_868:
        return "EU 868";
    case meshtastic_Config_LoRaConfig_RegionCode_EU_433:
        return "EU 433";
    default:
        return "SET";
    }
}

// GPS precision wording — the console's ladder (GPS_LADDER), verbatim:
// the one wording on every client (copy standard D7; "Fuzzed" retired).
void gpsPrecLabel(uint32_t prec, char *out, size_t n)
{
    switch (prec) {
    case 32:
        snprintf(out, n, "Precise");
        break;
    case 14:
        snprintf(out, n, "~1 mi");
        break;
    case 13:
        snprintf(out, n, "~3 mi");
        break;
    case 12:
        snprintf(out, n, "~5 mi");
        break;
    case 11:
        snprintf(out, n, "~10 mi");
        break;
    case 0:
        snprintf(out, n, "Don't broadcast");
        break;
    default:
        snprintf(out, n, "%u bits (custom)", prec);
        break;
    }
}

// ---------- stock parity (0.9.16): SETUP controls stock shipped and
// the takeover dropped. Every control below pre-fills from the live
// config (never a blank/default) and writes through the same
// reloadConfig / saveProto paths the rest of SETUP uses. ----------
lv_obj_t *setupRoleLabel = nullptr, *setupPresetLabel = nullptr, *setupGpsModeLabel = nullptr;
lv_obj_t *setupIgnoreMqttLabel = nullptr, *setupOkMqttLabel = nullptr; // 0.9.28: LoRa MQTT flags
// Node Role stage-then-Apply (0.9.19): the cycler stages into this
// index (derivedRoleIdx space), never into the config structs — so
// no other screen's coalesced commit can persist an unapplied role.
// -1 = nothing staged. Leaving SETUP discards it (showSetup resets).
int stagedRole = -1;
lv_obj_t *setupRoleBtn = nullptr, *setupRoleApplyBtn = nullptr;
lv_obj_t *setupBrightLabel = nullptr, *setupAlertsLabel = nullptr, *setupRingLabel = nullptr;
lv_obj_t *setupScrLockLabel = nullptr, *setupSetLockLabel = nullptr;
lv_obj_t *setupBackupLabel = nullptr, *setupRestoreLabel = nullptr;
lv_obj_t *setupLangLabel = nullptr, *setupTzLabel = nullptr; // 0.9.24 parity: language / timezone
lv_obj_t *powerLabel = nullptr;                              // 0.9.24: Power and Battery readout
lv_obj_t *powerSaveLabel = nullptr;                          // 0.9.30: Power Saving toggle row label
// SETUP category screens (0.9.24 reorganization): SETUP is a category
// list; each category opens one of these submenu screens. Built
// eagerly by buildSetup so every settings label exists whenever
// sSetup does (refreshSetupLabels' standing invariant).
lv_obj_t *sCatConn = nullptr, *sCatIdent = nullptr, *sCatDevice = nullptr, *sCatPos = nullptr;
lv_obj_t *sCatDisp = nullptr, *sCatPower = nullptr, *sCatNode = nullptr, *sCatAdv = nullptr;
lv_obj_t *sCatAbout = nullptr;
void buildCatConn();
void buildCatIdent();
void buildCatDevice();
void buildCatPos();
void buildCatDisp();
void buildCatPower();
void buildCatNode();
void buildCatAdv();
void buildCatAbout();
void showCatConn(lv_event_t *e);
void showCatIdent(lv_event_t *e);
void showCatDevice(lv_event_t *e);
void showCatPos(lv_event_t *e);
void showCatDisp(lv_event_t *e);
void showCatPower(lv_event_t *e);
void showCatNode(lv_event_t *e);
void showCatAdv(lv_event_t *e);
void showCatAbout(lv_event_t *e);
void refreshSetupLabels(); // defined below with the rest of SETUP
bool sessionUnlocked = false; // a correct PIN was entered this boot (lock screens)
uint8_t pinThenApply = 0;     // after a PIN is set: 1 = enable screen lock, 2 = enable settings lock
bool deckHsIntent = false;    // this deck applied Homestead without a fixed position yet

void saveUiConfig()
{
    if (nodeDB)
        nodeDB->saveProto(uiconfigFileName, meshtastic_DeviceUIConfig_size, &meshtastic_DeviceUIConfig_msg,
                          &uiconfig);
}

// ---------- deferred config commits (0.9.18) ----------
// SETUP handlers mutate the config structs in place, then hand the
// COMMIT to the OverlandModule cfg queue (drained on the module
// thread) instead of running reloadConfig / saveUiConfig here on the
// LVGL task — the class fix for the Screen Off (0.9.14) and GPS
// toggle (0.9.17) freezes, whose saves stalled on the FS spiLock's
// unbounded wait. The synchronous call survives only as a fallback
// for a full queue or a missing module (neither is expected on a
// deck build; losing the setting silently would be worse).
bool uiCfgReload(uint32_t mask, uint32_t armRebootMs = 0)
{
    auto *m = mod();
    if (m && m->queueCfgReload(mask, armRebootMs))
        return true;
    if (service)
        service->reloadConfig((int)mask);
    if (armRebootMs)
        rebootAtMsec = millis() + armRebootMs;
    return false;
}

bool uiCfgUiConfig()
{
    auto *m = mod();
    if (m && m->queueCfgUiConfig())
        return true;
    saveUiConfig();
    return false;
}

// Node Role derivation — the console's rules, verbatim semantics:
// Rover = CLIENT + smart position on + 30 s cadence; Homestead =
// CLIENT_BASE + a planted fixed position + smart position off. Any
// other composition reads as its plain wire role (custom).
int derivedRoleIdx()
{
    auto role = config.device.role;
    bool smart = config.position.position_broadcast_smart_enabled;
    if (role == meshtastic_Config_DeviceConfig_Role_CLIENT && smart &&
        config.position.position_broadcast_secs == 30)
        return 3; // Rover
    if (role == meshtastic_Config_DeviceConfig_Role_CLIENT_BASE && config.position.fixed_position && !smart)
        return 4; // Homestead
    if (role == meshtastic_Config_DeviceConfig_Role_CLIENT)
        return 0; // Scout
    if (role == meshtastic_Config_DeviceConfig_Role_ROUTER)
        return 1; // Sentinel
    if (role == meshtastic_Config_DeviceConfig_Role_TRACKER)
        return 2; // Drifter
    return -1;
}

void onRoleCycle(lv_event_t *)
{
    static const uint8_t order[5] = {0, 1, 2, 3, 4}; // Scout, Sentinel, Drifter, Rover, Homestead
    int cur = stagedRole >= 0 ? stagedRole : derivedRoleIdx();
    int next = 0;
    if (cur >= 0) {
        for (int i = 0; i < 5; i++)
            if (order[i] == cur)
                next = order[(i + 1) % 5];
    }
    // Stage only (0.9.19): no config write, no commit enqueue —
    // pausing on a role must never arm the drain-side reboot. Landing
    // back on the live role clears the stage. onRoleApply does the
    // composition + commit exactly as the old cycler did.
    stagedRole = (next == derivedRoleIdx()) ? -1 : next;
    refreshSetupLabels();
}

void onRoleApply(lv_event_t *)
{
    if (stagedRole < 0)
        return;
    int next = stagedRole;
    stagedRole = -1;
    switch (next) {
    case 0: // Scout: plain CLIENT; break any Rover composition (smart off)
        config.device.role = meshtastic_Config_DeviceConfig_Role_CLIENT;
        config.position.position_broadcast_smart_enabled = false;
        deckHsIntent = false;
        break;
    case 1:
        config.device.role = meshtastic_Config_DeviceConfig_Role_ROUTER;
        deckHsIntent = false;
        break;
    case 2:
        config.device.role = meshtastic_Config_DeviceConfig_Role_TRACKER;
        deckHsIntent = false;
        break;
    case 3: // Rover: CLIENT + smart position on + 30 s cadence
        config.device.role = meshtastic_Config_DeviceConfig_Role_CLIENT;
        config.position.position_broadcast_smart_enabled = true;
        config.position.position_broadcast_secs = 30;
        deckHsIntent = false;
        break;
    case 4: // Homestead: CLIENT_BASE + fixed position held, smart off, 900 s
        config.device.role = meshtastic_Config_DeviceConfig_Role_CLIENT_BASE;
        config.position.position_broadcast_smart_enabled = false;
        config.position.position_broadcast_secs = 900;
        deckHsIntent = false;
        if (!config.position.fixed_position) {
            if (localPosition.latitude_i != 0 || localPosition.longitude_i != 0) {
                // Plant the position this radio is reporting right now —
                // the same setLocalPosition path the admin command uses.
                meshtastic_Position p = meshtastic_Position_init_default;
                p.latitude_i = localPosition.latitude_i;
                p.longitude_i = localPosition.longitude_i;
                p.altitude = localPosition.altitude;
                p.time = localPosition.time;
                if (nodeDB)
                    nodeDB->setLocalPosition(p);
                config.position.fixed_position = true;
            } else {
                deckHsIntent = true; // waiting state, like the console (0.9.88)
            }
        }
        break;
    }
    uiCfgReload(SEGMENT_CONFIG | SEGMENT_NODEDATABASE, 2000);
    refreshSetupLabels();
    // Role changes take effect across a reboot (the clients treat every
    // role write as reboot-required; the deck mirrors them) — the
    // reboot arms at the drain, once the commit has landed (0.9.18).
}

void onGpsToggle(lv_event_t *)
{
    // Stock's own flip (Home Location long-press): ENABLED <-> NOT_PRESENT.
    config.position.gps_mode = (config.position.gps_mode == meshtastic_Config_PositionConfig_GpsMode_ENABLED)
                                   ? meshtastic_Config_PositionConfig_GpsMode_NOT_PRESENT
                                   : meshtastic_Config_PositionConfig_GpsMode_ENABLED;
    // 0.9.18: this exact flip + synchronous reloadConfig froze a deck
    // in the field on 0.9.17 — the commit now rides the cfg queue.
    uiCfgReload(SEGMENT_CONFIG);
    refreshSetupLabels();
}

const struct {
    meshtastic_Config_LoRaConfig_ModemPreset v;
    const char *n;
} PRESET_TABLE[12] = {
    {meshtastic_Config_LoRaConfig_ModemPreset_LONG_FAST, "Long Fast"},
    {meshtastic_Config_LoRaConfig_ModemPreset_LONG_SLOW, "Long Slow"},
    {meshtastic_Config_LoRaConfig_ModemPreset_VERY_LONG_SLOW, "Very Long Slow"},
    {meshtastic_Config_LoRaConfig_ModemPreset_MEDIUM_SLOW, "Medium Slow"},
    {meshtastic_Config_LoRaConfig_ModemPreset_MEDIUM_FAST, "Medium Fast"},
    {meshtastic_Config_LoRaConfig_ModemPreset_SHORT_SLOW, "Short Slow"},
    {meshtastic_Config_LoRaConfig_ModemPreset_SHORT_FAST, "Short Fast"},
    {meshtastic_Config_LoRaConfig_ModemPreset_LONG_MODERATE, "Long Moderate"},
    {meshtastic_Config_LoRaConfig_ModemPreset_SHORT_TURBO, "Short Turbo"},
    {meshtastic_Config_LoRaConfig_ModemPreset_LONG_TURBO, "Long Turbo"},
    {meshtastic_Config_LoRaConfig_ModemPreset_LITE_FAST, "Lite Fast"},
    {meshtastic_Config_LoRaConfig_ModemPreset_LITE_SLOW, "Lite Slow"},
};

void onPresetCycle(lv_event_t *)
{
    int idx = 0; // custom (use_preset off) or unknown: restart from Long Fast
    if (config.lora.use_preset) {
        for (int i = 0; i < 12; i++)
            if (PRESET_TABLE[i].v == config.lora.modem_preset)
                idx = (i + 1) % 12;
    }
    config.lora.use_preset = true;
    config.lora.modem_preset = PRESET_TABLE[idx].v;
    uiCfgReload(SEGMENT_CONFIG, 2000); // the radio re-tunes on boot, like stock
    refreshSetupLabels();
}

// LoRa-side MQTT flags (0.9.28, stock-parity remainder): config.lora
// fields 104/105. The app exposes both (SETUP -> MQTT); the deck had
// no control at all. They apply live — the router/MQTT gate reads
// them per packet — so the save carries no reboot arm.
void onIgnoreMqttToggle(lv_event_t *)
{
    config.lora.ignore_mqtt = !config.lora.ignore_mqtt;
    uiCfgReload(SEGMENT_CONFIG);
    refreshSetupLabels();
}

void onOkMqttToggle(lv_event_t *)
{
    config.lora.config_ok_to_mqtt = !config.lora.config_ok_to_mqtt;
    uiCfgReload(SEGMENT_CONFIG);
    refreshSetupLabels();
}

// Language + timezone (0.9.24 parity): both are stock config fields
// the deck never exposed — language rides uiconfig (the radio's
// language preference, honored by stock clients; the deck's own UI
// text is English-only), timezone is config.device.tzdef, applied
// live via setenv exactly like stock's MenuHandler clock menu, whose
// zone table this mirrors verbatim.
const struct {
    meshtastic_Language v;
    const char *n;
} LANG_TABLE[] = {
    {meshtastic_Language_ENGLISH, "English"},
    {meshtastic_Language_FRENCH, "French"},
    {meshtastic_Language_GERMAN, "German"},
    {meshtastic_Language_ITALIAN, "Italian"},
    {meshtastic_Language_PORTUGUESE, "Portuguese"},
    {meshtastic_Language_SPANISH, "Spanish"},
    {meshtastic_Language_SWEDISH, "Swedish"},
    {meshtastic_Language_FINNISH, "Finnish"},
    {meshtastic_Language_POLISH, "Polish"},
    {meshtastic_Language_TURKISH, "Turkish"},
    {meshtastic_Language_SERBIAN, "Serbian"},
    {meshtastic_Language_RUSSIAN, "Russian"},
    {meshtastic_Language_DUTCH, "Dutch"},
    {meshtastic_Language_GREEK, "Greek"},
    {meshtastic_Language_NORWEGIAN, "Norwegian"},
    {meshtastic_Language_SLOVENIAN, "Slovenian"},
    {meshtastic_Language_UKRAINIAN, "Ukrainian"},
    {meshtastic_Language_BULGARIAN, "Bulgarian"},
    {meshtastic_Language_CZECH, "Czech"},
    {meshtastic_Language_DANISH, "Danish"},
    {meshtastic_Language_SIMPLIFIED_CHINESE, "Simplified Chinese"},
    {meshtastic_Language_TRADITIONAL_CHINESE, "Traditional Chinese"},
};
const int LANG_COUNT = (int)(sizeof(LANG_TABLE) / sizeof(LANG_TABLE[0]));

void onLangCycle(lv_event_t *)
{
    int idx = 0;
    for (int i = 0; i < LANG_COUNT; i++)
        if (LANG_TABLE[i].v == uiconfig.language)
            idx = (i + 1) % LANG_COUNT;
    uiconfig.language = LANG_TABLE[idx].v;
    uiCfgUiConfig();
    refreshSetupLabels();
}

const struct {
    const char *n;
    const char *v;
} TZ_TABLE[] = {
    {"US/Hawaii", "HST10"},
    {"US/Alaska", "AKST9AKDT,M3.2.0,M11.1.0"},
    {"US/Pacific", "PST8PDT,M3.2.0,M11.1.0"},
    {"US/Arizona", "MST7"},
    {"US/Mountain", "MST7MDT,M3.2.0,M11.1.0"},
    {"US/Central", "CST6CDT,M3.2.0,M11.1.0"},
    {"US/Eastern", "EST5EDT,M3.2.0,M11.1.0"},
    {"BR/Brasilia", "BRT3"},
    {"UTC", "UTC0"},
    {"EU/Western", "GMT0BST,M3.5.0/1,M10.5.0"},
    {"EU/Central", "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"EU/Eastern", "EET-2EEST,M3.5.0/3,M10.5.0/4"},
    {"Asia/Kolkata", "IST-5:30"},
    {"Asia/Hong Kong", "HKT-8"},
    {"AU/AWST", "AWST-8"},
    {"AU/ACST", "ACST-9:30ACDT,M10.1.0,M4.1.0/3"},
    {"AU/AEST", "AEST-10AEDT,M10.1.0,M4.1.0/3"},
    {"Pacific/NZ", "NZST-12NZDT,M9.5.0,M4.1.0/3"},
};
const int TZ_COUNT = (int)(sizeof(TZ_TABLE) / sizeof(TZ_TABLE[0]));

void onTzCycle(lv_event_t *)
{
    int idx = 0; // unset or custom: restart from the first stock zone
    for (int i = 0; i < TZ_COUNT; i++)
        if (!strncmp(config.device.tzdef, TZ_TABLE[i].v, sizeof(config.device.tzdef)))
            idx = (i + 1) % TZ_COUNT;
    strncpy(config.device.tzdef, TZ_TABLE[idx].v, sizeof(config.device.tzdef));
    config.device.tzdef[sizeof(config.device.tzdef) - 1] = '\0';
    setenv("TZ", config.device.tzdef, 1); // stock applies it live, same call
    uiCfgReload(SEGMENT_CONFIG);
    refreshSetupLabels();
}

void onBrightCycle(lv_event_t *)
{
    static const uint8_t steps[5] = {51, 102, 153, 204, 255}; // 20/40/60/80/100 %
    uint8_t cur = uiconfig.screen_brightness ? uiconfig.screen_brightness : 153;
    int idx = 0; // wraps to the dimmest step past the top
    for (int i = 0; i < 5; i++)
        if (steps[i] > cur) {
            idx = i;
            break;
        }
    uiconfig.screen_brightness = steps[idx];
    uiCfgUiConfig();
    if (gOutpostSetBrightness)
        gOutpostSetBrightness(steps[idx]);
    refreshSetupLabels();
}

// Wake on New Text (0.9.21): SETUP toggle, default ON, persisted in
// the "outpost" NVS namespace like Night Mode — the RAM value flips
// immediately on this task and the write rides the module's cfg
// queue (direct write only as the queue-full / no-module fallback).
bool wakeTxt = true;
bool wakeTxtReady = false;

bool wakeTextOn()
{
    if (!wakeTxtReady) {
        wakeTxtReady = true;
#if defined(ARCH_ESP32)
        OutpostPrefs p;
        if (p.begin("outpost", true)) {
            wakeTxt = p.getBool("wake_txt", true);
            p.end();
        }
#endif
    }
    return wakeTxt;
}

void onWakeToggle(lv_event_t *)
{
    wakeTxt = !wakeTextOn();
    wakeTxtReady = true;
    auto *nm = OverlandModule::instance;
    if (!nm || !nm->queueCfgPrefsWake(wakeTxt)) {
#if defined(ARCH_ESP32)
        OutpostPrefs p;
        if (p.begin("outpost", false)) {
            p.putBool("wake_txt", wakeTxt);
            p.end();
        }
#endif
    }
    refreshSetupLabels();
}

void onAlertsToggle(lv_event_t *)
{
    uiconfig.alert_enabled = !uiconfig.alert_enabled;
    uiCfgUiConfig();
    refreshSetupLabels();
}

void onRingCycle(lv_event_t *)
{
    uiconfig.ring_tone_id = (uint8_t)((uiconfig.ring_tone_id + 1) % 5);
    uiCfgUiConfig();
    refreshSetupLabels();
}

void onScrLockToggle(lv_event_t *)
{
    if (!uiconfig.screen_lock && uiconfig.pin_code == 0) {
        pinThenApply = 1; // a lock with no PIN would lock nobody out — set one first
        showPinSet(nullptr);
        return;
    }
    uiconfig.screen_lock = !uiconfig.screen_lock;
    uiCfgUiConfig();
    refreshSetupLabels();
}

void onSetLockToggle(lv_event_t *)
{
    if (!uiconfig.settings_lock && uiconfig.pin_code == 0) {
        pinThenApply = 2;
        showPinSet(nullptr);
        return;
    }
    uiconfig.settings_lock = !uiconfig.settings_lock;
    uiCfgUiConfig();
    refreshSetupLabels();
}

void onShutdown(lv_event_t *)
{
    shutdownAtMsec = millis() + 2000;
}

void onBackupSd(lv_event_t *)
{
    // 0.9.18: the backup itself runs at the cfg-queue drain (module
    // thread) — an SD write has no business on the LVGL task. The
    // label reports the queued state, not an outcome.
    auto *m = mod();
    bool queued = m && m->queueCfgBackupSd();
    if (!queued) { // fallback path (queue full / no module): run it here as before
        bool ok = nodeDB && nodeDB->backupPreferences(meshtastic_AdminMessage_BackupLocation_SD);
        if (setupBackupLabel)
            lv_label_set_text(setupBackupLabel, ok ? "Backup to SD Card: Done" : "Backup to SD Card: Failed");
        return;
    }
    if (setupBackupLabel)
        lv_label_set_text(setupBackupLabel, "Backup to SD Card: Queued");
}

uint32_t restoreArmUntil = 0;
void onRestoreSd(lv_event_t *)
{
    if (millis() > restoreArmUntil) { // first tap arms; nothing is written
        restoreArmUntil = millis() + 5000;
        if (setupRestoreLabel)
            lv_label_set_text(setupRestoreLabel, "Restore from SD Card: Tap Again to Confirm");
        return;
    }
    restoreArmUntil = 0;
    // 0.9.18: the restore runs at the drain; the reboot it used to arm
    // here now arms there, and only when the restore succeeded.
    auto *m = mod();
    bool queued = m && m->queueCfgRestoreSd();
    if (!queued) { // fallback path: as before
        bool ok = nodeDB && nodeDB->restorePreferences(meshtastic_AdminMessage_BackupLocation_SD);
        if (setupRestoreLabel)
            lv_label_set_text(setupRestoreLabel, ok ? "Restore from SD Card: Done" : "Restore from SD Card: Failed");
        if (ok)
            rebootAtMsec = millis() + 2000; // restored preferences apply across the reboot
        return;
    }
    if (setupRestoreLabel)
        lv_label_set_text(setupRestoreLabel, "Restore from SD Card: Queued");
}

void refreshSetupLabels()
{
    if (!sSetup)
        return;
    char buf[112];
    if (config.lora.region == meshtastic_Config_LoRaConfig_RegionCode_UNSET)
        snprintf(buf, sizeof(buf), "Region: UNSET - tap to set US and reboot");
    else
        snprintf(buf, sizeof(buf), "Region: %s", regionName(config.lora.region));
    lv_label_set_text(setupRegionLabel, buf);
    snprintf(buf, sizeof(buf), "Bluetooth: %s", config.bluetooth.enabled ? "ON" : "OFF");
    lv_label_set_text(setupBtLabel, buf);
    if (setupPairLabel) {
        const char *pm = config.bluetooth.mode == meshtastic_Config_BluetoothConfig_PairingMode_FIXED_PIN
                             ? "Fixed PIN"
                             : config.bluetooth.mode == meshtastic_Config_BluetoothConfig_PairingMode_RANDOM_PIN
                                   ? "Random PIN"
                                   : "No PIN";
        snprintf(buf, sizeof(buf), "Pairing: %s", pm);
        lv_label_set_text(setupPairLabel, buf);
    }
    if (setupPinLabel) {
        snprintf(buf, sizeof(buf), "Pairing PIN: %06lu", (unsigned long)config.bluetooth.fixed_pin);
        lv_label_set_text(setupPinLabel, buf);
    }
    if (config.position.position_broadcast_smart_enabled)
        snprintf(buf, sizeof(buf), "Position: Smart");
    else if (config.position.position_broadcast_secs == 60)
        snprintf(buf, sizeof(buf), "Position: every 1 min");
    else if (config.position.position_broadcast_secs == 300)
        snprintf(buf, sizeof(buf), "Position: every 5 min");
    else if (config.position.position_broadcast_secs == 900)
        snprintf(buf, sizeof(buf), "Position: every 15 min");
    else
        snprintf(buf, sizeof(buf), "Position: every %u s", config.position.position_broadcast_secs);
    lv_label_set_text(setupPosLabel, buf);
    uint32_t secs = config.display.screen_on_secs;
    if (secs == 0)
        snprintf(buf, sizeof(buf), "Screen Off: Never");
    else if (secs == 30)
        snprintf(buf, sizeof(buf), "Screen Off: 30 seconds");
    else if (secs == 60) // 0.9.23 item 10: "1 minute", never "60 seconds"
        snprintf(buf, sizeof(buf), "Screen Off: 1 minute");
    else if (secs == 150) // 0.9.23 item 10: the new 2.5-minute step
        snprintf(buf, sizeof(buf), "Screen Off: 2.5 minutes");
    else if (secs == 300)
        snprintf(buf, sizeof(buf), "Screen Off: 5 minutes");
    else if (secs == 900)
        snprintf(buf, sizeof(buf), "Screen Off: 15 minutes");
    else
        snprintf(buf, sizeof(buf), "Screen Off: %u s", secs);
    lv_label_set_text(setupScrLabel, buf);
    lv_label_set_text(setupNightLabel, night ? "Night Mode: ON" : "Night Mode: OFF");
    if (setupSigLabel)
        lv_label_set_text(setupSigLabel, Expansions::signalWidgetOn() ? "Signal Widget: ON" : "Signal Widget: OFF");
    // Stock-parity labels (0.9.16): every one pre-filled from live config.
    if (setupRoleLabel) {
        static const char *RN[5] = {"Scout", "Sentinel", "Drifter", "Rover", "Homestead"};
        int d = derivedRoleIdx();
        // 0.9.23 item 14: the cycler shows the ROLE NAME ONLY — no
        // "Node Role:" prefix, no not-applied suffix (the widest
        // staged text overflowed the button and pushed Apply off the
        // row). Staged/not-applied is conveyed by the Apply Role
        // button appearing beside the cycler, as it already does.
        if (stagedRole >= 0)
            snprintf(buf, sizeof(buf), "%s", RN[stagedRole]);
        else if (d >= 0)
            snprintf(buf, sizeof(buf), "%s", RN[d]);
        else if (config.device.role == meshtastic_Config_DeviceConfig_Role_CLIENT_BASE && deckHsIntent)
            snprintf(buf, sizeof(buf), "Homestead");
        else if (config.device.role == meshtastic_Config_DeviceConfig_Role_CLIENT_BASE)
            snprintf(buf, sizeof(buf), "Favorites-Only Relay");
        else
            snprintf(buf, sizeof(buf), "Custom (role %u)", (unsigned)config.device.role);
        lv_label_set_text(setupRoleLabel, buf);
        // Stage-then-Apply affordance: while a role is staged the
        // cycler shrinks and the Apply button takes its right end.
        if (setupRoleBtn)
            lv_obj_set_width(setupRoleBtn, stagedRole >= 0 ? 196 : 300);
        if (setupRoleApplyBtn) {
            if (stagedRole >= 0)
                lv_obj_remove_flag(setupRoleApplyBtn, LV_OBJ_FLAG_HIDDEN);
            else
                lv_obj_add_flag(setupRoleApplyBtn, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (setupPresetLabel) {
        const char *pn = "Custom";
        if (config.lora.use_preset)
            for (int i = 0; i < 12; i++)
                if (PRESET_TABLE[i].v == config.lora.modem_preset)
                    pn = PRESET_TABLE[i].n;
        snprintf(buf, sizeof(buf), "Modem Preset: %s", pn);
        lv_label_set_text(setupPresetLabel, buf);
    }
    if (setupIgnoreMqttLabel) {
        snprintf(buf, sizeof(buf), "Ignore MQTT: %s", config.lora.ignore_mqtt ? "ON" : "OFF");
        lv_label_set_text(setupIgnoreMqttLabel, buf);
    }
    if (setupOkMqttLabel) {
        snprintf(buf, sizeof(buf), "OK to MQTT: %s", config.lora.config_ok_to_mqtt ? "ON" : "OFF");
        lv_label_set_text(setupOkMqttLabel, buf);
    }
    if (setupLangLabel) {
        const char *ln = "English";
        for (int i = 0; i < LANG_COUNT; i++)
            if (LANG_TABLE[i].v == uiconfig.language)
                ln = LANG_TABLE[i].n;
        snprintf(buf, sizeof(buf), "Language: %s", ln);
        lv_label_set_text(setupLangLabel, buf);
    }
    if (setupTzLabel) {
        const char *zn = nullptr;
        for (int i = 0; i < TZ_COUNT; i++)
            if (!strncmp(config.device.tzdef, TZ_TABLE[i].v, sizeof(config.device.tzdef)))
                zn = TZ_TABLE[i].n;
        if (zn)
            snprintf(buf, sizeof(buf), "Timezone: %s", zn);
        else if (config.device.tzdef[0])
            snprintf(buf, sizeof(buf), "Timezone: %s", config.device.tzdef);
        else
            snprintf(buf, sizeof(buf), "Timezone: Not set");
        lv_label_set_text(setupTzLabel, buf);
    }
    if (setupGpsModeLabel) {
        snprintf(buf, sizeof(buf), "GPS: %s",
                 config.position.gps_mode == meshtastic_Config_PositionConfig_GpsMode_ENABLED
                     ? "ON"
                     : (config.position.gps_mode == meshtastic_Config_PositionConfig_GpsMode_NOT_PRESENT
                            ? "OFF"
                            : "Disabled"));
        lv_label_set_text(setupGpsModeLabel, buf);
    }
    if (setupBrightLabel) {
        uint8_t b = uiconfig.screen_brightness ? uiconfig.screen_brightness : 153;
        snprintf(buf, sizeof(buf), "Brightness: %u%%", (unsigned)(b * 100 / 255));
        lv_label_set_text(setupBrightLabel, buf);
    }
    if (setupAlertsLabel)
        lv_label_set_text(setupAlertsLabel, uiconfig.alert_enabled ? "Alerts: ON" : "Alerts: OFF");
    if (setupWakeLabel)
        lv_label_set_text(setupWakeLabel, wakeTextOn() ? "Wake on New Text: ON" : "Wake on New Text: OFF");
    if (setupRingLabel) {
        snprintf(buf, sizeof(buf), "Ring Tone: %u", (unsigned)uiconfig.ring_tone_id);
        lv_label_set_text(setupRingLabel, buf);
    }
    if (setupScrLockLabel)
        lv_label_set_text(setupScrLockLabel, uiconfig.screen_lock ? "Screen Lock: ON" : "Screen Lock: OFF");
    if (setupSetLockLabel)
        lv_label_set_text(setupSetLockLabel, uiconfig.settings_lock ? "Settings Lock: ON" : "Settings Lock: OFF");
    if (setupAppsLabel) {
        int upd = Expansions::updateCount();
        if (upd)
            snprintf(buf, sizeof(buf), "Expansion Apps: %d update%s", upd, upd == 1 ? "" : "s");
        else
            snprintf(buf, sizeof(buf), "Expansion Apps");
        lv_label_set_text(setupAppsLabel, buf);
    }
    // Position & GPS readout: the radio's own effective per-channel
    // setting, read live from the channel store (absent
    // module_settings = share none). Precision is edited per channel
    // in SETUP > Rooms (channel editor), the console, or the app.
    if (setupGpsLabel) {
        char g[384];
        int o = snprintf(g, sizeof(g), "GPS Sharing (Per Channel):");
        for (int i = 0; i < 8; i++) {
            const auto &ch = channels.getByIndex(i);
            if (i > 0 && ch.role == meshtastic_Channel_Role_DISABLED)
                continue;
            uint32_t prec = ch.settings.has_module_settings ? ch.settings.module_settings.position_precision : 0;
            char nm[24], pl[40];
            channelName((uint8_t)i, nm, sizeof(nm));
            gpsPrecLabel(prec, pl, sizeof(pl));
            o += snprintf(g + o, sizeof(g) - (size_t)o, "\nCH%u %.20s: %s", i, nm, pl);
        }
        lv_label_set_text(setupGpsLabel, g);
    }
    auto *m = mod();
#ifdef OUTPOST_VERSION
    snprintf(buf, sizeof(buf), "OUTPOST v%s\nProfile: %s",
             OUTPOST_VERSION, (m && m->hasStoredProfile()) ? "stored on this radio" : "not stored");
#else
    snprintf(buf, sizeof(buf), "OUTPOST (dev build)\nProfile: %s",
             (m && m->hasStoredProfile()) ? "stored on this radio" : "not stored");
#endif
    lv_label_set_text(aboutLabel, buf);
}

void onOwnerApply(lv_event_t *)
{
    if (!nodeDB)
        return;
    // Mirrors AdminModule::handleSetOwner: edit the owner struct, refresh
    // the owner broadcast, then persist DEVICESTATE + NODEDATABASE.
    const char *ln = lv_textarea_get_text(taOwnerLong);
    const char *sn = lv_textarea_get_text(taOwnerShort);
    bool changed = false;
    if (ln && *ln) {
        strncpy(owner.long_name, ln, sizeof(owner.long_name) - 1);
        owner.long_name[sizeof(owner.long_name) - 1] = '\0';
        changed = true;
    }
    if (sn && *sn) {
        strncpy(owner.short_name, sn, sizeof(owner.short_name) - 1);
        owner.short_name[sizeof(owner.short_name) - 1] = '\0';
        changed = true;
    }
    if (changed) {
        snprintf(owner.id, sizeof(owner.id), "!%08x", nodeDB->getNodeNum());
        // 0.9.18: the owner commit (reloadOwner + segment persist)
        // rides the cfg queue like every other SETUP save.
        auto *m = mod();
        if (!m || !m->queueCfgOwnerApply()) {
            if (service) {
                service->reloadOwner(true);
                service->reloadConfig(SEGMENT_DEVICESTATE | SEGMENT_NODEDATABASE);
            }
        }
    }
}

void onRegionSet(lv_event_t *)
{
    if (config.lora.region != meshtastic_Config_LoRaConfig_RegionCode_UNSET)
        return; // recovery-only: an already-set region is never changed here
    config.lora.region = meshtastic_Config_LoRaConfig_RegionCode_US;
    uiCfgReload(SEGMENT_CONFIG, 2000);
    refreshSetupLabels();
}

// Bluetooth applies at boot, so a toggle schedules a deliberate reboot
// 2 s out — which on its own reads as a crash. This notice screen is the
// last thing the user sees before the restart (0.9.11).
void buildBtNotice()
{
    sBtNotice = lv_obj_create(NULL);
    styleScreen(sBtNotice);
    lv_obj_t *t = mkLabel(sBtNotice, "BLUETOOTH", 10, 64, 300, cAccent(), &lv_font_montserrat_16);
    lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    btNoticeLabel = mkLabel(sBtNotice, "", 10, 96, 300, cText(), &lv_font_montserrat_16);
    lv_obj_set_style_text_align(btNoticeLabel, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_t *s = mkLabel(sBtNotice, "The deck restarts in a moment.", 10, 128, 300, cDim());
    lv_obj_set_style_text_align(s, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
}

void showBtNotice(bool on)
{
    if (!sBtNotice)
        buildBtNotice();
    lv_obj_set_style_bg_color(sBtNotice, lv_color_hex(cBg()), LV_PART_MAIN);
    lv_label_set_text(btNoticeLabel, on ? "ON \xe2\x80\x94 restarting to apply" : "OFF \xe2\x80\x94 restarting to apply");
    lv_screen_load_anim(sBtNotice, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

void showBtNoticeMsg(const char *msg)
{
    if (!sBtNotice)
        buildBtNotice();
    lv_obj_set_style_bg_color(sBtNotice, lv_color_hex(cBg()), LV_PART_MAIN);
    lv_label_set_text(btNoticeLabel, msg);
    lv_screen_load_anim(sBtNotice, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// Bluetooth pairing controls (0.9.23, Nov 14 gap): Pairing Mode +
// Fixed PIN lived only in the console. Both are boot-applied, so —
// exactly like the BT toggle — a change commits and arms the
// deliberate reboot, with the notice screen up first.
void onPairCycle(lv_event_t *)
{
    auto mode = config.bluetooth.mode;
    mode = mode == meshtastic_Config_BluetoothConfig_PairingMode_NO_PIN
               ? meshtastic_Config_BluetoothConfig_PairingMode_RANDOM_PIN
               : mode == meshtastic_Config_BluetoothConfig_PairingMode_RANDOM_PIN
                     ? meshtastic_Config_BluetoothConfig_PairingMode_FIXED_PIN
                     : meshtastic_Config_BluetoothConfig_PairingMode_NO_PIN;
    config.bluetooth.mode = mode;
    uiCfgReload(SEGMENT_CONFIG, 2000);
    refreshSetupLabels();
    showBtNoticeMsg("Pairing mode \xe2\x80\x94 restarting to apply");
}

void onBtPinApply(lv_event_t *)
{
    const char *t = taBtPin ? lv_textarea_get_text(taBtPin) : "";
    char *end = nullptr;
    unsigned long v = strtoul(t ? t : "", &end, 10);
    if (!end || end == t || v > 999999) {
        lv_label_set_text(btPinNote, "Enter a PIN of up to 6 digits.");
        return;
    }
    config.bluetooth.fixed_pin = (uint32_t)v;
    config.bluetooth.mode = meshtastic_Config_BluetoothConfig_PairingMode_FIXED_PIN;
    uiCfgReload(SEGMENT_CONFIG, 2000);
    showBtNoticeMsg("Pairing PIN \xe2\x80\x94 restarting to apply");
}

void buildBtPin()
{
    sBtPin = lv_obj_create(NULL);
    styleScreen(sBtPin);
    mkLabel(sBtPin, "PAIRING PIN", 10, 6, 220, cAccent(), &lv_font_montserrat_16);
    lv_obj_t *bBack = mkButton(sBtPin, "Back", 226, 4, 84, 28,
                               [](lv_event_t *) { showSetup(); }, nullptr, cPanel(), cText());
    mkLabel(sBtPin, "Fixed PIN (up to 6 digits). Pairing mode becomes Fixed PIN.", 10, 44, 300, cText(),
            &lv_font_montserrat_12);
    taBtPin = lv_textarea_create(sBtPin);
    kbAttach(taBtPin);
    lv_obj_set_pos(taBtPin, 10, 84);
    lv_obj_set_size(taBtPin, 300, 34);
    lv_textarea_set_one_line(taBtPin, true);
    lv_textarea_set_max_length(taBtPin, 6);
    lv_textarea_set_accepted_chars(taBtPin, "0123456789");
    lv_obj_t *bApply = mkButton(sBtPin, "Apply", 10, 128, 300, 32, onBtPinApply, nullptr, cAccent(), 0xff000000);
    btPinNote = mkLabel(sBtPin, "", 10, 170, 300, cDim(), &lv_font_montserrat_12);
    lv_obj_t *navObjs[] = {taBtPin, bApply, bBack};
    navRegister(sBtPin, navObjs, 3, taBtPin);
}

void showBtPin(lv_event_t *)
{
    if (!sBtPin)
        buildBtPin();
    lv_obj_set_style_bg_color(sBtPin, lv_color_hex(cBg()), LV_PART_MAIN);
    char cur[8];
    snprintf(cur, sizeof(cur), "%06lu", (unsigned long)config.bluetooth.fixed_pin);
    lv_textarea_set_text(taBtPin, cur);
    lv_label_set_text(btPinNote, "");
    lv_screen_load_anim(sBtPin, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

void onBtToggle(lv_event_t *)
{
    config.bluetooth.enabled = !config.bluetooth.enabled;
    uiCfgReload(SEGMENT_CONFIG, 2000); // 0.9.18: commit + reboot arm both ride the queue
    refreshSetupLabels();
    // Bluetooth is a BOOT-APPLIED setting on ESP32 (0.9.9 fix): the
    // NimBLE stack only ever comes up in setup(). Flipping the flag
    // live — the old behavior — left the firmware half-applied: the
    // next PowerFSM transition saw config.bluetooth.enabled and ran
    // setBluetoothEnable() → nimbleBluetooth->setup(), a runtime BT
    // controller bring-up the BT-off boot never prepared for, which
    // wedged the deck (field report on 0.9.7: toggle BT on → freeze).
    // Every stock toggle path (SystemCommandsModule, InkHUD) instead
    // persists the flag and schedules a reboot; mirror that, exactly
    // like onRegionSet above. The Setup footnote already tells the
    // user Bluetooth applies after reboot. (0.9.18: the reboot now arms
    // at the cfg drain, after the flag's commit completes — the notice
    // below is still the last thing on screen before the restart.)
    // Say so on screen before the restart lands (0.9.11) — an unexplained
    // reboot 2 s after a tap presents exactly like a crash.
    showBtNotice(config.bluetooth.enabled);
}

void onPosCycle(lv_event_t *)
{
    // Smart -> 60s -> 300s -> 900s -> Smart
    if (config.position.position_broadcast_smart_enabled) {
        config.position.position_broadcast_smart_enabled = false;
        config.position.position_broadcast_secs = 60;
    } else if (config.position.position_broadcast_secs <= 60) {
        config.position.position_broadcast_secs = 300;
    } else if (config.position.position_broadcast_secs <= 300) {
        config.position.position_broadcast_secs = 900;
    } else {
        config.position.position_broadcast_smart_enabled = true;
    }
    // DIAG915 (0.9.15): same bracket as onScrCycle. 0.9.18: the pair
    // now brackets the commit REQUEST — the save itself runs at the
    // cfg drain under DIAG918 cfg>/cfg<.
    LOG_INFO("DIAG915 pos> reloadConfig");
    uiCfgReload(SEGMENT_CONFIG);
    LOG_INFO("DIAG915 pos< queued");
    refreshSetupLabels();
}

void onScrCycle(lv_event_t *)
{
    // 0.9.23 item 10: 2.5-minute step inserted between 1 and 5 minutes.
    static const uint32_t vals[6] = {30, 60, 150, 300, 900, 0};
    int idx = 1; // default position (60s) if the current value is unusual
    for (int i = 0; i < 6; i++)
        if (vals[i] == config.display.screen_on_secs)
            idx = i;
    uint32_t oldSecs = config.display.screen_on_secs;
    config.display.screen_on_secs = vals[(idx + 1) % 6];
    // DIAG915 (0.9.15): the 0.9.14 Screen Off freeze died at/after this
    // tap, inside the synchronous save this bracket used to wrap.
    // 0.9.18: the save moved to the cfg drain (DIAG918 cfg>/cfg<);
    // the pair now brackets the commit request.
    LOG_INFO("DIAG915 scr> secs %u -> %u reloadConfig", oldSecs, config.display.screen_on_secs);
    uiCfgReload(SEGMENT_CONFIG);
    LOG_INFO("DIAG915 scr< queued");
    refreshSetupLabels();
}

void onReboot(lv_event_t *)
{
    rebootAtMsec = millis() + 2000;
}

void onSigWidgetToggle(lv_event_t *)
{
    Expansions::init();
    Expansions::setSignalWidgetOn(!Expansions::signalWidgetOn()); // RAM only since 0.9.18
    // The NVS persist rides the cfg queue; a queue failure falls back
    // to landing it right here.
    auto *m = mod();
    if (!m || !m->queueCfgPrefsSigWidget())
        Expansions::persistSignalWidgetOn();
    refreshSetupLabels();
}

void buildSetup()
{
    sSetup = lv_obj_create(NULL);
    styleScreen(sSetup);
    mkLabel(sSetup, "SETUP", 10, 6, 200, cAccent(), &lv_font_montserrat_16);
    lv_obj_t *body = lv_obj_create(sSetup);
    lv_obj_set_pos(body, 0, 28);
    lv_obj_set_size(body, 320, 176);
    lv_obj_set_style_bg_opa(body, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_opa(body, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(body, 0, LV_PART_MAIN);
    // Category list (0.9.24 reorganization): SETUP mirrors the
    // Android app's categories — one button per category, each
    // opening a submenu screen below. Channels, Rooms and Dashboard
    // open their existing management screens directly.
    int y = 2;
    lv_obj_t *bConn = mkButton(body, "Connections", 10, y, 300, 30, showCatConn, nullptr, cPanel(), cText());
    y += 36;
    lv_obj_t *bIdent = mkButton(body, "Identity and Role", 10, y, 300, 30, showCatIdent, nullptr, cPanel(), cText());
    y += 36;
    lv_obj_t *bDevice = mkButton(body, "Device and Behavior", 10, y, 300, 30, showCatDevice, nullptr, cPanel(), cText());
    y += 36;
    lv_obj_t *bChan = mkButton(body, "Channels", 10, y, 300, 30, showChanList, nullptr, cPanel(), cText());
    y += 36;
    lv_obj_t *bRooms = mkButton(body, "Rooms", 10, y, 300, 30,
                                [](lv_event_t *) { showRooms(); }, nullptr, cPanel(), cText());
    y += 36;
    lv_obj_t *bPos = mkButton(body, "Position and GPS", 10, y, 300, 30, showCatPos, nullptr, cPanel(), cText());
    y += 36;
    lv_obj_t *bDisp = mkButton(body, "Display and Units", 10, y, 300, 30, showCatDisp, nullptr, cPanel(), cText());
    y += 36;
    lv_obj_t *bPower = mkButton(body, "Power and Battery", 10, y, 300, 30, showCatPower, nullptr, cPanel(), cText());
    y += 36;
    lv_obj_t *bDash = mkButton(body, "Dashboard", 10, y, 300, 30, showDash, nullptr, cPanel(), cText());
    y += 36;
    lv_obj_t *bNode = mkButton(body, "Node Actions and Backup", 10, y, 300, 30, showCatNode, nullptr, cPanel(), cText());
    y += 36;
    lv_obj_t *bAbout = mkButton(body, "About", 10, y, 300, 30, showCatAbout, nullptr, cPanel(), cText());
    y += 36;
    // 0.9.26: Expansion Apps is its own category (promoted out of
    // Advanced Settings at the owner's direction). The label is
    // dynamic — refreshSetupLabels fills it via setupAppsLabel,
    // including the update count, exactly as the old Advanced row did.
    lv_obj_t *bApps = mkButton(body, "", 10, y, 300, 30, showApps, nullptr, cPanel(), cText());
    setupAppsLabel = lv_obj_get_child(bApps, 0);
    y += 36;
    lv_obj_t *bAdv = mkButton(body, "Advanced Settings", 10, y, 300, 30, showCatAdv, nullptr, cPanel(), cText());
    lv_obj_t *tabs[TAB_COUNT];
    buildTabBar(sSetup, TAB_SETUP, tabs);
    lv_obj_t *navObjs[] = {bConn, bIdent, bDevice, bChan,  bRooms, bPos,   bDisp,  bPower,
                           bDash, bNode,  bAbout,  bApps,  bAdv,   tabs[0], tabs[1], tabs[2],
                           tabs[3], tabs[4], tabs[5], tabs[6]};
    navRegister(sSetup, navObjs, 20, bConn);
    // Category screens build eagerly with SETUP: refreshSetupLabels
    // writes their row labels whenever SETUP is shown, so they must
    // exist whenever sSetup does (the pre-0.9.24 invariant).
    buildCatConn();
    buildCatIdent();
    buildCatDevice();
    buildCatPos();
    buildCatDisp();
    buildCatPower();
    buildCatNode();
    buildCatAdv();
    buildCatAbout();
}

// ---------- SETUP category screens (0.9.24) ----------
// Parity-style sub-screens: title, Back to the category list, a
// scrolling body of the same row buttons SETUP always had.
lv_obj_t *catBodyOf(lv_obj_t *scr, const char *title, lv_obj_t **backOut)
{
    styleScreen(scr);
    mkLabel(scr, title, 10, 6, 200, cAccent(), &lv_font_montserrat_16);
    lv_obj_t *bk = mkButton(scr, "Back", 226, 4, 84, 28,
                            [](lv_event_t *) { showSetup(); }, nullptr, cPanel(), cText());
    if (backOut)
        *backOut = bk;
    lv_obj_t *body = lv_obj_create(scr);
    lv_obj_set_pos(body, 0, 36);
    lv_obj_set_size(body, 320, 204);
    lv_obj_set_style_bg_opa(body, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_opa(body, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(body, 0, LV_PART_MAIN);
    return body;
}

void showCat(lv_obj_t *s)
{
    lv_obj_set_style_bg_color(s, lv_color_hex(cBg()), LV_PART_MAIN);
    refreshSetupLabels();
    lv_screen_load_anim(s, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

void buildCatConn()
{
    sCatConn = lv_obj_create(NULL);
    lv_obj_t *bk;
    lv_obj_t *body = catBodyOf(sCatConn, "CONNECTIONS", &bk);
    int y = 2;
    lv_obj_t *b = mkButton(body, "", 10, y, 300, 30, onBtToggle, nullptr, cPanel(), cText());
    setupBtLabel = lv_obj_get_child(b, 0);
    lv_obj_t *bBt = b;
    y += 36;
    // Pairing controls (0.9.23): mode cycle + fixed PIN editor. They
    // were touch-only in the flat SETUP (nav cap); this screen has
    // room, so they take nav focus here.
    b = mkButton(body, "", 10, y, 300, 30, onPairCycle, nullptr, cPanel(), cText());
    setupPairLabel = lv_obj_get_child(b, 0);
    lv_obj_t *bPair = b;
    y += 36;
    b = mkButton(body, "", 10, y, 300, 30, showBtPin, nullptr, cPanel(), cText());
    setupPinLabel = lv_obj_get_child(b, 0);
    lv_obj_t *bPin = b;
    y += 36;
    lv_obj_t *bWifi = mkButton(body, "Wi-Fi", 10, y, 300, 30, showWifi, nullptr, cPanel(), cText());
    lv_obj_t *navObjs[] = {bBt, bPair, bPin, bWifi, bk};
    navRegister(sCatConn, navObjs, 5, bBt);
}

void showCatConn(lv_event_t *) { showCat(sCatConn); }

void buildCatIdent()
{
    sCatIdent = lv_obj_create(NULL);
    lv_obj_t *bk;
    lv_obj_t *body = catBodyOf(sCatIdent, "IDENTITY AND ROLE", &bk);
    int y = 2;
    // Persistent labels above each field (0.9.6): a placeholder
    // vanishes once a value exists, leaving two anonymous boxes.
    mkLabel(body, "Long Name", 10, y, 300, cText(), &lv_font_montserrat_12);
    y += 14;
    taOwnerLong = lv_textarea_create(body);
    kbAttach(taOwnerLong);
    lv_obj_set_pos(taOwnerLong, 10, y);
    lv_obj_set_size(taOwnerLong, 300, 32);
    lv_textarea_set_one_line(taOwnerLong, true);
    lv_textarea_set_max_length(taOwnerLong, 36);
    y += 40;
    mkLabel(body, "Short Name (max 4)", 10, y, 300, cText(), &lv_font_montserrat_12);
    y += 14;
    taOwnerShort = lv_textarea_create(body);
    kbAttach(taOwnerShort);
    lv_obj_set_pos(taOwnerShort, 10, y);
    lv_obj_set_size(taOwnerShort, 300, 32);
    lv_textarea_set_one_line(taOwnerShort, true);
    lv_textarea_set_max_length(taOwnerShort, 4);
    y += 40;
    lv_obj_t *bApply = mkButton(body, "Apply", 10, y, 300, 32, onOwnerApply, nullptr, cAccent(), 0xff000000);
    y += 38;
    // Node Role (0.9.16): the clients' Scout/Sentinel/Drifter/Rover/
    // Homestead picker as a stage-then-Apply cycler (0.9.19).
    lv_obj_t *b = mkButton(body, "", 10, y, 300, 30, onRoleCycle, nullptr, cPanel(), cText());
    setupRoleLabel = lv_obj_get_child(b, 0);
    lv_obj_t *bRole = b;
    setupRoleBtn = b;
    setupRoleApplyBtn = mkButton(body, "Apply Role", 214, y, 96, 30, onRoleApply, nullptr, cAccent(), 0xff000000);
    lv_obj_add_flag(setupRoleApplyBtn, LV_OBJ_FLAG_HIDDEN);
    lv_obj_t *navObjs[] = {taOwnerLong, taOwnerShort, bApply, bRole, setupRoleApplyBtn, bk};
    navRegister(sCatIdent, navObjs, 6, taOwnerLong);
}

void showCatIdent(lv_event_t *) { showCat(sCatIdent); }

void buildCatDevice()
{
    sCatDevice = lv_obj_create(NULL);
    lv_obj_t *bk;
    lv_obj_t *body = catBodyOf(sCatDevice, "DEVICE AND BEHAVIOR", &bk);
    int y = 2;
    // Wake on New Text (0.9.21).
    lv_obj_t *b = mkButton(body, "", 10, y, 300, 30, onWakeToggle, nullptr, cPanel(), cText());
    setupWakeLabel = lv_obj_get_child(b, 0);
    lv_obj_t *bWake = b;
    y += 36;
    b = mkButton(body, "", 10, y, 300, 30, onAlertsToggle, nullptr, cPanel(), cText());
    setupAlertsLabel = lv_obj_get_child(b, 0);
    lv_obj_t *bAlerts = b;
    y += 36;
    b = mkButton(body, "", 10, y, 300, 30, onRingCycle, nullptr, cPanel(), cText());
    setupRingLabel = lv_obj_get_child(b, 0);
    lv_obj_t *bRing = b;
    y += 36;
    b = mkButton(body, "", 10, y, 300, 30, onLangCycle, nullptr, cPanel(), cText());
    setupLangLabel = lv_obj_get_child(b, 0);
    lv_obj_t *bLang = b;
    y += 36;
    b = mkButton(body, "", 10, y, 300, 30, onTzCycle, nullptr, cPanel(), cText());
    setupTzLabel = lv_obj_get_child(b, 0);
    lv_obj_t *bTz = b;
    y += 36;
    // Screen-lock PIN cluster (stock settings_lock family).
    b = mkButton(body, "", 10, y, 300, 30, onScrLockToggle, nullptr, cPanel(), cText());
    setupScrLockLabel = lv_obj_get_child(b, 0);
    lv_obj_t *bScrLock = b;
    y += 36;
    b = mkButton(body, "", 10, y, 300, 30, onSetLockToggle, nullptr, cPanel(), cText());
    setupSetLockLabel = lv_obj_get_child(b, 0);
    lv_obj_t *bSetLock = b;
    y += 36;
    lv_obj_t *bPin = mkButton(body, "Set PIN", 10, y, 300, 30, showPinSet, nullptr, cPanel(), cText());
    y += 36;
    lv_obj_t *bLockNow = mkButton(body, "Lock Now", 10, y, 300, 30, onLockNow, nullptr, cPanel(), cText());
    lv_obj_t *navObjs[] = {bWake, bAlerts, bRing, bLang, bTz, bScrLock, bSetLock, bPin, bLockNow, bk};
    navRegister(sCatDevice, navObjs, 10, bWake);
}

void showCatDevice(lv_event_t *) { showCat(sCatDevice); }

void buildCatPos()
{
    sCatPos = lv_obj_create(NULL);
    lv_obj_t *bk;
    lv_obj_t *body = catBodyOf(sCatPos, "POSITION AND GPS", &bk);
    int y = 2;
    lv_obj_t *b = mkButton(body, "", 10, y, 300, 30, onGpsToggle, nullptr, cPanel(), cText());
    setupGpsModeLabel = lv_obj_get_child(b, 0);
    lv_obj_t *bGps = b;
    y += 36;
    b = mkButton(body, "", 10, y, 300, 30, onPosCycle, nullptr, cPanel(), cText());
    setupPosLabel = lv_obj_get_child(b, 0);
    lv_obj_t *bPos = b;
    y += 36;
    lv_obj_t *bFixed = mkButton(body, "Fixed Position", 10, y, 300, 30, showFixedPos, nullptr, cPanel(), cText());
    y += 36;
    // Per-channel GPS sharing readout: last element on this screen,
    // so its variable height needs no tail layout (0.9.24).
    setupGpsLabel = mkLabel(body, "", 10, y, 300, cDim(), &lv_font_montserrat_12);
    lv_label_set_long_mode(setupGpsLabel, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_t *navObjs[] = {bGps, bPos, bFixed, bk};
    navRegister(sCatPos, navObjs, 4, bGps);
}

void showCatPos(lv_event_t *) { showCat(sCatPos); }

void buildCatDisp()
{
    sCatDisp = lv_obj_create(NULL);
    lv_obj_t *bk;
    lv_obj_t *body = catBodyOf(sCatDisp, "DISPLAY AND UNITS", &bk);
    int y = 2;
    lv_obj_t *b = mkButton(body, "", 10, y, 300, 30, onScrCycle, nullptr, cPanel(), cText());
    setupScrLabel = lv_obj_get_child(b, 0);
    lv_obj_t *bScr = b;
    y += 36;
    b = mkButton(body, "", 10, y, 300, 30, toggleNight, nullptr, cPanel(), cText());
    setupNightLabel = lv_obj_get_child(b, 0);
    lv_obj_t *bNight = b;
    y += 36;
    b = mkButton(body, "", 10, y, 300, 30, onSigWidgetToggle, nullptr, cPanel(), cText());
    setupSigLabel = lv_obj_get_child(b, 0);
    lv_obj_t *bSig = b;
    y += 36;
    b = mkButton(body, "", 10, y, 300, 30, onBrightCycle, nullptr, cPanel(), cText());
    setupBrightLabel = lv_obj_get_child(b, 0);
    lv_obj_t *bBright = b;
    y += 36;
    // Touch Calibration (0.9.16): fits a stored correction over the
    // shipped affine; Reset to Default on that screen restores it.
    lv_obj_t *bTouchCal = mkButton(body, "Touch Calibration", 10, y, 300, 30, showTouchCal, nullptr, cPanel(), cText());
    lv_obj_t *navObjs[] = {bScr, bNight, bSig, bBright, bTouchCal, bk};
    navRegister(sCatDisp, navObjs, 6, bScr);
}

void showCatDisp(lv_event_t *) { showCat(sCatDisp); }

void refreshPower()
{
    if (!powerLabel)
        return;
    char buf[200];
    if (powerStatus && powerStatus->getHasBattery()) {
        int mv = powerStatus->getBatteryVoltageMv();
        snprintf(buf, sizeof(buf), "Battery: %u%%\nVoltage: %d.%02d V%s",
                 (unsigned)clampBatt(powerStatus->getBatteryChargePercent()), mv / 1000, (mv % 1000) / 10,
                 powerStatus->getIsCharging() ? "\nCharging" : (powerStatus->getHasUSB() ? "\nOn USB power" : ""));
    } else {
        snprintf(buf, sizeof(buf), "No battery telemetry on this device.");
    }
    lv_label_set_text(powerLabel, buf);
    if (powerSaveLabel) {
        char pbuf[48];
        snprintf(pbuf, sizeof(pbuf), "Power Saving: %s", config.power.is_power_saving ? "ON" : "OFF");
        lv_label_set_text(powerSaveLabel, pbuf);
    }
}

void onPowerSavingToggle(lv_event_t *)
{
    // 0.9.30: the deck's own Power Saving control. Until now this page
    // was status-only, so the 2026-11-18 green-screen fix (a saved
    // is_power_saving=true the owner believed was OFF) had to be
    // applied from a PC over USB. The write rides the same queued
    // reloadConfig path as every other SETUP write; PowerFSM arms its
    // light-sleep transitions at boot, so the new value takes effect
    // after a reboot.
    config.power.is_power_saving = !config.power.is_power_saving;
    LOG_INFO("PWR930 pwr> is_power_saving -> %d reloadConfig", config.power.is_power_saving ? 1 : 0);
    uiCfgReload(SEGMENT_CONFIG);
    LOG_INFO("PWR930 pwr< queued");
    refreshPower();
}

void buildCatPower()
{
    sCatPower = lv_obj_create(NULL);
    lv_obj_t *bk;
    lv_obj_t *body = catBodyOf(sCatPower, "POWER AND BATTERY", &bk);
    // Live battery readout (0.9.24), refreshed on every show; the
    // Power Saving toggle joined it in 0.9.30 (see onPowerSavingToggle).
    powerLabel = mkLabel(body, "", 10, 2, 300, cText(), &lv_font_montserrat_12);
    lv_label_set_long_mode(powerLabel, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_t *bPs = mkButton(body, "", 10, 58, 300, 30, onPowerSavingToggle, nullptr, cPanel(), cText());
    powerSaveLabel = lv_obj_get_child(bPs, 0);
    lv_obj_t *note = mkLabel(body,
                             "Power Saving lets the radio light-sleep while idle. On this hardware that "
                             "sleep path is what green-screened the deck on battery — leave it OFF unless "
                             "you need it. A change takes effect after a reboot.",
                             10, 96, 300, cDim(), &lv_font_montserrat_12);
    lv_label_set_long_mode(note, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_t *navObjs[] = {bPs, bk};
    navRegister(sCatPower, navObjs, 2, bPs);
}

void showCatPower(lv_event_t *)
{
    refreshPower();
    showCat(sCatPower);
}

void buildCatNode()
{
    sCatNode = lv_obj_create(NULL);
    lv_obj_t *bk;
    lv_obj_t *body = catBodyOf(sCatNode, "NODE ACTIONS AND BACKUP", &bk);
    int y = 2;
    lv_obj_t *bReboot = mkButton(body, "Reboot Radio", 10, y, 300, 30, onReboot, nullptr, cPanel(), cRed());
    y += 36;
    lv_obj_t *bShutdown = mkButton(body, "Shutdown", 10, y, 300, 30, onShutdown, nullptr, cPanel(), cRed());
    y += 36;
    lv_obj_t *bReset = mkButton(body, "Reset Options", 10, y, 300, 30, showResetScr, nullptr, cPanel(), cText());
    y += 36;
    lv_obj_t *b = mkButton(body, "Backup to SD Card", 10, y, 300, 30, onBackupSd, nullptr, cPanel(), cText());
    setupBackupLabel = lv_obj_get_child(b, 0);
    lv_obj_t *bBackup = b;
    y += 36;
    b = mkButton(body, "Restore from SD Card", 10, y, 300, 30, onRestoreSd, nullptr, cPanel(), cText());
    setupRestoreLabel = lv_obj_get_child(b, 0);
    lv_obj_t *bRestore = b;
    y += 36;
    lv_obj_t *note = mkLabel(body, "Region, Bluetooth, Wi-Fi, role, and preset apply after reboot.",
                             10, y, 300, cDim(), &lv_font_montserrat_12);
    lv_label_set_long_mode(note, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_t *navObjs[] = {bReboot, bShutdown, bReset, bBackup, bRestore, bk};
    navRegister(sCatNode, navObjs, 6, bReboot);
}

void showCatNode(lv_event_t *) { showCat(sCatNode); }

void buildCatAdv()
{
    sCatAdv = lv_obj_create(NULL);
    lv_obj_t *bk;
    lv_obj_t *body = catBodyOf(sCatAdv, "ADVANCED SETTINGS", &bk);
    int y = 2;
    // Deep/rare radio settings live here (0.9.24): region and the
    // modem preset moved out of the everyday categories. 0.9.28: the
    // two LoRa MQTT flags join them; the row stride tightens to 33 so
    // all six rows fit the 204 px body without scrolling.
    lv_obj_t *b = mkButton(body, "", 10, y, 300, 30, onRegionSet, nullptr, cPanel(), cText());
    setupRegionLabel = lv_obj_get_child(b, 0);
    lv_obj_t *bRegion = b;
    y += 33;
    b = mkButton(body, "", 10, y, 300, 30, onPresetCycle, nullptr, cPanel(), cText());
    setupPresetLabel = lv_obj_get_child(b, 0);
    lv_obj_t *bPreset = b;
    y += 33;
    b = mkButton(body, "", 10, y, 300, 30, onIgnoreMqttToggle, nullptr, cPanel(), cText());
    setupIgnoreMqttLabel = lv_obj_get_child(b, 0);
    lv_obj_t *bIgnMqtt = b;
    y += 33;
    b = mkButton(body, "", 10, y, 300, 30, onOkMqttToggle, nullptr, cPanel(), cText());
    setupOkMqttLabel = lv_obj_get_child(b, 0);
    lv_obj_t *bOkMqtt = b;
    y += 33;
    lv_obj_t *bTools = mkButton(body, "Tools", 10, y, 300, 30, showTools, nullptr, cPanel(), cText());
    y += 33;
    lv_obj_t *bAdv = mkButton(body, "Advanced Settings", 10, y, 300, 30, showAdvList, nullptr, cPanel(), cText());
    // 0.9.26: the Expansion Apps row that lived here moved to its own
    // SETUP category (buildSetup); setupAppsLabel now belongs to that
    // button. One home only.
    lv_obj_t *navObjs[] = {bRegion, bPreset, bIgnMqtt, bOkMqtt, bTools, bAdv, bk};
    navRegister(sCatAdv, navObjs, 7, bRegion);
}

void showCatAdv(lv_event_t *) { showCat(sCatAdv); }

void buildCatAbout()
{
    sCatAbout = lv_obj_create(NULL);
    lv_obj_t *bk;
    lv_obj_t *body = catBodyOf(sCatAbout, "ABOUT", &bk);
    aboutLabel = mkLabel(body, "", 10, 2, 300, cText(), &lv_font_montserrat_12);
    lv_label_set_long_mode(aboutLabel, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_t *navObjs[] = {bk};
    navRegister(sCatAbout, navObjs, 1, bk);
}

void showCatAbout(lv_event_t *) { showCat(sCatAbout); }

void showPinGate(); // PIN entry that continues into SETUP (defined with the lock screens)

void showSetup()
{
    // Settings lock (0.9.16, stock settings_lock): SETUP is PIN-gated
    // until a correct PIN is entered once this boot.
    if (uiconfig.settings_lock && uiconfig.pin_code != 0 && !sessionUnlocked) {
        showPinGate();
        return;
    }
    Expansions::init(); // badge counts + widget state read live below
    if (!sSetup)
        buildSetup();
    stagedRole = -1; // entering SETUP discards any staged role (0.9.19)
    lv_obj_set_style_bg_color(sSetup, lv_color_hex(cBg()), LV_PART_MAIN);
    lv_textarea_set_text(taOwnerLong, owner.long_name);
    lv_textarea_set_text(taOwnerShort, owner.short_name);
    refreshSetupLabels();
    lv_screen_load_anim(sSetup, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ---------- Home dashboard prefs (0.9.24) ----------
// The app's dashboard model (0.9.45) ported to the deck: every Home
// block has a Show flag and a place in the display order, persisted in
// the "outpost" NVS namespace (dash_ord = block ids in order, dash_off
// = hidden bitmask). Defaults reproduce the pre-0.9.24 layout exactly.
// The write rides the module cfg queue like the other UI micro-prefs,
// with the direct write as the queue-full / no-module fallback.
enum : uint8_t { DASH_ROOM, DASH_NOTICE, DASH_TILES1, DASH_TILES2, DASH_DECK, DASH_N };
const char *const DASH_NAMES[DASH_N] = {"Current Room", "Unread Notice", "Quick Actions", "More Actions", "Status Deck"};
uint8_t dashOrder[DASH_N] = {DASH_ROOM, DASH_NOTICE, DASH_TILES1, DASH_TILES2, DASH_DECK};
uint8_t dashOffMask = 0;
bool dashReady = false;

void dashLoad()
{
    if (dashReady)
        return;
    dashReady = true;
#if defined(ARCH_ESP32)
    OutpostPrefs p;
    if (p.begin("outpost", true)) {
        char ord[8] = "";
        p.getString("dash_ord", ord, sizeof(ord));
        dashOffMask = p.getUChar("dash_off", 0);
        p.end();
        bool seen[DASH_N] = {};
        bool ok = strlen(ord) == DASH_N;
        for (int i = 0; ok && i < DASH_N; i++) {
            int d = ord[i] - '0';
            if (d < 0 || d >= DASH_N || seen[d])
                ok = false;
            else {
                seen[d] = true;
                dashOrder[i] = (uint8_t)d;
            }
        }
        if (!ok)
            for (int i = 0; i < DASH_N; i++)
                dashOrder[i] = (uint8_t)i;
    }
#endif
}

void dashSave()
{
    char ord[DASH_N + 1];
    for (int i = 0; i < DASH_N; i++)
        ord[i] = (char)('0' + dashOrder[i]);
    ord[DASH_N] = '\0';
    auto *nm = OverlandModule::instance;
    if (!nm || !nm->queueCfgPrefsDash(ord, dashOffMask)) {
#if defined(ARCH_ESP32)
        OutpostPrefs p;
        if (p.begin("outpost", false)) {
            p.putString("dash_ord", ord);
            p.putUChar("dash_off", dashOffMask);
            p.end();
        }
#endif
    }
}

// ---------- stock parity screens (0.9.16) ----------
// The screens SETUP's new rows open: Wi-Fi, Fixed Position, Reset
// Options, Channels (+ editor + QR), Direct Message, Tools, Advanced
// module settings, PIN/Lock, and touch recalibration. All follow the
// house rules: pre-fill the radio's real current values, write through
// the firmware's own save paths, confirm destructive actions twice.

// Small standard-base64 codec for the channel key field (the channel
// editor shows and accepts the key exactly as the clients do).
const char B64C[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
int b64Encode(const uint8_t *in, size_t len, char *out, size_t cap)
{
    size_t o = 0;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16;
        if (i + 1 < len)
            v |= (uint32_t)in[i + 1] << 8;
        if (i + 2 < len)
            v |= in[i + 2];
        int n = (int)((len - i) >= 3 ? 4 : (len - i) + 1);
        for (int k = 0; k < 4; k++) {
            if (o + 1 >= cap)
                return -1;
            out[o++] = k < n ? B64C[(v >> (18 - 6 * k)) & 63] : '=';
        }
    }
    if (o >= cap)
        return -1;
    out[o] = '\0';
    return (int)o;
}

int b64Decode(const char *in, uint8_t *out, size_t cap)
{
    size_t o = 0;
    uint32_t acc = 0;
    int nacc = 0;
    for (const char *p = in; *p; p++) {
        if (*p == '=')
            break;
        const char *hit = strchr(B64C, *p);
        if (!hit) {
            if (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')
                continue;
            return -1;
        }
        acc = (acc << 6) | (uint32_t)(hit - B64C);
        nacc += 6;
        if (nacc >= 8) {
            nacc -= 8;
            if (o >= cap)
                return -1;
            out[o++] = (uint8_t)(acc >> nacc);
        }
    }
    return (int)o;
}

// ----- Dashboard (0.9.24) -----
lv_obj_t *sDash = nullptr, *dashBody = nullptr, *dashBackBtn = nullptr;
lv_obj_t *dashRowObjs[16] = {};
uint8_t dashRowN = 0;

void refreshDashRows()
{
    if (!dashBody)
        return;
    dashLoad();
    lv_obj_clean(dashBody);
    dashRowN = 0;
    auto reg = [&](lv_obj_t *o) {
        if (o && dashRowN < 16)
            dashRowObjs[dashRowN++] = o;
    };
    reg(dashBackBtn);
    int y = 2;
    for (int i = 0; i < DASH_N; i++) {
        uint8_t id = dashOrder[i];
        bool off = (dashOffMask & (1 << id)) != 0;
        mkLabel(dashBody, DASH_NAMES[id], 10, y + 8, 148, off ? cDim() : cText(), &lv_font_montserrat_12);
        lv_obj_t *bT = mkButton(dashBody, off ? "Hidden" : "Shown", 162, y, 62, 32,
                                [](lv_event_t *e) {
                                    uint8_t bid = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
                                    dashOffMask ^= (1 << bid);
                                    dashSave();
                                    layoutHomeBlocks();
                                    refreshDashRows();
                                },
                                (void *)(uintptr_t)id, cPanel(), cText());
        lv_obj_set_style_text_font(lv_obj_get_child(bT, 0), &lv_font_montserrat_12, LV_PART_MAIN);
        auto moveCb = [](lv_event_t *e) {
            uintptr_t v = (uintptr_t)lv_event_get_user_data(e);
            uint8_t bid = (uint8_t)(v & 0x7F);
            int dir = (v & 0x80) ? 1 : -1;
            int pos = -1;
            for (int k = 0; k < DASH_N; k++)
                if (dashOrder[k] == bid)
                    pos = k;
            int np = pos + dir;
            if (pos < 0 || np < 0 || np >= DASH_N)
                return;
            uint8_t tmp = dashOrder[pos];
            dashOrder[pos] = dashOrder[np];
            dashOrder[np] = tmp;
            dashSave();
            layoutHomeBlocks();
            refreshDashRows();
        };
        lv_obj_t *bU = mkButton(dashBody, "Up", 230, y, 38, 32, moveCb, (void *)(uintptr_t)id, cPanel(), cText());
        lv_obj_t *bD = mkButton(dashBody, "Dn", 272, y, 38, 32, moveCb, (void *)(uintptr_t)(id | 0x80), cPanel(),
                                cText());
        lv_obj_set_style_text_font(lv_obj_get_child(bU, 0), &lv_font_montserrat_12, LV_PART_MAIN);
        lv_obj_set_style_text_font(lv_obj_get_child(bD, 0), &lv_font_montserrat_12, LV_PART_MAIN);
        reg(bT);
        reg(bU);
        reg(bD);
        y += 38;
    }
    navRegister(sDash, dashRowObjs, dashRowN, dashBackBtn);
}

void buildDash()
{
    sDash = lv_obj_create(NULL);
    styleScreen(sDash);
    mkLabel(sDash, "DASHBOARD", 10, 6, 200, cAccent(), &lv_font_montserrat_16);
    dashBackBtn = mkButton(sDash, "Back", 226, 4, 84, 28,
                           [](lv_event_t *) { showSetup(); }, nullptr, cPanel(), cText());
    mkLabel(sDash, "What shows on Home, and in what order. Changes apply at once.", 10, 38, 300, cDim(),
            &lv_font_montserrat_12);
    dashBody = lv_obj_create(sDash);
    lv_obj_set_pos(dashBody, 0, 58);
    lv_obj_set_size(dashBody, 320, 146);
    lv_obj_set_style_bg_opa(dashBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_opa(dashBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(dashBody, 0, LV_PART_MAIN);
    refreshDashRows();
}

void showDash(lv_event_t *)
{
    if (!sDash)
        buildDash();
    lv_obj_set_style_bg_color(sDash, lv_color_hex(cBg()), LV_PART_MAIN);
    refreshDashRows();
    lv_screen_load_anim(sDash, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ----- Wi-Fi -----
lv_obj_t *sWifi = nullptr, *taWifiSsid = nullptr, *taWifiPsk = nullptr;
lv_obj_t *wifiStateLabel = nullptr, *wifiNote = nullptr;
bool wifiStageEnabled = false;

void refreshWifi()
{
    if (wifiStateLabel)
        lv_label_set_text(wifiStateLabel, wifiStageEnabled ? "Wi-Fi: ON" : "Wi-Fi: OFF");
}

void onWifiToggle(lv_event_t *)
{
    wifiStageEnabled = !wifiStageEnabled;
    refreshWifi();
}

void onWifiApply(lv_event_t *)
{
    const char *ssid = lv_textarea_get_text(taWifiSsid);
    const char *psk = lv_textarea_get_text(taWifiPsk);
    strlcpy(config.network.wifi_ssid, ssid ? ssid : "", sizeof(config.network.wifi_ssid));
    strlcpy(config.network.wifi_psk, psk ? psk : "", sizeof(config.network.wifi_psk));
    config.network.wifi_enabled = wifiStageEnabled;
    // 0.9.18: staged wording — the commit (and the reboot it arms)
    // land at the cfg drain, not on this tap.
    uiCfgReload(SEGMENT_CONFIG, 3000);
    lv_label_set_text(wifiNote, "Saving. Wi-Fi applies after reboot.");
}

void buildWifi()
{
    sWifi = lv_obj_create(NULL);
    styleScreen(sWifi);
    mkLabel(sWifi, "WI-FI", 10, 6, 200, cAccent(), &lv_font_montserrat_16);
    lv_obj_t *bBack = mkButton(sWifi, "Back", 226, 4, 84, 28,
                               [](lv_event_t *) { showSetup(); }, nullptr, cPanel(), cText());
    mkLabel(sWifi, "Network Name (SSID)", 10, 40, 300, cText(), &lv_font_montserrat_12);
    taWifiSsid = lv_textarea_create(sWifi);
    kbAttach(taWifiSsid);
    lv_obj_set_pos(taWifiSsid, 10, 56);
    lv_obj_set_size(taWifiSsid, 300, 32);
    lv_textarea_set_one_line(taWifiSsid, true);
    lv_textarea_set_max_length(taWifiSsid, 32);
    mkLabel(sWifi, "Password", 10, 96, 300, cText(), &lv_font_montserrat_12);
    taWifiPsk = lv_textarea_create(sWifi);
    kbAttach(taWifiPsk);
    lv_obj_set_pos(taWifiPsk, 10, 112);
    lv_obj_set_size(taWifiPsk, 300, 32);
    lv_textarea_set_one_line(taWifiPsk, true);
    lv_textarea_set_max_length(taWifiPsk, 63);
    lv_obj_t *bTgl = mkButton(sWifi, "", 10, 152, 145, 32, onWifiToggle, nullptr, cPanel(), cText());
    wifiStateLabel = lv_obj_get_child(bTgl, 0);
    lv_obj_t *bApply = mkButton(sWifi, "Apply", 165, 152, 145, 32, onWifiApply, nullptr, cAccent(), 0xff000000);
    wifiNote = mkLabel(sWifi, "", 10, 190, 300, cDim(), &lv_font_montserrat_12);
    lv_label_set_long_mode(wifiNote, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_t *navObjs[] = {taWifiSsid, taWifiPsk, bTgl, bApply, bBack};
    navRegister(sWifi, navObjs, 5, taWifiSsid);
}

void showWifi(lv_event_t *)
{
    if (!sWifi)
        buildWifi();
    lv_obj_set_style_bg_color(sWifi, lv_color_hex(cBg()), LV_PART_MAIN);
    // Pre-fill the radio's real current values — never blanks.
    lv_textarea_set_text(taWifiSsid, config.network.wifi_ssid);
    lv_textarea_set_text(taWifiPsk, config.network.wifi_psk);
    wifiStageEnabled = config.network.wifi_enabled;
    lv_label_set_text(wifiNote, "");
    refreshWifi();
    lv_screen_load_anim(sWifi, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ----- Fixed Position -----
lv_obj_t *sFixedPos = nullptr, *taFixLat = nullptr, *taFixLon = nullptr;
lv_obj_t *fixStateLabel = nullptr, *fixNote = nullptr;

void refreshFixedPos()
{
    if (!fixStateLabel)
        return;
    char buf[96];
    const auto *own = nodeDB ? nodeDB->getMeshNode(nodeDB->getNodeNum()) : nullptr;
    if (config.position.fixed_position && own && own->has_position &&
        (own->position.latitude_i || own->position.longitude_i))
        snprintf(buf, sizeof(buf), "Fixed Position: %.6f, %.6f (held)", own->position.latitude_i / 1e7,
                 own->position.longitude_i / 1e7);
    else if (config.position.fixed_position)
        snprintf(buf, sizeof(buf), "Fixed Position: Set");
    else
        snprintf(buf, sizeof(buf), "Fixed Position: Not Set");
    lv_label_set_text(fixStateLabel, buf);
}

void onFixUseGps(lv_event_t *)
{
    if (localPosition.latitude_i == 0 && localPosition.longitude_i == 0) {
        lv_label_set_text(fixNote, "No GPS fix right now. Enter coordinates or wait for a fix.");
        return;
    }
    char la[20], lo[20];
    snprintf(la, sizeof(la), "%.7f", localPosition.latitude_i / 1e7);
    snprintf(lo, sizeof(lo), "%.7f", localPosition.longitude_i / 1e7);
    lv_textarea_set_text(taFixLat, la);
    lv_textarea_set_text(taFixLon, lo);
    lv_label_set_text(fixNote, "Filled from the current GPS fix. Tap Set to plant it.");
}

void onFixApply(lv_event_t *)
{
    double lat = strtod(lv_textarea_get_text(taFixLat), nullptr);
    double lon = strtod(lv_textarea_get_text(taFixLon), nullptr);
    if (lat < -90 || lat > 90 || lon < -180 || lon > 180 || (lat == 0 && lon == 0)) {
        lv_label_set_text(fixNote, "Enter a valid latitude and longitude first.");
        return;
    }
    // The admin set_fixed_position path, verbatim semantics.
    meshtastic_Position p = meshtastic_Position_init_default;
    p.latitude_i = (int32_t)llround(lat * 1e7);
    p.longitude_i = (int32_t)llround(lon * 1e7);
    p.time = getTime();
    if (nodeDB)
        nodeDB->setLocalPosition(p); // RAM only — the persist below is the commit
    config.position.fixed_position = true;
    uiCfgReload(SEGMENT_NODEDATABASE | SEGMENT_CONFIG);
    lv_label_set_text(fixNote, "Saving. This radio will hold this position.");
    refreshFixedPos();
}

void onFixRemove(lv_event_t *)
{
    if (nodeDB)
        nodeDB->clearLocalPosition(); // RAM only — the persist below is the commit
    config.position.fixed_position = false;
    uiCfgReload(SEGMENT_NODEDATABASE | SEGMENT_CONFIG);
    lv_label_set_text(fixNote, "Saving. GPS position rules again.");
    refreshFixedPos();
}

void buildFixedPos()
{
    sFixedPos = lv_obj_create(NULL);
    styleScreen(sFixedPos);
    mkLabel(sFixedPos, "FIXED POSITION", 10, 6, 220, cAccent(), &lv_font_montserrat_16);
    lv_obj_t *bBack = mkButton(sFixedPos, "Back", 226, 4, 84, 28,
                               [](lv_event_t *) { showSetup(); }, nullptr, cPanel(), cText());
    fixStateLabel = mkLabel(sFixedPos, "", 10, 38, 300, cText(), &lv_font_montserrat_14);
    mkLabel(sFixedPos, "Latitude", 10, 62, 145, cText(), &lv_font_montserrat_12);
    mkLabel(sFixedPos, "Longitude", 165, 62, 145, cText(), &lv_font_montserrat_12);
    taFixLat = lv_textarea_create(sFixedPos);
    kbAttach(taFixLat);
    lv_obj_set_pos(taFixLat, 10, 78);
    lv_obj_set_size(taFixLat, 145, 32);
    lv_textarea_set_one_line(taFixLat, true);
    lv_textarea_set_max_length(taFixLat, 12);
    taFixLon = lv_textarea_create(sFixedPos);
    kbAttach(taFixLon);
    lv_obj_set_pos(taFixLon, 165, 78);
    lv_obj_set_size(taFixLon, 145, 32);
    lv_textarea_set_one_line(taFixLon, true);
    lv_textarea_set_max_length(taFixLon, 13);
    lv_obj_t *bGps = mkButton(sFixedPos, "Use GPS Fix", 10, 118, 96, 32, onFixUseGps, nullptr, cPanel(), cText());
    lv_obj_set_style_text_font(lv_obj_get_child(bGps, 0), &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_t *bSet = mkButton(sFixedPos, "Set", 112, 118, 96, 32, onFixApply, nullptr, cAccent(), 0xff000000);
    lv_obj_t *bRem = mkButton(sFixedPos, "Remove", 214, 118, 96, 32, onFixRemove, nullptr, cPanel(), cRed());
    fixNote = mkLabel(sFixedPos, "", 10, 158, 300, cDim(), &lv_font_montserrat_12);
    lv_label_set_long_mode(fixNote, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_t *navObjs[] = {taFixLat, taFixLon, bGps, bSet, bRem, bBack};
    navRegister(sFixedPos, navObjs, 6, taFixLat);
}

void showFixedPos(lv_event_t *)
{
    if (!sFixedPos)
        buildFixedPos();
    lv_obj_set_style_bg_color(sFixedPos, lv_color_hex(cBg()), LV_PART_MAIN);
    // Pre-fill from the position this radio currently reports.
    const auto *own = nodeDB ? nodeDB->getMeshNode(nodeDB->getNodeNum()) : nullptr;
    char la[20] = "", lo[20] = "";
    if (own && own->has_position && (own->position.latitude_i || own->position.longitude_i)) {
        snprintf(la, sizeof(la), "%.7f", own->position.latitude_i / 1e7);
        snprintf(lo, sizeof(lo), "%.7f", own->position.longitude_i / 1e7);
    }
    lv_textarea_set_text(taFixLat, la);
    lv_textarea_set_text(taFixLon, lo);
    lv_label_set_text(fixNote, "");
    refreshFixedPos();
    lv_screen_load_anim(sFixedPos, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ----- Reset Options -----
lv_obj_t *sResetScr = nullptr, *resetNote = nullptr;
lv_obj_t *resetBtnLabel[4] = {};
uint32_t resetArmUntil = 0;
int resetArmWhich = -1;
const char *RESET_NAMES[4] = {"Reset Node List", "Reset Configuration", "Factory Reset (Full)", "Clear Chat History"};

void refreshResetLabels()
{
    for (int i = 0; i < 4; i++) {
        if (!resetBtnLabel[i])
            continue;
        if (resetArmWhich == i && millis() <= resetArmUntil)
            lv_label_set_text(resetBtnLabel[i], "Tap Again to Confirm");
        else
            lv_label_set_text(resetBtnLabel[i], RESET_NAMES[i]);
    }
}

void onResetAction(lv_event_t *e)
{
    int which = (int)(uintptr_t)lv_event_get_user_data(e);
    if (which == 3) { // Clear Chat History: in-RAM rings only, no arm needed
        auto *m = mod();
        if (m)
            m->clearHistory();
        lv_label_set_text(resetNote, "Chat history cleared (this radio's memory only).");
        return;
    }
    if (resetArmWhich != which || millis() > resetArmUntil) {
        resetArmWhich = which;
        resetArmUntil = millis() + 5000;
        refreshResetLabels();
        lv_label_set_text(resetNote, "This cannot be undone. Tap the same button again to confirm.");
        return;
    }
    resetArmWhich = -1;
    refreshResetLabels();
    // 0.9.18: the resets run at the cfg drain (they erase and rewrite
    // flash); the reboot arms there, after the reset completes. Notes
    // use the staged wording — nothing has happened yet at this tap.
    auto *m = mod();
    if (!m && !nodeDB)
        return;
    if (which == 0) {
        if ((!m || !m->queueCfgResetNodes()) && nodeDB)
            nodeDB->resetNodes(0);
        lv_label_set_text(resetNote, "Resetting node list. Nodes reappear as they are heard.");
    } else if (which == 1) {
        if ((!m || !m->queueCfgFactoryReset(false, 2000)) && nodeDB) {
            nodeDB->factoryReset();
            rebootAtMsec = millis() + 2000;
        }
        lv_label_set_text(resetNote, "Resetting configuration to defaults. The deck will restart.");
    } else if (which == 2) {
        if ((!m || !m->queueCfgFactoryReset(true, 2000)) && nodeDB) {
            nodeDB->factoryReset(true);
            rebootAtMsec = millis() + 2000;
        }
        lv_label_set_text(resetNote, "Resetting to full factory defaults. The deck will restart.");
    }
}

void buildResetScr()
{
    sResetScr = lv_obj_create(NULL);
    styleScreen(sResetScr);
    mkLabel(sResetScr, "RESET OPTIONS", 10, 6, 220, cAccent(), &lv_font_montserrat_16);
    lv_obj_t *bBack = mkButton(sResetScr, "Back", 226, 4, 84, 28,
                               [](lv_event_t *) { showSetup(); }, nullptr, cPanel(), cText());
    lv_obj_t *btns[4];
    for (int i = 0; i < 4; i++) {
        btns[i] = mkButton(sResetScr, RESET_NAMES[i], 10, 40 + i * 36, 300, 30, onResetAction,
                           (void *)(uintptr_t)i, cPanel(), i == 3 ? cText() : cRed());
        resetBtnLabel[i] = lv_obj_get_child(btns[i], 0);
    }
    resetNote = mkLabel(sResetScr, "", 10, 188, 300, cDim(), &lv_font_montserrat_12);
    lv_label_set_long_mode(resetNote, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_t *navObjs[] = {btns[0], btns[1], btns[2], btns[3], bBack};
    navRegister(sResetScr, navObjs, 5, btns[0]);
}

void showResetScr(lv_event_t *)
{
    if (!sResetScr)
        buildResetScr();
    lv_obj_set_style_bg_color(sResetScr, lv_color_hex(cBg()), LV_PART_MAIN);
    resetArmWhich = -1;
    refreshResetLabels();
    lv_label_set_text(resetNote, "");
    lv_screen_load_anim(sResetScr, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ----- Channels: list + editor -----
lv_obj_t *sChanList = nullptr, *chanListBody = nullptr;
lv_obj_t *sChanEdit = nullptr, *taChanName = nullptr, *taChanPsk = nullptr;
lv_obj_t *chanEditTitle = nullptr, *chanEditNote = nullptr, *chanRoleLabel = nullptr;
uint8_t chanEditIdx = 0;
meshtastic_Channel_Role chanRoleStage = meshtastic_Channel_Role_DISABLED;
uint32_t chanDeleteArmUntil = 0;

const char *chanKeyState(const meshtastic_Channel &ch)
{
    if (ch.settings.psk.size == 0)
        return "No Key";
    if (ch.settings.psk.size == 1)
        return "Default Key";
    return "Custom Key";
}

const char *chanRoleName(meshtastic_Channel_Role r)
{
    switch (r) {
    case meshtastic_Channel_Role_PRIMARY:
        return "Primary";
    case meshtastic_Channel_Role_SECONDARY:
        return "Secondary";
    default:
        return "Disabled";
    }
}

void onChanRow(lv_event_t *e);

void refreshChanList()
{
    if (!chanListBody)
        return;
    lv_obj_clean(chanListBody);
    int y = 2;
    for (int i = 0; i < 8; i++) {
        const auto &ch = channels.getByIndex((ChannelIndex)i);
        char nm[24], line[96];
        channelName((uint8_t)i, nm, sizeof(nm));
        snprintf(line, sizeof(line), "CH%u %.16s - %s - %s", i, nm, chanRoleName(ch.role), chanKeyState(ch));
        lv_obj_t *b = mkButton(chanListBody, line, 10, y, 300, 30, onChanRow, (void *)(uintptr_t)i, cPanel(),
                               ch.role == meshtastic_Channel_Role_DISABLED ? cDim() : cText());
        lv_obj_set_style_text_font(lv_obj_get_child(b, 0), &lv_font_montserrat_14, LV_PART_MAIN);
        lv_label_set_long_mode(lv_obj_get_child(b, 0), LV_LABEL_LONG_MODE_DOTS);
        y += 36;
    }
}

void showChanEdit(uint8_t idx);

void onChanRow(lv_event_t *e)
{
    showChanEdit((uint8_t)(uintptr_t)lv_event_get_user_data(e));
}

void buildChanList()
{
    sChanList = lv_obj_create(NULL);
    styleScreen(sChanList);
    mkLabel(sChanList, "CHANNELS", 10, 6, 200, cAccent(), &lv_font_montserrat_16);
    lv_obj_t *bBack = mkButton(sChanList, "Back", 226, 4, 84, 28,
                               [](lv_event_t *) { showSetup(); }, nullptr, cPanel(), cText());
    chanListBody = lv_obj_create(sChanList);
    lv_obj_set_pos(chanListBody, 0, 36);
    lv_obj_set_size(chanListBody, 320, 168);
    lv_obj_set_style_bg_opa(chanListBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_opa(chanListBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(chanListBody, 0, LV_PART_MAIN);
    lv_obj_t *navObjs[] = {bBack};
    navRegister(sChanList, navObjs, 1, bBack);
}

void showChanList(lv_event_t *)
{
    if (!sChanList)
        buildChanList();
    lv_obj_set_style_bg_color(sChanList, lv_color_hex(cBg()), LV_PART_MAIN);
    refreshChanList();
    lv_screen_load_anim(sChanList, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

void refreshChanEdit()
{
    if (chanRoleLabel) {
        char buf[48];
        snprintf(buf, sizeof(buf), "Role: %s", chanRoleName(chanRoleStage));
        lv_label_set_text(chanRoleLabel, buf);
    }
    if (chanPrecLabel) {
        char pl[40], buf[64];
        gpsPrecLabel(chanPrecStage, pl, sizeof(pl));
        snprintf(buf, sizeof(buf), "GPS Sharing: %s", pl);
        lv_label_set_text(chanPrecLabel, buf);
    }
    if (chanEditTitle) {
        char buf[48];
        snprintf(buf, sizeof(buf), "CHANNEL %u", chanEditIdx);
        lv_label_set_text(chanEditTitle, buf);
    }
}

// Per-channel GPS privacy cycle (0.9.23 item 9): the stock ladder
// (precision_bits 32/14/13/12/11/0), staged until Save.
void onChanPrecCycle(lv_event_t *)
{
    static const uint32_t ladder[6] = {32, 14, 13, 12, 11, 0};
    int idx = 0;
    for (int i = 0; i < 6; i++)
        if (ladder[i] == chanPrecStage)
            idx = i;
    chanPrecStage = ladder[(idx + 1) % 6];
    refreshChanEdit();
}

void onChanRoleCycle(lv_event_t *)
{
    chanRoleStage = chanRoleStage == meshtastic_Channel_Role_DISABLED
                        ? meshtastic_Channel_Role_SECONDARY
                        : (chanRoleStage == meshtastic_Channel_Role_SECONDARY
                               ? meshtastic_Channel_Role_PRIMARY
                               : meshtastic_Channel_Role_DISABLED);
    refreshChanEdit();
}

void onChanGen(lv_event_t *)
{
#if defined(ARCH_ESP32)
    uint8_t key[32];
    for (int i = 0; i < 32; i++)
        key[i] = (uint8_t)random(256); // Arduino random() is the ESP32 hardware RNG stream
    char b64[48];
    if (b64Encode(key, sizeof(key), b64, sizeof(b64)) > 0) {
        lv_textarea_set_text(taChanPsk, b64);
        lv_label_set_text(chanEditNote, "New key filled in. Tap Save to use it.");
    }
#else
    lv_label_set_text(chanEditNote, "Key generation is not available on this build.");
#endif
}

// The AdminModule::handleSetChannel save path, verbatim shape —
// 0.9.18: executed at the cfg-queue drain (module thread). The editor
// stages the finished channel into the op; channels is shared state,
// so nothing here touches it on the LVGL task. The old synchronous
// path remains only as a queue-full fallback.
void saveChannel(meshtastic_Channel &ch)
{
    auto *m = mod();
    if (m && m->queueCfgChannelSave(ch))
        return;
    channels.setChannel(ch);
    channels.onConfigChanged();
    if (service)
        service->reloadConfig(SEGMENT_CHANNELS);
}

void onChanSave(lv_event_t *)
{
    meshtastic_Channel ch = channels.getByIndex((ChannelIndex)chanEditIdx);
    const char *nm = lv_textarea_get_text(taChanName);
    strlcpy(ch.settings.name, nm ? nm : "", sizeof(ch.settings.name));
    const char *pk = lv_textarea_get_text(taChanPsk);
    if (!pk || !*pk) {
        ch.settings.psk.size = 0;
    } else if (!strcmp(pk, "default")) {
        ch.settings.psk.size = 1;
        ch.settings.psk.bytes[0] = 1;
    } else {
        uint8_t raw[40];
        int n = b64Decode(pk, raw, sizeof(raw));
        if (n != 0 && n != 16 && n != 32) {
            lv_label_set_text(chanEditNote, "Key must be base64 for 16 or 32 bytes, \"default\", or empty.");
            return;
        }
        ch.settings.psk.size = (pb_size_t)n;
        memcpy(ch.settings.psk.bytes, raw, (size_t)n);
    }
    ch.role = chanRoleStage;
    // 0.9.23 item 9: per-channel GPS privacy, written into the
    // channel's module_settings (the rest of the struct rides the
    // getByIndex copy untouched).
    ch.settings.has_module_settings = true;
    ch.settings.module_settings.position_precision = chanPrecStage;
    if (ch.settings.name[0] == '\0' && ch.settings.psk.size == 0) {
        // Stock semantics: an empty name with no key deletes the channel.
        ch.role = meshtastic_Channel_Role_DISABLED;
        lv_label_set_text(chanEditNote, "Saving. Empty name and key: channel will be disabled.");
    } else {
        lv_label_set_text(chanEditNote, "Saving.");
    }
    saveChannel(ch);
    refreshChanEdit();
}

void onChanDelete(lv_event_t *)
{
    if (millis() > chanDeleteArmUntil) {
        chanDeleteArmUntil = millis() + 5000;
        lv_label_set_text(chanEditNote, "Tap Delete again to confirm. The channel is disabled and cleared.");
        return;
    }
    chanDeleteArmUntil = 0;
    meshtastic_Channel ch = channels.getByIndex((ChannelIndex)chanEditIdx);
    ch.role = meshtastic_Channel_Role_DISABLED;
    ch.settings.name[0] = '\0';
    ch.settings.psk.size = 0;
    saveChannel(ch);
    showChanList(nullptr);
}

void buildChanEdit()
{
    sChanEdit = lv_obj_create(NULL);
    styleScreen(sChanEdit);
    chanEditTitle = mkLabel(sChanEdit, "", 10, 6, 200, cAccent(), &lv_font_montserrat_16);
    lv_obj_t *bBack = mkButton(sChanEdit, "Back", 226, 4, 84, 28,
                               [](lv_event_t *) { showChanList(nullptr); }, nullptr, cPanel(), cText());
    mkLabel(sChanEdit, "Name (max 11)", 10, 34, 300, cText(), &lv_font_montserrat_12);
    taChanName = lv_textarea_create(sChanEdit);
    kbAttach(taChanName);
    lv_obj_set_pos(taChanName, 10, 48);
    lv_obj_set_size(taChanName, 300, 28);
    lv_textarea_set_one_line(taChanName, true);
    lv_textarea_set_max_length(taChanName, 11);
    mkLabel(sChanEdit, "Key (base64, \"default\", or empty)", 10, 80, 300, cText(), &lv_font_montserrat_12);
    taChanPsk = lv_textarea_create(sChanEdit);
    kbAttach(taChanPsk);
    lv_obj_set_pos(taChanPsk, 10, 94);
    lv_obj_set_size(taChanPsk, 300, 28);
    lv_textarea_set_one_line(taChanPsk, true);
    lv_textarea_set_max_length(taChanPsk, 44);
    lv_obj_t *bGen = mkButton(sChanEdit, "Generate", 10, 126, 96, 28, onChanGen, nullptr, cPanel(), cText());
    lv_obj_set_style_text_font(lv_obj_get_child(bGen, 0), &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_t *bRole = mkButton(sChanEdit, "", 112, 126, 96, 28, onChanRoleCycle, nullptr, cPanel(), cText());
    chanRoleLabel = lv_obj_get_child(bRole, 0);
    lv_obj_set_style_text_font(chanRoleLabel, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_t *bQr = mkButton(sChanEdit, "QR", 214, 126, 96, 28, showQr, (void *)(uintptr_t)1, cPanel(), cText());
    // GPS privacy row (0.9.23 item 9): cycles this channel's
    // position precision; staged until Save, like the role.
    lv_obj_t *bPrec = mkButton(sChanEdit, "", 10, 158, 300, 28, onChanPrecCycle, nullptr, cPanel(), cText());
    chanPrecLabel = lv_obj_get_child(bPrec, 0);
    lv_obj_set_style_text_font(chanPrecLabel, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_t *bSave = mkButton(sChanEdit, "Save", 10, 190, 145, 28, onChanSave, nullptr, cAccent(), 0xff000000);
    lv_obj_t *bDel = mkButton(sChanEdit, "Delete", 165, 190, 145, 28, onChanDelete, nullptr, cPanel(), cRed());
    chanEditNote = mkLabel(sChanEdit, "", 10, 222, 300, cDim(), &lv_font_montserrat_12);
    lv_label_set_long_mode(chanEditNote, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_t *navObjs[] = {taChanName, taChanPsk, bGen, bRole, bQr, bPrec, bSave, bDel, bBack};
    navRegister(sChanEdit, navObjs, 9, taChanName);
}

void showChanEdit(uint8_t idx)
{
    chanEditIdx = idx;
    if (!sChanEdit)
        buildChanEdit();
    lv_obj_set_style_bg_color(sChanEdit, lv_color_hex(cBg()), LV_PART_MAIN);
    // Pre-fill the channel's real current values.
    const auto &ch = channels.getByIndex((ChannelIndex)idx);
    chanRoleStage = ch.role;
    chanPrecStage = ch.settings.has_module_settings ? ch.settings.module_settings.position_precision : 0;
    lv_textarea_set_text(taChanName, ch.settings.name);
    if (ch.settings.psk.size == 0)
        lv_textarea_set_text(taChanPsk, "");
    else if (ch.settings.psk.size == 1)
        lv_textarea_set_text(taChanPsk, "default");
    else {
        char b64[48];
        if (b64Encode(ch.settings.psk.bytes, ch.settings.psk.size, b64, sizeof(b64)) > 0)
            lv_textarea_set_text(taChanPsk, b64);
        else
            lv_textarea_set_text(taChanPsk, "");
    }
    chanDeleteArmUntil = 0;
    lv_label_set_text(chanEditNote, "");
    refreshChanEdit();
    lv_screen_load_anim(sChanEdit, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ----- QR codes -----
lv_obj_t *sQr = nullptr, *qrCodeObj = nullptr, *qrTitle = nullptr, *qrNote = nullptr;
uint8_t qrBackTarget = 0; // 0 = room invite, 1 = channel editor

bool buildChannelUrl(char *out, size_t cap)
{
    meshtastic_ChannelSet cs = meshtastic_ChannelSet_init_zero;
    cs.settings_count = 0;
    for (int i = 0; i < 8; i++) {
        const auto &ch = channels.getByIndex((ChannelIndex)i);
        if (ch.role != meshtastic_Channel_Role_DISABLED && cs.settings_count < 8)
            cs.settings[cs.settings_count++] = ch.settings;
    }
    cs.has_lora_config = true;
    cs.lora_config = config.lora;
    uint8_t buf[320];
    pb_ostream_t os = pb_ostream_from_buffer(buf, sizeof(buf));
    if (!pb_encode(&os, meshtastic_ChannelSet_fields, &cs))
        return false;
    // base64url, no padding — the meshtastic.org/e/# payload format.
    char b64[448];
    if (b64Encode(buf, os.bytes_written, b64, sizeof(b64)) < 0)
        return false;
    for (char *p = b64; *p; p++) {
        if (*p == '+')
            *p = '-';
        else if (*p == '/')
            *p = '_';
        else if (*p == '=') {
            *p = '\0';
            break;
        }
    }
    snprintf(out, cap, "https://meshtastic.org/e/#%s", b64);
    return true;
}

void onQrBack(lv_event_t *)
{
    if (qrBackTarget == 1)
        showChanList(nullptr);
    else if (sRoomInvite)
        lv_screen_load_anim(sRoomInvite, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
    else
        goBack(nullptr);
}

void buildQr()
{
    sQr = lv_obj_create(NULL);
    styleScreen(sQr);
    qrTitle = mkLabel(sQr, "", 10, 6, 300, cAccent(), &lv_font_montserrat_16);
    lv_obj_set_style_text_align(qrTitle, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
#if LV_USE_QRCODE
    qrCodeObj = lv_qrcode_create(sQr);
    lv_qrcode_set_size(qrCodeObj, 160);
    lv_qrcode_set_dark_color(qrCodeObj, lv_color_hex(0x000000));
    lv_qrcode_set_light_color(qrCodeObj, lv_color_hex(0xffffff));
    lv_obj_set_pos(qrCodeObj, 80, 32);
#endif
    qrNote = mkLabel(sQr, "", 10, 196, 300, cDim(), &lv_font_montserrat_12);
    lv_obj_set_style_text_align(qrNote, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_t *bBack = mkButton(sQr, "Close", 85, 212, 150, 26, onQrBack, nullptr, cPanel(), cText());
    lv_obj_t *navObjs[] = {bBack};
    navRegister(sQr, navObjs, 1, bBack);
}

void showQr(lv_event_t *e)
{
    uint8_t kind = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    if (!sQr)
        buildQr();
    lv_obj_set_style_bg_color(sQr, lv_color_hex(cBg()), LV_PART_MAIN);
    char payload[512] = "";
    if (kind == 1) {
        qrBackTarget = 1;
        lv_label_set_text(qrTitle, "CHANNEL QR");
        if (!buildChannelUrl(payload, sizeof(payload)))
            payload[0] = '\0';
        lv_label_set_text(qrNote, payload[0] ? "Scan to import this radio's channels." : "Could not build the channel code.");
    } else {
        qrBackTarget = 0;
        lv_label_set_text(qrTitle, "ROOM INVITE QR");
        if (roomInviteLabel)
            snprintf(payload, sizeof(payload), "%s", lv_label_get_text(roomInviteLabel));
        lv_label_set_text(qrNote, "Scan, then paste the code into the app or console.");
    }
#if LV_USE_QRCODE
    if (qrCodeObj && payload[0])
        lv_qrcode_update(qrCodeObj, payload, strlen(payload));
#else
    lv_label_set_text(qrNote, "QR codes are not available in this build.");
#endif
    lv_screen_load_anim(sQr, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ----- Direct Message thread -----
lv_obj_t *sDm = nullptr, *dmBody = nullptr, *dmTitle = nullptr, *taDm = nullptr;
uint32_t dmPeer = 0, dmSigSeen = 0xFFFFFFFF;

void refreshDm()
{
    if (!dmBody)
        return;
    dmInviteText[0] = '\0'; // re-earned by the scan below
    char nm[40];
    nodeName(dmPeer, nm, sizeof(nm));
    char ttl[72];
    snprintf(ttl, sizeof(ttl), "%s - !%08x", nm, dmPeer);
    lv_label_set_text(dmTitle, ttl);
    lv_obj_clean(dmBody);
    auto *m = mod();
    int y = 2, shown = 0;
    if (m) {
        int n = m->dmCount();
        for (int i = 0; i < n; i++) {
            const auto *d = m->dmEntry(i);
            if (!d || d->peer != dmPeer)
                continue;
            char line[192], clk[8];
            fmtClock(d->time, clk, sizeof(clk));
            bool invite = !d->own && strncmp(d->text, "OUTPOST:", 8) == 0;
            if (invite) {
                // 0.9.23 item 16: an invite renders as an invite,
                // never as its raw payload; Join Room (below) acts
                // on it. Latest incoming invite wins.
                snprintf(line, sizeof(line), "%s %s: Room invite \xe2\x80\x94 use Join Room below.", clk, nm);
                strlcpy(dmInviteText, d->text, sizeof(dmInviteText));
            } else
                snprintf(line, sizeof(line), "%s %s: %s", clk, d->own ? "You" : nm, d->text);
            lv_obj_t *l = mkLabel(dmBody, line, 6, y, 296, d->own ? cDim() : cText(), &lv_font_montserrat_12);
            lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
            // Row overlap fix (0.9.23): advance by the label's REAL
            // laid-out height — the old chars-per-line estimate
            // under-measured wrapped rows and the next row drew
            // over the tail of the previous one.
            lv_obj_update_layout(l);
            y += lv_obj_get_height(l) + 3;
            shown++;
        }
    }
    if (!shown) {
        lv_obj_t *l = mkLabel(dmBody, "No messages yet with this node.", 6, 6, 296, cDim(), &lv_font_montserrat_12);
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    }
    // Join Room button (0.9.23 item 16): visible only while this
    // thread holds an incoming invite; the body shrinks to fit it.
    if (dmJoinBtn) {
        if (dmInviteText[0]) {
            lv_obj_remove_flag(dmJoinBtn, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_size(dmBody, 320, 102);
        } else {
            lv_obj_add_flag(dmJoinBtn, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_size(dmBody, 320, 132);
        }
    }
    lv_obj_scroll_to_y(dmBody, LV_COORD_MAX, LV_ANIM_OFF);
}

void onDmSend(lv_event_t *)
{
    auto *m = mod();
    const char *t = taDm ? lv_textarea_get_text(taDm) : "";
    if (!m || !t || !*t)
        return;
    m->queueDirectMessage(t, dmPeer); // 0.9.17: outbox; the drain files its own copy into the DM store
    lv_textarea_set_text(taDm, "");
    refreshDm();
}

// Join Room from an invite in this thread (0.9.23 item 16 — the
// missing intake branch: before this, an arriving invite was
// counted as unread but filed nowhere actionable). Parses the
// OUTPOST: envelope (base64url JSON, the createRoom format), writes
// the channel through the same save path as the channel editor,
// stores the category, and lands in the room's chat.
void onDmJoin(lv_event_t *)
{
    if (!dmInviteText[0])
        return;
    char b64[256];
    strlcpy(b64, dmInviteText + 8, sizeof(b64));
    for (char *p = b64; *p; p++) {
        if (*p == '-')
            *p = '+';
        else if (*p == '_')
            *p = '/';
    }
    uint8_t raw[224];
    int n = b64Decode(b64, raw, sizeof(raw) - 1);
    if (n <= 0)
        return;
    raw[n] = '\0';
    auto jstr = [](const char *js, const char *key, char *out, size_t cap) -> bool {
        char pat[24];
        snprintf(pat, sizeof(pat), "\"%s\":\"", key);
        const char *s = strstr(js, pat);
        if (!s)
            return false;
        s += strlen(pat);
        const char *e = strchr(s, '"');
        if (!e)
            return false;
        size_t len = (size_t)(e - s);
        if (len >= cap)
            len = cap - 1;
        memcpy(out, s, len);
        out[len] = '\0';
        return true;
    };
    char name[25] = "", pskB64[64] = "", cat[20] = "GENERAL";
    if (!jstr((const char *)raw, "name", name, sizeof(name)) || !name[0])
        return;
    jstr((const char *)raw, "psk", pskB64, sizeof(pskB64));
    jstr((const char *)raw, "cat", cat, sizeof(cat));
    int wantIdx = -1;
    if (const char *s = strstr((const char *)raw, "\"idx\":"))
        wantIdx = atoi(s + 6);
    uint8_t psk[32];
    int plen = pskB64[0] ? b64Decode(pskB64, psk, sizeof(psk)) : 0;
    if (plen < 0)
        return;
    if (strstr((const char *)raw, "\"pub\":true") && plen == 0) {
        psk[0] = 1;
        plen = 1;
    }
    int slot = -1;
    if (wantIdx > 0 && wantIdx < 8) {
        const auto &c = channels.getByIndex((ChannelIndex)wantIdx);
        if (c.role == meshtastic_Channel_Role_DISABLED || strncmp(c.settings.name, name, 11) == 0)
            slot = wantIdx;
    }
    for (int i = 1; slot < 0 && i < 8; i++) {
        const auto &c = channels.getByIndex((ChannelIndex)i);
        if (c.role == meshtastic_Channel_Role_DISABLED)
            slot = i;
    }
    if (slot < 0)
        return; // every slot taken — the invite stays in the thread
    meshtastic_Channel ch = channels.getByIndex((ChannelIndex)slot);
    ch.role = meshtastic_Channel_Role_SECONDARY;
    ch.has_settings = true;
    strlcpy(ch.settings.name, name, 12); // channel name field is 12, cap 11 chars
    ch.settings.psk.size = (pb_size_t)plen;
    memcpy(ch.settings.psk.bytes, psk, (size_t)plen);
    saveChannel(ch);
    auto *m = mod();
    if (m)
        m->storeRoomCat((uint8_t)slot, cat);
    setChatChannel((uint8_t)slot);
    showChat();
}

void buildDm()
{
    sDm = lv_obj_create(NULL);
    styleScreen(sDm);
    dmTitle = mkLabel(sDm, "", 10, 6, 210, cAccent(), &lv_font_montserrat_16);
    lv_label_set_long_mode(dmTitle, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_t *bBack = mkButton(sDm, "Back", 226, 4, 84, 28,
                               [](lv_event_t *) { showNodeDetail(); }, nullptr, cPanel(), cText());
    dmBody = lv_obj_create(sDm);
    lv_obj_set_pos(dmBody, 0, 34);
    lv_obj_set_size(dmBody, 320, 132);
    lv_obj_set_style_bg_opa(dmBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_opa(dmBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(dmBody, 0, LV_PART_MAIN);
    // Join Room (0.9.23 item 16): shown by refreshDm only while the
    // thread holds an incoming invite.
    dmJoinBtn = mkButton(sDm, "Join Room", 10, 140, 300, 26, onDmJoin, nullptr, cAccent(), 0xff000000);
    lv_obj_add_flag(dmJoinBtn, LV_OBJ_FLAG_HIDDEN);
    taDm = lv_textarea_create(sDm);
    kbAttach(taDm);
    lv_obj_set_pos(taDm, 10, 172);
    lv_obj_set_size(taDm, 226, 30);
    lv_textarea_set_one_line(taDm, true);
    lv_textarea_set_max_length(taDm, 200);
    lv_textarea_set_placeholder_text(taDm, "Message");
    lv_obj_t *bSend = mkButton(sDm, "Send", 242, 172, 68, 30, onDmSend, nullptr, cAccent(), 0xff000000);
    lv_obj_t *navObjs[] = {taDm, bSend, bBack, dmJoinBtn};
    navRegister(sDm, navObjs, 4, taDm);
}

void showDm(uint32_t num)
{
    dmPeer = num;
    if (!sDm)
        buildDm();
    clearUnreadDm(num); // opening the conversation reads it (0.9.19)
    lv_obj_set_style_bg_color(sDm, lv_color_hex(cBg()), LV_PART_MAIN);
    refreshDm();
    auto *m = mod();
    dmSigSeen = m ? m->dmChangeCount() : 0;
    lv_screen_load_anim(sDm, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ----- Tools: Statistics / Neighbors / Packet Log / Signal / Trace -----
lv_obj_t *sTools = nullptr, *toolsBody = nullptr;
uint8_t toolsMode = 0; // 0 Stats, 1 Neighbors, 2 Packet Log, 3 Signal, 4 Trace Route
uint32_t toolsSigSeen = 0xFFFFFFFF;
const char *TOOLS_MODES[5] = {"Stats", "Nbrs", "Log", "Signal", "Trace"};

void toolsLine(int &y, const char *text, uint32_t color)
{
    lv_obj_t *l = mkLabel(toolsBody, text, 8, y, 296, color, &lv_font_montserrat_12);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    int lines = 1;
    for (const char *p = text; *p; p++)
        if (*p == '\n')
            lines++;
    int approx = (int)strlen(text) / 40 + lines;
    y += 14 * approx + 2;
}

uint32_t toolsSig()
{
    uint32_t s = nodeSig() ^ (feedSig() << 1);
    auto *m = mod();
    if (m && m->hasTraceResult())
        s ^= m->traceResultAtMs();
    if (m)
        for (int i = 0; i < m->neighborReportCount(); i++) {
            const auto *r = m->neighborReport((uint8_t)i);
            if (r)
                s ^= r->atMs + (uint32_t)r->info.neighbors_count;
        }
    return s;
}

void refreshTools()
{
    if (!toolsBody)
        return;
    uint32_t s = toolsSig();
    if (s == toolsSigSeen && lv_scr_act() == sTools)
        return;
    toolsSigSeen = s;
    lv_obj_clean(toolsBody);
    int y = 2;
    char line[240];
    if (toolsMode == 0) { // Statistics
        const uint32_t me = nodeDB ? nodeDB->getNodeNum() : 0;
        const auto *own = nodeDB ? nodeDB->getMeshNode(me) : nullptr;
        uint32_t up = (uint32_t)(millis() / 1000);
        snprintf(line, sizeof(line), "This radio: !%08x", me);
        toolsLine(y, line, cText());
        if (own && own->has_device_metrics) {
            const auto &dm = own->device_metrics;
            if (dm.has_battery_level) {
                snprintf(line, sizeof(line), "Battery: %d%%", clampBatt((int)dm.battery_level));
                toolsLine(y, line, cText());
            }
            snprintf(line, sizeof(line), "Voltage: %.2f V", dm.voltage);
            toolsLine(y, line, cText());
            snprintf(line, sizeof(line), "Channel Use: %.1f%%  Air TX: %.1f%%", dm.channel_utilization, dm.air_util_tx);
            toolsLine(y, line, cText());
            if (dm.uptime_seconds)
                up = dm.uptime_seconds;
        }
        snprintf(line, sizeof(line), "Uptime: %uh %02um", up / 3600, (up % 3600) / 60);
        toolsLine(y, line, cText());
        int total = 0, online = 0, withPos = 0;
        if (nodeDB) {
            uint32_t idx = 0;
            const meshtastic_NodeInfoLite *nd;
            while ((nd = nodeDB->readNextMeshNode(idx)) != nullptr) {
                idx = nd->num + 1;
                total++;
                if (sinceLastSeen(nd) < 7200)
                    online++;
                if (nd->has_position && (nd->position.latitude_i || nd->position.longitude_i))
                    withPos++;
            }
        }
        snprintf(line, sizeof(line), "Nodes known: %d  Online (2h): %d  With position: %d", total, online, withPos);
        toolsLine(y, line, cText());
#if defined(ARCH_ESP32)
        snprintf(line, sizeof(line), "Free memory: %u KB", (unsigned)(esp_get_free_heap_size() / 1024));
        toolsLine(y, line, cText());
#endif
        snprintf(line, sizeof(line), "Firmware: Outpost %s", OUTPOST_VERSION);
        toolsLine(y, line, cDim());
    } else if (toolsMode == 1) { // Neighbors: Neighbor Info reports heard this session
        // The firmware keeps no neighbor store (NodeInfoLite has no
        // neighbor field; the stock module only logs reports), so this
        // view runs on the reports OverlandModule captured off the air.
        auto *m = mod();
        if (!m || m->neighborReportCount() == 0) {
            toolsLine(y, "No neighbor reports heard yet this session. Nodes share these with the Neighbor Info module on.", cDim());
        } else {
            for (int r = 0; r < m->neighborReportCount(); r++) {
                const auto *rep = m->neighborReport((uint8_t)r);
                if (!rep)
                    continue;
                char nm[40];
                nodeName(rep->from, nm, sizeof(nm));
                snprintf(line, sizeof(line), "%s hears:", nm);
                toolsLine(y, line, cText());
                for (int i = 0; i < rep->info.neighbors_count && i < 10; i++) {
                    const auto &nb = rep->info.neighbors[i];
                    char nn[40];
                    nodeName(nb.node_id, nn, sizeof(nn));
                    snprintf(line, sizeof(line), "  %s  SNR %.1f", nn, nb.snr);
                    toolsLine(y, line, cDim());
                }
            }
        }
    } else if (toolsMode == 2) { // Packet Log: the Outpost feed ring
        auto *m = mod();
        if (!m || m->feedCount() == 0) {
            toolsLine(y, "No packets filed yet.", cDim());
        } else {
            int n = m->feedCount();
            for (int i = 0; i < n; i++) {
                const auto *e = m->feedEntry(i);
                if (!e)
                    continue;
                char clk[8], nm[32], chn[24];
                fmtClock(e->time, clk, sizeof(clk));
                nodeName(e->from, nm, sizeof(nm));
                channelName(e->channel, chn, sizeof(chn));
                const char *kind = e->kind == OverlandModule::FEED_SOS    ? "SOS"
                                   : e->kind == OverlandModule::FEED_MSG  ? "MSG"
                                   : e->kind == OverlandModule::FEED_OK   ? "CHECK-IN"
                                   : e->kind == OverlandModule::FEED_POLL ? "POLL"
                                   : e->kind == OverlandModule::FEED_VOTE ? "VOTE"
                                   : e->kind == OverlandModule::FEED_WP   ? "WAYPOINT"
                                   : e->kind == OverlandModule::FEED_BULL ? "BULLETIN"
                                                                          : "SYS";
                if (e->kind == OverlandModule::FEED_OK && (e->latI != 0 || e->lonI != 0))
                    // 0.9.28: the check-in stamp's position rides the log line.
                    snprintf(line, sizeof(line), "%s %s %s %s  %.5f, %.5f", clk, kind, chn, nm,
                             e->latI / 1e7, e->lonI / 1e7);
                else if (e->snr != 0.0f || e->rssi != 0)
                    snprintf(line, sizeof(line), "%s %s %s %s SNR %.1f RSSI %d", clk, kind, chn, nm, e->snr, e->rssi);
                else
                    snprintf(line, sizeof(line), "%s %s %s %s", clk, kind, chn, nm);
                toolsLine(y, line, e->kind == OverlandModule::FEED_SOS ? cRed() : cText());
            }
        }
    } else if (toolsMode == 3) { // Signal: last heard SNR per node + latest feed RSSI
        auto *m = mod();
        if (nodeDB) {
            uint32_t idx = 0;
            const meshtastic_NodeInfoLite *nd;
            while ((nd = nodeDB->readNextMeshNode(idx)) != nullptr) {
                idx = nd->num + 1;
                if (nd->num == nodeDB->getNodeNum())
                    continue;
                char nm[40];
                nodeName(nd->num, nm, sizeof(nm));
                int rssi = 0;
                bool hasR = false;
                if (m) {
                    for (int i = m->feedCount() - 1; i >= 0; i--) {
                        const auto *e = m->feedEntry(i);
                        if (e && e->from == nd->num && (e->snr != 0.0f || e->rssi != 0)) {
                            rssi = e->rssi;
                            hasR = true;
                            break;
                        }
                    }
                }
                char age[16];
                fmtAge(sinceLastSeen(nd), age, sizeof(age));
                if (hasR)
                    snprintf(line, sizeof(line), "%s  SNR %.1f  RSSI %d  Hops %u  %s ago", nm, nd->snr, rssi,
                             nd->has_hops_away ? nd->hops_away : 0, age);
                else
                    snprintf(line, sizeof(line), "%s  SNR %.1f  Hops %u  %s ago", nm, nd->snr,
                             nd->has_hops_away ? nd->hops_away : 0, age);
                toolsLine(y, line, cText());
            }
        }
    } else { // Trace Route: last captured result
        auto *m = mod();
#if MESHTASTIC_EXCLUDE_TRACEROUTE
        toolsLine(y, "Traceroute is not included in this build.", cDim());
#else
        if (!m || !m->hasTraceResult()) {
            toolsLine(y, "No traceroute result yet. Open a node and tap Trace.", cDim());
        } else {
            const auto &rd = m->traceResult();
            char nm[40];
            nodeName(m->traceResultFrom(), nm, sizeof(nm));
            snprintf(line, sizeof(line), "Route to %s (reply heard)", nm);
            toolsLine(y, line, cText());
            toolsLine(y, "Outbound:", cDim());
            for (int i = 0; i < rd.route_count; i++) {
                char nn[40];
                nodeName(rd.route[i], nn, sizeof(nn));
                if (i < rd.snr_towards_count)
                    snprintf(line, sizeof(line), "  %s  SNR %.1f", nn, rd.snr_towards[i] / 4.0f);
                else
                    snprintf(line, sizeof(line), "  %s", nn);
                toolsLine(y, line, cText());
            }
            if (rd.route_back_count) {
                toolsLine(y, "Return:", cDim());
                for (int i = 0; i < rd.route_back_count; i++) {
                    char nn[40];
                    nodeName(rd.route_back[i], nn, sizeof(nn));
                    if (i < rd.snr_back_count)
                        snprintf(line, sizeof(line), "  %s  SNR %.1f", nn, rd.snr_back[i] / 4.0f);
                    else
                        snprintf(line, sizeof(line), "  %s", nn);
                    toolsLine(y, line, cText());
                }
            }
        }
#endif
    }
}

void onToolsMode(lv_event_t *e)
{
    toolsMode = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    toolsSigSeen = 0xFFFFFFFF;
    refreshTools();
}

void buildTools()
{
    sTools = lv_obj_create(NULL);
    styleScreen(sTools);
    mkLabel(sTools, "TOOLS", 10, 6, 200, cAccent(), &lv_font_montserrat_16);
    lv_obj_t *bBack = mkButton(sTools, "Back", 226, 4, 84, 28,
                               [](lv_event_t *) { showSetup(); }, nullptr, cPanel(), cText());
    lv_obj_t *modeBtns[5];
    for (int i = 0; i < 5; i++) {
        modeBtns[i] = mkButton(sTools, TOOLS_MODES[i], 4 + i * 63, 36, 60, 26, onToolsMode,
                               (void *)(uintptr_t)i, cPanel(), cText());
        lv_obj_set_style_text_font(lv_obj_get_child(modeBtns[i], 0), &lv_font_montserrat_12, LV_PART_MAIN);
    }
    toolsBody = lv_obj_create(sTools);
    lv_obj_set_pos(toolsBody, 0, 66);
    lv_obj_set_size(toolsBody, 320, 138);
    lv_obj_set_style_bg_opa(toolsBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_opa(toolsBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(toolsBody, 0, LV_PART_MAIN);
    lv_obj_t *navObjs[] = {modeBtns[0], modeBtns[1], modeBtns[2], modeBtns[3], modeBtns[4], bBack};
    navRegister(sTools, navObjs, 6, modeBtns[0]);
}

void showTools(lv_event_t *)
{
    if (!sTools)
        buildTools();
    lv_obj_set_style_bg_color(sTools, lv_color_hex(cBg()), LV_PART_MAIN);
    toolsSigSeen = 0xFFFFFFFF;
    refreshTools();
    lv_screen_load_anim(sTools, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ----- Advanced module settings (descriptor-style, local config) -----
// Each section lists typed fields pointing straight into the live
// moduleConfig struct; edits write the field immediately and Save
// persists the whole module config segment — the firmware's own local
// path (service->reloadConfig(SEGMENT_MODULECONFIG)).
struct AdvField {
    const char *label;
    uint8_t type; // 0 = bool, 1 = unsigned number
    void *ptr;
};
struct AdvSection {
    const char *name;
    const AdvField *fields;
    uint8_t n;
};
AdvSection ADV_SECTIONS[11];
uint8_t ADV_COUNT = 0;

void advBuildTable()
{
    if (ADV_COUNT)
        return;
    auto B = [](const char *l, bool *p) { return AdvField{l, 0, (void *)p}; };
    auto U = [](const char *l, uint32_t *p) { return AdvField{l, 1, (void *)p}; };
    static AdvField fMqtt[5], fSerial[2], fExt[5], fSf[5], fRange[4], fTel[8], fCanned[3], fNbr[3], fDet[5],
        fRemote[2], fAmb[1];
    fMqtt[0] = B("Enabled", &moduleConfig.mqtt.enabled);
    fMqtt[1] = B("Encryption", &moduleConfig.mqtt.encryption_enabled);
    fMqtt[2] = B("JSON Output", &moduleConfig.mqtt.json_enabled);
    fMqtt[3] = B("TLS", &moduleConfig.mqtt.tls_enabled);
    fMqtt[4] = B("Map Reporting", &moduleConfig.mqtt.map_reporting_enabled);
    fSerial[0] = B("Enabled", &moduleConfig.serial.enabled);
    fSerial[1] = B("Echo", &moduleConfig.serial.echo);
    fExt[0] = B("Enabled", &moduleConfig.external_notification.enabled);
    fExt[1] = B("Alert Message", &moduleConfig.external_notification.alert_message);
    fExt[2] = B("Alert Bell", &moduleConfig.external_notification.alert_bell);
    fExt[3] = B("Use PWM", &moduleConfig.external_notification.use_pwm);
    fExt[4] = U("Output (ms)", &moduleConfig.external_notification.output_ms);
    fSf[0] = B("Enabled", &moduleConfig.store_forward.enabled);
    fSf[1] = B("Server Mode", &moduleConfig.store_forward.is_server);
    fSf[2] = B("Heartbeat", &moduleConfig.store_forward.heartbeat);
    fSf[3] = U("Records", &moduleConfig.store_forward.records);
    fSf[4] = U("History Window (s)", &moduleConfig.store_forward.history_return_window);
    fRange[0] = B("Enabled", &moduleConfig.range_test.enabled);
    fRange[1] = B("Save Results", &moduleConfig.range_test.save);
    fRange[2] = B("Clear on Reboot", &moduleConfig.range_test.clear_on_reboot);
    fRange[3] = U("Send Interval (s)", &moduleConfig.range_test.sender);
    fTel[0] = B("Environment Sensors", &moduleConfig.telemetry.environment_measurement_enabled);
    fTel[1] = B("Environment on Screen", &moduleConfig.telemetry.environment_screen_enabled);
    fTel[2] = B("Fahrenheit", &moduleConfig.telemetry.environment_display_fahrenheit);
    fTel[3] = B("Power Measurement", &moduleConfig.telemetry.power_measurement_enabled);
    fTel[4] = B("Air Quality", &moduleConfig.telemetry.air_quality_enabled);
    // 0.9.28: Automatic Telemetry is the device-telemetry broadcast
    // switch itself (on by default since the 0.9.28 migration), and
    // Device Update is its interval — the pair the HEAD item asks the
    // Telemetry screen to expose as a real labeled control.
    fTel[5] = B("Automatic Telemetry", &moduleConfig.telemetry.device_telemetry_enabled);
    fTel[6] = U("Device Update (s)", &moduleConfig.telemetry.device_update_interval);
    fTel[7] = U("Environment Update (s)", &moduleConfig.telemetry.environment_update_interval);
    fCanned[0] = B("Rotary Switch", &moduleConfig.canned_message.rotary1_enabled);
    fCanned[1] = B("Up/Down Switch", &moduleConfig.canned_message.updown1_enabled);
    fCanned[2] = B("Send Bell", &moduleConfig.canned_message.send_bell);
    fNbr[0] = B("Enabled", &moduleConfig.neighbor_info.enabled);
    fNbr[1] = B("Send Over LoRa", &moduleConfig.neighbor_info.transmit_over_lora);
    fNbr[2] = U("Update Interval (s)", &moduleConfig.neighbor_info.update_interval);
    fDet[0] = B("Enabled", &moduleConfig.detection_sensor.enabled);
    fDet[1] = B("Send Bell", &moduleConfig.detection_sensor.send_bell);
    fDet[2] = B("Use Pull-Up", &moduleConfig.detection_sensor.use_pullup);
    fDet[3] = U("Min Broadcast (s)", &moduleConfig.detection_sensor.minimum_broadcast_secs);
    fDet[4] = U("State Broadcast (s)", &moduleConfig.detection_sensor.state_broadcast_secs);
    fRemote[0] = B("Enabled", &moduleConfig.remote_hardware.enabled);
    fRemote[1] = B("Allow Any Pin", &moduleConfig.remote_hardware.allow_undefined_pin_access);
    fAmb[0] = B("LED On", &moduleConfig.ambient_lighting.led_state);
    ADV_SECTIONS[ADV_COUNT++] = {"MQTT", fMqtt, 5};
    ADV_SECTIONS[ADV_COUNT++] = {"Serial", fSerial, 2};
    ADV_SECTIONS[ADV_COUNT++] = {"External Notification", fExt, 5};
    ADV_SECTIONS[ADV_COUNT++] = {"Store and Forward", fSf, 5};
    ADV_SECTIONS[ADV_COUNT++] = {"Range Test", fRange, 4};
    ADV_SECTIONS[ADV_COUNT++] = {"Telemetry", fTel, 8};
    ADV_SECTIONS[ADV_COUNT++] = {"Canned Messages", fCanned, 3};
    ADV_SECTIONS[ADV_COUNT++] = {"Neighbor Info", fNbr, 3};
    ADV_SECTIONS[ADV_COUNT++] = {"Detection Sensor", fDet, 5};
    ADV_SECTIONS[ADV_COUNT++] = {"Remote Hardware", fRemote, 2};
    ADV_SECTIONS[ADV_COUNT++] = {"Ambient Lighting", fAmb, 1};
}

lv_obj_t *sAdvList = nullptr, *advListBody = nullptr;
lv_obj_t *sAdvEdit = nullptr, *advEditBody = nullptr, *advEditTitle = nullptr, *advEditNote = nullptr;
uint8_t advEditIdx = 0;

void showAdvEdit(uint8_t idx);

void onAdvSection(lv_event_t *e)
{
    showAdvEdit((uint8_t)(uintptr_t)lv_event_get_user_data(e));
}

void buildAdvList()
{
    sAdvList = lv_obj_create(NULL);
    styleScreen(sAdvList);
    mkLabel(sAdvList, "ADVANCED SETTINGS", 10, 6, 230, cAccent(), &lv_font_montserrat_16);
    lv_obj_t *bBack = mkButton(sAdvList, "Back", 226, 4, 84, 28,
                               [](lv_event_t *) { showSetup(); }, nullptr, cPanel(), cText());
    advListBody = lv_obj_create(sAdvList);
    lv_obj_set_pos(advListBody, 0, 36);
    lv_obj_set_size(advListBody, 320, 168);
    lv_obj_set_style_bg_opa(advListBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_opa(advListBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(advListBody, 0, LV_PART_MAIN);
    lv_obj_t *navObjs[] = {bBack};
    navRegister(sAdvList, navObjs, 1, bBack);
}

void showAdvList(lv_event_t *)
{
    advBuildTable();
    if (!sAdvList)
        buildAdvList();
    lv_obj_set_style_bg_color(sAdvList, lv_color_hex(cBg()), LV_PART_MAIN);
    lv_obj_clean(advListBody);
    for (int i = 0; i < ADV_COUNT; i++) {
        lv_obj_t *b = mkButton(advListBody, ADV_SECTIONS[i].name, 10, 2 + i * 36, 300, 30, onAdvSection,
                               (void *)(uintptr_t)i, cPanel(), cText());
        lv_obj_set_style_text_font(lv_obj_get_child(b, 0), &lv_font_montserrat_14, LV_PART_MAIN);
    }
    lv_screen_load_anim(sAdvList, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// Generic number editor for one u32 field.
lv_obj_t *sAdvField = nullptr, *taAdvField = nullptr, *advFieldTitle = nullptr;
const AdvField *advFieldCur = nullptr;

void refreshAdvEdit();

void onAdvFieldOk(lv_event_t *)
{
    if (advFieldCur && advFieldCur->type == 1) {
        const char *t = lv_textarea_get_text(taAdvField);
        *(uint32_t *)advFieldCur->ptr = (uint32_t)strtoul(t ? t : "0", nullptr, 10);
    }
    showAdvEdit(advEditIdx);
}

void buildAdvField()
{
    sAdvField = lv_obj_create(NULL);
    styleScreen(sAdvField);
    advFieldTitle = mkLabel(sAdvField, "", 10, 6, 300, cAccent(), &lv_font_montserrat_16);
    lv_label_set_long_mode(advFieldTitle, LV_LABEL_LONG_MODE_DOTS);
    taAdvField = lv_textarea_create(sAdvField);
    kbAttach(taAdvField);
    lv_obj_set_pos(taAdvField, 10, 40);
    lv_obj_set_size(taAdvField, 300, 34);
    lv_textarea_set_one_line(taAdvField, true);
    lv_textarea_set_max_length(taAdvField, 10);
    lv_textarea_set_accepted_chars(taAdvField, "0123456789");
    lv_obj_t *bOk = mkButton(sAdvField, "OK", 10, 86, 145, 32, onAdvFieldOk, nullptr, cAccent(), 0xff000000);
    lv_obj_t *bCancel = mkButton(sAdvField, "Cancel", 165, 86, 145, 32,
                                 [](lv_event_t *) { showAdvEdit(advEditIdx); }, nullptr, cPanel(), cText());
    mkLabel(sAdvField, "Edits apply when you tap Save on the section screen.", 10, 130, 300, cDim(),
            &lv_font_montserrat_12);
    lv_obj_t *navObjs[] = {taAdvField, bOk, bCancel};
    navRegister(sAdvField, navObjs, 3, taAdvField);
}

void onAdvFieldRow(lv_event_t *e)
{
    const AdvField *f = (const AdvField *)lv_event_get_user_data(e);
    if (!f)
        return;
    if (f->type == 0) {
        *(bool *)f->ptr = !*(bool *)f->ptr;
        refreshAdvEdit();
        return;
    }
    advFieldCur = f;
    if (!sAdvField)
        buildAdvField();
    lv_obj_set_style_bg_color(sAdvField, lv_color_hex(cBg()), LV_PART_MAIN);
    lv_label_set_text(advFieldTitle, f->label);
    char buf[16];
    snprintf(buf, sizeof(buf), "%u", *(uint32_t *)f->ptr); // pre-fill the real value
    lv_textarea_set_text(taAdvField, buf);
    lv_screen_load_anim(sAdvField, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

void refreshAdvEdit()
{
    if (!advEditBody)
        return;
    const AdvSection &sec = ADV_SECTIONS[advEditIdx];
    lv_label_set_text(advEditTitle, sec.name);
    lv_obj_clean(advEditBody);
    for (int i = 0; i < sec.n; i++) {
        const AdvField &f = sec.fields[i];
        char buf[96];
        if (f.type == 0)
            snprintf(buf, sizeof(buf), "%s: %s", f.label, *(bool *)f.ptr ? "ON" : "OFF");
        else
            snprintf(buf, sizeof(buf), "%s: %u", f.label, *(uint32_t *)f.ptr);
        lv_obj_t *b = mkButton(advEditBody, buf, 10, 2 + i * 36, 300, 30, onAdvFieldRow, (void *)&f, cPanel(),
                               cText());
        lv_obj_set_style_text_font(lv_obj_get_child(b, 0), &lv_font_montserrat_14, LV_PART_MAIN);
        lv_label_set_long_mode(lv_obj_get_child(b, 0), LV_LABEL_LONG_MODE_DOTS);
    }
}

void onAdvSave(lv_event_t *)
{
    uiCfgReload(SEGMENT_MODULECONFIG); // 0.9.18: staged wording — the save lands at the drain
    lv_label_set_text(advEditNote, "Saving.");
}

void buildAdvEdit()
{
    sAdvEdit = lv_obj_create(NULL);
    styleScreen(sAdvEdit);
    advEditTitle = mkLabel(sAdvEdit, "", 10, 6, 210, cAccent(), &lv_font_montserrat_16);
    lv_label_set_long_mode(advEditTitle, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_t *bBack = mkButton(sAdvEdit, "Back", 226, 4, 84, 28,
                               [](lv_event_t *) { showAdvList(nullptr); }, nullptr, cPanel(), cText());
    advEditBody = lv_obj_create(sAdvEdit);
    lv_obj_set_pos(advEditBody, 0, 36);
    lv_obj_set_size(advEditBody, 320, 132);
    lv_obj_set_style_bg_opa(advEditBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_opa(advEditBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(advEditBody, 0, LV_PART_MAIN);
    lv_obj_t *bSave = mkButton(sAdvEdit, "Save", 10, 172, 145, 30, onAdvSave, nullptr, cAccent(), 0xff000000);
    advEditNote = mkLabel(sAdvEdit, "", 165, 178, 145, cDim(), &lv_font_montserrat_12);
    lv_obj_t *navObjs[] = {bSave, bBack};
    navRegister(sAdvEdit, navObjs, 2, bSave);
}

void showAdvEdit(uint8_t idx)
{
    advBuildTable();
    advEditIdx = idx;
    if (!sAdvEdit)
        buildAdvEdit();
    lv_obj_set_style_bg_color(sAdvEdit, lv_color_hex(cBg()), LV_PART_MAIN);
    lv_label_set_text(advEditNote, "");
    refreshAdvEdit();
    lv_screen_load_anim(sAdvEdit, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ----- Screen Lock PIN + Lock screen -----
lv_obj_t *sPin = nullptr, *taPin = nullptr, *pinTitle = nullptr, *pinNote = nullptr;
uint8_t pinMode = 0; // 0 = set, 1 = unlock to Home, 2 = gate into SETUP
lv_obj_t *sLock = nullptr;
void onPinOk(lv_event_t *);
void onPinCancel(lv_event_t *);

void showPin(uint8_t mode, const char *title)
{
    pinMode = mode;
    if (!sPin) {
        sPin = lv_obj_create(NULL);
        styleScreen(sPin);
        pinTitle = mkLabel(sPin, "", 10, 6, 300, cAccent(), &lv_font_montserrat_16);
        lv_obj_set_style_text_align(pinTitle, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
        taPin = lv_textarea_create(sPin);
        kbAttach(taPin);
        lv_obj_set_pos(taPin, 60, 40);
        lv_obj_set_size(taPin, 200, 36);
        lv_textarea_set_one_line(taPin, true);
        lv_textarea_set_password_mode(taPin, true);
        lv_textarea_set_max_length(taPin, 6);
        lv_textarea_set_accepted_chars(taPin, "0123456789");
        lv_textarea_set_placeholder_text(taPin, "PIN");
        lv_obj_t *bOk = mkButton(sPin, "OK", 60, 88, 95, 32, onPinOk, nullptr, cAccent(), 0xff000000);
        lv_obj_t *bCancel = mkButton(sPin, "Cancel", 165, 88, 95, 32, onPinCancel, nullptr, cPanel(), cText());
        pinNote = mkLabel(sPin, "", 10, 132, 300, cDim(), &lv_font_montserrat_12);
        lv_obj_set_style_text_align(pinNote, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
        lv_label_set_long_mode(pinNote, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_t *navObjs[] = {taPin, bOk, bCancel};
        navRegister(sPin, navObjs, 3, taPin);
    }
    lv_obj_set_style_bg_color(sPin, lv_color_hex(cBg()), LV_PART_MAIN);
    lv_label_set_text(pinTitle, title);
    lv_textarea_set_text(taPin, "");
    lv_label_set_text(pinNote, mode == 0 ? "Choose a 4 to 6 digit PIN." : "");
    lv_screen_load_anim(sPin, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

void onPinOk(lv_event_t *)
{
    const char *t = lv_textarea_get_text(taPin);
    int len = t ? (int)strlen(t) : 0;
    if (pinMode == 0) {
        if (len < 4 || len > 6) {
            lv_label_set_text(pinNote, "PIN must be 4 to 6 digits.");
            return;
        }
        uiconfig.pin_code = (uint32_t)atoi(t);
        sessionUnlocked = true;
        if (pinThenApply == 1)
            uiconfig.screen_lock = true;
        else if (pinThenApply == 2)
            uiconfig.settings_lock = true;
        // 0.9.18: one queued uiconfig commit lands all three mutations
        // (they used to be up to three synchronous saves).
        uiCfgUiConfig();
        pinThenApply = 0;
        showSetup();
        return;
    }
    if (uiconfig.pin_code && t && (uint32_t)atoi(t) == uiconfig.pin_code) {
        sessionUnlocked = true;
        if (pinMode == 2)
            showSetup();
        else
            goBack(nullptr);
        return;
    }
    lv_label_set_text(pinNote, "Wrong PIN. Try again.");
    lv_textarea_set_text(taPin, "");
}

void onPinCancel(lv_event_t *)
{
    pinThenApply = 0;
    if (pinMode == 0)
        showSetup();
    else if (pinMode == 2)
        goBack(nullptr);
    else
        showLockScr();
}

void showPinSet(lv_event_t *)
{
    showPin(0, "SET PIN");
}

void showPinGate()
{
    showPin(2, "ENTER PIN");
}

void buildLock()
{
    sLock = lv_obj_create(NULL);
    styleScreen(sLock);
    lv_obj_t *t = mkLabel(sLock, "SCREEN LOCKED", 0, 60, 320, cAccent(), &lv_font_montserrat_16);
    lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_t *s = mkLabel(sLock, "This deck is locked.", 0, 92, 320, cText(), &lv_font_montserrat_14);
    lv_obj_set_style_text_align(s, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_t *b = mkButton(sLock, "Unlock", 85, 140, 150, 36,
                           [](lv_event_t *) { showPin(1, "ENTER PIN"); }, nullptr, cAccent(), 0xff000000);
    lv_obj_t *navObjs[] = {b};
    navRegister(sLock, navObjs, 1, b);
}

void showLockScr()
{
    if (!sLock)
        buildLock();
    lv_obj_set_style_bg_color(sLock, lv_color_hex(cBg()), LV_PART_MAIN);
    lv_screen_load_anim(sLock, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

void onLockNow(lv_event_t *)
{
    // 0.9.21: Lock Now is a real re-lock — the session unlock is
    // dropped, so the PIN gates again (SETUP under the settings lock,
    // and the Wake on New Text path lands on this lock screen rather
    // than opening a conversation past it).
    sessionUnlocked = false;
    if (uiconfig.pin_code)
        showLockScr();
    else {
        pinThenApply = 1; // set the PIN first, then lock on
        showPinSet(nullptr);
    }
}

// ----- Touch recalibration -----
// The shipped panel affine stays in the driver as the base transform.
// Calibration records DELIVERED points per target and fits a residual
// correction affine, applied as a wrap on the pointer indev's read
// callback and persisted in NVS. Reset restores the shipped behavior.
bool tcalEnabled = false;
float tcalM[6] = {1, 0, 0, 0, 1, 0};
bool tcalSuspend = false;
bool tcalWrapped = false;
lv_indev_read_cb_t tcalOrigRead = nullptr;

void tcalReadCb(lv_indev_t *indev, lv_indev_data_t *data)
{
    if (tcalOrigRead)
        tcalOrigRead(indev, data);
    // 0.9.19: the correction applies to RELEASED samples too — LVGL
    // hit-tests the release point, and a raw release coordinate could
    // land off a small button and silently eat the click (field: Node
    // Detail Message/Trace dead to touch with a calibration active).
    if (tcalEnabled && !tcalSuspend) {
        float dx = (float)data->point.x, dy = (float)data->point.y;
        data->point.x = (lv_coord_t)lroundf(tcalM[0] * dx + tcalM[1] * dy + tcalM[2]);
        data->point.y = (lv_coord_t)lroundf(tcalM[3] * dx + tcalM[4] * dy + tcalM[5]);
    }
}

void tcalPersist()
{
    // 0.9.18: the calibration's NVS write rides the cfg queue (the
    // affine itself already applies in RAM — tcalReadCb reads tcalM
    // live, so touch is correct from this moment; only the persist is
    // deferred). The direct write remains as the queue-full fallback.
    auto *m = OverlandModule::instance;
    if (m && m->queueCfgPrefsTcal(tcalEnabled, tcalM))
        return;
#if defined(ARCH_ESP32)
    OutpostPrefs p;
    if (p.begin("outpost", false)) {
        p.putBool("tcal_on", tcalEnabled);
        const char *keys[6] = {"tcal_a", "tcal_b", "tcal_c", "tcal_d", "tcal_e", "tcal_f"};
        for (int i = 0; i < 6; i++)
            p.putFloat(keys[i], tcalM[i]);
        p.end();
    }
#endif
}

void tcalInstall()
{
#if defined(ARCH_ESP32)
    OutpostPrefs p;
    if (p.begin("outpost", true)) {
        tcalEnabled = p.getBool("tcal_on", false);
        const char *keys[6] = {"tcal_a", "tcal_b", "tcal_c", "tcal_d", "tcal_e", "tcal_f"};
        const float dflt[6] = {1, 0, 0, 0, 1, 0};
        for (int i = 0; i < 6; i++)
            tcalM[i] = p.getFloat(keys[i], dflt[i]);
        p.end();
    }
#endif
    lv_indev_t *ptr = navFindIndev(LV_INDEV_TYPE_POINTER);
    if (ptr && !tcalWrapped) {
        tcalOrigRead = lv_indev_get_read_cb(ptr);
        if (tcalOrigRead) {
            lv_indev_set_read_cb(ptr, tcalReadCb);
            tcalWrapped = true;
        }
    }
}

lv_obj_t *sTouchCal = nullptr, *calNote = nullptr;
int calDx[9], calDy[9];
bool calHit[9];
// Same 3x3 target grid the Touch Test uses (kept as local constants:
// the Touch Test's own arrays live further down this file).
const int CAL_TX[3] = {48, 160, 272};
const int CAL_TY[3] = {52, 118, 184};

bool solve3(double A[3][3], double b[3], double x[3])
{
    double M[3][4];
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++)
            M[r][c] = A[r][c];
        M[r][3] = b[r];
    }
    for (int c = 0; c < 3; c++) {
        int piv = c;
        for (int r = c + 1; r < 3; r++)
            if (fabs(M[r][c]) > fabs(M[piv][c]))
                piv = r;
        if (fabs(M[piv][c]) < 1e-9)
            return false;
        if (piv != c)
            for (int k = 0; k < 4; k++) {
                double t = M[c][k];
                M[c][k] = M[piv][k];
                M[piv][k] = t;
            }
        for (int r = 0; r < 3; r++) {
            if (r == c)
                continue;
            double f = M[r][c] / M[c][c];
            for (int k = 0; k < 4; k++)
                M[r][k] -= f * M[c][k];
        }
    }
    for (int i = 0; i < 3; i++)
        x[i] = M[i][3] / M[i][i];
    return true;
}

void onCalPoint(lv_event_t *)
{
    lv_indev_t *indev = lv_indev_active();
    if (!indev)
        return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    int best = -1, bd = 1 << 30;
    for (int i = 0; i < 9; i++) {
        int dx = p.x - CAL_TX[i % 3], dy = p.y - CAL_TY[i / 3];
        int d = dx * dx + dy * dy;
        if (d < bd) {
            bd = d;
            best = i;
        }
    }
    if (best < 0 || bd > 48 * 48)
        return;
    calDx[best] = p.x;
    calDy[best] = p.y;
    calHit[best] = true;
    // Repaint target states: redraw is done by rebuilding label text.
    int n = 0;
    for (int i = 0; i < 9; i++)
        if (calHit[i])
            n++;
    char buf[96];
    snprintf(buf, sizeof(buf), "Targets hit: %d/9. Tap every + as close to center as you can.", n);
    lv_label_set_text(calNote, buf);
}

void onCalDone(lv_event_t *)
{
    int n = 0;
    for (int i = 0; i < 9; i++)
        if (calHit[i])
            n++;
    if (n < 6) {
        lv_label_set_text(calNote, "Tap at least 6 targets before saving.");
        return;
    }
    double sxx = 0, sxy = 0, sx = 0, syy = 0, sy = 0;
    double bx[3] = {0, 0, 0}, by[3] = {0, 0, 0};
    for (int i = 0; i < 9; i++) {
        if (!calHit[i])
            continue;
        double dx = calDx[i], dy = calDy[i];
        double tx = CAL_TX[i % 3], ty = CAL_TY[i / 3];
        sxx += dx * dx;
        sxy += dx * dy;
        sx += dx;
        syy += dy * dy;
        sy += dy;
        bx[0] += dx * tx;
        bx[1] += dy * tx;
        bx[2] += tx;
        by[0] += dx * ty;
        by[1] += dy * ty;
        by[2] += ty;
    }
    double A[3][3] = {{sxx, sxy, sx}, {sxy, syy, sy}, {sx, sy, (double)n}};
    double solX[3], solY[3];
    if (!solve3(A, bx, solX) || !solve3(A, by, solY)) {
        lv_label_set_text(calNote, "Those taps do not fit. Reset and try again.");
        return;
    }
    float worst = 0;
    for (int i = 0; i < 9; i++) {
        if (!calHit[i])
            continue;
        float px = (float)(solX[0] * calDx[i] + solX[1] * calDy[i] + solX[2]);
        float py = (float)(solY[0] * calDx[i] + solY[1] * calDy[i] + solY[2]);
        float rx = fabsf(px - CAL_TX[i % 3]), ry = fabsf(py - CAL_TY[i / 3]);
        if (rx > worst)
            worst = rx;
        if (ry > worst)
            worst = ry;
    }
    for (int i = 0; i < 3; i++) {
        tcalM[i] = (float)solX[i];
        tcalM[3 + i] = (float)solY[i];
    }
    tcalEnabled = true;
    tcalPersist();
    tcalSuspend = false;
    char buf[120];
    snprintf(buf, sizeof(buf), "Calibration applied (worst miss %.0f px). Reset to Default restores the shipped fit.", worst);
    lv_label_set_text(calNote, buf);
}

void onCalReset(lv_event_t *)
{
    tcalEnabled = false;
    const float ident[6] = {1, 0, 0, 0, 1, 0};
    for (int i = 0; i < 6; i++)
        tcalM[i] = ident[i];
    tcalPersist();
    lv_label_set_text(calNote, "Calibration reset. The shipped touch fit is back in charge.");
}

void buildTouchCal()
{
    sTouchCal = lv_obj_create(NULL);
    styleScreen(sTouchCal);
    mkLabel(sTouchCal, "TOUCH CALIBRATION", 10, 6, 250, cAccent(), &lv_font_montserrat_16);
    calNote = mkLabel(sTouchCal, "", 10, 26, 300, cDim(), &lv_font_montserrat_12);
    lv_label_set_long_mode(calNote, LV_LABEL_LONG_MODE_WRAP);
    for (int i = 0; i < 9; i++) {
        int cx = CAL_TX[i % 3], cy = CAL_TY[i / 3];
        lv_obj_t *ring = lv_obj_create(sTouchCal);
        lv_obj_set_size(ring, 29, 29);
        lv_obj_set_pos(ring, cx - 14, cy - 14);
        lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(ring, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_border_color(ring, lv_color_hex(cAccent()), LV_PART_MAIN);
        lv_obj_set_style_border_width(ring, 2, LV_PART_MAIN);
        lv_obj_clear_flag(ring, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *plus = lv_label_create(sTouchCal);
        lv_label_set_text(plus, "+");
        lv_obj_set_style_text_color(plus, lv_color_hex(cAccent()), LV_PART_MAIN);
        lv_obj_set_style_text_font(plus, &lv_font_montserrat_16, LV_PART_MAIN);
        lv_obj_set_pos(plus, cx - 6, cy - 12);
        lv_obj_clear_flag(plus, LV_OBJ_FLAG_CLICKABLE);
    }
    lv_obj_add_event_cb(sTouchCal, onCalPoint, LV_EVENT_PRESSED, nullptr);
    lv_obj_t *bDone = mkButton(sTouchCal, "Save", 10, 204, 96, 30, onCalDone, nullptr, cAccent(), 0xff000000);
    lv_obj_t *bReset = mkButton(sTouchCal, "Reset to Default", 112, 204, 108, 30, onCalReset, nullptr, cPanel(), cText());
    lv_obj_set_style_text_font(lv_obj_get_child(bReset, 0), &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_t *bBack = mkButton(sTouchCal, "Back", 226, 204, 84, 30,
                               [](lv_event_t *) {
                                   tcalSuspend = false;
                                   showTouchTest(nullptr);
                               },
                               nullptr, cPanel(), cText());
    lv_obj_t *navObjs[] = {bDone, bReset, bBack};
    navRegister(sTouchCal, navObjs, 3, bDone);
}

void showTouchCal(lv_event_t *)
{
    if (!sTouchCal)
        buildTouchCal();
    lv_obj_set_style_bg_color(sTouchCal, lv_color_hex(cBg()), LV_PART_MAIN);
    for (int i = 0; i < 9; i++)
        calHit[i] = false;
    tcalSuspend = true; // measure the delivered points, uncorrected
    lv_label_set_text(calNote, "Targets hit: 0/9. Tap every + as close to center as you can.");
    lv_screen_load_anim(sTouchCal, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// Night-toggle teardown for the 0.9.16 screens (called from
// toggleNight): delete them so they rebuild in the new palette, and
// null every child pointer into them.
void parityScreensTeardown()
{
    for (auto pp : {&sWifi, &sFixedPos, &sResetScr, &sChanList, &sChanEdit, &sQr, &sDm, &sTools, &sAdvList,
                    &sAdvEdit, &sAdvField, &sPin, &sLock, &sTouchCal, &sDash, &sCatConn, &sCatIdent, &sCatDevice,
                    &sCatPos, &sCatDisp, &sCatPower, &sCatNode, &sCatAdv, &sCatAbout})
        if (*pp) {
            lv_obj_del(*pp);
            *pp = nullptr;
        }
    dashBody = dashBackBtn = nullptr;
    dashRowN = 0;
    setupLangLabel = setupTzLabel = powerLabel = nullptr;
    taWifiSsid = taWifiPsk = wifiStateLabel = wifiNote = nullptr;
    taFixLat = taFixLon = fixStateLabel = fixNote = nullptr;
    resetNote = nullptr;
    for (auto &b : resetBtnLabel)
        b = nullptr;
    chanListBody = nullptr;
    taChanName = taChanPsk = chanEditTitle = chanEditNote = chanRoleLabel = nullptr;
    qrCodeObj = qrTitle = qrNote = nullptr;
    dmBody = dmTitle = taDm = nullptr;
    dmSigSeen = 0xFFFFFFFF;
    toolsBody = nullptr;
    toolsSigSeen = 0xFFFFFFFF;
    advListBody = nullptr;
    advEditBody = advEditTitle = advEditNote = nullptr;
    taAdvField = advFieldTitle = nullptr;
    taPin = pinTitle = pinNote = nullptr;
    calNote = nullptr;
    taNodeSearch = nodesFilterLabel = nullptr;
    mapFollowLabel = nullptr;
    setupRoleLabel = setupPresetLabel = setupGpsModeLabel = setupBrightLabel = nullptr;
    setupIgnoreMqttLabel = setupOkMqttLabel = nullptr;
    setupAlertsLabel = setupRingLabel = setupScrLockLabel = setupSetLockLabel = nullptr;
    setupBackupLabel = setupRestoreLabel = nullptr;
}

// ---------- expansions (0.9.4) ----------
// Engine frame colors are literal 0xRRGGBB (top byte 0xAA) or palette
// codes (0xBB......) resolved against the Outpost palette at composite.
uint32_t appColor(uint32_t code)
{
    if ((code >> 24) == 0xAA)
        return 0xff000000u | (code & 0xFFFFFFu);
    switch (code) {
    case Expansions::COL_PAL_DIM:
        return cDim();
    case Expansions::COL_PAL_AMBER:
        return cAccent();
    case Expansions::COL_PAL_GREEN:
        return cGreen();
    case Expansions::COL_PAL_RED:
        return cRed();
    case Expansions::COL_PAL_PANEL:
        return cPanel();
    case Expansions::COL_PAL_BG:
        return cBg();
    default:
        return cText();
    }
}

const lv_font_t *appFont(int size)
{
    if (size >= 24)
        return &lv_font_montserrat_28;
    if (size >= 15)
        return &lv_font_montserrat_16;
    if (size >= 13)
        return &lv_font_montserrat_14;
    if (size > 0)
        return &lv_font_montserrat_12;
    return &lv_font_montserrat_14;
}

void refreshApps();
uint32_t appsSig();

void onAppsBack(lv_event_t *) { showSetup(); }

void onAppsSeg(lv_event_t *e)
{
    appsStoreSeg = lv_event_get_user_data(e) != nullptr;
    refreshApps();
    appsSigSeen = appsSig();
}

void onAppsRefresh(lv_event_t *)
{
    Expansions::storeRefresh();
    refreshApps();
    appsSigSeen = appsSig();
}

void onStoreAction(lv_event_t *e)
{
    int i = (int)(uintptr_t)lv_event_get_user_data(e);
    const auto *a = Expansions::catalogApp(i);
    if (!a)
        return;
    char id[33];
    snprintf(id, sizeof(id), "%s", a->id);
    if (a->installed && !a->updateAvail) {
        Expansions::launchApp(id);
        showAppRun();
        return;
    }
    Expansions::storeInstall(id); // Get, or badge Update (explicit tap only)
    refreshApps();
    appsSigSeen = appsSig();
}

void onInstOpen(lv_event_t *e)
{
    int i = (int)(uintptr_t)lv_event_get_user_data(e);
    const auto *a = Expansions::installedApp(i);
    if (!a)
        return;
    char id[33];
    snprintf(id, sizeof(id), "%s", a->id);
    Expansions::launchApp(id);
    showAppRun();
}

void onInstToggle(lv_event_t *e)
{
    int i = (int)(uintptr_t)lv_event_get_user_data(e);
    const auto *a = Expansions::installedApp(i);
    if (!a)
        return;
    char id[33];
    snprintf(id, sizeof(id), "%s", a->id);
    Expansions::setEnabled(id, !a->enabled);
    refreshApps();
    appsSigSeen = appsSig();
}

void onInstRemove(lv_event_t *e)
{
    int i = (int)(uintptr_t)lv_event_get_user_data(e);
    const auto *a = Expansions::installedApp(i);
    if (!a)
        return;
    char id[33];
    snprintf(id, sizeof(id), "%s", a->id);
    Expansions::removeApp(id);
    refreshApps();
    appsSigSeen = appsSig();
}

void refreshApps()
{
    if (!appsBody)
        return;
    if (appsSegStoreBtn && appsSegInstBtn) {
        lv_obj_set_style_bg_color(appsSegStoreBtn, lv_color_hex(appsStoreSeg ? cPanel() : cBg()), LV_PART_MAIN);
        lv_obj_set_style_text_color(lv_obj_get_child(appsSegStoreBtn, 0),
                                    lv_color_hex(appsStoreSeg ? cAccent() : cDim()), LV_PART_MAIN);
        lv_obj_set_style_bg_color(appsSegInstBtn, lv_color_hex(appsStoreSeg ? cBg() : cPanel()), LV_PART_MAIN);
        lv_obj_set_style_text_color(lv_obj_get_child(appsSegInstBtn, 0),
                                    lv_color_hex(appsStoreSeg ? cDim() : cAccent()), LV_PART_MAIN);
    }
    lv_label_set_text(appsStatus, Expansions::storeStatus());
    lv_obj_clean(appsBody);
    lv_obj_scroll_to_y(appsBody, 0, LV_ANIM_OFF);
    int y = 2;
    char buf[224];
    if (appsStoreSeg) {
        if (!Expansions::sdPresent()) {
            mkLabel(appsBody, "No SD card.\n\nExpansion apps live on the SD card.\nInsert one, then come back here.",
                    10, y, 300, cDim());
            return;
        }
        int n = Expansions::catalogCount();
        if (!n) {
            mkLabel(appsBody, "No catalog yet.\n\nTurn on Wi-Fi in Setup, under\nConnectivity, then tap Refresh.", 10, y,
                    300, cDim());
            return;
        }
        for (int i = 0; i < n; i++) {
            const auto *a = Expansions::catalogApp(i);
            if (!a)
                continue;
            snprintf(buf, sizeof(buf), "%.36s  v%s", a->name, a->version);
            lv_obj_t *anm = mkLabel(appsBody, buf, 10, y, 216, a->apiOk ? cText() : cDim(), &lv_font_montserrat_14);
            lv_label_set_long_mode(anm, LV_LABEL_LONG_MODE_DOTS);
            const char *act = a->installed ? (a->updateAvail ? "Update" : "Open") : "Get";
            mkButton(appsBody, act, 232, y, 78, 30, onStoreAction, (void *)(uintptr_t)i, cPanel(), cAccent());
            y += 19;
            if (!a->apiOk) {
                lv_obj_t *nw = mkLabel(appsBody, "Needs a newer Outpost. Update the firmware.", 10, y, 300, cRed());
                lv_label_set_long_mode(nw, LV_LABEL_LONG_MODE_DOTS);
                y += 17;
            } else if (a->tagline[0]) {
                lv_obj_t *tl = mkLabel(appsBody, a->tagline, 10, y, 300, cDim());
                lv_label_set_long_mode(tl, LV_LABEL_LONG_MODE_DOTS);
                y += 17;
            }
            if (a->installed) {
                snprintf(buf, sizeof(buf), "Installed v%s%s", a->installedVer[0] ? a->installedVer : a->version,
                         a->updateAvail ? " - update available" : "");
            } else {
                snprintf(buf, sizeof(buf), "%lu KB%s%s", (unsigned long)((a->size + 1023) / 1024),
                         a->caps[0] ? "  -  " : "", a->caps);
            }
            lv_obj_t *cl = mkLabel(appsBody, buf, 10, y, 300, cDim());
            lv_label_set_long_mode(cl, LV_LABEL_LONG_MODE_DOTS);
            y += 24;
        }
    } else {
        int n = Expansions::installedCount();
        if (!n) {
            mkLabel(appsBody, "No apps installed yet.\n\nOpen the Store tab to get the launch apps.", 10, y, 300,
                    cDim());
            return;
        }
        for (int i = 0; i < n; i++) {
            const auto *a = Expansions::installedApp(i);
            if (!a)
                continue;
            const char *ver = a->installedVer[0] ? a->installedVer : a->version;
            snprintf(buf, sizeof(buf), "%.36s  v%s", a->name, ver);
            mkLabel(appsBody, buf, 10, y, 300, cText(), &lv_font_montserrat_14);
            y += 19;
            if (!a->enabled && a->crashes >= 3)
                mkLabel(appsBody, "Crashed 3 times - disabled. Enable to retry.", 10, y, 300, cRed());
            else if (!a->enabled)
                mkLabel(appsBody, "Disabled", 10, y, 300, cDim());
            else if (a->updateAvail)
                mkLabel(appsBody, "Update available in the Store", 10, y, 300, cAccent());
            else
                mkLabel(appsBody, "Enabled", 10, y, 300, cDim());
            y += 17;
            mkButton(appsBody, "Open", 10, y, 92, 28, onInstOpen, (void *)(uintptr_t)i, cPanel(), cAccent());
            mkButton(appsBody, a->enabled ? "Disable" : "Enable", 108, y, 92, 28, onInstToggle,
                     (void *)(uintptr_t)i, cPanel(), cText());
            mkButton(appsBody, "Remove", 206, y, 104, 28, onInstRemove, (void *)(uintptr_t)i, cPanel(), cRed());
            y += 38;
        }
    }
}

uint32_t appsSig()
{
    uint32_t s = ((uint32_t)Expansions::storeState() << 24) ^ ((uint32_t)Expansions::catalogCount() << 12) ^
                 ((uint32_t)Expansions::installedCount() << 4) ^ (uint32_t)Expansions::updateCount() ^
                 (appsStoreSeg ? 0x8000u : 0u);
    for (int i = 0; i < Expansions::installedCount(); i++) {
        const auto *a = Expansions::installedApp(i);
        if (a)
            s = s * 33 + (a->enabled ? 1u : 0u) + (uint32_t)a->crashes * 7u;
    }
    const char *st = Expansions::storeStatus();
    while (*st)
        s = s * 33 + (uint8_t)*st++;
    return s;
}

void buildApps()
{
    sApps = lv_obj_create(NULL);
    styleScreen(sApps);
    mkLabel(sApps, "EXPANSIONS", 10, 8, 200, cAccent(), &lv_font_montserrat_16);
    lv_obj_t *navRefresh = mkButton(sApps, "Refresh", 220, 4, 90, 28, onAppsRefresh, nullptr, cPanel(), cText());
    appsSegStoreBtn = mkButton(sApps, "Store", 10, 38, 148, 28, onAppsSeg, (void *)(uintptr_t)1, cPanel(), cText());
    appsSegInstBtn = mkButton(sApps, "Installed", 162, 38, 148, 28, onAppsSeg, nullptr, cPanel(), cText());
    appsStatus = mkLabel(sApps, "", 10, 71, 300, cDim());
    lv_label_set_long_mode(appsStatus, LV_LABEL_LONG_MODE_DOTS);
    appsBody = lv_obj_create(sApps);
    lv_obj_set_pos(appsBody, 0, 90);
    lv_obj_set_size(appsBody, 320, 108);
    lv_obj_set_style_bg_opa(appsBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_opa(appsBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(appsBody, 0, LV_PART_MAIN);
    lv_obj_t *navBack = mkButton(sApps, "Back", 10, 204, 90, 30, onAppsBack, nullptr, cPanel(), cText());
    lv_obj_t *navObjs[] = {navRefresh, appsSegStoreBtn, appsSegInstBtn, navBack};
    navRegister(sApps, navObjs, 4, navBack);
}

void showApps(lv_event_t *)
{
    Expansions::init();
    if (!sApps)
        buildApps();
    lv_obj_set_style_bg_color(sApps, lv_color_hex(cBg()), LV_PART_MAIN);
    refreshApps();
    appsSigSeen = appsSig();
    lv_screen_load_anim(sApps, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ---------- app runner ----------
// Chart backing store: copied out of the frame at composite time; the
// draw callback reads these statics, never the frame itself.
float appChartA[96], appChartB[96];
uint8_t appChartN = 0, appChartN2 = 0;
float appChartMin = 0, appChartMax = 0;
bool appChartFill = false, appChartDash2 = false;
int appListCb = -1;          // the one list a frame may carry
char appFieldVal[96] = "";   // current value of the frame's field
uint8_t *appCanvasBuf = nullptr;
lv_draw_buf_t appCanvasDrawBuf;

void onChartDraw(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_target_obj(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    if (!layer)
        return;
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    lv_draw_rect_dsc_t rd;
    lv_draw_rect_dsc_init(&rd);
    rd.bg_color = lv_color_hex(cPanel());
    rd.bg_opa = LV_OPA_COVER;
    rd.radius = 4;
    lv_draw_rect(layer, &rd, &a);
    if (!appChartN || appChartMax <= appChartMin)
        return;
    int W = (a.x2 - a.x1) - 8, H = (a.y2 - a.y1) - 8;
    int x0 = a.x1 + 4, y0 = a.y1 + 4;
    auto yOf = [&](float v) {
        float t = (v - appChartMin) / (appChartMax - appChartMin);
        if (t < 0)
            t = 0;
        if (t > 1)
            t = 1;
        return y0 + H - (int)(t * H);
    };
    if (appChartFill) {
        lv_draw_line_dsc_t fd;
        lv_draw_line_dsc_init(&fd);
        fd.color = lv_color_hex(cAccent());
        fd.width = 2;
        fd.opa = LV_OPA_30;
        fd.round_start = 0;
        fd.round_end = 0;
        for (int i = 0; i < appChartN; i++) {
            int x = x0 + (appChartN > 1 ? i * W / (appChartN - 1) : 0);
            fd.p1.x = x;
            fd.p1.y = yOf(appChartA[i]);
            fd.p2.x = x;
            fd.p2.y = y0 + H;
            lv_draw_line(layer, &fd);
        }
    }
    lv_draw_line_dsc_t ld;
    lv_draw_line_dsc_init(&ld);
    ld.color = lv_color_hex(cAccent());
    ld.width = 2;
    ld.opa = LV_OPA_COVER;
    for (int i = 1; i < appChartN; i++) {
        ld.p1.x = x0 + (i - 1) * W / (appChartN - 1);
        ld.p1.y = yOf(appChartA[i - 1]);
        ld.p2.x = x0 + i * W / (appChartN - 1);
        ld.p2.y = yOf(appChartA[i]);
        lv_draw_line(layer, &ld);
    }
    if (appChartN2 > 1) {
        lv_draw_line_dsc_t d2;
        lv_draw_line_dsc_init(&d2);
        d2.color = lv_color_hex(cCyan());
        d2.width = 1;
        d2.opa = LV_OPA_COVER;
        if (appChartDash2) {
            d2.dash_width = 4;
            d2.dash_gap = 3;
        }
        for (int i = 1; i < appChartN2; i++) {
            d2.p1.x = x0 + (i - 1) * W / (appChartN2 - 1);
            d2.p1.y = yOf(appChartB[i - 1]);
            d2.p2.x = x0 + i * W / (appChartN2 - 1);
            d2.p2.y = yOf(appChartB[i]);
            lv_draw_line(layer, &d2);
        }
    }
}

void onAppClose(lv_event_t *)
{
    Expansions::stopApp();
    showApps(nullptr);
}

void onAppControl(lv_event_t *e)
{
    Expansions::postControl((int)(uintptr_t)lv_event_get_user_data(e), 0);
}

void onAppListRow(lv_event_t *e)
{
    if (appListCb >= 0)
        Expansions::postControl(appListCb, (int)(uintptr_t)lv_event_get_user_data(e));
}

void onFieldRow(lv_event_t *e)
{
    appFieldCb = (int)(uintptr_t)lv_event_get_user_data(e);
    if (taAppField)
        lv_textarea_set_text(taAppField, appFieldVal);
    if (appFieldPanel) {
        lv_obj_remove_flag(appFieldPanel, LV_OBJ_FLAG_HIDDEN);
        if (taAppField)
            lv_group_focus_obj(taAppField);
    }
}

void onFieldDone(lv_event_t *)
{
    if (appFieldCb >= 0 && taAppField)
        Expansions::postField(appFieldCb, lv_textarea_get_text(taAppField));
    appFieldCb = -1;
    if (appFieldPanel)
        lv_obj_add_flag(appFieldPanel, LV_OBJ_FLAG_HIDDEN);
}

void onFieldCancel(lv_event_t *)
{
    appFieldCb = -1;
    if (appFieldPanel)
        lv_obj_add_flag(appFieldPanel, LV_OBJ_FLAG_HIDDEN);
}

// Taps on empty canvas/body area -> the app's ui.on_tap, in logical
// canvas coordinates (object path: content coords; canvas path: the
// 240-tall logical canvas is scaled into the 182-tall viewport).
void onAppBodyTap(lv_event_t *)
{
    lv_point_t p;
    lv_indev_t *indev = lv_indev_active();
    if (!indev)
        return;
    lv_indev_get_point(indev, &p);
    int y = p.y - 30 + (appRunBody ? lv_obj_get_scroll_y(appRunBody) : 0);
    Expansions::postTap(p.x, y);
}

void onAppCanvasTap(lv_event_t *)
{
    lv_point_t p;
    lv_indev_t *indev = lv_indev_active();
    if (!indev)
        return;
    lv_indev_get_point(indev, &p);
    Expansions::postTap(p.x, (p.y - 30) * 240 / 182);
}

void compositeObjects(const Expansions::Frame *f)
{
    if (appRunCanvas)
        lv_obj_add_flag(appRunCanvas, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(appRunBody, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clean(appRunBody);
    lv_obj_scroll_to_y(appRunBody, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(appRunBody, lv_color_hex(appColor(f->hasBg ? f->bg : Expansions::COL_PAL_BG)),
                              LV_PART_MAIN);
    lv_obj_set_style_bg_opa(appRunBody, LV_OPA_COVER, LV_PART_MAIN);
    int flowY = 0, absBot = 0;
    static lv_point_precise_t linePool[8][2];
    int lineIdx = 0;
    appListCb = -1;
    for (int i = 0; i < f->count; i++) {
        const auto &c = f->cmds[i];
        switch (c.type) {
        case Expansions::C_TEXT: {
            int tw = c.x >= 0 && c.x < 312 ? 320 - c.x : 312;
            lv_obj_t *l = mkLabel(appRunBody, c.text, c.x, c.y, tw, appColor(c.color), appFont(c.fontSize));
            lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_CLIP);
            lv_obj_set_style_text_align(l, c.align == 1 ? LV_TEXT_ALIGN_CENTER
                                        : c.align == 2   ? LV_TEXT_ALIGN_RIGHT
                                                         : LV_TEXT_ALIGN_LEFT,
                                        LV_PART_MAIN);
            int h = c.fontSize >= 24 ? 34 : c.fontSize >= 15 ? 22 : 19;
            if (c.y + h > absBot)
                absBot = c.y + h;
            break;
        }
        case Expansions::C_RECT: {
            lv_obj_t *r = lv_obj_create(appRunBody);
            lv_obj_set_pos(r, c.x, c.y);
            lv_obj_set_size(r, c.w, c.h);
            lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_set_style_radius(r, 0, LV_PART_MAIN);
            lv_obj_set_style_pad_all(r, 0, LV_PART_MAIN);
            if (c.hasFill) {
                lv_obj_set_style_bg_color(r, lv_color_hex(appColor(c.fill)), LV_PART_MAIN);
                lv_obj_set_style_bg_opa(r, LV_OPA_COVER, LV_PART_MAIN);
                lv_obj_set_style_border_width(r, 0, LV_PART_MAIN);
            } else {
                lv_obj_set_style_bg_opa(r, LV_OPA_TRANSP, LV_PART_MAIN);
                lv_obj_set_style_border_color(r, lv_color_hex(appColor(c.color)), LV_PART_MAIN);
                lv_obj_set_style_border_width(r, 1, LV_PART_MAIN);
            }
            if (c.y + c.h > absBot)
                absBot = c.y + c.h;
            break;
        }
        case Expansions::C_CIRCLE: {
            int r = c.w > 0 ? c.w : 1;
            lv_obj_t *o = lv_obj_create(appRunBody);
            lv_obj_set_pos(o, c.x - r, c.y - r);
            lv_obj_set_size(o, 2 * r, 2 * r);
            lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, LV_PART_MAIN);
            lv_obj_set_style_pad_all(o, 0, LV_PART_MAIN);
            if (c.hasFill) {
                lv_obj_set_style_bg_color(o, lv_color_hex(appColor(c.fill)), LV_PART_MAIN);
                lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_PART_MAIN);
                lv_obj_set_style_border_width(o, 0, LV_PART_MAIN);
            } else {
                lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, LV_PART_MAIN);
                lv_obj_set_style_border_color(o, lv_color_hex(appColor(c.color)), LV_PART_MAIN);
                lv_obj_set_style_border_width(o, 1, LV_PART_MAIN);
            }
            if (c.y + r > absBot)
                absBot = c.y + r;
            break;
        }
        case Expansions::C_LINE: {
            if (lineIdx < 8) {
                lv_point_precise_t *pts = linePool[lineIdx++];
                pts[0].x = c.x;
                pts[0].y = c.y;
                pts[1].x = c.w;
                pts[1].y = c.h;
                lv_obj_t *ln = lv_line_create(appRunBody);
                lv_obj_set_pos(ln, 0, 0);
                lv_line_set_points(ln, pts, 2);
                lv_obj_set_style_line_color(ln, lv_color_hex(appColor(c.color)), LV_PART_MAIN);
                lv_obj_set_style_line_width(ln, c.fontSize > 0 ? c.fontSize : 1, LV_PART_MAIN);
            }
            int yb = c.y > c.h ? c.y : c.h;
            if (yb > absBot)
                absBot = yb;
            break;
        }
        case Expansions::C_CHART: {
            appChartN = c.chartN;
            appChartN2 = c.chartN2;
            appChartMin = c.chartMin;
            appChartMax = c.chartMax;
            appChartFill = c.chartFill;
            appChartDash2 = c.chartDashed2;
            memcpy(appChartA, f->chartA, sizeof(appChartA));
            memcpy(appChartB, f->chartB, sizeof(appChartB));
            int y = flowY > absBot ? flowY : absBot;
            lv_obj_t *o = lv_obj_create(appRunBody);
            lv_obj_set_pos(o, 10, y + 2);
            lv_obj_set_size(o, 300, 96);
            lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_set_style_pad_all(o, 0, LV_PART_MAIN);
            lv_obj_set_style_border_opa(o, LV_OPA_TRANSP, LV_PART_MAIN);
            lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, LV_PART_MAIN);
            lv_obj_add_event_cb(o, onChartDraw, LV_EVENT_DRAW_MAIN, nullptr);
            flowY = y + 100;
            absBot = flowY;
            break;
        }
        case Expansions::C_LIST: {
            appListCb = c.cb;
            int y = flowY > absBot ? flowY : absBot;
            for (int k = 0; k < c.itemCount; k++) {
                int idx = c.itemOff + k;
                if (idx < 0 || idx >= 48)
                    break;
                lv_obj_t *b = lv_btn_create(appRunBody);
                lv_obj_set_pos(b, 10, y);
                lv_obj_set_size(b, 300, 28);
                lv_obj_set_style_bg_color(b, lv_color_hex(cPanel()), LV_PART_MAIN);
                lv_obj_set_style_radius(b, 6, LV_PART_MAIN);
                lv_obj_t *l = lv_label_create(b);
                lv_label_set_text(l, f->listPool[idx]);
                lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
                lv_obj_set_width(l, 284);
                lv_obj_set_style_text_color(l, lv_color_hex(cText()), LV_PART_MAIN);
                lv_obj_align(l, LV_ALIGN_LEFT_MID, 8, 0);
                lv_obj_add_event_cb(b, onAppListRow, LV_EVENT_CLICKED, (void *)(uintptr_t)(k + 1));
                y += 32;
            }
            flowY = y;
            absBot = flowY;
            break;
        }
        case Expansions::C_BUTTON: {
            int y = flowY > absBot ? flowY : absBot;
            mkButton(appRunBody, c.text, 10, y, 300, 32, onAppControl, (void *)(uintptr_t)c.cb, cPanel(), cText());
            flowY = y + 38;
            absBot = flowY;
            break;
        }
        case Expansions::C_FIELD: {
            int y = flowY > absBot ? flowY : absBot;
            snprintf(appFieldVal, sizeof(appFieldVal), "%s", c.text2);
            char lbl[160];
            snprintf(lbl, sizeof(lbl), "%.60s: %.80s", c.text, c.text2);
            mkButton(appRunBody, lbl, 10, y, 300, 32, onFieldRow, (void *)(uintptr_t)c.cb, cPanel(), cText());
            flowY = y + 38;
            absBot = flowY;
            break;
        }
        }
    }
}

void compositeCanvas(const Expansions::Frame *f)
{
    if (!appRunCanvas)
        return;
    lv_obj_add_flag(appRunBody, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(appRunCanvas, LV_OBJ_FLAG_HIDDEN);
    if (!appCanvasBuf) {
        uint32_t stride = lv_draw_buf_width_to_stride(320, LV_COLOR_FORMAT_NATIVE);
        size_t sz = (size_t)stride * 182;
#if defined(ARCH_ESP32)
        appCanvasBuf = (uint8_t *)heap_caps_malloc(sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!appCanvasBuf)
            appCanvasBuf = (uint8_t *)heap_caps_malloc(sz, MALLOC_CAP_8BIT);
#else
        appCanvasBuf = (uint8_t *)malloc(sz);
#endif
        if (!appCanvasBuf)
            return;
        lv_draw_buf_init(&appCanvasDrawBuf, 320, 182, LV_COLOR_FORMAT_NATIVE, stride, appCanvasBuf, (uint32_t)sz);
    }
    lv_canvas_set_draw_buf(appRunCanvas, &appCanvasDrawBuf);
    auto sy = [](int y) { return y * 182 / 240; };
    lv_layer_t layer;
    lv_canvas_init_layer(appRunCanvas, &layer);
    lv_area_t full = {0, 0, 319, 181};
    lv_draw_rect_dsc_t bg;
    lv_draw_rect_dsc_init(&bg);
    bg.bg_color = lv_color_hex(appColor(f->hasBg ? f->bg : Expansions::COL_PAL_BG));
    bg.bg_opa = LV_OPA_COVER;
    lv_draw_rect(&layer, &bg, &full);
    for (int i = 0; i < f->count; i++) {
        const auto &c = f->cmds[i];
        switch (c.type) {
        case Expansions::C_TEXT: {
            lv_draw_label_dsc_t d;
            lv_draw_label_dsc_init(&d);
            d.font = appFont(c.fontSize);
            d.color = lv_color_hex(appColor(c.color));
            d.text = c.text;
            d.align = c.align == 1 ? LV_TEXT_ALIGN_CENTER : c.align == 2 ? LV_TEXT_ALIGN_RIGHT : LV_TEXT_ALIGN_LEFT;
            lv_area_t a = {c.x, sy(c.y), 319, sy(c.y) + 34};
            lv_draw_label(&layer, &d, &a);
            break;
        }
        case Expansions::C_RECT: {
            lv_draw_rect_dsc_t d;
            lv_draw_rect_dsc_init(&d);
            if (c.hasFill) {
                d.bg_color = lv_color_hex(appColor(c.fill));
                d.bg_opa = LV_OPA_COVER;
            } else {
                d.bg_opa = LV_OPA_TRANSP;
                d.border_color = lv_color_hex(appColor(c.color));
                d.border_width = 1;
                d.border_opa = LV_OPA_COVER;
            }
            lv_area_t a = {c.x, sy(c.y), c.x + c.w - 1, sy(c.y + c.h) - 1};
            lv_draw_rect(&layer, &d, &a);
            break;
        }
        case Expansions::C_CIRCLE: {
            int r = c.w > 0 ? c.w : 1;
            lv_draw_rect_dsc_t d;
            lv_draw_rect_dsc_init(&d);
            d.radius = LV_RADIUS_CIRCLE;
            if (c.hasFill) {
                d.bg_color = lv_color_hex(appColor(c.fill));
                d.bg_opa = LV_OPA_COVER;
            } else {
                d.bg_opa = LV_OPA_TRANSP;
                d.border_color = lv_color_hex(appColor(c.color));
                d.border_width = 1;
                d.border_opa = LV_OPA_COVER;
            }
            lv_area_t a = {c.x - r, sy(c.y - r), c.x + r - 1, sy(c.y + r) - 1};
            lv_draw_rect(&layer, &d, &a);
            break;
        }
        case Expansions::C_LINE: {
            lv_draw_line_dsc_t d;
            lv_draw_line_dsc_init(&d);
            d.color = lv_color_hex(appColor(c.color));
            d.width = c.fontSize > 0 ? c.fontSize : 1;
            d.opa = LV_OPA_COVER;
            d.p1.x = c.x;
            d.p1.y = sy(c.y);
            d.p2.x = c.w;
            d.p2.y = sy(c.h);
            lv_draw_line(&layer, &d);
            break;
        }
        default:
            break;
        }
    }
    lv_canvas_finish_layer(appRunCanvas, &layer);
    lv_obj_invalidate(appRunCanvas);
}

void compositeAppRun()
{
    if (!sAppRun || !appRunBody)
        return;
    if (!Expansions::appRunning()) {
        if (appRunGen != 0xFFFFFFFFu) {
            appRunGen = 0xFFFFFFFFu;
            if (appRunCanvas)
                lv_obj_add_flag(appRunCanvas, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(appRunBody, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_bg_opa(appRunBody, LV_OPA_TRANSP, LV_PART_MAIN);
            lv_obj_clean(appRunBody);
            const char *err = Expansions::lastError();
            mkLabel(appRunBody, err && *err ? err : "App closed.", 10, 10, 300, cDim());
            lv_label_set_text(appRunTitle, "EXPANSIONS");
            lv_label_set_text(appRunStatus, "");
        }
        return;
    }
    const Expansions::Frame *f = Expansions::acquireFrame();
    if (!f)
        return;
    if (f->gen == appRunGen) {
        Expansions::releaseFrame();
        return;
    }
    appRunGen = f->gen;
    lv_label_set_text(appRunTitle, f->title[0] ? f->title : Expansions::runningAppName());
    lv_label_set_text(appRunStatus, f->toast[0] ? f->toast : f->status);
    lv_obj_set_style_text_color(appRunStatus, lv_color_hex(f->toast[0] ? cAccent() : cDim()), LV_PART_MAIN);
    bool flow = false;
    for (int i = 0; i < f->count; i++) {
        auto t = f->cmds[i].type;
        if (t == Expansions::C_CHART || t == Expansions::C_LIST || t == Expansions::C_BUTTON ||
            t == Expansions::C_FIELD)
            flow = true;
    }
    if (flow)
        compositeObjects(f);
    else
        compositeCanvas(f);
    Expansions::releaseFrame();
}

void buildAppRun()
{
    sAppRun = lv_obj_create(NULL);
    styleScreen(sAppRun);
    appRunTitle = mkLabel(sAppRun, "EXPANSIONS", 10, 5, 206, cAccent(), &lv_font_montserrat_16);
    lv_label_set_long_mode(appRunTitle, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_t *bClose = mkButton(sAppRun, "Close", 224, 2, 86, 26, onAppClose, nullptr, cPanel(), cText());
    appRunBody = lv_obj_create(sAppRun);
    lv_obj_set_pos(appRunBody, 0, 30);
    lv_obj_set_size(appRunBody, 320, 182);
    lv_obj_set_style_bg_opa(appRunBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_opa(appRunBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(appRunBody, 0, LV_PART_MAIN);
    lv_obj_add_event_cb(appRunBody, onAppBodyTap, LV_EVENT_CLICKED, nullptr);
    mkLabel(appRunBody, "Starting…", 10, 10, 300, cDim());
    appRunCanvas = lv_canvas_create(sAppRun);
    lv_obj_set_pos(appRunCanvas, 0, 30);
    lv_obj_set_size(appRunCanvas, 320, 182);
    lv_obj_add_flag(appRunCanvas, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(appRunCanvas, onAppCanvasTap, LV_EVENT_CLICKED, nullptr);
    // field editor overlay (static objects; the panel shows on demand)
    appFieldPanel = lv_obj_create(sAppRun);
    lv_obj_set_pos(appFieldPanel, 0, 146);
    lv_obj_set_size(appFieldPanel, 320, 66);
    lv_obj_set_style_bg_color(appFieldPanel, lv_color_hex(cPanel()), LV_PART_MAIN);
    lv_obj_set_style_border_opa(appFieldPanel, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(appFieldPanel, 0, LV_PART_MAIN);
    lv_obj_remove_flag(appFieldPanel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(appFieldPanel, LV_OBJ_FLAG_HIDDEN);
    taAppField = lv_textarea_create(appFieldPanel);
    kbAttach(taAppField);
    lv_obj_set_pos(taAppField, 10, 14);
    lv_obj_set_size(taAppField, 176, 36);
    lv_textarea_set_one_line(taAppField, true);
    lv_textarea_set_max_length(taAppField, 90);
    lv_obj_t *bDone = mkButton(appFieldPanel, "Done", 194, 14, 56, 36, onFieldDone, nullptr, cAccent(), 0xff000000);
    lv_obj_t *bCancel = mkButton(appFieldPanel, "Cancel", 256, 14, 54, 36, onFieldCancel, nullptr, cBg(), cText());
    lv_obj_set_style_text_font(lv_obj_get_child(bCancel, 0), &lv_font_montserrat_14, LV_PART_MAIN);
    appRunStatus = mkLabel(sAppRun, "", 10, 217, 300, cDim());
    lv_label_set_long_mode(appRunStatus, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_t *navObjs[] = {bClose, taAppField, bDone, bCancel};
    navRegister(sAppRun, navObjs, 4, bClose);
}

void showAppRun()
{
    Expansions::init();
    if (!sAppRun)
        buildAppRun();
    lv_obj_set_style_bg_color(sAppRun, lv_color_hex(cBg()), LV_PART_MAIN);
    appRunGen = 0; // force a composite on the next tick
    if (appFieldPanel)
        lv_obj_add_flag(appFieldPanel, LV_OBJ_FLAG_HIDDEN);
    lv_screen_load_anim(sAppRun, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ---------- RF mini-view (signal slot tap when no app claims it) ----------
uint32_t appInfoSigSeen = 0;

void refreshAppInfo()
{
    if (!appInfoBody)
        return;
    uint32_t s = Expansions::rxPackets() * 131u + Expansions::txPackets() * 17u +
                 (Expansions::hasSnr() ? (uint32_t)((int)(Expansions::lastSnr() * 10) + 1000) : 0);
    if (s == appInfoSigSeen)
        return;
    appInfoSigSeen = s;
    lv_obj_clean(appInfoBody);
    char buf[300];
    int o = 0;
    if (Expansions::hasSnr())
        o += snprintf(buf + o, sizeof(buf) - (size_t)o, "Last heard: SNR %.1f dB\n", Expansions::lastSnr());
    else
        o += snprintf(buf + o, sizeof(buf) - (size_t)o, "No packets heard yet.\n");
    if (Expansions::hasNoise())
        o += snprintf(buf + o, sizeof(buf) - (size_t)o, "Noise floor: %.0f dBm\n", Expansions::noiseFloorDb());
    o += snprintf(buf + o, sizeof(buf) - (size_t)o, "RX %lu packets   TX %lu\nTX airtime: %lu ms\n",
                  (unsigned long)Expansions::rxPackets(), (unsigned long)Expansions::txPackets(),
                  (unsigned long)Expansions::txAirtimeMs());
    const char *w = Expansions::signalWidgetApp();
    if (w)
        o += snprintf(buf + o, sizeof(buf) - (size_t)o, "\nThe app '%s' holds this slot.\nTap Signal on Home to open it.", w);
    else
        o += snprintf(buf + o, sizeof(buf) - (size_t)o,
                      "\nRF Monitor adds a live chart, noise\nfloor and packet history.\nGet it in Setup, under Expansions.");
    mkLabel(appInfoBody, buf, 10, 6, 300, cText());
}

void buildAppInfo()
{
    sAppInfo = lv_obj_create(NULL);
    styleScreen(sAppInfo);
    mkLabel(sAppInfo, "SIGNAL", 10, 8, 200, cAccent(), &lv_font_montserrat_16);
    appInfoBody = lv_obj_create(sAppInfo);
    lv_obj_set_pos(appInfoBody, 0, 40);
    lv_obj_set_size(appInfoBody, 320, 160);
    lv_obj_set_style_bg_opa(appInfoBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_opa(appInfoBody, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(appInfoBody, 0, LV_PART_MAIN);
    lv_obj_t *navBack = mkButton(sAppInfo, "Back", 10, 204, 90, 30, goBack, nullptr, cPanel(), cText());
    lv_obj_t *navObjs[] = {navBack};
    navRegister(sAppInfo, navObjs, 1, navBack);
}

void showAppInfo(lv_event_t *)
{
    Expansions::init();
    if (!sAppInfo)
        buildAppInfo();
    lv_obj_set_style_bg_color(sAppInfo, lv_color_hex(cBg()), LV_PART_MAIN);
    appInfoSigSeen = 0xFFFFFFFFu;
    refreshAppInfo();
    lv_screen_load_anim(sAppInfo, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

// ---------- home widget deck handlers ----------
void onDeckSignal(lv_event_t *)
{
    if (!Expansions::signalWidgetOn())
        return;
    const char *id = Expansions::signalWidgetApp();
    if (id) {
        char b[33];
        snprintf(b, sizeof(b), "%s", id);
        Expansions::launchApp(b);
        showAppRun();
    } else {
        showAppInfo(nullptr);
    }
}

void onDeckMesh(lv_event_t *) { showNodes(); }
void onDeckSun(lv_event_t *) { showAlmanac(nullptr); }

// ---------- home ----------
// Home notice tap (0.9.23 item 18): deep-link into the
// conversation paintHomeNotice() named.
void onHomeNoticeTap(lv_event_t *)
{
    if (!homeNoticeValid)
        return;
    if (homeNoticeIsDm)
        showDm(homeNoticePeer);
    else {
        setChatChannel(homeNoticeCh);
        showChat();
    }
}

// Home room picklist (0.9.23 item 19): tap cycles joined rooms.
void onHomeRoomTap(lv_event_t *)
{
    for (int k = 1; k <= 8; k++) {
        int idx = (homePickCh + k) % 8; // homePickCh=-1 starts at 0
        if (idx > 0) {
            const auto &ch = channels.getByIndex((ChannelIndex)idx);
            if (ch.role == meshtastic_Channel_Role_DISABLED)
                continue;
        }
        homePickCh = idx;
        break;
    }
    refreshHome();
}

void onHomeRoomGo(lv_event_t *)
{
    auto *m = mod();
    uint8_t t = homePickCh >= 0 ? (uint8_t)homePickCh : (m ? m->convoyChannel() : 0);
    setChatChannel(t);
    showChat();
}

// Stack the Home blocks inside homeScroll in the dashboard order,
// hiding the switched-off ones (0.9.24). Live-applied by the SETUP >
// Dashboard handlers, so no Home rebuild is ever needed.
void layoutHomeBlocks()
{
    if (!homeScroll)
        return;
    dashLoad();
    lv_obj_t *objs[DASH_N] = {homeRoomPanel, homeNotice, homeTiles1, homeTiles2, homeDeckPanel};
    static const int xs[DASH_N] = {10, 10, 0, 0, 10};
    static const int hs[DASH_N] = {26, 16, 40, 40, 44};
    int y = 0;
    for (int i = 0; i < DASH_N; i++) {
        uint8_t id = dashOrder[i];
        lv_obj_t *o = objs[id];
        if (!o)
            continue;
        if (dashOffMask & (1 << id)) {
            lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_pos(o, xs[id], y);
        y += hs[id] + 2;
    }
}

void buildHome()
{
    sHome = lv_obj_create(NULL);
    styleScreen(sHome);

    // Layout (0.9.24): the status line stays fixed as chrome; every
    // block below it lives in the scrollable dashboard container
    // (homeScroll, y=22 h=182) and is stacked by layoutHomeBlocks()
    // in the SETUP > Dashboard order — room 26, notice 16, tile rows
    // 40 + 40, status deck 44, 2 px gaps = 174 of 182 by default, so
    // an untouched install renders the pre-0.9.24 Home exactly.
    // The standalone title and the big SOS band are gone: SOS is the
    // center tab, arming lives on the SOS screen.
    statusLabel = mkLabel(sHome, "", 10, 4, 300, cDim());
    homeScroll = lv_obj_create(sHome);
    lv_obj_set_pos(homeScroll, 0, 22);
    lv_obj_set_size(homeScroll, 320, 182);
    lv_obj_set_style_bg_opa(homeScroll, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_opa(homeScroll, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(homeScroll, 0, LV_PART_MAIN);
    lv_obj_set_scroll_dir(homeScroll, LV_DIR_VER);
    // room panel
    homeRoomPanel = lv_obj_create(homeScroll);
    lv_obj_t *roomPanel = homeRoomPanel;
    lv_obj_set_pos(roomPanel, 10, 0);
    lv_obj_set_size(roomPanel, 300, 26);
    lv_obj_set_style_bg_color(roomPanel, lv_color_hex(cPanel()), LV_PART_MAIN);
    lv_obj_set_style_border_opa(roomPanel, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_radius(roomPanel, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_all(roomPanel, 0, LV_PART_MAIN);
    lv_obj_remove_flag(roomPanel, LV_OBJ_FLAG_SCROLLABLE);
    // 0.9.23 item 19: the panel is a picklist — tap cycles the
    // joined rooms; Go (right) jumps straight into the shown one.
    lv_obj_add_flag(roomPanel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(roomPanel, onHomeRoomTap, LV_EVENT_CLICKED, nullptr);
    convoyLabel = lv_label_create(roomPanel);
    lv_obj_align(convoyLabel, LV_ALIGN_LEFT_MID, 8, 0);
    lv_obj_set_width(convoyLabel, 224);
    lv_obj_t *bGo = mkButton(roomPanel, "Go", 238, 3, 56, 20, onHomeRoomGo, nullptr, cAccent(), 0xff000000);
    lv_obj_set_style_text_font(lv_obj_get_child(bGo, 0), &lv_font_montserrat_12, LV_PART_MAIN);
    lv_label_set_long_mode(convoyLabel, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_color(convoyLabel, lv_color_hex(cText()), LV_PART_MAIN);
    lv_obj_set_style_text_font(convoyLabel, &lv_font_montserrat_16, LV_PART_MAIN);
    // 0.9.25: pin the label to ONE line. DOTS ellipsis only engages
    // when the label's height constrains the text; at content height
    // the label wrapped the room line ("NAME [CATEGORY] - CH n") to
    // two lines and the fixed 26 px panel clipped the second line
    // mid-glyph (field photo, 0.9.24). Fixed height + DOTS = the line
    // renders complete or ellipsizes cleanly, never clips.
    lv_obj_set_height(convoyLabel, lv_font_get_line_height(&lv_font_montserrat_16));

    // Unread notice (0.9.19): most recent unread conversation + count,
    // painted by paintHomeNotice(); empty when nothing is unread.
    homeNotice = mkLabel(homeScroll, "", 10, 0, 300, cAccent(), &lv_font_montserrat_12);
    lv_label_set_long_mode(homeNotice, LV_LABEL_LONG_MODE_DOTS);
    // 0.9.25 (Fix-1 sweep): same wrap-and-overflow class as the room
    // line — the notice carries a node/channel name in a 16 px slot;
    // pin it to one line so DOTS engages instead of wrapping over the
    // block below.
    lv_obj_set_height(homeNotice, lv_font_get_line_height(&lv_font_montserrat_12));
    // 0.9.23 item 18: tapping the notice opens its conversation.
    lv_obj_add_flag(homeNotice, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(homeNotice, onHomeNoticeTap, LV_EVENT_CLICKED, nullptr);

    // tiles row 1: Check-in / Footprints / Polls / Map
    // Tile labels run at montserrat_14: at mkButton's 16 the widest word
    // ("Check-in", 72.7 px measured) is wider than its 72 px tile and the
    // centered label spilled over both edges. At 14 it needs 63.7 px, and
    // the two-line labels fit the 68 px label width with both lines
    // inside the 40 px tile (2 x ~16 px line height).
    // 0.9.6: the fourth tile is Map (the plot screen had no entry point);
    // Sky stays one tap away via the SUN & POS deck column + chat rows.
    homeTiles1 = lv_obj_create(homeScroll);
    lv_obj_set_pos(homeTiles1, 0, 0);
    lv_obj_set_size(homeTiles1, 320, 40);
    lv_obj_set_style_bg_opa(homeTiles1, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_opa(homeTiles1, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(homeTiles1, 0, LV_PART_MAIN);
    lv_obj_remove_flag(homeTiles1, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *navCheckin = mkButton(homeTiles1, "Check-in", 10, 0, 72, 40, onCheckin, nullptr, cPanel(), cText());
    lv_obj_t *cb = mkButton(homeTiles1, "", 84, 0, 72, 40, onCrumb, nullptr, cPanel(), cText());
    crumbBtnLabel = lv_obj_get_child(cb, 0);
    lv_label_set_long_mode(crumbBtnLabel, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(crumbBtnLabel, 68);
    lv_obj_set_style_text_align(crumbBtnLabel, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    // 0.9.28: the tile's word is "Footprints" now (rename from
    // Crumbs) — at montserrat_14 it measures ~78 px and would wrap
    // mid-word inside the 68 px label; this one label runs at 12
    // with tightened letter space (~58 px) so both lines stay whole.
    lv_obj_set_style_text_font(crumbBtnLabel, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_set_style_text_letter_space(crumbBtnLabel, -1, LV_PART_MAIN);
    lv_obj_set_style_text_line_space(crumbBtnLabel, -2, LV_PART_MAIN);
    lv_obj_center(crumbBtnLabel);
    lv_obj_t *navPolls = mkButton(homeTiles1, "Polls", 158, 0, 72, 40, showPolls, nullptr, cPanel(), cText());
    lv_obj_t *navMap = mkButton(homeTiles1, "Map", 232, 0, 78, 40, showMap, nullptr, cPanel(), cText());

    // tiles row 2: Guide / New Room / Check-in cycle / Night
    homeTiles2 = lv_obj_create(homeScroll);
    lv_obj_set_pos(homeTiles2, 0, 0);
    lv_obj_set_size(homeTiles2, 320, 40);
    lv_obj_set_style_bg_opa(homeTiles2, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_opa(homeTiles2, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(homeTiles2, 0, LV_PART_MAIN);
    lv_obj_remove_flag(homeTiles2, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *navGuide = mkButton(homeTiles2, "Guide", 10, 0, 72, 40, showGuide, nullptr, cPanel(), cText());
    // "New Room" on two lines at the SAME font size (owner's fix, 0.9.11):
    // one line overflows the 72px tile and the label clipped. Same wrap
    // treatment as the Footprints / Check-in cycle tiles beside it.
    lv_obj_t *navRoom = mkButton(homeTiles2, "New\nRoom", 84, 0, 72, 40, showRoomNew, nullptr, cPanel(), cText());
    lv_obj_t *roomBtnLabel = lv_obj_get_child(navRoom, 0);
    lv_label_set_long_mode(roomBtnLabel, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(roomBtnLabel, 68);
    lv_obj_set_style_text_align(roomBtnLabel, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_set_style_text_line_space(roomBtnLabel, -2, LV_PART_MAIN);
    lv_obj_center(roomBtnLabel);
    lv_obj_t *ck = mkButton(homeTiles2, "", 158, 0, 72, 40, onCkinCycle, nullptr, cPanel(), cText());
    ckinLabel = lv_obj_get_child(ck, 0);
    lv_label_set_long_mode(ckinLabel, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(ckinLabel, 68);
    lv_obj_set_style_text_align(ckinLabel, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_set_style_text_font(ckinLabel, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_set_style_text_line_space(ckinLabel, -2, LV_PART_MAIN);
    lv_obj_center(ckinLabel);
    lv_obj_t *navNight = mkButton(homeTiles2, "Night", 232, 0, 78, 40, toggleNight, nullptr, cPanel(), cText());
    for (lv_obj_t *t : {navCheckin, navPolls, navMap, navGuide, navRoom, navNight})
        lv_obj_set_style_text_font(lv_obj_get_child(t, 0), &lv_font_montserrat_14, LV_PART_MAIN);

    // Widget deck (0.9.4): three glance columns in the strip's slot —
    // Signal / Mesh status / Sun & position (the spec's built-in slot
    // defaults). The last-message content still lives in ROOMS/CHAT.
    // Columns are plain buttons: touch + trackball reach them, and the
    // Signal column opens RF Monitor when an app claims the slot.
    homeDeckPanel = lv_obj_create(homeScroll);
    lv_obj_t *deck = homeDeckPanel;
    lv_obj_set_pos(deck, 10, 0);
    lv_obj_set_size(deck, 300, 44);
    lv_obj_set_style_bg_color(deck, lv_color_hex(cPanel()), LV_PART_MAIN);
    lv_obj_set_style_border_opa(deck, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_radius(deck, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_all(deck, 0, LV_PART_MAIN);
    lv_obj_remove_flag(deck, LV_OBJ_FLAG_SCROLLABLE);
    auto deckCol = [&](int cx, const char *title, lv_event_cb_t cb2, lv_obj_t **valOut, lv_obj_t **val2Out) {
        lv_obj_t *b = lv_btn_create(deck);
        lv_obj_set_pos(b, cx, 0);
        lv_obj_set_size(b, 98, 44);
        lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_border_opa(b, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_shadow_width(b, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_all(b, 0, LV_PART_MAIN);
        mkLabel(b, title, 6, 2, 88, cCyan());
        lv_obj_t *v = mkLabel(b, "", 6, 17, 88, cText(), &lv_font_montserrat_12);
        lv_label_set_long_mode(v, LV_LABEL_LONG_MODE_DOTS);
        // 0.9.25 (Fix-1 sweep): pin the value lines to one line each —
        // at content height a long value (RX/TX counters after long
        // uptime, a wide coordinate pair) wrapped and the 44 px deck
        // panel clipped the second line mid-glyph, same class as the
        // Home room line. DOTS needs the height constraint to engage.
        lv_obj_set_height(v, lv_font_get_line_height(&lv_font_montserrat_12));
        *valOut = v;
        if (val2Out) {
            lv_obj_t *v2 = mkLabel(b, "", 6, 30, 88, cDim(), &lv_font_montserrat_12);
            lv_label_set_long_mode(v2, LV_LABEL_LONG_MODE_DOTS);
            lv_obj_set_height(v2, lv_font_get_line_height(&lv_font_montserrat_12));
            *val2Out = v2;
        }
        if (cb2)
            lv_obj_add_event_cb(b, cb2, LV_EVENT_CLICKED, nullptr);
        return b;
    };
    lv_obj_t *colSig = deckCol(0, "SIGNAL", onDeckSignal, &deckSigVal, nullptr);
    lv_obj_t *colMesh = deckCol(101, "MESH", onDeckMesh, &deckMeshVal, &deckMeshVal2);
    lv_obj_t *colSun = deckCol(202, "SUN & POS", onDeckSun, &deckSunVal, &deckSunVal2);
    deckSigSpark = lv_line_create(colSig);
    lv_obj_set_pos(deckSigSpark, 6, 33);
    lv_obj_set_size(deckSigSpark, 86, 9);
    lv_obj_set_style_line_color(deckSigSpark, lv_color_hex(cAccent()), LV_PART_MAIN);
    lv_obj_set_style_line_width(deckSigSpark, 1, LV_PART_MAIN);
    {
        static lv_point_precise_t flat[2] = {{0, 8}, {86, 8}};
        lv_line_set_points(deckSigSpark, flat, 2);
    }

    // tab bar
    lv_obj_t *tabs[TAB_COUNT];
    buildTabBar(sHome, TAB_HOME, tabs);
    lv_obj_t *navObjs[] = {navCheckin, cb,       navPolls, navMap,  navGuide, navRoom, ck,      navNight,
                           colSig,      colMesh, colSun,   tabs[0], tabs[1],  tabs[2], tabs[3], tabs[4],
                           tabs[5],     tabs[6]};
    navRegister(sHome, navObjs, 18, navCheckin);
    dashLoad();
    layoutHomeBlocks();
    paintHomeNotice(); // the notice reflects any unread already held
}

void refreshHome()
{
    if (!sHome || !OverlandModule::instance)
        return;
    auto *m = OverlandModule::instance;
    // convoy line: room name + category badge + channel (badge = category
    // stored for that channel slot; slots without one read as CONVOY)
    const char *cn = m->convoyName();
    char line[80];
    if (homePickCh >= 0) {
        // Item 19 picklist: a picked room replaces the convoy line
        // until Go (or a tab change) — the pick is what Go opens.
        char nm[24];
        channelName((uint8_t)homePickCh, nm, sizeof(nm));
        snprintf(line, sizeof(line), "%.20s [%s] - CH %d", nm, m->roomCategory((uint8_t)homePickCh),
                 homePickCh);
    } else if (cn)
        snprintf(line, sizeof(line), "%.20s [%s] - CH %u", cn, m->roomCategory(m->convoyChannel()),
                 m->convoyChannel());
    else
        snprintf(line, sizeof(line), "PUBLIC MESH");
    lv_label_set_text(convoyLabel, line);
    // status: nodes / gps / region / battery
    uint32_t nodes = nodeDB ? nodeDB->getNumMeshNodes() : 0;
    bool gps = (localPosition.latitude_i != 0 || localPosition.longitude_i != 0);
    int batt = -1;
    if (powerStatus && powerStatus->getHasBattery())
        batt = clampBatt(powerStatus->getBatteryChargePercent());
    const char *rn = config.lora.region == meshtastic_Config_LoRaConfig_RegionCode_UNSET ? "NO REGION"
                     : config.lora.region == meshtastic_Config_LoRaConfig_RegionCode_US  ? "US"
                                                                                         : "REGION SET";
    if (batt >= 0)
        snprintf(line, sizeof(line), "%lu node%s  |  %s  |  %s  |  Batt %d%%", (unsigned long)nodes,
                 nodes == 1 ? "" : "s", gps ? "GPS fix" : "No GPS", rn, batt);
    else
        snprintf(line, sizeof(line), "%lu node%s  |  %s  |  %s", (unsigned long)nodes,
                 nodes == 1 ? "" : "s", gps ? "GPS fix" : "No GPS", rn);
    lv_label_set_text(statusLabel, line);
    // widget deck: Signal (built-in readout, or the claiming app's slot) /
    // Mesh status / Sun & position.
    if (deckSigVal) {
        if (!Expansions::signalWidgetOn()) {
            lv_label_set_text(deckSigVal, "Off");
        } else if (Expansions::hasSnr()) {
            snprintf(line, sizeof(line), "SNR %.1f dB", Expansions::lastSnr());
            lv_label_set_text(deckSigVal, line);
        } else {
            lv_label_set_text(deckSigVal, "SNR —");
        }
        if (deckSigSpark && Expansions::signalWidgetOn()) {
            float sv[24];
            int n = Expansions::snrSeries(sv, 24);
            if (n >= 2) {
                float mn = sv[0], mx = sv[0];
                for (int i = 1; i < n; i++) {
                    if (sv[i] < mn)
                        mn = sv[i];
                    if (sv[i] > mx)
                        mx = sv[i];
                }
                float span = mx - mn > 0.5f ? mx - mn : 1.0f;
                for (int i = 0; i < n; i++) {
                    deckSparkPts[i].x = i * 86 / (n - 1);
                    deckSparkPts[i].y = 8 - (int)((sv[i] - mn) / span * 8);
                }
                lv_line_set_points(deckSigSpark, deckSparkPts, (uint16_t)n);
            }
        }
        snprintf(line, sizeof(line), "%lu node%s", (unsigned long)nodes, nodes == 1 ? "" : "s");
        lv_label_set_text(deckMeshVal, line);
        snprintf(line, sizeof(line), "RX %lu TX %lu", (unsigned long)Expansions::rxPackets(),
                 (unsigned long)Expansions::txPackets());
        lv_label_set_text(deckMeshVal2, line);
        uint32_t epoch = getTime();
        if (gps && epoch >= 946684800) {
            double lat = localPosition.latitude_i / 1e7, lon = localPosition.longitude_i / 1e7;
            int yy, mo, dd;
            OutpostAlmanac::ymdFromEpoch(epoch, yy, mo, dd);
            auto st = OutpostAlmanac::sunRiseSet(lat, lon, yy, mo, dd);
            if (st.valid) {
                char rb[8], sb[8];
                OutpostAlmanac::fmtTime(rb, sizeof(rb), st.riseMin);
                OutpostAlmanac::fmtTime(sb, sizeof(sb), st.setMin);
                snprintf(line, sizeof(line), "%s - %s UTC", rb, sb);
            } else {
                snprintf(line, sizeof(line), "polar day/night");
            }
            lv_label_set_text(deckSunVal, line);
            snprintf(line, sizeof(line), "%.2f, %.2f", lat, lon);
            lv_label_set_text(deckSunVal2, line);
        } else {
            lv_label_set_text(deckSunVal, "No GPS fix");
            lv_label_set_text(deckSunVal2, "");
        }
    }
    // Footprints (two-line tile: name + state; green while dropping)
    lv_label_set_text(crumbBtnLabel, m->isCrumbEnabled() ? "Footprints\nON" : "Footprints\nOFF");
    lv_obj_set_style_text_color(crumbBtnLabel, lv_color_hex(m->isCrumbEnabled() ? cGreen() : cText()),
                                LV_PART_MAIN);
    // check-in scheduler ("Check-in" everywhere — "Auto-OK" retired)
    uint8_t ci = m->getCheckinInterval();
    if (ci == 0)
        lv_label_set_text(ckinLabel, "Check-in\nOff");
    else {
        snprintf(line, sizeof(line), "Check-in\n%u min", ci);
        lv_label_set_text(ckinLabel, line);
    }
    // palette (in case night mode toggled elsewhere)
    lv_obj_set_style_bg_color(sHome, lv_color_hex(cBg()), LV_PART_MAIN);
}

} // namespace

// Alert tone player (0.9.24): the tone strings are the stock device-ui
// built-ins for ids 1-5 (Ringtones.cpp), mapped onto Outpost's 0-4
// cycle. Playback is the exact route ExternalNotificationModule uses
// for I2S-as-buzzer targets: audioThread->beginRttl. Targets with no
// I2S audio route (the Indicator base defines neither HAS_I2S nor a
// buzzer pin) compile this to a no-op — settings exist, silence stays.
void playAlertTone(uint8_t id)
{
#if defined(HAS_I2S)
    static const char *const kTones[5] = {
        "24:d=32,o=5,b=565:f6,p,f6,4p,p,f6,p,f6,2p,p,b6,p,b6,p,b6,p,b6,p,b,p,b,p,b,p,b,p,b,p,b,p,b,p,b,1p.,2p.,p,",
        "Note:d=16,o=5,b=120:g6,32p,g5",
        "Beat:d=16,o=4,b=120:c,g,c,g",
        "Bulp:d=16,o=4,b=225:c,e,g,c5",
        "Tock:d=16,o=4,b=140:c,p,c,p",
    };
    if (id > 4)
        id = 0;
    if (audioThread && !audioThread->isPlaying())
        audioThread->beginRttl(kTones[id], strlen(kTones[id]));
#else
    (void)id;
#endif
}

// Fresh-install Alerts default (0.9.24): the rows were inert before
// this build, so no stored OFF can mean anything yet — default ON
// once, marked in NVS; any later toggle is left alone forever.
void alertDefaultOnce()
{
    static bool done = false;
    if (done)
        return;
    done = true;
#if defined(ARCH_ESP32)
    OutpostPrefs p;
    bool seen = false;
    if (p.begin("outpost", true)) {
        seen = p.getBool("alrtinit", false);
        p.end();
    }
    if (seen)
        return;
    if (!uiconfig.alert_enabled) {
        uiconfig.alert_enabled = true;
        uiCfgUiConfig();
    }
    if (p.begin("outpost", false)) {
        p.putBool("alrtinit", true);
        p.end();
    }
#endif
}

lv_obj_t *homeScreen()
{
    loadNight();
    alertDefaultOnce();
    Expansions::init(); // widget toggle + registry for the Home deck
    if (!sHome)
        buildHome();
    refreshHome();
    return sHome;
}

bool ready()
{
    return sHome != nullptr;
}

bool isOwnScreen(lv_obj_t *scr)
{
    if (!scr)
        return false;
    lv_obj_t *all[] = {sHome,     sPolls,    sPollNew,  sAlmanac, sGuide,     sGuideText,
                       sRoomNew,  sRoomInvite, sTouchTest, sNodes,  sNodeDetail, sFriendsView,
                       sRooms,    sChat,     sSos,      sProfile, sSetup,     sApps,
                       sAppRun,   sAppInfo,  sProfText, sProfPick, sMap,       sBandScan,
                       sBtNotice, sWifi,     sFixedPos, sResetScr, sChanList,  sChanEdit,
                       sQr,       sDm,       sTools,    sAdvList, sAdvEdit,   sAdvField,
                       sPin,      sLock,     sTouchCal, sDash,     sCatConn,   sCatIdent,
                       sCatDevice, sCatPos,  sCatDisp,  sCatPower, sCatNode,   sCatAdv,
                       sCatAbout, sChatList, sAppsHub, sBtPin};
    // 0.9.25: sChatList, sAppsHub (both 0.9.23) and sBtPin (0.9.23) were
    // missing here — the takeover poll (tftSetup's outpostHomePoll)
    // treats an unlisted active screen as a stock screen and reloads
    // the last Outpost screen over it within one poll cycle, so the
    // CHAT and APPS tabs (and the BT pairing-PIN screen) loaded and
    // were instantly replaced: the taps appeared to do nothing. Every
    // screen that lv_screen_load_anim can land on MUST be in this list.
    for (lv_obj_t *s : all)
        if (s && s == scr)
            return true;
    return false;
}

void tick()
{
    // GSOD diagnostic (0.9.28, ESP32): tick() runs on the TFT task.
    // Subscribe that task to the task watchdog (stock subscribes the
    // main task at 90 s; the TFT task was the unsubscribed one) and
    // stamp the shared TFT heartbeat the module thread logs against.
    // DIAGNOSTIC ONLY — no behavior change.
#if defined(ARCH_ESP32)
    {
        static uint8_t wdtState = 0; // 0 untried, 1 subscribed, 2 unavailable
        if (wdtState == 0) {
            wdtState = (esp_task_wdt_add(NULL) == ESP_OK) ? 1 : 2;
            if (wdtState == 1)
                LOG_INFO("DIAG928 tft task subscribed to task watchdog\n");
        } else if (wdtState == 1) {
            esp_task_wdt_reset();
        }
        uint32_t nowMs = millis();
        gOutpostTftBeatMs = nowMs;
        // DIAG931 (0.9.31): UI cadence stats for the Indicator lag
        // report — ticks per minute and the worst inter-tick gap.
        // tick() is the UI's heartbeat: a healthy UI ticks every few
        // ms, so a low count or a large max gap IS the lag, measured
        // on the device instead of guessed at.
        static uint32_t diagLastTick = 0, diagMaxGap = 0, diagTicks = 0;
        if (diagLastTick) {
            uint32_t gap = nowMs - diagLastTick;
            if (gap > diagMaxGap)
                diagMaxGap = gap;
        }
        diagLastTick = nowMs;
        diagTicks++;
        static uint32_t lastTftHbLog = 0;
        if (nowMs - lastTftHbLog >= 60000) {
            lastTftHbLog = nowMs;
            LOG_INFO("DIAG928 HB tft up=%lus mainAge=%lums\n", (unsigned long)(nowMs / 1000),
                     (unsigned long)(nowMs - gOutpostMainBeatMs));
            LOG_INFO("DIAG931 tick n=%lu maxGap=%lums\n", (unsigned long)diagTicks,
                     (unsigned long)diagMaxGap);
            diagTicks = 0;
            diagMaxGap = 0;
        }
    }
#endif
    // One-time 0.9.16 parity init: install the touch-correction wrap
    // (persisted calibration, if any) and honor the boot screen lock.
    static bool parityInit = false;
    if (!parityInit) {
        parityInit = true;
        tcalInstall();
        if (uiconfig.screen_lock && uiconfig.pin_code != 0)
            showLockScr();
    }
    navApply();
    unreadTick(); // 0.9.19: feed the unread store (Home notice + tab badge)
    // 0.9.23 item 11: keep the display driver's blanking timeout in
    // sync with the configured Screen Off value (the driver otherwise
    // sits at its 30 s compile-time default forever under the
    // takeover). Cheap change-check; runs for SETUP cycles and
    // console-driven config writes alike.
    {
        static uint32_t pushedScrSecs = 0xFFFFFFFF;
        uint32_t want = config.display.screen_on_secs;
        if (want != pushedScrSecs) {
            pushedScrSecs = want;
            if (gOutpostSetScreenTimeout)
                gOutpostSetScreenTimeout((uint16_t)want);
        }
    }
    lv_obj_t *act = lv_scr_act();
    if (sHome && act == sHome) {
        refreshHome();
    } else if (sSos && act == sSos) {
        refreshSos(); // label-only updates (state, position) — cheap
    } else if (sChat && act == sChat) {
        uint32_t s = feedSig();
        if (s != lastFeedSig) {
            lastFeedSig = s;
            refreshChat();
        }
    } else if (sRooms && act == sRooms) {
        uint32_t s = feedSig();
        if (s != lastFeedSig) {
            lastFeedSig = s;
            refreshRooms();
        }
    } else if (sChatList && act == sChatList) {
        // 0.9.23 item 3: the unified list follows the feed + DM store.
        auto *m = mod();
        uint32_t s = feedSig() ^ (m ? m->dmChangeCount() * 2654435761u : 0);
        if (s != lastFeedSig) {
            lastFeedSig = s;
            refreshChatList();
        }
    } else if (sNodes && act == sNodes) {
        uint32_t s = nodeSig();
        if (s != lastNodeSig) {
            lastNodeSig = s;
            refreshNodes();
        }
    } else if (sNodeDetail && act == sNodeDetail) {
        // 0.9.21: Node Detail live-refreshes (it never had a tick
        // branch) — nodeSig now covers received-profile arrivals, so
        // an open detail fills its profile box in as a serve lands.
        uint32_t s = nodeSig();
        if (s != lastNodeSig) {
            lastNodeSig = s;
            refreshNodeDetail();
        }
    } else if (sFriendsView && act == sFriendsView) {
        // 0.9.23 item 7: a FRNDLIST answer landing re-renders the view.
        auto *m = mod();
        static uint32_t frndSigSeen = 0;
        uint32_t s = m ? m->frndListChangeCount() : 0;
        if (s != frndSigSeen) {
            frndSigSeen = s;
            refreshFriendsView();
        }
    } else if (sMap && act == sMap) {
        uint32_t s = nodeSig();
        if (s != lastNodeSig) {
            lastNodeSig = s;
            refreshMap();
        }
    } else if (sApps && act == sApps) {
        uint32_t s = appsSig();
        if (s != appsSigSeen) {
            appsSigSeen = s;
            refreshApps();
        }
    } else if (sAppRun && act == sAppRun) {
        compositeAppRun();
    } else if (sAppInfo && act == sAppInfo) {
        refreshAppInfo();
    } else if (sBandScan && act == sBandScan) {
        refreshBandScan(); // signature-gated: redraws only as the sweep advances
    } else if (sDm && act == sDm) {
        auto *m = mod();
        uint32_t s = m ? m->dmChangeCount() : 0;
        if (s != dmSigSeen) {
            dmSigSeen = s;
            refreshDm();
        }
    } else if (sTools && act == sTools) {
        refreshTools(); // signature-gated internally
    }
}

bool nightModeOn()
{
    return night;
}

void setNightMode(bool on)
{
    if (night != on)
        toggleNight(nullptr);
}

// Wake on New Text (0.9.21): the request flag is raised by
// unreadTick() (anonymous namespace above) when a new text lands and
// the SETUP toggle is on. The TFT poll owns the physical wake; these
// are its handles. wakeNavigate runs AFTER the poll has woken the
// display, so the screen it loads is the one that stays up.
bool wakeRequestPending()
{
    return wakePending;
}

void clearWakeRequest()
{
    wakePending = false;
}

void wakeNavigate()
{
    wakePending = false;
    // Screen lock / PIN engaged: the lock screen only — message
    // content never renders past the lock. (The settings lock gates
    // SETUP only, everywhere else in this UI; the wake gate is the
    // screen lock, the same one Lock Now and the boot lock use.)
    if (uiconfig.screen_lock && uiconfig.pin_code != 0 && !sessionUnlocked) {
        showLockScr();
        return;
    }
    if (unreadRecentDm)
        showDm(unreadRecentPeer);
    else {
        setChatChannel(unreadRecentCh);
        showChat();
    }
}

} // namespace OutpostUI

#endif // HAS_OUTPOST_UI
