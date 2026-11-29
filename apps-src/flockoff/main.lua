-- Flock Off -- Outpost Expansion App (Sandbox API 2)
-- ALPR camera awareness: map layer (v1a) plus proximity
-- alerts (v1b). Alerts are HOST-MEDIATED (spec 6): this app hands
-- the host a pure-data registration (radius, gates, cooldown,
-- sound) and the host evaluates it natively against the phone's
-- own fixes and posts the notification itself -- no Lua runs in
-- the background, ever. alert.on_alert below is a delivery
-- receipt for the log screen, not the alert path.
--
-- The camera dataset is a host datapack (family "alpr"): the app
-- never touches the network itself (the sandbox has none to give);
-- it asks the host to download/verify/install packs, and the host
-- renders the layer. Mutes and marks are host-stored, on-device
-- only (spec 12): nothing about location, mutes, marks, alerts,
-- or this log ever leaves the phone, except a marks export the
-- user shares by hand from Settings.
--
-- Screens (spec 10): Status / Camera Data / Settings / Alert Log.
-- The log lists alerts beside mute and mark events.
--
-- 1.2.1: the Axon Signal presence module that briefly shipped
-- inside 1.2.0 moves out to its own app, Axon Signal Watch
-- (owner's correction, 2026-11-19). This app is camera-only
-- again -- the 1.1.2 feature set, unchanged.
--
-- Written to the API-1 common subset (no //, no bitwise ops, no
-- goto), like every catalog app.

local LAYER = "cameras"
local FAMILY = "alpr"

local view = "status"   -- status | data | settings | log
local notice = nil      -- one-line outcome of the last action

local draw_status, draw_data, draw_settings, draw_log  -- fwd decls

-- --- alert settings (spec 7.3/7.4 defaults; persisted per user) --------

local COOLDOWN_S = 43200        -- 12 h per camera (spec 7.4)
local DIST_PRESETS = { 150, 300, 500, 1000 }
local SPEED_PRESETS = { 0, 3, 5, 10 }

local alerts_on = store.get("alerts_on") == true
local radius = tonumber(store.get("radius")) or 300
local gate = store.get("gate") ~= false          -- heading gate, default ON
local minspeed = tonumber(store.get("minspeed")) or 3
local sound = store.get("sound") ~= false        -- default ON

local function save_settings()
  store.set("alerts_on", alerts_on)
  store.set("radius", radius)
  store.set("gate", gate)
  store.set("minspeed", minspeed)
  store.set("sound", sound)
end

-- Hand the host the current policy (or stop the watch). Returns
-- alert.register's result: true, or nil + an error string.
local function apply_alerts()
  if not alerts_on then
    alert.unregister()
    return true
  end
  return alert.register({
    radius_m = radius, heading_gate = gate,
    min_speed_ms = minspeed, cooldown_s = COOLDOWN_S, sound = sound })
end

local function alert_state()
  return alert.state()
end

-- --- small helpers ----------------------------------------------------

local MONTHS = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                 "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" }

