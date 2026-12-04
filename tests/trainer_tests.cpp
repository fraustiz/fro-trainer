// Trainer logic against a fake host: which natives each feature calls, with which cells, and that
// nothing is called when the native table does not bind what a feature needs.
#include "../samples/trainer/trainer.hpp"
#include "../samples/trainer/fro_update.hpp"

#include <cstdio>
#include <filesystem>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

int g_fail = 0, g_checks = 0;
#define CHECK(x) do { ++g_checks; if (!(x)) { ++g_fail; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); } } while (0)

// ------------------------------------------------------------------ fake host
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
std::vector<shvi_entity_ref> g_vehicles, g_peds;
// Runs when a native is called, before its result is read: for what the game would do (and pointer arguments).
std::map<std::uint64_t, std::function<void(const std::vector<std::uint64_t>&)>> g_hooks;

std::uint64_t H(const char* n) { return shvi::sdk::EngineHash(n); }
void Init(std::uint64_t h) { g_hash = h; g_args.clear(); }
void Push(std::uint64_t v) { g_args.push_back(v); }
std::uint64_t* CallFn() {
    g_calls.push_back({g_hash, g_args});
    if (auto hook = g_hooks.find(g_hash); hook != g_hooks.end()) hook->second(g_args);
    std::memset(g_ret, 0, sizeof(g_ret));
    if (auto it = g_results.find(g_hash); it != g_results.end())
        for (std::size_t i = 0; i < it->second.size() && i < 4; ++i) g_ret[i] = it->second[i];
    return g_ret;
}
int Exists(std::uint64_t h) { return g_bound.count(h) ? 1 : 0; }
void LogFn(const char* m) { g_log.emplace_back(m); }
int WorldGetAll(std::uint32_t kind, shvi_entity_ref* out, int max) {
    const auto& v = kind == SHVI_ENTITY_VEHICLE ? g_vehicles : g_peds;
    if (!out) return static_cast<int>(v.size());
    for (int i = 0; i < max && i < static_cast<int>(v.size()); ++i) out[i] = v[static_cast<std::size_t>(i)];
    return static_cast<int>(v.size());
}

shvi_api MakeApi() {
    shvi_api a{};
    a.size = sizeof(a);
    a.abi_major = SHVI_ABI_MAJOR;
    a.abi_minor = SHVI_ABI_MINOR;
    a.log = LogFn;
    a.native_init = Init;
    a.native_push64 = Push;
    a.native_call = CallFn;
    a.world_get_all = WorldGetAll;
    a.native_exists = Exists;
    a.script_wait = [](std::uint32_t) {};
    return a;
}

const shvi_entity_ref kPed{0x1111, 0x2222}, kVeh{0x3333, 0x4444};
std::uint64_t F(float f) { return shvi_f2u(f); }
std::uint64_t PackXY(float x, float y) { return F(x) | (F(y) << 32); }

const Call* Last(const char* name) {
    for (auto it = g_calls.rbegin(); it != g_calls.rend(); ++it)
        if (it->hash == H(name)) return &*it;
    return nullptr;
}
int Count(const char* name) {
    int n = 0;
    for (auto& c : g_calls) n += c.hash == H(name) ? 1 : 0;
    return n;
}

bool Logged(const std::string& line) {
    for (const auto& l : g_log)
        if (l == line) return true;
    return false;
}

void Reset(bool bindAll) {
    g_calls.clear();
    g_hooks.clear();
    g_results.clear();
    g_bound.clear();
    g_log.clear();
    g_vehicles.clear();
    g_peds.clear();
    g_hooks.clear();
    g_results[H("PLAYER_PED_ID")] = {kPed.lo, kPed.hi};
    if (bindAll) {
        for (const auto& m : trainer::kNativeMeta) g_bound.insert(H(m.name));
        for (const auto& u : trainer::kUnnamedNatives) g_bound.insert(H(u.name));
    }
}

struct Fixture {
    shvi_api api = MakeApi();
    trainer::Trainer t;
    std::uint32_t now = 1000;
    explicit Fixture(bool bindAll = true, bool experimental = true) {
        Reset(bindAll);
        shvi::api() = &api;
        t.SetClock([this] { return now; });
        t.settings.allowExperimental = experimental;
        t.Refresh();
        t.Tick();
    }
    void Frame(std::uint32_t ms = 16) { now += ms; t.Tick(); }
};

// ------------------------------------------------------------------ tests
void TestMetaTable() {
    // sorted by name, so the binary search is valid
    for (std::size_t i = 1; i < sizeof(trainer::kNativeMeta) / sizeof(trainer::kNativeMeta[0]); ++i)
        CHECK(std::strcmp(trainer::kNativeMeta[i - 1].name, trainer::kNativeMeta[i].name) < 0);
    CHECK(trainer::ConfidenceOf("SET_ENTITY_HEALTH") == trainer::Conf::Verified);
    CHECK(trainer::ConfidenceOf("SET_VEHICLE_FIXED") == trainer::Conf::Corroborated);
    CHECK(trainer::ConfidenceOf("_REFILL_AMMO_IN_CURRENT_PED_WEAPON") == trainer::Conf::Guide);
    CHECK(trainer::ConfidenceOf("NO_SUCH_NATIVE") == trainer::Conf::Unknown);
}

void TestEveryNeedIsANamedNative() {
    Fixture fx;
    std::set<std::string> ids;
    for (auto& f : fx.t.Features()) {
        CHECK(ids.insert(f.id).second);  // ids are unique
        for (const char* n : f.needs) {
            bool known = trainer::ConfidenceOf(n) != trainer::Conf::Unknown;
            for (const auto& u : trainer::kUnnamedNatives) known = known || std::strcmp(u.name, n) == 0;  // listed, by hash
            if (!known) std::printf("  feature %s needs unknown native %s\n", f.id.c_str(), n);
            CHECK(known);
        }
        CHECK(f.available || f.blocked);
    }
    CHECK(fx.t.Features().size() >= 90);
}

void TestNothingBoundMeansNothingCalled() {
    Fixture fx(false);
    for (auto& f : fx.t.Features()) CHECK(!f.available);
    std::size_t before = g_calls.size();
    for (auto& f : fx.t.Features()) {
        if (f.kind == trainer::Kind::Toggle) f.on = true;
        fx.t.Activate(f);
        CHECK(f.kind != trainer::Kind::Toggle || !f.on);  // a refused toggle falls back to off
    }
    fx.Frame();
    CHECK(g_calls.size() == before);  // not even PLAYER_PED_ID
    CHECK(fx.t.Label(*fx.t.Find("player.god")).rfind("[n/a] ", 0) == 0);
}

void TestMissingNativeDisablesOnlyItsFeatures() {
    Fixture fx;
    g_bound.erase(H("SET_VEHICLE_FIXED"));
    fx.t.Refresh();
    CHECK(!fx.t.Find("veh.repair")->available);
    CHECK(fx.t.Find("veh.repair")->missing == "SET_VEHICLE_FIXED");
    CHECK(!fx.t.Find("veh.autorepair")->available);
    CHECK(fx.t.Find("veh.clean")->available && fx.t.Find("player.god")->available);
}

void TestExperimentalGate() {
    Fixture fx(true, false);
    trainer::Feature* refill = fx.t.Find("weapon.refill");  // a guide-only name
    CHECK(refill->available && refill->experimental && !fx.t.Usable(*refill));
    CHECK(fx.t.Label(*refill).rfind("[locked] ", 0) == 0);
    CHECK(!fx.t.Activate(*refill) && Count("_REFILL_AMMO_IN_CURRENT_PED_WEAPON") == 0);
    trainer::Feature* god = fx.t.Find("player.god");  // behaviour-checked
    CHECK(!god->experimental && fx.t.Usable(*god));
    trainer::Feature* proofs = fx.t.Find("player.proofs");  // corroborated name, guessed argument
    CHECK(proofs->experimental);
    fx.t.settings.allowExperimental = true;
    CHECK(fx.t.Activate(*refill) && Count("_REFILL_AMMO_IN_CURRENT_PED_WEAPON") == 1);
    CHECK(fx.t.Label(*refill).rfind("[exp] ", 0) == 0);
    // FRO Trainer: on by default, and no switch for it in Settings
    trainer::Trainer fresh;
    CHECK(fresh.settings.allowExperimental);
    shvi::ui::Menu menu("FRO TRAINER");
    fx.t.BuildMenu(menu);
    const shvi::ui::Page* settings = nullptr;
    for (const auto& it : menu.Root().Items())
        if (it.label == "Settings") settings = it.page;
    CHECK(settings != nullptr);
    bool hasSwitch = false;
    for (const auto& it : settings->Items()) hasSwitch = hasSwitch || it.label.find("xperimental") != std::string::npos;
    CHECK(!hasSwitch);
}

void TestGodModeCellsAndReapply() {
    Fixture fx;
    CHECK(fx.t.Set("player.god", true));
    const Call* c = Last("SET_ENTITY_INVINCIBLE");
    CHECK(c && c->args == (std::vector<std::uint64_t>{kPed.lo, kPed.hi, 1}));
    int n = Count("SET_ENTITY_INVINCIBLE");
    fx.Frame(100);
    CHECK(Count("SET_ENTITY_INVINCIBLE") == n);  // inside the re-apply interval
    fx.Frame(800);
    CHECK(Count("SET_ENTITY_INVINCIBLE") == n + 1);
    CHECK(fx.t.Set("player.god", false));
    CHECK(Last("SET_ENTITY_INVINCIBLE")->args[2] == 0);
    n = Count("SET_ENTITY_INVINCIBLE");
    fx.Frame(2000);
    CHECK(Count("SET_ENTITY_INVINCIBLE") == n);  // off: not held
}

void TestHeal() {
    Fixture fx;
    g_results[H("GET_ENTITY_MAX_HEALTH")] = {350};
    CHECK(fx.t.Activate("player.heal"));
    const Call* c = Last("SET_ENTITY_HEALTH");
    // entity (2 cells), health, instigator (2 cells), two flags
    CHECK(c && c->args == (std::vector<std::uint64_t>{kPed.lo, kPed.hi, 350, 0, 0, 0, 0}));
}

void TestNeverWanted() {
    Fixture fx;
    g_results[H("GET_PLAYER_WANTED_LEVEL")] = {3};
    fx.t.Set("player.neverwanted", true);
    CHECK(Last("SET_MAX_WANTED_LEVEL")->args[0] == 0);
    CHECK(Count("CLEAR_PLAYER_WANTED_LEVEL") == 1);
    g_results[H("GET_PLAYER_WANTED_LEVEL")] = {0};
    fx.Frame(1000);
    CHECK(Count("CLEAR_PLAYER_WANTED_LEVEL") == 1);  // nothing to clear
    fx.t.Set("player.neverwanted", false);
    CHECK(Last("SET_MAX_WANTED_LEVEL")->args[0] == 5);
}

void TestVehicleFeaturesNeedAVehicle() {
    Fixture fx;
    fx.t.Activate("veh.repair");
    CHECK(Count("SET_VEHICLE_FIXED") == 0);  // on foot
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    fx.Frame();
    CHECK(fx.t.Context().inVehicle);
    fx.t.Activate("veh.repair");
    CHECK(Last("SET_VEHICLE_FIXED")->args == (std::vector<std::uint64_t>{kVeh.lo, kVeh.hi}));
    CHECK(Last("SET_VEHICLE_ENGINE_HEALTH")->args == (std::vector<std::uint64_t>{kVeh.lo, kVeh.hi, F(1.0f)}));
    fx.t.Find("veh.boostspeed")->f = 60.0f;
    fx.t.Activate("veh.boost");
    CHECK(Last("SET_VEHICLE_FORWARD_SPEED")->args == (std::vector<std::uint64_t>{kVeh.lo, kVeh.hi, F(60.0f), 0}));
    fx.t.Activate("veh.opendoors");
    CHECK(Count("SET_VEHICLE_DOOR_OPEN") == 6);
}

void TestTeleportMovesTheVehicleWhenDriving() {
    Fixture fx;
    g_results[H("GET_ENTITY_COORDS")] = {PackXY(10.0f, 20.0f), F(30.0f)};
    g_results[H("GET_ENTITY_FORWARD_VECTOR")] = {PackXY(0.0f, 1.0f), F(0.0f)};
    fx.t.Find("tp.step")->f = 5.0f;
    fx.t.Activate("tp.forward");
    const Call* c = Last("SET_ENTITY_COORDS");
    // entity, Vector3 (x,y packed + z), four flags, float
    CHECK(c && c->args.size() == 9);
    CHECK(c->args[0] == kPed.lo && c->args[1] == kPed.hi);
    CHECK(c->args[2] == PackXY(10.0f, 25.0f) && c->args[3] == F(30.0f));
    CHECK(c->args[8] == F(-1.0f));
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    fx.Frame();
    fx.t.Activate("tp.up");
    c = Last("SET_ENTITY_COORDS");
    CHECK(c->args[0] == kVeh.lo && c->args[3] == F(35.0f));
    // slots
    fx.t.Find("tp.slot")->i = 3;
    fx.t.Activate("tp.load");
    CHECK(!g_log.empty() && g_log.back() == "trainer: slot is empty");
    fx.t.Activate("tp.save");
    g_results[H("GET_ENTITY_COORDS")] = {PackXY(0.0f, 0.0f), F(0.0f)};
    fx.t.Activate("tp.load");
    c = Last("SET_ENTITY_COORDS");
    CHECK(c->args[2] == PackXY(10.0f, 20.0f) && c->args[3] == F(30.0f));
}

void TestWaypoint() {
    Fixture fx;
    g_results[H("IS_WAYPOINT_ACTIVE")] = {0};
    fx.t.Activate("tp.waypoint");
    CHECK(Count("SET_ENTITY_COORDS") == 0);
    g_results[H("IS_WAYPOINT_ACTIVE")] = {1};
    g_results[H("_GET_WAYPOINT_COORDS")] = {PackXY(100.0f, -200.0f), F(0.0f)};
    g_results[H("GET_ENTITY_COORDS")] = {PackXY(1.0f, 2.0f), F(44.0f)};
    // the game's own teleport first: player, position (keeps the height when the blip has none), heading, flags
    g_results[H("GET_PLAYER_INDEX")] = {7};
    fx.t.Activate("tp.waypoint");
    const Call* e = Last("START_PLAYER_TELEPORT");
    CHECK(e && e->args.size() == 10 && e->args[0] == 7 && e->args[1] == PackXY(100.0f, -200.0f) && e->args[2] == F(44.0f));
    CHECK(Count("SET_ENTITY_COORDS") == 0);
    // watched: over when the game says so, then logged
    g_results[H("IS_PLAYER_TELEPORT_ACTIVE")] = {1};
    fx.Frame(300);
    CHECK(g_log.back().rfind("trainer: engine teleport to", 0) == 0);
    g_results[H("IS_PLAYER_TELEPORT_ACTIVE")] = {0};
    g_results[H("GET_ENTITY_COORDS")] = {PackXY(100.0f, -200.0f), F(44.0f)};
    fx.Frame(300);
    CHECK(g_log.back().rfind("trainer: engine teleport over after", 0) == 0 && g_log.back().find(", 0 m from") != std::string::npos);
    // still running after 20 s: cancelled
    g_results[H("GET_ENTITY_COORDS")] = {PackXY(1.0f, 2.0f), F(44.0f)};
    g_results[H("IS_PLAYER_TELEPORT_ACTIVE")] = {1};
    fx.t.Activate("tp.waypoint");
    for (int i = 0; i < 90; ++i) fx.Frame(250);
    CHECK(Count("STOP_PLAYER_TELEPORT") == 1 && g_log.back() == "trainer: engine teleport still running after 20 s: cancelled");
    // a waypoint flag with no waypoint object reads (0, 0, 0): nobody moves
    const int engine = Count("START_PLAYER_TELEPORT");
    g_results[H("_GET_WAYPOINT_COORDS")] = {PackXY(0.0f, 0.0f), F(0.0f)};
    fx.t.Activate("tp.waypoint");
    CHECK(Count("START_PLAYER_TELEPORT") == engine && g_log.back() == "trainer: the waypoint has no position yet");
    // without the engine teleport bound: the direct move
    g_bound.erase(H("START_PLAYER_TELEPORT"));
    g_results[H("_GET_WAYPOINT_COORDS")] = {PackXY(100.0f, -200.0f), F(0.0f)};
    fx.t.Activate("tp.waypoint");
    const Call* c = Last("SET_ENTITY_COORDS");
    CHECK(c && c->args[2] == PackXY(100.0f, -200.0f) && c->args[3] == F(44.0f));  // keeps the height when the blip has none
    CHECK(!g_log.empty() && g_log.back() == "trainer: teleport to (100.0, -200.0, 44.0)");
    // a waypoint read as nonsense (NaN, or far off the map) moves nobody
    const int moves = Count("SET_ENTITY_COORDS");
    g_results[H("_GET_WAYPOINT_COORDS")] = {PackXY(std::nanf(""), 5.0f), F(0.0f)};
    fx.t.Activate("tp.waypoint");
    g_results[H("_GET_WAYPOINT_COORDS")] = {PackXY(3.0e9f, 5.0f), F(0.0f)};
    fx.t.Activate("tp.waypoint");
    CHECK(Count("SET_ENTITY_COORDS") == moves);
    CHECK(g_log.back().rfind("trainer: teleport refused", 0) == 0);
    // the same check for typed coordinates
    fx.t.Find("tp.z")->f = std::numeric_limits<float>::infinity();
    fx.t.Activate("tp.go");
    CHECK(Count("SET_ENTITY_COORDS") == moves);
}

void TestTimeAndWeather() {
    Fixture fx;
    g_results[H("GET_CLOCK_MINUTES")] = {42};
    fx.t.Find("time.hour")->i = 7;
    fx.t.Activate("time.hour");
    CHECK(Last("SET_CLOCK_TIME")->args == (std::vector<std::uint64_t>{7, 42, 0, 0}));
    fx.t.Find("time.preset")->i = 4;
    fx.t.Activate("time.preset");
    CHECK(Last("SET_CLOCK_TIME")->args == (std::vector<std::uint64_t>{19, 30, 0, 0}));
    fx.t.Find("weather.type")->i = 0;
    fx.t.Activate("weather.type");
    const Call* c = Last("SET_WEATHER_TYPE");
    CHECK(c && c->args.size() == 7 && c->args[0] == trainer::kWeatherTypes[0].hash);
    // per-frame hold
    fx.t.Find("time.scale")->f = 0.25f;
    fx.t.Set("time.holdscale", true);
    int n = Count("SET_TIME_SCALE");
    fx.Frame(); fx.Frame();
    CHECK(Count("SET_TIME_SCALE") == n + 2);
    CHECK(Last("SET_TIME_SCALE")->args[0] == F(0.25f));
}

void TestWorldUsesNearbyEntitiesOnly() {
    Fixture fx;
    const shvi_entity_ref near1{1, 1}, far1{2, 2};
    g_vehicles = {near1, far1, kVeh};
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    fx.Frame();
    // GET_ENTITY_COORDS is the same for everyone in the fake, so distance is 0: the radius keeps all,
    // and the player's own vehicle must still be skipped.
    fx.t.Activate("world.explodevehicles");
    CHECK(Count("EXPLODE_VEHICLE") == 2);
    for (auto& c : g_calls)
        if (c.hash == H("EXPLODE_VEHICLE")) CHECK(!(c.args[0] == kVeh.lo && c.args[1] == kVeh.hi));
    fx.t.Activate("world.repairvehicles");  // repairing includes the player's own
    CHECK(Count("SET_VEHICLE_FIXED") == 3);
}

