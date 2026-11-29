-- Stub host namespaces for AxonWatchCheck (bare-JVM test of the
-- standalone Axon Signal Watch app). Deliberately defines NO
-- `ble` global: that is today's host, which has no spec-8 scan
-- surface, and the app must boot and render honestly on it. It
-- also defines no map/alert/pos namespaces -- the standalone app
-- must not touch them. Rendered controls are captured into CAP
-- as "KIND: text" lines; button/field callbacks are kept so the
-- driver can tap like a user.

CAP = {}
BUTTONS = {}
FIELDS = {}
STORE = {}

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
  list = function(items, cb)
    CAP[#CAP + 1] = "LIST: " .. #items
    for i = 1, #items do CAP[#CAP + 1] = "ITEM: " .. items[i] end
  end,
}

time = {
  now = function() return 1763000000 end,
  ["local"] = function() return { h = 12, m = 0, s = 0 } end,
}
