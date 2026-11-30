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

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace shvi::gta6 {

inline constexpr std::uint32_t kCheatPadInputRva = 0x01BAE8B0;
inline constexpr std::uint8_t kCheatPadInputBytes[] = {0x56, 0x57, 0x53, 0x48, 0x83, 0xec, 0x30, 0x8b,
                                                       0x35, 0x93, 0x56, 0xe0, 0x08, 0xb1, 0x01, 0x83,
                                                       0xce, 0x08, 0xe8, 0x49, 0xea, 0x40, 0x03};
inline constexpr std::uint32_t kCheatSpawnVehicleRva = 0x03011D30;
inline constexpr std::uint8_t kCheatSpawnVehicleBytes[] = {0x56, 0x48, 0x81, 0xec, 0xe0, 0x07, 0x00, 0x00,
                                                           0xc5, 0xf8, 0x29, 0xb4, 0x24, 0xd0, 0x07, 0x00,
                                                           0x00, 0x48, 0x8d, 0x74, 0x24, 0x2c, 0x45, 0x31};

// The vehicle catalog (also from Z-ROX's tables): the pool of every vehicle model the game defines
// (loaded or not), pinned by VehicleModels_HashAt's `mov rdx, [rip+X]`, and Text_GetString(label,
// emptyIfMissing) for the display name and make the game shows when you get in.
inline constexpr std::uint32_t kTextGetStringRva = 0x010FBF80;
inline constexpr std::uint8_t kTextGetStringBytes[] = {0x48, 0x83, 0xec, 0x28, 0x41, 0x89, 0xd0, 0x89, 0xca, 0x48, 0x8d, 0x4c,
                                                       0x24, 0x20, 0x48, 0xb8, 0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff};
inline constexpr std::uint32_t kVehicleModelHashAtRva = 0x04AAC670;
inline constexpr std::uint8_t kVehicleModelHashAtBytes[] = {0x56, 0x57, 0x48, 0x8b, 0x15, 0xc7, 0xd5, 0xa0, 0x05, 0x31, 0xc0, 0x39,
                                                            0x4a, 0x10, 0x76, 0x7a, 0x44, 0x8b, 0x42, 0x0c, 0x45, 0x85, 0xc0, 0x74};
inline constexpr std::uint32_t kVehicleModelPoolRva = 0x0A4B9C40;  // = HashAt + 9 + 0x05A0D5C7
// Inside Cheat_SpawnVehicle (0x143011D6B): `mov ecx, [rip+X]` reads the last cheat vehicle's entity id, the
// game deletes that vehicle, then `or dword [rip+X], 1FFFFh` marks the id empty; the new vehicle's id is
// stored there later. Doing the same `or` before the call keeps the previous vehicle in the world.
inline constexpr std::uint32_t kCheatHandleSiteRva = 0x03011D6B;
inline constexpr std::uint8_t kCheatHandleSiteBytes[] = {0x8b, 0x0d, 0xbf, 0x14, 0xa8, 0x03, 0xe8, 0x5a, 0xee, 0xdb, 0x01, 0x48,
                                                         0x85, 0xc0, 0x74, 0x14, 0x48, 0x89, 0xc1, 0x31, 0xd2, 0xe8, 0x5b, 0x8a,
                                                         0x9d, 0xfd, 0x81, 0x0d, 0xa1, 0x14, 0xa8, 0x03, 0xff, 0xff, 0x01, 0x00};
inline constexpr std::uint32_t kCheatHandleRva = 0x06A93230;  // = site + 6 + 0x03A814BF
// pool: storage +0x00, stride u32 +0x08, capacity u32 +0x0C, flags* +0x28 (u32 per slot), live mask u32 +0x30
// model info: u64 key +0x60, type byte +153 (low 3 bits, 5 = vehicle), name label u32 +0x118, make +0x11C,
// vehicle type u32 +0x1DC. The type values come from the IS_THIS_MODEL_A_* handlers (0x144A89720 to
// 0x144A89A20, helpers 0x14213BC50 to 0x14213BED0): 0 car, 1 plane, 2 quad bike, 5 helicopter, 7 motorbike,
// 8 bicycle (IS_THIS_MODEL_A_BIKE takes 7 and 8), 9 to 11 boat (a jet ski has bit 7 of byte +0x408),
// 12 and 13 train. 3, 4 and 6 are not tested by any of them.
struct CatalogEntry {
    std::uint64_t key = 0;
    std::string name, make;
    std::int32_t type = -1;
};

struct CheatVehicleState {
    void (*padOriginal)() = nullptr;
    void (*spawn)(std::uint64_t) = nullptr;
    const char* (*textGet)(std::uint32_t, std::uint8_t) = nullptr;
    std::uintptr_t modelPool = 0;  // address of the pool pointer
    std::uintptr_t cheatHandle = 0;  // the last cheat vehicle's entity id (u32)
    std::atomic<int> pendingFlags{0};  // 1 = keep the previous cheat vehicle
    // 0 nothing asked, 1 asked (read at the next cheat-input job), 2 ready
    std::atomic<int> catalogState{0};
    std::vector<CatalogEntry> catalog;  // written once (state 1 -> 2), then only read
    std::atomic<std::uint64_t> pending{0};
    std::atomic<DWORD> homeThread{0};
    std::atomic<int> logged{0};
};
inline CheatVehicleState g_cheatVehicle;

inline bool SehForgetCheatVehicle(std::uintptr_t handle) {
    __try {
        *reinterpret_cast<volatile std::uint32_t*>(handle) |= 0x1FFFFu;  // what the game itself does after deleting it
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline bool SehCheatSpawn(void (*fn)(std::uint64_t), std::uint64_t model) {
    __try {
        fn(model);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct RawPool {
    std::uintptr_t storage = 0, flags = 0;
    std::uint32_t stride = 0, capacity = 0, mask = 0;
};
inline bool Plausible(std::uintptr_t p) { return p >= 0x10000 && p < 0x7FFFFFFF0000ull && (p & 7) == 0; }
inline bool SehReadPool(std::uintptr_t global, RawPool* out) {
    __try {
        const std::uintptr_t p = *reinterpret_cast<const std::uintptr_t*>(global);
        if (!Plausible(p)) return false;
        out->storage = *reinterpret_cast<const std::uintptr_t*>(p + 0x00);
        out->stride = *reinterpret_cast<const std::uint32_t*>(p + 0x08);
        out->capacity = *reinterpret_cast<const std::uint32_t*>(p + 0x0C);
        out->flags = *reinterpret_cast<const std::uintptr_t*>(p + 0x28);
        out->mask = *reinterpret_cast<const std::uint32_t*>(p + 0x30);
        return Plausible(out->storage) && Plausible(out->flags) && out->stride && out->capacity && out->capacity < (1u << 17);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
struct RawModel {
    std::uint64_t key = 0;
    std::uint32_t nameLabel = 0, makeLabel = 0, type = 0;
    bool live = false, vehicle = false;
};
inline bool SehReadModel(const RawPool& pool, std::uint32_t i, RawModel* m) {
    __try {
        const std::uint32_t f = *reinterpret_cast<const std::uint32_t*>(pool.flags + 4ull * i);
        m->live = (pool.mask & ~f) == 0;
        if (!m->live) return true;
        const std::uintptr_t mi = pool.storage + static_cast<std::uintptr_t>(pool.stride) * i;
        m->vehicle = (*reinterpret_cast<const std::uint8_t*>(mi + 153) & 7) == 5;
        if (!m->vehicle) return true;
        m->key = *reinterpret_cast<const std::uint64_t*>(mi + 0x60);
        m->nameLabel = *reinterpret_cast<const std::uint32_t*>(mi + 0x118);
        m->makeLabel = *reinterpret_cast<const std::uint32_t*>(mi + 0x11C);
        m->type = *reinterpret_cast<const std::uint32_t*>(mi + 0x1DC);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// The text for a label, copied at once (a text block can unload). False if the call faulted.
inline bool SehText(const char* (*textGet)(std::uint32_t, std::uint8_t), std::uint32_t label, char* buf, std::size_t n) {
    buf[0] = 0;
    if (!label) return true;
    __try {
        const char* p = textGet(label, 1);
        std::size_t i = 0;
        if (p)
            for (; i + 1 < n && p[i]; ++i) buf[i] = p[i];
        buf[i] = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        buf[0] = 0;
        return false;
    }
}

// Runs on the cheat-input job, where Z-ROX reads the same catalog.
inline void BuildCatalog(CheatVehicleState& s) {
    std::vector<CatalogEntry> list;
    RawPool pool;
    int faults = 0;
    if (SehReadPool(s.modelPool, &pool)) {
        for (std::uint32_t i = 0; i < pool.capacity; ++i) {
            RawModel m;
            if (!SehReadModel(pool, i, &m)) {
                ++faults;
                continue;
            }
            if (!m.live || !m.vehicle || !m.key) continue;
            char name[96], make[64];
            if (!SehText(s.textGet, m.nameLabel, name, sizeof(name)) || !SehText(s.textGet, m.makeLabel, make, sizeof(make))) ++faults;
            CatalogEntry e;
            e.key = m.key;
            e.name = name;
            e.make = make;
            e.type = static_cast<std::int32_t>(m.type);
            if (e.name == "NULL") e.name.clear();
            if (e.make == "NULL") e.make.clear();
            list.push_back(std::move(e));
        }
    }
    // named models first, by make then name; the others last, by key
    std::sort(list.begin(), list.end(), [](const CatalogEntry& a, const CatalogEntry& b) {
        if (a.name.empty() != b.name.empty()) return b.name.empty();
        if (a.make.empty() != b.make.empty()) return b.make.empty();
        if (a.make != b.make) return a.make < b.make;
        if (a.name != b.name) return a.name < b.name;
        return a.key < b.key;
    });
    std::size_t named = 0;
    for (const auto& e : list) named += e.name.empty() ? 0 : 1;
    SHVI_LOG("gta6: vehicle catalog %zu models (%zu named), %d faults", list.size(), named, faults);
    s.catalog = std::move(list);
    s.catalogState.store(s.catalog.empty() ? 0 : 2);  // an empty pool (still loading) is asked again later
}

inline void CheatPadInputDetour() {
    CheatVehicleState& s = g_cheatVehicle;
    DWORD me = GetCurrentThreadId(), none = 0;
    if (s.homeThread.compare_exchange_strong(none, me))
        SHVI_LOG("gta6: cheat-input job first ran on thread %lu", static_cast<unsigned long>(me));
    if (s.catalogState.load() == 1 && s.textGet && s.modelPool) BuildCatalog(s);
    if (std::uint64_t model = s.pending.exchange(0)) {
        const int flags = s.pendingFlags.exchange(0);
        if ((flags & 1) && s.cheatHandle && !SehForgetCheatVehicle(s.cheatHandle)) SHVI_LOG("gta6: keeping the previous cheat vehicle faulted");
        bool ok = SehCheatSpawn(s.spawn, model);
        if (s.logged.fetch_add(1) < 64)
            SHVI_LOG("gta6: cheat vehicle 0x%016llX on thread %lu: %s", static_cast<unsigned long long>(model),
                     static_cast<unsigned long>(me), ok ? "asked" : "FAULT");
    }
    s.padOriginal();
}

// VI_CHEAT_SPAWN_VEHICLE(u64 model, i32 flags): flags 1 keeps the previous cheat vehicle (when this build's
// code was recognised). 1 = queued, 0 = not available.
inline int CheatSpawnVehicleQueue(std::uint64_t model, std::int32_t flags) {
    if (!g_cheatVehicle.padOriginal || !model) return 0;
    g_cheatVehicle.pendingFlags.store(flags);
    g_cheatVehicle.pending.store(model);
    return 1;
}

// VI_VEHICLE_CATALOG() -> int: the number of models once read; -1 while it is being read (and asks for
// it); -2 when this build has no catalog.
inline int VehicleCatalog() {
    CheatVehicleState& s = g_cheatVehicle;
    if (!s.padOriginal || !s.textGet || !s.modelPool) return -2;
    int st = s.catalogState.load();
    if (st == 2) return static_cast<int>(s.catalog.size());
    if (st == 0) s.catalogState.store(1);
    return -1;
}
inline const CatalogEntry* CatalogAt(std::int32_t i) {
    CheatVehicleState& s = g_cheatVehicle;
    if (s.catalogState.load() != 2 || i < 0 || static_cast<std::size_t>(i) >= s.catalog.size()) return nullptr;
    return &s.catalog[static_cast<std::size_t>(i)];
}
inline std::uint64_t VehicleCatalogKey(std::int32_t i) {
    const CatalogEntry* e = CatalogAt(i);
    return e ? e->key : 0;
}
inline const char* VehicleCatalogName(std::int32_t i) {
    const CatalogEntry* e = CatalogAt(i);
    return e ? e->name.c_str() : "";
}
inline const char* VehicleCatalogMake(std::int32_t i) {
    const CatalogEntry* e = CatalogAt(i);
    return e ? e->make.c_str() : "";
}
// The vehicle type (see CatalogEntry), -1 when out of range.
inline std::int32_t VehicleCatalogType(std::int32_t i) {
    const CatalogEntry* e = CatalogAt(i);
    return e ? e->type : -1;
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
    const std::uintptr_t text = imageBase + kTextGetStringRva, hashAt = imageBase + kVehicleModelHashAtRva;
    if (SehBytesMatch(text, kTextGetStringBytes, sizeof(kTextGetStringBytes)) &&
        SehBytesMatch(hashAt, kVehicleModelHashAtBytes, sizeof(kVehicleModelHashAtBytes))) {
        s.textGet = reinterpret_cast<const char* (*)(std::uint32_t, std::uint8_t)>(text);
        s.modelPool = imageBase + kVehicleModelPoolRva;
        SHVI_LOG("gta6: vehicle catalog on (VI_VEHICLE_CATALOG)");
    } else {
        SHVI_LOG("gta6: vehicle catalog off (game code differs from build 1794606036)");
    }
    if (SehBytesMatch(imageBase + kCheatHandleSiteRva, kCheatHandleSiteBytes, sizeof(kCheatHandleSiteBytes))) {
        s.cheatHandle = imageBase + kCheatHandleRva;
        SHVI_LOG("gta6: keeping the previous cheat vehicle is possible");
    } else {
        SHVI_LOG("gta6: keeping the previous cheat vehicle off (game code differs from build 1794606036)");
    }
    return true;
}

}  // namespace shvi::gta6
