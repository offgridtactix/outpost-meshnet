# Outpost — Feature Spec v1

An off-grid-first Meshtastic fork + companion app for overlanding, off-roading,
camping, and backcountry travel. Theme: rugged, high-contrast, glanceable —
built for sunlight, gloves, and no cell signal.

## Firmware module: `OverlandModule` (Meshtastic fork)

Runs on T-Deck / T-Deck Plus (ESP32-S3), Seeed Solar Node P1/P1-Pro (nRF52840),
and Seeed trackers. Sits alongside stock Meshtastic features (texting, position
sharing); adds:

1. **SOS beacon** — one command starts a repeating emergency broadcast with GPS.
   Receiving nodes buzz/flash and rebroadcast once. Cancel propagates.
2. **Waypoint sharing** — named pins (camp, water, fuel, obstacle, viewpoint)
   shared across the mesh and stored in a small on-device list.
3. **Trail breadcrumbs** — opt-in periodic position blips so the group can
   follow your track or find you if you stop moving.
4. **Check-in ("I'm OK")** — one-tap all-clear broadcast with position.
5. **BLE text bridge** — the simple line protocol in PROTOCOL.md, so the
   companion app works without protobuf.
6. **Solar-node friendly** — breadcrumbs/SOS duty-cycle aware; deep-sleep
   between blips on nRF52840 targets.

## Android companion app: Outpost

- **Nodes** — BLE scan/connect, mesh node roster with battery + last position.
- **Chat** — group text over the mesh.
- **Map** — offline canvas map: your GPS, peer positions, shared waypoints,
  breadcrumb trails. No tiles needed.
- **SOS** — big guarded button; loud alert + map pin when an SOS arrives.
- **Waypoints** — drop a pin at your location, name it, share it.
- **Convoys / Rooms** — private or public groups on their own encrypted mesh channel.
  A room is one Meshtastic secondary channel (index 1–7) with its own PSK,
  configured on the radio over the phone API's admin port. Creating a room
  generates the key (random 256-bit for private, well-known default key for
  public), pushes it to the radio, and shows an invite code
  (`OUTPOST:` + base64url JSON, v2 — legacy `OVLCONVOY1:` codes still join)
  to share in person; the desktop console also renders the code as a QR for
  phone import. Joining pastes the code and pushes the channel to the radio. All OVL1 traffic (waypoints, check-ins,
  breadcrumbs, convoy chat) rides the active convoy's channel, so strangers'
  nodes relay the packets but cannot read them. SOS defaults to the public
  channel so nearby strangers can help (per-convoy toggle for convoy-only
  SOS). A "low-profile" toggle cuts position broadcasts to ~1×/day —
  labeled honestly as obfuscation, not invisibility.

## 0.8.0 — Rooms, bulletins, rigs

Shipped in the app and the desktop console (wire additions in PROTOCOL.md).

1. **Room categories** — convoys generalize to *rooms*: a channel + PSK +
   category tag. **CONVOY** (offroad: chat, waypoints, check-ins, polls,
   Trail Assist), **BASECAMP** (camp/RV: bulletin-first, site waypoint
   shortcut, 1 h position cadence default), **TRAIL** (hikers:
   safety-first, check-in scheduler defaults ON at 60 min, overdue one-tap
   arm). Existing convoys migrate to CONVOY. Channel 0 is labeled
   **OUTPOST Public**. The console lists rooms grouped by category; the
   create flow picks a category and invite codes carry it (`cat`).
2. **Camp bulletins** — `OVL1:BULL:<text ≤180>`: BASECAMP rooms get a
   bulletin composer; every client pins the latest bulletin per room
   (chat header in the console, room header in the app) — "gates close at
   9", "water run Tuesday", without scrolling chat history.
3. **Solar-car nodes = the rig** — identity model: handhelds represent the
   *person* (person profile), trackers are *position only*, and a
   solar-powered vehicle node represents the *rig*: it broadcasts a rig
   profile (`k=RIG` + vehicle fields) and `OVL1:RLY:` health beacons
   (battery %, charging, solar watts, uptime), defaults to ROUTER, and
   attaches to a CONVOY room as infrastructure. Low-battery "going dark"
   alerts and missed-beacon flags surface on its node card.
4. **Person ↔ rig linking** — a person profile carries `rig=<node id>`;
   clients render it both ways: the person's card shows their rig, the
   rig's card shows its crew. An SOS from the person can reference the rig.
5. **Node cards** — node lists (app + console) show profile (handle,
   archetype, party, vehicle/rig), rig links, and mesh stats (SNR,
   distance, altitude, battery, last heard). Medical is never on cards.
