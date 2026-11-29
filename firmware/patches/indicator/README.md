# SenseCAP Indicator build gates (2026-10-21; updated for the reskin, 2026-10-26)

History: the first Indicator build needed two checkout-only
changes that a fresh clone lost — a `T_DECK`-tightened guard
around the Outpost poll hooks in `src/graphics/tftSetup.cpp`,
and a `build_src_filter` excluding `graphics/OutpostUI.cpp`
from the `-tft` env (it needs `lv_font_montserrat_28`, enabled
only by the deck's device-ui patch). The Indicator shipped
0.9.2–0.9.9 on the pristine stock device UI under those gates.

Current state (Indicator reskin milestone 1, `0.9.10-ms1`):

1. `tftSetup.cpp` — this directory holds the CANONICAL copy
   (`patches/indicator/tftSetup.cpp`), and `firmware/setup.sh`
   installs it over the checkout's `src/graphics/tftSetup.cpp`
   on every sync, so the takeover hooks now survive a fresh
   clone. The guard is `defined(HAS_OUTPOST_UI) && (VIEW_320x240
   || VIEW_240x320)`: HAS_OUTPOST_UI is defined by the build
   flags of targets that ship the takeover UI (t-deck-tft and
   seeed-sensecap-indicator-tft), replacing the T_DECK-only
   gate so both boards share the polls.
2. `platformio.ini` (synced from
   `firmware/targets/seeed-sensecap-indicator/` as before) —
   the OutpostUI.cpp exclusion is REMOVED, `-D HAS_OUTPOST_UI`
   is set, and the env runs `bin/outpost-deviceui-patch.py`
   (parameterized by SCons PIOENV; its two LGFX_T_DECK.h steps
   self-skip off the deck). That patch enables
   `lv_font_montserrat_28`/`_14` in the device-ui lv_conf,
   which OutpostUI.cpp needs. The `board_upload.flash_size =
   8MB` override and `partition-table-8MB.csv` are unchanged.
