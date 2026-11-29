# Geo-Fencing — Build-Ready Spec (v1)

**Status:** owner's feature (the owner, designed + approved 2026-10-22,
publicly listed since 2026-10-22). Designated 2026-10-25 as the NEXT
feature build, app + console together. This spec is complete enough to
build from without further design decisions; the only open items are
the owner-vetoable defaults collected in §11.

**Source design (PENDING.md, GEO-FENCING entry, 2026-10-22):** set a
geo-fence on the map; automatic alerts when your node OR a linked node
ENTERS or LEAVES the fence; auto-fence = a radius around a shared
waypoint; per-fence alert routing PRIVATE / BROADCAST / FRIENDS /
FAVORITES / SELECTED ROOMS with sound on/off; watchers evaluate against
received positions (own node GPS-true, linked nodes only as precise as
their shared broadcasts — GPS fuzz sets a floor on useful fence size);
circles for v1; hysteresis + per-fence/node cooldown; alerts carry the
fence NAME, never coordinates; fence state is a local client store.
Crossings are also governed by the locked SYSTEM EVENTS IN-THREAD rule
(PENDING.md, 2026-10-22): crossings render as typed system strips in
the room thread they were addressed to; local-only (PRIVATE) events
never enter a thread.

**No firmware work. No deck work in v1.** Fences are evaluated by the
app and the console from standard Meshtastic position traffic. A
watched node needs no Outpost client of its own to be watched — its
ordinary position broadcasts are enough.

---

## 1. Decisions at a glance

| # | Decision |
|---|---|
| D1 | Shape: circles only (center + radius). Waypoint-anchored fences snapshot the waypoint's coordinates at creation. |
| D2 | Watch list: explicit node-number list per fence. Default = the client's own connected radio. No dynamic groups in v1. |
| D3 | Evaluator: client-side, per (fence × watched node) state machine UNKNOWN / INSIDE / OUTSIDE, driven by position intake + a 60 s staleness sweep. Pure, separately testable core in both clients. |
| D4 | Uncertainty: every watched node carries an uncertainty radius U from its last position's `precision_bits`, mapped through the product's GPS precision ladder (§4.2). Decision band B = max(hysteresis h, U). If B ≥ radius, the pair is FUZZ-BLOCKED and never alerts. |
| D5 | Alerts fire only on witnessed KNOWN→KNOWN transitions with both positions fresh (≤ 30 min). Transitions out of UNKNOWN re-derive silently and never alert. |
| D6 | Wire verb: `OVL1:FENCE:<node8hex>:<E\|L>:<fence name>` (§5). Name + node + direction only — no coordinates exist in the format. |
| D7 | Reporter rule: the watched node's own client reports immediately; a watcher reports after a 2–8 s random backoff and yields to an identical alert heard in that window. Receivers dedupe identical crossings for 15 min. |
| D8 | Routing scopes are display etiquette except PRIVATE (never transmitted) and ROOMS (rides the room's own PSK channel). FRIENDS/FAVORITES ride channel 0 and are surfaced only by clients whose relationship to the watched node qualifies (§5.3 states the security truth). |
| D9 | Local surfaces: notification (app) / session-log line + Map-tab badge (console), a system strip in the addressed thread for routed scopes, and a per-client crossing history in the fence manager. Local history/log lines may include the locally measured distance; thread strips and notifications never do. |

---

## 2. Data model

### 2.1 Fence record (identical semantics in both clients)

```json
{
  "id": "a1b2c3d4",
  "name": "Camp Fence",
  "anchor": { "type": "point",    "lat": 40.781200, "lon": -73.966500 },
  "anchorWp": null,
  "radiusM": 200,
  "watch": [3820165428],
  "route": "PRIVATE",
  "rooms": [],
  "sound": true,
  "enabled": true,
  "createdAt": 1760000000000,
  "updatedAt": 1760000000000
}
```

- `id` — 8 lowercase hex, random at creation, stable across edits.
  Client-local only; never transmitted (the wire identity of a fence
  is its **name**, §5.1).
- `name` — 1–40 chars after sanitizing (strip `:`, `|`, `;`, control
  chars — the POLL sanitization rule). Unique per client store,
  compared case-insensitively at save time (the editor refuses a
  duplicate with "You already have a fence with this name."). The name
  is what alerts carry, so the create UI shows the hint in §6.4.
- `anchor.type` — `"point"` (lat/lon chosen on the map or typed) or
  `"waypoint"`. For `"waypoint"`, `anchorWp` is the waypoint's name
  and `anchor.lat/lon` are a **snapshot** of the waypoint's
  coordinates at creation time. If the waypoint is later re-sent at
  different coordinates, the fence does **not** move in v1 (§8).
  The manager displays waypoint anchors as
  "Waypoint CAMP (snapshot)".
- `radiusM` — integer meters, 25–5000. Default 200. The editor offers
  presets 50 / 100 / 200 / 500 / 1000 m plus a custom value, and shows
  the imperial equivalent ("200 m · ~650 ft").
- `watch` — array of node numbers (uint32). At least 1. The create
  flow pre-fills it with the client's own connected radio (console:
  the on-air number, `onAirNum`, falling back to `selfNum()`; app:
  `myNodeNum`). Entries are literal node numbers: if the user later
  connects a different radio, the fence keeps watching the original
  number — nothing silently retargets (§8).
