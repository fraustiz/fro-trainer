# Native console, native call tracer and hot reload

Written 2026-12-04. Three developer tools in the core (`shvi_core.dll`), for the GTA VI Xbox build
1794606036 under VIctory:

- **the native console**: type a native's name and its arguments, Enter calls it on the game's script thread;
- **the native call tracer**: from the console, log the calls the game's own scripts make to chosen natives,
  or count every native's calls;
- **hot reload**: plugins load from copies, so `trainer.asi` (or any plugin) can be rebuilt and loaded again
  without restarting the game.

None of the three has run in the game yet. They are covered by unit tests (`tests/tests.cpp`, `console_*`,
`native_tracer_*`, `hot_reload_*`, `fiber_purge_*`, `callback_list_remove_owner_*`; `tests/trainer_tests.cpp`,
`TestConsoleRow`, `TestSwitchAllOffBeforeUnload`), which run the tracer's detours on fake handlers.

They follow ViceHook's console, tracer and hot reload (MIT, Copyright (c) 2026 Ethan Aldrich, see `NOTICE`):
the commands, argument rules, result formatting, trace modes and reload order are its; the code is written
again for this core.

## Files

| File | What |
|---|---|
| `src/core/native_console.h`, `.cpp` | Parsing, argument decoding, formatting, completion, history, `console.run`, trace filter, the `Console` class. No game calls: the core hands in callbacks |
| `src/core/hot_reload.h` | Copy folder names, which old folders to sweep, copy path to original path |
| `src/core/core_main.cpp` | Keys (window procedure), drawing, the console's native calls, `console.log` / `console.run`, hot reload, the `VI_CONSOLE_*` bindings |
| `src/games/gta6/vi_native_trace.h` | The tracer: slots, thunks, detours, the three modes, `VI_TRACE_*` |
| `src/core/fiber_scheduler.*` | `PurgeOwner`: drops a plugin's scripts at once (hot reload) |
| `src/core/callbacks.h` | `RemoveOwnerAndWait`: waits for a key callback still running on the window thread |
| `samples/trainer/` | Misc > Tools > **Console**; `shvi_plugin_unload` (switches its toggles off); the updater's thread keeps the module loaded |

Files in the game folder:

| File | What |
|---|---|
| `shvi\console.log` | Everything the console printed, with the time (appended, one `--- session start ---` per start) |
| `shvi\console.run` | Lines run when the file changes (below) |
| `shvi\trace.log` | The tracer's output (appended) |
| `shvi\console.off` | If it exists: no console |
| `shvi\hot_reload.on` | If it exists (or `SHVI_HOT_RELOAD=1`): plugins load from copies, Insert reloads them |

## The console

### Opening it

- **The key left of 1**: `` ` `` on US QWERTY (VK_OEM_3), `²` on French AZERTY (VK_OEM_7), `` ` `` on UK
  (VK_OEM_8). The core checks the scan code (0x29, not extended), which is the same on all of them, so the
  virtual key does not matter. Held, it does not repeat.
- **Trainer**: Misc > Tools > **Console** (calls `VI_CONSOLE_OPEN`).

The console works while plugins run (the game-ready gate is open). When the gate closes (a loading screen, the
online guard), it closes and lets keys through.

