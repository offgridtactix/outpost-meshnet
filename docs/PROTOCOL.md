# Outpost — Protocol v1

## Wire changelog

- **0.9.28**: room category enters the protocol — `OVL1:RCAT:<CAT>`
  is announced on a room's own channel (when a member's filed
  category for the room changes, once per room shortly after boot,
  and in answer to `OVL1:RCAT?`); receivers file it for that channel
  slot. Invite codes and local records are unchanged; older clients
  ignore the new verb. The same release turns automatic device
  telemetry on by default fleet-wide (one-time migration at first
  boot; device metrics only — no wire change).
- **0.9.23**: audience canonification — PROFCFG gains the pick
  tiers FRIENDS_ROOMS / FRIENDS_PICK / ROOMS_PICK with fr= / rm=
  pick sets (app spellings canonical; see Additions). FRNDLIST? /
  FRNDLIST: friends-list sharing lands on the firmware side.
  Profile serves/announces carry v=<OUTPOST_VERSION>. Deck chat
  and DM sends are genuine TEXT_MESSAGE_APP plain text (OVL1:MSG
  remains understood on receive for older decks).
- **0.9.x**: added geo-fence alerts — `OVL1:FENCE:` (see wire
  format). Client-evaluated; no firmware change.
- **Console 0.9.74**: room categories gain a canonical listing order
  (by kind: `GENERAL`, then physical locations
  `LOCAL`/`TRAIL`/`OUTPOST`/`BASECAMP`, then activities
  `EVENT`/`HUNTING`/`EXPEDITION`/`RESCUE`, then groupings
  `FLEET`/`CONVOY`/`FLOTILLA`) and a one-line "why pick it"
  description each, shown in the console's Category Definitions.
  Wire values and category behavior are unchanged.
- **Console 0.9.70**: room category `GENERAL` added — the neutral
  default (no bulletin lead, no special tool order or defaults).
  Unknown or absent categories now fall back to `GENERAL` in current
  clients (older clients fell back to `CONVOY`); legacy `OVLCONVOY1:`
  codes (no `cat`) likewise default to `GENERAL`. Rooms already
  stored keep their category.
- **0.9.10**: added the band scan — `OVL1:SCAN?` (local-origin request)
  answered by `OVL1:SCAN:BEGIN` / `OVL1:SCANR` / `OVL1:SCAN:END`, or
  `OVL1:SCAN:BUSY`. The radio sweeps the region plan's channels for the
  active preset measuring peak RSSI; see the wire format section.
- **0.8.0**: invite codes v2 — prefix `OUTPOST:`, JSON gains `cat` (room
  category); legacy `OVLCONVOY1:` codes still parse (cat defaults to
  CONVOY). Added `OVL1:BULL:` (room bulletin) and `OVL1:RLY:` (relay/rig
  health beacon). `OVL1:PROF:` gains `rig=<8-hex node id>` (person → rig
  link) and `k=RIG` (rig profile marker); both are excluded from the
  PROFH hash, like `v=`. Channel 0's display label is now "OUTPOST Public".
- **0.7.0**: added `OVL1:POLL:` / `OVL1:VOTE:` (group polls); `OVL1:WP:` gains
  optional `,<CAT>` category field (backward compatible); `OVL1:PROF:` gains
  `v=<version>` key.

## Architecture

The companion app speaks the **standard Meshtastic phone API** over BLE —
no custom firmware interface needed. Outpost features ride on
`PRIVATE_APP` (portnum 256) with payloads starting with the ASCII magic
`OVL1:`. Stock Meshtastic nodes forward these as opaque packets; Outpost
nodes (and the app) interpret them.

## BLE transport (verified against meshtastic/firmware)

- Service UUID: `6ba1b218-15a8-461f-9fa8-5dcae273eafd`
- ToRadio (write, acknowledged): `f75c76d2-129e-4dad-a1dd-7866124401e7`
- FromRadio (read; drain until empty): `2c55e69e-4993-11ed-b878-0242ac120002`
- FromNum (notify doorbell): `ed9da18c-a800-4f66-a670-aa7547e34453`

Flow: scan for the service UUID → connect → MTU 512 → write
`ToRadio{want_config_id}` (triggers config + node-info stream) → subscribe to
FromNum → on notify, read FromRadio repeatedly until an empty read.