6. **Chat delivery receipts** — sends use a chosen packet id; hearing
   another node relay it marks ✓. Silence retries with a fresh id (up to
   3 attempts, 5 s apart), then ✗ with tap-to-retry.

## Roadmap

- v1.1 (done): Convoys — private/public groups on encrypted secondary channels.
- v1.2 (done): Phase 1 safety core — profiles, SOS profile cards, trail-assist
  tier, hazard pins, overdue dead-man switch (app-level; no firmware changes).
- v1.3: T-Deck on-screen Outpost dashboard (SOS status, waypoint list).
- v1.4: Convoy route mode — leader broadcasts route, followers see turn prompts.
- v1.5: Weather sensor tiles via Solar Node Grove sensors.
- v2: iOS companion app (SwiftUI, same BLE protocol — no firmware changes needed).

## Phase 1 — safety core (app v1.2)

All five features are app-level OVL1 message types on `PRIVATE_APP` — the
radio delivers per-channel-decrypted packets to any client, so no firmware
changes were needed. Older clients ignore unknown types (forward compatible).

1. **Profiles** — new Profile tab. Locally stored, per-archetype templates:
   offroader (vehicle make/model/color, mods, recovery-gear checkboxes, "can
   give a tug"), camper/RVer (rig type, site name/number, nights), hiker
   (trailhead, planned route, expected return), plus a medical-notes field
   with its own stricter share setting. Share modes: Off / Ask me (phone
   prompt per request, with optional medical include) / Convoy auto-share /
   Public beacon. Sharing runs on `PROF?` (targeted request, long-press a
   node) → `PROF` (compact k=v, ~190-byte cap) with `PROFH` hash beacons so
   receivers only re-request on change. Medical is never public; received
   profiles are listed in the tab, tap to view.
2. **SOS profile cards** — every SOS now sends `SOSPROF` right after it on
   the same channel: vehicle/rig/route descriptor + party + medical notes.
   Receiving clients show it inside the SOS alert dialog
   ("RED JEEP WRANGLER / Party: 2 adults 1 kid / Medical: insulin-dependent").
   Medical inclusion here is a deliberate emergency override, labeled next
   to the medical field.
3. **Trail-assist tier** — SOS tab gains a "TRAIL ASSIST" button (amber,
   visually distinct from red SOS): pick kind (tug / jump / tools / other) +
   optional note. Goes to the convoy (or public channel without one).
   Receivers get ONE calm tone and a non-siren dialog with a map pin —
   getting stuck is not dying, and the alert reflects that. Cancel
   propagates like SOS cancel.
4. **Hazard pins** — Map tab "HAZ" button: type (washout/tree/water/rock/
   mud/snow/other), severity 1–3, expiry 6/12/24/48 h, note, and a
   convoy-only-vs-public scope toggle. Rendered as severity-colored diamonds
   on the map; expired pins are swept on receive, on Map-tab entry, and every
   5 minutes. Re-reports replace the old pin.
5. **Overdue check (dead-man switch)** — Profile tab (and SOS tab): set a
   return time, arm. The app tracks check-ins and significant GPS movement
   (>100 m). At deadline + 30 min grace with neither, a loud local alert
   fires ("check in now — the convoy will be notified in 10 minutes") with
   I'M OK / DISARM; 10 min later `OVERDUE` broadcasts the profile-lite card
   + last known position to the convoy (or primary). Any "I'm OK" check-in
   disarms the chain. Implemented with `AlarmManager`
   (`setExactAndAllowWhileIdle`, `SCHEDULE_EXACT_ALARM` permission, inexact
   fallback if revoked) so deadlines survive Doze and process death; if the
   radio isn't linked at escalation, the broadcast queues and flushes on the
   next connect. Honest caveats, stated in-app: exact alarms can still slip
   minutes in deep Doze (keep the phone charged); Android 10+ blocks the loud
   local alert activity when the app isn't in the foreground (the convoy
   OVERDUE broadcast still fires — the alert dialog is the only part that
   needs the app visible, so keep it foreground on critical legs); and a
   reboot clears alarms (re-opening the app re-arms via resync).

## Phase 2 (planned) — group coordination

Rally points with live ETAs, camp bulletin board on the Sentinel
(store-and-forward), geofence alerts for kid/dog trackers.

## Phase 3 (planned) — camp utility

Weather-over-mesh injection (a connected node rebroadcasts NOAA alerts),
trackback navigation (reverse your breadcrumb trail), relay health
broadcasts (Sentinel battery/solar), red-screen night mode.
