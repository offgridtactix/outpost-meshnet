-- Axon Signal Watch -- Outpost Expansion App (Sandbox API 2)
-- Body-camera presence detection, v1.0.0: watches for Bluetooth
-- advertisements associated with the Axon Signal ecosystem (body
-- cameras and conducted-energy weapons) and notes when one is
-- talking nearby.
--
-- It detects a radio signature, when that radio is talking, at
-- Bluetooth range only -- tens of meters, the BLE horizon,
-- nothing more. There is deliberately no map layer: the wearer
-- moves, and a fixed point would lie; the surface is this app's
-- Alert Log plus a quiet notification (below).
--
-- Detection discipline (ALPR-ALERTS-SPEC 9.3): a detection needs
-- at least TWO independent signal families on the SAME advertiser
-- inside one scan window, RSSI at or above -75 dBm, and a match
-- in 2 of 3 consecutive windows. The sandbox surface (spec 8)
-- never hands this app a raw Bluetooth address: only the OUI
-- prefix, a host-salted address hash (used here only to follow
-- one advertiser across windows -- never shown, never logged),
-- the advertised service UUIDs, and manufacturer summaries
-- (company id + length + pattern digest). Detection history
-- stays on this phone (spec 12); nothing about it is sent
-- anywhere.
--
-- VALIDATION STATE: the field-validation gate (spec 9.2) has NOT
-- been run. No validated Axon signatures exist, so the pack
-- below carries zero rules and this app makes no detections.
-- Signatures ship as data (spec 9.3): when a validated pack is
-- published, its rules land in AXON_PACK.rules -- a rule is
-- { oui = {...}, uuids = {...}, mfr = {{company=, len=,
-- digest=}, ...}, min_families = 2 } -- and the engine arms
-- unchanged. Candidate entries are never matched against.
--
-- This app is standalone (owner's correction, 2026-11-19): the
-- module briefly shipped inside Flock Off 1.2.0 and moved out to
-- its own app; Flock Off is camera-only again.
--
-- Screens: Status / Settings / Alert Log / About.
--
-- Written to the API-1 common subset (no //, no bitwise ops, no
-- goto), like every catalog app.

local view = "main"   -- main | settings | log | about
local notice = nil    -- one-line outcome of the last action

local draw_main, draw_settings, draw_log, draw_about  -- fwd decls

-- --- small helpers ----------------------------------------------------

local MONTHS = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                 "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" }

