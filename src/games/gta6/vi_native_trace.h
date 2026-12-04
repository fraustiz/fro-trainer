// GAME-SPECIFIC: GTA VI. The native call tracer (docs/CONSOLE.md, "Tracer").
//
// Detours on the native handlers of the installed native table, in three modes:
//   * Env:     armed at start by SHVI_TRACE_NATIVES=NAME,NAME,... and/or SHVI_TRACE_RVA_RANGE=0xLO-0xHI: every
//              call is logged to shvi.log with its raw cells, the 32 bytes behind any cell that points into
//              readable memory, and the result (at most 300 lines per native, 40 for the range). Unchanged
//              from the first tracer.
//   * Decoded: armed from the console (trace NAME | PREFIX* | 0xID, the VI_TRACE_COMMAND binding): each distinct
//              call the game makes (same arguments and result = same call) goes to shvi\trace.log once, decoded
//              by the table's parameter types, with the OS thread and the calling script thread; at most 40 per
//              native. Calls made by the core and the plugins (inside the tick) are not traced.
//   * Count:   trace count [s]: every native of the table counts the game's calls for s seconds, then the
//              sorted list goes to shvi\trace.log.
//
// One slot per native of the table, each with a 32-byte thunk (mov rdx, slot; mov rax, Entry; jmp rax) that a
// MinHook detour on the handler jumps to: handlers take only rcx (the ViNativeContext), so rdx is free. A hook is
// created the first time its native is traced (after checking the handler still carries the table's id), then
// only enabled and disabled. Slots, thunks and hooks are never freed: a game thread may still be inside one.
//
// The decoded and count modes follow ViceHook's tracer (MIT, Copyright (c) 2026 Ethan Aldrich, see NOTICE),
// written again for this core.
#pragma once
#include "core/log.h"
#include "core/native_console.h"
#include "core/native_context.h"
#include "core/native_table.h"
#include "games/gta6/vi_script.h"

#include <MinHook.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