-- Civil date from epoch seconds (Hinnant's algorithm), for the
-- pack dates and log stamps the host hands us as epochs.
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

local function fmt_int(n)
  local s = string.format("%d", math.floor(n or 0))
  local out = ""
  while #s > 3 do
    out = "," .. string.sub(s, -3) .. out
    s = string.sub(s, 1, -4)
  end
  return s .. out
end

local function region_of(name)
  -- "ALPR Cameras — New York" -> "New York"; anything else as-is.
  local i = string.find(name, "—", 1, true)
  if i ~= nil then return string.sub(name, i + 3) end
  return name
end

-- --- display units (1.1.1) ---------------------------------------------
-- Distances are stored and registered in meters, always. What the
-- user SEES follows the app's Display & Units choice, which the
-- host reports as alert.state().units ("metric" / "imperial").
-- Imperial renders feet under a mile and miles at/above it, at the
-- same 2-significant-figure rounding as the host's notification
-- formatter (mirrored here for the settings screens). Switching
-- units never touches the stored radius, so the physical alert
-- distance is unchanged and no reinstall is needed.

local FT_PER_M = 3.28084
local M_PER_MI = 1609.34
local DIST_PRESETS_FT = { 500, 1000, 1500, 3000 }

local function fmt_dist(m, u)
  if u ~= "imperial" then
    if m >= 1000 then
      local km = math.floor(m / 100 + 0.5) / 10
      if km == math.floor(km) then
        return string.format("%d km", math.floor(km))
      end
      return string.format("%.1f km", km)
    end
    local r
    if m >= 100 then r = math.floor(m / 10 + 0.5) * 10
    else r = math.floor(m + 0.5) end
    return string.format("%d m", r)
  end
  local ft = m * FT_PER_M
  if ft < 5280 then
    local r
    if ft >= 100 then r = math.floor(ft / 10 + 0.5) * 10
    else r = math.floor(ft + 0.5) end
    return fmt_int(r) .. " ft"
  end
  local mi = math.floor(m / M_PER_MI * 10 + 0.5) / 10
  if mi == math.floor(mi) then
    return string.format("%d mi", math.floor(mi))
  end
  return string.format("%.1f mi", mi)
end

local function goto_view(v)
  view = v
  store.set("view", v)
  if v == "status" then draw_status()
  elseif v == "data" then draw_data()
  elseif v == "settings" then draw_settings()
  else draw_log() end
end

local function head(sub)
  ui.clear("#0a0a0a")
  ui.title("Flock Off")
  if sub ~= nil then
    ui.text(8, 14, sub, { color = "amber" })
  end
  if notice ~= nil then
    ui.status(notice)
  else
    ui.status("")
  end
end

-- The downloaded pack (first in family order), or nil.
local function downloaded_pack()
  local packs = map.datapacks(FAMILY)
  for i = 1, #packs do
    if packs[i].state ~= "none" then return packs[i] end
  end
  return nil
end

-- Alerts recorded in the host log since local midnight (spec 10:
-- the Status screen's count for today). Local midnight is derived
-- from the wall clock the host reports -- now minus the local
-- time-of-day.
local function alerts_today()
  local loc = time["local"]() -- bracket form: "local" is a reserved word
  local start = math.floor(time.now()) -
    (loc.h * 3600 + loc.m * 60 + loc.s)
  local n = 0
  local lines = map.log()
  for i = 1, #lines do
    local ln = lines[i]
    if ln.t >= start and
        (string.sub(ln.text, 1, 17) == "ALPR Camera Ahead" or
         string.match(ln.text, "^%d+ ALPR Cameras Ahead") ~= nil) then
      n = n + 1
    end
  end
  return n
end

-- --- Status (spec 10) ---------------------------------------------------

draw_status = function()
  view = "status"
  head(nil)
  local st = alert_state()
  local p = downloaded_pack()
  local state_line
  if st.registered then
    state_line = "Tracking: Alerts On"
  elseif p ~= nil then
    state_line = "Tracking: Alerts Off"
  else
    state_line = "Tracking: Map Only"
  end
  ui.text(8, 36, state_line, { color = "amber" })
  local y = 62
  if p == nil then
    ui.text(8, y, "Camera Data: Not downloaded", {})
    ui.text(8, y + 22, "Download your state's pack once and", { color = "dim" })
    ui.text(8, y + 40, "the cameras show on the map, offline.", { color = "dim" })
    y = y + 62
    ui.button("Get Camera Data", { on_tap = function()
      map.open_packs(FAMILY)
    end })
  else
    ui.text(8, y, "Camera Data: " .. region_of(p.name), {})
    ui.text(8, y + 22, fmt_date(p.date) .. " · " ..
      fmt_int(p.cameras) .. " cameras", { color = "dim" })
    y = y + 44
    if p.update then
      ui.text(8, y, "Update available", { color = "amber" })
      y = y + 22
      ui.button("Update Camera Data", { on_tap = function()
        notice = "Downloading…"
        draw_status()
        map.download_pack(p.id, function(ok, err)
          if ok then notice = "Camera data updated."
          else notice = "Update failed: " .. tostring(err) end
          draw_status()
        end)
      end })
    end
  end
  ui.text(8, y, "Alerts today: " .. alerts_today(), {})
  y = y + 22
  local fix = pos.get()
  if fix ~= nil and fix.fix then
    ui.text(8, y, "Position: fix ready", { color = "dim" })
  else
    ui.text(8, y, "Position: no fix yet", { color = "dim" })
  end
  y = y + 22
  if st.registered and st.permission == "foreground" then
    -- Spec 11 degraded-state line (breaks are presentation only).
    ui.text(8, y, "Alerts work only while Outpost is open.", { color = "amber" })
    ui.text(8, y + 18, "Android needs \"Allow all the time\" location", { color = "dim" })
    ui.text(8, y + 36, "access for warnings with the screen off.", { color = "dim" })
    y = y + 54
  end
  ui.button("Open Map", { on_tap = function()
    local f = map.my_fix()
    if f ~= nil then map.focus(f.lat, f.lon)
    else map.focus() end
  end })
  ui.button("Camera Data", { on_tap = function() goto_view("data") end })
  ui.button("Settings", { on_tap = function() goto_view("settings") end })
  ui.button("Alert Log", { on_tap = function() goto_view("log") end })
end

-- --- Camera Data (spec 10) ----------------------------------------------

local function attribution(y)
  -- Spec 11, verbatim (line breaks are canvas presentation only).
  ui.text(8, y, "Camera data © OpenStreetMap", { color = "dim" })
  ui.text(8, y + 18, "contributors, via the DeFlock project.", { color = "dim" })
  ui.text(8, y + 36, "Licensed under the Open Database", { color = "dim" })
  ui.text(8, y + 54, "License (ODbL).", { color = "dim" })
end

draw_data = function()
  view = "data"
  head("Camera Data")
  local packs = map.datapacks(FAMILY)
  local y = 40
  if #packs == 0 then
    ui.text(8, y, "No packs loaded in the catalog yet.", { color = "dim" })
    y = y + 24
  end
  for i = 1, #packs do
    local p = packs[i]
    ui.text(8, y, p.name, {})
    local line
    if p.state == "none" then
      line = "Not downloaded"
    elseif p.state == "update" then
      line = "Update available"
    else
      line = "Downloaded · " .. fmt_date(p.date) .. " · " ..
        fmt_int(p.cameras) .. " cameras"
    end
    ui.text(8, y + 20, line, { color = "dim" })
    y = y + 48
  end
  ui.text(8, y + 4, "Packs download through the host, only", { color = "dim" })
  ui.text(8, y + 22, "when you ask. Regional packs keep the", { color = "dim" })
  ui.text(8, y + 40, "map fast and the phone light.", { color = "dim" })
  attribution(y + 66)
  ui.button("Manage Camera Data", { on_tap = function()
    map.open_packs(FAMILY)
  end })
  ui.button("Back", { on_tap = function() goto_view("status") end })
end

-- --- Alert Log (spec 10: alerts beside mute/mark events) ----------------

draw_log = function()
  view = "log"
  head("Alert Log")
  local lines = map.log()
  if #lines == 0 then
    -- Spec 11 empty-log copy (breaks are presentation only).
    ui.text(8, 40, "No alerts yet. When a camera alert", { color = "dim" })
    ui.text(8, 58, "fires — or you mute or mark a camera —", { color = "dim" })
    ui.text(8, 76, "it will be listed here.", { color = "dim" })
    ui.text(8, 102, "This log lives only on this phone.", { color = "dim" })
  else
    local items = {}
    for i = 1, #lines do
      items[#items + 1] = fmt_date(lines[i].t) .. "  " ..
        lines[i].text
      if #items >= 20 then break end
    end
    -- Spec 10 footer: the log's nature, stated on the screen.
    items[#items + 1] = "This log lives only on this phone."
    ui.list(items)
  end
  ui.button("Back", { on_tap = function() goto_view("status") end })
end

-- --- Settings (spec 10) ---------------------------------------------------

local function json_escape(s)
  s = string.gsub(s, "\\", "\\\\")
  s = string.gsub(s, '"', '\\"')
  return s
end

local function export_marks()
  local marks = map.marks(LAYER)
  if #marks == 0 then
    notice = "No marks to export yet."
    draw_settings()
    return
  end
  local feats = {}
  for i = 1, #marks do
    local mk = marks[i]
    feats[#feats + 1] = string.format(
      '{"type":"Feature","geometry":{"type":"Point",' ..
      '"coordinates":[%.6f,%.6f]},"properties":{"point_id":"%s",' ..
      '"note":"%s","created":%d}}',
      mk.lon, mk.lat, json_escape(mk.point_id),
      json_escape(mk.note or ""), math.floor(mk.created or 0))
  end
  local geojson = '{"type":"FeatureCollection","features":[' ..
    table.concat(feats, ",") .. "]}"
  -- The only way marks ever leave the device, and only on this
  -- tap (spec 10/12): the host share sheet, user-addressed.
  map.share_text("flockoff-marks.geojson", geojson)
end

-- Re-apply policy after a settings change (a change re-registers,
-- and the host re-baselines silently, spec 7.2).
local function settings_changed()
  save_settings()
  if alerts_on then
    local ok, err = apply_alerts()
    if not ok and err == "permission" then
      notice = "Location permission is off — see the note below."
    elseif not ok and err == "pro" then
      notice = "Proximity alerts are part of Outpost Pro — " ..
        "unlock in the Outpost app, SETUP > Pro."
    end
  end
  draw_settings()
end

draw_settings = function()
  view = "settings"
  head("Settings")
  local y = 40
  local st = alert_state()

  -- ALERTS (spec 10)
  ui.text(8, y, "ALERTS", { color = "amber" })
  y = y + 22
  if st.registered then
    ui.text(8, y, "Alerts are ON. The host watches for", {})
    ui.text(8, y + 18, "cameras so this app does not have to run.", {})
  else
    ui.text(8, y, "Alerts are OFF. The map layer still works.", {})
  end
  y = y + 44
  ui.button(st.registered and "Turn Alerts Off" or "Turn Alerts On",
    { on_tap = function()
      alerts_on = not alerts_on
      save_settings()
      local ok, err = apply_alerts()
      if ok then
        notice = alerts_on and "Alerts on." or "Alerts off."
      elseif err == "permission" then
        alerts_on = false
        save_settings()
        notice = "Location permission is off — see the note below."
      elseif err == "pro" then
        alerts_on = false
        save_settings()
        notice = "Proximity alerts are part of Outpost Pro — " ..
          "unlock in the Outpost app, SETUP > Pro. The camera " ..
          "map and state packs stay free."
      else
        alerts_on = false
        save_settings()
        notice = "Alerts could not be started."
      end
      draw_settings()
    end })
  if st.permission ~= "background" then
    -- Spec 11 rationale, shown before the settings trip (6.4).
    ui.text(8, y, "Flock Off uses your location in the", { color = "dim" })
    ui.text(8, y + 18, "background to warn you before you reach", { color = "dim" })
    ui.text(8, y + 36, "a camera, even with the screen off. Your", { color = "dim" })
    ui.text(8, y + 54, "location is never sent anywhere — the", { color = "dim" })
    ui.text(8, y + 72, "camera data is on this phone, and the", { color = "dim" })
    ui.text(8, y + 90, "warnings are worked out on this phone.", { color = "dim" })
    y = y + 116
    ui.button("Open App Settings", { on_tap = function()
      alert.open_settings()
    end })
  end
  -- Distances render in the user's units (1.1.1); the stored
  -- radius stays meters, so a units switch re-renders this screen
  -- without moving the physical alert distance.
  local disp = (st.units == "imperial") and "imperial" or "metric"
  ui.text(8, y, "Alert Distance: " .. fmt_dist(radius, disp), {})
  y = y + 24
  ui.button("Change Alert Distance", { on_tap = function()
    if disp == "imperial" then
      -- Cycle in feet; converting the pick back to meters lands
      -- on the imperial presets' physical distances.
      local cur = radius * FT_PER_M
      local nxt = DIST_PRESETS_FT[1]
      for i = 1, #DIST_PRESETS_FT do
        if DIST_PRESETS_FT[i] > cur + 0.5 then
          nxt = DIST_PRESETS_FT[i] break
        end
      end
      radius = math.floor(nxt / FT_PER_M + 0.5)
    else
      local nxt = DIST_PRESETS[1]
      for i = 1, #DIST_PRESETS do
        if DIST_PRESETS[i] > radius then nxt = DIST_PRESETS[i] break end
      end
      radius = nxt
    end
    settings_changed()
  end })
  if disp == "imperial" and radius * FT_PER_M >= 5280 then
    ui.field("radius", "Custom distance (mi), up to 1.2",
      string.format("%.1f",
        math.floor(radius / M_PER_MI * 10 + 0.5) / 10), function(v)
        local n = tonumber(v)
        if n ~= nil then
          radius = math.max(100, math.min(2000,
            math.floor(n * M_PER_MI + 0.5)))
          settings_changed()
        else
          notice = "That distance did not parse."
          draw_settings()
        end
      end)
  elseif disp == "imperial" then
    ui.field("radius", "Custom distance (ft), 330–6,560",
      string.format("%d", math.floor(radius * FT_PER_M + 0.5)),
      function(v)
        local n = tonumber(v)
        if n ~= nil then
          radius = math.max(100, math.min(2000,
            math.floor(n / FT_PER_M + 0.5)))
          settings_changed()
        else
          notice = "That distance did not parse."
          draw_settings()
        end
      end)
  else
    ui.field("radius", "Custom distance (m), 100–2000",
      string.format("%d", radius), function(v)
        local n = tonumber(v)
        if n ~= nil then
          radius = math.max(100, math.min(2000, math.floor(n)))
          settings_changed()
        else
          notice = "That distance did not parse."
          draw_settings()
        end
      end)
  end
  ui.button("Heading Gate: " .. (gate and "ON" or "OFF"),
    { on_tap = function()
      gate = not gate
      settings_changed()
    end })
  ui.button("Minimum Speed for Alerts: " ..
    (disp == "imperial"
      and (string.format("%d", math.floor(minspeed * 2.23694 + 0.5)) .. " mph")
      or (string.format("%d", minspeed) .. " m/s")),
    { on_tap = function()
      local nxt = SPEED_PRESETS[1]
      for i = 1, #SPEED_PRESETS do
        if SPEED_PRESETS[i] > minspeed then nxt = SPEED_PRESETS[i] break end
      end
      minspeed = nxt
      settings_changed()
    end })
  ui.button("Sound: " .. (sound and "ON" or "OFF"),
    { on_tap = function()
      sound = not sound
      settings_changed()
    end })
  y = y + 8

  -- MUTED CAMERAS (spec 10): the alert namespace reads/writes the
  -- same host mute store as the map callout (spec 6.3/7.5).
  ui.text(8, y, "MUTED CAMERAS", { color = "amber" })
  y = y + 22
  local mutes = alert.mutes()
  if #mutes == 0 then
    ui.text(8, y, "None muted.", { color = "dim" })
    y = y + 20
  else
    local items = {}
    for i = 1, #mutes do items[i] = "Camera " .. mutes[i] .. " — unmute" end
    ui.list(items, function(idx)
      local id = mutes[idx]
      if id ~= nil then
        alert.unmute(id)
        notice = "Camera unmuted."
        draw_settings()
      end
    end)
    y = y + 30
  end
  ui.text(8, y, "Muted cameras stay on the map, dimmed.", { color = "dim" })
  ui.text(8, y + 18, "Muting is saved on this device only.", { color = "dim" })
  y = y + 48

  -- YOUR MARKS (spec 10)
  ui.text(8, y, "YOUR MARKS", { color = "amber" })
  y = y + 22
  local marks = map.marks(LAYER)
  if #marks == 0 then
    ui.text(8, y, "No marks yet. A mark pins a camera", { color = "dim" })
    ui.text(8, y + 18, "you have seen yourself, on this device.", { color = "dim" })
  else
    local items = {}
    for i = 1, #marks do
      local mk = marks[i]
      local label = "Marked camera " .. tostring(mk.point_id)
      if mk.note ~= nil and mk.note ~= "" then label = mk.note end
      items[i] = label .. " — delete"
    end
    ui.list(items, function(idx)
      local mk = marks[idx]
      if mk ~= nil then
        map.del_mark(LAYER, mk.id)
        notice = "Mark deleted."
        draw_settings()
      end
    end)
  end
  ui.button("Mark a Camera Here", { on_tap = function()
    local fix = map.my_fix()
    if fix == nil then
      notice = "No GPS fix yet — try again in a moment."
      draw_settings()
      return
    end
    local id, err = map.add_mark(LAYER, fix.lat, fix.lon, "")
    if id ~= nil then
      notice = "Camera marked — it shows as a hollow badge."
    elseif err == "far" then
      notice = "No mapped camera within " .. fmt_dist(25, disp) ..
        " of here."
    else
      notice = "Could not file the mark."
    end
    draw_settings()
  end })
  ui.button("Export Marks", { on_tap = function()
    export_marks()
  end })
  y = y + 52
  ui.text(8, y, "ABOUT", { color = "amber" })
  ui.text(8, y + 22, "Flock Off 1.2.1 - map + proximity alerts.", { color = "dim" })
  ui.text(8, y + 44, "Flock Off works fully offline. Camera", { color = "dim" })
  ui.text(8, y + 62, "data is downloaded only when you ask.", { color = "dim" })
  ui.text(8, y + 84, "Your location is never uploaded,", { color = "dim" })
  ui.text(8, y + 102, "shared, or sent over the mesh. Mutes,", { color = "dim" })
  ui.text(8, y + 120, "marks, and alerts live only on this device.", { color = "dim" })
  attribution(y + 146)
  ui.button("Back", { on_tap = function() goto_view("status") end })
end

-- --- boot -------------------------------------------------------------------

-- A callout action (the mute button) can land while the app is
-- open: refresh whatever screen is showing so state agrees.
map.on_callout(LAYER, function(ev)
  notice = "Alerts muted for this camera."
  if view == "settings" then draw_settings()
  elseif view == "log" then draw_log()
  elseif view == "status" then draw_status()
  else draw_data() end
end)

-- Pack state can change under the open app: the host's pack
-- manager sheet downloads, updates, and deletes packs on its own
-- surface. When the host says so, re-render the two screens that
-- display pack state so they agree with what the sheet showed.
map.on_packs_changed(function()
  if view == "status" then draw_status()
  elseif view == "data" then draw_data() end
end)

-- Alert receipts (spec 6.1): the notification already fired
-- natively; this keeps the open app's screens honest and drains
-- the host queue for alerts that fired while no session ran.
alert.on_alert(function(ev)
  notice = "ALPR camera alert — see the Alert Log."
  if view == "log" then draw_log()
  elseif view == "status" then draw_status() end
end)

-- Re-apply the saved alert policy: registrations persist host-
-- side, and re-registering keeps the policy in sync after an app
-- update (the host re-baselines silently, spec 7.2).
if alerts_on then
  local ok, err = apply_alerts()
  if not ok and err == "permission" then
    notice = "Alerts are on, but location permission is off."
  elseif not ok and err == "pro" then
    notice = "Proximity alerts are part of Outpost Pro — " ..
      "unlock in the Outpost app, SETUP > Pro."
  end
end

-- Spec 10: with no camera data on the phone, the app opens on its
-- Camera Data screen; otherwise it reopens where the user left it.
local first = downloaded_pack()
if first == nil then
  draw_data()
else
  local v = store.get("view")
  if v == "data" then draw_data()
  elseif v == "settings" then draw_settings()
  elseif v == "log" then draw_log()
  else draw_status() end
end
