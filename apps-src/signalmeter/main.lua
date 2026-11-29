-- Signal Meter -- Outpost Expansion App (Sandbox API 1)
-- How strong is the link, right now -- live SNR and RSSI straight
-- off the air.
--
-- A signal tester for the link in front of you, in the spirit of
-- the T-Deck signal screen: a big live readout of the most recent
-- packet's SNR and RSSI over bar meters (the SNR meter holds a red
-- peak tick), the quality word, a rolling history chart, session
-- statistics, and a per-node table of who you are hearing and how
-- well. Read-only: this app never transmits.
--
-- The tabs at the top flip the chart between SNR and RSSI history
-- and open the per-node table. Tabs are drawn on the canvas and
-- hit-tested in ui.on_tap (and cycled by any key) because those
-- two callbacks behave the same on both hosts, which the button
-- and list option tables do not.
--
-- Quality bands rate SNR the way the node list does -- against the
-- modem preset's SNR limit: Good above the limit, Fair less than
-- 5.5 dB under it, Bad 5.5 to 7.5 dB under, None further under.
-- Sandbox API 1 exposes no preset limit, so the reference is the
-- fixed LongFast limit of -17.5 dB (the Outpost default preset).
--
-- Written to the API-1 common subset (no integer division, no
-- bitwise ops, no goto; numbers are doubles on both hosts, so
-- counts go through math.floor before %d formatting).

local LIMIT = -17.5        -- fixed SNR decode-limit reference (LongFast)
local SNR_LO, SNR_HI = -30, 15
local RSSI_LO, RSSI_HI = -120, -30
local MAX_HIST = 90        -- chart history length (host cap is 96)
local MAX_ROWS = 8         -- per-node table rows
local TAB_W, TAB_X, TAB_GAP = 96, 8, 8

local mode = "snr"         -- "snr" | "rssi" | "nodes"
local last_snr, last_rssi, last_noise = nil, nil, nil
local last_from, last_type, last_hops, last_when = nil, nil, nil, nil
local peak_snr = nil
local snr_hist, rssi_hist = {}, {}
local pkts = 0
local snr_n, snr_sum, snr_min, snr_max = 0, 0, nil, nil
local rssi_n, rssi_sum, rssi_min, rssi_max = 0, 0, nil, nil
local talkers = {}         -- nodenum -> {num=, count=, last_snr=, last_rssi=, snr_sum=, snr_n=, last_t=}

local draw  -- forward declaration

