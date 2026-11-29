#!/usr/bin/env python3
"""
Outpost build script: patches the vendored meshtastic/device-ui library
(FancyUI) with the Outpost amber-on-dark theme, branding, and hooks.

Runs as a PlatformIO pre: script for the env being built (t-deck-tft;
seeed-sensecap-indicator-tft from its reskin milestone on). Idempotent.
The device-ui pin is fixed in platformio.ini, so patched files are deterministic.

Patches (guarded by the OUTPOST_PATCH marker):
 1. source/graphics/TFT/Themes.cpp — dark-column palette -> Outpost amber.
 1b. source/graphics/TFT/Themes.cpp — third (red) theme column for night
     mode; widens themeColor to [][3] so Themes::set(eRed) works.
 2. generated/ui_320x240/styles.c — EEZ base styles -> dark defaults, so
    backgrounds are dark even where the theme system doesn't reach.
 3. include/graphics/view/TFT/TFTView_320x240.h — public outpostBanner() and
    outpostMainScreen().
 3b. source/graphics/TFT/TFTView_320x240.cpp — outpostMainScreen() impl.
 4. source/graphics/TFT/TFTView_320x240.cpp — channel " [P]" badge; boot
    version shows OUTPOST_VERSION.
 5. generated/ui_320x240/screens.c — header rebrand (OUTPOST + logo),
    node-details placeholder cleared, boot screen redesign.
 6. generated/ui_320x240/ui_image_meshtastic_logo_image.c — Outpost header logo.
 7. generated/ui_320x240/ui_image_meshtastic_boot_logo_image.c — Outpost boot logo.
 8. include/lv_conf.h — enable LV_FONT_MONTSERRAT_28 (boot title) and _14 (home UI);
     plus _12 for the 0.9.3 tab bar (patch_lv_conf_12).
 9. include/graphics/driver/LGFXDriver.h — serial-log touch press/release
    edges for touch diagnosis (three-stage raw/mid/del; the last press's
    raw/mid are kept in gOvlTouchLast* globals for the Touch Test
    readout), plus (OUTPOST_PATCH_TOUCHBASE; 0.9.12, refit 0.9.14) the
    GT911 base map: a single LovyanGFX calibrate affine installed in
    init_lgfx — see patch_touch_basemap. The 0.9.14 fit carries cross
    terms (the chip reports in the panel's portrait frame, axes
    swapped) and is fitted from the 2026-10-30 serial survey's true
    chip raws; the 0.9.12 axis-aligned fit was built from the Touch
    Test's on-screen r= stream, which is not chip raw. The
    0.9.6-0.9.11 screen-space correction stack
    (TOUCHCAL v1/v2/v3) is deleted; the patcher strips it wherever a
    previous run left it. All touch patches are T-Deck envs only:
    t-deck-tft installs the base map, t-deck-tft-diag strips to the
    uncorrected baseline, other envs get the strip only (healing the
    pre-0.9.12 leak that applied them unconditionally).
 10. include/graphics/LGFX/LGFX_T_DECK.h — same edge logging in the
     bb_captouch shim (only compiled under CUSTOM_TOUCH_DRIVER).
 11. source/input/EncoderInputDriver.cpp — serial-log every trackball
     action the LVGL encoder indev consumes.
 12. <firmware>/src/input/InputBroker.cpp — serial-log broker input events
     (main-tree choke point; physical sources are gated off in COLOR
     builds, but injected/API events still pass through it).
 13. TFTView_320x240 (.h + .cpp) — takeover hardening (0.9.3): an
     engagement flag (outpostSetEngaged/outpostIsEngaged) + blank-screen
     accessor; while engaged, the wake path (screenSaving/blankScreen
     unblank branches) and notifyResync must NOT load the stock main
     screen — tftSetup's poll re-asserts the Outpost screen instead.
     0.9.21 adds OUTPOST_PATCH_TAKEOVER_WAKE: screenSaving(false)'s
     stock screen_lock branch also yields while engaged (it loaded
     the stock lock screen and left screenLocked set, so no
     programmatic wake could light the panel); the takeover's own
     PIN screen is the lock UI.
 14. BOOT3 (0.9.6) — stacked boot lockup + cold-boot fix, marker
     OUTPOST_PATCH_BOOT3, supersedes patch 5's BOOT2 layout: screens.c
     boot screen becomes emblem (TOP_MID, y 2..162) / "OUTPOST"
     (montserrat_28, 164..194) / "MESHNET" (montserrat_14 tracked,
     196..212, injected label) / version in white at the very bottom
     (BOTTOM_MID -6, 218..234); TFTView init() no longer recenters the
     emblem or hides the version under OUTPOST_VERSION, and
     init_screens() loads the boot screen (never the stock main
     screen) with the takeover engaged from the start.
 16. BOOT4 (0.9.21) — animated boot lockup, marker OUTPOST_PATCH_BOOT4,
     supersedes BOOT3's layout: emblem becomes the BARE amber
     tower-over-mountains mark (new assets: outpost-boot-logo.c base
     layer with NO green tile, outpost-boot-arc-in.c / -out.c signal
     arc layers, all 184x132 RGB565A8, installed via the version-keyed
     patch_image_v) at TOP_MID y 8..140 inside a transparent container;
     "OUTPOST" turns ALL WHITE + tracked (montserrat_28, y 148..178);
     "MESHNET" (montserrat_14, amber, y 184..200; the BOOT3 block is
     removed and the label is recreated by the BOOT4 setup so its
     handle survives); version moves to montserrat_12 muted grey at
     the bottom (218..234) and the TFTView stamp gains the "v" prefix.
     Animation (lv_anim in the boot screen's create) — REVISED
     sequence approved 2026-11-08 15:42 (marker OUTPOST_PATCH_BOOT4_
     TOPO; patch_boot4_topo upgrades a tree carrying the original
     mark-first BOOT4): pure black; the amber Area 51 topo field
     (new asset outpost-boot-topo.c, 320x240 RGB565A8, embedded —
     never SD) fades IN (0.1–1.3s) and holds; as it fades OUT
     (2.2–3.4s) the emblem CROSSFADES in over the second half,
     completing as the topo reaches zero; the two arc layers then
     pulse forever (inner leads, outer follows); OUTPOST / MESHNET /
     version fade in staggered — the version LAST (lands 4.5s). The intro
     never loops; the final frame holds. Geometry (320x240): topo
     fullscreen 0..240, emblem 8..140, OUTPOST 148..178, MESHNET
     184..200, version 218..234.
 17. BOOT5 (0.9.22) — boot emblem refresh, marker OUTPOST_PATCH_BOOT5:
     the three emblem layer assets (base / arc-in / arc-out) are
     regenerated from the final logo graphic (brighter amber
     #F7AA25) and install via patch_image_v keyed on the BOOT5
     marker; patch_boot5 swaps the BOOT4 MESHNET label color
     0xffFFB300 -> 0xffF7AA25 in screens.c (fresh trees get it
     straight from BOOT4_SETUP). Layout, geometry and the arc
     pulse animation are unchanged from BOOT4.
"""
import os
import re
import sys

MARKER = "OUTPOST_PATCH"

THEME = {
    "eMainScreenStyle": "0xff0d120c",
    "eTopPanelBg": "0xff161c14",
    "eTopPanelText": "0xffe8e6d9",
    "eTopImageBg": "0xff161c14",
    "eTopImageRecolor": "0xffFFB300",
    "ePanelBg": "0xff161c14",
    "ePanelPressedBg": "0xff1e2418",
    "ePanelText": "0xffe8e6d9",
    "ePanelBorder": "0xffFFB300",
    "eNodePanelBg": "0xff161c14",
    "eNodePanelBorder": "0xff4a523e",
    "eNodePanelText": "0xffe8e6d9",
    "eNodeButtonBg": "0xff1e2418",
    "eButtonPanelBg": "0xff1e2418",
    "eMainButtonBg": "0xffFFB300",
    "eMainButtonText": "0xff000000",
    "eMainButtonBorder": "0xffB37A00",
    "eMainButtonImageRecolor": "0xff000000",
    "eHomeContainerBg": "0xff161c14",
    "eHomeContainerBorder": "0xffFFB300",
    "eHomeContainerShadow": "0xff3a2f00",
    "eHomeContainerText": "0xffFFB300",
    "eHomeButtonBg": "0xff161c14",
    "eHomeButtonText": "0xffe8e6d9",
    "eHomeButtonImageRecolor": "0xffFFB300",
    "eChannelButtonBg": "0xff161c14",
    "eChannelButtonText": "0xffe8e6d9",
    "eSettingsPanelBg": "0xff161c14",
    "eSettingsPanelText": "0xffFFB300",
    "eSettingsButtonBg": "0xff1e2418",
    "eSettingsButtonText": "0xffe8e6d9",
    "eSettingsLabelBg": "0xff161c14",
    "eTabViewBg": "0xff0d120c",
    "eTabViewText": "0xffFFB300",
    "eTabButtonDefaultBg": "0xff161c14",
    "eTabButtonActiveBg": "0xffFFB300",
    "eTabButtonPressedBg": "0xffB37A00",
    "eTabButtonDefaultText": "0xff9a9a8a",
    "eTabButtonActiveText": "0xff000000",
    "eChatMessageBg": "0xff161c14",
    "eChatMessageText": "0xffe8e6d9",
    "eNewMessageBg": "0xff1e2418",
    "eAlertPanelBg": "0xff2a1a08",
    "eBtnMatrixBorderItems": "0xffFFB300",
    "eBtnMatrixBgItems": "0xff1e2418",
    "eBtnMatrixTextItems": "0xffe8e6d9",
    "eBatteryPercentageText": "0xffFFB300",
    "eColorTextLabel": "0xffFFB300",
    "eSpinnerIndicatorArc": "0xffFFB300",
    "eTableHeadingText": "0xffFFB300",
    "eTableHeadingBg": "0xff161c14",
    "eTableItemText": "0xffe8e6d9",
    "eTableItemBg": "0xff161c14",
    "eTableItemDarkBg": "0xff0d120c",
    "eTableBorder": "0xff4a523e",
    "eTableCellBorder": "0xff2c332a",
}

# EEZ base styles -> dark defaults (covers anything the theme system misses).
STYLE_BASE = {
    "init_style_main_screen_style_MAIN_DEFAULT": ("0xffe0e0e0", "0xff0d120c"),
    "init_style_home_container_style_MAIN_DEFAULT": ("0xfffafaf4", "0xff161c14"),
    "init_style_panel_style_MAIN_DEFAULT": (None, None),  # checked below
    "init_style_top_panel_style_MAIN_DEFAULT": (None, None),
    "init_style_button_panel_style_MAIN_DEFAULT": (None, None),
}

BANNER_METHOD = """    // %s: public SOS/banner hook for the Outpost firmware (tftSetup.cpp poll)
    void outpostBanner(const char *text, bool show) { messageAlert(text, show); }
    static TFTView_320x240 *outpostView(void) { return instance(); }
    // %s: handle to device-ui's main screen (Outpost home hands back to it)
    lv_obj_t *outpostMainScreen();
""" % (MARKER, MARKER)

MAIN_SCREEN_IMPL = """
// %s: return device-ui's main screen object
lv_obj_t *TFTView_320x240::outpostMainScreen()
{
    return objects.main_screen;
}
""" % MARKER

TAKEOVER_HEADER = """    // %s: takeover hardening (0.9.3) — engagement flag + blank-screen handle
    void outpostSetEngaged(bool on);
    bool outpostIsEngaged();
    lv_obj_t *outpostBlankScreen();
""" % MARKER

TAKEOVER_FLAG = """
// OUTPOST_PATCH_TAKEOVER: engagement state for the Outpost takeover
// (0.9.3). While engaged, the wake/resync paths must not load stock
// screens; tftSetup's poll re-asserts the Outpost screen instead.
static bool outpostEngagedFlag = false;
void TFTView_320x240::outpostSetEngaged(bool on)
{
    outpostEngagedFlag = on;
}
bool TFTView_320x240::outpostIsEngaged()
{
    return outpostEngagedFlag;
}
"""

TAKEOVER_BLANK_IMPL = """
// OUTPOST_PATCH_TAKEOVER: the view's blank (sleep) screen object
lv_obj_t *TFTView_320x240::outpostBlankScreen()
{
    return objects.blank_screen;
}
"""

RESYNC_OLD = """        messageAlert(_("Resync ..."), show);
        if (!show) {
            lv_screen_load_anim(objects.main_screen, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
        }"""
RESYNC_NEW = """        messageAlert(_("Resync ..."), show);
        if (!show && !outpostEngagedFlag) { // OUTPOST_PATCH_TAKEOVER: stock main must not resurface once engaged
            lv_screen_load_anim(objects.main_screen, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
        }"""

BLANK_OLD = """void TFTView_320x240::blankScreen(bool enable)
{
    ILOG_DEBUG("%s screen (%s)", enable ? "blank" : "unblank", screenLocked ? "locked" : "timeout");
    if (enable)
        lv_screen_load_anim(objects.blank_screen, LV_SCR_LOAD_ANIM_FADE_OUT, 1000, 0, false);
    else {
        if (objects.main_screen)
            lv_screen_load_anim(objects.main_screen, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
        else
            lv_screen_load_anim(objects.boot_screen, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
    }
}"""
BLANK_NEW = """void TFTView_320x240::blankScreen(bool enable)
{
    ILOG_DEBUG("%s screen (%s)", enable ? "blank" : "unblank", screenLocked ? "locked" : "timeout");
    if (enable)
        lv_screen_load_anim(objects.blank_screen, LV_SCR_LOAD_ANIM_FADE_OUT, 1000, 0, false);
    else if (!outpostEngagedFlag) { // OUTPOST_PATCH_TAKEOVER: engaged — stay blank; the poll restores Outpost
        if (objects.main_screen)
            lv_screen_load_anim(objects.main_screen, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
        else
            lv_screen_load_anim(objects.boot_screen, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
    }
}"""

