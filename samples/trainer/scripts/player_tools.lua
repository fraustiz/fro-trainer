-- player_tools.lua: game natives called by name. Copy it to <game>\shvi\scripts\, then choose Scripts > Reload
-- scripts. fro.native needs the full native table: nativedb\db\1794606036\native_table_full.json copied to
-- <game>\shvi\natives\1794606036.json (see the README). API: docs/LUA.md.

local NONE = {0, 0}   -- "no entity", for the damage source of SET_ENTITY_HEALTH
local keep_healthy = false

local function heal(ped)
  local max = fro.native("GET_ENTITY_MAX_HEALTH", ped, false)
  if fro.native("GET_ENTITY_HEALTH", ped) < max then
    fro.native("SET_ENTITY_HEALTH", ped, max, NONE, false, false)
  end
end

fro.page("Player tools", function(ui)
  local ped = fro.player_ped()
  if ped then
    local p = fro.native("GET_ENTITY_COORDS", ped, true)
    ui.text(string.format("Position %.1f  %.1f  %.1f", p.x, p.y, p.z))
  end

  ui.button("Heal", function()
    local me = fro.player_ped()
    if me then
      heal(me)
      fro.notify("Healed")
    end
  end)
  ui.toggle("Keep healthy", function() return keep_healthy end, function(on) keep_healthy = on end)
  ui.hint("Tops your health up twice a second")
  ui.button("Clear wanted level", function()
    local me = fro.player_ped()
    if me then fro.native("CLEAR_PLAYER_WANTED_LEVEL", me) end
  end)

  ui.int("Hour", 0, 23, function() return fro.native("GET_CLOCK_HOURS") end, function(h)
    fro.native("SET_CLOCK_TIME", h, fro.native("GET_CLOCK_MINUTES"), 0, false)
  end)

  local veh = fro.player_vehicle()
  if veh then
    ui.text(string.format("Speed %.0f km/h", fro.native("GET_ENTITY_SPEED", veh) * 3.6))
    ui.button("Repair and wash the vehicle", function()
      local v = fro.player_vehicle()
      if v then
        fro.native("SET_VEHICLE_FIXED", v)
        fro.native("SET_VEHICLE_DIRT_LEVEL", v, 0.0)
      end
    end)
  end
end)

fro.on_tick(500, function()
  if not keep_healthy then return end
  local ped = fro.player_ped()
  if ped then heal(ped) end
end)