namespace shvi::gta6::trace {

inline constexpr int kEnvLines = 300, kEnvRangeLines = 40, kLinesPerNative = 40, kMaxDecoded = 1000;
inline constexpr std::size_t kEnvMaxNatives = 160;  // the first tracer's slot count, kept
inline constexpr std::uint32_t kMaxArgCells = 32;
inline constexpr std::size_t kThunkSize = 32;

enum class Mode : std::uint8_t { Off, Env, Decoded, Count };

struct Slot {
    console::Sig sig;
    void* target = nullptr;                    // the handler, or null when the table's rva is outside the image
    rage::ViNativeHandler original = nullptr;  // MinHook's trampoline
    bool created = false, enabled = false, envArmed = false;  // State::mu
    std::atomic<Mode> mode{Mode::Off};
    std::atomic<std::uint64_t> calls{0};
    std::atomic<int> lines{0};
    int max = kEnvLines;                       // Env: lines per native
    std::unordered_set<std::uint64_t> seen;    // Decoded: calls already written (State::mu)
};

struct State {
    std::mutex mu;
    std::vector<console::Sig> sigs;  // the table, sorted by name
    std::unique_ptr<Slot[]> slots;   // one per sig, same order
    std::size_t count = 0;
    std::uint8_t* thunks = nullptr;
    std::uintptr_t imageBase = 0;
    std::size_t imageSize = 0;
    std::wstring logPath;
    FILE* file = nullptr;
    Mode session = Mode::Off;  // what the console armed
    std::uint64_t startedMs = 0, endMs = 0;
    std::atomic<bool> counting{false};
    std::string notice;  // one-shot, for Poll
    std::uint64_t (*clock)() = nullptr;
};
inline State g_state;
inline thread_local bool t_ours = false;             // set around the core's tick: its calls are not traced
inline thread_local void* t_scriptThread = nullptr;  // the script thread script_call is running on this OS thread

inline std::uint64_t NowMs() { return g_state.clock ? g_state.clock() : GetTickCount64(); }

inline bool SehThreadProgram(std::uintptr_t thread, std::uint32_t* name) {
    __try {
        std::uintptr_t root = script::ThreadView(thread).RootProgram();
        *name = root ? script::ProgramView(root).NameHash() : 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline bool SehRead(std::uint64_t p, void* out, std::size_t n) {
    if (p < 0x10000 || p > 0x7FFFFFFFFFFFull) return false;
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(p), n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// State::mu held.
inline void WriteLocked(const std::string& text) {
    State& s = g_state;
    if (!s.file && !s.logPath.empty()) s.file = _wfsopen(s.logPath.c_str(), L"a", _SH_DENYWR);
    if (!s.file) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::fprintf(s.file, "%02u:%02u:%02u.%03u %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, text.c_str());
    std::fflush(s.file);
}

// --- Env mode: the first tracer's raw lines in shvi.log -----------------------------------------------------
inline void RawLog(const Slot& s, const rage::ViNativeContext* c, bool after) {
    if (!c || !c->args) return;
    std::string m = s.sig.name + (after ? " ret" : " (");
    char b[160];
    std::uint32_t n = c->argCount < 8 ? c->argCount : 8;
    if (!after) {
        for (std::uint32_t i = 0; i < n; ++i) {
            std::snprintf(b, sizeof(b), "%s0x%llX", i ? ", " : "", static_cast<unsigned long long>(c->args[i]));
            m += b;
        }
        m += ")";
    } else if (c->ret && c->retCount) {
        std::snprintf(b, sizeof(b), " 0x%llX", static_cast<unsigned long long>(c->ret[0]));
        m += b;
    }
    for (std::uint32_t i = 0; i < n; ++i) {
        std::uint8_t d[32];
        if (!SehRead(c->args[i], d, sizeof d)) continue;
        std::snprintf(b, sizeof(b), " | [%u]", i);
        m += b;
        for (int k = 0; k < 32; k += 4) {
            std::uint32_t w;
            std::memcpy(&w, d + k, 4);
            std::snprintf(b, sizeof(b), " %08X", w);
            m += b;
        }
    }
    SHVI_LOG("trace: %s", m.c_str());
}

// --- Decoded mode -------------------------------------------------------------------------------------------
inline void Decoded(Slot& s, const std::uint64_t* args, std::uint32_t argc, const rage::ViNativeContext* c) {
    int want = s.sig.ret == console::Type::None ? 0 : s.sig.retCells;
    int have = 0;
    std::uint64_t ret[4] = {};
    if (want && c->ret && c->retCount) {
        have = want < static_cast<int>(c->retCount) ? want : static_cast<int>(c->retCount);
        if (have > 4) have = 4;
        std::memcpy(ret, c->ret, static_cast<std::size_t>(have) * sizeof(std::uint64_t));
    }
    const std::uint64_t argc64 = argc;
    std::uint64_t h = console::Fnv1a64(&argc64, 1);
    h = console::Fnv1a64(args, argc, h);
    h = console::Fnv1a64(ret, static_cast<std::size_t>(have), h);

    std::lock_guard lock(g_state.mu);
    if (s.mode.load(std::memory_order_relaxed) != Mode::Decoded || s.lines.load() >= kLinesPerNative) return;
    if (!s.seen.insert(h).second) return;  // the same call again
    int n = s.lines.fetch_add(1) + 1;
    char head[96];  // the OS thread, and the script thread (with its program) when script_call is running one
    if (t_scriptThread) {
        std::uint32_t prog = 0;
        SehThreadProgram(reinterpret_cast<std::uintptr_t>(t_scriptThread), &prog);
        std::snprintf(head, sizeof head, "tid %lu script %p prog 0x%08X", GetCurrentThreadId(), t_scriptThread, prog);
    } else {
        std::snprintf(head, sizeof head, "tid %lu", GetCurrentThreadId());
    }
    std::string line = std::string("[") + head + "] " + s.sig.name + "(" +
                       console::FormatArgs(&s.sig, args, static_cast<int>(argc), console::PeekCString) + ")";
    if (want && have) line += " -> " + console::FormatValue(s.sig.ret, ret, have, console::PeekCString);
    else if (want) line += " -> (result not read by the caller)";
    WriteLocked(line);
    if (n == kLinesPerNative)
        WriteLocked(s.sig.name + ": " + std::to_string(kLinesPerNative) + " distinct calls written; later ones are only counted");
}

// Every traced handler lands here through its thunk (rcx = the context, rdx = the slot).
inline void Entry(rage::ViNativeContext* c, Slot* s) {
    const Mode m = s->mode.load(std::memory_order_relaxed);
    // argCount < 0 is the engine asking the handler for its id (vi_script.h HandlerId): never touched.
    if (!c || static_cast<std::int32_t>(c->argCount) < 0 || m == Mode::Off) return s->original(c);
    if (m == Mode::Env) {
        bool log = s->lines.fetch_add(1, std::memory_order_relaxed) < s->max;
        if (log) RawLog(*s, c, false);
        s->original(c);
        if (log) RawLog(*s, c, true);
        return;
    }
    if (t_ours) return s->original(c);
    if (m == Mode::Count) {
        s->calls.fetch_add(1, std::memory_order_relaxed);
        return s->original(c);
    }
    std::uint64_t args[kMaxArgCells];
    std::uint32_t argc = c->args ? (c->argCount < kMaxArgCells ? c->argCount : kMaxArgCells) : 0;
    if (argc) std::memcpy(args, c->args, argc * sizeof(std::uint64_t));  // the handler may write over them
    s->original(c);
    s->calls.fetch_add(1, std::memory_order_relaxed);
    if (s->lines.load(std::memory_order_relaxed) < kLinesPerNative) Decoded(*s, args, argc, c);
}

// --- setup (State::mu held) ---------------------------------------------------------------------------------
inline bool EnsureSlotsLocked() {
    State& st = g_state;
    if (st.slots) return true;
    if (st.sigs.empty()) return false;
    MH_STATUS mh = MH_Initialize();
    if (mh != MH_OK && mh != MH_ERROR_ALREADY_INITIALIZED) return false;
    const std::size_t n = st.sigs.size();
    auto* code = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, n * kThunkSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!code) return false;
    st.slots = std::make_unique<Slot[]>(n);
    const auto entry = reinterpret_cast<std::uint64_t>(&Entry);
    for (std::size_t i = 0; i < n; ++i) {
        Slot& s = st.slots[i];
        s.sig = st.sigs[i];
        if (s.sig.rva && static_cast<std::size_t>(s.sig.rva) + 32 <= st.imageSize)
            s.target = reinterpret_cast<void*>(st.imageBase + s.sig.rva);
        std::uint8_t* t = code + i * kThunkSize;
        const auto slot = reinterpret_cast<std::uint64_t>(&s);
        std::memset(t, 0xCC, kThunkSize);
        t[0] = 0x48, t[1] = 0xBA;  // mov rdx, imm64
        std::memcpy(t + 2, &slot, 8);
        t[10] = 0x48, t[11] = 0xB8;  // mov rax, imm64
        std::memcpy(t + 12, &entry, 8);
        t[20] = 0xFF, t[21] = 0xE0;  // jmp rax
    }
    DWORD old = 0;
    VirtualProtect(code, n * kThunkSize, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), code, n * kThunkSize);
    st.thunks = code;
    st.count = n;
    return true;
}

// As the profile reads it at bind time: the id sits in the cold block past the handler's body, so up to a page
// is scanned in place; a read past the mapping is caught.
inline bool SehHandlerIdAt(std::uintptr_t fn, std::uint64_t* id) {
    __try {
        auto v = script::HandlerId(reinterpret_cast<const std::uint8_t*>(fn), 4096);
        if (!v) return false;
        *id = *v;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The hook exists (created now if needed, after checking the handler still carries the table's id).
inline bool HookableLocked(Slot& s) {
    if (s.created) return true;
    if (!s.target) return false;
    std::uint64_t id = 0;
    if (!SehHandlerIdAt(reinterpret_cast<std::uintptr_t>(s.target), &id) || id != s.sig.id) return false;
    void* original = nullptr;
    void* thunk = g_state.thunks + (&s - g_state.slots.get()) * kThunkSize;
    if (MH_CreateHook(s.target, thunk, &original) != MH_OK) return false;
    s.original = reinterpret_cast<rage::ViNativeHandler>(original);
    s.created = true;
    return true;
}

inline void QueueEnableLocked(Slot& s) {
    if (s.enabled) return;
    if (MH_QueueEnableHook(s.target) == MH_OK) s.enabled = true;
}
inline void QueueDisableLocked(Slot& s) {
    if (!s.enabled || s.envArmed) return;
    if (MH_QueueDisableHook(s.target) == MH_OK) s.enabled = false;
}

// --- console commands (State::mu held) ----------------------------------------------------------------------
inline std::string StatusLocked() {
    State& st = g_state;
    if (st.session == Mode::Count) {
        std::uint64_t now = NowMs();
        return "counting every native's calls, " + std::to_string(st.endMs > now ? (st.endMs - now + 999) / 1000 : 0) +
               " s left (untrace stops now)";
    }
    if (st.session != Mode::Decoded) return "the tracer is off (trace NAME | PREFIX* | 0xID, trace count [s])";
    std::size_t natives = 0;
    std::uint64_t calls = 0;
    int lines = 0;
    for (std::size_t i = 0; i < st.count; ++i)
        if (st.slots[i].mode.load() == Mode::Decoded) {
            ++natives;
            calls += st.slots[i].calls.load();
            lines += st.slots[i].lines.load();
        }
    return "tracing " + std::to_string(natives) + " natives: " + std::to_string(calls) + " calls, " + std::to_string(lines) +
           " distinct lines in shvi\\trace.log";
}

inline void RestoreLocked(Slot& s) {
    s.mode.store(s.envArmed ? Mode::Env : Mode::Off);
    QueueDisableLocked(s);
}

inline std::string StopLocked() {
    State& st = g_state;
    char b[256];
    if (st.session == Mode::Decoded) {
        std::vector<Slot*> traced;
        for (std::size_t i = 0; i < st.count; ++i)
            if (st.slots[i].mode.load() == Mode::Decoded) traced.push_back(&st.slots[i]);
        std::sort(traced.begin(), traced.end(), [](const Slot* a, const Slot* x) { return a->calls.load() > x->calls.load(); });
        std::uint64_t calls = 0;
        int lines = 0;
        WriteLocked("=== trace stopped: totals ===");
        for (Slot* s : traced) {
            calls += s->calls.load();
            lines += s->lines.load();
            std::snprintf(b, sizeof b, "%10llu calls, %2d distinct written  %s", static_cast<unsigned long long>(s->calls.load()),
                          s->lines.load(), s->sig.name.c_str());
            WriteLocked(b);
            RestoreLocked(*s);
        }
        MH_ApplyQueued();
        st.session = Mode::Off;
        std::snprintf(b, sizeof b, "trace stopped: %zu natives, %llu calls, %d distinct lines in shvi\\trace.log", traced.size(),
                      static_cast<unsigned long long>(calls), lines);
        return b;
    }
    if (st.session == Mode::Count) {
        const double secs = static_cast<double>(NowMs() - st.startedMs) / 1000.0;
        std::vector<Slot*> called;
        std::uint64_t calls = 0;
        for (std::size_t i = 0; i < st.count; ++i) {
            Slot& s = st.slots[i];
            if (s.mode.load() != Mode::Count) continue;
            RestoreLocked(s);
            if (s.calls.load()) {
                called.push_back(&s);
                calls += s.calls.load();
            }
        }
        MH_ApplyQueued();
        std::sort(called.begin(), called.end(), [](const Slot* a, const Slot* x) { return a->calls.load() > x->calls.load(); });
        std::snprintf(b, sizeof b, "=== count over %.1f s: %zu natives called, %llu calls ===", secs, called.size(),
                      static_cast<unsigned long long>(calls));
        WriteLocked(b);
        for (Slot* s : called) {
            std::snprintf(b, sizeof b, "%10llu  %10.1f/s  %s", static_cast<unsigned long long>(s->calls.load()),
                          secs > 0 ? static_cast<double>(s->calls.load()) / secs : 0.0, s->sig.name.c_str());
            WriteLocked(b);
        }
        st.session = Mode::Off;
        st.counting.store(false);
        std::snprintf(b, sizeof b, "trace count: %zu natives called, %llu calls in %.1f s; list in shvi\\trace.log",
                      called.size(), static_cast<unsigned long long>(calls), secs);
        return b;
    }
    return "the tracer is off";
}

inline std::string ArmLocked(const std::vector<std::string>& patterns) {
    State& st = g_state;
    if (st.session == Mode::Count) return "counting calls: wait for the count to end, or untrace";
    if (!EnsureSlotsLocked()) return "the tracer needs the native table (shvi\\natives\\<build>.json)";
    std::vector<std::size_t> idx = console::MatchTrace(st.sigs, patterns);
    std::string pat;
    for (const auto& p : patterns) pat += (pat.empty() ? "" : " ") + p;
    if (idx.empty()) return "no native matches " + pat;
    std::size_t already = 0, fresh = 0;
    for (std::size_t i = 0; i < st.count; ++i) already += st.slots[i].mode.load() == Mode::Decoded;
    for (std::size_t i : idx) fresh += st.slots[i].mode.load() != Mode::Decoded;
    if (already + fresh > static_cast<std::size_t>(kMaxDecoded))
        return pat + " names " + std::to_string(idx.size()) + " natives; at most " + std::to_string(kMaxDecoded) +
               " are traced at once";
    std::size_t armed = 0, skipped = 0;
    std::string names;
    for (std::size_t i : idx) {
        Slot& s = st.slots[i];
        if (s.mode.load() == Mode::Decoded) continue;
        if (!HookableLocked(s)) {
            ++skipped;
            continue;
        }
        s.lines.store(0);
        s.calls.store(0);
        s.seen.clear();
        s.mode.store(Mode::Decoded);
        QueueEnableLocked(s);
        if (armed < 6) names += (names.empty() ? "" : ", ") + s.sig.name;
        ++armed;
    }
    MH_ApplyQueued();
    if (armed) {
        if (st.session != Mode::Decoded) st.startedMs = NowMs();
        st.session = Mode::Decoded;
        WriteLocked("=== trace " + pat + ": " + std::to_string(armed) + " natives ===");
    }
    std::string r = armed ? "tracing " + std::to_string(armed) + " more native" + (armed == 1 ? "" : "s") + " (" + names +
                                (armed > 6 ? ", ..." : "") + ") to shvi\\trace.log; untrace stops"
                          : "nothing new to trace";
    if (skipped) r += "; " + std::to_string(skipped) + " skipped (handler differs from the table or not hookable)";
    return r;
}

inline std::string CountLocked(int seconds) {
    State& st = g_state;
    if (st.session == Mode::Decoded) return "a trace is running: untrace first";
    if (st.session == Mode::Count) return StatusLocked();
    if (!EnsureSlotsLocked()) return "the tracer needs the native table (shvi\\natives\\<build>.json)";
    std::size_t hooked = 0;
    for (std::size_t i = 0; i < st.count; ++i) {
        Slot& s = st.slots[i];
        if (!HookableLocked(s)) continue;
        s.calls.store(0);
        s.mode.store(Mode::Count);
        QueueEnableLocked(s);
        ++hooked;
    }
    MH_ApplyQueued();
    st.session = Mode::Count;
    st.startedMs = NowMs();
    st.endMs = st.startedMs + static_cast<std::uint64_t>(seconds) * 1000;
    st.counting.store(true);
    return "counting every native's calls for " + std::to_string(seconds) + " s (" + std::to_string(hooked) +
           " natives hooked); the list goes to shvi\\trace.log";
}

// --- public -------------------------------------------------------------------------------------------------
// The table the tracer works from (call once, after it was bound for this build) and where trace.log goes.
inline void Init(const NativeTable& t, std::uintptr_t imageBase, std::size_t imageSize, std::wstring logPath) {
    std::lock_guard lock(g_state.mu);
    if (g_state.slots) return;  // fixed for the process once slots exist
    g_state.sigs = console::SigsFromTable(t);
    g_state.imageBase = imageBase;
    g_state.imageSize = imageSize;
    g_state.logPath = std::move(logPath);
}

// "NAME", "PREFIX*", "0xID" (several), "count [s]", "stop", "" (status) -> a reply line. Game thread.
inline std::string Command(std::string_view args) {
    console::TraceRequest req = console::ParseTraceRequest(args);
    std::lock_guard lock(g_state.mu);
    switch (req.kind) {
        case console::TraceRequest::Kind::Error: return req.error;
        case console::TraceRequest::Kind::Status: return StatusLocked();
        case console::TraceRequest::Kind::Stop: return StopLocked();
        case console::TraceRequest::Kind::Count: return CountLocked(req.seconds);
        case console::TraceRequest::Kind::Names: return ArmLocked(req.patterns);
    }
    return {};
}

// Each tick: ends a count whose time is up. The message waits for Poll.
inline void Tick() {
    if (!g_state.counting.load(std::memory_order_relaxed)) return;
    std::lock_guard lock(g_state.mu);
    if (g_state.session != Mode::Count || NowMs() < g_state.endMs) return;
    g_state.notice = StopLocked();
}

// The message of a count that ended by itself, once; else null.
inline const char* Poll() {
    static thread_local std::string out;
    std::lock_guard lock(g_state.mu);
    if (g_state.notice.empty()) return nullptr;
    out = std::move(g_state.notice);
    g_state.notice.clear();
    return out.c_str();
}

inline const char* CommandBinding(const char* args) {
    static thread_local std::string reply;
    reply = Command(args ? args : "");
    return reply.c_str();
}

// SHVI_TRACE_NATIVES / SHVI_TRACE_RVA_RANGE, read once at start (after Init).
inline void InstallFromEnvironment() {
    char buf[1024], rng[64];
    DWORD len = GetEnvironmentVariableA("SHVI_TRACE_NATIVES", buf, sizeof(buf));
    DWORD rlen = GetEnvironmentVariableA("SHVI_TRACE_RVA_RANGE", rng, sizeof(rng));
    if ((!len || len >= sizeof(buf)) && (!rlen || rlen >= sizeof(rng))) return;
    if (len >= sizeof(buf)) len = 0;
    std::lock_guard lock(g_state.mu);
    State& st = g_state;
    if (!EnsureSlotsLocked()) return;
    std::vector<std::pair<std::size_t, int>> pick;  // slot, max lines
    std::string list(buf, len);
    std::size_t pos = 0;
    while (pos < list.size()) {
        std::size_t end = list.find(',', pos);
        std::string name = list.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
        pos = end == std::string::npos ? list.size() : end + 1;
        if (name.empty()) continue;
        const console::Sig* sig = console::FindSig(st.sigs, name);
        if (!sig) {
            SHVI_LOG("trace: %s not in the native table", name.c_str());
            continue;
        }
        pick.emplace_back(static_cast<std::size_t>(sig - st.sigs.data()), kEnvLines);
    }
    // SHVI_TRACE_RVA_RANGE=0xLO-0xHI: every native of the table whose handler lies there, kEnvRangeLines each.
    unsigned long long lo = 0, hi = 0;
    if (rlen && rlen < sizeof(rng) && std::sscanf(rng, "%llx-%llx", &lo, &hi) == 2)
        for (std::size_t i = 0; i < st.count; ++i)
            if (st.slots[i].sig.rva >= lo && st.slots[i].sig.rva <= hi) pick.emplace_back(i, kEnvRangeLines);
    if (pick.size() > kEnvMaxNatives) {
        SHVI_LOG("trace: %zu natives named, the first %zu are traced", pick.size(), kEnvMaxNatives);
        pick.resize(kEnvMaxNatives);
    }
    for (auto [i, max] : pick) {
        Slot& s = st.slots[i];
        if (s.envArmed) continue;
        if (!HookableLocked(s) || MH_EnableHook(s.target) != MH_OK) {
            SHVI_LOG("trace: %s could not be detoured", s.sig.name.c_str());
            continue;
        }
        s.enabled = true;
        s.envArmed = true;
        s.max = max;
        s.lines.store(0);
        s.mode.store(Mode::Env);
        SHVI_LOG("trace: %s detoured at rva 0x%X", s.sig.name.c_str(), s.sig.rva);
    }
}

}  // namespace shvi::gta6::trace
