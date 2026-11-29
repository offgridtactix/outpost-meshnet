# Outpost firmware

Outpost firmware for off-grid group travel — a fork of the
[Meshtastic](https://meshtastic.org) firmware with one added module, a custom
T-Deck UI layer, and builds for the Tanmatsu handheld's radio coprocessor.
It stays wire-compatible with stock Meshtastic nodes: texting, position
sharing, channel encryption, and the standard phone BLE API all work as
upstream; Outpost features ride on top.

## What's in the fork

- `src/OverlandModule.{h,cpp}` — the group-travel module (SOS beacon,
  waypoints, breadcrumbs, check-ins, polls) on `PRIVATE_APP` (portnum 256)
  using the `OVL1:` wire format. Any Meshtastic node relays these packets;
  only Outpost devices and the companion apps interpret them.
- `src/graphics/OutpostUI.{h,cpp}` — the Outpost home screen for the T-Deck:
  big SOS button, one-tap check-in, polls, sky almanac, field guide,
  red-on-black night mode, and (0.8.0) on-device room creation with invite
  codes.
- `bin/outpost-deviceui-patch.py` — a PlatformIO pre-build script that
  re-skins the vendored device-ui library (amber/dark theme, boot screen,
  branding, GT911 touch-rotation fix) without forking it.

## Supported hardware

| Device | Chip | Env |
|---|---|---|
| LilyGo T-Deck / T-Deck Plus | ESP32-S3 + SX1262 | `t-deck-tft` |
| Tanmatsu (radio coprocessor) | ESP32-C6 + SX1262 | `tanmatsu-c6` (headless node) |
| Seeed SenseCAP Tracker T1000-E | nRF52840 | upstream `tracker-t1000-e` (UF2) |
| Seeed SenseCAP Solar Node P1 / P1-Pro | nRF52840 + SX1262 | upstream `seeed_solar_node` (stock today) |

## Build

```bash
cd firmware
./setup.sh            # syncs the module, targets, and build assets into the checkout
cd meshtastic-firmware
pio run -e t-deck-tft     # merged factory image: .pio/build/t-deck-tft/*.factory.bin
pio run -e tanmatsu-c6    # merged factory image: .pio/build/tanmatsu-c6/*.factory.bin
```

Requirements: PlatformIO. First build downloads the ESP32 toolchains
(~1–2 GB) — be patient. Release binaries land in the repo root as
`t-deck-outpost-firmware.bin` / `tanmatsu-outpost-firmware.bin` (see the
project CHANGELOG for the current version).

## Flashing notes

- **T-Deck:** flash the merged factory image at offset 0x0
  (`esptool write_flash 0x0 t-deck-outpost-firmware.bin`). Attach the LoRa
  antenna first.
- **Tanmatsu:** the C6 image replaces the stock radio firmware (the P4 loses
  WiFi/BLE until it's restored) — see the project CHANGELOG for the restore
  path. Control the node over USB or WiFi (BLE on ESP32-C6 targets is an
  upstream limitation).
- **T1000-E:** double-tap reset for the UF2 bootloader, copy the `.uf2`.
- Set your LoRa **region** on each device before first use — radios won't
  transmit until it's set.

## Status

0.8.0 — bench-tested on real hardware (T-Deck ↔ tracker ↔ app interop on
public and convoy channels). See `../PENDING.md` for the known-issue queue
and `../docs/PROTOCOL.md` for the OVL1 wire spec.

GPL-3.0, same as upstream — see `../LICENSE`.
