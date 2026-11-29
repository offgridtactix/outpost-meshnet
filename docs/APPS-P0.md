# Expansion Apps — P0 as built (2026-10-22)

P0 of `docs/APPS.md` (catalog + format, no device code) is built. This
note records what exists, the few places the spec was ambiguous and how
they were resolved, and what P1 consumes.

## What exists

- **Site catalog** (`~/workspace/offgridtactix-site/apps/`, additive —
  nothing existing moved; one nav link added to the home page's link
  row):
  - `index.html` — the Expansion Apps landing page in the site's style.
    Cards are statically rendered for the launch set **and** re-rendered
    from `catalog.json` by a small script when the fetch succeeds, so
    the catalog is the single source of truth and the page still reads
    correctly with JS or the fetch unavailable.
  - `catalog.json` — schema per APPS.md 3.3 (`catalog: 1`), generated
    by the validator (below), never hand-edited.
  - `pkg/` — `rfmonitor-1.0.0.oapp` (2551 B), `airtime-1.0.0.oapp`
    (2145 B), `breakout-1.0.0.oapp` (2063 B), `meshsurveyor-1.1.0.oapp`
    (6511 B, sha256 `b7ca5bd4…c2d1`; launched as
    `coveragesurvey-1.0.0.oapp` and renamed to Mesh Surveyor by the
    owner later the same day — same app, new name/id; 1.1.0 added the
    Passive mode, see the launch-apps note below). Builds are deterministic
    (fixed zip timestamps/order), so sha256 is reproducible from source.
- **Package sources** — `apps-src/<id>/{manifest.json, main.lua}` in
  this repo. The `.oapp` files are build outputs of these.
- **Validator / catalog tool** — `tools/oapp-validate/oapp_validate.py`
  (Python 3 stdlib only). Modes: validate a `.oapp` or a source dir,
  `--build <srcdir> -o <file.oapp>`, `--emit-catalog <pkg-dir>`, and
  `--check-catalog <apps-dir>` (re-verifies a published catalog against
  the package bytes). Publishing = build, validate, emit, redeploy —
  APPS.md 3.4 unchanged.
- **Launch apps** — real apps against the Sandbox API v1 common subset,
  not stubs: RF Monitor (tiles + dual-series chart with dashed noise
  floor + recent-packet list with detail view, and the `signal` widget
  declaration in its manifest), Airtime (channel load vs duty-cycle
  limit, RX/TX split, top talkers), Breakout (full game loop, paddle
  input via ball/tap/keys, persistent best score). **Mesh Surveyor**
  (the Part 9 flagship follow-on, originally named Coverage Survey)
  was added to the launch set later the
  same day at the owner's request — three practical apps + Breakout:
  interval probes to a chosen node via `mesh.ping`, each reply logged
  with RTT, SNR / RSSI (correlated from the `rf.on_packet` feed) and
  the GPS position stamped at send; runs persist in `store.*` and are
  reviewed in-app, export left to the host per Part 9. **1.1.0
  (2026-10-22)** added a **Passive mode** beside the Active probing,
  at the owner's request: the app sends nothing and logs every packet
  the `rf.on_packet` feed delivers as a hearing (sender, SNR / RSSI,
  own GPS), at most one sample per node per 10 s, under the same
  400-sample cap. The run meta gained a `mode` field — absent reads
  as "active", so 1.0.0 runs still list and open unchanged. Nothing
  can execute them yet — there is no runtime until P1/P2.

## Catalog schema as built

Exactly the APPS.md 3.3 shape (`catalog`, `generated`, `apps[]` with
id/name/version/api/platforms/category/tagline/description/author/
size/sha256/package/capabilities), plus one extra per-app field,
`updated` (ISO date of last publish). Hosts ignore unknown fields per
3.3, so this is forward-compatible.

## Validator checks