// SET_PED_MONEY and SET_ENTITY_HEALTH fault on a ped without the component they use, and the game froze: the core says
// which peds have it, the others are left alone.
void TestNearbyPedsOnlyThoseThatTakeIt() {
    const shvi_entity_ref takes{5, 5}, faults{6, 6};
    {
    Fixture fx;
    g_peds = {takes, faults, kPed};
    for (const char* check : {"VI_PED_HAS_MONEY_COMPONENT", "VI_PED_HAS_HEALTH_COMPONENT"})
        g_hooks[H(check)] = [check](const std::vector<std::uint64_t>& a) { g_results[H(check)] = {a[0] == 5 ? 1u : 0u}; };
    fx.Frame();
    CHECK(fx.t.Activate("world.givepedcash"));
    CHECK(Count("SET_PED_MONEY") == 1 && Last("SET_PED_MONEY")->args == (std::vector<std::uint64_t>{5, 5, 65000}));
    CHECK(Logged("trainer: cash set on 1 pedestrians, 1 left alone (the game would fault on them)"));
    CHECK(fx.t.Activate("world.killpeds"));
    CHECK(Count("SET_ENTITY_HEALTH") == 1 && Last("SET_ENTITY_HEALTH")->args == (std::vector<std::uint64_t>{5, 5, 0, 0, 0, 0, 0}));
    CHECK(Logged("trainer: kill nearby pedestrians: 1 killed, 1 left alone (the game would fault on them)"));
    // the player is never asked about
    for (const auto& c : g_calls)
        if (c.hash == H("VI_PED_HAS_MONEY_COMPONENT") || c.hash == H("VI_PED_HAS_HEALTH_COMPONENT")) CHECK(c.args[0] != kPed.lo);
    g_results[H("GET_PED_MONEY")] = {40};
    g_peds = {takes, kPed};
    fx.t.Activate("misc.logcash");  // the nearest ped (the first one, at the same distance) carries cash data
    CHECK(Count("GET_PED_MONEY") == 2 && Logged("trainer: cash carried: me 40, nearest ped 40"));
    g_peds = {faults, kPed};
    fx.t.Activate("misc.logcash");  // one without: not read
    CHECK(Count("GET_PED_MONEY") == 3 && Logged("trainer: cash carried: me 40, nearest ped carries no cash data"));
    }
    // a core without the checks: both are unavailable, nothing is called
    Fixture old;
    g_bound.erase(H("VI_PED_HAS_MONEY_COMPONENT"));
    g_bound.erase(H("VI_PED_HAS_HEALTH_COMPONENT"));
    g_peds = {takes};
    old.t.Refresh();
    old.Frame();
    CHECK(!old.t.Activate("world.givepedcash") && !old.t.Activate("world.killpeds"));
    CHECK(Count("SET_PED_MONEY") == 0 && Count("SET_ENTITY_HEALTH") == 0);
}

// The inventory as read in the game on 2026-12-01 and 2026-12-02: Jason's inventory shares its item map with
// Lucia's; the cash on screen is filed (two containers down) under the container whose slot is the character's
// tag. The bank account is a container right under the root whose parts each hold one currency_cash item.
void TestCashFindsJasonsCarriedItem() {
#if defined(_MSC_VER)
    using trainer::HashName32;
    struct alignas(16) Mem { std::uint8_t b[0x7800]; };
    auto at = [](Mem& m) { return reinterpret_cast<std::uintptr_t>(m.b); };
    auto put32 = [](Mem& m, std::size_t o, std::uint32_t v) { std::memcpy(m.b + o, &v, 4); };
    auto put64 = [](Mem& m, std::size_t o, std::uint64_t v) { std::memcpy(m.b + o, &v, 8); };
    std::vector<Mem> mem(31);
    Mem &mgr = mem[0], &invGroups = mem[1], &jason = mem[2], &other = mem[3], &items = mem[4], &itemGroups = mem[5],
        &cashDef = mem[6], &fishDef = mem[7], &root = mem[8], &jasonBox = mem[9], &wallet = mem[10],
        &otherBox = mem[11], &carried = mem[12], &elsewhere = mem[13], &fish = mem[14], &gone = mem[15],
        &luciaBox = mem[16], &luciaWallet = mem[17], &luciaCash = mem[18], &bankDef = mem[19], &partADef = mem[20],
        &partBDef = mem[21], &decoyDef = mem[22], &bank = mem[23], &partA = mem[24], &partB = mem[25],
        &cashA = mem[26], &cashB = mem[27], &decoy = mem[28], &decoyPart = mem[29], &decoyCash = mem[30];
    for (auto& m : mem) std::memset(m.b, 0, sizeof(m.b));
    put32(mgr, 0x77C8, 1);
    put64(mgr, 0x77D0, at(invGroups));
    std::memset(invGroups.b, 0x80, 16);
    invGroups.b[0] = 0x11, invGroups.b[5] = 0x22;
    put32(invGroups, 16 + 0 * 16, 0xC0000002u), put64(invGroups, 16 + 0 * 16 + 8, at(other));
    put32(invGroups, 16 + 5 * 16, 0xC0000003u), put64(invGroups, 16 + 5 * 16 + 8, at(jason));
    put32(jason, 0x0C, 0xD07C7F8Du), put64(jason, 0x10, at(items));
    put32(other, 0x0C, 0xDEA71BFAu), put64(other, 0x10, at(items));
    put32(items, 0x60, 1), put64(items, 0x68, at(itemGroups));
    std::memset(itemGroups.b, 0x80, 16);
    auto item = [&](int slot, std::uint8_t ctrl, Mem& obj) {
        itemGroups.b[slot] = ctrl;
        put64(itemGroups, 16 + slot * 24 + 16, at(obj));
    };
    item(1, 0x01, elsewhere), item(4, 0x02, fish), item(7, 0x03, carried), item(9, 0xFE, gone);
    put32(cashDef, 0x08, HashName32("currency_cash")), put32(cashDef, 0x10, HashName32("currency"));
    put32(fishDef, 0x08, HashName32("fish")), put32(fishDef, 0x10, HashName32("currency"));
    put64(jasonBox, 0x30, at(root)), put32(jasonBox, 0x40, 0xD07C7F8Du);
    put64(wallet, 0x30, at(jasonBox)), put32(wallet, 0x40, 0xC83AE766u);
    put64(otherBox, 0x30, at(root)), put32(otherBox, 0x40, 0x7802A00Fu);
    put32(carried, 0x18, 49), put64(carried, 0x30, at(wallet)), put64(carried, 0x38, at(cashDef));
    put32(elsewhere, 0x18, 15000), put64(elsewhere, 0x30, at(otherBox)), put64(elsewhere, 0x38, at(cashDef));
    put32(fish, 0x18, 3), put64(fish, 0x30, at(wallet)), put64(fish, 0x38, at(fishDef));
    put32(gone, 0x18, 7), put64(gone, 0x30, at(wallet)), put64(gone, 0x38, at(cashDef));  // deleted slot
    // Lucia's cash, filed like Jason's under her tag.
    put64(luciaBox, 0x30, at(root)), put32(luciaBox, 0x40, 0xDEA71BFAu);
    put64(luciaWallet, 0x30, at(luciaBox)), put32(luciaWallet, 0x40, 0xC83AE766u);
    put32(luciaCash, 0x18, 250), put64(luciaCash, 0x30, at(luciaWallet)), put64(luciaCash, 0x38, at(cashDef));
    // The bank (two parts, 5 983 + 42 626) and another account built the same way with another definition.
    put32(bankDef, 0x08, 0x33D93B8Cu), put32(partADef, 0x08, 0x26457C8Eu), put32(partBDef, 0x08, 0x33894998u);
    put32(decoyDef, 0x08, 0x3CC125DEu);
    put64(bank, 0x30, at(root)), put64(bank, 0x38, at(bankDef)), put32(bank, 0x40, 0xC83AE766u);
    put64(partA, 0x30, at(bank)), put64(partA, 0x38, at(partADef)), put32(partA, 0x40, 0x58DD14DAu);
    put64(partB, 0x30, at(bank)), put64(partB, 0x38, at(partBDef)), put32(partB, 0x40, 0x58DD14DAu);
    put32(cashA, 0x18, 5983), put64(cashA, 0x30, at(partA)), put64(cashA, 0x38, at(cashDef));
    put32(cashB, 0x18, 42626), put64(cashB, 0x30, at(partB)), put64(cashB, 0x38, at(cashDef));
    put64(decoy, 0x30, at(root)), put64(decoy, 0x38, at(decoyDef)), put32(decoy, 0x40, 0xC83AE766u);
    put64(decoyPart, 0x30, at(decoy)), put64(decoyPart, 0x38, at(partBDef)), put32(decoyPart, 0x40, 0x58DD14DAu);
    put32(decoyCash, 0x18, 95000), put64(decoyCash, 0x30, at(decoyPart)), put64(decoyCash, 0x38, at(cashDef));
    item(2, 0x04, luciaCash), item(3, 0x05, cashA), item(5, 0x06, cashB), item(6, 0x07, decoyCash);

    CHECK(trainer::cash::Carried(at(mgr)) == at(carried) + 0x18);
    CHECK(trainer::cash::Carried(at(mgr), 0xC0000002u) == at(luciaCash) + 0x18);
    CHECK(trainer::cash::Carried(at(mgr), 0xC0000009u) == 0);  // no such inventory
    CHECK(trainer::cash::Carried(0) == 0);
    trainer::cash::Bank found = trainer::cash::FindBank(at(mgr));
    CHECK(found.total == 48609 && found.parts == 2 && found.main == at(cashB) + 0x18);
    CHECK(trainer::cash::FindBank(0).parts == 0);

    auto amount = [](Mem& m) { std::uint32_t v; std::memcpy(&v, m.b + 0x18, 4); return v; };
    auto others = [&] { return amount(elsewhere) == 15000 && amount(fish) == 3 && amount(gone) == 7 && amount(decoyCash) == 95000; };
    Fixture fx;
    fx.t.SetCashManager([&] { return at(mgr); });
    fx.t.Activate("player.cashfill");
    CHECK(amount(carried) == 20000 && amount(luciaCash) == 250 && amount(cashB) == 42626 && others());
    CHECK(!g_log.empty() && g_log.back() == "trainer: Jason's cash 49 -> 20000");
    fx.t.Activate("player.cashfill");
    CHECK(g_log.back() == "trainer: Jason's cash already 20000, the cap is 20000");
    fx.t.Activate("player.cashfill.lucia");
    CHECK(amount(luciaCash) == 20000 && amount(cashA) == 5983 && amount(cashB) == 42626 && others());
    CHECK(g_log.back() == "trainer: Lucia's cash 250 -> 20000");

    // The bank: the main part is filled so that the total reaches the BuckMe limit picked, never more; the
    // lowest limit is the default.
    CHECK(fx.t.Find("player.banklevel")->i == 0);
    fx.t.Activate("player.bankfill");
    CHECK(amount(cashB) == 42626 && amount(cashA) == 5983 && others());
    CHECK(g_log.back() == "trainer: bank already 48609, the limit picked is 15000");
    fx.t.Find("player.banklevel")->i = 1;
    fx.t.Activate("player.bankfill");
    CHECK(amount(cashB) == 94017 && amount(cashA) == 5983 && others());
    CHECK(g_log.back() == "trainer: bank 48609 -> 100000");
    fx.t.Activate("player.bankfill");
    CHECK(amount(cashB) == 94017 && g_log.back() == "trainer: bank already 100000, the limit picked is 100000");
    fx.t.Find("player.banklevel")->i = 3;
    fx.t.Activate("player.bankfill");
    CHECK(amount(cashB) == 1994017 && amount(cashA) == 5983 && g_log.back() == "trainer: bank 100000 -> 2000000");
    put32(cashB, 0x18, 1999994017);  // over every limit (what the trainer wrote before): left as it is
    fx.t.Activate("player.bankfill");
    CHECK(amount(cashB) == 1999994017 && g_log.back() == "trainer: bank already 2000000000, the limit picked is 2000000");
    put32(cashB, 0x18, 42626);
    put32(decoyDef, 0x08, 0x33D93B8Cu);  // two main parts: which one is the bank is no longer known
    fx.t.Activate("player.bankfill");
    CHECK(amount(cashB) == 42626 && amount(decoyCash) == 95000 && g_log.back() == "trainer: bank: account not found in the inventory");

    itemGroups.b[7] = 0x80;  // the carried item gone: nothing written anywhere
    fx.t.Activate("player.cashfill");
    CHECK(g_log.back() == "trainer: cash: no cash item for Jason (the game removes it at 0 $: withdraw a little at an ATM, then try again)");
    CHECK(amount(elsewhere) == 15000 && amount(luciaCash) == 20000);
    fx.t.SetCashManager([] { return std::uintptr_t{0}; });
    fx.t.Activate("player.cashfill.lucia");
    CHECK(g_log.back() == "trainer: cash: the game's inventory is not there yet");
    fx.t.Activate("player.bankfill");
    CHECK(g_log.back() == "trainer: cash: the game's inventory is not there yet");
#endif
}

void TestMenuBuilds() {
    Fixture fx;
    shvi::ui::Menu menu("VI TRAINER");
    fx.t.BuildMenu(menu);
    menu.SetOpen(true);
    shvi::ui::Style st;
    auto list = menu.Layout(st);
    CHECK(!list.empty());
    bool sawPlayer = false, sawCount = false;
    for (auto& d : list) {
        sawPlayer = sawPlayer || d.text == "Player";
        sawCount = sawCount || (d.text.find('/') != std::string::npos && d.text.find(' ') == std::string::npos);  // the "usable/total" tag
    }
    CHECK(sawPlayer && sawCount);
    // the vehicle page comes first; without a catalog it says it is waiting for one
    CHECK(menu.Root().Items()[0].label == "Vehicles");
    CHECK(menu.Root().Items()[0].page->Items().size() == 1 && menu.Root().Items()[0].page->Items()[0].dim);
    // open the Player page (its first row is a section heading) and toggle its first item through the menu
    menu.Handle(shvi::ui::Action::Down);
    menu.Handle(shvi::ui::Action::Select);
    CHECK(menu.Current().Items()[0].kind == shvi::ui::Item::Section && menu.Cursor() == 1);
    menu.Handle(shvi::ui::Action::Select);
    CHECK(fx.t.Find("player.god")->on && Count("SET_ENTITY_INVINCIBLE") == 1);
}

void TestFirstPerson() {
    // A fake camera director: what the feature asks of the game's own camera functions.
    struct Director {
        std::string problem;
        int state = 3;  // off
        int next = 7;   // the handle the next camera gets
        std::vector<std::string> log;
    };
    auto d = std::make_shared<Director>();
    trainer::fpcam::Engine e;
    e.problem = [d] { return d->problem; };
    e.create = [d](std::uint32_t meta) {
        d->log.push_back("create " + std::to_string(meta));
        return d->next;
    };
    e.destroy = [d](int h) { d->log.push_back("destroy " + std::to_string(h)); };
    e.render = [d](bool on) {
        d->log.push_back(on ? "render on" : "render off");
        d->state = on ? 1 : 3;
    };
    e.state = [d] { return d->state; };
    Fixture fx;
    fx.t.SetCamEngine(e);
    // blocked since it ended the game: the switch does nothing and says why
    fx.t.Set("misc.firstperson", true);
    CHECK(!fx.t.Find("misc.firstperson")->on && d->log.empty() && fx.t.FirstPersonCamera() == -1);
    CHECK(g_log.back().rfind("blocked: First-person view (", 0) == 0);
    fx.t.settings.runBlocked = true;  // the logic itself, for when it has a safe thread to run on
    fx.t.Refresh();
    CHECK(fx.t.Find("misc.firstperson")->available);
    g_results[H("DOES_CAM_EXIST")] = {1};
    g_results[H("IS_CAM_RENDERING")] = {1};
    g_results[H("GET_GAMEPLAY_CAM_ROT")] = {PackXY(-10.0f, 0.0f), F(90.0f)};
    const std::uint64_t cam = 7;

    // on: one camera from DEFAULT_SCRIPTED_CAMERA, set up, attached at the eyes, made active, shown
    fx.t.Set("misc.firstperson", true);
    CHECK(fx.t.Find("misc.firstperson")->on && fx.t.FirstPersonCamera() == 7);
    CHECK(d->log == std::vector<std::string>({"create " + std::to_string(0x019286A9u), "render on"}));
    const Call* c = Last("ATTACH_CAM_TO_ENTITY");
    CHECK(c && c->args.size() == 6 && c->args[0] == cam && c->args[1] == kPed.lo && c->args[2] == kPed.hi);
    CHECK(c && c->args[3] == PackXY(0.0f, 0.15f) && c->args[4] == F(0.65f) && c->args[5] == 1);
    c = Last("SET_CAM_NEAR_CLIP");
    CHECK(c && c->args[0] == cam && c->args[1] == F(0.3f));
    c = Last("SET_CAM_FOV");
    CHECK(c && c->args[0] == cam && c->args[1] == F(80.0f));
    c = Last("SET_CAM_ACTIVE");
    CHECK(c && c->args[0] == cam && c->args[1] == 1);
    CHECK(Count("SET_CAM_ROT") == 1);

    // every frame it turns with the gameplay camera; it is attached once
    fx.Frame();
    fx.Frame();
    c = Last("SET_CAM_ROT");
    CHECK(Count("SET_CAM_ROT") == 3 && c->args[0] == cam && c->args[1] == PackXY(-10.0f, 0.0f) && c->args[2] == F(90.0f) && c->args[3] == 2);
    CHECK(Count("ATTACH_CAM_TO_ENTITY") == 1 && Count("SET_CAM_FOV") == 1);
    // a new height or field of view is applied at the next frame; so is getting into a vehicle
    fx.t.Find("misc.fpfov")->f = 90.0f;
    fx.t.Find("misc.fpheight")->f = 0.7f;
    fx.Frame();
    CHECK(Count("SET_CAM_FOV") == 2 && Last("SET_CAM_FOV")->args[1] == F(90.0f));
    CHECK(Count("ATTACH_CAM_TO_ENTITY") == 2 && Last("ATTACH_CAM_TO_ENTITY")->args[4] == F(0.7f));
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    g_results[H("DOES_ENTITY_EXIST")] = {1};
    fx.Frame();
    c = Last("ATTACH_CAM_TO_ENTITY");
    CHECK(Count("ATTACH_CAM_TO_ENTITY") == 3 && c->args[1] == kPed.lo && c->args[3] == PackXY(0.0f, 0.20f));
    g_results.erase(H("GET_VEHICLE_PED_IS_USING"));
    fx.Frame();
    CHECK(Count("ATTACH_CAM_TO_ENTITY") == 4);  // back on foot
    // a switch to the other character: the camera moves to them
    const shvi_entity_ref other{0x5555, 0x6666};
    g_results[H("PLAYER_PED_ID")] = {other.lo, other.hi};
    fx.Frame();
    c = Last("ATTACH_CAM_TO_ENTITY");
    CHECK(Count("ATTACH_CAM_TO_ENTITY") == 5 && c->args[1] == other.lo && c->args[2] == other.hi);
    fx.Frame();
    CHECK(Count("ATTACH_CAM_TO_ENTITY") == 5);
    g_results[H("PLAYER_PED_ID")] = {kPed.lo, kPed.hi};

    // off: the screen is given back and the camera removed
    fx.t.Set("misc.firstperson", false);
    CHECK(fx.t.FirstPersonCamera() == -1 && d->state == 3);
    CHECK(d->log.size() == 4 && d->log[2] == "render off" && d->log[3] == "destroy 7");
    CHECK(g_log.back() == "trainer: first person off: switched off");
    const int rots = Count("SET_CAM_ROT");
    fx.Frame();
    CHECK(Count("SET_CAM_ROT") == rots);  // nothing more while off

    // not started while a mission's or cutscene's camera is on screen, or when the engine says no
    d->log.clear();
    d->state = 1;
    fx.t.Set("misc.firstperson", true);
    CHECK(!fx.t.Find("misc.firstperson")->on && d->log.empty());
    CHECK(g_log.back() == "trainer: first person not started: a script camera is already on screen (a mission or a cutscene)");
    d->state = 3;
    d->problem = "the game's script camera director is not there yet";
    fx.t.Set("misc.firstperson", true);
    CHECK(!fx.t.Find("misc.firstperson")->on && d->log.empty());
    CHECK(g_log.back() == "trainer: first person not started: the game's script camera director is not there yet");
    d->problem.clear();
    d->next = -1;  // the game refused
    fx.t.Set("misc.firstperson", true);
    CHECK(!fx.t.Find("misc.firstperson")->on && fx.t.FirstPersonCamera() == -1);
    CHECK(g_log.back() == "trainer: first person not started: the game refused the camera (-1)");

    // stopped, not fought, when another camera takes the screen; and when the player dies
    d->next = 8;
    d->log.clear();
    fx.t.Set("misc.firstperson", true);
    CHECK(fx.t.FirstPersonCamera() == 8);
    fx.Frame(500);
    CHECK(fx.t.Find("misc.firstperson")->on);  // a moment to start showing
    g_results[H("IS_CAM_RENDERING")] = {0};
    fx.Frame(600);
    CHECK(!fx.t.Find("misc.firstperson")->on && fx.t.FirstPersonCamera() == -1);
    CHECK(d->log.back() == "destroy 8" && std::find(d->log.begin(), d->log.end(), "render off") == d->log.end());
    g_results[H("IS_CAM_RENDERING")] = {1};
    d->state = 3;  // the other camera has gone
    fx.t.Set("misc.firstperson", true);
    CHECK(fx.t.FirstPersonCamera() == 8);
    g_results[H("IS_ENTITY_DEAD")] = {1};
    fx.Frame();
    CHECK(!fx.t.Find("misc.firstperson")->on && g_log.back() == "trainer: first person off: the player died");
    CHECK(d->log.back() == "destroy 8" && d->state == 3);
}