SAVING_OLD = """        } else if (objects.main_screen) {
            ILOG_DEBUG("showing main screen");
            lv_screen_load_anim(objects.main_screen, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
            if (THIS->activeSettings != eNone) {
                lv_event_t e = {.code = LV_EVENT_CLICKED};
                ui_event_cancel(&e);
            }
            screenLocked = false;
        } else {"""
SAVING_NEW = """        } else if (objects.main_screen && !outpostEngagedFlag) {
            ILOG_DEBUG("showing main screen");
            lv_screen_load_anim(objects.main_screen, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
            if (THIS->activeSettings != eNone) {
                lv_event_t e = {.code = LV_EVENT_CLICKED};
                ui_event_cancel(&e);
            }
            screenLocked = false;
        } else if (objects.main_screen) {
            // OUTPOST_PATCH_TAKEOVER: engaged — the wake must not resurface
            // the stock home (the confirmed 0.9.2 field bug). Load nothing;
            // just unlock — tftSetup's poll restores the Outpost screen.
            ILOG_DEBUG("wake while Outpost engaged: staying on Outpost screen");
            screenLocked = false;
        } else {"""

# Night-mode (red) third theme column: dark value -> red value.
REDMAP = {
    "0xff0d120c": "0xff000000",  # main bg -> black
    "0xff161c14": "0xff140402",  # panel -> near-black red
    "0xff1e2418": "0xff1e0603",  # pressed -> dark red
    "0xffFFB300": "0xffFF2A1A",  # amber accent -> signal red
    "0xffB37A00": "0xffB31A0A",  # dark amber -> dark red
    "0xffe8e6d9": "0xffff8a7a",  # text -> soft red
    "0xff9a9a8a": "0xff7a3a32",  # dim -> dim red
    "0xff4a523e": "0xff4a1a12",  # border
    "0xff2c332a": "0xff2c0f0a",  # cell border
    "0xff3a2f00": "0xff3a0f00",  # shadow
    "0xff2a1a08": "0xff1a0505",  # alert bg
    "0xff000000": "0xff000000",  # black stays
}

CHANNEL_PATCH_OLD = """        } else {
            strcpy(buf, ch.settings.name);
        }"""
CHANNEL_PATCH_NEW = """        } else {
            strcpy(buf, ch.settings.name);
            // %s: badge private-key convoys on the channel button
            if (ch.settings.psk.size == 32) {
                strncat(buf, " [P]", sizeof(buf) - strlen(buf) - 1);
            }
        }""" % MARKER


def patch_themes(path):
    s = open(path).read()
    if MARKER in s:
        print("  themes: already patched")
        return
    changed = 0
    for label, new_dark in THEME.items():
        pat = re.compile(r"^(\s*\{)(0x[0-9a-fA-F]+)(,\s*0x[0-9a-fA-F]+\},?\s*//\s*%s(?![A-Za-z]).*)$" % label,
                         re.M)
        s2, n = pat.subn(r"\g<1>%s\g<3>" % new_dark, s)
        if n == 1:
            s = s2
            changed += 1
        else:
            print("  WARNING: theme label not matched exactly once: %s (n=%d)" % (label, n))
    s = s.rstrip("\n") + "\n\n// %s applied: Outpost amber-on-dark theme\n" % MARKER
    open(path, "w").write(s)
    print("  themes: patched %d colors" % changed)


def patch_style_bases(path):
    s = open(path).read()
    if MARKER in s:
        print("  style bases: already patched")
        return
    changed = 0
    # (function, old bg, new bg)
    targets = [
        ("init_style_main_screen_style_MAIN_DEFAULT", "0xffe0e0e0", "0xff0d120c"),
        ("init_style_home_container_style_MAIN_DEFAULT", "0xfffafaf4", "0xff161c14"),
    ]
    for fn, old, new in targets:
        pat = re.compile(r"(void %s\(lv_style_t \*style\) \{\n(?:.*\n)*?.*?lv_style_set_bg_color\(style, lv_color_hex\()0x[0-9a-fA-F]+(\).*?\n\})" % fn)
        # simpler: replace the bg_color line inside the function body
        fstart = s.find("void %s(" % fn)
        assert fstart >= 0, "style fn not found: %s" % fn
        fend = s.find("\n};", fstart)
        body = s[fstart:fend]
        assert body.count("lv_color_hex(%s)" % old) >= 1, "bg not found in %s" % fn
        body = body.replace("lv_color_hex(%s)" % old, "lv_color_hex(%s)" % new)
        s = s[:fstart] + body + s[fend:]
        changed += 1
    # top/button panels: set bg explicitly if not already dark
    for fn, new in [("init_style_top_panel_style_MAIN_DEFAULT", "0xff161c14"),
                    ("init_style_button_panel_style_MAIN_DEFAULT", "0xff161c14"),
                    ("init_style_panel_style_MAIN_DEFAULT", "0xff161c14")]:
        fstart = s.find("void %s(" % fn)
        if fstart < 0:
            print("  WARNING: style fn not found: %s" % fn)
            continue
        fend = s.find("\n};", fstart)
        body = s[fstart:fend]
        body = re.sub(r"lv_style_set_bg_color\(style, lv_color_hex\(0x[0-9a-fA-F]+\)\)",
                      "lv_style_set_bg_color(style, lv_color_hex(%s)); // %s" % (new, MARKER), body)
        s = s[:fstart] + body + s[fend:]
        changed += 1
    s = s.rstrip("\n") + "\n\n// %s applied: dark base styles\n" % MARKER
    open(path, "w").write(s)
    print("  style bases: patched %d styles" % changed)


def patch_banner_header(path):
    s = open(path).read()
    if MARKER in s and "outpostMainScreen" in s:
        print("  banner hook: already patched")
        return
    if MARKER not in s:
        anchor = "\n  public:\n"
        idx = s.find(anchor)
        assert idx >= 0, "public: anchor not found"
        s = s[:idx + len(anchor)] + BANNER_METHOD + s[idx + len(anchor):]
    # Re-evaluate AFTER any insertion: BANNER_METHOD itself declares
    # outpostMainScreen, so on a pristine header the upgrade branch below
    # must not fire — computing `need` before the insertion (the pre-0.9.11
    # code) appended the declaration a second time, and the takeover
    # header patch then failed its uniqueness assert. The branch remains
    # for headers patched by the old banner-only patcher.
    need = "outpostMainScreen" not in s
    if need:
        # BANNER_METHOD now includes outpostMainScreen; older patch had only the banner
        old_tail = "    static TFTView_320x240 *outpostView(void) { return instance(); }\n"
        assert s.count(old_tail) == 1, "outpostView anchor not unique"
        s = s.replace(old_tail, old_tail +
                      "    // OUTPOST_PATCH: handle to device-ui's main screen (Outpost home hands back to it)\n"
                      "    lv_obj_t *outpostMainScreen();\n")
    open(path, "w").write(s)
    print("  banner hook: added outpostBanner()/outpostMainScreen()")


def patch_takeover_header(path):
    s = open(path).read()
    if "outpostSetEngaged" in s:
        print("  takeover hook: already patched")
        return
    anchor = "    lv_obj_t *outpostMainScreen();\n"
    assert s.count(anchor) == 1, "outpostMainScreen decl anchor not unique (run banner patch first)"
    s = s.replace(anchor, anchor + TAKEOVER_HEADER)
    open(path, "w").write(s)
    print("  takeover hook: added outpostSetEngaged()/outpostBlankScreen()")


def patch_takeover(path):
    s = open(path).read()
    if "OUTPOST_PATCH_TAKEOVER" in s:
        print("  takeover gates: already patched")
        return
    anchor = '#include "graphics/view/TFT/TFTView_320x240.h"'
    assert s.count(anchor) == 1, "view include anchor not unique"
    s = s.replace(anchor, anchor + TAKEOVER_FLAG)
    for old, new, what in [(RESYNC_OLD, RESYNC_NEW, "notifyResync"),
                           (BLANK_OLD, BLANK_NEW, "blankScreen"),
                           (SAVING_OLD, SAVING_NEW, "screenSaving")]:
        assert s.count(old) == 1, "%s anchor not found/unique" % what
        s = s.replace(old, new)
    s = s.rstrip("\n") + "\n" + TAKEOVER_BLANK_IMPL
    open(path, "w").write(s)
    print("  takeover gates: wake/resync stock loads suppressed while engaged")


WAKE_SAVING_OLD = """        if (THIS->db.uiConfig.screen_lock) {
            ILOG_DEBUG("showing lock screen");
            lv_screen_load_anim(objects.lock_screen, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
        } else if (objects.main_screen && !outpostEngagedFlag) {"""
WAKE_SAVING_NEW = """        if (THIS->db.uiConfig.screen_lock && !outpostEngagedFlag) {
            ILOG_DEBUG("showing lock screen");
            lv_screen_load_anim(objects.lock_screen, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
        } else if (THIS->db.uiConfig.screen_lock) {
            // OUTPOST_PATCH_TAKEOVER_WAKE (0.9.21): engaged -- the
            // takeover owns the lock UI (its own PIN screen). Loading
            // the stock lock screen here would leave screenLocked
            // set, so the driver's wake branch could never complete
            // a programmatic wake (Wake on New Text). Load nothing;
            // just unlock -- the poll restores the Outpost screen,
            // which gates on its own PIN state.
            ILOG_DEBUG("wake while Outpost engaged: lock is Outpost's, staying on Outpost screen");
            screenLocked = false;
        } else if (objects.main_screen && !outpostEngagedFlag) {"""


def patch_takeover_wake(path):
    # TAKEOVER_WAKE (0.9.21): in screenSaving(false), the stock
    # screen_lock branch runs BEFORE the takeover branches and both
    # loads the stock lock screen and leaves screenLocked set -- so
    # with a PIN configured, no programmatic wake could ever light
    # the panel. While engaged, the branch falls to a takeover arm
    # that only unlocks; Outpost's own lock screen is the PIN gate.
    s = open(path).read()
    if "OUTPOST_PATCH_TAKEOVER_WAKE" in s:
        print("  takeover wake: already patched")
        return
    assert s.count(WAKE_SAVING_OLD) == 1, "screenSaving lock-branch anchor not found/unique (run patch_takeover first)"
    s = s.replace(WAKE_SAVING_OLD, WAKE_SAVING_NEW)
    open(path, "w").write(s)
    print("  takeover wake: engaged wake skips the stock lock screen and unlocks")



def patch_channel_badge(path):
    s = open(path).read()
    if MARKER in s:
        print("  channel badge: already patched")
        return
    assert CHANNEL_PATCH_OLD in s, "setChannelName anchor not found"
    s = s.replace(CHANNEL_PATCH_OLD, CHANNEL_PATCH_NEW)
    open(path, "w").write(s)
    print("  channel badge: added [P] marker")


def patch_main_screen_accessor(path):
    s = open(path).read()
    if "outpostMainScreen" in s and MARKER in s:
        print("  main screen accessor: already patched")
        return
    s = s.rstrip("\n") + "\n" + MAIN_SCREEN_IMPL
    open(path, "w").write(s)
    print("  main screen accessor: added outpostMainScreen()")


def patch_theme_red(path):
    s = open(path).read()
    if "OUTPOST_PATCH_RED" in s:
        print("  red theme: already patched")
        return
    # widen the array to 3 columns (dark, light, red-night)
    old_decl = "uint32_t themeColor[][2] = {"
    assert s.count(old_decl) == 1, "theme array decl anchor not unique"
    s = s.replace(old_decl, "uint32_t themeColor[][3] = { // OUTPOST_PATCH_RED")
    # append the red value per entry, keyed off the (already Outpost-patched) dark value
    pat = re.compile(r"^(\s*\{)(0x[0-9a-fA-F]+)(,\s*0x[0-9a-fA-F]+\})(,?\s*//\s*[A-Za-z0-9_]+.*)$", re.M)
    changed, missing = 0, []
    # rebuild each entry as {dark, light, red}, // label
    def repl2(mo):
        nonlocal changed
        dark = mo.group(2)
        light_m = re.search(r",\s*(0x[0-9a-fA-F]+)\}", mo.group(3))
        light = light_m.group(1) if light_m else "0x000000"
        red = REDMAP.get(dark)
        if not red:
            missing.append(dark)
            red = dark
        changed += 1
        return "%s%s, %s, %s}%s" % (mo.group(1), dark, light, red, mo.group(4))
    s = pat.sub(repl2, s)
    if missing:
        print("  WARNING: red theme missing mapping for: %s" % sorted(set(missing)))
    s = s.rstrip("\n") + "\n\n// OUTPOST_PATCH_RED applied: night-mode red column\n"
    open(path, "w").write(s)
    print("  red theme: patched %d entries" % changed)


def patch_image(dst, src, what):
    if not os.path.isfile(src):
        print("  %s: pre-generated C file missing, skipping" % what)
        return
    cur = open(dst).read() if os.path.isfile(dst) else ""
    if MARKER in cur:
        print("  %s: already installed" % what)
        return
    open(dst, "w").write(open(src).read())
    print("  %s: installed" % what)


