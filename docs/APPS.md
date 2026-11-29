# Outpost Apps — downloadable expansion apps platform spec

Status: APPROVED by owner (2026-10-22, all Part 13 decisions resolved).
P0 (catalog + validator + launch packages) built 2026-10-22 — see
docs/APPS-P0.md. Runtimes (P1 deck, P2 Android) not yet built.
Direction (owner, locked 2026-10-22): Outpost gets an **Apps section** of
downloadable expansion apps modeled on WadaMesh / MeshCore's on-device store.
Apps are **Lua** — one package runs on the T-Deck-class firmware and on the
Android app. The catalog is **hosted on the OGT website**
(offgridtactix.com, Cloudflare Pages). The sandbox **never exposes keys/PSKs**.

Sources: WadaMesh store behavior as captured by the owner (screenshots + video,
2026-10-22) and wadamesh.com's store page; deck UI structure
(`firmware/src/graphics/OutpostUI.cpp/.h`, synced into the Meshtastic fork by
`firmware/setup.sh`); Android `MainActivity.kt` (app 0.9.8); site bundle
`~/workspace/offgridtactix-site/` (static Pages tree: `index.html`,
`console/`, `downloads/`, `assets/`); rigor/format follows
`docs/SETTINGS-BLUEPRINT.md`.

---

## Part 1 — Goals and non-goals

### Goals

- **G1. One app, every screen.** An expansion app is a single Lua package.
  The same package installs and runs on an ESP32-class deck (T-Deck first)
  and in the Android app. Authors write once; the catalog lists once.
- **G2. A real store, OGT-hosted.** Browsing, install, remove, and update
  happen on the device itself (deck over its own Wi-Fi; phone over its own
  connection), against a static catalog on offgridtactix.com — no server,
  no account, no app-store intermediary.
- **G3. Installed means offline.** An installed app runs fully offline
  forever. The mesh is the network these apps live on; the internet is only
  the delivery truck.
- **G4. The radio stays a radio.** No app can hang, crash-loop, drain, or
  spam the host. Hard caps on CPU, memory, and mesh airtime, enforced by the
  host, not by author good behavior.
- **G5. Keys are unreachable.** The sandbox API contains no path to channel
  PSKs, admin keys, private profile fields (incl. medical), or raw config.
  This is structural (the functions do not exist), not a permission prompt.
- **G6. Zero nav disruption.** The locked 7-tab navigation
  (HOME NODES CHAT SOS ROOMS PROFILE SETUP) does not change. Apps are
  reached from **SETUP** in both clients, plus an optional Home tile.

### Non-goals (v1)

- **N1. No third-party catalogs.** v1 reads exactly one catalog: OGT's.
  (Open decision D4.)
- **N2. No console store.** The desktop console neither hosts nor installs
  apps in v1. (P3 candidate: console as a deck-app manager/sideload tool.)
- **N3. No nRF52 / RP2040 targets.** No Wi-Fi and no RAM headroom; those
  boards stay core-firmware devices (see Part 10 platform matrix).
- **N4. No app-to-app communication, no background daemons.** One app runs
  in the foreground at a time; closing it stops it. (Widgets are host-drawn,
  see Part 7.)
- **N5. No network access from inside an app.** No sockets, no HTTP. An app
  cannot phone home; only the host's store component talks to the catalog,
  and only when the user opens it.
- **N6. No native code.** Lua source (plus inert assets) is the only thing a
  package may contain. No `.so`, no DEX, no WASM in v1.

---

## Part 2 — Where Apps live (the nav is locked)

**Design point, explicit:** the 7-tab bar is a locked owner decision and
stays exactly as it is on deck and phone. Apps get **no eighth tab**.

- **Deck:** SETUP gains an **APPS** row (alongside the existing Setup
  sections). It opens a full-screen Apps view with two segments —
  **Installed** and **Store** — echoing WadaMesh's Apps/Built-in tabs.
  Installed apps launch from the Installed segment. An update count badge
  appears on the SETUP row when the cached catalog shows newer versions.
- **Android:** the SETUP tab's existing **Tools grid** gains an **APPS**
  tile, and the Apps screen mirrors the deck's (Installed / Store). The
  tile carries the update badge. (Tools today: Radio Log, Traceroute,
  Field Guide, Almanac, Trip Log, Backup & Data, User Manual — Apps joins
  as a peer tile, it does not displace any.)
- **Home tile (optional, recommended):** the live signal widget (Part 7) is
  a native Home element on deck and phone. Tapping it opens RF Monitor if
  installed, else a native mini-view with an "install RF Monitor" hint.
  The widget is the store's best advertisement and needs no tab.

---

## Part 3 — Catalog and packages

### 3.1 Package layout

A package is one ZIP file (stored or deflated entries), extension `.oapp`:

```
rfmonitor-1.0.0.oapp
├── manifest.json      (required, exact schema in 3.3)
├── main.lua           (required, entry point named in manifest)
├── icon.png           (optional, 96×96 max; else a letter tile is drawn)
└── assets/            (optional, inert files: images, data tables)
```

Rules:

- Package contains **files only** — no symlinks, no absolute paths, no `..`.
  Hosts reject any entry that would extract outside the app's folder.
- `main.lua` must be plain Lua source in the **common subset** (Part 5.3).
  Bytecode is rejected (it is platform- and version-specific, and unauditable).
- Assets are inert: the host never executes anything from `assets/`.

### 3.2 Identity and version rules

- **id**: lowercase slug, `[a-z0-9][a-z0-9-]*`, ≤ 32 chars, unique in the
  catalog, **never reused or renamed** once published (installed apps are
  keyed by id; renaming orphans them). First-party ids are bare
  (`rfmonitor`); a future third-party program would use a prefix
  (`acme-wardrive`). One flat namespace, curated.
- **version**: `MAJOR.MINOR.PATCH`, compared numerically. A catalog entry
  with a version ≤ the installed version is not an update.
