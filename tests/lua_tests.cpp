// The Lua host (samples/trainer/fro_lua.hpp) against a fake host: scripts loaded from strings, their pages in the
// menu, ticks, natives by name with converted arguments, the sandbox, the memory cap, the time budget, a script that
// stops, reload, the scripts folder and the memory API.
#include "../samples/trainer/fro_lua.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

int g_fail = 0, g_checks = 0;
#define CHECK(x) do { ++g_checks; if (!(x)) { ++g_fail; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); } } while (0)

// ------------------------------------------------------------------ fake host (as in tests/trainer_tests.cpp)
struct Call {
    std::uint64_t hash;
    std::vector<std::uint64_t> args;
};
std::vector<Call> g_calls;
std::uint64_t g_hash;
std::vector<std::uint64_t> g_args;
alignas(16) std::uint64_t g_ret[4];
std::set<std::uint64_t> g_bound;
std::map<std::uint64_t, std::vector<std::uint64_t>> g_results;
std::vector<std::string> g_log;

std::uint64_t H(const char* n) { return shvi::sdk::EngineHash(n); }
void Init(std::uint64_t h) { g_hash = h; g_args.clear(); }
void Push(std::uint64_t v) { g_args.push_back(v); }
std::uint64_t* CallFn() {
    g_calls.push_back({g_hash, g_args});
    std::memset(g_ret, 0, sizeof(g_ret));
    if (auto it = g_results.find(g_hash); it != g_results.end())
        for (std::size_t i = 0; i < it->second.size() && i < 4; ++i) g_ret[i] = it->second[i];
    return g_ret;
}
int Exists(std::uint64_t h) { return g_bound.count(h) ? 1 : 0; }
void LogFn(const char* m) { g_log.emplace_back(m); }

shvi_api MakeApi() {
    shvi_api a{};
    a.size = sizeof(a);
    a.abi_major = SHVI_ABI_MAJOR;
    a.abi_minor = SHVI_ABI_MINOR;
    a.log = LogFn;
    a.native_init = Init;
    a.native_push64 = Push;
    a.native_call = CallFn;
    a.native_exists = Exists;
    a.script_wait = [](std::uint32_t) {};
    return a;
}

const shvi_entity_ref kPed{0x1111, 0x2222}, kVeh{0x3333, 0x4444};
std::uint64_t F(float f) { return shvi_f2u(f); }
std::uint64_t PackXY(float x, float y) { return F(x) | (F(y) << 32); }

std::vector<const Call*> Calls(const char* name) {
    std::vector<const Call*> out;
    for (auto& c : g_calls)
        if (c.hash == H(name)) out.push_back(&c);
    return out;
}
bool Logged(const std::string& line) {
    for (const auto& l : g_log)
        if (l == line) return true;
    return false;
}
// A log line that holds every fragment.
bool LoggedWith(std::initializer_list<const char*> parts) {
    for (const auto& l : g_log) {
        bool all = true;
        for (const char* p : parts) all = all && l.find(p) != std::string::npos;
        if (all) return true;
    }
    return false;
}
int CountLogged(const std::string& line) {
    int n = 0;
    for (const auto& l : g_log) n += l == line ? 1 : 0;
    return n;
}

// A native table in the installed file's format, with the types of the real one.
const char* kTable = R"({"build": {"pe_timestamp": 1794606036}, "natives": {
  "PLAYER_PED_ID": {"rva": "0x1", "id": "0x6471F11FF69D8A77", "args": 0, "ret": "entity", "params": []},
  "GET_ENTITY_COORDS": {"rva": "0x2", "id": "0x6C660BB25792A0F9", "args": 3, "ret": "vector3", "params": ["entity", "bool"]},
  "SET_ENTITY_COORDS": {"rva": "0x3", "id": "0xF9F5FD94F97BC258", "args": 9, "ret": null, "params": ["entity", "vector3", "bool", "bool", "bool", "bool", "float"]},
  "GET_CLOCK_HOURS": {"rva": "0x4", "id": "0x3D4E6E6637D30DF7", "args": 0, "ret": "int", "params": []},
  "SET_CLOCK_TIME": {"rva": "0x5", "id": "0x04D21127C5AD3A60", "args": 4, "ret": null, "params": ["int", "int", "int", "bool"]},
  "IS_ENTITY_VISIBLE": {"rva": "0x6", "id": "0x805BFB3500369134", "args": 2, "ret": "bool", "params": ["entity"]},
  "GET_ENTITY_HEADING": {"rva": "0x7", "id": "0x91D0AAF83DCF226A", "args": 2, "ret": "float", "params": ["entity"]},
  "_0xC9441974E6FA0BD7": {"rva": "0x8", "id": "0xC9441974E6FA0BD7", "args": 3, "ret": null, "params": ["int", "int", "int"]},
  "_0x7E150FA21ADC5E1F": {"rva": "0x9", "id": "0x7E150FA21ADC5E1F", "args": 1, "ret": "cells4", "params": ["uint"]},
  "GET_ENTITY_MODEL": {"rva": "0xA", "id": "0x1234", "args": 2, "ret": "uint", "params": ["entity"]},
  "SAY_TEXT": {"rva": "0xB", "id": "0x5678", "args": 1, "ret": null, "params": ["string"]},
  "ADD_EXPLOSION": {"rva": "0xC", "id": "0x6256DACF8290A709", "args": 7, "ret": null, "params": ["vector3", "int", "float", "bool", "bool", "float"]},
  "VI_CRASH_NOW_INT": {"rva": "0xD", "id": "0x8FF02DDB3D89C6BE", "args": 1, "ret": null, "params": ["int"]}
}})";

void Reset() {
    g_calls.clear();
    g_results.clear();
    g_bound.clear();
    g_log.clear();
    for (const auto& m : trainer::kNativeMeta) g_bound.insert(H(m.name));
    for (const char* n : {"_0xC9441974E6FA0BD7", "_0x7E150FA21ADC5E1F", "GET_ENTITY_MODEL", "SAY_TEXT"}) g_bound.insert(H(n));
    g_bound.erase(H("ADD_EXPLOSION"));  // in the table, not bound in this "build"
    g_results[H("PLAYER_PED_ID")] = {kPed.lo, kPed.hi};
}

using Item = shvi::ui::Item;
using shvi::ui::Action;