def patch_image_v(dst, src, marker, what):
    # Version-keyed variant: the generic MARKER check in patch_image
    # can never refresh an already-Outpost asset (the old file carries
    # the marker too), so refreshed assets key on their own marker —
    # a tree carrying an older boot emblem gets the new one, a tree
    # already carrying it is left alone.
    if not os.path.isfile(src):
        print("  %s: pre-generated C file missing, skipping" % what)
        return
    cur = open(dst).read() if os.path.isfile(dst) else ""
    if marker in cur:
        print("  %s: already installed (%s)" % (what, marker))
        return
    open(dst, "w").write(open(src).read())
    print("  %s: installed (%s)" % (what, marker))


def patch_header_rebrand(path):
    s = open(path).read()
    if "OUTPOST_PATCH_HEADER" in s:
        print("  header rebrand: already patched")
        return
    # header title -> OUTPOST (scoped to the MeshtasticLabel)
    old_label = 'lv_label_set_text(obj, _("Meshtastic"));'
    assert s.count(old_label) == 1, "header label anchor not unique"
    s = s.replace(old_label, 'lv_label_set_text(obj, "OUTPOST"); // OUTPOST_PATCH_HEADER')
    # header logo size 36x17 -> 28x28 (matches new Outpost logo asset)
    old_size = "lv_obj_set_size(obj, 36, 17);"
    assert s.count(old_size) >= 1, "header logo size anchor not found"
    # scope to the MeshtasticImage block
    idx = s.find("// MeshtasticImage")
    assert idx >= 0, "MeshtasticImage block not found"
    end = s.find("// MeshtasticLabel", idx)
    block = s[idx:end]
    assert block.count(old_size) == 1, "logo size anchor not unique in image block"
    block = block.replace(old_size, "lv_obj_set_size(obj, 28, 28); // OUTPOST_PATCH_HEADER")
    s = s[:idx] + block + s[end:]
    # node-details placeholder (never set at runtime) -> empty; scoped to its block
    idx = s.find("// NodeDetailsNameLabel")
    assert idx >= 0, "NodeDetailsNameLabel block not found"
    end = s.find("// NodeDetailsNameShortLabel", idx)
    assert end > idx, "node details block end not found"
    block = s[idx:end]
    old_ph = 'lv_label_set_text(obj, "Meshtastic");'
    assert block.count(old_ph) == 1, "node details placeholder anchor not unique in block"
    block = block.replace(old_ph, 'lv_label_set_text(obj, ""); // OUTPOST_PATCH_HEADER')
    s = s[:idx] + block + s[end:]
    open(path, "w").write(s)
    print("  header rebrand: OUTPOST title + logo size, placeholder cleared")


def patch_boot_redesign(path):
    s = open(path).read()
    if "OUTPOST_PATCH_BOOT2" in s:
        print("  boot redesign: already patched")
        return
    start = s.find("void create_screen_boot_screen() {")
    assert start >= 0, "boot screen function not found"
    end = s.find("\nvoid create_screen", start + 10)
    assert end > start, "boot screen function end not found"
    body = s[start:end]

    # 1. all-black background (first bg_color in the boot screen = the screen itself)
    old_bg = '\n    lv_obj_set_style_bg_color(obj, lv_color_hex(0xff67ea94), LV_PART_MAIN | LV_STATE_DEFAULT);'
    assert body.count(old_bg) == 1, "boot bg anchor not unique"
    body = body.replace(old_bg, '\n    lv_obj_set_style_bg_color(obj, lv_color_hex(0xff000000), LV_PART_MAIN | LV_STATE_DEFAULT); /* OUTPOST_PATCH_BOOT2 */')

    # 2. title: larger amber font
    old_font = "lv_obj_set_style_text_font(obj, &ui_font_montserrat_20, LV_PART_MAIN | LV_STATE_DEFAULT);\n            lv_obj_set_style_align(obj, LV_ALIGN_BOTTOM_MID, LV_PART_MAIN | LV_STATE_DEFAULT);"
    # find the MeshtasticUrl block and rewrite it
    idx = body.find("// MeshtasticUrl")
    assert idx >= 0, "MeshtasticUrl block not found"
    bend = body.find("// FirmwareLabel", idx)
    bblock = body[idx:bend]
    # title text -> OUTPOST MESHNET (pristine says www.meshtastic.org)
    assert bblock.count('"www.meshtastic.org"') == 1, "boot title text anchor not unique"
    bblock = bblock.replace('"www.meshtastic.org"', '"OUTPOST MESHNET"')
    # replace font + add amber color + reposition below logo
    bblock = bblock.replace(
        "lv_obj_set_style_text_font(obj, &ui_font_montserrat_20, LV_PART_MAIN | LV_STATE_DEFAULT);",
        "lv_obj_set_style_text_font(obj, &lv_font_montserrat_28, LV_PART_MAIN | LV_STATE_DEFAULT); /* OUTPOST_PATCH_BOOT2 */\n"
        "            lv_obj_set_style_text_color(obj, lv_color_hex(0xffFFB300), LV_PART_MAIN | LV_STATE_DEFAULT);")
    bblock = bblock.replace(
        'lv_obj_set_pos(obj, 0, LV_PCT(-15));',
        'lv_obj_set_pos(obj, 0, -52); /* OUTPOST: was +52 — BOTTOM_MID anchor pushed the title 52px off-screen (bug found 2026-10-20) */')
    body = body[:idx] + bblock + body[bend:]

    # 3. firmware label: white, very bottom
    idx = body.find("// FirmwareLabel")
    assert idx >= 0, "FirmwareLabel block not found"
    bend = body.find("// bootLogo", idx)
    fblock = body[idx:bend]
    fblock = fblock.replace(
        'lv_obj_set_pos(obj, 0, -15);',
        'lv_obj_set_pos(obj, 0, -6); /* OUTPOST_PATCH_BOOT2 */\n'
        '            lv_obj_set_style_text_color(obj, lv_color_hex(0xffffffff), LV_PART_MAIN | LV_STATE_DEFAULT);')
    body = body[:idx] + fblock + body[bend:]

    # 4. logo position: shift up for the 160px art
    idx = body.find("// bootLogo")
    assert idx >= 0, "bootLogo block not found"
    bend = body.find("// bluetoothButton", idx)
    lblock = body[idx:bend]
    lblock = lblock.replace('lv_obj_set_pos(obj, 0, -24);', 'lv_obj_set_pos(obj, 0, -34); /* OUTPOST_PATCH_BOOT2 */')
    body = body[:idx] + lblock + body[bend:]

    s = s[:start] + body + s[end:]
    open(path, "w").write(s)
    print("  boot redesign: black bg, amber title, white build at bottom")


BOOT_VER_OLD = "        lv_label_set_text(objects.firmware_label, firmware_version);"
BOOT_VER_NEW = ("#ifdef OUTPOST_VERSION\n"
                "        lv_label_set_text(objects.firmware_label, OUTPOST_VERSION); // %s\n"
                "#else\n"
                "        lv_label_set_text(objects.firmware_label, firmware_version);\n"
                "#endif" % MARKER)


def patch_boot_version(path):
    s = open(path).read()
    if MARKER in s and "OUTPOST_VERSION" in s:
        print("  boot version: already patched")
        return
    assert BOOT_VER_OLD in s, "firmware_label anchor not found"
    s = s.replace(BOOT_VER_OLD, BOOT_VER_NEW)
    open(path, "w").write(s)
    print("  boot version: OUTPOST_VERSION")


def _boot_fn_body(s):
    start = s.find("void create_screen_boot_screen() {")
    assert start >= 0, "boot screen function not found"
    end = s.find("\nvoid create_screen", start + 10)
    assert end > start, "boot screen function end not found"
    return start, end


def _boot_block(body, begin_marker, end_marker):
    """Return (start, end) of the EEZ object block holding begin_marker."""
    i = body.find(begin_marker)
    assert i >= 0, "boot block not found: %s" % begin_marker
    j = body.find(end_marker, i) if end_marker else len(body)
    assert j > i, "boot block end not found after: %s" % begin_marker
    return i, j


def _set_pos(block, new_line):
    out, n = re.subn(r"lv_obj_set_pos\(obj, 0, .*?\);[^\n]*", new_line, block, count=1)
    assert n == 1, "pos line not replaced"
    return out


def _set_align_top_mid(block):
    out, n = re.subn(r"lv_obj_set_style_align\(obj, LV_ALIGN_[A-Z_]+,",
                     "lv_obj_set_style_align(obj, LV_ALIGN_TOP_MID,", block, count=1)
    assert n == 1, "align line not replaced"
    return out


MESHNET_BLOCK = """        {
            // OutpostMeshnetLabel
            lv_obj_t *obj = lv_label_create(parent_obj);
            lv_obj_set_pos(obj, 0, 196);
            lv_obj_set_size(obj, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
            lv_label_set_text(obj, "MESHNET"); /* OUTPOST_PATCH_BOOT3 */
            lv_obj_set_style_align(obj, LV_ALIGN_TOP_MID, LV_PART_MAIN | LV_STATE_DEFAULT);
            lv_obj_set_style_text_font(obj, &lv_font_montserrat_14, LV_PART_MAIN | LV_STATE_DEFAULT);
            lv_obj_set_style_text_letter_space(obj, 6, LV_PART_MAIN | LV_STATE_DEFAULT);
            lv_obj_set_style_text_color(obj, lv_color_hex(0xffFFB300), LV_PART_MAIN | LV_STATE_DEFAULT);
        }
"""


def patch_boot3(path):
    # BOOT3 (0.9.6): stacked lockup on a 320x240 screen. Transforms a
    # BOOT2-patched (or pristine) tree; geometry is computed from the
    # fonts' real line heights (montserrat_28 lh 30, montserrat_14 lh 16)
    # and the 160x160 emblem:
    #   emblem   TOP_MID (0, 2)     -> y 2..162
    #   OUTPOST  TOP_MID (0, 164)   -> y 164..194
    #   MESHNET  TOP_MID (0, 196)   -> y 196..212
    #   version  BOTTOM_MID (0, -6) -> y 218..234 (white, very bottom)
    s = open(path).read()
    if "OUTPOST_PATCH_BOOT3" in s:
        print("  boot3: already patched")
        return
    start, end = _boot_fn_body(s)
    body = s[start:end]

    # The all-black screen background is BOOT2's job (it always runs
    # before this on a pristine tree); BOOT3 owns only the lockup layout.

    # --- "OUTPOST" title line (the MeshtasticUrl label object) ---
    i, j = _boot_block(body, "// MeshtasticUrl", "// FirmwareLabel")
    blk = body[i:j]
    assert '"OUTPOST MESHNET"' in blk or '"www.meshtastic.org"' in blk, "boot title text anchor not found"
    blk = blk.replace('"OUTPOST MESHNET"', '"OUTPOST"').replace('"www.meshtastic.org"', '"OUTPOST"')
    blk, n = re.subn(r"lv_obj_set_style_text_font\(obj, &[a-z_0-9]+, LV_PART_MAIN \| LV_STATE_DEFAULT\);[^\n]*",
                     "lv_obj_set_style_text_font(obj, &lv_font_montserrat_28, LV_PART_MAIN | LV_STATE_DEFAULT); /* OUTPOST_PATCH_BOOT3 */",
                     blk, count=1)
    assert n == 1, "boot title font line not replaced"
    if "0xffFFB300" not in blk:
        blk = blk.replace("lv_obj_set_style_text_font(obj, &lv_font_montserrat_28, LV_PART_MAIN | LV_STATE_DEFAULT); /* OUTPOST_PATCH_BOOT3 */",
                          "lv_obj_set_style_text_font(obj, &lv_font_montserrat_28, LV_PART_MAIN | LV_STATE_DEFAULT); /* OUTPOST_PATCH_BOOT3 */\n"
                          "            lv_obj_set_style_text_color(obj, lv_color_hex(0xffFFB300), LV_PART_MAIN | LV_STATE_DEFAULT);")
    blk = _set_align_top_mid(blk)
    blk = _set_pos(blk, "lv_obj_set_pos(obj, 0, 164); /* OUTPOST_PATCH_BOOT3: TOP_MID — emblem ends 162, label 164..194 */")
    body = body[:i] + blk + body[j:]

    # --- inject the MESHNET label right after the title block ---
    if '"MESHNET"' not in body:
        ins = body.rfind("\n        {\n", body.find("// MeshtasticUrl"), body.find("// FirmwareLabel"))
        assert ins >= 0, "meshnet insertion point not found"
        body = body[:ins + 1] + MESHNET_BLOCK + body[ins + 1:]

    # --- version line: white, very bottom ---
    i, j = _boot_block(body, "// FirmwareLabel", "// bootLogo\n")
    blk = body[i:j]
    blk = _set_pos(blk, "lv_obj_set_pos(obj, 0, -6); /* OUTPOST_PATCH_BOOT3: BOTTOM_MID — white version at the very bottom, 218..234 */")
    if "0xffffffff" not in blk:
        anchor = "lv_obj_set_style_align(obj, LV_ALIGN_BOTTOM_MID, LV_PART_MAIN | LV_STATE_DEFAULT);"
        assert blk.count(anchor) == 1, "firmware label align anchor not unique"
        blk = blk.replace(anchor, "lv_obj_set_style_text_color(obj, lv_color_hex(0xffffffff), LV_PART_MAIN | LV_STATE_DEFAULT); /* OUTPOST_PATCH_BOOT3 */\n"
                                  "            " + anchor)
    body = body[:i] + blk + body[j:]

    # --- emblem: top-anchored ---
    i, j = _boot_block(body, "// bootLogo\n", "// bluetoothButton")
    blk = body[i:j]
    blk = _set_align_top_mid(blk)
    blk = _set_pos(blk, "lv_obj_set_pos(obj, 0, 2); /* OUTPOST_PATCH_BOOT3: TOP_MID — 160px emblem spans 2..162 */")
    body = body[:i] + blk + body[j:]

    # --- its (invisible) hold-target button follows the emblem ---
    i, j = _boot_block(body, "// bootLogoButton", "// MeshtasticUrl")
    blk = body[i:j]
    blk = _set_align_top_mid(blk)
    blk = _set_pos(blk, "lv_obj_set_pos(obj, 0, 22); /* OUTPOST_PATCH_BOOT3: 160x120 target centered on the emblem (center 82) */")
    assert blk.count("lv_obj_set_size(obj, 100, 50);") == 1, "boot button size anchor not unique"
    blk = blk.replace("lv_obj_set_size(obj, 100, 50);", "lv_obj_set_size(obj, 160, 120); /* OUTPOST_PATCH_BOOT3 */")
    body = body[:i] + blk + body[j:]

    s = s[:start] + body + s[end:]
    open(path, "w").write(s)
    print("  boot3: stacked lockup (emblem / OUTPOST / MESHNET / version)")