While it is open, every key press and every character goes to the console only: neither the plugins' key
handlers (the trainer's menu, F4) nor the game's window procedure see them. Key releases still pass, so a key
held when the console opened is not left held in the game. Alt combinations (Alt+Tab, Alt+F4) still reach the
game. Each frame it is open, the core also calls `UI_DISABLE_TYPING_CONTROLS` and `UI_DISABLE_MENU_CONTROLS`
(the same controls the trainer holds back while typing a search), in case the game reads the keyboard another
way than window messages. The mouse is not held back.

Text comes from the keyboard layout (`ToUnicode` with the shift, AltGr and caps state), so AZERTY types as
printed on the keys.

| Key | |
|---|---|
| Enter | Run the line (it is queued and runs at the next frame, on the script thread) |
| Esc, key left of 1 | Close |
| Tab | Complete the word: the first suggestion, plus a space after a first word |
| Up / Down | History (100 lines, the line being typed is kept); a repeat of the last line is not stored twice |
| Left / Right / Home / End, Backspace / Delete | Edit |
| PgUp / PgDn | Scroll the output 8 lines |
| Ctrl+V | Paste (line breaks and tabs become spaces) |

The panel covers the top of the screen: 20 output lines, the input line with `|` at the cursor, then below it
the signature of the native named first (the parameter being typed in brackets) and up to 8 suggestions (prefix
matches first, then names containing the word; console commands too). The output keeps 400 lines (the oldest
100 go when it is full). Echoed lines are blue, results white, errors red. A notice (a count that ended, a
reload) shows for 4 s at the top while the console is closed.

### Calling natives

```
NAME arg arg ...
```

`NAME` is any native of the installed table (`shvi\natives\<build>.json`, any case, unnamed ones as
`_0x<id>`). Commas and parentheses are separators, so `SET_ENTITY_COORDS(me, here, 0, 0, 0, 0, 0)` works too.
The arguments are read by the table's parameter types:

| Type | Accepts |
|---|---|
| int | `12`, `-3` (a decimal fitting 32 bits is sign-extended like the VM does), `0x1F` (as typed, up to 64 bits), `"text"` (its 32-bit joaat, lower-cased), `true` / `false` (also `on`/`off`, `yes`/`no`), `$n`, `&n` |
| uint | the same; values are zero-extended (64-bit model keys pass whole) |
| float | `1.5`, `-2`, `.5`, `1e3`, `1.5f`, `$n` |
| bool | `true` / `false` / `on` / `off` / `yes` / `no`, a number (non-zero = true), `$n` |
| any | `"text"` (joaat), a float if it has a `.` or ends in `f`, an integer, a bool word, `&n`, `$n` |
| entity | `me` / `player` (PLAYER_PED_ID), `veh` / `vehicle` (GET_VEHICLE_PED_IS_USING(me, false)), `$n`, `0` / `null` / `none`, `lo:hi` (the two cells, hex or decimal) |
| vector3 | three numbers `x y z`, or `here` / `pos` (GET_ENTITY_COORDS(me, false)), or `$n` |
| string | `"text"` (a pointer to that text), `null`, `&n`, an address |

- `$n` is the n-th result since the game started (1-based); an entity or vector3 result passes both its cells.
- `&0` .. `&7` are eight 64-byte buffers. Each use zeroes the buffer and passes its address; after the call the
  console prints `&n = ` and its first four 8-byte cells. Use them for out parameters (`any` in the table).
- A native whose table entry lists no parameter types (only a cell count), or a name that is bound but not in
  the table (an engine function such as `VI_GET_JASON_VEHICLE_SERVICE`), takes every argument as `any`, and
  `me` / `here` / `$n` give their two cells.
- Up to 32 argument cells. A wrong or missing argument stops the line before anything is called:
  `missing argument 2 (bool); GET_ENTITY_COORDS takes 2`, `too many arguments; ...`,
  `argument 2 (vector3): needs x y z, got 2 numbers`, `argument 1 (float): can't read 'abc'`.

The call goes through the same path as a plugin's (the invoker): the online guard, the deny list
(`shvi\denylist.txt`), the crossmap, SEH around the handler. Refused: a name the table marks `deny`, a name
not bound in this build, a native returning more than 4 cells (`cells6`, `cells10`), the game's WAIT.

Results are printed by the table's return type and kept as `$n`:

```
> GET_ENTITY_COORDS me false
$2 = (-812.30, 175.10, 72.80)   GET_ENTITY_COORDS
> STAT_GET_INT "SP0_CASH" &0 -1
$3 = true   STAT_GET_INT
&0 = 0x2710 0x0 0x0 0x0
```

| Type | Printed as |
|---|---|
| int | signed 32-bit |
| uint | `0x%08X`, or 16 digits when the high half is set |
| float | `%g` |
| bool | `true` / `false` (low byte) |
| entity | `entity 0xLO:0xHI`, or `none` |
| vector3 | `(x, y, z)` |
| any | decimal up to 0xFFFF, else hex; then `"text"` if it points at a readable printable string (2 to 96 characters), or `(1.5f?)` if its 32 bits read as a plausible float |
| none | `NAME: done` |

A handler that faults prints `NAME faulted (wrong arguments?)`; the game goes on.

### Commands

| Command | |
|---|---|
| `help` | The commands and argument forms |
| `find TEXT` | Natives whose name contains TEXT, with their signatures (40 shown) |
| `info NAME` / `info 0xID` | Signature, handler id, rva, cell count, confidence, bound or not |
| `trace ...`, `untrace` | The tracer (below) |
| `reload` | Hot reload (below) |
| `clear` | Clear the output |
| `# ...` | A comment |

### console.run

`shvi\console.run` is checked every 500 ms. When its time stamp changes (and then holds still for one check,
so a file being saved is not read half written), its lines run as if typed, prefixed `run>` in the output.
Blank lines and `#` lines are skipped; `wait MS` pauses the following lines (up to 600 000 ms). A new change
replaces what is left of the previous run. The time stamp the file had when the game started does not run it:
save it again. Example:

```
# where am I, and what is near
GET_ENTITY_COORDS me false
wait 2000
trace count 10
```

## The native call tracer

From the console:

| Command | |
|---|---|
| `trace NAME`, `trace PREFIX*`, `trace 0xID` | Trace these natives (several patterns allowed; `0xID` is the handler id from the table). Adds to what is traced |
| `trace count [s]` | Count every native's calls for s seconds (1 to 300, default 10), then write the sorted list |
| `trace` | Status |
| `untrace` (or `trace stop`) | Stop, write the totals |

**Trace** writes each *distinct* call the game makes (same arguments and same result = the same call) once to
`shvi\trace.log`, decoded by the table's types, at most 40 per native, at most 1000 natives at once:

```
14:02:11.532 === trace GET_ENTITY_*: 212 natives ===
14:02:11.548 [tid 9120 script 000002A1F3C04E00 prog 0x5B5EEFFE] GET_ENTITY_COORDS(entity 0x6000A:0x1, false) -> (-812.30, 175.10, 72.80)
14:02:19.004 === trace stopped: totals ===
14:02:19.004       3410 calls, 40 distinct written  GET_ENTITY_COORDS
```

`tid` is the OS thread; `script` is the script thread `script_call` is running there (`prog` the name hash of its
root program), when there is one. Calls the core and the plugins make (anything inside the core's tick: the
console, the trainer) are not traced.

**Count** detours every native of the table and counts the game's calls; when the time is up (checked each frame),
it writes `calls  calls/s  NAME` sorted by calls and the console shows a notice.

How: one slot per native of the table, each with a 32-byte thunk (`mov rdx, slot; mov rax, entry; jmp rax`).
A MinHook detour on the handler jumps to the thunk (handlers take only rcx, the context, so rdx is free). The
handler always runs unchanged; the engine's id query (`argCount < 0`) passes untouched. A detour is created the
first time its native is traced, after checking that the handler still carries the table's id (else the native
is skipped and counted as such), then only enabled and disabled. Slots, thunks and detours are never freed (a
game thread may still be inside one).

