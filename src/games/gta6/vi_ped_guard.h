#pragma once
// GAME-SPECIFIC: GTA VI, Xbox build 1794606036 only. Whether SET_ENTITY_HEALTH, SET_PED_MONEY or GET_PED_MONEY can
// be called on a ped without the game faulting.
//
// These natives look a component of the ped's entity up and use it without checking for null:
//   SET_ENTITY_HEALTH: handler 0x143C13BE0 -> 0x143C273D0, ped branch (object +0x30 is 3) -> 0x144BEFAE0, which
//     reads `test byte [component + 0x2B], 2` at 0x144BEFB19 on 0x144E59150(ecsId) (world 3, slot 0x12);
//   SET_PED_MONEY: handler 0x144BDA140 -> 0x144BE03F0, which writes `mov word [component + 0x54], si` at 0x144BE0411
//     on 0x144EDA820(ecsId) (world 3, slot 0x20);
//   GET_PED_MONEY: handler 0x144BCD440 -> 0x144BE9680, which reads `movzx eax, word [component + 0x54]` on the same
//     lookup.
// Each lookup returns 0 when the entity id is not in world 3 or has no component in that slot (vi_ecs.h). Some peds of
// the pool walk have none: SET_PED_MONEY faulted on 22 of 34 nearby peds (2026-11-29), SET_ENTITY_HEALTH on one
// (2026-12-04). The handlers hold a lock (0x140004B40 ... 0x144D9DAB0) around the call: the fault leaves it taken and
// the game froze both times. Calling the game's own lookup first tells whether the native would fault.
//
// The lookups and the two places that use their result are checked byte for byte before anything is bound. Callers
// run it on the game's script thread (the plugin tick); every read and call is under SEH.
//
// Engine functions (bound in gta6_profile.cpp), a ped given as its 16-byte script reference (two slots):
//   VI_PED_HAS_HEALTH_COMPONENT(ref) -> i32   1 if SET_ENTITY_HEALTH finds the ped's component, 0 if it would fault
//   VI_PED_HAS_MONEY_COMPONENT(ref) -> i32     the same for SET_PED_MONEY and GET_PED_MONEY
// Below zero: kUnavailable, kNotPed, kUnreadable, kNotGameThread.