- **api**: every package declares the host API level it needs (Part 5.4):
  `"api": {"min": 1, "max": 1}`. A host whose API level falls outside the
  range refuses the install with a plain reason ("needs a newer Outpost")
  — never a half-install, never a crash at launch.
- **Size guidance**: typical app ≤ 256 KB packaged; **hard cap 1 MB** in v1
  (SD and phone storage are plentiful; the cap exists to keep downloads
  honest on slow Wi-Fi and review feasible). Catalog shows size before Get.

### 3.3 Catalog manifest (hosted)

One JSON document lists everything. Worked example — this is the actual
shape P0 publishes:

```json
{
  "catalog": 1,
  "generated": "2026-11-01T00:00:00Z",
  "apps": [
    {
      "id": "rfmonitor",
      "name": "RF Monitor",
      "version": "1.0.0",
      "api": { "min": 1, "max": 1 },
      "platforms": ["deck", "android"],
      "category": "Radio tools",
      "tagline": "Your channel at a glance, and every packet you hear.",
      "description": "Live RSSI and noise as tiles and a filled chart, with the noise floor dashed underneath, and the packets heard most recently with their type, signal bars, SNR and hop count.",
      "author": "OFFGRID TACTIX",
      "size": 48213,
      "sha256": "9f2c…(64 hex chars, of the .oapp file)…",
      "package": "pkg/rfmonitor-1.0.0.oapp",
      "capabilities": ["rf-feed", "packets"]
    },
    {
      "id": "breakout",
      "name": "Breakout",
      "version": "1.0.0",
      "api": { "min": 1, "max": 1 },
      "platforms": ["deck", "android"],
      "category": "Games",
      "tagline": "Classic brick-breaker.",
      "description": "Trackball, touch, or keys move the paddle.",
      "author": "OFFGRID TACTIX",
      "size": 9210,
      "sha256": "…",
      "package": "pkg/breakout-1.0.0.oapp",
      "capabilities": []
    }
  ]
}
```

Notes on the schema:

- `catalog` is the schema version of the manifest itself, independent of
  any app version. Hosts ignore unknown fields (forward-compatible).
- `capabilities` is a display-and-review list drawn from a fixed vocabulary
  (Part 9.3) — it tells the user, before Get, what an app can touch
  ("sends messages", "reads position", "hears packet metadata"). It is
  descriptive metadata for a curated catalog, not a runtime permission
  system: the sandbox functions an app may call are the real boundary.
- `sha256` is over the exact `.oapp` bytes served. Hosts verify after
  download and before extraction; a mismatch deletes the download and
  says so. (Integrity + corruption check. Authenticity comes from HTTPS
  to the OGT domain + curation, Part 9.)

### 3.4 Hosting layout and publishing

The site bundle gains one directory; nothing existing moves:

```
offgridtactix-site/
├── index.html            (unchanged)
├── console/              (unchanged)
├── downloads/            (unchanged)
└── apps/
    ├── catalog.json      → https://offgridtactix.com/apps/catalog.json
    └── pkg/
        ├── rfmonitor-1.0.0.oapp
        ├── airtime-1.0.0.oapp
        └── breakout-1.0.0.oapp
```

- Hosts fetch `catalog.json` with a plain HTTPS GET, cache it (deck: on SD;
  phone: app-private storage), and fetch packages from the same origin.
  `catalog.json` is served with a short cache lifetime; packages are
  immutable per version (a fixed version's bytes never change — a fix is a
  new version), so packages may be cached hard.
- **Publishing a new app or version** rides the existing site workflow, no
  new infrastructure: (1) build the `.oapp`; (2) run the P0 catalog tool
  (Part 11) which validates the package, computes sha256/size, and rewrites
  `apps/catalog.json`; (3) drop package + catalog into the bundle; (4)
  redeploy via the same Cloudflare Pages direct-upload used for site v2;
  (5) devices see it next time their store refreshes. Rollback = redeploy
  the previous catalog; devices never auto-downgrade.
