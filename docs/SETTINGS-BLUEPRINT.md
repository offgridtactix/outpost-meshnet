# Outpost Settings Blueprint — coverage audit + category restructure

Status: DRAFT for owner sign-off (2026-10-22). No code was changed for this document.
Direction (owner): Settings in both clients feels haphazard. Restructure into
CATEGORIES modeled on stock Meshtastic's settings organization; Settings opens on a
category submenu, basic categories first; deeply technical settings live under an
**Advanced settings** category at the BOTTOM of the list; any stock setting we don't
expose gets added ("we have more features yet we have less settings shown? Not good").

Sources: `console/outpost-console.html` (console 0.9.18), Android
`MainActivity.kt` + `Proto.kt` (app 0.9.8), and the firmware checkout's generated
proto headers `config.pb.h` / `module_config.pb.h` (the completeness reference —
the Outpost firmware is a Meshtastic fork, so stock's field set is our field set).

---

## Part 1 — What exists today

### 1.1 Console — Settings tab (one long two-column scroll of cards)

| # | Card (as labeled today) | What it does | Writes |
|---|---|---|---|
| 1 | Node owner | Long name (≤40), Short name (≤4), Set owner | `set_owner` (User long/short) |
| 2 | Connectivity → Bluetooth | On/Off radio pair | `set_config` → bluetooth{enabled} — **1 field** |
| 3 | Connectivity → WiFi | On/Off radio pair | `set_config` → network{wifi_enabled} — **1 field** |
| 4 | Position broadcast | Seconds between broadcasts (32–86400), Smart position checkbox, Low-profile (86400) / Restore standard (900) presets | `set_config` → position{position_broadcast_secs, position_broadcast_smart_enabled} — **2 fields** |
| 5 | Region (recovery) | "Restore region: US" — read-modify-write that changes ONLY the region byte in the radio's own LoRa section (deliberately the console's only LoRa write; region is not offered as a normal setting, regulatory) | `set_config` → lora{region} — **1 field**, byte-preserving |
| 6 | Disable a secondary channel | Channel index picker + Disable | `set_channel` role=DISABLED |
| 7 | Node actions | Reboot node | `reboot_seconds` verb |
| 8 | Channels on this radio | Read-only table (# / name / role / PSK length) — channel management itself lives on the Convoys tab (create secondary with PSK+name, share links/QR) | — |
| 9 | Danger zone | Delete node database; Factory reset device (both two-click arm/fire) | `nodedb_reset`, `factory_reset_device` verbs |
| 10 | Units & display | Distance units mi/km (**console-local**, not a radio write; temperature follows) | localStorage |
| 11 | About | Console version, manual pointer | — |

Console reads (for prefill/status): LoRa region (+ raw section bytes kept for the
region RMW), position secs/smart, bluetooth enabled, network wifi_enabled + wifi_ssid,
security is_managed. **There is no `set_module_config` writer anywhere in the console,
and no module-config decoding** — the console displays received telemetry on node
cards but cannot read or write any module's settings.

### 1.2 Android app — SETUP tab (one long scroll)

In order: **Connect** (transport BLE/Wi-Fi, scan, Wi-Fi target, recent connections) ·
**Profile** (summary + open) · **Friend requests / Friends** · **Notifications**
(app-local matrix: new node, public/private room messages, per-private-room overrides,
DMs; SOS always on) · **Display & Units** (app-local: miles·°F / km·°C, night mode) ·
**Nodes** (app-local stale threshold 24h/7d/30d + forget-stale) · **Hidden nodes**
(app-local unhide) · **Tools** (Radio Log, Traceroute, Field Guide, Almanac, Trip Log,
Backup & Data, User Manual) · **Radio Admin** (below) · **About**.

Radio Admin sections:

| Section | Controls | Writes |
|---|---|---|
| Owner | Current owner display; Long name / Short name fields; APPLY OWNER | `set_owner` |
| Position reports | Interval presets 5 min / 15 min / 1 h / 1 day; Smart position checkbox; APPLY POSITION | `set_config` → position{broadcast_secs, smart} — **2 fields** |
| Device type | SCOUT / SENTINEL / DRIFTER buttons (Outpost names over stock roles CLIENT / ROUTER / TRACKER) | `set_config` → device{role} — **1 field**, 3 of 13 stock roles |
| Node actions | REBOOT RADIO (confirm dialog) | `reboot_seconds` verb |
| Danger zone | DELETE NODE DATABASE; FACTORY RESET DEVICE (two-step confirms) | `nodedb_reset`, `factory_reset_device` verbs |
| Channels | Read-only 8-slot display (Outpost-provisioned view) | — (channel writes happen from Rooms/Convoys flows; `set_channel` + disable exist in Proto.kt) |
| Field guide | Topic cards (also under Tools) | — |

The app also has `remove_by_nodenum` (node profile page). The app has **no**
bluetooth/network writes, **no** LoRa writes of any kind, and **no module-config
writers**.

### 1.3 Scoreboard

- Stock surface: **24 sections** (8 Config + 16 ModuleConfig), **≈209 fields**
  (≈204 live; 5 are deprecated or moved duplicates — see Part 2 notes).
- Console writes **5 stock config fields**, app writes **3**. Combined unique: **6**
  (position interval+smart, bluetooth on/off, wifi on/off, region-restore, role).
- **ModuleConfig: 0 of 16 sections, 0 of ≈118 fields, in either client.**
- Whole config sections with zero write coverage in either client: **Power,
  Display, Security** (plus Device beyond role-only in the app, Network beyond the
  wifi toggle, LoRa beyond region-restore, Position beyond interval+smart).

---

## Part 2 — Stock taxonomy (the completeness reference)

Field lists are verbatim from the generated headers. ★ = deprecated in stock or
moved to another section (listed for completeness; not proposed for UI).
Sub-message fields are counted (IPv4 ×4, map-report ×3); repeat fields
(ignore_incoming ≤3, admin_key ≤3, available_pins ≤4) count once.

### Config — 8 sections, ≈91 fields

**Device (12)** — role (CLIENT, CLIENT_MUTE, ROUTER, ROUTER_CLIENT, REPEATER,
TRACKER, SENSOR, TAK, CLIENT_HIDDEN, LOST_AND_FOUND, TAK_TRACKER, ROUTER_LATE,
CLIENT_BASE), serial_enabled ★(→Security), button_gpio, buzzer_gpio,
rebroadcast_mode (ALL / ALL_SKIP_DECODING / LOCAL_ONLY / KNOWN_ONLY /
CORE_PORTNUMS_ONLY), node_info_broadcast_secs, double_tap_as_button_press,
is_managed ★(→Security), disable_triple_click, tzdef, led_heartbeat_disabled,
buzzer_mode.

**Position (13)** — position_broadcast_secs, position_broadcast_smart_enabled,
fixed_position, gps_enabled ★(legacy alias of gps_mode), gps_update_interval,
gps_attempt_time ★(deprecated), position_flags (ALTITUDE, ALTITUDE_MSL,
GEOIDAL_SEPARATION, DOP, HVDOP, SATINVIEW, SEQ_NO, TIMESTAMP, HEADING, SPEED),
rx_gpio, tx_gpio, broadcast_smart_minimum_distance,
broadcast_smart_minimum_interval_secs, gps_en_gpio, gps_mode
(DISABLED / ENABLED / NOT_PRESENT).

**Power (9)** — is_power_saving, on_battery_shutdown_after_secs,
adc_multiplier_override, wait_bluetooth_secs, sds_secs, ls_secs, min_wake_secs,
device_battery_ina_address, powermon_enables.

**Network (10 + 4)** — wifi_enabled, wifi_ssid, wifi_psk, ntp_server, eth_enabled,
address_mode (DHCP / STATIC), ipv4_config{ip, gateway, subnet, dns},
rsyslog_server, enabled_protocols, ipv6_enabled.

**Display (13 + 1★)** — screen_on_secs, gps_format ★(deprecated), 
auto_screen_carousel_secs, compass_north_top, flip_screen, units (METRIC /
IMPERIAL), oled, displaymode, heading_bold, wake_on_tap_or_motion,
compass_orientation, use_12h_clock, use_long_node_name, enable_message_bubbles.

**LoRa (20)** — use_preset, modem_preset (LONG_FAST … NARROW_SLOW, 14 presets),
bandwidth, spread_factor, coding_rate, frequency_offset, region, hop_limit,
tx_enabled, tx_power, channel_num, override_duty_cycle, sx126x_rx_boosted_gain,
override_frequency, pa_fan_disabled, ignore_incoming, ignore_mqtt,
config_ok_to_mqtt, fem_lna_mode, serial_hal_only.

**Bluetooth (3)** — enabled, mode (RANDOM_PIN / FIXED_PIN / NO_PIN), fixed_pin.

**Security (7)** — public_key, private_key, admin_key (≤3), is_managed,
serial_enabled, debug_log_api_enabled, admin_channel_enabled.
(Sessionkey is a blank handshake message, not settings. DeviceUI config —
language/tz/theme — is a separate store outside Config; noted, not counted.)

### ModuleConfig — 16 sections, ≈118 fields

**MQTT (10 + 3)** — enabled, address, username, password, encryption_enabled,
json_enabled, tls_enabled, root, proxy_to_client_enabled, map_reporting_enabled,
map_report_settings{publish_interval_secs, position_precision, should_report_location}.

**Serial (8)** — enabled, echo, rxd, txd, baud, timeout, mode,
override_console_serial_port.

**External notification (15)** — enabled, output_ms, output, active, alert_message,
alert_bell, use_pwm, output_vibra, output_buzzer, alert_message_vibra,
alert_message_buzzer, alert_bell_vibra, alert_bell_buzzer, nag_timeout,
use_i2s_as_buzzer.

**Store & forward (6)** — enabled, heartbeat, records, history_return_max,
history_return_window, is_server.

**Range test (4)** — enabled, sender, save, clear_on_reboot.

**Telemetry (15)** — device_update_interval, environment_update_interval,
environment_measurement_enabled, environment_screen_enabled,
environment_display_fahrenheit, air_quality_enabled, air_quality_interval,
power_measurement_enabled, power_update_interval, power_screen_enabled,
health_measurement_enabled, health_update_interval, health_screen_enabled,
device_telemetry_enabled, air_quality_screen_enabled.

**Canned message (11)** — enabled, rotary1_enabled, inputbroker_pin_a,
inputbroker_pin_b, inputbroker_pin_press, inputbroker_event_cw,
inputbroker_event_ccw, inputbroker_event_press, updown1_enabled,
allow_input_source, send_bell. (The canned texts themselves live in a separate
device store, not in this config section.)

**Audio (7)** — codec2_enabled, ptt_pin, bitrate, i2s_ws, i2s_sd, i2s_din, i2s_sck.

**Remote hardware (2 + pins)** — enabled, allow_undefined_pin_access,
available_pins{gpio_pin, name, type} ×≤4.

**Neighbor info (3)** — enabled, update_interval, transmit_over_lora.

**Ambient lighting (5)** — led_state, current, red, green, blue.

**Detection sensor (8)** — enabled, minimum_broadcast_secs, state_broadcast_secs,
send_bell, name, monitor_pin, detection_trigger_type, use_pullup.

**Paxcounter (4)** — enabled, paxcounter_update_interval, wifi_threshold,
ble_threshold.

**Status message (1)** — node_status.

**Traffic management (14)** — enabled, position_dedup_enabled,
position_precision_bits, position_min_interval_secs, nodeinfo_direct_response,
nodeinfo_direct_response_max_hops, rate_limit_enabled, rate_limit_window_secs,
rate_limit_max_packets, drop_unknown_enabled, unknown_packet_threshold,
exhaust_hop_telemetry, exhaust_hop_position, router_preserve_hops.

**TAK (2)** — team, role.

---

---

## Part 3 — Gap table (every stock field)

Legend: **●** = client writes it today · **◐** = partial (see note) · **R** = read/display
only · **—** = missing entirely · ★ = stock-deprecated or moved duplicate (no UI proposed).

### Config

| Section · field | Console | App | Note |
|---|---|---|---|
| Device · role | — | ◐ | App writes 3 of 13 roles (CLIENT/ROUTER/TRACKER) behind Scout/Sentinel/Drifter |
| Device · serial_enabled ★ | — | — | Moved to Security |
| Device · button_gpio | — | — | |
| Device · buzzer_gpio | — | — | |
| Device · rebroadcast_mode | — | — | ALL / ALL_SKIP_DECODING / LOCAL_ONLY / KNOWN_ONLY / CORE_PORTNUMS_ONLY |
| Device · node_info_broadcast_secs | — | — | |
| Device · double_tap_as_button_press | — | — | |
| Device · is_managed ★ | R | — | Console decodes the Security copy for status |
| Device · disable_triple_click | — | — | |
| Device · tzdef | — | — | POSIX timezone string |
| Device · led_heartbeat_disabled | — | — | **Planned** (owner-requested toggle; folds into revamp) |
| Device · buzzer_mode | — | — | |
| Position · position_broadcast_secs | ● | ● | Console: free seconds + presets; App: 4 presets |
| Position · position_broadcast_smart_enabled | ● | ● | |
| Position · fixed_position | — | — | Fixed lat/lon itself is set via a position packet, not config |
| Position · gps_enabled ★ | — | — | Legacy alias of gps_mode |
| Position · gps_update_interval | — | — | |
| Position · gps_attempt_time ★ | — | — | Deprecated |
| Position · position_flags | — | — | 10 flag bits |
| Position · rx_gpio / tx_gpio / gps_en_gpio | — | — | GPS pin overrides |
| Position · broadcast_smart_minimum_distance | — | — | |
| Position · broadcast_smart_minimum_interval_secs | — | — | |
| Position · gps_mode | — | — | DISABLED / ENABLED / NOT_PRESENT |
| Power · is_power_saving | — | — | All 9 Power fields missing in both clients |
| Power · on_battery_shutdown_after_secs | — | — | |
| Power · adc_multiplier_override | — | — | |
| Power · wait_bluetooth_secs | — | — | |
| Power · sds_secs / ls_secs / min_wake_secs | — | — | Sleep timing trio |
| Power · device_battery_ina_address | — | — | |
| Power · powermon_enables | — | — | |
| Network · wifi_enabled | ● | — | Console on/off only (0.9.14 radio pair) |
| Network · wifi_ssid | R | — | Console displays joined SSID; cannot set it |
| Network · wifi_psk | — | — | → a radio can be told WiFi ON but never told which network to join |
| Network · ntp_server | — | — | |
| Network · eth_enabled | — | — | |
| Network · address_mode + ipv4_config ×4 | — | — | Static IP block |
| Network · rsyslog_server | — | — | |
| Network · enabled_protocols | — | — | |
| Network · ipv6_enabled | — | — | |
| Display · screen_on_secs | — | — | All 13 live Display fields missing in both clients. |
| Display · auto_screen_carousel_secs | — | — | (The console/app "units" pickers are client-local and |
| Display · compass_north_top / flip_screen | — | — | do NOT write the radio's display.units.) |
| Display · units / oled / displaymode | — | — | |
| Display · heading_bold / wake_on_tap_or_motion | — | — | |
| Display · compass_orientation | — | — | |
| Display · use_12h_clock / use_long_node_name / enable_message_bubbles | — | — | |
| Display · gps_format ★ | — | — | Deprecated in stock 2.7.4 |
| LoRa · region | ◐ | — | Console: recovery-only "Restore region: US" RMW — deliberately not a general setting |
| LoRa · use_preset / modem_preset | — | — | 19 of 20 LoRa fields missing in both clients |
| LoRa · bandwidth / spread_factor / coding_rate | — | — | Custom modem params |
| LoRa · hop_limit | — | — | |
| LoRa · tx_enabled / tx_power | — | — | |
| LoRa · channel_num | — | — | |
| LoRa · frequency_offset / override_frequency | — | — | |
| LoRa · override_duty_cycle | — | — | |
| LoRa · sx126x_rx_boosted_gain / pa_fan_disabled / fem_lna_mode | — | — | RF front-end trio |
| LoRa · ignore_incoming (≤3) | — | — | |
| LoRa · ignore_mqtt / config_ok_to_mqtt | — | — | |
| LoRa · serial_hal_only | — | — | |
| Bluetooth · enabled | ● | — | |
| Bluetooth · mode | — | — | RANDOM_PIN / FIXED_PIN / NO_PIN |
| Bluetooth · fixed_pin | — | — | |
| Security · public_key / private_key | — | — | Key display/regeneration is a stock client feature |
| Security · admin_key (≤3) | — | — | Prerequisite for the planned remote-admin feature |
| Security · is_managed | R | — | |
| Security · serial_enabled / debug_log_api_enabled / admin_channel_enabled | — | — | |

### ModuleConfig — all 16 sections, every field: **— / — (neither client)**

| Section | Fields (all missing) | Count |
|---|---|---|
| MQTT | enabled, address, username, password, encryption_enabled, json_enabled, tls_enabled, root, proxy_to_client_enabled, map_reporting_enabled, map_report_settings{publish_interval_secs, position_precision, should_report_location} | 13 |
| Telemetry | device_update_interval, environment_update_interval, environment_measurement_enabled, environment_screen_enabled, environment_display_fahrenheit, air_quality_enabled, air_quality_interval, power_measurement_enabled, power_update_interval, power_screen_enabled, health_measurement_enabled, health_update_interval, health_screen_enabled, device_telemetry_enabled, air_quality_screen_enabled | 15 |
| Detection sensor | enabled, minimum_broadcast_secs, state_broadcast_secs, send_bell, name, monitor_pin, detection_trigger_type, use_pullup | 8 |
| External notification | enabled, output_ms, output, active, alert_message, alert_bell, use_pwm, output_vibra, output_buzzer, alert_message_vibra, alert_message_buzzer, alert_bell_vibra, alert_bell_buzzer, nag_timeout, use_i2s_as_buzzer | 15 |
| Canned message | enabled, rotary1_enabled, inputbroker_pin_a/b/press, inputbroker_event_cw/ccw/press, updown1_enabled, allow_input_source, send_bell (+ canned texts store) | 11 |
| Store & forward | enabled, heartbeat, records, history_return_max, history_return_window, is_server | 6 |
| Range test | enabled, sender, save, clear_on_reboot | 4 |
| Serial | enabled, echo, rxd, txd, baud, timeout, mode, override_console_serial_port | 8 |
| Audio | codec2_enabled, ptt_pin, bitrate, i2s_ws, i2s_sd, i2s_din, i2s_sck | 7 |
| Remote hardware | enabled, allow_undefined_pin_access, available_pins{gpio_pin, name, type} | 2 + pins |
| Neighbor info | enabled, update_interval, transmit_over_lora | 3 |
| Ambient lighting | led_state, current, red, green, blue | 5 |
| Paxcounter | enabled, paxcounter_update_interval, wifi_threshold, ble_threshold | 4 |
| Status message | node_status | 1 |
| Traffic management | enabled, position_dedup_enabled, position_precision_bits, position_min_interval_secs, nodeinfo_direct_response, nodeinfo_direct_response_max_hops, rate_limit_enabled, rate_limit_window_secs, rate_limit_max_packets, drop_unknown_enabled, unknown_packet_threshold, exhaust_hop_telemetry, exhaust_hop_position, router_preserve_hops | 14 |
| TAK | team, role | 2 |

**Biggest missing clusters, ranked:**
1. **All of ModuleConfig (≈118 fields)** — an entire settings universe: no telemetry
   intervals, no sensors, no alerts hardware, no canned messages, no store & forward.
2. **Display (13)** — the radio's own screen (timeout, flip, carousel, clock format…)
   cannot be configured from anywhere.
3. **LoRa beyond region (19)** — no modem preset, hop limit, or TX power; antenna-swap
   safety (tx_enabled) and RF front-end options unreachable.
4. **Power (9)** — the settings that matter most for solar Sentinel / Drifter nodes
   (power saving, sleep timing, battery shutdown) don't exist in either client.
5. **Network beyond the toggle (12)** — WiFi can be switched on but never joined to a
   network (no SSID/PSK); no static IP, no NTP.
6. **Security (7)** — admin keys are the prerequisite for remote admin; also the
   managed-mode lock. Keys can't be viewed or set anywhere.

---

---

## Part 4 — Blueprint: console Settings as categories

Settings opens on a **category menu** (a list), not a scroll of cards. Each category
opens its own view. Order below is the menu order. Tags: **[have]** exists today ·
**[ADD — stock parity]** stock field we must grow · **[Outpost extra]** not stock —
ours, kept. Every radio write notes "radio reboots to apply" where stock does so.

### Basic categories

**1. Owner & identity**
- Long name / Short name (≤4) — [have]
- Status message (`node_status`) — the one-line status a node advertises — [ADD — stock parity]

**2. Device & behavior**
- Device type — Scout / Sentinel / Drifter / **ROVER** (the vehicle-dedicated type, named by the owner 2026-10-23 — CLIENT role + a vehicle position profile, replacing the working name "Nomad", which is retired) — [ADD — stock parity] *(the app has this; the console never grew it)*
- Rebroadcast mode — All / Known only / Local only / All except undecodable / Core portnums only — [ADD — stock parity]
- Node info broadcast interval — [ADD — stock parity]
- **Heartbeat LED** — off toggle (`led_heartbeat_disabled`) — [ADD — stock parity] *(owner-requested; folds in here from the Sensors plan)*
- Buzzer mode — [ADD — stock parity]
- Double-tap = button press; Disable triple-click GPS toggle — [ADD — stock parity]

**3. Channels**
- Channel table (read-only: slot, name, role, key length) — [have]
- Disable a secondary channel — [have]
- Full channel management (create/share/keys) stays on the Convoys tab; this category links there — [Outpost extra]

**4. Position & GPS**
- Broadcast interval (seconds + Low-profile / Standard presets) — [have]
- Smart position on/off — [have]
- Smart thresholds: minimum distance, minimum interval — [ADD — stock parity]
- GPS mode (Enabled / Disabled / Not present) — [ADD — stock parity]
- GPS update interval — [ADD — stock parity]
- Fixed position (use a set location; coordinates ride the position packet) — [ADD — stock parity]

**5. Connectivity**
- Bluetooth on/off — [have]
- Bluetooth pairing mode (Random PIN / Fixed PIN / No PIN) + fixed PIN — [ADD — stock parity]
- WiFi on/off — [have]
- WiFi network: SSID + password (join a network, not just toggle) — [ADD — stock parity]
- NTP server — [ADD — stock parity]

**6. Power & battery**
- Power saving mode — [ADD — stock parity]
- Shutdown after power loss (seconds) — [ADD — stock parity]
- Bluetooth wait before sleep (seconds) — [ADD — stock parity]
*(the whole category is new; it is the Sentinel/Drifter survival kit)*

**7. Display & units**
- Console distance units mi/km (client-local) — [have] [Outpost extra]
- Radio screen: screen-on time, auto-carousel, flip screen, compass north-on-top, display units, heading bold, wake on tap/motion, 12-hour clock, long node names, message bubbles — [ADD — stock parity]

**8. Sensors & IoT** — *(the planned Sensors subsection lands here, folded into the revamp)*
- Telemetry — device metrics: update interval + on/off — [ADD — stock parity]
- Telemetry — environment: measurement on/off, sensor screen, °F/°C, update interval — [ADD — stock parity] *(note: this firmware's proto has NO environment sensor-type field — type is firmware auto-detect; the earlier plan's "sensor type" item is void)*
- Telemetry — air quality / power measurement / health: enable + interval + screen, each — [ADD — stock parity]
- Detection sensor: enable, sensor name, monitor pin, trigger type, pull-up, min broadcast, state broadcast, send bell — [ADD — stock parity]
- Paxcounter: enable, interval, Wi-Fi/BLE count thresholds — [ADD — stock parity]

**9. Alerts & outputs** *(radio hardware alerts — distinct from client notifications)*
- External notification: enable, output pin + duration + active level, alert on message / on bell, vibra & buzzer outs + their alert toggles, nag timeout, PWM, I2S-as-buzzer — [ADD — stock parity]
- Ambient lighting: LED on/off, brightness current, RGB — [ADD — stock parity]

**10. Messages & storage**
- Canned messages: enable, input source, send bell, rotary/up-down encoders + pins + events, **and the canned texts editor** (separate device store) — [ADD — stock parity]
- Store & forward: enable, server mode, heartbeat, records, history return max/window — [ADD — stock parity]

**11. Gateway & MQTT** — *(the planned MQTT card lands here)*
- MQTT: enable, broker address, username, password, root topic — [ADD — stock parity] *(with the planned UI caveat: bridged traffic leaves the mesh; credentials readable by anyone with radio admin)*
- MQTT options: encryption, JSON, TLS, proxy-to-client — [ADD — stock parity]
- Map reporting: enable + publish interval + position precision + report location — [ADD — stock parity]
- LoRa MQTT flags: ignore MQTT-sourced packets / mark packets OK-to-MQTT — [ADD — stock parity]

**12. Neighbors & mesh**
- Neighbor info: enable, update interval, transmit over LoRa — [ADD — stock parity]
- Range test: enable, sender interval, save, clear on reboot — [ADD — stock parity]

**13. Node actions & backup**
- Reboot node — [have]
- Backup & restore (encrypted export/import, re-provision) — link to the Backup tab — [have] [Outpost extra]
- Firmware flashing — link to the Firmware tab — [have] [Outpost extra]

**14. Danger zone** *(kept visible and guarded — destructive, not merely technical; two-click arm/fire stays)*
- Delete node database — [have]
- Factory reset device — [have]

**15. About** — console version, manual pointer — [have] [Outpost extra]

### 16. ADVANCED SETTINGS (bottom of the menu, its own submenu)

| Advanced group | Fields | Why it lives here |
|---|---|---|
| LoRa — deep RF | modem preset list + custom bandwidth / spread factor / coding rate; hop limit; TX power & TX enable; channel number; frequency offset & override frequency; duty-cycle override; RX boosted gain; PA fan disable; FEM LNA mode; ignore-incoming list (≤3); serial HAL only | Wrong values silently break mesh compatibility or RF legality; needs RF literacy, not field judgment |
| Region recovery | Restore region: US — [have] | Recovery tooling for a wiped radio, not a setting (region stays un-editable by design, regulatory) |
| Security & keys | public/private key view, admin keys (≤3), managed mode, serial console enable, debug-log-over-API, legacy admin channel | Key material and lockout risk; admin keys also gate the planned remote-admin feature |
| Network — infrastructure | Ethernet enable, address mode + static IPv4 (IP/gateway/subnet/DNS), rsyslog server, enabled protocols, IPv6 | Fixed-infrastructure addressing; field nodes live on DHCP (basics are in Connectivity) |
| Device — hardware pins | button GPIO, buzzer GPIO, timezone string (tzdef) | Board-level definitions; a wrong button pin can strand the device's only control |
| Position — hardware & flags | GPS RX/TX/EN pins; position flags bitfield (altitude, DOP, heading, speed…) | Pin overrides are board surgery; flags tune packet contents niche-ly |
| Power — deep sleep | light-sleep / super-deep-sleep / min-wake seconds; ADC multiplier override; INA battery address; powermon enables | Sleep-state machinery — a bad value can make a node unreachable for very long stretches; electrical calibration values |
| Display — hardware fit | OLED type, display mode, compass orientation | Panel-specific fit; wrong values garble the screen |
| Modules — wired integrations | Serial (8), Audio/Codec2 (7), Remote hardware (pins), Traffic management (14), TAK team/role | Peripheral/developer modules for wired rigs and integrations, not radio-in-hand settings; traffic management can also starve mesh traffic if mis-set |

---

## Part 5 — App SETUP: parallel mapping (shorter)

Same category names wherever the content is the same, so the two clients teach one
mental model. SETUP becomes a category list; today's sections fold in as follows:

| App category | Contents | Change |
|---|---|---|
| CONNECT | Transport BLE/Wi-Fi, scan, Wi-Fi target, recents | [Outpost extra] stays first — it is how you reach a radio at all, not a radio setting |
| PROFILE & FRIENDS | Profile summary/open, friend requests, friends list | [Outpost extra] unchanged, grouped |
| OWNER & IDENTITY | Owner long/short (**with the LONG NAME / SHORT NAME field labels** — the 2026-10-22 clarity fix lands here) + status message [ADD] | [have] + [ADD] |
| DEVICE & BEHAVIOR | Node Role (Scout/Sentinel/Drifter + the approved explainer line: "A radio mounted in a vehicle is still a Scout…") [have]; heartbeat LED, rebroadcast, node-info interval [ADD]; full 13-role list → Advanced | [have] + [ADD] |
| POSITION & GPS | Interval presets + smart [have]; smart thresholds, GPS mode/interval, fixed position [ADD] | [have] + [ADD] |
| CONNECTIVITY | Bluetooth/WiFi toggles [ADD — console parity], pairing, SSID/PSK [ADD] | new on phone |
| POWER & BATTERY | As console cat. 6 | [ADD] |
| DISPLAY & UNITS | App units + night mode [have, app-local] + radio screen settings [ADD] | [have] + [ADD] |
| SENSORS & IOT / ALERTS & OUTPUTS / MESSAGES & STORAGE / GATEWAY & MQTT / NEIGHBORS & MESH | Module categories mirroring console cats. 8–12 | [ADD] — the phone currently has zero module settings |
| NOTIFICATIONS | The app-local notification matrix | [Outpost extra] unchanged — it configures the phone, not the radio |
| NODES & DATA | Stale threshold, forget stale, hidden nodes [have, app-local]; Backup & Data (tool) | [Outpost extra] |
| TOOLS | Radio Log, Traceroute, Field Guide, Almanac, Trip Log, Backup & Data, User Manual | [Outpost extra] unchanged |
| NODE ACTIONS | Reboot radio [have]; Channels view moves under a CHANNELS category [have, read-only] | [have] |
| DANGER ZONE | Nodedb reset, factory reset [have] | unchanged, guarded |
| ABOUT | Build/version lines [have] | unchanged |
| ADVANCED SETTINGS | Mirrors console Part 4 §16 (incl. raw role list, LoRa deep RF, security & keys) | [ADD] — note: no region restore on the phone (console-only recovery by design) |

---

## Part 6 — Implementation notes (for whoever builds this)

1. **Full-section read-modify-write is the enabling work.** Stock `set_config` /
   `set_module_config` replace a whole section. Today's 1–2-field writes are only
   safe because the untouched fields sit at proto defaults on most nodes (Bluetooth
   mode/PIN are 0-defaults; position GPS fields are 0). Widening any editor without
   a full-section store will silently zero its sibling fields. The console already
   keeps the raw LoRa section bytes for the region RMW — generalize that: keep raw +
   decoded copies of **all 8 config and 16 module sections**, edit fields, re-encode
   the whole section on save.
2. **Module-config plumbing doesn't exist yet.** Neither client requests or decodes
   module configs today (the console decodes only Config sections from the config
   stream; the app doesn't even prefill position — "radio doesn't report it" is
   written in its UI). Both need the module-config fetch + decode before any
   Sensors/MQTT/alerts UI can prefill honestly.
3. **Fresh-read discipline** (console 0.9.14 pattern) should generalize: controls
   disabled until their section has actually been read this session; a change takes
   a fresh read first and aborts if the section never arrives.
4. **Reboot semantics:** most section writes reboot the radio on stock firmware.
   Every category view needs the "saving… radio reboots, reconnect in ~15 s" state,
   like Connectivity has today.
5. **Scope of writes:** all of the above is local admin of the connected radio
   (self node). Remote admin of other nodes is the separate planned feature that
   Security's admin keys (Advanced) unblocks.
6. **Suggested build order:** (a) section store + category shell; (b) Device &
   behavior (incl. heartbeat LED), Sensors & IoT, Power, Display — the promised and
   highest-value categories; (c) Connectivity completion (SSID/PSK), Messages &
   storage, Neighbors; (d) Gateway & MQTT (its own careful credentials pass, per the
   existing plan); (e) Advanced groups last.