void TestFirstPersonEntry() {
#if defined(_MSC_VER) && defined(_M_X64)
    // A function of CreateCamera's shape: its prologue, a refusal (-1) that the entry skips, a body that
    // returns director + metadata and clobbers rsi/rdi, and the epilogue that restores them.
    static const std::uint8_t fn[] = {
        0x56, 0x57, 0x48, 0x83, 0xEC, 0x28,        // push rsi; push rdi; sub rsp,28h
        0xB8, 0xFF, 0xFF, 0xFF, 0xFF, 0xEB, 0x0A,  // mov eax,-1; jmp epilogue
        0x48, 0x89, 0xCF, 0x89, 0xD0, 0x01, 0xF8,  // body: mov rdi,rcx; mov eax,edx; add eax,edi
        0x48, 0x31, 0xF6,                          //       xor rsi,rsi
        0x48, 0x83, 0xC4, 0x28, 0x5F, 0x5E, 0xC3,  // add rsp,28h; pop rdi; pop rsi; ret
    };
    void* page = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    CHECK(page != nullptr);
    if (!page) return;
    std::memcpy(page, fn, sizeof(fn));
    const auto start = reinterpret_cast<std::uintptr_t>(page);
    auto entry = trainer::fpcam::CreateEntry();
    CHECK(entry != nullptr);
    int sum = 0;
    for (int i = 0; i < 3; ++i) sum += trainer::fpcam::GuardedCreate(entry, 5, 10u + static_cast<std::uint32_t>(i), start + 13);
    CHECK(sum == 15 + 16 + 17);  // the body ran and returned here, three times, the caller's registers intact
    CHECK(reinterpret_cast<int (*)(std::uintptr_t, std::uint32_t)>(page)(5, 10) == -1);  // called whole: refused
    VirtualFree(page, 0, MEM_RELEASE);
#endif
}

void TestMenuSizeIsKept() {
    // Settings > Menu size: Right makes it 1.1, the file keeps it, a new session reads it back
    const std::string file = (std::filesystem::temp_directory_path() / "fro_trainer_settings_test.txt").string();
    std::remove(file.c_str());
    Fixture fx;
    fx.t.SetSettingsFile(file);
    CHECK(fx.t.settings.menuSize == 1.0f);
    shvi::ui::Menu menu("FRO TRAINER");
    fx.t.BuildMenu(menu);
    menu.SetOpen(true);
    const auto& root = menu.Root().Items();
    int at = -1;
    for (std::size_t i = 0; i < root.size(); ++i)
        if (root[i].label == "Settings") at = static_cast<int>(i);
    CHECK(at > 0);
    while (menu.Cursor() < at) menu.Handle(shvi::ui::Action::Down);
    menu.Handle(shvi::ui::Action::Select);
    CHECK(menu.Current().Items()[0].label == "Menu size" && menu.Cursor() == 0);
    menu.Handle(shvi::ui::Action::Right);
    CHECK(fx.t.settings.menuSize > 1.09f && fx.t.settings.menuSize < 1.11f);
    {
        trainer::Trainer reloaded;
        reloaded.SetSettingsFile(file);
        CHECK(reloaded.settings.menuSize > 1.09f && reloaded.settings.menuSize < 1.11f);
    }
    for (int i = 0; i < 20; ++i) menu.Handle(shvi::ui::Action::Left);  // stops at the smallest size
    CHECK(fx.t.settings.menuSize > 0.59f && fx.t.settings.menuSize < 0.61f);
    {
        std::FILE* f = std::fopen(file.c_str(), "w");  // a value out of range is ignored
        std::fputs("menu_size_percent 500\n", f);
        std::fclose(f);
        trainer::Trainer reloaded;
        reloaded.SetSettingsFile(file);
        CHECK(reloaded.settings.menuSize == 1.0f);
    }
    std::remove(file.c_str());
}

void TestVehicleCatalogPages() {
    // a one-model catalog (a plane): All vehicles and Planes, each searchable, Enter spawns it
    Fixture fx;
    static const char kName[] = "Velum", kMake[] = "Nagasaki";
    for (const char* n : {"VI_VEHICLE_CATALOG", "VI_VEHICLE_CATALOG_KEY", "VI_VEHICLE_CATALOG_NAME", "VI_VEHICLE_CATALOG_MAKE",
                          "VI_VEHICLE_CATALOG_TYPE", "VI_CHEAT_SPAWN_VEHICLE"})
        g_bound.insert(H(n));
    g_results[H("VI_VEHICLE_CATALOG")] = {1};
    g_results[H("VI_VEHICLE_CATALOG_KEY")] = {0x1122334455667788ull};
    g_results[H("VI_VEHICLE_CATALOG_NAME")] = {reinterpret_cast<std::uint64_t>(kName)};
    g_results[H("VI_VEHICLE_CATALOG_MAKE")] = {reinterpret_cast<std::uint64_t>(kMake)};
    g_results[H("VI_VEHICLE_CATALOG_TYPE")] = {1};
    g_results[H("VI_CHEAT_SPAWN_VEHICLE")] = {1};
    const std::uint64_t key = 0x1122334455667788ull;
    const std::string favFile = (std::filesystem::temp_directory_path() / "fro_trainer_favorites_test.txt").string();
    std::remove(favFile.c_str());
    fx.t.SetFavoritesFile(favFile);
    const int before = fx.t.CarsVersion();
    fx.t.Refresh();
    CHECK(fx.t.CarsVersion() == before + 1);
    shvi::ui::Menu menu("FRO TRAINER");
    fx.t.BuildMenu(menu);
    using shvi::ui::Action;
    using shvi::ui::Item;
    const auto& kinds = menu.Root().Items()[0].page->Items();
    // Favorites, All vehicles, one page per kind present, then the spawning options
    CHECK(kinds.size() == 6 && kinds[0].label == "Favorites" && kinds[0].Badge() == "0");
    CHECK(kinds[1].label == "All vehicles" && kinds[2].label == "Planes" && kinds[2].tag == "1");
    CHECK(kinds[3].kind == Item::Section && kinds[4].kind == Item::Toggle && kinds[5].kind == Item::Toggle);
    const shvi::ui::Page& favs = *kinds[0].page;
    CHECK(favs.IsSearchable() && favs.Items().size() == 1 && favs.Items()[0].dim);  // "No favourites yet"
    const shvi::ui::Page& all = *kinds[1].page;
    CHECK(all.IsSearchable() && all.Items().size() == 2);  // the make's heading, then the plane
    CHECK(all.Items()[0].label == "Nagasaki" && all.Items()[1].label == "Velum" && all.Items()[1].detail == "Nagasaki  -  Planes");
    CHECK(all.Items()[1].Badge().empty() && kinds[2].page->Items()[1].detail == "Nagasaki");

    menu.SetOpen(true);
    menu.Handle(Action::Select);  // Vehicles
    menu.Handle(Action::Down);
    menu.Handle(Action::Select);  // All vehicles
    for (char c : std::string("velu")) menu.Type(c);
    CHECK(menu.Current().Items().size() == 2 && menu.Cursor() == 1);

    // Right marks it as a favourite: badge now, Favorites page at the next frame, file written
    menu.Handle(Action::Right);
    CHECK(fx.t.IsFavorite(key) && menu.Current().Items()[1].Badge() == "\xE2\x99\xA5" && kinds[0].Badge() == "1");
    fx.Frame();
    CHECK(favs.Items().size() == 1 && favs.Items()[0].label == "Velum" && !favs.Items()[0].dim);
    {
        trainer::Trainer reloaded;
        reloaded.SetFavoritesFile(favFile);
        CHECK(reloaded.IsFavorite(key) && reloaded.FavoriteCount() == 1);
    }

    // Enter spawns it; once a vehicle of that model shows up near the player, the player gets in
    g_results[H("GET_ENTITY_MODEL")] = {key};
    menu.Handle(Action::Select);
    CHECK(Count("VI_CHEAT_SPAWN_VEHICLE") == 1);
    CHECK(Last("VI_CHEAT_SPAWN_VEHICLE")->args == (std::vector<std::uint64_t>{key, 0}));
    fx.Frame(200);
    CHECK(Count("SET_PED_INTO_VEHICLE") == 0);  // nothing new yet
    g_vehicles = {kVeh};
    g_results[H("DOES_ENTITY_EXIST")] = {1};
    fx.Frame(200);
    CHECK(Count("SET_PED_INTO_VEHICLE") == 0);  // there, but left to finish appearing
    fx.Frame(300);
    CHECK(Count("SET_PED_INTO_VEHICLE") == 0);
    fx.Frame(400);  // 700 ms after it showed up
    CHECK(Count("SET_PED_INTO_VEHICLE") == 1 && Last("SET_PED_INTO_VEHICLE")->args[2] == kVeh.lo);
    fx.Frame(200);
    CHECK(Count("SET_PED_INTO_VEHICLE") == 1);  // once

    // A second spawn less than 3 s after the first is ignored (the game crashed after quick successions)
    menu.Handle(Action::Select);
    CHECK(Count("VI_CHEAT_SPAWN_VEHICLE") == 1);
    fx.Frame(2500);

    // "Keep the previous vehicle" passes flag 1; with "Get in" off nobody is seated
    fx.t.settings.keepPrevious = true;
    fx.t.settings.getIn = false;
    menu.Handle(Action::Select);
    CHECK(Count("VI_CHEAT_SPAWN_VEHICLE") == 2);
    CHECK(Last("VI_CHEAT_SPAWN_VEHICLE")->args == (std::vector<std::uint64_t>{key, 1}));
    g_vehicles = {kVeh, shvi_entity_ref{0x5555, 0x6666}};
    fx.Frame(200);
    CHECK(Count("SET_PED_INTO_VEHICLE") == 1);

    // From a vehicle the cheat is always asked to keep its last one (it would remove it with the player in
    // it), and the player is not moved into the new one (that stopped the game): it is left next to them
    fx.t.settings.keepPrevious = false;
    fx.t.settings.getIn = true;
    fx.Frame(3100);
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    fx.Frame();
    menu.Handle(Action::Select);
    CHECK(Count("VI_CHEAT_SPAWN_VEHICLE") == 3);
    CHECK(Last("VI_CHEAT_SPAWN_VEHICLE")->args == (std::vector<std::uint64_t>{key, 1}));
    bool keptLogged = false;
    for (const std::string& l : g_log) keptLogged = keptLogged || l.find("(the vehicle you are in is kept)") != std::string::npos;
    CHECK(keptLogged);
    const shvi_entity_ref fresh{0x7777, 0x8888};
    g_vehicles = {kVeh, shvi_entity_ref{0x5555, 0x6666}, fresh};
    fx.Frame(200);
    fx.Frame(700);
    CHECK(Count("SET_PED_INTO_VEHICLE") == 1);
    CHECK(g_log.back() == "trainer: you are in a vehicle, so the new one is left next to you (get in with the game's button)");
    // "Enter nearest vehicle" does not move the player out of one vehicle into another either
    CHECK(fx.t.Find("veh.warpnearest")->available);
    fx.t.Activate("veh.warpnearest");
    CHECK(Count("SET_PED_INTO_VEHICLE") == 1 && g_log.back() == "trainer: get out of this vehicle first");
    // on foot, a vehicle that vanished before then is not entered
    g_results.erase(H("GET_VEHICLE_PED_IS_USING"));
    fx.Frame(3100);
    menu.Handle(Action::Select);
    const shvi_entity_ref gone{0x9999, 0xAAAA};
    g_vehicles = {kVeh, shvi_entity_ref{0x5555, 0x6666}, fresh, gone};
    fx.Frame(200);
    g_results[H("DOES_ENTITY_EXIST")] = {0};
    fx.Frame(700);
    CHECK(Count("SET_PED_INTO_VEHICLE") == 1 && g_log.back() == "trainer: the spawned vehicle is gone; not seated");
    g_results[H("DOES_ENTITY_EXIST")] = {1};
    fx.Frame();

    // Right again removes it
    menu.Handle(Action::Right);
    fx.Frame();
    CHECK(!fx.t.IsFavorite(key) && favs.Items().size() == 1 && favs.Items()[0].dim && kinds[0].Badge() == "0");
    std::remove(favFile.c_str());
}

void TestSetWantedAndVitals() {
    Fixture fx;
    fx.t.Find("player.setwanted")->i = 3;
    fx.t.Activate("player.setwanted");
    CHECK(Count("CLEAR_PLAYER_WANTED_LEVEL") == 1);  // the raise native never lowers
    CHECK(Last("VI_RAISE_PLAYER_WANTED_LEVEL")->args == (std::vector<std::uint64_t>{kPed.lo, kPed.hi, 3}));
    fx.t.Find("player.setwanted")->i = 0;
    fx.t.Activate("player.setwanted");
    CHECK(Count("VI_RAISE_PLAYER_WANTED_LEVEL") == 1 && Count("CLEAR_PLAYER_WANTED_LEVEL") == 2);
    CHECK(fx.t.Find("player.setwanted")->experimental);  // the raise native had no effect in the 2026-11-25 runs
    CHECK(!fx.t.Find("player.vitals")->experimental);
    g_results[H("VI_GET_PED_VITAL_MAX")] = {F(200.0f)};
    fx.t.Activate("player.vitals");
    CHECK(Count("VI_SET_PED_VITAL") == 6);  // indices 0..5, as the game's own restore script does
    CHECK(Last("VI_SET_PED_VITAL")->args == (std::vector<std::uint64_t>{kPed.lo, kPed.hi, F(200.0f), 5}));
    g_results[H("VI_GET_PED_VITAL_MAX")] = {F(-1.0f)};  // a ped without that pool
    fx.t.Activate("player.vitals");
    CHECK(Count("VI_SET_PED_VITAL") == 6);
}

void TestAsyncFeaturesAreBlocked() {
    // Runs 8 and 9 (2026-11-25): the async natives need a script program's Task<T>; both built-in tokens
    // took the game down. The features stay registered, are never run, and say why.
    Fixture fx;
    for (const char* id : {"weapon.give", "weapon.giveall"}) {
        trainer::Feature* f = fx.t.Find(id);
        CHECK(f && f->blocked && !f->available && !fx.t.Usable(*f));
        CHECK(fx.t.Label(*f).rfind("[blocked] ", 0) == 0);
        CHECK(!fx.t.Activate(*f));
    }
    CHECK(Count("VI_GIVE_ITEM_TO_PED_ASYNC") == 0 && Count("VI_CREATE_VEHICLE_ASYNC") == 0);
    CHECK(!g_log.empty() && g_log.back().rfind("blocked: ", 0) == 0);
    // the model list itself still works (the player-model feature uses it)
    fx.t.SetModelList({"# comment", "0x1234ABCD", "adder"});
    CHECK(fx.t.Find("spawn.model")->options.size() == 2);
    CHECK(trainer::ParseHashEntry("adder") == 0xB779A091u);  // joaat("adder"), the public GTA V value
    // "name  0xKEY": the name is only shown, the 64-bit key is used
    CHECK(trainer::ParseHashEntry("sultan  0x17E47FD641C94862") == 0x17E47FD641C94862ull);
    CHECK(trainer::ParseHashEntry("0x65A46D35B8A9CFAD") == 0x65A46D35B8A9CFADull);
}