#include "core/log.h"

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace shvi::gta6::ped_guard {

inline constexpr std::int32_t kUnavailable = -1;    // not bound in this build
inline constexpr std::int32_t kNotPed = -2;         // the reference is not a ped the game knows
inline constexpr std::int32_t kUnreadable = -4;     // a read or the lookup faulted (caught)
inline constexpr std::int32_t kNotGameThread = -7;  // called outside a plugin tick

inline constexpr std::size_t kObjFamily = 0x30, kObjEntityId = 0x9C;
inline constexpr std::uint8_t kPedFamily = 3;

enum Which : int { kHealth = 0, kMoney = 1 };
inline constexpr int kCanHealth = 1, kCanMoney = 2;  // what Install found

// Build 1794606036: RVAs and the bytes each must start with.
inline constexpr std::uint32_t kHealthLookupRva = 0x04E59150;  // the whole function: world 3, slot 0x12
inline constexpr std::uint8_t kHealthLookupBytes[] = {
    0x89, 0xC8, 0x25, 0x00, 0x00, 0x3E, 0x00, 0x3D, 0x00, 0x00, 0x06, 0x00, 0x75, 0x3A, 0x81, 0xE1, 0xFF, 0xFF, 0x01,
    0x00, 0x0F, 0xAF, 0x0D, 0x61, 0x5D, 0xD6, 0x05, 0x48, 0x8B, 0x05, 0x66, 0x5D, 0xD6, 0x05, 0x83, 0xC1, 0x12, 0x0F,
    0xB7, 0x04, 0x48, 0x48, 0x3D, 0xFF, 0xFF, 0x00, 0x00, 0x74, 0x17, 0x48, 0x8B, 0x0D, 0x60, 0x5D, 0xD6, 0x05, 0x48,
    0x0F, 0xAF, 0x81, 0x28, 0x01, 0x00, 0x00, 0x48, 0x03, 0x81, 0x20, 0x01, 0x00, 0x00, 0xC3, 0x31, 0xC0, 0xC3};
inline constexpr std::uint32_t kHealthUseRva = 0x04BEFB12;  // mov ecx, ebp; call 0x144E59150; test byte [rax+2Bh], 2
inline constexpr std::uint8_t kHealthUseBytes[] = {0x89, 0xE9, 0xE8, 0x37, 0x96, 0x26, 0x00, 0xF6, 0x40, 0x2B, 0x02};
inline constexpr std::uint32_t kMoneyLookupRva = 0x04EDA820;  // the whole function: world 3, slot 0x20
inline constexpr std::uint8_t kMoneyLookupBytes[] = {
    0x89, 0xC8, 0x25, 0x00, 0x00, 0x3E, 0x00, 0x3D, 0x00, 0x00, 0x06, 0x00, 0x75, 0x3A, 0x81, 0xE1, 0xFF, 0xFF, 0x01,
    0x00, 0x0F, 0xAF, 0x0D, 0x91, 0x46, 0xCE, 0x05, 0x48, 0x8B, 0x05, 0x96, 0x46, 0xCE, 0x05, 0x83, 0xC1, 0x20, 0x0F,
    0xB7, 0x04, 0x48, 0x48, 0x3D, 0xFF, 0xFF, 0x00, 0x00, 0x74, 0x17, 0x48, 0x8B, 0x0D, 0x90, 0x46, 0xCE, 0x05, 0x48,
    0x0F, 0xAF, 0x81, 0x08, 0x02, 0x00, 0x00, 0x48, 0x03, 0x81, 0x00, 0x02, 0x00, 0x00, 0xC3, 0x31, 0xC0, 0xC3};
inline constexpr std::uint32_t kMoneyUseRva = 0x04BE0406;  // mov ecx, [rcx+9Ch]; call 0x144EDA820; mov [rax+54h], si
inline constexpr std::uint8_t kMoneyUseBytes[] = {0x8B, 0x89, 0x9C, 0x00, 0x00, 0x00, 0xE8, 0x0F,
                                                  0xA4, 0x2F, 0x00, 0x66, 0x89, 0x70, 0x54};

using ResolveFn = void* (*)(const std::uint64_t* ref);  // entity_resolve: script reference -> object
using LookupFn = std::uintptr_t (*)(std::uint32_t ecsId);

struct State {
    ResolveFn resolve = nullptr;
    LookupFn lookup[2] = {};  // kHealth, kMoney
};
inline State g_state;

// ------------------------------------------------------------ guarded reads and calls (no C++ objects in these frames)
inline bool SehMatch(std::uintptr_t at, const std::uint8_t* want, std::size_t n) {
    __try {
        return std::memcmp(reinterpret_cast<const void*>(at), want, n) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// 1 if the ped has the component, 0 if not, kNotPed or kUnreadable.
inline std::int32_t SehHas(ResolveFn resolve, LookupFn lookup, const std::uint64_t* ref) {
    __try {
        const auto p = reinterpret_cast<std::uintptr_t>(resolve(ref));
        if (p < 0x10000 || p >= 0x7FFFFFFF0000ull || (p & 7) != 0) return kNotPed;
        if (*reinterpret_cast<const std::uint8_t*>(p + kObjFamily) != kPedFamily) return kNotPed;
        const std::uint32_t id = *reinterpret_cast<const std::uint32_t*>(p + kObjEntityId);
        return lookup(id) != 0 ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return kUnreadable;
    }
}

inline std::int32_t Has(int which, std::uint64_t lo, std::uint64_t hi) {
    const State& s = g_state;
    if (which != kHealth && which != kMoney) return kUnavailable;
    if (!s.resolve || !s.lookup[which]) return kUnavailable;
    if (lo == 0) return kNotPed;  // the engine skips null references too
    const std::uint64_t ref[2] = {lo, hi};
    return SehHas(s.resolve, s.lookup[which], ref);
}

inline int Install(std::uintptr_t image, std::size_t size, ResolveFn resolve) {
    State& s = g_state;
    s = State{};
    if (!resolve || size < kMoneyLookupRva + sizeof(kMoneyLookupBytes)) return 0;
    s.resolve = resolve;
    auto at = [image](std::uint32_t rva) { return image + rva; };
    int can = 0;
    if (SehMatch(at(kHealthLookupRva), kHealthLookupBytes, sizeof(kHealthLookupBytes)) &&
        SehMatch(at(kHealthUseRva), kHealthUseBytes, sizeof(kHealthUseBytes))) {
        s.lookup[kHealth] = reinterpret_cast<LookupFn>(at(kHealthLookupRva));
        can |= kCanHealth;
    }
    if (SehMatch(at(kMoneyLookupRva), kMoneyLookupBytes, sizeof(kMoneyLookupBytes)) &&
        SehMatch(at(kMoneyUseRva), kMoneyUseBytes, sizeof(kMoneyUseBytes))) {
        s.lookup[kMoney] = reinterpret_cast<LookupFn>(at(kMoneyLookupRva));
        can |= kCanMoney;
    }
    SHVI_LOG("gta6: ped checks: before SET_ENTITY_HEALTH %s, before SET_PED_MONEY %s (game code %s build 1794606036)",
             can & kCanHealth ? "on" : "off", can & kCanMoney ? "on" : "off",
             can == (kCanHealth | kCanMoney) ? "matches" : "differs from");
    return can;
}

}  // namespace shvi::gta6::ped_guard