- `route` — one of `PRIVATE` | `BROADCAST` | `FRIENDS` | `FAVORITES`
  | `ROOMS`. Default `PRIVATE`.
- `rooms` — channel indices (1–7), used only when `route` is `ROOMS`;
  at least 1 required in that case. At transmit time each index is
  resolved against the connected radio's channels using the
  radio-truth rule (console 0.9.86 / app 0.9.36): a selected room that
  is not on the connected radio is skipped for that alert and the
  skip is noted in local history (§8).
- `sound` — per-fence sound on/off (default on). Gates the alert tone
  (app notification sound / console beep); never gates the visual
  surfaces.
- `enabled` — default true. A disabled fence is not evaluated and
  renders dimmed on the map (§6).

### 2.2 Runtime state (per fence × watched node)

```json
{ "s": "IN" | "OUT" | "UNK", "posAt": 1760000000000, "lastAlert": 0 }
```

Keyed `"<fenceId>:<nodeHex>"`. `posAt` = receipt time of the last
position that fed this pair. `lastAlert` = time of the last alert
fired for this pair (cooldown clock). Persisted with the fence store
in both clients (survives restarts; staleness still applies on top —
a persisted `IN` whose `posAt` is older than the staleness limit
re-derives as UNK at load).

### 2.3 Storage

- **Console:** localStorage key `outpost.geofences` — one JSON object
  `{ "fences": [ …records… ], "state": { …runtime state… },
  "history": [ …last 50 local history entries… ] }`. Follows the
  `outpost.waypoints` / `outpost.convoys` persistence pattern
  (load at page init, save on every mutation).
- **App:** SharedPreferences (the uiPrefs store) key `geofences`,
  same JSON shape, owned by a new `Geofence.kt` object modeled on
  `Checkin.kt` (prefs accessors + policy/record CRUD + evaluator).
- Fence stores are **per client and never synced** in v1 (§10).

### 2.4 Crossing history entry (local only)

```json
{ "t": 1760000000000, "fence": "Camp Fence", "node": 3820165428,
  "dir": "IN", "alerted": true, "note": "reported by this client" }
```

`note` records provenance/outcome: `self-report`, `watcher-report`,
`heard from !a1b2c3d4`, `cooldown — not alerted`, `send cap — local
only`, `re-derived (stale) — not alerted`. History is capped at 50
entries per client, newest first, shown in the fence manager (§6).

---

## 3. Position inputs

The evaluator consumes positions exactly as the clients already file
them on node records. The build adds a per-node **last-position
receipt time** and **position precision** where missing:

- **Console:** positions land via (a) the config-stream NodeInfo
  decode (node record creation, `lat`/`lon` on `S.nodes`) and (b)
  `positionTraffic(from, payload)` on port 3, which patches the node
  record through `touchNode()`. Extend the node record with
  `posAt` (receipt ms) and `posBits`, set in both paths;
  `positionTraffic` additionally decodes Position field 22
  (`precision_bits`). (Build-time check: `positionTraffic`'s longitude
  decode should be verified while wiring this — the evaluator is only
  as good as the filed coordinates.)
- **App:** positions land on `Overland.MeshNode` (`lat`, `lon`,
  `precisionBits` already carried since 0.9.10) through the
  POSITION_APP decode in `Proto.kt` and NodeInfo filing in
  `MainActivity`. Add `lastPosAt: Long` to `MeshNode`, stamped
  wherever a position is filed.
