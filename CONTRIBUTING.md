# Contributing to Outpost

Thanks for helping build off-grid comms for the overlanding / camping /
hiking community. Outpost is young (0.7.x) — field reports from real
hardware are as valuable as code.

## The three pieces

| Piece | Where | Build |
|---|---|---|
| Firmware | `firmware/` (module + patches + targets) | `./setup.sh` into a Meshtastic checkout, then `pio run -e t-deck-tft` (T-Deck) |
| Android app | `android/` | `./build-apk.sh` (kotlinc → d8 → aapt2; no Gradle daemon) |
| Desktop console | `console/outpost-console.html` | Nothing — open the file in Chrome/Edge |

If you change the **OVL1 wire format**, change it everywhere at once
(firmware, app, console) and update `docs/PROTOCOL.md` in the same PR.
The field guide exists in three places (firmware embed, app embed,
console) — `docs/field-guide.md` is canonical; keep the embeds in sync.

## Ground rules

- **Meshtastic interop is sacred.** Stock nodes must keep relaying and
  hearing us on shared channels. Don't break the stock phone API or the
  public channel.
- **Privacy defaults are deliberate.** Profiles never carry medical info
  except in an explicit SOS send. Don't add tracking, analytics, or
  phone-home behavior — off-grid means off-grid.
- **No region/TX-power shortcuts.** LoRa region and power are set on the
  device, on purpose (regulatory). PRs that bypass that won't merge.
- Keep the Android app **zero-dependency** and the console a **single
  self-contained HTML file**. That's a design feature, not an accident.

## Good first contributions

- Field-guide topics and corrections (`docs/field-guide.md`)
- Console UI polish and device-compat testing
- Testing on hardware we don't have (different T-Deck revisions, trackers,
  regional variants) — file an issue with your device + firmware version
- Translations

## Reporting bugs

Open an issue with: device model, firmware/app version (on the boot
screen / splash), region + modem preset, and what you expected vs. saw.
A console session log or app screenshot beats a paragraph.

## License

By contributing you agree your work is GPL-3.0, same as the project.
