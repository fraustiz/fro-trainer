# Lua scripts

FRO Trainer runs Lua 5.4 scripts. A script can add pages to the menu, run code every few milliseconds, call
game natives by name and, if it must, read and write memory. The host is `samples/trainer/fro_lua.hpp`; its
design follows gta6master's Lua host (MIT, see `NOTICE`).

## 1. Where scripts go

Put `.lua` files in `<game>\shvi\scripts\`, next to `shvi\plugins\trainer.asi`. The trainer creates the empty
folder the first time it runs and never writes into it.

- Scripts load once the player is in the world, in file-name order. Each file runs in its own sandbox: scripts
  cannot see each other.
- The menu has a **Scripts** entry: **Reload scripts** (stops every script and loads the folder again), one row
  per page a script added, and, under **Stopped**, one row per script that failed with its error (Enter shows it
  in the status line).
- Every script message goes to `shvi\shvi.log` as `lua <script>: ...` (`<script>` is the file name without
  `.lua`).
- `fro.native` needs the native table the README installs: `nativedb\db\1794606036\native_table_full.json`
  copied to `shvi\natives\1794606036.json`. With only the default table, natives outside it are not bound.

Examples are in [`samples/trainer/scripts/`](../samples/trainer/scripts): `hello.lua` (pages and ticks only) and
`player_tools.lua` (natives).

## 2. A first script

```lua
local count = 0
local enabled = false

fro.page("Hello", function(ui)
  ui.text("Pressed " .. count .. " time(s)")
  ui.button("Press me", function()
    count = count + 1
    fro.notify("Hello from Lua")
  end)
  ui.toggle("Log every second", function() return enabled end, function(on) enabled = on end)
end)

