-- Stub host namespaces for LuaUnitsCheck (bare-JVM render test of
-- Flock Off's settings screen). UNITS and SEED_RADIUS are set by
-- the Java driver before this chunk runs. Rendered controls are
-- captured into CAP as "KIND: text" lines; button/field callbacks
-- are kept so the driver can tap and type like a user.

CAP = {}
BUTTONS = {}
FIELDS = {}
STORE = { view = "settings" }
if SEED_RADIUS ~= nil then STORE.radius = SEED_RADIUS end
LASTREG = nil

store = {
  get = function(k) return STORE[k] end,
  set = function(k, v) STORE[k] = v end,
}

ui = {
  clear = function(c) end,
  title = function(t) CAP[#CAP + 1] = "TITLE: " .. t end,
  status = function(s) end,
  text = function(x, y, s, o) CAP[#CAP + 1] = "TEXT: " .. s end,
  button = function(label, o)
    CAP[#CAP + 1] = "BUTTON: " .. label
    if o ~= nil and o.on_tap ~= nil then BUTTONS[label] = o.on_tap end
  end,
  field = function(id, label, value, cb)
    CAP[#CAP + 1] = "FIELD: " .. label .. " = " .. value
    FIELDS[id] = cb
  end,
  list = function(items, cb) CAP[#CAP + 1] = "LIST: " .. #items end,
}

alert = {
  state = function()
    return { registered = true, permission = "background",
             fixes = 0, last_alert = 0, units = UNITS }
  end,
  register = function(t) LASTREG = t return true end,
  unregister = function() return true end,
  mutes = function() return {} end,
  mute = function(id) end,
  unmute = function(id) end,
  on_alert = function(fn) end,
  open_settings = function() end,
}

map = {
  datapacks = function(f)
    return { { id = "alpr-us-ny", name = "ALPR Cameras — New York",
               state = "downloaded", date = 1762905600,
               cameras = 4837, update = false } }
  end,
  log = function() return {} end,
  marks = function(l) return {} end,
  on_callout = function(l, fn) end,
  on_packs_changed = function(fn) end,
  my_fix = function() return nil end,
  focus = function() end,
  open_packs = function(f) end,
  download_pack = function(id, cb) end,
  add_mark = function() return nil, "far" end,
  del_mark = function() end,
  share_text = function() end,
}

pos = { get = function() return nil end }

time = {
  now = function() return 1763000000 end,
  ["local"] = function() return { h = 12, m = 0, s = 0 } end,
}