- Old package versions may stay in `pkg/` (they're small) so a pinned
  catalog remains installable; pruning is a bundle-hygiene choice, not a
  protocol event.

---

## Part 4 — Store UX per client

Common flow (both clients, WadaMesh-shaped): open Apps → **Store** segment
lists catalog entries (letter/icon tile, name, version, one-line tagline,
**Get** button) → tap Get → download with progress → verify sha256 →
extract into the app's folder → entry moves to **Installed** and launches.
Installed entries offer **Open**, **Remove**, and show **Update** in place
of Get when the catalog has a newer compatible version. An aggregate
update count badges the SETUP entry point (Part 2). No account, no
sign-in, no purchase flow — every app in v1 is free.

### 4.1 Deck (T-Deck-class, ESP32)

- The Store segment requires **Wi-Fi on and joined** and an **SD card
  present** — the owner's stated constraints, enforced with plain-language
  empty states ("Store needs Wi-Fi — turn it on in SETUP → Connectivity",
  "No SD card — apps live on the card"). Browsing the **Installed**
  segment needs neither.
- Downloads go to a temp file on SD, are hash-verified, then extracted to
  `/apps/<id>/`. A failed or interrupted download leaves nothing behind.
- Launching an app takes over the screen (Part 5.2); the hardware back /
  exit gesture returns to the Apps screen, and the app's state is torn
  down completely — no resident apps.
- Battery honesty: the store shows a "Wi-Fi is on" hint state; browsing
  does not keep Wi-Fi awake after exit beyond the radio's own settings.

### 4.2 Android

- Same two segments inside the Apps screen (SETUP → Tools → APPS). The
  phone's own connectivity is used; metered-connection downloads warn
  above 512 KB (in practice: never in v1, given the 1 MB cap).
- Packages download to app-private cache, verify, and extract to
  app-private storage `apps/<id>/`. Remove deletes the folder including
  the app's stored data (with a confirm that says data goes too).
- The app process hosts Lua on a background thread (Part 5.5); Android
  lifecycle (rotation, backgrounding) suspends the app view cleanly —
  an Outpost app never runs while the phone app is backgrounded (N4).

### 4.3 Offline behavior

- **Installed apps: fully offline, indefinitely.** No license check, no
  phone-home, no expiry.
- **Catalog:** cached at last successful fetch and browsable offline
  (clearly stamped "last updated …"). Get is disabled offline except for
  packages already in the download cache (in practice: none).
- **Update badges** derive from the cached catalog; a badge may be stale
  offline and says nothing until the next refresh. Refresh is manual
  (open the Store) or opportunistic when the host is already online —
  never a background poll (deck battery; phone politeness).

---

## Part 5 — Lua runtime design

### 5.1 One language level, deliberately

Both hosts implement the **same API level** (Part 5.4) over Lua. The deck
embeds the C Lua interpreter in the firmware; Android vendors a pure-JVM
Lua engine (**LuaJ**, BSD-style license, source vendored into the repo like
everything else in the zero-dependency app — the app stays self-contained,
it gains no fetched dependency). The two engines do not implement
identical Lua versions (LuaJ tracks Lua 5.2 semantics; current C Lua is
5.4), so packages are written to the **common subset** (5.3):

- No integer-division `//`, no bitwise operators, no `goto` in v1 apps.
- Numbers are doubles on both hosts (deck interpreter built with float
  numbers to match, and to fit the FPU-less cost profile).
- Only the standard libraries the host explicitly opens: `base` (minus
  `dofile`/`loadfile`/`require` of arbitrary paths), `table`, `string`,
  `math`, `utf8` where available. **`os` and `io` are not opened** — time
  comes from `time.*`, persistence from `store.*` (Part 6).
- The P0 validator lints packages for out-of-subset syntax features it can
  detect and for banned globals; runtime absence of a global fails the
  same way on both hosts (nil call → host catches, app exits with a
  readable error, crash counter increments — Part 5.2).

### 5.2 Deck runtime (firmware)

- **Embedding:** Lua interpreter linked into the Outpost firmware fork,
  initialized lazily on first app launch (zero cost when never used).
  One `lua_State` per running app; one app at a time.
- **Storage:** app folder `/apps/<id>/` on SD (extracted package +
  `data/` for `store.*`). No SD → no apps (store explains; nothing
  pretends otherwise).
- **Scheduling:** the app runs in a dedicated FreeRTOS task at priority
  **below** the radio and UI tasks. The UI owns the framebuffer; the app's
  `ui.*` calls draw into an off-screen canvas the UI composites on its
  own frame tick. An app can never block the UI thread — it has no access
  to it.
- **CPU cap:** an instruction-count hook (`lua_sethook`) gives each app a
  slice budget per frame tick (~200k instructions); exceeding the slice
  yields to the next tick. A separate wall-clock watchdog (500 ms without
  yielding, e.g. a C-boundary stall) kills the state.
- **Memory cap:** a custom allocator enforces a per-app ceiling
  (recommended 512 KB, PSRAM-backed on T-Deck) and fails allocations past
  it — the app errors, the radio doesn't.
- **Crash discipline:** host catches every Lua error at the app boundary.
  A per-app crash counter (NVS) auto-disables an app after 3 crashes
  ("Breakout crashed 3 times — disabled; tap to re-enable"), so a bad app
  can never boot-loop or wedge the deck. Launch is always user-initiated,
  never at boot.
- **Power:** a running app holds no wakelock beyond the screen's own; when
  the screen sleeps, the app task is suspended.

### 5.3 Android runtime

- LuaJ (vendored source) runs each app in its own globals on a dedicated
  background thread; UI calls marshal to the main thread and draw into the
  app's view with the same canvas model as the deck (Part 6 ui.* is
  written against a virtual canvas both hosts implement).
- Equivalent caps: instruction hook for slice budgeting, a counting
  allocator ceiling (recommended 4 MB — phones are roomier; the *API* is
  identical even where caps differ), watchdog thread kills a runaway app.
- The app view is a normal Android view inside the Outpost app; the system
  Back button exits the app to the Apps screen (consistent with the
  owner's app-wide prominent-Back rule — sub-pages get a real BACK button;
  the Apps screen provides one natively above the app canvas).

### 5.4 API versioning

- The host exposes **`OUTPOST_API = 2`** (both platforms, incremented only
  when the sandbox surface changes incompatibly; additive functions do
  not bump it — old hosts simply lack them, and `api.max` guards authors
  who use them). Level 2 (Android host 0.9.52) is level 1 plus the
  `map.*` namespace below, gated by the `map-layer` capability
  (ALPR-ALERTS-SPEC §4); level-1 apps run unchanged on a level-2 host —
  compatibility is `OUTPOST_API >= api.min`.
- Manifest `api.min`/`api.max` is checked at **browse** time (incompatible
  apps show greyed with the reason, not hidden — the user learns an update
  exists for *them*), at **install** time, and at **launch** time (a
  firmware downgrade must not strand a crashing app: launch refuses with
  the same plain reason).
- API changelog lives in this document's appendix once P1 freezes level 1.

---

## Part 6 — Sandbox API v1

Conventions: all functions live in host-provided namespaces; callbacks
registered by the app are invoked by the host between slices; every
function that can fail returns `nil, err` rather than throwing across the
boundary. Node identifiers are node numbers (the `!a1b2c3d4` form as a
string) exactly as the rest of Outpost presents them.

### ui.* — the app's screen

