#pragma once
// Vehicle spawning through the game's own vehicle cheat (Xbox build 1794606036 only).
//
// `void Cheat_SpawnVehicle(u64 modelKey)` loads the model (streamed in or not), removes the previous
// cheat vehicle, needs 5 free vehicle-pool slots, and places the vehicle next to the player a moment
// later. No handle comes back and the player is not seated. Like every cheat effect it marks the
// profile as having used cheats.
//
// It is called from inside the game's cheat-input job (`Cheat_ProcessPadInput`, detoured here), the
// context the Z-ROX trainer (GPL-3.0-or-later) calls it from. Both addresses and the bytes they must
// start with come from Z-ROX's layout tables for this build; nothing is installed unless the bytes
// match. Script natives cannot create vehicles in this build (they crash off the script thread), so
// this is the only spawn path.
//
// Plugins reach it as the engine function VI_CHEAT_SPAWN_VEHICLE(u64 modelKey) -> int: 1 = queued for
// the next cheat-input job, 0 = not available (hook not installed).

#include "core/log.h"

#include <MinHook.h>
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>

namespace shvi::gta6 {

inline constexpr std::uint32_t kCheatPadInputRva = 0x01BAE8B0;
inline constexpr std::uint8_t kCheatPadInputBytes[] = {0x56, 0x57, 0x53, 0x48, 0x83, 0xec, 0x30, 0x8b,
                                                       0x35, 0x93, 0x56, 0xe0, 0x08, 0xb1, 0x01, 0x83,
                                                       0xce, 0x08, 0xe8, 0x49, 0xea, 0x40, 0x03};
inline constexpr std::uint32_t kCheatSpawnVehicleRva = 0x03011D30;
inline constexpr std::uint8_t kCheatSpawnVehicleBytes[] = {0x56, 0x48, 0x81, 0xec, 0xe0, 0x07, 0x00, 0x00,
                                                           0xc5, 0xf8, 0x29, 0xb4, 0x24, 0xd0, 0x07, 0x00,
                                                           0x00, 0x48, 0x8d, 0x74, 0x24, 0x2c, 0x45, 0x31};

struct CheatVehicleState {
    void (*padOriginal)() = nullptr;
    void (*spawn)(std::uint64_t) = nullptr;
    std::atomic<std::uint64_t> pending{0};
    std::atomic<DWORD> homeThread{0};
    std::atomic<int> logged{0};
};
inline CheatVehicleState g_cheatVehicle;

inline bool SehCheatSpawn(void (*fn)(std::uint64_t), std::uint64_t model) {
    __try {
        fn(model);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline void CheatPadInputDetour() {
    CheatVehicleState& s = g_cheatVehicle;
    DWORD me = GetCurrentThreadId(), none = 0;
    if (s.homeThread.compare_exchange_strong(none, me))
        SHVI_LOG("gta6: cheat-input job first ran on thread %lu", static_cast<unsigned long>(me));
    if (std::uint64_t model = s.pending.exchange(0)) {
        bool ok = SehCheatSpawn(s.spawn, model);
        if (s.logged.fetch_add(1) < 64)
            SHVI_LOG("gta6: cheat vehicle 0x%016llX on thread %lu: %s", static_cast<unsigned long long>(model),
                     static_cast<unsigned long>(me), ok ? "asked" : "FAULT");
    }
    s.padOriginal();
}

inline int CheatSpawnVehicleQueue(std::uint64_t model) {
    if (!g_cheatVehicle.padOriginal || !model) return 0;
    g_cheatVehicle.pending.store(model);
    return 1;
}

inline bool SehBytesMatch(std::uintptr_t at, const std::uint8_t* want, std::size_t n) {
    __try {
        return std::memcmp(reinterpret_cast<const void*>(at), want, n) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Installs the detour if this is the build the addresses were taken from. True when available.
inline bool InstallCheatVehicle(std::uintptr_t imageBase, std::size_t imageSize) {
    CheatVehicleState& s = g_cheatVehicle;
    if (s.padOriginal) return true;
    if (imageSize < kCheatSpawnVehicleRva + sizeof(kCheatSpawnVehicleBytes)) return false;
    const std::uintptr_t pad = imageBase + kCheatPadInputRva, spawn = imageBase + kCheatSpawnVehicleRva;
    if (!SehBytesMatch(pad, kCheatPadInputBytes, sizeof(kCheatPadInputBytes)) ||
        !SehBytesMatch(spawn, kCheatSpawnVehicleBytes, sizeof(kCheatSpawnVehicleBytes))) {
        SHVI_LOG("gta6: cheat vehicle spawn off (game code differs from build 1794606036)");
        return false;
    }
    MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) return false;
    void* original = nullptr;
    auto target = reinterpret_cast<void*>(pad);
    if (MH_CreateHook(target, reinterpret_cast<void*>(&CheatPadInputDetour), &original) != MH_OK) return false;
    s.spawn = reinterpret_cast<void (*)(std::uint64_t)>(spawn);
    s.padOriginal = reinterpret_cast<void (*)()>(original);
    if (MH_EnableHook(target) != MH_OK) {
        s.padOriginal = nullptr;
        MH_RemoveHook(target);
        return false;
    }
    SHVI_LOG("gta6: cheat vehicle spawn on (VI_CHEAT_SPAWN_VEHICLE)");
    return true;
}

}  // namespace shvi::gta6