struct Fixture {
    shvi_api api = MakeApi();
    trainer::Trainer t;
    std::unique_ptr<fro::lua::Host> host;
    std::vector<fro::lua::File> files;
    std::unique_ptr<shvi::ui::Menu> menu;
    int builtVersion = -1;
    std::uint32_t now = 1000;

    explicit Fixture(const std::string& shviDir = "", bool table = true) {
        Reset();
        shvi::api() = &api;
        t.SetClock([this] { return now; });
        t.settings.showStatus = false;  // the trainer's own status line would call natives the tests count
        t.Refresh();
        t.Tick();
        host = std::make_unique<fro::lua::Host>(t, shviDir);
        if (shviDir.empty()) host->SetSource([this] { return files; });
        if (table) CHECK(host->SetNativeTable(kTable));
    }
    ~Fixture() {
        menu.reset();  // its rows point into the host
        host.reset();
    }
    void Add(const char* name, std::string code) { files.push_back({name, std::move(code), ""}); }
    // One plugin frame, as trainer_main runs it: a new menu when the scripts changed, the trainer's tick, the scripts'.
    void Frame(std::uint32_t ms = 16) {
        if (!menu || host->Version() != builtVersion) Rebuild();
        now += ms;
        t.Tick(menu->IsOpen());
        host->Tick(*menu);
    }
    void Rebuild() {
        const bool open = menu && menu->IsOpen();
        const std::vector<int> path = menu ? menu->Path() : std::vector<int>{};
        menu = std::make_unique<shvi::ui::Menu>("FRO TRAINER");
        host->BuildMenu(*menu);
        builtVersion = host->Version();
        menu->RestorePath(path);
        menu->SetOpen(open);
    }
    // Loads the scripts (first frame) and shows them in the menu (second frame).
    void Start() {
        Frame();
        Frame();
    }
    fro::lua::Script* S(const char* name) { return host->Find(name); }

    static int IndexOf(const shvi::ui::Page& p, const std::string& label) {
        const auto& items = p.Items();
        for (std::size_t i = 0; i < items.size(); ++i)
            if (items[i].label == label) return static_cast<int>(i);
        return -1;
    }
    const shvi::ui::Page* ScriptsPage() const {
        for (const auto& it : menu->Root().Items())
            if (it.label == "Scripts") return it.page;
        return nullptr;
    }
    const Item* ScriptsRow(const std::string& label) const {
        const shvi::ui::Page* p = ScriptsPage();
        const int i = p ? IndexOf(*p, label) : -1;
        return i < 0 ? nullptr : &p->Items()[static_cast<std::size_t>(i)];
    }
    // Opens the menu on Scripts > title and lets the host build the page.
    bool Enter(const std::string& title) {
        const auto& root = menu->Root().Items();
        int s = -1;
        for (std::size_t i = 0; i < root.size(); ++i)
            if (root[i].label == "Scripts") s = static_cast<int>(i);
        if (s < 0) return false;
        const int p = IndexOf(*root[static_cast<std::size_t>(s)].page, title);
        if (p < 0) return false;
        menu->RestorePath({s, p, 0});
        menu->SetOpen(true);
        Frame();
        return menu->Current().Title() == title;
    }
    const Item* Row(const std::string& label) const {
        const int i = IndexOf(menu->Current(), label);
        return i < 0 ? nullptr : &menu->Current().Items()[static_cast<std::size_t>(i)];
    }
    // Moves the cursor to a row of the current page and sends a key, the way the menu does it.
    bool Use(const std::string& label, Action a = Action::Select) {
        const int i = IndexOf(menu->Current(), label);
        if (i < 0) return false;
        std::vector<int> path = menu->Path();
        path.back() = i;
        menu->RestorePath(path);
        menu->Handle(a);
        return true;
    }
};

// ------------------------------------------------------------------ tests
void TestPagesAndRows() {
    Fixture fx;
    fx.Add("demo.lua", R"(
        local god, level, presses, builds = false, 2, 0, 0
        fro.page("Demo", function(ui)
            builds = builds + 1
            ui.text("Build " .. builds)
            ui.text("Hello from Lua")
            ui.button("Press", function() presses = presses + 1; fro.log("pressed " .. presses) end)
            ui.hint("Counts presses")
            ui.toggle("God", function() return god end, function(on) god = on; fro.log("god " .. tostring(on)) end)
            ui.int("Level", 0, 5, function() return level end, function(v) level = v; fro.log("level " .. v) end)
            ui.float("Scale", 0.5, 2.0, 1.25, function(v) fro.log(string.format("scale %.2f", v)) end, 0.25, 2)
            ui.text("Presses: " .. presses)
        end)
        fro.page("Empty", function(ui) end)
    )");
    fx.Start();
    const Item* scripts = nullptr;
    for (const auto& it : fx.menu->Root().Items())
        if (it.label == "Scripts") scripts = &it;
    CHECK(scripts && scripts->kind == Item::Submenu && scripts->tag == "1/1");
    CHECK(fx.ScriptsRow("Reload scripts") && fx.ScriptsRow("Reload scripts")->detail == "1 running");
    const Item* demo = fx.ScriptsRow("Demo");
    CHECK(demo && demo->kind == Item::Submenu && demo->hint == "From demo.lua");
    CHECK(fx.ScriptsRow("Empty") != nullptr);
    CHECK(LoggedWith({"lua demo: loaded, 2 page(s), 0 tick(s), ", " KiB"}));

    CHECK(fx.Enter("Demo"));
    CHECK(fx.Row("Hello from Lua") && fx.Row("Hello from Lua")->kind == Item::Section);
    CHECK(fx.Row("Press") && fx.Row("Press")->kind == Item::Button && fx.Row("Press")->hint == "Counts presses");
    CHECK(fx.Row("God") && fx.Row("God")->kind == Item::Toggle && !*fx.Row("God")->flag);
    CHECK(fx.Row("Level") && *fx.Row("Level")->ival == 2 && fx.Row("Level")->imin == 0 && fx.Row("Level")->imax == 5);
    CHECK(fx.Row("Scale") && *fx.Row("Scale")->fval == 1.25f && fx.Row("Scale")->fstep == 0.25f);
    CHECK(fx.Row("Presses: 0") != nullptr);

    CHECK(fx.Use("Press"));
    CHECK(Logged("lua demo: pressed 1"));
    fx.Frame();  // the page is built again after a row was used
    CHECK(fx.Row("Presses: 1") != nullptr && fx.Row("Presses: 0") == nullptr);
    CHECK(fx.menu->Current().Title() == "Demo");

    CHECK(fx.Use("God", Action::Right));
    CHECK(Logged("lua demo: god true"));
    fx.Frame();
    CHECK(*fx.Row("God")->flag);
    CHECK(fx.Use("Level", Action::Right));
    CHECK(Logged("lua demo: level 3"));
    for (int i = 0; i < 4; ++i) fx.Use("Level", Action::Right);
    fx.Frame();
    CHECK(*fx.Row("Level")->ival == 5);  // clamped by the row
    CHECK(fx.Use("Scale", Action::Left));
    CHECK(Logged("lua demo: scale 1.00"));

    // the open page is built again every kPageRefreshMs even when nothing was used, not every frame
    fx.Frame(fro::lua::kPageRefreshMs);
    std::string build;
    for (const auto& it : fx.menu->Current().Items())
        if (it.label.rfind("Build ", 0) == 0) build = it.label;
    fx.Frame(16);
    CHECK(!build.empty() && fx.Row(build) != nullptr);
    fx.Frame(fro::lua::kPageRefreshMs);
    CHECK(!build.empty() && fx.Row(build) == nullptr);
    CHECK(fx.Row("Presses: 1") != nullptr);

    fx.menu->RestorePath({0, fx.IndexOf(*fx.ScriptsPage(), "Empty"), 0});
    fx.Frame();
    CHECK(fx.menu->Current().Title() == "Empty" && fx.Row("(this page has no rows)") != nullptr);
}

