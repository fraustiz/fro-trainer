// shvi_core.dll: wires the generic core to a game profile and exposes the
// C ABI to plugins. Started by the proxy loader on its own thread (never
// under the loader lock).
//
// Game folder layout:
//   <game>\dinput8.dll                 proxy loader (or another proxy, see pick_proxy)
//   <game>\shvi\shvi_core.dll          this
//   <game>\shvi\shvi.log
//   <game>\shvi\crossmap\<build>.txt   optional hash crossmap
//   <game>\shvi\denylist.txt          optional natives plugins may never call
//   <game>\shvi\plugins\*.asi          plugins (C ABI, shvi.h)
//   <game>\shvi\console.log, console.run, trace.log   the native console (docs/CONSOLE.md)
//   <game>\shvi\hot_reload.on          optional: plugins load from copies in %TEMP%\shvi\<pid>-<n>, Insert reloads
#include "callbacks.h"
#include "crossmap.h"
#include "denylist.h"
#include "engine_call.h"
#include "fiber_scheduler.h"
#include "game_profile.h"
#include "host_info.h"
#include "hot_reload.h"
#include "invoker.h"
#include "log.h"
#include "native_console.h"
#include "online_guard.h"
#include "overlay_d3d12.h"
#include "overlay_drawlist.h"
#include "shvi/shvi.h"

#include <MinHook.h>
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace shvi {
namespace {

struct LoadedPlugin {
    std::wstring file;  // name in shvi\plugins
    HMODULE module;
};

struct Core {
    HostInfo host;
    std::unique_ptr<GameProfile> profile;
    std::unique_ptr<Invoker> invoker;
    EngineTable coreBindings;                  // names the core itself serves (VI_CONSOLE_*), before the profile's
    FiberScheduler scheduler;
    OnlineGuard guard;
    Crossmap crossmap;
    Denylist denylist;
    CallbackList<> tickCallbacks;              // ABI 1.1 tick_register
    ReadyGate ready;                           // T2.6: game in play + guard
    CallbackList<std::uint32_t, int> keys;     // keyboard_register
    std::atomic<HWND> window{nullptr};
    std::atomic<LONG_PTR> origWndProc{0};
    bool windowAnsi = false;
    std::vector<std::wstring_view> antiCheat;
    std::vector<LoadedPlugin> plugins;
    // Native console (docs/CONSOLE.md).
    std::unique_ptr<console::Console> console;
    std::atomic<bool> consoleUsable{false};    // the ready gate is open: the console takes keys and draws
    std::atomic<bool> eatChar{false};          // the character message of the toggle key
    std::mutex consoleLogMu;
    FILE* consoleLog = nullptr;
    std::wstring runPath;                      // shvi\console.run
    ULONGLONG runPolledAt = 0;
    FILETIME runStamp{}, runPending{};
    bool runSeen = false;
    // Hot reload: plugins from copies in <shadowRoot>\<pid>-<generation>.
    bool hotReload = false;
    std::wstring shadowRoot, pluginsDir;
    std::uint32_t generation = 0;
    std::atomic<bool> reloadRequested{false};
    std::uint64_t waitHash = 0;
    std::string gameName;
    // native_init/push/call state for the WAIT interception
    bool pendingWait = false;
    std::uint32_t pendingWaitMs = 0;
    int pushes = 0;
    std::uint32_t ticks = 0;
    std::atomic<bool> warnedOffThread{false};
};
Core* g = nullptr;
alignas(16) std::uint64_t g_zero[4] = {};
thread_local bool t_inTickCallback = false;  // natives allowed, WAIT not

// ------------------------------------------------------------------ native console keys
std::string Utf8(const wchar_t* w, int n) {
    int len = WideCharToMultiByte(CP_UTF8, 0, w, n, nullptr, 0, nullptr, nullptr);
    std::string s(len > 0 ? static_cast<std::size_t>(len) : 0, '\0');
    if (len > 0) WideCharToMultiByte(CP_UTF8, 0, w, n, s.data(), len, nullptr, nullptr);
    return s;
}

void PasteClipboard(HWND hwnd, console::Console& c) {
    if (!OpenClipboard(hwnd)) return;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (auto* w = static_cast<const wchar_t*>(GlobalLock(h))) {
            std::size_t n = wcsnlen(w, 4096);
            c.Paste(Utf8(w, static_cast<int>(n)));
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
}

// A key pressed while the console is open: editing keys, Ctrl+V, else the text the layout gives for it.
void ConsoleKeyDown(HWND hwnd, console::Console& c, std::uint32_t vk, std::uint32_t scan) {
    using K = console::Console::Key;
    switch (vk) {
        case VK_RETURN: return c.Press(K::Enter);
        case VK_ESCAPE: return c.Press(K::Escape);
        case VK_BACK: return c.Press(K::Backspace);
        case VK_DELETE: return c.Press(K::Delete);
        case VK_LEFT: return c.Press(K::Left);
        case VK_RIGHT: return c.Press(K::Right);
        case VK_HOME: return c.Press(K::Home);
        case VK_END: return c.Press(K::End);
        case VK_UP: return c.Press(K::Up);
        case VK_DOWN: return c.Press(K::Down);
        case VK_PRIOR: return c.Press(K::PageUp);
        case VK_NEXT: return c.Press(K::PageDown);
        case VK_TAB: return c.Press(K::Tab);
        default: break;
    }
    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0, alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
    if (ctrl && !alt) {  // Ctrl+V pastes; other Ctrl shortcuts do nothing (Ctrl+Alt is AltGr: text)
        if (vk == 'V') PasteClipboard(hwnd, c);
        return;
    }
    BYTE state[256];
    if (!GetKeyboardState(state)) return;
    wchar_t buf[8];
    // Flag 4: the keyboard state (a pending dead key) is left as it is.
    int n = ToUnicode(vk, scan, state, buf, 8, 4);
    if (n < 0) n = 1;  // a dead key: its spacing character
    if (n > 0) c.Type(Utf8(buf, n));
}

// What the console does with a window message: lets it through, takes it (it reaches neither the plugins nor the
// game), or passes it to the game only.
enum class Route { Pass, Console, GameOnly };
Route ConsoleMessage(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    console::Console* c = g->console.get();
    const bool usable = c && g->consoleUsable.load();
    auto scanOf = [&](std::uint32_t vk, bool* extended) {
        *extended = ((l >> 24) & 1) != 0;
        auto scan = static_cast<std::uint32_t>((l >> 16) & 0xFF);
        return scan ? scan : MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    };
    switch (msg) {
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            const auto vk = static_cast<std::uint32_t>(w & 0xFF);
            const bool repeat = ((l >> 30) & 1) != 0;
            bool ext = false;
            const std::uint32_t scan = scanOf(vk, &ext);
            if (usable && msg == WM_KEYDOWN && console::IsToggleScanCode(scan, ext)) {
                if (!repeat) c->Toggle();
                g->eatChar = true;
                return Route::Console;
            }
            g->eatChar = false;
            if (!usable || !c->IsOpen()) {
                if (msg == WM_KEYDOWN && vk == VK_INSERT && !repeat && g->hotReload) g->reloadRequested = true;
                return Route::Pass;
            }
            if (msg == WM_SYSKEYDOWN) return Route::GameOnly;  // Alt combinations stay the game's (Alt+Tab, Alt+F4)
            ConsoleKeyDown(hwnd, *c, vk, scan);
            return Route::Console;
        }
        case WM_KEYUP:
        case WM_SYSKEYUP: {
            bool ext = false;
            const std::uint32_t scan = scanOf(static_cast<std::uint32_t>(w & 0xFF), &ext);
            // The toggle key's up is ours like its down; every other up passes, so nothing stays held in the game.
            return usable && console::IsToggleScanCode(scan, ext) ? Route::Console : Route::Pass;
        }
        case WM_CHAR:
        case WM_DEADCHAR:
            if (g->eatChar.exchange(false)) return Route::Console;
            return usable && c->IsOpen() ? Route::Console : Route::Pass;
        default: return Route::Pass;
    }
}

// ------------------------------------------------------------------ keyboard
LRESULT CALLBACK HookedWndProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    auto orig = reinterpret_cast<WNDPROC>(g->origWndProc.load());
    const Route route = g->guard.Latched() ? Route::Pass : ConsoleMessage(hwnd, msg, w, l);
    if (route == Route::Console) return 0;
    if (auto ev = TranslateKeyMessage(msg, w, l); ev && route == Route::Pass && !g->guard.Latched()) {
        static std::atomic<int> logged{0};
        if (ev->down && logged.fetch_add(1) < 20) SHVI_LOG("keyboard: key 0x%02X down", ev->vk);
        g->keys.Run(ev->vk, ev->down ? 1 : 0);
    }
    return g->windowAnsi ? CallWindowProcA(orig, hwnd, msg, w, l) : CallWindowProcW(orig, hwnd, msg, w, l);
}

BOOL CALLBACK FindMainWindow(HWND hwnd, LPARAM out) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId() || !IsWindowVisible(hwnd) || GetWindow(hwnd, GW_OWNER)) return TRUE;
    *reinterpret_cast<HWND*>(out) = hwnd;
    return FALSE;
}