void TestSpawnThroughScriptWrappers() {
    Fixture fx;
    struct Rec { std::uint32_t prog, off; std::vector<std::uint64_t> args; std::uint32_t retc; };
    static std::vector<Rec> calls;
    calls.clear();
    static bool can = false;
    fx.t.SetScriptCall([] { return can; }, [](std::uint32_t p, std::uint32_t o, const std::uint64_t* a, std::uint32_t n, std::uint64_t* r, std::uint32_t rc) {
        calls.push_back({p, o, std::vector<std::uint64_t>(a, a + n), rc});
        if (r && rc) r[0] = 0x1234;
        return SHVI_OK;
    });
    can = false;
    fx.t.Refresh();
    CHECK(!fx.t.Find("spawn.clone")->available);  // a host without script_function_call
    CHECK(fx.t.Find("spawn.clone")->missing.find("script_function_call") != std::string::npos);
    can = true;
    fx.t.Refresh();
    // unblocked 2026-11-26 (pinned task, 64-bit model key) and confirmed in game: usable without any switch
    CHECK(!fx.t.Find("spawn.clone")->blocked && fx.t.Find("spawn.clone")->checked);
    CHECK(fx.t.Find("spawn.clone")->available && !fx.t.Find("spawn.clone")->experimental && fx.t.Usable(*fx.t.Find("spawn.clone")));
    // vehicles come from the game's vehicle cheat (ScriptHook's VI_CHEAT_SPAWN_VEHICLE), not the async creator
    CHECK(!fx.t.Find("spawn.vehicle")->blocked && fx.t.Find("spawn.vehicle")->available);
    g_results[H("GET_ENTITY_MODEL")] = {0xCAFEu};
    g_results[H("GET_ENTITY_COORDS")] = {PackXY(10.0f, 20.0f), F(30.0f)};
    g_results[H("GET_ENTITY_FORWARD_VECTOR")] = {PackXY(1.0f, 0.0f), F(0.0f)};
    g_results[H("GET_ENTITY_HEADING")] = {F(1.5f)};
    fx.t.Find("spawn.distance")->f = 6.0f;
    static std::vector<std::uint64_t> pinned, unpinned;
    pinned.clear();
    unpinned.clear();
    fx.t.SetPin([](std::uint64_t obj, std::uint64_t* pin) { pinned.push_back(obj); *pin = 7; return SHVI_OK; },
                [](std::uint64_t pin) { unpinned.push_back(pin); return SHVI_OK; });
    CHECK(fx.t.Activate("spawn.clone"));
    CHECK(pinned.size() == 1 && pinned[0] == 0x1234 && unpinned.empty());  // the returned task is pinned at once
    CHECK(calls.size() == 1 && calls[0].prog == 0x48391B87u && calls[0].off == 0x18247u && calls[0].retc == 1);
    CHECK(calls[0].args.size() == 13 && calls[0].args[0] == 0xCAFEu);
    CHECK(calls[0].args[1] == PackXY(16.0f, 20.0f) && calls[0].args[2] == F(30.0f) && calls[0].args[3] == F(1.5f));
    for (std::size_t i = 4; i < 13; ++i) CHECK(calls[0].args[i] == ((i == 6 || i == 10) ? 1u : 0u));  // the flags a shipped script sets
    fx.t.SetModelList({"0x1234ABCD"});
    CHECK(fx.t.Activate("spawn.object"));
    CHECK(calls.size() == 2 && calls[1].off == 0x1BE38u && calls[1].args.size() == 10 && calls[1].args[0] == 0x1234ABCDu);
    CHECK(unpinned.size() == 1 && unpinned[0] == 7 && pinned.size() == 2);  // a new watch releases the previous pin
    CHECK(Count("VI_CREATE_PED_ASYNC") == 0 && Count("VI_CREATE_OBJECT_ASYNC") == 0);  // never the natives directly
}

void VehicleExperimentEnv(const char* value) {
#ifdef _WIN32
    _putenv_s("SHVI_EXPERIMENTAL_VEHICLE", value);
#else
    if (*value) setenv("SHVI_EXPERIMENTAL_VEHICLE", value, 1);
    else unsetenv("SHVI_EXPERIMENTAL_VEHICLE");
#endif
}
void TestExperimentalVehicleUsesScriptAndPinOnly() {
    const char* saved = std::getenv("SHVI_EXPERIMENTAL_VEHICLE");
    const std::string previous = saved ? saved : "";
    VehicleExperimentEnv("");
    {
        // Without the opt-in the listed model goes to the game's vehicle cheat, never to a script call.
        Fixture off;
        off.t.SetModelList({"0x123456789ABCDEF0"});
        static int offCalls = 0;
        offCalls = 0;
        off.t.SetScriptCall([] { return true; }, [](std::uint32_t, std::uint32_t, const std::uint64_t*, std::uint32_t,
                                                   std::uint64_t*, std::uint32_t) { ++offCalls; return SHVI_OK; });
        off.t.Refresh();
        CHECK(!off.t.Find("spawn.vehicle")->blocked);
        CHECK(off.t.Activate("spawn.vehicle"));
        CHECK(offCalls == 0 && Count("VI_CHEAT_SPAWN_VEHICLE") == 1);
        CHECK(!g_log.empty() && g_log.back().find("0x123456789ABCDEF0") != std::string::npos);
    }
    VehicleExperimentEnv("1");
    Fixture fx;
    static int calls = 0, pins = 0;
    static std::vector<std::uint64_t> args;
    calls = pins = 0; args.clear();
    fx.t.SetModelList({"0x123456789ABCDEF0"});
    fx.t.SetScriptCall([] { return true; }, [](std::uint32_t prog, std::uint32_t off,
                                             const std::uint64_t* a, std::uint32_t n,
                                             std::uint64_t* ret, std::uint32_t retc) {
        CHECK(prog == 0x48391B87u && off == 0xFFFFFF01u && retc == 1);
        args.assign(a, a + n); ++calls; *ret = 0x1234; return SHVI_OK;
    });
    fx.t.SetPin([](std::uint64_t task, std::uint64_t* pin) {
        CHECK(task == 0x1234); ++pins; *pin = 7; return SHVI_OK;
    }, [](std::uint64_t) { return SHVI_OK; });
    fx.t.Refresh();
    CHECK(!fx.t.Find("spawn.vehicle")->blocked && !fx.t.Find("spawn.vehiclecopy")->blocked);
    CHECK(fx.t.Find("weapon.give")->blocked && fx.t.Find("weapon.giveall")->blocked);
    fx.api.script_object_pin = nullptr;
    fx.api.script_object_unpin = nullptr;
    CHECK(fx.t.Activate("spawn.vehicle")); // No pin API: refuse before script call.
    CHECK(calls == 0 && pins == 0);
    fx.api.script_object_pin = [](std::uint64_t, std::uint64_t*) { return SHVI_OK; };
    fx.api.script_object_unpin = [](std::uint64_t) { return SHVI_OK; };
    CHECK(fx.t.Activate("spawn.vehicle"));
    CHECK(calls == 1 && pins == 1 && args.size() == 13);
    CHECK(args.size() == 13 && args[0] == 0x123456789ABCDEF0ull && args[12] == 0);
    CHECK(Count("VI_CREATE_VEHICLE_ASYNC") == 0);
    VehicleExperimentEnv("");
    CHECK(fx.t.Activate("spawn.vehicle")); // Removing opt-in also prevents an already registered action.
    CHECK(calls == 1);
    VehicleExperimentEnv(previous.c_str());
}

void TestJasonVehicleRegistration() {
    Fixture fx(true, false);
    constexpr std::uint64_t service = 0x6000, jason = 0x072B3FF4;
    std::uint32_t active = 0, tracked = 0x5678;
    bool staleCache = false;
    int lookups = 0, registrations = 0, finalizations = 0;
    fx.t.SetScriptCall([] { return true; }, [&](std::uint32_t program, std::uint32_t offset,
            const std::uint64_t* args, std::uint32_t argc, std::uint64_t* result, std::uint32_t retc) {
        if (offset == 0x4C5B7) {
            CHECK(program == 0x0E8E47D1 && argc == 4 && args[0] == service && args[1] == jason);
            CHECK(args[2] && args[3] == 0 && retc == 1 && result);
            *reinterpret_cast<std::uint64_t*>(args[2]) = 0x4000;
            *result = 1;
        } else if (offset == 0x6E0BD) {
            ++lookups;
            CHECK(program == 0x08D17348 && argc == 1 && args[0] == 0x4000);
            CHECK(retc == 2 && result);
            result[0] = active ? 0x80000000u : 0;
            result[1] = active ? (staleCache ? 0xB000u : 0x8000u) : 0;
        } else if (offset == 0x6F19F) {
            CHECK(program == 0x08D17348 && argc == 4 && args[0] == 0x4000 && args[1] == 0x80000000);
            CHECK(args[3] && retc == 1 && result);
            *reinterpret_cast<std::uint64_t*>(args[3]) = args[2] + 0x400;
            *result = 1;
        } else if (offset == 0x2756B9) {
            CHECK(program == 0x08D17348 && argc == 1 && retc == 1 && result);
            *result = args[0] + 0x400;
            g_results[H("VI_GET_JASON_VEHICLE_ITEM_SERIAL")] = {args[0] == 0x8400 ? active : 0};
        } else if (offset == 0x612CD5) {
            CHECK(program == 0x08D17348 && argc == 2 && args[0] == 0x4000 && args[1] && result);
            *reinterpret_cast<std::uint64_t*>(args[1]) = 0x10000;
            *result = active ? 1 : 0;
        } else if (offset == 0x81050) {
            CHECK(program == 0xB6CB0CEB && argc == 1 && args[0] == 0x10000 && retc == 1 && result);
            *result = active ? 2 : 0;
        } else if (offset == 0x810A2) {
            CHECK(program == 0xB6CB0CEB && argc == 2 && args[0] == 0x10000 && args[1] < 2 && retc == 8);
            result[0] = 0x80000000;
            result[1] = args[1] == 0 ? 0xB000 : 0x8000;
        } else if (offset == 0x2373F9) {
            CHECK(program == 0x0E8E47D1 && argc == 2 && args[0] == service && args[1] == jason);
            CHECK(retc == 1 && result);
            *result = tracked;
        } else if (offset == 0x3A1A82) {
            ++finalizations;
            CHECK(program == 0x0E8E47D1 && retc == 0 && !result);
            CHECK((std::vector<std::uint64_t>(args, args + argc) == std::vector<std::uint64_t>{
                       service, kVeh.lo, kVeh.hi, 1, 0x1234, 0x80000000, 0x8000, 0x5678, 1}));
        } else {
            CHECK(program == 0x0E8E47D1);
            ++registrations;
            CHECK(offset == 0x3B079C && retc == 0 && !result);
            CHECK((std::vector<std::uint64_t>(args, args + argc) == std::vector<std::uint64_t>{
                       service, kVeh.lo, kVeh.hi, 0, 0, 0, 1, 0, 1, 1, 0, 0, 0, 0x8DDD3E99}));
        }
        return SHVI_OK;
    });
    fx.t.Refresh();
    auto activate = [&] { CHECK(fx.t.Activate("veh.jasonpersonal")); };
    activate();
    CHECK(fx.t.Status().find("Enter the vehicle") != std::string::npos);
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    fx.Frame();
    activate();
    CHECK(fx.t.Status().find("as Jason") != std::string::npos);
    g_results[H("VI_GET_PLAYER_CHARACTER_HASH")] = {jason};
    g_results[H("DOES_ENTITY_EXIST")] = {1};
    g_results[H("VI_GET_JASON_VEHICLE_SERVICE")] = {1};
    activate();
    fx.Frame();
    CHECK(lookups == 0 && registrations == 0);
    g_results[H("VI_GET_JASON_VEHICLE_SERVICE")] = {service};
    fx.Frame();  // Two zero serials must never count as the same registered vehicle.
    CHECK(lookups == 1 && registrations == 1);
    CHECK(Last("DECOR_GET_INT")->args == (std::vector<std::uint64_t>{kVeh.lo, kVeh.hi, 0x45EEBD7D}));
    activate();
    g_results[H("DECOR_GET_INT")] = {0x1234};
    fx.Frame(250);
    CHECK(registrations == 1 && fx.t.Status().find("now this vehicle") == std::string::npos);
    active = 0x1234;
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {};  // Stock registration may eject the player.
    g_results[H("DOES_ENTITY_EXIST")] = {0};
    fx.Frame(250);
    CHECK(finalizations == 0 && fx.t.Status().find("now this vehicle") == std::string::npos);
    tracked = active;  // The stock callback completed after the garage grant.
    fx.Frame(250);
    CHECK(fx.t.Status().find("now this vehicle") != std::string::npos);
    CHECK(Last("VI_GET_JASON_VEHICLE_ITEM_SERIAL")->args[0] == 0x8800);
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    g_results[H("DOES_ENTITY_EXIST")] = {1};
    fx.Frame();
    activate();
    CHECK(registrations == 1 && fx.t.Status().find("already") != std::string::npos);
    // A garage item can already be equipped while the story still tracks the prior car.
    tracked = 0x5678;
    staleCache = true;
    activate();
    CHECK(registrations == 1 && finalizations == 1);
    activate();
    fx.Frame(1050);
    CHECK(registrations == 1 && finalizations == 1 && fx.t.Status().find("now this vehicle") == std::string::npos);
    tracked = active;
    fx.Frame(250);
    CHECK(fx.t.Status().find("now this vehicle") != std::string::npos);
    g_results[H("VI_GET_JASON_VEHICLE_SERVICE")] = {1};
    activate();
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi + 1};
    fx.Frame();
    CHECK(registrations == 1 && fx.t.Status().find("Stay in the selected vehicle") != std::string::npos);
    activate();
    fx.Frame(10000);
    CHECK(fx.t.Status().find("unavailable") != std::string::npos);
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    g_results[H("VI_GET_JASON_VEHICLE_SERVICE")] = {service};
    active = 0x5678;
    fx.Frame();
    activate();
    fx.Frame(10000);
    CHECK(registrations == 2 && fx.t.Status().find("did not confirm") != std::string::npos);
    activate();
    active = 0x1234;
    tracked = 0x89AB;  // A different story operation replaced the original official car.
    fx.Frame(1250);
    CHECK(registrations == 3 && finalizations == 1 && fx.t.Status().find("changed during") != std::string::npos);
}

void TestStatusLine() {
    Fixture fx;
    g_results[H("GET_ENTITY_COORDS")] = {PackXY(1.5f, 2.5f), F(3.5f)};
    g_results[H("GET_ENTITY_SPEED")] = {F(10.0f)};
    fx.Frame();
    CHECK(fx.t.Status().find("X 1.5") != std::string::npos && fx.t.Status().find("36 km/h") != std::string::npos);
}

// ------------------------------------------------------------------ features ported from gta6master
using Args = std::vector<std::uint64_t>;
std::vector<Args> ArgsOf(const char* name) {
    std::vector<Args> out;
    for (auto& c : g_calls)
        if (c.hash == H(name)) out.push_back(c.args);
    return out;
}
bool LoggedPart(const std::string& part) {
    for (const std::string& l : g_log)
        if (l.find(part) != std::string::npos) return true;
    return false;
}
std::uint64_t I(std::int64_t v) { return static_cast<std::uint64_t>(v); }  // an int cell, sign-extended as the VM does

// None of them has been seen working in game: all experimental. The ones that change the save say so in their label
// and footer, and each sits in its menu group.
void TestGta6masterPortsAreMarked() {
    Fixture fx;
    for (const auto& u : trainer::kUnnamedNatives) CHECK(trainer::ConfidenceOf(u.name) == trainer::Conf::Unknown);
    for (const char* id : {"player.attrapply", "player.recordapply", "player.relapply", "player.grantcash", "player.staminamult", "veh.refuel",
                           "veh.keepfuel", "veh.bulletprooftyres", "veh.nitro"}) {
        const trainer::Feature* f = fx.t.Find(id);
        CHECK(f && f->available && f->experimental && !f->checked);
    }
    for (const char* id : {"player.attrapply", "player.recordapply", "player.relapply", "player.grantcash"}) {
        const trainer::Feature* f = fx.t.Find(id);
        CHECK(f->label.find("(changes the save)") != std::string::npos && fx.t.Hint(*f).find(". Changes the save: ") != std::string::npos);
    }
    CHECK(fx.t.Hint(*fx.t.Find("veh.nitro")).find("Fits a real part") != std::string::npos);
    CHECK(fx.t.Hint(*fx.t.Find("weapon.refill")) == "Experimental: native names are unconfirmed");  // the others' footer as before
    auto section = [&](trainer::Category cat, const std::string& id) {
        std::string head;
        for (const auto& e : fx.t.Ordered(cat)) {
            if (e.first) head = e.first;
            if (e.second->id == id) return head;
        }
        return std::string("(not listed)");
    };
    using C = trainer::Category;
    for (const char* id : {"player.attrhealth", "player.attrfocus", "player.attrapply", "player.recordlevel", "player.recordapply",
                           "player.relpoints", "player.relapply"})
        CHECK(section(C::Player, id) == "Progress");
    CHECK(section(C::Player, "player.grantamount") == "Money" && section(C::Player, "player.grantcash") == "Money");
    CHECK(section(C::Player, "player.staminamult") == "Abilities" && section(C::Player, "player.staminause") == "Abilities");
    CHECK(section(C::Vehicle, "veh.refuel") == "Condition" && section(C::Vehicle, "veh.bulletprooftyres") == "Condition");
    CHECK(section(C::Vehicle, "veh.keepfuel") == "Condition");
    CHECK(section(C::Vehicle, "veh.nitro") == "Driving");
    // the max wanted level (section 9 of gta6master) was already here: it now logs what the game reads back
    g_results[H("GET_MAX_WANTED_LEVEL")] = {4};
    fx.t.Find("player.maxwanted")->i = 4;
    CHECK(fx.t.Activate("player.maxwanted"));
    CHECK(Last("SET_MAX_WANTED_LEVEL")->args == Args{4} && g_log.back() == "trainer: max wanted level 4 set, reads 4");
    CHECK(Count("VI_RAISE_PLAYER_WANTED_LEVEL") == 0);
}

void TestAttributes() {
    Fixture fx;
    struct Stat {
        std::uint32_t kind, item, scope;
        std::int32_t index;
        std::uint64_t value;
    };
    std::vector<Stat> stats;
    g_hooks[H("STAT_ID_SET_INT")] = [&stats](const Args& a) {
        Stat s{};
        std::memcpy(&s, reinterpret_cast<const void*>(a[0]), 16);  // the stat id, read while it exists
        s.value = a[1];
        stats.push_back(s);
    };
    g_results[H("STAT_ID_SET_INT")] = {1};
    g_results[H("GET_ATTRIBUTE_RANK")] = {70};
    // neither Jason nor Lucia: nothing sent
    g_results[H("VI_GET_PLAYER_CHARACTER_HASH")] = {0x12345678};
    CHECK(fx.t.Activate("player.attrapply"));
    CHECK(Count("_0xC9441974E6FA0BD7") == 0 && stats.empty() && LoggedPart("playing neither Jason nor Lucia (character 0x12345678)"));
    // Jason (his "player_jason" hash counts too): each rank and its pair at +30, then its "rank" and "points" stats
    g_results[H("VI_GET_PLAYER_CHARACTER_HASH")] = {0x072B3FF4};
    fx.t.Find("player.attrhealth")->i = 80;
    fx.t.Find("player.attrstamina")->i = 60;
    fx.t.Find("player.attrmelee")->i = 0;
    fx.t.Find("player.attrfocus")->i = 140;  // kept to 100
    CHECK(fx.t.Activate("player.attrapply"));
    const std::uint64_t jason = 0x257E5BAC;
    const int rank[] = {80, 60, 0, 100};
    const std::uint32_t items[] = {0x9DCAFF51u, 0xBCE54899u, 0x5370CE85u, 0x3FCF821Au};
    const auto ranks = ArgsOf("_0xC9441974E6FA0BD7");
    CHECK(ranks.size() == 8 && stats.size() == 8);
    for (int a = 0; a < 4 && ranks.size() == 8 && stats.size() == 8; ++a) {
        CHECK(ranks[2 * a] == (Args{jason, I(a), I(rank[a])}) && ranks[2 * a + 1] == (Args{jason, I(a + 30), I(rank[a])}));
        for (int k = 0; k < 2; ++k) {
            const Stat& s = stats[static_cast<std::size_t>(2 * a + k)];
            CHECK(s.kind == (k ? 0x87F41B44u : 0xE118B47Eu) && s.item == items[a] && s.scope == 0x25350E5Cu && s.index == -1 && s.value == I(rank[a]));
        }
    }
    CHECK(Count("GET_ATTRIBUTE_RANK") == 4 && Last("GET_ATTRIBUTE_RANK")->args == (Args{kPed.lo, kPed.hi, 3}));
    CHECK(LoggedPart("trainer: attributes of Jason sent: health 80, stamina 60, melee stamina 0, focus 100 (8 ranks, 8 stats taken); "
                 "GET_ATTRIBUTE_RANK 0..3 reads 70 70 70 70"));
    CHECK(fx.t.Status() == "Attributes sent for Jason; the log has the read-back.");
    // Lucia: her key and her stats' scope
    g_results[H("VI_GET_PLAYER_CHARACTER_HASH")] = {0x2FE5AF54};
    g_calls.clear();
    stats.clear();
    CHECK(fx.t.Activate("player.attrapply"));
    CHECK(ArgsOf("_0xC9441974E6FA0BD7").size() == 8 && ArgsOf("_0xC9441974E6FA0BD7")[0][0] == 0x2FE5AF54u);
    CHECK(stats.size() == 8 && stats[0].scope == 0xB3634B85u);
    // a stat refused: nothing more is sent
    g_results[H("STAT_ID_SET_INT")] = {0};
    g_calls.clear();
    stats.clear();
    CHECK(fx.t.Activate("player.attrapply"));
    CHECK(Count("_0xC9441974E6FA0BD7") == 2 && stats.size() == 1 && Count("GET_ATTRIBUTE_RANK") == 0);
    CHECK(LoggedPart("refused rank 80 after 0 stats; stopped") && fx.t.Status() == "Attributes: the game refused a stat; see the log.");
}