void TestTicks() {
    Fixture fx;
    fx.Add("ticker.lua", R"(
        local n = 0
        fro.on_tick(100, function() n = n + 1; fro.log("tick " .. n) end)
    )");
    fx.Frame();  // loads (the interval starts now)
    CHECK(fx.host->Loaded() && fx.S("ticker") && !fx.S("ticker")->failed);
    fx.Frame(50);
    CHECK(!LoggedWith({"lua ticker: tick"}));
    fx.Frame(50);
    CHECK(Logged("lua ticker: tick 1"));
    fx.Frame(99);
    CHECK(!Logged("lua ticker: tick 2"));
    fx.Frame(1);
    CHECK(Logged("lua ticker: tick 2"));
    CHECK(!fx.menu->IsOpen());  // ticks run with the menu closed
    // no player: no ticks
    g_results[H("PLAYER_PED_ID")] = {0, 0};
    fx.Frame(500);
    CHECK(!Logged("lua ticker: tick 3"));
    g_results[H("PLAYER_PED_ID")] = {kPed.lo, kPed.hi};
    fx.Frame(100);
    CHECK(Logged("lua ticker: tick 3"));

    // the interval is 16..60000 ms, and ticks and pages are declared at load only
    Fixture bad;
    bad.Add("fast.lua", "fro.on_tick(10, function() end)");
    bad.Add("late.lua", "fro.on_tick(100, function() fro.page('Late', function(ui) end) end)");
    bad.Add("slow.lua", "fro.on_tick(60001, function() end)");
    bad.Start();
    CHECK(bad.S("fast")->failed && bad.S("fast")->error.find("16 to 60000 ms") != std::string::npos);
    CHECK(bad.S("slow")->failed);
    CHECK(!bad.S("late")->failed);
    bad.Frame(100);
    CHECK(bad.S("late")->failed && bad.S("late")->error.find("only while the script loads") != std::string::npos);
}

