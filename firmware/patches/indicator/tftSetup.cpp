#if HAS_TFT

#include "SPILock.h"
#include "sleep.h"

#include "api/PacketAPI.h"
#include "comms/PacketClient.h"
#include "comms/PacketServer.h"
#include "graphics/DeviceScreen.h"
#include "graphics/driver/DisplayDriverConfig.h"

#ifdef ARCH_PORTDUINO
#include "PortduinoGlue.h"
#include <thread>
#endif

DeviceScreen *deviceScreen = nullptr;

#ifndef TFT_TASK_STACK_SIZE
#define TFT_TASK_STACK_SIZE 16384
#endif

#ifdef ARCH_ESP32
// Get notified when the system is entering light sleep
CallbackObserver<DeviceScreen, void *> tftSleepObserver =
    CallbackObserver<DeviceScreen, void *>(deviceScreen, &DeviceScreen::prepareSleep);
CallbackObserver<DeviceScreen, esp_sleep_wakeup_cause_t> endSleepObserver =
    CallbackObserver<DeviceScreen, esp_sleep_wakeup_cause_t>(deviceScreen, &DeviceScreen::wakeUp);
#endif

// Outpost takeover hooks. HAS_OUTPOST_UI is defined by the build flags of
// Outpost targets that ship the takeover UI (t-deck-tft, and the Indicator
// from its reskin milestone on) — it replaces the old T_DECK-only gate so
// both boards share these polls. This file is the canonical copy: setup.sh
// installs it over the checkout's src/graphics/tftSetup.cpp.
#if defined(HAS_OUTPOST_UI) && (defined(VIEW_320x240) || defined(VIEW_240x320))
#include "graphics/view/TFT/TFTView_320x240.h"
#include "graphics/view/TFT/Themes.h"
#include "graphics/OutpostUI.h"
#include "mesh/Throttle.h"
#include "modules/OverlandModule.h"

// Outpost: show a banner on the FancyUI alert panel while an SOS is live.
static void outpostSosPoll()
{
    TFTView_320x240 *view = TFTView_320x240::outpostView();
    if (!view || view->getState() != MeshtasticView::eRunning || !OverlandModule::instance)
        return;
    static bool shown = false;
    static uint32_t shownFrom = 0;
    bool local = OverlandModule::instance->isSosActive();
    uint32_t remote = 0;
    if (!local) {
        uint32_t f = OverlandModule::instance->getLastSosFrom();
        if (f && Throttle::isWithinTimespanMs(OverlandModule::instance->getLastSosSeenAt(), 600000))
            remote = f;
    }
    if (local && (!shown || shownFrom)) {
        view->outpostBanner("!! SOS ACTIVE !!\nBeaconing emergency", true);
        shown = true;
        shownFrom = 0;
    } else if (remote && (!shown || shownFrom != remote)) {
        char buf[48];
        snprintf(buf, sizeof(buf), "!! SOS from !%08x !!", remote);
        view->outpostBanner(buf, true);
        shown = true;
        shownFrom = remote;
    } else if (!local && !remote && shown) {
        view->outpostBanner("", false);
        shown = false;
        shownFrom = 0;
    }
}