The tracer from the start of a session is the same machinery: `SHVI_TRACE_NATIVES=NAME,NAME,...` and
`SHVI_TRACE_RVA_RANGE=0xLO-0xHI` still log every call (raw cells, the 32 bytes behind pointer cells, the
result; 300 lines per native, 40 for the range) to `shvi\shvi.log`, the calls of the core and plugins included,
as before. `untrace` leaves those on.

## Engine bindings

| Name | Signature | |
|---|---|---|
| `VI_CONSOLE_OPEN` | `int()` | Opens the console; 0 when it cannot (plugins paused, console off) |
| `VI_CONSOLE_IS_OPEN` | `bool()` | |
| `VI_TRACE_COMMAND` | `const char*(const char* args)` | `args` as after `trace` (`"GET_*"`, `"count 10"`, `"stop"`, `""`); returns the reply line, valid until the next call on that thread |
| `VI_TRACE_POLL` | `const char*()` | The message of a count that ended by itself, once; else null |

`VI_CONSOLE_*` are served by the core itself (before the profile's names); `VI_TRACE_*` by the GTA VI profile,
when the native table bound for this build. A plugin calls them like any engine name
(`shvi::invoke<int>(shvi::sdk::EngineHash("VI_CONSOLE_OPEN"))`).

## Hot reload

### How the core runs plugins (what a reload has to undo)

- `LoadPlugins` maps each `shvi\plugins\*.asi` and calls its `shvi_plugin_load`. Everything a plugin registers
  is filed under its module: script fibers (`script_register`), tick callbacks, key callbacks
  (`keyboard_register`, owner = the module holding the function) and present callbacks.
- Script fibers run once per frame inside the core's tick, on the game's script thread, each until it calls
  `WAIT`, which switches back to the tick. At the end of the tick every fiber is suspended in a wait: no plugin
  code is on the game thread's stack.
- Key callbacks run on the window thread, any time. Present callbacks run on the present thread, under the
  overlay's lock. A plugin may start its own threads (the trainer's updater does, for HTTPS).
