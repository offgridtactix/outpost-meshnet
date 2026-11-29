-- Airtime -- Outpost Expansion App (Sandbox API 1)
-- How busy the channel really is.
--
-- A big live channel-load figure, session average and peak, a filled
-- chart of load against the region duty-cycle limit, a received vs
-- transmitted airtime split, and a top-talkers list built from packet
-- metadata. Same RF feed as RF Monitor; zero transmissions.
--
-- rf.stats() fields used (API 1): rx_packets, tx_packets,
-- tx_airtime_ms, chan_util_pct, duty_limit_pct.
--
-- 1.0.1: every number renders from INTEGER PARTS with %d only.
-- Float %-formats are not reliable on every host -- one printed
-- the raw double for the session average ("0.30000000000000004%").
-- The helpers below build one-decimal and whole-number text the
-- way Signal Meter 1.0.1's fmt_db1 does.

local MAX_SAMPLES = 60   -- chart history length (one sample per 2 s)

local load_series = {}   -- chan_util_pct history
local samples = 0
local load_sum = 0
local load_peak = 0
local last_util = nil
local rx_air_ms = 0      -- received airtime, summed from packet metadata
local talkers = {}       -- nodenum -> {count=, air_ms=}
local show_talkers = false

local draw_main, draw_talkers  -- forward declarations

local function name_of(num)
  if num == nil then return "unknown" end
  local n = node.get(num)
  if n ~= nil and n.name ~= nil and n.name ~= "" then return n.name end
  return string.format("%d", math.floor(num))
end

-- One-decimal text built from integer parts ("0.3"), "--" never
-- occurs here -- callers only pass real numbers.
local function fmt1(v)
  local neg = v < 0
  local a = neg and -v or v
  local whole = math.floor(a)
  local tenth = math.floor((a - whole) * 10 + 0.5)
  if tenth > 9 then whole, tenth = whole + 1, 0 end
  if whole == 0 and tenth == 0 then neg = false end
  return (neg and "-" or "") .. string.format("%d.%d", whole, tenth)
end

-- Whole-number text, rounded, from integer parts.
local function fmt0(v)
  local neg = v < 0
  local a = neg and -v or v
  local whole = math.floor(a + 0.5)
  if whole == 0 then neg = false end
  return (neg and "-" or "") .. string.format("%d", whole)
end

local function fmt_air(ms)
  if ms >= 60000 then
    return fmt1(ms / 60000) .. " min"
  end
  return fmt1(ms / 1000) .. " s"
end

draw_main = function()
  local w, _h = ui.size()
  ui.clear("#0a0a0a")
  ui.title("Airtime")
  local st = rf.stats()
  local util_txt = "--"
  if last_util ~= nil then util_txt = fmt1(last_util) .. "%" end
  local avg = 0
  if samples > 0 then avg = load_sum / samples end
  ui.text(8, 38, "Channel load  " .. util_txt, { color = "amber", size = 28 })
  ui.text(8, 76, "Session avg " .. fmt1(avg) .. "%   Peak " ..
    fmt1(load_peak) .. "%   Duty limit " .. fmt0(st.duty_limit_pct or 100) .. "%",
    { color = "dim" })
  local limit = st.duty_limit_pct or 100
  ui.chart({ load_series }, { min = 0, max = limit, fill = true })
  -- Received vs transmitted airtime split bar.
  local tx_ms = st.tx_airtime_ms or 0
  local total = rx_air_ms + tx_ms
  local rx_frac = 0.5
  if total > 0 then rx_frac = rx_air_ms / total end
  local bar_w = w - 16
  local rx_w = math.floor(bar_w * rx_frac)
  ui.rect(8, 196, rx_w, 14, { fill = "green" })
  ui.rect(8 + rx_w, 196, bar_w - rx_w, 14, { fill = "amber" })
  ui.text(8, 218, "Heard " .. fmt_air(rx_air_ms) .. "   Sent " .. fmt_air(tx_ms), { color = "dim" })
  ui.text(8, 240, string.format("RX %d packets   TX %d packets",
    math.floor(st.rx_packets or 0), math.floor(st.tx_packets or 0)), { color = "dim" })
  ui.button("Top talkers", { on_tap = function()
    show_talkers = true
    draw_talkers()
  end })
  ui.status("Who is eating the channel? Check Top talkers")
end

draw_talkers = function()
  ui.clear("#0a0a0a")
  ui.title("Top talkers")
  local rows = {}
  for num, t in pairs(talkers) do
    rows[#rows + 1] = { num = num, count = t.count, air_ms = t.air_ms }
  end
  table.sort(rows, function(a, b) return a.air_ms > b.air_ms end)
  local items = {}
  for i = 1, math.min(#rows, 10) do
    local r = rows[i]
    items[i] = string.format("%s  %d pkts  %s",
      name_of(r.num), math.floor(r.count), fmt_air(r.air_ms))
  end
  if #items == 0 then items[1] = "Nothing heard yet this session" end
  ui.list(items, {})
  ui.status("Any key or tap: back")
end

rf.on_packet(function(p)
  if p.from ~= nil then
    local t = talkers[p.from]
    if t == nil then
      t = { count = 0, air_ms = 0 }
      talkers[p.from] = t
    end
    t.count = t.count + 1
    t.air_ms = t.air_ms + (p.air_ms or 0)
  end
  rx_air_ms = rx_air_ms + (p.air_ms or 0)
end)

ui.on_key(function(_key)
  if show_talkers then
    show_talkers = false
    draw_main()
  end
end)

ui.on_tap(function(_x, _y)
  if show_talkers then
    show_talkers = false
    draw_main()
  end
end)

time.every(2000, function()
  local st = rf.stats()
  if st.chan_util_pct ~= nil then
    last_util = st.chan_util_pct
    load_series[#load_series + 1] = last_util
    if #load_series > MAX_SAMPLES then table.remove(load_series, 1) end
    samples = samples + 1
    load_sum = load_sum + last_util
    if last_util > load_peak then load_peak = last_util end
  end
  if not show_talkers then draw_main() end
end)

log.i("Airtime started")
draw_main()
