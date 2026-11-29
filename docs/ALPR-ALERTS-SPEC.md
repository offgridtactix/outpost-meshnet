# Flock Off — ALPR Camera Alerts: Build-Ready Spec (v1)

**Status:** owner's feature (the owner, 2026-10-26). **DESIGNED, NOT
BUILT** — the build call is the owner's. Name **SETTLED** by the
owner 2026-10-26 (§2, §19): the expansion app is called **Flock
Off**, descriptive subtitle "ALPR Camera Alerts". This spec is
complete enough to build from without further design decisions
except the v2 validation gate (§9 — a gate by design, not an open
question) and the owner-vetoable defaults collected in §19.

**What it is:** an expansion app (`.oapp`) for the Outpost Android
app that warns the user when they approach a fixed automatic
license plate reader (ALPR) camera — the class of pole-mounted
plate-reading cameras sold by Flock Safety and others. The app
detects camera **locations and radio signatures only**. It has no
camera, reads no plates, and collects no plate data.

**Anchors (already decided; this spec designs within them):**

1. **Phone only.** The T-Deck and firmware are out — the deck's
   Bluetooth is the mesh link and it has no dataset path. The
   console is out for v1 (parity is a future path, §18). The
   connected radio is irrelevant to this app; it works with no
   radio connected at all.
2. **Dataset first.** v1 detection is an offline dataset of known
   camera locations (DeFlock / OpenStreetMap, ODbL) plus proximity
   evaluation — no radio detection is claimed until the v2 field
   validation gate passes (§9).
3. **Privacy is the product.** The hard rules in §12 are
   verbatim-worthy and non-negotiable: fully offline dataset,
   nothing about the user's location or alert history ever leaves
   the device, and no mesh traffic carries ALPR data in v1 or v2.

**Dependencies, stated up front:**

- **v1a (map overlay)** depends only on the sandbox map-layer API
  (§4) and the datapack channel (§3.3). It needs **no**
  background-location permission and **no** geo-fence evaluator,
  so it ships first (owner amendment, 2026-10-26).
- **v1b (proximity alerts)** depends on the geo-fence build
  (docs/GEOFENCING-SPEC.md): it reuses that build's evaluator core
  and its background-location plumbing (§6, §7). If the geo-fence
  build slips, v1b needs its own foreground location service — the
  fallback is scoped in §7.6.
- **v2 (BLE detection)** depends on the sandbox BLE-scan API (§8)
  and the §9 validation gate.

---

## 1. Decisions at a glance

| # | Decision |
|---|---|
| D1 | Product: expansion app `flockoff` ("Flock Off"), Android only, platforms `["android"]`. Name settled by owner (§2). |
| D2 | Lead surface is the **map overlay** (v1a): an expansion-declared points layer (§4) rendered by the core map (§5). Proximity alerts follow (v1b, §7); live BLE detection last (v2, §8–§9). |
| D3 | Dataset: ODbL camera data (DeFlock / OpenStreetMap) shipped as versioned **datapacks** over a new `datapacks` channel in the existing apps catalog (§3). Fully offline after download. Regional packs (state) are the default offer; a national pack is published alongside. |
| D4 | The map-layer API is **general**: any expansion may declare a points layer fed by a datapack or by an inline point set. The core map renders; the Lua app never draws points itself (§4). |
| D5 | Alerts are **host-mediated**: the app registers a pure-data watch spec; the host evaluates natively and posts the notification. Lua never has to be alive for an alert to fire (§6). This is the one deliberate, bounded exception to the sandbox's no-background-execution rule (APPS.md N4) and it ships as **Sandbox API 2**. |
| D6 | The v1b evaluator is the geo-fence evaluator's state machine with a phone-location adapter: same hysteresis/cooldown/baseline discipline; uncertainty U = the phone fix's own accuracy radius (§7.2). |
| D7 | Heading gating is ON by default: alerts fire only when moving toward the camera (course within ±45° of the bearing to it, distance closing, speed ≥ 3 m/s). Default alert distance 300 m (§7.3 gives the reasoning). |
| D8 | v2 BLE detection ships **only after** the §9 field validation protocol passes its stated gates. No UUID, OUI, or advertisement structure is asserted as fact anywhere in this spec or in store copy until then. |
| D9 | User-reported cameras ("marks") are **local-only data** with a user-controlled export file. Nothing is ever uploaded by the app (§13.3). |
| D10 | No mesh traffic carries ALPR data in v1/v2 — no OVL verb is defined, none is needed. A future mesh-sharing idea is out of scope and named so (§18). The one future exception is the separately-gated Rayhunter room relay (§15.5), which carries no location content. |
| D11 | Future modules live **in this app** (owner's call over sibling apps): Axon presence detection and Remote ID drone watch (§14), plus a Rayhunter companion surface (§15) — all sequenced after the camera work. **Correction (2026-11-19): the owner states he never made this call for the Axon module — body-camera presence detection is a standalone app (Axon Signal Watch), not a Flock Off module; see the §14.1 addendum. The original wording of this row is retained.** |

---

## 2. Naming and catalog identity

### 2.1 The name (SETTLED — not an open decision)

The owner chose **"Flock Off"** on 2026-10-26, over a profane
original and over the plain descriptive name, knowing a
same-named bird-deterrent product exists in an unrelated
category. §19 records the name as SETTLED. All product surfaces
use "Flock Off"; the word "Flock" appears elsewhere only in
factual references (e.g. "cameras of the type sold by Flock
Safety"), never as a feature name and never implying affiliation
(§13.4).

### 2.2 Catalog listing (copy follows the Copy Style Standard)

- **Name:** Flock Off
- **Subtitle / tagline:** "ALPR Camera Alerts — know where the
  plate readers are, before you pass them."
- **Description:** "Flock Off warns you when you approach a fixed
  automatic license plate reader (ALPR) camera. A downloadable,
  fully offline camera dataset drives a map layer and — once you
  turn alerts on — a warning while you are still a few hundred
  meters out. Your location and alert history never leave this
  phone: no uploads, no tracking, no mesh traffic. Camera data ©
  OpenStreetMap contributors, via DeFlock, licensed under ODbL."
- **Category:** Driver Awareness (new category string; manifest
  categories are not a controlled vocabulary in the validator).
- **Author:** OFFGRID TACTIX.

### 2.3 Manifest sketch

```json
{
  "id": "flockoff",
  "name": "Flock Off",
  "version": "1.0.0",
  "api": { "min": 2, "max": 2 },
  "platforms": ["android"],
  "category": "Driver Awareness",
  "capabilities": ["storage", "map-layer"],
  "map_layers": [ { "id": "cameras", "title": "ALPR Cameras",
                    "glyph": "camera", "data": "datapack:alpr",
                    "callout": ["kind", "source", "date"] } ],
  "entry": "main.lua"
}
```

v1b adds capabilities `"position"` and `"alerts"` and an
`alerts` declaration block (§6.3); v2 adds `"ble-scan"`.
`api.min` rises to 2 from the first release because the
map-layer and registration surfaces are API-2 additions (§4.4,
§6.4) — a v1 host greys the app with the standard "update the
host" reason rather than half-running it.

---

## 3. The dataset

### 3.1 Source and license posture

- **Source:** the DeFlock crowdsourced ALPR map, which is built
  on OpenStreetMap data (objects the DeFlock project maps as
  ALPR cameras under OSM surveillance tagging; the exact tag
  filter is pinned from the source data at pack-build time and
  recorded in the pack metadata — TO-CONFIRM FROM SOURCE DATA,
  not asserted here).
- **License:** ODbL 1.0. Consequences designed for, not waved at:
  - **Attribution** ships in the pack metadata, in the app's
    Camera Data screen, and on the map layer's info line (§5.4,
    §11): "© OpenStreetMap contributors · ALPR data via DeFlock
    · ODbL".
  - **Share-alike:** the packs are a derivative database of the
    OSM data. They are therefore published as plain downloads at
    stable URLs on the site (the same `apps/` tree) under ODbL,
    with the attribution file inside every pack. Repacking does
    not launder the license, and the build pipeline (§3.5) keeps
    the source snapshot id in every pack so any recipient can
    trace provenance.
  - User marks (§13.3) are the user's own data, stored separately
    from the pack, never merged into a redistributed pack by the
    app.

### 3.2 Pack format (`.oalpr`)

A datapack is a ZIP (same tooling family as `.oapp`) containing:

```
pack.json          metadata (below)
ATTRIBUTION.txt    the ODbL attribution + license notice
overview.json      low-zoom aggregates: one entry per grid cell
tiles/<gx>_<gy>.json.gz   per-cell camera records
```

- **Grid:** fixed 0.5° × 0.5° lat/lon cells, named by integer
  cell indices. A cell file holds only that cell's cameras, so
  the host loads exactly the cells a viewport or a drive touches
  (§5.3) and never the national set.
- **Camera record** (per tile, JSON array, gzipped):
  `{ "i": "n123456789", "a": 41719661, "o": -73856677,
     "k": "fixed-alpr", "s": "2026-09-30" }` — `i` = stable point
  id derived from the source element (type letter + numeric id),
  `a`/`o` = lat/lon × 1e6 as integers, `k` = kind code
  (`fixed-alpr` in v1; the field exists so future kinds do not
  break the format), `s` = the source snapshot date for that
  record where known, else the pack date.
- **pack.json:** `{ "id", "region", "format": 1,
  "source": "OpenStreetMap / DeFlock", "sourceSnapshot",
  "generated", "license": "ODbL-1.0", "attribution",
  "cameras": <count>, "tiles": <count> }`. The camera count is
  **measured by the build** and published here and in the
  catalog — no count is asserted in copy before the first real
  build (the mapped national total is on the order of tens of
  thousands as of writing).
- **Stability rule:** point ids are stable across pack versions
  (they are source element ids), which is what lets mutes and
  cooldowns survive a dataset update (§16).

### 3.3 Distribution: the `datapacks` catalog channel

The apps catalog (`offgridtactix.com/apps/catalog.json`) gains a
sibling top-level section — the same pattern as `apps`, emitted
and checked by the same validator tooling (`--emit-catalog` /
`--check-catalog` extended, §17):

```json
"datapacks": [
  { "id": "alpr-us-ny", "kind": "datapack",
    "name": "ALPR Cameras — New York",
    "version": "2026-10-15", "cameras": 0, "size": 0,
    "sha256": "…", "package": "packs/alpr-us-ny-2026-10-15.oalpr",
    "license": "ODbL-1.0",
    "attribution": "© OpenStreetMap contributors · ALPR data via DeFlock",
    "updated": "2026-10-15" }
]
```

- `version` is the source snapshot date (`YYYY-MM-DD`); an
  update is simply a newer dated entry for the same pack id.
- Download, sha256 verification (pre-extraction, exactly like
  app packages), and extraction to app-private storage are host
  operations. The catalog is fetched on Store open / opportunistic
  refresh only — never a background poll (APPS.md Part 4.3
  politeness rule applies to packs too).
- The Flock Off app declares which packs it consumes
  (`datapack:alpr` family in its manifest); the host's pack
  manager offers the family members, defaults the offer to the
  user's state pack (chosen from a single coarse on-device fix
  at setup time, or by manual pick — never by uploading
  anything), and shows per-pack state: Not Downloaded /
  Downloaded (date, camera count) / Update Available.

