#pragma once
// Ammo and damage hooks (Xbox build 1794606036 only): "jam their guns", unlimited ammo for the player's own
// weapons, and god mode by dropping the damage events whose victim is the player.
//
// Addresses, structure layouts and the order of operations come from KillianG's gta6-mod-sdk (MIT, see
// NOTICE): src/game/ammo.cpp, god_mode.cpp and core.cpp, docs/build-6AF783D4.md. The code here is FRO's own.
// The bytes checked below (the first 40 of each hooked function, all 27 of entity_from_handle) were read back from
// game_scarlett_master.exe 1.0.2.1 (PE timestamp 1794606036); a hook is only created when they match at load, and
// its engine functions are only bound then.
//
//   weapon_set_clip    0x00DFA360  uintptr_t (weapon*, i32 value, i32 record or -1 for the current one)
//   weapon_set_total   0x00DFB290  same; the title clamps the value to 0x7FFF
//   ped_damage_event   0x026D22A0  void (event, victim = [event+0x20], r8, result, 5 stack values); its only
//                                  caller, the thunk 0x0161DAD0, ignores what it returns
//   entity_from_handle 0x050AB0D0  uintptr_t (u32 handle): the "ped object" that ammo stores name as holder,
//                                  not the same pointer as the player's CPed (info) object
//
// Threads: the setters run on the title's update thread, the damage handler on whatever thread applies damage;
// neither is the script thread the engine functions are called from. What they share is atomic (relaxed for the
// switches and counters, release/acquire for the cached ped object), every read of game memory is under SEH, and they
// neither allocate nor log: they count, and the trainer logs the counts. The hooks are created at load,
// disabled, and enabled the first time one of their features is switched on; with its switches off a detour
// only passes the call through.
//
// Engine functions (bound by the GTA VI profile when the hooks could be created):
//   VI_SET_JAM_OTHER_GUNS(bool) -> int          1 = done, 0 = the ammo hooks could not be enabled. Call it every
//   VI_SET_PLAYER_AMMO_LOCK(bool) -> int        frame while on: it also reads the player's ped object again.
//   VI_SET_PLAYER_DAMAGE_BLOCK(bool) -> int     1 = done, 0 = the damage hook could not be enabled.
//   VI_GET_JAM_OTHER_GUNS_COUNTS() -> u64       (acted << 32) | seen, since the feature was last switched on:
//   VI_GET_PLAYER_AMMO_LOCK_COUNTS() -> u64     writes emptied / writes held / events blocked, of the setter calls
//   VI_GET_PLAYER_DAMAGE_BLOCK_COUNTS() -> u64  (or damage events) seen while on.

#include "core/log.h"
#include "games/gta6/vi_cheat_vehicle.h"  // SehBytesMatch

#include <MinHook.h>
#include <windows.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>

namespace shvi::gta6::combat {

inline constexpr std::uint32_t kSetClipRva = 0x00DFA360;
inline constexpr std::uint8_t kSetClipBytes[40] = {
    0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x28, 0xF6, 0x81, 0xCB, 0x11, 0x00, 0x00, 0x02, 0x0F,
    0x84, 0xA5, 0x00, 0x00, 0x00, 0x0F, 0xB7, 0x81, 0x30, 0x03, 0x00, 0x00, 0x44, 0x8B, 0x89, 0x38, 0x03, 0x00, 0x00, 0x44};
inline constexpr std::uint32_t kSetTotalRva = 0x00DFB290;
inline constexpr std::uint8_t kSetTotalBytes[40] = {
    0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x78, 0xC5, 0xF8, 0x29, 0x7C, 0x24, 0x60, 0xC5, 0xF8,
    0x29, 0x74, 0x24, 0x50, 0xB8, 0xFF, 0x7F, 0x00, 0x00, 0x81, 0xFA, 0xFF, 0x7F, 0x00, 0x00, 0x48, 0x89, 0xCE, 0xBF, 0xFF};
inline constexpr std::uint32_t kDamageEventRva = 0x026D22A0;
inline constexpr std::uint8_t kDamageEventBytes[40] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x81, 0xEC, 0x68, 0x01, 0x00, 0x00, 0xC5,
    0x78, 0x29, 0x8C, 0x24, 0x50, 0x01, 0x00, 0x00, 0xC5, 0x78, 0x29, 0x84, 0x24, 0x40, 0x01, 0x00, 0x00, 0xC5, 0xF8, 0x29};