// Subclass the game window once it exists (it may appear after we start).
void TryInstallKeyboardHook() {
    if (g->window.load() || (g->keys.Size() == 0 && !g->console)) return;
    HWND hwnd = nullptr;
    EnumWindows(FindMainWindow, reinterpret_cast<LPARAM>(&hwnd));
    if (!hwnd) return;
    g->windowAnsi = !IsWindowUnicode(hwnd);  // keep an ANSI window ANSI
    // Publish the original proc BEFORE swapping it in: the window thread may
    // deliver a message to HookedWndProc as soon as the swap happens.
    LONG_PTR orig = g->windowAnsi ? GetWindowLongPtrA(hwnd, GWLP_WNDPROC) : GetWindowLongPtrW(hwnd, GWLP_WNDPROC);
    if (!orig) return;
    g->origWndProc = orig;
    auto hook = reinterpret_cast<LONG_PTR>(&HookedWndProc);
    LONG_PTR prev = g->windowAnsi ? SetWindowLongPtrA(hwnd, GWLP_WNDPROC, hook)
                                  : SetWindowLongPtrW(hwnd, GWLP_WNDPROC, hook);
    if (prev != orig) {  // changed under us (or failed): put back what was there, try later
        if (prev) {
            if (g->windowAnsi) SetWindowLongPtrA(hwnd, GWLP_WNDPROC, prev);
            else SetWindowLongPtrW(hwnd, GWLP_WNDPROC, prev);
        }
        return;
    }
    g->window = hwnd;
    SHVI_LOG("keyboard: subclassed window %p (%s)", static_cast<void*>(hwnd), g->windowAnsi ? "ANSI" : "Unicode");
}