- Before this change a plugin was never unloaded (`RemoveTick` only switches the tick off).

### Decision

It can be done safely for plugins that keep to the rules below, so it is implemented, but **off by default**:
it adds two process-wide detours, and Insert would otherwise reset a player's trainer. Turn it on with
`shvi\hot_reload.on` (or `SHVI_HOT_RELOAD=1`) and start the game.

### How it works

At start (with it on):

1. `GetModuleFileNameW` / `GetModuleFileNameA` (kernelbase) get MinHook detours: for a module whose path is
   `%TEMP%\shvi\<pid>-<n>\<file>`, they answer `<game>\shvi\plugins\<file>`, with the API's truncation rules.
   A plugin finds its data folder through it (`shvi_mod_data_dir`), and the trainer its update target. If the
   detours cannot be made, plugins load in place and there is no reload.
2. Copy folders under `%TEMP%\shvi` of processes that are gone are deleted.
3. `shvi\plugins` is added to the DLL search path (`AddDllDirectory`), so a plugin's own DLLs next to it are found.
4. Each plugin is copied to `%TEMP%\shvi\<pid>-1\` and loaded from there
   (`LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS`). A copy that fails loads in place.

**Insert** (console closed) or the console's `reload` asks for a reload. It runs at the end of that frame's tick,
after the script fibers ran:

1. Each plugin's `shvi_plugin_unload` export, if it has one, is called (game thread, natives allowed).
2. Its scripts are dropped and their fibers deleted at once (`FiberScheduler::PurgeOwner`), its tick and present
   callbacks removed (the present one waits for a present in flight), its key callbacks removed, waiting up to
   2 s for one still running on the window thread (if it is still running then, the module is left loaded).
3. `FreeLibrary`, in reverse load order.
4. The old copy folder is deleted (if a module is still mapped, at a later start).
5. The plugins load again from fresh copies in `<pid>-<n+1>`. The console shows
   `plugins reloaded: 1 unloaded, 1 loaded (generation 2)`.

To work on the trainer: start the game with `shvi\hot_reload.on`, rebuild `trainer.asi` straight into
`<game>\shvi\plugins\` (the file is not locked: the game runs the copy), press Insert.

Without hot reload (the default), the manual path is unchanged: quit the game, replace the `.asi`, start again.

### What a plugin must do itself

- **Stop its own threads** in `shvi_plugin_unload` or `DLL_PROCESS_DETACH`, or keep its module loaded while they
  run. The trainer's updater thread takes a reference on the trainer's module and ends with
  `FreeLibraryAndExitThread`: a reload during an update check frees the old trainer when the check ends.
- **Remove its own detours** on game code (none in the trainer).
- **Undo game state it holds**: the trainer's `shvi_plugin_unload` switches every toggle that is on off once
  (god mode, no-clip, the core's ammo and damage hooks...), so the reloaded trainer starts from a clean game.

### Limits

- Objects on a dropped script's fiber stack are not destroyed (the fiber and its stack are deleted where it
  waits): the heap memory and handles they own leak on each reload (for the trainer: its feature list, menu and
  vehicle catalog; not measured). Pins it took (`script_object_pin`) are not released.
- A plugin whose `shvi_plugin_load` failed stays loaded, as before; each reload loads another copy of it.
- Anything else a plugin handed to the game that points into its image (a string or callback the game keeps)
  dangles after `FreeLibrary`. The trainer hands none that we know of.
- The detours change `GetModuleFileName` for the whole process, for paths under `%TEMP%\shvi` only.

## Not verified in game

- That the game sees no key presses while the console is open (the window procedure is ours; if the game also
  reads raw input, only the disabled controls are held back).
- Drawing sizes (text scale 0.26, 20 output lines; the panel covers the top 41 % of the screen).
- MinHook detours on hundreds of handlers at once (`trace count`, `trace GET_*`): ViceHook does the same on this
  build, but here it is only tested on fake handlers.
- Hot reload under VIctory: the `GetModuleFileName` detours, `LoadLibraryEx` from `%TEMP%`, freeing the trainer
  in the middle of the game.
