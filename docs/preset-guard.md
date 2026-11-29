# SETUP WARNING — READ BEFORE FIRST JOIN

## Before a New Node Joins, Check Its Preset

For testers setting up a **fresh or erased US node** on its screen. Sixty seconds here prevents a node that can never hear the fleet.

### The trap

A brand-new or freshly erased node can come up on the **LongTurbo** preset instead of the fleet's **LongFast**. The two presets sit on different frequencies with different bandwidths:

| Preset | Frequency | Bandwidth |
|---|---|---|
| **LongTurbo** (wrong for this fleet) | 908.75 MHz | 500 kHz |
| **LongFast** (fleet standard) | 906.875 MHz | 250 kHz |

A LongTurbo node **cannot hear a LongFast node at any distance** — and the fleet cannot hear it. Nothing shows an error. It looks exactly like a dead radio or a range problem, and no amount of repositioning fixes it, because the radios are simply not on the same channel.

### The check (do this before the node joins)

- On the setup screen, read the **Modem Preset** line before the node joins the mesh.
- It must say **LongFast**. If it says LongTurbo, change it to LongFast first, then let the node join.
- Confirm with a test message to a fleet node before you walk away.

### Upgrading an existing node is different

A node that is **upgraded in place keeps its existing preset**. If your node was already on LongFast, an upgrade does not move it. This warning applies only to fresh or erased nodes being set up from scratch.

### One more 2.8 change to expect

On public channels, the 2.8 line sets **position precision to off** and turns **off device and environment telemetry broadcasts**. A fresh 2.8 node may therefore look silent — no position, no telemetry — on public channels until those settings are turned back on. That is the new default behavior, not a fault.

### NOT A RECOMMENDATION TO FLASH 2.8

This page is setup guidance only. Meshtastic 2.8.0 was revoked, and 2.8.1 is an alpha replacement. Do not flash the 2.8 alpha because of this page — stay on the fleet's approved firmware unless you are told otherwise.