void TestNatives() {
    Fixture fx;
    g_results[H("GET_ENTITY_COORDS")] = {PackXY(10.5f, -2.25f), F(30.0f)};
    g_results[H("GET_CLOCK_HOURS")] = {0xFFFFFFFF00000017ull};
    g_results[H("IS_ENTITY_VISIBLE")] = {0x100};  // only the low byte counts: false
    g_results[H("GET_ENTITY_HEADING")] = {F(1.5f)};
    g_results[H("_0x7E150FA21ADC5E1F")] = {1, 2, 3, 4};
    g_results[H("GET_ENTITY_MODEL")] = {0xFFFFFFFFB779A091ull};
    fx.Add("nat.lua", R"(
        local ped = fro.player_ped()
        fro.native("SET_ENTITY_COORDS", ped, {1.5, 2.5, 3.5}, false, false, false, true, 0.25)
        fro.native("set_entity_coords", ped, {x = 4, y = 5, z = 6}, true, 0, false, 1, 0)
        local p = fro.native("GET_ENTITY_COORDS", ped, true)
        fro.log(string.format("coords %.2f %.2f %.2f", p.x, p.y, p.z))
        fro.log("hours " .. fro.native("GET_CLOCK_HOURS"))
        fro.log("visible " .. tostring(fro.native("IS_ENTITY_VISIBLE", ped)))
        fro.log(string.format("heading %.3f", fro.native(0x91D0AAF83DCF226A, ped)))
        fro.log("model " .. fro.native("GET_ENTITY_MODEL", ped))
        fro.native("SET_CLOCK_TIME", 23, 0xFFFFFFFF, -1, true)
        local cells = fro.native("_0x7E150FA21ADC5E1F", 0xDEADBEEF)
        fro.log("cells " .. #cells .. " " .. cells[1] .. " " .. cells[4])
        fro.invoke(0xC9441974E6FA0BD7, {args = {"hash", "int", "int"}}, 0x257E5BAC, 0, 100)
        fro.invoke("_0xc9441974e6fa0bd7", {args = {"int", "int", "int"}}, 1, 2, 3)
        local h = fro.invoke("GET_ENTITY_HEADING", {args = {"ped"}, returns = "float"}, ped)
        fro.log(string.format("invoked heading %.1f", h))
        local function try(tag, ...) local ok, err = pcall(...) fro.log(tag .. " " .. tostring(ok) .. " " .. tostring(err)) end
        try("count", fro.native, "SET_CLOCK_TIME", 1, 2)
        try("string", fro.native, "SET_CLOCK_TIME", "a", 0, 0, true)
        try("fraction", fro.native, "SET_CLOCK_TIME", 1.5, 0, 0, true)
        try("wide", fro.native, "SET_CLOCK_TIME", 0x100000000, 0, 0, true)
        try("entity", fro.native, "GET_ENTITY_HEADING", {1})
        try("vector", fro.native, "SET_ENTITY_COORDS", ped, {1, 2}, false, false, false, true, 0)
        try("unknown", fro.native, "NOT_A_NATIVE")
        try("unsupported", fro.native, "SAY_TEXT", "x")
        try("unbound", fro.native, "ADD_EXPLOSION", {0, 0, 0}, 1, 1.0, true, false, 0.0)
        try("denied", fro.native, "VI_CRASH_NOW_INT", 1)
        try("cells", fro.invoke, "_0xC9441974E6FA0BD7", {args = {"int", "int"}}, 1, 2)
        try("type", fro.invoke, "_0xC9441974E6FA0BD7", {args = {"string"}}, "x")
        fro.log("exists " .. tostring(fro.native_exists("GET_CLOCK_HOURS")) .. " " .. tostring(fro.native_exists("ADD_EXPLOSION")) ..
                " " .. tostring(fro.native_exists("VI_CRASH_NOW_INT")) .. " " .. tostring(fro.native_exists(0xC9441974E6FA0BD7)))
    )");
    fx.Frame();
    CHECK(fx.S("nat") && !fx.S("nat")->failed);
    auto set = Calls("SET_ENTITY_COORDS");
    CHECK(set.size() == 2);
    if (set.size() == 2) {
        CHECK((set[0]->args == std::vector<std::uint64_t>{kPed.lo, kPed.hi, PackXY(1.5f, 2.5f), F(3.5f), 0, 0, 0, 1, F(0.25f)}));
        CHECK((set[1]->args == std::vector<std::uint64_t>{kPed.lo, kPed.hi, PackXY(4, 5), F(6), 1, 0, 0, 1, F(0)}));
    }
    CHECK(Logged("lua nat: coords 10.50 -2.25 30.00"));
    CHECK(Logged("lua nat: hours 23"));  // int: the low 32 bits, signed
    CHECK(Logged("lua nat: visible false"));
    CHECK(Logged("lua nat: heading 1.500") && Calls("GET_ENTITY_HEADING").size() == 2);  // by hash, then fro.invoke
    CHECK(Logged("lua nat: model 3078201489"));  // uint: zero-extended
    auto clock = Calls("SET_CLOCK_TIME");
    CHECK(clock.size() == 1 && (clock[0]->args == std::vector<std::uint64_t>{23, ~0ull, ~0ull, 1}));  // int: sign-extended
    auto cells = Calls("_0x7E150FA21ADC5E1F");
    CHECK(cells.size() == 1 && cells[0]->args == std::vector<std::uint64_t>{0xDEADBEEFull});  // uint: zero-extended
    CHECK(Logged("lua nat: cells 4 1 4"));
    auto rank = Calls("_0xC9441974E6FA0BD7");
    CHECK(rank.size() == 2 && (rank[0]->args == std::vector<std::uint64_t>{0x257E5BAC, 0, 100}) &&
          (rank[1]->args == std::vector<std::uint64_t>{1, 2, 3}));
    CHECK(Logged("lua nat: invoked heading 1.5"));
    CHECK(LoggedWith({"lua nat: count false", "SET_CLOCK_TIME takes 4 argument(s), 2 given"}));
    CHECK(LoggedWith({"lua nat: string false", "argument 1: an integer is expected, not string"}));
    CHECK(LoggedWith({"lua nat: fraction false", "not a fraction"}));
    CHECK(LoggedWith({"lua nat: wide false", "does not fit in 32 bits"}));
    CHECK(LoggedWith({"lua nat: entity false", "an entity is {lo, hi}"}));
    CHECK(LoggedWith({"lua nat: vector false", "argument 2 z: a number is expected"}));
    CHECK(LoggedWith({"lua nat: unknown false", "NOT_A_NATIVE is not in the native table"}));
    CHECK(LoggedWith({"lua nat: unsupported false", "cannot convert (string): use fro.invoke"}));
    CHECK(LoggedWith({"lua nat: unbound false", "ADD_EXPLOSION is not bound in this game build"}));
    CHECK(LoggedWith({"lua nat: denied false", "VI_CRASH_NOW_INT must not be called"}));
    CHECK(LoggedWith({"lua nat: cells false", "the signature has 2 cell(s), the native table says 3"}));
    CHECK(LoggedWith({"lua nat: type false", "('string') is not one of"}));
    CHECK(Logged("lua nat: exists true false false true"));
    CHECK(Calls("ADD_EXPLOSION").empty() && Calls("VI_CRASH_NOW_INT").empty() && Calls("SAY_TEXT").empty());

    // without a native table fro.native says why; fro.invoke still works with its own signature
    Fixture none("", false);
    none.Add("raw.lua", R"(
        local ok, err = pcall(fro.native, "GET_CLOCK_HOURS")
        fro.log(tostring(ok) .. " " .. err)
        fro.log("hours " .. fro.invoke("GET_CLOCK_HOURS", {returns = "int"}))
    )");
    g_results[H("GET_CLOCK_HOURS")] = {7};
    none.Frame();
    CHECK(LoggedWith({"lua raw: false", "fro.native: no native table"}));
    CHECK(Logged("lua raw: hours 7"));
}

void TestPlayerHelpers() {
    Fixture fx;
    fx.Add("me.lua", R"(
        fro.on_tick(16, function()
            local p, v = fro.player_ped(), fro.player_vehicle()
            fro.log(string.format("ped %x %x vehicle %s now %d joaat %d", p[1], p[2], v and string.format("%x %x", v[1], v[2]) or "none",
                                  fro.now(), fro.joaat("ADDER")))
        end)
        fro.on_tick(16, function() fro.notify("Hello") end)
    )");
    fx.Frame();
    fx.Frame(16);
    CHECK(Logged("lua me: ped 1111 2222 vehicle none now " + std::to_string(fx.now) + " joaat 3078201489"));
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    fx.Frame(16);
    CHECK(Logged("lua me: ped 1111 2222 vehicle 3333 4444 now " + std::to_string(fx.now) + " joaat 3078201489"));
    // fro.notify: the status line, and the log once per new text
    CHECK(fx.t.HasNotice() && fx.t.Status() == "Hello");
    CHECK(CountLogged("lua me: notify: Hello") == 1);
}

void TestSandbox() {
    Fixture fx;
    fx.Add("box.lua", R"(
        for _, n in ipairs({"io", "os", "require", "load", "loadstring", "dofile", "loadfile", "debug", "package", "coroutine",
                            "string", "table", "math", "utf8", "collectgarbage", "pcall", "fro"}) do
            fro.log(n .. "=" .. type(_G[n]))
        end
        fro.log("script " .. fro.script .. " memory " .. type(fro.memory))
        print("printed", 1, true, nil)
        local ok, a, b = xpcall(function(x, y) return x + y, "two" end, function(e) return "never" end, 2, 3)
        fro.log("xpcall ok " .. tostring(ok) .. " " .. a .. " " .. b)
        ok, a = xpcall(function() error("bad", 0) end, function(e) return "handled " .. e end)
        fro.log("xpcall err " .. tostring(ok) .. " " .. a)
        ok, a = xpcall(function() error("bad", 0) end, function(e) error("worse", 0) end)
        fro.log("xpcall handler err " .. tostring(ok) .. " " .. a)
        local t = setmetatable({}, {__index = function(_, k) return k .. "!" end})
        fro.log("meta " .. t.hi)
    )");
    static const char kBytecode[] = "\x1bLua\x54\x00 not really a chunk";
    fx.Add("bytecode.lua", std::string(kBytecode, sizeof(kBytecode) - 1));
    fx.Add("syntax.lua", "fro.log('a' ..)");
    fx.Start();
    for (const char* gone : {"io", "os", "require", "load", "loadstring", "dofile", "loadfile", "debug", "package", "coroutine"})
        CHECK(Logged(std::string("lua box: ") + gone + "=nil"));
    for (const char* kept : {"string", "table", "math", "utf8", "fro"}) CHECK(Logged(std::string("lua box: ") + kept + "=table"));
    CHECK(Logged("lua box: collectgarbage=function") && Logged("lua box: pcall=function"));
    CHECK(Logged("lua box: script box memory table"));
    CHECK(Logged("lua box: printed\t1\ttrue\tnil"));
    CHECK(Logged("lua box: xpcall ok true 5 two"));
    CHECK(Logged("lua box: xpcall err false handled bad"));
    CHECK(Logged("lua box: xpcall handler err false worse"));
    CHECK(Logged("lua box: meta hi!"));
    CHECK(fx.S("bytecode")->failed && fx.S("bytecode")->error.find("binary chunk") != std::string::npos);
    CHECK(fx.S("syntax")->failed && fx.S("syntax")->error.find("syntax.lua:1:") != std::string::npos);
    CHECK(!fx.S("bytecode")->L && !fx.S("syntax")->L);  // a stopped script's state is closed
}

void TestMemoryCap() {
    Fixture fx;
    fx.Add("mem.lua", R"(
        fro.log("4 MiB " .. tostring(#string.rep("y", 4 * 1024 * 1024) == 4194304))
        fro.page("Mem", function(ui) ui.button("Grow", function() local s = string.rep("x", 20 * 1024 * 1024) end) end)
    )");
    fx.Start();
    CHECK(Logged("lua mem: 4 MiB true"));
    CHECK(fx.S("mem")->peak > (8u << 20) && fx.S("mem")->peak <= fro::lua::kMemoryCap);
    CHECK(fx.Enter("Mem"));
    CHECK(fx.Use("Grow"));
    CHECK(fx.S("mem")->failed && fx.S("mem")->error.find("not enough memory") != std::string::npos);
    CHECK(fx.S("mem")->peak <= fro::lua::kMemoryCap);
}

void TestTimeBudget() {
    Fixture fx;
    fx.Add("spin.lua", "fro.on_tick(16, function() while true do end end)");
    fx.Add("sly.lua", "fro.on_tick(16, function() while true do pcall(function() while true do end end) end end)");
    fx.Add("handler.lua", "fro.on_tick(16, function() xpcall(function() while true do end end, function() while true do end end) end)");
    fx.Add("top.lua", "while true do end");
    fx.Add("gc.lua", "setmetatable({}, {__gc = function() while true do end end}) collectgarbage()");
    fx.Add("fine.lua", "local n = 0 fro.on_tick(16, function() n = n + 1 fro.log('fine ' .. n) end)");
    const auto t0 = std::chrono::steady_clock::now();
    fx.Frame();  // loads: top.lua spins at its top level
    CHECK(fx.S("top")->failed && fx.S("top")->error.find("took longer than 50 ms") != std::string::npos);
    CHECK(fx.S("gc")->failed && fx.S("gc")->error.find("cannot use __gc") != std::string::npos);
    fx.Frame(16);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    for (const char* n : {"spin", "sly", "handler"}) {
        CHECK(fx.S(n)->failed);
        CHECK(fx.S(n)->error.find("took longer than 3 ms") != std::string::npos);
    }
    CHECK(ms < 2000);
    CHECK(Logged("lua fine: fine 1"));
    fx.Frame(16);
    CHECK(Logged("lua fine: fine 2") && !fx.S("fine")->failed);
}

void TestStoppedScript() {
    Fixture fx;
    fx.Add("bad.lua", R"(
        fro.page("Bad page", function(ui) ui.button("Boom", function() error("boom") end) end)
        fro.on_tick(16, function() fro.log("bad tick") end)
    )");
    fx.Add("good.lua", "fro.on_tick(16, function() fro.log('good tick') end)");
    fx.Start();
    CHECK(fx.ScriptsRow("Bad page") != nullptr);
    CHECK(fx.Enter("Bad page"));
    const int version = fx.host->Version();
    const auto boom = fx.Row("Boom")->onSelect;
    CHECK(fx.Use("Boom"));
    fro::lua::Script* bad = fx.S("bad");
    CHECK(bad->failed && bad->error == "bad.lua:2: boom");
    CHECK(fx.t.Status() == "Lua bad.lua stopped: bad.lua:2: boom");
    CHECK(LoggedWith({"lua bad: stopped: bad.lua:2: boom", "stack traceback"}));
    CHECK(fx.host->Version() == version + 1);
    boom();  // the old row does nothing now
    g_log.clear();
    fx.Frame(16);  // the menu is rebuilt: the page is gone, the script is listed with its error
    CHECK(fx.ScriptsRow("Bad page") == nullptr);
    const Item* line = fx.ScriptsRow("bad.lua");
    CHECK(line && line->tag == "ERROR" && line->hint == "bad.lua:2: boom");
    CHECK(fx.IndexOf(*fx.ScriptsPage(), "Stopped") >= 0);
    CHECK(fx.ScriptsRow("Reload scripts")->detail == "1 running");
    CHECK(Logged("lua good: good tick") && !Logged("lua bad: bad tick"));
    if (line) line->onSelect();
    CHECK(fx.t.Status() == "Lua bad.lua: bad.lua:2: boom");
}

void TestReload() {
    Fixture fx;
    fx.Add("a.lua", R"(fro.log("v1") fro.page("A", function(ui) ui.button("Hi", function() fro.log("hi v1") end) end))");
    fx.Start();
    CHECK(Logged("lua a: v1"));
    CHECK(fx.Enter("A"));
    const auto hi = fx.Row("Hi")->onSelect;
    fx.files[0].code = R"(fro.log("v2") fro.page("A2", function(ui) ui.button("Hi", function() fro.log("hi v2") end) end))";
    fx.files.push_back({"b.lua", "fro.log('b loaded')", ""});
    fx.menu->RestorePath({0, 0});  // Scripts > Reload scripts
    const int version = fx.host->Version();
    fx.menu->Handle(Action::Select);
    CHECK(fx.host->Version() == version && !Logged("lua a: v2"));  // not from inside the menu callback
    fx.Frame();
    CHECK(Logged("lua a: v2") && Logged("lua b: b loaded") && fx.host->Version() == version + 1);
    hi();  // a row of the old script
    CHECK(!Logged("lua a: hi v1"));
    fx.Frame();
    CHECK(fx.ScriptsRow("A") == nullptr && fx.ScriptsRow("A2") != nullptr && fx.ScriptsRow("Reload scripts")->detail == "2 running");
    CHECK(fx.Enter("A2"));
    CHECK(fx.Use("Hi") && Logged("lua a: hi v2"));
}

void TestWaitsForThePlayer() {
    Fixture fx;
    fx.Add("w.lua", "fro.log('loaded')");
    g_results[H("PLAYER_PED_ID")] = {0, 0};
    fx.Frame();
    fx.Frame();
    CHECK(!fx.host->Loaded() && !Logged("lua w: loaded"));
    CHECK(fx.ScriptsRow("Scripts load once you are in the world") != nullptr && fx.ScriptsRow("Reload scripts") == nullptr);
    g_results[H("PLAYER_PED_ID")] = {kPed.lo, kPed.hi};
    fx.Frame();
    CHECK(fx.host->Loaded() && Logged("lua w: loaded"));
}

void TestApiRules() {
    Fixture fx;
    fx.Add("dup.lua", "fro.page('P', function(ui) end) fro.page('P', function(ui) end)");
    fx.Add("empty.lua", "fro.page('  ', function(ui) end)");
    fx.Add("outside.lua", R"(
        local saved
        fro.page("O", function(ui) saved = ui ui.text("in") end)
        fro.on_tick(100, function() if saved then saved.button("late", function() end) end end)
    )");
    fx.Add("hint.lua", "fro.page('H', function(ui) ui.hint('nothing yet') end)");
    fx.Add("setter.lua", "fro.page('S', function(ui) ui.toggle('t', true, 'not a function') end)");
    fx.Add("range.lua", "fro.page('R', function(ui) ui.int('i', 5, 1, 0, function() end) end)");
    fx.Start();
    CHECK(fx.S("dup")->failed && fx.S("dup")->error.find("exists already") != std::string::npos);
    CHECK(fx.S("empty")->failed && fx.S("empty")->error.find("must not be empty") != std::string::npos);
    CHECK(fx.S("hint")->failed && fx.S("hint")->error.find("add a row first") != std::string::npos);
    CHECK(fx.S("setter")->failed && fx.S("setter")->error.find("must be a function") != std::string::npos);
    CHECK(fx.S("range")->failed && fx.S("range")->error.find("min must not be above max") != std::string::npos);
    CHECK(!fx.S("outside")->failed);
    fx.Frame(100);
    CHECK(fx.S("outside")->failed && fx.S("outside")->error.find("only inside the page function") != std::string::npos);
}

#if defined(_WIN32)
alignas(16) std::uint8_t g_buf[64];
const char kMarker[] = "fro-lua-test-marker-7f3a9c51";

std::string HexBytes(const void* p, std::size_t n) {
    std::string s;
    char b[4];
    for (std::size_t i = 0; i < n; ++i) {
        std::snprintf(b, sizeof(b), "%02X ", static_cast<const std::uint8_t*>(p)[i]);
        s += b;
    }
    return s;
}

void TestMemory() {
    char exe[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    const std::string exeName = std::filesystem::path(exe).filename().string();
    auto* ro = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    ro[0] = 42;
    DWORD old = 0;
    VirtualProtect(ro, 4096, PAGE_READONLY, &old);
    void* reserved = VirtualAlloc(nullptr, 4096, MEM_RESERVE, PAGE_NOACCESS);
    std::memset(g_buf, 0, sizeof(g_buf));
    char head[256];
    std::snprintf(head, sizeof(head), "local a, ro, gone, marker = %llu, %llu, %llu, %llu\n",
                  static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(g_buf)),
                  static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(ro)),
                  static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(reserved)),
                  static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(kMarker)));
    // the marker's bytes as a pattern: the text of the pattern lives in the script, never in the exe's .rdata
    std::string code = "local exe = \"" + exeName + "\"\nlocal pattern = \"" + HexBytes(kMarker, sizeof(kMarker) - 1) + "\"\n" + head;
    code += R"(
        local m = fro.memory
        assert(m.write(a, "int32", -5))
        fro.log("i32 " .. m.read(a, "int32") .. " u32 " .. m.read(a, "uint32") .. " hex " .. m.read(string.format("0x%X", a), "int16"))
        assert(m.write(a + 8, "float", 1.5) and m.write(a + 16, "double", 2.25) and m.write(a + 24, "bool", true))
        assert(m.write(a + 32, "int64", -2) and m.write(a + 40, "uint8", 255) and m.write(a + 41, "int8", -1) and m.write(a + 42, "uint16", 65535))
        fro.log("f " .. m.read(a + 8, "float") .. " d " .. m.read(a + 16, "double") .. " b " .. tostring(m.read(a + 24, "bool")) ..
                " i64 " .. m.read(a + 32, "int64") .. " u8 " .. m.read(a + 40, "uint8") .. " i8 " .. m.read(a + 41, "int8") ..
                " u64 " .. m.read(a + 32, "uint64") .. " ptr " .. m.read(a + 32, "pointer"))
        fro.log("bytes " .. tostring(m.read_bytes(a + 8, 4) == string.pack("<f", 1.5)))
        assert(m.write_bytes(a + 48, "\1\2\3\4"))
        local ok, err = pcall(m.write, a, "uint8", 256)
        fro.log("range " .. tostring(ok) .. " " .. err)
        ok, err = pcall(m.read, a, "int128")
        fro.log("type " .. tostring(ok))
        local v, why = m.write(ro, "uint8", 7)
        fro.log("ro " .. tostring(v) .. " " .. why .. " still " .. m.read(ro, "uint8"))
        v, why = m.read(gone, "int32")
        fro.log("gone " .. tostring(v) .. " " .. why)
        v, why = m.write_bytes(gone, "x")
        fro.log("gone write " .. tostring(v))
        local found = m.find_pattern(pattern, exe, ".rdata")
        fro.log("found " .. tostring(found == marker))
        local wild = m.find_pattern(pattern:gsub("^%x%x ", "?? "), exe, ".rdata")
        fro.log("wild " .. tostring(wild == marker))
        v, why = m.find_pattern("00 00 00 00", exe, ".rdata")
        fro.log("many " .. tostring(v) .. " " .. why)
        v, why = m.find_pattern(pattern .. "DE AD BE EF 01 02 03 04", exe, ".rdata")
        fro.log("none " .. tostring(v) .. " " .. why)
        v, why = m.find_pattern(pattern)
        fro.log("game " .. tostring(v) .. " " .. why .. " base " .. tostring(m.game_base()))
        v, why = m.find_pattern(pattern, "nope.dll")
        fro.log("module " .. tostring(v) .. " " .. why)
        v, why = m.find_pattern(pattern, exe, ".nope")
        fro.log("section " .. tostring(v) .. " " .. why)
        ok = pcall(m.find_pattern, "ZZ 00")
        fro.log("bad " .. tostring(ok) .. " " .. tostring(pcall(m.find_pattern, "?? ??")))
        local code_at = m.find_pattern(pattern, exe, ".rdata")
        v, why = m.write(code_at, "uint8", 1)
        fro.log("rdata write " .. tostring(v))
    )";
    Fixture fx;
    fx.Add("mem.lua", code);
    fx.Frame();
    if (fx.S("mem")->failed) std::printf("  mem.lua: %s\n", fx.S("mem")->error.c_str());
    CHECK(!fx.S("mem")->failed);
    CHECK(Logged("lua mem: i32 -5 u32 4294967291 hex -5"));
    CHECK(Logged("lua mem: f 1.5 d 2.25 b true i64 -2 u8 255 i8 -1 u64 -2 ptr -2"));
    CHECK(Logged("lua mem: bytes true"));
    CHECK(g_buf[48] == 1 && g_buf[51] == 4 && g_buf[42] == 0xFF && g_buf[43] == 0xFF);
    float f = 0;
    std::memcpy(&f, g_buf + 8, 4);
    CHECK(f == 1.5f);
    CHECK(LoggedWith({"lua mem: range false", "256 does not fit"}));
    CHECK(Logged("lua mem: type false"));
    CHECK(LoggedWith({"lua mem: ro nil cannot write uint8 at 0x", "(not read-write data) still 42"}));
    CHECK(ro[0] == 42);
    CHECK(LoggedWith({"lua mem: gone nil cannot read int32 at 0x"}));
    CHECK(Logged("lua mem: gone write nil"));
    CHECK(Logged("lua mem: found true"));
    CHECK(Logged("lua mem: wild true"));
    CHECK(Logged("lua mem: many nil the pattern matches more than once"));
    CHECK(Logged("lua mem: none nil the pattern was not found"));
    CHECK(Logged("lua mem: game nil the game image is not found base nil"));
    CHECK(Logged("lua mem: module nil no module named nope.dll is loaded"));
    CHECK(Logged("lua mem: section nil the module has no section .nope"));
    CHECK(Logged("lua mem: bad false false"));
    CHECK(Logged("lua mem: rdata write nil"));  // read-only data, never written
    VirtualFree(reserved, 0, MEM_RELEASE);
    VirtualFree(ro, 0, MEM_RELEASE);
}
#endif

