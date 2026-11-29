-- RF Monitor -- Outpost Expansion App (Sandbox API 1)
-- Your channel at a glance, and every packet you hear.
--
-- Tiles of live SNR / RSSI / noise floor, a scrolling signal chart
-- with the noise floor dashed underneath, and the most recent packets
-- heard with type, sender, SNR and hop count. Read-only: this app
-- never transmits. The host draws the Home signal widget natively;
-- this app declares it in its manifest and opens when it is tapped.
--
-- Written to the API-1 common subset (no //, no bitwise ops, no goto;
-- numbers are doubles on both hosts, so counts go through math.floor
-- before %d formatting).
--
-- 1.0.1: every number renders from INTEGER PARTS with %d only.
-- Float %-formats are not reliable on every host -- one printed
-- the raw double for the noise floor ("-70.60352541001546 dBm").
-- fmt_db1 is Signal Meter 1.0.1's helper, verbatim in spirit.

local MAX_SAMPLES = 60   -- chart history length
local MAX_PACKETS = 12   -- recent packet list length
local RATE_WINDOW = 60   -- seconds behind the packets/min figure

local sig_series = {}    -- SNR per sample (chart series 1)
local noise_series = {}  -- noise floor per sample (chart series 2, dashed)
local packets = {}       -- newest first: {from=, type=, snr=, rssi=, hops=, bytes=, air_ms=}
local packet_times = {}  -- epochs of recent packets, for the rate figure
local last_snr = nil
local last_rssi = nil
local detail = nil       -- packet entry open in the detail view, or nil

local draw_main, draw_detail  -- forward declarations

local function push(series, value)
  series[#series + 1] = value
  if #series > MAX_SAMPLES then table.remove(series, 1) end
end

local function name_of(num)
  if num == nil then return "unknown" end
  local n = node.get(num)
  if n ~= nil and n.name ~= nil and n.name ~= "" then return n.name end
  return string.format("%d", math.floor(num))
end

-- One-decimal text for a dB/dBm quantity ("-59.4"), built from
-- integer parts with %d only (see the header note).
local function fmt_db1(v)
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

local function rate_per_min(now)
  local cutoff = now - RATE_WINDOW
  local kept = {}
  for i = 1, #packet_times do
    if packet_times[i] >= cutoff then kept[#kept + 1] = packet_times[i] end
  end
  packet_times = kept
  return #kept
end

local function packet_label(p)
  local snr_txt = "--"
  if p.snr ~= nil then snr_txt = fmt0(p.snr) .. " dB" end
  local hops = math.floor(p.hops or 0)
  return string.format("%s  %s  %s  %d hop%s",
    p.type or "other", name_of(p.from), snr_txt,
    hops, (hops == 1) and "" or "s")
end

draw_main = function()
  ui.clear("#0a0a0a")
  ui.title("RF Monitor")
  local floor = rf.noise_floor()
  local snr_txt = "--"
  local rssi_txt = "--"
  local floor_txt = "--"
  if last_snr ~= nil then snr_txt = fmt_db1(last_snr) .. " dB" end
  if last_rssi ~= nil then rssi_txt = fmt0(last_rssi) .. " dBm" end
  if floor ~= nil then floor_txt = fmt0(floor) .. " dBm" end
  -- SNR *is* the margin over the noise floor, in dB.
  ui.text(8, 36, "SNR " .. snr_txt .. "   RSSI " .. rssi_txt, { color = "amber" })
  ui.text(8, 56, "Noise floor " .. floor_txt .. "   Margin " .. snr_txt, { color = "dim" })
  local st = rf.stats()
  local rate = rate_per_min(time.now())
  ui.text(8, 76, string.format("RX %d   TX %d   %d pkt/min",
    math.floor(st.rx_packets or 0), math.floor(st.tx_packets or 0), rate),
    { color = "dim" })
  ui.chart({ sig_series, noise_series }, { min = -25, max = 15, fill = true, dashed2 = true })
  local items = {}
  for i = 1, #packets do items[i] = packet_label(packets[i]) end
  if #items == 0 then items[1] = "No packets heard yet -- the channel is quiet" end
  ui.list(items, { on_select = function(idx)
    if packets[idx] ~= nil then
      detail = packets[idx]
      draw_detail()
    end
  end })
  ui.status("Tap a packet for detail")
end

draw_detail = function()
  local p = detail
  if p == nil then draw_main() return end
  ui.clear("#0a0a0a")
  ui.title("Packet detail")
  ui.text(8, 40, "Type  " .. (p.type or "other"), {})
  ui.text(8, 62, "From  " .. name_of(p.from) .. " (" ..
    string.format("%d", math.floor(p.from or 0)) .. ")", {})
  local snr_txt = "--"
  local rssi_txt = "--"
  if p.snr ~= nil then snr_txt = fmt_db1(p.snr) .. " dB" end
  if p.rssi ~= nil then rssi_txt = fmt0(p.rssi) .. " dBm" end
  ui.text(8, 84, "SNR   " .. snr_txt, {})
  ui.text(8, 106, "RSSI  " .. rssi_txt, {})
  ui.text(8, 128, "Hops  " .. string.format("%d", math.floor(p.hops or 0)), {})
  ui.text(8, 150, "Size  " .. string.format("%d", math.floor(p.bytes or 0)) .. " B", {})
  ui.text(8, 172, "Air   " .. string.format("%d", math.floor(p.air_ms or 0)) .. " ms of airtime", {})
  ui.status("Any key or tap: back to the monitor")
end

-- The RF feed: samples feed the chart and the tiles. Samples arrive
-- per heard packet and on idle ticks; the 1 s timer below repaints, so
-- a burst of packets never thrashes the screen.
rf.on_sample(function(s)
  if s.snr ~= nil then
    last_snr = s.snr
    push(sig_series, s.snr)
  end
  if s.rssi ~= nil then last_rssi = s.rssi end
  local nf = s.noise
  if nf == nil then nf = rf.noise_floor() end
  if nf ~= nil then push(noise_series, nf) end
end)

rf.on_packet(function(p)
  table.insert(packets, 1, {
    from = p.from, type = p.type, snr = p.snr, rssi = p.rssi,
    hops = p.hops, bytes = p.bytes, air_ms = p.air_ms,
  })
  if #packets > MAX_PACKETS then table.remove(packets) end
  packet_times[#packet_times + 1] = time.now()
end)

ui.on_key(function(_key)
  if detail ~= nil then
    detail = nil
    draw_main()
  end
end)

ui.on_tap(function(_x, _y)
  if detail ~= nil then
    detail = nil
    draw_main()
  end
end)

time.every(1000, function()
  if detail == nil then draw_main() end
end)

log.i("RF Monitor started")
draw_main()