// The whole function (27 bytes): sub rsp, 28h; call lookup; test rax, rax; jz; mov rax, [rax+18h]; add rsp, 28h;
// ret; xor eax, eax; jmp.
inline constexpr std::uint32_t kEntityFromHandleRva = 0x050AB0D0;
inline constexpr std::uint8_t kEntityFromHandleBytes[27] = {0x48, 0x83, 0xEC, 0x28, 0xE8, 0x17, 0x00, 0x00, 0x00, 0x48, 0x85, 0xC0, 0x74, 0x09,
                                                            0x48, 0x8B, 0x40, 0x18, 0x48, 0x83, 0xC4, 0x28, 0xC3, 0x31, 0xC0, 0xEB, 0xF7};
inline constexpr std::uint32_t kAmmoStoreVtableRva = 0x06396DB0;  // .rdata

// Weapon object. Counts live in 20-byte records when bit 0x02 of the flags is set, else the total is an i16.
inline constexpr std::uintptr_t kWeaponFlags = 0x11CB;          // u8
inline constexpr std::uintptr_t kWeaponPlainTotal = 0x31A;      // i16, weapons without records
inline constexpr std::uintptr_t kWeaponRecords = 0x328;         // record*
inline constexpr std::uintptr_t kWeaponRecordCount = 0x330;     // u16
inline constexpr std::uintptr_t kWeaponCurrentRecord = 0x338;   // i32
inline constexpr std::uintptr_t kWeaponStore = 0x348;           // ammo store*: vtable kAmmoStoreVtableRva, holder at [store - 8]
inline constexpr std::size_t kRecordSize = 20;
inline constexpr std::uintptr_t kRecordClip = 0x0C, kRecordTotal = 0x10;  // i32
inline constexpr std::uintptr_t kEntityHandle = 0x9C;           // u32, peds and vehicles

// ---------------------------------------------------------------- decisions (no game memory)
enum class Holder { Unknown, Player, Other };

// Who holds a weapon, from its ammo store. Unknown: no player, no store or not an ammo store (vtable), or a
// store that names nobody (a weapon being given, lying on the ground, mounted on a vehicle). `playerPed` is 0
// while the player's ped object is not known.
constexpr Holder ClassifyHolder(std::uintptr_t storeVtable, std::uintptr_t wantVtable, std::uintptr_t holder,
                                std::uintptr_t playerPed, std::uintptr_t playerInfo) {
    if (!playerInfo || !wantVtable || storeVtable != wantVtable || !holder) return Holder::Unknown;
    return (playerPed && holder == playerPed) || holder == playerInfo ? Holder::Player : Holder::Other;
}

enum class AmmoAct { Pass, Emptied, Held, NoHolder };
struct AmmoDecision {
    std::int32_t value;
    AmmoAct act;
};
// The value handed to the title's setter.
//  jam:  0 for a weapon somebody else holds, but only once the player's ped object is known (until then the
//        player's own gun reads as somebody else's) and only for a write that would leave rounds in it. Shots
//        and reloads alike: the gun fires its last round and a reload puts nothing in.
//  lock: for one of the player's weapons, the present count instead of a write that would lower it; raising
//        writes (reload, pickup, a given weapon) pass. `haveNow` is false when the weapon has no such count.
constexpr AmmoDecision DecideAmmo(bool jam, bool lock, Holder holder, bool playerKnown, std::int32_t value, bool haveNow,
                                  std::int32_t now) {
    if (holder != Holder::Player) {
        if (jam && holder == Holder::Other && playerKnown && value > 0) return {0, AmmoAct::Emptied};
        return {value, jam && holder == Holder::Unknown ? AmmoAct::NoHolder : AmmoAct::Pass};
    }
    if (lock && haveNow && value < now) return {now, AmmoAct::Held};
    return {value, AmmoAct::Pass};
}

// The damage victim is the local player: the player's CPed (info) object itself, or an entity with its handle.
constexpr bool IsLocalPlayer(std::uintptr_t victim, std::uintptr_t info, std::uint32_t victimHandle, std::uint32_t infoHandle) {
    return victim && info && (victim == info || (infoHandle != 0 && victimHandle == infoHandle));
}

// The record a setter writes: `record` when it names one, else the current one; -1 when neither is valid.
constexpr std::int32_t PickRecord(std::int32_t record, std::uint32_t count, std::int32_t current) {
    std::int32_t i = record >= 0 && static_cast<std::uint32_t>(record) < count ? record : current;
    return i >= 0 && static_cast<std::uint32_t>(i) < count ? i : -1;
}