- The watched node's own client also feeds its **own connected
  radio's** record through the same paths (stream + its position
  packets as filed) — the evaluator reads node records uniformly and
  does not special-case self beyond the reporter rule (§5.2). The
  phone's own GPS is **not** an input: "your node" means your radio.
- A position with null/0,0 coordinates (no GPS lock) is ignored by
  intake today and therefore by the evaluator; the pair's staleness
  clock keeps running from the last good fix.

Distance is haversine in meters (the app already has `distMeters()`;
the console computes the same formula in its map code — extract one
shared helper per client).

---

## 4. Evaluator

### 4.1 Shape

A pure core, implemented once per client with identical semantics:

```
evaluatePair(state, fence, distM, uncertM, nowMs) ->
    { newState, alert: null | "IN" | "OUT", blocked: bool }
```

All side effects (persistence, TX, notifications, strips) live outside
the core, driven by its result. Both builds unit-test the core against
the §9 tracks.

### 4.2 Uncertainty U (the fuzz floor)

From the watched node's last position `precision_bits`, using the
product's own GPS precision ladder (the values behind the
"Precise / ~1 mi / ~3 mi / ~5 mi / ~10 mi" picker labels in both
clients):

| precision_bits | U (meters) | Ladder label |
|---|---|---|
| 32 | 25 | Precise (nominal GPS error) |
| 15–31 | 100 | finer than the coarsest named rung |
| 14 | 1609 | ~1 mi |
| 13 | 4828 | ~3 mi |
| 12 | 8047 | ~5 mi |
| 11 | 16094 | ~10 mi |
| ≤10 | 32188 | coarser than the coarsest rung |
| absent | 25 | assumed precise (see §4.6 note) |

### 4.3 Thresholds, hysteresis, blocked pairs

- Hysteresis floor: `h = clamp(0.10 × radiusM, 10, 100)` meters.
- Decision band: `B = max(h, U)`.
- If `B ≥ radiusM` the pair is **FUZZ-BLOCKED**: the node's shared
  position is too coarse to ever prove a crossing. The evaluator
  still tracks the raw state for display, but never alerts, and the
  manager shows the pair as "position too fuzzy" (§6.3). Blocking is
  re-evaluated on every position (a node that starts sharing precise
  positions unblocks; its state then baselines silently, §4.5).
- ENTER test: `distM ≤ radiusM − B`. LEAVE test:
  `distM ≥ radiusM + B`. Between the thresholds: no transition.

### 4.4 State machine

States per pair: `UNK` (unknown), `IN`, `OUT`.

- From `UNK`: a fresh, unblocked evaluation sets `IN` (ENTER test
  true) or `OUT` (LEAVE test true); inside the band it stays `UNK`.
  **Never alerts.**
- From `OUT`: ENTER test true → `IN`, alert `IN` (subject to
  cooldown, §4.5).
- From `IN`: LEAVE test true → `OUT`, alert `OUT` (subject to
  cooldown).
- Staleness (§4.5) forces `UNK` from any state, silently.

### 4.5 Freshness, baseline, cooldown

- **Staleness limit T = 30 min.** A pair whose last position receipt
  is older than T is stale: on the 60 s sweep (and at load, and at
  connect) its state becomes `UNK` without alerting. An arriving
  position older than T **at receipt** cannot happen for live
  packets; stream-filed positions at connect are baselined (next
  rule), not aged.
- **Baseline rule:** the first evaluation of a pair after (a) client
  start, (b) (re)connect / config-stream completion, (c) fence
  creation, (d) fence edit, (e) re-enable, or (f) unblocking — sets
  the state silently and never alerts. Alerts begin with the next
  witnessed KNOWN→KNOWN transition. This is what makes reconnects
  and perspective switches storm-free.
- **Cooldown = 10 min per pair.** After an alert fires for a pair,
  further transitions inside the cooldown still update state but do
  not alert; they are written to history with
  `alerted:false, note:"cooldown — not alerted"`. Cooldown is
  per (fence × node): other fences and other nodes are unaffected.
- The sweep also re-checks fuzz-block status against each watched
  node's latest `precisionBits` (a node can start/stop fuzzing
  without moving).

### 4.6 Notes

- `precision_bits` absent: older position packets may not carry field
  22. U defaults to 25 m (precise). The firmware's PositionModule
  sets the field when it reduces precision, so a fuzzing node is
  expected to declare it; the build should verify this on the bench
  with a fuzzed channel (test T4 covers the declared case).