Protobuf field numbers used (verified against meshtastic/protobufs):

- ToRadio: `packet = 1`, `want_config_id = 3`
- MeshPacket: `from = 1` (fixed32), `to = 2` (fixed32), `channel = 3` (varint),
  `decoded = 4`, `id = 6` (fixed32)
- Data: `portnum = 1` (varint), `payload = 2` (bytes)
- FromRadio: `packet = 2`, `my_info = 3`, `node_info = 4`
- NodeInfo: `num = 1`, `user = 2`, `position = 3`, `snr = 4`
- User: `long_name = 2`, `short_name = 3`
- Position: `latitude_i = 1` (sfixed32, deg × 1e7), `longitude_i = 2`
- MyNodeInfo: `my_node_num = 1`

## OVL1 wire format

```
OVL1:SOS:<lat>,<lon>        emergency beacon (repeats until cancelled)
OVL1:SOS_CANCEL             stand down a local SOS
OVL1:SOSPROF:d=<desc>;p=<party>;m=<medical>
                            profile card attached to every SOS (emergency
                            override — medical included so rescuers see it)
OVL1:CRUMB_ON / CRUMB_OFF   enable/disable Footprints TX on the connected node
OVL1:CRUMB:<lat>,<lon>      footprint position blip
OVL1:WP:<lat>,<lon>,<name>[,<CAT>]
                            shared waypoint; CAT = CAMP|WATER|FUEL|VIEW|HAZ|GEN
                            (default GEN; the 3-field form still parses)
OVL1:POLL:<id>:<question>:<opt1>|<opt2>[|<opt3>|<opt4>]
                            group poll; id = 6 lowercase hex; question ≤ 60
                            chars; 2-4 options ≤ 20 chars each; ':' and '|'
                            stripped; total ≤ 200 bytes
OVL1:VOTE:<id>:<idx>        vote on a poll; idx = 0-based option index
OVL1:OK                    manual "I'm OK" check-in (a human tapped it)
OVL1:OK:AUTO               automatic check-in (0.9.10): sent by the device
                            itself after a missed check-in + grace period,
                            under a user-set budget (max 3 consecutive);
                            clients render it distinctly from a manual OK
OVL1:JOIN:<room name>      best-effort room-life announce (0.9.10): sent on
                            a room's channel when a user joins it (invite
                            accept or create); a courtesy signal, NOT a
                            roster — channels have no membership protocol
OVL1:LEAVE:<room name>     best-effort room-life announce: sent on the
                            room's channel BEFORE the user removes it
OVL1:MSG:<text>             group text on the private channel
OVL1:BULL:<text>            room bulletin (≤180 chars); receivers pin the
                            latest BULL per room — BASECAMP rooms are
                            bulletin-first (composer in app/console)
OVL1:RADM:<channel>:<id>[,<id>…]
                            room admin update (0.9.15): the room's FULL
                            admin list for the room on <channel> (rooms
                            are keyed by channel index, exactly like
                            bulletins); each id is an 8-hex node id,
                            1–16 entries, first entry conventionally
                            the creator. Broadcast on the room channel
                            after any admin claim, add, or remove.
                            Receivers accept an update only when the
                            payload channel matches the packet's channel
                            AND the sender is a current admin; on an
                            open room (no admins yet) the same packet
                            is a claim — first claim wins. An empty
                            list is never valid: the wire cannot
                            un-admin a room
OVL1:RCAT:<CAT>             room category announce (0.9.28): broadcast on a
                            room's own channel (the packet's channel IS
                            the room slot) when a member's filed
                            category for the room changes, once per
                            room shortly after boot, and in answer to
                            RCAT?. Receivers file the category for
                            that channel slot when it differs from
                            their own — filing a new value re-announces
                            it, so a room converges on one category
                            and cannot storm. Unknown values are
                            ignored (a slot with no filed category
                            reads GENERAL, as before)
OVL1:RCAT?                  room category query (0.9.28): any member may
                            answer with RCAT:<CAT> on the same channel
OVL1:RLY:<batt%>:<chg>:<solarW>:<upH>
                            relay/rig health beacon; chg = 1 charging /
                            0 on battery; solarW = solar watts (may be
                            decimal); upH = uptime hours. Sent by rig /
                            solar-car nodes; receivers show it on the
                            node's card and flag missed beacons
OVL1:PROF?<!a1b2c3d4>       targeted profile request (8-hex node id)
OVL1:PROF:<!a1b2c3d4>:<k=v;…>
                            profile response (broadcast; privacy enforced by channel);
                            k=v body includes v=<outpost version> (e.g. v=0.8.0);
                            person profiles may add rig=<8-hex> linking to
                            their rig node; rig profiles carry k=RIG plus the
                            vehicle keys. rig= and v= are excluded from the
                            PROFH hash
OVL1:PROFH:<8hex>           profile hash beacon (FNV-1a of non-medical encoding)
OVL1:ASSIST:<KIND>:<note>   non-emergency help; KIND = TUG|JUMP|TOOLS|OTHER
OVL1:ASSIST_CANCEL          stand down a local assist request
OVL1:HAZ:<lat>,<lon>,<sev>,<TYPE>,<expH>,<note>
                            hazard pin; sev 1-3; TYPE = WASHOUT|TREE|WATER|
                            ROCK|MUD|SNOW|OTHER; expH = expiry in hours
OVL1:FENCE:<node>:<E|L>:<name>
                            geo-fence crossing alert: the watched
                            <node> (8-hex) Entered or Left the fence
                            called <name> (≤40 chars, sanitized).
                            Carries no coordinates by design. Sent by
                            the crossing node's own client when it
                            detects the crossing, else by a watcher
                            after a short random backoff; receivers
                            dedupe identical crossings for 15 minutes
OVL1:SCAN?                  band scan request (0.9.10). LOCAL ORIGIN ONLY —
                            a scan ties up the requesting node's own radio
                            for seconds, so radios ignore SCAN? from the
                            mesh. The radio sweeps the channels of its
                            region plan for the active modem preset (the
                            same slot derivation the firmware configures
                            itself with), dwelling ~50 ms per channel and
                            recording the PEAK RSSI heard. Mesh traffic
                            takes precedence: the scan starts only on an
                            idle radio and aborts (radio restored to its
                            home channel first) if a transmission queues,
                            a packet starts arriving, or SOS arms. While a
                            sweep runs, the radio cannot hear other
                            channels — it is a sampling snapshot, not a
                            receiver. Replies (addressed to the radio
                            itself, so the attached client sees them):
OVL1:SCAN:BEGIN:<count>,<startKHz>,<stepKHz>,<home>,<noise>
                            the plan: channel count, center frequency of
                            channel 0 and channel step in kHz (so clients
                            compute every channel's frequency), the plan
                            index of the radio's own channel (-1 = radio
                            is on a verbatim override frequency), and the
                            home channel's noise floor in dBm
OVL1:SCANR:<idx>,<rssi>,<rssi>,…
                            one chunk of results: plan index of the first
                            value, then peak RSSI in dBm per channel
                            (36 values max per packet; -128 = no valid
                            sample). US LongFast (104 channels) = 3 chunks
OVL1:SCAN:END:<sampled>,<aborted>
                            trailer: channels sampled, aborted = 1 when
                            the mesh took the radio back early (results
                            cover the first <sampled> channels only)
OVL1:SCAN:BUSY              the radio could not start (transmitting,
                            receiving, traffic queued, or a scan already
                            running) — retry shortly
OVL1:OVERDUE:h=<handle>;p=<party>;d=<desc>;la=<lat>;lo=<lon>[;mv=<move>][;ls=<epoch>]
                            missed-check-in / dead-man escalation broadcast.
                            mv= (0.9.10) reports movement — "moving" or
                            "still:<epoch seconds of last move>" — movement
                            is REPORTED, never a veto on the alert. ls= is
                            the sender's last check-in (epoch seconds), so
                            receivers can say "has not checked in since …"
```