### 3.4 Regional vs national (size implications)

Both are published from the same extract. Planning figures, to
be replaced by measured values at first build: a state pack is
expected at roughly 50–300 KB; the national pack at roughly
2–4 MB compressed (≈40 bytes per camera compressed at the
mapped scale). Even the national figure is small next to map
tile caches, so the choice is about download courtesy and
update churn, not feasibility. Default offer = regional;
national listed second (§19, vetoable).

### 3.5 Pack build pipeline (owner-side, design-level)

A scripted extract → filter → tile → pack → catalog-emit run,
alongside the existing `.oapp` build tooling: pull the source
snapshot, filter to ALPR objects (tag filter pinned per §3.1),
emit tiles + overview + pack.json with measured counts, zip,
hash, stage into the site `apps/packs/` tree, regenerate the
catalog. Re-run cadence is an operations choice (monthly is the
design assumption); every run is a new dated version, old packs
stay downloadable (share-alike, §3.1).

---

## 4. Sandbox extension A — expansion-declared map layers

A general API, designed for reuse: Flock Off is its first
consumer, the future modules in §14 are its second and third.

### 4.1 Declaration (manifest, static)

An app declares layers in its manifest `map_layers` array:

```json
{ "id": "cameras",            // unique within the app
  "title": "ALPR Cameras",    // Title Case, shown in the layers control
  "glyph": "camera",          // host glyph vocabulary (below)
  "data": "datapack:alpr",    // datapack family id, or "inline"
  "callout": ["kind", "source", "date"] }  // point fields the callout shows
```

- **Glyph vocabulary** (host-drawn, so rendering stays native):
  `camera`, `pin`, `tower`, `dot`, `drone`, `person`. New glyphs
  are host releases, not app art — that is what keeps layers
  visually coherent with the core map. Flock Off's camera glyph
  is §5.2 (vetoable).
- **Inline data** (for future apps with small sets): the app
  calls `map.set_points(layer_id, points)` with
  `points = { {id=, lat=, lon=, kind=, label=}, … }`, host-capped
  at 2,000 points per layer; beyond that, a datapack is the
  required path. Inline points live in memory + the app's
  `store` persistence if the app saves them; the host does not
  persist inline sets across app removal.

### 4.2 Runtime surface (Lua, namespace `map`)

| Function | Notes |
|---|---|
| `map.layers()` → list | This app's declared layers with live state `{id=, visible=, points=<count or nil>}` |
| `map.set_visible(layer_id, on)` | Same state the core layers control writes (§5.1) — one state, two writers |
| `map.set_points(layer_id, points)` | Inline layers only; `nil, "cap"` past 2,000; `nil, "datapack"` on datapack layers |
| `map.on_callout(layer_id, fn)` | `fn{point_id=, action=}` — the user tapped a callout action (§5.4) the app declared |
| `map.focus(lat, lon)` | Ask the host to center the core map (opens it if needed) |

Callout **actions** are declared as data in the manifest layer
(`"actions": ["mute"]` — the host renders the button from its
own copy table and reports the tap; the app supplies behavior,
never button text, so copy stays in one place). Flock Off
declares one action: `mute` ("Mute Alerts for This Camera",
§5.4).

### 4.3 Capability and validator

