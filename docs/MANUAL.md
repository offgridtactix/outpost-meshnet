# Outpost — User Manual

**Version 1.46 — last updated November 28, 2026.** Tracks Android App
0.9.90 · Console 0.9.114 · Firmware 0.9.31 (T-Deck and Indicator) /
0.9.28 (other boards) · Watch 0.2.0.

Outpost turns ordinary Meshtastic radios into a coordination system for a
group traveling off-grid: named rooms instead of raw channels, profiles
that declare each radio's Node Type, friends, polls, waypoints,
check-ins, and SOS — on the radio itself, on your phone, on your watch,
and on a desktop console. No cell service, no account, no cloud. If two
radios can hear each other (directly or through relays), Outpost works.

This manual is written for the person who owns the gear. Steps are short
and plain. Where a feature has a real limit, the manual says so.

## Contents

- [1. What Outpost Is](#1-what-outpost-is)
- [2. First Setup](#2-first-setup)
- [3. The Console (Desktop)](#3-the-console-desktop)
- [4. The Android App](#4-the-android-app)
- [5. The T-Deck's Own Screens](#5-the-t-decks-own-screens)
- [6. The Watch](#6-the-watch)
- [7. Concepts: Nodes, Profiles, Rooms, Friends](#7-concepts-nodes-profiles-rooms-friends)
- [8. SOS and Check-Ins](#8-sos-and-check-ins)
- [9. Troubleshooting](#9-troubleshooting)
- [10. Stay Connected](#10-stay-connected)
- [11. Glossary](#11-glossary)

---

## 1. What Outpost Is

Outpost is four pieces that work together:

| Piece | What it is | What it's for |
|---|---|---|
| **Firmware** | Outpost software that runs on the radio itself (a Meshtastic fork with the Outpost module inside) | Stores your profile on the radio, serves it to the group, runs the deck's own screens |
| **Console** | A single HTML file you open in Chrome or Edge on a PC, connected to a radio by USB cable | Setup, flashing firmware, backup, settings, the full radio log — the "workbench" |
| **Android app** | The phone companion | Day-to-day use: connect, chat, rooms, maps, profiles, friends |
| **Watch app** | A Wear OS app | Check-ins, quick replies, and SOS from your wrist |

How they fit together:

- **The radio is the hub.** Your identity — your profile, your rooms,
  your friend list — lives on the radio, not in any one app. The phone
  app and the console are editors and windows into it. Unplug them and
  the radio keeps working.
- **Everything speaks one language.** All Outpost features ride on the
  standard Meshtastic mesh as small text packets (the "OVL1"
  protocol), so a plain stock Meshtastic radio still forwards Outpost
  traffic without understanding it — and can be a full member of the
  mesh with a hosted profile (see §7).
- **No internet is required for the mesh itself.** Maps can use cached
  tiles, the console is one local file, and the watch talks straight
  to a radio. Internet only helps for downloads and map tiles.

Example cast used throughout this manual: **Alex Rivers** is the
operator. Alex's handheld radio is a T-Deck called **RIDGE1**. Alex
also runs a small tracker called **TAG1**. The group's rooms are
**TRAILHEAD** (public) and **TRAILHEAD Private** (private).

[← Back to contents](#contents)

---

## 2. First Setup

### 2.1 Flash the Firmware

Two flashers serve the same firmware. The console's own Firmware
tab (§3.8) flashes the ESP32-S3 boards — T-Deck and SenseCAP
Indicator — over the cable. The **Flash page on the Outpost
website** serves all six boards Outpost runs on: those two as
WebSerial factory images, and the RAK WisBlock 4631, Seeed
T1000-E tracker, SenseCAP Solar Node P1, and Heltec T114 as UF2
files you copy onto the board's bootloader drive (the page asks
for the beta password from your invite). Tanmatsu has no Outpost
build yet. Both flashers work from the file you pick and the
board on the cable, and the flash log says what it found.

1. Open the Console (§3) in Chrome or Edge and connect the board by
   USB.
2. Go to the **Firmware** tab, pick the firmware file for that
   board (for a T-Deck, `outpost-tdeck-0.9.29-factory.bin`), and
   flash. A factory image is written whole, at `0x0`; the console
   reads the file, works out the plan, and states it in the log
   before anything is written.
   *(Alternative: `esptool` users flash an app-only image at
   `0x10000` — never write an app-only image at `0x0`.)*
3. A T-Deck reboots into the Outpost boot sequence (firmware
   0.9.28): pure black, then the amber topo field fades in and
   holds, then fades out while the Outpost mark fades in through
   it. OUTPOST lands in white, MESHNET in amber beneath it, and
   the version last in small grey. The sequence runs exactly
   4.5 seconds; the final frame then holds, signal arcs pulsing,
   until Home loads. It plays once — no loop.

**Getting into download mode.** Flashing needs the board sitting
in its ROM download mode:

- **Most boards get there by themselves:** the flasher wiggles the
  USB-serial control lines (DTR/RTS) to strap BOOT + reset.
- **Force download mode** (the button beside **Flash firmware**)
  runs that entry sequence on its own, with longer holds, and
  proves it worked by reading back the **chip name and MAC** — no
  firmware is written. Use it to check a stubborn board before you
  commit to a flash.
- **The SenseCAP Indicator can't be forced from software.** Its
  USB port rejects the control signals outright, so no strap the
  console sends can land. Put it in download mode by hand: **hold
  the device's button while plugging in the USB cable, and keep
  holding until the flash starts.** The Indicator shows **two**
  serial ports — pick the one named **USB Serial**, *not* the
  RP2040 one (that's its second chip; it can't take this firmware).
  Force download mode still helps here: button-hold the board
  first, then run it — it sync-probes the board and reports
  whether it's really in download mode.
- **Boards with BOOT/RESET buttons:** hold BOOT, tap RESET, then
  FLASH.
- **UF2 boards (RAK WisBlock, T1000-E, Solar P1, T114)** never
  flash over the cable: the board must sit in its UF2 bootloader,
  where it appears as a USB drive, and you copy the board's
  `.uf2` file onto it. The console's **Enter DFU Mode** button
  (§3.8) puts a connected board into that mode over USB — the
  reliable path; a double-tap of the board's reset button is the
  manual alternative. The board reboots into Outpost by itself
  when the copy lands.
- **A failed flash doesn't wedge anything.** The console releases
  the serial port on every outcome, so fix the problem and hit
  FLASH again — no page reload needed. And if a board's screen
  stays dark after a flash, it may simply still be sitting in
  download mode: power-cycle it once and it boots normally.

**Update vs. full erase — read this once:**

- A normal **update flash** keeps everything that matters: your LoRa
  region, your rooms and their keys, and your owner name all survive.
  This is the flash you want, every time.
- The Firmware tab has a **"Full chip erase"** checkbox. Leave it
  **off** (it is off by default). A full erase is a factory reset: it
  wipes the region, rooms, and owner along with the firmware. Only
  use it deliberately, on a radio you intend to set up from scratch —
  and make a backup first (§3.6).

**One check on a fresh or erased node — the modem preset.** A
brand-new or freshly erased US node can come up on the **LongTurbo**
preset instead of the fleet's **LongFast**. The two sit on different
frequencies with different bandwidths (LongTurbo 908.75 MHz /
500 kHz; LongFast 906.875 MHz / 250 kHz), and a LongTurbo node
**cannot hear a LongFast node at any distance** — no error, it just
looks like a dead radio. Before a fresh node joins, read its Modem
Preset line and make sure it says **LongFast**; confirm with a test
message. A node upgraded in place keeps its preset, so this only
applies to fresh or erased nodes. (§9 has the full warning.)

### 2.2 Set the Region (Only If It's Unset)

A radio with **no region set cannot transmit at all** — the screen or
log will say "Region unset" or "LoRa TX disabled." This only happens
on a brand-new or fully-erased radio; updates never clear it.

- **On the deck itself:** open the **SETUP** tab. If the region is
  unset, the region row offers **Set** for your region (for example
  **US**). Tap it; the radio reboots with the region applied. The deck
  only offers this while the region is unset — it is a recovery
  action, not a settings playground.
- **From the console:** **Settings → Advanced settings → Region
  recovery** has a single-purpose **"Restore region: US"** button
  for the same situation.
- **From the phone app:** **SETUP → LoRa** has a **Region**
  selector, staged with the page's other fields and written by
  **APPLY LORA** (the radio reboots to apply it). Region is a
  regulatory setting — pick the region you are actually
  operating in.

### 2.3 Name Your Radio

Every radio has a **long name** and a **short name** (a brief callsign).
Example: long name `RIDGE-TDeck1`, short name `RIDGE1`. The short
name is what people see in lists, and the radio's Bluetooth name
becomes `RIDGE1_` plus the last four characters of its node ID —
handy when several radios are in scan range.

Set the name in any of these places (they all write to the same
radio): the deck's **SETUP** tab, the app's **SETUP → Radio Admin**,
or the console's **Settings** tab.

### 2.4 Then, in Order

1. Install the Android app (§4) and connect to your radio.
2. Fill in your profile (§7.2).
3. In the console's **Settings → Identity and Role**, use **Save profile to radio** and
   wait for the confirmation (§3.4). Your radio now answers for you
   even when your phone is off.
4. Create or join your rooms (§7.4).

**Tanmatsu owners:** there is no Outpost build for the Tanmatsu
yet — the flasher lists it as available soon, and there is
nothing to flash. When a build ships, this section will say how
it installs.

[← Back to contents](#contents)

---

## 3. The Console (Desktop)

The console is one file, `outpost-console.html`. Open it in **Chrome
or Edge** (it needs WebSerial, which those browsers provide) and keep
using that same copy — the console stores its data (rooms, profile,
settings) in the browser, tied to that file's location. When a new
console version arrives, save it **over the old file, in place**, and
your data carries across. The console's version is printed under the
OUTPOST CONSOLE title in the header — check it there, not by
filename.

The console's pages sit on a pure-black background traced with
amber topographic contours — real terrain, extracted from SRTM
elevation data for the hills around 37.23305, −115.81235 in the
Nevada desert. Panels and cards keep their own solid fills, so
text never sits on the contours.

### 3.1 Connect Tab

Plug the radio in by USB, click **Connect**, and pick the serial
port. The console keeps the link alive with a silent heartbeat, so
a session no longer ends just because it sat idle — the radio
closes any client connection that sends nothing for about 15
minutes, and the heartbeat keeps the console ahead of that. This
tab also shows the **radio log** (the firmware's own debug
output — the ground truth when anything misbehaves) and a plain
readout of the radio's configuration, including region and Bluetooth
state.

The Connect tab is one fixed screen in two columns — the page
itself never scrolls. On the left sit the **Connect** controls
with the **Radio Log** beneath them; on the right, **Link
Status**, the **Radio Configuration** readout, and **Session
Events**. The two log panes scroll inside their own blocks;
nothing else on the page moves. (The arrangeable widget
dashboard an earlier console carried here was removed in console
0.9.96 — there is no Dashboard category in Settings anymore.)

### 3.2 Nodes Tab

Every node the radio knows about, as cards: name, device model,
signal (SNR, and RSSI where a live packet supplied it — a node
known only from the radio's database may show no RSSI), last
heard, distance, and battery. Last heard is honest: a node the
radio has never actually heard from reads **unknown**, never a
made-up recent time. Battery never reads over 100%: a
radio on external power reports 101, and the card clamps it to
**100%**.

Once a node has shared a profile, its card also carries
**identity icons** beside its name: what the node is (its **Node
Type**), what it's doing (its **Activity**), and its **Node
Role** — an icon shows **?** until the node has shared that part
of its profile. Clicking any icon opens a **definitions popup**
that first spells out this node's own three choices in words,
then the full legend. In the full profile itself, every field
is labeled with a small emoji — 🪪 handle, 👤 activity,
💬 currently, 🛻 rig, 👥 crew — in the console and the app
alike; the deck (§5) uses the closest symbols its font carries.
The card's footer carries the brand mark —
the Outpost tower for Outpost nodes, the Meshtastic mark for
stock ones — immediately left of the device model name. Role
words follow the same split: Outpost nodes get Outpost role
names (Scout, Sentinel, Drifter, ROVER), while a stock
Meshtastic node keeps its stock label (Client, Router,
Tracker) — and "Client" never appears on an Outpost node's card.

- **Search** filters live by name, node ID, or profile handle.
- **Sort** by last heard, favorites, distance, hops, signal, or name;
  **Basic/Full** switches card density; click the ★ to favorite.
- **Right-click a card** for actions: direct message, request
  position, request OUTPOST profile, **show full profile** (the node's
  complete filed profile in a panel), show on map, favorite,
  copy node number, and **Forget Node** — which removes the node
  from the connected radio's own database, not just from this
  list. Forgetting is not a ban: if the node transmits again,
  the radio learns it again.

Cards stay current while you watch: a NodeInfo broadcast heard
mid-session files straight onto the node's card — name, short
name, hardware, role, and public key update live, so a role
change on a node shows here without reconnecting. Profiles the
console has received are **kept across sessions**: a node whose
profile was filed once keeps its Outpost identity, icons, and
role words on your next visit (Forget Node removes the stored
profile along with the node).

One console specialty: a radio occasionally answers to **two
numbers** — the number its API reports and a different number it
actually uses on air. The console folds those twin records into
one card under the on-air number instead of showing a ghost
double.

### 3.3 Chat Tab (Rooms and DMs Together)

Chat and rooms are one screen. A rail on the left lists every
conversation — **Public Mesh**, each room, and each direct-message
thread — and the panel shows the selected thread. The rail is
built from the **connected radio's own channels**: every enabled
channel lists once, as its room when a saved record matches that
channel, otherwise under the radio's own channel name. A room
whose channel is not on the connected radio does not appear, and
**no rooms list at all before a radio connects** — saved records
are untouched either way, and **Manage Rooms** still shows the
whole book. The app's conversation lists follow the same rule
(§4.4). The composer names
its destination before you send ("Send to TRAILHEAD Private"), so a
message never goes somewhere the screen didn't say.

- **Manage rooms** (the ⚙ in Chat) creates rooms, joins by invite
  code, and shares invites — including a QR code a phone can scan.
- **Polls** live in a panel inside Chat: post a question with 2–4
  options to the current room and watch votes tally live.
- **Reactions:** right-click or long-press a message for the emoji
  picker. Reactions use the standard Meshtastic format, so they also
  work with the official app.
- **Receipts** are honest — see §8.3 before you rely on them.

### 3.4 Profile — in Settings → Identity and Role

The profile editor lives in **Settings → Identity and Role** (§3.7).
It is the editor for the profile stored **on your radio**: your
**Node Type** — Node Type represents who or what this node is used
for — set first, then the details for
that kind of node (for a Person, its Activity), your
handle, and the audience pickers (§7.2) for the profile and for its
medical block. **Definitions links** sit beside the pickers —
Node Type, Activity, and Node Role — each opening the shared
identity definitions (the same popup the node-card icons open).

**Save profile to radio** pushes the profile to the connected radio
and waits for the radio itself to confirm. When you see **"Profile
stored on radio ✓"**, the radio holds it and will answer profile
requests on its own. If the confirmation doesn't arrive, the console
says the save is **unconfirmed** — it never pretends. (Radios running
firmware older than 0.9.0 can't confirm; the profile still lives in
the console and app.) What gets pushed is the *full* profile —
medical included — together with both audience settings; the copy
in the console stays as your editing draft, and it's all a
stock-firmware radio (a T1000-E, say) has to work with, since
those can't store profiles at all.

**Profiles are bound to the radio they're for** (console 0.9.94).
The console keeps one profile copy **per radio**, keyed under both
of the radio's identity numbers: connecting a radio loads *its*
profile into the editor, and a radio the console has never seen
starts from a cleared editor — never from the previous radio's
profile. If the radio's own stored profile disagrees with the
editor's copy, a hard **mismatch flag** appears and **Save to Radio
pauses** until you choose **Use the Radio's Profile** or
**Overwrite the Radio**. This closes a real trap: setting a handle
on the deck itself, then plugging that deck into the console, used
to show the *previous* radio's handle — and a save would have
pushed the wrong profile onto it.

The editor's **Push to mesh** side is how profiles actually move
between radios. Pick the **channel** the actions send on, then:

- **Broadcast profile** announces your whole profile to everyone
  in earshot on that channel; their devices file it onto your
  node card. Medical is never part of a broadcast, and a
  broadcast gets no acknowledgment — you won't see a receipt.
- **Send PROF? request** asks one node — the 8-hex number in the
  target box — for its profile. Whether it answers is that
  node's choice, made by its audience (§7.2): Public answers
  anyone, Friends and Room answer if you qualify, Ask means the
  owner approves you first, Off stays silent. A radio with no
  profile stored on it has nothing to answer with. Replies are
  filed onto that node's card in the Nodes tab.
Radios on firmware **0.9.11** (T-Deck) / **0.9.9** (Indicator)
and later also answer profile requests **themselves**: before
that fix, a standalone Outpost radio silently rejected every
PROF? and only a connected companion client ever answered for
it. The same firmware answers **`OVL1:META?`** with the radio's
full firmware version string — no client or admin key needed.
Firmware identity is visible in the clients today: a radio's
filed profile carries its version, and the app and console show
it on the node's card and profile — an Outpost build as its
Outpost version, with the Meshtastic base version in small
print.

- **Send PROFH beacon** sends only a fingerprint of your
  profile — an 8-character hash, no content. Devices holding
  your profile compare it against the fingerprint they have
  cached: a match means nothing changed; a mismatch tells them
  to fetch the update with a PROF? request. It's the cheap way
  to say "my profile changed" without re-sending the whole
  thing.

### 3.5 Map Tab

Nodes and waypoints on a real map. Layers: **Esri** street map,
**Esri satellite**, **Google** (needs your own Google API key, stored
only in your browser), and an **Offline plot** that needs no network
at all — positions are plotted relative to each other. Tiles you've
viewed are cached; the plot layer always works in the field.

- **Site Planner** — the same RF coverage planner as the app:
  estimate a coverage circle from TX power, frequency, antenna
  height and gains, and environment, and keep it on the map as
  a **coverage layer**. Layers persist across reloads and can
  be shown, hidden, re-opaqued, and deleted. The math is
  identical to the app's, so both clients draw the same circle
  for the same inputs. An estimate is a planning guide, not a
  measurement.
- **Right-click the map** for a context menu: **Set Waypoint
  Here**, **Set as My Fixed Position** (plants the clicked
  point on the connected radio through the same confirmed
  write path as the Fixed Position editor), and **Copy
  Coordinates**. A **Set Fixed Position** toolbar button arms
  the same plant as a one-click pick, and the Fixed Position
  editor's **Pick on Map** button (§3.7) jumps here armed and
  returns you to the editor once the plant lands.
- **Locate** centers the map on the connected radio's own
  position at street zoom; if that radio has reported no
  position, it falls back to your browser's location, and the
  log says which source it used.
- **Place search** — type an address or place name
  (OpenStreetMap lookup) and the map flies to the result and
  marks it, ready to right-click.
- **Geo-Fences** — draw a circle fence on the map (or a radius
  around a waypoint), pick the nodes it watches, and the
  **GEO-FENCES** panel below the map keeps the list, with a
  **CROSSING HISTORY** under it. While the console is connected,
  it watches the watched nodes' reported positions; an entry or
  exit alerts the way the fence is set — privately, to friends
  or favorites, or into a chosen room. A fence only ever sees a
  position at the precision its owner shares (§7.4): if a node's
  shared position is fuzzier than the fence is wide, the fence
  says so for that node instead of guessing. The app keeps its
  own fence set on its map (§4), watched the same way.
- **ALPR Cameras (Flock Off)** — **Load Pack (.oalpr)** reads a
  Flock Off camera datapack (§4.7) from a file on this PC and
  draws its cameras on the map, with a Show/Hide toggle. Display
  only — no alerts, no proximity warnings — and the pack is
  read locally and lasts for this session; nothing is uploaded.

### 3.6 Backup Tab

Exports everything — rooms **including private keys**, your profile,
and settings — as one **encrypted** file (PBKDF2-SHA256 + AES-GCM-256;
your passphrase is never stored). Restore imports it back, and the
console can then **re-provision** a radio in one click, replaying
your rooms onto it — the fast way back after a full erase or onto a
replacement radio. Treat the backup file like keys to a house: the
encryption is only as strong as your passphrase.

### 3.7 Settings Tab — Categories, and the Danger Zone

Settings opens on a **category menu**. Each category is its own page
with a **← Settings** button at the top to go back:

- **Identity and Role** — the identity settings in one home: the
  radio's long and short names and its status message (the line
  other consoles show for this node), your profile summary with
  its **Activity**, the **Node Role** picker, **Friend Requests**,
  and **Friends**. **Definitions links** for Activity and Node
  Role sit in this section too, opening the shared identity
  definitions. Incoming friend requests wait here as a pending
  list, counted by a badge on this category until you accept or
  decline them — accepting also syncs the friend set to the
  radio. This page also holds the **Friend List Sharing** panel:
  your **Share My Friends List** setting (§7.5), and the friend
  lists you've received, with their mutual-friend counts. Profile, Activity, and Node Role live only here;
  Device & behavior keeps a pointer row to this page.
- **The Node Role picker** (in Identity and Role) also offers
  **Homestead**: the CLIENT_BASE wire role plus a **planted
  fixed position**, applied as one action. Picking it captures
  the radio's last reported position, plants it as the fixed
  position, and turns smart position off; the radio you're
  connected to reads back as Homestead, and so does a remote node
  with the same wire role once it has filed an Outpost or
  Basecamp profile — a remote CLIENT_BASE with no such profile
  on file still reads Favorites-Only Relay. If the
  radio has **never reported a position**, there is nothing to
  plant: the picker stays on Homestead, the current role reads
  **"Homestead — waiting for a fixed position"**, and the save
  opens the **Fixed Position** editor (Position & GPS, below)
  so you can plant one and finish.
- **Device & behavior** — behavior and announcement settings.
  **Node Role** is the friendly name for the radio's job in the
  mesh: *Scout* (a handheld node), *Sentinel* (a relay/router),
  *Drifter* (a tracker), *ROVER* (a vehicle-dedicated node). The
  picker itself lives in **Identity and Role**; this page keeps a
  pointer row to it. Plain behavior variants sit alongside the
  roles — a quiet listener, a fixed sensor (Station), Sentinel
  relay flavors, a stealth node that stays off the node list, a
  **Favorites-Only Relay** (relays like a client — and always
  carries traffic for favorite nodes), and a lost-and-found
  beacon. This page
  also holds the rebroadcast rule, how often the radio announces
  itself, the buzzer mode, the heartbeat LED, and button behavior.
- **Channels** — the radio's channel table (rooms). Channel
  pickers everywhere in the console list only the channels
  actually read from this radio in this session — never a
  channel from a stored record the radio doesn't hold. Each
  occupied slot (1–7) has a **Remove**: it disables that channel
  on the radio, re-reads the radio to verify the disable landed,
  and only then drops the room record. Forgetting a room the
  console provisioned disables its channel the same way.
- **Position & GPS** — how often the radio broadcasts its position,
  smart-positioning rules, the GPS fix interval and mode, and the
  **Fixed Position** editor: type a **Latitude** and **Longitude**
  (and an optional altitude) and **Set Fixed Position** plants the
  node at those coordinates; **Remove Fixed Position** returns it
  to live GPS. The fields prefill from the node's current position.
  Pasting a combined **"latitude, longitude"** pair — the format
  the console itself displays — into either field splits it into
  both (the waypoint form's coordinate fields accept the same
  paste). **Pick on Map** (§3.5) is the no-typing path: it opens
  the Map armed, one click plants that point through the same
  confirmed write, and you're returned here with the result.
  This page also holds
  the **GPS sensitivity** defaults — how precisely the radio shares
  its position publicly vs. in private rooms (§7.4).
- **Connectivity** — Bluetooth on/off and its pairing mode and PIN;
  Wi-Fi on/off and the network it joins (SSID, password, NTP server).
  **T-Deck note:** on firmware older than 0.9.2, a T-Deck that
  booted with Bluetooth enabled could trap its screen in
  programming mode (Bluetooth logo, no Outpost UI). Firmware
  0.9.2 fixed that — Bluetooth can be left on. If you ever meet
  the trap on an old build, the recovery is to disable Bluetooth
  from here and reboot, then update the firmware.
- **Power & battery** — power saving, shutdown after a time on
  battery, and the Bluetooth wait after boot.
- **Display & units** — the radio's own screen (timeout, carousel,
  flip, compass, heading style, 12/24-hour clock, chat bubbles) and
  the console's own units (miles/km, °F/°C).
- **LoRa & broadcast** — the modem preset, hop limit, and transmit
  power. (The region readout and its recovery tool live under
  Advanced settings now; §2.2.) **The modem preset
  is a mesh-wide setting: every node must use the same preset or
  they cannot hear each other.** Changing it asks you to confirm,
  because a radio on a different preset goes deaf to the fleet until
  the fleet matches — always change every radio, one at a time.
- **Sensors & IoT** — the radio's add-on measurement modules.
  *Telemetry:* how often it reports device, environment,
  air-quality, power and health metrics, and which of them are on
  (the firmware finds environment sensors by itself — there is no
  sensor-type to pick). Device telemetry is **on by default**:
  firmware 0.9.28 turned it on across the fleet with a one-time
  migration (30-minute interval), and a deliberate off stays off.
  Environment measurement follows the same rule since firmware
  0.9.31: if an environment sensor (temperature, humidity and
  kin) is plugged into the radio, the firmware notices it at
  boot and turns environment reporting on by itself, once — a
  deliberate off stays off there too.
  The headline controls — **Automatic Telemetry** and the
  **Device Update Interval** — also lead the Telemetry box in
  the app's **SETUP → Sensors** and sit on the deck's own
  Telemetry screen. *Detection sensor:* one watched GPIO pin —
  a door switch, a motion sensor — that posts “<name> detected” to
  the mesh, with its trigger style and broadcast intervals.
  *Paxcounter:* counts nearby Wi-Fi/Bluetooth devices, with
  signal-strength thresholds.
- **Alerts & outputs** — *External notification:* which pin
  lights, buzzes or vibrates when a message or the bell character
  arrives, for how long, and whether it keeps nagging. *Canned
  messages:* the module switch, its input source (rotary encoder,
  up/down buttons, keyboard) and the pins and events the encoder
  uses. The canned texts themselves live in a separate store on
  the device.
- **Messages & storage** — *Store & forward:* hold messages for
  nodes that are out of range and hand them over when they
  return. Server mode, heartbeat, how many records to keep, and
  how much history a returning node is given.
- **Gateway & MQTT** — the MQTT bridge: broker address,
  credentials, root topic, encryption and TLS, proxying through
  the connected client, and public map reporting (interval and
  position precision). Two LoRa-side switches live here as well:
  ignore packets that arrived via MQTT, and mark this node's
  packets OK to gateway to MQTT. **Heed the caution in the
  category: the broker password sits in the radio's config,
  where anyone with admin access to the radio can read it back —
  the console never displays it.**
- **Neighbors & mesh** — *Neighbor info:* the radio periodically
  reports which nodes it hears directly, so the fleet can see who
  links to whom and plan coverage. Update interval, and whether
  the reports also go out over LoRa.
- **Node actions & backup** — reboot, and shortcuts to the Backup
  and Firmware tabs.
- **About** — what the console knows about this radio and this
  console itself.

Two disciplines apply to every category. A category's controls stay
**locked until the console has read that part of the radio's config
in this session**, so you never edit blind. And every save is a
**read-modify-write**: the console re-reads the radio's current
settings, changes only what you touched, and writes the whole
section back — settings made from another client are never wiped by
a console save. Most writes reboot the radio to apply (~15 s);
reconnect and the category re-reads the radio to confirm.

The module categories (Sensors & IoT, Alerts & outputs, Messages &
storage, Gateway & MQTT, Neighbors & mesh) follow the same two
disciplines.

**Advanced settings** sits at the very bottom of the category menu
and opens a submenu of nine groups — the deeply technical settings,
kept out of the everyday pages on purpose:

- **LoRa deep RF** — custom bandwidth, spread factor and coding
  rate (live only while *Use a modem preset* is off), channel
  number, frequency offset and frequency override, the TX enable
  switch, duty-cycle override, RX boosted gain, PA fan and
  front-end LNA settings, and the ignore list (up to three nodes
  whose packets this radio will never process).
- **Region recovery** — the region readout and the
  **"Restore region: US"** button (§2.2), moved here from LoRa &
  broadcast. It is a repair tool for a wiped radio, not a setting.
  (To change a radio's region deliberately, use the app's LoRa
  page — §2.2.)
- **Security & keys** — whether a public key, private key and up
  to three admin keys are stored on the radio, and space to
  replace or remove admin keys. Key material is never displayed —
  the page shows stored / not stored only, exactly like the MQTT
  password. Also here: managed mode (shown read-only; a managed
  radio refuses local admin writes), the serial console switch,
  the debug-log switch, and the legacy admin channel.
- **Network infrastructure** — Ethernet, static IPv4 (address,
  gateway, subnet, DNS) for static address mode, the remote
  syslog server, the UDP broadcast protocol, and IPv6.
- **Device hardware & role override** — the button and buzzer
  GPIO pins and the POSIX timezone string, plus the **raw role
  override**: the full stock role list by name and number,
  writing the same role as the friendly Node Role picker. The
  deprecated ROUTER_CLIENT role is excluded; the TAK roles are
  labeled as belonging to the ATAK ecosystem.
- **Position hardware & flags** — the GPS RX / TX / enable pin
  overrides, and the position-packet flags: which extras (altitude,
  DOP, satellites in view, heading, speed, and more) ride in every
  position packet this node sends.
- **Power deep sleep** — super-deep-sleep and light-sleep timing,
  minimum awake time, the battery-sense I2C address, the ADC
  multiplier override, and the power-monitor logging bitmask.
- **Display hardware fit** — the OLED panel type, display mode,
  and compass orientation: the fit between the firmware and the
  physical screen.
- **Modules — wired integrations** — the module sections the basic
  categories don't cover: Serial (port pins, baud, mode), Audio
  (Codec2 voice and its I2S pins), Remote hardware (which GPIO
  pins other nodes may read and drive), Traffic management
  (de-duplication, rate limiting, unknown-sender drops), TAK
  (ATAK team color and member role), Ambient lighting (the LED
  output), and Range test (the coverage-test beacon).

The **Danger Zone** is its own category, guarded on purpose — both
actions are two-step: the first click **arms**, the second click
within 5 seconds **fires**:

- **Delete node database** — the radio forgets every node it has
  learned. Owner, rooms, and configuration are kept.
- **Factory reset device** — wipes everything on the radio. This is
  the nuclear option; backup first (§3.6).

### 3.8 Firmware Tab and Test Bench

The Firmware tab flashes `.bin` files over USB with a progress bar
and log (see §2.1 — leave full erase off). Beside **Flash firmware**
sits **Force download mode**: it runs the download-mode entry
sequence on its own and reports the chip name and MAC as proof the
board is ready, without writing anything — §2.1 has the per-board
detail, including the boards software can't force. The same tab's
**Enter DFU Mode** button serves the UF2 boards (RAK WisBlock,
T1000-E, Solar P1, Heltec T114): with one connected by USB, it
asks first, then orders the radio into its UF2 bootloader so its
drive appears for the `.uf2` copy (§2.1). ESP32 boards don't use
it — they flash over the cable, as above. The Test Bench tab is the
workbench's test gear: a live decoded packet log and tools for
sending test traffic — mostly useful when diagnosing with the radio
log beside it.

The Test Bench also carries **Fleet Setup**, for setting up a
whole fleet from one radio. Configure one radio the way the
event needs it, then **Save as Fleet Template**: the console
reads that radio's full setup — settings, module settings,
and all eight channels — into a named template. A template
never carries a radio's identity: no node number, no keys, no
owner names, no fixed position. Arm **Stamp Mode**, plug in
the next radio, and confirm: the console writes the template,
then re-reads the radio and verifies it before the stamp
counts. Each stamped radio keeps its own identity and gets
the next sequential guest name (RIDGE-01, RIDGE-02, …), and a
stamp-time option lists your radio as an admin on every
stamped unit — your public key is recorded in the template
when you save it, so the fleet can be administered over the
mesh later. Templates export and import as files; treat an
export like a set of keys, because it carries the rooms'
keys — a passphrase-encrypted export is offered, with the
same protection as Backup (§3.6).

[← Back to contents](#contents)

---

## 4. The Android App

On launch you get the Outpost splash — a 3.5-second sequence in
the deck boot's style (§2.1): black, the amber topo field fading
in, holding, and fading out through the Outpost mark (the amber
tower over mountains) while signal arcs pulse from its tip,
OUTPOST in white, MESHNET in amber, and the app version last.
It's deliberate, not a hang; a tap skips it, and it plays once
per cold start. The app's version is stamped under the OUTPOST
logo ("APP v0.9.68"); when anyone asks "which build is
that?", that's the number.

Seven tabs run along the bottom: **HOME · NODES · CHAT · SOS ·
APPS · PROFILE · SETUP**. SOS sits in the center, red, on purpose.
Each tab icon sits on a black squircle with a thin amber outline,
and the selected tab's squircle fills amber. The **APPS** tab
(app 0.9.45) is a hub — Tools, Advanced Tools, Expansion Apps,
and an App and Widget Settings section. It replaced the old
ROOMS tab: room management moved into **SETUP → Rooms**, and
rooms themselves are used from the chat list (§4.4).
The map is not a tab — it opens as an overlay from Home. On the
map, pinch (or double-tap) to zoom and drag to pan; tapping a
node's coordinates on its card opens the map centered on that
node. The map carries two working layers of its own:
**Geo-Fences** — circles you draw and watch for crossings,
managed in the map's **GEO-FENCES** section and watched the
same way as the console's (§3.5) — and the **Flock Off**
camera layer (§4.7). Fence names ride on a plate in the fence's
own color, like the node labels, so they read over the imagery.
In the app, drawing and editing fences and their crossing
alerts are part of **Outpost Pro** (§4.8); the fences draw on
the map either way, and a phone without Pro still tracks
crossings in its history — it just doesn't alert.

Each fence in the app is either **Solo** — it lives only on
your phone and its crossings alert only there — or **shared
with one or more rooms**: saving sends the fence's definition
to those rooms, members' phones file and watch their own copy,
and crossings post into the tied rooms. The fence's card names
its tie — Solo, or the rooms it is shared with — and a fence
someone shared with you shows its owner; only the owner edits
it, and if the owner deletes it, your copy goes too.

The app's pages are pure black, traced with amber topographic
contours, and settings and profile sections are boxed into
**cards** that copy the node card's two-tone build — a darker
header band over a panel-colored body — so each group of
controls reads as its own block. Text never sits directly on
the contours: the Nodes page header cluster, the Rooms index
headings, and the Map page header sit on card surfaces too.

### 4.1 Connect First: SETUP → Connections

Connection lives in **SETUP → Connections** (not on the Nodes tab).

- **Transport:** choose **Bluetooth** or **Wi-Fi/TCP**.
  - *Bluetooth:* scan, then tap your radio in the list. Radios show
    their friendly names (e.g. `RIDGE1`), not raw Bluetooth names.
  - *Wi-Fi/TCP:* for a radio with Wi-Fi enabled on your network, enter
    its **host/IP** and **port** (default **4403**), optionally turn
    on **auto-reconnect**, and connect. Wi-Fi transport is **new in
    0.9.6** — it speaks the identical protocol as Bluetooth but is
    still awaiting its first full bench confirmation, so if it
    misbehaves, Bluetooth is the known-good path.
- **Recent Connections:** the last 5 radios you've connected to,
  newest first. Tap one to reconnect — no rescan needed.
- **Bluetooth, honestly:** a Bluetooth link only counts as
  **connected** once pairing (bonding) has settled and the radio's
  services are up. If bonding fails, the app disconnects and says
  why — it never leaves you staring at a "connected" link that
  carries nothing. When a link drops, the cause is named in the
  Radio Log (§4.7).
- **Auto Reconnect** exists for both transports — a checkbox in
  each pane. Bluetooth's retries are bounded: a few attempts with
  growing pauses, then it stops and waits for you.
- **DISCONNECT:** whenever a link is up, a red **DISCONNECT**
  button sits at the top of SETUP → Connections (and in the
  Bluetooth pane). It tears the link down the moment you tap it. That button
  is how you drop a radio — you never need to force-close the app
  to let one go.

The masthead carries the brand on the left. On the right, in one
column, sit the connection dot and your radio's short name over
its **complete device model name** — the model is never
truncated — with the battery cluster (percentage and voltage,
and a Bluetooth glyph only while a Bluetooth link is actually
live) above them.

### 4.2 Home — The Dashboard

Home is a panel of **clickable stat tiles**. Each tile answers one
question and takes you to the place that acts on it:

- **Our node** — your radio's name and ID → Profile.
- **Signal** — the live link signal → SETUP.
- **Signal — RF Monitor** — when the **RF Monitor** expansion is
  installed (§4.7), a **WIDGETS** tile joins Home: live RF figures
  fed by the radio itself. Tapping it opens the app.
- **Our GPS** — the position your radio is broadcasting → Map.
- **Last node discovered** and **Last heard** → Nodes.
- **Last message** — sender and a snippet → that chat thread.
- **Radio** — battery % and voltage.
- **Nodes / Friends / Favorites counts** → the Nodes list, already
  filtered to match.

A compact actions row carries **Check-in** and **Map**, and a
**tools grid** (also mirrored in SETUP) opens the Radio Log,
Traceroute, Field Guide, Almanac, Trip Log, and Backup & Data
(§4.7).

Home is a **dashboard you arrange** (app 0.9.45): **SETUP →
Dashboard** gives every Home block, status tile and expansion
widget a Show toggle and an order number; Home renders what's
enabled, in that order. SOS alert strips always render first —
safety surfaces aren't dashboard items.

A **Minimap** block joins the dashboard in app 0.9.71: a live,
fixed-height slice of the Mesh Map on Home itself — the same map
layer you picked for the full map, centered on your own position
with the mesh's node pins around it. It carries no pan or zoom
controls of its own; tap it and the full Mesh Map opens. The
Minimap is a dashboard block like any other — it has its own row
in **SETUP → Dashboard** with a Show toggle and an order number
(default 15, directly under the Current Room card) — and it
ships **off**, so an existing Home layout never moves until you
turn it on. Until a first position is known it holds the last
center the map used rather than an empty ocean. The Minimap is
part of **Outpost Pro** (§4.8): without Pro, the block shows a
PRO panel in its place — the door, never a hole — and the full
Mesh Map stays free either way.

The **Signal Meter** widget is graphical (app 0.9.71): instead of
restating two numbers as text, its Home card mirrors the app's
own screen — the big live SNR readout with its GOOD / FAIR / BAD
/ NONE quality word, the SNR and RSSI bar meters (the SNR bar
holds a red tick at the session peak), and the rolling SNR
history chart, filled, on the same −25…+15 scale the app draws.
The card is fed by the same host RF feed as the app itself, from
the same retained packet history, so the widget and the app can
never show different values. Tap the card to open the full app,
where the RSSI chart and the per-node table live. Other widgets
keep the compact text tile.

### 4.3 Nodes Tab

The mesh as your radio knows it: search, sort orders, and a card
for every node. Each card leads with the node's **short-name badge
and long name**, stock-style. The badge's **color is a gauge you
pick**: **SETUP → Display and Units → "Node card badge
  color shows"** —
**SNR**, **DIST** (distance), **BATT** (battery), **HEARD** (last
heard), **HOPS**, or **OFF** — painted on a violet-to-red spectrum,
low to high. The reading itself is always printed on the card; the
color is a quick hint, never the only carrier. Under the header,
the card's facts sit in spaced groups, each with its own small
icon: signal, hops, position and distance, battery, last heard,
hardware — and an **identity icon strip**: for an Outpost node,
icons for its **Node Type**, its **Activity**, and its **Node
Role** (a **?** until that part of its profile has been shared);
a stock Meshtastic node shows only the brand mark, which also
sits in the card's footer immediately left of the model name.
Tap any icon for a definitions popup that spells out this
node's own choices in words first, then the full legend. Role
labels follow the same rule as the console: Outpost role names
for Outpost nodes, stock labels (Client, Router, Tracker) for
stock nodes. Long names wrap to two lines on the card before
they ellipsize, and battery never reads over 100% — a radio on
external power reports 101 and the card clamps it to 100%. Last
heard is honest the same way: a node with no heard time on file
reads **unknown**, never "0s ago". Within the last
  day it reads as a relative time ("51m ago"); past a day
  it reads as the date ("Nov 17"). The
★ is gray until you favorite
the node, then it fills **gold**. The radio you're connected to is
highlighted.

Friends and profile facts on a card are the **connected radio's**
view. A relationship belongs to a pair of nodes, and the app
renders it from the side of the radio you're holding: a friend
request sent from this radio reads **sent** here and **received**
— with the accept button — on the other radio. Connect to a
different radio and the same facts re-render from its side.

**Long-press any node** to open
its **full profile page**: the public profile, plus actions —
favorite, **friend request**, direct message, request position /
telemetry / OUTPOST profile, **traceroute** (the route drawn as node names),
share a room with them, hide node (this phone only), **forget
node** (removes it from the connected radio's own database,
like the console's Forget Node, §3.2), copy node ID.
The profile page carries a small **minimap** of the node's
position — tap the minimap itself to open the full map on that
node.

### 4.4 Chat — One List for Rooms and DMs

**Chat opens on the conversation list** (app 0.9.45): every
room, every direct-message thread, and a **System Messages**
entry in one list. The list **sorts** by name, by last message
(newest or oldest first), or by average traffic over the last
12 or 24 hours, and **filters** to public rooms, private rooms,
DMs, or system messages — plus a **Room Category** filter
whenever rooms are in view. Tap a row to open the thread; the
list is where you land when you come back, and notification and
node-page deep links still drop you straight into the thread.
The **CHAT** tab itself carries a red badge with the unread
count; opening Chat clears it.

The list's **search field and its Show / Sort by / Room Category
controls live behind the magnifier icon** in the header (app
0.9.46): tap it and the panel drops down under the header; tap
again to tuck it away. The icon carries an **amber badge dot**
whenever a non-default filter or sort — or any search text — is
active, so a filtered list never looks like an empty mesh.
Search matches conversation names as you type. A room invite
sitting in a DM thread previews as **"Room invite: TRAILHEAD"**
— never as the raw invite code.

Joining is always your tap, and it joins the radio you are
connected to: a room counts as joined on a radio only when that
radio actually carries the channel. Your phone remembers your
rooms across radios, but a room the connected radio does not
carry shows as **not on this radio** — tapping it (or **Join
This Radio** on its invite) writes the channel onto that radio,
and the app reads the radio's channel table back and reports
the room as joined only once the radio confirms it is carrying
the channel. Nothing ever joins a radio on its own.

Inside a thread, the composer names where the message will go.
**Polls live inside Chat**: open the polls panel from the **⋮**
menu to vote, or post a new poll to the room you're in. Room
management (create, join, invite, settings) lives in **SETUP →
Rooms** (§4.6) and in dialogs inside Chat; you are never bounced
to a separate manager screen. Long-press a message to react.

What you see on messages:

- **Received messages** show their arrival time plus a compact
  line underneath: signal (SNR/RSSI) and how many hops the message
  traveled. **Your own sends** show their time and delivery state —
  and Outpost's receipts only claim what they can prove (§8.3).
- **Polls can carry an expiry** when you create them: never, or 15
  minutes to 24 hours. In the thread a poll is one compact line —
  *🗳 Poll: … — tap to open* — and the polls panel, opened from
  the ⋮ menu, shows every live poll in the room. When a poll expires, voting
  locks and the creator's app posts the result into the thread as
  an ordinary message ("Poll closed: …"). That message is the only
  thing that survives; the poll itself is gone.
- **Room tools lead by Room Category.** A room view carries a **ROOM
  TOOLS** block whose lead action is set by the room's Room
  Category —
  **BASECAMP → Post Bulletin**, **TRAIL → Site Waypoint**,
  **CONVOY → Open Map** — wide and amber, with the other tools
  (bulletin, waypoint, check-in, map, poll) always right below it.
  The Room Category orders the tools; it never locks one away. Bulletins
  can be posted in **any** room — Basecamp just leads with its
  composer. The **Room Category** picker in the room dialogs
  lists bare category names; the **definitions link** under it
  explains what each one means (§7.4).
- **Per-room GPS privacy.** Each room's settings (and the room
  manager) carry a **Position sharing (GPS)** picker: *Use
  default*, or any rung of the ladder in §7.4. The defaults
  themselves live in **SETUP → Radio Admin** (§4.6); a per-room
  pick overrides them for that room. The app mirrors the console
  exactly — same ladder, same labels.

Every row carries its **last-message preview** (time · sender ·
text), so the list is the fastest way to see what you missed.
Like the console (§3.3), the list is **radio-truth**: it is
built from the connected radio's channels — a saved room lists
only when the radio actually carries its channel, an unmatched
enabled channel lists under the radio's own name, and nothing
lists before a radio connects. Saved room records are never
deleted by this; the room manager (**SETUP → Rooms**) still
shows the whole book.

### 4.5 Profile Tab

Your profile editor (§7.2): your node's Node Type, the fields
for that kind, and the audience pickers. Saving stores the profile
on the connected radio too — watch for **"Profile stored on
radio ✓"**; if the radio can't confirm, the app says so plainly.

Profile copies are kept **per radio** (app 0.9.40, console
0.9.94): connect to a different radio and the editor shows *that*
radio's profile, bound from the radio's own stored copy; with no
radio connected the form is empty and labeled as such. One
radio's handle can no longer leak onto another.

**Hardware model is read-only here** — it describes your hardware
and comes from the radio, not from the editor.

### 4.6 SETUP

SETUP opens with the Connect block — the full block while
you're disconnected, a connection summary once connected —
then the **Main Settings** list: one combined list for the
app and the connected radio, every entry opening its own
submenu page. **Outpost Pro** leads the list. The radio's
own categories in it mirror the console's Settings tab
(§3.7) — same categories, same order:

- **Outpost Pro** — the unlock page (§4.8): your Pro status,
  what Pro adds, and the key entry. The key is bought once at
  offgridtactix.com and pasted in here.
- **Connections** — §4.1: the whole Connect block (connection
  status, Disconnect, Bluetooth/Wi-Fi, Scan for Radios, Auto
  Reconnect, Recent Connections).
- **Identity and Role** — a read-only summary of your
  **Profile** with the door to the Profile tab, plus
  **Friend Requests** and **Friends** (§7.5). Your handle,
  the radio's names and Status Message, Node Type,
  **Activity**, and the **Node Role** picker are all edited
  on the Profile page (§4.5) — one home, so they can't
  disagree between pages.
- **Notifications** — a matrix: new nodes, public-room
  messages, private-room messages, and DMs, each on/off —
  plus a per-room switch list so one busy private room can
  notify (or not) on its own. Private-room switches default
  off. SOS always notifies. Below the matrix, a **Sounds**
  section: six kinds of notification — **Direct Messages**,
  **Room Messages**, **System Messages** (friend requests and
  notices), **New Node Found**, **Geo-fence Alert**, and
  **Flock Alert** — each with its own tone, so you can tell
  what arrived by ear. The tones are free; changing one is
  part of **Outpost Pro** (§4.8): pick another bundled tone,
  the phone's default, silent, or any sound on the phone —
  and a single room can carry its own sound, set on the
  room's own page or in SETUP → Rooms. Tapping a tone in the
  picker plays it, so you hear your choice before you keep it. (Android keeps each sound on its own
  notification channel; the app creates and retires them for
  you, and the old duplicate "Messages" channels are gone.)
- **Tools** — the same tools grid as Home (§4.7). Expansion
  Apps are not in Tools; they have their own entry, next.
- **Expansion Apps** — the store for add-on apps (§4.7).
- **Rooms** — the room manager: create, join by invite, share
  invites, and per-room settings. Rooms moved here when the APPS
  tab took the bottom bar (app 0.9.45); rooms are *used* from
  the chat list (§4.4).
- **Dashboard** — Home's arrangement: a Show toggle and an
  order number for every block, tile and widget (§4.2). The
  toggles save the moment you flip them; **APPLY DASHBOARD**
  saves the order numbers.
- **Display and Units** — night mode (red-on-black, easy on
  night vision), the **Theme** picker — Default (the
  standard look), Day (light grey with amber topo, forest-green
  headers, black text, white banner titles, forest-green text and icons on the cards — and text that sits on a dark band, like a node's name or the tab labels, is white), Night (true-black
  red night-vision), Forest Camo (the Day palette over a
  woodland camouflage ground — the panels stay light and
  opaque, so text stays easy to read, and the top banner
  is a forest-green band with white text), or Slate (greyscale
  throughout — dark grey headers, light grey panels,
  near-black text) — themes are part of Outpost Pro;
  Default and night mode are free. Switching themes or night mode repaints the app in place — your radio stays connected. Units: miles · °F
  or km · °C — in Day and Forest Camo the selected side of
  these switch buttons is a lighter forest green with
  white text. **Map node labels**: nodes on the map are labeled
  with their **short name** by default — switch to **long name**
  here if you prefer (a node with no short name set always shows
  its long name). The
  **Nodes** settings live here too: how long before unheard
  nodes are forgotten (24 hours / 7 days / 30 days) with
  **Forget stale nodes**, the **Node card badge color**
  picker (§4.3), and **Hidden Nodes (this phone only)** —
  the nodes you've hidden, to unhide.
- **About** — app version and build info.

The rest of Main Settings is **Radio Admin** — the connected
radio's own settings, in category pages like the console's:
Device and Behavior, Channels, Position and GPS, LoRa and
Broadcast, Sensors and IoT, Alerts and Outputs, Messages and
Storage, Gateway and MQTT, Neighbors and Mesh, Node Actions
and Backup, Danger Zone, and Advanced Settings — interleaved
in the one list with the app entries above.

**Radio Admin reads the radio you're connected to** — nothing
here is the phone's guess. The **Position Reports** interval,
the **Channels** table, and the GPS controls are all
prefilled from the radio's own read-back, and
they stay **disabled until the radio has been read** — a
control never sits blank where the radio holds a value. The
Status Message editor works on every radio: one that has
never had a status message set opens **empty and ready** —
type the line and apply, and the first save creates it. (The
**Owner** fields — **LONG NAME** / **SHORT NAME** — and the
**Status Message** editor itself live on the Profile page,
§4.5, prefilled the same way.) The
**Channels** table is the radio's, not the phone's room list:
index, name, role, key, and each channel's GPS precision.
Radio Admin also holds:

- **Node Role** — the picker lives on the **Profile page**
  (§4.5); Identity and Role and Device and Behavior both point
  to it. What it sets is the radio's job: Scout, Sentinel, Drifter,
  ROVER, or **Homestead**. Homestead applies as one action:
  the radio's last reported coordinates are planted as its
  fixed position, then the CLIENT_BASE role and
  smart-position-off land in a single settings transaction —
  the radio reboots once and reads back **Homestead**. If the
  radio has no position on file, the app routes you to the
  Fixed Position editor to plant one first. A bare CLIENT_BASE
  without the planted position keeps reading **Favorites-Only
  Relay**. ROVER is the vehicle-dedicated type: the client role
  with a vehicle position profile, for a radio that lives in a
  vehicle — mounted and vehicle-powered. The section says it
  plainly: *A handheld riding in a vehicle is still a Scout; a
  radio that lives in the vehicle is a ROVER (or a Sentinel if
  it relays). Either way, mark it as a vehicle under Node Type
  in your profile.*
- **Position & GPS — Privacy** — the **Public default** and
  **Private default** pickers for position precision, on the same
  ladder as the console (§7.4). One honest mechanic: your periodic
  position broadcast rides **one** channel — the first with
  sharing on — at that channel's precision, while per-channel
  precision governs position *replies* on every channel. Per-room
  overrides live in each room's settings (§4.4).
- **Fixed Position** — plant this node at exact coordinates:
  type the **Latitude** and **Longitude** (altitude optional)
  and tap **SET FIXED POSITION**, and the node reports that
  spot as its position until you clear it. **REMOVE FIXED
  POSITION** returns the node to live GPS. The fields prefill
  from the node's current reported position, so planting a
  stationary rig usually means accepting — or slightly
  editing — what is already there.
- **Node Actions** (reboot) and a **Danger Zone** with the same
  two guarded actions as the console (delete node database,
  factory reset — each behind a confirm).

### 4.7 Tools

- **Radio Log** — a live list of the packets and events the app
  sees: what arrived, from whom, on which port. First stop when
  something's odd.
- **Traceroute** — pick a node and ask the mesh how packets reach
  it; the route comes back as node names.
- **Field Guide** and **Almanac** — offline reference (knots, water,
  first aid, stars) and sun/moon times computed on the phone. No
  network needed.
- **Trip Log** — your recorded track, check-ins, waypoints, and SOS
  events, exportable.
- **Backup & Data** — exports your profile, rooms, and friends as a
  JSON file you can keep or move. (The console's backup, §3.6, is
  the encrypted full-system one; this is the quick shareable
  export.)
- **Expansions** — the store for add-on apps, at **SETUP →
  Expansion Apps**, its own entry in Main Settings. It lists the catalog
  from the Outpost website; **GET** downloads a package and checks
  its size and fingerprint (SHA-256) against the catalog **before**
  installing anything. Updates are badge-only — an **UPDATE
  AVAILABLE** marker, never an automatic install. Apps run in the
  same sandbox as on the deck (§5.1): no keys, no settings writes,
  no network from inside an app, and an app that misbehaves three
  times is switched off automatically. On the phone, apps open as
  native screens. The launch set is **RF Monitor**, **Airtime**,
  **Mesh Surveyor**, **Signal Meter**, **Breakout**, and **Flock
  Off** — and RF Monitor also puts its live widget on Home
  (§4.2).

  **Flock Off** (Android only) watches for fixed license-plate
  reader (ALPR) cameras. Download a camera **datapack** — one
  state, or the national pack — and Flock Off draws the cameras
  as a layer on the app map; turn its alerts on and it warns you
  while you are still a few hundred meters out. The dataset is
  fully offline, and your location and alert history never leave
  the phone — no uploads, no tracking, no mesh traffic. The
  console can draw the same packs on its map, display only
  (§3.5). The camera map and the state packs are free; the
  proximity **alerts** and the **national pack** are part of
  **Outpost Pro** (§4.8).

### 4.8 Outpost Pro

Outpost is free — messaging, rooms, profiles, both map layers,
the Flock Off camera map and state packs, and every shipped
expansion app. **Pro** is the power tier on top of it: a
**one-time $27 unlock**, bought at offgridtactix.com. No
subscription, no account, no expiry. Hardware kits include a
key in the box.

You receive a **key** by email — a long string of letters and
numbers. Paste it into **SETUP → Outpost Pro** and tap
**UNLOCK PRO**. The app checks the key's signature **on the
phone, offline** — nothing is sent anywhere, and Pro works
exactly the same with no network at all. The unlock plays the
boot animation once, with a **PRO** line under the wordmark;
from then on the app's title bar wears a **PRO** chip beside
the OUTPOST wordmark, and every boot animation carries the
PRO line while Pro stays unlocked. The key is not tied
to you or to a phone: it survives app updates, and after a
reinstall (or on a new phone) you paste the same key again.
Keep the email.

Pro unlocks:

- **Geo-fence alerts** — creating and editing fences, the
  enter/leave alerts, and the mesh announcements. (Fences
  still draw on the map without Pro.)
- **Flock Off proximity alerts**, plus the **national camera
  datapack**.
- **Notification sounds** — change any category's tone,
  give a single room its own sound, use a custom sound from
  the phone (§4.6). The default tones stay free.
- **The Home Minimap** block (§4.2).
- **Themes** — the Day, Night, Forest Camo and Slate
  palettes (§4.6); and
  **Axon Signal Watch detection**, when its host support
  lands — it arrives already yours.
- **Future paid expansion apps** — priced individually in
  the catalog as they publish; Pro is the capability unlock,
  and every app shipped today stays free.

Locked features never disappear from the app: they show a
**PRO** tag and a door to **SETUP → Outpost Pro**, so you can
always see what Pro adds. Removing the key from a phone (on
the same page) locks the features again; the key stays yours.

[← Back to contents](#contents)

---

## 5. The T-Deck's Own Screens

With the current firmware (0.9.28) the deck is fully Outpost: seven tabs along the
bottom — **HOME, NODES, CHAT, SOS** (red, center), **APPS,
PROFILE, SETUP** — and no door back to the stock Meshtastic screens.
That holds when the screen sleeps, too: wake the deck and Outpost is
what comes back, never the stock screens. The deep settings
deliberately live in the console; the deck carries what you need in
the field.

- **HOME** — status at a glance (radio, region, battery, GPS), your
  current room, quick tiles, and a row of three **widgets** —
  Home is a dashboard, and **SETUP → Dashboard** picks which
  blocks show and in what order. An
  **unread notice** names the conversation and its count when texts
  arrive unseen, and the CHAT tab carries the same count as a badge;
  opening the conversation clears both:
  **Signal** (live SNR with a small trace of recent signal),
  **Mesh status** (nodes known, packets sent and received), and
  **Sun & position** (sunrise/sunset and where you are). Tapping
  Signal opens the RF Monitor expansion app when it's installed
  (§5.1), and a built-in signal view when it isn't.
- **NODES** — every node the deck knows. A node whose profile the
  deck has heard shows its **identity line** on its row — Handle
  first, then Type · Activity · Role · Party Size — and its detail
  page carries the **full profile box**, rendered the way the
  console renders it (firmware 0.9.28; the deck keeps the last 24
  profiles it heard). Your own row shows your stored profile.
  Open a node for **Request position**, which asks that node to
  report where it is. Battery never reads over 100% anywhere on
  the deck: a radio on external power reports 101, and the deck
  clamps it to **100%**.
- **CHAT** — opens on the unified conversation list — rooms and
  DM threads together, like the app (§4.4). Open a conversation
  to read and send on the **physical keyboard**; keep messages
  short — the composer caps at 120 characters. Received
  messages show when they arrived and how they got to you (signal
  strength and hops); your own show their time and that they were
  sent. The same message never appears twice — relay copies are
  recognized and folded away. Polls for the current room are one
  tap away. The header names the room's **Room Category**, and a lead
  action row under it is ordered by that Room Category — **CONVOY**
  leads with **Check-in**, **TRAIL** with **Footprints**, **BASECAMP**
  with **Bulletin** — filled with the accent color; the other
  actions (Check-in, Polls, Footprints, Sky, Bulletin) are always
  there beside it, nothing hidden. In a BASECAMP room,
  **Bulletin** arms the composer and posts the bulletin on the
  room's channel like any other message — the deck can send
  bulletins, not just receive them.
- **MAP** — nodes plotted over a real **basemap** when the SD
  card carries map tiles (firmware 0.9.19+, field-proven on
  0.9.21). Three rules make it work: the card must be **FAT32**
  — an exFAT card never mounts on the deck, and for cards over
  32 GB (which Windows will only format exFAT) use a tool like
  Rufus and its "Large FAT32" option; the tiles live at the card
  root under `maps/opentopomap/<z>/<x>/<y>.png`; and the pack
  must cover where you're standing — a starter pack (your home
  area) and a five-county pack (the surrounding counties) exist,
  zooms 11–14. Outside a pack's coverage you get the plain plot
  on the dark field, which is correct behavior, not a fault; if
  the deck has no position of its own, the map centers on the
  group instead. §9 walks the blank-map checks in order.
- **SOS** — arm or cancel an SOS (§8). The screen also shows your
  stored medical note the way responders will receive it.
- **APPS** — the hub that replaced the old ROOMS tab (firmware
  0.9.23): **Tools**, **Advanced Tools**, and **Expansion Apps**
  (§5.1). Rooms are used from the unified CHAT list; room
  management — create, join, share, settings — lives in
  **SETUP → Rooms**. The deck's pickers match the clients': all
  twelve Room Categories (including FLEET) and the
  Explorer/Traveler activity, and a room whose category was
  never set reads GENERAL (§7.4).
- **PROFILE** — read-only: what this radio has stored and serves —
  its Node Type (with sub-type and permanence where the kind has
  them), its Activity for a Person, your audiences, any
  hosted profiles (§7.3), and pending profile requests. Edit the
  profile from the app or console.
- **SETUP** — writes straight to the radio, with the controls
  grouped under the same category names the console uses:
  Identity and Role (owner name), Device & behavior (the **region row** —
  §2.2; Set appears only while the region is unset), Connectivity
  (Bluetooth on/off — tapping it shows a **"restarting to
  apply"** notice, because Bluetooth is applied at boot: the
  deck deliberately reboots a moment later; it has not
  crashed; the deck's own screen carries the on/off toggle only —
  Pairing Mode and the Fixed PIN are set from the console,
  Settings → Connectivity, §3.7), Position & GPS (position
  broadcast interval, plus a readout of each channel's effective
  position precision in the console's labels — §7.4; the
  precision itself is set from the console or app), Display &
  units (screen timeout, night mode), Rooms (the room manager —
  rooms are used from CHAT), Dashboard (which Home blocks show,
  and in what order), and **Wake on New Text**
  (default **on**): a new text — room or DM — wakes a sleeping
  screen and opens the conversation it belongs to; with the PIN
  lock engaged the deck wakes to the lock screen only, and
  message content is never shown past the lock. Node actions & backup
  (reboot), and About. Below those sits **EXPANSIONS**, the store
  for add-on apps (§5.1), and **Advanced Settings** carries a
  small set of extras — the two LoRa-side MQTT switches (§3.7)
  among them. The deep settings live in the console.

**Polls on the deck.** A new poll can carry an **expiry** — never,
or 15 minutes up to 24 hours. In the thread a poll is one compact
line ("Poll: … — tap to open"); the full question and its options
live in the polls view, which shows **Closes in …** while a poll
is live, and the chat header shows how many polls are live in the
room. When a poll expires, voting locks and the result is posted
to the room as an ordinary message ("Poll closed: …") — the
result is what survives; the poll itself is gone.

### 5.1 Expansion Apps on the Deck

The deck runs small add-on apps — **Expansion Apps** — on top of
the built-in features. Open **SETUP → EXPANSIONS** to browse the
**store**: the catalog lives on the Outpost website, so fetching
it needs the deck on **Wi-Fi**, and apps live on the deck's **SD
card**, so a card must be in. The store lists each app with its
version, size, and the capabilities it declares. Tap **Get** and
the deck downloads the package, checks its size and fingerprint
against the catalog before installing anything, and files it on
the card. The launch set is **RF Monitor** (live signal),
**Airtime** (channel usage), **Mesh Surveyor** (mapping where the
mesh reaches, by probing or just listening), **Signal Meter**
(live SNR and RSSI straight off the air), and **Breakout** (a
game, for camp).

Installed apps open from the same EXPANSIONS screen, which also
enables/disables and removes them. An **Update** marker appears
when the catalog carries a newer version — updates are never
installed on their own; you tap when you're ready. Apps run in a
sandbox: each gets only the abilities it declared (the packet
feed, positions, node lookups, its own storage) and never your
keys or the radio's settings. An app that keeps crashing is
switched off automatically after three crashes and says why.
With no Wi-Fi the store shows the last catalog it cached, and
with no SD card it says so plainly.

[← Back to contents](#contents)

---

## 6. The Watch

The watch app does three things from your wrist: **check in**, send
**quick replies**, and raise/cancel **SOS**. The status screen shows
your node name, battery, how many nodes are known, the last message,
and SOS state. Buttons buzz (haptics) so you know a tap landed.

### 6.1 Install It (One Time, from a PC)

The watch app is sideloaded with Android's `adb` tool:

1. On the watch: Settings → About watch → Software info → tap
   **Build number** 7 times to unlock Developer options.
2. Settings → Developer options → turn on **Wireless debugging**.
   Note the IP address and port it shows. Tap **Pair new device**
   and note the pairing code and its (different) port.
3. On the PC, `adb.exe` is a **command-line tool — do not
   double-click it** (a window that opens and instantly closes is
   normal; it has nothing to show you). Instead, open the folder
   containing it, click in File Explorer's address bar, type `cmd`,
   press Enter, and run the commands in that window. No admin
   needed.
4. Copy the watch APK into that same folder, then:
   - `adb pair <watch-IP>:<pairing-port>` — enter the 6-digit code.
   - `adb connect <watch-IP>:<wireless-debugging-port>`
   - `adb install outpost.watch.0.2.0.apk`
5. **Check the file before you install:** the APK on your PC must
   be **exactly the delivered size** (the 0.2.0 file is **774,977
   bytes** — right-click → Properties). A different size means the
   download was mangled; delete it and download again. If your
   browser saved it as `.zip`, rename it back to `.apk` — do not
   unzip it. (§9 has the matching error and fix.)

Ports change when the watch's Wi-Fi reconnects, so read fresh ones
each session. Updates install the same way, over the old copy.

### 6.2 Pick a Mode (First Launch)

The watch asks once; you can change it later on the status screen.

- **DIRECT TO RADIO** — the watch pairs to a radio **itself** over
  Bluetooth: scan, tap the radio, done. It remembers the radio and
  reconnects on its own (with one quiet retry after a drop). No
  phone involved. A **FORGET SAVED RADIO** row on the status screen
  clears the pairing.

- **THROUGH PHONE** — the watch links to the **phone app** instead,
  and the phone does the sending. The phone app must be **running**
  — the relay lives in the app, so if the app is closed, linked
  mode is dark until you open it again.

### 6.3 SEND TO — Choosing the Room (Direct Mode)

In direct mode, a **Send to:** row sits above CHECK-IN. Tap it and
pick any channel the radio holds — **Public (primary)**,
TRAILHEAD, TRAILHEAD Private, and so on. Check-ins and quick
replies ride the room you picked, and the choice is **remembered
per radio**, so the deck and the tracker can each have their own
default. Incoming messages on the status line name their room
("TRAILHEAD P · Alex · At camp"). In linked mode there is no
picker — the phone sends on the room active in the app.

**SOS is the exception, everywhere:** it always goes on the
**public** channel, in both modes. The picker says so on its face.
See §8.

### 6.4 Watch Limits, Stated Plainly

- A watch-sent SOS carries **no GPS position of its own** — the
  alert goes out, and your radio's own position broadcasts are
  what place you on the map.
- Direct mode tracks the SOS state **it** set; the phone's view of
  the world is the fuller one.
- There's no ambient (always-on) watch face mode yet.

[← Back to contents](#contents)

---

## 7. Concepts: Nodes, Profiles, Rooms, Friends

### 7.1 Nodes and "Node Type"

A **node** is one radio. It has a node number (written like
`!a1b2c3d4`), a long and short name, and a position on the mesh.
Every node also declares its **Node Type** — Node Type represents
who or what this node is used for:

| Node Type | Means | Profile carries |
|---|---|---|
| **Person** | A human carrying the radio; its Activity says what they're out doing (below) | Handle, party size, your details — and optionally a link to your vehicle node |
| **Vehicle** | A node mounted in/on a vehicle; it speaks for the rig | Vehicle type: Car, Offroader, Overlander, Camper/RV, Van, Motorcycle, UTV / Side-by-Side, Trailer, Recovery, Medical, Boat, or Aircraft |
| **Outpost** | A fixed station — home, a long-term camp, or a station set up for this trip's camp | Power source, antenna height, services |
| **Repeater** | A coverage relay, mostly unattended | Power source, antenna height, services |
| **Station** | Fixed unattended sensing equipment and infrastructure — a weather station, a sensor platform | Power source, antenna height |
| **Tracker** | A position beacon — its job is to be tracked | A handle, party size, and its tracker type: Person, Animal, Vehicle, or Object — what it's attached to |

A Person's **Activity** says what they're out doing:
Offroader / Overlander, Camper / RVer, Explorer/Traveler, Hiker,
Hunting/Fishing,
First Responder, or Leisure (the catch-all when none of the others
fit). Every Node Type has a per-kind descriptor like this — a
Vehicle's is its vehicle type, a Tracker's its tracker type —
but only Person profiles carry an Activity, so pick any other
Node Type and the Activity picker steps aside.

The three station kinds (Outpost, Repeater, Station)
also say whether they're **Temporary** (set up for this trip or
event) or **Permanent** (a long-term install). Permanent is the
default; a camp setup under Outpost picks Temporary.

Node lists everywhere (app, console, deck) show the Node Type
line, so a glance tells you "that's Alex," "that's Alex's
truck," and "that's the tracker on the trailer."

Don't confuse Node Type with **Node Role** (§3.7): Node Role
is the radio's *job* in the mesh (Scout, Sentinel, Drifter,
ROVER, Homestead), while Node Type is what the node *is*. A handheld
riding in a vehicle is still a Scout; a radio that lives in
the vehicle — mounted and vehicle-powered — is a ROVER (or a
Sentinel if it relays). Either way, mark it as a vehicle
under Node Type in your profile.

Two role labels on *other* nodes' screens are composed from the
filed profile rather than read off the wire alone: a remote node
on the client role with a filed vehicle profile reads **Rover**,
and a remote CLIENT_BASE node with a filed Outpost or Basecamp
profile reads **Homestead**. A CLIENT_BASE node with no such
profile on file reads **Favorites-Only Relay**.

### 7.2 Profiles and the Audiences

Your **profile** is the card other nodes can request from your
radio: handle, your Node Type, the details for that kind, and a
**medical** block (allergies, conditions, meds — whatever you'd
want a rescuer to know).

**Linking your rig.** A Person profile can name its vehicle
node in its **Rig Link** field, and the vehicle's own profile
carries an **Operators** list — the people who run it. The link
renders both ways (your card shows your rig; the rig's card
shows its crew), but a claim is only a claim: a link reads as
confirmed only when the rig's filed Operators list names the
person back. Until then it is marked **(unconfirmed)** wherever
it shows. Anyone can type a rig's number into their own
profile; only the rig's own list confirms it.

The profile **lives on the radio**. The app and console edit it and
push it to the radio (§3.4, §4.5); the radio stores it and answers
requests itself, even with your phone off.

Who gets to see it is set by **audiences** — the same five tiers
everywhere in Outpost:

| Tier | Who receives your profile when they ask |
|---|---|
| **Public** | Anyone on the mesh |
| **Friends** | Nodes on your friend list (§7.5) |
| **Room members** | Requests arriving through one of your rooms (the private ones are the meaningful scope) |
| **Ask** | Nobody automatically — requests are logged, and you approve case by case |
| **Off** | Nobody; the radio stays silent |

Three **granular picks** sit alongside the five tiers in the app
(0.9.45), the console (0.9.94), and — since firmware 0.9.31 — the
deck's own profile editor, pick lists included, for both the
profile and the medical block: **All Friends / Private Rooms**
(the union of the Friends and Room tiers), **Specific Friends
Only**, and **Specific Private Rooms Only** — the last two with
pick lists, so an audience can be exactly the people or rooms
you name. The
radio enforces the granular picks itself (firmware 0.9.23 and
later): the picks ride the profile's stored form to the radio,
so a deck answers requests with the same audiences the clients
do. On older firmware the app and console enforce them for the
requests *they* answer, and the console tells the radio **Ask**
(fail-closed) when one is selected.

The **medical block has its own audience picker** on the same
tiers, usually set tighter than the profile itself. Two deliberate
exceptions: when you send an **SOS**, your medical note rides with
it regardless of the medical audience — that's the point of an
SOS — and medical is **never** included in public profile beacons.

Two delivery mechanics worth knowing. First, an unanswered
request doesn't vanish into a log: if your audience is **Ask**
(or a request otherwise isn't answered), it lands as an **entry
in your direct-message thread with the requester** — in the app
and the console alike — with **Share Profile**, which sends
exactly what an automatic answer would have sent, and
**Dismiss**. A repeat request refreshes the entry instead of
stacking a new one. Second, the clients ask on their own:
**once per session**, the app and the console each request the
profile of any Outpost node they've heard but never received a
profile from — a few asks at most, spaced seconds apart, never
repeated within the session — so node cards fill in their
identity icons without you having to chase each node. A profile
beacon (PROFH) naming a profile a client doesn't hold triggers
the same one-time ask, and a filed profile whose advertised
fingerprint **no longer matches** makes the node ask-eligible
again (app 0.9.42), so a changed profile refreshes itself instead
of staying stale forever.

Set audiences with a clear head: encryption hides a private room's
*content*, but your presence on the mesh is not hidden — any radio
in range can hear that *a* node is transmitting, and node lists
show every node heard.

### 7.3 Hosted Profiles (For Stock Radios)

A tracker like **TAG1** runs stock firmware — it can't store or
serve an Outpost profile itself. An Outpost radio can **host** one
for it: the profile is saved against the tracker's node number on
the host (say, RIDGE1), and the host answers requests for it. Other
clients file it under the tracker and mark it **"via RIDGE1"** so
you know who's speaking for it. The hosted profile's audiences are
enforced by the host, same as its own.

### 7.4 Rooms: Public vs. Private

A **room** is a named conversation on one of the radio's channel
slots (1–7; slot 0 is the open primary mesh, labeled **OUTPOST
Public**). Every room has a **Room Category** — one of twelve,
always listed in this order, each with the reason you'd pick it:

- **GENERAL** — any group, any purpose. The neutral default,
  with none of the extras. A room whose category was never
  chosen is a General room.
- **LOCAL** — neighbors and nearby groups who talk often. Leads
  with bulletins and everyday chat.
- **TRAIL** — out on the trail together. Leads with waypoints
  and navigation.
- **OUTPOST** — a work crew or a base of operations. Leads with
  bulletins and coordination.
- **BASECAMP** — a camp that stays put while groups come and
  go. Leads with bulletins.
- **EVENT** — a one-off gathering — a race, a rally, a weekend.
  Leads with bulletins and check-ins.
- **HUNTING/FISHING** — hunting and fishing parties. Leads with
  positions and waypoints.
- **EXPEDITION** — long, multi-day trips into remote country.
  Leads with waypoints, check-ins, and trip tools.
- **RESCUE** — search and rescue work. Leads with positions,
  check-ins, and overdue alerts.
- **FLEET** — on-road fleets and touring groups. Leads with the
  map, check-ins, and dispatch bulletins.
- **CONVOY** — vehicles traveling together off-road. Leads with
  driving tools, positions, and check-ins.
- **FLOTILLA** — boats traveling together. Leads with positions
  and navigation.

A room's Room Category sets its emphasis and defaults — which
tools lead — and never locks a feature away: every room keeps
chat, waypoints, check-ins and polls. The **Room Category**
pickers list the bare category names; the **definitions link**
under each picker carries the descriptions above. A room's
category travels with it: setting or changing one announces it
on the room's own channel, the other Outpost nodes file it
against that room, and a node that missed the announcement can
ask and be told — so the category picked on any one client is
the category the whole group sees (firmware 0.9.28).

- A **public room** (like TRAILHEAD) uses the mesh's standard
  default key. Anyone in range can read it. That's not a flaw —
  it's for coordination with whoever's around.
- A **private room** (like TRAILHEAD Private) has its own random
  32-byte key. Only nodes holding that key can read a word;
  everyone else just relays sealed packets. Joining is by
  **invite**: a code (starting `OUTPOST:`) you paste, or a QR code
  from the console that a phone scans. Whoever you hand the code
  to can read the room — hand it out like a key, because it is
  one. To lock someone out, make a new room and re-invite the
  rest.
- **Private means keyed, not member-checked.** The room key is
  the only real gate: any Meshtastic radio holding it can join
  and post, Outpost or not — there is no membership list at the
  radio layer. So you can see who's who, messages from a device
  a client doesn't recognize as Outpost carry an amber
  **Non-Outpost** marker, and each room has a **Hide messages
  from non-Outpost devices** toggle on each client — a view
  filter on that device only; hiding changes nothing on the
  mesh. The only true eviction is a new key: make a new room
  and re-invite the rest.
- The radio stores channel names truncated to **11 characters**
  ("TRAILHEAD P" on the radio itself). Your app and console keep
  the full name and use it everywhere they display the room.

Creating a room from any client (app, console, or the deck's own
**+ Room** flow) writes the channel to the radio immediately — no
reboot, no separate "set on radio" step to remember.

**GPS sensitivity — how precisely a room hears your position.** Every
channel carries its own position precision, so the position this
radio shares is a per-room choice, not a global one. Two defaults
live in the console under **Settings → Position & GPS**:

- The **public default** is the primary channel's precision — what
  the open mesh (OUTPOST Public) hears — and what new public rooms
  start with.
- The **private default** is stamped onto every private room that
  doesn't carry its own override, and what new private rooms start
  with.

Each room's card (Chat tab) has its own **GPS sensitivity** picker:
*Use default*, or one of six levels — **Precise**, **~1 mi**,
**~3 mi**, **~5 mi**, **~10 mi**, or **Don't broadcast** (that
channel never
carries your position at all). Picking a level flags the room as an
override, so later changes to the private default leave it alone;
picking *Use default* hands it back.

How the fuzz works, honestly: the radio snaps your position to the
center of a fixed grid cell before sending, so the dot other people
see sits still in a wrong place rather than wandering around your
real one. The worst case is about 0.9 mi off at the ~1 mi level,
1.8 mi at ~3, 3.6 mi at ~5, and 7.3 mi at ~10. It is obfuscation,
not invisibility — anyone in RF range can still tell roughly where
the signal comes from. Two mechanics worth knowing: your periodic
position broadcast rides the *first* channel (starting from the
primary) that shares position at all, at that channel's precision —
set the primary to *Don't broadcast* and the broadcast moves to the
next sharing channel; and when a node on a room asks for your
position, the answer goes out on that room's channel at that room's
precision.

### 7.5 Friends

**Friends** are nodes you've vouched for. From a node's profile
page, send a **friend request**; it travels over the mesh itself.
The other side accepts or declines — requests wait for them in
their app's **SETUP → Identity and Role**, and in the console's
**Identity and Role**, where a badge counts the pending ones;
accepting also pushes the updated friend set to the connected
radio. If you both request each other at
once, the requests cross and complete automatically. Unfriending
is one tap on the profile page.

Why bother: the **Friends audience tier** (§7.2). Your friend list
also syncs to your connected radio, so the radio can answer a
friend's profile request *as* a friend even when your phone is
off. Friends get profile answers; medical still follows its own,
separate audience — friendship alone doesn't unlock it.

**Sharing a friend list** (app 0.9.45, console 0.9.94): **VIEW
FRIENDS LIST** on a node's page asks that node for its list. The
request is answered only when the owner has turned on **Share My
Friends List** — in **SETUP → Identity and Role** in the app, in
the Friend List Sharing panel of the console's Identity and Role
— and the setting is **off by default**. A shared list carries
**names only**; your own app or console works out the
**mutual-friend count** locally, and who the mutual friends are
is revealed only with permission. The exchange rides the
firmware too (0.9.23 and later): a deck or another Outpost
radio with sharing on answers for itself, the same as the apps
and the console.

[← Back to contents](#contents)

---

## 8. SOS and Check-Ins

### 8.1 SOS

SOS is the same on every surface — app SOS tab, deck SOS tab,
watch, console:

1. **Arm it** (on the watch: tap SOS, then tap again to confirm —
   two taps, so a pocket can't send one).
2. Your radio broadcasts an **SOS beacon with its position** on
   the **public channel**, repeats it about every minute, and
   nearby Outpost nodes relay it once to help it punch through a
   sparse mesh.
3. Attached to the SOS is your **profile card — medical
   included**, whatever your medical audience says. In an
   emergency, responders get the note. That's deliberate and
   labeled wherever you write the note.
4. **Cancel** stands it down everywhere.

**Why public?** An SOS is meant to be heard by *strangers too* —
the convoy two ridges over may be closer than your own group. So
SOS rides the public channel **by design, in every app, on the
watch, and on the deck**, even when everything else you send goes
to a private room. A watch-sent SOS carries no position of its
own; your radio's position broadcasts place you (§6.4).

A related, quieter tool: **Assist** asks your room for
non-emergency help (a tug, a jump, tools, other) with a calm
alert — no siren, no public broadcast.

### 8.2 Check-Ins

A **check-in** is one tap that broadcasts *"I'm OK"* to your
current room (on the watch: to your SEND TO room, §6.3). Use it
on a schedule or whenever you change plans. Both the app and the
deck can also check in automatically on an interval (30/60/120
minutes) — set it and forget it. And the **overdue** safety net
works the other way: arm a return time, and if you don't check in
or move by the deadline plus a grace period, your group is
notified with your last known position. On the receiving side,
a check-in is stamped where it lands — the time it arrived and
the position the sender had on file ride under it in the app,
in the console, and on the deck — so an "I'm OK" still says
when, and from where.

### 8.3 Message Receipts — What ✓ Actually Means

Mesh radio has no postman, so Outpost's receipts only ever claim
what they can prove:

- **Room messages:** a room send is a **single send, marked
  "sent"** — that claims only that your radio transmitted it.
  There is deliberately **no "relayed" receipt**: a relay
  cannot be observed through the radio you're connected to,
  because that radio discards the returning rebroadcast as a
  duplicate before it can ever report it. Earlier builds
  waited for a relay that could never be seen and retried on
  a timer; both are gone. "Sent" does not prove arrival —
  nothing in a room can. If a message matters, confirm it the
  human way.
- **Direct messages** are stronger: a DM is addressed to one node
  whose radio answers with an acknowledgment, so **"✓ delivered"**
  is real delivery proof. "— no ACK · tap to resend" after ~20
  seconds means the peer never confirmed.
- **The two-node bench trap:** on a test bench with just your
  radio and one other node, a room message shows **"sent"** —
  the same as everywhere else, not a fault. And some nodes
  (trackers, set to the Tracker role) **don't relay at all**,
  which limits range on a sparse bench, not receipts. Real
  delivery proof exists only for direct messages.

[← Back to contents](#contents)

---

## 9. Troubleshooting

**The radio won't transmit — "Region unset" / "LoRa TX disabled."**
The region was never set, or a full-erase flash cleared it. Set it
from the app's SETUP → LoRa page (the Region selector, written by
APPLY LORA), from the deck's SETUP tab (the region row offers Set
only while unset), or the console's "Restore region: US" button
(§2.2). Normal
update flashes never cause this — if it happened, an erase was
involved.

**Node counts look wrong — "250 nodes"?! or ghosts that never
leave.**
Old firmware counted *slots*, not nodes; update the deck to
the current firmware (0.9.28), which reads the real count. For
genuinely stale
entries: the app has **Forget stale nodes** (by age: 24 h / 7 d /
30 d), and the console's **Delete node database** (Danger Zone,
§3.7) makes the radio forget everyone and re-learn the live mesh.

**Watch install fails: `INSTALL_PARSE_FAILED_NOT_APK`.**
Your downloaded APK was mangled on its way to the PC — this is a
file problem, not a watch problem. Check the size (Properties): it
must match the delivered size **exactly** (watch 0.2.0 = 774,977
bytes). If it doesn't — or if the file arrived as `.zip` — delete
it, download a fresh copy, rename `.zip` back to `.apk` if needed
(never unzip it), and install again (§6.1).

**Two files with the same name — which one do I have?**
Never trust a filename. Check the **version inside the thing
itself**: the app stamps it under the OUTPOST logo and in About;
the console prints it in its header; the deck shows its build on
the boot screen and in SETUP → About; the watch stamps its status
screen. This bit Outpost itself once — a 0.9.0 deck file
circulated the same night as a different 0.9.0 build, which is why
the deck UI release is **0.9.1** and why changed content never
reuses a version number again. When in doubt, compare file sizes
too.

**A direct message never shows "✓ delivered."**
Room messages are only ever marked "sent", by design (§8.3) —
this entry is about DMs. "— no ACK" means the peer's radio
never confirmed. Check the obvious: the message went to the
node you think it did, the peer is in range (or relay range),
and the peer is awake — a sleeping tracker may answer late or
not at all.

**The app won't connect over Wi-Fi.**
Wi-Fi transport is new in 0.9.6 (§4.1). The radio must have
Wi-Fi enabled and be on the same network as the phone, and the port is
4403 unless you changed it. If it still won't come up, use
Bluetooth — it's the proven path — and note what the app reported.

**The console opened blank tabs / lost my data.**
Always open the **same file in the same place** — console data
lives in the browser, tied to the file's path, so moving or
re-downloading the file into a different folder starts you empty.
Update by overwriting the file **in place**. Restore from a Backup
export (§3.6) if you have one.

**The deck's map is blank — no basemap under the plot.**
Work the chain in order; every link in it has bitten in the field:
(1) **The card must be FAT32.** An exFAT card never mounts on the
deck, so no tile on it can ever render. Windows only offers exFAT
for cards over 32 GB — format those with a tool like Rufus
("Non bootable" + "Large FAT32"), or use a card of 32 GB or
smaller. Formatting wipes the card. (2) **Layout:** the card root
must hold `maps/opentopomap/<z>/<x>/<y>.png` — all four zoom
folders (11, 12, 13, 14). A pack extracted only in part (say,
zooms 11–12 from one part-zip of several) leaves the street-level
zooms missing. (3) **Coverage:** packs are regional — the starter
pack covers your home area, the five-county pack the wider
region. Stand outside the box and the basemap is
*supposed* to be blank; the node plot still works. (4)
**Position:** with no GPS fix and no planted position, the deck
centers the map on the group, which may sit outside the pack even
when you don't. Planting a fixed position (§4.6) inside the
coverage and reopening the map is the decisive test.

**A fresh node can't hear the fleet — and the fleet can't hear
it.**
The classic cause is the **modem preset** (§2.1): a fresh or
erased US node can come up on **LongTurbo** (908.75 MHz, 500 kHz)
while the fleet runs **LongFast** (906.875 MHz, 250 kHz). The two
cannot hear each other at any distance, and nothing reports an
error — it looks exactly like a dead radio or a range problem.
Read the node's Modem Preset line, set it to **LongFast**, and
confirm with a test message. A node upgraded in place keeps its
preset, so this only bites fresh or erased nodes. Related 2.8
behavior, also not a fault: on public channels the 2.8 line turns
position precision off and stops device/environment telemetry
broadcasts by default, so a fresh 2.8 node can look silent until
those are turned back on. (This is setup guidance, not a
recommendation to flash 2.8 — 2.8.0 was revoked and 2.8.1 is an
alpha; stay on the fleet's approved firmware.)

**Where are the T-Deck's Bluetooth pairing controls?**
On the console, for now. The deck's own SETUP → Connectivity
carries the Bluetooth on/off toggle; **Pairing Mode** and the
**Fixed PIN** are set from the console's **Settings →
Connectivity** (§3.7) in the current firmware (0.9.28). If a
console Apply Pairing reports it could not re-read the Bluetooth
section and sent nothing, it failed safe — the radio's pairing is
unchanged; just apply again.

**A private room shows a short name ("TRAILHEAD P") on the
radio.**
Normal. Radios cap channel names at 11 characters; your app and
console keep and display the full name. Nothing is lost.

[← Back to contents](#contents)

## 10. Stay Connected

Please follow us on social media for the latest updates and software release announcements. Visit our website at [www.offgridtactix.com](https://offgridtactix.com) for more information and downloads.

**Need Support?** Reach out to us on social media (links below), or email us at [support@offgridtactix.com](mailto:support@offgridtactix.com).

- **Website:** [www.offgridtactix.com](https://offgridtactix.com)
- **Instagram:** [@offgrid.tactix](https://www.instagram.com/offgrid.tactix)
- **Facebook:** [OFFGRID TACTIX on Facebook](https://www.facebook.com/people/Offgrid-Tactix/61595699727899/)
- **Facebook group:** [OUTPOST Meshnet](https://www.facebook.com/groups/1740128591456385) — the community group for Outpost users
- **Discord:** [OFFGRID TACTIX — Outpost](https://discord.gg/MhSzMZFPSD)
- **Email:** [support@offgridtactix.com](mailto:support@offgridtactix.com)

[← Back to contents](#contents)

---

## 11. Glossary

The words below mean the same thing on every Outpost screen. These
are the definitions the app itself shows — the same wording as its
"Click for … Definitions" popups and the console's pickers —
gathered in one place so the manual and the screens never drift
apart.

### Roles and Node Types

**Node Role** — the role this radio plays on the mesh. Picking a
role writes the radio's role (and, for Rover, its position
cadence) — the radio reboots to apply it. Your profile, rooms and
channels are untouched.

- **Scout** — normal handheld node (Meshtastic CLIENT).
- **Sentinel** — solar relay on a mast (ROUTER — relays traffic
  for the group; set this only on the fixed relay).
- **Drifter** — position tracker (TRACKER — position beacons,
  nothing else).
- **Rover** — a vehicle-dedicated node (CLIENT with smart position
  at a fast 30-second cadence; applied here as one action).
- **Homestead** — a radio set up at an Outpost or Basecamp that
  stays put and serves as the group's home base. CLIENT_BASE
  plus a planted fixed position, smart position off. A remote
  node with the same wire role reads Homestead too once it has
  filed an Outpost or Basecamp profile; with no such profile on
  file it reads Favorites-Only Relay.

Variants of the main types, from the same Settings page:

- **Station** — Sensor Node (SENSOR).
- **Quiet Listener** — Never Relays (CLIENT_MUTE).
- **Sentinel · Late Relay** — (ROUTER_LATE).
- **Sentinel · Pure Repeater** — (REPEATER).
- **Stealth** — Does Not Advertise Itself (CLIENT_HIDDEN).
- **Favorites-Only Relay** — (CLIENT_BASE). Relays like a
  client — and always carries traffic for favorite nodes. The
  name names the guarantee, not a restriction: general traffic
  is relayed too.
- **Lost and Found Beacon** — (LOST_AND_FOUND).

**Node Type** represents who or what this node is used for (§7.1):

- **Person** — a human carrying this radio — the handheld is you.
  Your Activity below (Offroader / Camper / RVer /
  Explorer/Traveler / Hiker /
  Hunting/Fishing / First Responder / Leisure) picks your fields;
  link your rig further down and your card points to your vehicle.
- **Vehicle** — this node is mounted in or on a vehicle and speaks
  for the rig — the card shows the vehicle fields, and others see
  this node as your vehicle.
- **Outpost** — a fixed station at home or a long-term camp,
  always on. Others see it as a stationary outpost.
- **Repeater** — a relay placed to extend coverage — hilltop or
  solar, mostly unattended. Others see it as a coverage relay.
- **Station** — fixed unattended sensing equipment and
  infrastructure — a weather sensor, a camera, a gateway. Others
  see it as a fixed station.
- **Tracker** — a position beacon — its job is to be tracked (a
  tracker unit, an asset, a dropped pack). Position-first,
  minimal profile.

### Rooms and Chat

A room's **Room Category** governs emphasis, never lockouts: the room's
chat window leads with that category's tools, and every feature
stays reachable in every room. The twelve, in the order every
picker lists them, with the reason you'd pick each:

- **General** — Any group, any purpose. The neutral default,
  with none of the extras.
- **Local** — Neighbors and nearby groups who talk often.
  Leads with bulletins and everyday chat.
- **Trail** — Out on the trail together. Leads with waypoints
  and navigation.
- **Outpost** — A work crew or a base of operations. Leads with
  bulletins and coordination.
- **Basecamp** — A camp that stays put while groups come and
  go. Leads with bulletins.
- **Event** — A one-off gathering — a race, a rally, a weekend.
  Leads with bulletins and check-ins.
- **Hunting/Fishing** — Hunting and fishing parties. Leads with
  positions and waypoints.
- **Expedition** — Long, multi-day trips into remote country.
  Leads with waypoints, check-ins, and trip tools.
- **Rescue** — Search and rescue work. Leads with positions,
  check-ins, and overdue alerts.
- **Fleet** — On-road fleets and touring groups. Leads with the
  map, check-ins, and dispatch bulletins.
- **Convoy** — Vehicles traveling together off-road. Leads with
  driving tools, positions, and check-ins.
- **Flotilla** — Boats traveling together. Leads with positions
  and navigation.
- **Bulletin** — a room's pinned notice. Everyone in the room sees
  the latest bulletin pinned at the top.
- **Poll** — a group vote that rides the room's channel. Incoming
  polls appear with vote buttons; results tally live from vote
  traffic.

### Activities

A Person profile's **Activity** says what they're out doing — it
picks the fields their card shows. Only Person profiles carry one.

- **Offroader / Overlander** — your card shows vehicle fields —
  make, model, color, mods, and recovery gear (winch, straps,
  jack, can give a tug).
- **Camper / RVer** — your card shows rig type, campsite
  name/number, and how many nights you're staying.
- **Explorer / Traveler** — general travel and road-tripping
  that doesn't fit the other activities.
- **Hiker** — your card shows trailhead, planned route, and
  expected return — the details a search starts from.
- **Hunting/Fishing** — your card shows the vehicle fields — the
  rig that got you in.
- **First Responder** — your card shows the vehicle fields —
  make, model, color, and recovery gear, so people know what help
  is rolling.
- **Leisure** — your card shows the vehicle fields — here for a
  good time.
- **Vehicle Type** — the kind of vehicle a Vehicle node (or a
  linked rig) is: Car, Offroader, Overlander, Camper/RV, Van,
  Motorcycle, UTV / Side-by-Side, Trailer, Recovery, Medical,
  Boat, Aircraft.
- **Tracker Type** — what a tracker is attached to: Person,
  Animal, Vehicle, Object.

### Position and Check-Ins

**GPS Precision** — how much of your position a room shares, set
per room. Below the top rung, your position is snapped to the
center of a fixed grid square before it is shared — the coarser
the rung, the bigger the square.

- **Precise** — exact position.
- **~1 mi** (fuzzed) — your position is snapped to a grid
  cell roughly a mile wide.
- **~3 mi** (fuzzed) — your position is snapped to a grid
  cell roughly 3 miles wide.
- **~5 mi** (fuzzed) — your position is snapped to a grid
  cell roughly 5 miles wide.
- **~10 mi** (fuzzed) — your position is snapped to a grid
  cell roughly 10 miles wide.
- **Don't broadcast** — share no position.
- **Geo-Fence** — a circle drawn on the map that watches chosen
  nodes and alerts when one enters or leaves it (§3.5).
- **Footprints** — the track a moving node lays down as it
  goes: with Footprints on, the node drops a position marker
  every few minutes while it travels, so the group can see —
  and retrace — the route taken.

- **Scheduled Check-In** — the schedule is a reminder only: at
  each due time the app posts a chime and a "Time to check in"
  notification, and transmits nothing.
- **Manual Check-In** — a check-in a human sends by tapping
  Check In.
- **Auto Check-In** — if a check-in is still missing after the
  grace period, the device may send one itself — at most 3 times
  in a row (the hard cap); any manual check-in resets the count.
  Auto check-ins are flagged as auto on the receiving side.
- **Grace Period** — the wait after a due time before an auto
  check-in may be spent.
- **Overdue Alert** — the auto check-in budget is exhausted and
  another check-in is missed past grace: a loud local warning,
  then 10 minutes later an overdue broadcast carrying "has not
  checked in since", the profile, last position, and the movement
  state. Movement is reported, never a veto.
- **Scope** — who a check-in goes to: everyone, specific rooms,
  friends only, favorites only, or direct nodes.

### Settings and Functions

- **Status Message** — one line (max 80). Your one-line status,
  shown on your profile and in node lists wherever Outpost is
  running. It rides your Outpost profile, and is also written to
  the radio's own user status.
- **Audience** — who receives your profile when they ask (§7.2).
  The same five tiers everywhere:
  - **Public** — anyone on the mesh.
  - **Friends** — nodes on your friend list.
  - **Room members** — requests arriving through one of your
    rooms.
  - **Ask** — nobody automatically — you approve case by case.
  - **Off** — nobody; the radio stays silent.
- **Medical Notes Sharing** — medical notes are never shared
  publicly — only ask-first or room-only. They are attached to
  your SOS beacon so rescuers can see them.
- **Hosted Profile** — a profile an Outpost radio stores and
  serves for a stock radio that can't store or serve its own
  (§7.3); other clients mark it "via" the host.
- **Expansion App** — a small downloadable tool from the OFFGRID
  TACTIX catalog. Apps are Lua — one package runs on the deck and
  in the Android app — and they run sandboxed: the sandbox never
  exposes keys/PSKs.
- **Outpost Pro** — the one-time $27 unlock (§4.8): a signed key,
  verified offline on the phone, that opens geo-fence alerts,
  Flock Off proximity alerts and the national pack, notification
  sound customization, the Home Minimap, themes, and future paid
  expansion apps. Messaging and the firmware are never gated.

[← Back to contents](#contents)

---

*Manual version: 1.46 (November 28, 2026) — tracks App 0.9.90 / Console 0.9.114 / Watch 0.2.0 / Firmware 0.9.31 (T-Deck and Indicator) / 0.9.28 (other boards). This manual is a living document: any release that changes a screen it covers updates it in the same release.*