fro.on_tick(1000, function()
  if enabled then fro.log("tick, count is " .. count) end
end)
```

`fro.page` and `fro.on_tick` only register functions; the file's top level runs once, when the script loads.

## 3. API

### Pages and rows

`fro.page(title, function(ui) ... end)` adds a page under **Scripts**. Call it at the top level of the file (not
later). A script has at most 16 pages; titles are unique within a script.

The page function describes the page's rows. It runs when the page is shown: when the menu is built, when the
page is opened, every 250 ms while it is open, and right after one of its rows was used. So rows always show the
current state, and a page may show different rows each time. Keep it fast (it has the same 3 ms budget as any
callback). Inside it, `ui` adds rows in order (at most 200):

| Call | Row |
|---|---|
| `ui.text(text)` | A heading line. It cannot be selected. |
| `ui.button(label, fn)` | Enter runs `fn()`. |
| `ui.toggle(label, get, set)` | An on/off switch. It shows `get()`; changing it calls `set(on)` with a boolean. |
| `ui.int(label, min, max, get, set [, step])` | An integer changed with Left/Right by `step` (default 1), kept in `min..max`. Calls `set(value)`. |
| `ui.float(label, min, max, get, set [, step [, decimals]])` | The same for a number (step 0.1 and 2 decimals by default). |
| `ui.hint(text)` | The footer text of the row added last. |

`get` is a function that returns the value, or the value itself. `set` must be a function. Labels are one line
of at most 96 bytes.

Rows run only while the player exists; otherwise the status line says so.

### Ticks

`fro.on_tick(ms, fn)` runs `fn()` every `ms` milliseconds (16 to 60000), with the menu open or closed, while the
player exists. The first call comes `ms` after the script loaded. At the top level only; at most 16 per script.

### Messages

| Call | |
|---|---|
| `fro.log(value)` | Writes `lua <script>: <value>` to `shvi.log` (at most 1000 characters). `print(...)` does the same with its arguments separated by tabs. |
| `fro.notify(text)` | Shows `text` in the status line at the top left for 5 seconds. The log gets each new text once. |

### Player and time

| Call | Returns |
|---|---|
| `fro.player_ped()` | The player's ped as an entity `{lo, hi}`, or `nil` |
| `fro.player_vehicle()` | The vehicle the player uses, or `nil` |
| `fro.now()` | The trainer's clock in milliseconds |
| `fro.joaat(text)` | The game's hash of a name (lower-cased joaat), e.g. `fro.joaat("adder")` |
| `fro.script` | The script's name |

### Natives

`fro.native(name_or_hash, ...)` calls a native with the types of the native table and returns its result. The
name is the table's (`"GET_ENTITY_COORDS"`; lower case works). The hash is the native's 64-bit id, as an integer
(`0x6C660BB25792A0F9`) or a string (`"0x6C66..."`). Natives the table does not name are called `_0x<ID>`
(`"_0xC9441974E6FA0BD7"`).

```lua
local ped = fro.player_ped()
local pos = fro.native("GET_ENTITY_COORDS", ped, true)            -- {x = , y = , z = }
fro.native("SET_ENTITY_COORDS", ped, {pos.x, pos.y, pos.z + 5}, false, false, false, true, 0.0)
fro.native("SET_CLOCK_TIME", 22, 30, 0, false)
```

Arguments and results:

| Table type | Lua argument | Lua result |
|---|---|---|
| `int` | an integer from -2^31 to 2^32-1 (pushed sign-extended from 32 bits) | an integer, signed 32-bit |
| `uint` | an integer from -2^31 to 2^32-1 (pushed as 32 bits) | an integer, 0 to 2^32-1 |
| `any` | an integer (64 bits as is), a boolean (0/1) or a fraction (as a float) | the raw 64-bit cell as an integer |
| `bool` | a boolean (or a number: not 0 is true) | a boolean (the cell's low byte) |
| `float` | a number | a number |
| `entity` | `{lo, hi}`: two integers, as `fro.player_ped()` returns | `{lo, hi}` |
| `vector3` | `{x, y, z}` or `{x = , y = , z = }` | `{x = , y = , z = }` |
| `cellsN` (results only) | | an array of the first 4 raw cells |

The number of arguments must match the table. A native is refused, with an error, when it is not in the table,
when it is not bound in this build, when the table marks it as must-not-call, or when a parameter has a type this
list does not have (`string`: a script string reference).

`fro.invoke(name_or_hash, signature, ...)` is the raw form, for natives whose table types are wrong or `any`:

```lua
-- set an attribute rank by character key (an unnamed native)
fro.invoke(0xC9441974E6FA0BD7, {args = {"hash", "int", "int"}}, fro.joaat("jason"), 0, 100)
local heading = fro.invoke("GET_ENTITY_HEADING", {args = {"ped"}, returns = "float"}, fro.player_ped())
```

`args` lists the types, `returns` the result's type (`void` or missing: no result). The types are those above plus
the aliases `int32`, `uint32`/`hash`, `int64`/`uint64`/`pointer` (= `any`), `boolean`, `ped`/`vehicle`/`object`/
`guid` (= `entity`) and `vec3`. When the native table knows the native, the signature must have its number of
cells (an entity or a vector3 is two cells).

`fro.native_exists(name_or_hash)` tells whether a native can be called in this build.

Natives run synchronously on the game's script thread, inside the trainer's frame; their time counts against the
callback's budget.

### Memory (dangerous)

> **Danger.** These functions read and write the game's memory directly. A wrong address or value can crash the
> game, corrupt the current session or end up in your save. Nothing checks what a write means. Back up your saves
> and use them only with addresses you understand.

| Call | Returns |
|---|---|
| `fro.memory.read(address, type)` | The value, or `nil, error` |
| `fro.memory.write(address, type, value)` | `true`, or `nil, error` |
| `fro.memory.read_bytes(address, count)` | A string of 1 to 65536 bytes, or `nil, error` |
| `fro.memory.write_bytes(address, bytes)` | `true`, or `nil, error` |
| `fro.memory.find_pattern(pattern [, module [, section]])` | The address of the pattern's only match, or `nil, error` |
| `fro.memory.game_base()` | The game image's base address, or `nil` |

- Addresses are integers or `"0x..."` strings. Types: `bool`, `int8`, `uint8`, `int16`, `uint16`, `int32`,
  `uint32`, `int64`, `uint64`, `pointer`, `float`, `double`. A `uint64` or a `pointer` at or above 2^63 reads as a
  negative integer.
- Every page touched must be committed and readable. Writes go only to committed **read-write** pages (never to
  code, read-only data or guard pages), and every access runs under SEH, so a bad address returns an error
  instead of crashing. That does not make a write safe.
- `find_pattern` takes hex bytes and `??` (or `?`) wildcards separated by spaces, at most 256 bytes with one fixed
  byte at least, e.g. `"48 8B 05 ?? ?? ?? ?? 48 85 C0"`. `module` is `"game"` (default) or a loaded module's file
  name, `section` a PE section name (default `".text"`). No match and more than one match are errors. A scan runs
  on the game thread and can take tens of milliseconds over the game's code (that time is not charged to the
  script's budget, and results in the game image are cached): scan at load time and keep the address.

```lua
local base = fro.memory.game_base()
if base then
  local nt = base + fro.memory.read(base + 0x3C, "int32")                  -- e_lfanew
  fro.log(string.format("game image at 0x%X, build %d", base, fro.memory.read(nt + 8, "uint32")))
