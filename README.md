# FRO Trainer

A trainer (mod menu) for GTA VI story mode.

It targets a single build of the game: the Xbox Series exe `game_scarlett_master.exe` 1.0.2.1 (timestamp 1794606036),
run on PC by a compatibility layer based on VIctory. On any other build, ScriptHook turns off whatever it does not
recognise.

## Installing

With the game closed, in the `shvi\` folder next to `game_scarlett_master.exe`:

| File | Role |
|---|---|
| `shvi\shvi_core.dll` | ScriptHook VI |
| `shvi\plugins\trainer.asi` | the trainer |
| `shvi\natives\1794606036.json` | the table of the game's functions: copy `nativedb\db\1794606036\native_table_full.json` |

The VIctory layer must load the core: `VICTORY_LOAD_DLLS=<game>\shvi\shvi_core.dll`
(patch [`hosts/victory/load_host_dlls.patch`](hosts/victory/load_host_dlls.patch)).

**Updates:** the "FRO Trainer update" line of the menu downloads the latest version published here
(`trainer.asi` and `shvi_core.dll`, SHA-256 checked). It takes effect at the next launch.
`FRO_NO_UPDATE_CHECK=1` skips the check at startup.

## Controls

| Action | Keyboard | Controller |
|---|---|---|
| Open, close | F4 | RB + D-pad left |
| Move | arrow keys, or numpad 8 / 2 | D-pad |
| Change a value | left / right, or numpad 4 / 6 | D-pad left / right |
| Confirm | Enter, or numpad 5 | A |
| Back | Backspace, or numpad 0 | B |
| Natives console | the key left of 1 (`²` on AZERTY, `` ` `` on QWERTY) | |

In the vehicle lists, typing letters or digits starts a search, and **right arrow** adds the vehicle to the
favourites or removes it.

## The menu

- **Vehicles**: the game's whole catalogue (cars, motorbikes, bicycles, quads, helicopters, planes, boats,
  trains), sorted by type, then by make. The vehicle appears next to you through the game's vehicle cheat.
  - **Favorites** at the top of the page (pink heart), kept in `shvi\trainer_favorites.txt`.
  - Options: get in the driver's seat, keep the previous vehicle.
  - At least 3 s between two spawns. If you are already in a vehicle, you stay in it and the new one appears
    next to you.
- **Player**: health, police wanted level, abilities, movement, appearance, story characters.
  - **Money > Cash**: Jason's or Lucia's cash goes up to $20,000, the game's cap. At $0 the game deletes the
    character's money: withdraw a little at an ATM first.
  - **Money > Cash: add through the game**: adds cash through a real game transaction, without going over
    $20,000.
  - **Money > Bank**: pick your BuckMe cap ($15,000, $100,000, $500,000 or $2,000,000, the lowest by default),
    then fill the current account up to it. The level shows in the BuckMe app. Above the cap, the game refuses
    to pay from the account, for purchases and withdrawals alike.
  - **Progress**: ranks of the four skills, criminal record level, relationship points. These settings stay in
    the save.
  - **Abilities**: stamina drain and recharge multipliers.
  - **Health > God mode (drops damage to you)**: the game no longer applies any damage to you (the car you are
    in can still take some).
- **Weapons**: ammo, weapon collections, weapon in hand, explosive bullets, one-shot kills, weapons allowed where
  the game blocks them. The collection search finds the one that gives the chosen weapon, or the largest one.
  - **Ammo**: ammo that no longer goes down (clip and reserve), and **Jam everyone else's guns**, which empties
    everyone else's weapons, mission allies included.
- **Vehicle** (the one you are sitting in): condition, driving, lights and doors.
  - **Condition**: refuel or recharge once or keep it full, bulletproof tyres (they stay bulletproof when you get
    out, until you get into another vehicle).
  - **Driving**: nitro kit kept full, engine power x1 to x50.
  - **Paint**: primary and secondary colour.
  - **Tracker**: lists the car's items in the log, and **Remove tracker** (press it twice) takes the tracker
    off, red one included. Save first: the car stays without a tracker.
  - **Personal vehicle > Replace Jason's personal vehicle** and **Replace Lucia's personal vehicle**: the car
    the character is sitting in becomes their personal vehicle. It replaces the previous one, which may leave
    the garage. Wait for the confirmation before saving. Lucia's is experimental.
- **Spawn**: story characters, models, clearing the area around you.
- **Teleport**: waypoint (through the game's own teleport), saved positions, coordinates, no-clip.
- **Time** and **Weather**: time of day, presets, game speed; weather, rain, wind.
- **World**: traffic, pedestrians, actions around you, map, gravity.
- **Misc**: screen and sound, radio, log, **Console** (the core's natives console, see
  [`docs/CONSOLE.md`](docs/CONSOLE.md)), and **First-person view**, the game's own first-person view (the one it
  shows while the phone is held up).
- **Settings**: menu size (kept in `shvi\trainer_settings.txt`), reapply interval, status line.
- **Scripts**: the Lua 5.4 scripts placed in `shvi\scripts\` (created empty at first launch), their pages, the
  ones that stopped along with their error, and **Reload scripts**. API and examples:
  [`docs/LUA.md`](docs/LUA.md) and [`samples/trainer/scripts`](samples/trainer/scripts).

The `EXP` badge marks an experimental feature. A blocked feature shows why.
Every action writes what it did to `shvi\shvi.log`.

The separate plugin `klbf_radio.asi` ([`samples/klbf_radio`](samples/klbf_radio)) passes the radio station you
are listening to on to KLBF (`Local\KlbfRadioState`).

## Building

Visual Studio 2022 (MSVC, MASM) and CMake 3.24 or later. MinHook, Dear ImGui, Zydis and Lua 5.4.8 are
downloaded at configure time.

```bat
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

Outputs: `build\Release\shvi_core.dll` and `build\shvi\plugins\trainer.asi`. The trainer tests alone:
`build\Release\shvi_trainer_tests.exe`. The trainer lives in [`samples/trainer`](samples/trainer).

## Publishing a release

1. Bump `fro::kVersion` in `samples/trainer/fro_update.hpp`, build, run the tests.
2. Push, then publish both files under these exact names:
   `gh release create v0.2.0 build/shvi/plugins/trainer.asi build/Release/shvi_core.dll --title "FRO Trainer 0.2.0"`.

The menu offers the update as soon as the tag of the latest release is newer than its own version.

## Licence

See [LICENSE](LICENSE) and [NOTICE](NOTICE). This repository contains no game files.