constexpr std::uint64_t PackCounts(std::uint32_t acted, std::uint32_t seen) {
    return (static_cast<std::uint64_t>(acted) << 32) | seen;
}

// ---------------------------------------------------------------- state
using SetterFn = std::uintptr_t (*)(std::uintptr_t weapon, std::int32_t value, std::int32_t record);
using DamageEventFn = void (*)(std::uintptr_t event, std::uintptr_t victim, std::uintptr_t arg3, std::uintptr_t result,
                               std::uintptr_t arg5, std::uintptr_t arg6, std::uintptr_t arg7, std::uintptr_t arg8,
                               std::uintptr_t arg9);
using EntityFromHandleFn = std::uintptr_t (*)(std::uint32_t handle);

struct Counter {
    std::atomic<std::uint32_t> seen{0}, acted{0};
    std::atomic<std::uint32_t> noHolder{0};  // jam only: writes for weapons with no known holder, left alone
    void Reset() {
        seen.store(0, std::memory_order_relaxed);
        acted.store(0, std::memory_order_relaxed);
        noHolder.store(0, std::memory_order_relaxed);
    }
    std::uint64_t Packed() const { return PackCounts(acted.load(std::memory_order_relaxed), seen.load(std::memory_order_relaxed)); }
};

struct CombatState {
    // Set once at load, before any hook is enabled; only read afterwards.
    std::uintptr_t ammoVtable = 0;    // image + kAmmoStoreVtableRva
    std::uintptr_t playerGlobal = 0;  // address of the global holding the player's CPed (info) object
    EntityFromHandleFn entityFromHandle = nullptr;
    void* clipTarget = nullptr;
    void* totalTarget = nullptr;
    void* damageTarget = nullptr;
    SetterFn clipOriginal = nullptr, totalOriginal = nullptr;
    DamageEventFn damageOriginal = nullptr;
    bool installed = false, ammoReady = false, damageReady = false;  // hooks created (disabled)
    // Switches: the script thread writes them, the title threads read them.
    std::atomic<bool> jam{false}, ammoLock{false}, damageBlock{false};
    // The player's ped object as ammo stores name it, and the info object it was read for. Written by the
    // script thread only (ped cleared first when the info object changes), read by the setters through PlayerPedFor.
    std::atomic<std::uintptr_t> cachedInfo{0}, cachedPed{0};
    Counter jamCount, lockCount, damageCount;
    // Enabling (script thread, not the detours).
    std::mutex mu;
    bool ammoEnabled = false, damageEnabled = false;
};
inline CombatState g_combat;

// ---------------------------------------------------------------- game memory (SEH, no C++ objects in these frames)
inline bool SehReadPtr(std::uintptr_t at, std::uintptr_t* out) {
    __try {
        *out = *reinterpret_cast<const volatile std::uintptr_t*>(at);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out = 0;
        return false;
    }
}

// The weapon's store vtable and, when that is an ammo store, its holder. False on a fault.
inline bool SehReadHolder(std::uintptr_t weapon, std::uintptr_t wantVtable, std::uintptr_t* vtable, std::uintptr_t* holder) {
    *vtable = *holder = 0;
    __try {
        const std::uintptr_t store = *reinterpret_cast<const std::uintptr_t*>(weapon + kWeaponStore);
        if (!store) return true;
        *vtable = *reinterpret_cast<const std::uintptr_t*>(store);
        if (*vtable == wantVtable) *holder = *reinterpret_cast<const std::uintptr_t*>(store - 8);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *vtable = *holder = 0;
        return false;
    }
}

