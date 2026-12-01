# Outpost Meshnet

**Off-grid mesh communication for groups that travel together — overlanding, off-roading, camping,
hiking — when there's no cell service and the group still needs to coordinate.**

Outpost is a [Meshtastic](https://meshtastic.org) firmware fork plus companion apps, built by
OFFGRID TACTIX. It stays fully interoperable with stock Meshtastic nodes — texting, position
sharing, and channel encryption work as upstream — and adds the group layer the stock firmware
doesn't have: named Rooms with invite codes, structured Profiles, Check-Ins with overdue alerts,
SOS with a responder profile, Polls, shared Waypoints, Geo-Fencing, and an offline Field Guide.

> **Status: 0.9x public beta.** This software is in active field testing by a small group. It
> works — we use it on real trips — but it is not finished, not polished, and not a safety device.
> Read [Beta Expectations](#beta-expectations) before you rely on it for anything.

## The Products

Outpost runs on Meshtastic-compatible hardware. The same firmware, configured by role:

- **Scout** — the handheld. A LilyGO T-Deck running the full Outpost UI: Rooms, Chat, Map, SOS,
  Profile, and the Field Guide, on-device.
- **Sentinel** — a fixed solar relay (e.g., a RAK WisBlock build) that sits on a ridge or at camp
  and extends the mesh for everyone.
- **Drifter** — a small tracker (e.g., a SenseCAP T1000-E) that reports position so the group can
  see where people and vehicles are.
- **Rover** — a vehicle-dedicated node: the radio lives in the truck and carries the vehicle's
  position profile.

A **Homestead** role (a fixed base-station node at home or camp) rounds out the set. Roles are a
configuration and a wire label, not different firmware.

## What It Adds Over Stock Meshtastic

- **Rooms** — private or public group channels with invite codes, created on the device, in the
  app, or in the console — no PC needed in the field. Twelve room categories (General, Local,
  Trail, Outpost, Basecamp, Event, Hunting/Fishing, Expedition, Rescue, Fleet, Convoy, Flotilla)
  tune defaults and emphasis.
- **Room Admins** — the room creator is the first admin; only admins can post Bulletins and create
  Polls, and admins can add more admins. **Be clear about what this is: protocol etiquette
  enforced by Outpost clients, not cryptographic security.** Outpost clients ignore Bulletins and
  Polls from non-admins, but the mesh itself is a shared-key broadcast medium — a modified client
  can ignore the rule. Room privacy comes from the channel key, exactly as in stock Meshtastic.
- **Profiles** — handle, activity, party size, vehicle, and capabilities, broadcast over the mesh
  so the group knows who is who. Medical details are never broadcast except inside a real SOS, and
  only the parts you choose.
- **Check-Ins & Overdue Alerts** — scheduled "I'm OK" check-ins; miss one and the group gets an
  overdue alert with your last known position and party info.
- **SOS** — one-tap distress broadcast on the public channel, optionally with your responder
  profile attached.
- **Polls, Waypoints, Breadcrumbs** — group votes tallied on every node; shared camp/water/fuel/
  hazard pins and position trails.
- **Geo-Fencing** — circular watch zones evaluated on the app and console; entry/exit alerts when
  a watched node crosses. Alerts are signed with the sender's identity, but fences carry no
  coordinates over the air.
- **Expansion Apps** — a sandboxed Lua app platform on the phone (and deck): RF tools, airtime
  monitors, and Flock Off, an offline ALPR-camera map layer with proximity alerts that runs
  entirely on-device from downloaded datapacks. No location data ever leaves the phone.
- **GPS Privacy** — per-channel position precision, from exact down to "don't broadcast," using
  the stock Meshtastic precision mechanism.
- **Offline Everything** — Field Guide, Sky Almanac (Sun/Moon), and topo backgrounds on-device.
  No account, no cloud, no signal needed, ever.

## Hardware Support

- **LilyGO T-Deck — the reference platform.** The full Outpost UI is built and field-tested here
  first. If a build is going to work anywhere, it's here.
- **SenseCAP Indicator, RAK4631 (WisBlock), Seeed Solar Node, Heltec T114, Tanmatsu** — builds
  exist and are in progress. Expect rough edges; the T-Deck is the only platform we'd call
  beta-ready today.
- Any other Meshtastic node (including a completely stock one) still works on the mesh with
  Outpost nodes — it just doesn't interpret the Outpost layer.

## What's in This Repo

| Directory | Contents |
|---|---|
| `firmware/` | The fork: OverlandModule (the OVL1 group layer), the Outpost T-Deck UI, the expansions platform, per-board targets, and `setup.sh`, which clones upstream Meshtastic and overlays these sources |
| `android/` | The Android companion app (Kotlin, zero dependencies, built with a documented Gradle-less pipeline) |
| `wear/` | The Wear OS companion |
| `console/` | The desktop console — one self-contained HTML file; open it in a browser and connect over WebSerial |
| `apps-src/` | Sources for the expansion apps |
| `tools/` | The `.oapp` validator, ALPR datapack builder, manual builder, and tile-pack tools |
| `docs/` | `PROTOCOL.md` (the OVL1 wire format), the user manual source, feature docs, and specs |

## Build & Flash

- **Firmware:** `./firmware/setup.sh`, then `pio run -e t-deck-tft` — see `firmware/README.md`.
  T-Deck releases are merged factory images; flash the factory image at `0x0`, never an app-only
  binary (an app-only image written at `0x0` overwrites the bootloader).
- **Android:** `android/build-apk.sh` — the manual kotlinc → d8 → aapt2 → zipalign → apksigner
  pipeline is documented in the script and in `CONTRIBUTING.md`.
- **Console:** no build. Open `console/outpost-console.html` in a Chromium-based browser and
  connect to a radio over USB.
- Prebuilt binaries (when published) are attached to GitHub Releases — they are not in this tree.

## Beta Expectations

- **Backups before flashing.** Beta firmware can misbehave; know how to reflash stock Meshtastic.
- **Versions move together.** Firmware, app, and console ship in matched 0.9x waves; mixing very
  old and very new pieces can lose features (nothing will brick, but Profiles and Rooms may not
  file correctly).
- **The field is the test lab.** There is no emulator farm and no QA department — bug reports with
  device, versions, and repro steps are genuinely how this gets better. See `CONTRIBUTING.md`.
- **Not a safety device.** SOS and overdue alerts are best-effort over a hobby radio mesh. Carry
  a real PLB/satellite messenger where your life depends on it.
- **Etiquette rules are not security.** Room Admins, Friends lists, and audiences are cooperative
  conventions among Outpost clients (see above). Channel encryption is Meshtastic's — use a
  private channel with a strong key for anything you actually want private.

## License

This is a multi-part project, and the parts carry different licenses:

- **firmware/ — GPLv3** (see `firmware/LICENSE`). The firmware is a derivative of the GPLv3
  Meshtastic firmware, and its full source is published here under the GPLv3.
- **Everything else — Apache-2.0** (see `LICENSE`). The Android app, the web console, the Wear OS
  companion, the expansion apps, the tools, and the docs are the author's original code. They
  contain no Meshtastic code; they communicate with the radio over the standard BLE/serial
  client protocol, and they work with stock Meshtastic radios as well.

Third-party components keep their own licenses — see `NOTICE`. The OFFGRID TACTIX and Outpost
names and the shield logo are trademarks of the author and are not licensed with the code.