| Function | Notes |
|---|---|
| `ui.size()` → w, h | Canvas size in px (host-scaled) |
| `ui.clear(color)` | Colors are `"#RRGGBB"` or palette names (`amber`, `green`, `red`, `dim`) matching Outpost's UI |
| `ui.text(x, y, str, {size=, color=, align=})` | Host font stack only |
| `ui.rect(x, y, w, h, {fill=, stroke=})`, `ui.line(x1,y1,x2,y2,{color=,width=})`, `ui.circle(x,y,r,{...})` | Primitives for charts/dials |
| `ui.chart(series, {min=, max=, fill=, dashed2=})` | The RF Monitor primitive: a scrolling series with optional second dashed series (noise floor) — `ui.chart({sig, noise}, {dashed2=true})`. A provided `min`/`max` pins that end of the scale; the unset end auto-scales |
| `ui.title(str)`, `ui.status(str)` | Standard header / status line in Outpost styling |
| `ui.list(items, {on_select=})` | Scrollable list, host-rendered |
| `ui.field(label, value, {on_submit=})` | Text entry (deck keyboard / phone IME) |
| `ui.button(label, {on_tap=})` | A real button (owner's rule: actions look like buttons) |
| `ui.toast(str)` | Transient notice |
| `ui.on_key(fn)`, `ui.on_tap(fn)`, `ui.on_ball(fn)` | Input: keys, touch (x,y), trackball deltas (deck); phone maps ball→swipe |
| `ui.exit()` | Ask host to close the app |

### mesh.* — talking on the mesh (narrow on purpose)

| Function | Notes |
|---|---|
| `mesh.me()` → nodenum | Own node number |
| `mesh.rooms()` → list | Rooms/channels this radio belongs to: `{index=, name=, private=}` — **names and indexes only, never PSKs** |
| `mesh.send_chat(target, text)` | `target` = room index or nodenum (DM). Goes out as ordinary Outpost chat on PRIVATE_APP conventions the host already uses. **Rate-limited by the host** (Part 9.2) |
| `mesh.on_chat(fn)` | `fn{from=, room=|dm=true, text=, time=}` for traffic addressed to this node — the app sees what the user sees, nothing more |
| `mesh.ping(nodenum, fn)` | Round-trip probe with callback `fn{ms=|nil}` (Ping app; rides traceroute-style requests the host already supports) |

### rf.* — the radio feed (Part 7 defines the data)

| Function | Notes |
|---|---|
| `rf.on_sample(fn)` | `fn{t=, snr=, rssi=, noise=}` per heard packet / idle sample |
| `rf.on_packet(fn)` | Metadata only: `fn{from=, type=, snr=, rssi=, hops=, bytes=, air_ms=}` — **no payload** |
| `rf.stats()` → table | Session counters: rx/tx packets, tx airtime ms, channel utilization %, duty-cycle window figures |
| `rf.noise_floor()` → dB | Current host estimate |

### pos.* — position (own radio's GPS / phone location as the host sees it)

| Function | Notes |
|---|---|
| `pos.get()` → `{lat=, lon=, alt_m=, speed_kmh=, course=, sats=, fix=}` or nil | Own position only |
| `pos.on_update(fn)` | Called when own position changes materially |
| `pos.bearing_to(lat, lon)` → deg, `pos.distance_m(lat, lon)` → m | Pure helpers (also used on node positions from `node.*`) |

### node.* — read-only mesh directory

| Function | Notes |
|---|---|
| `node.list()` → list | `{num=, name=, short=, snr=, last_heard=, lat=, lon=, kind=}` — **public** profile/represents data only (kind = Person/Vehicle/… incl. `tp`/`tt` descriptors) |
| `node.get(num)` → entry or nil | Same shape, one node |

There is deliberately **no** profile body, no medical, no friends-graph,
no audience data here — apps see the public map the user sees.

### store.* — per-app persistence

| Function | Notes |
|---|---|
| `store.get(key)` → value or nil | Values are strings/numbers/booleans or flat tables thereof |
| `store.set(key, value)`, `store.del(key)`, `store.keys()` | Scoped to this app's folder only; host enforces a per-app quota (recommended 256 KB) |

### time.* — clocks and sky

| Function | Notes |
|---|---|
| `time.now()` → epoch s, `time.local()` → `{h=, m=, s=, y=, mo=, d=}` | Host clock |
| `time.every(ms, fn)` → timer, `time.after(ms, fn)` → timer, `time.cancel(timer)` | Host-scheduled; timers die with the app |
| `time.sun(lat, lon, epoch)` → `{rise=, set=, solar_noon=}`, `time.moon(epoch)` → `{phase=, illum=}` | Same math as the native Almanac, exposed (ProTreck-class apps) |

### sensors.* — local hardware, read-only

| Function | Notes |
|---|---|
| `sensors.env()` → `{temp_c=, hum=, humidity=}` or nil | The node's own attached environment sensor if present (the Settings blueprint's Sensors & IoT category configures it; apps only read). `humidity` is a legacy alias of `hum`; the host reports no pressure, so there is no `press_hpa` |
| `sensors.battery()` → `{pct=, volts=, voltage=}` | Own device. `voltage` is a legacy alias of `volts`; the host does not report charge state, so there is no `charging` |

### log.*

| Function | Notes |
|---|---|
| `log.d(msg)`, `log.i(msg)`, `log.w(msg)` | Into the host's radio/session log, prefixed with the app id — how app bugs get diagnosed in the field |

### map.* — host map layers and datapacks (API 2)

The whole namespace exists only for apps whose manifest declares the
**`map-layer`** capability; an app without it does not get the table at
all. Layers are declared statically in the manifest's `map_layers`
block (id, title, glyph, callout fields, actions) — the app supplies
points and state, the host owns rendering, the map UI, and storage.
Shipped in the Android host at API 2 (0.9.52, ALPR-ALERTS-SPEC §4–§5);
the first consumer is Flock Off (ALPR camera layers fed by datapacks).

