# Outpost Security Hardening — Design Spec

Status: DESIGNED, NOT BUILT (2026-11-14). Build call is the owner's.
Trigger: a national emergency agency's published assessment (Nov 2026) that
consumer mesh stacks' encryption is too weak for authority use in an
emergency. This spec records what is actually true of the base stack, what
Outpost already does, and the phased hardening that answers the critique
for Outpost's own traffic — without overclaiming what LoRa mesh can do.

## 1. Threat model (what we defend against, and what we don't)

Defend against:
- A passive listener with an SDR or a stock mesh node recording traffic
  and reading it later.
- A non-member who obtains a channel key (leak, screenshot, ex-member)
  reading or injecting Outpost feature traffic.
- A member of a room impersonating another member for authorization-
  bearing actions (SOS, bulletins, polls, room administration).
- Tampering with a packet in transit (bit-flips, replay).

Explicitly NOT defended (physics / architecture, stated honestly in
product copy):
- Traffic metadata: sender, timing, packet size, hop count travel in the
  clear so relays can route what they cannot read.
- Jamming: unlicensed spectrum can always be jammed; resilience is
  redundancy, not secrecy.
- A member reading their own room's traffic: a shared room key is a
  shared secret by design. Room membership IS the trust boundary.
- Nation-state endpoint compromise (a seized, unlocked device).

## 2. Base-stack facts (verified 2026-11-14 against upstream docs/source)

- Channel traffic: AES-CTR under the channel PSK; 16-byte key = AES-128,
  32-byte key = AES-256. CTR provides confidentiality ONLY — no
  authentication tag, so altered or forged packets are undetectable at
  the transport layer.
- The default primary channel key is published (`AQ==`); anything sent on
  a default-key channel is readable by anyone with a radio.
- Direct messages: X25519 key agreement + AES-256-CCM — authenticated,
  pairwise, modern. This is the strongest thing the base does.
- Firmware 2.8+ adds XEdDSA broadcast signatures; 2.8.1+ adds optional
  AEAD channels (AES-CCM, `use_aead`). Both are OFF the fork's current
  base (see §5 gating).
- No forward secrecy anywhere in the base: a key learned later decrypts
  everything recorded earlier under it.
- MeshCore comparison (for the record): AES-128 in ECB mode (pattern
  leakage) + a 2-byte truncated MAC (forgery ~1 in 65,536 per attempt).
  The agency's "broken with relatively simple methods" is closest to
  true there; for the base Outpost uses, the accurate statement is
  "unauthenticated shared-key encryption," not "short keys."

## 3. Current Outpost posture (already true — keep and verify)

- Private rooms and convoys generate random 256-bit keys; membership is
  distributed by invite, not by a published default.
- Sensitive setup guidance (preset guard, position precision OFF on
  public channels, telemetry defaults) already treats the public channel
  as a public square.
- Room administration is creator-admin with client-side enforcement
  (protocol etiquette on a shared-key mesh — see §6 for what Phase 3
  changes about that statement).

## 4. Phase 1 — Transport discipline (no base upgrade required)

1. Every channel Outpost creates (rooms, convoys, fleet setup) uses a
   full 32-byte random PSK (AES-256), generated on-device. No derived,
   typed, or short-form keys anywhere in Outpost flows.
2. Fleet Setup and room invites carry keys only inside the invite
   payload — never as a readable code a bystander can copy.
3. The public/default channel is labelled in all clients as PUBLIC in
   the channel list (not just docs): position precision defaults and
   profile audience defaults already assume it; the label makes it
   visible at the point of use.
4. Key rotation on membership removal: removing a member from a private
   room offers "rotate key" (new PSK redistributed to remaining members
   via PKC direct messages). Until rotation, a removed member keeps
   read access to recorded traffic — the UI says so plainly.

Verification: harness checks that every Outpost-created channel config
carries a 32-byte PSK; UI render check for the PUBLIC label; rotation
flow test on two clients.

## 5. Phase 2 — Base-upgrade-gated transport upgrades