// Outpost home screen: the full takeover landing (0.9.3 hardening).
// Once home first loads, the view is ENGAGED: the patcher suppresses the
// stock screen loads on the wake path (screen sleep -> wake used to
// redraw the stock home over Outpost until reboot), and this poll
// re-asserts the last Outpost screen immediately if any non-Outpost
// screen becomes active anyway. While the screen is asleep/locked the
// active screen is legitimately the stock blank screen — leave it.
static void outpostHomePoll()
{
    TFTView_320x240 *view = TFTView_320x240::outpostView();
    if (!view || view->getState() != MeshtasticView::eRunning || !OverlandModule::instance)
        return;
    static bool homeShown = false;
    static bool nightApplied = false;
    static lv_obj_t *lastOutpost = nullptr;
    if (!nightApplied) {
        // Apply persisted night mode once device-ui is up.
        if (OutpostUI::nightModeOn())
            Themes::set(Themes::eRed);
        nightApplied = true;
    }
    if (!homeShown) {
        lv_obj_t *home = OutpostUI::homeScreen();
        lv_screen_load_anim(home, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
        homeShown = true;
        lastOutpost = home;
        view->outpostSetEngaged(true);
        return;
    }
    OutpostUI::tick();
    // Wake on New Text (0.9.21): tick() raised a request when a new
    // text landed. The physical wake lives here because this poll
    // owns the view: reset the inactivity clock (the driver's wake
    // branch keys on it), end the screen-saving state, then let the
    // UI navigate — to the lock screen when the PIN is engaged, else
    // the conversation. Already awake: drop the request, the unread
    // badges have it covered.
    if (OutpostUI::wakeRequestPending()) {
        if (view->isScreenLocked()) {
            lv_display_trigger_activity(NULL);
            view->screenSaving(false);
            OutpostUI::wakeNavigate();
        } else {
            OutpostUI::clearWakeRequest();
        }
    }
    lv_obj_t *act = lv_scr_act();
    if (OutpostUI::isOwnScreen(act)) {
        lastOutpost = act; // remember where the user is
    } else if (lastOutpost && !view->isScreenLocked()) {
        // A non-Outpost screen is active while awake: on wake the driver
        // leaves the blank screen up (patched screenSaving loads nothing
        // and unlocks), and any other stock load lands here too. Asleep,
        // isScreenLocked() is true and the blank screen is legitimate.
        lv_screen_load_anim(lastOutpost, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
    }
}
#endif

void tft_task_handler(void *param = nullptr)
{
    while (true) {
        spiLock->lock();
        deviceScreen->task_handler();
#if defined(HAS_OUTPOST_UI) && (defined(VIEW_320x240) || defined(VIEW_240x320))
        outpostSosPoll();
        outpostHomePoll();
#endif
        spiLock->unlock();
        deviceScreen->sleep();
    }
}

void tftSetup(void)
{
#ifndef ARCH_PORTDUINO
    deviceScreen = &DeviceScreen::create();
    PacketAPI::create(PacketServer::init());
    deviceScreen->init(new PacketClient);
#else
    if (portduino_config.displayPanel != no_screen) {
        DisplayDriverConfig displayConfig;
        static char *panels[] = {"NOSCREEN", "X11",     "FB",      "ST7789",  "ST7735",  "ST7735S",
                                 "ST7796",   "ILI9341", "ILI9342", "ILI9486", "ILI9488", "HX8357D"};
        static char *touch[] = {"NOTOUCH", "XPT2046", "STMPE610", "GT911", "FT5x06"};
#if defined(USE_X11)
        if (portduino_config.displayPanel == x11) {
            if (portduino_config.displayWidth && portduino_config.displayHeight)
                displayConfig = DisplayDriverConfig(DisplayDriverConfig::device_t::X11, (uint16_t)portduino_config.displayWidth,
                                                    (uint16_t)portduino_config.displayHeight);
            else
                displayConfig.device(DisplayDriverConfig::device_t::X11);
        } else
#elif defined(USE_FRAMEBUFFER)
        if (portduino_config.displayPanel == fb) {
            if (portduino_config.displayWidth && portduino_config.displayHeight)
                displayConfig = DisplayDriverConfig(DisplayDriverConfig::device_t::FB, (uint16_t)portduino_config.displayWidth,
                                                    (uint16_t)portduino_config.displayHeight);
            else
                displayConfig.device(DisplayDriverConfig::device_t::FB);
        } else
#endif
        {
            displayConfig.device(DisplayDriverConfig::device_t::CUSTOM_TFT)
                .panel(DisplayDriverConfig::panel_config_t{.type = panels[portduino_config.displayPanel],
                                                           .panel_width = (uint16_t)portduino_config.displayWidth,
                                                           .panel_height = (uint16_t)portduino_config.displayHeight,
                                                           .rotation = (bool)portduino_config.displayRotate,
                                                           .pin_cs = (int16_t)portduino_config.displayCS.pin,
                                                           .pin_rst = (int16_t)portduino_config.displayReset.pin,
                                                           .offset_x = (uint16_t)portduino_config.displayOffsetX,
                                                           .offset_y = (uint16_t)portduino_config.displayOffsetY,
                                                           .offset_rotation = (uint8_t)portduino_config.displayOffsetRotate,
                                                           .invert = portduino_config.displayInvert ? true : false,
                                                           .rgb_order = (bool)portduino_config.displayRGBOrder,
                                                           .dlen_16bit = portduino_config.displayPanel == ili9486 ||
                                                                         portduino_config.displayPanel == ili9488})
                .bus(DisplayDriverConfig::bus_config_t{.freq_write = (uint32_t)portduino_config.displayBusFrequency,
                                                       .freq_read = 16000000,
                                                       .spi{.pin_dc = (int8_t)portduino_config.displayDC.pin,
                                                            .use_lock = true,
                                                            .spi_host = (uint16_t)portduino_config.display_spi_dev_int}})
                .input(DisplayDriverConfig::input_config_t{.keyboardDevice = portduino_config.keyboardDevice,
                                                           .pointerDevice = portduino_config.pointerDevice})
                .light(DisplayDriverConfig::light_config_t{.pin_bl = (int16_t)portduino_config.displayBacklight.pin,
                                                           .pwm_channel = (int8_t)portduino_config.displayBacklightPWMChannel.pin,
                                                           .invert = (bool)portduino_config.displayBacklightInvert});
            if (portduino_config.touchscreenI2CAddr == -1) {
                displayConfig.touch(
                    DisplayDriverConfig::touch_config_t{.type = touch[portduino_config.touchscreenModule],
                                                        .freq = (uint32_t)portduino_config.touchscreenBusFrequency,
                                                        .pin_int = (int16_t)portduino_config.touchscreenIRQ.pin,
                                                        .offset_rotation = (uint8_t)portduino_config.touchscreenRotate,
                                                        .spi{
                                                            .spi_host = (int8_t)portduino_config.touchscreen_spi_dev_int,
                                                        },
                                                        .pin_cs = (int16_t)portduino_config.touchscreenCS.pin});
            } else {
                displayConfig.touch(DisplayDriverConfig::touch_config_t{
                    .type = touch[portduino_config.touchscreenModule],
                    .freq = (uint32_t)portduino_config.touchscreenBusFrequency,
                    .x_min = 0,
                    .x_max = (int16_t)((portduino_config.touchscreenRotate & 1 ? portduino_config.displayWidth
                                                                               : portduino_config.displayHeight) -
                                       1),
                    .y_min = 0,
                    .y_max = (int16_t)((portduino_config.touchscreenRotate & 1 ? portduino_config.displayHeight
                                                                               : portduino_config.displayWidth) -
                                       1),
                    .pin_int = (int16_t)portduino_config.touchscreenIRQ.pin,
                    .offset_rotation = (uint8_t)portduino_config.touchscreenRotate,
                    .i2c{.i2c_addr = (uint8_t)portduino_config.touchscreenI2CAddr}});
            }
        }
        deviceScreen = &DeviceScreen::create(&displayConfig);
        PacketAPI::create(PacketServer::init());
        deviceScreen->init(new PacketClient);
    } else {
        LOG_INFO("Running without TFT display!");
    }
#endif

    if (deviceScreen) {
#ifdef ARCH_ESP32
        tftSleepObserver.observe(&notifyLightSleep);
        endSleepObserver.observe(&notifyLightSleepEnd);
        xTaskCreatePinnedToCore(tft_task_handler, "tft", TFT_TASK_STACK_SIZE, NULL, 1, NULL, 0);
#elif defined(ARCH_PORTDUINO)
        std::thread *tft_task = new std::thread([] { tft_task_handler(); });
#endif
    }
}

#endif