| Function | Notes |
|---|---|
| `map.layers()` → list | This app's declared layers: `{id=, title=, visible=, points=}` (`points` = current point count when the host knows it) |
| `map.set_visible(layer_id, on)` → bool | Show/hide the layer on the host map; persisted by the host |
| `map.set_points(layer_id, points)` → `true` or `nil, err` | Replace a layer's inline points: `{id=, lat=, lon=, kind=, source=, date=}`. Host cap 2000 points — over it the call fails with `err="cap"` before any list is built. Datapack-fed layers ignore inline points |
| `map.on_callout(layer_id, fn)` | `fn{point_id=, action=}` when the user acts on a point's callout plaque (e.g. the `mute` action). Persists across frames (not dropped by `ui.clear`); passing a non-function clears it |
| `map.on_packs_changed(fn)` | *(0.9.56)* `fn()` — no arguments — fired when this app's datapack state changes: a download, update, or delete completed, whichever surface initiated it (in-app `download_pack`, the host pack-manager sheet, or the store's uninstall cleanup). Screens that display pack state re-render on it and re-read `map.datapacks()` — the event carries no state, so it can never be stale. Persists across frames; passing a non-function clears it |
| `map.focus(lat, lon)` | Center the host map on a point and open it; `map.focus()` with no coordinates just opens the map |
| `map.datapacks(family)` → list | The family's packs as the host sees them: `{id=, name=, version=, state=, cameras=, date=, update=}` — `state` is `"none"`, `"downloaded"`, or `"update"` (a newer catalog version exists); `date` (epoch s) and `cameras` describe the installed pack when there is one |
| `map.download_pack(pack_id, fn)` | Ask the host to download, checksum-verify, and install a catalog pack; `fn(ok, err)` on completion. The app itself has no network (N5) — this rides the host's store machinery, like the catalog fetch |
| `map.open_packs(family)` | Open the host's native pack-manager sheet (download / update / delete with the host's own UI and copy) |
| `map.my_fix()` → `{lat=, lon=, …}` or nil | The host's own current fix, for filing marks — lets a `map-layer` app work without holding the `position` capability |
| `map.mutes(layer_id)` → list | Point ids the user has muted on this layer (host-stored, on-device only) |
| `map.set_muted(layer_id, point_id, on)` | Mute/unmute a point; a muted point stays on the map, dimmed |
| `map.marks(layer_id)` → list | The user's own marks: `{id=, point_id=, lat=, lon=, note=, created=}` (epoch s) |
| `map.add_mark(layer_id, lat, lon, note)` → id or `nil, err` | File a mark against the mapped point nearest the given fix; `err="far"` when no mapped point is within 25 m |
| `map.del_mark(layer_id, mark_id)` → bool | Delete one of the user's marks |
| `map.share_text(filename, text)` | Hand text to the host share sheet — the only way app data leaves the device, and only user-addressed (e.g. a marks GeoJSON export) |
| `map.log()` → list | This app's host-kept event lines `{t=, text=}` (epoch s) — mute and mark events the host records on the app's behalf; proximity alerts join the same log (0.9.58) |

### alert.* — host proximity alerts (API 2)

The whole namespace exists only for apps whose manifest declares the
**`alerts`** capability AND an `alerts` declaration block
(`{service="proximity", points="datapack:<family>", copy="<noun>"}`) —
the validator fails a package that has one without the other. This is
the one bounded exception to the no-background rule (N4): the app
hands the host a pure-data **registration**; the host evaluates it
natively against the phone's own fixes and posts the notification
itself. No Lua runs in the background, ever. Shipped in the Android
host at API 2 (0.9.58, ALPR-ALERTS-SPEC §6–§7); the first consumer is
Flock Off v1b. Removing the app removes its registrations in the
same delete that removes its data.

| Function | Notes |
|---|---|
| `alert.register({radius_m=, heading_gate=, min_speed_ms=, cooldown_s=, sound=})` → `true` or `nil, err` | Create or replace this app's watch over its declared datapack family. Defaults: radius 300 m (accepted range 100–2000), heading gate on, minimum speed 3 m/s, cooldown 43200 s (12 h), sound on. `err="permission"` when the phone has granted no location permission at all; `err="unsupported"` when the app declares no alerts block. Re-registering (a settings change rides this path) re-baselines silently |
| `alert.unregister()` → `true` | Stop evaluation; the location service stops when the last registration goes away |
| `alert.state()` → `{registered=, permission=, fixes=, last_alert=, units=}` | `permission` is `"background"`, `"foreground"` (alerts degrade to while-the-app-is-open, and the app must say so), or `"none"`; `fixes` counts evaluated fixes; `last_alert` is epoch s (0 = never); `units` is `"metric"` or `"imperial"` — the user's Display & Units choice (0.9.59), so the app renders distances in the app's units while registrations stay in meters |
| `alert.on_alert(fn)` | `fn{point_id=, dist_m=, t=, count=}` — a delivery RECEIPT for an alert the host already posted natively (log-keeping only, §6.1). Alerts that fired while no session ran are queued host-side and drain, in order, when the app subscribes; `count` is the cluster size. Persists across frames; passing a non-function clears it (queued events then wait for the next subscribe) |
| `alert.mutes()` → list | Muted point ids on the app's alert layer — the same host mute store the map callout writes (§7.5) |
| `alert.mute(point_id)` / `alert.unmute(point_id)` | Write that store through the alert namespace; muted cameras never alert and are excluded from cluster counts |
| `alert.open_settings()` | Send the user to this app's system settings page — the second half of the background-location flow (the app shows the rationale first, §6.4) |

Evaluation (host-side, ALPR-ALERTS-SPEC §7): the subject is the
phone; candidates are the declared family's installed-pack tiles
around each fix plus the app's marks. Per camera: decision band
B = max(clamp(10% of radius, 10, 50), fix accuracy); an alert fires
on a witnessed approach — distance ≤ radius − B, closing, bearing
within ±45° of course (heading gate on), speed at or above the
floor — and re-arms only outside radius + B with the per-camera
cooldown expired. Cameras within 50 m of the approached camera join
one alert that names the count. Registration, settings changes,
pack updates, and service start all baseline silently: already
being inside a camera's radius when alerts arm never fires one.