**Display name (2026-11-17):** the breadcrumb feature is named
**Footprints** in every client UI (app, console, deck). The rename is
display-only — the wire verbs `OVL1:CRUMB:`, `CRUMB_ON` and
`CRUMB_OFF` are frozen and unchanged, so mixed fleets interoperate
exactly as before.

Control packets (`SOS`, `SOS_CANCEL`, `CRUMB_ON/OFF`) are honored by the
firmware module only when they originate from the locally-connected node
(`from == self`), i.e. sent from the app through its own radio. `SCAN?`
(0.9.10) follows the same local-origin rule.

## Rooms (private/public groups)

A room is one Meshtastic secondary channel (index 1–7) with its own PSK and
a **category** (expanded 2026-10-23, owner decision; `FLEET` added
2026-10-24; `GENERAL` added 2026-10-24, console 0.9.70; canonical
order and pick descriptions 2026-10-24, console 0.9.74). Listings
everywhere use ONE order, **by kind**: the default first, then
physical locations, then activities, then groupings. Each category
carries a one-line description of why a user would pick it:

- `GENERAL` — Any group, any purpose. The neutral default, with none
  of the extras. (Not bulletin-lead; default tool order, no special
  defaults.)
- `LOCAL` — Neighbors and nearby groups who talk often. Leads with
  bulletins and everyday chat. (Bulletin-lead.)