end
```

## 4. Sandbox and limits

Each script gets its own Lua state with:

- the base library without `dofile`, `loadfile`, `load` and `require`; `table`, `string`, `math` and `utf8`.
  There is no `io`, `os`, `package`, `debug` or `coroutine` (they are not even linked into `trainer.asi`).
  `print` writes to the log.
- **Text only**: precompiled (binary) chunks are refused. Files of more than 1 MiB are not loaded. A UTF-8 byte
  order mark is skipped. At most 64 scripts.
- **Memory**: 16 MiB per script. Past that an allocation fails with "not enough memory".
- **Time**: every entry into a script (a tick, a row, a page function) has 3 ms; the file's top level has 50 ms at
  load. A count hook reads the clock every 1000 instructions. Past the budget the call fails with "took longer
  than 3 ms", and from then on every instruction fails, so a script cannot catch its way out with `pcall`.
- `setmetatable` refuses metatables with `__gc`, and `xpcall` runs its message handler after the failed call
  returned: Lua runs both with hooks off, where the budget could not stop them. Without the debug library a script
  sees no other difference.

**When a script fails** (an error, the budget, the memory cap) it stops: its state is closed, its pages leave the
menu, its ticks stop, the status line shows `Lua <file> stopped: <error>`, the log gets the error with a stack
traceback, and **Scripts > Stopped** lists it. The other scripts keep running. **Reload scripts** loads it again.

What the limits do not cover:

- The budget is checked between Lua instructions. One call into the standard library is not interrupted: a string
  pattern with many quantifiers over a long string (`("a"):rep(1e5):find(("a*"):rep(20) .. "b")`) can freeze the
  game. So can a native that never returns.
- The memory functions can do anything a trainer can, including breaking the game (see above).

## 5. Building

CMake downloads `lua-5.4.8.tar.gz` from lua.org at configure time and checks its SHA-256
(`4F18DDAE154E793E46EEAB727C59EF1C0C0C2B744E7B94219710D76F530629AE`) before unpacking it. Its C files (not the
`lua` and `luac` programs) become the static library `lua54`, compiled as C++ so that a Lua error unwinds the
host's C++ frames. Only `trainer.asi` (`FRO_LUA=1`) and the tests link it; the PS5 and simulator builds of the
trainer have no Lua.

`tests/lua_tests.cpp` (ctest `trainer_lua`, `build\Release\shvi_lua_tests.exe [TestName]`) checks the host against
a fake game: pages and rows, ticks, natives and their conversions, the sandbox, the memory cap, the time budget,
failures, reload, the scripts folder and the memory functions.