void TestCriminalRecord() {
    Fixture fx;
    const std::uint64_t jason = 0x257E5BAC;
    g_results[H("VI_GET_PLAYER_CHARACTER_HASH")] = {jason};
    // The game: values 2, 4, 5, 7 for levels 0..3; an event moves the record one stage up (0xA03E7082) or down.
    const std::uint64_t values[] = {2, 4, 5, 7};
    int stage = 0;
    bool moves = true;
    auto show = [&] { g_results[H("_0x6FD083FFCF8D1155")] = {values[stage]}; };
    show();
    g_hooks[H("_0x708516B9C4A33070")] = [&](const Args& a) {
        if (!moves) return;
        stage = std::clamp(stage + (static_cast<std::uint32_t>(a[1]) == 0xA03E7082u ? 1 : -1), 0, 3);
        show();
    };
    auto events = [] { return Count("_0x708516B9C4A33070"); };
    fx.t.Find("player.recordlevel")->i = 3;
    CHECK(fx.t.Activate("player.recordapply"));
    CHECK(events() == 1 && Last("_0x6FD083FFCF8D1155")->args == Args{jason});
    // the character key, the event (an int: sign-extended as the script VM does), 16 zero bytes
    CHECK(Last("_0x708516B9C4A33070")->args == (Args{jason, 0xFFFFFFFFA03E7082ull, 0, 0}));
    CHECK(Last("_0x8E7E5529D775CC9F")->args == Args{jason} && Count("_0xB99BA0E3611EFFBB") == 0);
    CHECK(fx.t.Activate("player.recordapply"));  // one change at a time
    CHECK(events() == 1 && fx.t.Status() == "Criminal record: a change is already running.");
    fx.Frame(1000);
    CHECK(events() == 1);  // 1.5 s between events
    fx.Frame(600);
    CHECK(events() == 2);
    fx.Frame(1500);
    CHECK(events() == 3);
    fx.Frame(1500);
    CHECK(events() == 3 && fx.t.Status() == "Criminal record of Jason: level 3 confirmed (game value 7) after 3 event(s).");
    // down: from level 1 with its own event, from higher levels with the other; a transition left in state 3 is cleared first
    stage = 2;
    show();
    g_results[H("_0x8E7E5529D775CC9F")] = {3};
    fx.t.Find("player.recordlevel")->i = 0;
    CHECK(fx.t.Activate("player.recordapply"));
    CHECK(Last("_0x708516B9C4A33070")->args[1] == 0x5BF31C91u && Last("_0xB99BA0E3611EFFBB")->args == (Args{jason, 0}));
    fx.Frame(1500);
    CHECK(Last("_0x708516B9C4A33070")->args[1] == 0x6D9937B9u && Count("_0xB99BA0E3611EFFBB") == 2);
    fx.Frame(1500);
    CHECK(fx.t.Status() == "Criminal record of Jason: level 0 confirmed (game value 2) after 2 event(s).");
    g_results.erase(H("_0x8E7E5529D775CC9F"));
    // the game does not move: six events, then the score for the level asked, a last check, and nothing more
    moves = false;
    const int before = events();
    fx.t.Find("player.recordlevel")->i = 2;
    CHECK(fx.t.Activate("player.recordapply"));
    for (int i = 0; i < 5; ++i) fx.Frame(1500);
    CHECK(events() == before + 6 && Count("_0x4FA3A918D3A62600") == 0);
    fx.Frame(1500);
    CHECK(Last("_0x4FA3A918D3A62600")->args == (Args{jason, F(-26.0f)}));
    fx.Frame(1500);
    CHECK(fx.t.Status() == "Criminal record of Jason not confirmed: level 2 asked, the game reads 2 (level 0) after 6 event(s) and the score.");
    fx.Frame(1500);
    fx.Frame(1500);
    CHECK(events() == before + 6 && Count("_0x4FA3A918D3A62600") == 1);
    // never longer than 20 s; a game value outside 2, 4, 5, 7 stops it at once
    CHECK(fx.t.Activate("player.recordapply"));
    fx.Frame(21000);
    CHECK(events() == before + 7 && fx.t.Status().find("not confirmed: level 2 asked") != std::string::npos);
    g_results[H("_0x6FD083FFCF8D1155")] = {9};
    CHECK(fx.t.Activate("player.recordapply"));
    CHECK(events() == before + 7 && fx.t.Status().find("the game reads 9 (level -1) after 0 event(s)") != std::string::npos);
    // Lucia's record goes by her key
    g_results[H("VI_GET_PLAYER_CHARACTER_HASH")] = {0x2FE5AF54};
    g_results[H("_0x6FD083FFCF8D1155")] = {2};
    fx.t.Find("player.recordlevel")->i = 1;
    CHECK(fx.t.Activate("player.recordapply"));
    CHECK(Last("_0x6FD083FFCF8D1155")->args == Args{0x2FE5AF54} && Last("_0x708516B9C4A33070")->args[0] == 0x2FE5AF54u);
    for (int i = 0; i < 8; ++i) fx.Frame(1500);
}

void TestRelationship() {
    using trainer::progress::RelationshipGrade;
    CHECK(RelationshipGrade(0) == 0 && RelationshipGrade(20) == 0 && RelationshipGrade(21) == 1 && RelationshipGrade(60) == 1);
    CHECK(RelationshipGrade(61) == 2 && RelationshipGrade(85) == 2 && RelationshipGrade(86) == 3 && RelationshipGrade(100) == 3);
#if defined(_MSC_VER)
    Fixture fx;
    alignas(16) std::uint8_t obj[0x200] = {}, other[0x200] = {};
    auto put32 = [&obj](std::size_t o, std::int32_t v) { std::memcpy(obj + o, &v, 4); };
    auto get32 = [&obj](std::size_t o) { std::int32_t v; std::memcpy(&v, obj + o, 4); return v; };
    put32(0x188, 80);  // upper bound
    put32(0x18C, 30);  // lower bound
    obj[0x191] = 1;
    std::uintptr_t where = reinterpret_cast<std::uintptr_t>(obj);
    fx.t.SetRelationshipObject([&where] { return where; });
    std::int32_t seenHigh = 0, seenLow = 0;
    int seenByte = -1, seenGradeByte = -1;
    g_hooks[H("_0xE511D254B392363D")] = [&](const Args&) { seenHigh = get32(0x188), seenLow = get32(0x18C), seenByte = obj[0x191]; };
    g_hooks[H("_0x3F29BC097139E9E0")] = [&](const Args&) { seenGradeByte = obj[0x191]; };
    g_results[H("_0x90E741FD01D39097")] = {F(10.0f)};
    fx.t.Find("player.relpoints")->i = 10;
    CHECK(fx.t.Activate("player.relapply"));
    CHECK(Last("_0xE511D254B392363D")->args == (Args{10, 0}));
    CHECK(seenHigh == 80 && seenLow == 10 && seenByte == 0);                 // widened to take 10 and opened for the call
    CHECK(get32(0x188) == 80 && get32(0x18C) == 30 && obj[0x191] == 1);  // then put back
    CHECK(LoggedPart("bounds 30..80, byte 1; 10 points sent; bounds and byte put back"));
    fx.Frame(200);
    CHECK(Count("_0x3F29BC097139E9E0") == 0);  // the grade comes 250 ms later
    fx.Frame(100);
    CHECK(Last("_0x3F29BC097139E9E0")->args == Args{0} && seenGradeByte == 0 && obj[0x191] == 1);
    CHECK(fx.t.Status() == "Relationship: 10 points confirmed (reads 10.0), grade 0 sent.");
    // 95: the upper bound widened, grade 3; a read-back that does not match is said so
    g_results[H("_0x90E741FD01D39097")] = {F(80.0f)};
    fx.t.Find("player.relpoints")->i = 95;
    CHECK(fx.t.Activate("player.relapply"));
    CHECK(fx.t.Activate("player.relapply"));  // one at a time
    CHECK(Count("_0xE511D254B392363D") == 2 && fx.t.Status() == "Relationship: the last change is still being checked.");
    CHECK(seenHigh == 95 && seenLow == 30 && get32(0x188) == 80);
    fx.Frame(300);
    CHECK(Last("_0x3F29BC097139E9E0")->args == Args{3} && fx.t.Status() == "Relationship: 95 points NOT confirmed (reads 80.0), grade 3 sent.");
    // the object is another one by the time of the grade: not sent
    CHECK(fx.t.Activate("player.relapply"));
    where = reinterpret_cast<std::uintptr_t>(other);
    fx.Frame(300);
    CHECK(Count("_0x3F29BC097139E9E0") == 2 && fx.t.Status() == "Relationship: the game's relationship object changed; grade not sent.");
    // no object (another build, or not loaded): nothing sent
    where = 0;
    CHECK(fx.t.Activate("player.relapply"));
    CHECK(Count("_0xE511D254B392363D") == 3 && fx.t.Status().rfind("Relationship: the game's relationship object was not found", 0) == 0);
#endif
}

#if defined(_MSC_VER)
// Jason's carried cash at its simplest, as trainer::cash finds it: the manager, his inventory, its item map with one
// currency_cash item filed under the container whose slot is his tag.
struct FakeCarried {
    struct alignas(16) Mem { std::uint8_t b[0x7800]; };
    std::vector<Mem> mem = std::vector<Mem>(8);
    static std::uintptr_t At(Mem& m) { return reinterpret_cast<std::uintptr_t>(m.b); }
    static void Put32(Mem& m, std::size_t o, std::uint32_t v) { std::memcpy(m.b + o, &v, 4); }
    static void Put64(Mem& m, std::size_t o, std::uint64_t v) { std::memcpy(m.b + o, &v, 8); }
    explicit FakeCarried(std::uint32_t amount) {
        for (auto& m : mem) std::memset(m.b, 0, sizeof(m.b));
        Mem &mgr = mem[0], &invGroups = mem[1], &inv = mem[2], &items = mem[3], &itemGroups = mem[4], &item = mem[5], &def = mem[6], &box = mem[7];
        Put32(mgr, 0x77C8, 1), Put64(mgr, 0x77D0, At(invGroups));
        std::memset(invGroups.b, 0x80, 16);
        invGroups.b[0] = 0x11;
        Put32(invGroups, 16, 0xC0000003u), Put64(invGroups, 24, At(inv));
        Put32(inv, 0x0C, 0xD07C7F8Du), Put64(inv, 0x10, At(items));
        Put32(items, 0x60, 1), Put64(items, 0x68, At(itemGroups));
        std::memset(itemGroups.b, 0x80, 16);
        itemGroups.b[0] = 0x01;
        Put64(itemGroups, 16 + 16, At(item));
        Put32(item, 0x18, amount), Put64(item, 0x30, At(box)), Put64(item, 0x38, At(def));
        Put32(def, 0x08, trainer::HashName32("currency_cash")), Put32(def, 0x10, trainer::HashName32("currency"));
        Put32(box, 0x40, 0xD07C7F8Du);
    }
    std::uintptr_t Manager() { return At(mem[0]); }
    void Set(std::uint32_t amount) { Put32(mem[5], 0x18, amount); }
};
#endif

void TestCashGrant() {
    Fixture fx;
    struct Game {
        std::int64_t balance = 15000;
        std::vector<std::int64_t> grants;
        bool refuse = false;
        std::string problem;
    };
    auto game = std::make_shared<Game>();
    trainer::reward::Engine e;
    e.problem = [game] { return game->problem; };
    e.inventory = [] { return std::uintptr_t{0xABC000}; };
    e.balance = [game](std::uintptr_t inv, std::int64_t& out) {
        out = game->balance;
        return inv == 0xABC000;
    };
    e.grant = [game](std::uintptr_t, std::int64_t amount, std::uint32_t& transaction) {
        if (game->refuse) return false;
        game->grants.push_back(amount);
        transaction = 0x40u + static_cast<std::uint32_t>(game->grants.size());
        return true;
    };
    fx.t.SetRewardEngine(e);
    using Grants = std::vector<std::int64_t>;
    g_results[H("VI_GET_PLAYER_CHARACTER_HASH")] = {0x257E5BAC};
    // the trainer's own read of the carried cash is not there: the game's balance stands for it, and the request
    // is cut to what keeps it under the 20 000 $ cap
    fx.t.Find("player.grantamount")->i = 20000;
    CHECK(fx.t.Activate("player.grantcash"));
    CHECK(game->grants == Grants{5000});
    CHECK(LoggedPart("trainer: cash grant for Jason: game balance 15000, carried 15000 (not readable: the balance stands for it), cap 20000, 20000 asked"));
    CHECK(LoggedPart("trainer: cash grant batch 1: 5000 $ sent (transaction 0x00000041), waiting for the balance to read 20000"));
    fx.Frame(500);
    CHECK(game->grants.size() == 1);
    game->balance = 20000;
    fx.Frame();
    CHECK(fx.t.Status() == "Cash: +5000 $ confirmed (balance 15000 -> 20000).");
    // at the cap: nothing asked
    CHECK(fx.t.Activate("player.grantcash"));
    CHECK(game->grants.size() == 1 && fx.t.Status() == "Cash: Jason already carries 20000 $, the cap is 20000 $.");
    // batches of at most 100 000 $, each sent once the last one shows in the balance (the cap lifted for the test)
    fx.t.SetCashCap(10000000);
    game->balance = 0;
    fx.t.Find("player.grantamount")->i = 250000;
    CHECK(fx.t.Activate("player.grantcash"));
    CHECK(fx.t.Activate("player.grantcash"));  // one at a time
    CHECK(game->grants == (Grants{5000, 100000}) && fx.t.Status() == "Cash: the last grant is still waiting for the game.");
    fx.Frame();
    CHECK(game->grants.size() == 2);
    game->balance = 100000;
    fx.Frame();
    CHECK(game->grants == (Grants{5000, 100000, 100000}));
    game->balance = 200000;
    fx.Frame();
    CHECK(game->grants == (Grants{5000, 100000, 100000, 50000}));
    game->balance = 250000;
    fx.Frame();
    CHECK(fx.t.Status() == "Cash: +250000 $ confirmed (balance 0 -> 250000).");
    // the balance does not read what was asked within 10 s (here something else moved it): stopped, never sent again
    fx.t.Find("player.grantamount")->i = 1000;
    CHECK(fx.t.Activate("player.grantcash"));
    game->balance = 250500;
    fx.Frame(9000);
    CHECK(game->grants.size() == 5 && fx.t.Status() != "Cash: not confirmed after 10 s (balance 250500, 251000 expected); not sent again.");
    fx.Frame(1100);
    CHECK(fx.t.Status() == "Cash: not confirmed after 10 s (balance 250500, 251000 expected); not sent again.");
    fx.Frame(20000);
    CHECK(game->grants.size() == 5);
    // the character changes while it waits: stopped
    CHECK(fx.t.Activate("player.grantcash"));
    g_results[H("PLAYER_PED_ID")] = {0x5555, 0x6666};
    fx.Frame();
    CHECK(fx.t.Status() == "Cash: stopped (character or inventory changed); a request already sent may still complete.");
    g_results[H("PLAYER_PED_ID")] = {kPed.lo, kPed.hi};
    fx.Frame();
    // refused by the game: not tried again
    game->refuse = true;
    CHECK(fx.t.Activate("player.grantcash"));
    CHECK(fx.t.Status() == "Cash: the game refused the request; nothing sent again.");
    fx.Frame(11000);
    CHECK(game->grants.size() == 6);
    // a build without these functions, or a character other than Jason and Lucia: nothing asked
    game->refuse = false;
    game->problem = "this game build is not supported";
    CHECK(fx.t.Activate("player.grantcash"));
    CHECK(fx.t.Status() == "Cash: this game build is not supported.");
    game->problem.clear();
    g_results[H("VI_GET_PLAYER_CHARACTER_HASH")] = {0x1234};
    CHECK(fx.t.Activate("player.grantcash"));
    CHECK(fx.t.Status() == "Cash: play as Jason or Lucia." && game->grants.size() == 6);
#if defined(_MSC_VER)
    // the trainer's own read of the carried cash sets the room when it is there: 19 000 $ carried, whatever else the
    // game's balance counts, so 1 000 $ at most; the carried cash after is said, and so is cash above the cap
    FakeCarried carried(19000);
    fx.t.SetCashManager([&carried] { return carried.Manager(); });
    fx.t.SetCashCap(20000);
    g_results[H("VI_GET_PLAYER_CHARACTER_HASH")] = {0x257E5BAC};
    game->balance = 48609;
    fx.t.Find("player.grantamount")->i = 20000;
    CHECK(fx.t.Activate("player.grantcash"));
    CHECK(game->grants.back() == 1000 && LoggedPart("game balance 48609, carried 19000, cap 20000, 20000 asked"));
    game->balance = 49609;
    carried.Set(20000);
    fx.Frame();
    CHECK(fx.t.Status() == "Cash: +1000 $ confirmed (balance 48609 -> 49609), Jason carries 20000 $.");
    carried.Set(19500);
    fx.t.Find("player.grantamount")->i = 1000;
    CHECK(fx.t.Activate("player.grantcash"));
    CHECK(game->grants.back() == 500);
    game->balance = 50109;
    carried.Set(20500);
    fx.Frame();
    CHECK(fx.t.Status() == "Cash: +500 $ confirmed (balance 49609 -> 50109), Jason carries 20500 $, above the cap: the game took it.");
#endif
}

