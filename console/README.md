# Outpost Console

A browser-based desktop configuration and testing console for Outpost.
Single self-contained HTML file — no build step, no dependencies, works fully offline.

**File:** `outpost-console.html` (~420 KB, one file: inline CSS + JS, inlined
esptool-js bundle, zero external URLs, system fonts only)

## What it is

The Android app talks to Meshtastic radios over BLE; this console talks to the **same radio
over USB serial** using the identical protobuf phone API (`ToRadio`/`FromRadio`/`MeshPacket`/`Data`).
It's the bench tool for:

- **Initial setup & admin** — read node info/channels, set owner names and
  position-broadcast intervals, low-profile preset, disable secondary channels
  (admin frames go to your own node only). The header shows the radio's owner
  name once it's known from the mesh, falling back to the BLE-style name
- **Rooms** — create private/public rooms (CONVOY / BASECAMP / TRAIL
  categories) on the radio, join via invite code, render invite codes as QR
  for phone import; BASECAMP rooms get a bulletin composer (`OVL1:BULL:`)
- **Nodes** — live node cards: Outpost profile (handle, party, vehicle),
  person↔rig links and rig crew lists, relay (`OVL1:RLY:`) health, plus SNR,
  distance, altitude, battery, last heard. Medical is never shown
- **Chat** — mesh text with delivery receipts: ✓ when another node is heard
  relaying your packet; silent sends auto-retry with a fresh packet id
  (3 attempts, 5 s apart), then ✗ — click to retry
- **Profiles** — full operator-profile editor, byte-compatible with the Android app
- **Test bench** — fire every `OVL1:` packet type (SOS, SOSPROF, ASSIST, waypoint, crumb,
  OK, MSG, HAZ, OVERDUE, raw TEXT) on any channel and watch decoded replies in a live log