VIEW_BOOT3_INIT_OLD = """    // if boot logo is too big remove the label and center the image
    lv_obj_update_layout(objects.boot_logo);
    if (lv_obj_get_height(objects.boot_logo) > lv_display_get_vertical_resolution(displaydriver->getDisplay()) / 2) {
        lv_obj_set_pos(objects.boot_logo, 0, 0);
        lv_obj_add_flag(objects.firmware_label, LV_OBJ_FLAG_HIDDEN);
    } else {
#ifdef OUTPOST_VERSION
        lv_label_set_text(objects.firmware_label, OUTPOST_VERSION); // OUTPOST_PATCH
#else
        lv_label_set_text(objects.firmware_label, firmware_version);
#endif
    }"""
VIEW_BOOT3_INIT_NEW = """    // if boot logo is too big remove the label and center the image
    lv_obj_update_layout(objects.boot_logo);
#ifdef OUTPOST_VERSION
    // OUTPOST_PATCH_BOOT3: the boot lockup is pre-arranged by the patcher
    // (emblem 2..162, OUTPOST 164..194, MESHNET 196..212, version at the
    // bottom) — the stock recenter+hide for oversized logos would wreck
    // it (160 > 240/2 always fires). Just stamp the version.
    lv_label_set_text(objects.firmware_label, OUTPOST_VERSION);
#else
    if (lv_obj_get_height(objects.boot_logo) > lv_display_get_vertical_resolution(displaydriver->getDisplay()) / 2) {
        lv_obj_set_pos(objects.boot_logo, 0, 0);
        lv_obj_add_flag(objects.firmware_label, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_label_set_text(objects.firmware_label, firmware_version);
    }
#endif"""

VIEW_BOOT3_LOAD_OLD = """    // load main screen
    lv_screen_load_anim(objects.main_screen, LV_SCR_LOAD_ANIM_NONE, 300, 0, false);"""
VIEW_BOOT3_LOAD_NEW = """#ifdef OUTPOST_VERSION
    // OUTPOST_PATCH_BOOT3: cold boot must never show the stock main
    // screen — load the boot splash instead and engage the takeover
    // from the start; tftSetup's poll swaps in the Outpost home once
    // the view reaches eRunning.
    lv_screen_load_anim(objects.boot_screen, LV_SCR_LOAD_ANIM_NONE, 300, 0, false);
    outpostSetEngaged(true);
#else
    // load main screen
    lv_screen_load_anim(objects.main_screen, LV_SCR_LOAD_ANIM_NONE, 300, 0, false);
#endif"""


def patch_view_boot3(path):
    s = open(path).read()
    if "OUTPOST_PATCH_BOOT3" in s:
        print("  view boot3: already patched")
        return
    assert s.count(VIEW_BOOT3_INIT_OLD) == 1, "view init boot-logo anchor not found/unique"
    s = s.replace(VIEW_BOOT3_INIT_OLD, VIEW_BOOT3_INIT_NEW)
    assert s.count(VIEW_BOOT3_LOAD_OLD) == 1, "init_screens load anchor not found/unique"
    s = s.replace(VIEW_BOOT3_LOAD_OLD, VIEW_BOOT3_LOAD_NEW)
    open(path, "w").write(s)
    print("  view boot3: init keeps the lockup; cold boot loads the splash, takeover engaged")


def patch_lv_conf(path):
    s = open(path).read()
    if "OUTPOST_PATCH" in s and "LV_FONT_MONTSERRAT_28  1" in s and "LV_FONT_MONTSERRAT_14  1" in s:
        print("  lv_conf: already patched")
        return
    old = "#define LV_FONT_MONTSERRAT_28 0"
    if old in s:
        s = s.replace(old, "#define LV_FONT_MONTSERRAT_28  1 /* OUTPOST_PATCH: boot title */")
    old14 = "#define LV_FONT_MONTSERRAT_14 0"
    if old14 in s:
        s = s.replace(old14, "#define LV_FONT_MONTSERRAT_14  1 /* OUTPOST_PATCH: home UI */")
    open(path, "w").write(s)
    print("  lv_conf: enabled montserrat_28 + montserrat_14")


def patch_lv_conf_12(path):
    # 0.9.3: tab-bar labels run at montserrat_12 (the only size whose
    # measured advances fit all seven tab spans in 320 px).
    s = open(path).read()
    if "LV_FONT_MONTSERRAT_12  1" in s:
        print("  lv_conf 12: already patched")
        return
    old = "#define LV_FONT_MONTSERRAT_12 0"
    assert s.count(old) == 1, "montserrat_12 lv_conf anchor not unique"
    s = s.replace(old, "#define LV_FONT_MONTSERRAT_12  1 /* OUTPOST_PATCH: tab bar */")
    open(path, "w").write(s)
    print("  lv_conf 12: enabled montserrat_12")


def patch_touch_rotation(path):
    # T-Deck: the ST7789 panel runs at offset_rotation=1 (landscape 320x240)
    # but the GT911 touch block used offset_rotation=0, so taps landed 90
    # degrees off (user must tap above the target). Align touch to panel.
    s = open(path).read()
    if "OUTPOST_PATCH: touch rotation" in s:
        print("  touch rotation: already patched")
        return
    old = ("cfg.y_max = screenHeight - 1;\n"
           "            cfg.pin_int = 16;\n"
           "            cfg.offset_rotation = 0;")
    new = ("cfg.y_max = screenHeight - 1;\n"
           "            cfg.pin_int = 16;\n"
           "            cfg.offset_rotation = 1; // OUTPOST_PATCH: touch rotation matches panel (landscape)")
    if old not in s:
        print("  touch rotation: anchor not found, SKIPPED")
        return
    s = s.replace(old, new)
    open(path, "w").write(s)
    print("  touch rotation: GT911 offset_rotation 0 -> 1")


def patch_brightness_hook(path):
    # 0.9.16: runtime backlight control for the Outpost takeover UI.
    # Stock applies uiconfig.screen_brightness inside TFTView, which
    # never runs under the takeover — so the deck's Brightness control
    # needs a direct line to the panel. The LGFXDriver constructors
    # publish a plain function pointer (defined in this header; it is
    # included by exactly one TU) bound to their own panel type, and
    # OutpostUI extern-declares it with a weak null fallback for
    # targets whose driver header stays unpatched. Panel-level set is
    # safe with the driver's sleep/wake logic: it snapshots the
    # panel's current brightness before dimming and restores that.
    s = open(path).read()
    if "OUTPOST_PATCH_BRIGHT" in s:
        print("  brightness hook: already patched")
        return
    anchor = "template <class LGFX> class LGFXDriver : public TFTDriver<LGFX>"
    assert s.count(anchor) == 1, "LGFXDriver class anchor not found/unique"
    globals_block = """// OUTPOST_PATCH_BRIGHT (0.9.16): runtime backlight setter for the
// Outpost takeover UI, published by the LGFXDriver constructors below
// (a captureless thunk bound to the concrete panel type). OutpostUI
// extern-declares this pointer. Defined in this header: it is
// included by exactly one TU (DisplayDriverFactory.cpp).
void (*gOutpostSetBrightness)(uint8_t) = nullptr;

"""
    s = s.replace(anchor, globals_block + anchor)
    ctor_anchor = "lgfx = this->tft;"
    assert s.count(ctor_anchor) == 2, "LGFXDriver ctor anchors != 2"
    s = s.replace(ctor_anchor, ctor_anchor +
                  "\n        gOutpostSetBrightness = [](uint8_t b) { if (lgfx) lgfx->setBrightness(b); };")
    open(path, "w").write(s)
    print("  brightness hook: panel setter published to OutpostUI")


def patch_screentimeout_hook(path):
    # 0.9.23 (batch item 11): the driver's screen timeout is a
    # compile-time 30 s default (defaultScreenTimeout) that stock
    # refreshes from its own settings UI — which never runs under the
    # takeover, so the deck blanked at ~30 s no matter what the
    # Outpost SETUP Screen Off value said (that value lives in
    # config.display.screen_on_secs, a store the driver never reads).
    # Publish a setter bound to the live driver instance, same pattern
    # as the brightness hook; OutpostUI pushes the configured value at
    # engagement and whenever it changes. Timeout 0 disables blanking,
    # matching the SETUP ladder's "Never".
    s = open(path).read()
    if "OUTPOST_PATCH_SCREENTIMEOUT" in s:
        print("  screen-timeout hook: already patched")
        return
    anchor = "template <class LGFX> class LGFXDriver : public TFTDriver<LGFX>"
    assert s.count(anchor) == 1, "LGFXDriver class anchor not found/unique"
    globals_block = """// OUTPOST_PATCH_SCREENTIMEOUT (0.9.23): screen-timeout setter for
// the Outpost takeover UI, published by the LGFXDriver constructors
// below. OutpostUI extern-declares this pointer (weak null fallback).
void *gOutpostDriverRaw = nullptr;
void (*gOutpostSetScreenTimeout)(uint16_t) = nullptr;

"""
    s = s.replace(anchor, globals_block + anchor)
    ctor_anchor = "gOutpostSetBrightness = [](uint8_t b) { if (lgfx) lgfx->setBrightness(b); };"
    assert s.count(ctor_anchor) == 2, "LGFXDriver brightness-hook anchors != 2"
    s = s.replace(ctor_anchor, ctor_anchor +
                  "\n        gOutpostDriverRaw = this;" +
                  "\n        gOutpostSetScreenTimeout = [](uint16_t s) { if (gOutpostDriverRaw) ((LGFXDriver<LGFX> *)gOutpostDriverRaw)->setScreenTimeout(s); };")
    open(path, "w").write(s)
    print("  screen-timeout hook: driver setter published to OutpostUI")