### Deliberate absences (the boundary, stated once, completely)

- **No key material**: no function returns a channel PSK, admin key, or
  private key — including indirectly (no raw config reads at all).
- **No config writes**: no `set_config`/`set_module_config`/admin verbs.
  Apps cannot change the radio's settings, owner, channels, or region.
- **No raw radio control**: no arbitrary port sends, no raw LoRa
  parameters, no frequency control. `mesh.*` is the whole radio.
- **No filesystem**: no `io`, no paths. `store.*` is the only persistence
  and it cannot name another app's data.
- **No network**: no sockets/HTTP/DNS (N5).
- **No code loading**: no `dofile`/`loadfile`/`loadstring`/`require`
  beyond the package's own modules at launch (host whitelists intra-package
  `require` of sibling files listed in the package).
- **No private user data**: no medical/profile bodies, no chat history
  beyond live `on_chat` delivery, no contacts/friends internals.
- **No background execution** (N4) and **no inter-app calls** (N4).

---

## Part 7 — The RF data feed and the home signal widget

RF Monitor is the flagship launch app, and it needs data the stock client
link does not stream. The feed is therefore a **host responsibility**, and
it doubles as the source for the home signal widget the owner asked for
after seeing WadaMesh's ("Sig 11 dB — tap for details" over a scrolling
trace).

### 7.1 What the radio layer must surface

In the firmware fork, the radio interface already sees every received
packet with its `rx_snr` / `rx_rssi` (stock MeshPacket fields) and knows
every transmission's airtime. The Apps host layer adds a thin sampler:

- **Per heard packet:** timestamp, snr, rssi, hop count, packet type
  (mapped to Outpost's vocabulary: chat / position / nodeinfo / telemetry /
  OVL1 / routing / other), byte length, estimated airtime.
- **Noise floor:** periodic idle-channel RSSI sampling between packets
  (the SX126x reports channel RSSI while receiving; the sampler tracks a
  slow percentile so the "floor" is a floor, not the last loud packet).
- **Session counters:** rx/tx packet counts, cumulative tx airtime,
  channel-utilization estimate over a sliding window, and the region
  duty-cycle budget the stock firmware already tracks — `rf.stats()`.

The same sampler runs in the Android app, fed by the packets the app's
existing radio link already decodes (the link sees SNR per packet today);
its noise-floor figure is necessarily coarser (the phone only hears what
the radio forwards) and the API says so — `rf.noise_floor()` may return
nil on Android, and RF Monitor renders the dashed line only when present.

### 7.2 Retention

The feed is a **ring buffer in RAM** (recommended: last 600 samples /
session counters since host start). Nothing is written to disk by the
feed itself; an app that wants history (Wardrive) persists via `store.*`.

### 7.3 The home signal widget (native, not an app)

- A native element on HOME in both clients: current signal figure
  ("Sig 11 dB" — last heard SNR, or noise-relative margin when the host
  has a floor estimate) over a scrolling trace of the ring buffer, flat at
  the floor with blips as packets arrive — the behavior the owner filmed.
- It renders **whether or not RF Monitor is installed** (it's ~free once
  the feed exists) and is the tap target described in Part 2: tap → RF
  Monitor if installed, else a native mini-view (current stats from
  `rf.stats()` equivalents) with an install hint.
- Deck HOME already shows live stats; the widget slots into that layout —
  it does not displace SOS or any locked element, and it is not a tab.

**Addendum — the Home widget deck (owner, 2026-10-22).** The single
signal widget generalizes into a widget system: Home reserves space
for **at least three widget slots**, and the firmware ships with
**three default widgets enabled** (owner-approved trio: Signal; Mesh
status — nodes heard / unread / TX-RX; Sun & position — GPS fix +
sunrise/sunset from the native Almanac math). The available-widgets
list draws from TWO sources: built-in widgets wrapping existing
features (Almanac astro, Trip, Station weather, convoy status…),
and widgets DECLARED by installed Expansion Apps (a manifest
capability rendered through the same sandboxed ui surface; tap
opens the app). Widgets are glanceable only — no interaction beyond
tap-to-open — refresh-throttled for battery, and a widget whose app
is removed or disabled vacates its slot back to an available
built-in. The signal widget (D2) is slot #1 of this deck, ON by
default and toggleable like any other.

---

## Part 8 — Launch apps (P1/P2 ship set)

### 8.1 RF Monitor — "Your channel at a glance, and every packet you hear"

- **Screens:** (1) Tiles row: live SNR, RSSI, noise floor, margin above
  the decode limit for the current modem preset, packet rate. (2) The
  filled signal chart with the noise floor dashed underneath (scrolling,
  `ui.chart`). (3) Recent packets list: type icon, sender, signal bars,
  SNR, hops; tap a packet for detail (route, size, airtime, margin).
- **APIs exercised:** `rf.on_sample`, `rf.on_packet`, `rf.stats`,
  `rf.noise_floor`, `ui.chart`, `ui.list`, `node.get` (sender names).
- **Why first:** it is the app the owner explicitly wants, it forces the
  Part 7 feed into existence, and it is read-only — the safest possible
  first citizen of the sandbox.

### 8.2 Airtime — "How busy the channel really is"

- **Screens:** big live channel-load figure; session average and peak;
  filled chart of load against the region duty-cycle limit; a bar
  splitting airtime into received vs transmitted; a per-node top-talkers
  list (from packet metadata + `node.get` names).
- **APIs exercised:** `rf.stats`, `rf.on_packet`, `ui.chart`, `ui.list`.
- **Why second:** same feed, zero new API — proves the platform serves
  more than one app from one capability, and it's genuinely useful for
  convoy discipline ("who is eating the channel").

