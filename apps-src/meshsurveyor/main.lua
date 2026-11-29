-- Mesh Surveyor -- Outpost Expansion App (Sandbox API 1)
-- Where does the mesh actually reach?
--
-- Two modes. ACTIVE: pick a node (basecamp, the repeater on the
-- ridge, the truck you left behind), pick a probe interval, and
-- drive the route. The app pings the target on the interval and
-- logs every reply with its round-trip time, SNR / RSSI, and the
-- GPS position stamped at the moment the probe was sent.
-- PASSIVE: listen only -- the app sends nothing, and every packet
-- the RF feed delivers is logged as a hearing (sender, SNR / RSSI,
-- your GPS at that moment), at most one sample per node per 10 s,
-- so a busy channel cannot flood the log. Runs and their samples
-- persist in store.* and are reviewed in-app; exporting a
-- finished survey is the host's job (SETUP -> EXPANSIONS), not
-- the app's.
--
-- mesh.ping payload assumption (APPS.md Part 6 gives the shape
-- fn{ms=|nil}; P1 freezes the timing): the callback fires exactly
-- once per probe -- {ms = round-trip ms} on a reply, {ms = nil}
-- when the host declares a timeout. The reply's SNR / RSSI are not
-- in that payload, so they are correlated from rf.on_packet: the
-- reply packet the feed reports for the target while a probe is
-- outstanding supplies them; a sample whose reply the feed did not
-- surface simply carries no SNR / RSSI.
--
-- Persistence within the store.* flat-value rule: a run's meta is a
-- flat table (label / target / counts / mode); its samples are one
-- string of "t,node,ms,snr,rssi,lat,lon" rows joined by ";", empty
-- field = not recorded (a passive sample leaves ms empty -- no
-- probe was sent; empty lat/lon = no GPS fix at that hearing).
-- The meta "mode" field arrived with 1.1.0: a run saved by 1.0.0
-- has none and reads as "active". "runs" holds the comma-joined
-- run ids, oldest first; the cfg table holds the last mode, target
-- and interval.
--
-- Written to the API-1 common subset (no //, no bitwise ops, no
-- goto; counts go through math.floor before %d formatting).

local INTERVALS = { 15, 30, 60, 120 }  -- probe interval choices, seconds
local MAX_RUNS = 10                    -- saved surveys kept
local MAX_SAMPLES = 400                -- samples per run, then auto-stop
local COOLDOWN = 10                    -- passive: min seconds between samples per node

local view = "main"        -- main | targets | runs | samples
local cfg_mode = "active"  -- active | passive
local cfg_target = nil     -- nodenum probed (active mode)
local cfg_target_name = nil
local cfg_interval = 30
local running = false
local run = nil            -- current run: {id, label, mode, target, target_name, interval, sent, replies, samples}
local heard_at = {}        -- passive: nodenum -> epoch of its last logged sample
local pending = nil        -- outstanding probe: {lat, lon, snr, rssi}
local next_probe = 0       -- epoch of the next scheduled probe
local last_sample = nil    -- most recent completed sample, for the status lines
local sel_run_id = nil     -- run open in the samples view

local draw_main, draw_targets, draw_runs, draw_samples  -- forward declarations

-- --- small helpers ----------------------------------------------------

local function name_of(num)
  if num == nil then return "unknown" end
  local n = node.get(num)
  if n ~= nil and n.name ~= nil and n.name ~= "" then return n.name end
  return tostring(num)
end

local function pct(replies, sent)
  if sent == nil or sent <= 0 then return 0 end
  return math.floor(100 * replies / sent + 0.5)
end

local function mode_of(meta)
  if meta ~= nil and meta.mode ~= nil and meta.mode ~= "" then
    return meta.mode
  end
  return "active"  -- runs saved before 1.1.0 carry no mode
end

local function unique_nodes(samples)
  local seen = {}
  local n = 0
  for i = 1, #samples do
    local nd = samples[i].node
    if nd ~= nil and seen[nd] == nil then
      seen[nd] = true
      n = n + 1
    end
  end
  return n
end

local function fmt_dur(sec)
  sec = math.floor(sec or 0)
  if sec >= 60 then
    return string.format("%dm %02ds", math.floor(sec / 60), sec % 60)
  end
  return string.format("%ds", sec)
end

local function pos_text(lat, lon)
  if lat == nil or lon == nil then return "no fix" end
  return string.format("%.4f, %.4f", lat, lon)
