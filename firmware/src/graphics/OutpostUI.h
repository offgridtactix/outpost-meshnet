#pragma once
// Outpost UI for the T-Deck (LVGL, standalone): seven tab screens (Home,
// Nodes, Chat, SOS, Rooms, Profile, Setup) plus tool sub-screens.
// Managed from tftSetup.cpp: shown as the default landing. Since 0.9.0 the
// Outpost UI is a full takeover — there is no stock device-ui fallback.
#include <lvgl.h>

namespace OutpostUI {

// Build (once) and return the home screen object.
lv_obj_t *homeScreen();

// True if scr is one of the Outpost screens (takeover re-assert checks
// this: any other active screen after engagement is a stock screen).
bool isOwnScreen(lv_obj_t *scr);

// Per-loop refresh: SOS button state, status line. Call from the TFT task.
void tick();

// True once the home screen has been created.
bool ready();

// Night mode state (persisted in NVS on ESP32).
bool nightModeOn();
void setNightMode(bool on);

// Alert tone (0.9.24): play ring tone id (0-4) for a filed incoming
// text/SOS. The module calls this after its uiconfig.alert_enabled
// gate; targets without an audio route compile it to a no-op.
void playAlertTone(uint8_t id);

// Wake on New Text (0.9.21): when a text arrives while the display is
// asleep, the UI raises a wake request from tick(); the TFT poll in
// tftSetup.cpp (which owns the device-ui view) performs the physical
// wake and then calls wakeNavigate() to land on the lock screen (PIN
// engaged) or the conversation the text belongs to.
bool wakeRequestPending();
void clearWakeRequest();
void wakeNavigate();

} // namespace OutpostUI
