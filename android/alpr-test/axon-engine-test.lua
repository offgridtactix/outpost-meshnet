-- Engine assertions for AxonCheck, loaded as a separate chunk
-- AFTER the app boots; it reaches the module's locals through the
-- AXON_TEST hook the driver appended to the app chunk. The rule
-- injected here exists ONLY in this test: it stands in for a
-- future validated pack so the matching/persistence discipline
-- (spec 9.3) can be exercised end to end. The shipped pack in
-- main.lua stays empty and unvalidated.
local T = AXON_TEST
local function chk(name, cond)
  print((cond and "PASS " or "FAIL ") .. name)
end

T.pack.status = "validated"
T.pack.rules = { {
  oui = { "A1B2C3" },
  uuids = { "0000feaa-0000-1000-8000-00805f9b34fb" },
  mfr = { { company = 76, len = 9, digest = "D1" } },
} }

local function rec(hash, oui, uuid, comp, len, dig, rssi)
  return { id_hash = hash, oui = oui, rssi = rssi,
    uuids = uuid and { uuid } or {},
    mfr = comp and { { company = comp, len = len, digest = dig } }
      or {} }
end

local UUID = "0000feaa-0000-1000-8000-00805f9b34fb"
chk("oui+uuid (2 families) matches",
  T.match(rec("h1", "a1b2c3", UUID, nil, nil, nil, -60)) ~= nil)
chk("oui alone (1 family) does not match",
  T.match(rec("h1", "a1b2c3", nil, nil, nil, nil, -60)) == nil)
chk("uuid+mfr (2 families) matches",
  T.match(rec("h1", "ffffff", UUID, 76, 9, "d1", -70)) ~= nil)
chk("mfr digest mismatch drops that family",
  T.match(rec("h1", "ffffff", nil, 76, 9, "zz", -60)) == nil)
chk("rssi below -75 never matches",
  T.match(rec("h1", "a1b2c3", UUID, nil, nil, nil, -80)) == nil)
chk("no id_hash never matches",
  T.match({ oui = "a1b2c3", uuids = { UUID }, rssi = -60 }) == nil)

local good = rec("h1", "a1b2c3", UUID, nil, nil, nil, -60)
T.window({ good })
chk("no event after a single window", #T.events() == 0)
T.window({ good })
chk("event fires at 2 of 3 windows", #T.events() == 1)
T.window({ good })
chk("cooldown suppresses the repeat", #T.events() == 1)

local g2 = rec("h2", "a1b2c3", UUID, nil, nil, nil, -62)
T.window({ g2 })
T.window({})
T.window({ g2 })
chk("hit-miss-hit still fires (2 of 3)", #T.events() == 2)
print("AXON EVENTS STORE: " .. tostring(store.get("axon_events")))