void TestStaminaMultipliers() {
    Fixture fx;
    g_results[H("_GET_PED_MAX_STAMINA")] = {F(0.0f)};  // not loaded yet
    g_results[H("_GET_STAMINA_DEPLETION_MULTIPLIER")] = {F(1.0f)};
    g_results[H("_GET_STAMINA_RECHARGE_MULTIPLIER")] = {F(0.8f)};
    g_results[H("DOES_ENTITY_EXIST")] = {1};
    fx.t.Find("player.staminause")->f = 0.0f;
    fx.t.Find("player.staminaregen")->f = 3.0f;
    CHECK(fx.t.Set("player.staminamult", true));
    CHECK(Count("_SET_STAMINA_DEPLETION_MULTIPLIER") == 0 && LoggedPart("stamina multipliers: not readable yet"));
    g_results[H("_GET_PED_MAX_STAMINA")] = {F(100.0f)};
    fx.Frame(800);
    CHECK(Last("_SET_STAMINA_DEPLETION_MULTIPLIER")->args == (Args{kPed.lo, kPed.hi, F(0.0f)}));
    CHECK(Last("_SET_STAMINA_RECHARGE_MULTIPLIER")->args == (Args{kPed.lo, kPed.hi, F(3.0f)}));
    CHECK(LoggedPart("trainer: stamina multipliers of this ped: use 1.00, recharge 0.80 (max stamina 100.0)"));
    fx.Frame(800);
    CHECK(Count("_SET_STAMINA_DEPLETION_MULTIPLIER") == 2 && Count("_SET_STAMINA_RECHARGE_MULTIPLIER") == 2);  // held
    // a switch to the other character: the first one gets its own back, the new one is read and set
    const shvi_entity_ref other{0x5555, 0x6666};
    g_results[H("PLAYER_PED_ID")] = {other.lo, other.hi};
    g_results[H("_GET_STAMINA_DEPLETION_MULTIPLIER")] = {F(1.5f)};
    fx.Frame(800);
    const auto use = ArgsOf("_SET_STAMINA_DEPLETION_MULTIPLIER"), recharge = ArgsOf("_SET_STAMINA_RECHARGE_MULTIPLIER");
    CHECK(use.size() == 4 && use[2] == (Args{kPed.lo, kPed.hi, F(1.0f)}) && use[3] == (Args{other.lo, other.hi, F(0.0f)}));
    CHECK(recharge.size() == 4 && recharge[2] == (Args{kPed.lo, kPed.hi, F(0.8f)}));
    // off: the ped's own values back, then nothing more
    CHECK(fx.t.Set("player.staminamult", false));
    CHECK(Last("_SET_STAMINA_DEPLETION_MULTIPLIER")->args == (Args{other.lo, other.hi, F(1.5f)}));
    CHECK(Last("_SET_STAMINA_RECHARGE_MULTIPLIER")->args == (Args{other.lo, other.hi, F(0.8f)}));
    const int n = Count("_SET_STAMINA_DEPLETION_MULTIPLIER");
    fx.Frame(2000);
    CHECK(Count("_SET_STAMINA_DEPLETION_MULTIPLIER") == n);
}

void TestVehicleRefuelTyresNitro() {
    Fixture fx;
    // refuel: in a vehicle only, to its whole capacity
    CHECK(fx.t.Activate("veh.refuel"));
    CHECK(Count("_0x27AF2B2CB362AC7B") == 0 && g_log.back() == "trainer: refuel: get in a vehicle first");
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    g_results[H("DOES_ENTITY_EXIST")] = {1};
    fx.Frame();
    CHECK(fx.t.Activate("veh.refuel"));
    CHECK(Last("_0x27AF2B2CB362AC7B")->args == (Args{kVeh.lo, kVeh.hi, F(1.0f)}));

    // keep fuel full: the same call on every interval in a vehicle, logged once for that vehicle, nothing once off
    auto fuelLogs = [] {
        int n = 0;
        for (const auto& l : g_log) n += l.rfind("trainer: keep fuel full: vehicle ", 0) == 0;
        return n;
    };
    const int calls = Count("_0x27AF2B2CB362AC7B");
    CHECK(fx.t.Set("veh.keepfuel", true));
    CHECK(Count("_0x27AF2B2CB362AC7B") == calls + 1 && fuelLogs() == 1);
    CHECK(Last("_0x27AF2B2CB362AC7B")->args == (Args{kVeh.lo, kVeh.hi, F(1.0f)}));
    fx.Frame(800);
    CHECK(Count("_0x27AF2B2CB362AC7B") == calls + 2 && fuelLogs() == 1);
    fx.Frame(100);
    CHECK(Count("_0x27AF2B2CB362AC7B") == calls + 2);  // not before the interval
    CHECK(fx.t.Set("veh.keepfuel", false));
    fx.Frame(800);
    CHECK(Count("_0x27AF2B2CB362AC7B") == calls + 2);
    // on again: logged again, and out of a vehicle it waits
    CHECK(fx.t.Set("veh.keepfuel", true));
    CHECK(Count("_0x27AF2B2CB362AC7B") == calls + 3 && fuelLogs() == 2);
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {0, 0};
    fx.Frame(800);
    CHECK(Count("_0x27AF2B2CB362AC7B") == calls + 3);
    CHECK(fx.t.Set("veh.keepfuel", false));
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    fx.Frame();

    // bulletproof tyres: the vehicle's own setting is read first and put back
    const char* kSet = "SET_VEHICLE_TYRES_CAN_BURST";
    g_results[H("GET_VEHICLE_TYRES_CAN_BURST")] = {1};
    CHECK(fx.t.Set("veh.bulletprooftyres", true));
    CHECK(Last(kSet)->args == (Args{kVeh.lo, kVeh.hi, 0}) && LoggedPart("bulletproof tyres on: could burst 1"));
    fx.Frame(800);
    CHECK(Count(kSet) == 2);  // held
    CHECK(fx.t.Set("veh.bulletprooftyres", false));
    CHECK(Last(kSet)->args == (Args{kVeh.lo, kVeh.hi, 1}));
    auto tyreLogs = [](const char* part) {
        int n = 0;
        for (const auto& l : g_log) n += l.find(part) != std::string::npos;
        return n;
    };
    // on foot the vehicle stays bulletproof (it is shot at from outside): held, nothing put back
    CHECK(fx.t.Set("veh.bulletprooftyres", true));
    const int offs = tyreLogs("bulletproof tyres off");
    g_results.erase(H("GET_VEHICLE_PED_IS_USING"));
    int sets = Count(kSet);
    fx.Frame(800);
    CHECK(Count(kSet) == sets + 1 && Last(kSet)->args == (Args{kVeh.lo, kVeh.hi, 0}) && tyreLogs("bulletproof tyres off") == offs);
    fx.Frame(800);
    CHECK(Count(kSet) == sets + 2);
    // another vehicle takes the hold: the first one gets its own setting back, the new one's is read first
    const shvi_entity_ref other{0x5555, 0x6666};
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {other.lo, other.hi};
    g_results[H("GET_VEHICLE_TYRES_CAN_BURST")] = {0};
    fx.Frame(800);
    auto set = ArgsOf(kSet);
    CHECK(set.size() >= 2 && set[set.size() - 2] == (Args{kVeh.lo, kVeh.hi, 1}) && set.back() == (Args{other.lo, other.hi, 0}));
    CHECK(LoggedPart("bulletproof tyres off on the previous vehicle: can burst 1 put back") &&
          LoggedPart("bulletproof tyres on: could burst 0"));
    // the held vehicle is gone while on foot: the hold drops, nothing is set on it
    g_results.erase(H("GET_VEHICLE_PED_IS_USING"));
    g_results[H("DOES_ENTITY_EXIST")] = {0};
    sets = Count(kSet);
    fx.Frame(800);
    CHECK(Count(kSet) == sets && LoggedPart("bulletproof tyres: the vehicle is gone, waiting for the next one"));
    g_results[H("DOES_ENTITY_EXIST")] = {1};
    fx.Frame(800);
    CHECK(fx.t.Set("veh.bulletprooftyres", false));
    CHECK(Count(kSet) == sets);  // nothing held, nothing to put back
    // tyres that could not burst stay that way when switched off
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    fx.Frame();
    CHECK(fx.t.Set("veh.bulletprooftyres", true) && fx.t.Set("veh.bulletprooftyres", false));
    CHECK(Last(kSet)->args == (Args{kVeh.lo, kVeh.hi, 0}) && LoggedPart("bulletproof tyres off: can burst 0 put back"));

    // nitro kit: the boost parts the fake vehicles have fitted
    std::map<std::uint64_t, std::uint32_t> parts;  // vehicle (low half) -> boost part
    bool readable = true, fits = true;
    fx.t.SetVehiclePart([&](const trainer::Ref& v, std::uint32_t category, std::uint32_t& part) {
        CHECK(category == 0xCF237743u);
        part = parts[v.lo];
        return readable;
    });
    g_hooks[H("_0xF8D9720AB9633C40")] = [&](const Args& a) {
        if (fits) parts[a[0]] = static_cast<std::uint32_t>(a[2]);
    };
    g_hooks[H("_0xBAF45734DD937C4E")] = [&](const Args& a) {
        if (fits && parts[a[0]] == static_cast<std::uint32_t>(a[2])) parts[a[0]] = 0;
    };
    const char *kFit = "_0xF8D9720AB9633C40", *kRemove = "_0xBAF45734DD937C4E", *kFill = "SET_NEXT_DESIRED_MOVE_STATE";
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    fx.Frame();
    parts[kVeh.lo] = 0x11112222;
    CHECK(fx.t.Set("veh.nitro", true));
    CHECK(ArgsOf(kRemove) == (std::vector<Args>{Args{kVeh.lo, kVeh.hi, 0x11112222}}));
    CHECK(ArgsOf(kFit) == (std::vector<Args>{Args{kVeh.lo, kVeh.hi, 0x587B20F4}}));
    CHECK(parts[kVeh.lo] == 0x587B20F4u && Last(kFill)->args == (Args{kVeh.lo, kVeh.hi, F(1.0f)}));
    CHECK(fx.t.Status() == "Nitro kit fitted: kept full while you drive this vehicle.");
    fx.Frame();
    fx.Frame();
    CHECK(Count(kFill) == 3 && Count(kFit) == 1);  // filled every frame, fitted once
    // off: the kit out and the original part back, confirmed by reading it
    CHECK(fx.t.Set("veh.nitro", false));
    CHECK(parts[kVeh.lo] == 0x11112222u && Last(kFit)->args[2] == 0x11112222u);
    fx.Frame(50);
    CHECK(!LoggedPart("trainer: nitro kit: part 0x11112222 confirmed back"));
    fx.Frame(100);
    CHECK(g_log.back() == "trainer: nitro kit: part 0x11112222 confirmed back");
    int fills = Count(kFill);
    fx.Frame();
    CHECK(Count(kFill) == fills);
    // leaving the vehicle puts the original back too; the switch stays on for the next vehicle
    CHECK(fx.t.Set("veh.nitro", true));
    CHECK(parts[kVeh.lo] == 0x587B20F4u);
    g_results.erase(H("GET_VEHICLE_PED_IS_USING"));
    fx.Frame();
    CHECK(parts[kVeh.lo] == 0x11112222u && LoggedPart("nitro kit off (left or changed vehicle)"));
    fx.Frame(200);
    CHECK(g_log.back() == "trainer: nitro kit: part 0x11112222 confirmed back" && fx.t.Find("veh.nitro")->on);
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    fx.Frame();
    CHECK(parts[kVeh.lo] == 0x587B20F4u);
    CHECK(fx.t.Set("veh.nitro", false));
    fx.Frame(200);
    // the game does not fit it: switched off after 5 s, the original asked back once, nothing asked again
    fits = false;
    const int fitsAsked = Count(kFit);
    fills = Count(kFill);
    CHECK(fx.t.Set("veh.nitro", true));
    CHECK(Count(kFit) == fitsAsked + 1 && Count(kFill) == fills);
    fx.Frame(3000);
    CHECK(fx.t.Find("veh.nitro")->on);
    fx.Frame(2100);
    CHECK(!fx.t.Find("veh.nitro")->on && fx.t.Status() == "Nitro kit: the part change was not confirmed; switched off. See the log.");
    CHECK(Count(kFit) == fitsAsked + 2 && Last(kFit)->args[2] == 0x11112222u);
    fx.Frame(200);
    CHECK(g_log.back() == "trainer: nitro kit: part 0x11112222 confirmed back");
    fx.Frame(6000);
    CHECK(Count(kFit) == fitsAsked + 2 && Count(kFill) == fills);
    // a vehicle that came with a kit: nothing removed and nothing put back
    fits = true;
    parts[kVeh.lo] = 0x587B20F4;
    const int removes = Count(kRemove), fitted = Count(kFit);
    CHECK(fx.t.Set("veh.nitro", true));
    CHECK(Count(kFill) == fills + 1);
    CHECK(fx.t.Set("veh.nitro", false));
    CHECK(Count(kRemove) == removes && Count(kFit) == fitted && g_log.back() == "trainer: nitro kit off (switched off): the vehicle came with one, left as it is");
    // parts that cannot be read (another build): nothing asked
    readable = false;
    parts[kVeh.lo] = 0x11112222;
    CHECK(fx.t.Set("veh.nitro", true));
    fx.Frame();
    CHECK(Count(kRemove) == removes && Count(kFit) == fitted && LoggedPart("boost part cannot be read"));
    CHECK(fx.t.Set("veh.nitro", false));
}

std::uint64_t Neg(std::int64_t v) { return static_cast<std::uint64_t>(v); }
std::vector<std::uint64_t> Cells(const shvi_entity_ref& r) { return {r.lo, r.hi}; }

// The car's tracker through the core's VI_VEHICLE_* functions: two presses in the same car, the count read back, and
// every error said in words.
void TestRemoveTracker() {
    Fixture fx;
    trainer::Feature* f = fx.t.Find("veh.removetracker");
    CHECK(f && f->available && f->experimental && fx.t.Usable(*f) && !f->checked);  // not tried in game
    CHECK(fx.t.Hint(*f).rfind("Experimental, not tried in game. ", 0) == 0 &&
          fx.t.Hint(*f).find("Back up your save") != std::string::npos);  // the risk note shows while experimental
    fx.t.SetScriptCall([] { return true; }, [](std::uint32_t, std::uint32_t, const std::uint64_t*, std::uint32_t, std::uint64_t*,
                                               std::uint32_t) { return SHVI_OK; });
    fx.t.Refresh();  // the older risk note is unchanged
    CHECK(fx.t.Hint(*fx.t.Find("veh.jasonpersonal")) == "Replacing Jason's vehicle can remove his previous car from the garage.");
    CHECK(fx.t.Activate("veh.removetracker"));  // on foot: nothing is asked of the core
    CHECK(Count("VI_VEHICLE_TRACKER_COUNT") == 0 && fx.t.Status() == "Get in the car first.");
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    fx.Frame();
    g_results[H("VI_VEHICLE_TRACKER_COUNT")] = {1};
    g_results[H("VI_VEHICLE_REMOVE_TRACKERS")] = {1};
    g_hooks[H("VI_VEHICLE_REMOVE_TRACKERS")] = [](const std::vector<std::uint64_t>&) { g_results[H("VI_VEHICLE_TRACKER_COUNT")] = {0}; };
    fx.t.Activate("veh.removetracker");  // first press: counts, asks again
    CHECK(Count("VI_VEHICLE_REMOVE_TRACKERS") == 0 && Last("VI_VEHICLE_TRACKER_COUNT")->args == Cells(kVeh));
    CHECK(fx.t.Status().rfind("1 tracker(s) on this car. Select Remove tracker again within 5 s", 0) == 0);
    fx.Frame(6000);
    fx.t.Activate("veh.removetracker");  // too late: asks again
    CHECK(Count("VI_VEHICLE_REMOVE_TRACKERS") == 0 && fx.t.Status().find("again within 5 s") != std::string::npos);
    fx.Frame(1000);
    fx.t.Activate("veh.removetracker");  // second press within 5 s: removes, then reads the count again
    CHECK(Count("VI_VEHICLE_REMOVE_TRACKERS") == 1 && Last("VI_VEHICLE_REMOVE_TRACKERS")->args == Cells(kVeh));
    CHECK(Logged("trainer: tracker: 1 before, removal returned 1, 0 after (read back)"));
    CHECK(fx.t.Status().rfind("Tracker removed (read back: none left).", 0) == 0);
    fx.t.Activate("veh.removetracker");
    CHECK(fx.t.Status() == "No tracker on this car." && Count("VI_VEHICLE_REMOVE_TRACKERS") == 1);
    // the second press must be in the same car
    g_results[H("VI_VEHICLE_TRACKER_COUNT")] = {2};
    fx.t.Activate("veh.removetracker");
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi + 1};
    fx.Frame();
    fx.t.Activate("veh.removetracker");
    CHECK(Count("VI_VEHICLE_REMOVE_TRACKERS") == 1 && fx.t.Status().rfind("2 tracker(s) on this car.", 0) == 0);
    // what the core answers is said, not hidden
    g_hooks.clear();
    g_results[H("VI_VEHICLE_TRACKER_COUNT")] = {Neg(-2)};
    fx.t.Activate("veh.removetracker");
    CHECK(fx.t.Status() == "Tracker: this is not a vehicle the game knows.");
    g_results[H("VI_VEHICLE_TRACKER_COUNT")] = {1};
    g_results[H("VI_VEHICLE_REMOVE_TRACKERS")] = {Neg(-6)};
    fx.t.Activate("veh.removetracker");
    fx.t.Activate("veh.removetracker");
    CHECK(fx.t.Status() == "Tracker not removed: the game kept the tracker." && Count("VI_VEHICLE_REMOVE_TRACKERS") == 2);
    CHECK(Logged("trainer: tracker: 1 before, removal returned -6, 1 after (read back)"));
    g_results[H("VI_VEHICLE_REMOVE_TRACKERS")] = {Neg(-9)};
    fx.t.Activate("veh.removetracker");
    fx.t.Activate("veh.removetracker");
    CHECK(fx.t.Status() == "Tracker not removed: an item that is not a known tracker fills the tracker slot; nothing was removed.");
    // a host without the core's function: greyed out, nothing called
    g_bound.erase(H("VI_VEHICLE_REMOVE_TRACKERS"));
    fx.t.Refresh();
    CHECK(!f->available && f->missing == "VI_VEHICLE_REMOVE_TRACKERS" && !fx.t.Activate(*f));
}

void TestTrackerList() {
    Fixture fx;
    g_results[H("VI_VEHICLE_ITEMS_LOG")] = {158};
    g_results[H("VI_VEHICLE_TRACKER_COUNT")] = {1};
    fx.t.Activate("veh.trackerlist");
    CHECK(Count("VI_VEHICLE_ITEMS_LOG") == 0 && fx.t.Status() == "Get in the car first.");
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    fx.Frame();
    fx.t.Activate("veh.trackerlist");
    CHECK(Last("VI_VEHICLE_ITEMS_LOG")->args == Cells(kVeh) && Count("VI_VEHICLE_REMOVE_TRACKERS") == 0);  // read only
    CHECK(fx.t.Status() == "158 items listed in shvi.log, 1 tracker(s).");
    g_results[H("VI_VEHICLE_ITEMS_LOG")] = {Neg(-1)};
    fx.t.Activate("veh.trackerlist");
    CHECK(fx.t.Status() == "Car items: not available in this game build.");
}