-- Civil date from epoch seconds (Hinnant's algorithm), for the
-- log stamps the host hands us as epochs.
local function fmt_date(epoch)
  if epoch == nil then return "" end
  local days = math.floor(epoch / 86400)
  local z = days + 719468
  local era = math.floor(z / 146097)
  local doe = z - era * 146097
  local yoe = math.floor((doe - math.floor(doe / 1460)
    + math.floor(doe / 36524) - math.floor(doe / 146096)) / 365)
  local y = yoe + era * 400
  local doy = doe - (365 * yoe + math.floor(yoe / 4)
    - math.floor(yoe / 100))
  local mp = math.floor((5 * doy + 2) / 153)
  local d = doy - math.floor((153 * mp + 2) / 5) + 1
  local m = mp + (mp < 10 and 3 or -9)
  if m <= 2 then y = y + 1 end
  return string.format("%s %d, %d", MONTHS[m], d, y)
end

local function goto_view(v)
  view = v
  store.set("view", v)
  if v == "settings" then draw_settings()
  elseif v == "log" then draw_log()
  elseif v == "about" then draw_about()
  else draw_main() end
end

local function head(sub)
  ui.clear("#0a0a0a")
  ui.title("Axon Signal Watch")
  if sub ~= nil then
    ui.text(8, 14, sub, { color = "amber" })
  end
  if notice ~= nil then
    ui.status(notice)
  else
    ui.status("")
  end
end

-- --- Axon Signal presence engine (spec 14.1 / 9.3) --------------------

local AXON_PACK = {
  id = "sig-axon", version = "2026-11-19",
  status = "unvalidated",       -- the gate has not been run
  validation_gate = "not-run",
  rules = {},                   -- validated rules only; empty today
  candidates = {},              -- unvalidated; never matched
}

local AXON_RSSI_MIN = -75       -- spec 9.3 presence threshold
local AXON_COOLDOWN_S = 3600    -- 1 h per advertiser (as spec 9.3)

local axon_on = store.get("axon_on") == true
local axon_notify = store.get("axon_notify") ~= false  -- default ON
local axon_sound = store.get("axon_sound") == true     -- default OFF
local axon_handle = nil
local axon_track = {}  -- id_hash -> { p1=, p2=, fired_at= }

local function axon_save()
  store.set("axon_on", axon_on)
  store.set("axon_notify", axon_notify)
  store.set("axon_sound", axon_sound)
end

-- The spec 8 scan surface, present only on a host that ships it.
local function axon_scan_surface()
  return type(ble) == "table" and ble.scan ~= nil
    and ble.stop ~= nil and ble.state ~= nil
end

local function axon_armed()
  return axon_on and AXON_PACK.status == "validated"
    and #AXON_PACK.rules > 0 and axon_scan_surface()
end

local function axon_state_line()
  if not axon_on then return "Axon Signal: Off" end
  if AXON_PACK.status ~= "validated" or #AXON_PACK.rules == 0 then
    return "Axon Signal: On - validation pending"
  end
  if not axon_scan_surface() then
    return "Axon Signal: On - no scan surface"
  end
  return "Axon Signal: Watching"
end

local function axon_lower(s)
  return string.lower(tostring(s or ""))
end

-- One advertiser record against the validated rules. Returns the
-- matched rule, or nil. Signal families are counted independently
-- (OUI / service UUIDs / manufacturer structure), and the RSSI
-- floor is part of a match (spec 9.3).
local function axon_match(rec)
  if rec == nil or rec.id_hash == nil then return nil end
  if (rec.rssi or -999) < AXON_RSSI_MIN then return nil end
  for r = 1, #AXON_PACK.rules do
    local rule = AXON_PACK.rules[r]
    local fams = 0
    if rule.oui ~= nil and rec.oui ~= nil then
      for i = 1, #rule.oui do
        if axon_lower(rule.oui[i]) == axon_lower(rec.oui) then
          fams = fams + 1
          break
        end
      end
    end
    if rule.uuids ~= nil and rec.uuids ~= nil then
      local hit = false
      for i = 1, #rule.uuids do
        for j = 1, #rec.uuids do
          if axon_lower(rule.uuids[i]) == axon_lower(rec.uuids[j])
          then hit = true break end
        end
        if hit then break end
      end
      if hit then fams = fams + 1 end
    end
    if rule.mfr ~= nil and rec.mfr ~= nil then
      local hit = false
      for i = 1, #rule.mfr do
        for j = 1, #rec.mfr do
          local want, got = rule.mfr[i], rec.mfr[j]
          if want.company == got.company and want.len == got.len
            and (want.digest == nil or got.digest == nil
              or axon_lower(want.digest) == axon_lower(got.digest))
          then hit = true break end
        end
        if hit then break end
      end
      if hit then fams = fams + 1 end
    end
    if fams >= (rule.min_families or 2) then return rule end
  end
  return nil
end

-- Detection history, on-device only: newest first, stored as
-- "epoch|rssi;epoch|rssi" in one store value. No advertiser
-- identity is ever recorded -- a detection is a time and a
-- signal strength, nothing else (spec 12 / 14.1).
local function axon_events()
  local out = {}
  local s = store.get("axon_events")
  if s == nil or s == "" then return out end
  for rec in string.gmatch(s, "[^;]+") do
    local t, r = string.match(rec, "^(%d+)|(-?%d+)$")
    if t ~= nil then
      out[#out + 1] = { t = tonumber(t), rssi = tonumber(r) }
    end
  end
  return out
end

local function axon_record_event(rssi)
  local now = math.floor(time.now())
  local s = string.format("%d|%d", now, math.floor(rssi or 0))
  local prev = store.get("axon_events")
  if prev ~= nil and prev ~= "" then s = s .. ";" .. prev end
  local kept, n = {}, 0
  for rec in string.gmatch(s, "[^;]+") do
    n = n + 1
    if n <= 30 then kept[#kept + 1] = rec end
  end
  store.set("axon_events", table.concat(kept, ";"))
  store.set("axon_last_event", now)
end

-- One scan window (spec 8): score every tracked advertiser --
-- present and matching, present and not, or absent (a miss) --
-- and fire when the sliding 3-window count reaches 2 (spec 9.3).
local function axon_on_window(results)
  local now = time.now()
  local outcome, best = {}, {}
  for i = 1, #(results or {}) do
    local rec = results[i]
    if rec ~= nil and rec.id_hash ~= nil then
      local m = axon_match(rec) ~= nil
      outcome[rec.id_hash] = (outcome[rec.id_hash] or false) or m
      if m and (best[rec.id_hash] == nil
        or (rec.rssi or -999) > best[rec.id_hash]) then
        best[rec.id_hash] = rec.rssi
      end
    end
  end
  local ids = {}
  for id in pairs(axon_track) do ids[#ids + 1] = id end
  for i = 1, #ids do
    if outcome[ids[i]] == nil then outcome[ids[i]] = false end
  end
  for id, hit in pairs(outcome) do
    local tr = axon_track[id]
    if tr == nil then
      tr = { p1 = false, p2 = false, fired_at = 0 }
      axon_track[id] = tr
    end
    local hits = (hit and 1 or 0) + (tr.p1 and 1 or 0)
      + (tr.p2 and 1 or 0)
    tr.p2 = tr.p1
    tr.p1 = hit
    if hits >= 2 and now - (tr.fired_at or 0) >= AXON_COOLDOWN_S
    then
      tr.fired_at = now
      axon_record_event(best[id] or AXON_RSSI_MIN)
      notice = "Axon Signal Detected Nearby"
      -- The quiet notification (spec 14.1): exact text above,
      -- sound OFF unless the user turns it on. This host build
      -- exposes no notification call to expansion apps, so the
      -- in-app log entry is the surface that exists today;
      -- axon_notify / axon_sound carry the user's choice for
      -- the host surface when it ships.
      if view == "log" then draw_log()
      elseif view == "main" then draw_main() end
    end
  end
  -- Forget advertisers silent a full cycle and out of cooldown.
  for i = 1, #ids do
    local tr = axon_track[ids[i]]
    if tr ~= nil and outcome[ids[i]] == false
      and not tr.p1 and not tr.p2
      and now - (tr.fired_at or 0) >= AXON_COOLDOWN_S then
      axon_track[ids[i]] = nil
    end
  end
end

local function axon_stop()
  if axon_handle ~= nil and axon_scan_surface() then
    ble.stop(axon_handle)
  end
  axon_handle = nil
end

-- Register the scan interest (spec 8: 3 s window every 30 s,
-- background-permitted, host duty-capped). A no-op until there
-- are validated signatures to match and a host surface to run
-- on -- by design, not by omission.
local function axon_start()
  axon_stop()
  if not axon_armed() then return end
  local h = ble.scan({ window_ms = 3000, every_ms = 30000,
    background = true }, axon_on_window)
  if h ~= nil then
    axon_handle = h
  else
    notice = "Axon Signal scan could not start."
  end
end

-- --- Status ---------------------------------------------------------------

draw_main = function()
  view = "main"
  head(nil)
  local y = 36
  ui.text(8, y, axon_state_line(), { color = "amber" })
  y = y + 26
  ui.text(8, y, "Signature pack: " .. AXON_PACK.id .. " " ..
    AXON_PACK.version, { color = "dim" })
  ui.text(8, y + 18, "Validation gate: NOT RUN", { color = "dim" })
  ui.text(8, y + 36, "Validated signatures: " ..
    #AXON_PACK.rules, { color = "dim" })
  y = y + 62
  if AXON_PACK.status ~= "validated" or #AXON_PACK.rules == 0 then
    ui.text(8, y, "No validated signatures are published,", {})
    ui.text(8, y + 18, "so this app makes no detections yet.", {})
    y = y + 44
  end
  if not axon_scan_surface() then
    ui.text(8, y, "This host build has no Bluetooth scan", { color = "dim" })
    ui.text(8, y + 18, "surface for expansion apps yet.", { color = "dim" })
    y = y + 44
  end
  ui.text(8, y, "Detections on this phone: " ..
    #axon_events(), {})
  y = y + 30
  ui.button("Settings", { on_tap = function() goto_view("settings") end })
  ui.button("Alert Log", { on_tap = function() goto_view("log") end })
  ui.button("About", { on_tap = function() goto_view("about") end })
end

-- --- Settings ---------------------------------------------------------------

draw_settings = function()
  view = "settings"
  head("Settings")
  local y = 40
  ui.text(8, y, axon_state_line(), { color = "amber" })
  y = y + 26
  ui.button("Axon Signal: " .. (axon_on and "ON" or "OFF"),
    { on_tap = function()
      axon_on = not axon_on
      axon_save()
      if axon_on then axon_start() else axon_stop() end
      notice = axon_on and "Axon Signal on." or "Axon Signal off."
      draw_settings()
    end })
  ui.button("Quiet Notification: " ..
    (axon_notify and "ON" or "OFF"), { on_tap = function()
      axon_notify = not axon_notify
      axon_save()
      draw_settings()
    end })
  ui.button("Notification Sound: " ..
    (axon_sound and "ON" or "OFF"), { on_tap = function()
      axon_sound = not axon_sound
      axon_save()
      draw_settings()
    end })
  ui.text(8, y, "SIGNATURE PACK", { color = "amber" })
  y = y + 22
  ui.text(8, y, "Pack: " .. AXON_PACK.id .. " " ..
    AXON_PACK.version, { color = "dim" })
  ui.text(8, y + 18, "Status: UNVALIDATED - the field-", { color = "dim" })
  ui.text(8, y + 36, "validation gate (spec 9.2) has not", { color = "dim" })
  ui.text(8, y + 54, "been run, and no signature in the", { color = "dim" })
  ui.text(8, y + 72, "pack is asserted. Candidate entries", { color = "dim" })
  ui.text(8, y + 90, "are never matched against.", { color = "dim" })
  y = y + 116
  ui.button("Back", { on_tap = function() goto_view("main") end })
end

-- --- Alert Log ----------------------------------------------------------------

draw_log = function()
  view = "log"
  head("Alert Log")
  local ev = axon_events()
  if #ev == 0 then
    ui.text(8, 40, "No detections yet. When a validated", { color = "dim" })
    ui.text(8, 58, "signature matches nearby, it will", { color = "dim" })
    ui.text(8, 76, "be listed here.", { color = "dim" })
    ui.text(8, 102, "This log lives only on this phone.", { color = "dim" })
  else
    local items = {}
    for i = 1, #ev do
      items[#items + 1] = fmt_date(ev[i].t) ..
        "  Axon Signal Detected Nearby"
      if #items >= 20 then break end
    end
    -- The log's nature, stated on the screen.
    items[#items + 1] = "This log lives only on this phone."
    ui.list(items)
  end
  ui.button("Back", { on_tap = function() goto_view("main") end })
end

-- --- About --------------------------------------------------------------------

draw_about = function()
  view = "about"
  head("About")
  local y = 40
  ui.text(8, y, "ABOUT AXON SIGNAL WATCH", { color = "amber" })
  ui.text(8, y + 22, "Axon Signal Watch watches for", { color = "dim" })
  ui.text(8, y + 40, "Bluetooth advertisements associated", { color = "dim" })
  ui.text(8, y + 58, "with the Axon Signal ecosystem -", { color = "dim" })
  ui.text(8, y + 76, "body cameras and conducted-energy", { color = "dim" })
  ui.text(8, y + 94, "weapons. It detects a radio", { color = "dim" })
  ui.text(8, y + 112, "signature, when that radio is", { color = "dim" })
  ui.text(8, y + 130, "talking, at Bluetooth range only:", { color = "dim" })
  ui.text(8, y + 148, "tens of meters, nothing more.", { color = "dim" })
  ui.text(8, y + 174, "Honest limits:", { color = "dim" })
  ui.text(8, y + 192, "Paired or docked devices advertise", { color = "dim" })
  ui.text(8, y + 210, "less or not at all.", { color = "dim" })
  ui.text(8, y + 228, "Advertisement behavior varies by", { color = "dim" })
  ui.text(8, y + 246, "model and firmware.", { color = "dim" })
  ui.text(8, y + 264, "Detection is probabilistic, never", { color = "dim" })
  ui.text(8, y + 282, "a guarantee.", { color = "dim" })
  ui.text(8, y + 300, "No detection never means no", { color = "dim" })
  ui.text(8, y + 318, "presence.", { color = "dim" })
  ui.text(8, y + 344, "Validation status: the field-", { color = "dim" })
  ui.text(8, y + 362, "validation gate has NOT been run.", { color = "dim" })
  ui.text(8, y + 380, "No validated signatures are", { color = "dim" })
  ui.text(8, y + 398, "published, so this app makes no", { color = "dim" })
  ui.text(8, y + 416, "detections yet.", { color = "dim" })
  ui.text(8, y + 442, "Detections are recorded in the Alert", { color = "dim" })
  ui.text(8, y + 460, "Log on this phone only. No raw", { color = "dim" })
  ui.text(8, y + 478, "Bluetooth addresses are shown or", { color = "dim" })
  ui.text(8, y + 496, "stored, and nothing is sent over", { color = "dim" })
  ui.text(8, y + 514, "the mesh.", { color = "dim" })
  ui.button("Back", { on_tap = function() goto_view("main") end })
end

-- --- boot -------------------------------------------------------------------

-- Arm the scan interest if the watch is on. With the validation
-- gate not run there are no validated rules, so this is a no-op
-- today by design (see the header).
axon_start()

-- Reopen where the user left it.
local v = store.get("view")
if v == "settings" then draw_settings()
elseif v == "log" then draw_log()
elseif v == "about" then draw_about()
else draw_main() end
