# SenseCAP Indicator — Full Outpost Reskin: Scoping Audit

**Date:** 2026-10-25 · **Status:** read-only audit, no code changed ·
**Question:** what would a full Outpost takeover UI (like the T-Deck's) take on
the Seeed SenseCAP Indicator, which today runs stock Meshtastic device-ui +
the Outpost module under firmware 0.9.8?

**Headline:** the premise that the Indicator's screen is hard to reach is
wrong. There is no coprocessor in the display path: the ESP32-S3 drives the
panel directly, the board **already runs the same LVGL + Meshtastic
device-ui stack the deck takeover is built on**, and the Outpost UI file is
excluded from the Indicator build by a single build flag. The port's real
cost is concentrated in two places: **layout geometry** (the deck UI is
hard-coded to 320×240; the Indicator's LVGL canvas is configured 480×480)
and **touch-only text entry** (the deck types on a physical keyboard; the
Indicator has none). Verdict: **PORT** — details and breakdown below.

---

## 1. The Indicator today

Build target: `env:seeed-sensecap-indicator-tft`
(`firmware/targets/seeed-sensecap-indicator/platformio.ini`, copied into the
checkout by `firmware/setup.sh`; `OUTPOST_VERSION="0.9.8"`,
`board_upload.flash_size = 8MB`, `board_build.partitions =
partition-table-8MB.csv`).

**UI stack — the full framework is already in the build.** The env pulls
`${device-ui_base.lib_deps}` (Meshtastic device-ui / "mui", LVGL v9) with
`-DHAS_TFT=1 -DHAS_SCREEN=1 -DVIEW_320x240`, exactly like the deck target.
What the owner sees as "default Meshtastic" *is* device-ui's
`TFTView_320x240`. The only Outpost-specific UI file,
`src/graphics/OutpostUI.cpp`, is deliberately excluded from this env:

```
; Outpost: OutpostUI.cpp is the T-Deck LVGL home screen — this target ships stock device-ui
build_src_filter = ${esp32s3_base.build_src_filter} -<graphics/OutpostUI.cpp>
```

**Display path — ESP32-direct, no intermediary.** Driver class:
LovyanGFX `LGFX_INDICATOR` (meshtastic-device-ui
`include/graphics/LGFX/LGFX_INDICATOR.h`): `lgfx::Bus_RGB` (16-bit RGB
parallel bus, pclk 6 MHz) + `Panel_ST7701`, framebuffer in PSRAM
(`cfg.use_psram = 1`; the board JSON sets `BOARD_HAS_PSRAM`, OPI PSRAM).
The ESP32 pushes LVGL partial updates straight to the panel
(`LGFXDriver::display_flush` → `lgfx->pushImage(...)`, non-DMA path). There
is no frame protocol, no draw-command channel, no second processor to
negotiate with.

**The RP2040 is a sensor coprocessor only.** `variants/esp32s3/
seeed-sensecap-indicator/variant.h`: *"This board has a serial coprocessor
for sensor readings"* — `SENSOR_RP2040_TXD/RXD` = GPIO 19/20, UART2 @
115200, consumed solely by `src/modules/Telemetry/Sensor/
IndicatorSensor.cpp` (environmental sensor readings; GPS shares the pins).
Its firmware is Seeed's, is not in this tree, is not ours to modify — and
does not matter for the reskin at all. (The "INDICATOR RP2040" USB port
seen while flashing is that chip's own port, unrelated to the display.)

**Resolution as configured:** 480×480 everywhere —
`LGFX_SCREEN_WIDTH/HEIGHT=480`, `DISPLAY_SIZE=480x480`, panel memory/panel
480×480, touch range 0–479 on both axes. device-ui creates the LVGL display
at the 320×240 *view* size, but this env defines `DISPLAY_SET_RESOLUTION`,
so `LGFXDriver::init` then calls `lv_display_set_resolution(display, 480,
480)` — LVGL objects on the Indicator live in a 480×480 logical space and
flush 1:1 to the panel. Color depth RGB565.

> ⚠ **Unresolved discrepancy:** Seeed's published spec for the Indicator
> glass is 480×320, yet the shipped driver config (Meshtastic upstream's,
> unmodified by us) frames and touches a 480×480 area, and nobody has
> confirmed the physical screen's rendering since the 0.9.8 boot fix (the
> owner's "still shows default Meshtastic" report came through the
> console). Whether the glass truly shows a 480×480 frame, crops it, or
> the config is simply what this ST7701 module wants is **hardware
> unknown #1** — it decides the layout target in §3.

**Touch return path:** capacitive controller at I2C 0x48 (SDA 39 / SCL 40),
read by the ESP32 itself via the bb_captouch shim (`CUSTOM_TOUCH_DRIVER`;
`LGFX_Touch::getTouchXY` in LGFX_INDICATOR.h) → `LGFXDriver::touchpad_read`
→ the LVGL POINTER indev. Polled on the TFT task loop. No RP2040
involvement. The board also has one physical button via the TCA9535 IO
expander (`INPUTDRIVER_BUTTON_TYPE=38`, `BUTTON_PIN 38`).

## 2. The T-Deck takeover

**One file:** `firmware/src/graphics/OutpostUI.cpp` — 4,697 lines, LVGL v9
plain objects (no device-ui widgets), synced verbatim into the checkout by
setup.sh. Screen inventory (22 builders): seven tabs — **Home, Nodes,
Chat, SOS, Rooms, Profile, Setup** — plus Polls, PollNew, Almanac, Field
Guide, TouchTest, BandScan, RoomNew, RoomInvite, NodeDetail, Map, ProfText,
ProfPick, Apps, AppRun, AppInfo.

**It does not own the display or the inputs.** device-ui's `DeviceScreen`
creates the LVGL display and indevs; OutpostUI builds extra screens on that
same display. The takeover is three seams, all outside the UI file:

1. **Build gate** — the per-env `build_src_filter` exclusion above
   (Indicator), and conversely its inclusion on the deck.
2. **Takeover polls** — `src/graphics/tftSetup.cpp`:
   `outpostHomePoll()` / `outpostSosPoll()` run in `tft_task_handler`
   under `#if defined(T_DECK) && (defined(VIEW_320x240) ||
   defined(VIEW_240x320))`. They load `OutpostUI::homeScreen()` as the
   landing screen, re-assert it if a stock screen takes over, bounce back
   after 3 idle minutes on device-ui's main screen, and mirror SOS state
   onto a device-ui banner. The Indicator env also defines `VIEW_320x240`
   — only the `T_DECK` conjunct excludes it.
3. **The device-ui patcher** — `firmware/bin/outpost-deviceui-patch.py`
   (PlatformIO `pre:` script, wired only into `t-deck-tft` in
   `targets/t-deck/platformio.ini`). It patches the *library copy* of
   device-ui: adds `TFTView_320x240::outpostView()` / `outpostBanner()` /
   `outpostMainScreen()` (the accessors the polls call), the boot-screen
   rebrand/redesign, the red night theme, and `patch_lv_conf` — which is
   what enables `lv_font_montserrat_28`, the font OutpostUI uses and the
   reason the file can't simply be compiled into the Indicator env today
   (device-ui's stock `lv_conf.h` has `LV_FONT_MONTSERRAT_28 0`). The
   patcher is already env-parameterized (`OUTPOST_ENV`, default
   `t-deck-tft`); of its ~20 patch steps only two are deck-specific
   (touch rotation / shim logging in `LGFX_T_DECK.h`).

**Input model.** Everything is LVGL `CLICKED` callbacks — touch works
natively. On top of that sits a focus-nav layer (OutpostUI.cpp ~L192–330,
added 0.8.2) that *steals* device-ui's ENCODER (trackball) and KEYPAD
(physical keyboard) indevs into a per-screen focus group while an Outpost
screen is active. Text entry is plain `lv_textarea`s fed by the keypad
indev — i.e., by the deck's physical keyboard. There is no on-screen
keyboard anywhere in OutpostUI.

**Layout assumption: absolute 320×240, everywhere.** All geometry is
hard-coded pixel coordinates — `TAB_X = {0,44,94,132,170,222,278,320}`,
tab bar at y=208 h=32, content bodies `lv_obj_set_size(…, 320, …)`, the
Expansions canvas is a fixed 320×182 with hand-written scale math
(`(p.y - 30) * 240 / 182`). The file never queries the display resolution.
It contains **zero** `T_DECK` conditionals — board gating lives entirely in
the three seams above.

## 3. Portability

**Board-independent (the large majority):** all screen logic and data
plumbing — NodeDB/Channels/MeshService reads, OverlandModule actions
(chat, polls, SOS, check-ins, band scan, room create), Profile/Setup
read-modify-write flows, the Almanac/Field Guide content, the Map screen,
night-mode palette + NVS persistence. None of it touches a driver.

**Board-bound (concentrated, enumerable):**

| Piece | Where | Indicator delta |
|---|---|---|
| Build inclusion + font | target platformio.ini, patcher | remove src-filter exclusion; enable montserrat_28 |
| Takeover guard | tftSetup.cpp | widen `T_DECK` → both boards |
| Layout geometry | throughout OutpostUI.cpp | 320×240 constants vs 480×480 logical canvas |
| Trackball/keyboard nav | OutpostUI nav layer | no such indevs exist; `navApply()` early-returns when no ENCODER is found — inert, touch-only is already the fallback |
| Text entry | textareas in Chat / RoomNew / ProfText / PollNew | no keyboard indev → needs an on-screen keyboard |
| Apps screens | OutpostUI Apps/AppRun + `modules/Expansions.cpp` | Expansions is `HAS_SDCARD`-gated throughout; Indicator has no SD → Apps must hide or show an honest empty state |
| TouchTest screen | OutpostUI | deck touch diagnostic; works via generic pointer events, keep-or-drop is cosmetic |

**Does 480×320/480×480 simplify or complicate?** Both, in sequence. If the
logical canvas is really 480×480 (1.5× the deck's width, 2× its height),
the deck layouts *cannot* be reused as-is — they'd render as a 320×240
island in the top-left with mismatched touch space. But the extra room is
genuinely useful once layouts adapt: the tab bar is cramped at 320 wide
(the code already fights this — letter-spacing −1 to fit "PROFILE"), list
bodies get ~2× the rows, and the chat composer stops squeezing. The cheap
intermediate option is an LVGL transform-scale wrapper (build at 320×240,
scale 1.5×): fast to prove, slightly soft text (fonts rasterize then
scale). The proper option is parameterizing the layout constants (W/H
instead of literals) — a touch on most builders, but mechanical.

## 4. Flash / RAM headroom (8 MB unit)

From `release/build-indicator-0.9.8.log` and `partition-table-8MB.csv`:

- App partition `app0` = **0x5C0000 (5.75 MB)**. Current Indicator build:
  **3,499,481 B used (58.0%) → ~2.53 MB free.**
- T-Deck 0.9.10 *with* the full OutpostUI: 4,043,813 B of a 6.25 MB
  partition. The deck-vs-Indicator delta (~0.54 MB, different boards so
  order-of-magnitude only) brackets the UI's cost well under the free
  space — fonts included (montserrat_28 is a few tens of KB).
- Internal RAM: 114,116 / 327,680 B (34.8%) on the Indicator today vs
  40.6% on the deck with the UI. LVGL heap + draw buffers live in the
  8 MB PSRAM (`BOARD_HAS_PSRAM`; Indicator draw buffer ≈ 480·480·2/4 ≈
  115 KB from PSRAM).

**A full LVGL-class UI fits comfortably.** Flash and RAM are non-issues;
the constraint is engineering time and hardware QA, not space.

## 5. Verdict: PORT (shared UI, new build/input configuration)

Not a separate build — the UI is one shared file with zero in-file board
conditionals, and both boards already run the identical device-ui/LVGL
substrate. Not merely "partial" either — nothing architectural limits the
Indicator to a subset; the subset question is only about sequencing the
layout work. The port is: same `OutpostUI.cpp`, enabled on the Indicator
env, behind the same takeover seams, with the layout and text-entry gaps
closed.

### Work breakdown (ordered)

1. **Sync-proof the seams — SMALL.** The takeover hooks in the checkout's
   `src/graphics/tftSetup.cpp` are **not regenerated by setup.sh**
   (flagged in `firmware/patches/indicator/README.md`: "exist ONLY in the
   checkout today… a fresh clone loses them"). Before building on them,
   give tftSetup.cpp (and the patcher wiring) a permanent home in the
   sync flow. Prerequisite hygiene for *any* further deck UI work too.
2. **Build plumbing — SMALL.** Indicator env: drop the OutpostUI
   src-filter exclusion; run `outpost-deviceui-patch.py` for the
   indicator env (skip its two `LGFX_T_DECK.h` steps); widen the
   tftSetup guard to a shared `HAS_OUTPOST_UI`-style condition. Settles
   compile + link + flash fit without touching layout.
3. **FIRST MILESTONE — "one screen on glass" — SMALL code, hardware-gated.**
   Home screen only, takeover poll active, one working touch target
   (e.g. the night-mode toggle), on the real unit. Proves end-to-end:
   display pipe, touch pipe, patcher portability, font, fit — and settles
   hardware unknown #1 (what the panel actually shows) with a photo.
4. **Layout strategy — MEDIUM (scale shim) to LARGE (native re-layout).**
   Decide from milestone evidence: ship the 1.5× transform-scale first
   for coverage of all 22 screens, then parameterize W/H screen-family
   by screen-family (tab screens first) if native crispness is wanted.
5. **Touch-only text entry — MEDIUM.** An `lv_keyboard` popup bound to
   OutpostUI's textareas (Chat composer, Room Name, profile text fields,
   poll question/options), with focus/ dismiss behavior that doesn't
   fight the nav layer (inert without encoder indevs, but focus groups
   still exist).
6. **Board deltas — SMALL.** Apps tab: hide or honest "needs SD card"
   state (no SD on this board). TouchTest: keep (generic) or drop.
   Physical button behavior via device-ui as-is. Sleep/wake posture:
   the Indicator is mains-powered (no battery telemetry), so the deck's
   sleep assumptions need a look, not a rewrite.
7. **Two-target regression discipline — MEDIUM (process).** Every
   OutpostUI change must build + flash *both* `t-deck-tft` and
   `seeed-sensecap-indicator-tft`; the tree already enforces one
   firmware build at a time, so iterations serialize.

### Unknowns only hardware can settle

- **Panel truth:** real visible resolution vs the 480×480 driver config
  (see §1) — gates the whole layout target.
- **Touch accuracy/orientation** under the bb_captouch shim at the real
  canvas (the shim is configured `setOrientation(180, 480, 480)`).
- **RGB refresh behavior:** 480×480 partial updates over a 6 MHz pclk
  PSRAM framebuffer — tearing/flicker under LVGL animation, untested
  because the stock UI is comparatively static.
- **IO-expander IRQ interplay** (touch INT, LoRa DIO1, button all ride
  the TCA9535) under sustained UI load.

## 6. Collisions with the queued firmware batch

- **PROF? parse fix + OVL META? reporting** — `OverlandModule.cpp/.h`
  only. No file overlap with the reskin; safe in any order, but they
  share the same build/flash cycle (and the PROF? fix is one line —
  don't let it wait behind this).
- **Deck FLEET room category + Explorer/Traveler (`a=E`) parity** —
  edits the pick lists **inside OutpostUI.cpp** (Profile/ProfPick).
  Same file as the layout work: land parity *first* (it's small and
  deck-only) or fold it into the reskin's ProfPick pass — not in
  parallel.
- **Bluetooth-tap on-screen notice** — OutpostUI Setup screen
  (Bluetooth row, ~L3257/L3364). Same file; small; sequence before or
  with the plumbing step.
- **"New Room" two-line label** — OutpostUI Home/RoomNew. Same file,
  trivial, same sequencing note.
- **Deck "Identity and Role" rename** — OutpostUI Setup header
  (`hdr("Owner and Identity")`, L3444). Same file, one string.
- **Process constraint:** one firmware build in the shared tree at a
  time, and every reskin iteration must also rebuild the deck target —
  so the batch and the reskin serialize through the same tree. Cleanest
  order: land the four small queued OutpostUI items + the PROF?/META?
  work as the next batch on a clean file, then start the reskin at
  step 1.