// ------------------------------------------------------------------ tick
// Logged from the tick (every 300 ticks) when something but the counts changed, and 10 s, 1 min and 5 min after
// the first line, so the counts show whether the overlay keeps drawing.
void LogOverlayStatusIfChanged() {
    static overlay::Status last{};
    static bool logged = false;
    static ULONGLONG first = 0;
    static int repeats = 0;
    static constexpr ULONGLONG kAgainMs[] = {10'000, 60'000, 300'000};
    overlay::Status s = overlay::GetStatus();
    const ULONGLONG now = GetTickCount64();
    const bool changed = !logged || s.attached != last.attached || s.source != last.source || s.width != last.width ||
                         s.height != last.height || s.format != last.format || s.disabled != last.disabled;
    const bool again = logged && repeats < 3 && now - first >= kAgainMs[repeats];
    if (!changed && !again) return;
    if (!logged) first = now;
    if (again) ++repeats;
    logged = true;
    last = s;
    const char* src = s.source == overlay::QueueSource::Creation          ? "creation hook"
                      : s.source == overlay::QueueSource::ExecuteFallback ? "ExecuteCommandLists"
                                                                          : "none";
    SHVI_LOG("overlay status: %s, queue via %s, %ux%u format %u, %llu frames drawn%s; presents seen %llu (inside "
             "another DXGI call %llu, other swap chains %llu), not drawn on %llu%s%s",
             s.attached ? "attached" : "not attached", src, s.width, s.height, s.format,
             static_cast<unsigned long long>(s.frames), s.disabled ? ", DISABLED" : "",
             static_cast<unsigned long long>(s.presents), static_cast<unsigned long long>(s.nested),
             static_cast<unsigned long long>(s.others), static_cast<unsigned long long>(s.skipped),
             s.lastSkip && *s.lastSkip ? ", last: " : "", s.lastSkip ? s.lastSkip : "");
}

// The guard latched: drop the menu and stop all overlay GPU work (the core is inert from here on).
void OverlayOffForLatch() {
    overlay::FinishTickDrawList(false);
    overlay::SetEnabled(false);
}

// ------------------------------------------------------------------ native console, game side
void ReloadPlugins();  // below, with the plugin loader

// shvi\console.run: its lines run when the file changes (checked every 500 ms; a change is taken once the time
// stamp held still for one check, so a file being saved is not run half written). Not run for the time stamp it
// already had when the game started.
void PollRunFile() {
    ULONGLONG now = GetTickCount64();
    if (now - g->runPolledAt < 500) return;
    g->runPolledAt = now;
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    FILETIME stamp{};
    if (GetFileAttributesExW(g->runPath.c_str(), GetFileExInfoStandard, &fad)) stamp = fad.ftLastWriteTime;
    auto same = [](const FILETIME& a, const FILETIME& b) {
        return a.dwLowDateTime == b.dwLowDateTime && a.dwHighDateTime == b.dwHighDateTime;
    };
    if (!g->runSeen) {
        g->runSeen = true;
        g->runStamp = g->runPending = stamp;
        return;
    }
    if (same(stamp, g->runStamp)) return;
    if (!same(stamp, g->runPending)) {
        g->runPending = stamp;  // changed: run it once it holds still
        return;
    }
    g->runStamp = stamp;
    if (!stamp.dwLowDateTime && !stamp.dwHighDateTime) return;  // removed
    std::ifstream in(g->runPath, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    std::vector<std::string> lines = console::ScriptLines(ss.str());
    g->console->Print("console.run changed: " + std::to_string(lines.size()) + " line(s)");
    g->console->RunScript(lines);
}

// Inside the tick, natives allowed: typed and scripted lines, the tracer's notices, controls held off while open.
void StepConsole() {
    console::Console* c = g->console.get();
    if (!c) return;
    g->consoleUsable = true;
    PollRunFile();
    c->Step();
    static const std::uint64_t kPoll = EngineHash("VI_TRACE_POLL");
    if (g->invoker->HasMapped(kPoll))
        if (auto msg = g->invoker->Invoke<std::uint64_t>(kPoll)) c->Notify(reinterpret_cast<const char*>(msg));
    if (c->IsOpen()) {
        static const std::uint64_t kTyping = EngineHash("UI_DISABLE_TYPING_CONTROLS"), kMenu = EngineHash("UI_DISABLE_MENU_CONTROLS");
        if (g->invoker->HasMapped(kTyping)) g->invoker->Invoke<void>(kTyping);
        if (g->invoker->HasMapped(kMenu)) g->invoker->Invoke<void>(kMenu);
    }
}

std::uint32_t Rgba(std::uint32_t r, std::uint32_t gr, std::uint32_t b, std::uint32_t a) { return r << 24 | gr << 16 | b << 8 | a; }

// After the plugins drew: the console on top of everything, across the top of the screen.
void DrawConsole() {
    if (!g->console) return;
    constexpr std::size_t kRows = 20;
    constexpr float kScale = 0.26f, kLine = 0.0185f, kPad = 0.008f, kX = 0.012f;
    const console::Console::View v = g->console->Snapshot(kRows);
    overlay::DrawList& d = overlay::GlobalDrawList();
    const std::uint32_t accent = Rgba(255, 92, 140, 255);
    if (!v.open) {
        if (v.notice.empty()) return;
        d.AddRect(0.0f, 0.0f, 1.0f, kLine + 2 * kPad, Rgba(8, 10, 14, 215));
        d.AddRect(0.0f, kLine + 2 * kPad, 1.0f, 0.002f, accent);
        d.AddText(v.notice, kX, kPad, kScale, Rgba(235, 235, 240, 255), 0, overlay::kFontRegular);
        return;
    }
    const float outH = kRows * kLine;
    const float inputY = kPad + outH + kPad;
    const float panelH = inputY + kLine + kPad;
    d.AddRect(0.0f, 0.0f, 1.0f, panelH, Rgba(8, 10, 14, 228));
    d.AddRect(0.0f, inputY - kPad * 0.5f, 1.0f, 0.0015f, Rgba(255, 255, 255, 40));
    d.AddRect(0.0f, panelH, 1.0f, 0.002f, accent);
    for (std::size_t i = 0; i < v.lines.size(); ++i) {
        using LK = console::Console::LineKind;
        const auto& line = v.lines[i];
        std::uint32_t color = line.kind == LK::Echo     ? Rgba(140, 190, 255, 255)
                              : line.kind == LK::Error  ? Rgba(255, 115, 105, 255)
                              : line.kind == LK::Result ? Rgba(240, 240, 245, 255)
                                                        : Rgba(185, 185, 195, 255);
        d.AddText(line.text, kX, kPad + static_cast<float>(i) * kLine, kScale, color, 0, overlay::kFontRegular);
    }
    const std::uint32_t dim = Rgba(150, 150, 160, 255);
    if (v.above) d.AddText(std::to_string(v.above) + " more above (PgUp)", 1.0f - kX, kPad, kScale, dim, 2, overlay::kFontRegular);
    if (v.below)
        d.AddText(std::to_string(v.below) + " more below (PgDn)", 1.0f - kX, kPad + outH - kLine, kScale, dim, 2,
                  overlay::kFontRegular);
    std::string input = v.input;
    input.insert(v.cursor <= input.size() ? v.cursor : input.size(), "|");
    d.AddText("> " + input, kX, inputY, kScale, Rgba(255, 255, 255, 255), 0, overlay::kFontRegular);
    d.AddText("native console", 1.0f - kX, inputY, kScale, dim, 2, overlay::kFontRegular);

    // Below the panel: the signature of the native being typed, then the suggestions (Tab takes the first).
    std::vector<std::pair<std::string, std::uint32_t>> extra;
    if (!v.hint.empty()) extra.emplace_back(v.hint, Rgba(255, 214, 120, 255));
    for (std::size_t i = 0; i < v.suggestions.size(); ++i)
        extra.emplace_back((i == 0 ? "Tab: " : "     ") + v.suggestions[i], Rgba(200, 200, 210, 255));
    if (extra.empty()) return;
    const float top = panelH + 0.002f;
    d.AddRect(0.0f, top, 1.0f, static_cast<float>(extra.size()) * kLine + 2 * kPad, Rgba(8, 10, 14, 205));
    for (std::size_t i = 0; i < extra.size(); ++i)
        d.AddText(extra[i].first, kX, top + kPad + static_cast<float>(i) * kLine, kScale, extra[i].second, 0,
                  overlay::kFontRegular);
}

// The console is not usable while plugins are paused (loading, gate closed): it closes and lets keys through.
void ConsoleOff() {
    g->consoleUsable = false;
    if (g->console && g->console->IsOpen()) g->console->SetOpen(false);
}

void OnTick() {  // game script thread, once per frame
    if (!g || g->guard.Latched()) return;

    // Cheap periodic re-check: an anti-cheat client that shows up later latches us.
    if (g->ticks % 60 == 0) TryInstallKeyboardHook();
    if (++g->ticks % 300 == 0) {
        for (auto m : g->antiCheat)
            if (GetModuleHandleW(std::wstring(m).c_str()))
                g->guard.Latch("anti-cheat client module appeared at runtime");
        LogOverlayStatusIfChanged();
    }
    if (!g->guard.Latched()) g->guard.Report(g->profile->QueryMode(*g->invoker));
    if (g->guard.Latched()) {
        ConsoleOff();
        g->scheduler.KillAll();
        g->scheduler.Tick();  // reaps the fibers
        OverlayOffForLatch();  // the guard just latched: the menu vanishes, the overlay goes inert
        return;
    }
    bool open = g->ready.Update(g->profile->GameReady(), g->guard.Allowed());
    if (g->ready.Changed())
        SHVI_LOG("game-ready gate %s", open ? "open: plugins run" : "closed: plugins paused");
    if (!open) {
        ConsoleOff();
        if (g->ready.Changed()) overlay::FinishTickDrawList(false);  // gate just closed: drop the last frame
        return;
    }
    t_inTickCallback = true;
    StepConsole();
    g->tickCallbacks.Run();
    t_inTickCallback = false;
    if (g->guard.Latched()) {
        ConsoleOff();
        OverlayOffForLatch();
        return;
    }
    g->scheduler.Tick();
    if (g->guard.Latched()) {
        ConsoleOff();
        OverlayOffForLatch();
        return;
    }
    // Hot reload: here, with every script fiber back in its wait and no plugin code on this stack.
    if (g->reloadRequested.exchange(false)) ReloadPlugins();
    DrawConsole();
    overlay::FinishTickDrawList(true);
}

// ------------------------------------------------------------------ C ABI
void RemovePresentOwner(HMODULE owner);  // ABI 1.4, below
HMODULE ModuleOf(const void* address);    // below
// Plugins pass SHVI_THIS_MODULE: &__ImageBase, or (SDK >= the multi-platform SDK) a per-module
// anchor inside the image. Both name the same owner once mapped to the containing module.
void* OwnerOf(void* module) {
    HMODULE m = module ? ModuleOf(module) : nullptr;
    return m ? static_cast<void*>(m) : module;
}
void ApiLog(const char* m) { SHVI_LOG("[plugin] %s", m ? m : "(null)"); }
const char* ApiGameName() { return g ? g->gameName.c_str() : ""; }
std::uint32_t ApiGameBuild() { return g && g->profile ? g->profile->Build() : 0; }
int ApiIsBlocked() { return g && g->guard.Latched() ? 1 : 0; }

int ApiScriptRegister(void* module, shvi_script_fn fn, void* user) {
    if (!g || !fn) return SHVI_E_INVALID_ARG;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    g->scheduler.Add(OwnerOf(module), fn, user);
    return SHVI_OK;
}
void ApiModuleUnregister(void* module) {
    if (!g) return;
    module = OwnerOf(module);
    g->scheduler.RemoveOwner(module);
    g->tickCallbacks.RemoveOwner(module);
    g->keys.RemoveOwner(module);
    RemovePresentOwner(static_cast<HMODULE>(module));
}
void ApiScriptWait(std::uint32_t ms) { FiberScheduler::Wait(ms); }

void ApiNativeInit(std::uint64_t hash) {
    if (!g || !g->invoker) return;
    g->pendingWait = g->waitHash && hash == g->waitHash;
    g->pendingWaitMs = 0;
    g->pushes = 0;
    g->invoker->Begin(hash);
}
void ApiNativePush64(std::uint64_t v) {
    if (!g || !g->invoker) return;
    if (g->pendingWait && g->pushes == 0) g->pendingWaitMs = static_cast<std::uint32_t>(v);
    ++g->pushes;
    g->invoker->Push64(v);
}
std::uint64_t* ApiNativeCall() {
    std::memset(g_zero, 0, sizeof(g_zero));
    if (!g || !g->invoker) return g_zero;
    if (!FiberScheduler::InScript() && !t_inTickCallback) {  // not on the game thread in a callback: refuse
        if (!g->warnedOffThread.exchange(true))
            SHVI_LOG("native_call outside a script callback refused (natives need the game's script thread)");
        return g_zero;
    }
    if (g->pendingWait) {
        g->pendingWait = false;
        if (FiberScheduler::InScript()) FiberScheduler::Wait(g->pendingWaitMs);
        // in a tick callback WAIT would stall the game thread: ignored (return instead)
        return g_zero;
    }
    return g->invoker->Call();
}
int ApiNativeExists(std::uint64_t hash) {
    if (!g || !g->invoker) return 0;
    return g->invoker->HasMapped(hash) ? 1 : 0;
}
std::uint64_t* ApiGlobalPtr(std::int32_t index) {
    if (!g || !g->profile || g->guard.Latched()) return nullptr;
    return g->profile->GlobalPtr(index);
}
HMODULE ModuleOf(const void* address) {
    HMODULE m = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       static_cast<LPCWSTR>(address), &m);
    return m;
}
int ApiKeyboardRegister(shvi_keyboard_fn fn, void* user) {
    if (!g || !fn) return SHVI_E_INVALID_ARG;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    // ABI 1.0 passes no module: the owner is the module that contains fn.
    g->keys.Add(ModuleOf(reinterpret_cast<const void*>(fn)), fn, user);
    return SHVI_OK;
}
int ApiTickRegister(void* module, shvi_tick_fn fn, void* user) {
    if (!g || !fn) return SHVI_E_INVALID_ARG;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    g->tickCallbacks.Add(OwnerOf(module), fn, user);
    return SHVI_OK;
}

bool InGameCallback(const char* what) {
    if (FiberScheduler::InScript() || t_inTickCallback) return true;
    if (!g->warnedOffThread.exchange(true))
        SHVI_LOG("%s outside a script callback refused (it needs the game's script thread)", what);
    return false;
}
int ApiWorldGetAll(std::uint32_t kind, shvi_entity_ref* out, int max) {
    if (!g || !g->profile || max < 0 || (max > 0 && !out)) return SHVI_E_INVALID_ARG;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if (!InGameCallback("world_get_all")) return SHVI_E_NOT_READY;
    static_assert(sizeof(shvi_entity_ref) == 2 * sizeof(std::uint64_t));
    return g->profile->WorldGetAll(kind, reinterpret_cast<std::uint64_t*>(out), max);
}
void* ApiEntityPtr(const shvi_entity_ref* ref) {
    if (!g || !g->profile || !ref || g->guard.Latched()) return nullptr;
    if (!InGameCallback("entity_ptr")) return nullptr;
    return g->profile->EntityPtr(reinterpret_cast<const std::uint64_t*>(ref));
}

void* ApiStaticPtr(std::uint32_t program, std::uint32_t module, std::uint32_t field) {
    if (!g || !g->profile || g->guard.Latched()) return nullptr;
    if (!InGameCallback("static_ptr")) return nullptr;
    return g->profile->StaticPtr(program, module, field);
}

int ApiScriptFunctionCall(std::uint32_t program, std::uint32_t offset, const std::uint64_t* args, std::uint32_t argc,
                          std::uint64_t* ret, std::uint32_t retc) {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if ((argc && !args) || (retc && !ret) || argc > 64 || retc > 64) return SHVI_E_INVALID_ARG;
    if (!InGameCallback("script_function_call")) return SHVI_E_NOT_READY;
    return g->profile->CallScriptFunction(program, offset, args, argc, ret, retc);
}

int ApiScriptObjectPin(std::uint64_t object, std::uint64_t* pin) {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if (!object || !pin) return SHVI_E_INVALID_ARG;
    if (!InGameCallback("script_object_pin")) return SHVI_E_NOT_READY;
    return g->profile->PinScriptObject(object, pin);
}
int ApiScriptObjectUnpin(std::uint64_t pin) {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (!pin) return SHVI_E_INVALID_ARG;
    if (!InGameCallback("script_object_unpin")) return SHVI_E_NOT_READY;
    return g->profile->UnpinScriptObject(pin);
}

// ABI 1.4: each plugin registration is its own overlay callback (a trampoline with
// {fn, user} as its user pointer), so a faulting plugin is dropped alone. Entries
// are never freed: a present in flight on this thread may still hold one.
struct PresentEntry {
    shvi_present_fn fn;
    void* user;
    HMODULE owner;
    bool active;
};
std::mutex g_presentMu;
std::vector<PresentEntry*> g_presents;

void PresentTrampoline(const overlay::PresentContext& c, void* p) {
    auto* e = static_cast<PresentEntry*>(p);
    if (!g || g->guard.Latched()) return;
    shvi_present_info info{};
    info.struct_size = sizeof(info);
    info.width = c.width;
    info.height = c.height;
    info.format = c.format;
    info.swap_chain = c.swapChain;
    info.device = c.device;
    info.queue = c.queue;
    info.command_list = c.list;
    info.back_buffer_index = c.backBufferIndex;
    e->fn(&info, e->user);
}

int ApiPresentRegister(shvi_present_fn fn, void* user) {
    if (!g || !fn) return SHVI_E_INVALID_ARG;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    // The overlay's lock is taken outside g_presentMu: a present callback may call us.
    auto* e = new PresentEntry{fn, user, ModuleOf(reinterpret_cast<const void*>(fn)), true};
    {
        std::lock_guard<std::mutex> lock(g_presentMu);
        for (PresentEntry* o : g_presents)
            if (o->active && o->fn == fn && o->user == user) {
                delete e;
                return SHVI_E_INVALID_ARG;
            }
        g_presents.push_back(e);
    }
    int rc = overlay::RegisterPresent(&PresentTrampoline, e);
    if (rc != SHVI_OK) {
        std::lock_guard<std::mutex> lock(g_presentMu);
        e->active = false;
    }
    return rc;
}

// Marks matching entries inactive, then drops them from the overlay (outside g_presentMu).
template <class Match>
int DropPresents(Match match) {
    std::vector<PresentEntry*> drop;
    {
        std::lock_guard<std::mutex> lock(g_presentMu);
        for (PresentEntry* e : g_presents)
            if (e->active && match(*e)) {
                e->active = false;
                drop.push_back(e);
            }
    }
    for (PresentEntry* e : drop) overlay::UnregisterPresent(&PresentTrampoline, e);  // may be gone (faulted)
    return static_cast<int>(drop.size());
}

int ApiPresentUnregister(shvi_present_fn fn, void* user) {
    if (!g || !fn) return SHVI_E_INVALID_ARG;
    return DropPresents([&](const PresentEntry& e) { return e.fn == fn && e.user == user; }) ? SHVI_OK
                                                                                            : SHVI_E_INVALID_ARG;
}

void RemovePresentOwner(HMODULE owner) {
    DropPresents([&](const PresentEntry& e) { return e.owner == owner; });
}

const shvi_api g_api = {
    sizeof(shvi_api), SHVI_ABI_MAJOR, SHVI_ABI_MINOR,
    ApiLog, ApiGameName, ApiGameBuild, ApiIsBlocked,
    ApiScriptRegister, ApiModuleUnregister, ApiScriptWait,
    ApiNativeInit, ApiNativePush64, ApiNativeCall,
    ApiGlobalPtr, ApiKeyboardRegister,
    ApiTickRegister,  // 1.1
    ApiWorldGetAll, ApiEntityPtr,  // 1.2
    ApiStaticPtr,                  // 1.3
    ApiPresentRegister, ApiPresentUnregister,  // 1.4
    ApiNativeExists,                           // 1.5
    ApiScriptFunctionCall,                     // 1.6
    ApiScriptObjectPin, ApiScriptObjectUnpin,  // 1.7
};

// ------------------------------------------------------------------ startup
std::string Narrow(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}

// ------------------------------------------------------------------ hot reload (docs/CONSOLE.md)
// With shvi\hot_reload.on (or SHVI_HOT_RELOAD=1), plugins load from copies in %TEMP%\shvi\<pid>-<generation>\, so
// the files in shvi\plugins can be rebuilt while the game runs, and Insert or the console's `reload` loads them
// again. A plugin finds its own folder (shvi_mod_data_dir) and the trainer its update target through
// GetModuleFileName: for a module loaded from a copy, the two detours below answer the original path.
using ModuleFileNameWFn = DWORD(WINAPI*)(HMODULE, LPWSTR, DWORD);
using ModuleFileNameAFn = DWORD(WINAPI*)(HMODULE, LPSTR, DWORD);
ModuleFileNameWFn g_moduleFileNameW = nullptr;
ModuleFileNameAFn g_moduleFileNameA = nullptr;
std::wstring g_shadowRoot, g_shadowPlugins;  // fixed before the detours go in

std::optional<std::wstring> OriginalOfCopy(HMODULE m) {
    if (!m || !g_moduleFileNameW) return std::nullopt;
    wchar_t buf[1024];
    DWORD n = g_moduleFileNameW(m, buf, 1024);
    if (!n || n >= 1024) return std::nullopt;
    return reload::MapShadowPath(std::wstring_view(buf, n), g_shadowRoot, g_shadowPlugins);
}

DWORD WINAPI ModuleFileNameWDetour(HMODULE m, LPWSTR buf, DWORD n) {
    if (auto p = OriginalOfCopy(m)) {
        bool truncated = false;
        DWORD r = reload::CopyModulePath<wchar_t>(*p, buf, n, &truncated);
        SetLastError(truncated ? ERROR_INSUFFICIENT_BUFFER : ERROR_SUCCESS);
        return r;
    }
    return g_moduleFileNameW(m, buf, n);
}

DWORD WINAPI ModuleFileNameADetour(HMODULE m, LPSTR buf, DWORD n) {
    if (auto p = OriginalOfCopy(m)) {
        const UINT cp = AreFileApisANSI() ? CP_ACP : CP_OEMCP;
        const int wl = static_cast<int>(p->size());
        int len = WideCharToMultiByte(cp, 0, p->c_str(), wl, nullptr, 0, nullptr, nullptr);
        std::string a(len > 0 ? static_cast<std::size_t>(len) : 0, '\0');
        if (len > 0) WideCharToMultiByte(cp, 0, p->c_str(), wl, a.data(), len, nullptr, nullptr);
        bool truncated = false;
        DWORD r = reload::CopyModulePath<char>(a, buf, n, &truncated);
        SetLastError(truncated ? ERROR_INSUFFICIENT_BUFFER : ERROR_SUCCESS);
        return r;
    }
    return g_moduleFileNameA(m, buf, n);
}

bool InstallModuleFileNameHooks() {
    HMODULE k = GetModuleHandleW(L"kernelbase.dll");
    if (!k) k = GetModuleHandleW(L"kernel32.dll");
    void* w = k ? reinterpret_cast<void*>(GetProcAddress(k, "GetModuleFileNameW")) : nullptr;
    void* a = k ? reinterpret_cast<void*>(GetProcAddress(k, "GetModuleFileNameA")) : nullptr;
    if (!w || !a) return false;
    MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) return false;
    void* ow = nullptr;
    void* oa = nullptr;
    if (MH_CreateHook(w, reinterpret_cast<void*>(&ModuleFileNameWDetour), &ow) != MH_OK) return false;
    if (MH_CreateHook(a, reinterpret_cast<void*>(&ModuleFileNameADetour), &oa) != MH_OK) {
        MH_RemoveHook(w);
        return false;
    }
    g_moduleFileNameW = reinterpret_cast<ModuleFileNameWFn>(ow);
    g_moduleFileNameA = reinterpret_cast<ModuleFileNameAFn>(oa);
    if (MH_EnableHook(w) != MH_OK || MH_EnableHook(a) != MH_OK) {
        MH_RemoveHook(w);
        MH_RemoveHook(a);
        return false;
    }
    return true;
}

