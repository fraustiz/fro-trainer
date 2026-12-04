-- hello.lua: a FRO Trainer script with one page of each kind of row and a tick. No natives.
-- Copy it to <game>\shvi\scripts\, then choose Scripts > Reload scripts in the menu. API: docs/LUA.md.

local greeted = 0
local chatty = false
local every = 5   -- seconds between two log lines
local volume = 0.5

fro.page("Hello", function(ui)
  ui.text("Greeted " .. greeted .. " time(s)")
  ui.button("Say hello", function()
    greeted = greeted + 1
    fro.notify("Hello from Lua (" .. greeted .. ")")
  end)
  ui.hint("Shows a line at the top left of the screen")
  ui.toggle("Write to the log", function() return chatty end, function(on) chatty = on end)
  ui.int("Every (seconds)", 1, 60, function() return every end, function(v) every = v end)
  ui.float("Volume", 0, 1, function() return volume end, function(v) volume = v end, 0.1, 1)
end)

local last = fro.now()
fro.on_tick(1000, function()
  if chatty and fro.now() - last >= every * 1000 then
    last = fro.now()
    fro.log(string.format("still here: greeted %d time(s), volume %.1f", greeted, volume))
  end
end)