- New capability word **`map-layer`** in the APPS.md §10.3
  vocabulary. Validator: namespace `map` maps to it
  (`NS_DEFAULT_CAP["map"] = "map-layer"`, `HOST_NAMESPACES`
  gains `map`); a manifest with a `map_layers` block must
  declare the capability, and an app declaring the capability
  without any layer (declared or inline) warns.
- A layer whose datapack family has **no downloaded pack** is
  not an error: the layer exists in the control with the §5.1
  empty state.

### 4.4 API level

Ships in **Sandbox API 2** (with §6). Rationale: API 1's contract
is that apps are foreground canvas programs; declared layers
and registrations give an app durable, host-rendered presence
outside its own screen — a semantic change a v1 host must
refuse cleanly (`api.min: 2`), not approximate.

---

## 5. v1a — the map overlay surface (LEAD v1 surface)

### 5.1 Place in the layers control

- The core map's existing layers sheet (the Map Style / layers
  surface that already lists base layers and the Site Planner
  coverage layers) gains an **Expansion Layers** group. Each
  installed app's declared layers appear there as
  **"ALPR Cameras (Flock Off)"** with the same show/hide toggle
  pattern as coverage layers.
- **Default OFF.** The toggle state persists per layer in the
  host (uiPrefs, keyed `<appId>:<layerId>`).
- **Not installed → absent entirely.** No greyed placeholder for
  Flock Off in a stock install.
- **Installed but no dataset → honest empty state:** the toggle
  is present; turning it on shows a one-line map banner —
  "No camera data downloaded yet." with a **Get Camera Data**
  button that opens Flock Off's Camera Data screen (§10). No
  markers render; nothing pretends otherwise.

### 5.2 Rendering

- **Marker:** a small rounded-square badge, deep slate fill
  (`#37474F` class) with a white camera glyph — deliberately not
  amber (nodes), not the waypoint plaque style, not a coverage
  circle, so a camera can never be misread as a node or a
  waypoint at a glance. Muted cameras (§5.4) render at 40%
  alpha. Glyph and color are owner-vetoable (§19).
- **Draw order:** base map → coverage circles → expansion layers
  → waypoints → nodes. Cameras sit above planning circles but
  below the live mesh picture.
- **Zoom model:** the app's existing integer tile steps 3–18
  are respected as-is; the layer adds no zoom behavior of its
  own.

### 5.3 Viewport indexing and performance rules

- **Never load the national set.** At zooms **11–18**, the host
  loads only the tiles intersecting the viewport (plus a
  one-cell margin) from downloaded packs, through a per-pack
  index keyed by cell. Tile loads are async; markers fade in
  per tile, panning never blocks on a parse.
- At zooms **3–10**, individual cameras are not drawn at all:
  the pack's `overview.json` aggregates (one point per cell,
  with a count) render as **cluster badges** (the §5.2 badge
  with a count label). A cell whose count is 1 renders as a
  plain marker from zoom 9 up.
- **Clustering at working zooms (11–12):** screen-space grid
  clustering, 96 px cells — a cell with more than 3 cameras
  renders as one cluster badge with the total count; tapping a
  cluster zooms one step toward its center.
- **Frame cap:** at most 500 markers (badges + clusters) drawn
  per frame; beyond that, the nearest 500 to the viewport
  center win and the rest wait for the next pan/zoom. This is
  the rule the §17 viewport test measures against.
- Uninstalling Flock Off removes the layer, its toggle state,
  and offers datapack deletion with the standard
  remove-deletes-data confirm (packs shared with no other app
  in v1; the pack manager notes the consumer before deleting).

### 5.4 Callout

Tapping a camera marker opens the core map's standard callout
plaque (the waypoint-plaque idiom) showing:

- Title: **ALPR Camera**
- Lines from the layer's declared callout fields: kind
  ("Fixed ALPR Camera"), source ("OpenStreetMap · DeFlock"),
  and the record's data date.
- Distance and bearing from the user's current fix, when a fix
  exists (the map's existing callout math; omitted when none).
- Action button: **Mute Alerts for This Camera** (declared
  action `mute`, §4.2) — writes through to Flock Off's mute
  store (§7.5) and re-renders the marker dimmed. When alerts
  are not yet enabled (pre-v1b or alerts off), the button
  reads **Mute This Camera** and simply records the mute; the
  wording difference is the host copy table's, keyed on
  alert-service state.
- **Rendering sends nothing off-device.** The callout is built
  from the local pack and local state; opening it causes no
  network request of any kind (the base map's own tile fetches
  are pre-existing behavior the layer adds nothing to).

### 5.5 Console parity (future path, out of scope here)

The datapack format is client-neutral on purpose. A console
layer would need the console's own declared-layer plumbing on
its canvas map; that is a separate build, noted here so the
pack format is never forked for it.

---

## 6. Sandbox extension B — host proximity-alert service

### 6.1 Why host-mediated (the N4 exception, bounded)

APPS.md is explicit: **no background execution** — a Lua app
never runs while the phone app is backgrounded. A proximity
alert that only fires while the user stares at the app is
worthless, so the alert path cannot be Lua callbacks on a live
app. The design therefore splits the work the way the geo-fence
build already splits its evaluator:

- The **host** owns a native proximity service: location intake,
  a pure evaluator core (§7), notification posting. It runs
  regardless of which app declared the watch, and regardless of
  whether any Lua is loaded.
- The **app** owns policy: which point set, what radius, what
  copy template, which points are muted. It hands the host a
  pure-data **registration**; the host stores registrations
  per app and evaluates them natively.
- Lua callbacks are **delivery receipts, not the alert path**:
  queued alert events are handed to the app's `on_alert`
  callback the next time it runs, for its log screen. If the
  app never runs again, the user still got every notification.

The exception is bounded three ways: registrations are data
only (no code runs in the background, ever); the capability is
declared and displayed in the catalog ("alerts" — §6.4); and
removing the app removes its registrations in the same delete
that removes its data.

### 6.2 The shared background plumbing (dependency)

The service rides the background-location plumbing the
geo-fence build introduces for the app (a foreground service
carrying the location type, evaluating while the screen is off
and the app is swiped away). One service, two consumers:
geo-fences consume mesh positions through it; Flock Off
consumes the phone's own fixes. The build merges the intake —
there must never be two location services running for the two
features (§7.6 covers the fallback if geo-fencing slips).

### 6.3 Registration surface (Lua, namespace `alert`)

```json
// manifest declaration (static)
"alerts": { "service": "proximity", "points": "datapack:alpr",
            "copy": "camera" }
```

| Function | Notes |
|---|---|
| `alert.register({radius_m=, heading_gate=, min_speed_ms=, cooldown_s=, sound=})` | Creates or replaces this app's watch over its declared point source. Returns `true` or `nil, err` (`"permission"` when background location is not granted — the host then shows §11's rationale flow, driven by the app) |
| `alert.unregister()` | Stops evaluation; registrations also die with the app or when the user turns Alerts off in the app |
| `alert.state()` → `{registered=, permission=, fixes=, last_alert=}` | For the app's status screen |
| `alert.on_alert(fn)` | Queued delivery of fired alerts `{point_id=, dist_m=, t=}` next time the app runs — log-keeping only (§6.1) |
| `alert.mute(point_id)`, `alert.unmute(point_id)`, `alert.mutes()` | The mute store (§7.5); the map callout's `mute` action (§5.4) writes through this same store via the host |

Point data for evaluation comes from the declared datapack
family — the host evaluates against the same tiles the map
renders (§5.3), loading cells around the current fix. The app
never enumerates points for the evaluator.