def patch_touch_log(path):
    # LGFXDriver::touchpad_read is the single choke point for every touch
    # sample LVGL acts on. Log press/release EDGES only (the function is
    # polled ~30x/s) with all three pipeline stages — raw (the panel
    # sample before the rotation transform), mid (post-transform, before
    # the TOUCHCAL correction) and del (the final corrected point LVGL
    # acts on) — so a dead or mis-mapped touch panel can be diagnosed
    # from the serial log with no screen input. The last press's raw/mid
    # are also kept in globals in this header for the OutpostUI Touch
    # Test readout. NOTE: main() runs patch_touch_basemap BEFORE this
    # function — the mid-stage locals below are inserted right after
    # the getTouch #endif, so the snapshot is the value getTouch
    # delivered (post base map) before anything downstream touches it.
    s = open(path).read()
    changed = False
    # (a) Last-press stage globals, defined in the header itself: its
    # only includer is DisplayDriverFactory.cpp, so the definitions
    # link exactly once. OutpostUI.cpp extern-declares them.
    if "gOvlTouchLastRawX" not in s:
        anchor = "template <class LGFX> class LGFXDriver : public TFTDriver<LGFX>"
        assert s.count(anchor) == 1, "LGFXDriver class anchor not found/unique"
        globals_block = """// OUTPOST_PATCH_TOUCHLOG: last press's raw/mid pipeline-stage samples,
// written by touchpad_read on each press edge and read by the OutpostUI
// Touch Test (extern-declared there). Definitions live in this header:
// it is included by exactly one TU (DisplayDriverFactory.cpp).
volatile int16_t gOvlTouchLastRawX = -1;
volatile int16_t gOvlTouchLastRawY = -1;
volatile int16_t gOvlTouchLastMidX = -1;
volatile int16_t gOvlTouchLastMidY = -1;

"""
        s = s.replace(anchor, globals_block + anchor)
        changed = True
        print("  touch log: last-press stage globals added to LGFXDriver.h")
    # (b) Mid-stage snapshot locals, immediately after the getTouch call
    # and before the TOUCHCAL correction blocks.
    if "ovlMidX" not in s:
        anchor = """    bool touched = lgfx->getTouch(&touchX, &touchY);
#endif
"""
        assert s.count(anchor) == 1, "getTouch anchor not found/unique"
        s = s.replace(anchor, anchor + """    // OUTPOST_PATCH_TOUCHLOG: mid-stage snapshot — the post-transform
    // sample exactly as getTouch delivered it (with the 0.9.12 driver
    // base map and no downstream stages, this IS the delivered value).
    const int16_t ovlMidX = (int16_t)touchX;
    const int16_t ovlMidY = (int16_t)touchY;
""")
        changed = True
        print("  touch log: mid-stage snapshot locals added after getTouch")
    # (c) The edge-logging block itself: `prev` is the two-stage block
    # shipped through 0.9.11 (upgraded in place), `old` is upstream's.
    prev = """    // OUTPOST_PATCH_TOUCHLOG: log touch press/release edges to the serial
    // log. Delivered coords are post-transform (what LVGL acts on); the raw
    // sample is the panel reading before the rotation transform.
    static bool ovlTouchWasDown = false;
    if (!touched) {
        data->state = LV_INDEV_STATE_REL;
        if (ovlTouchWasDown) {
            ovlTouchWasDown = false;
            ILOG_DEBUG("Outpost touch RELEASE");
        }
    } else {
        data->state = LV_INDEV_STATE_PR;
        data->point.x = touchX;
        data->point.y = touchY;
        if (!ovlTouchWasDown) {
            ovlTouchWasDown = true;
            uint16_t ovlRawX = 0, ovlRawY = 0;
            if (lgfx->getTouchRaw(&ovlRawX, &ovlRawY))
                ILOG_DEBUG("Outpost touch PRESS x=%d y=%d raw=%d,%d", (int)touchX, (int)touchY, (int)ovlRawX,
                           (int)ovlRawY);
            else
                ILOG_DEBUG("Outpost touch PRESS x=%d y=%d raw=n/a", (int)touchX, (int)touchY);
        }
    }"""
    old = """    if (!touched) {
        data->state = LV_INDEV_STATE_REL;
    } else {
        data->state = LV_INDEV_STATE_PR;
        data->point.x = touchX;
        data->point.y = touchY;

        // ILOG_DEBUG("Touch(%hd/%hd)", touchX, touchY);
    }"""
    new = """    // OUTPOST_PATCH_TOUCHLOG: log touch press/release edges to the serial
    // log with all three pipeline stages: raw = the panel sample before
    // the rotation transform (getTouchRaw), mid = the post-transform
    // sample before the TOUCHCAL correction, del = the final corrected
    // point delivered to LVGL. The last press's raw/mid also land in the
    // gOvlTouchLast* globals for the on-screen Touch Test readout.
    static bool ovlTouchWasDown = false;
    if (!touched) {
        data->state = LV_INDEV_STATE_REL;
        if (ovlTouchWasDown) {
            ovlTouchWasDown = false;
            ILOG_DEBUG("Outpost touch RELEASE");
        }
    } else {
        data->state = LV_INDEV_STATE_PR;
        data->point.x = touchX;
        data->point.y = touchY;
        if (!ovlTouchWasDown) {
            ovlTouchWasDown = true;
            gOvlTouchLastMidX = ovlMidX;
            gOvlTouchLastMidY = ovlMidY;
            uint16_t ovlRawX = 0, ovlRawY = 0;
            if (lgfx->getTouchRaw(&ovlRawX, &ovlRawY)) {
                gOvlTouchLastRawX = (int16_t)ovlRawX;
                gOvlTouchLastRawY = (int16_t)ovlRawY;
                ILOG_DEBUG("Outpost touch PRESS raw=%d,%d mid=%d,%d del=%d,%d", (int)ovlRawX, (int)ovlRawY,
                           (int)ovlMidX, (int)ovlMidY, (int)touchX, (int)touchY);
            } else
                ILOG_DEBUG("Outpost touch PRESS raw=n/a mid=%d,%d del=%d,%d", (int)ovlMidX, (int)ovlMidY,
                           (int)touchX, (int)touchY);
        }
    }"""
    if "mid=%d,%d del=%d,%d" in s:
        print("  touch log: already at three-stage format")
    elif prev in s:
        assert s.count(prev) == 1, "previous touch log block not unique"
        s = s.replace(prev, new)
        changed = True
        print("  touch log: two-stage press log upgraded to three-stage (raw/mid/del)")
    elif old in s:
        assert s.count(old) == 1, "touchpad_read anchor not found/unique"
        s = s.replace(old, new)
        changed = True
        print("  touch log: three-stage press/release edges -> serial log")
    else:
        print("  touch log: anchor not found, SKIPPED")
    if changed:
        open(path, "w").write(s)


def _strip_touchcal_blocks(s):
    # Remove every TOUCHCAL correction stage a previous patcher run may
    # have installed in touchpad_read (v1/v2 inverse affine, v3 bilinear
    # residual stage, 0.9.11 OUTPOST_TOUCHCAL_OFF guard lines). The
    # block texts are this patcher's own constants, so exact-string
    # removal covers every shipped state; a span fallback handles a
    # marker that survives (e.g. a hand-edited header).
    # Returns (new_s, removed_anything).
    removed = False
    for guard in ("#ifndef OUTPOST_TOUCHCAL_OFF\n", "#endif // OUTPOST_TOUCHCAL_OFF\n"):
        if guard in s:
            s = s.replace(guard, "")
            removed = True
    clamp = """        if (ovlCx < 0)
            ovlCx = 0;
        else if (ovlCx > 319)
            ovlCx = 319;
        if (ovlCy < 0)
            ovlCy = 0;
        else if (ovlCy > 239)
            ovlCy = 239;
"""
    v2_tail = """        touchX = (uint16_t)(ovlCx + 0.5f);
        touchY = (uint16_t)(ovlCy + 0.5f);
    }
"""
    v1_head = """    // OUTPOST_PATCH_TOUCHCAL: undo the measured (0.55x + 110, 0.87y + 30)
    // landing field so the full raw range maps onto the full 320x240.
    {
        float ovlCx = ((float)touchX - 110.0f) / 0.55f;
        float ovlCy = ((float)touchY - 30.0f) / 0.87f;
"""
    v2_head = """    // OUTPOST_PATCH_TOUCHCAL v2 (0.9.7): undo the refined landing
    // field (0.589x + 109.3, 0.934y + 28.3) — v1 composed with the
    // residual field measured under the v1 map (see patcher notes).
    {
        float ovlCx = ((float)touchX - 109.3f) / 0.589f;
        float ovlCy = ((float)touchY - 28.3f) / 0.934f;
"""
    v3_block = """
    // OUTPOST_PATCH_TOUCHCAL v3 (0.9.9): bilinear residual stage on
    // top of v2 — fit + method in the patcher notes. Inverts the
    // residual field the 0.9.7 Touch Test measured under v2.
    {
        float ovlPx = (float)touchX, ovlPy = (float)touchY;
        float ovlAx = ovlPx, ovlAy = ovlPy;
        for (int ovlIt = 0; ovlIt < 2; ovlIt++) {
            float ovlU = ovlAx - 160.0f, ovlV = ovlAy - 122.0f;
            float ovlEx = -4.8333f - 0.05625f * ovlU + 0.007353f * ovlV + 0.000766f * ovlU * ovlV;
            float ovlEy = -3.8333f + 0.02500f * ovlU - 0.061275f * ovlV + 0.000123f * ovlU * ovlV;
            ovlAx = ovlPx - ovlEx;
            ovlAy = ovlPy - ovlEy;
        }
        if (ovlAx < 0)
            ovlAx = 0;
        else if (ovlAx > 319)
            ovlAx = 319;
        if (ovlAy < 0)
            ovlAy = 0;
        else if (ovlAy > 239)
            ovlAy = 239;
        touchX = (uint16_t)(ovlAx + 0.5f);
        touchY = (uint16_t)(ovlAy + 0.5f);
    }
"""
    for block in (v3_block, v2_head + clamp + v2_tail, v1_head + clamp + v2_tail):
        if block in s:
            s = s.replace(block, "")
            removed = True
    if "OUTPOST_PATCH_TOUCHCAL" in s:
        # Fallback: cut from the first TOUCHCAL marker line to the
        # touch log block, which follows it in every patched header.
        i = s.find("// OUTPOST_PATCH_TOUCHCAL")
        j = s.find("// OUTPOST_PATCH_TOUCHLOG", i)
        if i != -1 and j != -1:
            i = s.rfind("\n", 0, i) + 1
            j = s.rfind("\n", 0, j) + 1
            s = s[:i] + s[j:]
            removed = True
        else:
            print("  touch basemap: WARNING - TOUCHCAL marker survives strip, manual check needed")
    return s, removed


def patch_touch_basemap(path, install):
    # 0.9.12 moved the touch base map to the driver level and DELETED
    # the stacked screen-space correction stack (never extend it).
    # 0.9.14 replaces the 0.9.12 affine's constants AND shape.
    #
    # Why 0.9.12 was wrong: its axis-aligned fit was built from the
    # Touch Test's on-screen r= values, which are NOT chip raw for
    # the bottom/right cells (occluded photo reads compounded it), so
    # the fit only held inside the patch it was fitted from. Field
    # verdict: the deck stayed unusable — the whole physical right
    # column delivered negative Y that wrapped to uint16 65455+ in
    # LVGL.
    #
    # Ground truth (2026-10-30): a serial-log survey on T-Deck 1 —
    # this patcher's own three-stage press logging gives TRUE chip
    # raw for known physical taps. 12 (target -> raw) pairs: the 9
    # grid targets (columns x=48/160/272, rows y=52/118/184, target
    # centers from OutpostUI.cpp) plus repeat TL/C/BL taps from an
    # earlier capture, all mutually consistent. Decode: the GT911
    # reports in the panel's native PORTRAIT frame with axes
    # swapped — rawY encodes physical X (x=48 -> ry~47, 160 -> ~165,
    # 272 -> ~280) and rawX encodes physical Y inverted (y=52 ->
    # rx~184, 118 -> ~120, 184 -> ~57).
    #
    # Pipeline (LovyanGFX Panel_Device::convertRawXY, read in this
    # tree's source): the calibrate affine is applied to chip raw
    # FIRST (float math, truncated toward zero into int32), then the
    # rotation composition — for this env r=2 — flips both axes:
    # delivered = (319 - tx, 239 - ty). A host-side replica of
    # exactly that math reproduces every delivered point in the
    # survey logs from (raw + the 0.9.12 affine) EXACTLY (9/9),
    # which validates the replica the offline gate uses.
    #
    # Fit: least squares over all 12 pairs for the affine outputs
    # (319 - sx) and (239 - sy). Direct screen fit, for reference:
    #   sx =  0.015345*rx + 0.962737*ry + 0.9317
    #   sy = -1.038843*rx - 0.006087*ry + 243.9700
    # Installed affine {a0..a5} = {-0.015345, -0.962737, 318.0683,
    # 1.038843, 0.006087, -4.9700}. Offline gate at 0.9.14 build
    # time: all 12 recorded raws pushed through the replica land
    # within 7 px of their target per axis (worst: a repeat C tap —
    # the two C samples' raws themselves differ by 9 counts, i.e.
    # finger-placement noise, not fit error).
    #
    # A full 2x3 affine is REQUIRED: no axis-aligned map can express
    # the swap. The touch_cfg route cannot substitute — the cfg
    # ranges only feed LovyanGFX's default calibrate computation,
    # which an explicit setCalibrateAffine overwrites wholesale;
    # the rotation composition (offset_rotation) is untouched.
    #
    # install=True (t-deck-tft): strip + install the affine,
    # REPLACING any previously installed TOUCHBASE block — a stale
    # block must never silently survive a constants change.
    # install=False (diag + all other envs): strip only, including
    # any installed TOUCHBASE block — the diag keeps its uncorrected
    # baseline, and other boards are healed of the pre-0.9.12 leak
    # without gaining any T-Deck touch code.
    s = open(path).read()
    s, removed = _strip_touchcal_blocks(s)
    if removed:
        print("  touch basemap: legacy TOUCHCAL correction stack removed from touchpad_read")
    changed = removed
    block_re = re.compile(
        r"\n    // OUTPOST_PATCH_TOUCHBASE[^\n]*\n"
        r"(?:    // [^\n]*\n)*"
        r"    \{\n"
        r"        float ovlAffine\[6\] = \{[^}]*\};\n"
        r"        lgfx->panel\(\)->setCalibrateAffine\(ovlAffine\);\n"
        r"    \}\n")
    block = """
    // OUTPOST_PATCH_TOUCHBASE (0.9.14): GT911 base map — a single
    // LovyanGFX calibrate affine WITH CROSS TERMS. The chip reports
    // in the panel's native portrait frame (rawY encodes screen X;
    // rawX encodes screen Y, inverted). Least-squares fit over the
    // 12 (physical target -> chip raw) pairs of the 2026-10-30
    // serial survey; method + offline gate in patch_touch_basemap's
    // notes. Supersedes the 0.9.12 axis-aligned fit, which was
    // built from the Touch Test's on-screen r= stream — not raw.
    {
        float ovlAffine[6] = {-0.015345f, -0.962737f, 318.0683f, 1.038843f, 0.006087f, -4.9700f};
        lgfx->panel()->setCalibrateAffine(ovlAffine);
    }
"""
    if install:
        m = block_re.search(s)
        if m:
            if m.group(0) == block:
                print("  touch basemap: already installed (0.9.14 constants)")
            else:
                s = s[:m.start()] + block + s[m.end():]
                changed = True
                print("  touch basemap: previous TOUCHBASE block replaced with the 0.9.14 cross-term affine")
        else:
            assert "OUTPOST_PATCH_TOUCHBASE" not in s, \
                "TOUCHBASE marker present but block shape unrecognized - refusing to ship unknown constants"
            anchor = "    lgfx->init();\n"
            assert s.count(anchor) == 1, "init_lgfx lgfx->init() anchor not found/unique"
            s = s.replace(anchor, anchor + block)
            changed = True
            print("  touch basemap: fitted calibrate affine installed in init_lgfx")
    else:
        m = block_re.search(s)
        if m:
            s = s[:m.start()] + s[m.end():]
            changed = True
            print("  touch basemap: installed TOUCHBASE block removed (strip-only env)")
    if changed:
        open(path, "w").write(s)


