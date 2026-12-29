#include <functional>
#include <atomic>
#include <thread>
#include <chrono>
// Trainer logic against a fake host: which natives each feature calls, with which cells, and that
// nothing is called when the native table does not bind what a feature needs.
#include "../samples/trainer/trainer.hpp"
#include "../samples/trainer/theme_decor.hpp"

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

std::uint64_t H(const char* n) { return shvi::sdk::EngineHash(n); }
void Init(std::uint64_t h) { g_hash = h; g_args.clear(); }
void Push(std::uint64_t v) { g_args.push_back(v); }
// A test's own answer to a call, after g_results (it may write through pointer arguments and set g_ret).
std::function<void(std::uint64_t, const std::vector<std::uint64_t>&)> g_onCall;
std::uint64_t* CallFn() {
    g_calls.push_back({g_hash, g_args});
    std::memset(g_ret, 0, sizeof(g_ret));
    if (auto it = g_results.find(g_hash); it != g_results.end())
        for (std::size_t i = 0; i < it->second.size() && i < 4; ++i) g_ret[i] = it->second[i];
    if (g_onCall) g_onCall(g_hash, g_args);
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

void Reset(bool bindAll) {
    g_calls.clear();
    g_results.clear();
    g_bound.clear();
    g_log.clear();
    g_vehicles.clear();
    g_peds.clear();
    g_onCall = nullptr;
    g_results[H("PLAYER_PED_ID")] = {kPed.lo, kPed.hi};
    if (bindAll)
        for (const auto& m : trainer::kNativeMeta) g_bound.insert(H(m.name));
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
    trainer::Feature* refill = fx.t.Find("player.ability");  // a guide-only name
    CHECK(refill->available && refill->experimental && !fx.t.Usable(*refill));
    CHECK(fx.t.Label(*refill).rfind("[locked] ", 0) == 0);
    CHECK(!fx.t.Activate(*refill) && Count("_SPECIAL_ABILITY_SET_ACTIVATE") == 0);
    // a guide-only name that worked in the 2026-12-04 play test is no longer experimental
    CHECK(!fx.t.Find("weapon.refill")->experimental && fx.t.Usable(*fx.t.Find("weapon.refill")));
    trainer::Feature* god = fx.t.Find("player.god");  // behaviour-checked
    CHECK(!god->experimental && fx.t.Usable(*god));
    trainer::Feature* proofs = fx.t.Find("player.proofs");  // corroborated name, guessed argument
    CHECK(proofs->experimental);
    fx.t.settings.allowExperimental = true;
    CHECK(fx.t.Activate(*refill) && Count("_SPECIAL_ABILITY_SET_ACTIVATE") == 1);
    CHECK(fx.t.Label(*refill) == refill->label);  // experimental rows that are on show no badge (2026-12-12)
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
    for (const auto& it : settings->Items()) hasSwitch = hasSwitch || it.flag == &fx.t.settings.allowExperimental;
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
    // mine: owned, not stolen, no police for it, alarm off; and again every second while driving it
    fx.t.Activate("veh.own");
    CHECK(Last("SET_VEHICLE_INFLUENCES_WANTED_LEVEL")->args == (std::vector<std::uint64_t>{kVeh.lo, kVeh.hi, 0}));
    CHECK(Last("SET_VEHICLE_IS_STOLEN")->args == (std::vector<std::uint64_t>{kVeh.lo, kVeh.hi, 0}));
    CHECK(Count("SET_VEHICLE_ALARM") == 1);
    fx.Frame(1100);
    CHECK(Count("SET_VEHICLE_INFLUENCES_WANTED_LEVEL") == 2);
    fx.Frame(100);
    CHECK(Count("SET_VEHICLE_INFLUENCES_WANTED_LEVEL") == 2);
    // nothing spawned yet: nothing to delete
    fx.t.DeleteLastSpawned();
    CHECK(fx.t.Status() == "No spawned vehicle to delete");
    CHECK(Count("DELETE_VEHICLE") == 0);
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

// The engine teleport takes the car along: its "keep vehicle" flag is on only in a car, and the heading is the car's.
void TestEngineTeleportKeepsTheCar() {
    Fixture fx;
    g_results[H("IS_WAYPOINT_ACTIVE")] = {1};
    g_results[H("_GET_WAYPOINT_COORDS")] = {PackXY(100.0f, -200.0f), F(0.0f)};
    g_results[H("GET_ENTITY_COORDS")] = {PackXY(1.0f, 2.0f), F(44.0f)};
    g_results[H("GET_PLAYER_INDEX")] = {7};
    fx.t.Activate("tp.waypoint");
    const Call* e = Last("START_PLAYER_TELEPORT");
    CHECK(e && e->args.size() == 10 && e->args[4] == 0);  // on foot
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    fx.Frame();
    CHECK(fx.t.Context().inVehicle);
    g_results[H("IS_PLAYER_TELEPORT_ACTIVE")] = {0};
    fx.Frame(300);
    fx.t.Activate("tp.waypoint");
    e = Last("START_PLAYER_TELEPORT");
    CHECK(e && e->args.size() == 10 && e->args[4] == 1);  // in a car: the car comes too
    const Call* h = Last("GET_ENTITY_HEADING");
    CHECK(h && h->args.size() >= 2 && h->args[0] == kVeh.lo && h->args[1] == kVeh.hi);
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

// Go to a mission start (VISE's catalog): the player is moved to the mission's start point; no script is started.
void TestMissionStart() {
    Fixture fx;
    g_results[H("GET_PLAYER_INDEX")] = {7};
    g_results[H("GET_ENTITY_COORDS")] = {PackXY(1.0f, 2.0f), F(44.0f)};
    trainer::Feature* m = fx.t.Find("mission.start");
    CHECK(m && m->options.size() == 28 && m->options[2] == "Buck Me");
    m->i = 2;
    fx.t.Activate("mission.gostart");
    const Call* e = Last("START_PLAYER_TELEPORT");
    CHECK(e && e->args.size() == 10 && e->args[1] == PackXY(-2689.2f, -6149.8f) && e->args[2] == F(4.8f));
    m->i = 99;  // out of the list: nothing moves
    const int moves = Count("START_PLAYER_TELEPORT");
    fx.t.Activate("mission.gostart");
    CHECK(Count("START_PLAYER_TELEPORT") == moves);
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

void TestPedCashBlocked() {
    Fixture fx;
    g_peds = {shvi_entity_ref{5, 5}, kPed};
    fx.Frame();
    fx.t.Activate("world.givepedcash");  // faulted and froze the game: must not call the native
    CHECK(Count("SET_PED_MONEY") == 0);
    fx.t.Activate("misc.logcash");
    CHECK(Count("GET_PED_MONEY") == 2);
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

    // The rows that wrote these were replaced by the Z-ROX money rows (2026-12-09); the reads above stay tested.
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
        sawCount = sawCount || (!d.text.empty() && d.text.find_first_not_of("0123456789") == std::string::npos);  // a page's option count
    }
    CHECK(sawPlayer && !sawCount);  // no option counts next to the pages (2026-12-09 menu plan)
    // the vehicle page comes first; without a catalog it says it is waiting for one
    CHECK(menu.Root().Items()[0].label == "Search the menu" && menu.Root().Items()[0].searchBox);  // 2026-12-22: a search box on top
    CHECK(menu.Root().Items()[1].label == "Favourites");
    CHECK(menu.Root().Items()[2].label == "Player");
    {  // Spawn vehicle is the first row of Vehicles (17 pages down to 8)
        const shvi::ui::Page* veh = nullptr;
        for (const auto& it : menu.Root().Items())
            if (it.label == "Vehicles") veh = it.page;
        CHECK(veh && veh->Items()[0].label == "Spawn vehicle");
        CHECK(veh && veh->Items()[0].page->Items().size() == 1 && veh->Items()[0].page->Items()[0].dim);
    }
    // open the Player page (Body and gym on top since 2026-12-11, then a section heading) and toggle its first option
    menu.Handle(shvi::ui::Action::Down);  // Favourites
    menu.Handle(shvi::ui::Action::Down);  // Player
    menu.Handle(shvi::ui::Action::Select);
    CHECK(menu.Current().Items()[0].label == "Body and gym" && menu.Current().Items()[1].kind == shvi::ui::Item::Section &&
          menu.Cursor() == 0);
    menu.Handle(shvi::ui::Action::Down);
    CHECK(menu.Cursor() == 2);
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

// 2026-12-15: settings from before 2026-12-09 (no show_experimental line) keep every option; newer files keep their choice.
void TestExperimentalKeptForOldSettings() {
    const std::string file = (std::filesystem::temp_directory_path() / "fro_trainer_settings_exp_test.txt").string();
    auto write = [&](const char* text) {
        std::FILE* f = std::fopen(file.c_str(), "w");
        std::fputs(text, f);
        std::fclose(f);
    };
    write("menu_size_percent 100\nlanguage en\n");
    {
        trainer::Trainer t;
        t.SetSettingsFile(file);
        CHECK(t.settings.showExperimental && t.settings.experimentalNoticed);
    }
    write("show_experimental 0\n");
    {
        trainer::Trainer t;
        t.SetSettingsFile(file);
        CHECK(!t.settings.showExperimental && !t.settings.experimentalNoticed);
    }
    std::remove(file.c_str());
    {
        trainer::Trainer t;  // a new install: hidden, the hint not shown yet
        t.SetSettingsFile(file);
        CHECK(!t.settings.showExperimental && !t.settings.experimentalNoticed);
    }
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
    // Slow motion, the blur and its strength come first (2026-12-14), then Language and the menu size
    {
        const auto& set = menu.Current().Items();
        // 2026-12-16: under a "Look" heading
        CHECK(set.size() > 5 && set[0].label == "Look" && set[1].label == "While the menu is open" && set[2].label == "Blur behind the menu" &&
              set[3].label == "Blur strength (%)" && set[4].label == "Language" && set[5].label == "Menu size" && menu.Cursor() == 1);
    }
    menu.Handle(shvi::ui::Action::Down);
    menu.Handle(shvi::ui::Action::Down);
    menu.Handle(shvi::ui::Action::Left);  // Blur strength: 100 -> 90, kept for the next session
    CHECK(fx.t.settings.menuBlurStrength == 90 && fx.t.MenuDimAlpha() == 99);
    {
        trainer::Trainer reloaded;
        reloaded.SetSettingsFile(file);
        CHECK(reloaded.settings.menuBlurStrength == 90);
    }
    for (int i = 0; i < 20; ++i) menu.Handle(shvi::ui::Action::Left);  // stops at 10 %, never off: the toggle does that
    CHECK(fx.t.settings.menuBlurStrength == 10);
    menu.Handle(shvi::ui::Action::Down);
    menu.Handle(shvi::ui::Action::Down);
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

void TestRememberMods() {
    const std::string file = (std::filesystem::temp_directory_path() / "fro_trainer_mods_test.txt").string();
    std::remove(file.c_str());
    {
        Fixture fx;
        for (const char* id : trainer::Trainer::kRememberIds) {  // every kept id is a real toggle
            trainer::Feature* f = fx.t.Find(id);
            CHECK(f && f->kind == trainer::Kind::Toggle && f->cat != trainer::Category::Beta);
        }
        fx.t.SetModsFile(file);
        CHECK(fx.t.Set("player.god", true));
        CHECK(fx.t.Set("weapon.infclip", true));
        CHECK(fx.t.Set("player.freeze", true));  // not kept: freezing at start would be a trap
        CHECK(fx.t.Set("weapon.infclip", false));
        fx.Frame(6000);  // the restore runs (nothing saved before), the file stays as it is
        fx.t.Set("player.freeze", false);
    }
    {
        Fixture fx;
        fx.t.SetModsFile(file);
        CHECK(fx.t.SavedMods().size() == 1 && fx.t.SavedMods()[0] == "player.god");
        CHECK(!fx.t.Find("player.god")->on);
        fx.Frame(1000);
        CHECK(!fx.t.Find("player.god")->on);  // not before 5 s in the game
        fx.Frame(4500);
        CHECK(fx.t.Find("player.god")->on);
        CHECK(!fx.t.Find("weapon.infclip")->on && !fx.t.Find("player.freeze")->on);
        CHECK(fx.t.Set("player.god", false));  // switched off: forgotten
    }
    {
        Fixture fx;
        fx.t.SetModsFile(file);
        CHECK(fx.t.SavedMods().empty());
    }
    {
        Fixture fx;  // Remember my mods off: nothing comes back
        std::FILE* f = std::fopen(file.c_str(), "w");
        std::fputs("player.god\nplayer.freeze\n", f);
        std::fclose(f);
        fx.t.SetModsFile(file);
        CHECK(fx.t.SavedMods().size() == 1);  // a toggle that isn't kept is ignored in the file too
        fx.t.settings.rememberMods = false;
        fx.Frame(6000);
        CHECK(!fx.t.Find("player.god")->on);
    }
    std::remove(file.c_str());
}

void TestVehiclePresets() {
    // shvi\trainer_presets.txt: service versions join Police & military (same name and model: one button that takes
    // the next preset each spawn), unique and mission versions get their own searchable page; a spawn asks for the
    // base model, then fits the preset on the new car the player sits in
    Fixture fx;
    const std::string file = (std::filesystem::temp_directory_path() / "fro_trainer_presets_test.txt").string();
    {
        std::FILE* f = std::fopen(file.c_str(), "w");
        std::fputs("# header\n"
                   "service\t0x00000000000000AA\t0x11111111\tBase A\tPolice A\n"
                   "service\t0x00000000000000AA\t0x22222222\tBase A\tPolice A\n"
                   "unique\t0x00000000000000BB\t0x33333333\tBase B\tGold B\n"
                   "mission\t0x00000000000000BB\t0x44444444\tBase B\tBase B - mission\n"
                   "not a preset line\n"
                   "unique\t0x0\t0x55555555\tX\tNo model\n"
                   "other\t0x00000000000000BB\t0x66666666\tBase B\tUnknown kind\n", f);
        std::fclose(f);
    }
    fx.t.SetPresetsFile(file);
    CHECK(fx.t.PresetCount("service") == 1 && fx.t.PresetCount("unique") == 1 && fx.t.PresetCount("mission") == 1);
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
    fx.t.Refresh();
    shvi::ui::Menu menu("FRO TRAINER");
    fx.t.BuildMenu(menu);
    const shvi::ui::Page* spawn = nullptr;
    for (const auto& it : menu.Root().Items())
        if (it.label == "Vehicles") spawn = it.page->Items()[0].page;
    CHECK(spawn != nullptr);
    if (!spawn) return;
    const shvi::ui::Page *uq = nullptr, *pm = nullptr;
    for (const auto& it : spawn->Items()) {
        if (it.label == "Unique vehicles") uq = it.page;
        if (it.label == "Police & military") pm = it.page;
    }
    CHECK(uq && pm);
    if (!uq || !pm) return;
    CHECK(uq->IsSearchable() && uq->Items().size() == 4);
    CHECK(uq->Items()[0].label == "Unique vehicles" && uq->Items()[1].label == "Gold B" && uq->Items()[1].detail == "Base B");
    CHECK(uq->Items()[3].label == "Base B - mission");
    const shvi::ui::Item* police = nullptr;
    for (const auto& it : pm->Items())
        if (it.label == "Police A") police = &it;
    CHECK(police && police->detail == "Base A");

    // Gold B: the base model is spawned, then its preset fits the car the player gets in
    uq->Items()[1].onSelect();
    CHECK(Count("VI_CHEAT_SPAWN_VEHICLE") == 1 && Last("VI_CHEAT_SPAWN_VEHICLE")->args[0] == 0xBBull);
    CHECK(Count("_APPLY_VEHICLE_PRESET_BY_HASH") == 0);
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    fx.Frame();
    fx.Frame(100);
    CHECK(Count("_APPLY_VEHICLE_PRESET_BY_HASH") == 1 && Last("_APPLY_VEHICLE_PRESET_BY_HASH")->args.back() == 0x33333333ull);
    fx.Frame(100);
    CHECK(Count("_APPLY_VEHICLE_PRESET_BY_HASH") == 1);  // once

    // Police A: each press takes the next of its two presets
    auto logged = [](const char* s) {
        for (const std::string& l : g_log)
            if (l.find(s) != std::string::npos) return true;
        return false;
    };
    police->onSelect();
    CHECK(logged("trainer: spawning Police A (Base A), preset 0x11111111"));
    fx.Frame(3100);
    police->onSelect();
    CHECK(logged("trainer: spawning Police A (Base A), preset 0x22222222"));
    std::remove(file.c_str());
}

void TestVehicleCatalogPages() {
    // a one-model catalog (a plane): All vehicles and Planes, each searchable, Enter spawns it
    Fixture fx;
    fx.t.settings.getIn = true;  // off by default; this test seats the player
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
    int vehAt = 0;
    for (std::size_t i = 0; i < menu.Root().Items().size(); ++i)
        if (menu.Root().Items()[i].label == "Vehicles") vehAt = static_cast<int>(i);
    const auto& kinds = menu.Root().Items()[static_cast<std::size_t>(vehAt)].page->Items()[0].page->Items();
    // Favorites, Saved vehicles, All vehicles, Police & military, one page per kind present, then the spawning options
    // (four switches, "mark as mine" and "delete my last spawned vehicle")
    CHECK(kinds.size() == 13 && kinds[0].label == "Favorites" && kinds[0].Badge() == "0");
    CHECK(kinds[1].label == "Saved vehicles" && kinds[1].Badge() == "0");
    CHECK(kinds[2].label == "All vehicles" && kinds[3].label == "Police & military" && kinds[4].label == "Planes" && kinds[4].tag == "1");
    CHECK(kinds[5].kind == Item::Section && kinds[6].kind == Item::Toggle && kinds[7].kind == Item::Toggle &&
          kinds[8].kind == Item::Int && kinds[9].kind == Item::Toggle && kinds[10].kind == Item::Toggle && kinds[11].kind == Item::Button &&
          kinds[12].label == "Delete my last spawned vehicle");
    const shvi::ui::Page& favs = *kinds[0].page;
    CHECK(favs.IsSearchable() && favs.Items().size() == 1 && favs.Items()[0].dim);  // "No favourites yet"
    const shvi::ui::Page& saved = *kinds[1].page;  // "Save the car I'm in", then "No saved vehicles yet"
    CHECK(saved.Items().size() == 2 && saved.Items()[0].label == "Save the car I'm in" && saved.Items()[1].dim);
    const shvi::ui::Page& all = *kinds[2].page;
    CHECK(all.IsSearchable() && all.Items().size() == 2);  // the make's heading, then the plane
    CHECK(all.Items()[0].label == "Nagasaki" && all.Items()[1].label == "Velum" && all.Items()[1].detail == "Nagasaki  -  Planes");
    CHECK(all.Items()[1].Badge().empty() && kinds[4].page->Items()[1].detail == "Nagasaki");

    menu.SetOpen(true);
    while (menu.Cursor() < vehAt) menu.Handle(Action::Down);
    menu.Handle(Action::Select);  // Vehicles
    menu.Handle(Action::Select);  // Spawn vehicle
    menu.Handle(Action::Down);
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

    // A second spawn less than 3 s after the first waits (the game crashed after quick successions) and is
    // spawned once the gap has passed: the press is not lost
    menu.Handle(Action::Select);
    CHECK(Count("VI_CHEAT_SPAWN_VEHICLE") == 1);
    fx.Frame(2500);
    CHECK(Count("VI_CHEAT_SPAWN_VEHICLE") == 2);
    fx.Frame(3100);

    // "Keep the previous vehicle" passes flag 1; with "Get in" off nobody is seated
    fx.t.settings.keepPrevious = true;
    fx.t.settings.getIn = false;
    menu.Handle(Action::Select);
    CHECK(Count("VI_CHEAT_SPAWN_VEHICLE") == 3);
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
    CHECK(Count("VI_CHEAT_SPAWN_VEHICLE") == 4);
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
    CHECK(!fx.t.Find("player.setwanted")->experimental);  // no effect in the 2026-11-25 runs; worked in the 2026-12-04 play test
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
    // weapons go through the game's script wrapper now (TestWeaponGiveThroughWrapper), never the native directly
    for (const char* id : {"weapon.give", "weapon.giveall"}) {
        trainer::Feature* f = fx.t.Find(id);
        CHECK(f && !f->blocked && f->scriptCall);
    }
    CHECK(Count("VI_GIVE_ITEM_TO_PED_ASYNC") == 0 && Count("VI_CREATE_VEHICLE_ASYNC") == 0);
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
    g_bound.erase(H("VI_SPAWN_PED"));  // this test covers the script-wrapper creation (without M0's)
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

void ItemExperimentEnv(const char* value) {
#ifdef _WIN32
    _putenv_s("SHVI_EXPERIMENTAL_ITEM", value);
#else
    if (*value) setenv("SHVI_EXPERIMENTAL_ITEM", value, 1);
    else unsetenv("SHVI_EXPERIMENTAL_ITEM");
#endif
}
void TestWeaponGiveThroughWrapper() {
    static int calls = 0, pins = 0, unpins = 0;
    static std::vector<std::uint64_t> args;
    calls = pins = unpins = 0; args.clear();
    ItemExperimentEnv("");
    Fixture fx;
    fx.t.SetScriptCall([] { return true; }, [](std::uint32_t prog, std::uint32_t off, const std::uint64_t* a,
                                             std::uint32_t n, std::uint64_t* ret, std::uint32_t retc) {
        CHECK(prog == 0x48391B87u && off == 0xFFFFFF02u && n == 13 && retc == 1);
        args.assign(a, a + n); ++calls; *ret = 0x5678; return SHVI_OK;
    });
    fx.t.SetPin([](std::uint64_t task, std::uint64_t* pin) { CHECK(task == 0x5678); ++pins; *pin = 9; return SHVI_OK; },
                [](std::uint64_t pin) { CHECK(pin == 9); ++unpins; return SHVI_OK; });
    fx.t.Refresh();
    CHECK(fx.t.Find("weapon.pick")->options.size() >= 30 && fx.t.Find("weapon.pick")->options[0] == "Duke 1922");
    // turned off in the launcher (SHVI_EXPERIMENTAL_ITEM=0): nothing is called
    ItemExperimentEnv("0");
    CHECK(fx.t.Activate("weapon.give"));
    fx.Frame(); fx.Frame();
    CHECK(calls == 0);
    ItemExperimentEnv("");  // on by default
    fx.api.script_object_pin = [](std::uint64_t, std::uint64_t*) { return SHVI_OK; };  // the core has ABI 1.7
    fx.api.script_object_unpin = [](std::uint64_t) { return SHVI_OK; };
    g_results[H("HAS_PED_GOT_WEAPON")] = {0};
    CHECK(fx.t.Activate("weapon.give"));
    fx.Frame();
    CHECK(calls == 1 && pins == 1 && args.size() == 13);
    CHECK(args.size() == 13 && args[0] == kPed.lo && args[1] == kPed.hi && args[4] == 0x63701876u &&
          args[5] == (1u | (0xFFFFFFFFull << 32)) && args[6] == (0xE4DF46D5ull << 32) && args[7] == 1 && args[12] == 0);
    g_results[H("HAS_PED_GOT_WEAPON")] = {1};  // the weapon arrives
    fx.Frame(400);
    CHECK(unpins == 1);
    CHECK(!g_log.empty() && g_log.back().find("Got the Duke 1922") != std::string::npos);
    CHECK(Count("VI_GIVE_ITEM_TO_PED_ASYNC") == 0);
    // never arrives: reported after 6 s, pin released
    g_results[H("HAS_PED_GOT_WEAPON")] = {0};
    CHECK(fx.t.Activate("weapon.give"));
    fx.Frame();
    CHECK(calls == 2 && pins == 2);
    for (int i = 0; i < 30; ++i) fx.Frame(250);
    CHECK(unpins == 2);
    CHECK(!g_log.empty() && g_log.back().find("did not give") != std::string::npos);
    ItemExperimentEnv("");
}

void TestCarClasses() {
    using T = trainer::Trainer;
    CHECK(std::string(T::CarClass("Enduro (1972)")) == "Classics");
    CHECK(std::string(T::CarClass("Bison 900 (1995)")) == "Vans");  // a van stays a van
    CHECK(std::string(T::CarClass("Buffalo (2019)")) == "Muscle");
    CHECK(std::string(T::CarClass("Banshee")) == "Sports");
    CHECK(std::string(T::CarClass("Schafter V12")) == "Sedans");
    CHECK(std::string(T::CarClass("Bison 1800")) == "Vans");
    CHECK(std::string(T::CarClass("XLS")) == "SUVs");
    CHECK(std::string(T::CarClass("Police Cruiser")) == "Emergency");
    CHECK(std::string(T::CarClass("Hellfire")) == "Muscle");  // "fire" only as a whole word
    CHECK(std::string(T::CarClass("Sentinel XS")) == "Sports");  // the longest match wins
    CHECK(std::string(T::CarClass("Zzz Unknown")) == "Other cars");
    CHECK(std::string(T::CarClass("")) == "Other cars");
    // names as the game gives them in French (2026-12-04 catalog)
    CHECK(std::string(T::CarClass("Remorque")) == "Trailers");
    CHECK(std::string(T::CarClass("Remorque Ã  bateau")) == "Trailers");
    CHECK(std::string(T::CarClass("Camion de pompiers", "MTL")) == "Emergency");
    CHECK(std::string(T::CarClass("Tombereau", "MTL")) == "Trucks and work");
    CHECK(std::string(T::CarClass("Tractopelle", "Jack Sheepe")) == "Trucks and work");
    CHECK(std::string(T::CarClass("Benson (1997)")) == "Trucks and work");  // a truck, not a classic
    CHECK(std::string(T::CarClass("Rancher (1986)")) == "Off-road");
    CHECK(std::string(T::CarClass("Golfer de 1932", "Vapid")) == "Classics");
    CHECK(std::string(T::CarClass("Coquette (1964)")) == "Classics");
    CHECK(std::string(T::CarClass("4x4 Caracara", "Vapid")) == "Off-road");
    CHECK(std::string(T::CarClass("Sojourn", "Bravado")) == "SUVs");
    CHECK(std::string(T::CarClass("Dashound", "Whiffler")) == "Buses and taxis");
    CHECK(std::string(T::CarClass("PMP 700", "Schyster")) == "Super");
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
    CHECK(fx.t.Status().find("Get in the car") != std::string::npos);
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
    CHECK(registrations == 1 && fx.t.Status().find("your personal vehicle now") == std::string::npos);
    active = 0x1234;
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {};  // Stock registration may eject the player.
    g_results[H("DOES_ENTITY_EXIST")] = {0};
    fx.Frame(250);
    CHECK(finalizations == 0 && fx.t.Status().find("your personal vehicle now") == std::string::npos);
    tracked = active;  // The stock callback completed after the garage grant.
    fx.Frame(250);
    CHECK(fx.t.Status().find("your personal vehicle now") != std::string::npos);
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
    CHECK(registrations == 1 && finalizations == 1 && fx.t.Status().find("your personal vehicle now") == std::string::npos);
    tracked = active;
    fx.Frame(250);
    CHECK(fx.t.Status().find("your personal vehicle now") != std::string::npos);
    g_results[H("VI_GET_JASON_VEHICLE_SERVICE")] = {1};
    activate();
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi + 1};
    fx.Frame();
    CHECK(registrations == 1 && fx.t.Status().find("Stay in the car") != std::string::npos);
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
    CHECK(registrations == 3 && finalizations == 1 && fx.t.Status().find("changed meanwhile") != std::string::npos);
}

void TestStatusLine() {
    Fixture fx;
    g_results[H("GET_ENTITY_COORDS")] = {PackXY(1.5f, 2.5f), F(3.5f)};
    g_results[H("GET_ENTITY_SPEED")] = {F(10.0f)};
    fx.Frame();
    CHECK(fx.t.Status().find("X 1.5") != std::string::npos && fx.t.Status().find("36 km/h") != std::string::npos);
}

}  // namespace

// FRO Trainer updates against a fake GitHub: check, install with SHA-256 checks, roll back on a failure.


// No-clip (Kerosene's): placed every frame at its own position, so the game cannot pull it back and a reported
// position a little off is not added up (reading it back lifted a vehicle 0.55 m a frame, 2026-12-04 18:33).
void TestNoclipHoldsStillWithoutInput() {
    Fixture fx;
    g_results[H("GET_ENTITY_COORDS")] = {PackXY(10.0f, 20.0f), F(30.0f)};
    g_results[H("DOES_ENTITY_EXIST")] = {1};
    fx.Frame();
    fx.t.Set("tp.noclip", true);
    for (int i = 0; i < 30; ++i) fx.Frame(100);
    // M0's way: no key, no move; the speed is cleared every frame; never the crashing setters
    CHECK(Count("VI_PLAYER_TELEPORT") == 0);
    CHECK(Count("SET_ENTITY_VELOCITY") >= 30);
    CHECK(Count("SET_ENTITY_COORDS") == 0 && Count("SET_ENTITY_COORDS_NO_OFFSET") == 0 && Count("FREEZE_ENTITY_POSITION") == 0);
    fx.t.SetNoclipInput(0.0f, 0.0f, 1.0f, 1.0f);  // up: 10 m/s x 0.1 s a frame
    fx.Frame(100);
    const Call* c = Last("VI_PLAYER_TELEPORT");
    CHECK(c && c->args[0] == F(10.0f) && c->args[1] == F(20.0f) && c->args[2] == F(31.0f));
    fx.t.SetNoclipInput(0.0f, 0.0f, 0.0f, 1.0f);
    fx.t.Set("tp.noclip", false);
}

// Languages: the table, patterns, Arabic shaping, English car names, and the menu built through the translator.
// With SHVI_DUMP_STRINGS=<file> it also writes every text the menu asks for, one a line (for the language files).
void TestLanguages() {
    trainer::lang::Table t;
    t.Parse("# comment\nSettings\tParam\xC3\xA8tres\nGot the %s\tTu as re\xC3\xA7u : %s\nWeapons given: %d of %s\tArmes : %d sur %s\n");
    CHECK(t.Size() == 3);
    CHECK(t.Translate("Settings") == "Param\xC3\xA8tres");
    CHECK(t.Translate("Got the Duke 1922") == "Tu as re\xC3\xA7u : Duke 1922");
    CHECK(t.Translate("Weapons given: 12 of 25") == "Armes : 12 sur 25");
    CHECK(t.Translate("Unknown text") == "Unknown text");
    // Arabic: "سلام" -> joined forms, reversed for a left-to-right renderer; shaping twice changes nothing
    const std::string salam = "\xD8\xB3\xD9\x84\xD8\xA7\xD9\x85";
    const std::u32string shaped = trainer::arabic::Decode(trainer::arabic::Shape(salam));
    CHECK(shaped.size() == 3);  // seen + lam-alef ligature + meem
    CHECK(!shaped.empty() && shaped[0] == 0xFEE1 && shaped[1] == 0xFEFC && shaped[2] == 0xFEB3);
    CHECK(trainer::arabic::Shape(trainer::arabic::Shape(salam)) == trainer::arabic::Shape(salam));
    CHECK(trainer::arabic::Shape("Menu 2") == "Menu 2");
    // English car names as the menu lists them
    bool sawYear = false;
    for (const auto& v : trainer::kVehicleNamesEn)
        if (std::string(v.name) == "'65 Albany Buccaneer") {
            CHECK(trainer::Trainer::EnglishCarName(v.key, "Albany") == "Buccaneer (1965)");
            sawYear = true;
        }
    CHECK(sawYear);
    for (const auto& v : trainer::kVehicleNamesEn)  // chiev-vi#10: no social handle or sentence as a car's name
        CHECK(v.name[0] != '@' && std::string(v.name).size() < 48);
    CHECK(trainer::Trainer::EnglishCarName(0x1234, "Albany").empty());
    // the menu through a translator
    Fixture fx;
    shvi::ui::Translator() = trainer::lang::MakeTranslator(t, false);
    {
        shvi::ui::Menu menu("VI TRAINER");
        fx.t.BuildMenu(menu);
        bool translated = false;
        for (const auto& it : menu.Root().Items()) translated = translated || it.label == "Param\xC3\xA8tres";
        CHECK(translated);
    }
    auto seen = std::make_shared<std::set<std::string>>();
    shvi::ui::Translator() = trainer::lang::MakeRecorder(seen);
    {
        shvi::ui::Menu menu("VI TRAINER");
        fx.t.BuildMenu(menu);
        menu.SetOpen(true);
        shvi::ui::Style st;
        // open every page once so the footer words are asked for too
        (void)menu.Layout(st);
    }
    for (const std::string& c : trainer::Trainer::CarClassOrder()) seen->insert(c);
    shvi::ui::Translator() = nullptr;
    CHECK(seen->count("Settings") == 1 && seen->size() > 200);
    if (const char* out = std::getenv("SHVI_DUMP_TREE")) {  // the menu as a tree, to look at its layout
        if (std::FILE* f = std::fopen(out, "wb")) {
            shvi::ui::Menu menu("VI TRAINER");
            fx.t.BuildMenu(menu);
            std::set<const shvi::ui::Page*> done;
            std::function<void(const shvi::ui::Page&, int)> walk = [&](const shvi::ui::Page& p, int d) {
                if (!done.insert(&p).second || d > 4) return;
                for (const auto& it : p.Items()) {
                    std::fprintf(f, "%*s%s%s\n", d * 2, "", it.kind == shvi::ui::Item::Section ? "== " : "", it.label.c_str());
                    if (it.page && d < 3) walk(*it.page, d + 1);
                }
            };
            walk(menu.Root(), 0);
            std::fclose(f);
        }
    }
    if (const char* out = std::getenv("SHVI_DUMP_STRINGS")) {
        if (std::FILE* f = std::fopen(out, "wb")) {
            for (const std::string& s : *seen) std::fprintf(f, "%s\n", s.c_str());
            std::fclose(f);
        }
    }
}

// Change clothes and the real vehicle names (2026-12-22).
void TestClothesAndNames() {
    using namespace shvi::ui;
    namespace cl = trainer::clothes;
    CHECK(cl::Pt("Black Branded Tank Top #02") == "Regata preta de marca 2");
    CHECK(cl::Pt("White Sneakers Shoes #10") == "T\xC3\xAAnis branco 10");
    CHECK(cl::Pt("Black Cargo Pants #01") == "Cal\xC3\xA7" "a cargo preta 1" && cl::Pt("Beige Tube Skirt") == "Saia justa bege");
    CHECK(cl::Pt("Black Cocktail Dress #01") == "Vestido de festa preto 1" && cl::Pt("Foo Pants").empty());
    int garments = 0;
    std::set<std::uint32_t> cats;
    for (const cl::ClothKind& k : cl::kKinds)
        for (std::uint32_t c : k.cats) if (c) CHECK(cats.insert(c).second);
    for (const trainer::MenyooItem& it : trainer::kMenyooWardrobe) {
        if (std::string_view(it.group) == "bags" || std::string_view(it.group) == "haircolor") continue;
        ++garments;
        if (cl::Pt(it.name).empty()) { std::printf("no Portuguese for '%s'\n", it.name); CHECK(false); }
        if (!cats.count(it.category)) { std::printf("on no page: '%s'\n", it.name); CHECK(false); }
    }
    auto has = [](const std::vector<std::uint32_t>& v, std::uint32_t c) { return std::find(v.begin(), v.end(), c) != v.end(); };
    CHECK(has(cl::Replaces(cl::kDress), cl::kPants) && has(cl::Replaces(cl::kPants), cl::kDress) && has(cl::Replaces(cl::kTShirt), cl::kShirt));
    CHECK(!has(cl::Replaces(cl::kTShirt), cl::kJacket) && !has(cl::Replaces(cl::kPants), cl::kTShirt) && cl::Replaces(cl::kHat).size() == 1);

    const auto* r = std::begin(trainer::kRealVehicleNames);
    for (std::size_t i = 1; i < std::size(trainer::kRealVehicleNames); ++i) CHECK(r[i - 1].key < r[i].key);

    {   // weapons: the real name first, the game's under it; the other items of a weapon are known by the name
        Fixture w;
        auto row = w.t.NameWeapon(0x5875B5DCu, "Klose K17");
        CHECK(row.label == "Glock 17" && row.under == "Klose K17" && row.detail.empty());
        CHECK(w.t.NameWeapon(0x12345678u, "Klose K17").label == "Glock 17" && w.t.NameWeapon(0x12345678u, "Foo").label == "Foo");
        CHECK(w.t.NameWeapon(0x29E48687u, "Baseball Bat").label == "Baseball Bat" && w.t.NameWeapon(0x29E48687u, "Baseball Bat").under.empty());
        w.t.settings.realNames = false;
        row = w.t.NameWeapon(0x5875B5DCu, "Klose K17");
        CHECK(row.label == "Klose K17" && row.under.empty() && row.detail == "~ Glock 17");
        for (const trainer::RealWeaponName& r2 : trainer::kRealWeaponNames) {
            int n = 0;
            for (const auto& p : trainer::kWeaponPicks) n += p.hash == r2.hash && std::string(p.name) == r2.game;
            CHECK(n == 1);
        }
    }
    // the pages, in the menu
    Fixture fx;
    for (const char* n : {"VI_METAPED_LIST", "VI_METAPED_REMOVE"}) g_bound.insert(H(n));
    static const char kName[] = "Cavalcade XL", kMake[] = "Albany";
    for (const char* n : {"VI_VEHICLE_CATALOG", "VI_VEHICLE_CATALOG_KEY", "VI_VEHICLE_CATALOG_NAME", "VI_VEHICLE_CATALOG_MAKE",
                          "VI_VEHICLE_CATALOG_TYPE", "VI_CHEAT_SPAWN_VEHICLE"})
        g_bound.insert(H(n));
    g_results[H("VI_VEHICLE_CATALOG")] = {1};
    g_results[H("VI_VEHICLE_CATALOG_KEY")] = {0xE10EC77986103679ull};
    g_results[H("VI_VEHICLE_CATALOG_NAME")] = {reinterpret_cast<std::uint64_t>(kName)};
    g_results[H("VI_VEHICLE_CATALOG_MAKE")] = {reinterpret_cast<std::uint64_t>(kMake)};
    g_results[H("VI_VEHICLE_CATALOG_TYPE")] = {0};
    g_results[H("VI_GET_PLAYER_CHARACTER_HASH")] = {0xD058819Full};  // Lucia
    g_results[H("VI_PED_EQUIP_METAPED_ITEM")] = {1};
    g_results[H("VI_METAPED_LIST")] = {0};
    g_results[H("VI_METAPED_REMOVE")] = {1};
    g_results[H("_INVENTORY_GET_INVENTORY_ID_FROM_PED")] = {static_cast<std::uint64_t>(-1)};
    fx.t.Refresh();
    Menu menu("VI TRAINER");
    fx.t.BuildMenu(menu);
    std::function<const Page*(const Page&, const std::string&, int)> find = [&](const Page& p, const std::string& label, int depth) -> const Page* {
        for (const Item& it : p.Items())
            if (it.page && it.label == label) return it.page;
        if (depth > 0)
            for (const Item& it : p.Items())
                if (it.page) if (const Page* q = find(*it.page, label, depth - 1)) return q;
        return nullptr;
    };
    const Page* all = find(menu.Root(), "All vehicles", 3);
    CHECK(all != nullptr);
    if (all) {
        CHECK(all->Items().size() == 2 && all->Items()[0].label == "Cadillac");
        CHECK(all->Items()[1].label == "Cadillac Escalade-V" && all->Items()[1].where == "Albany Cavalcade XL");
        const_cast<Page*>(all)->SetFilter("cavalcade");
        CHECK(all->Items().size() == 2);  // found by the game's name too
        const_cast<Page*>(all)->SetFilter("");
    }
    const Page* home = find(menu.Root(), "Change clothes", 2);
    const Page* pants = home ? find(*home, "Trousers", 0) : nullptr;
    const Page* dresses = home ? find(*home, "Dresses", 0) : nullptr;
    CHECK(home && pants && dresses);
    if (!home || !pants || !dresses) return;
    menu.SetOpen(true);
    menu.OpenPage(*home);
    fx.Frame(50);
    CHECK(pants->Items().empty());  // filled when opened
    menu.OpenPage(*pants);
    fx.Frame(50);
    CHECK(pants->Items().size() > 400 && pants->Items()[0].label == "Take this off");
    auto first = [](const Page& p) { for (const Item& it : p.Items()) if (it.id) return &it; return static_cast<const Item*>(nullptr); };
    const Item* one = first(*pants);
    CHECK(one != nullptr);
    if (!one) return;
    const std::uint32_t worn = one->id;
    CHECK(one->tagFn().empty());
    one->onSelect();
    for (int i = 0; i < 8; ++i) fx.Frame(16);
    CHECK(Last("VI_PED_EQUIP_METAPED_ITEM") && Last("VI_PED_EQUIP_METAPED_ITEM")->args[2] == worn);
    CHECK(Count("VI_METAPED_REMOVE") >= 1 && first(*pants)->tagFn() == "Wearing");
    menu.OpenPage(*dresses);
    fx.Frame(50);
    first(*dresses)->onSelect();
    CHECK(first(*pants)->tagFn().empty() && first(*dresses)->tagFn() == "Wearing");  // the dress takes the trousers' place
    for (int i = 0; i < 8; ++i) fx.Frame(16);
    // one colour only
    for (const Item& it : pants->Items())
        if (it.label == "Colour") { *it.ival = 1; it.onSelect(); break; }
    menu.OpenPage(*pants);
    fx.Frame(50);
    int sections = 0;
    for (const Item& it : pants->Items()) sections += it.kind == Item::Section;
    CHECK(sections == 1);
    // trying on: the row the cursor rests on, once, after a moment
    fx.t.settings.tryOn = true;
    const int before = static_cast<int>(Count("VI_PED_EQUIP_METAPED_ITEM"));
    while (menu.Cursor() + 1 < static_cast<int>(pants->Items().size()) && !pants->Items()[static_cast<std::size_t>(menu.Cursor())].id) menu.Handle(Action::Down);
    fx.Frame(16);
    menu.Handle(Action::Down);
    fx.Frame(16);
    CHECK(static_cast<int>(Count("VI_PED_EQUIP_METAPED_ITEM")) == before);  // still passing by
    for (int i = 0; i < 60; ++i) fx.Frame(16);
    CHECK(static_cast<int>(Count("VI_PED_EQUIP_METAPED_ITEM")) == before + 1);
    std::printf("clothes: %d garments named, %zu real vehicle names\n", garments, std::size(trainer::kRealVehicleNames));
}

// The search (2026-12-22): the best hit first, accents and small mistakes forgiven, everything in the menu found.
void TestSearch() {
    using namespace shvi::ui;
    CHECK(Page::Fold("Pol\xC3\xAD" "cia \xC3\x87\xC3\x83O \xC3\xBC") == "policia cao u");
    Menu m("T");
    Page& s = m.AddPage("Search");
    auto item = [](const char* label, const char* where, const char* words = "") {
        Item i;
        i.label = label, i.where = where, i.words = words;
        return i;
    };
    int asked = 0;
    s.RankedSearch().Index([&] {
        ++asked;
        return std::vector<Item>{item("Carregar habilidade especial", "Jogador"), item("Esconder armas carregadas", "Armas"), item("Consertar carro", "Ve\xC3\xAD" "culos"),
                                 item("Limpar procurado", "Pol\xC3\xAD" "cia"), item("Dinheiro m\xC3\xA1ximo", "Dinheiro", "max money"), item("Helic\xC3\xB3ptero", "Ve\xC3\xAD" "culos")};
    });
    s.Section("Start with a word");
    s.Button("Car", nullptr);
    m.Root().Submenu("Search the menu", s);
    m.SetOpen(true);
    m.OpenPage(s);
    CHECK(asked == 0 && s.Items().size() == 2);  // its own rows until a letter is typed
    auto first = [&](const char* q) {
        s.SetFilter(q);
        return s.Items().empty() ? std::string() : s.Items()[0].label;
    };
    CHECK(first("car") == "Consertar carro");  // not "Carregar"
    CHECK(first("carro") == "Consertar carro");
    CHECK(first("carr") == "Carregar habilidade especial" && s.Items().size() == 3);
    CHECK(first("policia") == "Limpar procurado" && first("wanted") == "Limpar procurado");
    CHECK(first("grana") == "Dinheiro m\xC3\xA1ximo" && first("maximo") == "Dinheiro m\xC3\xA1ximo" && first("money") == "Dinheiro m\xC3\xA1ximo");
    CHECK(first("helicopetro") == "Helic\xC3\xB3ptero" && first("helicptero") == "Helic\xC3\xB3ptero");
    CHECK(first("zzzz") == "Nothing found" && s.Items().size() == 1);
    CHECK(first("") == "Start with a word" && s.Items().size() == 2 && asked == 1);

    Fixture fx;  // the real menu: options, pages and clothes, each with where it is
    Menu menu("VI TRAINER");
    fx.t.BuildMenu(menu);
    menu.SetOpen(true);
    menu.OpenPage(*fx.t.SearchAllPage());
    const auto t0 = std::chrono::steady_clock::now();
    menu.Type('g');
    const auto t1 = std::chrono::steady_clock::now();
    menu.Type('o');
    menu.Type('d');
    const auto t2 = std::chrono::steady_clock::now();
    std::printf("search: %zu rows, first letter %lld us, each next %lld us\n", menu.Current().IndexSize(),
                static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count()),
                static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(t2 - t1).count() / 2));
    CHECK(menu.Current().IndexSize() > 300 && !menu.Current().Items().empty() && menu.Current().Items().size() <= 40);
    bool god = false, placed = true;
    for (const Item& it : menu.Current().Items()) god = god || it.flag == &fx.t.Find("player.god")->on, placed = placed && !it.where.empty();
    CHECK(god && placed);
    for (const char* q : {"theme", "sound", "money", "car", "teleport", "police"}) {
        const_cast<Page&>(menu.Current()).SetFilter(q);
        std::printf("search '%s':", q);
        for (std::size_t i = 0; i < menu.Current().Items().size() && i < 5; ++i)
            std::printf("  %s [%s]", menu.Current().Items()[i].label.c_str(), menu.Current().Items()[i].where.c_str());
        std::printf("\n");
        CHECK(menu.Current().Items().size() > 1 || menu.Current().Items()[0].label != "Nothing found");
    }
}

// The themes' dressing and sounds (theme_decor.hpp). SHVI_DUMP_LAYOUT writes what each theme draws, SHVI_DUMP_SOUNDS (a
// folder) every sound as raw 16-bit samples, to look at and listen to outside the game.
void DumpCmd(std::FILE* f, const shvi::ui::DrawCmd& d) {
    std::fprintf(f, "%d|%f|%f|%f|%f|%d,%d,%d,%d|%d,%d,%d,%d|%d|%d|%f|%f|%u|%f|%d|%d|%s\n", static_cast<int>(d.kind), d.x, d.y, d.w, d.h, d.color.r, d.color.g,
                 d.color.b, d.color.a, d.color2.r, d.color2.g, d.color2.b, d.color2.a, d.gradient, d.vertical, d.radius, d.thickness, d.corners, d.scale, d.font,
                 static_cast<int>(d.align), d.text.c_str());
}
// Settings > Window with the mouse: what the pointer does, control by control, and what it leaves alone.
void TestMouseWindow() {
    using namespace shvi::ui;
    Menu m("T");
    int runs = 0, level = 5, changes = 0, pick = 0, longPick = 0;
    bool flag = false;
    float size = 1.0f;
    Page& a = m.AddPage("Alpha");
    a.Button("Go", [&] { ++runs; }).Toggle("Flag", &flag).Int("Level", &level, 0, 10, 1, [&] { ++changes; }).Float("Size", &size, 0.5f, 1.5f, 0.1f, 1, [&] { ++changes; });
    a.Choice("Pick", &pick, {"x", "y", "z"}).Choice("Long", &longPick, {"a", "b", "c", "d", "e", "f", "g", "h"});
    Page& cars = m.AddPage("Cars");
    for (int i = 0; i < 100; ++i) cars.Button("Car " + std::to_string(i), [&] { ++runs; }).Image("vehicles/a");
    Page& all = m.AddPage("Find");
    all.Button("Thing", [&] { ++runs; });
    all.Searchable();
    m.Root().Submenu("Find", all).SearchBox().Submenu("Alpha", a).Submenu("Cars", cars);
    m.SetOpen(true);
    const Style st = SidebarFrom(PrideStyle("T"));
    std::uint32_t now = 1000;
    float px = 0, py = 0;
    auto spot = [&](const std::string& t, int nth = 0) {  // the middle of a drawn text
        for (const DrawCmd& d : m.Layout(st))
            if (d.kind == DrawCmd::Text && d.text == t && nth-- == 0) {
                const float w = TextWidth(t, d.scale, d.font, st);
                px = d.align == Align::Center ? d.x : d.align == Align::Right ? d.x - w * 0.5f : d.x + w * 0.5f;
                py = d.y + d.scale * st.textHeight * 0.5f;
                return true;
            }
        return false;
    };
    auto move = [&] { m.Layout(st); return m.Pointer(px, py, false, false, 0, now += 16); };
    auto click = [&] { move(); const Action r = m.Pointer(px, py, true, false, 0, now += 16); m.Pointer(px, py, false, false, 0, now += 16); return r; };
    // over the sidebar nothing opens; a click opens
    CHECK(spot("Cars") && move() == Action::None && m.Current().Title() == m.Root().Title() && m.Cursor() == 0);
    CHECK(spot("Alpha") && click() == Action::Select && m.Current().Title() == "Alpha");
    // rows: over one selects it, a click runs it once however long it is held
    CHECK(spot("Flag") && m.Clickable(px, py) && !m.Clickable(0.01f, 0.9f));
    CHECK(spot("Flag") && move() == Action::Up && m.Cursor() == 1 && !flag && move() == Action::None);
    CHECK(click() == Action::Select && flag);
    CHECK(spot("Go") && click() == Action::Select && runs == 1);
    m.Pointer(px, py, true, false, 0, now += 16);
    for (int i = 0; i < 100; ++i) m.Pointer(px, py, true, false, 0, now += 16);
    m.Pointer(px, py, false, false, 0, now += 16);
    CHECK(runs == 2);
    // the row of a number does nothing by itself: its arrows step it, and repeat while held
    CHECK(spot("Level") && click() != Action::Right && level == 5);
    CHECK(spot("\xE2\x80\xBA", 0) && click() == Action::Right && level == 6 && changes == 1);
    CHECK(spot("\xE2\x80\xB9", 1) && click() == Action::Left && level == 5 && changes == 2);  // the first is the back button
    CHECK(spot("\xE2\x80\xBA", 0));
    m.Pointer(px, py, true, false, 0, now += 16);
    for (int i = 0; i < 80; ++i) m.Pointer(px, py, true, false, 0, now += 16);
    m.Pointer(px, py, false, false, 0, now += 16);
    CHECK(level == 10);
    // its track: the value follows, and is set once, when let go
    changes = 0;
    {
        const float ry = [&] { spot("Size"); return py; }() + st.itemHeight * 0.38f;
        spot("Size");
        const float x0 = px;
        py = ry;
        move();
        m.Pointer(x0, ry, true, false, 0, now += 16);
        m.Pointer(x0 + 0.5f, ry + 0.2f, true, false, 0, now += 16);  // past its end, off the row: still held
        CHECK(size == 1.0f && changes == 0);
        CHECK(m.Pointer(x0 + 0.5f, ry + 0.2f, false, false, 0, now += 16) == Action::Right && size == 1.5f && changes == 1);
    }
    CHECK(spot("Pick") && click() == Action::Right && pick == 1);
    CHECK(spot("Long") && click() == Action::Select && m.Current().Title() == "Long");  // a long list opens
    CHECK(m.Pointer(px, py, false, true, 0, now += 16) == Action::Back && m.Current().Title() == "Alpha");
    m.Pointer(px, py, false, false, 0, now += 16);
    // the back button, the search box, a gallery's pages by wheel and number, and the X
    CHECK(spot("\xE2\x80\xB9", 0) && click() == Action::Back && m.Current().Title() == m.Root().Title());
    CHECK(m.Pointer(px, py, false, true, 0, now += 16) == Action::None && m.IsOpen());  // a right click never closes the menu
    m.Pointer(px, py, false, false, 0, now += 16);
    CHECK(spot("Cars") && click() == Action::Select && m.Current().Title() == "Cars");
    m.Layout(st);
    CHECK(m.Pointer(0.01f, 0.9f, false, false, -1, now += 16) == Action::Up);
    const int second = m.Cursor();
    CHECK(second > 4 && second % 5 == 0);
    m.Layout(st);
    CHECK(m.Pointer(0.01f, 0.9f, false, false, 1, now += 16) == Action::Up && m.Cursor() == 0);
    m.Layout(st);
    CHECK(m.Pointer(0.01f, 0.9f, false, false, 1, now += 16) == Action::None && m.Cursor() == 0);  // no page before the first
    CHECK(spot("2") && click() == Action::Up && m.Cursor() == second);
    CHECK(spot(Tr("Type what you are looking for")) && click() == Action::Select && m.Current().Title() == "Find" && m.Searching());
    CHECK(spot("\xC3\x97") && click() == Action::Open && !m.IsOpen());
    CHECK(m.Pointer(px, py, true, false, 0, now += 16) == Action::None);
    // every size keeps the window on the screen
    for (float k : {0.6f, 1.0f, 1.3f, 1.6f}) {
        Style b = SidebarFrom(YoruStyle("T"));
        b.y = 0.2f;
        b = Scaled(b, k);
        CHECK(b.x >= 0.0f && b.x + b.width <= 1.0f && b.y + b.sideHeight <= 0.986f);
    }
    // each theme's own pointer: its tip on the mouse, another picture over something to click, and none without the pictures
    for (int theme = 0; theme <= 4; ++theme) {
        DrawCmd p, over;
        CHECK(decor::PointerPicture(theme, false, false, 16.0f / 9.0f, 1.0f, [](const char*) { return true; }, &p) && p.fit == 3);
        CHECK(p.x < 0 && p.y < 0 && p.x + p.w > 0 && p.y + p.h > 0);
        CHECK(decor::PointerPicture(theme, true, true, 16.0f / 9.0f, 1.0f, [](const char*) { return true; }, &over) && over.text != p.text && over.h < p.h);
        CHECK(!decor::PointerPicture(theme, false, false, 16.0f / 9.0f, 1.0f, [](const char*) { return false; }, &p));
    }
    // what follows the arrow fades away and stops
    decor::Trail trail;
    int drawn = 0;
    auto yes = [](const char*) { return true; };
    auto count = [&](const DrawCmd&) { ++drawn; };
    for (std::uint32_t i = 0; i < 40; ++i) trail.Step(1, i * 16, 0.2f + 0.02f * static_cast<float>(i), 0.5f, 16.0f / 9.0f, 1.0f, yes, count);
    CHECK(drawn > 0 && trail.Size() > 0 && trail.Size() <= 14);
    trail.Step(1, 5000, 0.2f + 0.02f * 39.0f, 0.5f, 16.0f / 9.0f, 1.0f, yes, count);
    CHECK(trail.Size() == 0);
}
void TestThemeDecor() {
    using namespace shvi::ui;
    trainer::lang::Table pt;  // in Portuguese where a table is given, as the player sees it
    if (const char* path = std::getenv("SHVI_PT_CHECK"); path && pt.Load(path)) Translator() = trainer::lang::MakeTranslator(pt, false);
    Fixture fx; if (pt.Size()) fx.t.settings.language = "pt";
    Menu menu("VI TRAINER");
    fx.t.BuildMenu(menu);
    menu.SetOpen(true);
    std::FILE* f = nullptr;
    if (const char* out = std::getenv("SHVI_DUMP_LAYOUT")) f = std::fopen(out, "wb");
    auto all = [](const char*) { return true; };
    auto none = [](const char*) { return false; };
    for (int view = 0; view < 5; ++view) {
        if (view >= 3) {  // Change clothes, and one of its lists
            const Page* home = nullptr;
            for (const Item& it : menu.Root().Items())
                if (it.page && it.label == Tr("Appearance"))
                    for (const Item& x : it.page->Items())
                        if (x.page && x.label == Tr("Change clothes")) home = x.page;
            CHECK(home != nullptr);
            if (!home) break;
            g_results[H("VI_GET_PLAYER_CHARACTER_HASH")] = {0xD058819Full};
            const_cast<Page&>(menu.Current()).SetFilter("");
            const Page* to = home;
            if (view == 4)
                for (const Item& x : home->Items())
                    if (x.page && x.label == Tr("Dresses")) to = x.page;
            menu.OpenPage(*to);
            fx.Frame(50);
            for (int d = 0; d < 2; ++d) menu.Handle(Action::Down);
            if (view == 4) { if (const Item& x = to->Items()[static_cast<std::size_t>(menu.Cursor())]; x.id && x.onSelect) x.onSelect(); }
        }
        if (view == 2) {  // the search, with a word typed
            menu.Handle(Action::Back);
            menu.OpenPage(*fx.t.SearchAllPage());
            for (const char c : std::string("carro")) menu.Type(c);
        }
        if (view == 1) {  // the Settings page: headings, switches and values
            const auto& roots = menu.Root().Items();
            for (const Item& it : roots)
                if (it.page && it.label == Tr("Settings")) menu.OpenPage(*it.page);
            CHECK(menu.Breadcrumb().find("/") != std::string::npos);
            menu.Handle(Action::Down);
            menu.Handle(Action::Down);
        }
        for (int theme = 0; theme <= 4; ++theme) {
            Style s = theme == 1 ? PrideStyle("MaluX", "\xE2\x99\xA5") : theme == 2 ? BoneStyle("MaluX", "\xE2\x99\xA5")
                      : theme == 3 ? YoruStyle("MaluX", "\xE2\x99\xA5") : theme == 4 ? PrideNightStyle("MaluX", "\xE2\x99\xA5")
                                                                              : WatchDogsStyle("MaluX", "\xE2\x99\xA5");
            s.y = 0.15f;
            s.maxVisible = 14;
            s.searchIcon = "themes/search";
            const std::size_t plain = menu.Layout(s).size();
            decor::Dress(s, theme, 100000, 0, 1.0f, none);  // pictures not installed: nothing asks for one
            CHECK(s.panelImage.empty() && s.pillImage.empty() && s.markImage.empty() && s.bannerImage.empty() && s.bannerArt.empty() && s.panelArt.empty());
            std::size_t most = 0;
            for (std::uint32_t now = 0; now < 60000; now += 777) {
                Style a = s;
                decor::Dress(a, theme, now, 0, 1.0f, all);
                CHECK(a.shine <= 1.0f);
                most = std::max(most, menu.Layout(a).size());
            }
            CHECK(theme == 0 ? most == plain + 5 : most > plain && most < plain + 40);
            if (f) {
                decor::Dress(s, theme, 100260, 100000, 1.0f, all);
                std::fprintf(f, "THEME %d %d\n", theme, view);
                auto write = [&](const DrawCmd& d) {
                    std::fprintf(f, "%d|%f|%f|%f|%f|%d,%d,%d,%d|%d,%d,%d,%d|%d|%d|%f|%f|%u|%f|%d|%d|%s\n", static_cast<int>(d.kind), d.x, d.y, d.w, d.h,
                                 d.color.r, d.color.g, d.color.b, d.color.a, d.color2.r, d.color2.g, d.color2.b, d.color2.a, d.gradient, d.vertical,
                                 d.radius, d.thickness, d.corners, d.scale, d.font, static_cast<int>(d.align), d.text.c_str());
                };
                decor::Around(s, theme, 100260, 1.0f, all, write);
                std::fprintf(f, "MASCOT\n");
                for (const DrawCmd& d : menu.Layout(s)) write(d);
            }
            {  // the window with the mouse, in the same theme: inside itself, and lighter or richer by the same dressing
                Style w = SidebarFrom(theme == 1 ? PrideStyle("MaluX", "\xE2\x99\xA5") : theme == 2 ? BoneStyle("MaluX", "\xE2\x99\xA5")
                          : theme == 3 ? YoruStyle("MaluX", "\xE2\x99\xA5") : theme == 4 ? PrideNightStyle("MaluX", "\xE2\x99\xA5")
                                                                                  : WatchDogsStyle("MaluX", "\xE2\x99\xA5"));
                w.y = 0.15f;
                w.searchIcon = "themes/search";
                const std::size_t bare = menu.Layout(w).size();
                decor::Dress(w, theme, 100260, 100000, 1.0f, all);
                CHECK(w.bannerTiles == 6 && w.bannerImage.find("_wide") != std::string::npos);
                CHECK(w.panelImage.empty() == (theme == 0));
                const auto list = menu.Layout(w);
                CHECK(list.size() > bare);
                for (const DrawCmd& d : list) {
                    CHECK(d.y >= w.y - 0.02f && d.y + d.h <= w.y + w.sideHeight + 0.03f);
                    CHECK(d.x >= w.x - 0.02f && d.x + d.w <= w.x + w.width + 0.02f);
                }
                if (f) {
                    std::fprintf(f, "THEME %d %d\n", theme, 10 + view);
                    auto write = [&](const DrawCmd& d) { DumpCmd(f, d); };
                    decor::Around(w, theme, 100260, 1.0f, all, write);
                    std::fprintf(f, "MASCOT %f %f\n", w.x, w.width);
                    for (const DrawCmd& d : list) write(d);
                }
            }
        }
    }
    if (f) {  // a gallery, with pictures of the folder
        Menu g("MaluX");
        Page& cars = g.AddPage("Carros esportivos");
        for (const char* n : {"0x074C429DDE950BC5", "0x0BB9FDEFC4BDE3DB", "0x10B562DEC1E138AA", "0x14A504B2366C4081", "0x1A57DBC37E9F7092", "0x218ED6596DF2B209", "0x253F459366E7DC59", "0x2C2AED8CDC208C27", "0x30034415462A23E1", "0x37BBC46694970469", "0x3D45E1E69EC09232", "0x40992EE4E6B8203D", "0x475005FA83394E3E", "0x49BCB0CD2D5CEE43", "0x4D7D198C1208432D", "0x51FE21298AB08763", "0x585D8E38D55ED8B4", "0x5CC62112F58B4E42", "0x65A46D35B8A9CFAD", "0x6D2E53BDC0867BE1", "0x72B512241F9BB986", "0x785D0AEFE4DFABBB", "0x7F6580222551992E", "0x82DB2B6C2C21A79A"})
            cars.Button(n, [] {}).Image(std::string("vehicles/") + n).Tag(n[1] == 'a' ? "Seu" : "", Color{90, 90, 100, 230});
        for (const char* n : {"Favoritos", "Jogador", "Ve\xC3\xAD" "culos", "Armas"}) g.Root().Submenu(n, cars);
        g.SetOpen(true);
        g.Handle(Action::Down), g.Handle(Action::Down), g.Handle(Action::Select);
        for (int theme = 0; theme <= 4; ++theme) {
            Style w = SidebarFrom(theme == 1 ? PrideStyle("MaluX") : theme == 2 ? BoneStyle("MaluX") : theme == 3 ? YoruStyle("MaluX") : theme == 4 ? PrideNightStyle("MaluX") : WatchDogsStyle("MaluX"));
            w.y = 0.15f;
            w.searchIcon = "themes/search";
            decor::Dress(w, theme, 100260, 100000, 1.0f, all);
            std::fprintf(f, "THEME %d 15\nMASCOT %f %f\n", theme, w.x, w.width);
            for (const DrawCmd& d : g.Layout(w)) DumpCmd(f, d);
        }
    }
    if (f) std::fclose(f);
    Translator() = nullptr;
    const char* dir = std::getenv("SHVI_DUMP_SOUNDS");
    for (int theme = 0; theme <= 4; ++theme)
        for (int sfx = 0; sfx < decor::kSfxCount; ++sfx)
            for (int note = 0; note < (sfx == 0 ? 5 : 1); ++note) {
                const auto pcm = decor::Synth(theme, static_cast<decor::Sfx>(sfx), note, decor::VolumeOf(2));
                int peak = 0;
                for (std::int16_t v : pcm) peak = std::max(peak, std::abs(static_cast<int>(v)));
                CHECK(!pcm.empty() && pcm.size() < static_cast<std::size_t>(decor::kRate) * 6 / 5);  // about a second at most
                CHECK(peak > 800 && peak < 32767 / 5);                                      // heard, and soft
                CHECK(std::abs(static_cast<int>(pcm.front())) < 60 && std::abs(static_cast<int>(pcm.back())) < 60);  // no click
                if (dir) {
                    const std::string name = std::string(dir) + "/t" + std::to_string(theme) + "_" + std::to_string(sfx) + "_" + std::to_string(note) + ".raw";
                    if (std::FILE* r = std::fopen(name.c_str(), "wb")) std::fwrite(pcm.data(), 2, pcm.size(), r), std::fclose(r);
                }
            }
}

// Another person's look: the game never applies SET_PLAYER_MODEL in this build, so the look options and
// Become someone stay hidden even with SHVI_EXPERIMENTAL_MODEL=1, and nothing is called.
void TestLookThroughModelWrapper() {
    _putenv_s("SHVI_EXPERIMENTAL_MODEL", "1");
    {
        Fixture fx;
        CHECK(fx.t.Find("player.lookwear")->hidden != nullptr && fx.t.Find("player.looknear")->hidden != nullptr &&
              fx.t.Find("player.lookown")->hidden != nullptr && fx.t.Find("player.lookother")->hidden != nullptr);
        shvi::ui::Menu menu("VI TRAINER");
        fx.t.BuildMenu(menu);
        bool who = false;
        for (const auto& it : menu.Root().Items())
            if (it.page && it.label != "Beta test" && it.label != "People")  // these hold Kerosene's switch, not the model wrapper
                for (const auto& sub : it.page->Items()) who = who || sub.label == "Become someone";
        CHECK(!who);
    }
    _putenv_s("SHVI_EXPERIMENTAL_MODEL", "");
}

// Become the nearest person: hidden without SHVI_EXPERIMENTAL_BECOME=1; with it, the core's switch (sentinel
// 0xFFFFFF04) gets the person's 16-byte reference and the result is read back from PLAYER_PED_ID.
void TestBecomeSomeone() {
    _putenv_s("SHVI_EXPERIMENTAL_BECOME", "");
    {
        Fixture off;
        CHECK(off.t.Find("player.become")->hidden != nullptr && off.t.Find("player.becomeback")->hidden != nullptr);
    }
    _putenv_s("SHVI_EXPERIMENTAL_BECOME", "1");
    {
        Fixture fx;
        CHECK(fx.t.Find("player.become")->hidden == nullptr);
        static int calls = 0;
        static std::vector<std::uint64_t> args;
        calls = 0; args.clear();
        fx.t.SetScriptCall([] { return true; }, [](std::uint32_t prog, std::uint32_t off, const std::uint64_t* a,
                                                 std::uint32_t n, std::uint64_t* ret, std::uint32_t retc) {
            CHECK(prog == 0x48391B87u && off == 0xFFFFFF04u && n == 2 && retc == 1);
            args.assign(a, a + n); ++calls; *ret = 0; return SHVI_OK;
        });
        fx.t.Activate("player.become");  // nobody near in the fixture, or refused: never a crash
        CHECK(calls <= 1);
        CHECK(fx.t.Status() == "Nobody within 30 m" || fx.t.Status() == "The game refused the switch (see shvi.log)");
        fx.t.Activate("player.becomeback");
        CHECK(fx.t.Status() == "You are already your own character");
    }
    _putenv_s("SHVI_EXPERIMENTAL_BECOME", "");
}


// SHVI_BENCH=1: how long the trainer's per-frame and per-refresh work takes (not a check; printed only).
void BenchMenu() {
    if (!std::getenv("SHVI_BENCH")) return;
    using clk = std::chrono::steady_clock;
    auto us = [](clk::duration d) { return std::chrono::duration_cast<std::chrono::microseconds>(d).count(); };
    Fixture fx;
    const int n = 200;
    auto t0 = clk::now();
    for (int i = 0; i < n; ++i) fx.t.Refresh();
    auto t1 = clk::now();
    for (int i = 0; i < n; ++i) { int u = 0; for (auto& f : fx.t.Features()) u += fx.t.Usable(f) ? 1 : 0; (void)u; }
    auto t2 = clk::now();
    for (int i = 0; i < n; ++i) fx.Frame();
    auto t3 = clk::now();
    shvi::ui::Menu menu("CHIEF VI");
    fx.t.BuildMenu(menu);
    auto t4 = clk::now();
    for (int i = 0; i < 20; ++i) { shvi::ui::Menu m("CHIEF VI"); fx.t.BuildMenu(m); }
    auto t5 = clk::now();
    menu.SetOpen(true);
    shvi::ui::Style st = shvi::ui::ViceGlassStyle("CHIEF VI");
    for (int i = 0; i < n; ++i) (void)menu.Layout(st);
    auto t6 = clk::now();
    for (int i = 0; i < n; ++i) (void)fx.t.Overlay();
    auto t7 = clk::now();
    std::size_t items = 0, pages = 0;
    std::function<void(const shvi::ui::Page&)> walk = [&](const shvi::ui::Page& pg) {
        ++pages;
        for (const auto& it : pg.Items()) { ++items; if (it.page) walk(*it.page); }
    };
    walk(menu.Root());
    std::printf("bench: %zu pages, %zu items, Item nothrow move %d, sizeof(Item) %zu\n", pages, items,
                (int)std::is_nothrow_move_constructible_v<shvi::ui::Item>, sizeof(shvi::ui::Item));
    std::printf("bench: Refresh %lld us, Usable loop %lld us, Tick %lld us, BuildMenu %lld us, Layout %lld us, Overlay %lld us\n",
                us(t1 - t0) / n, us(t2 - t1) / n, us(t3 - t2) / n, us(t5 - t4) / 20, us(t6 - t5) / n, us(t7 - t6) / n);
}

// v0.7.2: Remember menu values (Kerosene 0.11.0's Remember Options)
void TestLongListPick() {  // 2026-12-15: a long list opens on its own searchable page; picking sets it and runs OnPick
    shvi::ui::Menu menu("T");
    int v = 0, changed = 0, picked = 0;
    shvi::ui::Page& p = menu.AddPage("Looks");
    p.Choice("Outfit", &v, {"a", "b", "c", "d", "e", "f", "g", "h"}, [&] { ++changed; }).OnPick([&] { ++picked; });
    menu.Root().Submenu("Looks", p);
    shvi::ui::Page& search = menu.AddPage("Search");
    search.Searchable();
    search.Button("x", [] {});
    menu.SetOpen(true);
    menu.Handle(shvi::ui::Action::Select);  // Looks
    menu.Handle(shvi::ui::Action::Select);  // the list's own page
    CHECK(menu.Current().Title() == "Outfit" && menu.Current().IsSearchable() && menu.Current().Items().size() == 8);
    menu.Handle(shvi::ui::Action::Down);
    menu.Handle(shvi::ui::Action::Down);
    menu.Handle(shvi::ui::Action::Select);
    CHECK(v == 2 && changed == 1 && picked == 1 && menu.Current().Title() == "Looks");
    menu.OpenPage(search);  // typing on a page without a search opens the search of every option
    CHECK(menu.Searching());
}

void TestRememberValues() {
    const std::string file = (std::filesystem::temp_directory_path() / "fro_trainer_options_test.txt").string();
    std::remove(file.c_str());
    {
        Fixture fx;
        fx.t.SetOptionsFile(file);
        trainer::Feature* h = fx.t.Find("player.jumpheight");
        trainer::Feature* g = fx.t.Find("veh.grip");
        trainer::Feature* st = fx.t.Find("veh.apstyle");
        CHECK(h && g && st);
        h->i = 25; fx.t.Activate(*h);
        g->f = 2.5f; fx.t.Activate(*g);
        st->i = 2; fx.t.Activate(*st);
    }
    {
        Fixture fx;
        fx.t.SetOptionsFile(file);
        CHECK(fx.t.Find("player.jumpheight")->i == 10);  // not before 5 s in the game
        fx.Frame(1000);
        fx.Frame(5000);
        CHECK(fx.t.Find("player.jumpheight")->i == 25);
        CHECK(std::fabs(fx.t.Find("veh.grip")->f - 2.5f) < 0.001f);
        CHECK(fx.t.Find("veh.apstyle")->i == 2);
    }
    {
        Fixture fx;  // out-of-range values are clamped; off: nothing comes back
        std::FILE* f = std::fopen(file.c_str(), "w");
        std::fputs("player.jumpheight 999\nno.such.row 3\n", f);
        std::fclose(f);
        fx.t.SetOptionsFile(file);
        fx.Frame(1000);
        fx.Frame(5000);
        CHECK(fx.t.Find("player.jumpheight")->i == 50);
    }
    {
        Fixture fx;
        fx.t.SetOptionsFile(file);
        fx.t.settings.rememberValues = false;
        fx.Frame(1000);
        fx.Frame(5000);
        CHECK(fx.t.Find("player.jumpheight")->i == 10);
    }
    std::remove(file.c_str());
}

// v0.7.2: key bindings with Ctrl, Shift or Alt (Kerosene 0.11.0's Key Bindings)
void TestKeyBindings() {
    using T = trainer::Trainer;
    int e = -1, f5 = -1;
    for (std::size_t i = 0; i < T::KeyChoices().size(); ++i) {
        if (std::string(T::KeyChoices()[i].name) == "E") e = static_cast<int>(i);
        if (std::string(T::KeyChoices()[i].name) == "F5") f5 = static_cast<int>(i);
    }
    CHECK(e > 24 && f5 == 1);  // letters come after the old keys, whose indexes stay
    std::set<int> held;
    auto down = [&](int vk) { return held.count(vk) != 0; };
    held = {'E'};
    CHECK(T::KeyPressed(down, e, 0) && !T::KeyPressed(down, e, 3));
    held = {'E', 0x12};  // Alt+E
    CHECK(!T::KeyPressed(down, e, 0) && T::KeyPressed(down, e, 3) && !T::KeyPressed(down, e, 1));
    held = {0x74, 0x10};  // Shift+F5: an F key with no modifier picked runs as before
    CHECK(T::KeyPressed(down, f5, 0) && T::KeyPressed(down, f5, 2));
    CHECK(T::KeyLabel(e, 3) == "Alt+E" && T::KeyLabel(f5, 0) == "F5");
}

// v0.7.2: Auto drive needs the driver's seat and a waypoint
void TestAutoDriveNeedsDriver() {
    Fixture fx;
    const int before = Count("TASK_VEHICLE_DRIVE_TO_COORD");
    fx.t.Activate("veh.apwaypoint");  // on foot: nothing
    CHECK(Count("TASK_VEHICLE_DRIVE_TO_COORD") == before);
}

// Car editor: the car's categories are read when the player gets in, each row fits its parts live (the one fitted
// before taken off first), Stock takes it off, and nothing is fitted once the player has left that car.
void TestCarEditor() {
    using trainer::Trainer;
    // every known category name hashes to its value, and no value is listed twice
    {
        int bad = 0;
        std::set<std::uint32_t> seen;
        for (const auto& p : trainer::kPartNames) {
            if (trainer::HashName32(p.name) != p.hash || !seen.insert(p.hash).second) ++bad;
        }
        CHECK(bad == 0);
        CHECK(seen.size() == std::size(trainer::kPartNames));
    }
    CHECK(Trainer::PrettyPart("bumper_f") == "Bumper front");
    CHECK(Trainer::PrettyPart("lights_rims_rear") == "Lights rims rear");
    CHECK(Trainer::PartGroup("stickers_headlight") == "Lights");
    CHECK(Trainer::PartGroup("calipers_front") == "Wheels and brakes");
    CHECK(Trainer::PartGroup("engine_wear") == "Wear and dirt");
    CHECK(Trainer::PartGroup("bumper_r") == "Body");
    CHECK(Trainer::PartGroup("") == "Not named yet");
    CHECK(Trainer::PartGroup("Headlights") == "Lights");  // the garage's display names have capitals
    CHECK(Trainer::PartGroup("Underglow Front") == "Lights");
    CHECK(Trainer::PartGroup("Window Tints") == "Body");
    CHECK(Trainer::PartGroup("Steering Wheel") == "Interior");
    // GitHub #12: the game's size and fitment categories on their own, first; rims and lights stay where they were
    CHECK(Trainer::PartGroup("wheel_rim_size_front") == "Wheel size and fitment");
    CHECK(Trainer::PartGroup("wheel_camber_rear") == "Wheel size and fitment");
    CHECK(Trainer::PartGroup("tyres_wall") == "Wheel size and fitment");
    CHECK(Trainer::PartGroup("tyre_presets_rear") == "Wheel size and fitment");
    CHECK(Trainer::PartGroup("rims_front") == "Wheels and brakes");
    CHECK(Trainer::PartGroup("lights_rims") == "Lights");

    Fixture fx;
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    g_results[H("VI_VEHICLE_MOD_LIST")] = {2};  // two categories, two parts each (the fake host writes no hashes: 0)
    fx.Frame(600);
    CHECK(Count("VI_VEHICLE_MOD_LIST") == 0);  // not read while the editor is not open

    shvi::ui::Menu first("VI TRAINER");
    fx.t.BuildMenu(first);
    for (const auto& it : first.Root().Items())
        if (it.label == "Vehicles")
            for (const auto& v : it.page->Items())
                if (v.label == "Car editor" && !v.page->Items().empty()) v.page->Items()[0].onSelect();  // "Read this car again"
    CHECK(Count("VI_VEHICLE_MOD_LIST") == 3);  // the categories, then each one's parts

    shvi::ui::Menu menu("VI TRAINER");
    fx.t.BuildMenu(menu);
    const shvi::ui::Page* veh = nullptr;
    const shvi::ui::Page* ed = nullptr;
    for (const auto& it : menu.Root().Items())
        if (it.label == "Vehicles") veh = it.page;
    CHECK(veh != nullptr);
    if (!veh) return;
    for (const auto& it : veh->Items())
        if (it.label == "Car editor") ed = it.page;
    CHECK(ed != nullptr);
    if (!ed) return;
    std::vector<const shvi::ui::Item*> rows;
    const shvi::ui::Page* unnamed = nullptr;  // the fake host's categories have no name: on their own page
    for (const auto& it : ed->Items()) {
        if (it.kind == shvi::ui::Item::Choice) rows.push_back(&it);
        if (it.kind == shvi::ui::Item::Submenu && it.label.rfind("Categories not named yet", 0) == 0) unnamed = it.page;
    }
    CHECK(rows.empty() && unnamed != nullptr);
    if (unnamed)
        for (const auto& it : unnamed->Items())
            if (it.kind == shvi::ui::Item::Choice) rows.push_back(&it);
    CHECK(rows.size() == 2);
    if (rows.empty()) return;
    const shvi::ui::Item& row = *rows[0];
    CHECK(row.options.size() == 3 && row.options[0] == "Stock");
    CHECK(row.options[1] == "Part 1/2");  // no name for the part (hash 0 in the fake host)

    *row.ival = 1;
    row.onSelect();
    CHECK(Count("_0xF8D9720AB9633C40") == 1 && Count("_0xBAF45734DD937C4E") == 0);
    CHECK(Count("VI_VEHICLE_APPLY_VARIATION") == 1);
    fx.Frame(400);  // a row changed again waits its gap (300 ms)
    *row.ival = 2;
    row.onSelect();
    CHECK(Count("_0xBAF45734DD937C4E") == 1 && Count("_0xF8D9720AB9633C40") == 2);
    fx.Frame(400);
    *row.ival = 0;
    row.onSelect();
    CHECK(Count("_0xBAF45734DD937C4E") == 2 && Count("_0xF8D9720AB9633C40") == 2);

    g_results[H("GET_VEHICLE_PED_IS_USING")] = {0, 0};  // got out
    fx.Frame(600);
    *row.ival = 1;
    row.onSelect();
    CHECK(Count("_0xF8D9720AB9633C40") == 2);  // not fitted on a car the player is not in

    // a car with more than 256 categories (seen in game): each list that does not fit is read again, whole
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    g_results[H("VI_VEHICLE_MOD_LIST")] = {300};
    fx.Frame(600);
    const int before = Count("VI_VEHICLE_MOD_LIST");
    shvi::ui::Menu third("VI TRAINER");
    fx.t.BuildMenu(third);
    for (const auto& it : third.Root().Items())
        if (it.label == "Vehicles")
            for (const auto& v : it.page->Items())
                if (v.label == "Car editor" && !v.page->Items().empty()) v.page->Items()[0].onSelect();
    CHECK(Count("VI_VEHICLE_MOD_LIST") - before == 2 + 300 * 2);
    const Call* big = Last("VI_VEHICLE_MOD_LIST");
    CHECK(big && big->args.size() >= 5 && big->args[4] == 300);  // the second read has room for all 300
}

// Car editor, specialist shops: with shvi\trainer_partshops.txt the page names the car's shop kind, each part shows
// its kinds, and "Show parts from" keeps one kind's parts, the fitted one keeping its place and fit still working.
void TestCarEditorShops() {
    using trainer::Trainer;
    CHECK(Trainer::ShopKindsText(0) == "");
    CHECK(Trainer::ShopKindsText(1ull << 10) == "Tuner");
    CHECK(Trainer::ShopKindsText((1ull << 2) | (1ull << 10)) == "Luxury, Tuner");
    CHECK(Trainer::ShopKindsText((1ull << 0) | (1ull << 2) | (1ull << 4) | (1ull << 10)) == "Donk, Luxury +2");
    CHECK(Trainer::ShopKindsText(1ull << 17) == "Special");  // a bit no known shop uses

    // the fake host's parts all hash 0 and its car's model key is 0x5EED
    const auto path = (std::filesystem::temp_directory_path() / "chiev_test_partshops.txt").string();
    if (std::FILE* f = std::fopen(path.c_str(), "w")) {
        std::fputs("# Parts\n0x00000000 0x400\n0x12345678 0x\n# Cars\n0x0000000000005EED 0x404\n", f);
        std::fclose(f);
    }
    Fixture fx;
    fx.t.SetPartShopsFile(path);
    std::filesystem::remove(path);
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    g_results[H("GET_ENTITY_MODEL")] = {0x5EEDu};
    g_results[H("VI_VEHICLE_MOD_LIST")] = {2};
    fx.Frame(600);  // the player is seen in the car
    auto editor =[&](shvi::ui::Menu& m) -> const shvi::ui::Page* {
        fx.t.BuildMenu(m);
        for (const auto& it : m.Root().Items())
            if (it.label == "Vehicles")
                for (const auto& v : it.page->Items())
                    if (v.label == "Car editor") return v.page;
        return nullptr;
    };
    shvi::ui::Menu first("VI TRAINER");
    if (const auto* p = editor(first); p && !p->Items().empty()) p->Items()[0].onSelect();  // "Read this car again"

    shvi::ui::Menu menu("VI TRAINER");
    const shvi::ui::Page* ed = editor(menu);
    CHECK(ed != nullptr);
    if (!ed) return;
    const shvi::ui::Item* specialist = nullptr;
    const shvi::ui::Item* filter = nullptr;
    const shvi::ui::Page* unnamed = nullptr;
    for (const auto& it : ed->Items()) {
        if (it.label.rfind("This car's specialist", 0) == 0) specialist = &it;
        if (it.label == "Show parts from") filter = &it;
        if (it.kind == shvi::ui::Item::Submenu && it.label.rfind("Categories not named yet", 0) == 0) unnamed = it.page;
    }
    CHECK(specialist && specialist->label == "This car's specialist: Luxury, Tuner");
    CHECK(filter && filter->options.size() == 2);  // every shop, then the one kind its 4 parts carry
    if (!filter || filter->options.size() != 2 || !unnamed) return;
    CHECK(filter->options[0] == "Every shop" && filter->options[1] == "Tuner, this car's (4)");
    const shvi::ui::Item* row = nullptr;
    for (const auto& it : unnamed->Items())
        if (it.kind == shvi::ui::Item::Choice) { row = &it; break; }
    CHECK(row && row->options.size() == 3 && row->options[1] == "Part 1/2 [Tuner]");
    if (!row) return;
    *row->ival = 2;
    row->onSelect();
    CHECK(Count("_0xF8D9720AB9633C40") == 1);

    // only the Tuner parts: the same two, the one fitted still chosen in its row
    *filter->ival = 1;
    filter->onSelect();
    shvi::ui::Menu again("VI TRAINER");
    const shvi::ui::Page* ed2 = editor(again);
    const shvi::ui::Page* unnamed2 = nullptr;
    if (ed2)
        for (const auto& it : ed2->Items())
            if (it.kind == shvi::ui::Item::Submenu && it.label.rfind("Categories not named yet", 0) == 0) unnamed2 = it.page;
    CHECK(unnamed2 != nullptr);
    if (!unnamed2) return;
    const shvi::ui::Item* row2 = nullptr;
    for (const auto& it : unnamed2->Items())
        if (it.kind == shvi::ui::Item::Choice) { row2 = &it; break; }
    CHECK(row2 && row2->options.size() == 3 && *row2->ival == 2);
}

// Car editor tools on a car with two categories: the spoiler (A1, A2) and an unnamed one (B1, B2 "Red LEDs",
// B3 "Donk Build - Elite"). Spoilers fit again, each fit logged before and after with the car's items around a
// spoiler; red LEDs, pro builds, saved looks, everything stock and the random look go through the same fit.
// The editor reads the car's own parts (VI_VEHICLE_ITEMS_READ): Stock puts them back, a saved look keeps the whole car
// and putting it on undoes every change made since (the game, 2026-12-13: a look kept only the one part fitted here).
void TestCarEditorCarParts() {
    const auto looks = (std::filesystem::temp_directory_path() / "chiev_test_carlooks3.txt").string();
    std::filesystem::remove(looks);
    constexpr std::uint32_t kCol = 0xC0, kLed = 0xD0, kX = 0xE0, kZ = 0xF0, kTrackerSlot = 0x8C570222u;
    const std::map<std::uint32_t, std::vector<std::uint32_t>> rows = {
        {kCol, {0xC1, 0xC2, 0xC3}}, {kLed, {0xD1, 0xD2}}, {kX, {0xE1, 0xE2}}, {kZ, {0xF1, 0xF2}}};
    std::map<std::uint32_t, std::uint32_t> car = {{kCol, 0xC2}, {kLed, 0xD1}, {kZ, 0xF9}, {kTrackerSlot, 0xBCD8A25Fu}};
    const std::map<std::uint32_t, std::uint32_t> asItCame = car;
    auto rowOf = [&](std::uint32_t part) -> std::uint32_t {
        for (const auto& [c, v] : rows)
            for (std::uint32_t x : v)
                if (x == part) return c;
        return part == 0xF9 ? kZ : 0;
    };
    Fixture fx;
    fx.t.SetCarLooksFile(looks);
    g_bound.insert(H("VI_VEHICLE_ITEMS_READ"));
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    g_results[H("GET_ENTITY_MODEL")] = {0xBEEFu};
    g_onCall = [&](std::uint64_t h, const std::vector<std::uint64_t>& a) {
        if (h == H("VI_VEHICLE_MOD_LIST") && a.size() >= 5) {
            std::vector<std::uint32_t> v;
            if (a[2] == 0) {
                for (const auto& [c, parts] : rows) v.push_back(c);
            } else if (auto it = rows.find(static_cast<std::uint32_t>(a[2])); it != rows.end()) {
                v = it->second;
            }
            auto* out = reinterpret_cast<std::uint32_t*>(a[3]);
            for (std::size_t i = 0; i < v.size() && i < a[4]; ++i) out[i] = v[i];
            g_ret[0] = v.size();
        } else if (h == H("VI_VEHICLE_ITEMS_READ") && a.size() >= 4) {
            auto* out = reinterpret_cast<std::uint32_t*>(a[2]);
            std::uint64_t n = 0;
            for (const auto& [slot, key] : car) {
                if (n < a[3]) {
                    out[2 * n] = slot;
                    out[2 * n + 1] = key;
                }
                ++n;
            }
            g_ret[0] = n;
        } else if (h == H("_0xF8D9720AB9633C40") && a.size() >= 3) {  // fit: in the place of the part there
            const auto part = static_cast<std::uint32_t>(a[2]);
            if (std::uint32_t c = rowOf(part)) car[c] = part;
        } else if (h == H("_0xBAF45734DD937C4E") && a.size() >= 3) {  // remove
            const auto part = static_cast<std::uint32_t>(a[2]);
            if (auto it = car.find(rowOf(part)); it != car.end() && it->second == part) car.erase(it);
        }
    };
    fx.Frame(600);
    std::unique_ptr<shvi::ui::Menu> menu;
    auto item = [&](const std::string& label) -> const shvi::ui::Item* {
        menu = std::make_unique<shvi::ui::Menu>("VI TRAINER");
        fx.t.BuildMenu(*menu);
        const shvi::ui::Page* ed = nullptr;
        for (const auto& it : menu->Root().Items())
            if (it.label == "Vehicles")
                for (const auto& v : it.page->Items())
                    if (v.label == "Car editor") ed = v.page;
        if (!ed) return nullptr;
        for (const auto& it : ed->Items())
            if (it.label == label) return &it;
        for (const auto& it : ed->Items())
            if (it.kind == shvi::ui::Item::Submenu && it.label.rfind("Categories not named yet", 0) == 0)
                for (const auto& u : it.page->Items())
                    if (u.label == label) return &u;
        return nullptr;
    };
    auto pick = [&](const char* row, int sel) {
        const shvi::ui::Item* r = item(row);
        CHECK(r != nullptr);
        if (!r) return;
        fx.Frame(400);  // a player's pace: a row changed again waits its gap (300 ms)
        *r->ival = sel;
        r->onSelect();
    };
    auto logged = [&](const char* s) {
        for (const auto& l : g_log)
            if (l.find(s) != std::string::npos) return true;
        return false;
    };
    auto fitsOf = [&](std::uint32_t part) {
        int n = 0;
        for (const auto& c : g_calls)
            if (c.hash == H("_0xF8D9720AB9633C40") && c.args.size() >= 3 && static_cast<std::uint32_t>(c.args[2]) == part) ++n;
        return n;
    };
    if (const auto* r = item("Read this car again")) r->onSelect();
    CHECK(logged("the car has 4 parts on, 3 in the editor's categories (2 of them in their row)"));
    // the car's own part shows as Stock
    const shvi::ui::Item* col = item("Category 000000C0");
    CHECK(col && *col->ival == 0);

    // the whole car saved, the tracker (not an editor category) left out
    if (const auto* s = item("Save this look")) s->onSelect();
    std::string saved;
    if (std::FILE* f = std::fopen(looks.c_str(), "r")) {
        char line[512] = {};
        if (std::fgets(line, sizeof(line), f)) saved = line;
        std::fclose(f);
    }
    CHECK(saved.rfind("0x000000000000BEEF|Look 1|full| 0x000000C0:0x000000C2 0x000000D0:0x000000D1 0x000000F0:0x000000F9", 0) == 0);
    // the same car again is not a second look
    if (const auto* s = item("Save this look")) s->onSelect();
    {
        int lines = 0;
        if (std::FILE* f = std::fopen(looks.c_str(), "r")) {
            char line[512];
            while (std::fgets(line, sizeof(line), f)) ++lines;
            std::fclose(f);
        }
        CHECK(lines == 1 && logged("not saved, the same as Look 1"));
    }

    // changes: another colour (the car's own is replaced, not taken off first), a new part, other lights, a part in the
    // row whose own part the row does not offer
    pick("Category 000000C0", 1);
    pick("Category 000000E0", 2);
    pick("Category 000000D0", 2);
    pick("Category 000000F0", 1);
    CHECK(car[kCol] == 0xC1 && car[kX] == 0xE2 && car[kLed] == 0xD2 && car[kZ] == 0xF1);
    CHECK(Count("_0xBAF45734DD937C4E") == 0);

    // putting the look on gives back the car as it was saved
    if (const auto* p = item("Put it on")) p->onSelect();
    CHECK(car == asItCame);
    CHECK(logged("Look 1 put on: 3 fitted, 1 taken off, 0 already there, 0 not on this car"));
    CHECK(item("Category 000000C0") && *item("Category 000000C0")->ival == 0);

    // putting it on again changes nothing
    const std::size_t calls = g_calls.size();
    if (const auto* p = item("Put it on")) p->onSelect();
    CHECK(car == asItCame);
    CHECK(logged("Look 1 put on: 0 fitted, 0 taken off, 4 already there, 0 not on this car"));
    int changes = 0;
    for (std::size_t k = calls; k < g_calls.size(); ++k)
        changes += (g_calls[k].hash == H("_0xF8D9720AB9633C40") || g_calls[k].hash == H("_0xBAF45734DD937C4E")) ? 1 : 0;
    CHECK(changes == 0);

    // undo every change: the same, from what the car had when the editor read it
    pick("Category 000000C0", 3);
    pick("Category 000000F0", 2);
    pick("Category 000000E0", 1);
    CHECK(car[kCol] == 0xC3 && car[kZ] == 0xF2 && car[kX] == 0xE1);
    const int f9 = fitsOf(0xF9);
    if (const auto* u = item("Undo every change")) u->onSelect();
    CHECK(car == asItCame);
    CHECK(fitsOf(0xF9) == f9 + 1);  // the car's own part, put back though its row does not list it

    // Stock in one row: that row only
    pick("Category 000000C0", 1);
    pick("Category 000000D0", 2);
    if (const auto* r = item("Category 000000D0")) {  // the same row again at once: fitted once its gap has passed
        *r->ival = 0;
        r->onSelect();
    }
    CHECK(car[kLed] == 0xD2 && car[kCol] == 0xC1);
    fx.Frame(400);
    CHECK(car[kLed] == 0xD1 && car[kCol] == 0xC1);
    std::filesystem::remove(looks);
}

void TestCarEditorTools() {
    using trainer::Trainer;
    CHECK(Trainer::PartGroup("Leather / Mock Crocodile Leather ...") == "Interior");
    CHECK(Trainer::PartGroup("Painted / Black Plastic ...") == "Paint and materials");
    CHECK(Trainer::PartGroup("Gloss / Smooth Gloss / Solid Metallic ...") == "Paint and materials");
    CHECK(Trainer::PartGroup("Carbon Hood") == "Body");  // the piece first, its material second
    CHECK(Trainer::PartGroup("bike_mudguard_f") == "Body");
    CHECK(Trainer::PartGroup("Twin Stripe / Bolt Racer ...") == "Stickers, plates and livery");

    const auto dir = std::filesystem::temp_directory_path();
    const auto names = (dir / "chiev_test_partnames2.txt").string();
    const auto looks = (dir / "chiev_test_carlooks.txt").string();
    std::filesystem::remove(looks);
    if (std::FILE* f = std::fopen(names.c_str(), "w")) {
        std::fputs("0x000000B2 Red LEDs\n0x000000B3 Donk Build - Elite\n", f);
        std::fclose(f);
    }
    constexpr std::uint32_t kSpoiler = 0x8CB81681u, kOther = 0x11111111u;
    Fixture fx;
    fx.t.SetPartNamesFile(names);
    fx.t.SetCarLooksFile(looks);
    std::filesystem::remove(names);
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    g_results[H("GET_ENTITY_MODEL")] = {0xC0FFEEu};
    g_onCall = [&](std::uint64_t h, const std::vector<std::uint64_t>& a) {
        if (h != H("VI_VEHICLE_MOD_LIST") || a.size() < 5) return;
        std::vector<std::uint32_t> v;
        if (a[2] == 0) v = {kSpoiler, kOther};
        else if (a[2] == kSpoiler) v = {0xA1, 0xA2};
        else if (a[2] == kOther) v = {0xB1, 0xB2, 0xB3};
        auto* out = reinterpret_cast<std::uint32_t*>(a[3]);
        for (std::size_t i = 0; i < v.size() && i < a[4]; ++i) out[i] = v[i];
        g_ret[0] = v.size();
    };
    fx.Frame(600);
    std::unique_ptr<shvi::ui::Menu> menu;
    const shvi::ui::Page* ed = nullptr;
    auto build = [&] {
        menu = std::make_unique<shvi::ui::Menu>("VI TRAINER");
        fx.t.BuildMenu(*menu);
        ed = nullptr;
        for (const auto& it : menu->Root().Items())
            if (it.label == "Vehicles")
                for (const auto& v : it.page->Items())
                    if (v.label == "Car editor") ed = v.page;
    };
    // an item of the editor page or of its "not named yet" page
    auto item = [&](const std::string& label) -> const shvi::ui::Item* {
        build();
        if (!ed) return nullptr;
        for (const auto& it : ed->Items())
            if (it.label == label) return &it;
        for (const auto& it : ed->Items())
            if (it.kind == shvi::ui::Item::Submenu && it.label.rfind("Categories not named yet", 0) == 0)
                for (const auto& u : it.page->Items())
                    if (u.label == label) return &u;
        return nullptr;
    };
    auto fits = [&](std::uint32_t part) {  // how many times this part was fitted
        int n = 0;
        for (const auto& c : g_calls)
            if (c.hash == H("_0xF8D9720AB9633C40") && c.args.size() >= 3 && static_cast<std::uint32_t>(c.args[2]) == part) ++n;
        return n;
    };
    auto removes = [&](std::uint32_t part) {
        int n = 0;
        for (const auto& c : g_calls)
            if (c.hash == H("_0xBAF45734DD937C4E") && c.args.size() >= 3 && static_cast<std::uint32_t>(c.args[2]) == part) ++n;
        return n;
    };
    auto logged = [&](const char* s) {
        for (const auto& l : g_log)
            if (l.find(s) != std::string::npos) return true;
        return false;
    };
    if (const auto* r = item("Read this car again")) r->onSelect();

    // the spoiler row fits, logged begin / end
    const shvi::ui::Item* spoiler = item("Spoiler");
    CHECK(spoiler && spoiler->options.size() == 3);
    if (!spoiler) return;
    *spoiler->ival = 1;
    spoiler->onSelect();
    CHECK(fits(0xA1) == 1);
    CHECK(logged("fit part 0x000000A1 (category 0x8CB81681, spoiler)") && logged("fit part 0x000000A1: end"));
    CHECK(logged("refresh the car: begin") && logged("refresh the car: end"));

    // red LEDs, by name
    if (const auto* r = item("Red LED headlights")) r->onSelect();
    CHECK(fits(0xB2) == 1);
    // pro builds: one, fitted in its row (the red LEDs come off first: same row)
    const shvi::ui::Item* pro = item("Pro build");
    CHECK(pro && pro->options.size() == 2 && pro->options[1] == "Donk Build - Elite");
    if (pro) {
        *pro->ival = 1;
        pro->onSelect();
    }
    CHECK(fits(0xB3) == 1 && removes(0xB2) == 1);
    // pro builds are spaced 1.2 s: scrolling past one fits only where it stops
    if (pro) {
        *pro->ival = 0;
        pro->onSelect();
        *pro->ival = 1;
        pro->onSelect();
        *pro->ival = 0;
        pro->onSelect();
    }
    CHECK(removes(0xB3) == 0);
    fx.Frame(600);
    CHECK(removes(0xB3) == 0);
    fx.Frame(700);
    CHECK(removes(0xB3) == 1 && fits(0xB3) == 1);

    // without the car's own parts (an older core): save, undo and put on refuse, and change nothing
    const std::size_t before = g_calls.size();
    if (const auto* s = item("Save this look")) s->onSelect();
    if (const auto* s = item("Undo every change")) s->onSelect();
    CHECK(!std::filesystem::exists(looks));
    CHECK(item("Saved look") == nullptr);
    int changed = 0;
    for (std::size_t k = before; k < g_calls.size(); ++k)
        changed += (g_calls[k].hash == H("_0xF8D9720AB9633C40") || g_calls[k].hash == H("_0xBAF45734DD937C4E")) ? 1 : 0;
    CHECK(changed == 0);
    // an older look in the file is listed, but not put on
    if (std::FILE* f = std::fopen(looks.c_str(), "w")) {
        std::fputs("0x0000000000C0FFEE|Look 1| 0x8CB81681:0x000000A1\n", f);
        std::fclose(f);
    }
    fx.t.SetCarLooksFile(looks);
    if (const auto* r = item("Read this car again")) r->onSelect();
    const shvi::ui::Item* look = item("Saved look");
    CHECK(look && look->options.size() == 1 && look->options[0] == "Look 1 (1 parts)");
    const int a1 = fits(0xA1);
    if (const auto* p = item("Put it on")) p->onSelect();
    CHECK(fits(0xA1) == a1);

    // random look: never the spoiler, never a build; only B1 or B2 in the other row
    const int a = fits(0xA1) + fits(0xA2), b = fits(0xB1) + fits(0xB2), c = fits(0xB3);
    if (const auto* r = item("Random look")) r->onSelect();
    CHECK(fits(0xA1) + fits(0xA2) == a && fits(0xB3) == c && fits(0xB1) + fits(0xB2) == b + 1);

    // deleting the look rewrites the file without it
    if (const auto* d = item("Delete it")) d->onSelect();
    CHECK(std::filesystem::exists(looks) && std::filesystem::file_size(looks) == 0);
    CHECK(item("Saved look") == nullptr);
    std::filesystem::remove(looks);
}

// SHVI_PT_CHECK=<pt.txt>: the menu in Portuguese, Lucia's outfits row as the game shows it
void PtCheck() {
    const char* path = std::getenv("SHVI_PT_CHECK");
    if (!path) return;
    trainer::lang::Table t;
    if (!t.Load(path)) { std::printf("PT: no file\n"); return; }
    std::printf("PT: %zu texts\n", t.Size());
    Fixture fx;
    shvi::ui::Translator() = trainer::lang::MakeTranslator(t, false);
    shvi::ui::Menu menu("VI TRAINER");
    fx.t.BuildMenu(menu);
    for (const auto& it : menu.Root().Items()) {
        if (!it.page) continue;
        for (const auto& sub : it.page->Items())
            if (sub.kind == shvi::ui::Item::Choice && sub.options.size() > 50)
                std::printf("PT: [%s] %s: %zu options, first '%s', image %d\n", it.label.c_str(), sub.label.c_str(), sub.options.size(),
                            sub.options[0].c_str(), sub.imageFn ? 1 : 0);
    }
    menu.SetOpen(true);
    menu.OpenPage(*fx.t.SearchAllPage());
    for (const char* q : {"car", "carro", "dinheiro", "policia", "vestido", "tema", "som", "vida", "voar", "arma", "roupa", "teleporte", "imortal", "helicopetro", "rastreador"}) {
        const_cast<shvi::ui::Page&>(menu.Current()).SetFilter(q);
        std::printf("PT '%s' (%zu):", q, menu.Current().Items().size());
        for (std::size_t i = 0; i < menu.Current().Items().size() && i < 6; ++i)
            std::printf("  %s [%s]", menu.Current().Items()[i].label.c_str(), menu.Current().Items()[i].where.c_str());
        std::printf("\n");
    }
    shvi::ui::Translator() = nullptr;
}

int main() {
    PtCheck();
    std::setvbuf(stdout, nullptr, _IONBF, 0);  // a crash still shows the tests that ran
    BenchMenu();
    std::printf("> TestCarEditor\n"); TestCarEditor();
    std::printf("> TestCarEditorShops\n"); TestCarEditorShops();
    std::printf("> TestCarEditorTools\n"); TestCarEditorTools();
    std::printf("> TestCarEditorCarParts\n"); TestCarEditorCarParts();
    std::printf("> TestMetaTable\n"); TestMetaTable();
    std::printf("> TestEveryNeedIsANamedNative\n"); TestEveryNeedIsANamedNative();
    std::printf("> TestNothingBoundMeansNothingCalled\n"); TestNothingBoundMeansNothingCalled();
    std::printf("> TestMissingNativeDisablesOnlyItsFeatures\n"); TestMissingNativeDisablesOnlyItsFeatures();
    std::printf("> TestExperimentalGate\n"); TestExperimentalGate();
    std::printf("> TestGodModeCellsAndReapply\n"); TestGodModeCellsAndReapply();
    std::printf("> TestHeal\n"); TestHeal();
    std::printf("> TestNeverWanted\n"); TestNeverWanted();
    std::printf("> TestVehicleFeaturesNeedAVehicle\n"); TestVehicleFeaturesNeedAVehicle();
    std::printf("> TestTeleportMovesTheVehicleWhenDriving\n"); TestTeleportMovesTheVehicleWhenDriving();
    std::printf("> TestWaypoint\n"); TestWaypoint();
    std::printf("> TestEngineTeleportKeepsTheCar\n"); TestEngineTeleportKeepsTheCar();
    std::printf("> TestMissionStart\n"); TestMissionStart();
    std::printf("> TestTimeAndWeather\n"); TestTimeAndWeather();
    std::printf("> TestWorldUsesNearbyEntitiesOnly\n"); TestWorldUsesNearbyEntitiesOnly();
    std::printf("> TestPedCashBlocked\n"); TestPedCashBlocked();
    std::printf("> TestCashFindsJasonsCarriedItem\n"); TestCashFindsJasonsCarriedItem();
    std::printf("> TestMenuBuilds\n"); TestMenuBuilds();
    std::printf("> TestClothesAndNames\n"); TestClothesAndNames();
    std::printf("> TestSearch\n"); TestSearch();
    std::printf("> TestMouseWindow\n"); TestMouseWindow();
    std::printf("> TestThemeDecor\n"); TestThemeDecor();
    std::printf("> TestMenuSizeIsKept\n"); TestMenuSizeIsKept();
    std::printf("> TestFirstPerson\n"); TestFirstPerson();
    std::printf("> TestFirstPersonEntry\n"); TestFirstPersonEntry();
    std::printf("> TestRememberMods\n"); TestRememberMods();
    std::printf("> TestVehicleCatalogPages\n"); TestVehicleCatalogPages();
    std::printf("> TestVehiclePresets\n"); TestVehiclePresets();
    std::printf("> TestStatusLine\n"); TestStatusLine();
    std::printf("> TestWeaponGiveThroughWrapper\n"); TestWeaponGiveThroughWrapper();
    std::printf("> TestCarClasses\n"); TestCarClasses();
    std::printf("> TestJasonVehicleRegistration\n"); TestJasonVehicleRegistration();
    std::printf("> TestSetWantedAndVitals\n"); TestSetWantedAndVitals();
    std::printf("> TestAsyncFeaturesAreBlocked\n"); TestAsyncFeaturesAreBlocked();
    std::printf("> TestSpawnThroughScriptWrappers\n"); TestSpawnThroughScriptWrappers();
    std::printf("> TestExperimentalVehicleUsesScriptAndPinOnly\n"); TestExperimentalVehicleUsesScriptAndPinOnly();
    std::printf("> TestNoclipHoldsStillWithoutInput\n"); TestNoclipHoldsStillWithoutInput();
    std::printf("> TestLanguages\n"); TestLanguages();
    std::printf("> TestLookThroughModelWrapper\n"); TestLookThroughModelWrapper();
    std::printf("> TestBecomeSomeone\n"); TestBecomeSomeone();
    std::printf("> TestLongListPick\n"); TestLongListPick();
    std::printf("> TestRememberValues\n"); TestRememberValues();
    std::printf("> TestKeyBindings\n"); TestKeyBindings();
    std::printf("> TestAutoDriveNeedsDriver\n"); TestAutoDriveNeedsDriver();
    std::printf("> TestExperimentalKeptForOldSettings\n"); TestExperimentalKeptForOldSettings();
    std::printf("trainer tests: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