### 6.4 Capability, permissions, and the honest Android reality

- New capability word **`alerts`** (APPS.md §10.3 addition;
  validator maps namespace `alert` to it). The catalog card for
  Flock Off v1b therefore reads, in capability words a buyer
  can understand: position, storage, map layer, alerts.
- **Permissions, stated plainly** (this is the part designs
  usually fudge):
  - Foreground location (`ACCESS_FINE_LOCATION`) the app
    already holds for its own GPS features.
  - **Background location** (`ACCESS_BACKGROUND_LOCATION`,
    "Allow all the time") is required for alerts while driving
    with the screen off. Android 11+ will not grant it from an
    in-app dialog alone — the flow must send the user to the
    app settings page with the §11 rationale shown first, and
    the feature must degrade honestly when they decline:
    alerts work only while Outpost is in the foreground, and
    the app's status screen says exactly that.
  - The location foreground service requires its own
    persistent notification while alerts are armed ("Flock Off
    alerts are on" — quiet, dismissible only by turning alerts
    off). This is Android's rule, not a design preference.
  - **Play policy:** background location is a declared,
    reviewed permission in Google Play (declaration form +
    demonstrable core functionality). Flock Off's closed-test
    track will have to carry that declaration; the spec treats
    it as a launch checklist item, not a surprise.
- **Battery budget (design targets, tested in §17 — not
  marketing claims):** two-tier intake — balanced-power fixes
  (roughly every 20–30 s while moving) while no camera is
  within 2× the alert radius; high-accuracy fixes (1–2 s)
  inside that approach zone. Parked (no movement for 5 min)
  drops to significant-change intake. Target: no more than
  ~3% of a day's battery attributable to the service on a
  drive-heavy day; the §17 soak test reports the measured
  number, and the number is what ships in the manual.

---

## 7. v1b — proximity alerts

### 7.1 Subject and inputs

The subject is **the phone** (the user driving), from the
phone's own location fixes. Unlike geo-fencing — whose watched
subjects are radios and whose positions arrive over the mesh —
no radio, no mesh, and no other person is involved. Inputs per
fix: lat/lon, accuracy radius (m), speed (m/s), course (°),
fix time. A fix older than 30 s at evaluation time, or with a
null position, is ignored (the geo-fence §3 no-lock rule, same
reasoning).

### 7.2 Evaluator (the geo-fence core, phone adapter)

Per (camera × user) pair, the same pure-core shape as
GEOFENCING-SPEC §4.1:

```
evaluatePair(state, radiusM, distM, uncertM, closing, gated, nowMs)
    -> { newState, alert: bool }
```

- **Uncertainty U** = the fix's reported accuracy radius
  (there is no precision-bits ladder here; the phone reports
  its own error directly). Decision band `B = max(h, U)` with
  hysteresis floor `h = clamp(0.10 × radiusM, 10, 50)` m.
  If `B ≥ radiusM` the fix cannot prove an approach and is
  skipped for alerting (state still tracks) — the geo-fence
  FUZZ-BLOCK rule with a phone-sized band.
- **ENTER test:** `distM ≤ radiusM − B` **and** the heading
  gate (§7.3) passes. There is no LEAVE alert — a camera
  alert is an approach warning, not a crossing report. The
  pair's state machine is `ARMED → ALERTED → (re-arm)`, where
  re-arm requires `distM ≥ radiusM + B` **and** the cooldown
  (§7.4) expired.
- **Baseline rule (geo-fence §4.5, verbatim discipline):** on
  service start, registration, pack update, or any settings
  change, every pair baselines silently — being already inside
  a camera's radius when alerts arm never fires an alert. The
  first alert requires a witnessed approach from outside.

### 7.3 Approach gating and the default distance

- **Heading gate (default ON):** the bearing from the user to
  the camera must be within **±45°** of the user's course over
  ground, **and** distance must be **closing** (two consecutive
  evaluated fixes with decreasing distance). A camera on a
  parallel frontage road, or behind the user, or one the user
  is driving away from, does not alert. Gate OFF = pure radius
  (geo-fence behavior), for users who prefer it.
- **Speed gate (default ON):** no alerts below **3 m/s**
  (~11 km/h). A user walking a parking lot past a camera is
  not the use case, and still air is how alert fatigue starts.
- **Default alert distance: 300 m.** Reasoning, stated so it
  can be argued with: published read ranges for this camera
  class are tens of meters — the plate is read as you pass,
  so an alert *at* the camera is trivia, not warning. The
  alert's job is awareness while there is still time to take
  it in: 300 m is ~11 s at 100 km/h, ~22 s at 50 km/h,
  ~27 s at 40 km/h. Shorter (150 m) is under 6 s at highway
  speed; longer (500 m+) starts alerting on cameras the
  heading gate cannot yet disambiguate from side streets.
  Presets 150 / 300 / 500 / 1000 m plus custom, range
  100–2000 m (§19, vetoable).