def patch_focus_outline(path):
    # (15) "Kill the blue" (owner, 0.9.9): lv_display.c auto-inits the
    # LVGL default theme with PALETTE_BLUE as color_primary, and
    # lv_theme_default.c hangs styles.outline_primary (blue,
    # OUTLINE_WIDTH px, 50% opa) on buttons, tab buttons and other
    # widgets under LV_STATE_FOCUS_KEY. Trackball/encoder focus sets
    # FOCUS_KEY — a different state bit than the LV_STATE_FOCUSED our
    # UI styles zero — which is why the blue box survived every local
    # kill on 0.9.7. Zeroing the width in the theme's own style init
    # makes the outline undrawable for every widget on every screen;
    # the amber nav border (LV_STATE_FOCUSED) stays the one and only
    # focus highlight. outline_secondary (red, LV_STATE_EDITED) goes
    # too, same reasoning.
    if not os.path.isfile(path):
        print("  focus outline: lvgl theme file not found, SKIPPED")
        return
    s = open(path).read()
    if "OUTPOST_PATCH_NOFOCUSOUTLINE" in s:
        print("  focus outline: already patched")
        return
    old_p = "lv_style_set_outline_width(&theme->styles.outline_primary, OUTLINE_WIDTH);"
    old_s = "lv_style_set_outline_width(&theme->styles.outline_secondary, OUTLINE_WIDTH);"
    if old_p not in s or old_s not in s:
        print("  focus outline: anchors not found, SKIPPED")
        return
    s = s.replace(old_p, "lv_style_set_outline_width(&theme->styles.outline_primary, 0); "
                         "// OUTPOST_PATCH_NOFOCUSOUTLINE (0.9.9): no focus outline, ever")
    s = s.replace(old_s, "lv_style_set_outline_width(&theme->styles.outline_secondary, 0); "
                         "// OUTPOST_PATCH_NOFOCUSOUTLINE (0.9.9)")
    open(path, "w").write(s)
    print("  focus outline: theme outline widths zeroed (primary + secondary)")


def patch_touch_shim_log(path):
    # The bb_captouch shim in LGFX_T_DECK.h is only compiled under
    # CUSTOM_TOUCH_DRIVER (not set in the current env — the LovyanGFX
    # GT911 path above is live). Instrument it anyway so flipping that
    # define later keeps the same diagnostics.
    s = open(path).read()
    if "OUTPOST_PATCH_TOUCHLOG" in s:
        print("  touch shim log: already patched")
        return
    old = """        if (bbct.getSamples(&ti)) {
            *touchX = ti.x[0];
            *touchY = ti.y[0] - 90;
            return true;
        }
        return false;"""
    new = """        // OUTPOST_PATCH_TOUCHLOG: press/release edges, raw + shifted coords
        static bool ovlBbWasDown = false;
        if (bbct.getSamples(&ti)) {
            *touchX = ti.x[0];
            *touchY = ti.y[0] - 90;
            if (!ovlBbWasDown) {
                ovlBbWasDown = true;
                ILOG_DEBUG("Outpost touch(bb) PRESS raw x=%d y=%d -> x=%d y=%d", (int)ti.x[0], (int)ti.y[0],
                           (int)*touchX, (int)*touchY);
            }
            return true;
        }
        if (ovlBbWasDown) {
            ovlBbWasDown = false;
            ILOG_DEBUG("Outpost touch(bb) RELEASE");
        }
        return false;"""
    if old not in s:
        print("  touch shim log: anchor not found, SKIPPED")
        return
    s = s.replace(old, new)
    open(path, "w").write(s)
    print("  touch shim log: press/release edges -> serial log")


def patch_encoder_log(path):
    # The T-Deck trackball (INPUTDRIVER_ENCODER_TYPE=3) is consumed by this
    # driver's LVGL indev read callback — the live key/trackball path in
    # this build. Actions are already rate-limited to ~4/s by the driver,
    # so one log line per action is safe.
    s = open(path).read()
    if "OUTPOST_PATCH_INPUTLOG" in s:
        print("  encoder log: already patched")
        return
    old = """            if (action == TB_ACTION_PRESSED) {
                data->key = LV_KEY_ENTER;
                data->state = LV_INDEV_STATE_PRESSED;
            } else if (action == TB_ACTION_UP) {
                data->enc_diff = -1;
            } else if (action == TB_ACTION_DOWN) {
                data->enc_diff = 1;
            } else if (action == TB_ACTION_LEFT) {
                data->key = LV_KEY_DOWN; // slider widget reacts on UP/DOWN
                data->state = LV_INDEV_STATE_PRESSED;
            } else if (action == TB_ACTION_RIGHT) {
                data->key = LV_KEY_UP; // slider widget reacts on UP/DOWN
                data->state = LV_INDEV_STATE_PRESSED;
            }"""
    new = """            // OUTPOST_PATCH_INPUTLOG: log every trackball action LVGL consumes
            if (action == TB_ACTION_PRESSED) {
                ILOG_DEBUG("Outpost trackball PRESS");
                data->key = LV_KEY_ENTER;
                data->state = LV_INDEV_STATE_PRESSED;
            } else if (action == TB_ACTION_UP) {
                ILOG_DEBUG("Outpost trackball UP");
                data->enc_diff = -1;
            } else if (action == TB_ACTION_DOWN) {
                ILOG_DEBUG("Outpost trackball DOWN");
                data->enc_diff = 1;
            } else if (action == TB_ACTION_LEFT) {
                ILOG_DEBUG("Outpost trackball LEFT");
                data->key = LV_KEY_DOWN; // slider widget reacts on UP/DOWN
                data->state = LV_INDEV_STATE_PRESSED;
            } else if (action == TB_ACTION_RIGHT) {
                ILOG_DEBUG("Outpost trackball RIGHT");
                data->key = LV_KEY_UP; // slider widget reacts on UP/DOWN
                data->state = LV_INDEV_STATE_PRESSED;
            }"""
    assert s.count(old) == 1, "encoder_read anchor not found/unique"
    s = s.replace(old, new)
    open(path, "w").write(s)
    print("  encoder log: trackball actions -> serial log")


def patch_broker_log(path):
    # InputBroker::handleInputEvent is the main firmware's input choke
    # point. In this COLOR-display build its physical sources (trackball,
    # encoder, card keyboard) are never created — input rides the
    # device-ui LVGL drivers instead — but injected/API events still pass
    # through here, so log them for completeness. Non-fatal if the anchor
    # moves: this is a diagnostic nicety, not a functional patch.
    if not os.path.isfile(path):
        print("  broker log: InputBroker.cpp not found, SKIPPED")
        return
    s = open(path).read()
    if "OUTPOST_PATCH_INPUTLOG" in s:
        print("  broker log: already patched")
        return
    old = """int InputBroker::handleInputEvent(const InputEvent *event)
{
"""
    new = """int InputBroker::handleInputEvent(const InputEvent *event)
{
    // OUTPOST_PATCH_INPUTLOG: serial-log broker input events
    if (event && event->inputEvent != INPUT_BROKER_NONE)
        LOG_DEBUG("Outpost input event src=%s code=%d kbchar=0x%02x", event->source ? event->source : "?",
                  (int)event->inputEvent, event->kbchar);
"""
    if old not in s:
        print("  broker log: anchor not found, SKIPPED")
        return
    s = s.replace(old, new, 1)
    open(path, "w").write(s)
    print("  broker log: handleInputEvent logs events")


BOOT4_HELPERS = '''
// OUTPOST_PATCH_BOOT4: boot-lockup animation helpers. The opa exec
// writes the LVGL style opacity; the scale exec drives the container's
// uniform transform scale (9.3 splits it into scale_x / scale_y).
static void ovlBootSetOpa(void *o, int32_t v)
{
    lv_obj_set_style_opa((lv_obj_t *)o, (lv_opa_t)v, LV_PART_MAIN | LV_STATE_DEFAULT);
}
static void ovlBootSetScale(void *o, int32_t v)
{
    lv_obj_set_style_transform_scale_x((lv_obj_t *)o, v, LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_transform_scale_y((lv_obj_t *)o, v, LV_PART_MAIN | LV_STATE_DEFAULT);
}
static lv_obj_t *ovlBootArcIn = NULL;
static lv_obj_t *ovlBootArcOut = NULL;
static lv_obj_t *ovlBootMeshnet = NULL;
static lv_obj_t *ovlBootTopo = NULL;
extern const lv_image_dsc_t img_outpost_boot_arc_in_image;
extern const lv_image_dsc_t img_outpost_boot_arc_out_image;
extern const lv_image_dsc_t img_outpost_boot_topo_image;

'''

BOOT4_SETUP = '''
    /* OUTPOST_PATCH_BOOT4 + OUTPOST_PATCH_BOOT4_TOPO: animated boot
       sequence (final design approved 2026-11-08). Pure black; the
       amber Area 51 topo field (fullscreen, behind everything) fades
       IN and holds; as it fades OUT the emblem crossfades IN -- the
       mark's fade starts midway through the topo's fade-out and
       completes as the topo reaches zero. The emblem (the base image
       in objects.boot_logo) sits in a transparent container with the
       two signal-arc layers stacked on top; the wordmark lines then
       fade in staggered -- OUTPOST, MESHNET (recreated here; the
       BOOT3 block is gone, so this handle is the live one), the
       version LAST. After the intro only the arcs keep pulsing; the
       final frame holds until the takeover loads Home. The hidden
       stock overlays are re-foregrounded so the reboot panel still
       covers the emblem. */
    {
        ovlBootTopo = lv_img_create(objects.boot_screen);
        lv_img_set_src(ovlBootTopo, &img_outpost_boot_topo_image);
        lv_obj_set_pos(ovlBootTopo, 0, 0);
        lv_obj_move_to_index(ovlBootTopo, 0);
        lv_obj_t *cont = lv_obj_create(objects.boot_screen);
        lv_obj_set_pos(cont, 0, 8);
        lv_obj_set_size(cont, 184, 132);
        lv_obj_set_style_align(cont, LV_ALIGN_TOP_MID, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_bg_opa(cont, LV_OPA_TRANSP, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_border_width(cont, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_pad_all(cont, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_radius(cont, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_clear_flag(cont, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_transform_pivot_x(cont, 92, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_transform_pivot_y(cont, 66, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_parent(objects.boot_logo, cont);
        lv_obj_set_pos(objects.boot_logo, 0, 0);
        lv_obj_set_style_align(objects.boot_logo, LV_ALIGN_TOP_LEFT, LV_PART_MAIN | LV_STATE_DEFAULT);
        ovlBootArcIn = lv_img_create(cont);
        lv_img_set_src(ovlBootArcIn, &img_outpost_boot_arc_in_image);
        lv_obj_set_pos(ovlBootArcIn, 0, 0);
        ovlBootArcOut = lv_img_create(cont);
        lv_img_set_src(ovlBootArcOut, &img_outpost_boot_arc_out_image);
        lv_obj_set_pos(ovlBootArcOut, 0, 0);
        ovlBootMeshnet = lv_label_create(objects.boot_screen);
        lv_obj_set_pos(ovlBootMeshnet, 0, 184);
        lv_obj_set_size(ovlBootMeshnet, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_label_set_text(ovlBootMeshnet, "MESHNET");
        lv_obj_set_style_align(ovlBootMeshnet, LV_ALIGN_TOP_MID, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_text_font(ovlBootMeshnet, &lv_font_montserrat_14, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_text_letter_space(ovlBootMeshnet, 6, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_text_color(ovlBootMeshnet, lv_color_hex(0xffF7AA25), LV_PART_MAIN | LV_STATE_DEFAULT); /* OUTPOST_PATCH_BOOT5: logo amber F7AA25 */
        if (objects.reboot_panel)
            lv_obj_move_foreground(objects.reboot_panel);
        if (objects.bluetooth_button)
            lv_obj_move_foreground(objects.bluetooth_button);
        // Intro start states: everything invisible; the anims below
        // bring each element in exactly once.
        lv_obj_set_style_opa(ovlBootTopo, LV_OPA_TRANSP, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_opa(cont, LV_OPA_TRANSP, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_opa(ovlBootArcIn, LV_OPA_TRANSP, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_opa(ovlBootArcOut, LV_OPA_TRANSP, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_opa(objects.meshtastic_url, LV_OPA_TRANSP, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_opa(ovlBootMeshnet, LV_OPA_TRANSP, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_opa(objects.firmware_label, LV_OPA_TRANSP, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_anim_t a;
        // Topo field: fade in, hold, fade out (0.1s..3.25s).
        lv_anim_init(&a);
        lv_anim_set_var(&a, ovlBootTopo);
        lv_anim_set_exec_cb(&a, ovlBootSetOpa);
        lv_anim_set_values(&a, 0, 255);
        lv_anim_set_duration(&a, 1150);
        lv_anim_set_delay(&a, 100);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
        lv_anim_start(&a);
        lv_anim_init(&a);
        lv_anim_set_var(&a, ovlBootTopo);
        lv_anim_set_exec_cb(&a, ovlBootSetOpa);
        lv_anim_set_values(&a, 255, 0);
        lv_anim_set_duration(&a, 1150);
        lv_anim_set_delay(&a, 2100);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
        lv_anim_start(&a);
        // Emblem: crossfade in over the second half of the topo's
        // fade-out (2.675s..3.25s) + slight grow, once. Intro ends
        // at 4.5s when the version lands; the frame then holds.
        lv_anim_init(&a);
        lv_anim_set_var(&a, cont);
        lv_anim_set_exec_cb(&a, ovlBootSetOpa);
        lv_anim_set_values(&a, 0, 255);
        lv_anim_set_duration(&a, 575);
        lv_anim_set_delay(&a, 2675);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_start(&a);
        lv_anim_init(&a);
        lv_anim_set_var(&a, cont);
        lv_anim_set_exec_cb(&a, ovlBootSetScale);
        lv_anim_set_values(&a, 242, 256);
        lv_anim_set_duration(&a, 575);
        lv_anim_set_delay(&a, 2675);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_start(&a);
        // Signal arcs: pulse forever -- inner leads, outer follows.
        lv_anim_init(&a);
        lv_anim_set_var(&a, ovlBootArcIn);
        lv_anim_set_exec_cb(&a, ovlBootSetOpa);
        lv_anim_set_values(&a, 60, 255);
        lv_anim_set_duration(&a, 600);
        lv_anim_set_reverse_duration(&a, 600);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
        lv_anim_set_delay(&a, 3250);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
        lv_anim_start(&a);
        lv_anim_init(&a);
        lv_anim_set_var(&a, ovlBootArcOut);
        lv_anim_set_exec_cb(&a, ovlBootSetOpa);
        lv_anim_set_values(&a, 60, 255);
        lv_anim_set_duration(&a, 600);
        lv_anim_set_reverse_duration(&a, 600);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
        lv_anim_set_delay(&a, 3550);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
        lv_anim_start(&a);
        // Wordmark: OUTPOST, then MESHNET, then the version -- last.
        lv_anim_init(&a);
        lv_anim_set_var(&a, objects.meshtastic_url);
        lv_anim_set_exec_cb(&a, ovlBootSetOpa);
        lv_anim_set_values(&a, 0, 255);
        lv_anim_set_duration(&a, 475);
        lv_anim_set_delay(&a, 3350);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_start(&a);
        lv_anim_init(&a);
        lv_anim_set_var(&a, ovlBootMeshnet);
        lv_anim_set_exec_cb(&a, ovlBootSetOpa);
        lv_anim_set_values(&a, 0, 255);
        lv_anim_set_duration(&a, 475);
        lv_anim_set_delay(&a, 3650);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_start(&a);
        lv_anim_init(&a);
        lv_anim_set_var(&a, objects.firmware_label);
        lv_anim_set_exec_cb(&a, ovlBootSetOpa);
        lv_anim_set_values(&a, 0, 255);
        lv_anim_set_duration(&a, 475);
        lv_anim_set_delay(&a, 4025);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_start(&a);
    }
'''


