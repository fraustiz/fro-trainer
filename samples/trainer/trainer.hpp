// ScriptHook VI trainer: the mod-menu logic (no rendering, no D3D hook).
//
//   Trainer        a registry of features in categories (player, weapons, vehicle, teleport, time,
//                  weather, world, misc). Each feature names the natives it needs.
//   Refresh()      asks the host which of those natives are bound in the running build
//                  (ABI 1.5 native_exists) and enables only the features it can serve.
//   Tick()         once per frame from a script fiber: refreshes the player/vehicle context and
//                  re-applies the toggles that have to be held (every frame or every interval).
//   BuildMenu()    fills a shvi::ui::Menu; drawing is whatever ui::Backend the plugin picks.
//
// Natives are called through the generated NativeDB wrappers (shvi/natives_full.hpp). Every name has
// a confidence (shvi/natives_meta.inc). A feature is "experimental" when its weakest native is not at
// least corroborated by the code layout, or when the meaning of an argument is a guess; experimental
// features stay off until the user allows them (Settings).
//
// Story mode / offline only: the host's online guard still applies to every call made here.
#pragma once
#include <shvi/natives_full.hpp>
#include <shvi/shvi.hpp>
#include <shvi/ui.hpp>

#include <algorithm>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#undef near
#undef far
#endif
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace trainer {

namespace A = shvi::nativedb::all;
// Natives the DB has no name for (kUnnamedNatives) are not in `all`: they sit in _UNNAMED or in the namespace the DB
// guessed for them.
namespace AU = shvi::nativedb::_UNNAMED;
namespace AP = shvi::nativedb::PLAYER;
using shvi::nativedb::Vec3;
using Ref = shvi_entity_ref;

// ------------------------------------------------------------------ data
struct HashName {
    std::uint32_t hash;
    const char* name;
    int uses;
};
#include "trainer_data.inc"

// Readable names for the weapon and weapon-collection hashes that trainer_data.inc (generated) shows in hex. They are
// the labels VIctoryTrainer (Keel62155) matched to these hashes: weapons from the SaveRift GTA VI weapon catalog,
// cross-checked with NotHGM's GTA VI hash database; collections from the collection tokens of that database. Two
// values stay unresolved (0x6AF53031, 0xF739D07E). "Equip", "Discard", "Dropped", "Given" and "Default" are most
// likely transaction reasons that scripts pass where a collection goes, not loadouts.
struct HashLabel {
    std::uint32_t hash;
    const char* label;
};
inline constexpr HashLabel kWeaponLabels[] = {
    {0x5595784Fu, "Unarmed"}, {0x5875B5DCu, "Klose K17"}, {0x9C7767FEu, "Arras Bullhead"}, {0x9F8BDBF9u, "Searchlight"},
    {0x9B877501u, "Vom Feuer VF5"}, {0x298D4E30u, "Duke 556"}, {0xEBA4BBDEu, "Flashlight"}, {0xD17E2826u, "Metal Detector"},
    {0x74FBF8D2u, "Mini-Golf Putter"}, {0x0555971Du, "Spray Chemicals"}, {0xF238661Cu, "Fortune & Son Moreland 850"},
    {0x5AAE9333u, "Machine Gun"}, {0x13A8DC79u, "Fortune & Son Laird 350"}, {0x25EAE03Cu, "Sticky Bomb"}, {0x59AF43D5u, "Spray"},
    {0xF591E1D5u, "Coil Shocker"}, {0x0208AC5Fu, "Golf Driver"}, {0x1D1EABBBu, "Golf Putter"}, {0x2B14D923u, "Golf Iron"},
    {0x6D3C24F6u, "Golf Wedge"}, {0xD39BACD9u, "Crowbar"}, {0xE9578D10u, "Brass Knuckles"}, {0x241C85A2u, "Wortham W-10"},
    {0x517AB3F0u, "Molotov"}, {0x25DCBACCu, "Pool Cue"}, {0x5DD5E66Du, "Kozlov KZ-59"}, {0xA0F6D6A7u, "Scorpio Nipper .38"},
    {0x362C337Eu, "Girardi ES9"}, {0x6EE185ACu, "Mason & Keen Longshot"}, {0xA120AF7Bu, "High-Tech Binoculars"},
    {0xA6023444u, "Camera"}, {0xF6F083A9u, "Fairview FF-50"}, {0x163B0DF6u, "Tank Cannon"}, {0x29E48687u, "Baseball Bat"},
    {0x2F824957u, "Fairview FF-SR"}, {0x4E585B87u, "Missiles"}, {0x6B992EEEu, "Knife"}, {0x85E41350u, "Manure Spray"},
    {0xCECD88ABu, "Arras Flasher"}, {0x1F1A340Cu, "Fillet Knife"}, {0x817F229Bu, "Zhang Wu Type 9"}, {0x42A2194Au, "Schlamm DW-9"},
    {0x82ACE2D4u, "Flash Grenade"}, {0xC24E18BFu, "Frag Grenade"}, {0xF2FB85F4u, "Goodwin LMG 6"},
};
inline constexpr HashLabel kCollectionLabels[] = {
    {0x066532DDu, "Loadout (type)"}, {0xAFEF2A99u, "Default Loadout"}, {0x8DB35C42u, "Mission Pistol"},
    {0xADBC0C67u, "Police Officer"}, {0x9D5558E1u, "Fists or Knife"}, {0x34C4B39Fu, "Mission Pistol (Unequipped)"},
    {0x8085641Cu, "Kingfisher - One-Handed"}, {0xF2B974F6u, "SWAT"}, {0x3B8F078Au, "Melee"},
    {0x9311DED4u, "Pistol (Chance of Knife)"}, {0x836BDE17u, "Kolt - One-Handed"}, {0x6741638Eu, "Guardia - One-Handed (Equipped)"},
    {0xA44FE437u, "Final Chapter Pistol"}, {0x514C6E15u, "Kingfisher - Two-Handed (Equipped)"}, {0xAD8484F0u, "Criminal"},
    {0xF522A594u, "Guardia - One-Handed"}, {0x1C4D8EFBu, "PLN Date - Two-Handed"}, {0x70485B49u, "Deputy Armoury"},
    {0x73AE481Au, "Raina (Tail Mission)"}, {0x42602354u, "Kolt - Two-Handed Auto (Equipped)"}, {0xA0C88F2Du, "Kordell Magnum"},
    {0xB7180766u, "Mission Assault"}, {0xD7708FADu, "Bodybuilder Pistol"}, {0xEDB7C986u, "PTT - One-Handed"},
    {0x0CA721B8u, "Guardia Guard - Two-Handed (Equipped)"}, {0xC2BB4AFAu, "Equip"}, {0xA56B09F2u, "Discard"},
    {0x8C646009u, "Dropped"}, {0x931119C0u, "Given"}, {0xE4DF46D5u, "Default"},
};
// The readable name of a table entry, or the table's own name (hex when unresolved).
template <std::size_t N>
inline const char* LabelOf(const HashLabel (&labels)[N], const HashName& h) {
    for (const auto& l : labels)
        if (l.hash == h.hash) return l.label;
    return h.name;
}

// Reads and writes of script objects the trainer does not own (the experimental task features). On MSVC
// they run under SEH; elsewhere there is no portable fault guard yet, so they are refused (return false)
// and those features report "unreadable" instead of risking a crash.
namespace guarded {
#if defined(_MSC_VER)
inline bool Copy(void* dst, std::uintptr_t src, std::size_t n) {
    __try {
        std::memcpy(dst, reinterpret_cast<const void*>(src), n);
        return true;
    } __except (1) {
        return false;
    }
}
inline bool Bump16(std::uintptr_t at) {
    __try {
        ++*reinterpret_cast<std::uint16_t*>(at);
        return true;
    } __except (1) {
        return false;
    }
}
inline bool Store32(std::uintptr_t at, std::uint32_t v) {
    __try {
        *reinterpret_cast<volatile std::uint32_t*>(at) = v;
        return true;
    } __except (1) {
        return false;
    }
}
inline bool Store8(std::uintptr_t at, std::uint8_t v) {
    __try {
        *reinterpret_cast<volatile std::uint8_t*>(at) = v;
        return true;
    } __except (1) {
        return false;
    }
}
#else
inline bool Copy(void*, std::uintptr_t, std::size_t) { return false; }
inline bool Bump16(std::uintptr_t) { return false; }
inline bool Store32(std::uintptr_t, std::uint32_t) { return false; }
inline bool Store8(std::uintptr_t, std::uint8_t) { return false; }
#endif
}  // namespace guarded

enum class Conf : std::uint8_t { Verified = 0, Corroborated = 1, Inferred = 2, Guide = 3, Conflict = 4, Denied = 5, Unknown = 6 };

struct NativeMeta {
    const char* name;
    int conf;
};
inline constexpr NativeMeta kNativeMeta[] = {
#include <shvi/natives_meta.inc>
};

inline Conf ConfidenceOf(const char* name) {
    std::size_t lo = 0, hi = sizeof(kNativeMeta) / sizeof(kNativeMeta[0]);
    while (lo < hi) {
        std::size_t mid = (lo + hi) / 2;
        int c = std::strcmp(kNativeMeta[mid].name, name);
        if (c == 0) return static_cast<Conf>(kNativeMeta[mid].conf);
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return Conf::Unknown;
}
// Natives the DB lists without a name (confidence "unnamed"), called by their hash. What each one does comes from
// gta6master's static analysis of this build (MIT, see NOTICE), not from a reading in this project, and none has been
// checked in game. The confidence table has no entry for them (ConfidenceOf gives Unknown), so every feature that
// needs one is experimental.
struct UnnamedNative {
    const char* name;
    const char* meaning;
};
inline constexpr UnnamedNative kUnnamedNatives[] = {
    {"_0xC9441974E6FA0BD7", "set an attribute rank (character key, attribute, rank)"},
    {"_0x6FD083FFCF8D1155", "criminal record level (character key): 2, 4, 5 or 7"},
    {"_0x8E7E5529D775CC9F", "criminal record transition state (character key)"},
    {"_0xB99BA0E3611EFFBB", "clear the criminal record transition (character key, 0)"},
    {"_0x708516B9C4A33070", "criminal record event (character key, event, 16 zero bytes)"},
    {"_0x4FA3A918D3A62600", "set the criminal record score (character key, score)"},
    {"_0xE511D254B392363D", "set the relationship points (points, 0)"},
    {"_0x3F29BC097139E9E0", "set the relationship grade (0..3)"},
    {"_0x90E741FD01D39097", "the relationship points"},
    {"_0x27AF2B2CB362AC7B", "set fuel or charge (vehicle, fraction of capacity)"},
    {"_0xF8D9720AB9633C40", "fit a vehicle part (vehicle, part)"},
    {"_0xBAF45734DD937C4E", "remove a vehicle part (vehicle, part)"},
};

inline const char* ConfName(Conf c) {
    switch (c) {
        case Conf::Verified: return "verified";
        case Conf::Corroborated: return "corroborated";
        case Conf::Inferred: return "inferred";
        case Conf::Guide: return "guide";
        case Conf::Conflict: return "conflict";
        case Conf::Denied: return "denied";
        default: return "unknown";
    }
}

// ------------------------------------------------------------------ helpers
inline bool Valid(const Ref& r) { return r.lo != 0 || r.hi != 0; }
inline bool Same(const Ref& a, const Ref& b) { return a.lo == b.lo && a.hi == b.hi; }
// Headings are radians in GTA VI: seen in game (3.8 for a forward vector at 219 degrees) and in the code of both natives.
inline constexpr float kRadToDeg = 57.29578f, kDegToRad = 0.017453292f;
inline Vec3 V(float x, float y, float z) { return Vec3{x, y, z, 0.0f}; }
inline Vec3 Add(const Vec3& a, const Vec3& b) { return V(a.x + b.x, a.y + b.y, a.z + b.z); }
inline Vec3 Mul(const Vec3& a, float s) { return V(a.x * s, a.y * s, a.z * s); }
inline float Dist2(const Vec3& a, const Vec3& b) {
    float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return dx * dx + dy * dy + dz * dz;
}

// joaat of a lower-cased name: how the game hashes model, weapon and weather names.
inline std::uint32_t HashName32(std::string_view s) {
    std::uint32_t h = 0;
    for (char ch : s) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
        h += static_cast<std::uint8_t>(ch); h += h << 10; h ^= h >> 6;
    }
    h += h << 3; h ^= h >> 11; h += h << 15;
    return h;
}

// Cash carried, found the way the game's balance native (_0x816B3FF0E9A2B799) finds it, build 1794606036.
// The inventory manager (pointer at image+0xA922BD8) maps inventory ids to inventories: group count u32 at
// +0x77C8, groups at +0x77D0, a group = 16 control bytes then 16 slots {u32 id, u64 inventory}. An inventory
// holds its tag at +0x0C and its item map at +0x10 (group count +0x60, groups +0x68, slots {16-byte GUID,
// u64 item}). An item: amount +0x18, GUID +0x28, parent item +0x30, definition +0x38 (name hash at +0x08,
// category at +0x10), its slot in the parent +0x40. Jason (inventory 0xC0000003) shares the item map with
// another inventory: his cash is the "currency_cash" item filed under the container whose slot is his tag.
// Seen 2026-12-01: that item held the 10 $ on screen, another currency_cash item held 20 000 $ elsewhere.
// The GUID differs between saves (…B0F6 on 2026-11-29, …B0F8 now), so it is not a key.
// Lucia (inventory 0xC0000002) shares that item map; her cash is filed the same way under her own tag.
//
// The bank account (BuckMe "Compte courant"), matched on 2026-12-02 against the balance the game showed (48 609 $ =
// 5 983 + 42 626): a container of definition 0x33D93B8C ("bank_checking"), filed at slot 0xC83AE766 right under the
// root of that item map, holds parts (slot 0x58DD14DA) that each hold one currency_cash item. The balance is their
// sum. The game pays from the 0x26457C8E part first, then from the 0x33894998 part; a part whose item reaches 0 is
// removed. The account has a limit set by the BuckMe level (player guides: 15 000, 100 000, 500 000, 2 000 000 $).
// Seen in game on 2026-12-02, at the 100 000 $ level: with 1 999 994 017 $ in the 0x33894998 part, payments and
// ATM withdrawals that needed it were refused and the app showed "Solde maximum atteint"; with 44 899 $ or more in
// the 0x26457C8E part they were refused too; with 99 999 $ in the 0x33894998 part alone the app showed no warning,
// 499 000 $ brought it back, and lowering the amount made the account usable again in the same session.
// So the trainer writes the 0x33894998 part only, and never above the level the player picks.
namespace cash {
inline constexpr std::uint32_t kBuild = 1794606036u;
inline constexpr std::uintptr_t kManagerRva = 0xA922BD8;
inline constexpr std::uint32_t kJason = 0xC0000003u;
inline constexpr std::uint32_t kLucia = 0xC0000002u;
inline constexpr std::uint32_t kCap = 20000;  // the game's cap on cash carried
inline constexpr std::uint32_t kBankDef = 0x33D93B8Cu, kBankMainPart = 0x33894998u;
inline constexpr std::uint32_t kHolderSlot = 0xC83AE766u, kPartSlot = 0x58DD14DAu;
// The account's limit at each BuckMe level, lowest first. Above it, the game stops paying from the account.
inline constexpr std::uint64_t kBankLimits[] = {15000, 100000, 500000, 2000000};

template <class T>
inline bool Read(std::uintptr_t at, T& out) { return at > 0xFFFF && guarded::Copy(&out, at, sizeof(T)); }

// The value of the slot whose 32-bit key is `id`, in a map of `groups` groups of 16 slots of `slot` bytes.
inline std::uintptr_t MapFind32(std::uintptr_t groups, std::uint32_t count, std::size_t slot, std::uint32_t id,
                                std::size_t valueAt) {
    if (!groups || count == 0 || count > 4096) return 0;
    std::uint8_t g[16 + 16 * 24];
    for (std::uint32_t i = 0; i < count; ++i) {
        if (!guarded::Copy(g, groups + i * (16 + 16 * slot), 16 + 16 * slot)) return 0;
        for (int s = 0; s < 16; ++s) {
            if (g[s] & 0x80) continue;  // empty or deleted
            std::uint32_t key;
            std::uint64_t value;
            std::memcpy(&key, g + 16 + s * slot, 4);
            std::memcpy(&value, g + 16 + s * slot + valueAt, 8);
            if (key == id) return static_cast<std::uintptr_t>(value);
        }
    }
    return 0;
}

// Calls fn(item) for each currency_cash item in the item map of inventory `id` until fn returns true. `tag` gets
// the inventory's tag before the first call. False when the inventory or its map cannot be read.
template <class Fn>
inline bool ForEachCash(std::uintptr_t manager, std::uint32_t id, std::uint32_t& tag, Fn fn) {
    std::uint32_t invCount = 0, itemCount = 0;
    std::uint64_t invGroups = 0, items = 0, itemGroups = 0;
    if (!Read(manager + 0x77C8, invCount) || !Read(manager + 0x77D0, invGroups)) return false;
    std::uintptr_t inv = MapFind32(static_cast<std::uintptr_t>(invGroups), invCount, 16, id, 8);
    if (!inv || !Read(inv + 0x0C, tag) || !Read(inv + 0x10, items)) return false;
    if (!Read(static_cast<std::uintptr_t>(items) + 0x60, itemCount) ||
        !Read(static_cast<std::uintptr_t>(items) + 0x68, itemGroups) || itemCount == 0 || itemCount > 4096)
        return false;
    const std::uint32_t name = HashName32("currency_cash"), category = HashName32("currency");
    std::uint8_t g[16 + 16 * 24];
    for (std::uint32_t i = 0; i < itemCount; ++i) {
        if (!guarded::Copy(g, static_cast<std::uintptr_t>(itemGroups) + i * sizeof(g), sizeof(g))) return false;
        for (int s = 0; s < 16; ++s) {
            if (g[s] & 0x80) continue;
            std::uint64_t item;
            std::memcpy(&item, g + 16 + s * 24 + 16, 8);
            std::uint64_t def = 0;
            std::uint32_t defName = 0, defCategory = 0;
            if (!Read(static_cast<std::uintptr_t>(item) + 0x38, def) || !Read(static_cast<std::uintptr_t>(def) + 0x08, defName) ||
                !Read(static_cast<std::uintptr_t>(def) + 0x10, defCategory) || defName != name || defCategory != category)
                continue;
            if (fn(static_cast<std::uintptr_t>(item))) return true;
        }
    }
    return true;
}

// The amount field of inventory `id`'s carried cash, or 0. `manager` is the inventory manager.
inline std::uintptr_t Carried(std::uintptr_t manager, std::uint32_t id = kJason) {
    std::uintptr_t found = 0;
    std::uint32_t tag = 0;
    ForEachCash(manager, id, tag, [&](std::uintptr_t item) {
        std::uintptr_t at = item;
        for (int depth = 0; depth < 8; ++depth) {  // up the containers to the one filed under the tag
            std::uint64_t parent = 0;
            std::uint32_t slotHash = 0;
            if (!Read(at + 0x30, parent) || !parent) break;
            if (Read(static_cast<std::uintptr_t>(parent) + 0x40, slotHash) && slotHash == tag) {
                found = item + 0x18;
                return true;
            }
            at = static_cast<std::uintptr_t>(parent);
        }
        return false;
    });
    return found;
}

// The bank account: the sum of its parts, and the amount field of its main part (0 unless exactly one).
struct Bank {
    std::uint64_t total = 0;
    int parts = 0;
    std::uintptr_t main = 0;
};
inline Bank FindBank(std::uintptr_t manager) {
    Bank b;
    int mains = 0;
    std::uint32_t tag = 0;
    ForEachCash(manager, kJason, tag, [&](std::uintptr_t item) {
        std::uint64_t part = 0, holder = 0, root = 0, above = 1, partDef = 0, holderDef = 0, amount = 0;
        std::uint32_t partSlot = 0, holderSlot = 0, partName = 0, holderName = 0;
        // item <- part (slot kPartSlot) <- holder (definition kBankDef, slot kHolderSlot) <- root of the map
        if (!Read(item + 0x30, part) || !part || !Read(static_cast<std::uintptr_t>(part) + 0x30, holder) || !holder ||
            !Read(static_cast<std::uintptr_t>(holder) + 0x30, root) || !root ||
            !Read(static_cast<std::uintptr_t>(root) + 0x30, above) || above != 0)
            return false;
        if (!Read(static_cast<std::uintptr_t>(holder) + 0x38, holderDef) ||
            !Read(static_cast<std::uintptr_t>(holderDef) + 0x08, holderName) || holderName != kBankDef ||
            !Read(static_cast<std::uintptr_t>(holder) + 0x40, holderSlot) || holderSlot != kHolderSlot ||
            !Read(static_cast<std::uintptr_t>(part) + 0x40, partSlot) || partSlot != kPartSlot ||
            !Read(static_cast<std::uintptr_t>(part) + 0x38, partDef) ||
            !Read(static_cast<std::uintptr_t>(partDef) + 0x08, partName) || !Read(item + 0x18, amount))
            return false;
        b.total += amount;
        ++b.parts;
        if (partName == kBankMainPart) b.main = item + 0x18, ++mains;
        return false;
    });
    if (mains != 1) b.main = 0;
    return b;
}

// Base of the title image (the mapped exe whose PE timestamp is `build`), or 0.
inline std::uintptr_t GameImage(std::uint32_t build) {
#ifdef _WIN32
    static std::uintptr_t cached = 0;
    if (cached) return cached;
    MEMORY_BASIC_INFORMATION m{};
    for (std::uintptr_t a = 0x10000; VirtualQuery(reinterpret_cast<void*>(a), &m, sizeof(m));) {
        std::uintptr_t base = reinterpret_cast<std::uintptr_t>(m.BaseAddress);
        if (m.Type == MEM_IMAGE && m.AllocationBase == m.BaseAddress && m.State == MEM_COMMIT &&
            !(m.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
            IMAGE_DOS_HEADER dos{};
            IMAGE_NT_HEADERS64 nt{};
            if (Read(base, dos) && dos.e_magic == IMAGE_DOS_SIGNATURE && dos.e_lfanew > 0 && dos.e_lfanew < 0x1000 &&
                Read(base + static_cast<std::uintptr_t>(dos.e_lfanew), nt) && nt.Signature == IMAGE_NT_SIGNATURE &&
                nt.FileHeader.TimeDateStamp == build)
                return cached = base;
        }
        std::uintptr_t next = base + m.RegionSize;
        if (next <= a) break;
        a = next;
    }
#else
    (void)build;
#endif
    return 0;
}

// The title image when the running build is kBuild, or 0.
inline std::uintptr_t BuildImage() {
    std::uint32_t build = shvi::api() && shvi::api()->game_build ? shvi::api()->game_build() : 0;
    return build == kBuild ? GameImage(build) : 0;
}
// True when image + rva is committed code of that image. Checked before any of the game's own functions is called.
inline bool Executable(std::uintptr_t image, std::uintptr_t rva) {
#ifdef _WIN32
    MEMORY_BASIC_INFORMATION m{};
    return image && VirtualQuery(reinterpret_cast<void*>(image + rva), &m, sizeof(m)) && m.State == MEM_COMMIT &&
           reinterpret_cast<std::uintptr_t>(m.AllocationBase) == image && !(m.Protect & (PAGE_GUARD | PAGE_NOACCESS)) &&
           (m.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
#else
    (void)image;
    (void)rva;
    return false;
#endif
}
}  // namespace cash

// First-person view: a script camera at the player's eyes that turns with the gameplay camera. The idea is
// Z-ROX's "First Person Toggle" (GPL-3.0); none of its code is used, and every place below was read in the
// 1.0.2.1 executable.
//   - The natives that set up and move a camera (SET_CAM_*, ATTACH_CAM_TO_ENTITY, DOES_CAM_EXIST,
//     IS_CAM_RENDERING) only look the camera up by its handle in the script camera director: they work
//     from the trainer.
//   - CREATE_CAMERA and DESTROY_CAM do not. They file the camera with the calling script's resources
//     (0x140A54D90 reads the current script thread, 0x140D3B910 calls through it). The trainer runs outside
//     any script, so they would call through a null pointer. RENDER_SCRIPT_CAMS goes through the script
//     director's override, which only forwards inside a script's update.
// So the camera is made, shown and removed by the director's own functions, under the script lock that
// every command handler takes. Nothing is called unless the bytes of each function are as read.
//
// CreateCamera first refuses (-1) unless a byte the game raises while its scripts run is 1 (0x14AB7F998: set
// by the update step 0x1429ECEC0, cleared by 0x1429ED340). The trainer ticks outside that window: in game on
// 2026-12-02 every try was refused with it at 0. So, as Z-ROX does, the call enters the function after that
// test, with the frame its prologue builds (CreateEntry). What the test guards against is the camera list
// changing while the camera update reads it; the camera is made once when the option is switched on.
namespace fpcam {
inline constexpr std::uint32_t kBuild = 1794606036u;
inline constexpr std::uint32_t kDefaultScripted = 0x019286A9u;  // joaat("DEFAULT_SCRIPTED_CAMERA"): the camera metadata
inline constexpr int kOff = 3;                                   // director render state: 0 in, 1 on, 2 out, 3 off
inline constexpr std::uintptr_t kDirectorGlobal = 0x99FECF0;     // the script camera director (what kDirector reads)
inline constexpr std::uintptr_t kScriptLock = 0xAAD44E0;         // the lock every command handler takes (recursive)
inline constexpr std::uintptr_t kRenderState = 0x258;            // u32 in the director
inline constexpr std::uintptr_t kCreateBody = 0x0F;              // in kCreate: the code after the script-window test

struct Site {
    std::uintptr_t rva;
    std::uint8_t bytes[32];
    std::size_t n;
};
inline constexpr Site kDirector{0x4EE7630, {0x48, 0x8B, 0x05, 0xB9, 0x76, 0xB1, 0x04, 0xC3}, 8};  // mov rax,[rip+X]; ret
// i32 CreateCamera(director, u32 metadata): handle, or -1. push rsi; push rdi; sub rsp,28h; cmp byte [rip+X],1;
// jne; then the body: mov rdi,rcx; mov ecx,edx; mov edx,0FE12CE88h; call (the camera factory).
inline constexpr Site kCreate{0x5A734C0,
                              {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x80, 0x3D, 0xCB, 0xC4, 0x10, 0x05, 0x01, 0x75, 0x66,
                               0x48, 0x89, 0xCF, 0x89, 0xD1, 0xBA, 0x88, 0xCE, 0x12, 0xFE, 0xE8},
                              26};
// Its only way out: add rsp,28h; pop rdi; pop rsi; ret (the -1 path jumps here too).
inline constexpr Site kCreateEnd{0x5A7352E, {0x48, 0x83, 0xC4, 0x28, 0x5F, 0x5E, 0xC3}, 7};
// void DestroyCamera(director, i32 handle)
inline constexpr Site kDestroy{0x57F3240, {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x89, 0xCE, 0x89, 0xD1, 0xE8}, 13};
// void StartRendering(director, u32 blend ms, u8): state 1 at once when the blend is 0
inline constexpr Site kStart{0x5B7EDC0,
                             {0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x85, 0xD2, 0x75, 0x15, 0xC7, 0x81, 0x58, 0x02, 0x00, 0x00, 0x01},
                             21};
// void StopRendering(director, u32 blend ms, u8): state 3 at once when the blend is 0
inline constexpr Site kStop{0x18EDFA0,
                            {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x28, 0x85, 0xD2, 0x75, 0x17, 0xC7, 0x81, 0x58, 0x02, 0x00, 0x00, 0x03},
                            23};
// Lock enter / leave (the bytes stop before enter's gs:[58h] read, which a host may rewrite).
inline constexpr Site kLockEnter{0x0004B40, {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x28, 0x8B, 0x69, 0x1C, 0x48, 0x8B, 0x19}, 18};
inline constexpr Site kLockLeave{0x4D9DAB0, {0x48, 0x8B, 0x01, 0xFF, 0x49, 0x10, 0x75}, 7};

// What the feature needs from the camera director. Tests replace it.
struct Engine {
    std::function<std::string()> problem;       // why a camera cannot be made now, or empty
    std::function<int(std::uint32_t)> create;   // a camera from this metadata: its handle, or < 0
    std::function<void(int)> destroy;
    std::function<void(bool)> render;           // true: the active script camera takes the screen at once
    std::function<int()> state;                 // the director's render state, -1 when unknown
};

inline bool Matches(std::uintptr_t image, const Site& s) {
    std::uint8_t b[24] = {};
    return guarded::Copy(b, image + s.rva, s.n) && std::memcmp(b, s.bytes, s.n) == 0;
}

#if defined(_MSC_VER)
// entry(director, metadata, body): builds CreateCamera's frame (push rsi; push rdi; sub rsp,28h), then jumps
// to `body`. The body ends with the function's own epilogue, which returns to entry's caller. Nine bytes in
// a page of their own, made executable once.
using EntryFn = int (*)(std::uintptr_t, std::uint32_t, std::uintptr_t);
inline EntryFn CreateEntry() {
    static const EntryFn entry = []() -> EntryFn {
        static const std::uint8_t code[] = {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x41, 0xFF, 0xE0};  // ...; jmp r8
        void* p = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!p) return nullptr;
        std::memcpy(p, code, sizeof(code));
        DWORD old = 0;
        if (!VirtualProtect(p, 4096, PAGE_EXECUTE_READ, &old)) return nullptr;
        FlushInstructionCache(GetCurrentProcess(), p, sizeof(code));
        return reinterpret_cast<EntryFn>(p);
    }();
    return entry;
}
using DestroyFn = void (*)(std::uintptr_t, int);
using RenderFn = void (*)(std::uintptr_t, std::uint32_t, std::uint8_t);
using LockFn = void (*)(std::uintptr_t);
// A fault inside the game's function must not leave the script lock held: the callers leave it after these.
inline int GuardedCreate(EntryFn entry, std::uintptr_t dir, std::uint32_t meta, std::uintptr_t body) {
    __try {
        return entry(dir, meta, body);
    } __except (1) {
        return -2;
    }
}
inline bool GuardedDestroy(DestroyFn f, std::uintptr_t dir, int handle) {
    __try {
        f(dir, handle);
        return true;
    } __except (1) {
        return false;
    }
}
inline bool GuardedRender(RenderFn f, std::uintptr_t dir) {
    __try {
        f(dir, 0, 1);
        return true;
    } __except (1) {
        return false;
    }
}
#endif

// The game's own functions, found once in the title image (build kBuild only).
inline Engine RealEngine() {
    struct Live {
        bool looked = false;
        std::uintptr_t image = 0;  // 0: not this build, or a function is not as read
    };
    auto live = std::make_shared<Live>();
    auto image = [live]() -> std::uintptr_t {
        if (!live->looked) {
            std::uint32_t build = shvi::api() && shvi::api()->game_build ? shvi::api()->game_build() : 0;
            if (build == 0) return 0;  // the host does not know yet: look again later
            live->looked = true;
            std::uintptr_t img = build == kBuild ? cash::GameImage(build) : 0;
            bool ok = img != 0;
            for (const Site* s : {&kDirector, &kCreate, &kCreateEnd, &kDestroy, &kStart, &kStop, &kLockEnter, &kLockLeave})
                ok = ok && Matches(img, *s);
            live->image = ok ? img : 0;
        }
        return live->image;
    };
    auto director = [image]() -> std::uintptr_t {
        std::uint64_t d = 0;
        std::uintptr_t img = image();
        return img && cash::Read(img + kDirectorGlobal, d) ? static_cast<std::uintptr_t>(d) : 0;
    };
    Engine e;
    e.problem = [image, director]() -> std::string {
        std::uintptr_t img = image();
        if (!img) return "this game build is not supported, or its camera functions are not as read";
        if (!director()) return "the game's script camera director is not there yet";
#if defined(_MSC_VER)
        if (!CreateEntry()) return "no executable page for the camera call";
#endif
        return {};
    };
#if defined(_MSC_VER)
    // Runs `fn` on the director under the script lock; false when anything is missing or faults.
    auto locked = [image, director](auto&& fn) -> bool {
        std::uintptr_t img = image(), dir = director();
        if (!img || !dir) return false;
        reinterpret_cast<LockFn>(img + kLockEnter.rva)(img + kScriptLock);
        bool ok = fn(img, dir);
        reinterpret_cast<LockFn>(img + kLockLeave.rva)(img + kScriptLock);
        return ok;
    };
    e.create = [locked](std::uint32_t meta) {
        int h = -3;
        locked([&](std::uintptr_t img, std::uintptr_t dir) {
            h = GuardedCreate(CreateEntry(), dir, meta, img + kCreate.rva + kCreateBody);
            return h >= 0;
        });
        return h;
    };
    e.destroy = [locked](int handle) {
        locked([&](std::uintptr_t img, std::uintptr_t dir) { return GuardedDestroy(reinterpret_cast<DestroyFn>(img + kDestroy.rva), dir, handle); });
    };
    e.render = [locked](bool on) {
        locked([&](std::uintptr_t img, std::uintptr_t dir) {
            return GuardedRender(reinterpret_cast<RenderFn>(img + (on ? kStart.rva : kStop.rva)), dir);
        });
    };
#else
    e.create = [](std::uint32_t) { return -3; };
    e.destroy = [](int) {};
    e.render = [](bool) {};
#endif
    e.state = [director]() {
        std::uint32_t s = 0;
        std::uintptr_t dir = director();
        return dir && cash::Read(dir + kRenderState, s) ? static_cast<int>(s) : -1;
    };
    return e;
}
}  // namespace fpcam

// The namespaces progress, reward and vehpart below are ports of gta6master (MIT, see NOTICE): its natives,
// game addresses, layouts, constants, order of operations and timing, found by static analysis of the PS5 menu
// "LeonidaLoader" and found again in this build's image. gta6master compiled them but did not check any of them in
// game, and neither has this project: every feature built on them is experimental.

// Story progress: attributes, criminal record and relationship.
namespace progress {
struct Character {
    const char* name;
    std::uint32_t inventory;  // its inventory id (trainer::cash)
    std::uint32_t key;        // what the progress natives take: joaat("jason") / joaat("lucia")
    std::uint32_t scope;      // its stats' scope: joaat("charjason") / joaat("charlucia")
};
inline constexpr Character kJason{"Jason", cash::kJason, 0x257E5BACu, 0x25350E5Cu};
inline constexpr Character kLucia{"Lucia", cash::kLucia, 0x2FE5AF54u, 0xB3634B85u};
// From VI_GET_PLAYER_CHARACTER_HASH. Scripts compare it with "jason" and "lucia"; the personal vehicle feature
// compares it with "player_jason" (0x072B3FF4). Either spelling is taken.
inline const Character* CharacterOf(std::uint32_t hash) {
    if (hash == kJason.key || hash == 0x072B3FF4u) return &kJason;
    if (hash == kLucia.key || hash == 0xD058819Fu) return &kLucia;  // joaat("player_lucia")
    return nullptr;
}

// Attributes: four ranks 0..100. The rank command _0xC9441974E6FA0BD7 sits right after SET_ATTRIBUTE_BASE_RANK in
// the code and takes the character key where that one takes a ped; it is called for attribute a and for its pair
// a + kAttributePair. Each attribute also has two stats (kinds "rank" and "points") under the character's scope, set
// with STAT_ID_SET_INT. The items: joaat of "healthmax", "staminamax", "meleestaminamax", "specialabilitymax".
inline constexpr std::uint32_t kAttributeItems[] = {0x9DCAFF51u, 0xBCE54899u, 0x5370CE85u, 0x3FCF821Au};
inline constexpr int kAttributePair = 30;
inline constexpr std::uint32_t kStatRank = 0xE118B47Eu, kStatPoints = 0x87F41B44u;  // joaat("rank"), joaat("points")
// What STAT_ID_SET_INT takes the address of.
struct StatId {
    std::uint32_t kind, item, scope;
    std::int32_t index;  // -1
};
static_assert(sizeof(StatId) == 16, "a stat id is 16 bytes");

// Criminal record. The level command (_0x6FD083FFCF8D1155) answers a game value: 2, 4, 5, 7 for the menu's 0..3.
// One event (_0x708516B9C4A33070) moves the record one stage; a transition left in state 3 (_0x8E7E5529D775CC9F)
// is cleared first (_0xB99BA0E3611EFFBB). At most kRecordSteps events kRecordStepMs apart, then one score write
// (_0x4FA3A918D3A62600, scores from the PS5 menu's table) and a last check; never longer than kRecordMaxMs.
inline int RecordLevel(int game) { return game == 2 ? 0 : game == 4 ? 1 : game == 5 ? 2 : game == 7 ? 3 : -1; }
inline constexpr std::uint32_t kRecordUp = 0xA03E7082u, kRecordDownFrom1 = 0x6D9937B9u, kRecordDown = 0x5BF31C91u;
inline constexpr float kRecordScores[] = {-85.0f, -56.0f, -26.0f, 0.0f};
inline constexpr int kRecordSteps = 6;
inline constexpr std::uint32_t kRecordStepMs = 1500, kRecordMaxMs = 20000;

// Relationship: one value for the story, not per character. gta6master widens the bounds held by the relationship
// object to take the new points and clears its byte at +0x191 for the one call to the points command
// (_0xE511D254B392363D), then puts all three back; the grade command (_0x3F29BC097139E9E0) follows
// kRelationshipGradeMs later, with the byte cleared again, and _0x90E741FD01D39097 reads the points back.
inline constexpr std::uintptr_t kRelationshipRva = 0xA94B7A8;  // pointer to the object the three commands use
inline constexpr std::uintptr_t kRelHigh = 0x188, kRelLow = 0x18C, kRelBlocked = 0x191;  // i32, i32, u8
inline constexpr std::uint32_t kRelationshipGradeMs = 250;
inline int RelationshipGrade(int points) { return points < 21 ? 0 : points < 61 ? 1 : points < 86 ? 2 : 3; }
}  // namespace progress

// Cash added through the game's own inventory transaction, the way a pickup adds it (gta6master: build 1794606036).
// One request per batch of at most kBatch (a float holds every amount up to it exactly); the next batch is sent only
// once the balance reads exactly what the last one should give, and a run whose balance has not moved that way within
// kConfirmMs stops without sending anything again. A request already sent is the game's: it may still complete.
namespace reward {
inline constexpr std::uintptr_t kInventoryRva = 0x2EDE700;      // void* (): the local player's inventory
inline constexpr std::uintptr_t kBalanceRva = 0xB1EF00;         // i64 (inventory, currency, item): < 0 on failure
inline constexpr std::uintptr_t kSubmitRva = 0x1BDFAB0;         // void (inventory, u32* transaction, const Request*, u8 2)
inline constexpr std::uintptr_t kRequestVtableRva = 0x670ED20;  // the inventory grant request (made at 0x0333C930)
inline constexpr std::uintptr_t kNoTransactionRva = 0xAB3CD80;  // u32: the id that means "no transaction"
inline constexpr std::uint32_t kCurrency = 0x7C407083u;         // joaat("currency_cash")
inline constexpr std::uint32_t kCashItem = 0x96F2DE61u, kRewardEntry = 0x64C35A35u, kReason = 0xE9458527u;  // names not known
inline constexpr std::uint32_t kPickup = 0xBC9403C8u;           // joaat("pickup"): the request's type
inline constexpr std::int64_t kBatch = 100000;
inline constexpr std::uint32_t kConfirmMs = 10000;

struct Reward {
    std::uint32_t hash;
    float amount;
    std::uint32_t flags;
};
// The submit function copies both arrays before it queues its own transaction, so this can live on the stack.
struct Request {
    std::uintptr_t vtable;
    std::uint64_t context;
    std::uint32_t type, flags, reason, reserved;
    std::uint32_t capacity, count;
    Reward* rewards;
    std::uint32_t extraCapacity, extraCount;
    void* extra;
};
static_assert(sizeof(Reward) == 12, "a reward entry is 12 bytes");
static_assert(sizeof(Request) == 0x40 && offsetof(Request, rewards) == 0x28, "the request is 0x40 bytes");

// What the cash grant needs from the game. Tests replace it.
struct Engine {
    std::function<std::string()> problem;                                     // why no grant can be made, or empty
    std::function<std::uintptr_t()> inventory;                                // the local player's inventory, or 0
    std::function<bool(std::uintptr_t, std::int64_t&)> balance;               // its cash balance; false if unreadable
    std::function<bool(std::uintptr_t, std::int64_t, std::uint32_t&)> grant;  // one request; false if refused
};

#if defined(_MSC_VER)
inline std::uintptr_t GuardedInventory(std::uintptr_t fn) {
    __try {
        return reinterpret_cast<std::uintptr_t (*)()>(fn)();
    } __except (1) {
        return 0;
    }
}
inline bool GuardedBalance(std::uintptr_t fn, std::uintptr_t inventory, std::int64_t& out) {
    __try {
        out = reinterpret_cast<std::int64_t (*)(std::uintptr_t, std::uint32_t, std::uint32_t)>(fn)(inventory, kCurrency, kCashItem);
        return out >= 0;
    } __except (1) {
        return false;
    }
}
inline bool GuardedSubmit(std::uintptr_t fn, std::uintptr_t inventory, std::uint32_t* transaction, const Request* request) {
    __try {
        reinterpret_cast<void (*)(std::uintptr_t, std::uint32_t*, const Request*, std::uint8_t)>(fn)(inventory, transaction, request, 2);
        return true;
    } __except (1) {
        return false;
    }
}
#endif

// The game's own functions, in the title image of build cash::kBuild only, each checked to be code of that image
// (and the request's vtable to point at such code) before anything is called.
inline Engine RealEngine() {
    struct Live {
        bool looked = false;
        std::uintptr_t image = 0;
    };
    auto live = std::make_shared<Live>();
    auto image = [live]() -> std::uintptr_t {
        if (!live->looked) {
            std::uint32_t build = shvi::api() && shvi::api()->game_build ? shvi::api()->game_build() : 0;
            if (build == 0) return 0;  // not known yet: look again later
            live->looked = true;
            std::uintptr_t img = build == cash::kBuild ? cash::GameImage(build) : 0;
            std::uint64_t first = 0;  // the vtable's first entry
            bool ok = img && cash::Executable(img, kInventoryRva) && cash::Executable(img, kBalanceRva) &&
                      cash::Executable(img, kSubmitRva) && cash::Read(img + kRequestVtableRva, first) && first > img &&
                      cash::Executable(img, static_cast<std::uintptr_t>(first) - img);
            live->image = ok ? img : 0;
        }
        return live->image;
    };
    Engine e;
    e.problem = [image]() -> std::string {
        return image() ? std::string() : "this game build is not supported, or its inventory functions are not where they were read";
    };
#if defined(_MSC_VER)
    e.inventory = [image]() -> std::uintptr_t {
        std::uintptr_t img = image();
        return img ? GuardedInventory(img + kInventoryRva) : 0;
    };
    e.balance = [image](std::uintptr_t inventory, std::int64_t& out) {
        std::uintptr_t img = image();
        return img && inventory && GuardedBalance(img + kBalanceRva, inventory, out);
    };
    e.grant = [image](std::uintptr_t inventory, std::int64_t amount, std::uint32_t& transaction) {
        std::uintptr_t img = image();
        std::uint32_t none = 0;
        if (!img || !inventory || amount <= 0 || amount > kBatch || !cash::Read(img + kNoTransactionRva, none)) return false;
        Reward reward{kRewardEntry, static_cast<float>(amount), 0};
        Request request{img + kRequestVtableRva, 0, kPickup, 0, kReason, 0, 1, 1, &reward, 0, 0, nullptr};
        transaction = none;  // left as it is by a refusal: never taken for the last batch's id
        return GuardedSubmit(img + kSubmitRva, inventory, &transaction, &request) && transaction != none;
    };
#else
    e.inventory = [] { return std::uintptr_t{0}; };
    e.balance = [](std::uintptr_t, std::int64_t&) { return false; };
    e.grant = [](std::uintptr_t, std::int64_t, std::uint32_t&) { return false; };
#endif
    return e;
}
}  // namespace reward

// Vehicle parts: which part a vehicle has fitted in a category. The game has no native for it; gta6master calls the
// engine. The vehicle object comes from the host's entity_ptr (the generic resolver it found by pattern; gta6master
// uses 0x007BA630, the CDynamicEntity one: the same object for a vehicle), its entity id is at +0x9C.
namespace vehpart {
inline constexpr std::uintptr_t kModComponentRva = 0x4E681D0;  // u64 (u32 entity id): the vehicle's mod component, 0 if none
inline constexpr std::uintptr_t kPartRva = 0x1244DC0;          // void (u32* part, u32 entity id, u32 category)
inline constexpr std::uint32_t kBoost = 0xCF237743u;           // joaat("boost"): the nitro category
inline constexpr std::uint32_t kNitroKit = 0x587B20F4u;        // the nitro kit part (name not known)

// The part `vehicle` has fitted in `category`; false when it cannot be read. Tests replace it.
using PartFn = std::function<bool(const Ref&, std::uint32_t, std::uint32_t&)>;

#if defined(_MSC_VER)
inline std::uintptr_t GuardedComponent(std::uintptr_t fn, std::uint32_t id) {
    __try {
        return reinterpret_cast<std::uintptr_t (*)(std::uint32_t)>(fn)(id);
    } __except (1) {
        return 0;
    }
}
inline bool GuardedPart(std::uintptr_t fn, std::uint32_t* part, std::uint32_t id, std::uint32_t category) {
    __try {
        reinterpret_cast<void (*)(std::uint32_t*, std::uint32_t, std::uint32_t)>(fn)(part, id, category);
        return true;
    } __except (1) {
        return false;
    }
}
#endif

inline PartFn RealPart() {
    struct Live {
        bool looked = false;
        std::uintptr_t image = 0;
    };
    auto live = std::make_shared<Live>();
    return [live](const Ref& vehicle, std::uint32_t category, std::uint32_t& part) -> bool {
        if (!live->looked) {
            std::uint32_t build = shvi::api() && shvi::api()->game_build ? shvi::api()->game_build() : 0;
            if (build == 0) return false;  // not known yet: look again later
            live->looked = true;
            std::uintptr_t img = build == cash::kBuild ? cash::GameImage(build) : 0;
            live->image = img && cash::Executable(img, kModComponentRva) && cash::Executable(img, kPartRva) ? img : 0;
        }
#if defined(_MSC_VER)
        const std::uintptr_t img = live->image;
        void* object = img ? shvi::entity_ptr(vehicle) : nullptr;
        std::uint32_t id = 0;
        if (!object || !cash::Read(reinterpret_cast<std::uintptr_t>(object) + 0x9C, id) || !GuardedComponent(img + kModComponentRva, id))
            return false;
        part = 0;
        return GuardedPart(img + kPartRva, &part, id, category);
#else
        (void)vehicle;
        (void)category;
        (void)part;
        return false;
#endif
    };
}
}  // namespace vehpart

// "name" or "0xHEX" -> hash (a user list entry)
inline std::uint64_t ParseHashEntry(const std::string& e) {
    if (e.size() > 2 && e[0] == '0' && (e[1] == 'x' || e[1] == 'X')) return std::strtoull(e.c_str() + 2, nullptr, 16);
    // "name  0xKEY": a display name followed by the 64-bit key (names alone do not resolve in GTA VI)
    std::size_t k = e.rfind(" 0x");
    if (k != std::string::npos) return std::strtoull(e.c_str() + k + 3, nullptr, 16);
    return HashName32(e);
}
inline std::uint64_t PackXY(const Vec3& v) { return shvi_f2u(v.x) | (shvi_f2u(v.y) << 32); }

// GTA VI model keys are 64 bits and neither half is the name's joaat (model info +0x68 holds that) (seen in game
// 2026-11-26: the player's model is 0x6B13B6B43F959856; IS_MODEL_A_PED is 1 for it and 0 for 0x3F959856). The
// generated wrappers type models as a 32-bit Hash and drop the high half, so model natives go through these.
using ModelKey = std::uint64_t;
inline ModelKey ModelOf(const Ref& r) {
    return shvi::invoke<std::uint64_t>(shvi::sdk::EngineHash("GET_ENTITY_MODEL"), r.lo, r.hi);
}
inline bool ModelQuery(std::string_view native, ModelKey m) {
    return (shvi::invoke<std::uint64_t>(shvi::sdk::EngineHash(native), m) & 0xFF) != 0;
}

// Async natives build a script Task before they do anything and take its type as their last argument:
// a token for Task<T> in the calling script program's type space. A plugin is not a script program.
// Both built-in types were tried in game on 2026-11-25 and neither works:
//   0x8000002F  System.Threading.Tasks.Task`1 (run 8): the native returned a task, and seconds later the
//               garbage collector crashed on it. An object of the open generic type has no runtime type.
//   0x8000002E  System.Threading.Tasks.Task (run 9): the native faulted inside task setup; the game exited.
// So these calls need a real instantiated Task<T> from a loaded program. The way to get one is to call the
// game's own script wrappers (module "native": func_018247 creates a ped, func_01BE38 an object) through
// the VM instead of the native. Until the hook can call script functions, the features are blocked.
inline constexpr std::int32_t kTaskTypeToken = static_cast<std::int32_t>(0x8000002Eu);
// Argument forms: where a native takes flags whose meaning is not known, the trainer passes the form shipped
// scripts use most (tally of literal call sites, 2026-11-25). SET_WEATHER_TYPE only worked in game in that form.
inline constexpr const char* kAsyncBlocked = "needs a script-side Task<T>: crashed the game in runs 8 and 9";
// Creation through the script wrappers (runs 10-15): with every flag zero the wrapper returns a task and
// nothing is created; with the flags a shipped script sets, the engine allocates a pooled object and
// faults in the allocator (0x1406728F0), because the per-thread table it registers objects in (script
// heap +0x17D8) is not valid on the worker thread at tick time. Entering the engine's script scope first
// is the likely fix; that path crashed on its first try and is now only fail-safe, not working.
inline constexpr const char* kSpawnBlocked = "the ped is not created (flags zero) or the engine faults (script flags): runs 10-15";
// What unblocked it (2026-11-26): the native registers its task under a weak GC handle, so the task was reclaimed
// and the request died with it; ABI 1.7 script_object_pin holds a strong one. And the model must be the full
// 64-bit key: with the 32-bit hash the creation fails its model check and completes at once with no entity.
inline constexpr const char* kSpawnChecked = "2026-11-26: ped and object creation through the script wrappers completes with the new entity once the task is pinned (ABI 1.7) and the model is the full 64-bit key";

enum class Category { Player, Weapons, Vehicle, Spawn, Teleport, Time, Weather, World, Misc, Count };
inline const char* CategoryName(Category c) {
    static const char* n[] = {"PLAYER", "WEAPONS", "VEHICLE", "SPAWN", "TELEPORT", "TIME", "WEATHER", "WORLD", "MISC"};
    return n[static_cast<int>(c)];
}

// What a feature sees each frame.
struct Ctx {
    Ref ped{};             // player ped
    Ref veh{};             // vehicle the player uses, or zero
    bool inVehicle = false;
    bool menuOpen = false; // the trainer's menu is open (Tick's argument)
    std::uint32_t nowMs = 0;
    float dt = 0.0f;
    Ref Target() const { return inVehicle ? veh : ped; }  // what "teleport me" moves
};

enum class Kind { Action, Toggle, Int, Float, Choice };
enum class Hold { None, Interval, Frame };  // how a switched-on toggle is kept applied

struct Feature {
    std::string id, label;
    Category cat = Category::Misc;
    Kind kind = Kind::Action;
    Hold hold = Hold::None;
    std::vector<const char*> needs;  // every native the feature calls
    bool guess = false;              // an argument's meaning is assumed (GTA V analogy), not checked
    const char* blocked = nullptr;   // set when the feature is known not to work: never run, the label says why
    bool scriptCall = false;         // goes through a script function (ABI 1.6 script_function_call)
    const char* checked = nullptr;   // confirmed by read-back in the running game (which run, what it showed):
                                     // lifts "experimental" whatever the names' confidence
    const char* risk = nullptr;      // what it changes for good (the save): the menu's footer says so
    // state
    bool on = false;
    int i = 0, imin = 0, imax = 0, istep = 1;
    float f = 0, fmin = 0, fmax = 0, fstep = 0.1f;
    std::vector<std::string> options;
    // behaviour
    std::function<void(Ctx&, Feature&)> run;   // Action: do it. Toggle: apply current `on`. Value: apply the value.
    std::function<void(Ctx&, Feature&)> tick;  // optional: every frame while on (Hold::Frame)
    // computed by Refresh()
    bool available = false, experimental = false;
    Conf weakest = Conf::Unknown;
    std::string missing;
    std::uint32_t lastApply = 0;
};

struct Settings {
    bool allowExperimental = true;   // run features whose natives are not corroborated (EXP badge); off only
                                     // through the autorun step "settings.experimental off"
    int reapplyMs = 750;             // Hold::Interval period
    bool showStatus = true;
    bool pinTask = false;            // run-22 experiment, autorun step settings.pintask
    bool runBlocked = false;         // run features marked blocked anyway: for tests and for retrying them in a run, not in the menu
    bool getIn = true;               // Vehicles: seat the player in a vehicle once it has spawned
    bool keepPrevious = false;       // Vehicles: a new cheat vehicle does not remove the last one
    float menuSize = 1.0f;           // Settings > Menu size: the menu drawn this many times as large (0.6 to 1.6),
                                     // kept in shvi\trainer_settings.txt
};

class Trainer {
public:
    using Exists = std::function<bool(const char*)>;
    using Clock = std::function<std::uint32_t()>;

    Trainer() {
        exists_ = [](const char* n) { return shvi::native_exists(std::string_view(n)); };
        canScriptCall_ = [] { return shvi::api() && SHVI_API_HAS(shvi::api(), script_function_call); };
        callScript_ = [](std::uint32_t prog, std::uint32_t off, const std::uint64_t* args, std::uint32_t argc, std::uint64_t* ret, std::uint32_t retc) {
            return shvi::script_function_call(prog, off, args, argc, ret, retc);
        };
        pinScript_ = [](std::uint64_t obj, std::uint64_t* pin) { return shvi::script_object_pin(obj, pin); };
        unpinScript_ = [](std::uint64_t pin) { return shvi::script_object_unpin(pin); };
        clock_ = [] {
            using namespace std::chrono;
            return static_cast<std::uint32_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
        };
        Register();
    }
    // Test seams: replace how natives are probed and how time is read.
    void SetExists(Exists e) { exists_ = std::move(e); }
    void SetClock(Clock c) { clock_ = std::move(c); }
    using ScriptCall = std::function<int(std::uint32_t, std::uint32_t, const std::uint64_t*, std::uint32_t, std::uint64_t*, std::uint32_t)>;
    void SetScriptCall(std::function<bool()> can, ScriptCall call) { canScriptCall_ = std::move(can); callScript_ = std::move(call); }
    using PinFn = std::function<int(std::uint64_t, std::uint64_t*)>;
    using UnpinFn = std::function<int(std::uint64_t)>;
    void SetPin(PinFn pin, UnpinFn unpin) { pinScript_ = std::move(pin); unpinScript_ = std::move(unpin); }
    // Where the cash button finds the inventory manager (default: the title image, see trainer::cash).
    void SetCashManager(std::function<std::uintptr_t()> m) { cashManager_ = std::move(m); }
    // The game's inventory manager, or 0 (logged) when the build is not the one read.
    std::uintptr_t CashManager() {
        std::uint64_t m = 0;
        if (cashManager_) {
            m = cashManager_();
        } else {
            std::uint32_t build = shvi::api() && shvi::api()->game_build ? shvi::api()->game_build() : 0;
            std::uintptr_t image = build == cash::kBuild ? cash::GameImage(build) : 0;
            if (!image || !cash::Read(image + cash::kManagerRva, m)) {
                Log("trainer: cash: game build " + std::to_string(build) + " not supported or image not found");
                return 0;
            }
        }
        if (!m) Log("trainer: cash: the game's inventory is not there yet");
        return static_cast<std::uintptr_t>(m);
    }
    void SetCamEngine(fpcam::Engine e) { cam_ = std::move(e); }
    int FirstPersonCamera() const { return fp_.cam; }
    // Test seams for the gta6master ports: the game's inventory functions, its relationship object (address, or 0),
    // the part a vehicle has fitted, and the cap the cash grant keeps carried cash under (cash::kCap).
    void SetRewardEngine(reward::Engine e) { reward_ = std::move(e); }
    void SetRelationshipObject(std::function<std::uintptr_t()> f) { relationship_ = std::move(f); }
    void SetVehiclePart(vehpart::PartFn f) { vehiclePart_ = std::move(f); }
    void SetCashCap(std::int64_t cap) { cashCap_ = cap; }

    Settings settings;
    std::vector<Feature>& Features() { return features_; }
    Feature* Find(const std::string& id) {
        for (auto& f : features_)
            if (f.id == id) return &f;
        return nullptr;
    }
    const Ctx& Context() const { return ctx_; }
    bool HasNotice() const { return !notice_.empty() && ctx_.nowMs - noticeTime_ < 5000; }
    const std::string& Status() const { return HasNotice() ? notice_ : status_; }
    // log = false: the status line only (a Lua script's fro.notify logs each new text itself).
    void Notify(const std::string& message, bool log = true) {
        notice_ = message;
        noticeTime_ = ctx_.nowMs;
        if (log) Log("trainer: " + message);
    }

    // Which features can run in this build. Call once the host has bound its native table, and again
    // whenever that may have changed (cheap: one lookup per needed native).
    void Refresh() {
        PollCatalog();
        haveCore_ = exists_("PLAYER_PED_ID");
        for (auto& f : features_) {
            f.missing.clear();
            f.weakest = Conf::Verified;
            for (const char* n : f.needs) {
                if (!exists_(n)) {
                    if (!f.missing.empty()) f.missing += ", ";
                    f.missing += n;
                }
                Conf c = ConfidenceOf(n);
                if (static_cast<int>(c) > static_cast<int>(f.weakest)) f.weakest = c;
            }
            if (f.scriptCall && !canScriptCall_()) {
                if (!f.missing.empty()) f.missing += ", ";
                f.missing += "script_function_call (host ABI 1.6)";
            }
            f.available = f.missing.empty() && haveCore_ && f.weakest != Conf::Denied && (!f.blocked || settings.runBlocked);
            f.experimental = !f.checked && (f.guess || f.scriptCall || static_cast<int>(f.weakest) > static_cast<int>(Conf::Inferred));
        }
    }
    bool Usable(const Feature& f) const { return f.available && (!f.experimental || settings.allowExperimental); }

    // The label a menu shows: availability and confidence are visible, never silent.
    std::string Label(const Feature& f) const {
        if (f.blocked && !settings.runBlocked) return "[blocked] " + f.label;
        if (!f.available) return "[n/a] " + f.label;
        if (f.experimental) return (settings.allowExperimental ? "[exp] " : "[locked] ") + f.label;
        return f.label;
    }

    // Per frame, from a script fiber. menuOpen: whether the plugin's menu is open (held controls stay off then).
    void Tick(bool menuOpen = false) {
        std::uint32_t now = clock_();
        ctx_.dt = lastTick_ ? (now - lastTick_) / 1000.0f : 0.0f;
        ctx_.nowMs = now;
        ctx_.menuOpen = menuOpen;
        lastTick_ = now;
        ++frame_;
        if (favDirty_) RefillFavorites();  // here, not in the menu callback that changed them
        if (!haveCore_) return;
        ctx_.ped = A::PLAYER_PED_ID();
        ctx_.veh = Ref{};
        ctx_.inVehicle = false;
        if (Valid(ctx_.ped) && exists_("GET_VEHICLE_PED_IS_USING")) {
            ctx_.veh = A::GET_VEHICLE_PED_IS_USING(ctx_.ped, false);
            ctx_.inVehicle = Valid(ctx_.veh);
        }
        if (Valid(registrationVehicle_)) StepRegistration();
        StepCoreHooks(now);
        if (!Valid(ctx_.ped)) return;
        for (auto& f : features_) {
            if (f.kind != Kind::Toggle || !f.on || !Usable(f)) continue;
            if (f.hold == Hold::Frame) {
                if (f.tick) f.tick(ctx_, f);
                else if (f.run) f.run(ctx_, f);
            } else if (f.hold == Hold::Interval && now - f.lastApply >= static_cast<std::uint32_t>(settings.reapplyMs)) {
                f.lastApply = now;
                if (f.run) f.run(ctx_, f);
            }
        }
        if (settings.showStatus) UpdateStatus();
        CheckSpawnWatch();
        StepRetry();
        StepReveal();
        StepCollectionScan();
        StepEnginePower();
        StepRadioLog(now);
        StepSeat(now);
        StepEngineTeleport(now);
        StepRecord(now);
        StepRelationship(now);
        StepCashGrant(now);
        StepNitro(now);
    }

    // SHVI_RADIO_LOG=1: logs the player's radio station and whether they are in a vehicle when either
    // changes (checked every 50 ms), and tells KLBF's radio (KLBF_RADIO_DIR) which follows the station's stream.
    void StepRadioLog(std::uint32_t now) {
        static const bool on = [] {
            const char* v = std::getenv("SHVI_RADIO_LOG");
            return v && v[0] == '1';
        }();
        if (!on || now - radioLogAt_ < 50 || !exists_("GET_PLAYER_RADIO_STATION_INDEX")) return;
        radioLogAt_ = now;
        int station = A::GET_PLAYER_RADIO_STATION_INDEX();
        int inVeh = ctx_.inVehicle ? 1 : 0;
        if (station == radioStation_ && inVeh == radioInVeh_) return;
        radioStation_ = station;
        radioInVeh_ = inVeh;
        char b[96];
        std::snprintf(b, sizeof(b), "radio: station %d, in vehicle %d", station, inVeh);
        Log(b);
#ifdef _WIN32
        // Told to KLBF's radio (same process) through Local\KlbfRadioState: magic, change count,
        // station, in vehicle.
        static volatile std::int32_t* state = []() -> volatile std::int32_t* {
            HANDLE h = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 64, L"Local\\KlbfRadioState");
            if (!h) return nullptr;
            return static_cast<volatile std::int32_t*>(MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, 64));
        }();
        if (state) {
            state[2] = station;
            state[3] = inVeh;
            state[0] = 0x4F494452;  // "RDIO"
            InterlockedIncrement(reinterpret_cast<volatile LONG*>(&state[1]));
        }
#endif
    }
    std::uint32_t radioLogAt_ = 0;
    int radioStation_ = -1000;
    int radioInVeh_ = -1;

    // Runs an action, or applies a toggle/value that the menu just changed.
    bool Activate(Feature& f) {
        if (!Usable(f)) {
            Log(f.blocked ? "blocked: " + f.label + " (" + f.blocked + ")"
                : f.available ? "locked (experimental natives are off): " + f.label
                              : "not available: " + f.label + " needs " + f.missing);
            if (f.kind == Kind::Toggle) f.on = false;
            return false;
        }
        if (!Valid(ctx_.ped)) return false;
        f.lastApply = ctx_.nowMs;
        if (f.run) f.run(ctx_, f);
        return true;
    }
    bool Activate(const std::string& id) {
        Feature* f = Find(id);
        return f && Activate(*f);
    }
    bool Set(const std::string& id, bool on) {
        Feature* f = Find(id);
        if (!f || f->kind != Kind::Toggle) return false;
        f->on = on;
        return Activate(*f);
    }
    // Before the plugin is unloaded (hot reload, docs/CONSOLE.md): every toggle that is on applies its off value
    // once, so the game is not left in a state the next trainer does not know about. Returns how many ran.
    int SwitchAllOff() {
        int n = 0;
        for (auto& f : features_) {
            if (f.kind != Kind::Toggle || !f.on) continue;
            f.on = false;
            if (Usable(f) && Valid(ctx_.ped) && f.run) {
                f.run(ctx_, f);
                ++n;
            }
        }
        return n;
    }

    // Menu order: each category's features under section headings (kSections), in that order; features the
    // table does not name follow at the end under "More". The pair's section is set on a group's first feature.
    std::vector<std::pair<const char*, Feature*>> Ordered(Category cat) {
        struct Group { Category cat; const char* title; std::vector<const char*> ids; };
        using C = Category;
        static const std::vector<Group> kSections = {
            {C::Player, "Health", {"player.god", "player.damageblock", "player.heal", "player.autoheal", "player.maxhealth", "player.regen",
                                   "player.vitals", "player.keepvitals", "player.vitalindex", "player.vitalvalue", "player.nodamage", "player.proofs",
                                   "player.onlyplayerdamage", "player.noragdoll", "player.suicide"}},
            {C::Player, "Wanted level", {"player.clearwanted", "player.neverwanted", "player.setwanted", "player.maxwanted",
                                         "player.wantedoff", "player.ignored", "player.policeignore"}},
            {C::Player, "Abilities", {"player.stamina", "player.staminause", "player.staminaregen", "player.staminamult", "player.breath",
                                      "player.ability", "player.abilitycharge", "player.abilityfull", "player.abilityreset",
                                      "player.abilityoff", "player.accuracy"}},
            {C::Player, "Movement", {"player.moverate", "player.fastrun", "player.autowalk", "player.jump", "player.launch", "player.freeze",
                                     "player.nogravity", "player.entitygravity", "player.nocollision"}},
            {C::Player, "Appearance", {"player.invisible", "player.alpha", "player.model", "player.sweat", "player.clean", "player.extinguish"}},
            {C::Player, "Story", {"player.bringsecond", "player.stoptasks"}},
            {C::Player, "Progress", {"player.attrhealth", "player.attrstamina", "player.attrmelee", "player.attrfocus", "player.attrapply",
                                     "player.recordlevel", "player.recordapply", "player.relpoints", "player.relapply"}},
            {C::Player, "Money", {"player.cashfill", "player.cashfill.lucia", "player.grantamount", "player.grantcash", "player.banklevel",
                                  "player.bankfill"}},
            {C::Weapons, "Ammo", {"weapon.infclip", "weapon.ammolock", "weapon.refill", "weapon.autorefill", "weapon.fillclip",
                                  "weapon.ammotype", "weapon.setammo", "weapon.removeammo", "weapon.jamothers"}},
            {C::Weapons, "Weapons", {"weapon.collection", "weapon.bestcollection", "weapon.equip", "weapon.findcollection",
                                     "weapon.cancelcollection", "weapon.givecount", "weapon.give", "weapon.giveall", "weapon.drop",
                                     "weapon.hide", "weapon.keepdrop", "weapon.allowinputs"}},
            {C::Weapons, "Shooting", {"weapon.oneshot", "weapon.explosive"}},
            {C::Vehicle, "Condition", {"veh.repair", "veh.autorepair", "veh.god", "veh.clean", "veh.refuel", "veh.keepfuel", "veh.fixtyres",
                                       "veh.bulletprooftyres", "veh.bursttyres", "veh.extinguish", "veh.explode", "veh.delete"}},
            {C::Vehicle, "Driving", {"veh.engine", "veh.boostspeed", "veh.boost", "veh.nitro", "veh.stop", "veh.power", "veh.maxspeed",
                                     "veh.steerbias", "veh.handbrake", "veh.burnout", "veh.flip", "veh.launch", "veh.nogravity",
                                     "veh.seatbelt"}},
            {C::Vehicle, "Lights and doors", {"veh.lights", "veh.fullbeam", "veh.hazards", "veh.interiorlight", "veh.alarm", "veh.locks",
                                              "veh.opendoors", "veh.closedoors", "veh.breakdoors"}},
            {C::Vehicle, "Paint", {"veh.paintprimary", "veh.paintsecondary", "veh.paint"}},
            {C::Vehicle, "Tracker", {"veh.trackerlist", "veh.removetracker"}},
            {C::Vehicle, "Personal vehicle", {"veh.jasonpersonal"}},
            {C::Spawn, "Story characters", {"spawn.character", "spawn.charspawn", "spawn.charlist", "spawn.charinfo", "spawn.charbring",
                                            "spawn.chardespawn"}},
            {C::Spawn, "Models", {"spawn.model", "spawn.distance", "spawn.vehicle", "spawn.vehiclecopy", "spawn.collectvehicles", "spawn.ped", "spawn.pedcopy",
                                  "spawn.clone", "spawn.object", "spawn.objectcopy"}},
            {C::Spawn, "Clean up", {"spawn.deletepeds", "spawn.deletevehicles"}},
            {C::Teleport, "Quick", {"teleport.tosecond", "tp.waypoint", "tp.clearwaypoint", "tp.step", "tp.forward", "tp.up", "tp.down",
                                    "tp.noclip", "tp.heading"}},
            {C::Teleport, "Saved positions", {"tp.slot", "tp.save", "tp.load"}},
            {C::Teleport, "Coordinates", {"tp.x", "tp.y", "tp.z", "tp.fill", "tp.go", "tp.streamed", "tp.streamedstop"}},
            {C::World, "Population", {"world.traffic", "world.holdtraffic", "world.peds", "world.holdpeds", "world.holdambient",
                                      "world.flee", "world.nocops", "world.notrains", "world.noboats"}},
            {C::World, "Nearby", {"world.radius", "world.cleararea", "world.killpeds", "world.pedcash", "world.givepedcash", "world.freezepeds", "world.deletepeds",
                                  "world.deletevehicles", "world.explodevehicles", "world.repairvehicles", "world.launchvehicles",
                                  "world.stopfires"}},
            {C::World, "Map", {"world.fowid", "world.revealmap"}},
            {C::World, "Physics", {"world.explosiontype", "world.explosion", "world.gravity", "world.pause"}},
            {C::Misc, "First person", {"misc.firstperson", "misc.fpfov", "misc.fpheight"}},
            {C::Misc, "Screen and sound", {"misc.camshake", "misc.stopshake", "misc.clearfx", "misc.tcstrength", "misc.radionext"}},
            {C::Misc, "Logging", {"misc.logpos", "misc.logmodel", "misc.logcash", "misc.character", "misc.probe", "misc.counts"}},
            {C::Misc, "Tools", {"misc.console"}},
        };
        std::vector<std::pair<const char*, Feature*>> out;
        std::vector<const Feature*> placed;
        bool anyGroup = false;
        for (const Group& g : kSections) {
            if (g.cat != cat) continue;
            const char* head = g.title;
            for (const char* id : g.ids) {
                Feature* f = Find(id);
                if (!f || f->cat != cat) continue;
                out.emplace_back(head, f);
                placed.push_back(f);
                head = nullptr;
                anyGroup = true;
            }
        }
        const char* head = anyGroup ? "More" : nullptr;
        for (auto& f : features_) {
            if (f.cat != cat || std::find(placed.begin(), placed.end(), &f) != placed.end()) continue;
            out.emplace_back(head, &f);
            head = nullptr;
        }
        return out;
    }

    // The badge a menu row shows for a feature that is not plain usable, and its colour.
    static constexpr shvi::ui::Color kTagExp{217, 119, 6, 235}, kTagLocked{120, 85, 20, 235}, kTagBlocked{200, 40, 50, 235},
        kTagNa{70, 70, 80, 235}, kTagCount{255, 255, 255, 34};
    std::string Tag(const Feature& f) const {
        if (f.blocked && !settings.runBlocked) return "BLOCKED";
        if (!f.available) return "N/A";
        if (f.experimental) return settings.allowExperimental ? "EXP" : "LOCKED";
        return {};
    }
    shvi::ui::Color TagColor(const Feature& f) const {
        if (f.blocked && !settings.runBlocked) return kTagBlocked;
        if (!f.available) return kTagNa;
        return settings.allowExperimental ? kTagExp : kTagLocked;
    }
    // What a feature can change for good (the save): shown even when the feature is experimental.
    static const char* RiskNote(const Feature& f) {
        if (f.id == "veh.jasonpersonal") return "Replacing Jason's vehicle can remove his previous car from the garage.";
        if (f.id == "veh.removetracker") return "Changes the car for good: a car you keep is saved without its tracker. Back up your save first.";
        if (f.id == "veh.paint") return "Writes the car's colours directly; the next save may keep them. Back up your save first.";
        return nullptr;
    }
    // The footer line for a feature: why it is unavailable, or what to expect.
    std::string Hint(const Feature& f) const {
        if (f.blocked && !settings.runBlocked) return std::string("Blocked: ") + f.blocked;
        if (!f.available) return f.missing.empty() ? "Not available in this build" : "Needs " + f.missing;
        if (f.experimental && !settings.allowExperimental) return "Experimental: switched off for this run";
        if (const char* note = RiskNote(f)) return f.experimental ? std::string("Experimental, not tried in game. ") + note : note;
        if (f.id == "misc.console") return "Type a native and its arguments, Enter runs it. The key left of 1 opens and closes it too.";
        const std::string risk = f.risk ? std::string(". ") + f.risk : std::string();
        if (f.experimental) return std::string("Experimental: ") + (f.guess ? "an argument is assumed" : "native names are unconfirmed") + risk;
        return f.risk ? f.risk : std::string();
    }

    // One page per category plus settings. Call after Refresh(); call again to rebuild labels.
    void BuildMenu(shvi::ui::Menu& menu) {
        using shvi::ui::Page;
        static const char* const kTitles[] = {"Player", "Weapons", "Vehicle", "Spawn", "Teleport", "Time", "Weather", "World", "Misc"};
        static const char* const kHints[] = {"Health, wanted level, abilities, movement",
                                             "Ammo, loadouts, equip, shooting",
                                             "The vehicle you are in: repair, handling, lights, doors, paint, tracker",
                                             "Story characters, models, nearby entities",
                                             "Waypoint, slots, coordinates, no-clip",
                                             "Clock, presets, game speed",
                                             "Weather type, rain and wind",
                                             "Traffic, pedestrians, nearby actions, gravity",
                                             "Camera, screen effects, radio, logging, console"};
        Page* pages[static_cast<int>(Category::Count)] = {};
        for (int c = 0; c < static_cast<int>(Category::Count); ++c) pages[c] = &menu.AddPage(CategoryName(static_cast<Category>(c)));
        // Vehicles first: the game's own catalog, by kind then make, each list searchable by typing.
        {
            Page& cars = menu.AddPage("Vehicles");
            menu.Root().Submenu("Vehicles", cars).Hint("Every vehicle of the game: cars, bikes, boats, aircraft...");
            BuildVehiclePages(menu, cars);
        }
        Page& set = menu.AddPage("SETTINGS");
        for (int c = 0; c < static_cast<int>(Category::Count); ++c) {
            int total = 0, usable = 0;
            for (auto& f : features_)
                if (static_cast<int>(f.cat) == c) { ++total; usable += Usable(f) ? 1 : 0; }
            char count[32];
            std::snprintf(count, sizeof(count), "%d/%d", usable, total);
            menu.Root().Submenu(kTitles[c], *pages[c]).Tag(count, kTagCount).Hint(kHints[c]);
        }
        menu.Root().Submenu("Settings", set).Hint("Menu size, re-apply interval, status line");
        for (int c = 0; c < static_cast<int>(Category::Count); ++c)
        for (const auto& entry : Ordered(static_cast<Category>(c))) {
            Page& p = *pages[c];
            if (entry.first) p.Section(entry.first);
            Feature* fp = entry.second;
            Feature& f = *fp;
            switch (f.kind) {
                case Kind::Action: p.Button(f.label, [this, fp] { Activate(*fp); }); break;
                case Kind::Toggle: p.Toggle(f.label, &f.on, [this, fp] { Activate(*fp); }); break;
                case Kind::Int: p.Int(f.label, &f.i, f.imin, f.imax, f.istep, [this, fp] { Activate(*fp); }); break;
                case Kind::Float: p.Float(f.label, &f.f, f.fmin, f.fmax, f.fstep, 2, [this, fp] { Activate(*fp); }); break;
                case Kind::Choice: p.Choice(f.label, &f.i, f.options, [this, fp] { Activate(*fp); }); break;
            }
            std::string tag = Tag(f);
            if (!tag.empty()) p.Tag(tag, TagColor(f));
            if (const CoreHook* h = CoreHookFor(f))  // while on: what the hook did, "acted/seen"
                p.TagFn([h, tag] { return h->badge.empty() ? tag : h->badge; });
            p.Hint(Hint(f)).Dim(!Usable(f));
        }
        set.Float("Menu size", &settings.menuSize, kMenuSizeMin, kMenuSizeMax, 0.1f, 1, [this] { SaveSettings(); })
            .Hint("0.6 to 1.6 times the normal size. Kept for the next sessions.")
            .Int("Re-apply interval (ms)", &settings.reapplyMs, 100, 5000, 50)
            .Hint("How often held toggles are applied again")
            .Toggle("Status line", &settings.showStatus)
            .Hint("Position, heading and speed at the top left")
            .Button("Log feature availability", [this] { LogAvailability(); })
            .Hint("Writes every feature's state to shvi.log");
    }

    void LogAvailability() {
        int n = 0, ok = 0, exp = 0;
        for (auto& f : features_) {
            ++n;
            ok += f.available ? 1 : 0;
            exp += (f.available && f.experimental) ? 1 : 0;
            char line[512];
            std::snprintf(line, sizeof(line), "trainer: %-28s %s%s%s%s", f.id.c_str(), f.available ? "ok" : "n/a",
                          f.experimental ? " experimental" : "", f.available ? " weakest=" : " missing=",
                          f.available ? ConfName(f.weakest) : f.missing.c_str());
            Log(line);
        }
        char sum[128];
        std::snprintf(sum, sizeof(sum), "trainer: %d features, %d available, %d of them experimental", n, ok, exp);
        Log(sum);
    }

    static void Log(const std::string& s) {
        if (shvi::api() && shvi::api()->log) shvi::api()->log(s.c_str());
    }

private:
    // ---------------------------------------------------------------- registration
    Feature& Make(Category cat, Kind kind, const char* id, const char* label, std::vector<const char*> needs) {
        Feature f;
        f.cat = cat;
        f.kind = kind;
        f.id = id;
        f.label = label;
        f.needs = std::move(needs);
        features_.push_back(std::move(f));
        return features_.back();
    }
    Feature& Action(Category c, const char* id, const char* label, std::vector<const char*> needs,
                    std::function<void(Ctx&, Feature&)> run) {
        Feature& f = Make(c, Kind::Action, id, label, std::move(needs));
        f.run = std::move(run);
        return f;
    }
    Feature& Toggle(Category c, const char* id, const char* label, std::vector<const char*> needs, Hold hold,
                    std::function<void(Ctx&, Feature&)> run) {
        Feature& f = Make(c, Kind::Toggle, id, label, std::move(needs));
        f.hold = hold;
        f.run = std::move(run);
        return f;
    }
    Feature& Int(Category c, const char* id, const char* label, std::vector<const char*> needs, int v, int mn, int mx,
                 int step, std::function<void(Ctx&, Feature&)> run) {
        Feature& f = Make(c, Kind::Int, id, label, std::move(needs));
        f.i = v; f.imin = mn; f.imax = mx; f.istep = step;
        f.run = std::move(run);
        return f;
    }
    Feature& Float(Category c, const char* id, const char* label, std::vector<const char*> needs, float v, float mn,
                   float mx, float step, std::function<void(Ctx&, Feature&)> run) {
        Feature& f = Make(c, Kind::Float, id, label, std::move(needs));
        f.f = v; f.fmin = mn; f.fmax = mx; f.fstep = step;
        f.run = std::move(run);
        return f;
    }
    template <std::size_t N>
    Feature& Choice(Category c, const char* id, const char* label, std::vector<const char*> needs, const HashName (&tbl)[N],
                    std::function<void(Ctx&, Feature&)> run) {
        Feature& f = Make(c, Kind::Choice, id, label, std::move(needs));
        for (const auto& h : tbl)
            if (h.hash) f.options.emplace_back(h.name);
        if (f.options.empty()) f.options.emplace_back("(none)");
        f.run = std::move(run);
        return f;
    }
    // The same, with readable names where the table only has hex.
    template <std::size_t N, std::size_t M>
    Feature& Choice(Category c, const char* id, const char* label, std::vector<const char*> needs, const HashName (&tbl)[N],
                    const HashLabel (&labels)[M], std::function<void(Ctx&, Feature&)> run) {
        Feature& f = Choice(c, id, label, std::move(needs), tbl, std::move(run));
        f.options.clear();
        for (const auto& h : tbl)
            if (h.hash) f.options.emplace_back(LabelOf(labels, h));
        if (f.options.empty()) f.options.emplace_back("(none)");
        return f;
    }
    Feature& ChoiceList(Category c, const char* id, const char* label, std::vector<const char*> needs,
                        std::vector<std::string> options, std::function<void(Ctx&, Feature&)> run) {
        Feature& f = Make(c, Kind::Choice, id, label, std::move(needs));
        f.options = std::move(options);
        f.run = std::move(run);
        return f;
    }
    template <std::size_t N>
    static std::uint32_t HashAt(const HashName (&tbl)[N], int index) {
        int k = 0;
        for (const auto& h : tbl)
            if (h.hash && k++ == index) return h.hash;
        return 0;
    }

    // Entities of one kind around the player, nearest first.
    static std::vector<Ref> Nearby(const Ctx& c, std::uint32_t kind, float radius, bool skipOwn) {
        std::vector<Ref> buf(512);
        int n = shvi::world_get_all(kind, buf.data(), static_cast<int>(buf.size()));
        if (n < 0) n = 0;
        buf.resize(static_cast<std::size_t>(std::min<int>(n, static_cast<int>(buf.size()))));
        Vec3 me = A::GET_ENTITY_COORDS(c.ped, true);
        std::vector<std::pair<float, Ref>> out;
        for (const Ref& r : buf) {
            if (!Valid(r) || (skipOwn && (Same(r, c.ped) || Same(r, c.veh)))) continue;
            float d = Dist2(A::GET_ENTITY_COORDS(r, false), me);
            if (d <= radius * radius) out.emplace_back(d, r);
        }
        std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        std::vector<Ref> refs;
        for (auto& p : out) refs.push_back(p.second);
        return refs;
    }

    // Every teleport of the player (or the vehicle they drive) ends here. A destination that is not a place on
    // the map (NaN, infinite, or beyond the menu's own X/Y/Z limits) is refused: the game crashed at 16:51 on
    // 30/11 in several of its world threads at once (read at 0x156) right after a teleport. Each move is logged.
    static bool OnMap(const Vec3& p) {
        return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) && std::fabs(p.x) <= 20000.0f &&
               std::fabs(p.y) <= 20000.0f && p.z >= -500.0f && p.z <= 5000.0f;
    }
    static bool MoveTo(const Ctx& c, const Vec3& p) {
        char b[160];
        if (!OnMap(p)) {
            std::snprintf(b, sizeof(b), "trainer: teleport refused, not a place on the map (%g, %g, %g)", p.x, p.y, p.z);
            Log(b);
            return false;
        }
        // SET_ENTITY_COORDS(entity, pos, 4 flags, float): layout verified; the script-typical call passes
        // the flags false and -1.0f.
        A::SET_ENTITY_COORDS(c.Target(), p, false, false, false, false, -1.0f);
        std::snprintf(b, sizeof(b), "trainer: teleport to (%.1f, %.1f, %.1f)%s", p.x, p.y, p.z, c.inVehicle ? " with the vehicle" : "");
        Log(b);
        return true;
    }

    static constexpr int kVitals = 6;  // the engine accepts index 0..5
    static void RestoreVitals(const Ref& ped) {
        for (int i = 0; i < kVitals; ++i) {
            float mx = A::VI_GET_PED_VITAL_MAX(ped, i);
            if (mx > 0.0f) A::VI_SET_PED_VITAL(ped, mx, i);
        }
    }
    // The 48-byte item block as scripts fill it: item hash +0x10, count +0x18, -1 +0x1C,
    // reason 0xE4DF46D5 +0x24, flag +0x28. Then the cancellation token (none) and the Task type.
    static void GiveItem(const Ref& ped, std::uint32_t item, int count) {
        std::uint64_t b[6] = {};
        b[2] = item;
        b[3] = static_cast<std::uint32_t>(count) | (0xFFFFFFFFull << 32);
        b[4] = 0xE4DF46D5ull << 32;
        b[5] = 1;
        std::uint64_t task = A::VI_GIVE_ITEM_TO_PED_ASYNC(ped, b[0], b[1], b[2], b[3], b[4], b[5], 0, kTaskTypeToken);
        LogTask("item give", item, task);
    }
    // What an async native handed back: a task object, or 0 when the call did nothing (unbound, faulted, refused).
    static void LogTask(const char* what, std::uint32_t key, std::uint64_t task) {
        char m[128];
        std::snprintf(m, sizeof(m), "trainer: %s 0x%08X -> task 0x%llX", what, key, static_cast<unsigned long long>(task));
        Log(m);
    }
    Vec3 Ahead(const Ctx& c) {
        return Add(A::GET_ENTITY_COORDS(c.ped, true), Mul(A::GET_ENTITY_FORWARD_VECTOR(c.ped), Find("spawn.distance")->f));
    }
    ModelKey SelectedModel() {
        Feature* m = Find("spawn.model");
        if (models_.empty() || m->i < 0 || m->i >= static_cast<int>(models_.size())) return 0;
        return models_[static_cast<std::size_t>(m->i)];
    }
    // Queues the model for the game's vehicle cheat; the vehicle shows up beside the player shortly after
    // (no handle, not seated; the previous cheat vehicle goes away).
    struct Car {
        ModelKey key = 0;
        std::string name, make;
        int type = -1;
    };
    // The game's vehicle types (VI_VEHICLE_CATALOG_TYPE), grouped as the menu shows them.
    struct VehicleKind {
        const char* name;
        std::vector<int> types;
    };
    static const std::vector<VehicleKind>& Kinds() {
        static const std::vector<VehicleKind> k = {{"Cars", {0}},       {"Motorbikes", {7}}, {"Bicycles", {8}},     {"Quad bikes", {2}},
                                            {"Helicopters", {5}}, {"Planes", {1}},     {"Boats", {9, 10, 11}}, {"Trains", {12, 13}}};
        return k;
    }
    static const char* KindName(int type) {
        for (const VehicleKind& k : Kinds())
            if (std::find(k.types.begin(), k.types.end(), type) != k.types.end()) return k.name;
        return "Other";
    }
    // The game's vehicle catalog through ScriptHook (VI_VEHICLE_CATALOG): asked once, read on the game's
    // cheat-input job, kept for the session. carsVersion_ changes when it arrives so the menu is rebuilt.
    void PollCatalog() {
        if (!cars_.empty() || catalogGone_) return;
        static const std::uint64_t kCount = shvi::sdk::EngineHash("VI_VEHICLE_CATALOG");
        if (!shvi::native_exists(kCount)) return;
        const int n = static_cast<int>(static_cast<std::int64_t>(shvi::invoke<std::uint64_t>(kCount)));
        if (n == -2) {
            catalogGone_ = true;
            Log("trainer: this game build has no vehicle catalog; Spawn > Model still works");
            return;
        }
        if (n <= 0) return;  // being read; asked again at the next refresh
        static const std::uint64_t kKey = shvi::sdk::EngineHash("VI_VEHICLE_CATALOG_KEY"),
                                   kName = shvi::sdk::EngineHash("VI_VEHICLE_CATALOG_NAME"),
                                   kMake = shvi::sdk::EngineHash("VI_VEHICLE_CATALOG_MAKE"),
                                   kType = shvi::sdk::EngineHash("VI_VEHICLE_CATALOG_TYPE");
        const bool haveType = shvi::native_exists(kType);
        auto str = [](std::uint64_t p) { return p ? std::string(reinterpret_cast<const char*>(p)) : std::string(); };
        for (int i = 0; i < n; ++i) {
            Car c;
            c.key = shvi::invoke<std::uint64_t>(kKey, i);
            c.name = str(shvi::invoke<std::uint64_t>(kName, i));
            c.make = str(shvi::invoke<std::uint64_t>(kMake, i));
            if (haveType) c.type = static_cast<int>(static_cast<std::int32_t>(shvi::invoke<std::uint64_t>(kType, i)));
            if (c.key) cars_.push_back(std::move(c));
        }
        ++carsVersion_;
        char b[96];
        std::snprintf(b, sizeof(b), "trainer: %zu vehicles in the catalog", cars_.size());
        Log(b);
    }
    // Vehicles: "All vehicles" then one page per kind that has any, each searchable and split by make.
    void BuildVehiclePages(shvi::ui::Menu& menu, shvi::ui::Page& page) {
        favPage_ = nullptr;  // the previous menu's page is gone
        if (cars_.empty()) {
            page.Button(catalogGone_ ? "No vehicle catalog in this game build" : "Reading the game's vehicle list...", nullptr)
                .Dim()
                .Hint(catalogGone_ ? "Spawn > Model still spawns the listed models." : "It appears once the game has loaded.");
            return;
        }
        auto count = [](std::size_t n) { return std::to_string(n); };
        {
            shvi::ui::Page& fav = menu.AddPage("Favorites");
            fav.Searchable();
            favPage_ = &fav;
            FillFavorites(fav);
            page.Submenu("Favorites", fav)
                .TagFn([this] { return std::to_string(favs_.size()); })
                .Hint("Your favourite vehicles. Right on any vehicle adds or removes it.");
        }
        {
            shvi::ui::Page& all = menu.AddPage("All vehicles");
            all.Searchable();
            FillVehicles(all, [](const Car&) { return true; }, true);
            page.Submenu("All vehicles", all).Tag(count(cars_.size()), kTagCount).Hint("Every vehicle, by make. Type to search.");
        }
        std::vector<std::string> kinds;
        for (const VehicleKind& k : Kinds()) kinds.push_back(k.name);
        kinds.push_back("Other");
        for (const std::string& kind : kinds) {
            std::size_t n = 0;
            for (const Car& c : cars_) n += kind == KindName(c.type) ? 1 : 0;
            if (!n) continue;
            shvi::ui::Page& p = menu.AddPage(kind);
            p.Searchable();
            FillVehicles(p, [kind](const Car& c) { return kind == KindName(c.type); }, false);
            page.Submenu(kind, p).Tag(count(n), kTagCount).Hint(kind == "Other" ? "Trailers and vehicles of a type the trainer does not know."
                                                                              : "By make. Type to search.");
        }
        page.Section("Spawning");
        page.Toggle("Get in after spawning", &settings.getIn)
            .Hint("Puts you in the driver's seat once the vehicle appears. From another vehicle, it is left next to you.");
        page.Toggle("Keep the previous vehicle", &settings.keepPrevious)
            .Hint("A new vehicle no longer removes the last one. The one you sit in is always kept. Too many can stop new ones appearing.");
    }
    template <class Keep>
    void FillVehicles(shvi::ui::Page& page, Keep keep, bool showKind) {
        std::string section = "\x01";
        for (const Car& c : cars_) {
            if (!keep(c)) continue;
            const std::string heading = c.name.empty() ? "Unnamed models" : c.make.empty() ? "Other" : c.make;
            if (heading != section) {
                page.Section(heading);
                section = heading;
            }
            char hex[24];
            std::snprintf(hex, sizeof(hex), "0x%016llX", static_cast<unsigned long long>(c.key));
            const ModelKey key = c.key;
            std::string detail = c.make;
            if (showKind) detail = c.make.empty() ? KindName(c.type) : c.make + "  -  " + KindName(c.type);
            page.Button(c.name.empty() ? hex : c.name, [this, key] { CheatVehicle(key); })
                .Detail(detail)
                .OnSide([this, key](int) { ToggleFavorite(key); })
                .TagFn([this, key] { return IsFavorite(key) ? std::string(kHeart) : std::string(); }, true)
                .Hint("Enter: spawns it.  Right: favourite.  Type to search, Backspace erases.");
        }
    }
    const Car* FindCar(ModelKey key) const {
        for (const Car& c : cars_)
            if (c.key == key) return &c;
        return nullptr;
    }
    static std::string Hex(ModelKey key) {
        char hex[24];
        std::snprintf(hex, sizeof(hex), "0x%016llX", static_cast<unsigned long long>(key));
        return hex;
    }

    // Favourite vehicles: Right on a vehicle row adds or removes it; kept in shvi\trainer_favorites.txt.
    // A pink heart marks a favourite (U+2665: Segoe UI and Arial Narrow, the menu's faces, have it).
    static constexpr const char* kHeart = "\xE2\x99\xA5";
    struct Fav {
        ModelKey key = 0;
        std::string name;
    };
    void FillFavorites(shvi::ui::Page& page) {
        if (favs_.empty()) {
            page.Button("No favourites yet", nullptr).Dim().Hint("On a vehicle, press Right (D-pad right on a controller) to add it here.");
            return;
        }
        for (const Fav& f : favs_) {
            const Car* c = FindCar(f.key);
            std::string name = c ? (c->name.empty() ? Hex(f.key) : c->name) : (f.name.empty() ? Hex(f.key) : f.name);
            std::string detail = c ? (c->make.empty() ? KindName(c->type) : c->make + "  -  " + KindName(c->type)) : std::string();
            const ModelKey key = f.key;
            page.Button(name, [this, key] { CheatVehicle(key); })
                .Detail(detail)
                .OnSide([this, key](int) { ToggleFavorite(key); })
                .TagFn([] { return std::string(kHeart); }, true)
                .Hint("Enter: spawns it.  Right: removes it from the favourites.");
        }
    }
    void RefillFavorites() {
        favDirty_ = false;
        if (!favPage_) return;
        favPage_->Clear();
        FillFavorites(*favPage_);
        favPage_->Refilter();
    }
    void LoadFavorites() {
        favs_.clear();
        std::FILE* f = favFile_.empty() ? nullptr : std::fopen(favFile_.c_str(), "r");
        if (!f) return;
        char line[256];
        while (std::fgets(line, sizeof(line), f)) {
            unsigned long long key = 0;
            int used = 0;
            if (line[0] == '#' || std::sscanf(line, "%llx%n", &key, &used) != 1 || !key) continue;
            std::string name = line + used;
            while (!name.empty() && (name.front() == ' ' || name.front() == '\t')) name.erase(name.begin());
            while (!name.empty() && (name.back() == '\n' || name.back() == '\r' || name.back() == ' ')) name.pop_back();
            if (!IsFavorite(key)) favs_.push_back({key, name});
        }
        std::fclose(f);
    }
    void SaveFavorites() const {
        if (favFile_.empty()) return;
        std::FILE* f = std::fopen(favFile_.c_str(), "w");
        if (!f) return;
        std::fprintf(f, "# FRO Trainer favourite vehicles: 64-bit model key, then the name.\n");
        for (const Fav& v : favs_) std::fprintf(f, "%s  %s\n", Hex(v.key).c_str(), v.name.c_str());
        std::fclose(f);
    }

    // After a spawn with settings.getIn: the first vehicle of that model near the player that was not
    // there before gets the player in the driver's seat (the cheat gives no handle back).
    struct SeatWatch {
        bool active = false;
        ModelKey key = 0;
        std::uint32_t since = 0, lastLook = 0;
        std::vector<Ref> before;
        Ref found{};                // the new vehicle, once it shows up
        std::uint32_t foundAt = 0;
    };
    // The new vehicle is left this long after it shows up before the player is put in it.
    static constexpr std::uint32_t kSeatSettleMs = 600;
    void StartSeat(ModelKey key) {
        seat_ = {};
        seat_.key = key;
        seat_.since = clock_();
        if (!Valid(ctx_.ped) || !exists_("SET_PED_INTO_VEHICLE")) return;
        for (Ref v : Nearby(ctx_, SHVI_ENTITY_VEHICLE, 80.0f, false))
            if (ModelOf(v) == key) seat_.before.push_back(v);
        seat_.active = true;
    }
    void StepSeat(std::uint32_t now) {
        if (!seat_.active || now - seat_.lastLook < 100) return;
        seat_.lastLook = now;
        if (Valid(seat_.found)) {
            if (now - seat_.foundAt < kSeatSettleMs) return;
            seat_.active = false;
            if (exists_("DOES_ENTITY_EXIST") && !A::DOES_ENTITY_EXIST(seat_.found)) {
                Log("trainer: the spawned vehicle is gone; not seated");
                return;
            }
            if (ctx_.inVehicle && Same(ctx_.veh, seat_.found)) return;  // already in it
            // Never from one vehicle into another: 4 of 19 such moves stopped the game (30/11 to 02/12), against
            // 1 of 16 from on foot. The 02/12 14:48 dump shows the player character's own animation tree with an
            // empty part a second after the move. The game's own button gets the player across instead.
            if (ctx_.inVehicle) {
                Log("trainer: you are in a vehicle, so the new one is left next to you (get in with the game's button)");
                return;
            }
            A::SET_PED_INTO_VEHICLE(ctx_.ped, seat_.found, -1);
            Log("trainer: seated in the spawned vehicle");
            return;
        }
        if (now - seat_.since > 5000) {
            seat_.active = false;
            Log("trainer: the spawned vehicle did not show up near the player; not seated");
            return;
        }
        for (Ref v : Nearby(ctx_, SHVI_ENTITY_VEHICLE, 80.0f, false)) {
            if (ModelOf(v) != seat_.key) continue;
            bool old = false;
            for (const Ref& b : seat_.before) old = old || Same(b, v);
            if (old) continue;
            seat_.found = v;
            seat_.foundAt = now;
            return;
        }
    }
    // The game's own player teleport (START_PLAYER_TELEPORT, used by 16 of its scripts; the handler passes the
    // player, position, heading and five flags to 0x141C2D220). Its flags' meaning is not known: all false.
    // Watched for 20 s: how it ended goes to the log, and one still running then is cancelled.
    struct EngineTp {
        bool active = false;
        std::uint32_t since = 0, lastLook = 0;
        Vec3 to{};
    };
    // First-person view. Started only when no script camera is on screen (a mission's or a cutscene's),
    // and stopped, never fought, when the game takes the screen back.
    static constexpr float kFpNearClip = 0.3f;  // the head (within about 0.15 m) is not drawn
    bool StartFirstPerson(Ctx& c) {
        if (fp_.cam >= 0) return true;
        std::string why = cam_.problem ? cam_.problem() : "no camera engine";
        if (why.empty() && cam_.state() != fpcam::kOff) why = "a script camera is already on screen (a mission or a cutscene)";
        if (why.empty() && A::IS_ENTITY_DEAD(c.ped)) why = "the player is dead";
        if (!why.empty()) {
            Log("trainer: first person not started: " + why);
            return false;
        }
        const int cam = cam_.create(fpcam::kDefaultScripted);
        if (cam < 0) {
            Log("trainer: first person not started: the game refused the camera (" + std::to_string(cam) + ")");
            return false;
        }
        fp_ = {};
        fp_.cam = cam;
        fp_.since = c.nowMs;
        A::SET_CAM_NEAR_CLIP(cam, kFpNearClip);
        AimFirstPerson(c);
        A::SET_CAM_ACTIVE(cam, true);
        cam_.render(true);
        Log("trainer: first person on, camera " + std::to_string(cam) + ", director state " + std::to_string(cam_.state()));
        return true;
    }
    // Every frame while on; false once it has stopped.
    bool StepFirstPerson(Ctx& c) {
        if (fp_.cam < 0) return false;
        const char* why = nullptr;
        if (A::IS_ENTITY_DEAD(c.ped)) why = "the player died";
        else if (!A::DOES_CAM_EXIST(fp_.cam)) why = "the camera is gone";
        else if (c.nowMs - fp_.since > 1000 && !A::IS_CAM_RENDERING(fp_.cam)) why = "the game took the screen back (a mission or cutscene camera)";
        if (why) {
            StopFirstPerson(why);
            return false;
        }
        AimFirstPerson(c);
        return true;
    }
    void AimFirstPerson(const Ctx& c) {
        const float height = Find("misc.fpheight")->f, fov = Find("misc.fpfov")->f;
        if (!fp_.attached || !Same(c.ped, fp_.ped) || c.inVehicle != fp_.inVehicle || height != fp_.height) {
            // From the ped's origin (its middle): x right, y forward, z up. Seated, the eyes are a little lower
            // and further forward than standing.
            const Vec3 at = c.inVehicle ? V(0.0f, 0.20f, height - 0.07f) : V(0.0f, 0.15f, height);
            A::ATTACH_CAM_TO_ENTITY(fp_.cam, c.ped, at, true);
            fp_.attached = true;
            fp_.ped = c.ped;  // a switch to the other character moves the camera to them
            fp_.inVehicle = c.inVehicle;
            fp_.height = height;
        }
        if (fov != fp_.fov) {
            A::SET_CAM_FOV(fp_.cam, fov);
            fp_.fov = fov;
        }
        A::SET_CAM_ROT(fp_.cam, A::GET_GAMEPLAY_CAM_ROT(2), 2, false);
    }
    void StopFirstPerson(const char* why) {
        if (fp_.cam < 0) return;
        // Give the screen back only when it is ours: another script's camera may be on screen now.
        if (A::IS_CAM_RENDERING(fp_.cam)) cam_.render(false);
        cam_.destroy(fp_.cam);
        Log(std::string("trainer: first person off: ") + why);
        fp_ = {};
    }

    bool EngineTeleport(Ctx& c, const Vec3& p) {
        if (!OnMap(p) || !exists_("START_PLAYER_TELEPORT") || !exists_("GET_PLAYER_INDEX") || !exists_("GET_ENTITY_HEADING")) return false;
        A::START_PLAYER_TELEPORT(A::GET_PLAYER_INDEX(), p, A::GET_ENTITY_HEADING(c.ped), false, false, false, false, false, false);
        etp_ = {};
        etp_.active = true;
        etp_.since = clock_();
        etp_.to = p;
        char b[128];
        std::snprintf(b, sizeof(b), "trainer: engine teleport to (%.1f, %.1f, %.1f) asked of the game", p.x, p.y, p.z);
        Log(b);
        return true;
    }
    void StepEngineTeleport(std::uint32_t now) {
        if (!etp_.active || now - etp_.lastLook < 250) return;
        etp_.lastLook = now;
        const bool running = exists_("IS_PLAYER_TELEPORT_ACTIVE") && A::IS_PLAYER_TELEPORT_ACTIVE();
        if (running && now - etp_.since < 20000) return;
        etp_.active = false;
        char b[192];
        if (running) {
            if (exists_("STOP_PLAYER_TELEPORT")) A::STOP_PLAYER_TELEPORT();
            Log("trainer: engine teleport still running after 20 s: cancelled");
            return;
        }
        const Vec3 at = exists_("GET_ENTITY_COORDS") ? A::GET_ENTITY_COORDS(ctx_.ped, true) : Vec3{};
        std::snprintf(b, sizeof(b), "trainer: engine teleport over after %u ms, player at (%.1f, %.1f, %.1f), %.0f m from the target",
                      now - etp_.since, at.x, at.y, at.z, std::sqrt(Dist2(at, etp_.to)));
        Log(b);
    }
    EngineTp etp_;
    SeatWatch seat_;
    std::vector<Fav> favs_;
    std::string favFile_;
    std::string settingsFile_;
    shvi::ui::Page* favPage_ = nullptr;  // in the current menu (BuildMenu sets it)
    bool favDirty_ = false;

