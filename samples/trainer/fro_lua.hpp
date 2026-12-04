// FRO Trainer: Lua 5.4 scripts. docs/LUA.md is the scripter's guide; this file is the host.
//
//   Host       loads every <game>\shvi\scripts\*.lua into its own sandboxed lua_State once the player is in the
//              world, runs their fro.on_tick callbacks from the trainer's frame (menu open or not), and adds their
//              pages to the menu under "Scripts", with a line per script that failed and "Reload scripts".
//   Sandbox    base (without dofile, loadfile, load), table, string, math and utf8 only; text chunks only; 16 MiB
//              per script (allocator cap); every entry into a script runs under a time budget (a count hook reads
//              the clock every 1000 instructions). An error, a broken budget or the cap stops that script: its
//              pages go, its error is shown, the other scripts keep running.
//   Natives    fro.native(name_or_hash, ...) converts the arguments and the result with the types of the installed
//              native table (<game>\shvi\natives\<build>.json, the table the host binds from); fro.invoke takes an
//              explicit signature. Both call through the host, synchronously, on the trainer's script fiber.
//   Memory     fro.memory reads and writes typed values (writes only to committed read-write pages) and finds byte
//              patterns in a module's section, under SEH. Dangerous: see docs/LUA.md.
//
// Lua is compiled as C++ (CMakeLists.txt), so a Lua error is a C++ exception: it unwinds the host's frames with their
// destructors. Everything here runs on the trainer's script fiber; nothing needs to be thread-safe.
//
// The design follows gta6master's Lua host (https://github.com/oakboat/gta6master, MIT, see NOTICE): one state per
// script, the memory cap, the time budget, the sandbox list, the native signature vocabulary and the memory API.
// The code is FRO's own; pages are FRO menu rows instead of ImGui tabs, and natives are called by name.
#pragma once
#include "trainer.hpp"
#include "../../src/core/json.h"

// Lua is built as C++ here: its headers are included without extern "C" (not lua.hpp).
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace fro::lua {

inline constexpr std::size_t kMemoryCap = 16u << 20;   // bytes per script
inline constexpr std::size_t kFileCap = 1u << 20;      // largest .lua file loaded
inline constexpr std::size_t kMaxScripts = 64;
inline constexpr int kBudgetMs = 3;                    // one callback: a tick, a row, a page function
inline constexpr int kLoadBudgetMs = 50;               // the file's top level, run once per load
inline constexpr int kHookCount = 1000;                // VM instructions between two clock reads
inline constexpr int kMinTickMs = 16, kMaxTickMs = 60000;
inline constexpr std::size_t kMaxPages = 16, kMaxTicks = 16, kMaxRows = 200;
inline constexpr std::size_t kMaxLabel = 96, kMaxText = 1000;
inline constexpr std::uint32_t kPageRefreshMs = 250;   // an open script page is built again this often
inline constexpr int kMaxCells = 32;                   // native argument cells (the host's limit)
inline constexpr int kReturnCells = 4;                 // native_call hands back four return cells
inline constexpr std::size_t kMaxBytes = 65536, kMaxPattern = 256;

using Clock = std::chrono::steady_clock;

// ------------------------------------------------------------------ the native table's types
// The vocabulary of <game>\shvi\natives\<build>.json ("params", "ret"). fro.invoke signatures add a few aliases.
enum class Type : std::uint8_t { Void, Int, Uint, Any, Bool, Float, Entity, Vector3, Cells, Unsupported };
inline int CellsOf(Type t) { return t == Type::Entity || t == Type::Vector3 ? 2 : t == Type::Void ? 0 : 1; }

inline std::string Lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}
inline std::string U8(const std::filesystem::path& p) {
    const auto u = p.u8string();
    return std::string(u.begin(), u.end());
}
inline std::string Upper(std::string s) {
    for (char& c : s)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return s;
}

// alias: also the names an fro.invoke signature may use. *cells: N of a "cellsN" return.
inline Type ParseType(std::string_view s, bool alias, int* cells = nullptr) {
    if (s == "int" || (alias && s == "int32")) return Type::Int;
    if (s == "uint" || (alias && (s == "uint32" || s == "hash"))) return Type::Uint;
    if (s == "any" || (alias && (s == "int64" || s == "uint64" || s == "pointer"))) return Type::Any;
    if (s == "bool" || (alias && s == "boolean")) return Type::Bool;
    if (s == "float") return Type::Float;
    if (s == "entity" || (alias && (s == "ped" || s == "vehicle" || s == "object" || s == "guid"))) return Type::Entity;
    if (s == "vector3" || (alias && s == "vec3")) return Type::Vector3;
    if (s == "void") return Type::Void;
    if (s.size() > 5 && s.substr(0, 5) == "cells") {
        int n = 0;
        for (char c : s.substr(5)) {
            if (c < '0' || c > '9' || n > 100) return Type::Unsupported;
            n = n * 10 + (c - '0');
        }
        if (n < 1) return Type::Unsupported;
        if (cells) *cells = n;
        return Type::Cells;
    }
    return Type::Unsupported;
}

struct NativeSig {
    std::string name;
    std::uint64_t id = 0;
    int args = -1;            // argument cells, -1 when the table does not say
    Type ret = Type::Void;
    int retCells = 0;         // for a "cellsN" return
    std::vector<Type> params;
    std::string unsupported;  // a type fro.native cannot convert ("string": a script string reference), or empty
};

// Name -> signature, id -> name, from the installed native table (or a test's).
class NativeTable {
public:
    bool Load(std::string_view json, std::string* err) {
        auto root = shvi::json::Parse(json, err);
        if (!root || !root->IsObject()) {
            if (err && root) *err = "the top level is not an object";
            return false;
        }
        const shvi::json::Value* natives = root->Get("natives");
        if (!natives || !natives->IsObject()) {
            if (err) *err = "no \"natives\" object";
            return false;
        }
        byName_.clear();
        byId_.clear();
        for (const auto& [name, v] : natives->members) {
            if (!v.IsObject() || name.empty()) continue;
            NativeSig s;
            s.name = name;
            if (auto id = shvi::json::ToU64(v.Get("id"))) s.id = *id;
            if (const auto* a = v.Get("args"); a && a->kind == shvi::json::Value::Kind::Number) s.args = static_cast<int>(a->num);
            if (const auto* r = v.Get("ret"); r && r->IsString()) {
                s.ret = ParseType(r->str, false, &s.retCells);
                if (s.ret == Type::Unsupported) s.unsupported = r->str;
            }
            const auto* p = v.Get("params");
            if (!p || p->kind != shvi::json::Value::Kind::Array) {
                if (s.unsupported.empty()) s.unsupported = "no parameter list";
            } else {
                for (const auto& it : p->items) {
                    Type t = it.IsString() ? ParseType(it.str, false) : Type::Unsupported;
                    if (t == Type::Void || t == Type::Cells) t = Type::Unsupported;
                    if (t == Type::Unsupported && s.unsupported.empty()) s.unsupported = it.IsString() ? it.str : "?";
                    s.params.push_back(t);
                }
            }
            if (s.id) byId_[s.id] = name;
            byName_[name] = std::move(s);
        }
        loaded_ = true;
        return true;
    }
    bool Loaded() const { return loaded_; }
    std::size_t Size() const { return byName_.size(); }
    const NativeSig* Find(const std::string& name) const {
        auto it = byName_.find(name);
        return it == byName_.end() ? nullptr : &it->second;
    }
    // The name the host binds a hash under: the table's name, or _0x<HASH> for a native the table does not name.
    std::string NameOf(std::uint64_t id) const {
        if (auto it = byId_.find(id); it != byId_.end()) return it->second;
        char b[32];
        std::snprintf(b, sizeof(b), "_0x%016llX", static_cast<unsigned long long>(id));
        return b;
    }

private:
    std::unordered_map<std::string, NativeSig> byName_;
    std::unordered_map<std::uint64_t, std::string> byId_;
    bool loaded_ = false;
};

// ------------------------------------------------------------------ memory (fro.memory)
namespace mem {
struct TypeInfo {
    const char* name;
    int size;
    enum Kind { Bool, Signed, Unsigned, Float, Double } kind;
};
inline constexpr TypeInfo kTypes[] = {
    {"bool", 1, TypeInfo::Bool},      {"int8", 1, TypeInfo::Signed},    {"uint8", 1, TypeInfo::Unsigned},
    {"int16", 2, TypeInfo::Signed},   {"uint16", 2, TypeInfo::Unsigned}, {"int32", 4, TypeInfo::Signed},
    {"uint32", 4, TypeInfo::Unsigned}, {"int64", 8, TypeInfo::Signed},   {"uint64", 8, TypeInfo::Unsigned},
    {"pointer", 8, TypeInfo::Unsigned}, {"float", 4, TypeInfo::Float},   {"double", 8, TypeInfo::Double},
};
inline const TypeInfo* FindType(std::string_view name) {
    for (const auto& t : kTypes)
        if (name == t.name) return &t;
    return nullptr;
}

// "48 8B ?? 05" (a "?" alone is a wildcard too). False on a bad token, no fixed byte, or more than kMaxPattern bytes.
inline bool ParsePattern(std::string_view text, std::vector<std::uint8_t>& bytes, std::vector<std::uint8_t>& mask) {
    bytes.clear();
    mask.clear();
    bool fixed = false;
    std::size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && (text[i] == ' ' || text[i] == '\t')) ++i;
        if (i >= text.size()) break;
        std::size_t j = i;
        while (j < text.size() && text[j] != ' ' && text[j] != '\t') ++j;
        std::string_view tok = text.substr(i, j - i);
        i = j;
        if (bytes.size() >= kMaxPattern) return false;
        if (tok == "?" || tok == "??") {
            bytes.push_back(0);
            mask.push_back(0);
            continue;
        }
        if (tok.size() != 2) return false;
        int v = 0;
        for (char c : tok) {
            int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (d < 0) return false;
            v = v * 16 + d;
        }
        bytes.push_back(static_cast<std::uint8_t>(v));
        mask.push_back(1);
        fixed = true;
    }
    return fixed;
}