void TestPaint() {
    Fixture fx;
    trainer::Feature* apply = fx.t.Find("veh.paint");
    trainer::Feature* primary = fx.t.Find("veh.paintprimary");
    trainer::Feature* secondary = fx.t.Find("veh.paintsecondary");
    CHECK(apply->experimental && !apply->checked && fx.t.Hint(*apply).find("Back up your save") != std::string::npos);
    CHECK(primary->options.size() == 13 && primary->options[0] == "Unchanged" && secondary->options == primary->options);
    auto pick = [](trainer::Feature* f, const char* name) {
        for (std::size_t i = 0; i < f->options.size(); ++i)
            if (f->options[i] == name) f->i = static_cast<int>(i);
    };
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    fx.Frame();
    fx.t.Activate(*apply);
    CHECK(Count("VI_VEHICLE_SET_PAINT") == 0 && fx.t.Status() == "Pick a primary or a secondary colour first.");
    // the fake car keeps what is written
    std::uint64_t colours[2] = {0x1F1E1D, 0x2A241D};
    g_hooks[H("VI_VEHICLE_GET_PAINT")] = [&](const std::vector<std::uint64_t>& a) { g_results[H("VI_VEHICLE_GET_PAINT")] = {colours[a[2]]}; };
    g_hooks[H("VI_VEHICLE_SET_PAINT")] = [&](const std::vector<std::uint64_t>& a) { colours[a[2]] = a[3]; };
    g_results[H("VI_VEHICLE_SET_PAINT")] = {1};
    pick(primary, "Red");
    fx.t.Activate(*apply);
    CHECK(Count("VI_VEHICLE_SET_PAINT") == 1 && Last("VI_VEHICLE_SET_PAINT")->args == (std::vector<std::uint64_t>{kVeh.lo, kVeh.hi, 0, 0xB01010}));
    CHECK(Count("VI_VEHICLE_GET_PAINT") == 2 && colours[1] == 0x2A241D);  // before and after; the secondary untouched
    CHECK(Logged("trainer: paint primary Red 0xB01010: before 0x1F1E1D, set returned 1, read back 0xB01010"));
    CHECK(fx.t.Status().rfind("Paint written (read back).", 0) == 0);
    pick(primary, "Unchanged");
    pick(secondary, "White");
    fx.t.Activate(*apply);
    CHECK(Count("VI_VEHICLE_SET_PAINT") == 2 && Last("VI_VEHICLE_SET_PAINT")->args == (std::vector<std::uint64_t>{kVeh.lo, kVeh.hi, 1, 0xF2F2F2}));
    CHECK(colours[0] == 0xB01010 && colours[1] == 0xF2F2F2);
    // a refusal, or a read-back that differs, is said
    g_hooks.erase(H("VI_VEHICLE_SET_PAINT"));
    g_results[H("VI_VEHICLE_SET_PAINT")] = {Neg(-3)};
    pick(secondary, "Blue");
    fx.t.Activate(*apply);
    CHECK(fx.t.Status() == "Paint not applied: the game keeps no items or paint for this vehicle.");
    g_results[H("VI_VEHICLE_SET_PAINT")] = {1};
    fx.t.Activate(*apply);
    CHECK(fx.t.Status() == "Paint not applied: unexpected answer." && colours[1] == 0xF2F2F2);
    // on foot: nothing
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {};
    fx.Frame();
    const int sets = Count("VI_VEHICLE_SET_PAINT");
    fx.t.Activate(*apply);
    CHECK(Count("VI_VEHICLE_SET_PAINT") == sets && fx.t.Status() == "Get in the car first.");
}

// Explosive bullets and one-shot kills: only while the player shoots, on what the game says they aim at.
void TestShooting() {
    Fixture fx;
    trainer::Feature* one = fx.t.Find("weapon.oneshot");
    trainer::Feature* boom = fx.t.Find("weapon.explosive");
    CHECK(one->experimental && boom->experimental && !one->checked && !boom->checked);
    g_results[H("GET_PLAYER_INDEX")] = {7};
    CHECK(fx.t.Set("weapon.oneshot", true) && fx.t.Set("weapon.explosive", true));
    fx.Frame();  // not shooting: the aim is not asked
    CHECK(Count("IS_PED_SHOOTING") == 1 && Count("GET_ENTITY_PLAYER_IS_FREE_AIMING_AT") == 0);
    shvi_entity_ref aimed{0x5555, 0x6666};
    g_results[H("IS_PED_SHOOTING")] = {1};
    g_results[H("GET_ENTITY_PLAYER_IS_FREE_AIMING_AT")] = {1};
    g_hooks[H("GET_ENTITY_PLAYER_IS_FREE_AIMING_AT")] = [&](const std::vector<std::uint64_t>& a) {
        std::memcpy(reinterpret_cast<void*>(a[1]), &aimed, sizeof(aimed));  // the game writes the reference
    };
    g_results[H("IS_ENTITY_A_PED")] = {1};
    g_results[H("VI_PED_HAS_HEALTH_COMPONENT")] = {1};
    g_results[H("GET_ENTITY_COORDS")] = {PackXY(1.0f, 2.0f), F(3.0f)};
    fx.Frame();
    CHECK(Count("GET_ENTITY_PLAYER_IS_FREE_AIMING_AT") == 1 && Last("GET_ENTITY_PLAYER_IS_FREE_AIMING_AT")->args[0] == 7);  // once for both
    CHECK(Last("SET_ENTITY_HEALTH")->args == (std::vector<std::uint64_t>{0x5555, 0x6666, 0, kPed.lo, kPed.hi, 0, 0}));
    bool coordsOfTarget = false;  // the status line reads the player's coordinates too
    for (const auto& c : g_calls)
        coordsOfTarget = coordsOfTarget || (c.hash == H("GET_ENTITY_COORDS") && c.args == std::vector<std::uint64_t>{0x5555, 0x6666, 0});
    CHECK(coordsOfTarget);
    CHECK(Last("ADD_EXPLOSION")->args == (std::vector<std::uint64_t>{PackXY(1.0f, 2.0f), F(3.0f), 2, F(1.0f), 1, 0, F(0.5f)}));
    CHECK(Logged("trainer: one-shot kill: target 5555:6666") && Logged("trainer: explosive bullet: target 5555:6666"));
    g_results[H("IS_ENTITY_A_PED")] = {0};  // a car: no kill, still an explosion
    fx.Frame();
    CHECK(Count("SET_ENTITY_HEALTH") == 1 && Count("ADD_EXPLOSION") == 2);
    g_results[H("IS_ENTITY_A_PED")] = {1};  // a ped the game would fault on: no kill, still an explosion
    g_results[H("VI_PED_HAS_HEALTH_COMPONENT")] = {0};
    fx.Frame();
    CHECK(Count("SET_ENTITY_HEALTH") == 1 && Count("ADD_EXPLOSION") == 3);
    CHECK(Last("VI_PED_HAS_HEALTH_COMPONENT")->args == (std::vector<std::uint64_t>{0x5555, 0x6666}));
    aimed = kPed;  // never the player
    fx.Frame();
    CHECK(Count("SET_ENTITY_HEALTH") == 1 && Count("ADD_EXPLOSION") == 3);
    aimed = shvi_entity_ref{0, 0};  // nothing aimed at
    fx.Frame();
    CHECK(Count("ADD_EXPLOSION") == 3);
    CHECK(fx.t.Set("weapon.oneshot", false) && fx.t.Set("weapon.explosive", false));
    CHECK(Logged("trainer: one-shot kills off after 1 hit(s)") && Logged("trainer: explosive bullets off after 3 hit(s)"));
    const int asked = Count("IS_PED_SHOOTING");
    fx.Frame();
    CHECK(Count("IS_PED_SHOOTING") == asked);
}

void TestEnginePower() {
    Fixture fx;
    trainer::Feature* p = fx.t.Find("veh.power");
    CHECK(p->kind == trainer::Kind::Choice && p->options.size() == 6 && p->options[0] == "x1 (normal)" && p->options[5] == "x50");
    CHECK(p->experimental);
    p->i = 3;
    CHECK(fx.t.Activate(*p));
    fx.Frame();
    CHECK(Count("SET_VEHICLE_CHEAT_POWER_INCREASE") == 0);  // on foot
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    fx.Frame();
    fx.Frame();
    CHECK(Count("SET_VEHICLE_CHEAT_POWER_INCREASE") == 2);  // every frame
    CHECK(Last("SET_VEHICLE_CHEAT_POWER_INCREASE")->args == (std::vector<std::uint64_t>{kVeh.lo, kVeh.hi, F(10.0f)}));
    p->i = 0;
    fx.t.Activate(*p);  // back to x1: once, then not held
    CHECK(Count("SET_VEHICLE_CHEAT_POWER_INCREASE") == 3 && Last("SET_VEHICLE_CHEAT_POWER_INCREASE")->args[2] == F(1.0f));
    fx.Frame();
    CHECK(Count("SET_VEHICLE_CHEAT_POWER_INCREASE") == 3);
    CHECK(Logged("trainer: engine power x10, held every frame while you drive") && Logged("trainer: engine power x1"));
}

void TestRestrictedWeaponControls() {
    using trainer::HashName32;
    CHECK(HashName32("INPUT_OPEN_WHEEL_MENU") == 0xAC4BD4F1u && HashName32("INPUT_QUICK_EQUIP_ITEM") == 0x6070D032u);
    CHECK(HashName32("INPUT_AIM") == 0xF84FA74Fu && HashName32("INPUT_ATTACK") == 0x07CE1E61u);
    Fixture fx;
    trainer::Feature* f = fx.t.Find("weapon.allowinputs");
    CHECK(f->guess && f->experimental && fx.t.Usable(*f));
    CHECK(fx.t.Set("weapon.allowinputs", true));
    const int start = Count("ENABLE_CONTROL_ACTION");
    fx.Frame();
    CHECK(Count("ENABLE_CONTROL_ACTION") == start + 4);
    std::vector<const Call*> enables;
    for (const auto& c : g_calls)
        if (c.hash == H("ENABLE_CONTROL_ACTION")) enables.push_back(&c);
    std::set<std::uint64_t> actions;
    for (std::size_t i = enables.size() - 4; i < enables.size(); ++i) {
        CHECK(enables[i]->args.size() == 3 && enables[i]->args[0] == 0 && enables[i]->args[2] == 0);  // group 0, related ones left
        actions.insert(enables[i]->args[1]);
    }
    CHECK((actions == std::set<std::uint64_t>{0xAC4BD4F1u, 0x6070D032u, 0xF84FA74Fu, 0x07CE1E61u}));
    fx.now += 16;
    fx.t.Tick(true);  // the menu is open: it disables these itself
    CHECK(Count("ENABLE_CONTROL_ACTION") == start + 4 && fx.t.Context().menuOpen);
    fx.Frame();
    CHECK(Count("ENABLE_CONTROL_ACTION") == start + 8 && !fx.t.Context().menuOpen);
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};  // in a vehicle: left alone
    fx.Frame();
    CHECK(Count("ENABLE_CONTROL_ACTION") == start + 8);
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {};
    CHECK(fx.t.Set("weapon.allowinputs", false));
    fx.Frame();
    CHECK(Count("ENABLE_CONTROL_ACTION") == start + 8);
    g_bound.erase(H("ENABLE_CONTROL_ACTION"));
    fx.t.Refresh();
    CHECK(!f->available);
}

// Loadout search against a fake ped whose weapons each collection replaces (only the collections it knows).
void TestLoadoutSearch() {
    using trainer::kWeaponCollections;
    const std::uint32_t unarmed = 0x5595784Fu, klose = 0x5875B5DCu, bullhead = 0x9C7767FEu, searchlight = 0x9F8BDBF9u, vf5 = 0x9B877501u,
                        duke = 0x298D4E30u, flashlight = 0xEBA4BBDEu, detector = 0xD17E2826u, putter = 0x74FBF8D2u;
    std::set<std::uint64_t> held;
    std::map<std::uint64_t, std::set<std::uint64_t>> gives;
    auto install = [&] {
        g_hooks[H("_GIVE_WEAPON_COLLECTION_TO_PED")] = [&](const std::vector<std::uint64_t>& a) {
            if (auto it = gives.find(a[2]); it != gives.end()) held = it->second;
        };
        g_hooks[H("HAS_PED_GOT_WEAPON")] = [&](const std::vector<std::uint64_t>& a) {
            g_results[H("HAS_PED_GOT_WEAPON")] = {held.count(a[2]) ? 1u : 0u};
        };
    };
    auto run = [](Fixture& fx) {
        for (int i = 0; i < 40; ++i) fx.Frame(5000);
    };
    const std::uint64_t col1 = kWeaponCollections[1].hash, col2 = kWeaponCollections[2].hash, col3 = kWeaponCollections[3].hash,
                        col4 = kWeaponCollections[4].hash, col5 = kWeaponCollections[5].hash;
    // The largest loadout. The player starts with 6 listed weapons and collection 1 changes nothing: without a gain it
    // does not count. 4 gives 3 with 2 new ones; 5 also leaves 3 (a tie: the first one is kept) and is the last change.
    {
        Fixture fx;
        install();
        held = {unarmed, klose, bullhead, searchlight, vf5, duke, flashlight};
        gives = {{col2, {unarmed, klose, detector}}, {col3, {unarmed, klose, detector}}, {col4, {klose, bullhead, searchlight}},
                 {col5, {duke, flashlight, putter}}};
        trainer::Feature* best = fx.t.Find("weapon.bestcollection");
        CHECK(best->experimental && !best->checked);
        fx.t.Activate(*best);
        CHECK(fx.t.Status() == "Trying every loadout: this replaces your weapons.");
        fx.t.Activate(*best);
        CHECK(fx.t.Status().rfind("A loadout search is already running", 0) == 0);
        run(fx);
        int applied = 0;
        for (const auto& c : g_calls)
            if (c.hash == H("_GIVE_WEAPON_COLLECTION_TO_PED")) {
                ++applied;
                CHECK(c.args.size() == 4 && c.args[3] == 0x066532DDu && c.args[2] != 0x066532DDu);  // the type, never applied
            }
        CHECK(applied == static_cast<int>(std::size(kWeaponCollections)));  // each of the 30 once, then the best again
        CHECK(Last("_GIVE_WEAPON_COLLECTION_TO_PED")->args[2] == col4);
        CHECK(Logged("trainer: loadout 1 Default Loadout (0xAFEF2A99): 6 listed weapons, 0 gained, 0 lost"));
        CHECK(Logged("trainer: loadout 4 Fists or Knife (0x9D5558E1): 3 listed weapons, 2 gained, 1 lost"));
        CHECK(Logged("trainer: loadout 5 Mission Pistol (Unequipped) (0x34C4B39F): 3 listed weapons, 3 gained, 3 lost"));
        CHECK(Logged("trainer: Largest loadout with a new weapon: Fists or Knife (3 listed weapons), applied again."));
        const int calls = Count("_GIVE_WEAPON_COLLECTION_TO_PED");
        run(fx);
        CHECK(Count("_GIVE_WEAPON_COLLECTION_TO_PED") == calls);  // over
    }
    // One weapon: the search stops at the first loadout that gives it.
    {
        Fixture fx;
        install();
        held = {unarmed, klose};
        gives = {{col1, {unarmed}}, {col3, {unarmed, bullhead}}};
        trainer::Feature* equip = fx.t.Find("weapon.equip");
        equip->i = 1;  // Klose K17: already there
        fx.t.Activate("weapon.findcollection");
        CHECK(fx.t.Status() == "You already have Klose K17: no search needed." && Count("_GIVE_WEAPON_COLLECTION_TO_PED") == 0);
        equip->i = 0;  // Unarmed: nothing to look for
        fx.t.Activate("weapon.findcollection");
        CHECK(fx.t.Status() == "You already have Unarmed: no search needed.");
        equip->i = 2;
        fx.t.Activate("weapon.findcollection");
        CHECK(fx.t.Status() == "Looking for a loadout with Arras Bullhead: this replaces your weapons.");
        run(fx);
        CHECK(Count("_GIVE_WEAPON_COLLECTION_TO_PED") == 3 && Last("_GIVE_WEAPON_COLLECTION_TO_PED")->args[2] == col3);
        CHECK(Logged("trainer: Arras Bullhead found in the loadout Police Officer."));
        // not in any loadout: the largest one with a gain is applied at the end
        held = {unarmed};
        gives = {{col2, {klose}}, {col5, {unarmed, duke}}};
        fx.t.Activate("weapon.findcollection");
        run(fx);
        CHECK(Last("_GIVE_WEAPON_COLLECTION_TO_PED")->args[2] == col2);
        CHECK(Logged("trainer: Arras Bullhead not found. Largest loadout with a new weapon: Mission Pistol (1 listed weapons), applied again."));
        CHECK(Logged("trainer: loadout search: no loadout gave Arras Bullhead"));
    }
    // Stopped from the menu, by a loadout picked by hand, or when the player changes.
    {
        Fixture fx;
        install();
        held = {unarmed};
        gives.clear();
        fx.t.Activate("weapon.cancelcollection");
        CHECK(fx.t.Status() == "No loadout search is running.");
        fx.t.Activate("weapon.bestcollection");
        fx.Frame(5000);
        fx.Frame(5000);
        CHECK(Count("_GIVE_WEAPON_COLLECTION_TO_PED") == 2);
        fx.t.Activate("weapon.cancelcollection");
        CHECK(fx.t.Status() == "Loadout search stopped: the loadout applied last is kept.");
        run(fx);
        CHECK(Count("_GIVE_WEAPON_COLLECTION_TO_PED") == 2);
        fx.t.Activate("weapon.bestcollection");
        fx.Frame(5000);
        fx.t.Find("weapon.collection")->i = 2;
        fx.t.Activate("weapon.collection");
        CHECK(Logged("trainer: Loadout search stopped: a loadout was picked by hand."));
        CHECK(Count("_GIVE_WEAPON_COLLECTION_TO_PED") == 4 && Last("_GIVE_WEAPON_COLLECTION_TO_PED")->args[2] == col2);
        run(fx);
        CHECK(Count("_GIVE_WEAPON_COLLECTION_TO_PED") == 4);
        fx.t.Activate("weapon.bestcollection");
        fx.Frame(5000);
        g_results[H("PLAYER_PED_ID")] = {kPed.lo + 1, kPed.hi};  // another character
        fx.Frame(5000);
        CHECK(fx.t.Status() == "Loadout search stopped: the player or the game's natives changed." && Count("_GIVE_WEAPON_COLLECTION_TO_PED") == 5);
    }
}

void TestReadableLabels() {
    Fixture fx;
    const trainer::Feature* equip = fx.t.Find("weapon.equip");
    const trainer::Feature* col = fx.t.Find("weapon.collection");
    CHECK(equip->options.size() == std::size(trainer::kWeapons) && col->options.size() == std::size(trainer::kWeaponCollections));
    CHECK(equip->options[0] == "Unarmed" && equip->options[1] == "Klose K17" && equip->options.back() == "Goodwin LMG 6");
    CHECK(col->options[0] == "Loadout (type)" && col->options[1] == "Default Loadout");
    for (std::size_t i = 0; i < std::size(trainer::kWeapons); ++i)  // unresolved hashes keep their hex
        if (trainer::kWeapons[i].hash == 0x6AF53031u) CHECK(equip->options[i] == "0x6AF53031");
    // every label names an entry of its table
    for (const auto& l : trainer::kWeaponLabels) {
        bool found = false;
        for (const auto& w : trainer::kWeapons) found = found || w.hash == l.hash;
        CHECK(found);
    }
    for (const auto& l : trainer::kCollectionLabels) {
        bool found = false;
        for (const auto& c : trainer::kWeaponCollections) found = found || c.hash == l.hash;
        CHECK(found);
    }
}

// ------------------------------------------------------------------ hooks in the core (KillianG's gta6-mod-sdk)
// The row's badge, from the page of a category.
std::string BadgeOf(trainer::Trainer& t, const char* page, const char* label) {
    shvi::ui::Menu menu("FRO TRAINER");
    t.BuildMenu(menu);
    for (const auto& it : menu.Root().Items())
        if (it.label == page && it.page)
            for (const auto& row : it.page->Items())
                if (row.label == label) return row.Badge();
    return "(no row)";
}