Gated on the fork's Meshtastic base moving to a STABLE 2.8.x line
(2.8.0 was revoked; 2.8.1 is an alpha — do not build this phase on an
alpha base; it rides the same base decision as the preset-guard note).

1. Enable AEAD channels (AES-CCM, `use_aead`) on Outpost-created
   channels: forged or altered channel packets get rejected by the
   transport itself. Cost: +12 bytes/packet.
2. Enable broadcast signatures (XEdDSA) so clients can verify which
   node signed a broadcast. Cost: +66 bytes on signed packet classes —
   enable for NodeInfo/profile and SOS classes first, not chat.
3. Re-run the full interop matrix after enabling: mixed fleets
   (pre-2.8 nodes) cannot read AEAD channels — the rollout needs a
   fleet-version census first (remote firmware-version reporting,
   already approved for the firmware batch, is the census mechanism).

## 6. Phase 3 — Application-layer end-to-end for Outpost payloads

The phase fully in Outpost's control, independent of the base roadmap.
Outpost feature payloads (the private app-port protocol: profiles,
check-ins, SOS + SOS profile cards, Trail Assist, hazard pins,
bulletins, polls, room-admin actions, geo-fence alerts) get their own
cryptography between Outpost clients, on top of whatever the transport
provides.

Design:
- Per-room AEAD: AES-256-GCM, key = the room's existing 256-bit key run
  through HKDF with a protocol-domain label (key separation from the
  transport PSK, even when the same secret seeds both). Nonce:
  12 bytes, built from sender node id + a per-sender monotonic counter
  persisted across reboots; never random-with-reuse-risk, never repeated
  under the same key.
- Overhead: 12-byte nonce (4 bytes counter transmitted; sender id is
  already in the header) + 16-byte tag ≈ +20 bytes/packet. Fits the
  existing payload budgets; the largest current payload (SOS profile
  card) re-checked against the frame limit at build time.
- Sender authentication for authorization-bearing classes: Ed25519
  signature (64 bytes) on SOS, bulletins, polls, and room-admin
  actions, verified against the sender's known identity key (the same
  key pair the base already maintains for PKC direct messages; the
  Outpost profile exchange carries the public key and pins it, the way
  NodeDB pins PKC keys). This converts room-admin enforcement from
  "clients politely ignore non-admin posts" to "clients can PROVE a
  bulletin came from an admin" — the honest upgrade to the current
  etiquette model, and product copy must change to match when it ships.
- Replay protection: receivers keep a per-sender counter window;
  packets at or below the highest seen counter (outside a small reorder
  window) are dropped. SOS is exempt from drop-on-replay for the
  payload itself but the alert UI dedups by packet id as today.
- Direct (1:1) Outpost payloads ride the base PKC channel as today —
  already X25519 + AES-256-CCM; no second layer.
- Stock (non-Outpost) clients on the same channel see opaque app-port
  payloads, exactly as they do today. Interop posture unchanged.

Rollout order (matches the room-admin rollout pattern): Android app +
console first, T-Deck firmware in the following firmware batch, with a
capability flag in the profile broadcast so mixed fleets degrade to
Phase-1 behaviour per-room instead of failing silently.

Verification: known-answer tests for the AEAD construction; tamper
test (flip a bit, expect reject); forgery test (room key without the
admin's identity key cannot produce a bulletin clients accept); replay
test; interop test against a stock client; byte-budget audit of every
payload class.

## 7. Future work (named, not designed)

- Forward secrecy for 1:1 app-layer sessions (a ratchet over the PKC
  channel) — real cost in state and bytes; revisit after Phase 3.
- Signed firmware/OTA provenance for expansion apps already exists in
  part (catalog hash verification); extend the same pinning to datapack
  updates end-to-end.

## 8. Copy rule

Until Phase 3 ships, no Outpost surface may claim traffic is
"end-to-end encrypted" or that admin actions are cryptographically
enforced. Approved wording for the current posture: "private rooms use
random 256-bit keys; treat the public channel as public." Update the
manual's security section in the same pass as any phase ships.