- `TRAIL` — Out on the trail together. Leads with waypoints and
  navigation. (Check-in scheduler defaults on.)
- `OUTPOST` — A work crew or a base of operations. Leads with
  bulletins and coordination. (Bulletin-lead; the room counterpart
  of the Outpost node kind.)
- `BASECAMP` — A camp that stays put while groups come and go. Leads
  with bulletins. (Bulletin-lead.)
- `EVENT` — A one-off gathering — a race, a rally, a weekend. Leads
  with bulletins and check-ins. (Bulletin-lead.)
- `HUNTING` (label "Hunting/Fishing") — Hunting and fishing parties.
  Leads with positions and waypoints.
- `EXPEDITION` — Long, multi-day trips into remote country. Leads
  with waypoints, check-ins, and trip tools.
- `RESCUE` — Search and rescue work. Leads with positions,
  check-ins, and overdue alerts.
- `FLEET` — On-road fleets and touring groups. Leads with the map,
  check-ins, and dispatch bulletins. (Bulletin-lead.)
- `CONVOY` — Vehicles traveling together off-road. Leads with
  driving tools, positions, and check-ins.
- `FLOTILLA` — Boats traveling together. Leads with positions and
  navigation.

Unknown category values fall back to GENERAL in current
clients (CONVOY in older clients). The category is carried in the
invite code and each client's local room record, and — since
0.9.28 — announced on the room's own channel as `OVL1:RCAT:<CAT>`
(see the wire format), so a node learns a room's real category
from the room itself, not only from the invite it arrived with.
The wire routing is unchanged (still per-channel). The primary channel 0 stays
the default mesh and is labeled **OUTPOST Public** in app/console channel
tables (display label only). No firmware changes needed: the radio decrypts
per-channel packets in the stack and hands the app the plaintext regardless
of channel.

### Room admins (0.9.15)

The room's creator is its first admin. In a room with admins, only
admins can post bulletins (`OVL1:BULL:`) and create polls
(`OVL1:POLL:` / `OVL1:POLLX:`); clients ignore those packets from
non-admins in an admin'd room. Votes are never gated. Admins can add
more admins; the list can never drop to zero. The admin list lives in
each client's local room record and travels in invite codes (below);
changes broadcast as `OVL1:RADM:` on the room channel. A room with no
admin list is an **open room** — anyone in the room can post bulletins
and create polls, and any member can claim admin (first claim wins).
Enforcement is client-side etiquette on a shared-key mesh: every
Outpost client honors the same list, and nothing about it is
cryptographic security. There is no admin recovery in v1 — a room
whose admins all vanish keeps its gated features frozen.

### Channel table

| Channel | Use | Key |
|---|---|---|
| 0 | OUTPOST Public — primary mesh (default). Text chat, NodeInfo, positions, public SOS. | default mesh key |
| 1–7 | Room slots (category per the Rooms section). All OVL1 traffic for the room. | per-room PSK |

- Private convoy: 32-byte random PSK (AES-256), generated with SecureRandom.
- Public convoy: 1-byte PSK `0x01` = Meshtastic's "default key" shorthand
  (see firmware `Channels.cpp` — this is the well-known, minimally-secure key).

### Admin phone-API messages (field numbers verified against
`src/mesh/generated/meshtastic/{admin,channel,config}.pb.h`)