bool ProcessAlive(std::uint32_t pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return GetLastError() == ERROR_ACCESS_DENIED;  // there, but not ours to open
    DWORD code = 0;
    bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
    CloseHandle(h);
    return alive;
}

// Deletes a copy folder and its files; false while one is still mapped (a module that did not unload).
bool RemoveCopyFolder(const std::wstring& dir) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileW((dir + L"\\" + fd.cFileName).c_str());
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    return RemoveDirectoryW(dir.c_str()) != 0;
}

// At start: copy folders of processes that are gone (or that carry our pid from an earlier process).
void SweepCopies() {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((g->shadowRoot + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    int removed = 0, kept = 0;
    const auto pid = static_cast<std::uint32_t>(GetCurrentProcessId());
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !reload::ShouldSweep(fd.cFileName, pid, ProcessAlive)) continue;
        if (RemoveCopyFolder(g->shadowRoot + L"\\" + fd.cFileName)) ++removed;
        else ++kept;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (removed || kept) SHVI_LOG("hot reload: %d old copy folder(s) removed, %d still in use", removed, kept);
}

void SetupHotReload() {
    const bool file = GetFileAttributesW((g->host.exeDir + L"\\shvi\\hot_reload.on").c_str()) != INVALID_FILE_ATTRIBUTES;
    char env[8] = {};
    const bool envOn = GetEnvironmentVariableA("SHVI_HOT_RELOAD", env, sizeof env) == 1 && env[0] == '1';
    if (!file && !envOn) {
        SHVI_LOG("hot reload: off (shvi\\hot_reload.on or SHVI_HOT_RELOAD=1 turns it on)");
        return;
    }
    wchar_t tmp[MAX_PATH + 1];
    DWORD tl = GetTempPathW(MAX_PATH + 1, tmp);
    if (!tl || tl > MAX_PATH) {
        SHVI_LOG("hot reload: no temp folder; plugins load in place and cannot be reloaded");
        return;
    }
    std::wstring root(tmp, tl);
    while (!root.empty() && (root.back() == L'\\' || root.back() == L'/')) root.pop_back();
    root += L"\\shvi";
    CreateDirectoryW(root.c_str(), nullptr);
    g_shadowRoot = root;
    g_shadowPlugins = g->host.exeDir + L"\\shvi\\plugins";
    if (!InstallModuleFileNameHooks()) {
        SHVI_LOG("hot reload: the GetModuleFileName detours failed; plugins load in place and cannot be reloaded");
        return;
    }
    g->shadowRoot = g_shadowRoot;
    g->pluginsDir = g_shadowPlugins;
    SweepCopies();
    AddDllDirectory(g->pluginsDir.c_str());  // a plugin's own DLLs, next to it in shvi\plugins
    g->hotReload = true;
    g->generation = 1;
    SHVI_LOG("hot reload: on; plugins load from copies in %s\\<pid>-<n>; Insert or the console's reload loads them again",
             Narrow(root).c_str());
}

void LoadPlugins() {
    std::wstring dir = g->host.exeDir + L"\\shvi\\plugins\\";
    std::wstring copyDir;
    if (g->hotReload) {
        copyDir = g->shadowRoot + L"\\" + reload::ShadowDirName(GetCurrentProcessId(), g->generation);
        if (!CreateDirectoryW(copyDir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
            SHVI_LOG("hot reload: cannot create %s (%lu); plugins load in place", Narrow(copyDir).c_str(), GetLastError());
            copyDir.clear();
        }
    }
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"*.asi").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        SHVI_LOG("no plugins in %s", Narrow(dir).c_str());
        return;
    }
    do {
        std::wstring path = dir + fd.cFileName;
        HMODULE m = nullptr;
        if (!copyDir.empty()) {
            std::wstring copy = copyDir + L"\\" + fd.cFileName;
            if (CopyFileW(path.c_str(), copy.c_str(), FALSE))
                m = LoadLibraryExW(copy.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
            if (!m)
                SHVI_LOG("plugin %s: not loaded from a copy (%lu); loaded in place", Narrow(fd.cFileName).c_str(), GetLastError());
        }
        if (!m) m = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!m) {
            SHVI_LOG("plugin %s: LoadLibrary failed (%lu)", Narrow(fd.cFileName).c_str(), GetLastError());
            continue;
        }
        auto load = reinterpret_cast<shvi_plugin_load_fn>(GetProcAddress(m, "shvi_plugin_load"));
        if (!load) {
            SHVI_LOG("plugin %s: no shvi_plugin_load export, skipped",
                     Narrow(fd.cFileName).c_str());
            FreeLibrary(m);
            continue;
        }
        int rc = load(&g_api);
        SHVI_LOG("plugin %s: load returned %d", Narrow(fd.cFileName).c_str(), rc);
        if (rc != SHVI_OK) {
            g->scheduler.RemoveOwner(m);
            continue;  // kept loaded: it may have started threads
        }
        g->plugins.push_back({fd.cFileName, m});
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

bool GuardedUnload(shvi_plugin_unload_fn fn) {
    __try {
        fn();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// End of a tick, every script fiber back in its wait and no plugin code on this stack: each plugin's
// shvi_plugin_unload runs (game thread, natives allowed), then its scripts, tick, key and present callbacks are
// removed and the module is freed; the plugins then load again from fresh copies.
void ReloadPlugins() {
    if (!g->hotReload) return;
    std::vector<LoadedPlugin> old = std::move(g->plugins);
    g->plugins.clear();
    t_inTickCallback = true;
    for (auto it = old.rbegin(); it != old.rend(); ++it)
        if (auto unload = reinterpret_cast<shvi_plugin_unload_fn>(GetProcAddress(it->module, "shvi_plugin_unload")))
            if (!GuardedUnload(unload)) SHVI_LOG("hot reload: %s: shvi_plugin_unload faulted", Narrow(it->file).c_str());
    t_inTickCallback = false;
    std::size_t freed = 0, left = 0;
    for (auto it = old.rbegin(); it != old.rend(); ++it) {
        HMODULE m = it->module;
        std::size_t scripts = g->scheduler.PurgeOwner(m);
        g->tickCallbacks.RemoveOwner(m);
        RemovePresentOwner(m);  // waits for a present in flight
        if (!g->keys.RemoveOwnerAndWait(m)) {
            SHVI_LOG("hot reload: %s: a key handler is still running; the module stays loaded", Narrow(it->file).c_str());
            ++left;
            continue;
        }
        FreeLibrary(m);
        ++freed;
        SHVI_LOG("hot reload: %s unloaded, %zu script(s) stopped", Narrow(it->file).c_str(), scripts);
    }
    const std::uint32_t oldGen = g->generation++;
    if (!RemoveCopyFolder(g->shadowRoot + L"\\" + reload::ShadowDirName(GetCurrentProcessId(), oldGen)))
        SHVI_LOG("hot reload: the copies of generation %u are still in use (a plugin thread holds its module); "
                 "removed at a later start", oldGen);
    LoadPlugins();
    char msg[160];
    std::snprintf(msg, sizeof msg, "plugins reloaded: %zu unloaded, %zu loaded (generation %u)%s", freed, g->plugins.size(),
                  g->generation, left ? "; some stayed loaded, see shvi.log" : "");
    SHVI_LOG("hot reload: %s", msg);
    if (g->console) g->console->Notify(msg);
}

std::string RequestReload() {
    if (!g->hotReload)
        return "hot reload is off: create shvi\\hot_reload.on (or set SHVI_HOT_RELOAD=1) and start the game again";
    g->reloadRequested = true;
    return "the plugins reload at the end of this frame";
}

// ------------------------------------------------------------------ native console, setup
console::Console::CallStatus ConsoleCall(std::uint64_t hash, const std::uint64_t* cells, std::size_t n, std::uint64_t* ret) {
    using CS = console::Console::CallStatus;
    Invoker& inv = *g->invoker;
    if (g->waitHash && hash == g->waitHash) return CS::Refused;  // it would put the game thread to sleep
    const std::size_t faults = inv.FaultCount(), unresolved = inv.UnresolvedCount();
    inv.Begin(hash);
    for (std::size_t i = 0; i < n; ++i) inv.Push64(cells[i]);
    const std::uint64_t* r = inv.Call();
    std::memcpy(ret, r, 4 * sizeof(std::uint64_t));
    if (inv.FaultCount() != faults) return CS::Fault;
    if (inv.UnresolvedCount() != unresolved) return CS::NotBound;
    return inv.LastCallFailed() ? CS::Refused : CS::Ok;
}

void ConsoleLogLine(const std::string& line) {
    std::lock_guard lock(g->consoleLogMu);
    if (!g->consoleLog) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::fprintf(g->consoleLog, "[%02u:%02u:%02u.%03u] %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, line.c_str());
    std::fflush(g->consoleLog);
}

std::string ConsoleTrace(const std::string& args) {
    static const std::uint64_t kCommand = EngineHash("VI_TRACE_COMMAND");
    if (!g->invoker->HasMapped(kCommand)) return "the native tracer needs the native table (shvi\\natives\\<build>.json)";
    auto reply = g->invoker->Invoke<std::uint64_t>(kCommand, args.c_str());
    return reply ? std::string(reinterpret_cast<const char*>(reply)) : std::string("the tracer did not answer");
}

// VI_CONSOLE_OPEN / VI_CONSOLE_IS_OPEN: the trainer's Misc > Console row, and any plugin.
int ConsoleOpenBinding() {
    if (!g || !g->console || !g->consoleUsable.load()) return 0;
    g->console->SetOpen(true);
    return 1;
}
bool ConsoleIsOpenBinding() { return g && g->console && g->console->IsOpen(); }

void SetupConsole() {
    if (GetFileAttributesW((g->host.exeDir + L"\\shvi\\console.off").c_str()) != INVALID_FILE_ATTRIBUTES) {
        SHVI_LOG("console: off (shvi\\console.off)");
        return;
    }
    console::Console::Env env;
    if (const NativeTable* t = g->profile->NativeTableInfo()) env.natives = console::SigsFromTable(*t);
    env.call = &ConsoleCall;
    env.bound = [](std::uint64_t h) { return g->invoker->HasMapped(h); };
    env.peek = &console::PeekCString;
    env.log = &ConsoleLogLine;
    env.trace = &ConsoleTrace;
    env.reload = &RequestReload;
    env.clock = [] { return static_cast<std::uint64_t>(GetTickCount64()); };
    const std::size_t sigs = env.natives.size();
    g->console = std::make_unique<console::Console>(std::move(env));
    g->consoleLog = _wfsopen((g->host.exeDir + L"\\shvi\\console.log").c_str(), L"a", _SH_DENYWR);
    ConsoleLogLine("--- session start ---");
    g->runPath = g->host.exeDir + L"\\shvi\\console.run";
    g->coreBindings.Bind<int()>(EngineHash("VI_CONSOLE_OPEN"), &ConsoleOpenBinding);
    g->coreBindings.Bind<bool()>(EngineHash("VI_CONSOLE_IS_OPEN"), &ConsoleIsOpenBinding);
    g->console->Print("FRO native console. help lists the commands; Esc or the key left of 1 closes.");
    SHVI_LOG("console: ready, %zu native signatures; the key left of 1 opens it (shvi\\console.log)", sigs);
}

// Everything after the first Resolve: more tries while the code is still packed, then the
// invoker, plugins and the tick hook. Runs on the caller's thread, or on a background thread
// for a hosted start whose first Resolve asked for a retry.
int FinishStart(std::unique_ptr<Core> core, pe::Module exe, ResolveResult rr, std::string scanLog) {
    HostInfo& host = core->host;
    for (int attempt = 1; attempt < 240 && rr == ResolveResult::Retry; ++attempt) {  // ~2 min: packed code
        Sleep(500);
        rr = core->profile->Resolve(host, exe, &scanLog);
    }
    SHVI_LOG("signature scan:\n%s", scanLog.c_str());
    if (rr != ResolveResult::Ok) {
        SHVI_LOG("required signatures missing for %s build %u; staying inert", core->gameName.c_str(),
                 core->profile->Build());
        overlay::SetEnabled(false);
        return SHVI_E_UNSUPPORTED;
    }

    GameProfile* prof = core->profile.get();
    Core* raw = core.get();
    // The core's own names (VI_CONSOLE_*) first, then the profile's.
    core->invoker = std::make_unique<Invoker>(
        [raw](std::uint64_t h) {
            NativeTarget t = raw->coreBindings.Find(h);
            return t.Valid() ? t : raw->profile->FindTarget(h);
        },
        prof->VectorFixup());
    core->invoker->SetGate([raw] { return raw->guard.Allowed(); });
    std::wstring cm = host.exeDir + L"\\shvi\\crossmap\\" + std::to_wstring(prof->Build()) + L".txt";
    if (core->crossmap.LoadFile(cm)) {
        core->invoker->SetCrossmap(&core->crossmap);
        SHVI_LOG("crossmap: %zu entries", core->crossmap.size());
    }
    std::size_t badDeny = 0;
    if (core->denylist.LoadFile(host.exeDir + L"\\shvi\\denylist.txt", &badDeny)) {
        core->invoker->SetDenylist(&core->denylist);
        SHVI_LOG("denylist: %zu natives denied (%zu bad lines)", core->denylist.size(), badDeny);
    }
    core->waitHash = prof->WaitNativeHash();

    g = core.release();  // lives for the process
    SetupConsole();
    SetupHotReload();
    LoadPlugins();
    if (!g->profile->InstallTick(&OnTick)) {
        SHVI_LOG("tick hook failed; staying inert");
        overlay::SetEnabled(false);
        g->guard.Latch("tick hook failed");
        return SHVI_E_UNSUPPORTED;
    }
    SHVI_LOG("ready: %zu plugin(s); scripts start after %d offline ticks", g->plugins.size(), OnlineGuard::kArmTicks);
    return SHVI_OK;
}

// hosted: the host (VIctory) calls us before title code runs, so Resolve runs once here and a
// Retry finishes on a background thread instead of blocking the host.
int Start(HostInfo hostIn, bool hosted) {
    auto core = std::make_unique<Core>();
    core->host = std::move(hostIn);
    HostInfo& host = core->host;

    CreateDirectoryW((host.exeDir + L"\\shvi").c_str(), nullptr);
    log::Init(host.exeDir + L"\\shvi\\shvi.log");
    SHVI_LOG("ScriptHook VI core, ABI %d.%d. Host %s %s (%s start)", SHVI_ABI_MAJOR, SHVI_ABI_MINOR,
             Narrow(host.exeName).c_str(), host.version.ToString().c_str(), hosted ? "hosted" : "proxy");

    std::vector<std::unique_ptr<GameProfile>> profiles = CreateGta6Profiles();
    for (auto& p : profiles)
        if (p->Matches(host)) { core->profile = std::move(p); break; }
    if (!core->profile) {
        SHVI_LOG("unsupported host executable; staying inert");
        return SHVI_E_UNSUPPORTED;
    }
    core->gameName = core->profile->Name();

    // Preflight guard: before touching any game code.
    core->antiCheat = core->profile->AntiCheatModules();
    auto flags = core->profile->OnlineCommandLineFlags();
    auto pre = OnlineGuard::Check(core->antiCheat, flags, GetCommandLineW(),
                                  [](std::wstring_view m) { return GetModuleHandleW(std::wstring(m).c_str()) != nullptr; });
    if (!pre.ok) {
        SHVI_LOG("preflight refused: %s", pre.reason.c_str());
        return SHVI_E_BLOCKED;
    }

    // T7.1 overlay: generic DXGI hooks, in before the host creates its swap chain when we can.
    // A failure is logged and the hook runs on without drawing.
    // shvi\overlay.off: no DXGI hooks at all (to tell the overlay's effects apart from the host's).
    if (GetFileAttributesW((host.exeDir + L"\\shvi\\overlay.off").c_str()) != INVALID_FILE_ATTRIBUTES) {
        SHVI_LOG("overlay: off (shvi\\overlay.off)");
    } else if (overlay::Install(&overlay::GlobalDrawList())) {
        bool pattern = GetFileAttributesW((host.exeDir + L"\\shvi\\overlay_test.on").c_str()) != INVALID_FILE_ATTRIBUTES;
        overlay::SetTestPattern(pattern);
        SHVI_LOG("overlay: installed%s", pattern ? "; test pattern on (shvi\\overlay_test.on)" : "");
    } else {
        SHVI_LOG("overlay: not installed; plugins run without drawing");
    }

    auto exe = pe::Module::FromLoaded(host.exe);
    if (!exe) {
        overlay::SetEnabled(false);
        return SHVI_E_UNSUPPORTED;
    }
    std::string scanLog;
    ResolveResult rr = core->profile->Resolve(host, *exe, &scanLog);
    if (hosted && rr == ResolveResult::Retry) {
        SHVI_LOG("hosted start: signatures need runtime data; resolving on a background thread");
        std::thread(FinishStart, std::move(core), std::move(*exe), rr, std::move(scanLog)).detach();
        return SHVI_OK;
    }
    return FinishStart(std::move(core), std::move(*exe), rr, std::move(scanLog));
}

int Start() {  // proxy path: the host exe is the process image
    HostInfo host;
    host.exe = GetModuleHandleW(nullptr);
    wchar_t buf[MAX_PATH * 2];
    GetModuleFileNameW(host.exe, buf, static_cast<DWORD>(std::size(buf)));
    host = HostInfoFromTitle(host.exe, buf);
    return Start(std::move(host), false);
}

// shvi_core_start and victory_on_title_mapped share one start per process.
int StartOnce(int (*start)(const void*), const void* arg) {
    static std::once_flag once;
    static int rc = SHVI_E_NOT_READY;
    std::call_once(once, [&] { rc = start(arg); });
    return rc;
}

}  // namespace
}  // namespace shvi

extern "C" __declspec(dllexport) int shvi_core_start() {
    return shvi::StartOnce([](const void*) { return shvi::Start(); }, nullptr);
}

// Hosted start (spec §6.1): VIctory calls this once with the title image it mapped, before
// any title code runs. Nonzero = refused (VIctory logs it and runs on).
extern "C" __declspec(dllexport) int __cdecl victory_on_title_mapped(const shvi::VictoryTitleInfo* info) {
    if (int rc = shvi::ValidateTitleInfo(info); rc != SHVI_OK) return rc;
    return shvi::StartOnce(
        [](const void* p) {
            auto* i = static_cast<const shvi::VictoryTitleInfo*>(p);
            return shvi::Start(shvi::HostInfoFromTitle(static_cast<HMODULE>(i->image_base), i->exe_path), true);
        },
        info);
}

extern "C" __declspec(dllexport) const shvi_api* shvi_get_api(std::uint32_t abiMajor) {
    return abiMajor == SHVI_ABI_MAJOR ? &shvi::g_api : nullptr;
}