local function push(series, value)
  series[#series + 1] = value
  if #series > MAX_HIST then table.remove(series, 1) end
end

local function frac(v, lo, hi)
  local f = (v - lo) / (hi - lo)
  if f < 0 then return 0 end
  if f > 1 then return 1 end
  return f
end

-- Quality word and color for an SNR value (bands per the header).
local function quality(snr)
  if snr == nil then return "--", "dim" end
  if snr > LIMIT then return "GOOD", "green" end
  if snr > LIMIT - 5.5 then return "FAIR", "amber" end
  if snr > LIMIT - 7.5 then return "BAD", "#ff7043" end
  return "NONE", "red"
end

-- One-decimal text for a dB/dBm quantity ("-59.4"), "--" when
-- unknown. Built from integer parts with %d only: float
-- %-formats are not reliable on every host -- one printed the
-- raw double for the noise floor ("Noise -59.387811324...").
-- Counts already follow the same rule (see the header).
local function fmt_db1(v)
  if v == nil then return "--" end
  local neg = v < 0
  local a = neg and -v or v
  local whole = math.floor(a)
  local tenth = math.floor((a - whole) * 10 + 0.5)
  if tenth > 9 then whole, tenth = whole + 1, 0 end
  if whole == 0 and tenth == 0 then neg = false end
  return (neg and "-" or "") .. string.format("%d.%d", whole, tenth)
end

-- Signed one-decimal SNR ("+9.5"), "--" when unknown. The sign is
-- added by hand so the format flags stay in the common subset.
local function fmt_snr(v)
  if v == nil then return "--" end
  return (v >= 0 and "+" or "-") .. fmt_db1(v >= 0 and v or -v)
end

local function fmt_rssi(v)
  return fmt_db1(v)
end

local function hex8(num)
  local n = math.floor(num)
  local digits = "0123456789abcdef"
  local out = ""
  for _ = 1, 8 do
    local d = n % 16
    out = string.sub(digits, d + 1, d + 1) .. out
    n = math.floor(n / 16)
  end
  return "!" .. out
end

local function name_of(num)
  if num == nil then return "unknown" end
  local n = node.get(num)
  if n ~= nil and n.name ~= nil and n.name ~= "" then return n.name end
  return hex8(num)
end

local function trunc(s, n)
  if #s <= n then return s end
  return string.sub(s, 1, n)
end

local function ago(t)
  if t == nil then return "" end
  local d = time.now() - t
  if d < 5 then return "just now" end
  if d < 60 then return string.format("%d s ago", math.floor(d)) end
  return string.format("%d min ago", math.floor(d / 60))
end

-- The three tabs, drawn as canvas rects (see the header for why).
local function draw_tabs()
  local labels = { "SNR", "RSSI", "NODES" }
  local keys = { "snr", "rssi", "nodes" }
  for i = 1, 3 do
    local x = TAB_X + (i - 1) * (TAB_W + TAB_GAP)
    local active = (mode == keys[i])
    local c = active and "#ffb300" or "#232323"
    ui.rect(x, 4, TAB_W, 20, { fill = c, color = c })
    ui.text(x + 10, 9, labels[i],
      { size = 12, color = active and "#0a0a0a" or "dim" })
  end
end

-- One bar meter: dark track, colored fill, optional peak tick.
local function meter(y, value, lo, hi, fillc, peak)
  local w = 304
  ui.rect(8, y, w, 14, { fill = "#20241f", color = "#20241f" })
  if value ~= nil then
    local fw = math.floor(w * frac(value, lo, hi))
    if fw > 0 then ui.rect(8, y, fw, 14, { fill = fillc, color = fillc }) end
  end
  if peak ~= nil then
    local px = 8 + math.floor(w * frac(peak, lo, hi))
    ui.line(px, y - 3, px, y + 17, { color = "#e53935" })
  end
end

local function talker_line()
  if last_from == nil then return "No packets heard yet" end
  local hops = math.floor(last_hops or 0)
  return string.format("Last: %s  %s  %d hop%s  %s",
    trunc(name_of(last_from), 18), last_type or "other",
    hops, (hops == 1) and "" or "s", ago(last_when))
end

local function draw_meter()
  ui.clear("#0a0a0a")
  ui.title("Signal Meter")
  draw_tabs()
  if last_noise == nil then last_noise = rf.noise_floor() end
  local qword, qcolor = quality(last_snr)
  ui.text(8, 34, "SNR", { size = 12, color = "dim" })
  ui.text(52, 36, fmt_snr(last_snr) .. " dB", { size = 28, color = qcolor })
  ui.text(206, 42, qword, { size = 20, color = qcolor })
  ui.text(8, 78, "RSSI", { size = 12, color = "dim" })
  ui.text(52, 78, fmt_rssi(last_rssi) .. " dBm", { size = 20, color = "amber" })
  if last_noise ~= nil then
    ui.text(200, 82, "Noise " .. fmt_rssi(last_noise) .. " dBm", { size = 12, color = "dim" })
  end
  meter(106, last_snr, SNR_LO, SNR_HI, qcolor, peak_snr)
  ui.text(8, 124, "-30", { size = 10, color = "dim" })
  ui.text(146, 124, "SNR dB", { size = 10, color = "dim" })
  ui.text(286, 124, "+15", { size = 10, color = "dim" })
  meter(144, last_rssi, RSSI_LO, RSSI_HI, "#4dd0e1", nil)
  ui.text(8, 162, "-120", { size = 10, color = "dim" })
  ui.text(140, 162, "RSSI dBm", { size = 10, color = "dim" })
  ui.text(282, 162, "-30", { size = 10, color = "dim" })
  ui.text(8, 180, talker_line(), { size = 12 })
  local s1 = string.format("Pkts %d", pkts)
  if snr_n > 0 then
    s1 = s1 .. string.format("  SNR min %s avg %s max %s",
      fmt_snr(snr_min), fmt_snr(snr_sum / snr_n), fmt_snr(snr_max))
  end
  ui.text(8, 200, s1, { size = 12, color = "dim" })
  local s2 = "Peak SNR " .. fmt_snr(peak_snr)
  if rssi_n > 0 then
    s2 = string.format("RSSI min %s avg %s max %s  ",
      fmt_rssi(rssi_min), fmt_rssi(rssi_sum / rssi_n), fmt_rssi(rssi_max)) .. s2
  end
  ui.text(8, 218, s2, { size = 12, color = "dim" })
  if mode == "snr" then
    ui.chart({ snr_hist }, { min = -25, max = 15, fill = true })
  else
    ui.chart({ rssi_hist }, { min = -120, max = -30, fill = true })
  end
  if last_from == nil then
    ui.status("Waiting for packets -- the meter wakes with the channel")
  elseif mode == "snr" then
    ui.status("Chart: SNR history -- tap RSSI or NODES above")
  else
    ui.status("Chart: RSSI history -- tap SNR or NODES above")
  end
end

local function draw_nodes()
  ui.clear("#0a0a0a")
  ui.title("Signal Meter")
  draw_tabs()
  ui.text(8, 34, "NODE", { size = 11, color = "dim" })
  ui.text(158, 34, "SNR", { size = 11, color = "dim" })
  ui.text(206, 34, "RSSI", { size = 11, color = "dim" })
  ui.text(254, 34, "AVG", { size = 11, color = "dim" })
  ui.text(292, 34, "PKT", { size = 11, color = "dim" })
  local rows = {}
  for _, t in pairs(talkers) do rows[#rows + 1] = t end
  table.sort(rows, function(a, b) return (a.last_t or 0) > (b.last_t or 0) end)
  if #rows == 0 then
    ui.text(8, 60, "Nothing heard yet this session", { size = 12 })
  end
  for i = 1, math.min(#rows, MAX_ROWS) do
    local t = rows[i]
    local y = 58 + (i - 1) * 22
    local _, qc = quality(t.last_snr)
    local avg = nil
    if t.snr_n > 0 then avg = t.snr_sum / t.snr_n end
    ui.text(8, y, trunc(name_of(t.num), 16), { size = 12 })
    ui.text(158, y, fmt_snr(t.last_snr), { size = 12, color = qc })
    ui.text(206, y, fmt_rssi(t.last_rssi), { size = 12 })
    ui.text(254, y, fmt_snr(avg), { size = 12 })
    ui.text(292, y, string.format("%d", math.floor(t.count)), { size = 12 })
  end
  ui.status("Heard this session, freshest first -- tap SNR or RSSI for the meter")
end

draw = function()
  if mode == "nodes" then draw_nodes() else draw_meter() end
end

-- The RF feed: samples drive the live readout and the history
-- series; idle samples carry noise only, so nil fields are skipped
-- (a quiet channel never flat-lines the chart). Packet events are
-- the authoritative per-packet record: session stats, the peak
-- hold and the per-node table all accumulate there. Neither
-- callback repaints -- the 1 s timer below does, so a burst of
-- packets never thrashes the screen.
rf.on_sample(function(s)
  if s.snr ~= nil then
    last_snr = s.snr
    push(snr_hist, s.snr)
    if peak_snr == nil or s.snr > peak_snr then peak_snr = s.snr end
  end
  if s.rssi ~= nil then
    last_rssi = s.rssi
    push(rssi_hist, s.rssi)
  end
  if s.noise ~= nil then last_noise = s.noise end
end)

rf.on_packet(function(p)
  pkts = pkts + 1
  if p.snr ~= nil then
    snr_n = snr_n + 1
    snr_sum = snr_sum + p.snr
    if snr_min == nil or p.snr < snr_min then snr_min = p.snr end
    if snr_max == nil or p.snr > snr_max then snr_max = p.snr end
    if peak_snr == nil or p.snr > peak_snr then peak_snr = p.snr end
  end
  if p.rssi ~= nil then
    rssi_n = rssi_n + 1
    rssi_sum = rssi_sum + p.rssi
    if rssi_min == nil or p.rssi < rssi_min then rssi_min = p.rssi end
    if rssi_max == nil or p.rssi > rssi_max then rssi_max = p.rssi end
  end
  last_from = p.from
  last_type = p.type
  last_hops = p.hops
  last_when = time.now()
  if p.from ~= nil then
    local t = talkers[p.from]
    if t == nil then
      t = { num = p.from, count = 0, snr_sum = 0, snr_n = 0 }
      talkers[p.from] = t
    end
    t.count = t.count + 1
    if p.snr ~= nil then
      t.last_snr = p.snr
      t.snr_sum = t.snr_sum + p.snr
      t.snr_n = t.snr_n + 1
    end
    if p.rssi ~= nil then t.last_rssi = p.rssi end
    t.last_t = last_when
  end
end)

ui.on_tap(function(x, y)
  if y <= 28 then
    local m
    if x < TAB_X + TAB_W + 4 then m = "snr"
    elseif x < TAB_X + 2 * TAB_W + TAB_GAP + 4 then m = "rssi"
    else m = "nodes" end
    if m ~= mode then
      mode = m
      draw()
    end
  end
end)

ui.on_key(function(_key)
  if mode == "snr" then mode = "rssi"
  elseif mode == "rssi" then mode = "nodes"
  else mode = "snr" end
  draw()
end)

time.every(1000, function() draw() end)

log.i("Signal Meter started")
draw()