public:
    void SetFavoritesFile(std::string path) {
        favFile_ = std::move(path);
        LoadFavorites();
    }
    // Settings kept between sessions (shvi\trainer_settings.txt), one "name value" a line: for now the
    // menu size, in percent so that no locale's decimal comma gets in the way.
    static constexpr float kMenuSizeMin = 0.6f, kMenuSizeMax = 1.6f;
    void SetSettingsFile(std::string path) {
        settingsFile_ = std::move(path);
        std::FILE* f = settingsFile_.empty() ? nullptr : std::fopen(settingsFile_.c_str(), "r");
        if (!f) return;
        char line[128];
        while (std::fgets(line, sizeof(line), f)) {
            int pct = 0;
            if (std::sscanf(line, "menu_size_percent %d", &pct) == 1 && pct >= 60 && pct <= 160)
                settings.menuSize = static_cast<float>(pct) / 100.0f;
        }
        std::fclose(f);
    }
    void SaveSettings() const {
        if (settingsFile_.empty()) return;
        std::FILE* f = std::fopen(settingsFile_.c_str(), "w");
        if (!f) return;
        std::fprintf(f, "# FRO Trainer settings\nmenu_size_percent %d\n", static_cast<int>(settings.menuSize * 100.0f + 0.5f));
        std::fclose(f);
    }
    std::size_t FavoriteCount() const { return favs_.size(); }
    bool IsFavorite(ModelKey key) const {
        for (const Fav& f : favs_)
            if (f.key == key) return true;
        return false;
    }
    void ToggleFavorite(ModelKey key) {
        auto it = std::find_if(favs_.begin(), favs_.end(), [key](const Fav& f) { return f.key == key; });
        const bool removed = it != favs_.end();
        if (removed) {
            favs_.erase(it);
        } else {
            const Car* c = FindCar(key);
            favs_.push_back({key, c ? c->name : std::string()});
        }
        SaveFavorites();
        favDirty_ = true;
        char b[96];
        std::snprintf(b, sizeof(b), "trainer: %s 0x%016llX %s the favourites", removed ? "removed" : "added",
                      static_cast<unsigned long long>(key), removed ? "from" : "to");
        Log(b);
    }