// The count the setter is about to replace: the clip (total = false) or the total of the record it picks.
// False when the weapon has no such count (the clip of a weapon without records) or on a fault.
inline bool SehCountNow(std::uintptr_t weapon, std::int32_t record, bool total, std::int32_t* now) {
    __try {
        if (!(*reinterpret_cast<const std::uint8_t*>(weapon + kWeaponFlags) & 0x02)) {
            if (!total) return false;  // the clip setter does nothing for these
            *now = *reinterpret_cast<const std::int16_t*>(weapon + kWeaponPlainTotal);
            return true;
        }
        const std::uint32_t count = *reinterpret_cast<const std::uint16_t*>(weapon + kWeaponRecordCount);
        const std::int32_t index = PickRecord(record, count, *reinterpret_cast<const std::int32_t*>(weapon + kWeaponCurrentRecord));
        const std::uintptr_t list = *reinterpret_cast<const std::uintptr_t*>(weapon + kWeaponRecords);
        if (index < 0 || !list) return false;
        *now = *reinterpret_cast<const std::int32_t*>(list + static_cast<std::size_t>(index) * kRecordSize +
                                                      (total ? kRecordTotal : kRecordClip));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// True when the victim is the local player; false for anyone else, with no player, or on a fault.
inline bool SehVictimIsPlayer(std::uintptr_t playerGlobal, std::uintptr_t victim) {
    __try {
        const std::uintptr_t info = *reinterpret_cast<const volatile std::uintptr_t*>(playerGlobal);
        if (!info || !victim) return false;
        if (victim == info) return true;
        return IsLocalPlayer(victim, info, *reinterpret_cast<const std::uint32_t*>(victim + kEntityHandle),
                             *reinterpret_cast<const std::uint32_t*>(info + kEntityHandle));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The player's info object and its ped object (0 when there is no player or no handle yet). False on a fault.
inline bool SehReadPlayer(std::uintptr_t playerGlobal, EntityFromHandleFn fromHandle, std::uintptr_t* info, std::uintptr_t* ped) {
    *info = *ped = 0;
    __try {
        *info = *reinterpret_cast<const volatile std::uintptr_t*>(playerGlobal);
        if (!*info) return true;
        const std::uint32_t handle = *reinterpret_cast<const std::uint32_t*>(*info + kEntityHandle);
        if (handle && fromHandle) *ped = fromHandle(handle);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *info = *ped = 0;
        return false;
    }
}

// ---------------------------------------------------------------- shared logic
// The cached ped object when it was read for `info`, else 0. Reading the info twice around the ped makes a pair
// written across a change of character read as unknown rather than mixed.
inline std::uintptr_t PlayerPedFor(const CombatState& s, std::uintptr_t info) {
    const std::uintptr_t a = s.cachedInfo.load(std::memory_order_acquire);
    const std::uintptr_t ped = s.cachedPed.load(std::memory_order_acquire);
    const std::uintptr_t b = s.cachedInfo.load(std::memory_order_acquire);
    return info && a == info && b == info ? ped : 0;
}

// Script thread: reads the player's ped object again (the SDK does it every frame while jam is on).
inline void RefreshPlayerPed(CombatState& s) {
    std::uintptr_t info = 0, ped = 0;
    if (!SehReadPlayer(s.playerGlobal, s.entityFromHandle, &info, &ped)) info = ped = 0;
    if (s.cachedInfo.load(std::memory_order_relaxed) != info) {
        s.cachedPed.store(0, std::memory_order_release);
        s.cachedInfo.store(info, std::memory_order_release);
    }
    s.cachedPed.store(ped, std::memory_order_release);
}

// Title thread (both setters): the value to write. Faults let the title's value through.
inline std::int32_t AmmoWrite(CombatState& s, std::uintptr_t weapon, std::int32_t value, std::int32_t record, bool total) {
    const bool jam = s.jam.load(std::memory_order_relaxed), lock = s.ammoLock.load(std::memory_order_relaxed);
    if ((!jam && !lock) || !weapon) return value;
    if (jam) s.jamCount.seen.fetch_add(1, std::memory_order_relaxed);
    if (lock) s.lockCount.seen.fetch_add(1, std::memory_order_relaxed);
    std::uintptr_t info = 0, vtable = 0, holder = 0;
    if (!SehReadPtr(s.playerGlobal, &info) || !SehReadHolder(weapon, s.ammoVtable, &vtable, &holder)) return value;
    const std::uintptr_t ped = PlayerPedFor(s, info);
    const Holder who = ClassifyHolder(vtable, s.ammoVtable, holder, ped, info);
    std::int32_t now = 0;
    const bool haveNow = lock && who == Holder::Player && SehCountNow(weapon, record, total, &now);
    const AmmoDecision d = DecideAmmo(jam, lock, who, ped != 0, value, haveNow, now);
    switch (d.act) {
        case AmmoAct::Emptied: s.jamCount.acted.fetch_add(1, std::memory_order_relaxed); break;
        case AmmoAct::Held: s.lockCount.acted.fetch_add(1, std::memory_order_relaxed); break;
        case AmmoAct::NoHolder: s.jamCount.noHolder.fetch_add(1, std::memory_order_relaxed); break;
        case AmmoAct::Pass: break;
    }
    return d.value;
}

// Damage thread: true when the event must be dropped.
inline bool BlockDamage(CombatState& s, std::uintptr_t victim) {
    if (!s.damageBlock.load(std::memory_order_relaxed)) return false;
    s.damageCount.seen.fetch_add(1, std::memory_order_relaxed);
    if (!SehVictimIsPlayer(s.playerGlobal, victim)) return false;
    s.damageCount.acted.fetch_add(1, std::memory_order_relaxed);
    return true;
}

// ---------------------------------------------------------------- detours (g_combat)
inline std::uintptr_t SetClipDetour(std::uintptr_t weapon, std::int32_t value, std::int32_t record) {
    return g_combat.clipOriginal(weapon, AmmoWrite(g_combat, weapon, value, record, false), record);
}
inline std::uintptr_t SetTotalDetour(std::uintptr_t weapon, std::int32_t value, std::int32_t record) {
    return g_combat.totalOriginal(weapon, AmmoWrite(g_combat, weapon, value, record, true), record);
}
inline void DamageEventDetour(std::uintptr_t event, std::uintptr_t victim, std::uintptr_t arg3, std::uintptr_t result,
                              std::uintptr_t arg5, std::uintptr_t arg6, std::uintptr_t arg7, std::uintptr_t arg8,
                              std::uintptr_t arg9) {
    if (BlockDamage(g_combat, victim)) return;  // the whole event: no health change, no "killed" bit in result
    g_combat.damageOriginal(event, victim, arg3, result, arg5, arg6, arg7, arg8, arg9);
}

// ---------------------------------------------------------------- install (load) and switches (script thread)
inline bool CreateDisabled(std::uintptr_t at, void* detour, void** original) {
    return MH_CreateHook(reinterpret_cast<void*>(at), detour, original) == MH_OK;
}

// Checks every target's bytes and creates the hooks, disabled. `playerGlobal` is the resolved address of the
// player's CPed global (0 = not found: nothing is installed). Once per session.
inline void InstallCombatHooks(std::uintptr_t imageBase, std::size_t imageSize, std::uintptr_t playerGlobal) {
    CombatState& s = g_combat;
    if (s.installed) return;
    s.installed = true;
    if (!playerGlobal || imageSize < kAmmoStoreVtableRva + 8) {
        SHVI_LOG("gta6: ammo and damage hooks off (%s)", playerGlobal ? "image too small" : "no player ped global");
        return;
    }
    s.playerGlobal = playerGlobal;
    MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) {
        SHVI_LOG("gta6: ammo and damage hooks off (MinHook init %d)", static_cast<int>(st));
        return;
    }
    const std::uintptr_t clip = imageBase + kSetClipRva, total = imageBase + kSetTotalRva;
    const std::uintptr_t fromHandle = imageBase + kEntityFromHandleRva, damage = imageBase + kDamageEventRva;
    const bool ammoBytes = SehBytesMatch(clip, kSetClipBytes, sizeof(kSetClipBytes)) &&
                           SehBytesMatch(total, kSetTotalBytes, sizeof(kSetTotalBytes)) &&
                           SehBytesMatch(fromHandle, kEntityFromHandleBytes, sizeof(kEntityFromHandleBytes));
    if (ammoBytes) {
        void* clipOriginal = nullptr;
        void* totalOriginal = nullptr;
        if (CreateDisabled(clip, reinterpret_cast<void*>(&SetClipDetour), &clipOriginal)) {
            if (CreateDisabled(total, reinterpret_cast<void*>(&SetTotalDetour), &totalOriginal)) {
                s.clipOriginal = reinterpret_cast<SetterFn>(clipOriginal);
                s.totalOriginal = reinterpret_cast<SetterFn>(totalOriginal);
                s.clipTarget = reinterpret_cast<void*>(clip);
                s.totalTarget = reinterpret_cast<void*>(total);
                s.entityFromHandle = reinterpret_cast<EntityFromHandleFn>(fromHandle);
                s.ammoVtable = imageBase + kAmmoStoreVtableRva;
                s.ammoReady = true;
            } else {
                MH_RemoveHook(reinterpret_cast<void*>(clip));
            }
        }
    }
    SHVI_LOG("gta6: ammo setter hooks %s (VI_SET_JAM_OTHER_GUNS, VI_SET_PLAYER_AMMO_LOCK)",
             s.ammoReady ? "ready, off until a feature asks" : ammoBytes ? "NOT created" : "off (game code differs from build 1794606036)");
    const bool damageBytes = SehBytesMatch(damage, kDamageEventBytes, sizeof(kDamageEventBytes));
    if (damageBytes) {
        void* original = nullptr;
        if (CreateDisabled(damage, reinterpret_cast<void*>(&DamageEventDetour), &original)) {
            s.damageOriginal = reinterpret_cast<DamageEventFn>(original);
            s.damageTarget = reinterpret_cast<void*>(damage);
            s.damageReady = true;
        }
    }
    SHVI_LOG("gta6: ped damage event hook %s (VI_SET_PLAYER_DAMAGE_BLOCK)",
             s.damageReady ? "ready, off until a feature asks" : damageBytes ? "NOT created" : "off (game code differs from build 1794606036)");
}

// The first switch-on enables the hooks; they then stay in place and pass calls through while off.
inline bool EnableAmmoHooks(CombatState& s) {
    std::lock_guard<std::mutex> lock(s.mu);
    if (s.ammoEnabled) return true;
    if (!s.ammoReady) return false;
    if (MH_EnableHook(s.clipTarget) != MH_OK) {
        SHVI_LOG("gta6: ammo setter hooks: enabling the clip hook failed");
        return false;
    }
    if (MH_EnableHook(s.totalTarget) != MH_OK) {
        MH_DisableHook(s.clipTarget);
        SHVI_LOG("gta6: ammo setter hooks: enabling the total hook failed");
        return false;
    }
    s.ammoEnabled = true;
    SHVI_LOG("gta6: ammo setter hooks enabled");
    return true;
}
inline bool EnableDamageHook(CombatState& s) {
    std::lock_guard<std::mutex> lock(s.mu);
    if (s.damageEnabled) return true;
    if (!s.damageReady) return false;
    if (MH_EnableHook(s.damageTarget) != MH_OK) {
        SHVI_LOG("gta6: ped damage event hook: enabling failed");
        return false;
    }
    s.damageEnabled = true;
    SHVI_LOG("gta6: ped damage event hook enabled");
    return true;
}

// A switch for the ammo hooks: the ped object is read before the switch goes on, and the counters start again
// at each switch-on.
inline int SetAmmoSwitch(CombatState& s, std::atomic<bool>& which, Counter& count, bool on) {
    if (on) {
        if (!EnableAmmoHooks(s)) return 0;
        RefreshPlayerPed(s);
        if (!which.load(std::memory_order_relaxed)) count.Reset();
    }
    which.store(on, std::memory_order_relaxed);
    return 1;
}

inline int SetJamOtherGuns(bool on) {
    CombatState& s = g_combat;
    const bool was = s.jam.load(std::memory_order_relaxed);
    const int rc = SetAmmoSwitch(s, s.jam, s.jamCount, on);
    if (was && !on)
        SHVI_LOG("gta6: jam other guns off; %u ammo writes for weapons with no known holder were left alone",
                 s.jamCount.noHolder.load(std::memory_order_relaxed));
    return rc;
}
inline int SetPlayerAmmoLock(bool on) { return SetAmmoSwitch(g_combat, g_combat.ammoLock, g_combat.lockCount, on); }
inline int SetPlayerDamageBlock(bool on) {
    CombatState& s = g_combat;
    if (on) {
        if (!EnableDamageHook(s)) return 0;
        if (!s.damageBlock.load(std::memory_order_relaxed)) s.damageCount.Reset();
    }
    s.damageBlock.store(on, std::memory_order_relaxed);
    return 1;
}
inline std::uint64_t JamOtherGunsCounts() { return g_combat.jamCount.Packed(); }
inline std::uint64_t PlayerAmmoLockCounts() { return g_combat.lockCount.Packed(); }
inline std::uint64_t PlayerDamageBlockCounts() { return g_combat.damageCount.Packed(); }

// Switches everything off and takes the hooks out (the tick is going away).
inline void DisableCombatHooks() {
    CombatState& s = g_combat;
    s.jam.store(false, std::memory_order_relaxed);
    s.ammoLock.store(false, std::memory_order_relaxed);
    s.damageBlock.store(false, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(s.mu);
    if (s.ammoEnabled) {
        MH_DisableHook(s.clipTarget);
        MH_DisableHook(s.totalTarget);
        s.ammoEnabled = false;
    }
    if (s.damageEnabled) {
        MH_DisableHook(s.damageTarget);
        s.damageEnabled = false;
    }
}

}  // namespace shvi::gta6::combat