def patch_boot4(path):
    # BOOT4 (0.9.21): animated lockup on BOOT3's output. Geometry on
    # the 320x240 screen, all elements TOP_MID unless noted (fonts'
    # line heights: montserrat_28 lh 30, _14 lh 16, _12 lh 15):
    #   emblem container (0, 8) 184x132  -> y 8..140,   center (160, 74)
    #   OUTPOST  TOP_MID (0, 148)        -> y 148..178
    #   MESHNET  TOP_MID (0, 184)        -> y 184..200
    #   version  BOTTOM_MID (0, -6)      -> y 219..234 (grey, _12)
    s = open(path).read()
    if "OUTPOST_PATCH_BOOT4" in s:
        print("  boot4: already patched")
        return
    start, end = _boot_fn_body(s)
    body = s[start:end]

    # --- drop BOOT3's MESHNET block (BOOT4 recreates the label) ---
    mi = body.find("// OutpostMeshnetLabel")
    assert mi >= 0, "BOOT3 meshnet block not found (run patch_boot3 first)"
    ms = body.rfind("        {\n", 0, mi)
    me = body.find("        }\n", mi)
    assert ms >= 0 and me > mi, "meshnet block span not found"
    body = body[:ms] + body[me + len("        }\n"):]

    # --- OUTPOST title: all white, tracked, y 164 -> 148 ---
    i, j = _boot_block(body, "// MeshtasticUrl", "// FirmwareLabel")
    blk = body[i:j]
    amber = "lv_obj_set_style_text_color(obj, lv_color_hex(0xffFFB300), LV_PART_MAIN | LV_STATE_DEFAULT);"
    assert blk.count(amber) == 1, "boot title amber line not unique"
    blk = blk.replace(amber, "lv_obj_set_style_text_color(obj, lv_color_hex(0xffFFFFFF), LV_PART_MAIN | LV_STATE_DEFAULT); /* OUTPOST_PATCH_BOOT4: OUTPOST is all white */")
    font_anchor = "lv_obj_set_style_text_font(obj, &lv_font_montserrat_28, LV_PART_MAIN | LV_STATE_DEFAULT); /* OUTPOST_PATCH_BOOT3 */"
    assert blk.count(font_anchor) == 1, "boot title font anchor not unique"
    blk = blk.replace(font_anchor, font_anchor +
                      "\n            lv_obj_set_style_text_letter_space(obj, 8, LV_PART_MAIN | LV_STATE_DEFAULT); /* OUTPOST_PATCH_BOOT4 */")
    blk = _set_pos(blk, "lv_obj_set_pos(obj, 0, 148); /* OUTPOST_PATCH_BOOT4: TOP_MID -- emblem ends 140, title 148..178 */")
    body = body[:i] + blk + body[j:]

    # --- version: montserrat_12, muted grey, still bottom + last ---
    i, j = _boot_block(body, "// FirmwareLabel", "// bootLogo\n")
    blk = body[i:j]
    assert blk.count("0xffffffff") == 1, "boot version white anchor not unique"
    blk = blk.replace("lv_color_hex(0xffffffff)",
                      "lv_color_hex(0xff8e8e8e) /* OUTPOST_PATCH_BOOT4: muted grey */")
    align_anchor = "lv_obj_set_style_align(obj, LV_ALIGN_BOTTOM_MID, LV_PART_MAIN | LV_STATE_DEFAULT);"
    assert blk.count(align_anchor) == 1, "firmware label align anchor not unique"
    blk = blk.replace(align_anchor, align_anchor +
                      "\n            lv_obj_set_style_text_font(obj, &lv_font_montserrat_12, LV_PART_MAIN | LV_STATE_DEFAULT); /* OUTPOST_PATCH_BOOT4 */")
    body = body[:i] + blk + body[j:]

    # --- emblem: y 2 -> 8 (its BOOT4 container carries the motion) ---
    i, j = _boot_block(body, "// bootLogo\n", "// bluetoothButton")
    blk = body[i:j]
    blk = _set_pos(blk, "lv_obj_set_pos(obj, 0, 8); /* OUTPOST_PATCH_BOOT4: TOP_MID -- 184x132 emblem spans 8..140 */")
    body = body[:i] + blk + body[j:]

    # --- hold-target button follows the emblem ---
    i, j = _boot_block(body, "// bootLogoButton", "// MeshtasticUrl")
    blk = body[i:j]
    blk = _set_pos(blk, "lv_obj_set_pos(obj, 0, 14); /* OUTPOST_PATCH_BOOT4: 184x120 target centered on the emblem (center 74) */")
    assert blk.count("lv_obj_set_size(obj, 160, 120);") == 1, "boot button size anchor not unique"
    blk = blk.replace("lv_obj_set_size(obj, 160, 120);", "lv_obj_set_size(obj, 184, 120); /* OUTPOST_PATCH_BOOT4 */")
    body = body[:i] + blk + body[j:]

    # --- helpers above the function, setup at its end ---
    body = BOOT4_HELPERS + body
    fi = body.rfind("}")
    assert fi > 0, "boot function closing brace not found"
    body = body[:fi] + BOOT4_SETUP + body[fi:]

    s = s[:start] + body + s[end:]
    open(path, "w").write(s)
    print("  boot4: animated lockup (bare mark, white OUTPOST, grey version, pulsing arcs)")


TOPO_CREATE = '''        ovlBootTopo = lv_img_create(objects.boot_screen); /* OUTPOST_PATCH_BOOT4_TOPO */
        lv_img_set_src(ovlBootTopo, &img_outpost_boot_topo_image);
        lv_obj_set_pos(ovlBootTopo, 0, 0);
        lv_obj_move_to_index(ovlBootTopo, 0);
'''

TOPO_ANIMS = '''
        // Topo field: fade in, hold, fade out (0.1s..3.25s); the
        // emblem's retimed fade (above) crossfades over its second
        // half. OUTPOST_PATCH_BOOT4_TOPO.
        lv_anim_init(&a);
        lv_anim_set_var(&a, ovlBootTopo);
        lv_anim_set_exec_cb(&a, ovlBootSetOpa);
        lv_anim_set_values(&a, 0, 255);
        lv_anim_set_duration(&a, 1150);
        lv_anim_set_delay(&a, 100);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
        lv_anim_start(&a);
        lv_anim_init(&a);
        lv_anim_set_var(&a, ovlBootTopo);
        lv_anim_set_exec_cb(&a, ovlBootSetOpa);
        lv_anim_set_values(&a, 255, 0);
        lv_anim_set_duration(&a, 1150);
        lv_anim_set_delay(&a, 2100);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
        lv_anim_start(&a);'''


def patch_boot4_topo(path):
    # BOOT4_TOPO (0.9.21, revised design approved 2026-11-08 15:42):
    # upgrades a tree carrying the ORIGINAL BOOT4 (mark-first intro)
    # to the final sequence -- black, amber Area 51 topo fades in and
    # holds, topo fades out while the mark crossfades in over the
    # second half of the fade-out, then OUTPOST / MESHNET / version.
    # Fresh trees get the final design straight from patch_boot4
    # (which carries this marker) and skip here.
    s = open(path).read()
    if "OUTPOST_PATCH_BOOT4_TOPO" in s:
        print("  boot4 topo: already patched")
        return
    if "OUTPOST_PATCH_BOOT4" not in s:
        print("  boot4 topo: BOOT4 not present, skipping")
        return
    # helpers: topo object handle + image descriptor
    anchor = "static lv_obj_t *ovlBootMeshnet = NULL;"
    assert s.count(anchor) == 1, "boot4 meshnet static anchor not unique"
    s = s.replace(anchor, anchor + "\nstatic lv_obj_t *ovlBootTopo = NULL;")
    anchor = "extern const lv_image_dsc_t img_outpost_boot_arc_out_image;"
    assert s.count(anchor) == 1, "boot4 arc-out extern anchor not unique"
    s = s.replace(anchor, anchor + "\nextern const lv_image_dsc_t img_outpost_boot_topo_image;")
    # setup block surgery, scoped to the boot function
    start, end = _boot_fn_body(s)
    body = s[start:end]
    anchor = "        lv_obj_t *cont = lv_obj_create(objects.boot_screen);"
    assert body.count(anchor) == 1, "boot4 container anchor not unique"
    body = body.replace(anchor, TOPO_CREATE + anchor)
    anchor = "        lv_obj_set_style_opa(cont, LV_OPA_TRANSP, LV_PART_MAIN | LV_STATE_DEFAULT);"
    assert body.count(anchor) == 1, "boot4 container start-state anchor not unique"
    body = body.replace(anchor, "        lv_obj_set_style_opa(ovlBootTopo, LV_OPA_TRANSP, LV_PART_MAIN | LV_STATE_DEFAULT);\n" + anchor)
    # retime: emblem crossfades over the second half of the topo
    # fade-out (2.8s..3.4s); arcs start once the mark is fully in;
    # wordmark + version shift behind the crossfade.
    swaps = [
        ("lv_anim_set_values(&a, 0, 255);\n        lv_anim_set_duration(&a, 550);",
         "lv_anim_set_values(&a, 0, 255);\n        lv_anim_set_duration(&a, 575);\n        lv_anim_set_delay(&a, 2675);"),
        ("lv_anim_set_values(&a, 242, 256);\n        lv_anim_set_duration(&a, 550);",
         "lv_anim_set_values(&a, 242, 256);\n        lv_anim_set_duration(&a, 575);\n        lv_anim_set_delay(&a, 2675);"),
        ("lv_anim_set_delay(&a, 500);", "lv_anim_set_delay(&a, 3250);"),
        ("lv_anim_set_delay(&a, 800);", "lv_anim_set_delay(&a, 3550);"),
        ("lv_anim_set_delay(&a, 400);", "lv_anim_set_delay(&a, 3350);"),
        ("lv_anim_set_delay(&a, 700);", "lv_anim_set_delay(&a, 3650);"),
        ("lv_anim_set_delay(&a, 1100);", "lv_anim_set_delay(&a, 4025);"),
        ("lv_anim_set_duration(&a, 500);\n        lv_anim_set_delay(&a, 3350);",
         "lv_anim_set_duration(&a, 475);\n        lv_anim_set_delay(&a, 3350);"),
        ("lv_anim_set_duration(&a, 500);\n        lv_anim_set_delay(&a, 3650);",
         "lv_anim_set_duration(&a, 475);\n        lv_anim_set_delay(&a, 3650);"),
        ("lv_anim_set_duration(&a, 500);\n        lv_anim_set_delay(&a, 4025);",
         "lv_anim_set_duration(&a, 475);\n        lv_anim_set_delay(&a, 4025);"),
    ]
    for old, new in swaps:
        assert body.count(old) == 1, "boot4 retime anchor not unique: %r" % old
        body = body.replace(old, new)
    # topo anims go last in the setup block (delays govern the show)
    li = body.rfind("lv_anim_start(&a);")
    assert li > 0, "boot4 last anim anchor not found"
    le = li + len("lv_anim_start(&a);")
    body = body[:le] + TOPO_ANIMS + body[le:]
    s = s[:start] + body + s[end:]
    open(path, "w").write(s)
    print("  boot4 topo: sequence upgraded (topo in, crossfade to mark, words, version)")