private:
    std::vector<Car> cars_;
    int carsVersion_ = 0;
    bool catalogGone_ = false;

public:
    int CarsVersion() const { return carsVersion_; }

private:
    // Spawns at least kSpawnGapMs apart: on 2026-11-30 (moto) and 2026-12-01 (third boat in 9 s) the game
    // crashed in its own code about a second after spawns in quick succession. A press sooner is ignored.
    static constexpr std::uint32_t kSpawnGapMs = 3000;
    std::uint32_t lastSpawn_ = 0;
    bool spawnedOnce_ = false;
    bool SpawnAllowed() {
        const std::uint32_t now = clock_();
        if (spawnedOnce_ && now - lastSpawn_ < kSpawnGapMs) {
            char b[112];
            std::snprintf(b, sizeof(b), "trainer: spawn ignored, %u ms since the last one (at least %u ms apart)",
                          now - lastSpawn_, kSpawnGapMs);
            Log(b);
            return false;
        }
        spawnedOnce_ = true;
        lastSpawn_ = now;
        return true;
    }
    void CheatVehicle(ModelKey model) {
        if (!model) { Log("trainer: no model selected"); return; }
        if (!SpawnAllowed()) return;
        // In a vehicle, the cheat is always asked to keep its last vehicle. Without that it removes it at once,
        // with the player in it, and the game crashed 3 times in 10 such spawns (30/11 to 02/12, each time on the
        // second spawn in a row from a vehicle, just after the player was put in the new one). The vehicle left
        // behind is the game's to clear, like any parked one.
        const bool riding = ctx_.inVehicle && !settings.keepPrevious;
        const std::int32_t flags = settings.keepPrevious || riding ? 1 : 0;
        const std::uint64_t queued = shvi::invoke<std::uint64_t>(shvi::sdk::EngineHash("VI_CHEAT_SPAWN_VEHICLE"), model, flags);
        char m[160];
        std::snprintf(m, sizeof(m), "trainer: vehicle 0x%016llX %s%s", static_cast<unsigned long long>(model),
                      (queued & 0xFFFFFFFF) ? "asked of the game's vehicle cheat" : "not spawned (cheat spawn unavailable)",
                      riding ? " (the vehicle you are in is kept)" : "");
        Log(m);
        if ((queued & 0xFFFFFFFF) && settings.getIn) StartSeat(model);
    }
    // The 12-cell block exactly as the game's own initializer (native.func_00D151) and its caller leave it:
    // model +0x00, -1 +0x1C, position +0x20, heading +0x30, byte +0x3A = 1, byte +0x45 = 1, -1.0f +0x54.
    void SpawnVehicle(const Ctx& c, ModelKey model) {
        if (!model) { Log("trainer: no model selected"); return; }
        Vec3 p = Ahead(c);
        std::uint64_t b[12] = {};
        b[0] = model;
        b[3] = 0xFFFFFFFFull << 32;
        b[4] = PackXY(p);
        b[5] = shvi_f2u(p.z);
        b[6] = shvi_f2u(A::GET_ENTITY_HEADING(c.ped));
        b[7] = 1ull << 16;
        b[8] = 1ull << 40;
        b[10] = static_cast<std::uint64_t>(shvi_f2u(-1.0f)) << 32;
        const char* experiment = std::getenv("SHVI_EXPERIMENTAL_VEHICLE");
        if (!experiment || std::strcmp(experiment, "1") || !shvi::api() ||
            !SHVI_API_HAS(shvi::api(), script_object_pin) || !SHVI_API_HAS(shvi::api(), script_object_unpin) ||
            !shvi::api()->script_object_pin || !shvi::api()->script_object_unpin) {
            Log("trainer: vehicle experiment requires opt-in and task pin support");
            return;
        }
        if (!SpawnAllowed()) return;
        std::uint64_t args[13] = {};
        std::copy(std::begin(b), std::end(b), args);
        retry_.active = false;
        StartSpawnWatch(SHVI_ENTITY_VEHICLE, model, p);
        std::uint64_t task = 0;
        const int rc = callScript_(0x48391B87u, 0xFFFFFF01u, args, 13, &task, 1);
        LogScriptCall("experimental vehicle creation", model, rc, task);
        watch_.task = rc == SHVI_OK ? task : 0;
        if (!watch_.task) { EndWatch(); return; }
        PinWatchedTask();
        if (!watch_.pin) {
            Log("trainer: vehicle task could not be pinned; no further attempt will be made");
            EndWatch();
        }
    }
    // Peds and objects are created through the game's own script wrappers in module "native"
    // (program 0x48391B87), which pass a valid Task<T> type themselves:
    //   func_018247(model, pos (2 cells), heading, 3 flags, 2 cells, int, flag, 2 cells) -> task   (ped)
    //   func_01BE38(model, pos (2 cells), 2 flags, 1 cell, 2 flags, int, cancellation token) -> task (object)
    // The offsets are for build 1794606036. The flags' meaning is not known; they are left false.
    static constexpr std::uint32_t kNativeModule = 0x48391B87u, kCreatePedWrapper = 0x18247u, kCreateObjectWrapper = 0x1BE38u;
    void LogScriptCall(const char* what, ModelKey model, int rc, std::uint64_t task) {
        char m[160];
        std::snprintf(m, sizeof(m), "trainer: %s 0x%llX -> status %d, task 0x%llX", what, static_cast<unsigned long long>(model), rc, static_cast<unsigned long long>(task));
        Log(m);
        if (rc == SHVI_OK && task) DumpTask(task, "at return");
    }
    static void BumpWord(std::uint64_t at) { guarded::Bump16(static_cast<std::uintptr_t>(at)); }
    static bool ReadWordsAt(std::uint64_t at, std::uint64_t* q, int n) {
        return guarded::Copy(q, static_cast<std::uintptr_t>(at), static_cast<std::size_t>(n) * 8);
    }
    void DumpTask(std::uint64_t task, const char* when) {  // the 24-byte object header sits before the reference
        std::uint64_t q[12] = {};
        char d[360];
        if (!ReadWordsAt(task - 0x20, q, 12)) { Log("trainer: task unreadable"); return; }
        std::snprintf(d, sizeof(d), "trainer: task %s -0x20 %llX %llX %llX %llX | +0x00 %llX %llX %llX %llX | +0x20 %llX %llX %llX %llX", when,
                      (unsigned long long)q[0], (unsigned long long)q[1], (unsigned long long)q[2], (unsigned long long)q[3],
                      (unsigned long long)q[4], (unsigned long long)q[5], (unsigned long long)q[6], (unsigned long long)q[7],
                      (unsigned long long)q[8], (unsigned long long)q[9], (unsigned long long)q[10], (unsigned long long)q[11]);
        Log(d);
    }
    // Loadout search (weapon.bestcollection, weapon.findcollection). A collection replaces the ped's weapons (seen in
    // game, run 47: 1 -> 2 -> 4 -> 2 listed weapons) and they arrive some seconds after the call (0.5 s read nothing,
    // run 48). So each collection is applied in turn, five seconds apart, and the listed weapons the ped then has are
    // compared with those it had just before that collection. Unarmed is not counted. A collection qualifies only when
    // it gave at least one listed weapon the ped did not have just before; the one that leaves the most listed weapons
    // wins (the first on a tie) and is applied again at the end. Looking for one weapon stops at the first collection
    // that gives it. These rules are VIctoryTrainer's (GPL-3.0-or-later), written again here.
    struct CollectionScan {
        bool active = false;
        Ref player{};                // whose weapons are replaced: the search stops when the player changes
        std::uint32_t wanted = 0;    // the weapon looked for, 0 = the largest loadout
        int index = -1, best = -1, bestCount = 0;
        std::uint32_t next = 0;      // when the collection applied last can be read
        std::uint64_t before = 0;    // listed weapons (bit i = kWeapons[i]) just before that collection
    };
    static constexpr std::uint32_t kUnarmed = 0x5595784Fu;
    static constexpr std::uint32_t kLoadoutType = 0x066532DDu;  // the type argument scripts pass ("LoadOut"), not a collection
    static_assert(std::size(kWeapons) <= 64, "one bit per listed weapon");
    CollectionScan scan_;
    std::uint64_t ListedWeapons(const Ref& ped) {
        std::uint64_t got = 0;
        for (std::size_t i = 0; i < std::size(kWeapons); ++i)
            if (kWeapons[i].hash != kUnarmed && A::HAS_PED_GOT_WEAPON(ped, kWeapons[i].hash, 0, false)) got |= std::uint64_t{1} << i;
        return got;
    }
    static int Bits(std::uint64_t v) {
        int n = 0;
        for (; v; v &= v - 1) ++n;
        return n;
    }
    static const char* WeaponName(std::uint32_t hash) {
        for (const HashName& w : kWeapons)
            if (w.hash == hash) return LabelOf(kWeaponLabels, w);
        return "that weapon";
    }
    static std::uint64_t WeaponBit(std::uint32_t hash) {
        for (std::size_t i = 0; i < std::size(kWeapons); ++i)
            if (kWeapons[i].hash == hash) return std::uint64_t{1} << i;
        return 0;
    }
    void StartCollectionScan(const Ctx& c, std::uint32_t wanted) {
        if (scan_.active) {
            Notify("A loadout search is already running (Stop loadout search ends it).");
            return;
        }
        if (wanted == kUnarmed || (wanted && A::HAS_PED_GOT_WEAPON(c.ped, wanted, 0, false))) {
            Notify(std::string("You already have ") + WeaponName(wanted) + ": no search needed.");
            return;
        }
        scan_ = CollectionScan{};
        scan_.active = true;
        scan_.player = c.ped;
        scan_.wanted = wanted;
        scan_.next = c.nowMs;
        Notify(wanted ? std::string("Looking for a loadout with ") + WeaponName(wanted) + ": this replaces your weapons."
                      : std::string("Trying every loadout: this replaces your weapons."));
        Log("trainer: loadout search: one loadout every 5 s, about 2.5 minutes in all");
    }
    void StopCollectionScan(const std::string& why) {
        scan_ = CollectionScan{};
        Notify("Loadout search stopped: " + why + ".");
    }
    void StepCollectionScan() {
        if (!scan_.active || ctx_.nowMs < scan_.next) return;
        if (!Same(scan_.player, ctx_.ped) || !exists_("_GIVE_WEAPON_COLLECTION_TO_PED") || !exists_("HAS_PED_GOT_WEAPON")) {
            StopCollectionScan("the player or the game's natives changed");
            return;
        }
        const int total = static_cast<int>(std::size(kWeaponCollections));
        const std::uint64_t now = ListedWeapons(ctx_.ped);
        char b[256];
        if (scan_.index >= 0 && scan_.index < total) {  // what the collection applied last time gave
            const HashName& col = kWeaponCollections[scan_.index];
            const std::uint64_t gained = now & ~scan_.before, lost = scan_.before & ~now;
            std::snprintf(b, sizeof(b), "trainer: loadout %d %s (0x%08X): %d listed weapons, %d gained, %d lost", scan_.index,
                          LabelOf(kCollectionLabels, col), col.hash, Bits(now), Bits(gained), Bits(lost));
            Log(b);
            if (scan_.wanted && (now & WeaponBit(scan_.wanted))) {
                Notify(std::string(WeaponName(scan_.wanted)) + " found in the loadout " + LabelOf(kCollectionLabels, col) + ".");
                scan_ = CollectionScan{};
                return;
            }
            if (gained && Bits(now) > scan_.bestCount) {
                scan_.bestCount = Bits(now);
                scan_.best = scan_.index;
            }
        }
        const int last = scan_.index;
        do ++scan_.index;
        while (scan_.index < total && kWeaponCollections[scan_.index].hash == kLoadoutType);
        if (scan_.index < total) {
            scan_.before = now;
            A::_GIVE_WEAPON_COLLECTION_TO_PED(ctx_.ped, kWeaponCollections[scan_.index].hash, kLoadoutType);
            scan_.next = ctx_.nowMs + 5000;
            return;
        }
        if (scan_.wanted) Log(std::string("trainer: loadout search: no loadout gave ") + WeaponName(scan_.wanted));
        if (scan_.best >= 0) {
            const HashName& col = kWeaponCollections[scan_.best];
            if (scan_.best != last) A::_GIVE_WEAPON_COLLECTION_TO_PED(ctx_.ped, col.hash, kLoadoutType);  // the last one is still on
            std::snprintf(b, sizeof(b), "Largest loadout with a new weapon: %s (%d listed weapons)%s.", LabelOf(kCollectionLabels, col),
                          scan_.bestCount, scan_.best != last ? ", applied again" : "");
            Notify(scan_.wanted ? std::string(WeaponName(scan_.wanted)) + " not found. " + b : std::string(b));
        } else {
            Notify(scan_.wanted ? std::string(WeaponName(scan_.wanted)) + " not found; no loadout gave a new weapon."
                                : std::string("No loadout gave a listed weapon you did not have."));
        }
        scan_ = CollectionScan{};
    }

    // veh.power: the multiplier is held every frame while it is above x1 and the player is in a vehicle.
    static float EnginePower(int choice) {
        static const float kPower[] = {1.0f, 2.0f, 5.0f, 10.0f, 25.0f, 50.0f};
        return choice > 0 && choice < static_cast<int>(std::size(kPower)) ? kPower[choice] : 1.0f;
    }
    void StepEnginePower() {
        Feature* f = Find("veh.power");
        if (!f || f->i <= 0 || !ctx_.inVehicle || !Usable(*f)) return;
        A::SET_VEHICLE_CHEAT_POWER_INCREASE(ctx_.veh, EnginePower(f->i));
    }

    // Explosive bullets and one-shot kills act on the entity the player shoots at: while IS_PED_SHOOTING, the game says
    // what the player free-aims at. ViceHook's way (MIT, seen working in game by its author on 2026-11-30): it acts on
    // the aimed entity, not where the bullet lands. Read once per frame for both toggles.
    Ref ShotTarget(const Ctx& c) {
        if (shotFrame_ == frame_) return shot_;
        shotFrame_ = frame_;
        shot_ = Ref{};
        if (!A::IS_PED_SHOOTING(c.ped)) return shot_;
        alignas(16) Ref target{};  // the native writes the entity's 16-byte reference here
        if (A::GET_ENTITY_PLAYER_IS_FREE_AIMING_AT(A::GET_PLAYER_INDEX(), shvi_p2u(&target)) && Valid(target) && !Same(target, c.ped) &&
            !Same(target, c.veh))
            shot_ = target;
        return shot_;
    }
    // Logs the first hits after a toggle is switched on, and the total when it goes off.
    void LogShot(const char* what, int& hits, const Ref& t) {
        if (++hits > 3) return;
        char b[128];
        std::snprintf(b, sizeof(b), "trainer: %s: target %llX:%llX", what, static_cast<unsigned long long>(t.lo),
                      static_cast<unsigned long long>(t.hi));
        Log(b);
    }
    void LogShotToggle(const char* what, const Feature& f, int& hits) {
        char b[128];
        if (f.on) std::snprintf(b, sizeof(b), "trainer: %s on: acts on what you aim at while you shoot", what);
        else std::snprintf(b, sizeof(b), "trainer: %s off after %d hit(s)", what, hits);
        Log(b);
        hits = 0;
    }

    // ------------------------------------------------ the vehicle's items and paint (vi_vehicle_items.h in the core)
    static const char* VehicleItemsError(std::int64_t rc) {
        switch (rc) {
            case -1: return "not available in this game build";
            case -2: return "this is not a vehicle the game knows";
            case -3: return "the game keeps no items or paint for this vehicle";
            case -4: return "the car's data could not be read";
            case -5: return "the game faulted (caught); nothing more was done";
            case -6: return "the game kept the tracker";
            case -7: return "asked outside the game's script thread";
            case -9: return "an item that is not a known tracker fills the tracker slot; nothing was removed";
            default: return "unexpected answer";
        }
    }
    static std::int32_t VehicleCount(const char* name, const Ref& v) {
        return shvi::invoke<std::int32_t>(shvi::sdk::EngineHash(name), v.lo, v.hi);
    }
    // VI_PED_HAS_HEALTH_COMPONENT / VI_PED_HAS_MONEY_COMPONENT: 1 when the game's own lookup finds the component the
    // native uses. Without it the native faults while the game holds a lock, and the game froze (core vi_ped_guard.h).
    static bool PedTakes(const char* check, const Ref& p) {
        return shvi::invoke<std::int32_t>(shvi::sdk::EngineHash(check), p.lo, p.hi) == 1;
    }
    // Two presses: the first reads how many trackers the car has and asks again; a second press within 5 s, in the
    // same car, removes them. The count is read again afterwards.
    void RemoveTracker(const Ctx& c) {
        const Ref asked = trackerConfirm_;
        trackerConfirm_ = Ref{};
        if (!c.inVehicle) {
            Notify("Get in the car first.");
            return;
        }
        const std::int32_t before = VehicleCount("VI_VEHICLE_TRACKER_COUNT", c.veh);
        if (before < 0) {
            Notify(std::string("Tracker: ") + VehicleItemsError(before) + ".");
            return;
        }
        if (before == 0) {
            Notify("No tracker on this car.");
            return;
        }
        if (!Same(asked, c.veh) || c.nowMs - trackerConfirmAt_ > 5000) {
            trackerConfirm_ = c.veh;
            trackerConfirmAt_ = c.nowMs;
            Notify(std::to_string(before) + " tracker(s) on this car. Select Remove tracker again within 5 s to remove it (changes your save).");
            return;
        }
        const std::int32_t removed = VehicleCount("VI_VEHICLE_REMOVE_TRACKERS", c.veh);
        const std::int32_t after = VehicleCount("VI_VEHICLE_TRACKER_COUNT", c.veh);
        char b[160];
        std::snprintf(b, sizeof(b), "trainer: tracker: %d before, removal returned %d, %d after (read back)", before, removed, after);
        Log(b);
        if (removed < 0) Notify(std::string("Tracker not removed: ") + VehicleItemsError(removed) + ".");
        else if (after == 0) Notify("Tracker removed (read back: none left). Back up your save before you save the game.");
        else Notify(std::to_string(removed) + " tracker(s) removed, but " + (after < 0 ? std::string("the count cannot be read again")
                                                                                    : std::to_string(after) + " still read back") + ".");
    }

    struct PaintPreset {
        const char* name;
        std::uint32_t rgb;
    };
    static const std::vector<PaintPreset>& PaintPresets() {
        static const std::vector<PaintPreset> kPresets = {
            {"Black", 0x0A0A0A}, {"Graphite", 0x2B2B2E}, {"Silver", 0xA8ABB0}, {"White", 0xF2F2F2}, {"Red", 0xB01010},
            {"Orange", 0xE0600A}, {"Yellow", 0xF0C010}, {"Green", 0x1E7A2E}, {"Blue", 0x1640B0}, {"Navy", 0x101E46},
            {"Purple", 0x5A1E8C}, {"Pink", 0xE0559A},
        };
        return kPresets;
    }
    static std::vector<std::string> PaintOptions() {
        std::vector<std::string> o{"Unchanged"};
        for (const PaintPreset& p : PaintPresets()) o.emplace_back(p.name);
        return o;
    }
    // Writes the colours picked above (the core marks the paint changed), each read before and after.
    void ApplyPaint(const Ctx& c) {
        if (!c.inVehicle) {
            Notify("Get in the car first.");
            return;
        }
        const char* const which[] = {"primary", "secondary"};
        const int picked[] = {Find("veh.paintprimary")->i, Find("veh.paintsecondary")->i};
        int done = 0, failed = 0;
        std::int64_t error = 0;
        for (int k = 0; k < 2; ++k) {
            if (picked[k] <= 0 || picked[k] > static_cast<int>(PaintPresets().size())) continue;
            const PaintPreset& p = PaintPresets()[static_cast<std::size_t>(picked[k] - 1)];
            const auto get = shvi::sdk::EngineHash("VI_VEHICLE_GET_PAINT");
            const std::int64_t old = shvi::invoke<std::int64_t>(get, c.veh.lo, c.veh.hi, k);
            const std::int32_t rc = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_VEHICLE_SET_PAINT"), c.veh.lo, c.veh.hi, k, p.rgb);
            const std::int64_t now = shvi::invoke<std::int64_t>(get, c.veh.lo, c.veh.hi, k);
            char b[192];
            std::snprintf(b, sizeof(b), "trainer: paint %s %s 0x%06X: before %s0x%06llX, set returned %d, read back %s0x%06llX", which[k], p.name,
                          p.rgb, old < 0 ? "-" : "", static_cast<unsigned long long>(old < 0 ? -old : old), rc, now < 0 ? "-" : "",
                          static_cast<unsigned long long>(now < 0 ? -now : now));
            Log(b);
            if (rc == 1 && now == static_cast<std::int64_t>(p.rgb)) ++done;
            else {
                ++failed;
                error = rc < 0 ? rc : now < 0 ? now : 0;
            }
        }
        if (!done && !failed) Notify("Pick a primary or a secondary colour first.");
        else if (failed) Notify(std::string("Paint not applied: ") + VehicleItemsError(error) + ".");
        else Notify("Paint written (read back). If the car keeps its old look, it changes once the game loads the car again.");
    }
    // After a creation request: look for a new entity of that model near the requested point, for 90 s.
    struct SpawnWatch {
        bool active = false;
        std::uint32_t kind = 0;
        ModelKey model = 0;
        std::uint32_t until = 0, next = 0;
        Vec3 pos{};
        int before = 0;
        std::uint64_t task = 0;  // the Task the wrapper returned; scripts read its result at +0x28 (native.func_00F428)
        std::uint64_t pin = 0;   // ABI 1.7 pin that keeps the task alive while it is watched
        std::vector<Ref> known;  // every entity of that kind that existed before the request
        int newLogged = 0;
        int dumps = 0, changes = 0;
        std::uint64_t last[12] = {};
    };
    static bool ReadTaskWords(std::uint64_t task, std::uint64_t* q) {
        return guarded::Copy(q, static_cast<std::uintptr_t>(task), 64);
    }
    // The task is a script object we do not own; it may be gone. Read it under SEH.
    static bool ReadTaskResult(std::uint64_t task, Ref* out) {
        return guarded::Copy(out, static_cast<std::uintptr_t>(task) + 0x28, sizeof(Ref));
    }
    SpawnWatch watch_;
    Ref lastSpawned_{};
    Ref lastCharacter_{};
    int CountModelNear(std::uint32_t kind, ModelKey model, const Vec3& pos, float radius) {
        if (!exists_("GET_ENTITY_MODEL") || !exists_("GET_ENTITY_COORDS")) return -1;
        std::vector<Ref> buf(512);
        int n = shvi::world_get_all(kind, buf.data(), static_cast<int>(buf.size()));
        int hits = 0;
        for (int i = 0; i < n && i < static_cast<int>(buf.size()); ++i) {
            const Ref& r = buf[static_cast<std::size_t>(i)];
            if (!Valid(r) || ModelOf(r) != model) continue;
            if (Dist2(A::GET_ENTITY_COORDS(r, false), pos) <= radius * radius) ++hits;
        }
        return hits;
    }
    void StartSpawnWatch(std::uint32_t kind, ModelKey model, const Vec3& pos) {
        if (watch_.active) EndWatch();
        watch_ = SpawnWatch{true, kind, model, ctx_.nowMs + 90000, ctx_.nowMs + 1000, pos, CountModelNear(kind, model, pos, 30.0f)};
        watch_.known.resize(1024);
        int n = shvi::world_get_all(kind, watch_.known.data(), 1024);
        watch_.known.resize(static_cast<std::size_t>(n < 0 ? 0 : (n > 1024 ? 1024 : n)));
    }
    // Any entity of the watched kind that did not exist before the request, wherever it is.
    void LogNewEntities() {
        if (!watch_.active || watch_.newLogged >= 12) return;
        std::vector<Ref> all(1024);
        int n = shvi::world_get_all(watch_.kind, all.data(), static_cast<int>(all.size()));
        for (int i = 0; i < n && i < static_cast<int>(all.size()); ++i) {
            const Ref& r = all[static_cast<std::size_t>(i)];
            if (!Valid(r)) continue;
            bool old = false;
            for (const Ref& k : watch_.known)
                if (k.lo == r.lo && k.hi == r.hi) { old = true; break; }
            if (old) continue;
            watch_.known.push_back(r);
            ModelKey mdl = ModelOf(r);
            if (mdl != watch_.model) continue;  // ambient entities come and go; only our model matters
            Vec3 at = A::GET_ENTITY_COORDS(r, true);
            char b[220];
            std::snprintf(b, sizeof(b), "trainer: NEW entity with the requested model 0x%llX: %llX:%llX at %.1f %.1f %.1f (%.1f m from the request point)", static_cast<unsigned long long>(mdl),
                          (unsigned long long)r.lo, (unsigned long long)r.hi, at.x, at.y, at.z, std::sqrt(Dist2(at, watch_.pos)));
            Log(b);
            lastSpawned_ = r;
            ++watch_.newLogged;
        }
    }
    void CheckSpawnWatch() {
        LogNewEntities();
        if (watch_.active && watch_.task && watch_.changes < 14) {  // every tick: log the task whenever it changes
            std::uint64_t q[12] = {};
            if (ReadWordsAt(watch_.task - 0x20, q, 12) && std::memcmp(q, watch_.last, sizeof(q)) != 0) {
                std::memcpy(watch_.last, q, sizeof(q));
                ++watch_.changes;
                DumpTask(watch_.task, "changed");
                Ref made{q[9], q[10]};  // +0x28
                if (Valid(made)) {
                    char d[200];
                    Vec3 at = A::GET_ENTITY_COORDS(made, false);
                    std::snprintf(d, sizeof(d), "trainer: task result %llX:%llX, model 0x%llX, at %.1f %.1f %.1f", (unsigned long long)made.lo,
                                  (unsigned long long)made.hi, static_cast<unsigned long long>(ModelOf(made)), at.x, at.y, at.z);
                    Log(d);
                    lastSpawned_ = made;
                }
            }
        }
        if (!watch_.active || ctx_.nowMs < watch_.next) return;
        watch_.next = ctx_.nowMs + 1000;
        int now = CountModelNear(watch_.kind, watch_.model, watch_.pos, 30.0f);
        char m[200];
        Ref made{};
        if (watch_.task && ReadTaskResult(watch_.task, &made) && Valid(made)) {
            ModelKey mdl = ModelOf(made);
            Vec3 at = A::GET_ENTITY_COORDS(made, false);
            std::snprintf(m, sizeof(m), "trainer: spawn confirmed by the task: reference %llX:%llX, model 0x%llX, at %.1f %.1f %.1f",
                          static_cast<unsigned long long>(made.lo), static_cast<unsigned long long>(made.hi), static_cast<unsigned long long>(mdl), at.x, at.y, at.z);
            Log(m);
            lastSpawned_ = made;
            EndWatch();
            return;
        }
        if (watch_.task && (watch_.dumps < 3 || watch_.dumps % 10 == 0)) {
            DumpTask(watch_.task, "later");
            std::vector<Ref> all(512);
            char d[96];
            std::snprintf(d, sizeof(d), "trainer: %d entities of that kind in the world", shvi::world_get_all(watch_.kind, all.data(), 512));
            Log(d);
        }
        ++watch_.dumps;
        if (now > watch_.before) {
            std::snprintf(m, sizeof(m), "trainer: spawn confirmed: %d entit%s of model 0x%llX near the spawn point (was %d)", now, now == 1 ? "y" : "ies",
                          static_cast<unsigned long long>(watch_.model), watch_.before);
            Log(m);
            EndWatch();
        } else if (ctx_.nowMs >= watch_.until) {
            std::snprintf(m, sizeof(m), "trainer: spawn not seen after 90 s: %d of model 0x%llX near the spawn point (was %d)", now, static_cast<unsigned long long>(watch_.model), watch_.before);
            Log(m);
            EndWatch();
        }
    }
    void SpawnPed(const Ctx& c, ModelKey model) {
        if (!model) { Log("trainer: no model selected"); return; }
        Vec3 p = Ahead(c);
        StartSpawnWatch(SHVI_ENTITY_PED, model, p);
        std::uint64_t a[13] = {};
        a[0] = model;
        a[1] = PackXY(p);
        a[2] = shvi_f2u(p.z);
        a[3] = shvi_f2u(A::GET_ENTITY_HEADING(c.ped));
        a[6] = 1;   // the third flag and the one after the int are 1 where a shipped script calls the native
        a[10] = 1;  // directly (lib_C3607FD5 func_06F906); the two cells and the int between them stay 0
        std::uint64_t task = 0;
        int rc = callScript_(kNativeModule, kCreatePedWrapper, a, 13, &task, 1);
        LogScriptCall("ped creation", model, rc, task);
        watch_.task = rc == SHVI_OK ? task : 0;
        if (FailedAtOnce(watch_.task)) { ScheduleRetry(true, model); return; }
        retry_.active = false;
        PinWatchedTask();
    }
    // A creation that fails one of the engine's gates (0x14115B2F0: no script instance that may own entities on
    // this thread, model, pool) hands back a task that is already complete (status 5) with no entity. The owner
    // depends on the script thread the tick borrowed, so the same request on a later tick can pass.
    static bool FailedAtOnce(std::uint64_t task) {
        std::uint64_t q[4] = {};
        if (!task || !ReadWordsAt(task, q, 4)) return false;
        Ref made{};
        ReadTaskResult(task, &made);
        return ((q[2] >> 16) & 0xFF) == 5 && !Valid(made);
    }
    struct Retry {
        bool active = false, ped = true;
        ModelKey model = 0;
        int attempts = 0;
        std::uint32_t next = 0;
    };
    Retry retry_;
    void ScheduleRetry(bool ped, ModelKey model) {
        if (!retry_.active || retry_.model != model || retry_.ped != ped) retry_ = Retry{true, ped, model, 0, 0};
        if (++retry_.attempts > 30) {
            Log("trainer: creation still refused after 30 tries (model, position or no owning script on any thread)");
            retry_.active = false;
            EndWatch();
            return;
        }
        retry_.next = ctx_.nowMs + 100;
        watch_.task = 0;
        if (retry_.attempts == 1 || retry_.attempts % 10 == 0) {
            char m[128];
            std::snprintf(m, sizeof(m), "trainer: creation refused at once (try %d); trying again on a later tick", retry_.attempts);
            Log(m);
        }
    }
    // Map reveal: SET_MINIMAP_FOW_REVEAL_COORDINATE over a grid wider than the map, kRevealPerTick points a tick.
    static constexpr float kRevealMinX = -10000, kRevealMaxX = 10000, kRevealMinY = -16000, kRevealMaxY = 10000,
                           kRevealStep = 200;
    static constexpr int kRevealPerTick = 400;
    struct RevealState {
        bool active = false;
        int next = 0;
        std::uint32_t fog = 0;
    } reveal_;
    static int RevealCols() { return static_cast<int>((kRevealMaxX - kRevealMinX) / kRevealStep) + 1; }
    static int RevealRows() { return static_cast<int>((kRevealMaxY - kRevealMinY) / kRevealStep) + 1; }
    void StepReveal() {
        if (!reveal_.active) return;
        const int cols = RevealCols(), total = cols * RevealRows();
        for (int k = 0; k < kRevealPerTick && reveal_.next < total; ++k, ++reveal_.next) {
            float x = kRevealMinX + (reveal_.next % cols) * kRevealStep, y = kRevealMinY + (reveal_.next / cols) * kRevealStep;
            A::SET_MINIMAP_FOW_REVEAL_COORDINATE(V(x, y, 0.0f), reveal_.fog);
        }
        if (reveal_.next >= total) {
            reveal_.active = false;
            char b[96];
            std::snprintf(b, sizeof(b), "trainer: map reveal done, %d points, fog id 0x%08X", total, reveal_.fog);
            Log(b);
        }
    }
    void StepRetry() {
        if (!retry_.active || ctx_.nowMs < retry_.next || !Valid(ctx_.ped)) return;
        if (retry_.ped) SpawnPed(ctx_, retry_.model);
        else SpawnObject(ctx_, retry_.model);
    }
    // The async native registers its task under a weak handle, so the runtime reclaims it within frames and the
    // request dies with it (runs 18-22, 58). A strong, script-owned pin (ABI 1.7) keeps it until the watch ends.
    void PinWatchedTask() {
        if (!watch_.task) return;
        std::uint64_t pin = 0;
        int rc = pinScript_(watch_.task, &pin);
        watch_.pin = rc == SHVI_OK ? pin : 0;
        char m[128];
        std::snprintf(m, sizeof(m), "trainer: task 0x%llX pinned: status %d, pin %llu", static_cast<unsigned long long>(watch_.task), rc,
                      static_cast<unsigned long long>(pin));
        Log(m);
    }
    void EndWatch() {
        watch_.active = false;
        if (watch_.pin) {
            int rc = unpinScript_(watch_.pin);
            char m[96];
            std::snprintf(m, sizeof(m), "trainer: task unpinned: status %d", rc);
            Log(m);
            watch_.pin = 0;
        }
    }
    void SpawnObject(const Ctx& c, ModelKey model) {
        if (!model) { Log("trainer: no model selected"); return; }
        Vec3 p = Ahead(c);
        StartSpawnWatch(SHVI_ENTITY_OBJECT, model, p);
        std::uint64_t a[10] = {};
        a[0] = model;
        a[1] = PackXY(p);
        a[2] = shvi_f2u(p.z);
        std::uint64_t task = 0;
        int rc = callScript_(kNativeModule, kCreateObjectWrapper, a, 10, &task, 1);
        LogScriptCall("object creation", model, rc, task);
        watch_.task = rc == SHVI_OK ? task : 0;
        if (FailedAtOnce(watch_.task)) { ScheduleRetry(false, model); return; }
        retry_.active = false;
        PinWatchedTask();
    }

    void FinishRegistration(const char* message) {
        registrationVehicle_ = {};
        Notify(message);
    }

    std::uint32_t GarageItemSerial(std::uint64_t inventory, const std::uint64_t* guid) {
        if (!guid[0] && !guid[1]) return 0;
        std::uint64_t item = 0, valid = 0, detail = 0;
        const std::uint64_t lookup[]{inventory, guid[0], guid[1], reinterpret_cast<std::uint64_t>(&item)};
        if (callScript_(0x08D17348u, 0x6F19F, lookup, 4, &valid, 1) != SHVI_OK ||
            !static_cast<std::uint32_t>(valid) || !item) return 0;
        if (callScript_(0x08D17348u, 0x2756B9, &item, 1, &detail, 1) != SHVI_OK || !detail) return 0;
        return shvi::invoke<std::uint32_t>(shvi::sdk::EngineHash("VI_GET_JASON_VEHICLE_ITEM_SERIAL"), detail);
    }

    bool EquippedVehicleSerial(std::uint64_t manager, std::uint64_t (&guid)[2], std::uint32_t& serial) {
        constexpr std::uint32_t playerJason = 0x072B3FF4u;
        alignas(16) std::uint64_t inventory = 0, ready = 0;
        const std::uint64_t lookup[]{manager, playerJason, reinterpret_cast<std::uint64_t>(&inventory), 0};
        if (callScript_(0x0E8E47D1u, 0x4C5B7, lookup, 4, &ready, 1) != SHVI_OK ||
            !static_cast<std::uint32_t>(ready) || !inventory) return false;
        if (callScript_(0x08D17348u, 0x6E0BD, &inventory, 1, guid, 2) != SHVI_OK) return false;
        serial = GarageItemSerial(inventory, guid);
        if (serial) return true;
        // After loading a save the cached GUID can still reference a demoted car.
        // Walk the same owned-item list the game uses when updating vehicle equipment.
        std::uint64_t list = 0, count = 0;
        const std::uint64_t owned[]{inventory, reinterpret_cast<std::uint64_t>(&list)};
        if (callScript_(0x08D17348u, 0x612CD5, owned, 2, &ready, 1) != SHVI_OK || !list ||
            callScript_(0xB6CB0CEBu, 0x81050, &list, 1, &count, 1) != SHVI_OK) return false;
        for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(count); ++i) {
            std::uint64_t row[8]{};
            const std::uint64_t index[]{list, i};
            if (callScript_(0xB6CB0CEBu, 0x810A2, index, 2, row, 8) != SHVI_OK) return false;
            serial = GarageItemSerial(inventory, row);
            if (serial) {
                guid[0] = row[0];
                guid[1] = row[1];
                return true;
            }
        }
        return !(guid[0] || guid[1]);  // An unreadable cached car is not an empty garage.
    }

    void StepRegistration() {
        constexpr std::uint32_t playerJason = 0x072B3FF4u;
        if (!registrationSent_ && (!Same(ctx_.veh, registrationVehicle_) ||
            A::VI_GET_PLAYER_CHARACTER_HASH(A::GET_PLAYER_INDEX()) != playerJason)) {
            FinishRegistration("Stay in the selected vehicle as Jason.");
            return;
        }
        if (ctx_.nowMs - registrationStart_ >= 10000) {
            FinishRegistration(registrationSent_ ? "Game did not confirm the personal vehicle swap."
                                                 : "Story vehicle service is unavailable.");
            return;
        }
        if (registrationSent_ && ctx_.nowMs - registrationChecked_ < 200) return;
        const auto manager = shvi::invoke<std::uint64_t>(shvi::sdk::EngineHash("VI_GET_JASON_VEHICLE_SERVICE"));
        if (manager == 1) return;  // Wait for the main story VM.
        if (!manager) {
            if (!registrationSent_) FinishRegistration("Story vehicle service is unavailable.");
            return;
        }
        registrationChecked_ = ctx_.nowMs;
        // A car without a serial receives one during the game's registration.
        if (!registrationSerial_ && A::DOES_ENTITY_EXIST(registrationVehicle_))
            registrationSerial_ = static_cast<std::uint32_t>(A::DECOR_GET_INT(registrationVehicle_, 0x45EEBD7D));
        std::uint32_t equipped = 0;
        alignas(16) std::uint64_t guid[2]{};
        if (!EquippedVehicleSerial(manager, guid, equipped)) {
            if (!registrationSent_) FinishRegistration("Could not read Jason's equipped vehicle.");
            return;
        }
        const std::uint64_t lookup[]{manager, playerJason};
        std::uint64_t result = 0;
        if (callScript_(0x0E8E47D1u, 0x2373F9, lookup, 2, &result, 1) != SHVI_OK) {
            if (!registrationSent_) FinishRegistration("Could not read Jason's personal vehicle.");
            return;
        }
        const auto tracked = static_cast<std::uint32_t>(result);
        if (!registrationSent_) registrationPrevious_ = tracked;
        if (registrationSerial_ && registrationSerial_ != UINT32_MAX && registrationSerial_ == equipped) {
            if (tracked == equipped) {
                FinishRegistration(registrationSent_ ? "Jason's personal vehicle is now this vehicle."
                                                     : "This is already Jason's personal vehicle.");
                return;
            }
            if (registrationFinalized_ || (registrationSent_ && ctx_.nowMs - registrationGrant_ < 1000)) return;
            // The garage grant may finish before its story tracking callback.
            // Resume that callback with the actual equipped GUID, once, while
            // the same vehicle and original personal slot can still be verified.
            if (tracked && tracked != UINT32_MAX && tracked != registrationPrevious_) {
                FinishRegistration("Jason's personal vehicle changed during registration.");
                return;
            }
            if (A::VI_GET_PLAYER_CHARACTER_HASH(A::GET_PLAYER_INDEX()) != playerJason ||
                !A::DOES_ENTITY_EXIST(registrationVehicle_) ||
                static_cast<std::uint32_t>(A::DECOR_GET_INT(registrationVehicle_, 0x45EEBD7D)) != equipped) return;
            const auto previous = tracked == UINT32_MAX ? 0u : tracked;
            const std::uint64_t finish[]{manager, registrationVehicle_.lo, registrationVehicle_.hi, 1,
                                         equipped, guid[0], guid[1], previous, previous ? 1u : 0u};
            registrationFinalized_ = registrationSent_ = true;
            if (callScript_(0x0E8E47D1u, 0x3A1A82, finish, 9, nullptr, 0) != SHVI_OK)
                FinishRegistration("Game could not finish tracking the equipped vehicle.");
            return;
        }
        if (registrationSent_) return;
        registrationSent_ = true;
        registrationGrant_ = ctx_.nowMs;
        // Register through the same service as the shop, using the story grant cost.
        const std::uint64_t args[]{manager, registrationVehicle_.lo, registrationVehicle_.hi,
                                  0, 0, 0, 1, 0, 1, 1, 0, 0, 0, 0x8DDD3E99};
        if (callScript_(0x0E8E47D1u, 0x3B079C, args, 14, nullptr, 0) != SHVI_OK)
            FinishRegistration("Game refused the personal vehicle swap.");
    }

    // ---------------------------------------------------------------- hooks in ScriptHook's core
    // Three features run on detours that shvi_core.dll puts on the game's two ammo setters and on its ped damage
    // event (addresses and logic from KillianG's gta6-mod-sdk, MIT, see NOTICE; src/games/gta6/vi_combat_hooks.h).
    // The core counts what the detours do on the game's threads; the trainer reads the counts once a second for
    // the row's badge and logs them every ten seconds while they change, and when the feature goes off.
    static constexpr std::uint32_t kCoreHookReadMs = 1000, kCoreHookLogMs = 10000;
    struct CoreHook {
        const char* id;          // the feature
        const char* name;        // in the log
        const char* set;         // VI_SET_...(bool) -> int: 1 done, 0 the hook could not be enabled
        const char* counts;      // VI_GET_..._COUNTS() -> (acted << 32) | seen
        const char* seen;        // what is counted
        const char* acted;       // what was done to them
        const char* note;        // shown when switched on
        bool everyFrame;         // told again every frame while on: the core reads the player's ped again
        std::size_t feature = 0;  // index in features_
        bool sent = false;       // the core was last told "on"
        std::uint64_t logged = 0;
        std::uint32_t readAt = 0, logAt = 0;
        std::string badge;       // "acted/seen" while on
    };
    CoreHook coreHooks_[3] = {
        {"weapon.jamothers", "jam their guns", "VI_SET_JAM_OTHER_GUNS", "VI_GET_JAM_OTHER_GUNS_COUNTS", "ammo writes", "emptied",
         "Jam their guns: every other gun runs dry at its next shot, mission allies' too", true},
        {"weapon.ammolock", "unlimited ammo (hook)", "VI_SET_PLAYER_AMMO_LOCK", "VI_GET_PLAYER_AMMO_LOCK_COUNTS", "ammo writes", "held",
         "Unlimited ammo: the clip and reserve of your own weapons no longer go down", true},
        {"player.damageblock", "god mode (damage hook)", "VI_SET_PLAYER_DAMAGE_BLOCK", "VI_GET_PLAYER_DAMAGE_BLOCK_COUNTS", "damage events",
         "blocked", "God mode (damage hook): damage to you is dropped; a vehicle you are in can still be damaged", false},
    };
    const CoreHook* CoreHookFor(const Feature& f) const {
        for (const auto& h : coreHooks_)
            if (f.id == h.id) return &h;
        return nullptr;
    }
    // Tells the core. A switch-on it refuses (the hook could not be enabled) turns the feature off.
    void SendCoreHook(CoreHook& h, Feature& f, bool on) {
        if (!exists_(h.set)) {
            h.sent = false;
            h.badge.clear();
            return;
        }
        const int rc = shvi::invoke<int>(shvi::sdk::EngineHash(h.set), on);
        if (on && rc != 1) {
            f.on = false;
            h.sent = false;
            h.badge.clear();
            Notify(f.label + ": the game's hook could not be switched on (see shvi.log)");
            return;
        }
        if (on && !h.sent) {
            h.logged = 0;
            h.readAt = h.logAt = ctx_.nowMs;
            h.badge = "0/0";
            Notify(h.note);
        } else if (!on && h.sent) {
            LogCoreHook(h, " off");
            h.badge.clear();
        }
        h.sent = on;
    }
    void LogCoreHook(CoreHook& h, const char* state) {
        const std::uint64_t c = shvi::invoke<std::uint64_t>(shvi::sdk::EngineHash(h.counts));
        h.logged = c;
        char b[160];
        std::snprintf(b, sizeof(b), "trainer: %s%s: %u of %u %s %s", h.name, state, static_cast<unsigned>(c >> 32),
                      static_cast<unsigned>(c & 0xFFFFFFFFu), h.seen, h.acted);
        Log(b);
    }
    // Every frame: what the core was told follows each feature (also when it was refused or locked since), and
    // the counts are read for the badge and the log.
    void StepCoreHooks(std::uint32_t now) {
        for (auto& h : coreHooks_) {
            Feature& f = features_[h.feature];
            const bool want = f.on && Usable(f);
            if (want && (!h.sent || h.everyFrame)) SendCoreHook(h, f, true);
            else if (!want && h.sent) SendCoreHook(h, f, false);
            if (!h.sent || now - h.readAt < kCoreHookReadMs) continue;
            h.readAt = now;
            const std::uint64_t c = shvi::invoke<std::uint64_t>(shvi::sdk::EngineHash(h.counts));
            h.badge = std::to_string(c >> 32) + "/" + std::to_string(c & 0xFFFFFFFFu);
            if (c != h.logged && now - h.logAt >= kCoreHookLogMs) {
                h.logAt = now;
                LogCoreHook(h, "");
            }
        }
    }

    // ---------------------------------------------------------------- ported from gta6master (see progress, reward, vehpart)
    // The story character played now, or nullptr (logged with the hash read).
    const progress::Character* Played(const char* what) {
        const auto hash = static_cast<std::uint32_t>(A::VI_GET_PLAYER_CHARACTER_HASH(A::GET_PLAYER_INDEX()));
        const progress::Character* who = progress::CharacterOf(hash);
        if (!who) {
            char b[128];
            std::snprintf(b, sizeof(b), "trainer: %s: playing neither Jason nor Lucia (character 0x%08X)", what, hash);
            Log(b);
        }
        return who;
    }

    // Attributes: the four ranks and their pairs, then the two stats of each, stopping at the first stat refused.
    // GET_ATTRIBUTE_RANK reads the ped's ranks back; whether its indices 0..3 are the same four is not known.
    void ApplyAttributes(const Ctx& c) {
        const progress::Character* who = Played("attributes");
        if (!who) { Notify("Attributes: play as Jason or Lucia."); return; }
        static const char* const kIds[] = {"player.attrhealth", "player.attrstamina", "player.attrmelee", "player.attrfocus"};
        int rank[4];
        for (int a = 0; a < 4; ++a) rank[a] = std::clamp(Find(kIds[a])->i, 0, 100);
        const auto key = static_cast<std::int32_t>(who->key);
        char b[256];
        int stats = 0;
        for (int a = 0; a < 4; ++a) {
            AU::_0xC9441974E6FA0BD7(key, a, rank[a]);
            AU::_0xC9441974E6FA0BD7(key, a + progress::kAttributePair, rank[a]);
            for (std::uint32_t kind : {progress::kStatRank, progress::kStatPoints}) {
                progress::StatId id{kind, progress::kAttributeItems[a], who->scope, -1};
                if (A::STAT_ID_SET_INT(shvi_p2u(&id), rank[a])) { ++stats; continue; }
                std::snprintf(b, sizeof(b), "trainer: attributes of %s: stat 0x%08X/0x%08X refused rank %d after %d stats; stopped",
                              who->name, kind, progress::kAttributeItems[a], rank[a], stats);
                Log(b);
                Notify("Attributes: the game refused a stat; see the log.");
                return;
            }
        }
        int back[4];
        for (int a = 0; a < 4; ++a) back[a] = A::GET_ATTRIBUTE_RANK(c.ped, a);
        std::snprintf(b, sizeof(b),
                      "trainer: attributes of %s sent: health %d, stamina %d, melee stamina %d, focus %d (8 ranks, %d stats taken); "
                      "GET_ATTRIBUTE_RANK 0..3 reads %d %d %d %d",
                      who->name, rank[0], rank[1], rank[2], rank[3], stats, back[0], back[1], back[2], back[3]);
        Log(b);
        Notify(std::string("Attributes sent for ") + who->name + "; the log has the read-back.");
    }

    // Criminal record: one change at a time, stepped from Tick (see progress).
    struct RecordRun {
        bool active = false;
        const progress::Character* who = nullptr;
        int target = 0, steps = 0;
        bool scored = false;
        std::uint32_t started = 0, due = 0;
    };
    void StartRecord(int level) {
        if (record_.active) { Notify("Criminal record: a change is already running."); return; }
        const progress::Character* who = Played("criminal record");
        if (!who) { Notify("Criminal record: play as Jason or Lucia."); return; }
        record_ = RecordRun{true, who, std::clamp(level, 0, 3), 0, false, ctx_.nowMs, ctx_.nowMs};
        Log(std::string("trainer: criminal record of ") + who->name + ": level " + std::to_string(record_.target) + " asked");
        StepRecord(ctx_.nowMs);
    }
    void StepRecord(std::uint32_t now) {
        if (!record_.active || static_cast<std::int32_t>(now - record_.due) < 0) return;
        const progress::Character& who = *record_.who;
        const int game = AP::_0x6FD083FFCF8D1155(who.key);
        const int level = progress::RecordLevel(game);
        char b[220];
        if (level == record_.target) {
            record_.active = false;
            std::snprintf(b, sizeof(b), "Criminal record of %s: level %d confirmed (game value %d) after %d event(s)%s.", who.name, level, game,
                          record_.steps, record_.scored ? " and the score" : "");
            Notify(b);
            return;
        }
        if (level < 0 || record_.scored || now - record_.started > progress::kRecordMaxMs) {
            record_.active = false;
            std::snprintf(b, sizeof(b), "Criminal record of %s not confirmed: level %d asked, the game reads %d (level %d) after %d event(s)%s.",
                          who.name, record_.target, game, level, record_.steps, record_.scored ? " and the score" : "");
            Notify(b);
            return;
        }
        if (record_.steps >= progress::kRecordSteps) {
            AP::_0x4FA3A918D3A62600(who.key, progress::kRecordScores[record_.target]);
            record_.scored = true;
            record_.due = now + progress::kRecordStepMs;
            std::snprintf(b, sizeof(b), "trainer: criminal record of %s still at level %d after %d events: score %.0f written", who.name, level,
                          record_.steps, progress::kRecordScores[record_.target]);
            Log(b);
            return;
        }
        const auto key = static_cast<std::int32_t>(who.key);
        const int state = AP::_0x8E7E5529D775CC9F(key);
        if (state == 3) AP::_0xB99BA0E3611EFFBB(key, 0);
        const std::uint32_t event = level < record_.target ? progress::kRecordUp : game == 4 ? progress::kRecordDownFrom1 : progress::kRecordDown;
        AU::_0x708516B9C4A33070(key, static_cast<std::int32_t>(event), Ref{});
        ++record_.steps;
        record_.due = now + progress::kRecordStepMs;
        std::snprintf(b, sizeof(b), "trainer: criminal record of %s at level %d (game value %d, transition state %d%s): event %d, 0x%08X", who.name,
                      level, game, state, state == 3 ? ", cleared" : "", record_.steps, event);
        Log(b);
    }

    // Relationship: the points at once, the grade kRelationshipGradeMs later from Tick, then the read-back.
    struct RelationshipRun {
        bool pending = false;
        int points = 0;
        std::uint32_t due = 0;
        std::uintptr_t object = 0;
    };
    std::uintptr_t RelationshipObject() {
        if (relationship_) return relationship_();
        std::uintptr_t image = cash::BuildImage();
        std::uint64_t object = 0;
        return image && cash::Read(image + progress::kRelationshipRva, object) ? static_cast<std::uintptr_t>(object) : 0;
    }
    void ApplyRelationship(int points) {
        using namespace progress;
        if (rel_.pending) { Notify("Relationship: the last change is still being checked."); return; }
        const std::uintptr_t object = RelationshipObject();
        std::int32_t high = 0, low = 0;
        std::uint8_t blocked = 0;
        if (!object || !cash::Read(object + kRelHigh, high) || !cash::Read(object + kRelLow, low) || !cash::Read(object + kRelBlocked, blocked)) {
            Notify("Relationship: the game's relationship object was not found (build not supported, or not loaded yet).");
            return;
        }
        points = std::clamp(points, 0, 100);
        // Opened for the one call, then put back whatever happened (a native that faults is caught by the host).
        const bool open = guarded::Store32(object + kRelHigh, static_cast<std::uint32_t>(std::max(high, points))) &&
                          guarded::Store32(object + kRelLow, static_cast<std::uint32_t>(std::min(low, points))) &&
                          guarded::Store8(object + kRelBlocked, 0);
        if (open) AP::_0xE511D254B392363D(points, 0);
        const bool back = guarded::Store32(object + kRelHigh, static_cast<std::uint32_t>(high)) &&
                          guarded::Store32(object + kRelLow, static_cast<std::uint32_t>(low)) && guarded::Store8(object + kRelBlocked, blocked);
        char b[200];
        std::snprintf(b, sizeof(b), "trainer: relationship object 0x%llX: bounds %d..%d, byte %u; %d points %s; bounds and byte %s",
                      static_cast<unsigned long long>(object), low, high, static_cast<unsigned>(blocked), points, open ? "sent" : "not sent (write refused)",
                      back ? "put back" : "NOT put back");
        Log(b);
        if (!open) { Notify("Relationship: the game's object could not be written; nothing sent."); return; }
        rel_ = RelationshipRun{true, points, ctx_.nowMs + kRelationshipGradeMs, object};
    }
    void StepRelationship(std::uint32_t now) {
        using namespace progress;
        if (!rel_.pending || static_cast<std::int32_t>(now - rel_.due) < 0) return;
        rel_.pending = false;
        const int grade = RelationshipGrade(rel_.points);
        std::uint8_t blocked = 0;
        if (RelationshipObject() != rel_.object || !cash::Read(rel_.object + kRelBlocked, blocked)) {
            Notify("Relationship: the game's relationship object changed; grade not sent.");
            return;
        }
        const bool open = guarded::Store8(rel_.object + kRelBlocked, 0);
        if (open) AP::_0x3F29BC097139E9E0(grade);
        guarded::Store8(rel_.object + kRelBlocked, blocked);
        const float points = AP::_0x90E741FD01D39097();
        const bool ok = open && std::isfinite(points) && std::fabs(points - static_cast<float>(rel_.points)) < 0.5f;
        char b[200];
        std::snprintf(b, sizeof(b), "Relationship: %d points %s (reads %.1f), grade %d %s.", rel_.points, ok ? "confirmed" : "NOT confirmed",
                      points, grade, open ? "sent" : "not sent");
        Notify(b);
    }

    // Cash added through the game (see reward), never past the cap on cash carried: the room is taken from the
    // carried cash the trainer reads itself (trainer::cash), or from the game's balance when that is not readable.
    struct CashGrant {
        bool active = false;
        const progress::Character* who = nullptr;
        Ref ped{};
        std::uintptr_t inventory = 0;
        std::int64_t total = 0, remaining = 0, chunk = 0, expected = 0, start = 0;
        std::uint32_t submitted = 0, transaction = 0;
        int batches = 0;
    };
    std::int64_t CarriedCash(const progress::Character& who) {
        std::uintptr_t manager = CashManager();
        std::uintptr_t at = manager ? cash::Carried(manager, who.inventory) : 0;
        std::uint32_t amount = 0;
        return at && cash::Read(at, amount) ? static_cast<std::int64_t>(amount) : -1;
    }
    void StartCashGrant(std::int64_t amount) {
        if (grant_.active) { Notify("Cash: the last grant is still waiting for the game."); return; }
        const progress::Character* who = Played("cash grant");
        if (!who) { Notify("Cash: play as Jason or Lucia."); return; }
        const std::string why = reward_.problem ? reward_.problem() : std::string("no inventory functions");
        if (!why.empty()) { Notify("Cash: " + why + "."); return; }
        const std::uintptr_t inventory = reward_.inventory();
        std::int64_t balance = 0;
        if (!inventory || !reward_.balance(inventory, balance)) { Notify("Cash: the game's inventory is not there yet."); return; }
        const std::int64_t carried = CarriedCash(*who);
        const std::int64_t held = carried >= 0 ? carried : balance;
        char b[220];
        std::snprintf(b, sizeof(b), "trainer: cash grant for %s: game balance %lld, carried %lld%s, cap %lld, %lld asked", who->name,
                      static_cast<long long>(balance), static_cast<long long>(held), carried >= 0 ? "" : " (not readable: the balance stands for it)",
                      static_cast<long long>(cashCap_), static_cast<long long>(amount));
        Log(b);
        if (held >= cashCap_) {
            Notify(std::string("Cash: ") + who->name + " already carries " + std::to_string(held) + " $, the cap is " + std::to_string(cashCap_) + " $.");
            return;
        }
        const std::int64_t total = std::min(amount, cashCap_ - held);
        if (total <= 0) { Notify("Cash: nothing to add."); return; }
        grant_ = CashGrant{};
        grant_.active = true;
        grant_.who = who;
        grant_.ped = ctx_.ped;
        grant_.inventory = inventory;
        grant_.total = grant_.remaining = total;
        grant_.start = balance;
        if (!SubmitCashBatch(ctx_.nowMs)) FinishCashGrant("Cash: the game refused the request; nothing sent again.");
    }
    bool SubmitCashBatch(std::uint32_t now) {
        std::int64_t before = 0;
        if (!reward_.balance(grant_.inventory, before)) return false;
        const std::int64_t chunk = std::min(grant_.remaining, reward::kBatch);
        if (before > std::numeric_limits<std::int64_t>::max() - chunk) return false;
        grant_.chunk = chunk;
        grant_.expected = before + chunk;
        if (!reward_.grant(grant_.inventory, chunk, grant_.transaction)) return false;
        grant_.remaining -= chunk;
        grant_.submitted = now;
        ++grant_.batches;
        char b[200];
        std::snprintf(b, sizeof(b), "trainer: cash grant batch %d: %lld $ sent (transaction 0x%08X), waiting for the balance to read %lld",
                      grant_.batches, static_cast<long long>(chunk), grant_.transaction, static_cast<long long>(grant_.expected));
        Log(b);
        return true;
    }
    void FinishCashGrant(const std::string& message) {
        grant_.active = false;
        Notify(message);
    }
    void StepCashGrant(std::uint32_t now) {
        if (!grant_.active) return;
        std::int64_t balance = 0;
        if (!Same(ctx_.ped, grant_.ped) || reward_.inventory() != grant_.inventory || !reward_.balance(grant_.inventory, balance)) {
            FinishCashGrant("Cash: stopped (character or inventory changed); a request already sent may still complete.");
            return;
        }
        char b[220];
        if (balance == grant_.expected) {
            if (grant_.remaining > 0) {
                if (!SubmitCashBatch(now)) FinishCashGrant("Cash: the game refused a request; nothing sent again.");
                return;
            }
            const std::int64_t carried = CarriedCash(*grant_.who);
            std::snprintf(b, sizeof(b), "Cash: +%lld $ confirmed (balance %lld -> %lld)", static_cast<long long>(grant_.total),
                          static_cast<long long>(grant_.start), static_cast<long long>(balance));
            std::string message = b;
            if (carried >= 0) message += std::string(", ") + grant_.who->name + " carries " + std::to_string(carried) + " $";
            if (carried > cashCap_) message += ", above the cap: the game took it";
            FinishCashGrant(message + ".");
            return;
        }
        if (now - grant_.submitted > reward::kConfirmMs) {
            std::snprintf(b, sizeof(b), "Cash: not confirmed after 10 s (balance %lld, %lld expected); not sent again.", static_cast<long long>(balance),
                          static_cast<long long>(grant_.expected));
            FinishCashGrant(b);
        }
    }

    // Bulletproof tyres: the vehicle's own setting is read first and put back when switched off or left.
    struct TyresHold {
        bool held = false;
        Ref vehicle{};
        bool original = true;
    };
    // The vehicle stays bulletproof once the player gets out, so it can be shot at; its own setting goes back when
    // the switch is off or the player gets into another vehicle (which then takes the hold).
    void HoldTyres(const Ctx& c, const Feature& f) {
        char b[160];
        if (tyres_.held && (!f.on || (c.inVehicle && !Same(tyres_.vehicle, c.veh)))) {
            if (A::DOES_ENTITY_EXIST(tyres_.vehicle)) {
                A::SET_VEHICLE_TYRES_CAN_BURST(tyres_.vehicle, tyres_.original);
                std::snprintf(b, sizeof(b), "trainer: bulletproof tyres off%s: can burst %d put back, reads %d",
                              f.on ? " on the previous vehicle" : "", tyres_.original ? 1 : 0,
                              A::GET_VEHICLE_TYRES_CAN_BURST(tyres_.vehicle) ? 1 : 0);
                Log(b);
            } else {
                Log("trainer: bulletproof tyres off: the vehicle is gone");
            }
            tyres_ = {};
        }
        if (!f.on) return;
        if (tyres_.held) {  // in it or on foot
            if (!A::DOES_ENTITY_EXIST(tyres_.vehicle)) {
                Log("trainer: bulletproof tyres: the vehicle is gone, waiting for the next one");
                tyres_ = {};
                return;
            }
            A::SET_VEHICLE_TYRES_CAN_BURST(tyres_.vehicle, false);
            return;
        }
        if (!c.inVehicle) return;
        tyres_ = TyresHold{true, c.veh, A::GET_VEHICLE_TYRES_CAN_BURST(c.veh)};
        A::SET_VEHICLE_TYRES_CAN_BURST(c.veh, false);
        std::snprintf(b, sizeof(b), "trainer: bulletproof tyres on: could burst %d, now reads %d", tyres_.original ? 1 : 0,
                      A::GET_VEHICLE_TYRES_CAN_BURST(c.veh) ? 1 : 0);
        Log(b);
    }

    // Stamina multipliers: the ped's own are read once (once its stamina reads as a number above 0) and put back when
    // switched off, or on the old ped when the player switches character.
    struct StaminaHold {
        bool held = false, waiting = false;
        Ref ped{};
        float use = 1.0f, recharge = 1.0f;
        float lastUse = -1.0f, lastRecharge = -1.0f;
    };
    void HoldStamina(const Ctx& c, const Feature& f) {
        char b[200];
        if (stamina_.held && (!f.on || !Same(stamina_.ped, c.ped))) {
            if (A::DOES_ENTITY_EXIST(stamina_.ped)) {
                A::_SET_STAMINA_DEPLETION_MULTIPLIER(stamina_.ped, stamina_.use);
                A::_SET_STAMINA_RECHARGE_MULTIPLIER(stamina_.ped, stamina_.recharge);
                std::snprintf(b, sizeof(b), "trainer: stamina multipliers put back: use %.2f, recharge %.2f (read back %.2f, %.2f)", stamina_.use,
                              stamina_.recharge, A::_GET_STAMINA_DEPLETION_MULTIPLIER(stamina_.ped), A::_GET_STAMINA_RECHARGE_MULTIPLIER(stamina_.ped));
                Log(b);
            } else {
                Log("trainer: stamina multipliers: the ped they were set on is gone");
            }
            stamina_ = {};
        }
        if (!f.on) { stamina_.waiting = false; return; }
        if (!stamina_.held) {
            const float most = A::_GET_PED_MAX_STAMINA(c.ped), use = A::_GET_STAMINA_DEPLETION_MULTIPLIER(c.ped),
                        recharge = A::_GET_STAMINA_RECHARGE_MULTIPLIER(c.ped);
            if (!(std::isfinite(most) && most > 0.0f) || !(std::isfinite(use) && use >= 0.0f) || !(std::isfinite(recharge) && recharge >= 0.0f)) {
                if (!stamina_.waiting) {
                    std::snprintf(b, sizeof(b), "trainer: stamina multipliers: not readable yet (max stamina %.2f, use %.2f, recharge %.2f); trying again",
                                  most, use, recharge);
                    Log(b);
                }
                stamina_.waiting = true;
                return;
            }
            stamina_ = StaminaHold{true, false, c.ped, use, recharge};
            std::snprintf(b, sizeof(b), "trainer: stamina multipliers of this ped: use %.2f, recharge %.2f (max stamina %.1f)", use, recharge, most);
            Log(b);
        }
        const float use = std::clamp(Find("player.staminause")->f, 0.0f, 5.0f), recharge = std::clamp(Find("player.staminaregen")->f, 0.0f, 5.0f);
        A::_SET_STAMINA_DEPLETION_MULTIPLIER(c.ped, use);
        A::_SET_STAMINA_RECHARGE_MULTIPLIER(c.ped, recharge);
        if (use == stamina_.lastUse && recharge == stamina_.lastRecharge) return;
        stamina_.lastUse = use;
        stamina_.lastRecharge = recharge;
        std::snprintf(b, sizeof(b), "trainer: stamina multipliers set: use %.2f, recharge %.2f (read back %.2f, %.2f)", use, recharge,
                      A::_GET_STAMINA_DEPLETION_MULTIPLIER(c.ped), A::_GET_STAMINA_RECHARGE_MULTIPLIER(c.ped));
        Log(b);
    }

    // Nitro kit: fitted once to the vehicle the player is in (the part it had is kept), its tank filled every frame
    // while fitted, and the original part asked back when switched off, on leaving or changing vehicle. Each part
    // change is the game's to make: it is checked by reading the part, never asked twice.
    struct NitroRun {
        enum Phase { Idle, Installing, Active, Restoring } phase = Idle;
        Ref vehicle{};
        std::uint32_t original = 0, since = 0;
    };
    void RestoreNitro(const char* why, std::uint32_t now) {
        if (nitro_.phase == NitroRun::Idle || nitro_.phase == NitroRun::Restoring) return;
        char b[200];
        if (!A::DOES_ENTITY_EXIST(nitro_.vehicle) || nitro_.original == vehpart::kNitroKit) {
            std::snprintf(b, sizeof(b), "trainer: nitro kit off (%s): %s", why,
                          nitro_.original == vehpart::kNitroKit ? "the vehicle came with one, left as it is" : "the vehicle is gone");
            Log(b);
            nitro_ = {};
            return;
        }
        AU::_0xBAF45734DD937C4E(nitro_.vehicle, static_cast<std::int32_t>(vehpart::kNitroKit));
        if (nitro_.original) AU::_0xF8D9720AB9633C40(nitro_.vehicle, static_cast<std::int32_t>(nitro_.original));
        nitro_.phase = NitroRun::Restoring;
        nitro_.since = now;
        std::snprintf(b, sizeof(b), "trainer: nitro kit off (%s): kit removed, part 0x%08X asked back", why, nitro_.original);
        Log(b);
    }
    void StepNitro(std::uint32_t now) {
        Feature* f = Find("veh.nitro");
        const bool wanted = f && f->on && Usable(*f);
        const Ref veh = ctx_.inVehicle ? ctx_.veh : Ref{};
        if (!wanted || !Same(nitro_.vehicle, veh)) RestoreNitro(wanted ? "left or changed vehicle" : "switched off", now);
        char b[200];
        std::uint32_t part = 0;
        if (nitro_.phase == NitroRun::Restoring) {
            if (!A::DOES_ENTITY_EXIST(nitro_.vehicle)) {
                Log("trainer: nitro kit: the vehicle is gone before its part was confirmed back");
                nitro_ = {};
            } else if (now - nitro_.since >= 100 && vehiclePart_(nitro_.vehicle, vehpart::kBoost, part) && part == nitro_.original) {
                std::snprintf(b, sizeof(b), "trainer: nitro kit: part 0x%08X confirmed back", part);
                Log(b);
                nitro_ = {};
            } else if (now - nitro_.since > 5000) {
                std::snprintf(b, sizeof(b), "trainer: nitro kit: part 0x%08X not confirmed back after 5 s (reads 0x%08X); not asked again",
                              nitro_.original, part);
                Log(b);
                Notify("Nitro kit: the original part was not confirmed back; see the log.");
                if (f) f->on = false;
                nitro_ = {};
            }
            return;
        }
        if (!wanted || !Valid(veh) || !A::DOES_ENTITY_EXIST(veh)) return;
        if (nitro_.phase == NitroRun::Idle) {
            std::uint32_t original = 0;
            if (!vehiclePart_(veh, vehpart::kBoost, original)) {
                if (!nitroWarned_) Log("trainer: nitro kit: this vehicle's boost part cannot be read (build not supported?); trying again");
                nitroWarned_ = true;
                return;
            }
            nitro_ = NitroRun{NitroRun::Installing, veh, original, now};
            if (original != vehpart::kNitroKit) {
                if (original) AU::_0xBAF45734DD937C4E(veh, static_cast<std::int32_t>(original));
                AU::_0xF8D9720AB9633C40(veh, static_cast<std::int32_t>(vehpart::kNitroKit));
            }
            std::snprintf(b, sizeof(b), "trainer: nitro kit: the vehicle had boost part 0x%08X; kit 0x%08X %s", original, vehpart::kNitroKit,
                          original == vehpart::kNitroKit ? "already fitted" : "asked");
            Log(b);
        }
        const bool read = vehiclePart_(veh, vehpart::kBoost, part);
        if (read && part == vehpart::kNitroKit) {
            if (nitro_.phase == NitroRun::Installing) {
                nitro_.phase = NitroRun::Active;
                Notify("Nitro kit fitted: kept full while you drive this vehicle.");
            }
            // 0xF8608BD96BB7A1E7, which the DB calls SET_NEXT_DESIRED_MOVE_STATE (inferred-medium): gta6master traced its
            // worker (0x04AA0F10) to "nitro tank = capacity * ratio" on the vehicle's engine. 1.0 fills it.
            A::SET_NEXT_DESIRED_MOVE_STATE(veh, 1.0f);
        } else if (nitro_.phase == NitroRun::Active || now - nitro_.since > 5000) {
            std::snprintf(b, sizeof(b), "trainer: nitro kit not confirmed on the vehicle (part %s 0x%08X); switched off, not asked again",
                          read ? "reads" : "unreadable,", part);
            Log(b);
            if (f) f->on = false;
            RestoreNitro("the kit was not fitted", now);
            Notify("Nitro kit: the part change was not confirmed; switched off. See the log.");
        }
    }

    void UpdateStatus() {
        if (!exists_("GET_ENTITY_COORDS")) return;
        Vec3 p = A::GET_ENTITY_COORDS(ctx_.Target(), true);
        float h = exists_("GET_ENTITY_HEADING") ? A::GET_ENTITY_HEADING(ctx_.Target()) : 0.0f;
        float s = exists_("GET_ENTITY_SPEED") ? A::GET_ENTITY_SPEED(ctx_.Target()) : 0.0f;
        char b[160];
        std::snprintf(b, sizeof(b), "X %.1f  Y %.1f  Z %.1f  H %.0f  %.0f km/h%s", p.x, p.y, p.z, h * kRadToDeg, s * 3.6f,
                      ctx_.inVehicle ? "  [vehicle]" : "");
        status_ = b;
    }

    void Register() {
        using C = Category;
        const Ref none{};

        // ============================================================ PLAYER
        Toggle(C::Player, "player.god", "Invincible", {"SET_ENTITY_INVINCIBLE"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_ENTITY_INVINCIBLE(c.ped, f.on); });
        // The hook features (StepCoreHooks): a detour in the core does the work on the game's threads. Not checked
        // in game by this project: experimental through their names' confidence.
        auto coreHook = [this](std::size_t i, Category cat, const char* label, std::vector<const char*> needs) {
            Toggle(cat, coreHooks_[i].id, label, std::move(needs), Hold::None,
                   [this, i](Ctx&, Feature& f) { SendCoreHook(coreHooks_[i], f, f.on); });
            coreHooks_[i].feature = features_.size() - 1;
        };
        coreHook(2, C::Player, "God mode (drops damage to you)", {"VI_SET_PLAYER_DAMAGE_BLOCK", "VI_GET_PLAYER_DAMAGE_BLOCK_COUNTS"});
        // The second story character's ped exists all the time, parked off-world (seen in game, run 23).
        Action(C::Player, "player.bringsecond", "Bring the second character here", {"VI_GET_SECONDARY_PLAYER_PED", "SET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   Ref o = A::VI_GET_SECONDARY_PLAYER_PED();
                   if (!Valid(o) || (o.lo == c.ped.lo && o.hi == c.ped.hi)) { Log("trainer: no second character ped"); return; }
                   A::SET_ENTITY_COORDS(o, Ahead(c), false, false, false, false, -1.0f);
               });
        Action(C::Teleport, "teleport.tosecond", "Teleport to the second character", {"VI_GET_SECONDARY_PLAYER_PED", "GET_ENTITY_COORDS", "SET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   Ref o = A::VI_GET_SECONDARY_PLAYER_PED();
                   if (!Valid(o) || (o.lo == c.ped.lo && o.hi == c.ped.hi)) { Log("trainer: no second character ped"); return; }
                   Vec3 q = A::GET_ENTITY_COORDS(o, false);
                   if (q.z > 2000.0f) { Log("trainer: the second character is parked off-world; bring it here instead"); return; }
                   MoveTo(c, V(q.x + 1.0f, q.y, q.z));
               });
        Action(C::Player, "player.heal", "Heal", {"SET_ENTITY_HEALTH", "GET_ENTITY_MAX_HEALTH"}, [none](Ctx& c, Feature&) {
            A::SET_ENTITY_HEALTH(c.ped, A::GET_ENTITY_MAX_HEALTH(c.ped, false), none, false, false);
        });
        Toggle(C::Player, "player.autoheal", "Keep health full", {"SET_ENTITY_HEALTH", "GET_ENTITY_MAX_HEALTH", "GET_ENTITY_HEALTH"},
               Hold::Interval, [none](Ctx& c, Feature& f) {
                   if (!f.on) return;
                   int mx = A::GET_ENTITY_MAX_HEALTH(c.ped, false);
                   if (A::GET_ENTITY_HEALTH(c.ped) < mx) A::SET_ENTITY_HEALTH(c.ped, mx, none, false, false);
               });
        Action(C::Player, "player.vitals", "Restore all vitals (health, armour, ...)", {"VI_SET_PED_VITAL", "VI_GET_PED_VITAL_MAX"},
               [](Ctx& c, Feature&) { RestoreVitals(c.ped); });
        Toggle(C::Player, "player.keepvitals", "Keep all vitals full", {"VI_SET_PED_VITAL", "VI_GET_PED_VITAL_MAX", "VI_GET_PED_VITAL"}, Hold::Interval,
               [](Ctx& c, Feature& f) {
                   if (!f.on) return;
                   for (int i = 0; i < kVitals; ++i) {
                       float mx = A::VI_GET_PED_VITAL_MAX(c.ped, i);
                       if (mx > 0.0f && A::VI_GET_PED_VITAL(c.ped, i) < mx) A::VI_SET_PED_VITAL(c.ped, mx, i);
                   }
               });
        Int(C::Player, "player.vitalindex", "Vital index", {}, 0, 0, kVitals - 1, 1, [](Ctx&, Feature&) {});
        Float(C::Player, "player.vitalvalue", "Set that vital (fraction of max)", {"VI_SET_PED_VITAL", "VI_GET_PED_VITAL_MAX"}, 1.0f, 0.0f, 1.0f, 0.1f,
              [this](Ctx& c, Feature& f) {
                  int i = Find("player.vitalindex")->i;
                  float mx = A::VI_GET_PED_VITAL_MAX(c.ped, i);
                  if (mx > 0.0f) A::VI_SET_PED_VITAL(c.ped, mx * f.f, i);
              });
        Int(C::Player, "player.maxhealth", "Max health", {"SET_PED_MAX_HEALTH", "SET_ENTITY_HEALTH"}, 200, 100, 10000, 100,
            [none](Ctx& c, Feature& f) {
                A::SET_PED_MAX_HEALTH(c.ped, f.i);
                A::SET_ENTITY_HEALTH(c.ped, f.i, none, false, false);
            });
        Float(C::Player, "player.regen", "Health recharge multiplier", {"SET_PLAYER_HEALTH_RECHARGE_MULTIPLIER", "GET_PLAYER_INDEX"},
              1.0f, 0.0f, 20.0f, 0.5f,
              [](Ctx&, Feature& f) { A::SET_PLAYER_HEALTH_RECHARGE_MULTIPLIER(A::GET_PLAYER_INDEX(), f.f); });
        // Cash is an inventory item (see trainer::cash). Writing its amount field alone kept purchases working
        // (2026-11-29, 18:34); writing other copies too had broken them.
        auto fillCash = [this](std::uint32_t inventory, std::string who) {
            return [this, inventory, who](Ctx&, Feature&) {
                std::uintptr_t manager = CashManager();
                if (!manager) return;
                std::uintptr_t at = cash::Carried(manager, inventory);
                std::uint32_t before = 0;
                if (!at || !cash::Read(at, before)) {
                    Log("trainer: cash: no cash item for " + who + " (the game removes it at 0 $: withdraw a little at an ATM, then try again)");
                    return;
                }
                if (before >= cash::kCap) { Log("trainer: " + who + "'s cash already " + std::to_string(before) + ", the cap is 20000"); return; }
                if (!guarded::Store32(at, cash::kCap)) { Log("trainer: cash: write refused"); return; }
                Log("trainer: " + who + "'s cash " + std::to_string(before) + " -> 20000");
            };
        };
        Action(C::Player, "player.cashfill", "Cash: fill up to 20 000 $ (Jason)", {}, fillCash(cash::kJason, "Jason"));
        Action(C::Player, "player.cashfill.lucia", "Cash: fill up to 20 000 $ (Lucia)", {}, fillCash(cash::kLucia, "Lucia"));
        // Above its BuckMe limit the account stops paying (see trainer::cash), and the trainer cannot read the
        // level: the player picks it, lowest by default. Only the main part is written.
        ChoiceList(C::Player, "player.banklevel", "Bank: your BuckMe limit", {},
                   {"15 000 $", "100 000 $", "500 000 $", "2 000 000 $ (Premium)"}, [](Ctx&, Feature&) {});
        Action(C::Player, "player.bankfill", "Bank: fill up to that limit", {}, [this](Ctx&, Feature&) {
            std::uintptr_t manager = CashManager();
            if (!manager) return;
            cash::Bank bank = cash::FindBank(manager);
            std::uint64_t before = 0;
            if (!bank.main || !cash::Read(bank.main, before)) { Log("trainer: bank: account not found in the inventory"); return; }
            int choice = std::clamp(Find("player.banklevel")->i, 0, static_cast<int>(std::size(cash::kBankLimits)) - 1);
            const std::uint64_t limit = cash::kBankLimits[choice];
            if (bank.total >= limit) {
                Log("trainer: bank already " + std::to_string(bank.total) + ", the limit picked is " + std::to_string(limit));
                return;
            }
            if (!guarded::Store32(bank.main, static_cast<std::uint32_t>(before + (limit - bank.total)))) { Log("trainer: bank: write refused"); return; }
            Log("trainer: bank " + std::to_string(bank.total) + " -> " + std::to_string(limit));
        });
        // Cash through the game's own inventory transaction (reward, from gta6master), up to the cap on cash carried.
        Int(C::Player, "player.grantamount", "Cash to add through the game ($)", {}, 1000, 1000, 20000, 1000, [](Ctx&, Feature&) {});
        {
            Feature& g = Action(C::Player, "player.grantcash", "Cash: add through the game (changes the save)",
                                {"VI_GET_PLAYER_CHARACTER_HASH", "GET_PLAYER_INDEX"},
                                [this](Ctx&, Feature&) { StartCashGrant(Find("player.grantamount")->i); });
            g.guess = true;  // the request's layout and its reward, reason and item hashes come from static analysis only
            g.risk = "Changes the save: the cash is added the way a pickup adds it";
        }

        // Story progress (progress, from gta6master): values first, then the row that sends them for the character played.
        Int(C::Player, "player.attrhealth", "Attribute: max health rank", {}, 100, 0, 100, 5, [](Ctx&, Feature&) {});
        Int(C::Player, "player.attrstamina", "Attribute: max stamina rank", {}, 100, 0, 100, 5, [](Ctx&, Feature&) {});
        Int(C::Player, "player.attrmelee", "Attribute: max melee stamina rank", {}, 100, 0, 100, 5, [](Ctx&, Feature&) {});
        Int(C::Player, "player.attrfocus", "Attribute: max focus rank", {}, 100, 0, 100, 5, [](Ctx&, Feature&) {});
        Action(C::Player, "player.attrapply", "Apply attributes (changes the save)",
               {"_0xC9441974E6FA0BD7", "STAT_ID_SET_INT", "GET_ATTRIBUTE_RANK", "VI_GET_PLAYER_CHARACTER_HASH", "GET_PLAYER_INDEX"},
               [this](Ctx& c, Feature&) { ApplyAttributes(c); })
            .risk = "Changes the save: the ranks and stats of the character played";
        Int(C::Player, "player.recordlevel", "Criminal record level (0 to 3)", {}, 0, 0, 3, 1, [](Ctx&, Feature&) {});
        Action(C::Player, "player.recordapply", "Apply criminal record (changes the save)",
               {"_0x6FD083FFCF8D1155", "_0x8E7E5529D775CC9F", "_0xB99BA0E3611EFFBB", "_0x708516B9C4A33070", "_0x4FA3A918D3A62600",
                "VI_GET_PLAYER_CHARACTER_HASH", "GET_PLAYER_INDEX"},
               [this](Ctx&, Feature&) { StartRecord(Find("player.recordlevel")->i); })
            .risk = "Changes the save: the criminal record of the character played, one stage every 1.5 s";
        Int(C::Player, "player.relpoints", "Relationship points (0 to 100)", {}, 50, 0, 100, 5, [](Ctx&, Feature&) {});
        Action(C::Player, "player.relapply", "Apply relationship (changes the save)",
               {"_0xE511D254B392363D", "_0x3F29BC097139E9E0", "_0x90E741FD01D39097"},
               [this](Ctx&, Feature&) { ApplyRelationship(Find("player.relpoints")->i); })
            .risk = "Changes the save: Jason and Lucia's relationship points and grade";
        // The fog id (the native's Hash) is not known: one candidate per press, the log says which was used.
        ChoiceList(C::World, "world.fowid", "Map reveal: fog id to try", {}, {"0", "current character", "jason", "lucia"},
                   [](Ctx&, Feature&) {});
        { Feature& rf = Action(C::World, "world.revealmap", "Reveal the whole map (fog)",
                               {"SET_MINIMAP_FOW_REVEAL_COORDINATE", "VI_GET_PLAYER_CHARACTER_HASH", "GET_PLAYER_INDEX"},
                               [this](Ctx&, Feature&) {
                                   int o = Find("world.fowid")->i;
                                   reveal_.fog = o == 0 ? 0u
                                                 : o == 1 ? static_cast<std::uint32_t>(A::VI_GET_PLAYER_CHARACTER_HASH(A::GET_PLAYER_INDEX()))
                                                 : o == 2 ? HashName32("jason") : HashName32("lucia");
                                   reveal_.next = 0;
                                   reveal_.active = true;
                                   char b[80];
                                   std::snprintf(b, sizeof(b), "trainer: map reveal started, fog id 0x%08X", reveal_.fog);
                                   Log(b);
                               });
          rf.guess = true; }  // the Hash argument is a guess
        Action(C::Player, "player.clearwanted", "Clear wanted level", {"CLEAR_PLAYER_WANTED_LEVEL"},
               [](Ctx& c, Feature&) { A::CLEAR_PLAYER_WANTED_LEVEL(c.ped); });
        Toggle(C::Player, "player.neverwanted", "Never wanted", {"CLEAR_PLAYER_WANTED_LEVEL", "SET_MAX_WANTED_LEVEL", "GET_PLAYER_WANTED_LEVEL"},
               Hold::Interval, [](Ctx& c, Feature& f) {
                   if (f.on) {
                       A::SET_MAX_WANTED_LEVEL(0);
                       if (A::GET_PLAYER_WANTED_LEVEL(c.ped) > 0) A::CLEAR_PLAYER_WANTED_LEVEL(c.ped);
                   } else {
                       A::SET_MAX_WANTED_LEVEL(5);  // the command clamps at 6; 5 is the stock story maximum
                   }
               });
        Int(C::Player, "player.setwanted", "Set wanted level", {"VI_RAISE_PLAYER_WANTED_LEVEL", "CLEAR_PLAYER_WANTED_LEVEL"}, 0, 0, 5, 1,
            [](Ctx& c, Feature& f) {
                // the raise native never lowers, so clear first
                A::CLEAR_PLAYER_WANTED_LEVEL(c.ped);
                if (f.i > 0) A::VI_RAISE_PLAYER_WANTED_LEVEL(c.ped, f.i);
            });
        Int(C::Player, "player.maxwanted", "Max wanted level", {"SET_MAX_WANTED_LEVEL"}, 5, 0, 6, 1,
            [this](Ctx&, Feature& f) {
                A::SET_MAX_WANTED_LEVEL(f.i);
                if (exists_("GET_MAX_WANTED_LEVEL"))
                    Log("trainer: max wanted level " + std::to_string(f.i) + " set, reads " + std::to_string(A::GET_MAX_WANTED_LEVEL()));
            });
        Toggle(C::Player, "player.wantedoff", "Disable wanted system", {"_SET_DISABLE_PLAYER_WANTED_LEVEL"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::_SET_DISABLE_PLAYER_WANTED_LEVEL(c.ped, f.on); });
        Toggle(C::Player, "player.ignored", "Everyone ignores player", {"SET_EVERYONE_IGNORE_PLAYER"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_EVERYONE_IGNORE_PLAYER(c.ped, f.on); });
        Toggle(C::Player, "player.policeignore", "Police ignore player", {"SET_POLICE_IGNORE_PLAYER"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_POLICE_IGNORE_PLAYER(c.ped, f.on); });
        Toggle(C::Player, "player.invisible", "Invisible", {"SET_ENTITY_VISIBLE"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_ENTITY_VISIBLE(c.ped, !f.on); });
        Int(C::Player, "player.alpha", "Opacity", {"SET_ENTITY_ALPHA"}, 255, 0, 255, 15,
            [](Ctx& c, Feature& f) { A::SET_ENTITY_ALPHA(c.ped, f.i, false); });
        Toggle(C::Player, "player.noragdoll", "No ragdoll", {"SET_PED_CAN_RAGDOLL"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_PED_CAN_RAGDOLL(c.ped, !f.on); });
        Toggle(C::Player, "player.nodamage", "Cannot be damaged", {"SET_ENTITY_CAN_BE_DAMAGED"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_ENTITY_CAN_BE_DAMAGED(c.ped, !f.on); });
        Toggle(C::Player, "player.proofs", "All damage proofs", {"SET_ENTITY_PROOFS"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_ENTITY_PROOFS(c.ped, f.on ? 0x7FFFFFFF : 0, f.on); })
            .guess = true;  // VI takes a bit set here (GTA V took eight bools); which bit is which is not known
        Toggle(C::Player, "player.stamina", "Infinite stamina", {"_RESTORE_PED_STAMINA", "_GET_PED_MAX_STAMINA"}, Hold::Interval,
               [](Ctx& c, Feature& f) {
                   if (f.on) A::_RESTORE_PED_STAMINA(c.ped, A::_GET_PED_MAX_STAMINA(c.ped));
               });
        // From gta6master (see NOTICE): how fast stamina goes and comes back, the ped's own values put back after.
        Float(C::Player, "player.staminause", "Stamina use multiplier", {}, 1.0f, 0.0f, 5.0f, 0.1f, [](Ctx&, Feature&) {});
        Float(C::Player, "player.staminaregen", "Stamina recharge multiplier", {}, 1.0f, 0.0f, 5.0f, 0.1f, [](Ctx&, Feature&) {});
        Toggle(C::Player, "player.staminamult", "Apply stamina multipliers",
               {"_GET_PED_MAX_STAMINA", "_GET_STAMINA_DEPLETION_MULTIPLIER", "_GET_STAMINA_RECHARGE_MULTIPLIER",
                "_SET_STAMINA_DEPLETION_MULTIPLIER", "_SET_STAMINA_RECHARGE_MULTIPLIER", "DOES_ENTITY_EXIST"},
               Hold::Interval, [this](Ctx& c, Feature& f) { HoldStamina(c, f); });
        Float(C::Player, "player.moverate", "Move rate", {"SET_PED_MOVE_RATE_OVERRIDE"}, 1.0f, 0.2f, 5.0f, 0.1f,
              [](Ctx& c, Feature& f) { A::SET_PED_MOVE_RATE_OVERRIDE(c.ped, f.f); });
        Toggle(C::Player, "player.fastrun", "Hold move rate", {"SET_PED_MOVE_RATE_OVERRIDE"}, Hold::Frame,
               [this](Ctx& c, Feature& f) {
                   Feature* r = Find("player.moverate");
                   if (f.on && r) A::SET_PED_MOVE_RATE_OVERRIDE(c.ped, r->f);
               });
        Toggle(C::Player, "player.freeze", "Freeze position", {"FREEZE_ENTITY_POSITION"}, Hold::None,
               [](Ctx& c, Feature& f) { A::FREEZE_ENTITY_POSITION(c.ped, f.on); });
        Toggle(C::Player, "player.nogravity", "No gravity", {"SET_PED_GRAVITY"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_PED_GRAVITY(c.ped, !f.on); });
        Toggle(C::Player, "player.nocollision", "No collision", {"SET_ENTITY_COLLISION"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_ENTITY_COLLISION(c.ped, !f.on, false, false); })
            .checked = "2026-11-26: GET_ENTITY_COLLISION_DISABLED read 1 on, 0 off";  // VI added a second bool; both are set alike here
        Action(C::Player, "player.clean", "Clean blood and water", {"CLEAR_PED_BLOOD_DAMAGE", "CLEAR_PED_WETNESS"},
               [](Ctx& c, Feature&) {
                   A::CLEAR_PED_BLOOD_DAMAGE(c.ped);
                   A::CLEAR_PED_WETNESS(c.ped);
               });
        // Risky on the player while a script is driving it: in the game's first scene this killed the game in
        // 3 of 7 uses (runs 35, 36 and 45; a fatal write on an engine thread at image+0x2215C35), with either
        // value of the last flag. It is also what frees the ped from the scripted action there. Experimental.
        Action(C::Player, "player.stoptasks", "Stop current action (can crash in scripted scenes)", {"CLEAR_PED_TASKS_IMMEDIATELY"},
               [](Ctx& c, Feature&) { A::CLEAR_PED_TASKS_IMMEDIATELY(c.ped, false, false); }).guess = true;
        Action(C::Player, "player.suicide", "Suicide", {"SET_ENTITY_HEALTH"},
               [none](Ctx& c, Feature&) { A::SET_ENTITY_HEALTH(c.ped, 0, none, false, false); });

        Action(C::Player, "player.launch", "Launch upwards", {"SET_ENTITY_VELOCITY"},
               [](Ctx& c, Feature&) { A::SET_ENTITY_VELOCITY(c.ped, V(0, 0, 18.0f)); });
        Toggle(C::Player, "player.entitygravity", "No gravity (entity)", {"SET_ENTITY_HAS_GRAVITY"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_ENTITY_HAS_GRAVITY(c.ped, !f.on); });
        Int(C::Player, "player.accuracy", "Accuracy", {"SET_PED_ACCURACY"}, 100, 0, 100, 10,
            [](Ctx& c, Feature& f) { A::SET_PED_ACCURACY(c.ped, f.i); });
        Float(C::Player, "player.sweat", "Sweat", {"SET_PED_SWEAT"}, 0.0f, 0.0f, 100.0f, 10.0f,
              [](Ctx& c, Feature& f) { A::SET_PED_SWEAT(c.ped, f.f); });
        Action(C::Player, "player.extinguish", "Put out fire on player", {"STOP_ENTITY_FIRE"},
               [](Ctx& c, Feature&) { A::STOP_ENTITY_FIRE(c.ped, false, true); });
        Toggle(C::Player, "player.onlyplayerdamage", "Only damaged by player", {"SET_ENTITY_ONLY_DAMAGED_BY_PLAYER"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_ENTITY_ONLY_DAMAGED_BY_PLAYER(c.ped, f.on); });

        Action(C::Player, "player.model", "Change player model: model selected in SPAWN",
               {"SET_PLAYER_MODEL", "GET_PLAYER_INDEX", "REQUEST_MODEL", "HAS_MODEL_LOADED", "IS_MODEL_VALID", "SET_MODEL_AS_NO_LONGER_NEEDED"},
               [this](Ctx&, Feature&) {
                   ModelKey model = SelectedModel();
                   using shvi::invoke;
                   using shvi::sdk::EngineHash;
                   if (!model || !ModelQuery("IS_MODEL_VALID", model)) { Log("trainer: model not valid (models are 64-bit keys)"); return; }
                   invoke<void>(EngineHash("REQUEST_MODEL"), model, false);
                   for (int i = 0; i < 200 && !ModelQuery("HAS_MODEL_LOADED", model); ++i) shvi::wait(0);
                   if (ModelQuery("HAS_MODEL_LOADED", model)) invoke<void>(EngineHash("SET_PLAYER_MODEL"), A::GET_PLAYER_INDEX(), model, false);
                   invoke<void>(EngineHash("SET_MODEL_AS_NO_LONGER_NEEDED"), model);
               }).guess = true;  // GTA V's sequence; VI's extra flag arguments are left false

        Toggle(C::Player, "player.breath", "Unlimited breath underwater", {"SET_PED_MAX_TIME_UNDERWATER", "SET_PED_MAX_TIME_IN_WATER"}, Hold::Interval,
               [](Ctx& c, Feature& f) {
                   // seconds; scripts pass values of this order to lift the limit. Off restores a short default.
                   A::SET_PED_MAX_TIME_UNDERWATER(c.ped, f.on ? 100000.0f : 30.0f);
                   A::SET_PED_MAX_TIME_IN_WATER(c.ped, f.on ? 100000.0f : 30.0f);
               }).guess = true;  // the stock limits are not known, so "off" is an assumed 30 s
        Action(C::Player, "player.jump", "Jump", {"TASK_JUMP"}, [](Ctx& c, Feature&) { A::TASK_JUMP(c.ped, true); });
        Action(C::Player, "player.ability", "Activate special ability", {"_SPECIAL_ABILITY_SET_ACTIVATE"},
               [](Ctx& c, Feature&) { A::_SPECIAL_ABILITY_SET_ACTIVATE(c.ped, 0); });
        // The ability meter (types 0 and 1 are the only ones scripts use). Names read from the code, not yet
        // confirmed in game: experimental through their confidence.
        Action(C::Player, "player.abilitycharge", "Charge special ability", {"VI_CHARGE_SPECIAL_ABILITY"}, [](Ctx& c, Feature&) {
            A::VI_CHARGE_SPECIAL_ABILITY(c.ped, 0, 1.0f, false, false);  // the form scripts use
            A::VI_CHARGE_SPECIAL_ABILITY(c.ped, 1, 1.0f, false, false);
        });
        // The amount getter is not a 0..1 fraction (read 10.0 in game), so this charges on every interval.
        Toggle(C::Player, "player.abilityfull", "Keep special ability charged", {"VI_CHARGE_SPECIAL_ABILITY"}, Hold::Interval,
               [](Ctx& c, Feature& f) {
                   if (!f.on) return;
                   for (int t = 0; t < 2; ++t) A::VI_CHARGE_SPECIAL_ABILITY(c.ped, t, 1.0f, false, false);
               });
        Action(C::Player, "player.abilityreset", "Reset special ability", {"VI_RESET_PLAYER_SPECIAL_ABILITY"},
               [](Ctx& c, Feature&) { A::VI_RESET_PLAYER_SPECIAL_ABILITY(c.ped, 0); });
        Toggle(C::Player, "player.abilityoff", "Disable special ability", {"_SPECIAL_ABILITY_SET_DISABLED"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::_SPECIAL_ABILITY_SET_DISABLED(c.ped, 0, f.on); });
        Toggle(C::Player, "player.autowalk", "Auto-walk forward", {"SIMULATE_PLAYER_INPUT_GAIT", "GET_PLAYER_INDEX"}, Hold::Interval,
               [](Ctx&, Feature& f) {
                   // as most scripts call it: speed 1.0, a duration in ms, heading 0, both flags false
                   if (f.on) A::SIMULATE_PLAYER_INPUT_GAIT(A::GET_PLAYER_INDEX(), 1.0f, 1000, 0.0f, false, false);
               });

        // ============================================================ WEAPONS
        Toggle(C::Weapons, "weapon.infclip", "Infinite ammo (no reload)", {"SET_PED_INFINITE_AMMO_CLIP"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_PED_INFINITE_AMMO_CLIP(c.ped, f.on); });
        Action(C::Weapons, "weapon.refill", "Refill current weapon", {"_REFILL_AMMO_IN_CURRENT_PED_WEAPON"},
               [](Ctx& c, Feature&) { A::_REFILL_AMMO_IN_CURRENT_PED_WEAPON(c.ped); });
        Toggle(C::Weapons, "weapon.autorefill", "Keep current weapon full", {"_REFILL_AMMO_IN_CURRENT_PED_WEAPON"}, Hold::Interval,
               [](Ctx& c, Feature& f) {
                   if (f.on) A::_REFILL_AMMO_IN_CURRENT_PED_WEAPON(c.ped);
               });
        // Both on the game's ammo setters (StepCoreHooks): every weapon the player holds, clip and reserve; and
        // every weapon somebody else holds, emptied at its next shot or reload.
        coreHook(1, C::Weapons, "Unlimited ammo, clip and reserve", {"VI_SET_PLAYER_AMMO_LOCK", "VI_GET_PLAYER_AMMO_LOCK_COUNTS"});
        coreHook(0, C::Weapons, "Jam everyone else's guns", {"VI_SET_JAM_OTHER_GUNS", "VI_GET_JAM_OTHER_GUNS_COUNTS"});
        Action(C::Weapons, "weapon.fillclip", "Fill clip of best weapon",
               {"GET_BEST_PED_WEAPON", "GET_MAX_AMMO_IN_CLIP", "SET_AMMO_IN_CLIP"}, [](Ctx& c, Feature&) {
                   std::uint32_t w = A::GET_BEST_PED_WEAPON(c.ped, false, true);
                   if (w) A::SET_AMMO_IN_CLIP(c.ped, w, A::GET_MAX_AMMO_IN_CLIP(c.ped, w));
               });
        Choice(C::Weapons, "weapon.collection", "Give weapon collection", {"_GIVE_WEAPON_COLLECTION_TO_PED"}, kWeaponCollections,
               kCollectionLabels, [this](Ctx& c, Feature& f) {
                   if (scan_.active) StopCollectionScan("a loadout was picked by hand");
                   // scripts call it as (ped, collection, 0x066532DD "LoadOut")
                   std::uint32_t h = HashAt(kWeaponCollections, f.i);
                   if (h) A::_GIVE_WEAPON_COLLECTION_TO_PED(c.ped, h, 0x066532DDu);
               }).checked = "runs 47, 50 and 2026-11-26: the listed weapons change with each collection (1 to 4)";
        // Loadout search (StepCollectionScan). The plain version (every collection, the most listed weapons, Unarmed
        // counted) was seen in game on 2026-11-26: it scanned all collections and applied the largest (4 listed weapons).
        // The rules changed since (a new weapon is needed, Unarmed is not counted), so it is experimental again.
        Action(C::Weapons, "weapon.bestcollection", "Apply the largest loadout (replaces weapons)",
               {"_GIVE_WEAPON_COLLECTION_TO_PED", "HAS_PED_GOT_WEAPON"}, [this](Ctx& c, Feature&) { StartCollectionScan(c, 0); });
        Choice(C::Weapons, "weapon.equip", "Equip weapon", {"SET_CURRENT_PED_WEAPON"}, kWeapons, kWeaponLabels, [](Ctx& c, Feature& f) {
            std::uint32_t h = HashAt(kWeapons, f.i);
            if (h) A::SET_CURRENT_PED_WEAPON(c.ped, h, true, 0, false, false, 4);
        });
        Action(C::Weapons, "weapon.findcollection", "Find a loadout with the weapon selected above (replaces weapons)",
               {"_GIVE_WEAPON_COLLECTION_TO_PED", "HAS_PED_GOT_WEAPON"}, [this](Ctx& c, Feature&) {
                   const std::uint32_t h = HashAt(kWeapons, Find("weapon.equip")->i);
                   if (h) StartCollectionScan(c, h);
               });
        Action(C::Weapons, "weapon.cancelcollection", "Stop loadout search", {}, [this](Ctx&, Feature&) {
            if (scan_.active) StopCollectionScan("the loadout applied last is kept");
            else Notify("No loadout search is running.");
        });
        Int(C::Weapons, "weapon.givecount", "Give: count", {}, 1, 1, 10, 1, [](Ctx&, Feature&) {});
        Action(C::Weapons, "weapon.give", "Give the weapon selected above (async)", {"VI_GIVE_ITEM_TO_PED_ASYNC"}, [this](Ctx& c, Feature&) {
            std::uint32_t h = HashAt(kWeapons, Find("weapon.equip")->i);
            if (h) GiveItem(c.ped, h, Find("weapon.givecount")->i);
        }).blocked = kAsyncBlocked;
        Action(C::Weapons, "weapon.giveall", "Give every listed weapon (async)", {"VI_GIVE_ITEM_TO_PED_ASYNC"}, [](Ctx& c, Feature&) {
            for (const auto& w : kWeapons)
                if (w.hash) GiveItem(c.ped, w.hash, 1);
        }).blocked = kAsyncBlocked;
        Choice(C::Weapons, "weapon.ammotype", "Ammo type", {}, kAmmoTypes, [](Ctx&, Feature&) {});
        // In game the native only raises the count and stops at the type's maximum: 0 -> 37 -> 60 took, 60 -> 10
        // did not, 250 gave 100. To lower, remove all ammo first.
        Int(C::Weapons, "weapon.setammo", "Raise ammo of that type to", {"SET_PED_AMMO_BY_TYPE"}, 250, 0, 9999, 50,
            [this](Ctx& c, Feature& f) {
                Feature* t = Find("weapon.ammotype");
                std::uint32_t h = t ? HashAt(kAmmoTypes, t->i) : 0;
                if (h) A::SET_PED_AMMO_BY_TYPE(c.ped, h, f.i, 0);
            })
            .checked = "2026-11-26: pistol ammo 0 -> 37 -> 60 by read-back; never lowers, capped at 100";
        Action(C::Weapons, "weapon.drop", "Drop current weapon", {"MAKE_PED_DROP_WEAPON"},
               [](Ctx& c, Feature&) { A::MAKE_PED_DROP_WEAPON(c.ped, true, 0, false, false); });
        Action(C::Weapons, "weapon.removeammo", "Remove all ammo", {"_REMOVE_ALL_PED_AMMO"},
               [](Ctx& c, Feature&) { A::_REMOVE_ALL_PED_AMMO(c.ped); })
            .checked = "2026-11-26: pistol 100 and a second type 12 -> none left by read-back";
        Toggle(C::Weapons, "weapon.hide", "Hide carried weapons", {"_HIDE_PED_WEAPONS"}, Hold::None,
               [](Ctx& c, Feature& f) {
                   if (f.on) A::_HIDE_PED_WEAPONS(c.ped, 2, true);
               });
        Toggle(C::Weapons, "weapon.keepdrop", "Keep weapons when dead", {"SET_PED_DROPS_WEAPONS_WHEN_DEAD"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_PED_DROPS_WEAPONS_WHEN_DEAD(c.ped, 0, !f.on); });
        // Some missions keep the weapon wheel, quick equip, aim and fire off on foot (DISABLE_CONTROL_ACTION every
        // frame); enabling them again each frame lets them through (VIctoryTrainer's toggle, GPL-3.0-or-later, written
        // again here). Never while the menu is open (the menu itself turns attack and aim off) or in a vehicle; nothing
        // to undo when it goes off. INPUT_AIM and INPUT_ATTACK are names scripts use in this build; the wheel and
        // quick-equip names are not confirmed (a name the game does not know does nothing).
        Toggle(C::Weapons, "weapon.allowinputs", "Allow restricted weapon controls", {"ENABLE_CONTROL_ACTION"}, Hold::Frame,
               [](Ctx& c, Feature& f) {
                   if (!f.on || c.menuOpen || c.inVehicle) return;
                   static const std::uint32_t kRestricted[] = {HashName32("INPUT_OPEN_WHEEL_MENU"), HashName32("INPUT_QUICK_EQUIP_ITEM"),
                                                               HashName32("INPUT_AIM"), HashName32("INPUT_ATTACK")};
                   for (std::uint32_t action : kRestricted) A::ENABLE_CONTROL_ACTION(0, action, false);
               }).guess = true;
        {
            Feature& f = Toggle(C::Weapons, "weapon.oneshot", "One-shot kills (what you shoot at)",
                                {"IS_PED_SHOOTING", "GET_PLAYER_INDEX", "GET_ENTITY_PLAYER_IS_FREE_AIMING_AT", "IS_ENTITY_A_PED", "SET_ENTITY_HEALTH",
                                 "VI_PED_HAS_HEALTH_COMPONENT"},
                                Hold::Frame, [this](Ctx&, Feature& self) { LogShotToggle("one-shot kills", self, oneShotHits_); });
            f.tick = [this](Ctx& c, Feature&) {
                const Ref t = ShotTarget(c);
                if (!Valid(t) || !A::IS_ENTITY_A_PED(t) || !PedTakes("VI_PED_HAS_HEALTH_COMPONENT", t)) return;
                A::SET_ENTITY_HEALTH(t, 0, c.ped, false, false);  // health 0, the player as the source
                LogShot("one-shot kill", oneShotHits_, t);
            };
            f.guess = true;  // ViceHook's arguments (source = the player, both flags false), not checked in this trainer
        }
        {
            Feature& f = Toggle(C::Weapons, "weapon.explosive", "Explosive bullets (what you shoot at)",
                                {"IS_PED_SHOOTING", "GET_PLAYER_INDEX", "GET_ENTITY_PLAYER_IS_FREE_AIMING_AT", "GET_ENTITY_COORDS", "ADD_EXPLOSION"},
                                Hold::Frame, [this](Ctx&, Feature& self) { LogShotToggle("explosive bullets", self, explosiveHits_); });
            f.tick = [this](Ctx& c, Feature&) {
                const Ref t = ShotTarget(c);
                if (!Valid(t)) return;
                A::ADD_EXPLOSION(A::GET_ENTITY_COORDS(t, false), 2, 1.0f, true, false, 0.5f);
                LogShot("explosive bullet", explosiveHits_, t);
            };
            f.guess = true;  // explosion type 2 (ViceHook's); what each type is in GTA VI is not known
        }

        // ============================================================ VEHICLE
        Action(C::Vehicle, "veh.repair", "Repair",
               {"SET_VEHICLE_FIXED", "SET_VEHICLE_ENGINE_HEALTH", "SET_VEHICLE_BODY_HEALTH", "SET_VEHICLE_PETROL_TANK_HEALTH"},
               [](Ctx& c, Feature&) {
                   if (!c.inVehicle) return;
                   A::SET_VEHICLE_FIXED(c.veh);
                   // VI healths are 0..1, not GTA V's 0..1000: an untouched vehicle read 1 / 1 / 1 in game (run 25).
                   A::SET_VEHICLE_ENGINE_HEALTH(c.veh, 1.0f);
                   A::SET_VEHICLE_BODY_HEALTH(c.veh, 1.0f);
                   A::SET_VEHICLE_PETROL_TANK_HEALTH(c.veh, 1.0f);
               });
        Action(C::Vehicle, "veh.clean", "Wash", {"SET_VEHICLE_DIRT_LEVEL"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::SET_VEHICLE_DIRT_LEVEL(c.veh, 0.0f);
        });
        Toggle(C::Vehicle, "veh.god", "Indestructible",
               {"SET_ENTITY_INVINCIBLE", "SET_VEHICLE_STRONG", "SET_VEHICLE_TYRES_CAN_BURST", "SET_VEHICLE_CAN_BE_VISIBLY_DAMAGED"},
               Hold::Interval, [](Ctx& c, Feature& f) {
                   if (!c.inVehicle) return;
                   A::SET_ENTITY_INVINCIBLE(c.veh, f.on);
                   A::SET_VEHICLE_STRONG(c.veh, f.on);
                   A::SET_VEHICLE_TYRES_CAN_BURST(c.veh, !f.on);
                   A::SET_VEHICLE_CAN_BE_VISIBLY_DAMAGED(c.veh, !f.on);
               });
        Toggle(C::Vehicle, "veh.autorepair", "Auto repair", {"SET_VEHICLE_FIXED", "GET_VEHICLE_ENGINE_HEALTH", "GET_VEHICLE_BODY_HEALTH"},
               Hold::Interval, [](Ctx& c, Feature& f) {
                   if (!f.on || !c.inVehicle) return;
                   if (A::GET_VEHICLE_ENGINE_HEALTH(c.veh) < 900.0f || A::GET_VEHICLE_BODY_HEALTH(c.veh) < 900.0f) A::SET_VEHICLE_FIXED(c.veh);
               });
        Toggle(C::Vehicle, "veh.engine", "Engine running", {"SET_VEHICLE_ENGINE_ON"}, Hold::None, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_VEHICLE_ENGINE_ON(c.veh, f.on, true, false);
        });
        Float(C::Vehicle, "veh.boostspeed", "Boost speed (m/s)", {}, 40.0f, 5.0f, 150.0f, 5.0f, [](Ctx&, Feature&) {});
        Action(C::Vehicle, "veh.boost", "Boost", {"SET_VEHICLE_FORWARD_SPEED"}, [this](Ctx& c, Feature&) {
            Feature* s = Find("veh.boostspeed");
            if (c.inVehicle) A::SET_VEHICLE_FORWARD_SPEED(c.veh, s ? s->f : 40.0f, false);
        });
        Action(C::Vehicle, "veh.stop", "Stop dead", {"SET_VEHICLE_FORWARD_SPEED"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::SET_VEHICLE_FORWARD_SPEED(c.veh, 0.0f, false);
        });
        Action(C::Vehicle, "veh.flip", "Set on wheels", {"SET_VEHICLE_ON_GROUND_PROPERLY"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::SET_VEHICLE_ON_GROUND_PROPERLY(c.veh, true, 0, false);
        });
        ChoiceList(C::Vehicle, "veh.lights", "Lights", {"SET_VEHICLE_LIGHTS"}, {"Normal", "Off", "On", "On (3)"},
                   [](Ctx& c, Feature& f) {
                       if (c.inVehicle) A::SET_VEHICLE_LIGHTS(c.veh, f.i);
                   });
        ChoiceList(C::Vehicle, "veh.locks", "Door locks", {"SET_VEHICLE_DOORS_LOCKED"},
                   {"None", "Unlocked", "Locked", "Locked for player", "Locked (player inside)"}, [](Ctx& c, Feature& f) {
                       if (c.inVehicle) A::SET_VEHICLE_DOORS_LOCKED(c.veh, f.i);
                   });
        Action(C::Vehicle, "veh.opendoors", "Open all doors", {"SET_VEHICLE_DOOR_OPEN"}, [](Ctx& c, Feature&) {
            if (!c.inVehicle) return;
            for (int d = 0; d < 6; ++d) A::SET_VEHICLE_DOOR_OPEN(c.veh, d, false, true);
        });
        Action(C::Vehicle, "veh.closedoors", "Close all doors", {"SET_VEHICLE_DOORS_SHUT"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::SET_VEHICLE_DOORS_SHUT(c.veh, true);
        });
        Toggle(C::Vehicle, "veh.seatbelt", "Never fall off or fly out", {"SET_PED_CAN_BE_KNOCKED_OFF_VEHICLE"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_PED_CAN_BE_KNOCKED_OFF_VEHICLE(c.ped, f.on ? 1 : 0); });
        Toggle(C::Vehicle, "veh.nogravity", "No gravity", {"SET_VEHICLE_GRAVITY"}, Hold::Interval, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_VEHICLE_GRAVITY(c.veh, !f.on);
        });
        Toggle(C::Vehicle, "veh.invisible", "Invisible vehicle", {"SET_ENTITY_VISIBLE"}, Hold::Interval, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_ENTITY_VISIBLE(c.veh, !f.on);
        });
        Action(C::Vehicle, "veh.bursttyres", "Burst tyres", {"SET_VEHICLE_TYRE_BURST"}, [](Ctx& c, Feature&) {
            if (!c.inVehicle) return;
            for (int t = 0; t < 8; ++t) A::SET_VEHICLE_TYRE_BURST(c.veh, t, true, 1000.0f);
        });
        Action(C::Vehicle, "veh.warpnearest", "Enter nearest vehicle", {"SET_PED_INTO_VEHICLE", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   if (c.inVehicle) {  // see StepSeat: moving from one vehicle into another stopped the game
                       Log("trainer: get out of this vehicle first");
                       return;
                   }
                   auto v = Nearby(c, SHVI_ENTITY_VEHICLE, 80.0f, true);
                   if (!v.empty()) A::SET_PED_INTO_VEHICLE(c.ped, v.front(), -1);
               });
        Action(C::Vehicle, "veh.explode", "Explode", {"EXPLODE_VEHICLE"}, [none](Ctx& c, Feature&) {
            if (c.inVehicle) A::EXPLODE_VEHICLE(c.veh, true, false, none);
        });
        Action(C::Vehicle, "veh.delete", "Delete", {"DELETE_VEHICLE", "SET_ENTITY_AS_MISSION_ENTITY"}, [](Ctx& c, Feature&) {
            if (!c.inVehicle) return;
            Ref v = c.veh;
            A::SET_ENTITY_AS_MISSION_ENTITY(v, true, true);
            A::DELETE_VEHICLE(shvi_p2u(&v));  // takes the address of the script's reference and clears it
        }).guess = true;  // the by-reference argument is assumed to be a pointer to the 16-byte reference

        Toggle(C::Vehicle, "veh.handbrake", "Handbrake", {"SET_VEHICLE_HANDBRAKE"}, Hold::Interval, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_VEHICLE_HANDBRAKE(c.veh, f.on);
        });
        Toggle(C::Vehicle, "veh.interiorlight", "Interior light", {"SET_VEHICLE_INTERIORLIGHT"}, Hold::None, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_VEHICLE_INTERIORLIGHT(c.veh, f.on);
        });
        Toggle(C::Vehicle, "veh.fullbeam", "Full beam", {"SET_VEHICLE_FULLBEAM"}, Hold::None, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_VEHICLE_FULLBEAM(c.veh, f.on);
        });
        Toggle(C::Vehicle, "veh.hazards", "Hazard lights", {"SET_VEHICLE_INDICATOR_LIGHTS"}, Hold::None, [](Ctx& c, Feature& f) {
            if (!c.inVehicle) return;
            A::SET_VEHICLE_INDICATOR_LIGHTS(c.veh, false, f.on);
            A::SET_VEHICLE_INDICATOR_LIGHTS(c.veh, true, f.on);
        });
        Toggle(C::Vehicle, "veh.alarm", "Alarm", {"SET_VEHICLE_ALARM"}, Hold::None, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_VEHICLE_ALARM(c.veh, f.on);
        });
        Toggle(C::Vehicle, "veh.burnout", "Burnout", {"SET_VEHICLE_BURNOUT"}, Hold::Interval, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_VEHICLE_BURNOUT(c.veh, f.on);
        });
        Action(C::Vehicle, "veh.fixtyres", "Fix tyres", {"SET_VEHICLE_TYRE_FIXED"}, [](Ctx& c, Feature&) {
            if (!c.inVehicle) return;
            for (int t = 0; t < 8; ++t) A::SET_VEHICLE_TYRE_FIXED(c.veh, t);
        });
        Action(C::Vehicle, "veh.breakdoors", "Break off doors", {"SET_VEHICLE_DOOR_BROKEN"}, [](Ctx& c, Feature&) {
            if (!c.inVehicle) return;
            for (int d = 0; d < 6; ++d) A::SET_VEHICLE_DOOR_BROKEN(c.veh, d, false);
        });
        // The game's power cheat. ViceHook (MIT) sets it every frame and saw it work in game on 2026-11-30, with these
        // multipliers; StepEnginePower holds it the same way (this row used to set it once, never checked). x1 sets the
        // car back once.
        ChoiceList(C::Vehicle, "veh.power", "Engine power", {"SET_VEHICLE_CHEAT_POWER_INCREASE"}, {"x1 (normal)", "x2", "x5", "x10", "x25", "x50"},
                   [](Ctx& c, Feature& f) {
                       if (c.inVehicle) A::SET_VEHICLE_CHEAT_POWER_INCREASE(c.veh, EnginePower(f.i));
                       char b[96];
                       std::snprintf(b, sizeof(b), "trainer: engine power x%.0f%s", EnginePower(f.i),
                                     f.i > 0 ? ", held every frame while you drive" : "");
                       Log(b);
                   });
        Float(C::Vehicle, "veh.maxspeed", "Top speed limit (m/s)", {"SET_VEHICLE_MAX_SPEED"}, 80.0f, 5.0f, 300.0f, 5.0f,
              [](Ctx& c, Feature& f) {
                  if (c.inVehicle) A::SET_VEHICLE_MAX_SPEED(c.veh, f.f);
              });
        Float(C::Vehicle, "veh.steerbias", "Steering bias", {"SET_VEHICLE_STEER_BIAS"}, 0.0f, -1.0f, 1.0f, 0.1f,
              [](Ctx& c, Feature& f) {
                  if (c.inVehicle) A::SET_VEHICLE_STEER_BIAS(c.veh, f.f);
              });
        Action(C::Vehicle, "veh.own", "Mark as owned, not stolen", {"SET_VEHICLE_HAS_BEEN_OWNED_BY_PLAYER", "SET_VEHICLE_IS_STOLEN"},
               [](Ctx& c, Feature&) {
                   if (!c.inVehicle) return;
                   A::SET_VEHICLE_HAS_BEEN_OWNED_BY_PLAYER(c.veh, true);
                   A::SET_VEHICLE_IS_STOLEN(c.veh, false);
               });
        // The car's items and paint, through the core's VI_VEHICLE_* functions (src/games/gta6/vi_vehicle_items.h): the
        // tracker is an item the game fits to the car (key joaat("advanced_tracker"), slot joaat("tracker"), read in the
        // running game on 2026-12-04); the paint is the body's paint extension. The core binds them only when the game
        // code matches build 1794606036. Not tried in game yet: experimental through their confidence.
        Action(C::Vehicle, "veh.trackerlist", "Log this car's items (look for the tracker)", {"VI_VEHICLE_ITEMS_LOG", "VI_VEHICLE_TRACKER_COUNT"},
               [this](Ctx& c, Feature&) {
                   if (!c.inVehicle) {
                       Notify("Get in the car first.");
                       return;
                   }
                   const std::int32_t items = VehicleCount("VI_VEHICLE_ITEMS_LOG", c.veh);
                   const std::int32_t trackers = VehicleCount("VI_VEHICLE_TRACKER_COUNT", c.veh);
                   if (items < 0) Notify(std::string("Car items: ") + VehicleItemsError(items) + ".");
                   else Notify(std::to_string(items) + " items listed in shvi.log, " + std::to_string(trackers < 0 ? 0 : trackers) + " tracker(s).");
               });
        Action(C::Vehicle, "veh.removetracker", "Remove tracker", {"VI_VEHICLE_TRACKER_COUNT", "VI_VEHICLE_REMOVE_TRACKERS"},
               [this](Ctx& c, Feature&) { RemoveTracker(c); });
        ChoiceList(C::Vehicle, "veh.paintprimary", "Primary colour", {"VI_VEHICLE_SET_PAINT"}, PaintOptions(), [](Ctx&, Feature&) {});
        ChoiceList(C::Vehicle, "veh.paintsecondary", "Secondary colour", {"VI_VEHICLE_SET_PAINT"}, PaintOptions(), [](Ctx&, Feature&) {});
        Action(C::Vehicle, "veh.paint", "Apply paint", {"VI_VEHICLE_GET_PAINT", "VI_VEHICLE_SET_PAINT"},
               [this](Ctx& c, Feature&) { ApplyPaint(c); });
        auto& registration = Action(C::Vehicle, "veh.jasonpersonal", "Replace Jason's personal vehicle",
               {"GET_VEHICLE_PED_IS_USING", "VI_GET_PLAYER_CHARACTER_HASH", "GET_PLAYER_INDEX",
                "DECOR_GET_INT", "DOES_ENTITY_EXIST",
                "VI_GET_JASON_VEHICLE_ITEM_SERIAL", "VI_GET_JASON_VEHICLE_SERVICE"}, [this](Ctx& c, Feature&) {
                   if (!c.inVehicle) { Notify("Enter the vehicle you want to register as Jason."); return; }
                   if (Valid(registrationVehicle_)) return;
                   registrationVehicle_ = c.veh;
                   registrationStart_ = c.nowMs;
                   registrationSerial_ = 0;
                   registrationSent_ = false;
                   registrationFinalized_ = false;
                   Notify("Checking Jason's personal vehicle...");
                   StepRegistration();
               });
        registration.scriptCall = true;
        registration.checked = "Uses the main story vehicle service and confirms Jason's registered serial.";
        Action(C::Vehicle, "veh.launch", "Launch upwards", {"SET_ENTITY_VELOCITY"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::SET_ENTITY_VELOCITY(c.veh, V(0, 0, 25.0f));
        });
        Action(C::Vehicle, "veh.extinguish", "Put out fire on vehicle", {"STOP_ENTITY_FIRE"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::STOP_ENTITY_FIRE(c.veh, false, true);
        });
        // From gta6master (see NOTICE): the handler (0x04A90D90 -> 0x05929C50 -> 0x05929CE0) sets each of the engine's
        // resource units to capacity * ratio, fuel and charge alike. No getter is known: nothing is read back.
        Action(C::Vehicle, "veh.refuel", "Refuel / recharge", {"_0x27AF2B2CB362AC7B"}, [](Ctx& c, Feature&) {
            if (!c.inVehicle) { Log("trainer: refuel: get in a vehicle first"); return; }
            AU::_0x27AF2B2CB362AC7B(c.veh, 1.0f);
            char b[160];
            std::snprintf(b, sizeof(b), "trainer: refuel: vehicle %llX:%llX set to its full fuel or charge (no getter to read it back)",
                          static_cast<unsigned long long>(c.veh.lo), static_cast<unsigned long long>(c.veh.hi));
            Log(b);
        });
        // The same call on every interval while the player is in a vehicle; logged once per vehicle.
        Toggle(C::Vehicle, "veh.keepfuel", "Keep fuel / charge full", {"_0x27AF2B2CB362AC7B"}, Hold::Interval,
               [this](Ctx& c, Feature& f) {
                   if (!f.on) { fuelVehicle_ = Ref{}; return; }
                   if (!c.inVehicle) return;
                   AU::_0x27AF2B2CB362AC7B(c.veh, 1.0f);
                   if (Same(fuelVehicle_, c.veh)) return;
                   fuelVehicle_ = c.veh;
                   char b[160];
                   std::snprintf(b, sizeof(b), "trainer: keep fuel full: vehicle %llX:%llX kept at its full fuel or charge",
                                 static_cast<unsigned long long>(c.veh.lo), static_cast<unsigned long long>(c.veh.hi));
                   Log(b);
               });
        Toggle(C::Vehicle, "veh.bulletprooftyres", "Bulletproof tyres", {"SET_VEHICLE_TYRES_CAN_BURST", "GET_VEHICLE_TYRES_CAN_BURST", "DOES_ENTITY_EXIST"},
               Hold::Interval, [this](Ctx& c, Feature& f) { HoldTyres(c, f); });
        // Stepped from Tick (StepNitro): putting the original part back goes on after the switch is off.
        Toggle(C::Vehicle, "veh.nitro", "Nitro kit, kept full (fits a part)",
               {"_0xF8D9720AB9633C40", "_0xBAF45734DD937C4E", "SET_NEXT_DESIRED_MOVE_STATE", "DOES_ENTITY_EXIST"}, Hold::None,
               [this](Ctx& c, Feature& f) {
                   if (!f.on) { RestoreNitro("switched off", c.nowMs); return; }
                   nitroWarned_ = false;
                   if (!c.inVehicle) Notify("Nitro kit: waiting for you to get in a vehicle.");
                   StepNitro(c.nowMs);
               })
            .risk = "Fits a real part: if the game saves the vehicle meanwhile, the kit can stay. Off puts the original back";

        // ============================================================ SPAWN
        // Creation is asynchronous in GTA VI (docs/NATIVEDB.md, section 7): the natives return a task, and
        // the entity shows up in its pool some frames later. Nothing here reads the task.
        Feature& model = ChoiceList(C::Spawn, "spawn.model", "Model (shvi\\trainer_models.txt)", {}, {"(list is empty)"}, [](Ctx&, Feature&) {});
        (void)model;
        Float(C::Spawn, "spawn.distance", "Distance ahead (m)", {}, 6.0f, 1.0f, 50.0f, 1.0f, [](Ctx&, Feature&) {});
        // Vehicles come from the game's own vehicle cheat (ScriptHook's VI_CHEAT_SPAWN_VEHICLE): it loads any
        // model and puts the vehicle next to the player a moment later. Script natives cannot create vehicles
        // in this build (kAsyncBlocked); SpawnVehicle keeps that experiment for SHVI_EXPERIMENTAL_VEHICLE=1.
        // VI_CHEAT_SPAWN_VEHICLE is a ScriptHook engine function, not a game native: it is not in the
        // confidence table, and CheatVehicle logs when the host does not provide it.
        const char* vehicleExperiment = std::getenv("SHVI_EXPERIMENTAL_VEHICLE");
        const bool experimentalVehicle = vehicleExperiment && !std::strcmp(vehicleExperiment, "1");
        Action(C::Spawn, "spawn.vehicle", "Spawn vehicle: listed model", {},
               [this, experimentalVehicle](Ctx& c, Feature&) {
                   if (experimentalVehicle) SpawnVehicle(c, SelectedModel());
                   else CheatVehicle(SelectedModel());
               });
        { Feature& vf = Action(C::Spawn, "spawn.vehiclecopy", "Spawn vehicle: same model as mine or nearest",
               {"GET_ENTITY_MODEL", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   Ref src = c.veh;
                   if (!c.inVehicle) {
                       auto v = Nearby(c, SHVI_ENTITY_VEHICLE, 100.0f, true);
                       if (!v.empty()) src = v.front();
                   }
                   if (Valid(src)) CheatVehicle(ModelOf(src));
                   else Log("trainer: no vehicle to copy");
               });
          (void)vf; }
        Action(C::Spawn, "spawn.collectvehicles", "Add nearby vehicle models to the list", {"GET_ENTITY_MODEL", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) { CollectVehicleModels(c); });
        { Feature& sf = Action(C::Spawn, "spawn.ped", "Spawn ped: listed model", {"GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR", "GET_ENTITY_HEADING"},
               [this](Ctx& c, Feature&) { SpawnPed(c, SelectedModel()); }); sf.scriptCall = true; sf.checked = kSpawnChecked; }
        { Feature& sf = Action(C::Spawn, "spawn.pedcopy", "Spawn ped: same model as nearest",
               {"GET_ENTITY_MODEL", "GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR", "GET_ENTITY_HEADING"},
               [this](Ctx& c, Feature&) {
                   auto v = Nearby(c, SHVI_ENTITY_PED, 100.0f, true);
                   if (!v.empty()) SpawnPed(c, ModelOf(v.front()));
                   else Log("trainer: no ped to copy");
               }); sf.scriptCall = true; sf.checked = kSpawnChecked; }
        // Story characters ("persistent characters") have synchronous natives: no Task, so none of the async
        // spawn problems. Flow as in shipped scripts: handle by character hash, force the spawn, take the ped.
        // The names are the guide's (RDR2-style) and unverified: experimental through their confidence.
        Choice(C::Spawn, "spawn.character", "Story character", {"_CREATE_PERSISTENT_CHARACTER"}, kCharacters, [](Ctx&, Feature&) {});
        Action(C::Spawn, "spawn.charspawn", "Spawn that story character here",
               {"_CREATE_PERSISTENT_CHARACTER", "_FORCE_SPAWN_PERSCHAR", "_GET_PERSCHAR_PED_INDEX", "_IS_PERSISTENT_CHARACTER_VALID",
                "SET_ENTITY_COORDS", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   std::uint32_t h = HashAt(kCharacters, Find("spawn.character")->i);
                   if (!h) { Log("trainer: no character selected"); return; }
                   char b[220];
                   Ref pc = A::_CREATE_PERSISTENT_CHARACTER(h);
                   bool valid = Valid(pc) && A::_IS_PERSISTENT_CHARACTER_VALID(pc);
                   std::snprintf(b, sizeof(b), "trainer: character 0x%08X -> handle %llX:%llX, valid %d", h, (unsigned long long)pc.lo,
                                 (unsigned long long)pc.hi, valid ? 1 : 0);
                   Log(b);
                   if (!valid) return;
                   Ref before = A::_GET_PERSCHAR_PED_INDEX(pc);
                   A::_FORCE_SPAWN_PERSCHAR(pc);
                   Ref ped = A::_GET_PERSCHAR_PED_INDEX(pc);
                   std::snprintf(b, sizeof(b), "trainer: character ped before the spawn %llX:%llX, after %llX:%llX", (unsigned long long)before.lo,
                                 (unsigned long long)before.hi, (unsigned long long)ped.lo, (unsigned long long)ped.hi);
                   Log(b);
                   lastCharacter_ = pc;
                   if (!Valid(ped)) return;
                   A::SET_ENTITY_COORDS(ped, Ahead(c), false, false, false, false, -1.0f);
                   lastSpawned_ = ped;
               });
        // A handle comes back only for characters whose definition is registered at that point of the game
        // (0x144FCD1C0); the others return zero. This lists which ones are, and whether they have a ped.
        Action(C::Spawn, "spawn.charlist", "Log which story characters are available",
               {"_CREATE_PERSISTENT_CHARACTER", "_GET_PERSCHAR_PED_INDEX", "_IS_PERSISTENT_CHARACTER_VALID"}, [this](Ctx&, Feature&) {
                   int ok = 0, n = 0;
                   for (const HashName& hn : kCharacters) {
                       ++n;
                       Ref pc = A::_CREATE_PERSISTENT_CHARACTER(hn.hash);
                       if (!Valid(pc)) continue;
                       ++ok;
                       Ref ped = A::_GET_PERSCHAR_PED_INDEX(pc);
                       char b[200];
                       std::snprintf(b, sizeof(b), "trainer: character %s (0x%08X): handle %llX:%llX valid %d, ped %s", hn.name, hn.hash,
                                     (unsigned long long)pc.lo, (unsigned long long)pc.hi, A::_IS_PERSISTENT_CHARACTER_VALID(pc) ? 1 : 0,
                                     Valid(ped) ? "exists" : "none");
                       Log(b);
                   }
                   char b[96];
                   std::snprintf(b, sizeof(b), "trainer: %d of %d story characters have a handle here", ok, n);
                   Log(b);
               });
        Action(C::Spawn, "spawn.charinfo", "Log the spawned character", {"_GET_PERSCHAR_PED_INDEX", "GET_ENTITY_COORDS", "GET_ENTITY_MODEL"},
               [this](Ctx& c, Feature&) {
                   char b[220];
                   Ref ped = Valid(lastCharacter_) ? A::_GET_PERSCHAR_PED_INDEX(lastCharacter_) : Ref{};
                   if (!Valid(ped)) { Log("trainer: character ped: none"); return; }
                   Vec3 q = A::GET_ENTITY_COORDS(ped, false), me = A::GET_ENTITY_COORDS(c.ped, false);
                   std::snprintf(b, sizeof(b), "trainer: character ped %llX:%llX model 0x%08X at %.1f %.1f %.1f, %.1f m from the player",
                                 (unsigned long long)ped.lo, (unsigned long long)ped.hi, A::GET_ENTITY_MODEL(ped), q.x, q.y, q.z,
                                 std::sqrt(Dist2(q, me)));
                   Log(b);
               });
        Action(C::Spawn, "spawn.charbring", "Bring the spawned character here", {"_GET_PERSCHAR_PED_INDEX", "SET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   Ref ped = Valid(lastCharacter_) ? A::_GET_PERSCHAR_PED_INDEX(lastCharacter_) : Ref{};
                   if (Valid(ped)) A::SET_ENTITY_COORDS(ped, Ahead(c), false, false, false, false, -1.0f);
               });
        Action(C::Spawn, "spawn.chardespawn", "Despawn the spawned character", {"_FORCE_DESPAWN_PERSCHAR"}, [this](Ctx&, Feature&) {
            if (Valid(lastCharacter_)) A::_FORCE_DESPAWN_PERSCHAR(lastCharacter_);
        });
        { Feature& sf = Action(C::Spawn, "spawn.clone", "Spawn ped: same model as player", {"GET_ENTITY_MODEL", "GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR", "GET_ENTITY_HEADING"},
               [this](Ctx& c, Feature&) { SpawnPed(c, ModelOf(c.ped)); }); sf.scriptCall = true; sf.checked = kSpawnChecked; }
        { Feature& sf = Action(C::Spawn, "spawn.object", "Spawn object: listed model", {"GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR"},
               [this](Ctx& c, Feature&) { SpawnObject(c, SelectedModel()); }); sf.scriptCall = true; sf.checked = kSpawnChecked; }
        { Feature& sf = Action(C::Spawn, "spawn.objectcopy", "Spawn object: same model as nearest", {"GET_ENTITY_MODEL", "GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR"},
               [this](Ctx& c, Feature&) {
                   auto v = Nearby(c, SHVI_ENTITY_OBJECT, 60.0f, true);
                   if (!v.empty()) SpawnObject(c, ModelOf(v.front()));
                   else Log("trainer: no object to copy");
               }); sf.scriptCall = true; sf.checked = kSpawnChecked; }
        Action(C::Spawn, "spawn.deletepeds", "Delete nearby peds", {"DELETE_PED", "SET_ENTITY_AS_MISSION_ENTITY", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            for (Ref p : Nearby(c, SHVI_ENTITY_PED, Find("world.radius")->f, true)) {
                A::SET_ENTITY_AS_MISSION_ENTITY(p, true, true);
                A::DELETE_PED(shvi_p2u(&p));
            }
        }).guess = true;
        Action(C::Spawn, "spawn.deletevehicles", "Delete nearby vehicles", {"DELETE_VEHICLE", "SET_ENTITY_AS_MISSION_ENTITY", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            for (Ref v : Nearby(c, SHVI_ENTITY_VEHICLE, Find("world.radius")->f, true)) {
                A::SET_ENTITY_AS_MISSION_ENTITY(v, true, true);
                A::DELETE_VEHICLE(shvi_p2u(&v));
            }
        }).guess = true;

        // ============================================================ TELEPORT
        Action(C::Teleport, "tp.waypoint", "To map waypoint", {"IS_WAYPOINT_ACTIVE", "_GET_WAYPOINT_COORDS", "SET_ENTITY_COORDS", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   if (!A::IS_WAYPOINT_ACTIVE()) { Log("trainer: no waypoint set"); return; }
                   // The name is a guide's, but the handler (0x1444BE440) reads the waypoint object of the same
                   // manager as IS_WAYPOINT_ACTIVE (0x1474FC268, +0x08) and gives (0, 0, 0) when it holds none.
                   Vec3 w = A::_GET_WAYPOINT_COORDS();
                   Vec3 me = A::GET_ENTITY_COORDS(c.Target(), true);
                   char b[128];
                   std::snprintf(b, sizeof(b), "trainer: waypoint read as (%g, %g, %g)", w.x, w.y, w.z);
                   Log(b);
                   if (w.x == 0.0f && w.y == 0.0f) { Log("trainer: the waypoint has no position yet"); return; }
                   const Vec3 to = V(w.x, w.y, w.z != 0.0f ? w.z : me.z);
                   // Moving the player straight across the map crashed the game (30/11, 16:51): the game's own
                   // teleport, which its scripts use, is asked first; the direct move stays for builds without it.
                   if (!EngineTeleport(c, to)) MoveTo(c, to);
               });
        Action(C::Teleport, "tp.clearwaypoint", "Remove map waypoint", {"SET_WAYPOINT_OFF"}, [](Ctx&, Feature&) { A::SET_WAYPOINT_OFF(); });
        Float(C::Teleport, "tp.step", "Step (m)", {}, 5.0f, 1.0f, 500.0f, 1.0f, [](Ctx&, Feature&) {});
        Action(C::Teleport, "tp.forward", "Step forward", {"GET_ENTITY_FORWARD_VECTOR", "GET_ENTITY_COORDS", "SET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   float d = Find("tp.step")->f;
                   MoveTo(c, Add(A::GET_ENTITY_COORDS(c.Target(), true), Mul(A::GET_ENTITY_FORWARD_VECTOR(c.Target()), d)));
               });
        Action(C::Teleport, "tp.up", "Step up", {"GET_ENTITY_COORDS", "SET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            MoveTo(c, Add(A::GET_ENTITY_COORDS(c.Target(), true), V(0, 0, Find("tp.step")->f)));
        });
        Action(C::Teleport, "tp.down", "Step down", {"GET_ENTITY_COORDS", "SET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            MoveTo(c, Add(A::GET_ENTITY_COORDS(c.Target(), true), V(0, 0, -Find("tp.step")->f)));
        });
        Int(C::Teleport, "tp.slot", "Slot", {}, 1, 1, kSlots, 1, [](Ctx&, Feature&) {});
        Action(C::Teleport, "tp.save", "Save position to slot", {"GET_ENTITY_COORDS", "GET_ENTITY_HEADING"}, [this](Ctx& c, Feature&) {
            Slot& s = slots_[Find("tp.slot")->i - 1];
            s.pos = A::GET_ENTITY_COORDS(c.Target(), true);
            s.heading = A::GET_ENTITY_HEADING(c.Target());
            s.used = true;
        });
        Action(C::Teleport, "tp.load", "Go to slot", {"SET_ENTITY_COORDS", "SET_ENTITY_HEADING"}, [this](Ctx& c, Feature&) {
            const Slot& s = slots_[Find("tp.slot")->i - 1];
            if (!s.used) { Log("trainer: slot is empty"); return; }
            MoveTo(c, s.pos);
            A::SET_ENTITY_HEADING(c.Target(), s.heading);
        });
        Float(C::Teleport, "tp.x", "X", {}, 0.0f, -20000.0f, 20000.0f, 10.0f, [](Ctx&, Feature&) {});
        Float(C::Teleport, "tp.y", "Y", {}, 0.0f, -20000.0f, 20000.0f, 10.0f, [](Ctx&, Feature&) {});
        Float(C::Teleport, "tp.z", "Z", {}, 50.0f, -500.0f, 5000.0f, 5.0f, [](Ctx&, Feature&) {});
        Action(C::Teleport, "tp.go", "Go to X Y Z", {"SET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            MoveTo(c, V(Find("tp.x")->f, Find("tp.y")->f, Find("tp.z")->f));
        });
        Action(C::Teleport, "tp.fill", "Copy current position to X Y Z", {"GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            Vec3 p = A::GET_ENTITY_COORDS(c.Target(), true);
            Find("tp.x")->f = p.x; Find("tp.y")->f = p.y; Find("tp.z")->f = p.z;
        });
        Action(C::Teleport, "tp.streamed", "Go to X Y Z (engine teleport, loads the area)", {"START_PLAYER_TELEPORT", "GET_PLAYER_INDEX", "GET_ENTITY_HEADING"},
               [this](Ctx& c, Feature&) {
                   A::START_PLAYER_TELEPORT(A::GET_PLAYER_INDEX(), V(Find("tp.x")->f, Find("tp.y")->f, Find("tp.z")->f),
                                            A::GET_ENTITY_HEADING(c.ped), false, false, false, false, false, false);
               }).guess = true;  // six flags, their meaning is not known; all false
        Action(C::Teleport, "tp.streamedstop", "Cancel engine teleport", {"STOP_PLAYER_TELEPORT"}, [](Ctx&, Feature&) { A::STOP_PLAYER_TELEPORT(); });
        Float(C::Teleport, "tp.heading", "Heading (degrees)", {"SET_ENTITY_HEADING"}, 0.0f, 0.0f, 359.0f, 15.0f,
              [](Ctx& c, Feature& f) { A::SET_ENTITY_HEADING(c.Target(), f.f * kDegToRad); });  // radians on both sides: the getter is atan2 folded into [0, 2pi) (0x142084FA0), the setter wraps with pi and 2pi (0x143C27550)
        Toggle(C::Teleport, "tp.noclip", "No-clip (walk direction, frozen)", {"FREEZE_ENTITY_POSITION", "SET_ENTITY_COORDS", "GET_ENTITY_COORDS", "GET_GAMEPLAY_CAM_ROT"},
               Hold::Frame, [this](Ctx& c, Feature& f) {
                   Ref t = c.Target();
                   A::FREEZE_ENTITY_POSITION(t, f.on);
                   if (!f.on) return;
                   // glide along the camera direction at `tp.step` metres per second
                   Vec3 rot = A::GET_GAMEPLAY_CAM_ROT(2);
                   float yaw = rot.z * 0.0174532925f, pitch = rot.x * 0.0174532925f;
                   Vec3 dir = V(-std::sin(yaw) * std::cos(pitch), std::cos(yaw) * std::cos(pitch), std::sin(pitch));
                   MoveTo(c, Add(A::GET_ENTITY_COORDS(t, true), Mul(dir, Find("tp.step")->f * c.dt * noclipInput_)));
               })
            .guess = true;  // camera rotation order 2 and the Euler convention are GTA V's

        // ============================================================ TIME
        Int(C::Time, "time.hour", "Hour", {"SET_CLOCK_TIME", "GET_CLOCK_MINUTES"}, 12, 0, 23, 1,
            [](Ctx&, Feature& f) { A::SET_CLOCK_TIME(f.i, A::GET_CLOCK_MINUTES(), 0, false); });
        Int(C::Time, "time.minute", "Minute", {"SET_CLOCK_TIME", "GET_CLOCK_HOURS"}, 0, 0, 59, 5,
            [](Ctx&, Feature& f) { A::SET_CLOCK_TIME(A::GET_CLOCK_HOURS(), f.i, 0, false); });
        Action(C::Time, "time.plus1", "Forward one hour", {"ADD_TO_CLOCK_TIME"}, [](Ctx&, Feature&) { A::ADD_TO_CLOCK_TIME(1, 0, 0); });
        Action(C::Time, "time.minus1", "Back one hour", {"SET_CLOCK_TIME", "GET_CLOCK_HOURS", "GET_CLOCK_MINUTES"}, [](Ctx&, Feature&) {
            A::SET_CLOCK_TIME((A::GET_CLOCK_HOURS() + 23) % 24, A::GET_CLOCK_MINUTES(), 0, false);
        });
        ChoiceList(C::Time, "time.preset", "Preset", {"SET_CLOCK_TIME"}, {"Dawn 06:00", "Morning 09:00", "Noon 12:00", "Afternoon 16:00", "Dusk 19:30", "Midnight 00:00"},
                   [](Ctx&, Feature& f) {
                       static const int hm[][2] = {{6, 0}, {9, 0}, {12, 0}, {16, 0}, {19, 30}, {0, 0}};
                       A::SET_CLOCK_TIME(hm[f.i][0], hm[f.i][1], 0, false);
                   });
        Toggle(C::Time, "time.pause", "Freeze clock", {"PAUSE_CLOCK"}, Hold::Interval,
               [](Ctx&, Feature& f) { A::PAUSE_CLOCK(f.on, false); });
        Float(C::Time, "time.scale", "Game speed", {"SET_TIME_SCALE"}, 1.0f, 0.05f, 1.0f, 0.05f,
              [](Ctx&, Feature& f) { A::SET_TIME_SCALE(f.f); });
        Toggle(C::Time, "time.holdscale", "Hold game speed", {"SET_TIME_SCALE"}, Hold::Frame, [this](Ctx&, Feature& f) {
            A::SET_TIME_SCALE(f.on ? Find("time.scale")->f : 1.0f);
        });
        Toggle(C::Time, "time.sync", "Follow system clock", {"SET_CLOCK_TIME"}, Hold::Interval, [](Ctx&, Feature& f) {
            if (!f.on) return;
            std::time_t t = std::time(nullptr);
            std::tm lt{};
#if defined(_WIN32)
            localtime_s(&lt, &t);
#else
            localtime_r(&t, &lt);
#endif
            A::SET_CLOCK_TIME(lt.tm_hour, lt.tm_min, lt.tm_sec, false);
        });

        // ============================================================ WEATHER
        Choice(C::Weather, "weather.type", "Weather", {"SET_WEATHER_TYPE"}, kWeatherTypes, [](Ctx&, Feature& f) {
            // (hash, bool, bool, bool, transition seconds, bool, bool). (h, 1, 1, 0, 0, 0, 1) is the form scripts use most
            // (34 of 55 literal call sites); the earlier (1, 0, 1, 0, 0, 0) had no readable effect in game (run 33).
            std::uint32_t h = HashAt(kWeatherTypes, f.i);
            if (h) A::SET_WEATHER_TYPE(h, true, true, false, 0.0f, false, true);
        }).checked = "2026-11-26: each type gives its own weather read-back (SUNNY 0x57F53C65, OVERCAST 0x5EBC0DF0, FOG 0x9033FF87)";
        // The getter reports a different hash than the one set (above): it names the weather the game resolves to.
        Toggle(C::Weather, "weather.hold", "Hold selected weather", {"SET_WEATHER_TYPE"}, Hold::Interval, [this](Ctx&, Feature& f) {
            std::uint32_t h = HashAt(kWeatherTypes, Find("weather.type")->i);
            if (f.on && h) A::SET_WEATHER_TYPE(h, true, true, false, 0.0f, false, true);
        }).checked = "2026-11-26: same call as Weather, re-applied";
        Action(C::Weather, "weather.random", "Random weather", {"SET_RANDOM_WEATHER_TYPE"}, [](Ctx&, Feature&) { A::SET_RANDOM_WEATHER_TYPE(false, false); });
        Action(C::Weather, "weather.clear", "Clear weather override", {"CLEAR_OVERRIDE_WEATHER", "CLEAR_WEATHER_TYPE_PERSIST"}, [](Ctx&, Feature&) {
            A::CLEAR_OVERRIDE_WEATHER();
            A::CLEAR_WEATHER_TYPE_PERSIST();
        });
        Float(C::Weather, "weather.rain", "Rain level", {"SET_RAIN"}, 0.0f, 0.0f, 1.0f, 0.1f, [](Ctx&, Feature& f) { A::SET_RAIN(f.f); }).guess = true;  // no readable effect in game: GET_RAIN_LEVEL stayed 0 for 36 s (runs 33, 52)
        Float(C::Weather, "weather.wind", "Wind speed", {"SET_WIND_SPEED"}, 0.0f, 0.0f, 12.0f, 0.5f, [](Ctx&, Feature& f) { A::SET_WIND_SPEED(f.f); }).guess = true;  // no readable effect in game: GET_WIND_SPEED kept its own slow drift (runs 33, 52)
        Float(C::Weather, "weather.winddir", "Wind direction", {"SET_WIND_DIRECTION"}, 0.0f, 0.0f, 6.28f, 0.2f, [](Ctx&, Feature& f) { A::SET_WIND_DIRECTION(f.f); });

        // ============================================================ WORLD
        Float(C::World, "world.traffic", "Traffic density", {}, 1.0f, 0.0f, 3.0f, 0.1f, [](Ctx&, Feature&) {});
        Toggle(C::World, "world.holdtraffic", "Apply traffic density",
               {"SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME", "SET_RANDOM_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME", "SET_PARKED_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME"},
               Hold::Frame, [this](Ctx&, Feature& f) {
                   if (!f.on) return;
                   float d = Find("world.traffic")->f;
                   A::SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME(d);
                   A::SET_RANDOM_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME(d);
                   A::SET_PARKED_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME(d);
               });
        Float(C::World, "world.peds", "Pedestrian density", {}, 1.0f, 0.0f, 3.0f, 0.1f, [](Ctx&, Feature&) {});
        Toggle(C::World, "world.holdpeds", "Apply pedestrian density",
               {"SET_PED_DENSITY_MULTIPLIER_THIS_FRAME", "SET_SCENARIO_PED_DENSITY_MULTIPLIER_THIS_FRAME"}, Hold::Frame,
               [this](Ctx&, Feature& f) {
                   if (!f.on) return;
                   float d = Find("world.peds")->f;
                   A::SET_PED_DENSITY_MULTIPLIER_THIS_FRAME(d);
                   A::SET_SCENARIO_PED_DENSITY_MULTIPLIER_THIS_FRAME(d);
               });
        Toggle(C::World, "world.flee", "Everyone flees from player", {"SET_ALL_RANDOM_PEDS_FLEE_THIS_FRAME"}, Hold::Frame,
               [](Ctx& c, Feature& f) {
                   if (f.on) A::SET_ALL_RANDOM_PEDS_FLEE_THIS_FRAME(c.ped);
               });
        Toggle(C::World, "world.holdambient", "Apply pedestrian density to ambient peds too", {"_SET_AMBIENT_PED_DENSITY_MULTIPLIER_THIS_FRAME"}, Hold::Frame,
               [this](Ctx&, Feature& f) {
                   if (f.on) A::_SET_AMBIENT_PED_DENSITY_MULTIPLIER_THIS_FRAME(Find("world.peds")->f);
               });
        Float(C::World, "world.radius", "Radius (m)", {}, 30.0f, 5.0f, 300.0f, 5.0f, [](Ctx&, Feature&) {});
        Action(C::World, "world.cleararea", "Clear area", {"CLEAR_AREA", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            // The last argument is a bit mask of what to clear (0x145A9A300 hands it to the query): 0 clears nothing
            // (runs 33, 52). 0x0B5C0583 is the mask shipped scripts pass most often (44 of 150 literal call sites).
            A::CLEAR_AREA(A::GET_ENTITY_COORDS(c.ped, true), Find("world.radius")->f, 0x0B5C0583);
        });  // confirmed in game with this mask (run 54: 4 vehicles within 80 m -> 0); what each bit clears is not known
        // SET_ENTITY_HEALTH faulted on one nearby ped and the game froze (2026-12-04): peds without the component it
        // reads are left alone.
        Action(C::World, "world.killpeds", "Kill nearby pedestrians", {"SET_ENTITY_HEALTH", "GET_ENTITY_COORDS", "VI_PED_HAS_HEALTH_COMPONENT"},
               [this, none](Ctx& c, Feature&) {
                   int killed = 0, skipped = 0;
                   for (const Ref& p : Nearby(c, SHVI_ENTITY_PED, Find("world.radius")->f, true)) {
                       if (!PedTakes("VI_PED_HAS_HEALTH_COMPONENT", p)) {
                           ++skipped;
                           continue;
                       }
                       A::SET_ENTITY_HEALTH(p, 0, none, false, false);
                       ++killed;
                   }
                   char b[160];
                   std::snprintf(b, sizeof(b), "trainer: kill nearby pedestrians: %d killed, %d left alone (the game would fault on them)",
                                 killed, skipped);
                   Log(b);
               });
        // There is no native for the player's balance. SET_PED_MONEY sets the cash a ped carries (a u16 on a ped
        // component, so at most 65535): the idea is to rob or kill the ped and collect it. It faulted on 22 of 34 peds and
        // the game froze (2026-11-29): the peds without that component are now left alone.
        Int(C::World, "world.pedcash", "Cash to put on nearby peds", {}, 65000, 1000, 65000, 1000, [](Ctx&, Feature&) {});
        Action(C::World, "world.givepedcash", "Put cash on nearby pedestrians", {"SET_PED_MONEY", "GET_ENTITY_COORDS", "VI_PED_HAS_MONEY_COMPONENT"},
               [this](Ctx& c, Feature&) {
                   int n = 0, skipped = 0;
                   for (const Ref& p : Nearby(c, SHVI_ENTITY_PED, Find("world.radius")->f, true)) {
                       if (!PedTakes("VI_PED_HAS_MONEY_COMPONENT", p)) {
                           ++skipped;
                           continue;
                       }
                       A::SET_PED_MONEY(p, Find("world.pedcash")->i);
                       ++n;
                   }
                   Log("trainer: cash set on " + std::to_string(n) + " pedestrians, " + std::to_string(skipped) +
                       " left alone (the game would fault on them)");
               });
        // Deleting takes the address of a 16-byte reference and clears it (0x144AB70F0). The player's own
        // vehicle was not removed in run 55; these work on the entities around the player instead.
        Action(C::World, "world.deletevehicles", "Delete nearby vehicles", {"DELETE_VEHICLE", "SET_ENTITY_AS_MISSION_ENTITY", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   int n = 0;
                   for (Ref v : Nearby(c, SHVI_ENTITY_VEHICLE, Find("world.radius")->f, true)) {
                       A::SET_ENTITY_AS_MISSION_ENTITY(v, true, true);
                       A::DELETE_VEHICLE(shvi_p2u(&v));
                       ++n;
                   }
                   char b[80];
                   std::snprintf(b, sizeof(b), "trainer: asked to delete %d vehicles", n);
                   Log(b);
               }).guess = true;  // no effect in game (run 56: 4 asked, 4 still there); the engine's delete may want a script that owns the entity
        { Feature& df = Action(C::World, "world.deletepeds", "Delete nearby pedestrians", {"DELETE_PED", "SET_ENTITY_AS_MISSION_ENTITY", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   int n = 0;
                   for (Ref p : Nearby(c, SHVI_ENTITY_PED, Find("world.radius")->f, true)) {
                       A::SET_ENTITY_AS_MISSION_ENTITY(p, true, true);
                       A::DELETE_PED(shvi_p2u(&p));
                       ++n;
                   }
                   char b[80];
                   std::snprintf(b, sizeof(b), "trainer: asked to delete %d pedestrians", n);
                   Log(b);
               });
          df.blocked = "faulted 56 times on 92 pedestrians and then crashed the game (run 56)"; }
        Action(C::World, "world.freezepeds", "Stop nearby pedestrians", {"CLEAR_PED_TASKS_IMMEDIATELY", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            for (const Ref& p : Nearby(c, SHVI_ENTITY_PED, Find("world.radius")->f, true)) A::CLEAR_PED_TASKS_IMMEDIATELY(p, false, false);
        });
        Action(C::World, "world.explodevehicles", "Explode nearby vehicles", {"EXPLODE_VEHICLE", "GET_ENTITY_COORDS"}, [this, none](Ctx& c, Feature&) {
            for (const Ref& v : Nearby(c, SHVI_ENTITY_VEHICLE, Find("world.radius")->f, true)) A::EXPLODE_VEHICLE(v, true, false, none);
        });
        Action(C::World, "world.repairvehicles", "Repair nearby vehicles", {"SET_VEHICLE_FIXED", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            for (const Ref& v : Nearby(c, SHVI_ENTITY_VEHICLE, Find("world.radius")->f, false)) A::SET_VEHICLE_FIXED(v);
        });
        Action(C::World, "world.launchvehicles", "Launch nearby vehicles", {"SET_ENTITY_VELOCITY", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            for (const Ref& v : Nearby(c, SHVI_ENTITY_VEHICLE, Find("world.radius")->f, true)) A::SET_ENTITY_VELOCITY(v, V(0, 0, 25.0f));
        });
        Int(C::World, "world.explosiontype", "Explosion type", {}, 0, 0, 80, 1, [](Ctx&, Feature&) {});
        Action(C::World, "world.explosion", "Explosion ahead", {"ADD_EXPLOSION", "GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR"},
               [this](Ctx& c, Feature&) {
                   Vec3 p = Add(A::GET_ENTITY_COORDS(c.ped, true), Mul(A::GET_ENTITY_FORWARD_VECTOR(c.ped), 12.0f));
                   A::ADD_EXPLOSION(p, Find("world.explosiontype")->i, 1.0f, true, false, 1.0f);
               });
        ChoiceList(C::World, "world.gravity", "Gravity level", {"SET_GRAVITY_LEVEL"}, {"Normal", "Low", "Very low", "None"},
                   [](Ctx&, Feature& f) { A::SET_GRAVITY_LEVEL(f.i); });
        Toggle(C::World, "world.pause", "Pause game", {"SET_GAME_PAUSED"}, Hold::None, [](Ctx&, Feature& f) { A::SET_GAME_PAUSED(f.on); });

        Action(C::World, "world.stopfires", "Put out fires nearby", {"STOP_FIRE_IN_RANGE", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            A::STOP_FIRE_IN_RANGE(A::GET_ENTITY_COORDS(c.ped, true), Find("world.radius")->f);
        });
        Toggle(C::World, "world.nocops", "No random police", {"SET_CREATE_RANDOM_COPS"}, Hold::Interval,
               [](Ctx&, Feature& f) { A::SET_CREATE_RANDOM_COPS(!f.on); });
        Toggle(C::World, "world.notrains", "No random trains", {"SET_RANDOM_TRAINS"}, Hold::Interval,
               [](Ctx&, Feature& f) { A::SET_RANDOM_TRAINS(!f.on); });
        Toggle(C::World, "world.noboats", "No random boats", {"SET_RANDOM_BOATS"}, Hold::Interval,
               [](Ctx&, Feature& f) { A::SET_RANDOM_BOATS(!f.on); });

        // ============================================================ MISC
        {
            // First-person view (fpcam above): our script camera rides on the player and turns with the
            // gameplay camera, which still aims and moves as before.
            Feature& fp = Toggle(C::Misc, "misc.firstperson", "First-person view",
                                 {"SET_CAM_ACTIVE", "SET_CAM_ROT", "SET_CAM_FOV", "SET_CAM_NEAR_CLIP", "ATTACH_CAM_TO_ENTITY",
                                  "DOES_CAM_EXIST", "IS_CAM_RENDERING", "GET_GAMEPLAY_CAM_ROT", "IS_ENTITY_DEAD"},
                                 Hold::Frame, [this](Ctx& c, Feature& f) {
                                     if (f.on) f.on = StartFirstPerson(c);
                                     else StopFirstPerson("switched off");
                                 });
            fp.tick = [this](Ctx& c, Feature& f) {
                if (!StepFirstPerson(c)) f.on = false;
            };
            fp.guess = true;  // rotation order 2 is GTA V's, and the eye offset is not measured in this game yet
            // 02/12 11:53:16, eikkapine: the game ended 0.5 s after the switch, before the trainer logged anything
            // more, with no crash report (no handler ran: a fail-fast, most likely). So the camera was being made
            // (CreateCamera entered past its script-window test, under the script lock). Making engine objects from
            // the tick thread outside the scripts' window is what broke ped creation too (runs 10-15).
            fp.blocked = "making the camera from the trainer's thread ended the game (02/12)";
        }
        Float(C::Misc, "misc.fpfov", "First-person field of view", {}, 80.0f, 60.0f, 100.0f, 5.0f, [](Ctx&, Feature&) {});
        Float(C::Misc, "misc.fpheight", "First-person eye height (m)", {}, 0.65f, 0.30f, 0.95f, 0.05f, [](Ctx&, Feature&) {});
        Float(C::Misc, "misc.camshake", "Camera shake", {"SET_GAMEPLAY_CAM_SHAKE_AMPLITUDE"}, 0.0f, 0.0f, 5.0f, 0.25f,
              [](Ctx&, Feature& f) { A::SET_GAMEPLAY_CAM_SHAKE_AMPLITUDE(f.f); });
        Action(C::Misc, "misc.stopshake", "Stop camera shake", {"STOP_GAMEPLAY_CAM_SHAKING"},
               [](Ctx&, Feature&) { A::STOP_GAMEPLAY_CAM_SHAKING(true); });
        Action(C::Misc, "misc.clearfx", "Clear screen effects", {"ANIMPOSTFX_STOP_ALL", "CLEAR_TIMECYCLE_MODIFIER"}, [](Ctx&, Feature&) {
            A::ANIMPOSTFX_STOP_ALL();
            A::CLEAR_TIMECYCLE_MODIFIER();
        });
        Float(C::Misc, "misc.tcstrength", "Colour filter strength", {"SET_TIMECYCLE_MODIFIER_STRENGTH"}, 1.0f, 0.0f, 2.0f, 0.1f,
              [](Ctx&, Feature& f) { A::SET_TIMECYCLE_MODIFIER_STRENGTH(f.f); });
        Action(C::Misc, "misc.radionext", "Next radio station", {"SKIP_RADIO_FORWARD"}, [](Ctx&, Feature&) { A::SKIP_RADIO_FORWARD(); });
        Action(C::Misc, "misc.logpos", "Log position", {"GET_ENTITY_COORDS", "GET_ENTITY_HEADING"}, [](Ctx& c, Feature&) {
            Vec3 p = A::GET_ENTITY_COORDS(c.Target(), true);
            char b[128];
            std::snprintf(b, sizeof(b), "trainer: position %.3f, %.3f, %.3f heading %.1f deg", p.x, p.y, p.z, A::GET_ENTITY_HEADING(c.Target()) * kRadToDeg);
            Log(b);
        });
        // GET_PED_MONEY reads the component SET_PED_MONEY writes, without a check either: the nearest ped is checked.
        Action(C::Misc, "misc.logcash", "Log cash carried (me and nearest ped)", {"GET_PED_MONEY", "GET_ENTITY_COORDS", "VI_PED_HAS_MONEY_COMPONENT"},
               [](Ctx& c, Feature&) {
                   auto near = Nearby(c, SHVI_ENTITY_PED, 30.0f, true);
                   std::string m = "trainer: cash carried: me " + std::to_string(A::GET_PED_MONEY(c.ped));
                   if (near.empty()) m += ", no ped within 30 m";
                   else if (!PedTakes("VI_PED_HAS_MONEY_COMPONENT", near[0])) m += ", nearest ped carries no cash data";
                   else m += ", nearest ped " + std::to_string(A::GET_PED_MONEY(near[0]));
                   Log(m);
               });
        Action(C::Misc, "misc.logmodel", "Log model of player and vehicle", {"GET_ENTITY_MODEL"}, [](Ctx& c, Feature&) {
            char b[128];
            std::snprintf(b, sizeof(b), "trainer: ped model 0x%llX, vehicle model 0x%llX (64-bit keys: use these in trainer_models.txt)",
                          static_cast<unsigned long long>(ModelOf(c.ped)), static_cast<unsigned long long>(c.inVehicle ? ModelOf(c.veh) : 0));
            Log(b);
        });
        Action(C::Misc, "misc.character", "Log current character", {"VI_GET_PLAYER_CHARACTER_HASH", "GET_PLAYER_INDEX"}, [](Ctx&, Feature&) {
            std::uint32_t h = static_cast<std::uint32_t>(A::VI_GET_PLAYER_CHARACTER_HASH(A::GET_PLAYER_INDEX()));
            const char* who = h == HashName32("jason") ? "jason" : h == HashName32("lucia") ? "lucia" : "other";
            char b[96];
            std::snprintf(b, sizeof(b), "trainer: playing as %s (0x%08X)", who, h);
            Log(b);
        });
        // Read-only: logs what the getters return, each only if its native is bound. For checking names in a run.
        Action(C::Misc, "misc.probe", "Log a read-only probe of the player", {"GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            auto has = [this](const char* n) { return exists_(n); };
            char b[256];
            Vec3 p = A::GET_ENTITY_COORDS(c.ped, true);
            std::snprintf(b, sizeof(b), "trainer: probe pos %.2f %.2f %.2f", p.x, p.y, p.z);
            Log(b);
            if (has("GET_ENTITY_HEALTH") && has("GET_ENTITY_MAX_HEALTH")) {
                std::snprintf(b, sizeof(b), "trainer: probe health %d / %d", A::GET_ENTITY_HEALTH(c.ped), A::GET_ENTITY_MAX_HEALTH(c.ped, false));
                Log(b);
            }
            if (has("VI_GET_SECONDARY_PLAYER_PED")) {
                Ref o = A::VI_GET_SECONDARY_PLAYER_PED();
                if (!Valid(o)) Log("trainer: probe second character: none");
                else {
                    Vec3 q = A::GET_ENTITY_COORDS(o, false);
                    std::snprintf(b, sizeof(b), "trainer: probe second character: %s the player ped, model 0x%08X, at %.1f %.1f %.1f",
                                  (o.lo == c.ped.lo && o.hi == c.ped.hi) ? "IS" : "is NOT", has("GET_ENTITY_MODEL") ? A::GET_ENTITY_MODEL(o) : 0, q.x, q.y, q.z);
                    Log(b);
                }
            }
            if (has("VI_GET_PLAYER_SPECIAL_ABILITY_AMOUNT") && has("IS_SPECIAL_ABILITY_ACTIVE") && has("IS_SPECIAL_ABILITY_ENABLED")) {
                std::snprintf(b, sizeof(b), "trainer: probe ability 0: amount %.3f enabled %d active %d | ability 1: amount %.3f enabled %d active %d",
                              A::VI_GET_PLAYER_SPECIAL_ABILITY_AMOUNT(c.ped, 0), A::IS_SPECIAL_ABILITY_ENABLED(c.ped, 0) ? 1 : 0,
                              A::IS_SPECIAL_ABILITY_ACTIVE(c.ped, 0) ? 1 : 0, A::VI_GET_PLAYER_SPECIAL_ABILITY_AMOUNT(c.ped, 1),
                              A::IS_SPECIAL_ABILITY_ENABLED(c.ped, 1) ? 1 : 0, A::IS_SPECIAL_ABILITY_ACTIVE(c.ped, 1) ? 1 : 0);
                Log(b);
            }
            if (has("VI_GET_PLAYER_CHARACTER_HASH")) {
                std::snprintf(b, sizeof(b), "trainer: probe player character 0x%08X, player model 0x%08X", A::VI_GET_PLAYER_CHARACTER_HASH(0),
                              has("GET_ENTITY_MODEL") ? A::GET_ENTITY_MODEL(c.ped) : 0);
                Log(b);
            }
            if (has("GET_PLAYER_WANTED_LEVEL")) {
                std::snprintf(b, sizeof(b), "trainer: probe wanted level %d", A::GET_PLAYER_WANTED_LEVEL(c.ped));
                Log(b);
            }
            if (has("GET_CLOCK_HOURS") && has("GET_CLOCK_MINUTES")) {
                std::snprintf(b, sizeof(b), "trainer: probe clock %02d:%02d", A::GET_CLOCK_HOURS(), A::GET_CLOCK_MINUTES());
                Log(b);
            }
            if (has("GET_ENTITY_HEADING") && has("GET_ENTITY_SPEED")) {
                float hd = A::GET_ENTITY_HEADING(c.ped);
                std::snprintf(b, sizeof(b), "trainer: probe heading %.3f rad (%.1f deg) speed %.2f", hd, hd * kRadToDeg, A::GET_ENTITY_SPEED(c.ped));
                Log(b);
            }
            if (has("GET_ENTITY_FORWARD_VECTOR")) {
                Vec3 f = A::GET_ENTITY_FORWARD_VECTOR(c.ped);
                std::snprintf(b, sizeof(b), "trainer: probe forward %.3f %.3f %.3f (length %.3f)", f.x, f.y, f.z, std::sqrt(f.x * f.x + f.y * f.y + f.z * f.z));
                Log(b);
            }
            if (has("GET_ENTITY_MODEL")) {
                std::snprintf(b, sizeof(b), "trainer: probe ped model 0x%08X", A::GET_ENTITY_MODEL(c.ped));
                Log(b);
            }
            if (has("GET_PLAYER_INDEX")) {
                int idx = A::GET_PLAYER_INDEX();
                std::snprintf(b, sizeof(b), "trainer: probe player index %d", idx);
                Log(b);
                if (has("VI_GET_PLAYER_CHARACTER_HASH")) {
                    std::uint32_t h = static_cast<std::uint32_t>(A::VI_GET_PLAYER_CHARACTER_HASH(idx));
                    std::snprintf(b, sizeof(b), "trainer: probe character 0x%08X (%s)", h, h == HashName32("jason") ? "jason" : h == HashName32("lucia") ? "lucia" : "other");
                    Log(b);
                }
                if (has("GET_PLAYER_PED")) {
                    Ref pp = A::GET_PLAYER_PED(idx);
                    std::snprintf(b, sizeof(b), "trainer: probe GET_PLAYER_PED(index) %s PLAYER_PED_ID()", Same(pp, c.ped) ? "==" : "!=");
                    Log(b);
                }
            }
            if (has("VI_GET_PED_VITAL") && has("VI_GET_PED_VITAL_MAX"))
                for (int i = 0; i < kVitals; ++i) {
                    std::snprintf(b, sizeof(b), "trainer: probe vital %d = %.1f / %.1f", i, A::VI_GET_PED_VITAL(c.ped, i), A::VI_GET_PED_VITAL_MAX(c.ped, i));
                    Log(b);
                }
            if (has("IS_PED_IN_ANY_VEHICLE") && has("IS_PED_ON_FOOT") && has("IS_ENTITY_DEAD")) {
                std::snprintf(b, sizeof(b), "trainer: probe in vehicle %d, on foot %d, dead %d", A::IS_PED_IN_ANY_VEHICLE(c.ped, false, false, true) ? 1 : 0,
                              A::IS_PED_ON_FOOT(c.ped) ? 1 : 0, A::IS_ENTITY_DEAD(c.ped) ? 1 : 0);
                Log(b);
            }
            if (c.inVehicle && has("GET_ENTITY_SPEED")) {
                Vec3 vp = A::GET_ENTITY_COORDS(c.veh, false);
                std::snprintf(b, sizeof(b), "trainer: probe vehicle model 0x%08X at %.1f %.1f %.1f speed %.2f, engine %.0f body %.0f tank %.0f",
                              has("GET_ENTITY_MODEL") ? A::GET_ENTITY_MODEL(c.veh) : 0, vp.x, vp.y, vp.z, A::GET_ENTITY_SPEED(c.veh),
                              has("GET_VEHICLE_ENGINE_HEALTH") ? A::GET_VEHICLE_ENGINE_HEALTH(c.veh) : -1.0f,
                              has("GET_VEHICLE_BODY_HEALTH") ? A::GET_VEHICLE_BODY_HEALTH(c.veh) : -1.0f,
                              has("GET_VEHICLE_PETROL_TANK_HEALTH") ? A::GET_VEHICLE_PETROL_TANK_HEALTH(c.veh) : -1.0f);
                Log(b);
                if (has("GET_VEHICLE_DOOR_LOCK_STATUS") && has("IS_ENTITY_VISIBLE") && has("IS_ENTITY_DEAD")) {
                    std::snprintf(b, sizeof(b), "trainer: probe vehicle state lock %d visible %d dead %d", A::GET_VEHICLE_DOOR_LOCK_STATUS(c.veh),
                                  A::IS_ENTITY_VISIBLE(c.veh) ? 1 : 0, A::IS_ENTITY_DEAD(c.veh) ? 1 : 0);
                    Log(b);
                }
            } else {
                auto near = Nearby(c, SHVI_ENTITY_VEHICLE, 80.0f, true);
                auto nearPeds = Nearby(c, SHVI_ENTITY_PED, 80.0f, true);
                std::snprintf(b, sizeof(b), "trainer: probe not in a vehicle; %zu vehicles and %zu peds within 80 m", near.size(), nearPeds.size());
                Log(b);
            }
            if (has("IS_ENTITY_VISIBLE") && has("GET_ENTITY_ALPHA") && has("GET_ENTITY_COLLISION_DISABLED") && has("GET_ENTITY_CAN_BE_DAMAGED") &&
                has("GET_PED_ACCURACY")) {
                std::snprintf(b, sizeof(b), "trainer: probe state visible %d alpha %d collision-off %d can-be-damaged %d accuracy %d on-fire %d",
                              A::IS_ENTITY_VISIBLE(c.ped) ? 1 : 0, A::GET_ENTITY_ALPHA(c.ped), A::GET_ENTITY_COLLISION_DISABLED(c.ped) ? 1 : 0,
                              A::GET_ENTITY_CAN_BE_DAMAGED(c.ped) ? 1 : 0, A::GET_PED_ACCURACY(c.ped),
                              has("IS_ENTITY_ON_FIRE") && A::IS_ENTITY_ON_FIRE(c.ped) ? 1 : 0);
                Log(b);
            }
            if (has("GET_RAIN_LEVEL") && has("GET_WIND_SPEED") && has("GET_CLOCK_MINUTES") && has("GET_NEXT_WEATHER_TYPE_HASH_NAME") &&
                has("GET_PREV_WEATHER_TYPE_HASH_NAME")) {
                std::snprintf(b, sizeof(b), "trainer: probe world rain %.2f wind %.2f minutes %d weather prev 0x%08X next 0x%08X snow %.2f",
                              A::GET_RAIN_LEVEL(), A::GET_WIND_SPEED(), A::GET_CLOCK_MINUTES(), A::GET_PREV_WEATHER_TYPE_HASH_NAME(),
                              A::GET_NEXT_WEATHER_TYPE_HASH_NAME(), has("GET_SNOW_LEVEL") ? A::GET_SNOW_LEVEL() : -1.0f);
                Log(b);
            }
            if (has("GET_BEST_PED_WEAPON") && has("HAS_PED_GOT_WEAPON") && has("IS_PED_ARMED")) {
                int have = 0;
                std::uint32_t first = 0;
                for (const HashName& w : kWeapons)
                    if (A::HAS_PED_GOT_WEAPON(c.ped, w.hash, 0, false)) {
                        if (!have) first = w.hash;
                        ++have;
                    }
                std::snprintf(b, sizeof(b), "trainer: probe weapons best 0x%08X, has %d of %zu listed (first 0x%08X), armed %d",
                              A::GET_BEST_PED_WEAPON(c.ped, false, true), have, std::size(kWeapons), first, A::IS_PED_ARMED(c.ped, 7) ? 1 : 0);
                Log(b);
            }
            if (has("GET_GAMEPLAY_CAM_COORD") && has("GET_GAMEPLAY_CAM_FOV")) {
                Vec3 cam = A::GET_GAMEPLAY_CAM_COORD();
                std::snprintf(b, sizeof(b), "trainer: probe camera %.2f %.2f %.2f fov %.1f", cam.x, cam.y, cam.z, A::GET_GAMEPLAY_CAM_FOV());
                Log(b);
            }
            if (has("GET_FRAME_COUNT") && has("GET_GAME_TIMER") && has("GET_FRAME_TIME")) {
                std::snprintf(b, sizeof(b), "trainer: probe frame %d, game timer %d ms, frame time %.4f s", A::GET_FRAME_COUNT(), A::GET_GAME_TIMER(), A::GET_FRAME_TIME());
                Log(b);
            }
            if (has("IS_WAYPOINT_ACTIVE") && has("GET_MAX_WANTED_LEVEL") && has("IS_SCREEN_FADED_IN")) {
                std::snprintf(b, sizeof(b), "trainer: probe waypoint %d, max wanted %d, screen faded in %d", A::IS_WAYPOINT_ACTIVE() ? 1 : 0, A::GET_MAX_WANTED_LEVEL(),
                              A::IS_SCREEN_FADED_IN() ? 1 : 0);
                Log(b);
            }
            if (has("_GET_PED_STAMINA") && has("_GET_PED_MAX_STAMINA")) {
                std::snprintf(b, sizeof(b), "trainer: probe stamina %.1f / %.1f", A::_GET_PED_STAMINA(c.ped), A::_GET_PED_MAX_STAMINA(c.ped));
                Log(b);
            }
            // Read-backs for the experimental features (what each one should change).
            if (has("GET_WANTED_SCORE")) {
                std::snprintf(b, sizeof(b), "trainer: probe wanted score %d", A::GET_WANTED_SCORE(c.ped));
                Log(b);
            }
            if (has("_GET_CURRENT_PED_WEAPON_AMMO_TYPE") && has("GET_PED_AMMO_BY_TYPE")) {
                std::uint32_t at = A::_GET_CURRENT_PED_WEAPON_AMMO_TYPE(c.ped, Ref{});
                std::snprintf(b, sizeof(b), "trainer: probe current ammo type 0x%08X: %d rounds", at, at ? A::GET_PED_AMMO_BY_TYPE(c.ped, at) : -1);
                Log(b);
                int shown = 0;
                for (const HashName& a : kAmmoTypes) {
                    if (!a.hash || shown >= 6) continue;
                    int n = A::GET_PED_AMMO_BY_TYPE(c.ped, a.hash);
                    if (n <= 0) continue;
                    ++shown;
                    std::snprintf(b, sizeof(b), "trainer: probe ammo %s (0x%08X) %d", a.name, a.hash, n);
                    Log(b);
                }
            }
            if (has("IS_PLAYER_TELEPORT_ACTIVE") && has("IS_ENTITY_IN_WATER") && has("GET_ENTITY_HEIGHT_ABOVE_GROUND")) {
                std::snprintf(b, sizeof(b), "trainer: probe teleport active %d, in water %d, height above ground %.2f", A::IS_PLAYER_TELEPORT_ACTIVE() ? 1 : 0,
                              A::IS_ENTITY_IN_WATER(c.ped) ? 1 : 0, A::GET_ENTITY_HEIGHT_ABOVE_GROUND(c.ped, true));
                Log(b);
            }
            if (c.inVehicle && has("IS_VEHICLE_TYRE_BURST") && has("IS_VEHICLE_ALARM_ACTIVATED")) {
                int burst = 0;
                for (int w = 0; w < 8; ++w) burst += A::IS_VEHICLE_TYRE_BURST(c.veh, w, false) ? 1 : 0;
                std::snprintf(b, sizeof(b), "trainer: probe vehicle tyres burst %d, alarm %d, tyres can burst %d", burst, A::IS_VEHICLE_ALARM_ACTIVATED(c.veh) ? 1 : 0,
                              has("GET_VEHICLE_TYRES_CAN_BURST") && A::GET_VEHICLE_TYRES_CAN_BURST(c.veh) ? 1 : 0);
                Log(b);
            }
        });
        Action(C::Misc, "misc.counts", "Log entity counts", {}, [](Ctx&, Feature&) {
            char b[128];
            std::snprintf(b, sizeof(b), "trainer: %d peds, %d vehicles, %d objects", shvi::world_get_all(SHVI_ENTITY_PED, nullptr, 0),
                          shvi::world_get_all(SHVI_ENTITY_VEHICLE, nullptr, 0), shvi::world_get_all(SHVI_ENTITY_OBJECT, nullptr, 0));
            Log(b);
        });
        // The core's native console (docs/CONSOLE.md); the key left of 1 opens it too.
        Action(C::Misc, "misc.console", "Console", {"VI_CONSOLE_OPEN"}, [](Ctx&, Feature&) {
            if (!shvi::invoke<int>(shvi::sdk::EngineHash("VI_CONSOLE_OPEN"))) Log("trainer: the console cannot open right now");
        });
    }

    // Adds the 64-bit model key of every vehicle within 150 m that is not listed yet, to the menu list
    // and to shvi	rainer_models.txt when SetModelFile was called. Names cannot be used: they only give
    // the low half of the key.
    void CollectVehicleModels(const Ctx& c) {
        Feature* m = Find("spawn.model");
        if (models_.empty()) m->options.clear();
        int added = 0;
        for (Ref v : Nearby(c, SHVI_ENTITY_VEHICLE, 150.0f, false)) {
            ModelKey key = ModelOf(v);
            if (!key || std::find(models_.begin(), models_.end(), key) != models_.end()) continue;
            char e[24];
            std::snprintf(e, sizeof(e), "0x%016llX", static_cast<unsigned long long>(key));
            models_.push_back(key);
            m->options.emplace_back(e);
            if (!modelFile_.empty())
                if (std::FILE* f = std::fopen(modelFile_.c_str(), "a")) { std::fprintf(f, "%s\n", e); std::fclose(f); }
            ++added;
        }
        if (m->options.empty()) m->options.emplace_back("(list is empty)");
        if (m->i < 0 || m->i >= static_cast<int>(m->options.size())) m->i = 0;
        char b[96];
        std::snprintf(b, sizeof(b), "trainer: %d new vehicle model(s) listed, %zu in total", added, models_.size());
        Log(b);
    }
    std::string modelFile_;