### 8.3 Breakout — the hello-world with a paddle

- **Screens:** one — the game. Trackball rolls the paddle on deck,
  touch/swipe on phone, keys everywhere. Score in `store.*`.
- **APIs exercised:** `ui.*` primitives + input callbacks, `time.every`,
  `store.*`.
- **Why at all:** it is the sandbox's canary. If Breakout runs at a steady
  frame rate inside the caps on a T-Deck, the scheduling story is true; it
  exercises input paths neither radio app touches; and — per WadaMesh —
  a store with a game in it feels alive. Deliberately tiny (≤ 16 KB).

---

## Part 9 — Follow-on catalog (mapped to Outpost)

| App (their name → ours) | What it becomes in Outpost | Key APIs | Notes |
|---|---|---|---|
| Wardrive | **Mesh Surveyor** — two modes: Active probes on an interval while you drive a route and logs replies with GPS; Passive sends nothing and logs every packet heard (sender, signal, GPS) into a survey you can review/export via the host | `mesh.ping`, `pos.*`, `store.*`, `rf.on_packet` | The flagship follow-on for overlanding: convoy route planning. Export rides the host (file on SD / share sheet), not the app. (Named Coverage Survey at launch; renamed to Mesh Surveyor by the owner, 2026-10-22. Passive mode added in 1.1.0 the same day.) |
| GPS Compass | **Compass** — rose from GPS course (deck has no magnetometer guarantee), live fix quality, bearing + distance to a chosen contact | `pos.*`, `node.*`, `ui.*` | Bearing-to-contact is the field feature; pairs with node cards |
| Nearby | **Nearby** — nodes on a plot/map sorted by distance with bearing and live updates | `node.list`, `pos.*` | Reuses the app's plotting conventions; on the deck it's a radial plot, not tiles (deck tile maps are their own queued feature) |
| MECP | **Coded Emergency (MECP)** — structured emergency messages: pick severity + situation codes, attach people/counts, send as a compact coded chat; receivers render it expanded | `ui.field/list`, `mesh.send_chat`, `mesh.on_chat` | Must be designed *with* the SOS system, not beside it: coded messages complement the SOS tab, never replace it; code tables ship as package assets so they version with the app |
| Trip Odometer | **Trip Computer** — distance, elapsed, avg/max speed, elevation gain/loss over `pos.*` | `pos.*`, `store.*`, `time.*` | The native Trip Log already exists; as an app it proves the pos API's depth and becomes the template for third-party trip tools |
| ProTreck (astro half) | **Astro** — sun/moon, alarms | `time.sun/moon`, `time.every` | Native Almanac covers the data today; the app version is the SDK sample for `time.*` |
| Ping | folds into Mesh Surveyor + a standalone **Ping** if wanted | `mesh.ping` | RTT display is one screen; cheap |
| SD Scan | **— not ported** | — | It needs filesystem access the sandbox deliberately never grants (Part 6). Honest exclusion: the correct Outpost answer is "apps can't do that here", said once, in the catalog's FAQ |

---

## Part 10 — Security and curation

### 10.1 Trust model

- **One catalog, owner-published.** v1 hosts read only
  `offgridtactix.com/apps/catalog.json` over HTTPS. Publishing *is* the
  review: nothing reaches the catalog without the owner building the
  bundle and redeploying the site (Part 3.4). There is no submission
  pipeline to attack in v1.
- **Integrity:** sha256 in the manifest, verified post-download,
  pre-extraction, on both hosts. Catalog/package authenticity rests on
  TLS to the OGT domain + the owner's control of the Pages deployment.
  (Signed manifests are a known strengthening — open decision D5.)
- **Sandbox as the real boundary:** even a hypothetical malicious package
  in the catalog faces Part 6: it cannot read keys, change config, touch
  the filesystem, reach the network, or run in the background. The worst
  case is a rude foreground app the user can remove, plus bounded mesh
  behavior per 10.2.

### 10.2 Abuse caps (host-enforced)

- `mesh.send_chat`: max 1 message / 5 s per app, burst 3; messages are
  attributed in the host log with the app id. An app that hits the cap
  gets `nil, "rate"` — it cannot flood a room.
- `mesh.on_chat` delivery is the node's own traffic only; an app cannot
  subscribe to other radios' DMs or snoop rooms it isn't in (it runs on
  the user's own node, with the user's own memberships).
- CPU/memory/watchdog per Part 5; crash auto-disable per Part 5.2.

### 10.3 Capabilities vocabulary (for catalog display)

`rf-feed` (hears RF samples) · `packets` (packet metadata) · `send`
(sends chat) · `listen` (receives chat live) · `position` (own position) ·
`nodes` (public node directory) · `sensors` (own env/battery) ·
`storage` (persists data) · API 2: `map-layer` (host map layers and
datapacks, the `map.*` namespace) · `alerts` (proximity alert events,
`alert.*`) · `ble-scan` (BLE sightings, `ble.*`). The P0 validator
requires every manifest to declare the set matching the namespaces its
source actually calls (static scan — best-effort honesty for a curated
catalog, not a proof).

---

## Part 11 — Platform matrix

| Platform | Apps? | Runtime | App storage | Store transport | Notes |
|---|---|---|---|---|---|
| T-Deck (ESP32-S3) | **Yes — P1** | Embedded C Lua | SD `/apps/` | Deck Wi-Fi | Reference platform; PSRAM hosts the Lua heap |
| Other ESP32 decks (Heltec V3/V4, T-Beam, T3-S3, SenseCAP Indicator…) | Yes, as firmware matrix allows | Same | SD where present; internal flash partition fallback is an open risk (R2) | Wi-Fi where present | Small/no-SD boards may be install-count-limited; matrix verified per target during the beta phase |
| Tanmatsu (ESP32-P4 + C6) | Later | Same code, P4 host | SD | Via C6 Wi-Fi | Headless-C6 build today; Apps wait for its display story |
| Android app | **Yes — P2** | LuaJ (vendored) | App-private storage | Phone connection | Same packages as deck (G1) |
| Wear OS watch | No | — | — | — | Watch stays a focused companion; catalog not offered |
| Desktop console | No (v1) | — | — | — | N2; P3 candidate as manager/sideload tool |
| nRF52 (T-Echo, RAK4631, T1000-E class) / RP2040 | **No** | — | — | — | No Wi-Fi, no RAM headroom (N3) — core firmware only |