void TestFolder() {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path root = fs::temp_directory_path() / ("fro_lua_test_" + std::to_string(GetCurrentProcessId()));
    fs::remove_all(root, ec);
    const fs::path shvi = root / "shvi";
    fs::create_directories(shvi, ec);
    const fs::path scripts = shvi / "scripts";
    {
        Fixture fx(shvi.string() + "\\", false);
        CHECK(!fs::exists(scripts));
        fx.Start();
        CHECK(fs::is_directory(scripts) && fs::is_empty(scripts));  // made, and left empty
        CHECK(fx.ScriptsRow("No scripts yet") != nullptr);
        CHECK(LoggedWith({"lua: scripts folder ", "0 file(s)"}));
        auto write = [&](const char* name, const std::string& text) {
            std::ofstream out(scripts / name, std::ios::binary);
            out << text;
        };
        write("b.lua", "fro.log('b')");
        write("a.lua", "\xEF\xBB\xBF" "fro.log('a') local ok, err = pcall(fro.native, 'GET_CLOCK_HOURS') fro.log(err)");
        write("notes.txt", "fro.log('txt')");
        write("big.lua", "-- " + std::string(fro::lua::kFileCap, 'x'));
        write("bad.lua", "this is not lua");
        fx.host->RequestReload();
        fx.Frame();
        const auto& s = fx.host->Scripts();
        CHECK(s.size() == 4);
        if (s.size() == 4) {
            CHECK(s[0]->file == "a.lua" && s[1]->file == "b.lua" && s[2]->file == "bad.lua" && s[3]->file == "big.lua");
            CHECK(!s[0]->failed && !s[1]->failed && s[2]->failed && s[3]->failed);
            CHECK(s[3]->error == "the file is larger than 1 MiB");
        }
        CHECK(Logged("lua a: a") && Logged("lua b: b") && !Logged("lua notes: txt"));
        CHECK(LoggedWith({"lua a: fro.native: no native table (the game build is not known)"}));
        fx.Frame();
        CHECK(fx.ScriptsRow("bad.lua") && fx.ScriptsRow("big.lua") && fx.ScriptsRow("Reload scripts")->detail == "2 running");
        std::size_t n = 0;
        for (auto it = fs::directory_iterator(scripts); it != fs::directory_iterator(); ++it) ++n;
        CHECK(n == 5);  // only what the test wrote
    }
    fs::remove_all(root, ec);
}