public:
    void SetModelFile(std::string path) { modelFile_ = std::move(path); }
    // Model list for the spawner: "name" (hashed) or "0xHEX" per entry. Call before BuildMenu().
    void SetModelList(const std::vector<std::string>& entries) {
        models_.clear();
        Feature* m = Find("spawn.model");
        m->options.clear();
        for (const auto& e : entries) {
            if (e.empty() || e[0] == '#' || e[0] == ';') continue;
            models_.push_back(ParseHashEntry(e));
            m->options.push_back(e);
        }
        if (m->options.empty()) m->options.emplace_back("(list is empty)");
        m->i = 0;
    }

    // No-clip speed factor: -1 back, 0 stand, +1 forward. Set from the plugin's input handling.
    void SetNoclipInput(float v) { noclipInput_ = v; }

private:
    static constexpr int kSlots = 9;
    struct Slot {
        Vec3 pos{};
        float heading = 0;
        bool used = false;
    };
    std::vector<Feature> features_;
    std::vector<ModelKey> models_;
    Slot slots_[kSlots]{};
    Ctx ctx_;
    Exists exists_;
    Clock clock_;
    std::function<bool()> canScriptCall_;
    ScriptCall callScript_;
    PinFn pinScript_;
    UnpinFn unpinScript_;
    std::function<std::uintptr_t()> cashManager_;
    fpcam::Engine cam_ = fpcam::RealEngine();
    struct FirstPerson {
        int cam = -1;          // our camera's handle, -1 when off
        Ref ped{};             // who it is attached to
        bool attached = false, inVehicle = false;
        float height = 0, fov = 0;
        std::uint32_t since = 0;
    } fp_;
    std::string status_;
    std::string notice_;
    std::uint32_t noticeTime_ = 0;
    Ref registrationVehicle_{};
    std::uint32_t registrationStart_ = 0, registrationChecked_ = 0, registrationSerial_ = 0;
    std::uint32_t registrationGrant_ = 0, registrationPrevious_ = 0;
    bool registrationSent_ = false, registrationFinalized_ = false;
    RecordRun record_;
    RelationshipRun rel_;
    std::function<std::uintptr_t()> relationship_;
    CashGrant grant_;
    reward::Engine reward_ = reward::RealEngine();
    std::int64_t cashCap_ = cash::kCap;
    TyresHold tyres_;
    Ref fuelVehicle_{};  // veh.keepfuel: the vehicle last logged
    StaminaHold stamina_;
    NitroRun nitro_;
    vehpart::PartFn vehiclePart_ = vehpart::RealPart();
    bool nitroWarned_ = false;
    std::uint32_t lastTick_ = 0;
    float noclipInput_ = 0.0f;
    bool haveCore_ = false;
    std::uint32_t frame_ = 0, shotFrame_ = 0;  // Tick count; the frame shot_ was read in
    Ref shot_{};
    int oneShotHits_ = 0, explosiveHits_ = 0;
    Ref trackerConfirm_{};  // the car whose tracker removal waits for a second press
    std::uint32_t trackerConfirmAt_ = 0;
};

}  // namespace trainer