The app configures channels via `ADMIN_APP` (portnum 6) addressed to its own
node number (`MeshPacket{to: my_node_num, channel: 0}`):

- `AdminMessage{set_channel = 33}` → `Channel{index = 1, settings = 2, role = 3}`
  with `role = SECONDARY (2)`. `ChannelSettings{psk = 2, name = 3}` (name <12 bytes).
  Applied immediately by the radio, no reboot.
- Leave: `AdminMessage{set_channel = 33}` → `Channel{index = 1, role = 3 (DISABLED = 0)}`.
- Low-profile: `AdminMessage{set_config = 34}` → `Config{position = 2}` →
  `PositionConfig{position_broadcast_secs = 1}`; 86400 s on, 900 s (standard
  interval) off. Re-applied on every connect while the active convoy's
  low-profile toggle is on.
- Forget Node (console 0.9.76): `AdminMessage{remove_by_nodenum = 38}` →
  uint32 nodenum. The radio's AdminModule calls
  `NodeDB::removeNodeByNum`, which purges the node from the radio's node
  database and saves the database to disk. It is not a ban — a node that
  transmits again is heard again like any new node.

### Invite code format (v2, 0.8.0)

`OUTPOST:` + base64url(JSON `{"name": str, "idx": 1-7, "psk": base64, "pub": bool, "cat": <room category>}`).
Shown in a copyable dialog on create (the console also renders it as a QR
code for phone import); join pastes it, validates prefix, index range, and
PSK length (1/16/32 bytes), then pushes the channel to the radio.
**Legacy:** `OVLCONVOY1:` codes (no `cat`) still parse everywhere — the
category defaults to GENERAL (CONVOY in older clients).

**All-rooms bundle (0.9.10 / console 0.9.41):** `OUTPOST-ALL:` +
base64url(JSON `{"v": 2, "rooms": [[name, idx, pskB64, pub01, category],
…]}`) — every room except channel 0. Joining adds each room: skip when
the same slot already holds the same key; a room claims its own slot
when free, else the first free slot; an active channel or another room
is never overwritten. A room's identity is its name + key, not its
slot: rooms can also move between secondary channels (a move onto
another room swaps them), with the channel's GPS precision carried in
the write.

**Room admins in invites (0.9.15):** the single-room invite JSON gains
an optional `"adm"` array of 8-hex node ids (first = the creator),
present only when the room has admins; the bundle tuple gains an
optional 6th element — the admin list as a comma-joined csv of 8-hex
ids (`""` for an open room). Codes and bundles without admin data join
as open rooms; older parsers ignore the extra key / tuple element.
Invite parsing of admin data is lenient (malformed entries are
skipped) — strictness lives on the `OVL1:RADM:` wire parse, not here.

### Routing rules

- Waypoints, check-ins, footprints, convoy chat (`OVL1:MSG:`), polls and
  votes (`OVL1:POLL:` / `OVL1:VOTE:`): active convoy's channel; channel 0
  when no convoy is active.
- SOS / SOS_CANCEL / SOSPROF: public channel 0 by default (nearby strangers
  can help); per-convoy "SOS public" toggle routes SOS to the convoy channel
  instead. SOSPROF always rides the same channel as its SOS.
- Assist (`OVL1:ASSIST:` / `ASSIST_CANCEL`): convoy channel if active, else
  primary channel 0.
- Hazards (`OVL1:HAZ:`): sender's choice per pin — convoy channel (default
  when a convoy is active) or public channel 0.
- Bulletins (`OVL1:BULL:`): the room's channel; receivers pin the latest
  one per room. Composed from BASECAMP rooms.
- Relay beacons (`OVL1:RLY:`): the room channel the rig/solar node serves
  (or channel 0 for an unaffiliated relay).
- Profiles: `PROFH` beacons go to the convoy channel (plus channel 0 when
  share mode is PUBLIC). `PROF?` requests go to the convoy channel.
  `PROF` responses go to the channel matching the share mode (convoy channel
  for CONVOY/ASK approvals, channel 0 for PUBLIC).
- Overdue (`OVL1:OVERDUE:`): the channel recorded when the timer was armed
  (convoy channel if one was active, else 0).