- Evaluation runs only while the client is connected to its radio
  (console: serial link up; app: link service connected). No
  connection → no positions → no evaluation. This is inherent to
  the feature and is stated in the UI (§6.4).

---

## 5. Wire format

### 5.1 The alert message

```
OVL1:FENCE:<node>:<dir>:<name>
```

- `node` — 8 lowercase hex, the **watched node** that crossed
  (the subject — not the reporter; the reporter is the packet's
  `from`).
- `dir` — `E` (entered) or `L` (left). Single letters follow the
  family's compact style (cf. `OVL1:OK:AUTO`); clients render them
  as the words "entered" / "left".
- `name` — the fence name exactly as stored by the reporting
  client's fence (sanitized per §2.1, ≤ 40 chars).
- Total worst case: 5 + 6 + 8 + 1 + 1 + 1 + 40 = **62 bytes** — one
  packet, comfortably inside family size discipline (cf. POLL ≤ 200).
- Parsers: strict shape check (4 fields, 8-hex node, dir ∈ {E, L},
  name non-empty ≤ 40); anything else is ignored. Unknown-verb
  behavior covers older clients — they ignore `FENCE` entirely.
- Packet-log summaries (both clients) render it as
  `fence alert: RIDGE1 entered "Camp Fence"` — name + node +
  direction, the only data the packet has.
- Deliberately **no** fence id, coordinates, distance, or radius on
  the wire. A receiving client matches the alert to its own fences
  **by name**; an unmatched name still renders (§6) against no local
  geometry.

### 5.2 Who transmits: self-report first, watchers second

For a crossing detected by client C about watched node X, on a fence
whose route is not PRIVATE:

1. **If X is C's own connected radio** (console: `isSelfNode(X)`;
   app: `X == myNodeNum`): C transmits immediately. The node's own
   client is authoritative.
2. **Otherwise C is a watcher:** C waits a random 2–8 s. If an
   identical `FENCE` alert (same node, dir, and name) is heard in
   that window — from X's own client or another watcher — C
   suppresses its send and records history
   `note:"heard from !<reporter>"`. If the window passes quietly, C
   transmits.
3. Receivers dedupe: an identical (node, dir, name) alert received
   within **15 min** of the first is not re-rendered (the packet
   log still shows it; no strip, no sound, no badge increment).
4. A client that receives a `FENCE` alert about **its own radio**
   treats it as authoritative for surfacing (§6) even if its own
   evaluator hasn't seen the crossing — and its evaluator marks the
   pair's state accordingly (silently) so it won't re-report the
   same crossing.
5. **Send cap:** one position update can cross several fences. A
   client transmits at most **3** routed `FENCE` alerts per position
   update; further crossings from the same update are surfaced
   locally only, with history note `send cap — local only`.

### 5.3 Transmission per routing scope

| Scope | Transmitted? | Channel | Surfaced by receivers |
|---|---|---|---|
| PRIVATE | **Never** | — | Local surfaces only (§6), on the evaluating client. Never enters a thread (locked local-only rule). |
| BROADCAST | Yes | 0 (Public Mesh) | Every Outpost client. |
| FRIENDS | Yes | 0 | Clients where the **watched node** is in the viewer's friend set (console `friendNodes` / app friend state). |
| FAVORITES | Yes | 0 | Clients where the **watched node** is in the viewer's favorites (console `favNodes` / app `favNodeNums()`). |
| ROOMS | Yes, once per selected room | Each selected room's channel idx | Every client holding that room (they hold its PSK). |