def patch_boot5(path):
    # BOOT5 (0.9.22): emblem refresh — the MESHNET label takes the
    # final logo amber (0xffF7AA25) in place of BOOT4's 0xffFFB300.
    # The three emblem layer images are swapped by patch_image_v
    # under the same BOOT5 marker (see main()); fresh trees already
    # carry the new color (and this marker) from BOOT4_SETUP.
    s = open(path).read()
    if "OUTPOST_PATCH_BOOT5" in s:
        print("  boot5: already patched")
        return
    if "OUTPOST_PATCH_BOOT4" not in s:
        print("  boot5: BOOT4 not present, skipping")
        return
    old = "lv_obj_set_style_text_color(ovlBootMeshnet, lv_color_hex(0xffFFB300), LV_PART_MAIN | LV_STATE_DEFAULT);"
    assert s.count(old) == 1, "boot5 meshnet color anchor not unique"
    new = ("lv_obj_set_style_text_color(ovlBootMeshnet, lv_color_hex(0xffF7AA25), LV_PART_MAIN | LV_STATE_DEFAULT);"
           " /* OUTPOST_PATCH_BOOT5: logo amber F7AA25 */")
    s = s.replace(old, new)
    open(path, "w").write(s)
    print("  boot5: MESHNET label in logo amber F7AA25")


def patch_boot6(path):
    # BOOT7 (0.9.31) supersedes BOOT6 (0.9.28): boot-splash centering on
    # non-320x240 panels. BOOT6 applied its uniform scale + centering
    # ONCE (a static flag) at the top of the BOOT4 tick block — but
    # create_screen_boot_screen() can run again (init_screens rebuilds
    # the screens), replacing objects.boot_screen with a fresh object
    # that never gets the transform: the splash then renders shifted
    # with the wordmark clipped at the stage edge (field photo,
    # 2026-11-18, on a build whose binary verifiably contained BOOT6).
    # BOOT7 tracks the OBJECT the transform was applied to and
    # re-applies whenever a new boot screen object appears. Uniform
    # min-axis scale (never squeezed); no-op when the panel is 320x240.
    s = open(path).read()
    if "OUTPOST_PATCH_BOOT7" in s:
        print("  boot7: already patched")
        return
    if "OUTPOST_PATCH_BOOT4" not in s:
        print("  boot7: BOOT4 not present, skipping")
        return
    new_block = """    /* OUTPOST_PATCH_BOOT7: center the 320x240-authored boot stage on
       larger panels (uniform scale, never squeezed; no-op at 320x240).
       0.9.31: re-applies whenever the boot screen object is recreated —
       BOOT6's one-time static lost the transform on rebuild. */
    {
        static lv_obj_t *ovlBootAppliedTo = NULL;
        if (objects.boot_screen && objects.boot_screen != ovlBootAppliedTo) {
            ovlBootAppliedTo = objects.boot_screen;
            lv_coord_t ovlDw = lv_display_get_horizontal_resolution(NULL);
            lv_coord_t ovlDh = lv_display_get_vertical_resolution(NULL);
            if (ovlDw > 0 && ovlDh > 0 && (ovlDw != 320 || ovlDh != 240)) {
                int32_t ovlSx = (int32_t)ovlDw * 256 / 320;
                int32_t ovlSy = (int32_t)ovlDh * 256 / 240;
                int32_t ovlSc = ovlSx < ovlSy ? ovlSx : ovlSy;
                lv_obj_set_style_transform_scale(objects.boot_screen, ovlSc, LV_PART_MAIN | LV_STATE_DEFAULT);
                lv_obj_set_style_transform_pivot_x(objects.boot_screen, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                lv_obj_set_style_transform_pivot_y(objects.boot_screen, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                lv_obj_set_pos(objects.boot_screen, (ovlDw - 320 * ovlSc / 256) / 2,
                               (ovlDh - 240 * ovlSc / 256) / 2);
            }
        }
    }
"""
    anchor = "    {\n        ovlBootTopo = lv_img_create(objects.boot_screen);"
    if "OUTPOST_PATCH_BOOT6" in s:
        start = s.index("    /* OUTPOST_PATCH_BOOT6")
        end = s.index(anchor)
        assert start < end, "boot7 upgrade span inverted"
        s = s[:start] + new_block + s[end:]
    else:
        assert s.count(anchor) == 1, "boot7 tick-block anchor not unique"
        s = s.replace(anchor, new_block + anchor)
    open(path, "w").write(s)
    print("  boot7: boot stage centers on larger panels, re-applied on rebuild")

def patch_gsod_diag(path):
    # DIAG928 (0.9.28, GSOD instrumentation — DIAGNOSTIC ONLY): bracket
    # the LGFX powersave entry/wake calls in the serial log. The
    # T-Deck green-screen deaths leave the panel in its idle mode
    # after a screen-off; these markers, with the dual heartbeats in
    # the Outpost UI/module, show whether a death sits inside the
    # powersave path and which task wedged. No behavior change.
    s = open(path).read()
    if "DIAG928" in s:
        print("  gsod diag: already patched")
        return
    n_on = s.count("lgfx->powerSaveOn();")
    n_off = s.count("lgfx->powerSaveOff();")
    assert n_on >= 1 and n_off >= 1, "gsod diag anchors missing"
    s = s.replace("lgfx->powerSaveOn();",
                  'lgfx->powerSaveOn(); ILOG_INFO("DIAG928 powersave on");')
    s = s.replace("lgfx->powerSaveOff();",
                  'lgfx->powerSaveOff(); ILOG_INFO("DIAG928 powersave off");')
    open(path, "w").write(s)
    print("  gsod diag: powersave brackets on %d on / %d off sites" % (n_on, n_off))


def patch_view_boot4(path):
    # BOOT4: the boot version stamp gains the "v" prefix the approved
    # lockup shows ("v0.9.21", small grey, appearing last).
    s = open(path).read()
    if "OUTPOST_PATCH_BOOT4" in s:
        print("  view boot4: already patched")
        return
    old = ("    // it (160 > 240/2 always fires). Just stamp the version.\n"
           "    lv_label_set_text(objects.firmware_label, OUTPOST_VERSION);")
    assert s.count(old) == 1, "view boot3 stamp anchor not found/unique"
    new = ("    // it (160 > 240/2 always fires). Just stamp the version.\n"
           "    // OUTPOST_PATCH_BOOT4: the lockup shows \"v<version>\".\n"
           "    static char ovlBootVer[24];\n"
           "    lv_snprintf(ovlBootVer, sizeof(ovlBootVer), \"v%s\", OUTPOST_VERSION);\n"
           "    lv_label_set_text(objects.firmware_label, ovlBootVer);")
    s = s.replace(old, new)
    open(path, "w").write(s)
    print("  view boot4: version stamp is v-prefixed")


def main(scons_env=None):
    # Env resolution, in order: (1) the PlatformIO project env, handed in
    # by the SCons entry point at the bottom of this file (Import("env"));
    # (2) a bare SCons DefaultEnvironment (legacy path); (3) the
    # OUTPOST_FW / OUTPOST_ENV variables, for standalone manual runs.
    project_dir = env_name = None
    if scons_env is not None:
        try:
            project_dir = scons_env["PROJECT_DIR"]
            env_name = scons_env["PIOENV"]
        except Exception:
            project_dir = env_name = None
    if project_dir is None:
        try:
            from SCons.Script import DefaultEnvironment
            denv = DefaultEnvironment()
            project_dir = denv["PROJECT_DIR"]
            env_name = denv["PIOENV"]
        except Exception:
            project_dir = os.environ.get("OUTPOST_FW",
                                         os.path.expanduser("~/workspace/OUTPOST/firmware/meshtastic-firmware"))
            env_name = os.environ.get("OUTPOST_ENV", "t-deck-tft")
    lib = os.path.join(project_dir, ".pio", "libdeps", env_name, "meshtastic-device-ui")
    if not os.path.isdir(lib):
        print("outpost-deviceui-patch: lib not installed yet at %s — skipping" % lib)
        return 0
    print("outpost-deviceui-patch: patching %s" % lib)
    patch_themes(os.path.join(lib, "source/graphics/TFT/Themes.cpp"))
    patch_theme_red(os.path.join(lib, "source/graphics/TFT/Themes.cpp"))
    patch_style_bases(os.path.join(lib, "generated/ui_320x240/styles.c"))
    patch_banner_header(os.path.join(lib, "include/graphics/view/TFT/TFTView_320x240.h"))
    patch_takeover_header(os.path.join(lib, "include/graphics/view/TFT/TFTView_320x240.h"))
    patch_main_screen_accessor(os.path.join(lib, "source/graphics/TFT/TFTView_320x240.cpp"))
    patch_takeover(os.path.join(lib, "source/graphics/TFT/TFTView_320x240.cpp"))
    patch_takeover_wake(os.path.join(lib, "source/graphics/TFT/TFTView_320x240.cpp"))
    patch_channel_badge(os.path.join(lib, "source/graphics/TFT/TFTView_320x240.cpp"))
    patch_boot_version(os.path.join(lib, "source/graphics/TFT/TFTView_320x240.cpp"))
    patch_image_v(os.path.join(lib, "generated/ui_320x240/ui_image_meshtastic_boot_logo_image.c"),
                  os.path.join(project_dir, "bin", "outpost-boot-logo.c"), "OUTPOST_PATCH_BOOT5", "boot logo (BOOT5 final mark)")
    patch_image_v(os.path.join(lib, "generated/ui_320x240/ui_image_outpost_boot_arc_in_image.c"),
                  os.path.join(project_dir, "bin", "outpost-boot-arc-in.c"), "OUTPOST_PATCH_BOOT5", "boot arc inner")
    patch_image_v(os.path.join(lib, "generated/ui_320x240/ui_image_outpost_boot_arc_out_image.c"),
                  os.path.join(project_dir, "bin", "outpost-boot-arc-out.c"), "OUTPOST_PATCH_BOOT5", "boot arc outer")
    patch_image_v(os.path.join(lib, "generated/ui_320x240/ui_image_outpost_boot_topo_image.c"),
                  os.path.join(project_dir, "bin", "outpost-boot-topo.c"), "OUTPOST_PATCH_BOOT4", "boot topo field")
    patch_image(os.path.join(lib, "generated/ui_320x240/ui_image_meshtastic_logo_image.c"),
                os.path.join(project_dir, "bin", "outpost-header-logo.c"), "header logo")
    patch_header_rebrand(os.path.join(lib, "generated/ui_320x240/screens.c"))
    patch_boot_redesign(os.path.join(lib, "generated/ui_320x240/screens.c"))
    patch_boot3(os.path.join(lib, "generated/ui_320x240/screens.c"))
    patch_boot4(os.path.join(lib, "generated/ui_320x240/screens.c"))
    patch_boot4_topo(os.path.join(lib, "generated/ui_320x240/screens.c"))
    patch_boot5(os.path.join(lib, "generated/ui_320x240/screens.c"))
    patch_boot6(os.path.join(lib, "generated/ui_320x240/screens.c"))
    patch_view_boot3(os.path.join(lib, "source/graphics/TFT/TFTView_320x240.cpp"))
    patch_view_boot4(os.path.join(lib, "source/graphics/TFT/TFTView_320x240.cpp"))
    patch_lv_conf(os.path.join(lib, "include/lv_conf.h"))
    patch_lv_conf_12(os.path.join(lib, "include/lv_conf.h"))
    # The two LGFX_T_DECK.h steps (GT911 touch rotation, bb_captouch shim
    # logging) describe the T-Deck's panel only — skip them for any other
    # env (e.g. the SenseCAP Indicator reskin), whose driver header must
    # stay exactly as upstream ships it.
    if env_name in ("t-deck-tft", "t-deck-tft-diag"):
        patch_touch_rotation(os.path.join(lib, "include/graphics/LGFX/LGFX_T_DECK.h"))
    else:
        print("  touch rotation: skipped (not a T-Deck env)")
    # Touch patches are T-Deck envs only (pre-0.9.12 they applied
    # unconditionally and leaked the T-Deck correction stack into
    # every board's build). Base map BEFORE the touch log: the log's
    # mid-stage snapshot locals anchor on the getTouch #endif, which
    # the legacy-stack strip leaves untouched. The diag env strips to
    # the uncorrected baseline and installs nothing; other envs get
    # the strip only (healing) and no touch patches at all.
    lgfx_driver_h = os.path.join(lib, "include/graphics/driver/LGFXDriver.h")
    if env_name == "t-deck-tft":
        patch_touch_basemap(lgfx_driver_h, install=True)
        patch_touch_log(lgfx_driver_h)
        patch_brightness_hook(lgfx_driver_h)
        patch_screentimeout_hook(lgfx_driver_h)
    elif env_name == "t-deck-tft-diag":
        patch_touch_basemap(lgfx_driver_h, install=False)
        patch_touch_log(lgfx_driver_h)
    else:
        patch_touch_basemap(lgfx_driver_h, install=False)
        print("  touch log: skipped (not a T-Deck env)")
    patch_gsod_diag(lgfx_driver_h)  # 0.9.28: all TFT envs (diagnostic)
    patch_focus_outline(os.path.join(os.path.dirname(lib), "lvgl", "src", "themes", "default",
                                     "lv_theme_default.c"))
    if env_name in ("t-deck-tft", "t-deck-tft-diag"):
        patch_touch_shim_log(os.path.join(lib, "include/graphics/LGFX/LGFX_T_DECK.h"))
    else:
        print("  touch shim log: skipped (not a T-Deck env)")
    patch_encoder_log(os.path.join(lib, "source/input/EncoderInputDriver.cpp"))
    patch_broker_log(os.path.join(project_dir, "src/input/InputBroker.cpp"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
else:
    # PlatformIO extra-script context: SCons execs this file with a
    # non-"__main__" __name__, so the guard above never fires under pio.
    # Until 0.9.11 that made this script a silent no-op in every build —
    # the deck's libdeps had been patched by manual runs during
    # development (hence the OUTPOST_ENV default), and a fresh libdeps
    # install built unpatched (the Indicator reskin's first attempt).
    # Import the project env and run for the env actually being built.
    try:
        Import("env")
    except Exception:
        env = None
    if env is not None:
        main(env)