#if defined(_WIN32)
inline bool Usable(const MEMORY_BASIC_INFORMATION& m, bool write) {
    if (m.State != MEM_COMMIT || (m.Protect & (PAGE_GUARD | PAGE_NOACCESS)) || !m.Protect) return false;
    const DWORD p = m.Protect & 0xFF;
    if (write) return p == PAGE_READWRITE || p == PAGE_WRITECOPY;  // plain data only, never code or read-only pages
    return p == PAGE_READONLY || p == PAGE_READWRITE || p == PAGE_WRITECOPY || p == PAGE_EXECUTE_READ ||
           p == PAGE_EXECUTE_READWRITE || p == PAGE_EXECUTE_WRITECOPY;
}
// Every page of [at, at + n) is committed and readable (write: committed read-write data).
inline bool Check(std::uintptr_t at, std::size_t n, bool write) {
    if (!at || !n || at + n < at) return false;
    const std::uintptr_t end = at + n;
    while (at < end) {
        MEMORY_BASIC_INFORMATION m{};
        if (!VirtualQuery(reinterpret_cast<const void*>(at), &m, sizeof(m)) || !Usable(m, write)) return false;
        const std::uintptr_t next = reinterpret_cast<std::uintptr_t>(m.BaseAddress) + m.RegionSize;
        if (next <= at) return false;
        at = next;
    }
    return true;
}
inline bool Read(void* dst, std::uintptr_t at, std::size_t n) { return Check(at, n, false) && trainer::guarded::Copy(dst, at, n); }
inline bool GuardedWrite(std::uintptr_t at, const void* src, std::size_t n) {
    __try {
        std::memcpy(reinterpret_cast<void*>(at), src, n);
        return true;
    } __except (1) {
        return false;
    }
}
inline bool Write(std::uintptr_t at, const void* src, std::size_t n) { return Check(at, n, true) && GuardedWrite(at, src, n); }

// Matches of the pattern in [p, p + n), counting up to two and keeping the first offset. -1 when a fault stopped it.
inline int Scan(const std::uint8_t* p, std::size_t n, const std::uint8_t* bytes, const std::uint8_t* mask, std::size_t m,
                std::size_t* first) {
    __try {
        if (!m || n < m) return 0;
        std::size_t a = 0;
        while (a < m && !mask[a]) ++a;
        if (a == m) return 0;
        int count = 0;
        const std::size_t last = n - m;
        for (std::size_t off = 0; off <= last;) {
            const void* hit = std::memchr(p + off + a, bytes[a], last - off + 1);
            if (!hit) break;
            off = static_cast<std::size_t>(static_cast<const std::uint8_t*>(hit) - p) - a;
            std::size_t k = 0;
            while (k < m && (!mask[k] || p[off + k] == bytes[k])) ++k;
            if (k == m) {
                if (!count) *first = off;
                if (++count == 2) break;
            }
            ++off;
        }
        return count;
    } __except (1) {
        return -1;
    }
}

// The game image (the mapped exe of the running build), or 0.
inline std::uintptr_t GameBase() {
    const shvi_api* a = shvi::api();
    const std::uint32_t build = a && a->game_build ? a->game_build() : 0;
    return build ? trainer::cash::GameImage(build) : 0;
}

// The address of the only match of the pattern in a section of a module ("game" or a loaded module's file name),
// or 0 with *err set.
inline std::uintptr_t FindPattern(const std::string& module, const std::string& section, const std::vector<std::uint8_t>& bytes,
                                  const std::vector<std::uint8_t>& mask, std::string* err) {
    const std::uintptr_t base = module == "game" ? GameBase() : reinterpret_cast<std::uintptr_t>(GetModuleHandleA(module.c_str()));
    if (!base) {
        *err = module == "game" ? "the game image is not found" : "no module named " + module + " is loaded";
        return 0;
    }
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    if (!Read(&dos, base, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0 || dos.e_lfanew > 0x10000 ||
        !Read(&nt, base + static_cast<std::uintptr_t>(dos.e_lfanew), sizeof(nt)) || nt.Signature != IMAGE_NT_SIGNATURE ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        *err = "the module has no readable PE header";
        return 0;
    }
    const std::uintptr_t sections = base + static_cast<std::uintptr_t>(dos.e_lfanew) + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) +
                                    nt.FileHeader.SizeOfOptionalHeader;
    std::uintptr_t start = 0, end = 0;
    for (unsigned i = 0; i < nt.FileHeader.NumberOfSections; ++i) {
        IMAGE_SECTION_HEADER sh{};
        if (!Read(&sh, sections + i * sizeof(sh), sizeof(sh))) break;
        char name[9] = {};
        std::memcpy(name, sh.Name, 8);
        if (section != name) continue;
        const std::size_t size = sh.Misc.VirtualSize ? sh.Misc.VirtualSize : sh.SizeOfRawData;
        if (sh.VirtualAddress + size > nt.OptionalHeader.SizeOfImage) break;
        start = base + sh.VirtualAddress;
        end = start + size;
        break;
    }
    if (!start || end <= start) {
        *err = "the module has no section " + section;
        return 0;
    }
    int total = 0;
    std::uintptr_t found = 0;
    for (std::uintptr_t at = start; at < end;) {
        MEMORY_BASIC_INFORMATION m{};
        if (!VirtualQuery(reinterpret_cast<const void*>(at), &m, sizeof(m))) break;
        std::uintptr_t runEnd = std::min(reinterpret_cast<std::uintptr_t>(m.BaseAddress) + m.RegionSize, end);
        if (runEnd <= at) break;
        if (!Usable(m, false)) {
            at = runEnd;
            continue;
        }
        while (runEnd < end) {  // one run over every readable region that follows, so a match may span them
            MEMORY_BASIC_INFORMATION n{};
            if (!VirtualQuery(reinterpret_cast<const void*>(runEnd), &n, sizeof(n)) || !Usable(n, false)) break;
            const std::uintptr_t next = std::min(reinterpret_cast<std::uintptr_t>(n.BaseAddress) + n.RegionSize, end);
            if (next <= runEnd) break;
            runEnd = next;
        }
        std::size_t first = 0;
        const int c = Scan(reinterpret_cast<const std::uint8_t*>(at), runEnd - at, bytes.data(), mask.data(), bytes.size(), &first);
        if (c < 0) {
            *err = "the section could not be read";
            return 0;
        }
        if (c > 0 && !total) found = at + first;
        total += c;
        if (total > 1) {
            *err = "the pattern matches more than once";
            return 0;
        }
        at = runEnd;
    }
    if (!total) {
        *err = "the pattern was not found";
        return 0;
    }
    return found;
}
#endif
}  // namespace mem

// ------------------------------------------------------------------ scripts
class Host;
struct Script;

// One row of a script page, as fro.page's function declared it the last time it ran.
struct Row {
    enum Kind { Button, Toggle, Int, Float, Text } kind = Button;
    std::string label, hint;
    int fn = LUA_NOREF;  // Button: what it runs. Toggle, Int, Float: the setter
    bool on = false;
    int i = 0, imin = 0, imax = 0, istep = 1;
    float f = 0, fmin = 0, fmax = 0, fstep = 0.1f;
    int decimals = 2;
    std::weak_ptr<Script> script;
    std::size_t page = 0;  // index in the script's pages
    bool dead = false;     // its page was built again or the script stopped: the menu row does nothing
};

struct PageDef {
    std::string title;
    int fn = LUA_NOREF;  // fn(ui)
    std::vector<std::shared_ptr<Row>> rows;
    shvi::ui::Page* page = nullptr;  // in the menu BuildMenu filled last
    bool built = false, dirty = false;
    std::uint32_t builtAt = 0;
};

struct TickFn {
    int ms;
    int fn;
    std::uint32_t last;
};

struct Script {
    Host* host = nullptr;
    std::weak_ptr<Script> self;
    std::string name, file;  // "hello", "hello.lua"
    lua_State* L = nullptr;  // nullptr once stopped
    std::size_t used = 0, peak = 0;
    bool loading = false, failed = false;
    std::string error;  // the first line of what stopped it
    Clock::time_point deadline{};
    int budgetMs = kBudgetMs;
    std::vector<TickFn> ticks;
    std::vector<PageDef> pages;
    std::vector<std::shared_ptr<Row>>* building = nullptr;  // while a page function runs: where ui.* adds rows
    std::size_t buildingPage = 0;
    int ui = LUA_NOREF;  // the ui table page functions get
    std::string lastNotice;
    ~Script();
};