**Security truth, stated plainly (goes in the manual too):**
FRIENDS and FAVORITES are *display etiquette*, exactly like room
admins and profile audiences. The packet rides channel 0 under the
standard mesh key, so any node in range receives it; Outpost clients
agree to only *surface* it when the relationship holds. Only
PRIVATE (never sent) and ROOMS (the room's own PSK) limit
distribution cryptographically. A BROADCAST/FRIENDS/FAVORITES alert
also **names the watched node and the fence on the public mesh** —
the create UI warns about fence naming for those scopes (§6.4).

### 5.4 PROTOCOL.md addition (apply verbatim with the build)

Wire changelog line:

> - **0.9.x**: added geo-fence alerts — `OVL1:FENCE:` (see wire
>   format). Client-evaluated; no firmware change.

Format block:

```
OVL1:FENCE:<node>:<E|L>:<name>
                            geo-fence crossing alert: the watched
                            <node> (8-hex) Entered or Left the fence
                            called <name> (≤40 chars, sanitized).
                            Carries no coordinates by design. Sent by
                            the crossing node's own client when it
                            detects the crossing, else by a watcher
                            after a short random backoff; receivers
                            dedupe identical crossings for 15 minutes
```

Routing rule line (in the Routing rules list):

> - Geo-fence alerts (`OVL1:FENCE:`): per-fence routing — never
>   transmitted (PRIVATE), channel 0 (BROADCAST / FRIENDS /
>   FAVORITES, the latter two surfaced only by clients whose
>   friend/favorite relationship to the watched node qualifies), or
>   once on each selected room's channel (ROOMS).

---

## 6. Surfaces

### 6.1 Console — map rendering

Extend `drawMap()` (canvas `#mapCanvas`) with a fence layer drawn
after waypoints:

- Enabled fence: circle at anchor with radius scaled by the current
  projection (the same meters-per-pixel math the waypoint/node
  layers use), amber ring (2 px) + 8% amber fill, center dot, and
  the fence **name label** above the circle's top edge, drawn in the
  plaque style of the 0.9.77 waypoint callouts (semi-opaque black
  backing) so it stays readable over terrain.
- Waypoint-anchored fence: the waypoint's category glyph at the
  center instead of a plain dot.
- Disabled fence: same geometry in dim grey, no fill.
- Own-node-inside indication: if the connected radio's own record is
  currently INSIDE an enabled fence, the ring is drawn green.
- Fence circles participate in `mapClick` hit-testing (a click
  inside a fence circle selects that fence in the manager, §6.3);
  register their screen geometry alongside `wpPlaqueHits`.

### 6.2 Console — creation / editing

One dialog, used for create and edit, modeled on the waypoint
sender (`#wpSender` patterns) and the existing settings dialogs:

- Entry points:
  1. Map tab toolbar: **＋ Geo-Fence** button beside ＋ Add Waypoint.
  2. From any waypoint (waypoint list row or map plaque menu):
     **＋ Fence Around This Waypoint** — prefills a waypoint anchor
     (snapshot), name = waypoint name, radius default.
  3. Manager row **Edit** (§6.3) reopens the dialog with the record.
- Fields: Name (text); Anchor — radio **Pick on Map** (reuses the
  `wpPickArmed` / `wpPreview` pick-mode machinery with a fence
  preview circle that follows the cursor) / **Use a Waypoint**
  (select from `S.waypoints`) / typed lat/lon inputs; Radius —
  preset select + custom meters input, with live preview circle on
  the map behind the dialog and the fuzz warning (§6.4) computed
  live against the watch list; **Watch** — checkbox list of known
  nodes (from `S.nodes`, display name + hex, self first and
  pre-checked, favorites and friends badged); **Alerts Go To** —
  route radio group (Private / Public Mesh (Broadcast) / Friends /
  Favorites / Selected Rooms) with the room multi-select (from
  `S.convoys`, by room name) enabled only for Rooms; Sound checkbox;
  Enabled checkbox.
- Save validates: name non-empty + unique, radius in range, watch
  list non-empty, Rooms route has ≥1 room. On save: persist store,
  baseline all pairs of the fence silently, `drawMap()`, manager
  re-render, one `sessLog` line (`Geo-fence "Camp Fence" saved —
  watching 2 nodes, alerts: selected rooms.` — no coordinates).

### 6.3 Console — manager + alert surfacing

- The Map tab gains a **Geo-Fences** panel beside the waypoint list
  (`renderWpList()`'s panel family): one row per fence —
  name, radius + anchor summary ("200 m · waypoint CAMP" /
  "200 m · map point"), route label, watched-node state chips
  (`RIDGE1: IN`, `AR: OUT`, `OPD1: —` for unknown,
  `DVS: FUZZY` for a fuzz-blocked pair), and
  Enable toggle / Edit / Delete buttons. Below the list, the local
  **crossing history** (last ~10 shown, from §2.4).
- Fence state chips re-render on every evaluation that changes a
  pair and on the 60 s sweep (staleness can change a chip without a
  packet).
- Alert surfacing (crossings this client detects or receives):
  1. `sessLog` line + `logSys` line, exact copy per §7.
  2. A count badge on the Map **tab button** (the
     `idFrndBadge` hidden-badge span pattern), cleared when the
     Map tab is opened.
  3. A system strip in the addressed thread for routed scopes
     (§5.3): a `S.chat` entry `sys:'fence'` on the channel the
     alert rode (0 or room idx), rendered by the chat renderer next
     to the existing `sys==='profreq'` branch — slim centered pill,
     per the locked system-events style. PRIVATE crossings create
     **no** chat entry.
  4. Sound: if the fence's `sound` is on, a short two-tone
     WebAudio beep (add a minimal `fenceBeep()` helper if the
     console has no existing alert tone; it must not fire for
     deduped repeats or cooldown-suppressed crossings — only for
     surfaced alerts).

### 6.4 Console + app — create-time warnings (exact copy)

Fuzz warning, shown live in the editor when any watched node's
current U ≥ the chosen radius, and as a per-pair note in the
manager:

> ⚠ <NodeName>'s position is only shared within ~3 mi, so a 200 m
> fence can't detect their crossings. Make the fence at least
> ~3 mi wide, or watch a node that shares a more precise position.

(The "~3 mi" and the minimum are computed from that node's ladder
rung; for U = 25 m precise nodes no warning appears.)

Naming hint, shown when route is BROADCAST, FRIENDS, or FAVORITES:

> Alerts on the public mesh carry this fence's name and the node
> that crossed. Pick a name that's safe to say out loud.

Connection note in the manager header:

> Fences watch while this client is connected to a radio.

### 6.5 App — map + manager

- **MapView:** fences render through the existing **coverage-circle
  layer** (the layer that draws node precision circles,
  `map_show_precision`) — add fence circles as coverage items in
  the Outpost amber (ring + translucent fill), with the fence name
  drawn by the layer's existing label path. Disabled fences render
  at reduced alpha. Waypoint-anchored fences also draw the waypoint
  glyph at center via the existing waypoint glyph path.
- **Manager:** a **Geo-Fences** section on the Map page, following
  the Rooms index pattern (list rows + ＋ New): row = name, radius,
  anchor summary, route, state chips per watched node (same labels
  as console), enable toggle. Tapping a row opens the fence's
  editor page (single scrolling form, scaffold + section cards,
  same fields as §6.2; anchor set by **Pick on Map** — a MapView
  tap-to-place mode like the node-page minimap tap handling — or
  **Use a Waypoint** from the received `waypoints` list, or typed
  coordinates). Crossing history at the bottom of the Map page
  section (last ~10).
- Waypoint rows (map page waypoint list) gain **＋ Fence** — the
  same prefill as the console's waypoint entry point.

### 6.6 App — alert surfacing

1. **Android notification** on a dedicated channel
   `geofence_alerts` ("Geo-Fence Alerts"), following the
   `notifyChatMessage` / `notifyAllowed` patterns and the user's
   notification settings; notification text is the §7 copy;
   tapping it opens the Map page. The fence's `sound` flag maps to
   the notification's sound on/off for that alert.
2. **System strip** in the addressed thread: a `ChatMsg` with
   `sys = "fence"` on the alert's channel, rendered by the same
   slim-pill system-strip renderer as `sys == "profreq"`
   (`profReqRow` family) — a dedicated `fenceRow` with identical
   styling. PRIVATE crossings create no chat entry (they still
   notify + record history).
3. **History + manager chips** update exactly as the console's.
4. Alert evaluation and notification must work while the app is in
   the background **with the link up** (the LinkService connection
   keeps packets flowing; the evaluator hooks the same packet path
   the chat intake uses, not a UI-only path).

---

## 7. Copy deck (exact strings)

Rendered alert text — notification, thread strip, session log,
history (name + node + direction only; node shown by display name,
falling back to short name, then `!hex`):

- Enter: `⬢ RIDGE1 entered Camp Fence`
- Leave: `⬢ RIDGE1 left Camp Fence`

Console session-log variants (same text, log prefixes are the
log's own):

- Detected locally: `Geo-fence: ⬢ RIDGE1 entered Camp Fence`
- Received: `Geo-fence: ⬢ RIDGE1 entered Camp Fence (reported by !a1b2c3d4)`

Local-only extras — permitted **only** in the local Radio Log /
manager history of the evaluating client (never transmitted, never
in thread strips or notifications):

- `… (412 m from center)` — measured distance at the crossing fix.
- Stale re-derivation: `Geo-fence: RIDGE1's position for Camp Fence
  is stale — state cleared (no alert).`
- Fuzz block: `Geo-fence: RIDGE1's shared position is too fuzzy to
  judge Camp Fence crossings.`

Route labels (editor + manager, both clients):
`Private — only this device` · `Public Mesh — broadcast` ·
`Friends` · `Favorites` · `Selected Rooms`.

State chip labels: `IN` · `OUT` · `—` (unknown/stale) · `FUZZY`
(blocked).

---

## 8. Edge cases

- **Fence edited while a node is inside:** edits (radius, anchor,
  watch list, route, sound) re-baseline every affected pair
  silently at save. No alert is ever caused by an edit itself. A
  node removed from `watch` has its pair state and cooldown
  deleted; a node added starts at UNK/baseline.
- **Fence deleted:** pair states deleted; no LEAVE alert for nodes
  that were inside; history gains `Fence "Camp Fence" deleted.`
- **Fence disabled / re-enabled:** disabled fences are skipped by
  the evaluator and the sweep; re-enabling baselines silently.
- **Disconnect / reconnect:** on config-stream completion, all
  pairs baseline from the node DB as filed (using filed receipt
  times; anything already stale baselines as UNK). Alerts resume
  from the next witnessed transition. The console's identity split
  is handled by storing watch entries as literal numbers and
  testing self-hood with `isSelfNode()` (either number).
- **Console perspective switch (different radio / Remote Admin):**
  treated as a fresh connect (baseline). During a Remote Admin
  session the evaluator keeps reading the **local** radio's parked
  node table (the `RA.homeChannels` precedent — fences are a
  local-radio surface; no fence evaluation is performed against
  the remote node's mesh view, and no FENCE alerts are transmitted
  during a session).
- **No GPS lock:** null-coordinate positions never reach the
  evaluator (§3); the pair simply ages toward stale.
- **Overlapping fences:** each fence evaluates independently; one
  position update may alert on several fences (subject to the §5.2
  send cap for transmitted alerts; local surfacing is uncapped).
- **Two clients, same fence name, different geometry:** alerts
  match by name only (§5.1). Each client renders a received alert
  against its own record of that name; if the geometry differs,
  the strip is still truthful about the *reporting* client's
  fence. The editor's duplicate-name refusal is per client store;
  the naming hint (§6.4) is the mitigation. Accepted for v1.
- **Watched node changes its sharing precision:** U is recomputed
  per position; a pair can become fuzz-blocked (history note, no
  alert) and later unblock (baseline silently).
- **Watched node is a stock/foreign node:** fully supported —
  watcher-side evaluation needs only its standard position
  broadcasts. Its crossings are reported by watchers (no own client
  exists to self-report), per §5.2 rule 2.
- **Own radio is also watched by a fence on the other client:**
  normal dedupe (§5.2 rules 2–4) keeps it to one transmitted alert.
- **Clock jumps:** all times are local receipt times on one clock
  per client; cooldown/staleness use monotonic deltas where the
  platform offers them (app: `elapsedRealtime` for intervals,
  wall clock only for display).

---

## 9. Test plan (synthetic position tracks)

The evaluator core (§4.1) is driven with synthetic (distM, U, now)
sequences in both clients' test setups (console: the seeded-page
Puppeteer harness pattern, feeding `positionTraffic` + the sweep;
app: unit tests on `Geofence.kt`'s pure core). Feeding full tracks
through the intake path (not just the core) is required for T1–T4.

| # | Track | Expected |
|---|---|---|
| T1 | Clean crossing, R=200, precise node: fixes at 500 m → 300 m → 100 m (baseline at 500), then 350 m → 600 m | Exactly one ENTER alert (at the 100 m fix), exactly one LEAVE (at the 600 m fix; the 350 m fix is inside the leave band B and does not fire). |
| T2 | Boundary jitter: node OUT, 20 fixes oscillating between R−10 m and R+10 m (inside band B = max(h,25)) | Zero alerts, state stays OUT throughout; then a fix at R−B−50 → one ENTER. |
| T3 | Staleness: node IN (alerted), fixes stop; sweep past 30 min; fresh fix lands OUT; next fix lands IN | State goes UNK at the sweep with no alert; the OUT fix alerts nothing (re-derived); the IN fix fires exactly one ENTER. |
| T4 | Fuzz floor: watched node precision_bits=13 (U≈4828), R=200; track crosses the true circle repeatedly | Pair is FUZZ-BLOCKED: zero alerts; manager shows FUZZY; create-time warning text asserted. Same track with bits=32: alerts fire per T1. |
| T5 | Overlap + send cap: 4 fences same center (R=100/200/300/400), route BROADCAST, one fix jumps from 600 m to 50 m | 4 local alerts; exactly 3 transmitted FENCE packets (cap); the 4th history entry reads `send cap — local only`. |
| T6 | Dedupe: watcher client evaluating a remote node's crossing; an identical FENCE alert for the same crossing is injected during the backoff window | Watcher suppresses its send; history note `heard from !…`. Self-crossing case: own client sends immediately (no backoff). Receiver case: a second identical alert 5 min later renders no second strip/sound. |
| T7 | Cooldown: precise node crosses IN (alert), OUT, IN again, all within 10 min | Exactly one alert total; final state IN; suppressed transitions present in history with `cooldown — not alerted`. |
| T8 | Waypoint snapshot: create fence from waypoint CAMP at (lat1, lon1); re-send the waypoint at (lat2, lon2) 1 km away | Fence anchor unchanged (lat1, lon1); manager still shows "Waypoint CAMP (snapshot)"; crossings judge against the snapshot. |
| T9 | Routing matrix: one fence per scope; force a crossing | PRIVATE: zero packets on any channel. BROADCAST: one packet on ch 0. FRIENDS/FAVORITES: one packet on ch 0; a seeded receiver without the relationship renders nothing; with it, renders the strip. ROOMS (2 rooms selected): one packet per room channel, none on ch 0; strips land in the two room threads. |
| T10 | Edit/reconnect storms: node IN; fence radius halved (node now outside), app restarted, console reconnected | No alert from the edit, the restart, or the reconnect; states re-derived; the node's next genuine crossing alerts once. |

---

## 10. Explicitly out of v1

- **Polygons / multi-point fences** — circles only (recorded
  design). The data model's anchor is deliberately a single point
  so a polygon anchor can be added without breaking stored fences.
- **Node-anchored (moving) fences** — a fence whose center follows
  a moving node. The 2026-10-22 notes said "possibly"; v1 excludes
  it: it doubles the evaluator's inputs (both ends moving, both
  ends' staleness/uncertainty), and the recorded use cases
  (camp/waypoint arrival + departure) are covered by fixed anchors.
- **Fence sharing / sync** between clients (no invite-style fence
  codes, no FRNDSET-style push). Stores are local; two clients that
  should agree on a fence are configured by hand with the same
  name + geometry (and §8 documents the consequence).
- **Dynamic watch groups** ("watch all favorites" as a live group)
  — the watch list is explicit node numbers (§2.1), so a fence's
  meaning never changes silently when a friend/favorite list does.
- **Deck evaluation and firmware evaluation** — app + console only.
  A standalone radio never evaluates fences in v1.
- **Alert repeats / acknowledgments** — one transmission, mesh
  best-effort (contrast SOS, which repeats; crossings are
  informational, not emergencies).
- **Per-fence schedules** (active hours) and **per-node fences**
  (different radius per watched node) — one geometry per fence.

---

## 11. Owner-vetoable defaults (picked; change freely)

| Default | Value picked |
|---|---|
| Default radius | 200 m (presets 50/100/200/500/1000 + custom; range 25–5000 m) |
| Staleness limit T | 30 min |
| Cooldown per (fence × node) | 10 min |
| Hysteresis floor h | 10% of radius, clamped 10–100 m; decision band B = max(h, U) |
| Precise-node uncertainty | 25 m nominal (ladder table §4.2) |
| Watcher backoff | random 2–8 s; receiver dedupe window 15 min |
| Transmitted-alert cap | 3 per position update |
| New-fence defaults | route PRIVATE, sound on, enabled, watch = own node only |
| Alert glyph | `⬢` in rendered copy (§7) |
| Verb spelling | `FENCE` with `E`/`L` direction codes |
| Waypoint anchors | snapshot coordinates (fence does not follow a moved waypoint) |
| "Watch my node" | stored as the literal node number at save time (no retargeting when a different radio connects) |

**Build order:** (1) wire codec + strict parser + packet-log
summaries in both clients; (2) store + pure evaluator core + §9
core tests; (3) console surfaces (map layer, dialog, manager,
surfacing) + harness tracks T1–T10; (4) app surfaces (Geofence.kt,
MapView layer, Map-page manager/editor, notification + strips) +
unit/harness tracks; (5) the §5.4 PROTOCOL.md addition lands with
whichever client ships first; (6) cross-client bench test: one
radio watched by both clients, one crossing, exactly one alert
rendered per surface.