- Polls and votes (`OVL1:POLL:` / `OVL1:VOTE:`): active convoy channel
  (channel 0 when no convoy is active). Each node tallies votes locally;
  no central counter. **Poll expiry (firmware 0.9.3):** a companion
  packet `OVL1:POLLX:<pollId>:<minutes>` is sent immediately after the
  POLL when the creator set an expiry — deliberately NOT a 5th POLL
  field, which would break the shipped app/console/firmware parsers;
  unknown verbs are ignored by older clients. At lapse, voting locks
  and the creator posts the result as a plain chat message
  ("Poll closed: <q> — A 3 · B 1"); no poll object persists.
- Plain text chat stays on the primary channel.
- Geo-fence alerts (`OVL1:FENCE:`): per-fence routing — never
  transmitted (PRIVATE), channel 0 (BROADCAST / FRIENDS /
  FAVORITES, the latter two surfaced only by clients whose
  friend/favorite relationship to the watched node qualifies), or
  once on each selected room's channel (ROOMS).

### Phase 1 wire details (safety core)

**Profiles.** Compact `k=v` pairs joined by `;`, values sanitized (no
`;`, `=`, `,`). Keys: `h` handle, `p` party, `a` category (Person list: O/C/E/H/U/A/R/L — formerly "activity archetype"; the unified descriptor word is Category for every kind —
Person profiles only, see below),
offroader `vm`/`vmo`/`vc` make/model/color, `mo` mods, `g` gear flags
(`w`inch/`s`traps/`j`ack), `ca=1` can-assist; camper `rt` rig type,
`sn` site name, `ns` nights; hiker `th` trailhead, `pr` planned route,
`er` expected return; `m` medical (only when the share context allows).
**0.8.0 keys:** `rig` — on a *person* profile, the 8-hex node id of their
rig (solar-car) node; `k=RIG` — marks a *rig* profile, whose body carries
the vehicle keys (`vm`/`vmo`/`vc`, `rt`) for the rig itself rather than a
person. **Function kinds (`k=`, 2026-10-21)** — the UI calls this
**Node Type** (was "Represents", briefly "User Type" — renamed by
the owner 2026-10-22 because most kinds aren't users at all), defined
for users as: **"Node Type represents who or what this node is used
for."** The marker states the node's FUNCTION — who or what primarily
uses it: (absent) = **Person**
(a human; Category `a=` underneath); `k=RIG` = **Vehicle**
(mounted in/on a vehicle; the node speaks for the rig — the wire value
stays RIG, the label is Vehicle); `k=OUT` = **Outpost** (a fixed
station at home, a long-term camp, or a stationary node set up for
this trip's camp — the Outpost and Basecamp kinds were merged into
Outpost by owner decision 2026-10-23; body may carry `pw` power
source, `ah` antenna height, `sv` service flags); `k=BASE` =
**legacy alias** for Outpost (writers never emit it; receivers render
it as Outpost);
`k=RPT` = **Repeater** (a coverage relay, mostly unattended; `pw`/`ah`/
`sv` apply too); `k=STA` = **Station** (fixed unattended sensing
equipment and infrastructure — a weather station / sensor
platform / infrastructure node; 2026-10-22, "infrastructure"
added by the owner later the same day);
`k=TRK` = **Tracker** (a position beacon — its job is
to be tracked; position-first, minimal profile). Vehicle profiles may
carry `vt=` — vehicle type:
CAR (car), OFF (offroader), OVL (overlander),
CAM (camper/RV), VAN (van), MOTO (motorcycle), UTV (UTV/side-by-side),
TRL (trailer), REC (recovery), MED (medical), BOAT (boater),
AIR (aircraft — added 2026-10-22).
**Permanence (`tp=`, stations only, 2026-10-22):** a station profile
(`k=OUT` / `k=RPT` / `k=STA`; legacy `k=BASE` reads as OUT) may carry `tp=T` (Temporary — set up
for this trip or event) or `tp=P` (Permanent — a long-term install).
Receivers append it to the Represents line ("Outpost — fixed
station or camp · Permanent"). Absent = unspecified; senders apply per-kind
defaults when the user hasn't chosen (Outpost / Repeater / Station: Permanent;
a camp setup under the merged Outpost kind picks Temporary). `tp` never appears on Person, Vehicle, or
Tracker profiles. Unknown `k`/`vt`/`tp`/`tt` values are ignored by
older clients.
**Category (`a=`, Person only, extended 2026-10-22; renamed from "Activity Archetype" to Category 2026-10-22 — the unified descriptor word for every Node Type, matching room Category):** the
descriptor of what the *person* is out doing: `O` Offroader /
Overlander, `C` Camper / RVer, `E` Explorer / Traveler (added
2026-10-24, owner decision — general travel and road-tripping),
`H` Hiker, `U` Hunting/Fishing (merged
2026-10-23, owner decision: the former `U` Hunter and `A` Angler are
one category; writers emit `U`, receivers render both `U` and `A` as
Hunting/Fishing), `R` First Responder (label set by the owner 2026-10-22;
wire code `R` unchanged),
`L` Leisure (added 2026-10-22 — the catch-all for anything that fits
no other category). It rides Person profiles only —
senders omit `a=` (and the category detail keys) whenever `k=` names
any other kind, and receivers render the category only on Person
cards. Unrelated to the vehicle type `vt=MED` (Medical), which is
unchanged: First Responder is a Person category; Medical is a Vehicle category
capability.
**Tracker type (`tt=`, Tracker only, 2026-10-22):** a `k=TRK`
profile may carry `tt=P` (Person), `tt=A` (Animal), `tt=V`
(Vehicle), or `tt=O` (Object) — what the tracker is attached to.
Receivers append it to the Represents line ("Tracker — position
beacon · Animal"). Absent = unspecified (plain Tracker). `tt` never
appears on other kinds.
Identity model: handhelds represent the person, vehicle nodes
represent the rig, trackers are position-only. Receivers render `rig=`
links both ways (person card → rig; rig card → crew). `rig=` and `v=` are
excluded from the PROFH hash (they're link/version metadata, not identity).
Total body capped near ~190 bytes (drops `mo`, `m`, `pr`, `ns`, `er`
first if over budget) so it fits one mesh packet.
`OVL1:PROFH:` advertises the FNV-1a hash of the *non-medical* encoding;
receivers cache per node id and only re-request (`OVL1:PROF?`) on change.
Unknown keys are ignored — forward compatible.
**Firmware identity (0.9.6):** Outpost firmware stamps
`DeviceMetadata.firmware_version` as `<upstream-base>-outpost.<ver>`
(e.g. `2.7.27.6d41e27-outpost.0.9.6`); stock firmware reports the bare
upstream version. Clients treat a node as running Outpost when its
metadata carries the `-outpost.` stamp OR any OVL1 packet from that node
has ever been received (persisted flag — covers the pre-stamp fleet).
The upstream nanopb field is 18 bytes, too small for the stamp, so
Outpost builds widen it to 32; protobuf strings are length-prefixed, so
the wire format is unchanged.
**Status (`st=`, 0.9.10):** a short public status line (≤80 chars) on any
profile kind, encoded right after `p=` and included in the PROFH hash like
any other identity key. Receivers render it as a status line on the node
card and the full profile view. The same text is mirrored into the radio's
Meshtastic User status via setOwner where the client offers the editor.

**SOS profile card.** `SOSPROF` is sent immediately after `SOS` on the same
channel. Receivers attach it to the SOS alert (handles out-of-order arrival
by stashing per sender id). Medical is included unconditionally — emergency
override, stated in the app next to the medical field.

**Assist tier.** `ASSIST:<KIND>:<note>` (note ≤60 chars). Receiving clients
play one calm tone and show a non-siren dialog; `ASSIST_CANCEL` clears it.
`KIND` is uppercase, 8 chars max; unknown kinds render as "needs help".

**Hazards.** `HAZ:<lat>,<lon>,<sev 1-3>,<TYPE>,<expH 1-72>,<note ≤40>`.
Expiry is client-side: `expiresAt = receivedAt + expH·3600s`; expired pins
are dropped on receive, on Map-tab entry, and on a 5-minute sweep.
Re-reports from the same node+position+type replace the old pin.

**Overdue.** `OVERDUE:h=;p=;d=;la=;lo=` with last known position (`0` when
unknown). Sent once at escalation; if the radio isn't linked, the app queues
it and flushes on the next connect.

### Privacy limits (read before relying on this)

- Encryption hides **content**, not **presence**. Anyone in RF range can hear
  that a radio is transmitting; NodeInfo broadcasts put your node in every
  nearby user's node list, and the app says this in the Convoy tab.
- Medical notes are **never** in public beacons or public `PROF` responses —
  only ask-first approvals and convoy-channel shares. The two exceptions are
  deliberate and labeled in the UI: (1) `SOSPROF` attaches medical to SOS
  beacons (emergency override); (2) the overdue broadcast carries only the
  public-safe descriptor, never medical.
- Low-profile mode reduces position/node broadcast chatter — it is
  obfuscation, not invisibility. There is no true stealth on a shared mesh.
- A private convoy's key is only as safe as its distribution: anyone handed
  the invite code can read convoy traffic. Rotate by creating a new convoy.

## Notes

- SOS beacons repeat locally every 60 s (firmware) and are rebroadcast once
  by receiving Outpost nodes (flood assist) to punch through sparse mesh.
- Footprints are rate-limited: max one per 5 minutes per node.
- All coordinates are decimal degrees, WGS84, 6 decimal places.

## Additions (0.9.x design, 2026-10-21)

- `OVL1:PROFSET:<body>` — addressed to the owner's OWN radio
  (PRIVATE_APP, local API or own node only). Body = a full PROF
  body INCLUDING medical. The receiving OverlandModule stores it
  in NVS and serves it per the stored audiences.
- `OVL1:PROFCFG:aud=<tier>,med=<tier>[,fr=<csv>][,rm=<csv>]` —
  audience tiers for the stored profile / its medical block.
  CANONICAL tier spellings (0.9.23 canonification — the app's
  spellings win; the console's FRIENDSROOMS / ROOMLIST forms are
  retired): PUBLIC | FRIENDS | ROOM | ASK | OFF | FRIENDS_ROOMS
  (friends + all private rooms) | FRIENDS_PICK (only the nodes in
  fr=) | ROOMS_PICK (only the channels in rm=). fr= is a csv of
  8-hex node numbers (max 20); rm= is a csv of channel indexes
  (max 8). Field values are boundary-parsed: an fr= value runs to
  the next `,aud=` / `,med=` / `,rm=` key or end of body (commas
  inside fr=/rm= are list separators, never field boundaries).
  Firmware stores tiers in 16-char fields (FRIENDS_ROOMS did not
  fit the pre-0.9.23 10-char field and was silently truncated).
- Profile bodies (PROF serve/announce) carry `v=<OUTPOST_VERSION>`
  (0.9.23): the serving firmware refreshes v= to its own version
  on every serve/announce, so receivers can file a remote node's
  firmware version. Clients file it as the node's fwVersion.
- `OVL1:FRNDLIST?` / `OVL1:FRNDLIST:<body>` (0.9.23, item 7) —
  friends-list sharing, names only. Body:
  `mut=<0|1>;<short>=<long>;…` (mut=1 when the answerer's list was
  trimmed to mutual friends under the reveal-permission rule).
  A radio answers only when the owner enabled list sharing
  (default OFF).
- `OVL1:PROFACK:<hash8>` — the module's confirmation after a
  PROFSET/PROFCFG: the stored profile's hash (same hash as
  PROF/H). Clients watch for it to confirm a save.
- Hosted profiles: a PROF body may carry `for=<8hex>` — the
  profile's subject when a host radio answers on behalf of a
  stock-firmware node. Receivers file it under the subject.

### Friends (client-level, shipped in App 0.9.4)

All addressed PRIVATE_APP payloads between the two nodes:

- `OVL1:FRND:REQ` — friend request.
- `OVL1:FRND:ACC` — request accepted (also the reply to a REQ
  from an existing friend, and to crossed simultaneous
  requests, which complete both sides).
- `OVL1:FRND:DEL` — unfriend, or withdraw/decline a pending
  request.
- `OVL1:FRNDSET:<8hex,8hex,...>` — a client pushes its friend
  set (node numbers, max 20) to its OWN connected radio
  (local API / own node only) so the module can enforce the
  FRIENDS audience tier when answering PROF?.

Client state per node: FRIEND / PENDING_OUT / PENDING_IN,
persisted locally. A FRIENDS-tier profile answer goes to a
friend requester as if the tier were PUBLIC; medical still
requires its own tier to allow it.