// Every allocation of a script's state: refused past kMemoryCap, so Lua raises "not enough memory".
inline void* Allocate(void* ud, void* ptr, std::size_t osize, std::size_t nsize) {
    Script* s = static_cast<Script*>(ud);
    if (!ptr) osize = 0;  // then osize is the kind of object, not a size
    if (nsize == 0) {
        std::free(ptr);
        s->used -= std::min(s->used, osize);
        return nullptr;
    }
    const std::size_t base = s->used - std::min(s->used, osize);
    if (nsize > kMemoryCap || base > kMemoryCap - nsize) return nullptr;
    void* p = std::realloc(ptr, nsize);
    if (p) {
        s->used = base + nsize;
        s->peak = std::max(s->peak, s->used);
    }
    return p;
}

// The count hook: past the deadline the running call fails. From then on it fires on every instruction, so a script
// that catches the error with pcall fails again at its next instruction and the error reaches the host.
inline void BudgetHook(lua_State* L, lua_Debug*) {
    Script* s = *static_cast<Script**>(lua_getextraspace(L));
    if (Clock::now() <= s->deadline) return;
    lua_sethook(L, &BudgetHook, LUA_MASKCOUNT, 1);
    luaL_error(L, "took longer than %d ms (the budget of one call)", s->budgetMs);
}

// Closes a script's state. Script tables have no __gc finalizer (setmetatable refuses them), so no script code runs
// here; the budget is set anyway.
inline void CloseState(Script& s) {
    if (!s.L) return;
    lua_State* L = s.L;
    s.L = nullptr;
    s.budgetMs = kBudgetMs;
    s.deadline = Clock::now() + std::chrono::milliseconds(kBudgetMs);
    lua_sethook(L, &BudgetHook, LUA_MASKCOUNT, kHookCount);
    lua_close(L);
}
inline Script::~Script() { CloseState(*this); }

// A .lua file to load: its name and text, or why it could not be read.
struct File {
    std::string name, code, error;
};

class Host {
public:
    // shviDir: the shvi folder (the scripts are in its "scripts" folder, the native table in "natives"); empty for
    // tests, which hand scripts and the table over with SetSource and SetNativeTable.
    explicit Host(trainer::Trainer& t, const std::string& shviDir = "") : t_(t) {
        if (!shviDir.empty()) {
            shviDir_ = std::filesystem::path(shviDir);
            folder_ = shviDir_ / "scripts";
        }
    }
    Host(const Host&) = delete;
    Host& operator=(const Host&) = delete;
    ~Host() {
        for (auto& s : scripts_) Stop(*s);
    }

    // Test seams: where the scripts come from (default: the scripts folder), and the native table as text.
    void SetSource(std::function<std::vector<File>()> source) { source_ = std::move(source); }
    bool SetNativeTable(std::string_view json) {
        std::string err;
        if (natives_.Load(json, &err)) return true;
        tableError_ = err;
        return false;
    }

    int Version() const { return version_; }
    bool Loaded() const { return loaded_; }
    const std::vector<std::shared_ptr<Script>>& Scripts() const { return scripts_; }
    Script* Find(const std::string& name) {
        for (auto& s : scripts_)
            if (s->name == name) return s.get();
        return nullptr;
    }
    const std::filesystem::path& Folder() const { return folder_; }
    const NativeTable& Natives() const { return natives_; }

    // "Reload scripts": on the next Tick, outside the menu callback that asks for it.
    void RequestReload() { reload_ = true; }

    // Stops every script and loads the scripts again. Bumps Version(): the plugin rebuilds its menu.
    void LoadAll() {
        for (auto& s : scripts_) Stop(*s);
        scripts_.clear();
        std::vector<File> files = source_ ? source_() : ScanFolder();
        if (!files.empty() && !natives_.Loaded()) LoadNativeTable();
        for (const File& f : files) LoadOne(f);
        loaded_ = true;
        ++version_;
        int failed = 0;
        for (auto& s : scripts_) failed += s->failed ? 1 : 0;
        char b[160];
        std::snprintf(b, sizeof(b), "lua: %zu script(s) loaded, %d of them stopped", scripts_.size(), failed);
        Log(b);
    }

    // Per trainer frame, after Trainer::Tick: loads the scripts once the player exists (and again after "Reload
    // scripts"), runs the ticks that are due, and builds the open script page again when it is due.
    void Tick(shvi::ui::Menu& menu) {
        const trainer::Ctx& c = t_.Context();
        const bool world = trainer::Valid(c.ped);
        if (world && (!loaded_ || reload_)) {
            reload_ = false;
            LoadAll();
        }
        if (!world || !loaded_) return;
        const std::uint32_t now = c.nowMs;
        for (auto& sp : scripts_) {
            Script& s = *sp;
            for (std::size_t i = 0; i < s.ticks.size() && !s.failed; ++i) {
                if (now - s.ticks[i].last < static_cast<std::uint32_t>(s.ticks[i].ms)) continue;
                s.ticks[i].last = now;
                const int ref = s.ticks[i].fn;
                Run(s, kBudgetMs, [ref](lua_State* L) {
                    lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
                    lua_call(L, 0, 0);
                });
            }
        }
        RefreshOpenPage(menu, now);
    }

    // Adds "Scripts" to the menu's root: Reload, one row per script page, one line per script that stopped.
    // Call right after the plugin made a new menu (and Trainer::BuildMenu filled it).
    void BuildMenu(shvi::ui::Menu& menu) {
        using shvi::ui::Page;
        menu_ = &menu;
        lastCurrent_ = nullptr;
        const bool world = trainer::Valid(t_.Context().ped);
        // page functions first, so a script that fails in one is listed with the failed ones below
        for (auto& sp : scripts_)
            for (std::size_t i = 0; i < sp->pages.size(); ++i) {
                sp->pages[i].page = nullptr;
                if (world && !sp->failed && !sp->pages[i].built) BuildPage(*sp, i);
            }
        std::size_t ok = 0;
        for (auto& sp : scripts_) ok += sp->failed ? 0 : 1;
        const std::string where = folder_.empty() ? std::string("shvi\\scripts") : U8(folder_);
        Page& list = menu.AddPage("SCRIPTS");
        char count[32];
        std::snprintf(count, sizeof(count), "%zu/%zu", ok, scripts_.size());
        menu.Root().Submenu("Scripts", list).Tag(count, trainer::Trainer::kTagCount).Hint("Lua scripts from shvi\\scripts: their pages and errors");
        if (!loaded_) {
            list.Button("Scripts load once you are in the world", [] {}).Dim().Hint("The .lua files in " + where + " start with the player");
            return;
        }
        list.Button("Reload scripts", [this] { RequestReload(); })
            .Detail(std::to_string(ok) + " running")
            .Hint("Stops every script and loads the .lua files in " + where + " again");
        bool head = true;
        for (auto& sp : scripts_) {
            if (sp->failed) continue;
            for (std::size_t i = 0; i < sp->pages.size(); ++i) {
                if (head) list.Section("Pages");
                head = false;
                PageDef& d = sp->pages[i];
                Page& p = menu.AddPage(d.title);
                d.page = &p;
                Fill(p, *sp, i);
                list.Submenu(d.title, p).Hint("From " + sp->file);
            }
        }
        head = true;
        for (auto& sp : scripts_) {
            if (!sp->failed) continue;
            if (head) list.Section("Stopped");
            head = false;
            const std::string message = "Lua " + sp->file + ": " + sp->error;
            list.Button(sp->file, [this, message] { t_.Notify(message); }).Tag("ERROR", trainer::Trainer::kTagBlocked).Hint(sp->error);
        }
        if (scripts_.empty())
            list.Button("No scripts yet", [] {}).Dim().Hint("Put .lua files in " + where + ", then Reload scripts. docs/LUA.md has the API.");
    }

private:
    using Body = std::function<void(lua_State*)>;

    static void Log(const std::string& s) { trainer::Trainer::Log(s.size() > 4 * kMaxText ? s.substr(0, 4 * kMaxText) : s); }