- **Units (0.9.59):** meters are the INTERNAL unit — the stored
  radius, the registration, and every threshold in this spec
  are meters. What the user sees respects the app's Display &
  Units choice: metric renders as written here; imperial
  renders feet under a mile and miles at/above it, and the
  settings presets become 500 / 1000 / 1500 / 3000 ft (the
  1000 ft preset is the default's physical twin, ~300 m). The
  host reports the choice to the app in `alert.state().units`;
  switching units re-renders without moving the stored radius.

### 7.4 Cooldown, clusters, dedupe

- **Per-camera cooldown: 12 h** (default, vetoable). The same
  camera on a morning and evening commute alerts twice; loops
  around the block do not re-alert. Cooldown state persists
  with the alert store and survives pack updates by point id
  (§3.2 stability rule).
- **Clusters:** cameras are frequently installed in twos and
  fours covering an intersection's approaches. If the nearest
  alerting camera has others within **50 m**, they join one
  alert — the notification names the count (§11: "3 ALPR
  Cameras Ahead"). Only the approached cluster alerts; each
  member still takes its own cooldown.
- **Dedupe across layers:** a camera detected by the dataset
  and (in v2) by BLE at the same approach produces one alert —
  the dataset alert, with the BLE hit recorded in the log as
  corroboration (§9.4).

### 7.5 Mutes

Per-camera mute is permanent until unmuted (it is a statement
about that camera, not a snooze). Sources: the map callout
(§5.4), the app's Muted Cameras settings list (with unmute),
and the alert log (mute from a past alert). Muted cameras
render dimmed on the layer (§5.2), never alert, and are
excluded from cluster counts. If a pack update removes a
point or moves it more than 25 m, its mute lapses silently —
the user muted a camera at a place, not an id in the abstract
(geo-fence snapshot thinking, §16).

### 7.6 Dependency fallback

If the geo-fence build has not landed when v1b is called:
v1b ships its own location foreground service implementing
§6.2–§6.4 alone, and the geo-fence build later merges intake
into it (the service is built once, under whichever feature
lands first; the spec's requirement is that the *merged* end
state has exactly one). v1a is unaffected either way.

---

## 8. Sandbox extension C — BLE scan API (v2)

### 8.1 Surface (Lua, namespace `ble`)

| Function | Notes |
|---|---|
| `ble.scan({window_ms=, every_ms=, background=}, fn)` | Registers a scan interest; host runs windows per §8.2 and calls `fn(results)` once per window with a batch (never per advertisement). Returns a handle or `nil, err` |
| `ble.stop(handle)` | Ends the interest; interests also die with the app unless registered as background (§8.2) |
| `ble.state()` → `{permission=, scanning=}` | For the app's status screen |

Result record (one per distinct advertiser per window):
`{ oui = "a1b2c3", id_hash = "…", rssi = -61,
   uuids = { "…" }, mfr = { { company = 76, len = 9 } },
   count = 4 }`.

### 8.2 Host rules (duty cycle, battery, privacy of the API itself)

- **No raw addresses.** The sandbox receives the address's
  OUI prefix (first 3 bytes — the part signature matching
  needs) and a host-salted hash of the full address for
  dedupe within a day. It never receives a full MAC: an API
  that hands raw nearby-device addresses to downloadable Lua
  apps is a tracking vector, and this app of all apps does
  not build one.
- **Manufacturer payload is summarized, not raw:** company id
  + payload length + a host-computed pattern digest. Signature
  rules (§9.3) match on structure (company id, length,
  byte-mask digest), which is what validation produces — raw
  payload bytes never cross the sandbox boundary.
- **Duty cycle (host-enforced):** foreground (app open):
  continuous scanning allowed. Background (registered
  interest, screen off): at most **10% duty** — reference
  pattern 3 s window every 30 s — and the host may stretch
  the interval under battery pressure (Doze, low battery),
  reporting the effective cadence in `ble.state()`. A scan
  interest that cannot be honored is reported, never silently
  dropped.
- **Permissions:** `BLUETOOTH_SCAN` (Android 12+ "Nearby
  devices" runtime permission). The manifest does **not**
  assert `neverForLocation`: Flock Off correlates detections
  with location by design, and the permission declarations
  stay honest about that.
- New capability word **`ble-scan`** (validator maps namespace
  `ble` to it). Deck hosts do not implement `ble` in v2 —
  Flock Off is Android-only regardless (§1 D1).

---

## 9. v2 — BLE signature detection, behind the validation gate

### 9.1 What is claimed, and what is not

Published research reports that cameras of this class carry
Bluetooth radios (maintenance/configuration links) whose
advertisements can identify them at presence range, and that
hardware address ranges associated with the camera vendor's
supply chain have been documented. **This spec asserts none of
the specifics** — no service UUID, no company id, no OUI list
appears here as fact, because none has been verified on the
owner's own captures. Whether a given installed unit
advertises at all, how often, and how consistently across
models is precisely what §9.2 exists to establish. Until it
passes, v2 does not ship and store copy says nothing about
radio detection.

### 9.2 Field validation protocol (the gate)

1. **Sites:** at least 10 dataset-known camera locations,
   across at least 2 metro areas, including the owner's home
   area. At least 3 control sites with dense unrelated BLE
   (a gas station, a parking lot, a municipal building) where
   no ALPR camera is present.
2. **Capture:** a bench build of the app (not the shipping
   build) with an engineering capture screen logging every
   advertisement (full address, UUIDs, manufacturer data,
   RSSI) to an on-device file the operator exports by hand.
   Captures happen at measured distances (~10 m and ~30 m,
   parked, 10 min per site per distance).
3. **Derivation:** candidate signature = a signal family
   present at ≥80% of camera sites at 30 m **and** absent
   (or vanishingly rare) at all control sites. Families:
   OUI prefix, service UUID set, manufacturer structure
   (company id + length + digest).
4. **Soak:** the candidate rule set runs 8 hours in a
   dense-BLE environment (mall / airport / hospital class)
   with the §9.3 multi-signal rule applied live, logging
   every would-be detection.
5. **Ship gates (all must pass):** site detection ≥80% at
   30 m; **≤1 false detection in the 8 h soak**; detection
   holds across at least 2 distinct camera installations'
   hardware revisions as captured. Failure on any gate =
   v2 stays unshipped and the capture corpus informs a
   second derivation round. The gate results are recorded in
   the build ticket, and store copy may claim only what the
   numbers support ("detects many cameras of this type at
   close range" — never "detects all").

### 9.3 Detection rule (what ships if the gate passes)

- Signatures ship as **data** (a dated signature pack on the
  same datapack channel, §3.3), never as code — a bad
  signature set is then a data update, not an app release.
- A detection requires **≥2 independent signal families** to
  match the same advertiser within one scan window, RSSI
  ≥ −75 dBm (presence-range plausibility), and persistence —
  matched in **2 of 3 consecutive windows**.
- A BLE detection with a dataset camera within 100 m is the
  same event (§7.4 dedupe). A BLE detection with **no**
  dataset camera nearby is an "unmapped camera" event with
  its own copy (§11) and its own, shorter cooldown (1 h —
  it is a suspicion, not a record).

### 9.4 Surfaces

Unmapped detections appear in the alert log and (optionally,
default ON for sound-off notification) as a quiet
notification. They do **not** draw on the map layer (an
unmapped suspicion is not a mapped fact); the log entry
offers **Mark a Camera Here**, creating a §13.3 local mark
at the detection fix — which then renders on the layer as a
user mark, visually distinct from dataset cameras.

---

## 10. UX — the Flock Off app

Screens (Lua UI, host-styled per APPS.md Part 6 `ui.*`):

- **Status (home):** big state line — "Alerts On" / "Alerts
  Off" / "Map Only" (v1a state: overlay without alerts);
  camera data line (pack name, date, camera count, **Update**
  button when the catalog offers newer); counts for today
  (alerts, detections) from the on-device log; buttons:
  **Open Map**, **Settings**, **Alert Log**.
- **Alert Log:** newest-first list of alerts, detections, and
  unmapped events (time, camera or cluster, distance at
  alert). Row actions: **Mute This Camera**, **Show on Map**.
  Footer line states the log's nature (§11): "This log lives
  only on this phone."
- **Settings:** Alert Distance (presets + custom, §7.3) ·
  Heading Gate ON/OFF · Minimum Speed · Sound ON/OFF ·
  Unmapped Camera Alerts (v2) ON/OFF · Muted Cameras (list,
  unmute) · Your Marks (list, **Export Marks**, delete) ·
  Camera Data (pack state, attribution, update check,
  regional pack picker) · Companion (§15, its own card) ·
  About (privacy summary + attribution).
- **Marks:** **Mark a Camera Here** (Status screen + alert
  log) files a local mark at the current fix (§13.3). Marks
  render on the layer with a hollow variant of the camera
  badge, and evaluate for alerts like dataset cameras
  (they are the user's own data, so they need no validation
  gate — and no one else ever sees them).
- **Host transparency:** the host's per-app detail for Flock
  Off lists its durable presences in plain words — "Shows a
  map layer", "Runs proximity alerts in the background"
  (v1b), "Scans Bluetooth in the background" (v2) — driven
  off the declared capabilities, so the catalog words and the
  installed reality can be compared at a glance.

Alert notification: dedicated channel `alpr_alerts`
("ALPR Camera Alerts"), high importance, the app's sound
setting mapped per alert. Body copy per §11. Tapping the
notification opens the core map centered on the camera with
the layer switched on.

---

## 11. Copy deck (exact strings)

Style per the Copy Style Standard: Title Case labels, full
sentences with periods for descriptions, ON/OFF for states,
no emoji in buttons.

Notification (dataset alert):
- Title: `ALPR Camera Ahead`
- Body: `Camera in 300 m — Main St and Route 9 area.`
  (distance at alert, rounded to 2 significant figures; the
  area phrase is the nearest named road/place the host map
  already knows, or omitted — never a coordinate). The
  distance renders in the user's units (§7.3): an imperial
  user reads `Camera in 1,000 ft.` or `Cameras in 1.2 mi.` —
  same rounding, converted.
- Cluster: `3 ALPR Cameras Ahead` / `Cameras in 300 m — …`

Notification (v2 unmapped, quiet channel):
- Title: `Possible Unmapped Camera`
- Body: `A camera signature was detected nearby. It is in your alert log.`

Foreground-service persistent notification (host):
- `Flock Off Alerts Are On` / `Warnings run in the background. Your location never leaves this phone.`

Permission rationale (shown before the background-location
settings trip): `Flock Off uses your location in the background to warn you before you reach a camera, even with the screen off. Your location is never sent anywhere — the camera data is on this phone, and the warnings are worked out on this phone.`

Degraded-state line (background permission declined):
`Alerts work only while Outpost is open. Android needs "Allow all the time" location access for warnings with the screen off.`

Empty states:
- No pack: `No camera data downloaded yet.`
- Layer banner button: `Get Camera Data`
- Log, empty: `No alerts yet. Alerts and detections are recorded here, on this phone only.`

Callout (§5.4): title `ALPR Camera`; lines `Fixed ALPR Camera` ·
`Source: OpenStreetMap · DeFlock` · `Data: <date>`; button
`Mute Alerts for This Camera` / `Mute This Camera`;
after muting, the callout shows `Alerts muted for this camera.`

Settings labels: `Alert Distance` · `Heading Gate` ·
`Minimum Speed for Alerts` · `Sound` · `Muted Cameras` ·
`Your Marks` · `Export Marks` · `Camera Data` ·
`Background Scanning` (v2).

Attribution (Camera Data screen + layer info):
`Camera data © OpenStreetMap contributors, via the DeFlock project. Licensed under the Open Database License (ODbL).`

Store capability line (catalog): `Position · Storage · Map Layer · Alerts` (v1b; v2 adds `Bluetooth Scan`).

---

## 12. Privacy hard rules (verbatim — these ship in the manual too)

> 1. The camera dataset is **fully offline**. After the pack
>    downloads, Flock Off needs no network for any feature.
> 2. Flock Off **never transmits, uploads, or logs off the
>    device** the user's location, routes, alert history, or
>    detection history. There is no server to send them to.
> 3. **No mesh traffic carries ALPR data** in v1 or v2: no
>    camera locations, no alerts, no detections ride the
>    radio. (The §15.5 Rayhunter room relay, if ever built, is
>    a separate opt-in that carries an alert word and no
>    location content.)
> 4. The alert log and user marks live **on this phone only**,
>    in the app's own storage, and are deleted when the app is
>    removed.
> 5. BLE scanning (v2) is **receive-only and processed
>    on-device**. Raw advertisement data never leaves the
>    app's storage; the engineering capture mode of §9.2
>    exists only in bench builds, never in the shipping app.
> 6. The map layer renders from the local pack. Turning it on
>    makes **no network requests** and reports no viewport,
>    position, or usage anywhere.
> 7. Downloads (packs, signature data, app updates) are the
>    only network traffic the feature ever causes, and they
>    are fetches of public files — they carry nothing about
>    the user beyond what any file download does.

---

## 13. Legal and data notes

### 13.1 Passive reception only

Every detection path in this spec is reception: a published
map dataset, Bluetooth advertisements broadcast to anyone in
range, and (in §14) broadcasts designed for public reception.
The app **transmits nothing toward any camera or device** —
no probes, no connection attempts, no interference of any
kind, ever. It also never reads a plate: there is no camera
input and no OCR anywhere in the design. (Design posture, not
legal advice; the launch checklist includes an owner's review
pass.)

### 13.2 ODbL obligations (checklist form)

- Attribution in pack, app, and layer (§3.1) — **required,
  implemented as specified**.
- Derivative database (the packs) offered under ODbL at
  stable public URLs with provenance (§3.1, §3.5) —
  **required, implemented as specified**.
- No technical restriction added on the pack files themselves
  (plain ZIPs, no DRM) — consistent with the license.
- If a future pack ever blends a second source, its terms are
  reviewed **before** the blend, not after.

### 13.3 Contributions: local marks, user-controlled export

Users will find unmapped cameras; the design gives that
somewhere honest to go:

- A **mark** (§10) is a local record `{lat, lon, t, note}` in
  the app's own store. It affects only this phone.
- **Export Marks** writes a GeoJSON file through the system
  share sheet. What the user does with it — including
  contributing it to OpenStreetMap or DeFlock themselves,
  under those projects' terms — is the user's act, done with
  the user's accounts, outside the app.
- The app has **no upload path for marks** and v1/v2 will not
  grow one silently: any future contribution pipeline is a
  new owner decision with its own consent copy.

### 13.4 Naming / trademark note

"Flock" is a trademark of Flock Safety. The product name
"Flock Off" is the owner's settled choice (§2.1); the spec's
copy rules are: the name is used as the product's own name
only; descriptive text uses the generic category ("ALPR
camera", "automatic license plate reader"); factual
references ("cameras of the type sold by Flock Safety") are
permitted; nothing in copy or artwork implies affiliation,
endorsement, or that the app is a Flock Safety product. A
same-named bird-deterrent product exists in an unrelated
category — recorded here because the owner chose with that
knowledge (§19).

---

## 14. Future modules (design-level — interfaces, limits, validation)

Sequenced **after** camera v1a / v1b / v2, as modules inside
Flock Off (owner's call over sibling apps). Both reuse the
§8 BLE API and the §4 layer API; neither is build-specified
here beyond interfaces, limits, and gates.

### 14.1 Axon presence detection

- **What:** Bluetooth advertisements associated with the Axon
  Signal ecosystem (body cameras, conducted-energy weapons)
  indicate an Axon-equipped wearer at presence range —
  **tens of meters**, the BLE horizon, nothing more.
- **Interfaces:** a `ble` signature family in the same
  signature-pack mechanism (§9.3), matched with the same
  multi-signal + persistence discipline; surface = the alert
  log plus an **optional, default-sound-off** quiet
  notification ("Axon Signal Detected Nearby"). No map layer
  of fixed points exists for a moving wearer; detections may
  draw a single ephemeral ring at the detection fix on the
  map, auto-expiring after 1 hour, on-device only (§12 rules
  apply unchanged — a detection history is exactly the kind
  of data that never leaves the phone).
- **Honest limits (ship in the module's own About copy):**
  paired or docked devices advertise less or not at all;
  advertisement behavior varies by model and firmware;
  detection is **probabilistic, never a guarantee**, and
  **no detection never means no presence**. The module must
  never be worded, in copy or in the catalog, as detecting
  police — it detects a radio signature, when that radio is
  talking.
- **Validation gate:** the §9.2 protocol applies unchanged —
  signatures captured off real hardware (which, practically,
  means captures gathered where such hardware is lawfully
  observable, plus community-contributed capture corpora
  reviewed the same way), control-site absence, dense-BLE
  soak, multi-signal ship gates. No claims before the gate
  passes; the gate numbers are recorded in the build ticket.
- **Addendum — placement correction (2026-11-19):** the
  owner corrects the record: he never asked for this module
  to live inside Flock Off. Body-camera presence detection
  ships as a STANDALONE expansion app, **Axon Signal Watch**
  (v1.0.0), consuming this section's interfaces, matching
  discipline, honest limits, and validation gate unchanged.
  The module that briefly shipped inside Flock Off 1.2.0 was
  removed in Flock Off 1.2.1, which is camera-only again.
  D11 carries the same correction appended. The original
  text of this section is retained as written.

### 14.2 Remote ID drone watch

- **What:** FAA Remote ID broadcasts (ASTM F3411 /
  OpenDroneID) are transmitted **for public reception by
  design** over Bluetooth and Wi-Fi. A receiver surface shows,
  per drone in range: drone ID, position, altitude,
  speed/heading, and **operator position** — including
  law-enforcement drones, which broadcast like everyone
  else's. Surfacing what a public-safety drone is doing
  overhead is the protocol working as intended.
- **Interfaces:** decode lives behind the §8 scan API (BLE
  path is the baseline; Wi-Fi NAN/beacon reception varies by
  handset and is a stretch path, reported honestly per
  device). Surface = a live list screen plus a **live layer**
  variant of the §4 API: points with a TTL, re-published by
  the app while it is foreground (this module does not need
  background operation in its first form — drone watching is
  an eyes-up activity); operator position renders as a
  distinct glyph (`person`) from the drone's (`drone`).
- **No signature-validation gate** — the protocol is a
  published standard, so there is nothing to reverse-engineer
  and nothing to over-claim. Instead, a **conformance test
  plan**: decode checked against the OpenDroneID reference
  implementation's published test vectors (message-by-message
  field comparison); interop against at least two real
  transmitters (one drone or broadcast module, one
  simulator/phone-based transmitter); stale-message handling
  (age-out at the protocol's own cadence, list entries grey
  as their data ages); a field flight where a known drone's
  broadcast track is compared against its actual flown track.
- **Sequencing note (honest):** of the future work in this
  section, this module is the *least* gated — a standard
  protocol and a foreground surface. If the owner wants it
  earlier than the Axon module, it can jump the queue without
  disturbing anything else (§19).

---

## 15. Rayhunter companion (design-level)

**What Rayhunter is:** the EFF's cell-site-simulator
("stingray") detector. It runs on a dedicated mobile hotspot
(the Orbic RC400L class) and analyzes the cellular connection
for IMSI-catcher heuristics.

### 15.1 The wall, stated plainly (so it is never re-litigated)

Rayhunter's heuristics need the modem **diagnostic stream**.
Stock Android does not expose that stream to any app; on
phones it is reachable only with root on specific Qualcomm
devices. Therefore: **Rayhunter is not ported and not
reimplemented in Outpost — not in this spec, not as a future
app, not "lite".** It runs unmodified on its own hotspot
hardware. Outpost's part is a companion surface for people
who carry one.

### 15.2 The companion surface

A status card (in Flock Off's Settings → Companion, with a
compact state on the Status screen) that reads the hotspot's
**local** status over the local network — the hotspot serves
a local web UI/status surface on the LAN it creates.

- **Endpoints: TO-CONFIRM FROM SOURCE.** The build must pin
  the actual status endpoints from EFF's rayhunter repo
  (the daemon's local routes) before implementation and
  record them in the build ticket. This spec invents none.
- **Rendered states** (the card shows the hotspot's own
  verdict, passed through, with the reading time):
  **OK** (no alert; green), **Alert** (rayhunter is
  reporting a suspicious event; red; rayhunter's own status
  wording shown, not paraphrased into a stronger claim),
  **Not Connected** (grey; hotspot unreachable — **never**
  rendered as OK, and never as a stale OK either), **Stale**
  (last good reading older than 5 min; shown as stale, not
  as current).
- **Absence is a state, not an error:** a user who is not
  carrying the hotspot sees Not Connected and nothing nags
  them about it.

### 15.3 Pairing and polling

- **Manual address entry (default):** the user enters the
  hotspot's local address (host/IP, port if the pinned
  endpoints need one) once; it persists in the app store.
  Deterministic, no LAN scanning, works the same everywhere.
- **Discovery (convenience, secondary):** when manual entry
  is empty, the companion may probe **the phone's current
  Wi-Fi gateway address only** (the hotspot is, in the usual
  carry, the network the phone is joined to) against the
  pinned status endpoint. No subnet sweep, ever — a phone
  that scans its LAN is a phone doing something its user
  didn't ask about.
- **Polling:** every 60 s while the companion is enabled and
  the hotspot is reachable; 3 consecutive misses →
  Not Connected and polling backs off to every 5 min until a
  reading succeeds. Polls ride the §6 service's tick when it
  is running; the companion alone does not justify its own
  service. Battery cost is negligible per poll (one local
  HTTP read) and the soak test (§17) measures the
  companion-enabled delta so the claim stays honest.
- **Path note:** the read works when the phone is joined to
  the hotspot's network (the normal carry). On any other
  network the hotspot is simply unreachable → Not Connected.
  Local HTTP to a user-entered address needs the host's
  network-security config to permit cleartext to that
  address only — a build detail, flagged here so it is a
  decision and not a discovery.

### 15.4 License posture

The companion as designed **reads a local status surface** —
it reuses no rayhunter code and needs none. Before *any* code
reuse from the rayhunter repo (a parser, a heuristic table,
anything), the repo's license terms must be confirmed and
recorded in the build ticket. Design intent: zero reuse.

### 15.5 Future, speculative: mesh relay of a Rayhunter alert

Marked **future/speculative — not part of this build.** If
ever built: the companion phone, on seeing the hotspot enter
Alert, may send one templated strip to **one room the user
chose in advance** ("Rayhunter Alert — cell-site simulator
suspected nearby" class wording), via the existing
`mesh.send_chat` host path with its rate caps. The §12 rules
apply unchanged and tighten it: **no location content** (no
coordinates, no fix, nothing the phone knows about where it
is), local-network reads only on the input side, nothing
cloud, opt-in per user with its own consent copy, off by
default. It is recorded here so the privacy analysis exists
before the feature is ever tempting.

---

## 16. Edge cases

- **Pack update mid-drive:** the evaluator keeps the old
  tiles until the new pack verifies and swaps atomically;
  mutes/cooldowns carry by point id (§3.2); pairs re-baseline
  silently at the swap (geo-fence baseline discipline) — an
  update never causes an alert by itself.
- **Point moved or vanished:** a mute lapses if its point
  moves > 25 m or disappears (§7.5); a cooldown lapses with
  its point. A *moved* camera is a new point at a new place
  and may alert fresh — correct behavior, stated so it isn't
  filed as a bug.
- **Two packs overlap** (state + national both downloaded):
  the host dedupes by point id at index time; the fresher
  pack's record wins. Counts shown to the user are union
  counts, not sums.
- **GPS degradation in urban canyons / tunnels:** accuracy
  radius grows → U grows → band swallows marginal approaches
  (§7.2). Missed alerts in a tunnel are the honest price of
  not false-alerting; the log shows fixes evaluated, so a
  field complaint can be diagnosed from data.
- **Stationary user near a camera:** speed gate suppresses
  alerts; arming alerts while parked beside a camera
  baselines (§7.2) — arriving home to a camera on your own
  street produces exactly one conversation: mute it (§5.4),
  which is what the callout action is for.
- **App removed / data cleared:** layer, registrations,
  mutes, log, and marks go with it (host delete semantics).
  Packs are offered for deletion at removal (§5.3).
- **Alerts on, radio connected, mesh busy:** nothing in this
  feature touches the radio or the link service; the two
  systems share only the phone. Remote Admin sessions and
  console work are unaffected (the console has no surface
  here at all in v1).
- **Clock and timezone:** all alert times are local receipt
  times; cooldowns use monotonic deltas where available
  (geo-fence §8 rule).

---

## 17. Test plan

**Bench**

| # | Test | Expected |
|---|---|---|
| B1 | Evaluator unit tests — synthetic fix tracks: clean approach; receding pass; parallel-road pass inside radius (heading gate); boundary jitter inside band B; fix-accuracy > radius | Exactly one alert for the clean approach; zero for recede/parallel/jitter cases; accuracy-swallowed approaches tracked but unalerted (§7.2). |
| B2 | Cluster rule: 4 co-located points (≤50 m), one approach | One alert, count 4; all four cool down. |
| B3 | Cooldown + re-arm: approach, alert, loop and re-approach at +1 h and +13 h | No alert at +1 h; alert at +13 h (12 h cooldown). |
| B4 | Pack parser: valid pack; pack with a corrupt tile; sha256 mismatch; pack with a moved point (mute carry check) | Valid loads; corrupt tile quarantined (that cell renders empty, rest load); hash mismatch refuses the pack whole; mute survives ≤25 m, lapses beyond. |
| B5 | Layer API contract: declare/inline/cap (2,001st point), callout action round-trip, uninstall cleanup | Cap errors as specified; `mute` action reaches the app callback and the store; uninstall removes layer + state + offers pack delete. |
| B6 | Validator: manifests declaring `map_layers` without `map-layer`; `alert.*` use without `alerts`; catalog emit/check with a `datapacks` section | Each fails or warns exactly as §4.3/§6.4 specify; catalog round-trips packs. |
| B7 | Registration persistence: register, kill the app, swipe Outpost away, reboot | Host registration survives per §6.1; notifications still fire on a driven approach (emulator track injection). |

**Field**

| # | Test | Expected |
|---|---|---|
| F1 | **Known-camera route drive:** a route passing ≥5 dataset cameras at road speed, default settings; return leg drives away from the same cameras | One alert per approached camera (clusters merged), each inside the §7.3 timing envelope; **zero** alerts on the away legs; zero from the parallel frontage road segment designed into the route. |
| F2 | **False-positive run (v2 gate):** 8 h dense-BLE soak (§9.2 step 4) | ≤1 false detection — this is the §9.2 ship gate, run as a test, not a hope. |
| F3 | **Battery soak:** 8 h drive day, alerts armed, two-tier intake live; second day with companion polling enabled | Attributable drain measured from Android battery stats against the §6.4 target (~3%); companion delta reported separately. Measured numbers go in the build ticket and the manual — the target is not quoted as a result. |
| F4 | **Viewport performance:** full national pack on a mid-range device (Pixel 7a / Galaxy A54 class): fling across a dense metro at zooms 3–18 | No frame over 100 ms during flings; cluster counts at zooms 3–10 match the overview aggregates; per-frame marker cap (§5.3) never exceeded. |
| F5 | **Layer coexistence:** coverage layers (Site Planner circles) + ALPR layer on together | Both render in the §5.2 draw order; toggles are independent; planner math unaffected. |
| F6 | **Airplane mode:** pack downloaded, then full offline | Overlay, alerts, log, marks all fully functional; downloads fail with the honest offline state, nothing else degrades. |
| F7 | **Background reality:** screen off, app swiped away, overnight parked (Doze) | Alerts fire on a driven approach in the swiped state; parked overnight produces zero alerts and no drain spike in battery stats. |
| F8 | **Companion (when built):** hotspot present / absent / reporting an alert state | Card shows OK / Not Connected / Alert with reading times; absence never renders as OK (§15.2). Endpoint specifics per the TO-CONFIRM pin. |
| F9 | **Remote ID conformance (future module):** §14.2 test vectors + two-transmitter interop | Field-by-field decode match; stale entries age out on cadence. |

---

## 18. Explicitly out of scope

- **Deck and firmware surfaces** — no expansion host on the
  deck runs this app (platforms `["android"]`), and nothing
  here asks the radio for anything.
- **Console surfaces** — the desktop console gets no ALPR
  layer or alerts in this build (§5.5 notes the future path).
- **Mesh sharing of ALPR data** — no verb, no strips, no
  room posts about cameras, in v1 or v2. If it is ever
  proposed it is a new owner decision with its own privacy
  analysis (the §15.5 Rayhunter relay is the bounded shape
  such an analysis takes).
- **Plate reading / camera input / OCR** — never, in any
  version (§13.1).
- **Uploading anything** — marks, logs, detections,
  sightings: no upload path exists (§13.3).
- **A port or reimplementation of Rayhunter** (§15.1).
- **Crowd-sourced pack contributions from the app** — the
  export file is the contribution path (§13.3).
- **iOS** — Outpost has no iOS client; nothing here changes
  that.

---

## 19. Owner-vetoable defaults (picked; change freely)

| Default | Value picked |
|---|---|
| **App name** | **SETTLED — "Flock Off"** (owner, 2026-10-26; chosen over a profane original and the descriptive name, knowing a same-named bird-deterrent product exists in an unrelated category — §2.1, §13.4) |
| Alert distance | 300 m default (presets 150/300/500/1000 + custom; range 100–2000 m) — internal unit is meters; user-facing distances follow the app's Display & Units choice (imperial presets 500/1000/1500/3000 ft), 0.9.59 |
| Heading gate | ON — ±45° of course, closing-only |
| Minimum speed gate | ON — 3 m/s |
| Per-camera re-alert cooldown | 12 h (unmapped BLE events: 1 h) |
| Sound | ON for dataset alerts; unmapped/future-module notifications quiet by default |
| Dataset packaging | Regional (state) packs the default offer, national published alongside; sizes per §3.4 to be replaced by measured values |
| First release contents | v1a + v1b; **v2 not in the first release** (it is gated on §9.2 regardless of appetite) |
| Camera marker | Deep slate badge, white camera glyph; muted at 40% alpha |
| Cluster alerts | ON — co-located cameras (≤50 m) alert once with a count |
| Background-location ask | At the moment the user turns Alerts on — never at install |
| Rayhunter pairing | Manual address entry default; gateway-only discovery as convenience (§15.3) |
| Future-module order | Axon before Remote ID as written — with the §14.2 note that Remote ID is the least gated and may jump the queue |

**Build order:** (1) datapack pipeline (§3.5) + catalog
`datapacks` channel + validator additions (capabilities
`map-layer` / `alerts` / `ble-scan`, datapack emit/check);
(2) Sandbox API 2 layer surface (§4) + Flock Off 1.0 = **v1a**
(overlay, pack manager, marks, attribution); (3) the §6
registration service on the geo-fence build's background
plumbing (§7.6 fallback if needed) → **v1b** alerts;
(4) Rayhunter companion (§15) — independent of (3), slots
after v1a whenever called; (5) §9.2 field validation →
signature pack → **v2**; (6) future modules (§14) in the
owner's order. Cross-check at every step: the §12 hard rules
are acceptance criteria, not aspirations — a build that
violates one is not done, however well it demos.