void TestTypes() {
    using fro::lua::ParseType;
    using fro::lua::Type;
    int cells = 0;
    CHECK(ParseType("cells4", false, &cells) == Type::Cells && cells == 4);
    CHECK(ParseType("hash", false) == Type::Unsupported && ParseType("hash", true) == Type::Uint);
    CHECK(ParseType("ped", true) == Type::Entity && ParseType("vec3", true) == Type::Vector3 && ParseType("string", true) == Type::Unsupported);
    fro::lua::NativeTable t;
    std::string err;
    CHECK(t.Load(kTable, &err) && t.Size() == 13);
    CHECK(t.NameOf(0x6C660BB25792A0F9ull) == "GET_ENTITY_COORDS" && t.NameOf(0xABCull) == "_0x0000000000000ABC");
    CHECK(t.Find("SAY_TEXT")->unsupported == "string" && t.Find("_0x7E150FA21ADC5E1F")->retCells == 4);
    CHECK(!t.Load("{\"natives\": 3}", &err));
    std::vector<std::uint8_t> b, m;
    CHECK(fro::lua::mem::ParsePattern("48 8b ?? ? 05", b, m) && b.size() == 5 && m[2] == 0 && m[3] == 0 && b[1] == 0x8B);
    CHECK(!fro::lua::mem::ParsePattern("?? ??", b, m) && !fro::lua::mem::ParsePattern("4", b, m) && !fro::lua::mem::ParsePattern("GG", b, m));
}