    // Control characters become spaces; at most cap bytes (cut on a UTF-8 boundary); no spaces at the ends.
    static std::string Clean(std::string s, std::size_t cap) {
        for (char& c : s)
            if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F) c = ' ';
        if (s.size() > cap) {
            std::size_t n = cap;
            while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
            s.resize(n);
        }
        const std::size_t b = s.find_first_not_of(' ');
        if (b == std::string::npos) return {};
        return s.substr(b, s.find_last_not_of(' ') - b + 1);
    }

    // ---------------------------------------------------------------- running Lua
    // Runs body(L) in protected mode under a time budget. On an error the script stops (Fail) and its state is closed.
    bool Run(Script& s, int budgetMs, const Body& body) {
        if (s.failed || !s.L) return false;
        lua_State* L = s.L;
        if (!lua_checkstack(L, 4)) {
            Fail(s, "the Lua stack is full");
            return false;
        }
        const int top = lua_gettop(L);
        s.budgetMs = budgetMs;
        s.deadline = Clock::now() + std::chrono::milliseconds(budgetMs);
        lua_sethook(L, &BudgetHook, LUA_MASKCOUNT, kHookCount);
        lua_pushcfunction(L, &Host::Traceback);
        lua_pushcfunction(L, &Host::Thunk);
        lua_pushlightuserdata(L, const_cast<Body*>(&body));
        const int rc = lua_pcall(L, 1, 0, top + 1);
        if (rc != LUA_OK) {
            const char* m = lua_tostring(L, -1);
            const std::string message = m ? m : "unknown error";
            lua_settop(L, top);
            Fail(s, message);
            return false;
        }
        lua_settop(L, top);
        return true;
    }
    static int Thunk(lua_State* L) {
        const Body* body = static_cast<const Body*>(lua_touserdata(L, 1));
        lua_settop(L, 0);
        (*body)(L);
        return 0;
    }
    static int Traceback(lua_State* L) {
        const char* m = lua_tostring(L, 1);
        if (!m) m = lua_pushfstring(L, "(error object is a %s value)", luaL_typename(L, 1));
        luaL_traceback(L, L, m, 1);
        return 1;
    }

    // Stops a script for good (until the next load): its pages go, its error is shown and logged.
    void Fail(Script& s, const std::string& message) {
        if (s.failed) return;
        s.failed = true;
        std::string first = Clean(message.substr(0, message.find('\n')), 300);
        s.error = first.empty() ? "stopped" : first;
        Log("lua " + s.name + ": stopped: " + message);
        t_.Notify("Lua " + s.file + " stopped: " + s.error);
        for (auto& p : s.pages)
            for (auto& r : p.rows) r->dead = true;
        CloseState(s);
        ++version_;
    }
    void Stop(Script& s) {
        for (auto& p : s.pages)
            for (auto& r : p.rows) r->dead = true;
        CloseState(s);
    }

    // ---------------------------------------------------------------- loading
    std::vector<File> ScanFolder() {
        namespace fs = std::filesystem;
        std::vector<File> out;
        if (folder_.empty()) return out;
        std::error_code ec;
        fs::create_directories(folder_, ec);  // the folder only: nothing is ever written into it
        std::vector<fs::path> paths;
        for (fs::directory_iterator it(folder_, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code fe;
            if (!it->is_regular_file(fe) || Lower(U8(it->path().extension())) != ".lua") continue;
            paths.push_back(it->path());
        }
        std::sort(paths.begin(), paths.end());
        Log("lua: scripts folder " + U8(folder_) + ", " + std::to_string(paths.size()) + " file(s)");
        for (const fs::path& p : paths) {
            if (out.size() >= kMaxScripts) {
                Log("lua: more than " + std::to_string(kMaxScripts) + " scripts, the others are not loaded");
                break;
            }
            File f;
            f.name = U8(p.filename());
            std::error_code se;
            const auto size = fs::file_size(p, se);
            if (se) f.error = "the file cannot be read";
            else if (size > kFileCap) f.error = "the file is larger than 1 MiB";
            else {
                std::ifstream in(p, std::ios::binary);
                std::ostringstream ss;
                ss << in.rdbuf();
                if (!in) f.error = "the file cannot be read";
                else f.code = ss.str();
            }
            out.push_back(std::move(f));
        }
        return out;
    }

    void LoadNativeTable() {
        const shvi_api* a = shvi::api();
        const std::uint32_t build = a && a->game_build ? a->game_build() : 0;
        if (!build || shviDir_.empty()) {
            tableError_ = "the game build is not known";
            Log("lua: no native table: " + tableError_);
            return;
        }
        const auto path = shviDir_ / "natives" / (std::to_string(build) + ".json");
        std::ifstream in(path, std::ios::binary);
        if (!in) {
            tableError_ = "no file shvi\\natives\\" + std::to_string(build) + ".json";
            Log("lua: no native table: " + tableError_ + "; fro.native needs it, fro.invoke does not");
            return;
        }
        std::ostringstream ss;
        ss << in.rdbuf();
        std::string err;
        if (!natives_.Load(ss.str(), &err)) {
            tableError_ = "shvi\\natives\\" + std::to_string(build) + ".json: " + err;
            Log("lua: native table not read: " + tableError_);
            return;
        }
        Log("lua: native table with " + std::to_string(natives_.Size()) + " natives");
    }

    void LoadOne(const File& f) {
        auto sp = std::make_shared<Script>();
        Script& s = *sp;
        s.host = this;
        s.self = sp;
        s.file = f.name;
        const std::size_t dot = f.name.rfind('.');
        s.name = dot == std::string::npos ? f.name : f.name.substr(0, dot);
        scripts_.push_back(sp);
        if (!f.error.empty()) {
            s.failed = true;
            s.error = f.error;
            Log("lua " + s.name + ": not loaded: " + f.error);
            return;
        }
        s.L = lua_newstate(&Allocate, &s);
        if (!s.L) {
            s.failed = true;
            s.error = "not enough memory for a Lua state";
            Log("lua " + s.name + ": " + s.error);
            return;
        }
        *static_cast<Script**>(lua_getextraspace(s.L)) = &s;
        std::string_view code = f.code;
        if (code.substr(0, 3) == "\xEF\xBB\xBF") code.remove_prefix(3);  // a UTF-8 byte order mark
        const std::string chunk = "@" + f.name;
        s.loading = true;
        Run(s, kLoadBudgetMs, [&](lua_State* L) {
            OpenSandbox(L, s);
            if (luaL_loadbufferx(L, code.data(), code.size(), chunk.c_str(), "t") != LUA_OK) lua_error(L);
            lua_call(L, 0, 0);
        });
        s.loading = false;
        if (s.failed) return;
        const std::uint32_t now = t_.Context().nowMs;
        for (auto& tk : s.ticks) tk.last = now;
        char b[160];
        std::snprintf(b, sizeof(b), ": loaded, %zu page(s), %zu tick(s), %zu KiB", s.pages.size(), s.ticks.size(), s.used / 1024);
        Log("lua " + s.name + b);
    }

    // The sandbox: base (without the loaders), table, string, math and utf8; print logs; the fro table.
    static void OpenSandbox(lua_State* L, Script& s) {
        static const luaL_Reg kLibs[] = {{LUA_GNAME, luaopen_base}, {LUA_TABLIBNAME, luaopen_table}, {LUA_STRLIBNAME, luaopen_string},
                                         {LUA_MATHLIBNAME, luaopen_math}, {LUA_UTF8LIBNAME, luaopen_utf8}};
        for (const luaL_Reg& lib : kLibs) {
            luaL_requiref(L, lib.name, lib.func, 1);
            lua_pop(L, 1);
        }
        for (const char* name : {"dofile", "loadfile", "load", "loadstring", "require"}) {
            lua_pushnil(L);
            lua_setglobal(L, name);
        }
        // Lua runs __gc finalizers, and a message handler called for an error the budget hook raised, with hooks off:
        // the budget could not stop them. So no __gc, and xpcall's handler runs as an ordinary call.
        lua_getglobal(L, "setmetatable");
        lua_pushcclosure(L, &Host::L_setmetatable, 1);
        lua_setglobal(L, "setmetatable");
        lua_pushcfunction(L, &Host::L_xpcall);
        lua_setglobal(L, "xpcall");
        lua_pushlightuserdata(L, &s);
        lua_pushcclosure(L, &Host::L_print, 1);
        lua_setglobal(L, "print");

        static const luaL_Reg kFro[] = {{"page", &Host::L_page},
                                        {"on_tick", &Host::L_on_tick},
                                        {"log", &Host::L_log},
                                        {"notify", &Host::L_notify},
                                        {"native", &Host::L_native},
                                        {"invoke", &Host::L_invoke},
                                        {"native_exists", &Host::L_native_exists},
                                        {"player_ped", &Host::L_player_ped},
                                        {"player_vehicle", &Host::L_player_vehicle},
                                        {"now", &Host::L_now},
                                        {"joaat", &Host::L_joaat},
                                        {nullptr, nullptr}};
        static const luaL_Reg kMemory[] = {{"read", &Host::L_mem_read},
                                           {"write", &Host::L_mem_write},
                                           {"read_bytes", &Host::L_mem_read_bytes},
                                           {"write_bytes", &Host::L_mem_write_bytes},
                                           {"find_pattern", &Host::L_mem_find_pattern},
                                           {"game_base", &Host::L_mem_game_base},
                                           {nullptr, nullptr}};
        static const luaL_Reg kUi[] = {{"button", &Host::L_ui_button}, {"toggle", &Host::L_ui_toggle}, {"int", &Host::L_ui_int},
                                       {"float", &Host::L_ui_float},   {"text", &Host::L_ui_text},     {"hint", &Host::L_ui_hint},
                                       {nullptr, nullptr}};
        lua_newtable(L);
        lua_pushlightuserdata(L, &s);
        luaL_setfuncs(L, kFro, 1);
        lua_newtable(L);
        lua_pushlightuserdata(L, &s);
        luaL_setfuncs(L, kMemory, 1);
        lua_setfield(L, -2, "memory");
        lua_pushlstring(L, s.name.data(), s.name.size());
        lua_setfield(L, -2, "script");
        lua_setglobal(L, "fro");
        lua_newtable(L);
        lua_pushlightuserdata(L, &s);
        luaL_setfuncs(L, kUi, 1);
        s.ui = luaL_ref(L, LUA_REGISTRYINDEX);
    }

    // ---------------------------------------------------------------- pages
    // Runs page `index`'s function: its rows replace the page's rows.
    bool BuildPage(Script& s, std::size_t index) {
        PageDef& d = s.pages[index];
        std::vector<int> old;
        for (auto& r : d.rows) {
            r->dead = true;
            if (r->fn != LUA_NOREF) old.push_back(r->fn);
        }
        std::vector<std::shared_ptr<Row>> rows;
        s.building = &rows;
        s.buildingPage = index;
        const int fn = d.fn, ui = s.ui;
        const bool ok = Run(s, kBudgetMs, [&](lua_State* L) {
            for (int ref : old) luaL_unref(L, LUA_REGISTRYINDEX, ref);
            lua_rawgeti(L, LUA_REGISTRYINDEX, fn);
            lua_rawgeti(L, LUA_REGISTRYINDEX, ui);
            lua_call(L, 1, 0);
        });
        s.building = nullptr;
        if (!ok) return false;
        d.rows = std::move(rows);
        d.built = true;
        d.dirty = false;
        d.builtAt = t_.Context().nowMs;
        return true;
    }

    void Fill(shvi::ui::Page& p, Script& s, std::size_t index) {
        PageDef& d = s.pages[index];
        if (!d.built) {
            p.Section("Shown once you are in the world");
            return;
        }
        for (const auto& r : d.rows) {
            switch (r->kind) {
                case Row::Text: p.Section(r->label); break;
                case Row::Button: p.Button(r->label, [this, r] { OnRow(r); }); break;
                case Row::Toggle: p.Toggle(r->label, &r->on, [this, r] { OnRow(r); }); break;
                case Row::Int: p.Int(r->label, &r->i, r->imin, r->imax, r->istep, [this, r] { OnRow(r); }); break;
                case Row::Float: p.Float(r->label, &r->f, r->fmin, r->fmax, r->fstep, r->decimals, [this, r] { OnRow(r); }); break;
            }
            if (!r->hint.empty()) p.Hint(r->hint);
        }
        if (d.rows.empty()) p.Section("(this page has no rows)");
    }

    // A menu row was used: run its function, then build its page again so the rows show what the script now says.
    void OnRow(const std::shared_ptr<Row>& r) {
        auto s = r->script.lock();
        if (!s || r->dead || s->failed || !s->L) return;
        if (r->page < s->pages.size()) s->pages[r->page].dirty = true;
        if (!trainer::Valid(t_.Context().ped)) {
            t_.Notify("Lua: the player is not in the world yet");
            return;
        }
        const Row& row = *r;
        Run(*s, kBudgetMs, [&row](lua_State* L) {
            lua_rawgeti(L, LUA_REGISTRYINDEX, row.fn);
            int n = 1;
            switch (row.kind) {
                case Row::Toggle: lua_pushboolean(L, row.on); break;
                case Row::Int: lua_pushinteger(L, row.i); break;
                case Row::Float: lua_pushnumber(L, row.f); break;
                default: n = 0; break;
            }
            lua_call(L, n, 0);
        });
    }

    void RefreshOpenPage(shvi::ui::Menu& menu, std::uint32_t now) {
        if (&menu != menu_ || !menu.IsOpen()) {
            lastCurrent_ = nullptr;
            return;
        }
        const shvi::ui::Page* cur = &menu.Current();
        const bool entered = cur != lastCurrent_;
        lastCurrent_ = cur;
        for (auto& sp : scripts_) {
            if (sp->failed) continue;
            for (std::size_t i = 0; i < sp->pages.size(); ++i) {
                PageDef& d = sp->pages[i];
                if (d.page != cur) continue;
                if (!entered && !d.dirty && d.built && now - d.builtAt < kPageRefreshMs) return;
                const std::size_t before = d.page->Items().size();
                if (!BuildPage(*sp, i)) return;  // the script stopped: Version() changed, the plugin rebuilds the menu
                d.page->Clear();
                Fill(*d.page, *sp, i);
                if (d.page->Items().size() != before) menu.RestorePath(menu.Path());  // the cursor lands on a row that exists
                return;
            }
        }
    }

    // ---------------------------------------------------------------- the API's helpers
    static Script& Self(lua_State* L) {
        Script* s = static_cast<Script*>(lua_touserdata(L, lua_upvalueindex(1)));
        if (!s->L) luaL_error(L, "the script has stopped");
        return *s;
    }
    static std::string Text(lua_State* L, int idx) {
        std::size_t n = 0;
        const char* p = luaL_tolstring(L, idx, &n);
        std::string s(p, std::min(n, kMaxText));
        lua_pop(L, 1);
        return s;
    }
    static std::string Label(lua_State* L, int idx, const char* what) {
        std::size_t n = 0;
        const char* p = luaL_checklstring(L, idx, &n);
        std::string s = Clean(std::string(p, n), kMaxLabel);
        if (s.empty()) luaL_error(L, "%s must not be empty", what);
        return s;
    }
    static void PushEntity(lua_State* L, std::uint64_t lo, std::uint64_t hi) {
        lua_createtable(L, 2, 0);
        lua_pushinteger(L, static_cast<lua_Integer>(lo));
        lua_rawseti(L, -2, 1);
        lua_pushinteger(L, static_cast<lua_Integer>(hi));
        lua_rawseti(L, -2, 2);
    }
    static void PushVector(lua_State* L, float x, float y, float z) {
        lua_createtable(L, 0, 3);
        lua_pushnumber(L, x);
        lua_setfield(L, -2, "x");
        lua_pushnumber(L, y);
        lua_setfield(L, -2, "y");
        lua_pushnumber(L, z);
        lua_setfield(L, -2, "z");
    }
    // A number with an integral value (2 and 2.0, not 2.5 or "2").
    static lua_Integer Integer(lua_State* L, int idx, const std::string& what) {
        int isnum = 0;
        const lua_Integer v = lua_type(L, idx) == LUA_TNUMBER ? lua_tointegerx(L, idx, &isnum) : 0;
        if (!isnum) luaL_error(L, "%s: an integer is expected, not %s", what.c_str(), lua_type(L, idx) == LUA_TNUMBER ? "a fraction" : luaL_typename(L, idx));
        return v;
    }
    static double Number(lua_State* L, int idx, const std::string& what) {
        if (lua_type(L, idx) != LUA_TNUMBER) luaL_error(L, "%s: a number is expected, not %s", what.c_str(), luaL_typename(L, idx));
        const double v = lua_tonumber(L, idx);
        if (!std::isfinite(v)) luaL_error(L, "%s: the number must be finite", what.c_str());
        return v;
    }
    static float Float32(lua_State* L, int idx, const std::string& what) {
        const double v = Number(L, idx, what);
        if (std::fabs(v) > static_cast<double>(std::numeric_limits<float>::max())) luaL_error(L, "%s: the number is too large for a float", what.c_str());
        return static_cast<float>(v);
    }
    // An entity reference: {lo, hi} (what fro.player_ped and natives return).
    static void EntityArg(lua_State* L, int idx, const std::string& what, std::uint64_t& lo, std::uint64_t& hi) {
        if (!lua_istable(L, idx)) luaL_error(L, "%s: an entity {lo, hi} is expected, not %s", what.c_str(), luaL_typename(L, idx));
        idx = lua_absindex(L, idx);
        lua_rawgeti(L, idx, 1);
        lua_rawgeti(L, idx, 2);
        if (!lua_isinteger(L, -2) || !lua_isinteger(L, -1)) luaL_error(L, "%s: an entity is {lo, hi} with two integers", what.c_str());
        lo = static_cast<std::uint64_t>(lua_tointeger(L, -2));
        hi = static_cast<std::uint64_t>(lua_tointeger(L, -1));
        lua_pop(L, 2);
    }
    // A vector: {x = , y = , z = } or {x, y, z}.
    static void VectorArg(lua_State* L, int idx, const std::string& what, float v[3]) {
        if (!lua_istable(L, idx)) luaL_error(L, "%s: a vector {x, y, z} is expected, not %s", what.c_str(), luaL_typename(L, idx));
        idx = lua_absindex(L, idx);
        static const char* const kKeys[] = {"x", "y", "z"};
        for (int k = 0; k < 3; ++k) {
            lua_rawgeti(L, idx, k + 1);
            if (lua_isnil(L, -1)) {
                lua_pop(L, 1);
                lua_pushstring(L, kKeys[k]);
                lua_rawget(L, idx);
            }
            v[k] = Float32(L, -1, what + " " + kKeys[k]);
            lua_pop(L, 1);
        }
    }

    // The cells of one native argument of type t.
    static void Arg(lua_State* L, int idx, Type t, std::vector<std::uint64_t>& out, const std::string& what) {
        switch (t) {
            case Type::Int:
            case Type::Uint: {
                const lua_Integer v = Integer(L, idx, what);
                if (v < std::numeric_limits<std::int32_t>::min() || v > static_cast<lua_Integer>(std::numeric_limits<std::uint32_t>::max()))
                    luaL_error(L, "%s: %I does not fit in 32 bits", what.c_str(), v);
                const std::uint32_t u = static_cast<std::uint32_t>(v);
                out.push_back(t == Type::Int ? static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(u))) : u);
                break;
            }
            case Type::Any:
                if (lua_isboolean(L, idx)) out.push_back(lua_toboolean(L, idx) ? 1u : 0u);
                else if (lua_isinteger(L, idx)) out.push_back(static_cast<std::uint64_t>(lua_tointeger(L, idx)));
                else if (lua_type(L, idx) == LUA_TNUMBER) out.push_back(shvi_f2u(Float32(L, idx, what)));
                else luaL_error(L, "%s: a number or a boolean is expected, not %s", what.c_str(), luaL_typename(L, idx));
                break;
            case Type::Bool:
                if (lua_isboolean(L, idx)) out.push_back(lua_toboolean(L, idx) ? 1u : 0u);
                else if (lua_type(L, idx) == LUA_TNUMBER) out.push_back(lua_tonumber(L, idx) != 0 ? 1u : 0u);
                else luaL_error(L, "%s: a boolean is expected, not %s", what.c_str(), luaL_typename(L, idx));
                break;
            case Type::Float: out.push_back(shvi_f2u(Float32(L, idx, what))); break;
            case Type::Entity: {
                std::uint64_t lo = 0, hi = 0;
                EntityArg(L, idx, what, lo, hi);
                out.push_back(lo);
                out.push_back(hi);
                break;
            }
            case Type::Vector3: {
                float v[3];
                VectorArg(L, idx, what, v);
                out.push_back(shvi_f2u(v[0]) | (shvi_f2u(v[1]) << 32));  // x and y share a cell, like the generated wrappers
                out.push_back(shvi_f2u(v[2]));
                break;
            }
            default: luaL_error(L, "%s: this type cannot be passed", what.c_str());
        }
    }
    static int Result(lua_State* L, Type t, int cells, const std::uint64_t* r) {
        switch (t) {
            case Type::Int: lua_pushinteger(L, static_cast<std::int32_t>(static_cast<std::uint32_t>(r[0]))); return 1;
            case Type::Uint: lua_pushinteger(L, static_cast<std::uint32_t>(r[0])); return 1;
            case Type::Any: lua_pushinteger(L, static_cast<lua_Integer>(r[0])); return 1;
            case Type::Bool: lua_pushboolean(L, (r[0] & 0xFF) != 0); return 1;
            case Type::Float: lua_pushnumber(L, shvi_u2f(r[0])); return 1;
            case Type::Entity: PushEntity(L, r[0], r[1]); return 1;
            case Type::Vector3: {
                float v[4];
                std::memcpy(v, r, sizeof(v));
                PushVector(L, v[0], v[1], v[2]);
                return 1;
            }
            case Type::Cells: {
                const int n = std::min(cells, kReturnCells);
                lua_createtable(L, n, 0);
                for (int i = 0; i < n; ++i) {
                    lua_pushinteger(L, static_cast<lua_Integer>(r[i]));
                    lua_rawseti(L, -2, i + 1);
                }
                return 1;
            }
            default: return 0;
        }
    }

    // The name the host binds a native under, from a name ("get_entity_coords" works too) or a hash (an integer,
    // "0x..." or "_0x...").
    std::string Resolve(lua_State* L, int idx) const {
        if (lua_type(L, idx) == LUA_TNUMBER) {
            if (!lua_isinteger(L, idx)) luaL_argerror(L, idx, "a native hash is an integer");
            return natives_.NameOf(static_cast<std::uint64_t>(lua_tointeger(L, idx)));
        }
        if (lua_type(L, idx) != LUA_TSTRING) luaL_argerror(L, idx, "a native name or hash is expected");
        std::size_t n = 0;
        const char* p = lua_tolstring(L, idx, &n);
        std::string s(p, n);
        std::string_view hex = s;
        if (hex.size() > 1 && hex[0] == '_' && hex[1] == '0') hex.remove_prefix(1);
        if (hex.size() > 2 && hex[0] == '0' && (hex[1] == 'x' || hex[1] == 'X')) {
            hex.remove_prefix(2);
            std::uint64_t id = 0;
            if (hex.empty() || hex.size() > 16) luaL_argerror(L, idx, "a hash has 1 to 16 hex digits");
            for (char c : hex) {
                const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
                if (d < 0) luaL_argerror(L, idx, "a hash has 1 to 16 hex digits");
                id = id * 16 + static_cast<std::uint64_t>(d);
            }
            return natives_.NameOf(id);
        }
        return Upper(std::move(s));
    }
    static void CheckCallable(lua_State* L, const std::string& name) {
        if (trainer::ConfidenceOf(name.c_str()) == trainer::Conf::Denied) luaL_error(L, "%s must not be called (the native table marks it)", name.c_str());
        if (!shvi::native_exists(shvi::sdk::EngineHash(name))) luaL_error(L, "%s is not bound in this game build", name.c_str());
    }
    static const std::uint64_t* Call(lua_State* L, const std::string& name, const std::vector<std::uint64_t>& cells) {
        const shvi_api* a = shvi::api();
        a->native_init(shvi::sdk::EngineHash(name));
        for (std::uint64_t c : cells) a->native_push64(c);
        const std::uint64_t* r = a->native_call();
        if (!r) luaL_error(L, "%s: the host returned no result", name.c_str());
        return r;
    }

    // ---------------------------------------------------------------- the base library's replacements
    // setmetatable without __gc. A table gets a finalizer only if its metatable has __gc when it is set, so the check
    // here is enough (a __gc added later is never called).
    static int L_setmetatable(lua_State* L) {
        if (lua_type(L, 2) == LUA_TTABLE) {
            lua_pushliteral(L, "__gc");
            if (lua_rawget(L, 2) != LUA_TNIL) return luaL_error(L, "setmetatable: scripts cannot use __gc (it would run outside the time budget)");
            lua_pop(L, 1);
        }
        lua_pushvalue(L, lua_upvalueindex(1));
        lua_insert(L, 1);
        lua_call(L, lua_gettop(L) - 1, 1);
        return 1;
    }
    // xpcall(f, handler, ...): f runs protected; when it fails, handler(error) runs after the failure returned (there is
    // no debug library to look at the failed stack, so a script sees no difference) and xpcall returns false and what
    // the handler returned, or false and the handler's own error.
    static int L_xpcall(lua_State* L) {
        const int n = lua_gettop(L);
        luaL_checktype(L, 2, LUA_TFUNCTION);
        luaL_checkstack(L, n + 2, "too many arguments");
        lua_pushvalue(L, 1);
        for (int i = 3; i <= n; ++i) lua_pushvalue(L, i);
        if (lua_pcall(L, n - 2, LUA_MULTRET, 0) == LUA_OK) {
            lua_pushboolean(L, 1);
            lua_rotate(L, n + 1, 1);
            return lua_gettop(L) - n;
        }
        lua_pushvalue(L, 2);
        lua_rotate(L, n + 1, 1);
        lua_pcall(L, 1, 1, 0);
        lua_pushboolean(L, 0);
        lua_rotate(L, n + 1, 1);
        return 2;
    }

    // ---------------------------------------------------------------- fro.*
    static int L_print(lua_State* L) {
        Script& s = Self(L);
        std::string line;
        for (int i = 1, n = lua_gettop(L); i <= n && line.size() < kMaxText; ++i) line += (i > 1 ? "\t" : "") + Text(L, i);
        Log("lua " + s.name + ": " + line);
        return 0;
    }
    static int L_log(lua_State* L) {
        Script& s = Self(L);
        Log("lua " + s.name + ": " + Text(L, 1));
        return 0;
    }
    static int L_notify(lua_State* L) {
        Script& s = Self(L);
        const std::string text = Clean(Text(L, 1), 200);
        s.host->t_.Notify(text, false);
        if (text != s.lastNotice) Log("lua " + s.name + ": notify: " + text);  // the log gets each new text once
        s.lastNotice = text;
        return 0;
    }
    static int L_page(lua_State* L) {
        Script& s = Self(L);
        if (!s.loading) return luaL_error(L, "fro.page works only while the script loads (at its top level)");
        const std::string title = Label(L, 1, "a page title");
        luaL_checktype(L, 2, LUA_TFUNCTION);
        if (s.pages.size() >= kMaxPages) return luaL_error(L, "a script has at most %d pages", static_cast<int>(kMaxPages));
        for (const auto& p : s.pages)
            if (p.title == title) return luaL_error(L, "the page '%s' exists already", title.c_str());
        lua_pushvalue(L, 2);
        PageDef d;
        d.title = title;
        d.fn = luaL_ref(L, LUA_REGISTRYINDEX);
        s.pages.push_back(std::move(d));
        return 0;
    }
    static int L_on_tick(lua_State* L) {
        Script& s = Self(L);
        if (!s.loading) return luaL_error(L, "fro.on_tick works only while the script loads (at its top level)");
        const lua_Integer ms = luaL_checkinteger(L, 1);
        if (ms < kMinTickMs || ms > kMaxTickMs) return luaL_error(L, "fro.on_tick: the interval is %d to %d ms, not %I", kMinTickMs, kMaxTickMs, ms);
        luaL_checktype(L, 2, LUA_TFUNCTION);
        if (s.ticks.size() >= kMaxTicks) return luaL_error(L, "a script has at most %d ticks", static_cast<int>(kMaxTicks));
        lua_pushvalue(L, 2);
        s.ticks.push_back({static_cast<int>(ms), luaL_ref(L, LUA_REGISTRYINDEX), 0});
        return 0;
    }
    static int L_native(lua_State* L) {
        Script& s = Self(L);
        const Host& h = *s.host;
        const std::string name = h.Resolve(L, 1);
        if (!h.natives_.Loaded())
            return luaL_error(L, "fro.native: no native table (%s); fro.invoke takes an explicit signature", h.tableError_.c_str());
        const NativeSig* sig = h.natives_.Find(name);
        if (!sig) return luaL_error(L, "%s is not in the native table", name.c_str());
        if (!sig->unsupported.empty())
            return luaL_error(L, "%s has a type fro.native cannot convert (%s): use fro.invoke", name.c_str(), sig->unsupported.c_str());
        const int given = lua_gettop(L) - 1;
        if (given != static_cast<int>(sig->params.size()))
            return luaL_error(L, "%s takes %d argument(s), %d given", name.c_str(), static_cast<int>(sig->params.size()), given);
        std::vector<std::uint64_t> cells;
        for (int i = 0; i < given; ++i) Arg(L, i + 2, sig->params[static_cast<std::size_t>(i)], cells, name + " argument " + std::to_string(i + 1));
        if (static_cast<int>(cells.size()) > kMaxCells) return luaL_error(L, "%s: more than %d argument cells", name.c_str(), kMaxCells);
        CheckCallable(L, name);
        return Result(L, sig->ret, sig->retCells, Call(L, name, cells));
    }
    static int L_invoke(lua_State* L) {
        Script& s = Self(L);
        const Host& h = *s.host;
        const std::string name = h.Resolve(L, 1);
        luaL_checktype(L, 2, LUA_TTABLE);
        std::vector<Type> params;
        lua_getfield(L, 2, "args");
        if (!lua_isnil(L, -1)) {
            if (!lua_istable(L, -1)) return luaL_error(L, "fro.invoke: args is a list of type names");
            const lua_Integer n = luaL_len(L, -1);
            if (n < 0 || n > kMaxCells) return luaL_error(L, "fro.invoke: at most %d arguments", kMaxCells);
            for (lua_Integer i = 1; i <= n; ++i) {
                lua_rawgeti(L, -1, i);
                const char* tn = lua_tostring(L, -1);
                const Type t = tn ? ParseType(Lower(tn), true) : Type::Unsupported;
                if (t == Type::Unsupported || t == Type::Void || t == Type::Cells)
                    return luaL_error(L, "fro.invoke: argument type %d ('%s') is not one of int, uint, any, bool, float, entity, vector3",
                                      static_cast<int>(i), tn ? tn : "?");
                params.push_back(t);
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
        lua_getfield(L, 2, "returns");
        Type ret = Type::Void;
        int retCells = 0;
        if (!lua_isnil(L, -1)) {
            const char* tn = lua_tostring(L, -1);
            ret = tn ? ParseType(Lower(tn), true, &retCells) : Type::Unsupported;
            if (ret == Type::Unsupported) return luaL_error(L, "fro.invoke: '%s' is not a return type", tn ? tn : "?");
        }
        lua_pop(L, 1);
        const int given = lua_gettop(L) - 2;
        if (given != static_cast<int>(params.size()))
            return luaL_error(L, "fro.invoke %s: the signature has %d argument(s), %d given", name.c_str(), static_cast<int>(params.size()), given);
        std::vector<std::uint64_t> cells;
        for (int i = 0; i < given; ++i) Arg(L, i + 3, params[static_cast<std::size_t>(i)], cells, name + " argument " + std::to_string(i + 1));
        if (static_cast<int>(cells.size()) > kMaxCells) return luaL_error(L, "%s: more than %d argument cells", name.c_str(), kMaxCells);
        if (const NativeSig* sig = h.natives_.Find(name); sig && sig->args >= 0 && sig->args != static_cast<int>(cells.size()))
            return luaL_error(L, "fro.invoke %s: the signature has %d cell(s), the native table says %d", name.c_str(), static_cast<int>(cells.size()), sig->args);
        CheckCallable(L, name);
        return Result(L, ret, retCells, Call(L, name, cells));
    }
    static int L_native_exists(lua_State* L) {
        Script& s = Self(L);
        const std::string name = s.host->Resolve(L, 1);
        lua_pushboolean(L, trainer::ConfidenceOf(name.c_str()) != trainer::Conf::Denied && shvi::native_exists(shvi::sdk::EngineHash(name)));
        return 1;
    }
    static int L_player_ped(lua_State* L) {
        const trainer::Ctx& c = Self(L).host->t_.Context();
        if (!trainer::Valid(c.ped)) lua_pushnil(L);
        else PushEntity(L, c.ped.lo, c.ped.hi);
        return 1;
    }
    static int L_player_vehicle(lua_State* L) {
        const trainer::Ctx& c = Self(L).host->t_.Context();
        if (!c.inVehicle || !trainer::Valid(c.veh)) lua_pushnil(L);
        else PushEntity(L, c.veh.lo, c.veh.hi);
        return 1;
    }
    static int L_now(lua_State* L) {
        lua_pushinteger(L, Self(L).host->t_.Context().nowMs);
        return 1;
    }
    static int L_joaat(lua_State* L) {
        Self(L);
        std::size_t n = 0;
        const char* p = luaL_checklstring(L, 1, &n);
        lua_pushinteger(L, trainer::HashName32(std::string_view(p, n)));
        return 1;
    }

    // ---------------------------------------------------------------- fro.memory
    static std::uintptr_t Address(lua_State* L, int idx) {
        std::uint64_t a = 0;
        if (lua_isinteger(L, idx)) a = static_cast<std::uint64_t>(lua_tointeger(L, idx));
        else if (lua_type(L, idx) == LUA_TSTRING) {
            std::string_view s = lua_tostring(L, idx);
            if (s.size() < 3 || s[0] != '0' || (s[1] != 'x' && s[1] != 'X') || s.size() > 18) luaL_argerror(L, idx, "an address is an integer or a \"0x...\" string");
            for (char c : s.substr(2)) {
                const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
                if (d < 0) luaL_argerror(L, idx, "an address is an integer or a \"0x...\" string");
                a = a * 16 + static_cast<std::uint64_t>(d);
            }
        } else luaL_argerror(L, idx, "an address is an integer or a \"0x...\" string");
        if (!a) luaL_argerror(L, idx, "the address is 0");
        return static_cast<std::uintptr_t>(a);
    }
    static const mem::TypeInfo& MemType(lua_State* L, int idx) {
        const char* n = luaL_checkstring(L, idx);
        const mem::TypeInfo* t = mem::FindType(n);
        if (!t) luaL_argerror(L, idx, "the type is one of bool, int8, uint8, int16, uint16, int32, uint32, int64, uint64, pointer, float, double");
        return *t;
    }
    static int Failure(lua_State* L, const std::string& why) {
        lua_pushnil(L);
        lua_pushlstring(L, why.data(), why.size());
        return 2;
    }
    static std::string Hex(std::uintptr_t a) {
        char b[24];
        std::snprintf(b, sizeof(b), "0x%llX", static_cast<unsigned long long>(a));
        return b;
    }
#if defined(_WIN32)
    static int L_mem_read(lua_State* L) {
        Self(L);
        const std::uintptr_t at = Address(L, 1);
        const mem::TypeInfo& t = MemType(L, 2);
        std::uint8_t b[8] = {};
        if (!mem::Read(b, at, static_cast<std::size_t>(t.size))) return Failure(L, "cannot read " + std::string(t.name) + " at " + Hex(at));
        switch (t.kind) {
            case mem::TypeInfo::Bool: lua_pushboolean(L, b[0] != 0); break;
            case mem::TypeInfo::Float: {
                float f;
                std::memcpy(&f, b, 4);
                lua_pushnumber(L, f);
                break;
            }
            case mem::TypeInfo::Double: {
                double d;
                std::memcpy(&d, b, 8);
                lua_pushnumber(L, d);
                break;
            }
            default: {
                std::uint64_t u = 0;
                std::memcpy(&u, b, static_cast<std::size_t>(t.size));
                const int bits = t.size * 8;
                if (t.kind == mem::TypeInfo::Signed && bits < 64 && ((u >> (bits - 1)) & 1)) u |= ~0ull << bits;  // sign-extend
                lua_pushinteger(L, static_cast<lua_Integer>(u));
            }
        }
        return 1;
    }
    static int L_mem_write(lua_State* L) {
        Self(L);
        const std::uintptr_t at = Address(L, 1);
        const mem::TypeInfo& t = MemType(L, 2);
        std::uint8_t b[8] = {};
        const std::string what = std::string("fro.memory.write ") + t.name;
        switch (t.kind) {
            case mem::TypeInfo::Bool:
                if (!lua_isboolean(L, 3)) luaL_argerror(L, 3, "a boolean is expected");
                b[0] = static_cast<std::uint8_t>(lua_toboolean(L, 3) ? 1 : 0);
                break;
            case mem::TypeInfo::Float: {
                const float f = Float32(L, 3, what);
                std::memcpy(b, &f, 4);
                break;
            }
            case mem::TypeInfo::Double: {
                const double d = Number(L, 3, what);
                std::memcpy(b, &d, 8);
                break;
            }
            default: {
                const lua_Integer v = Integer(L, 3, what);
                const int bits = t.size * 8;
                if (bits < 64) {
                    const lua_Integer lo = t.kind == mem::TypeInfo::Signed ? -(1ll << (bits - 1)) : 0;
                    const lua_Integer hi = t.kind == mem::TypeInfo::Signed ? (1ll << (bits - 1)) - 1 : (1ll << bits) - 1;
                    if (v < lo || v > hi) luaL_error(L, "%s: %I does not fit", what.c_str(), v);
                }
                const std::uint64_t u = static_cast<std::uint64_t>(v);
                std::memcpy(b, &u, static_cast<std::size_t>(t.size));
            }
        }
        if (!mem::Write(at, b, static_cast<std::size_t>(t.size))) return Failure(L, "cannot write " + std::string(t.name) + " at " + Hex(at) + " (not read-write data)");
        lua_pushboolean(L, 1);
        return 1;
    }
    static int L_mem_read_bytes(lua_State* L) {
        Self(L);
        const std::uintptr_t at = Address(L, 1);
        const lua_Integer n = luaL_checkinteger(L, 2);
        if (n < 1 || n > static_cast<lua_Integer>(kMaxBytes)) luaL_argerror(L, 2, "1 to 65536 bytes");
        std::string b(static_cast<std::size_t>(n), '\0');
        if (!mem::Read(b.data(), at, b.size())) return Failure(L, "cannot read " + std::to_string(n) + " byte(s) at " + Hex(at));
        lua_pushlstring(L, b.data(), b.size());
        return 1;
    }
    static int L_mem_write_bytes(lua_State* L) {
        Self(L);
        const std::uintptr_t at = Address(L, 1);
        std::size_t n = 0;
        const char* p = luaL_checklstring(L, 2, &n);
        if (n < 1 || n > kMaxBytes) luaL_argerror(L, 2, "1 to 65536 bytes");
        if (!mem::Write(at, p, n)) return Failure(L, "cannot write " + std::to_string(n) + " byte(s) at " + Hex(at) + " (not read-write data)");
        lua_pushboolean(L, 1);
        return 1;
    }
    static int L_mem_find_pattern(lua_State* L) {
        Script& s = Self(L);
        Host& h = *s.host;
        const std::string text = luaL_checkstring(L, 1);
        const std::string module = luaL_optstring(L, 2, "game");
        const std::string section = luaL_optstring(L, 3, ".text");
        std::vector<std::uint8_t> bytes, mask;
        if (!mem::ParsePattern(text, bytes, mask)) luaL_argerror(L, 1, "a pattern is up to 256 hex bytes or ?? separated by spaces, with one fixed byte at least");
        if (section.empty() || section.size() > 8) luaL_argerror(L, 3, "a section name has 1 to 8 characters");
        std::string key = module + "|" + section + "|";
        for (std::size_t i = 0; i < bytes.size(); ++i) key += mask[i] ? Hex(bytes[i]) + " " : std::string("? ");
        if (auto it = h.patterns_.find(key); it != h.patterns_.end()) {
            lua_pushinteger(L, static_cast<lua_Integer>(it->second));
            return 1;
        }
        const auto t0 = Clock::now();
        std::string err;
        const std::uintptr_t found = mem::FindPattern(module, section, bytes, mask, &err);
        s.deadline += Clock::now() - t0;  // a scan does not count against the script's budget
        if (!found) return Failure(L, err);
        if (module == "game") h.patterns_[key] = found;  // the game image does not move: later scans are free
        lua_pushinteger(L, static_cast<lua_Integer>(found));
        return 1;
    }
    static int L_mem_game_base(lua_State* L) {
        Self(L);
        const std::uintptr_t base = mem::GameBase();
        if (base) lua_pushinteger(L, static_cast<lua_Integer>(base));
        else lua_pushnil(L);
        return 1;
    }
#else
    static int L_mem_read(lua_State* L) { return Failure(L, "fro.memory needs Windows"); }
    static int L_mem_write(lua_State* L) { return Failure(L, "fro.memory needs Windows"); }
    static int L_mem_read_bytes(lua_State* L) { return Failure(L, "fro.memory needs Windows"); }
    static int L_mem_write_bytes(lua_State* L) { return Failure(L, "fro.memory needs Windows"); }
    static int L_mem_find_pattern(lua_State* L) { return Failure(L, "fro.memory needs Windows"); }
    static int L_mem_game_base(lua_State* L) {
        lua_pushnil(L);
        return 1;
    }
#endif

    // ---------------------------------------------------------------- ui.* (inside a page function)
    static std::vector<std::shared_ptr<Row>>& Rows(lua_State* L, Script& s) {
        if (!s.building) luaL_error(L, "ui.* works only inside the page function");
        if (s.building->size() >= kMaxRows) luaL_error(L, "a page has at most %d rows", static_cast<int>(kMaxRows));
        return *s.building;
    }
    static std::shared_ptr<Row> NewRow(Script& s, Row::Kind kind, std::string label) {
        auto r = std::make_shared<Row>();
        r->kind = kind;
        r->label = std::move(label);
        r->page = s.buildingPage;
        r->script = s.self;
        return r;
    }
    // What get gives: get() when it is a function, else get itself. Leaves the value on the stack.
    static void PushGet(lua_State* L, int idx) {
        if (lua_type(L, idx) == LUA_TFUNCTION) {
            lua_pushvalue(L, idx);
            lua_call(L, 0, 1);
        } else {
            lua_pushvalue(L, idx);
        }
    }
    static int Setter(lua_State* L, int idx, const std::string& what) {
        if (lua_type(L, idx) != LUA_TFUNCTION) luaL_error(L, "%s: the setter (argument %d) must be a function", what.c_str(), idx);
        lua_pushvalue(L, idx);
        return luaL_ref(L, LUA_REGISTRYINDEX);
    }
    static int L_ui_button(lua_State* L) {
        Script& s = Self(L);
        auto& rows = Rows(L, s);
        auto r = NewRow(s, Row::Button, Label(L, 1, "ui.button's label"));
        luaL_checktype(L, 2, LUA_TFUNCTION);
        lua_pushvalue(L, 2);
        r->fn = luaL_ref(L, LUA_REGISTRYINDEX);
        rows.push_back(std::move(r));
        return 0;
    }
    static int L_ui_toggle(lua_State* L) {
        Script& s = Self(L);
        auto& rows = Rows(L, s);
        auto r = NewRow(s, Row::Toggle, Label(L, 1, "ui.toggle's label"));
        const std::string what = "ui.toggle '" + r->label + "'";
        PushGet(L, 2);
        r->on = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        r->fn = Setter(L, 3, what);
        rows.push_back(std::move(r));
        return 0;
    }
    static int L_ui_int(lua_State* L) {
        Script& s = Self(L);
        auto& rows = Rows(L, s);
        auto r = NewRow(s, Row::Int, Label(L, 1, "ui.int's label"));
        const std::string what = "ui.int '" + r->label + "'";
        const lua_Integer mn = Integer(L, 2, what + " min"), mx = Integer(L, 3, what + " max");
        const lua_Integer step = lua_isnoneornil(L, 6) ? 1 : Integer(L, 6, what + " step");
        constexpr lua_Integer kLo = std::numeric_limits<int>::min(), kHi = std::numeric_limits<int>::max();
        if (mn > mx || mn < kLo || mx > kHi) luaL_error(L, "%s: min must not be above max, both in 32 bits", what.c_str());
        if (step < 1 || step > kHi) luaL_error(L, "%s: the step is at least 1", what.c_str());
        PushGet(L, 4);
        const double v = Number(L, -1, what + " value");
        lua_pop(L, 1);
        r->imin = static_cast<int>(mn);
        r->imax = static_cast<int>(mx);
        r->istep = static_cast<int>(step);
        r->i = static_cast<int>(std::clamp(static_cast<lua_Integer>(std::llround(std::clamp(v, -9.0e18, 9.0e18))), mn, mx));
        r->fn = Setter(L, 5, what);
        rows.push_back(std::move(r));
        return 0;
    }
    static int L_ui_float(lua_State* L) {
        Script& s = Self(L);
        auto& rows = Rows(L, s);
        auto r = NewRow(s, Row::Float, Label(L, 1, "ui.float's label"));
        const std::string what = "ui.float '" + r->label + "'";
        const float mn = Float32(L, 2, what + " min"), mx = Float32(L, 3, what + " max");
        const float step = lua_isnoneornil(L, 6) ? 0.1f : Float32(L, 6, what + " step");
        const lua_Integer decimals = lua_isnoneornil(L, 7) ? 2 : Integer(L, 7, what + " decimals");
        if (mn > mx) luaL_error(L, "%s: min must not be above max", what.c_str());
        if (!(step > 0)) luaL_error(L, "%s: the step must be above 0", what.c_str());
        if (decimals < 0 || decimals > 6) luaL_error(L, "%s: 0 to 6 decimals", what.c_str());
        PushGet(L, 4);
        const float v = Float32(L, -1, what + " value");
        lua_pop(L, 1);
        r->fmin = mn;
        r->fmax = mx;
        r->fstep = step;
        r->decimals = static_cast<int>(decimals);
        r->f = std::clamp(v, mn, mx);
        r->fn = Setter(L, 5, what);
        rows.push_back(std::move(r));
        return 0;
    }
    static int L_ui_text(lua_State* L) {
        Script& s = Self(L);
        auto& rows = Rows(L, s);
        rows.push_back(NewRow(s, Row::Text, Label(L, 1, "ui.text's text")));
        return 0;
    }
    static int L_ui_hint(lua_State* L) {
        Script& s = Self(L);
        if (!s.building) return luaL_error(L, "ui.* works only inside the page function");
        if (s.building->empty()) return luaL_error(L, "ui.hint describes the row added last: add a row first");
        std::size_t n = 0;
        const char* p = luaL_checklstring(L, 1, &n);
        s.building->back()->hint = Clean(std::string(p, n), 200);
        return 0;
    }

    trainer::Trainer& t_;
    std::filesystem::path shviDir_, folder_;
    std::function<std::vector<File>()> source_;
    NativeTable natives_;
    std::string tableError_ = "not loaded yet";
    std::vector<std::shared_ptr<Script>> scripts_;
    std::map<std::string, std::uintptr_t> patterns_;  // fro.memory.find_pattern results in the game image
    bool loaded_ = false, reload_ = false;
    int version_ = 0;
    shvi::ui::Menu* menu_ = nullptr;  // the menu BuildMenu filled last
    const shvi::ui::Page* lastCurrent_ = nullptr;
};

}  // namespace fro::lua