end

-- --- persistence ------------------------------------------------------

local function run_key(id)
  return "run_" .. string.format("%d", math.floor(id))
end

local function save_cfg()
  store.set("cfg", {
    mode = cfg_mode,
    target = cfg_target, target_name = cfg_target_name,
    interval = cfg_interval,
  })
end

local function read_run_ids()
  local raw = store.get("runs")
  local ids = {}
  if raw == nil or raw == "" then return ids end
  for part in string.gmatch(raw, "[^,]+") do
    local id = tonumber(part)
    if id ~= nil then ids[#ids + 1] = id end
  end
  return ids
end

local function write_run_ids(ids)
  local parts = {}
  for i = 1, #ids do parts[i] = string.format("%d", math.floor(ids[i])) end
  store.set("runs", table.concat(parts, ","))
end

local function encode_sample(s)
  local function f(v, fmt)
    if v == nil then return "" end
    return string.format(fmt, v)
  end
  return table.concat({
    string.format("%d", math.floor(s.t)),
    string.format("%d", math.floor(s.node)),
    f(s.ms, "%.0f"), f(s.snr, "%.1f"), f(s.rssi, "%.0f"),
    f(s.lat, "%.5f"), f(s.lon, "%.5f"),
  }, ",")
end

local function decode_samples(raw)
  local out = {}
  if raw == nil or raw == "" then return out end
  for row in string.gmatch(raw, "[^;]+") do
    local fields = {}
    local start = 1
    while true do
      local i = string.find(row, ",", start, true)
      if i == nil then
        fields[#fields + 1] = string.sub(row, start)
        break
      end
      fields[#fields + 1] = string.sub(row, start, i - 1)
      start = i + 1
    end
    local function num(v)
      if v == nil or v == "" then return nil end
      return tonumber(v)
    end
    out[#out + 1] = {
      t = num(fields[1]) or 0, node = num(fields[2]) or 0,
      ms = num(fields[3]), snr = num(fields[4]), rssi = num(fields[5]),
      lat = num(fields[6]), lon = num(fields[7]),
    }
  end
  return out
end

local function save_run()
  if run == nil then return end
  store.set(run_key(run.id) .. "_meta", {
    started = run.id, label = run.label, mode = run.mode,
    target = run.target, target_name = run.target_name,
    interval = run.interval,
    sent = run.sent, replies = run.replies, open = running and 1 or 0,
  })
  local parts = {}
  for i = 1, #run.samples do parts[i] = encode_sample(run.samples[i]) end
  store.set(run_key(run.id) .. "_data", table.concat(parts, ";"))
end

local function read_run_meta(id)
  return store.get(run_key(id) .. "_meta")
end

-- --- probe engine -----------------------------------------------------

local stop_run  -- forward declaration

local function complete_probe(res)
  if run == nil or pending == nil then return end
  local ms = nil
  if res ~= nil then ms = res.ms end
  local s = {
    t = time.now(), node = run.target, ms = ms,
    snr = pending.snr, rssi = pending.rssi,
    lat = pending.lat, lon = pending.lon,
  }
  pending = nil
  run.samples[#run.samples + 1] = s
  if ms ~= nil then run.replies = run.replies + 1 end
  last_sample = s
  save_run()
  if #run.samples >= MAX_SAMPLES then
    stop_run("Sample cap reached -- survey saved")
  elseif view == "main" then
    draw_main()
  end
end

local function send_probe(now)
  if run == nil then return end
  local p = pos.get()
  pending = { snr = nil, rssi = nil }
  if p ~= nil then
    pending.lat = p.lat
    pending.lon = p.lon
  end
  run.sent = run.sent + 1
  save_run()
  mesh.ping(run.target, function(res) complete_probe(res) end)
  next_probe = now + run.interval
end

local function start_run()
  if cfg_mode == "active" and cfg_target == nil then
    ui.toast("Pick a probe target first")
    view = "targets"
    draw_targets()
    return
  end
  local l = time["local"]() -- bracket form: "local" is a reserved word
  run = {
    id = math.floor(time.now()),
    label = string.format("%04d-%02d-%02d %02d:%02d",
      math.floor(l.y or 0), math.floor(l.mo or 0), math.floor(l.d or 0),
      math.floor(l.h or 0), math.floor(l.m or 0)),
    mode = cfg_mode, sent = 0, replies = 0, samples = {},
  }
  if cfg_mode == "active" then
    run.target = cfg_target
    run.target_name = cfg_target_name or name_of(cfg_target)
    run.interval = cfg_interval
  end
  local ids = read_run_ids()
  ids[#ids + 1] = run.id
  while #ids > MAX_RUNS do
    local old = table.remove(ids, 1)
    store.del(run_key(old) .. "_meta")
    store.del(run_key(old) .. "_data")
  end
  write_run_ids(ids)
  running = true
  pending = nil
  heard_at = {}
  last_sample = nil
  next_probe = time.now()
  save_run()
  if run.mode == "passive" then
    log.i("Mesh Surveyor passive run started: listening only")
  else
    log.i("Mesh Surveyor run started: target " .. tostring(run.target))
  end
end

stop_run = function(why)
  if run == nil then return end
  running = false
  pending = nil
  save_run()
  if why ~= nil then ui.toast(why) end
  if run.mode == "passive" then
    log.i("Mesh Surveyor passive run stopped: " ..
      string.format("%d packets from %d nodes",
        #run.samples, unique_nodes(run.samples)))
  else
    log.i("Mesh Surveyor run stopped: " ..
      string.format("%d sent, %d replies", run.sent, run.replies))
  end
end

-- The reply packet itself, seen on the RF feed while a probe is
-- outstanding, supplies the sample's SNR / RSSI (the mesh.ping
-- callback carries only the round-trip time). In a passive run the
-- same feed is the whole survey: every packet is a hearing, logged
-- at most once per sender per COOLDOWN seconds.
rf.on_packet(function(p)
  if pending ~= nil and run ~= nil and p.from == run.target then
    if p.snr ~= nil then pending.snr = p.snr end
    if p.rssi ~= nil then pending.rssi = p.rssi end
  end
  if running and run ~= nil and run.mode == "passive"
      and p.from ~= nil and p.from ~= mesh.me() then
    local now = time.now()
    local last = heard_at[p.from]
    if last == nil or now - last >= COOLDOWN then
      heard_at[p.from] = now
      local s = { t = now, node = p.from, snr = p.snr, rssi = p.rssi }
      local gp = pos.get()
      if gp ~= nil then
        s.lat = gp.lat
        s.lon = gp.lon
      end
      run.samples[#run.samples + 1] = s
      last_sample = s
      save_run()
      if #run.samples >= MAX_SAMPLES then
        stop_run("Sample cap reached -- survey saved")
      elseif view == "main" then
        draw_main()
      end
    end
  end
end)

-- --- screens ------------------------------------------------------------

draw_main = function()
  view = "main"
  ui.clear("#0a0a0a")
  ui.title("Mesh Surveyor")
  local tname = cfg_target_name
  if cfg_target ~= nil and tname == nil then tname = name_of(cfg_target) end
  local shown_mode = cfg_mode
  if running and run ~= nil then shown_mode = run.mode end
  if shown_mode == "passive" then
    ui.text(8, 36, "Mode     Passive -- listen only", { color = "amber" })
    ui.text(8, 58, "Hears    every node, one sample / 10 s each", {})
  else
    ui.text(8, 36, "Mode     Active -- probe one node", { color = "amber" })
    ui.text(8, 58, "Target   " .. (tname or "not chosen"), {})
  end
  local p = pos.get()
  if p ~= nil and p.lat ~= nil then
    local sats = ""
    if p.sats ~= nil then sats = string.format("  (%d sats)", math.floor(p.sats)) end
    ui.text(8, 80, "Fix      " .. pos_text(p.lat, p.lon) .. sats, { color = "dim" })
  else
    ui.text(8, 80, "Fix      none -- samples log without position", { color = "dim" })
  end
  if running and run ~= nil then
    if run.mode == "passive" then
      ui.text(8, 108, string.format("LISTENING  %s elapsed", fmt_dur(time.now() - run.id)),
        { color = "green" })
      ui.text(8, 130, string.format("Heard %d packets from %d nodes",
        #run.samples, unique_nodes(run.samples)), {})
      if last_sample ~= nil then
        local sig = ""
        if last_sample.snr ~= nil then sig = string.format("  SNR %.1f", last_sample.snr) end
        if last_sample.rssi ~= nil then sig = sig .. string.format("  RSSI %.0f", last_sample.rssi) end
        ui.text(8, 152, "Last     " .. name_of(last_sample.node) .. sig, { color = "dim" })
      end
    else
      ui.text(8, 108, string.format("RUNNING  %s elapsed  every %d s",
        fmt_dur(time.now() - run.id), math.floor(run.interval or cfg_interval)),
        { color = "green" })
      ui.text(8, 130, string.format("Sent %d   Replies %d   %d%% answered",
        math.floor(run.sent), math.floor(run.replies),
        pct(run.replies, run.sent)), {})
      if last_sample ~= nil then
        if last_sample.ms ~= nil then
          ui.text(8, 152, string.format("Last     %.0f ms at %s",
            last_sample.ms, pos_text(last_sample.lat, last_sample.lon)), { color = "dim" })
        else
          ui.text(8, 152, "Last     no reply", { color = "dim" })
        end
      end
    end
  elseif run ~= nil then
    if run.mode == "passive" then
      ui.text(8, 108, string.format("Last run  %s: %d packets, %d nodes heard",
        run.label, #run.samples, unique_nodes(run.samples)), { color = "dim" })
    else
      ui.text(8, 108, string.format("Last run  %s: %d probes, %d%% answered",
        run.label, math.floor(run.sent), pct(run.replies, run.sent)), { color = "dim" })
    end
  else
    local ids = read_run_ids()
    ui.text(8, 108, string.format("%d saved survey%s on this device",
      #ids, (#ids == 1) and "" or "s"), { color = "dim" })
  end
  ui.button(running and "Stop survey" or "Start survey", { on_tap = function()
    if running then
      stop_run("Survey saved")
    else
      start_run()
    end
    if view == "main" then draw_main() end
  end })
  if not running then
    ui.button(cfg_mode == "passive" and "Mode: Passive" or "Mode: Active",
      { on_tap = function()
        cfg_mode = (cfg_mode == "passive") and "active" or "passive"
        save_cfg()
        draw_main()
      end })
    if cfg_mode == "active" then
      ui.button("Target: " .. (tname or "choose"), { on_tap = function()
        view = "targets"
        draw_targets()
      end })
      ui.button(string.format("Interval: %d s", cfg_interval), { on_tap = function()
        for i = 1, #INTERVALS do
          if INTERVALS[i] == cfg_interval then
            cfg_interval = INTERVALS[(i % #INTERVALS) + 1]
            break
          end
        end
        save_cfg()
        draw_main()
      end })
    end
  end
  ui.button("Saved runs", { on_tap = function()
    view = "runs"
    draw_runs()
  end })
  ui.text(8, 300, "Surveys export from the host: SETUP -> EXPANSIONS.", { color = "dim" })
  if running and run ~= nil and run.mode == "passive" then
    ui.status("Listening -- nothing is being sent")
  elseif running then
    ui.status("Survey running -- drive the route")
  elseif cfg_mode == "passive" then
    ui.status("Passive sends nothing and logs everything heard")
  else
    ui.status("Active probes one node and logs its replies")
  end
end

draw_targets = function()
  view = "targets"
  ui.clear("#0a0a0a")
  ui.title("Probe target")
  local me = mesh.me()
  local entries = {}
  local nodes = node.list()
  if nodes ~= nil then
    for i = 1, #nodes do
      if nodes[i].num ~= nil and nodes[i].num ~= me then
        entries[#entries + 1] = nodes[i]
      end
    end
  end
  local items = {}
  for i = 1, #entries do
    items[i] = name_of(entries[i].num) .. " (" .. tostring(entries[i].num) .. ")"
  end
  if #items == 0 then items[1] = "No other nodes heard yet" end
  ui.list(items, { on_select = function(idx)
    local e = entries[idx]
    if e ~= nil then
      cfg_target = e.num
      cfg_target_name = name_of(e.num)
      save_cfg()
      view = "main"
      draw_main()
    end
  end })
  ui.status("Tap a node to probe it -- any other tap: back")
end

draw_runs = function()
  view = "runs"
  ui.clear("#0a0a0a")
  ui.title("Saved runs")
  local ids = read_run_ids()
  local order = {}
  for i = #ids, 1, -1 do order[#order + 1] = ids[i] end  -- newest first
  local items = {}
  for i = 1, #order do
    local m = read_run_meta(order[i])
    if m ~= nil then
      local tag = ""
      if m.open ~= nil and m.open ~= 0 then tag = "  (unfinished)" end
      if mode_of(m) == "passive" then
        local samples = decode_samples(store.get(run_key(order[i]) .. "_data"))
        items[#items + 1] = string.format("%s  PASSIVE  %d packets  %d nodes%s",
          m.label or "?", #samples, unique_nodes(samples), tag)
      else
        items[#items + 1] = string.format("%s  ACTIVE  %s  %d probes  %d%%%s",
          m.label or "?", m.target_name or "?", math.floor(m.sent or 0),
          pct(m.replies or 0, m.sent or 0), tag)
      end
    else
      items[#items + 1] = "Run " .. string.format("%d", math.floor(order[i]))
    end
  end
  if #items == 0 then items[1] = "No surveys saved yet" end
  ui.list(items, { on_select = function(idx)
    if order[idx] ~= nil then
      sel_run_id = order[idx]
      view = "samples"
      draw_samples()
    end
  end })
  ui.status("Tap a run for its samples -- any other tap: back")
end

draw_samples = function()
  view = "samples"
  ui.clear("#0a0a0a")
  ui.title("Survey samples")
  local m = nil
  if sel_run_id ~= nil then m = read_run_meta(sel_run_id) end
  if m == nil then
    ui.text(8, 40, "That run is no longer stored.", {})
    ui.status("Any key or tap: back")
    return
  end
  local samples = decode_samples(store.get(run_key(sel_run_id) .. "_data"))
  local items = {}
  if mode_of(m) == "passive" then
    ui.text(8, 36, string.format("%s  PASSIVE -- listen only", m.label or "?"),
      { color = "amber" })
    ui.text(8, 58, string.format("%d packets logged  %d nodes heard",
      #samples, unique_nodes(samples)), { color = "dim" })
    for i = 1, #samples do
      local s = samples[i]
      local head = string.format("#%d  +%s  ", i, fmt_dur(s.t - (m.started or s.t)))
      local sig = ""
      if s.snr ~= nil then sig = string.format("  SNR %.1f", s.snr) end
      if s.rssi ~= nil then sig = sig .. string.format("  RSSI %.0f", s.rssi) end
      items[i] = head .. name_of(s.node) .. sig .. "  " .. pos_text(s.lat, s.lon)
    end
  else
    ui.text(8, 36, string.format("%s  target %s", m.label or "?",
      m.target_name or "?"), { color = "amber" })
    ui.text(8, 58, string.format("%d probes  %d replies  %d%% answered  every %d s",
      math.floor(m.sent or 0), math.floor(m.replies or 0),
      pct(m.replies or 0, m.sent or 0), math.floor(m.interval or 0)), { color = "dim" })
    for i = 1, #samples do
      local s = samples[i]
      local head = string.format("#%d  +%s  ", i, fmt_dur(s.t - (m.started or s.t)))
      if s.ms == nil then
        items[i] = head .. "no reply  " .. pos_text(s.lat, s.lon)
      else
        local sig = ""
        if s.snr ~= nil then sig = string.format("  SNR %.1f", s.snr) end
        if s.rssi ~= nil then sig = sig .. string.format("  RSSI %.0f", s.rssi) end
        items[i] = head .. string.format("%.0f ms", s.ms) .. sig ..
          "  " .. pos_text(s.lat, s.lon)
      end
    end
  end
  if #items == 0 then items[1] = "No samples in this run" end
  ui.list(items, {})
  ui.status("Any key or tap: back to runs")
end

-- Back navigation, same pattern as the other catalog apps: list and
-- button taps are routed to those controls by the host; any other
-- key or tap in a sub-view goes back.
local function back()
  if view == "samples" then
    draw_runs()
  elseif view == "runs" or view == "targets" then
    draw_main()
  end
end

ui.on_key(function(_key) back() end)
ui.on_tap(function(_x, _y) back() end)

-- 1 s heartbeat: fire due probes and keep the main screen's fix and
-- counters live. Probes never stack -- a new one goes out only when
-- the previous callback has landed.
time.every(1000, function()
  if running and run ~= nil and run.mode == "active"
      and pending == nil and time.now() >= next_probe then
    send_probe(time.now())
  end
  if view == "main" then draw_main() end
end)

-- --- boot ---------------------------------------------------------------

local saved = store.get("cfg")
if saved ~= nil then
  if saved.mode == "passive" or saved.mode == "active" then
    cfg_mode = saved.mode
  end
  cfg_target = saved.target
  cfg_target_name = saved.target_name
  if saved.interval ~= nil then cfg_interval = math.floor(saved.interval) end
end

log.i("Mesh Surveyor started")
draw_main()