- **Firmware** — flash the Outpost factory image onto a T-Deck over USB (ESP bootloader
  protocol, same tech as Meshtastic's web flasher; esptool-js 0.7.0 inlined)
- **Backup** — encrypted export/import of everything the console stores (convoy keys,
  profile, settings), plus one-click re-provisioning of convoy channels onto a fresh radio

## Running it on Windows 11

1. Plug the radio (T-Deck etc.) into the PC over USB.
   - If no COM port appears, install the USB-serial driver for your board
     (CP210x / Silicon Labs, or CH9102 — check your board's docs), then unplug/replug.
2. Serve the `console/` folder locally — WebSerial needs a **secure context**, and
   `file://` doesn't always qualify. In a terminal in `console/`:
   - `python -m http.server 8000`, or
   - `npx serve -l 8000`
3. Open **Chrome or Edge 89+** and visit `http://localhost:8000/outpost-console.html`
   (`localhost` counts as a secure context; plain `http` to any other host will not work).
   - In current desktop Chrome/Edge, opening the file directly (`file://`) often works too —
     if the page shows the yellow "WebSerial not available" banner, use the localhost method.
4. Click **SELECT PORT…**, pick the radio's COM port, leave baud at **115200**, hit **CONNECT**.
   The console sends `want_config_id` and streams in your node info, mesh nodes, and channels.

No internet needed after the file is on the PC. Nothing is uploaded anywhere.

## Interop with the Android app

- **Wire-compatible** — every `OVL1:` payload the console builds is byte-identical to what the
  Android app builds (verified: admin `set_channel`/`set_config` encodings match the Kotlin
  encoder field-for-field; profile `encode()`/`hash()` match the Kotlin implementation
  byte-for-byte, including FNV-1a, sanitization, truncation, UTF-8 byte counting, and the
  190-byte drop order — cross-checked by compiling the actual `Profile.kt`).
- **Invite codes** — v2: `OUTPOST:` + base64url(JSON `{name, idx, psk, pub, cat}`)
  exactly as `Convoy.kt` defines; legacy `OVLCONVOY1:` codes (no `cat`) still
  parse, category defaulting to CONVOY. Create a room here and join from the
  phone, or paste a phone-generated code here. The Rooms tab also renders the
  selected room's invite as a QR code (built-in encoder — still zero external
  requests) for scan-to-join on the phone.
- Profiles, convoys, and settings are stored in the **browser's localStorage** (this PC only);
  the phone keeps its own copies. They interop on the wire, not through a shared account.

## Protocol reference (field numbers re-verified)

All numbers below were re-verified against
`firmware/meshtastic-firmware/src/mesh/generated/meshtastic/*.pb.h` during this build:

| Message | Fields |
|---|---|
| `ToRadio` | `packet=1`, `want_config_id=3` |
| `MeshPacket` | `from=1` fixed32, `to=2` fixed32, `channel=3` varint, `decoded=4`, `id=6` fixed32 |
| `Data` | `portnum=1`, `payload=2`, `want_response=3` |
| `FromRadio` | `id=1`, `packet=2`, `my_info=3`, `node_info=4`, `config_complete_id=7`, `channel=10` |
| `NodeInfo` | `num=1`, `user=2`, `position=3`, `snr=4` float |
| `User` | `id=1`, `long_name=2`, `short_name=3` |
| `Position` | `latitude_i=1`, `longitude_i=2` sfixed32 (deg × 1e7) |
| `MyNodeInfo` | `my_node_num=1` |
| `AdminMessage` | `set_channel=33`, `set_config=34` |
| `Channel` | `index=1`, `settings=2`, `role=3` (DISABLED=0, PRIMARY=1, SECONDARY=2) |
| `ChannelSettings` | `channel_num=1`, `psk=2` bytes, `name=3` |
| `Config` | `position=2` → `PositionConfig{position_broadcast_secs=1}` |
| `PortNums` | TEXT_MESSAGE_APP=1, ADMIN_APP=6, PRIVATE_APP=256 |

Serial framing: the radio's stream API frames every message as
`0x94 0xC3 <len:uint16 BE> <ToRadio/FromRadio protobuf>` in both directions.
The console frames all writes that way (unframed bytes are silently discarded
by the device), and reads through a reassembly buffer that resyncs on the
`0x94 0xC3` magic — USB chunks split frames arbitrarily, so no read is ever
assumed to be a whole message. `want_config_id` is sent as a bare
`ToRadio{want_config_id}` (field 3), never wrapped in a packet.

`OVL1:` wire formats: see `docs/PROTOCOL.md` (the console implements all of them).

## Firmware tab — flashing the radio

1. Open the **Firmware** tab. If the radio session is linked, the flasher releases
   the serial port cleanly first — both never fight over one port.
2. Pick the factory image (e.g. `t-deck-overlandmesh-firmware.bin`) with the file picker.
   The console sanity-checks the ESP magic byte (`0xE9`) before doing anything.
3. Board preset is fixed: **T-Deck (ESP32-S3), factory image @ 0x0**. The flasher refuses
   to proceed if the detected chip isn't an ESP32-S3.
4. Baud: **115200** (reliable) or **921600** (faster, can be flaky on some USB-serial chips).
5. Check the **"I understand flashing erases the device"** box, then **FLASH FIRMWARE**
   (there's a final confirm dialog too).
6. Watch the progress bar + log. On success the T-Deck resets into Outpost on its own.

**⚠ Erasing:** flashing is a fresh install — channels, convoy keys, node config all wiped.
**Back up first** (Backup tab), then restore + re-provision after.

**Download mode:** the flasher auto-resets the board into the ROM bootloader via DTR/RTS —
works on the T-Deck in most cases. If it can't connect: **hold BOOT, tap RESET**
(or hold BOOT while plugging in USB), then hit FLASH again.

**After flashing:** open the **Connect** tab and hit CONNECT to link the fresh radio.
Then **Backup → Re-provision** pushes your convoy channels back onto it.

## Backup tab — encrypted export / restore

Covers everything the console stores in `localStorage`: the convoy list **including
private PSKs**, the full profile, and console settings.

- **Export:** enter a passphrase (min 8 chars) twice → downloads
  `outpost-backup-YYYYMMDD-HHMM.json`. Client-side encryption only:
  **PBKDF2-SHA256, 250,000 iterations, random 16-byte salt → AES-GCM-256, random 12-byte IV**
  (WebCrypto, zero dependencies). The file contains only
  `{version, kdf, iterations, salt, iv, ciphertext}` (all base64) — no plaintext keys.
- **Passphrase is never stored anywhere.** Lose it and the backup is unrecoverable.
  There is no recovery flow — that's the point.
- **Import:** pick the file, enter the passphrase → the console decrypts, fully
  validates the payload **before writing anything** (wrong passphrase or corrupt file
  fails cleanly and never half-applies), then refreshes every affected view.
- **Re-provision:** after a successful import with a radio linked, one button replays
  admin `set_channel` for every backed-up convoy — the payoff move after a flash wipe.

## Honest limits

- **No real-radio testing was done here.** The protobuf codec is unit-tested (54 assertions,
  byte-exact vectors, Kotlin cross-check), the backup crypto round-trips in Node, and the page
  renders with zero console errors in headless Chromium — but on-air behavior, actual
  flashing, and the download-mode reset sequence need a real T-Deck on the bench.
- Serial reads are reassembled from the framed stream (see above): split
  frames, multiple frames per chunk, and stray bytes are all handled; a frame
  with a bogus length is skipped and the parser resyncs on the next magic.
- Admin scope is deliberately tight: owner, position, and channel management
  for your own node — no LoRa region editing (regulatory; a mis-set region
  can make a radio illegal to operate).
- Encryption hides **content**, not **presence** — same caveat as the phone app.
- The overdue/profile-privacy rules from `docs/PROTOCOL.md` apply: medical is never in
  public broadcasts from this console either.