std::string ReadRepoFile(const char* relative) {
    std::ifstream in(std::filesystem::path(SHVI_SOURCE_DIR) / relative, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// The installed table in the repo parses, and every type it uses is one fro.native converts (but "string").
void TestRepoTable() {
    fro::lua::NativeTable t;
    std::string err;
    CHECK(t.Load(ReadRepoFile("nativedb/db/1794606036/native_table_full.json"), &err) && t.Size() > 6000);
    const fro::lua::NativeSig* coords = t.Find("GET_ENTITY_COORDS");
    CHECK(coords && coords->ret == fro::lua::Type::Vector3 && coords->params.size() == 2 && coords->unsupported.empty());
    CHECK(t.NameOf(0xC9441974E6FA0BD7ull) == "_0xC9441974E6FA0BD7");
}

// The example scripts (samples/trainer/scripts) load, build their pages and run their rows with the repo's table.
void TestExamples() {
    Fixture fx("", false);
    CHECK(fx.host->SetNativeTable(ReadRepoFile("nativedb/db/1794606036/native_table_full.json")));
    for (const char* name : {"hello.lua", "player_tools.lua"})
        fx.Add(name, ReadRepoFile((std::string("samples/trainer/scripts/") + name).c_str()));
    g_results[H("GET_ENTITY_MAX_HEALTH")] = {200};
    g_results[H("GET_ENTITY_HEALTH")] = {120};
    g_results[H("GET_CLOCK_HOURS")] = {21};
    g_results[H("GET_ENTITY_SPEED")] = {F(10.0f)};
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    fx.Start();
    CHECK(fx.S("hello") && !fx.S("hello")->failed && fx.S("player_tools") && !fx.S("player_tools")->failed);

    CHECK(fx.Enter("Hello"));
    CHECK(fx.Row("Greeted 0 time(s)") && fx.Row("Every (seconds)") && *fx.Row("Every (seconds)")->ival == 5);
    CHECK(fx.Use("Say hello") && fx.t.Status() == "Hello from Lua (1)");
    CHECK(fx.Use("Write to the log", Action::Right));
    fx.Frame(6000);
    CHECK(LoggedWith({"lua hello: still here: greeted 1 time(s), volume 0.5"}));

    CHECK(fx.Enter("Player tools"));
    CHECK(fx.Row("Speed 36 km/h") != nullptr && fx.Row("Hour") && *fx.Row("Hour")->ival == 21);
    CHECK(fx.Use("Heal"));
    auto health = Calls("SET_ENTITY_HEALTH");
    CHECK(health.size() == 1 && (health[0]->args == std::vector<std::uint64_t>{kPed.lo, kPed.hi, 200, 0, 0, 0, 0}));
    CHECK(fx.Use("Repair and wash the vehicle"));
    CHECK(Calls("SET_VEHICLE_FIXED").size() == 1 && (Calls("SET_VEHICLE_FIXED")[0]->args == std::vector<std::uint64_t>{kVeh.lo, kVeh.hi}));
    CHECK(fx.Use("Hour", Action::Right));
    auto clock = Calls("SET_CLOCK_TIME");
    CHECK(clock.size() == 1 && clock[0]->args.size() == 4 && clock[0]->args[0] == 22);
    CHECK(fx.Use("Keep healthy", Action::Right));
    fx.Frame(500);
    CHECK(Calls("SET_ENTITY_HEALTH").size() == 2);
    CHECK(!fx.S("hello")->failed && !fx.S("player_tools")->failed);
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    // shvi_lua_tests [name]: one test only. Each name is printed first, so a test that hangs is named.
    const std::string only = argc > 1 ? argv[1] : "";
#define RUN(t) do { if (only.empty() || only == #t) { std::printf("%s\n", #t); t(); } } while (0)
    RUN(TestTypes);
    RUN(TestRepoTable);
    RUN(TestPagesAndRows);
    RUN(TestTicks);
    RUN(TestNatives);
    RUN(TestPlayerHelpers);
    RUN(TestSandbox);
    RUN(TestMemoryCap);
    RUN(TestTimeBudget);
    RUN(TestStoppedScript);
    RUN(TestReload);
    RUN(TestWaitsForThePlayer);
    RUN(TestApiRules);
#if defined(_WIN32)
    RUN(TestMemory);
#endif
    RUN(TestFolder);
    RUN(TestExamples);
#undef RUN
    std::printf("lua tests: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