Zip structure and path safety (no symlinks/encryption/traversal, files
only); manifest schema with id/version/api/platforms rules; icon PNG
≤ 96×96 when present; size caps (1 MB hard, 256 KB typical = warning);
native content rejected (`.so`/`.dex`/`.wasm`, APPS.md N6); Lua only at
the package root; entry point present; bytecode rejected; subset lint
(no `//`, bitwise ops, `goto`) and banned globals (`os`, `io`,
`dofile`, `loadfile`, `loadstring`, `load`, `package`, `debug`);
`require` allowed only for sibling files shipped in the package;
**capability cross-check** — the declared set must equal the set the
source's host-namespace calls imply, using this mapping:

| Calls | Capability |
|---|---|
| `rf.on_sample`, `rf.noise_floor`, `rf.stats`, other `rf.*` | `rf-feed` |
| `rf.on_packet` | `packets` |
| `mesh.send_chat` / `mesh.on_chat` | `send` / `listen` |
| `pos.*` / `node.*` / `sensors.*` / `store.*` | `position` / `nodes` / `sensors` / `storage` |
| `ui.*`, `time.*`, `log.*`, `mesh.me`, `mesh.rooms`, `mesh.ping` | — (core / unmapped in v1) |

## Spec ambiguities resolved in P0 (flagged, not silent)

1. **Package manifest schema.** APPS.md 3.1 points at 3.3 for the
   manifest schema, but 3.3 is the *catalog* schema. Resolution: the
   package `manifest.json` carries the catalog entry's descriptive
   fields plus `entry` (default `main.lua`) and an optional `widget`;
   the catalog entry is derived from it + computed size/sha256/package.
2. **Capability examples vs the cross-check rule.** The 3.3 worked
   examples omit `nodes` for RF Monitor and `storage` for Breakout,
   yet Part 8 has RF Monitor calling `node.get` and Breakout using
   `store.*`, and 10.3 requires declared == used. The rule won:
   RF Monitor and Airtime declare `["rf-feed", "packets", "nodes"]`,
   Breakout declares `["storage"]`.
3. **Widget declaration shape** (Part 7 addendum says apps *declare*
   widgets; no field was pinned): `manifest.widget =
   {"kind": "signal", "title": "Signal"}`. The widget itself stays
   host-drawn (7.3); the declaration names it for the slot system.
4. **`rf.stats()` field names** are not pinned in Part 6. The launch
   apps use `rx_packets`, `tx_packets`, `tx_airtime_ms`,
   `chan_util_pct`, `duty_limit_pct` — P1 freezes the real table shape
   and this list is the proposal.
5. **Input callback payloads** are not pinned: the launch apps assume
   `ui.on_key(fn(key_string))`, `ui.on_tap(fn(x, y))`,
   `ui.on_ball(fn(dx, dy))`. P1 freezes these too.
6. **`mesh.ping` completion semantics** (new with Mesh Surveyor):
   Part 6 pins the payload shape `fn{ms=|nil}` but not the timing.
   Mesh Surveyor assumes — and P1 is asked to freeze — the callback
   fires **exactly once** per probe: `{ms = round-trip ms}` on a
   reply, `{ms = nil}` when the host declares its probe timeout. The
   payload carries no signal data, so the app correlates SNR / RSSI
   from `rf.on_packet` for the reply packet while the probe is
   outstanding; P1 should deliver that feed event no later than the
   ping callback for the same reply. The app also stays within the
   `store.*` flat-value rule by encoding a run's samples as one
   delimited string (app-level choice, no API change needed).

## What P1 consumes

- The frozen package format (API level 1 candidate) and these four
  packages as its acceptance set — RF Monitor additionally forces the
  Part 7 RF sampler and the Home signal widget (its manifest widget
  declaration is the slot claim), and Mesh Surveyor forces
  `mesh.ping` with the completion semantics of item 6 above.
- `catalog.json` over HTTPS from `offgridtactix.com/apps/`, packages
  from `pkg/`, sha256 verified before extraction.
- The validator as the pre-publish gate and as the reference for the
  host-side install checks (same rules, enforced again on-device).