void TestCoreHookFeatures() {
    Fixture fx;
    for (const char* id : {"weapon.jamothers", "weapon.ammolock", "player.damageblock"}) {
        const trainer::Feature* f = fx.t.Find(id);
        CHECK(f && f->kind == trainer::Kind::Toggle && f->available && f->experimental && !f->checked && !f->risk);
    }
    auto section = [&](trainer::Category cat, const std::string& id) {
        std::string head;
        for (const auto& e : fx.t.Ordered(cat)) {
            if (e.first) head = e.first;
            if (e.second->id == id) return head;
        }
        return std::string("(not listed)");
    };
    CHECK(section(trainer::Category::Player, "player.damageblock") == "Health");
    CHECK(section(trainer::Category::Weapons, "weapon.ammolock") == "Ammo" && section(trainer::Category::Weapons, "weapon.jamothers") == "Ammo");
    CHECK(BadgeOf(fx.t, "Weapons", "Jam everyone else's guns") == "EXP");  // off: the usual badge

    // Jam their guns: on, then told again every frame (the core reads the player's ped object again).
    const std::uint64_t counts = (std::uint64_t{3} << 32) | 40;
    g_results[H("VI_SET_JAM_OTHER_GUNS")] = {1};
    g_results[H("VI_GET_JAM_OTHER_GUNS_COUNTS")] = {counts};
    CHECK(fx.t.Set("weapon.jamothers", true));
    CHECK(Count("VI_SET_JAM_OTHER_GUNS") == 1 && Last("VI_SET_JAM_OTHER_GUNS")->args == Args{1});
    CHECK(LoggedPart("Jam their guns: every other gun runs dry"));
    CHECK(BadgeOf(fx.t, "Weapons", "Jam everyone else's guns") == "0/0");
    fx.Frame();
    fx.Frame();
    CHECK(Count("VI_SET_JAM_OTHER_GUNS") == 3 && Last("VI_SET_JAM_OTHER_GUNS")->args == Args{1});
    CHECK(Count("VI_GET_JAM_OTHER_GUNS_COUNTS") == 0);  // read once a second
    fx.Frame(1000);
    CHECK(Count("VI_GET_JAM_OTHER_GUNS_COUNTS") == 1 && BadgeOf(fx.t, "Weapons", "Jam everyone else's guns") == "3/40");
    CHECK(!LoggedPart("trainer: jam their guns: "));  // logged every ten seconds
    fx.Frame(10000);
    CHECK(g_log.back() == "trainer: jam their guns: 3 of 40 ammo writes emptied");
    std::size_t logs = g_log.size();
    fx.Frame(10000);
    CHECK(g_log.size() == logs);  // unchanged counts: not logged again
    g_results[H("VI_GET_JAM_OTHER_GUNS_COUNTS")] = {(std::uint64_t{5} << 32) | 60};
    CHECK(fx.t.Set("weapon.jamothers", false));
    CHECK(Last("VI_SET_JAM_OTHER_GUNS")->args == Args{0});
    CHECK(g_log.back() == "trainer: jam their guns off: 5 of 60 ammo writes emptied");
    CHECK(BadgeOf(fx.t, "Weapons", "Jam everyone else's guns") == "EXP");
    int sets = Count("VI_SET_JAM_OTHER_GUNS"), reads = Count("VI_GET_JAM_OTHER_GUNS_COUNTS");
    fx.Frame(2000);
    CHECK(Count("VI_SET_JAM_OTHER_GUNS") == sets && Count("VI_GET_JAM_OTHER_GUNS_COUNTS") == reads);  // off: left alone

    // God mode through the damage hook: told once, not every frame; its counts as blocked/seen.
    g_results[H("VI_SET_PLAYER_DAMAGE_BLOCK")] = {1};
    g_results[H("VI_GET_PLAYER_DAMAGE_BLOCK_COUNTS")] = {(std::uint64_t{2} << 32) | 9};
    CHECK(fx.t.Set("player.damageblock", true));
    fx.Frame();
    fx.Frame(1000);
    CHECK(Count("VI_SET_PLAYER_DAMAGE_BLOCK") == 1 && BadgeOf(fx.t, "Player", "God mode (drops damage to you)") == "2/9");
    CHECK(fx.t.Status().find("a vehicle you are in can still be damaged") != std::string::npos);
    // locked since (experimental features switched off): the core is told off; allowed again: on again
    fx.t.settings.allowExperimental = false;
    fx.Frame();
    CHECK(Count("VI_SET_PLAYER_DAMAGE_BLOCK") == 2 && Last("VI_SET_PLAYER_DAMAGE_BLOCK")->args == Args{0});
    CHECK(g_log.back() == "trainer: god mode (damage hook) off: 2 of 9 damage events blocked");
    fx.t.settings.allowExperimental = true;
    fx.Frame();
    CHECK(Count("VI_SET_PLAYER_DAMAGE_BLOCK") == 3 && Last("VI_SET_PLAYER_DAMAGE_BLOCK")->args == Args{1});
    CHECK(fx.t.Set("player.damageblock", false) && Last("VI_SET_PLAYER_DAMAGE_BLOCK")->args == Args{0});

    // Unlimited ammo: a switch-on the core refuses (its hook could not be enabled) turns the feature off, once.
    g_results[H("VI_SET_PLAYER_AMMO_LOCK")] = {0};
    fx.t.Set("weapon.ammolock", true);
    CHECK(!fx.t.Find("weapon.ammolock")->on && Count("VI_SET_PLAYER_AMMO_LOCK") == 1);
    CHECK(fx.t.Status() == "Unlimited ammo, clip and reserve: the game's hook could not be switched on (see shvi.log)");
    fx.Frame();
    CHECK(Count("VI_SET_PLAYER_AMMO_LOCK") == 1 && Count("VI_GET_PLAYER_AMMO_LOCK_COUNTS") == 0);
    g_results[H("VI_SET_PLAYER_AMMO_LOCK")] = {1};
    CHECK(fx.t.Set("weapon.ammolock", true) && fx.t.Find("weapon.ammolock")->on);
    CHECK(fx.t.Set("weapon.ammolock", false) && Last("VI_SET_PLAYER_AMMO_LOCK")->args == Args{0});

    // Not bound (the game's code differs from this build): greyed out, with the reason, and never called.
    g_bound.erase(H("VI_SET_JAM_OTHER_GUNS"));
    fx.t.Refresh();
    trainer::Feature* jam = fx.t.Find("weapon.jamothers");
    CHECK(!jam->available && jam->missing == "VI_SET_JAM_OTHER_GUNS" && fx.t.Hint(*jam) == "Needs VI_SET_JAM_OTHER_GUNS");
    sets = Count("VI_SET_JAM_OTHER_GUNS");
    jam->on = true;
    CHECK(!fx.t.Activate(*jam) && !jam->on);
    fx.Frame();
    CHECK(Count("VI_SET_JAM_OTHER_GUNS") == sets);
}

}  // namespace

// FRO Trainer updates against a fake GitHub: check, install with SHA-256 checks, roll back on a failure.
namespace upd {
std::string ReadFile(const std::filesystem::path& p) {
    std::string out;
    fro::ReadWhole(p.string(), out);
    return out;
}
int CountOld(const std::filesystem::path& dir) {
    int n = 0;
    for (const auto& e : std::filesystem::directory_iterator(dir)) n += e.path().filename().string().find(".old-") != std::string::npos;
    return n;
}
}  // namespace upd

void TestUpdater() {
    namespace fs = std::filesystem;
    CHECK(fro::Sha256Hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(fro::Newer(fro::ParseVersion("v0.2.0"), fro::ParseVersion("0.1.0")));
    CHECK(!fro::Newer(fro::ParseVersion("v0.1.0"), fro::ParseVersion("0.1.0")));
    CHECK(fro::Newer(fro::ParseVersion("v1.0"), fro::ParseVersion("0.9.9")) && fro::ParseVersion("v1.0").ok);
    CHECK(!fro::ParseVersion("latest").ok);

    const std::string newTrainer = "MZ new trainer", newCore = "MZ new core";
    const std::string base = "https://github.com/fraustiz/fro-trainer/releases/download/v0.2.0/";
    auto release = [&](const std::string& coreSha) {
        return std::string("{\"tag_name\": \"v0.2.0\", \"name\": \"FRO Trainer 0.2.0\", \"assets\": [") +
               "{\"name\":\"trainer.asi\",\"uploader\":{\"login\":\"fraustiz\"},\"digest\":\"sha256:" + fro::Sha256Hex(newTrainer) +
               "\",\"browser_download_url\":\"" + base + "trainer.asi\"}," +
               "{\"name\":\"shvi_core.dll\",\"digest\":\"sha256:" + coreSha + "\",\"browser_download_url\":\"" + base + "shvi_core.dll\"}," +
               "{\"name\":\"evil.dll\",\"digest\":null,\"browser_download_url\":\"https://example.com/evil.dll\"}" +
               "], \"body\": \"Notes with \\\"quotes\\\"\"}";
    };
    const fro::Release r = fro::ParseRelease(release(fro::Sha256Hex(newCore)));
    CHECK(r.tag == "v0.2.0" && r.assets.size() == 2);  // the foreign URL is dropped
    CHECK(r.Find("trainer.asi") && r.Find("trainer.asi")->sha256 == fro::Sha256Hex(newTrainer));
    CHECK(r.Find("shvi_core.dll") && r.Find("shvi_core.dll")->url == base + "shvi_core.dll" && !r.Find("evil.dll"));

    const fs::path dir = fs::temp_directory_path() / "fro_update_test";
    std::error_code ec;
    const fs::path trainerPath = dir / "plugins" / "trainer.asi", corePath = dir / "shvi_core.dll";
    auto reset = [&] {
        fs::remove_all(dir, ec);
        fs::create_directories(dir / "plugins");
        fro::WriteWhole(trainerPath.string(), "MZ old trainer");
        fro::WriteWhole(corePath.string(), "MZ old core");
    };
    std::map<std::string, std::pair<int, std::string>> web;  // url -> status, body
    int fetches = 0;
    fro::Fetch fetch = [&](const std::string& url, std::string& body, int& status, std::string& err) {
        ++fetches;
        auto it = web.find(url);
        status = it == web.end() ? 0 : it->second.first;
        body = it == web.end() ? std::string() : it->second.second;
        err = status ? "HTTP " + std::to_string(status) : "no answer";
        return status == 200;
    };
    std::vector<std::string> logs;
    auto log = [&](const std::string& m) { logs.push_back(m); };
    const std::vector<fro::Updater::Target> targets = {{"trainer.asi", trainerPath.string()}, {"shvi_core.dll", corePath.string()}};
    web[fro::kLatestUrl] = {200, release(fro::Sha256Hex(newCore))};
    web[base + "trainer.asi"] = {200, newTrainer};
    web[base + "shvi_core.dll"] = {200, newCore};

    // a newer release: check, then install both files; the running ones are moved aside
    reset();
    {
        fro::Updater u("0.1.0", targets, log, fetch, fro::Sha256Hex, false);
        CHECK(u.GetState() == fro::Updater::State::Idle && u.Badge() == "v0.1.0");
        u.Select();
        CHECK(u.GetState() == fro::Updater::State::Available && u.Badge() == "NEW v0.2.0");
        u.Select();
        CHECK(u.GetState() == fro::Updater::State::Installed && u.Badge().find("RESTART") != std::string::npos);
        CHECK(upd::ReadFile(trainerPath) == newTrainer && upd::ReadFile(corePath) == newCore);
        CHECK(upd::CountOld(dir / "plugins") == 1 && upd::CountOld(dir) == 1);
        CHECK(!fs::exists(trainerPath.string() + ".new"));
        const int before = fetches;
        u.Select();  // installed: Enter does nothing more
        CHECK(fetches == before);
        u.CleanOld();  // at the next start
        CHECK(upd::CountOld(dir / "plugins") == 0 && upd::CountOld(dir) == 0);
    }
    // the core's download does not match GitHub's SHA-256: nothing is replaced
    reset();
    web[fro::kLatestUrl] = {200, release(fro::Sha256Hex("something else"))};
    {
        fro::Updater u("0.1.0", targets, log, fetch, fro::Sha256Hex, false);
        u.Check();
        u.Install();
        CHECK(u.GetState() == fro::Updater::State::Failed && u.Error().find("SHA-256") != std::string::npos);
        CHECK(upd::ReadFile(trainerPath) == "MZ old trainer" && upd::ReadFile(corePath) == "MZ old core");
        CHECK(upd::CountOld(dir / "plugins") == 0 && upd::CountOld(dir) == 0);
    }
    // the second file cannot be written: the first swap is undone
    reset();
    web[fro::kLatestUrl] = {200, release(fro::Sha256Hex(newCore))};
    {
        const std::vector<fro::Updater::Target> broken = {{"trainer.asi", trainerPath.string()},
                                                          {"shvi_core.dll", (dir / "missing" / "shvi_core.dll").string()}};
        fro::Updater u("0.1.0", broken, log, fetch, fro::Sha256Hex, false);
        u.Check();
        u.Install();
        CHECK(u.GetState() == fro::Updater::State::Failed && u.Error().find("cannot write") != std::string::npos);
        CHECK(upd::ReadFile(trainerPath) == "MZ old trainer" && upd::CountOld(dir / "plugins") == 0);
    }
    // not a Windows module
    reset();
    web[base + "trainer.asi"] = {200, "<html>"};
    {
        fro::Updater u("0.1.0", targets, log, fetch, fro::Sha256Hex, false);
        u.Check();
        u.Install();
        CHECK(u.GetState() == fro::Updater::State::Failed && upd::ReadFile(trainerPath) == "MZ old trainer");
    }
    // already the latest, no release yet, no network
    {
        fro::Updater same("0.2.0", targets, log, fetch, fro::Sha256Hex, false);
        same.Check();
        CHECK(same.GetState() == fro::Updater::State::UpToDate && same.Badge().find("UP TO DATE") != std::string::npos);
        same.Install();  // nothing to install
        CHECK(same.GetState() == fro::Updater::State::UpToDate);
        web[fro::kLatestUrl] = {404, "{\"message\":\"Not Found\"}"};
        fro::Updater none("0.1.0", targets, log, fetch, fro::Sha256Hex, false);
        none.Check();
        CHECK(none.GetState() == fro::Updater::State::NoRelease);
        web.erase(fro::kLatestUrl);
        fro::Updater offline("0.1.0", targets, log, fetch, fro::Sha256Hex, false);
        offline.Select();
        CHECK(offline.GetState() == fro::Updater::State::Failed && offline.Badge() == "FAILED");
    }
    fs::remove_all(dir, ec);
}


// Misc > Tools > Console: opens the core's native console through its binding.
void TestConsoleRow() {
    Fixture fx;
    const trainer::Feature* f = fx.t.Find("misc.console");
    CHECK(f && f->cat == trainer::Category::Misc && f->kind == trainer::Kind::Action && f->label == "Console");
    CHECK(f && f->available && !f->experimental && fx.t.Usable(*f));
    std::string head;
    bool listed = false;
    for (const auto& e : fx.t.Ordered(trainer::Category::Misc)) {
        if (e.first) head = e.first;
        if (e.second->id == "misc.console") listed = head == "Tools";
    }
    CHECK(listed);
    CHECK(fx.t.Hint(*f).find("key left of 1") != std::string::npos);
    g_results[H("VI_CONSOLE_OPEN")] = {1};
    CHECK(fx.t.Activate("misc.console") && Count("VI_CONSOLE_OPEN") == 1 && Last("VI_CONSOLE_OPEN")->args.empty());
    g_results[H("VI_CONSOLE_OPEN")] = {0};  // the core says no (plugins paused): logged, nothing else
    CHECK(fx.t.Activate("misc.console") && Count("VI_CONSOLE_OPEN") == 2 && Logged("trainer: the console cannot open right now"));
    // In the menu: a Misc row that runs it.
    shvi::ui::Menu menu("FRO TRAINER");
    fx.t.BuildMenu(menu);
    const shvi::ui::Page* misc = nullptr;
    for (const auto& it : menu.Root().Items())
        if (it.label == "Misc") misc = it.page;
    bool row = false;
    if (misc)
        for (const auto& it : misc->Items()) row = row || it.label == "Console";
    CHECK(misc && row);
    // A core without the console (or without the binding): the row is greyed out and calls nothing.
    g_bound.erase(H("VI_CONSOLE_OPEN"));
    fx.t.Refresh();
    f = fx.t.Find("misc.console");
    CHECK(!f->available && f->missing == "VI_CONSOLE_OPEN" && fx.t.Hint(*f) == "Needs VI_CONSOLE_OPEN");
    CHECK(!fx.t.Activate("misc.console") && Count("VI_CONSOLE_OPEN") == 2);
}

// Hot reload: before the core unloads the plugin, every toggle that is on applies its off value once.
void TestSwitchAllOffBeforeUnload() {
    Fixture fx;
    g_results[H("VI_SET_JAM_OTHER_GUNS")] = {1};  // the core's hook switched on
    CHECK(fx.t.Set("player.god", true) && fx.t.Set("weapon.jamothers", true));
    CHECK(fx.t.Find("weapon.jamothers")->on);
    const int invincible = Count("SET_ENTITY_INVINCIBLE"), jam = Count("VI_SET_JAM_OTHER_GUNS");
    CHECK(fx.t.SwitchAllOff() == 2);
    CHECK(!fx.t.Find("player.god")->on && !fx.t.Find("weapon.jamothers")->on);
    CHECK(Count("SET_ENTITY_INVINCIBLE") == invincible + 1 && Last("SET_ENTITY_INVINCIBLE")->args[2] == 0);
    CHECK(Count("VI_SET_JAM_OTHER_GUNS") == jam + 1 && Last("VI_SET_JAM_OTHER_GUNS")->args == std::vector<std::uint64_t>{0});
    CHECK(fx.t.SwitchAllOff() == 0);  // nothing left on: nothing called
    CHECK(Count("SET_ENTITY_INVINCIBLE") == invincible + 1);
}

int main() {
    TestUpdater();
    TestMetaTable();
    TestEveryNeedIsANamedNative();
    TestNothingBoundMeansNothingCalled();
    TestMissingNativeDisablesOnlyItsFeatures();
    TestExperimentalGate();
    TestGodModeCellsAndReapply();
    TestHeal();
    TestNeverWanted();
    TestVehicleFeaturesNeedAVehicle();
    TestTeleportMovesTheVehicleWhenDriving();
    TestWaypoint();
    TestTimeAndWeather();
    TestWorldUsesNearbyEntitiesOnly();
    TestNearbyPedsOnlyThoseThatTakeIt();
    TestCashFindsJasonsCarriedItem();
    TestMenuBuilds();
    TestMenuSizeIsKept();
    TestFirstPerson();
    TestFirstPersonEntry();
    TestVehicleCatalogPages();
    TestStatusLine();
    TestJasonVehicleRegistration();
    TestSetWantedAndVitals();
    TestAsyncFeaturesAreBlocked();
    TestSpawnThroughScriptWrappers();
    TestExperimentalVehicleUsesScriptAndPinOnly();
    TestGta6masterPortsAreMarked();
    TestAttributes();
    TestCriminalRecord();
    TestRelationship();
    TestCashGrant();
    TestStaminaMultipliers();
    TestVehicleRefuelTyresNitro();
    TestRemoveTracker();
    TestTrackerList();
    TestPaint();
    TestShooting();
    TestEnginePower();
    TestRestrictedWeaponControls();
    TestLoadoutSearch();
    TestReadableLabels();
    TestCoreHookFeatures();
    TestConsoleRow();
    TestSwitchAllOffBeforeUnload();
    std::printf("trainer tests: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