---

## Part 12 — Phased plan and risks

### P0 — Catalog and format (no device code)

Deliverables: this spec signed off; `apps/` tree live on the site with a
valid empty-to-three-app catalog; the **catalog tool** (a small script in
the OUTPOST repo: validate a package — manifest schema, subset lint,
banned-global scan, capability cross-check — then emit/refresh
`catalog.json` with sha256 + size); package format frozen as **API
level 1 candidate**.

### P1 — Deck runtime + store + first apps

Deliverables: Lua embedded in the firmware fork behind the caps of
Part 5.2; the Part 7 RF sampler + **home signal widget**; SETUP → APPS
(Installed/Store) with Wi-Fi/SD gating; **RF Monitor, Airtime, Breakout**
published to the catalog; manual + protocol docs updated (the manual's
release rule: a covered screen change without a manual update is
incomplete).

### P2 — Android host

Deliverables: LuaJ vendored; Apps screen in SETUP → Tools; identical
packages install from the same catalog; widget on the app Home; the three
launch apps verified side-by-side on deck + phone (same `.oapp` bytes).

### P3 — Catalog growth + hardening

Deliverables: Mesh Surveyor, Compass, Nearby, Coded Emergency (with
the SOS design pass), Trip Computer; a short **SDK guide** (the subset,
the API, a template package) so a third party *could* write one; evaluate
console-as-manager and signed manifests (D4/D5) with real usage data.

### Honest risks

- **R1. Firmware size.** C Lua + API glue is roughly 250–400 KB of flash.
  T-Deck (16 MB) absorbs it; 4 MB ESP32 targets may not, alongside the
  existing fork. Mitigation: Apps is a per-target build flag; the beta
  matrix decides which targets carry it (Part 11 already hedges).
- **R2. Storage variance.** Not every ESP32 deck has SD. Internal-flash
  app storage collides with the FS partition Meshtastic already uses;
  sizing is target-specific. v1 says SD-required on deck (owner's own
  constraint) and treats flash fallback as a later, per-target decision.
- **R3. RAM contention.** LVGL + NodeDB + a 512 KB Lua heap on an S3 is
  comfortable; on PSRAM-less ESP32 boards the cap must shrink and charts
  get simpler — the API is identical, the caps are per-target constants.
- **R4. Engine drift.** LuaJ (5.2 semantics) vs C Lua (5.4) is the
  platform's permanent tax. The common-subset rule (Part 5.1) + running
  every catalog app on BOTH hosts before publishing (a P1/P2 checklist
  item, enforced by curation) is the mitigation; an app that behaves
  differently per host fails review.
- **R5. API freeze discipline.** Level 1 must be small enough to keep
  forever (Part 6 is deliberately tight). Every future addition is
  additive or it doesn't ship; `api.max` exists because this will be
  tested.
- **R6. The feed's cost.** Idle noise sampling wakes the radio path on a
  schedule; on solar/battery nodes the sampler must be lazy (full rate
  only while an RF app or the widget is visible; counters-only otherwise).
  Power behavior gets a field check on the Sentinel before P1 closes.
- **R7. Review load.** Curation is the owner. At catalog scale (tens of
  apps) the P0 validator carries the boring checks; if the catalog ever
  outgrows one reviewer, that's D4/D5 territory, not a v1 problem.

---

## Part 13 — Open decisions for the owner

- **D1. Section name.** RESOLVED (owner, 2026-10-22): the menu/UI
  section is **Expansions**; the individual items are **Apps** for
  short; the full product name is **Expansion Apps**. (SETUP entry
  and Tools tile read EXPANSIONS; store copy says "Get this app".)
  The catalog URL stays `/apps/`.
- **D2. Home widget default.** RESOLVED (owner, 2026-10-22): the
  signal widget ships **ON by default** on Home (both clients) and
  can be toggled OFF in settings (Display & units category in the
  settings revamp).
- **D3. Package format.** RESOLVED (owner, 2026-10-22 — "whatever
  you suggest"): **ZIP** as specced. Final.
- **D4. Future catalogs.** RESOLVED (owner, 2026-10-22): **OGT
  catalog only** is the stance — the store never grows an
  "add catalog" affordance; community apps arrive by curation
  into the one catalog.
- **D5. Signed manifests.** RESOLVED (owner, 2026-10-22 — "whatever
  is easier for now"): ship **TLS + sha256**; signing key revisited
  at P3.
- **D6. Capability display.** RESOLVED (owner, 2026-10-22): the
  Part 10.3 capability list **shows on the Get screen**.
- **D7. Update behavior.** RESOLVED (owner, 2026-10-22):
  **badge-only** — updates never download or install unasked.
- **D8. Deck app count/size posture.** RESOLVED (owner,
  2026-10-22): **SD-required**; no P1 time on internal-flash
  storage for SD-less boards (beta-phase risk item R2 stands).
- **D9. Coded Emergency sequencing.** RESOLVED (owner, 2026-10-22):
  NOT an app. MECP's features — severity + situation codes, people
  counts — are incorporated into the built-in SOS system itself.
  The follow-on catalog entry above is superseded: safety features
  ship in the core, never as optional downloads. The SOS
  enhancement gets its own design pass with the SOS work.

---

*End of draft. On sign-off, P0 starts: catalog live on the site + the
validator tool; no device code until the owner says build.*
