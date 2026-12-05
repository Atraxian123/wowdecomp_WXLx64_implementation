// End-to-end test of the spell visual extra module through the C ABI, and of its sidecar parser.
//
//   R=<repo root>; M=$R/Engine/Source/WXLModules/SpellVisualExtra; T=$R/Tools/WxlModuleTest
//   g++ -std=c++17 -O1 -fPIC -shared -fvisibility=hidden -I $R/Engine/Source/WXL/Sdk -I $M $M/*.cpp -o libwxl_spellvisualextra.so
//   g++ -std=c++17 -O1 -I $R/Engine/Source/WXL/Sdk -I $M $T/spell_visual_extra_test.cpp -ldl -o spell_visual_extra_test
//   ./spell_visual_extra_test ./libwxl_spellvisualextra.so        (run it in an empty scratch folder: it writes WXL/SpellVisualExtra.csv)
//
// The host plays the core: it lists casting units and the targets of their casts, answers which SpellVisual ids a spell has,
// and records every kit the module asks it to play or clear. The test drives the per-frame tick by hand.
#include "SpellVisualExtraCsv.h"
#include "wxl_api.h"

#include <dlfcn.h>
#include <sys/stat.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace
{
    int g_failed = 0;
    void Check(bool ok, const char* what) { std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what); if (!ok) ++g_failed; }

    // ---------------------------------------------------------------------------------------------- the fake core
    std::vector<std::string> g_log;
    std::map<std::string, int> g_ini;                    // "Key" -> value in [SpellVisualExtra]
    uint64_t g_iniStamp = 1;
    WxlSpellVisualTickFn g_tick = nullptr;

    struct PlayCall { WxlSpellVisualPlay p; };
    struct ClearCall { uint64_t host; uint32_t spell, kit, flags; };
    std::vector<PlayCall> g_plays;
    std::vector<ClearCall> g_clears;

    std::vector<WxlSpellAreaCaster> g_casters;
    std::map<uint64_t, WxlSpellAreaPending> g_pending;   // keyed by caster guid
    std::map<uint64_t, std::vector<float>> g_poses;      // guid -> x, y, z
    std::map<uint32_t, std::vector<uint32_t>> g_visuals; // spell id -> its SpellVisual ids
    std::map<uint32_t, float> g_radius;                  // spell id -> radius of its first effect
    std::vector<uint32_t> g_missingKits;
    std::vector<WxlSpellVisualGoEvent> g_go;             // everything that "went off", sequence 1..n

    void ApiLog(const char* cat, const char* msg) { g_log.push_back(std::string(cat) + ": " + msg); }
    int  ApiThrottle(const char*, uint32_t, uint32_t) { return 1; }
    int  ApiSubscribe(const char*, WxlEventHandler, void*) { return 0; }
    int  ApiIniString(const char*, const char*, char*, size_t) { return 0; }
    int  ApiIniInt(const char* section, const char* key, int def)
    {
        if (std::strcmp(section, "SpellVisualExtra") != 0) return def;
        auto it = g_ini.find(key);
        return it == g_ini.end() ? def : it->second;
    }
    int  ApiIniBool(const char*, const char*, int def) { return def; }
    uint64_t ApiIniStamp() { return g_iniStamp; }
    const char* ApiWorkingDirectory() { return "."; }

    uint32_t ApiCasters(WxlSpellAreaCaster* out, uint32_t max)
    {
        uint32_t n = 0;
        for (const auto& c : g_casters) if (n < max) out[n++] = c;
        return n;
    }
    int ApiPending(uint64_t caster, uint32_t, WxlSpellAreaPending* out)
    {
        auto it = g_pending.find(caster);
        if (it == g_pending.end()) return 0;
        *out = it->second;
        return 1;
    }
    int ApiEffects(uint32_t spell, uint64_t, WxlSpellAreaEffects* out)
    {
        *out = {};
        auto it = g_radius.find(spell);
        if (it != g_radius.end()) out->radius[0] = it->second;
        return 1;
    }
    int ApiPose(uint64_t guid, float* pos, float* facing)
    {
        auto it = g_poses.find(guid);
        if (it == g_poses.end()) return 0;
        pos[0] = it->second[0]; pos[1] = it->second[1]; pos[2] = it->second[2];
        *facing = 0.0f;
        return 1;
    }
    uint32_t ApiVisualIds(uint32_t spell, uint32_t* out2)
    {
        out2[0] = out2[1] = 0;
        auto it = g_visuals.find(spell);
        if (it == g_visuals.end()) return 0;
        uint32_t n = 0;
        for (size_t i = 0; i < it->second.size() && i < 2; ++i) { out2[i] = it->second[i]; if (out2[i]) ++n; }
        return n;
    }
    int ApiKitExists(uint32_t kit)
    {
        for (uint32_t k : g_missingKits) if (k == kit) return 0;
        return 1;
    }
    int ApiPlay(const WxlSpellVisualPlay* p) { g_plays.push_back({ *p }); return 1; }
    int ApiClear(uint64_t host, uint32_t spell, uint32_t kit) { g_clears.push_back({ host, spell, kit, 0xFFFFFFFFu }); return 1; }   // 0xFFFFFFFF: the plain clear, no flags
    int ApiClearEx(uint64_t host, uint32_t spell, uint32_t kit, uint32_t flags) { g_clears.push_back({ host, spell, kit, flags }); return 1; }
    uint32_t ApiGoEvents(uint64_t after, WxlSpellVisualGoEvent* out, uint32_t max)
    {
        uint32_t n = 0;
        for (const auto& e : g_go) if (e.sequence > after && n < max) out[n++] = e;
        return n;
    }
    void ApiSetTicker(WxlSpellVisualTickFn fn, void*) { g_tick = fn; }
    std::vector<WxlSpellVisualProjectile> g_projRows;     // what the module last handed over with spellVisualSetProjectiles
    int g_projPushes = 0;
    void ApiSetProjectiles(const WxlSpellVisualProjectile* rows, uint32_t count) { g_projRows.assign(rows, rows + count); ++g_projPushes; }

    // the ghost effects the module asks of the core
    struct GhostCall { int kind; uint64_t unit; uint32_t token, id, dur; };     // kind 0 = apply, 1 = release
    std::vector<GhostCall> g_ghost;
    std::vector<WxlGhostEffect> g_ghostLib;
    std::vector<WxlGhostAuraHolder> g_holders;
    int g_ghostLibPushes = 0;
    void ApiGhostSet(const WxlGhostEffect* e, uint32_t n) { g_ghostLib.clear(); for (uint32_t i = 0; e && i < n; ++i) g_ghostLib.push_back(e[i]); ++g_ghostLibPushes; }
    int ApiGhostApply(uint64_t unit, uint32_t token, uint32_t id, uint32_t dur) { g_ghost.push_back({ 0, unit, token, id, dur }); return 1; }
    void ApiGhostRelease(uint64_t unit, uint32_t token)
    {
        uint32_t id = 0;
        for (const auto& c : g_ghost) if (c.kind == 0 && c.unit == unit && c.token == token) id = c.id;
        g_ghost.push_back({ 1, unit, token, id, 0 });
    }
    bool g_dbcReady = true;            // false: ParticleColor.dbc is not loaded yet, nothing is found
    uint32_t ApiGhostColor(uint32_t id, uint32_t slot, uint32_t level) { return g_dbcReady && id == 5 && slot == 0 ? 0x80112233u + level : 0u; }
    uint32_t ApiGhostAuras(const uint32_t*, uint32_t, WxlGhostAuraHolder* out, uint32_t max) { uint32_t n = 0; for (const auto& h : g_holders) if (n < max) out[n++] = h; return n; }
    int ApiGhostBounds(void*, float*, float*) { return 0; }

    WxlApi MakeApi()
    {
        WxlApi a = {};
        a.abiVersion = WXL_ABI_VERSION; a.structSize = sizeof(WxlApi);
        a.log = ApiLog; a.logThrottle = ApiThrottle; a.subscribe = ApiSubscribe;
        a.iniGetString = ApiIniString; a.iniGetInt = ApiIniInt; a.iniGetBool = ApiIniBool; a.iniStamp = ApiIniStamp;
        a.workingDirectory = ApiWorkingDirectory;
        a.spellAreaCasters = ApiCasters; a.spellAreaPendingCast = ApiPending; a.spellAreaEffects = ApiEffects; a.spellAreaObjectPose = ApiPose;
        a.spellVisualIds = ApiVisualIds; a.spellVisualKitExists = ApiKitExists; a.spellVisualPlayKit = ApiPlay; a.spellVisualClearKit = ApiClear;
        a.spellVisualGoEvents = ApiGoEvents; a.setSpellVisualTicker = ApiSetTicker; a.spellVisualClearKitEx = ApiClearEx; a.spellVisualSetProjectiles = ApiSetProjectiles;
        a.ghostSetEffects = ApiGhostSet; a.ghostApply = ApiGhostApply; a.ghostRelease = ApiGhostRelease; a.ghostParticleColor = ApiGhostColor;
        a.ghostAuraHolders = ApiGhostAuras; a.ghostModelBoundsZ = ApiGhostBounds;
        return a;
    }

    bool LogHas(const char* needle) { for (const auto& l : g_log) if (l.find(needle) != std::string::npos) return true; return false; }
    void Reset() { g_plays.clear(); g_clears.clear(); }

    uint32_t g_now = 10000;
    void Tick(uint32_t advanceMs = 100) { g_now += advanceMs; g_tick(nullptr, g_now, 0); }

    WxlSpellAreaCaster Caster(uint64_t guid, uint32_t castSpell, uint32_t channelSpell = 0, uint64_t channelObject = 0, bool player = false)
    {
        WxlSpellAreaCaster c = {};
        c.guid = guid; c.isPlayer = player ? 1u : 0u;
        c.castSpell = castSpell; c.castStartMs = castSpell ? g_now : 0; c.castEndMs = castSpell ? g_now + 2000 : 0;
        c.channelSpell = channelSpell; c.channelEndMs = channelSpell ? g_now + 5000 : 0; c.channelObject = channelObject;
        return c;
    }

    void WriteCsv(const std::string& text)
    {
        mkdir("WXL", 0755);
        std::ofstream f("WXL/SpellVisualExtra.csv", std::ios::binary | std::ios::trunc);
        f << text;
    }

    bool HasPlay(uint64_t host, uint32_t kit, uint32_t type, bool atPosition = false)
    {
        for (const auto& c : g_plays) if (c.p.hostGuid == host && c.p.kitId == kit && c.p.kitType == type && (c.p.atPosition != 0) == atPosition) return true;
        return false;
    }
    bool HasClear(uint64_t host, uint32_t spell, uint32_t kit)
    {
        for (const auto& c : g_clears) if (c.host == host && c.spell == spell && c.kit == kit) return true;
        return false;
    }

    // ---------------------------------------------------------------------------------------------- the parser
    void ParserTests()
    {
        std::printf("sidecar parser\n");
        using namespace wxl::spellvisualextra;
        RowTable t; std::string prob;

        size_t n = ParseSidecar("ID;TargetPrecastKit;TargetCastKit;TargetChannelKit;TargetPrecastAreaKit\n1;10;20;30;40\n2;;21;;\n3;0;0;0;0\n", t, prob);
        Check(n == 2 && t.size() == 2 && prob.empty(), "semicolon header: two rows kept, an all-zero row dropped, no problems");
        Check(t[1].precast == 10 && t[1].cast == 20 && t[1].channel == 30 && t[1].area == 40, "all four kit columns read");
        Check(t[2].precast == 0 && t[2].cast == 21 && t[2].channel == 0 && t[2].area == 0, "empty cells are no kit");

        n = ParseSidecar("\xEF\xBB\xBF# a comment\r\n\r\nid, target_precast_kit , TargetChannelKit\r\n7, 70, 71\r\n// another\r\n8, ,81\r\n", t, prob);
        Check(n == 2 && t[7].precast == 70 && t[7].channel == 71 && t[7].cast == 0 && t[8].channel == 81, "BOM, CRLF, comments, comma, loose names and a missing column");

        n = ParseSidecar("ID\tTargetCastKit\n5\t50\n", t, prob);
        Check(n == 1 && t[5].cast == 50, "tab separated");

        n = ParseSidecar("100;1;2;3;4\n101;5;6;7;8\n", t, prob);
        Check(n == 2 && t[100].precast == 1 && t[100].area == 4 && t[101].channel == 7, "no header: the fixed column order");

        n = ParseSidecar("ID;TargetCastKit;TargetPrecastKit\n9;90;x\n0;1;1\nabc;1;1\n10;100;-5\n", t, prob);
        Check(n == 2 && t[9].cast == 90 && t[9].precast == 0 && t[10].cast == 100 && t[10].precast == 0, "a bad cell is read as no kit, the row stays");
        Check(prob.find("line 2") != std::string::npos && prob.find("'x'") != std::string::npos && prob.find("line 3") != std::string::npos &&
              prob.find("line 4") != std::string::npos && prob.find("line 5") != std::string::npos, "each problem names its line");

        n = ParseSidecar("ID;TargetCastKit\n4;1\n4;2\n", t, prob);
        Check(n == 1 && t[4].cast == 2 && prob.find("again") != std::string::npos, "a repeated id: the later row wins, and it is said");

        n = ParseSidecar("Spell;TargetCastKit\n1;2\n", t, prob);
        Check(n == 0 && prob.find("no ID column") != std::string::npos, "a header without ID is refused");

        n = ParseSidecar("ID;TargetCastKit\n0x1F;0x20\n", t, prob);
        Check(n == 1 && t.count(31) && t[31].cast == 32, "hex numbers");

        {
            RowTable sp;
            n = ParseSidecar("ID;TargetCastKit;SpellID;SecondProjectile\n5;50;;\n;60;1234;\n9;70;77;300\n;;88;\nx;5;0;\n", t, sp, prob);
            Check(n == 1 && t.count(5) && sp.size() == 2 && sp.count(1234) && sp.count(77) && sp[1234].cast == 60 && sp[77].cast == 70, "SpellID rows go to their own table, keyed by the spell id, with no ID needed");
            Check(prob.find("SpellID 77: the second projectile cells only work in a row keyed by ID") != std::string::npos && !sp[77].projectiles && sp[77].secondProjectile == 0, "the projectile cells of a SpellID row are ignored, and said");
            Check(!sp.count(88) && prob.find("line 6") != std::string::npos, "a SpellID row with nothing to draw is dropped; SpellID 0 is not a spell id; the row is skipped");
            n = ParseSidecar("SpellID;TargetCastKit\n55;9\n", t, sp, prob);
            Check(n == 0 && sp.size() == 1 && sp[55].cast == 9 && prob.empty(), "a file with only a SpellID column is a file");
            n = ParseSidecar("ID;TargetCastKit;SpellID\n5;1;\n5;2;\n;3;7\n;4;7\n", t, sp, prob);
            Check(sp.size() == 1 && sp[7].cast == 4 && prob.find("SpellID 7 is listed again") != std::string::npos, "a repeated SpellID: the later row wins, and it is said");
            n = ParseSidecar("ID;TargetCastKit\n5;1\n", t, sp, prob);
            Check(n == 1 && sp.empty(), "a file with no SpellID column has no spell rows");
        }

        n = ParseSidecar("", t, prob);
        Check(n == 0 && t.empty() && prob.empty(), "an empty file is empty, not an error");

        n = ParseSidecar("ID;TargetCastKit;SecondProjectile;SecondImpactKit;ProjectileFlags\n1;10;200;300;1\n2;0;;;0\n3;0;;;\n4;0;;77;\n5;0;9;;\n6;5;;;\n", t, prob);
        Check(n == 5 && t.count(1) && t.count(2) && !t.count(3) && t.count(4) && t.count(5) && t.count(6), "the projectile columns are read; a row with nothing to draw and no projectile cell is dropped");
        Check(t[1].secondProjectile == 200 && t[1].secondImpact == 300 && t[1].projFlags == 1 && t[1].projectiles && t[1].cast == 10, "all three projectile cells read next to a kit");
        Check(t[2].projectiles && t[2].projFlags == 0 && t[2].secondProjectile == 0, "a ProjectileFlags cell that says 0 opts in, with both projectiles every time");
        Check(t[4].projectiles && t[4].secondImpact == 77 && t[5].projectiles && t[5].secondProjectile == 9, "an impact kit or a projectile alone opts in");
        Check(!t[6].projectiles && t[6].cast == 5, "empty projectile cells: no second projectile for that row (the client does what it always did)");

        n = ParseSidecar("ID;TargetCastKit;ProjectileFlags\n1;2;abc\n", t, prob);
        Check(n == 1 && !t[1].projectiles && prob.find("ProjectileFlags 'abc'") != std::string::npos, "a bad flags cell is named and read as empty");

        n = ParseSidecar("10;0;0;0;0;55;66;77;88;99;2\n", t, prob);
        Check(n == 1 && t[10].secondProjectile == 55 && t[10].secondImpact == 66 && t[10].secondPrecast == 77 && t[10].secondCast == 88 && t[10].secondMotion == 99 && t[10].projFlags == 2 && t[10].projectiles,
              "no header: the projectile columns follow the four kits, the second kits and the second projectile motion come before ProjectileFlags");

        n = ParseSidecar("ID;ProjectileFlags;SecondProjectileMotion\n1;1;7\n2;;8\n3;;\n4;;x\n", t, prob);
        Check(n == 2 && t.count(1) && t.count(2) && !t.count(3) && !t.count(4), "SecondProjectileMotion alone opts a row in; a row with neither it nor flags is dropped");
        Check(t[1].secondMotion == 7 && t[1].projFlags == 1 && t[2].secondMotion == 8 && t[2].projectiles && t[2].projFlags == 0, "the motion column is found by name, in any order");
        Check(prob.find("SecondProjectileMotion 'x'") != std::string::npos, "a bad SecondProjectileMotion cell is named");

        n = ParseSidecar("ID;SecondCastKit;SecondPrecastKit;ProjectileFlags\n1;5;6;1\n2;7;;\n3;;8;\n4;;;\n5;x;;\n", t, prob);
        Check(n == 3 && t.count(1) && t.count(2) && t.count(3) && !t.count(4) && !t.count(5), "SecondPrecastKit and SecondCastKit alone opt a row in; a row with neither is dropped");
        Check(t[1].secondCast == 5 && t[1].secondPrecast == 6 && t[1].projFlags == 1, "the columns are found by name, in any order");
        Check(t[2].projectiles && t[2].secondCast == 7 && t[2].secondPrecast == 0 && t[2].projFlags == 0, "a second cast kit alone: both projectiles every time");
        Check(t[3].projectiles && t[3].secondPrecast == 8 && t[3].secondCast == 0, "a second precast kit alone opts in");
        Check(prob.find("SecondCastKit 'x'") != std::string::npos, "a bad SecondCastKit cell is named");
    }
}

int main(int argc, char** argv)
{
    ParserTests();

    const char* path = argc > 1 ? argv[1] : "./libwxl_spellvisualextra.so";
    void* h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h) { std::printf("dlopen failed: %s\n", dlerror()); return 1; }
    auto abi = reinterpret_cast<WxlModuleAbiVersionFn>(dlsym(h, "WxlModuleAbiVersion"));
    auto init = reinterpret_cast<WxlModuleInitFn>(dlsym(h, "WxlModuleInit"));
    auto shutdown = reinterpret_cast<WxlModuleShutdownFn>(dlsym(h, "WxlModuleShutdown"));
    if (!abi || !init) { std::printf("not a module\n"); return 1; }

    std::printf("module entry\n");
    Check(abi() == WXL_ABI_VERSION, "ABI version");
    {   // a core without the new members refuses the module
        WxlApi old = MakeApi();
        old.structSize = offsetof(WxlApi, spellAreaTriggerAuras) + sizeof(old.spellAreaTriggerAuras);
        WxlModuleInfo info = {}; info.structSize = sizeof(info);
        Check(init(&old, &info) != 0, "a core that predates the spell visual members: the module refuses to load");
    }

    // visuals: spell -> SpellVisual.dbc ids
    g_visuals[100] = { 5, 0 };          // precast 11, cast 12
    g_visuals[200] = { 6, 0 };          // area 22
    g_visuals[300] = { 7, 0 };          // channel 33
    g_visuals[400] = { 99, 5 };         // no row for 99: the second id (5) is used
    g_visuals[500] = { 8, 0 };          // precast 55 (a kit that does not exist)
    g_visuals[600] = { 9, 0 };          // precast 61 and area 62
    g_radius[200] = 8.0f; g_radius[600] = 5.0f;
    g_missingKits = { 55 };
    g_visuals[110] = { 5, 0 };          // the same visual as spell 100, but a row of its own (SpellID): precast 71
    g_visuals[120] = { 5, 0 };          // the same visual again, and a SpellID row with no kit at all (ignored): the visual's row stands
    WriteCsv("ID;TargetPrecastKit;TargetCastKit;TargetChannelKit;TargetPrecastAreaKit;SpellID\n5;11;12;0;0;\n6;0;0;0;22;\n7;0;0;33;0;\n8;55;0;0;0;\n9;61;0;0;62;\n;71;0;0;0;110\n0;0;0;0;0;120\n");

    WxlApi api = MakeApi();
    WxlModuleInfo info = {}; info.structSize = sizeof(info);
    Check(init(&api, &info) == 0 && g_tick != nullptr, "loads and registers its tick");
    Check(LogHas("5 spell visual(s)") , "reports the rows it read");

    // 1. precast on the unit the cast is aimed at, removed when the cast ends
    std::printf("precast\n");
    g_casters = { Caster(1, 100) };
    WxlSpellAreaPending p = {}; p.objectTarget = 2;
    g_pending[1] = p;
    Reset(); Tick();
    Check(g_plays.size() == 1 && HasPlay(2, 11, WXL_SPELLVISUAL_KIT_LOOP) && g_plays[0].p.spellId == 100, "TargetPrecastKit: looping kit 11 on the target (guid 2)");
    Check(g_plays.size() == 1 && g_plays[0].p.precastCasterGuid == 1, "TargetPrecastKit: handed over with the caster (guid 1), so its animations are scaled to that cast");
    Tick(); Tick();
    Check(g_plays.size() == 1, "played once per cast, not once per poll");
    g_casters.clear(); Reset(); Tick();
    Check(g_clears.size() == 1 && HasClear(2, 100, 11), "the cast ended: kit 11 taken off the target");

    // 2. a self cast: no target flags, so the caster is the target
    g_pending[1] = WxlSpellAreaPending{};
    g_casters = { Caster(1, 100) };
    Reset(); Tick();
    Check(HasPlay(1, 11, WXL_SPELLVISUAL_KIT_LOOP), "a cast with no target is aimed at the caster itself");
    g_casters.clear(); Tick();

    // 3. a ground cast: no unit kit, the area kit at the ground point, scaled to the spell's radius
    std::printf("area\n");
    p = {}; p.targetFlags = WXL_SPELLAREA_TARGET_DEST; p.dest[0] = 10; p.dest[1] = 20; p.dest[2] = 30;
    g_pending[1] = p;
    g_casters = { Caster(1, 200) };
    Reset(); Tick();
    Check(g_plays.size() == 1 && HasPlay(1, 22, WXL_SPELLVISUAL_KIT_AREA_LOOP, true), "TargetPrecastAreaKit: looping ground kit 22 hosted by the caster");
    Check(g_plays.size() == 1 && g_plays[0].p.precastCasterGuid == 1, "TargetPrecastAreaKit: handed over with the caster too");
    Check(g_plays.size() == 1 && g_plays[0].p.pos[0] == 10 && g_plays[0].p.pos[1] == 20 && g_plays[0].p.pos[2] == 30 && g_plays[0].p.radius == 8.0f, "at the ground point, radius 8 from the spell");
    g_casters.clear(); Reset(); Tick();
    Check(HasClear(1, 200, 22), "ground kit taken off when the cast ends");

    // 4. an area kit on a unit-targeted cast goes where the target stands
    g_poses[2] = { 1.5f, 2.5f, 3.5f };
    p = {}; p.objectTarget = 2; g_pending[1] = p;
    g_casters = { Caster(1, 200) };
    Reset(); Tick();
    Check(g_plays.size() == 1 && g_plays[0].p.pos[0] == 1.5f && g_plays[0].p.pos[2] == 3.5f, "the target area of a unit-targeted cast is under the target");
    g_casters.clear(); Tick();

    // 5. both kits of one spell
    p = {}; p.objectTarget = 2; g_pending[1] = p;
    g_casters = { Caster(1, 600) };
    Reset(); Tick();
    Check(HasPlay(2, 61, WXL_SPELLVISUAL_KIT_LOOP) && HasPlay(1, 62, WXL_SPELLVISUAL_KIT_AREA_LOOP, true), "a spell with a precast kit and an area kit gets both");
    g_casters.clear(); Reset(); Tick();
    Check(HasClear(2, 600, 61) && HasClear(1, 600, 62), "and both come off");

    // 6. the targets are not known yet: nothing, then the kit when they are
    g_pending.clear();
    g_casters = { Caster(1, 100) };
    Reset(); Tick();
    Check(g_plays.empty(), "no pending cast yet: nothing is guessed");
    p = {}; p.objectTarget = 3; g_pending[1] = p; Tick();
    Check(HasPlay(3, 11, WXL_SPELLVISUAL_KIT_LOOP), "the targets arrive: the kit is played then");
    g_casters.clear(); Tick();

    // 6b. a row of the spell's own id (SpellID) is ahead of the row of its SpellVisual id
    std::printf("SpellID rows\n");
    Check(LogHas("5 spell visual(s) and 1 spell(s)"), "the log counts the SpellID rows apart");
    p = {}; p.objectTarget = 2; g_pending[1] = p;
    g_casters = { Caster(1, 110) };
    Reset(); Tick();
    Check(g_plays.size() == 1 && HasPlay(2, 71, WXL_SPELLVISUAL_KIT_LOOP) && !HasPlay(2, 11, WXL_SPELLVISUAL_KIT_LOOP), "a spell with its own row gets that row's kit, not the one of its shared SpellVisual");
    g_casters.clear(); Reset(); Tick();
    g_casters = { Caster(1, 100) };
    Reset(); Tick();
    Check(g_plays.size() == 1 && HasPlay(2, 11, WXL_SPELLVISUAL_KIT_LOOP), "another spell with the same SpellVisual keeps the visual's row");
    g_casters.clear(); Reset(); Tick();
    g_casters = { Caster(1, 120) };
    Reset(); Tick();
    Check(g_plays.size() == 1 && HasPlay(2, 11, WXL_SPELLVISUAL_KIT_LOOP), "a SpellID row with nothing to draw is not a row: the visual's stands");
    g_casters.clear(); Tick();

    // 7. the second SpellVisual id of a spell
    p = {}; p.objectTarget = 2; g_pending[1] = p;
    g_casters = { Caster(1, 400) };
    Reset(); Tick();
    Check(HasPlay(2, 11, WXL_SPELLVISUAL_KIT_LOOP), "a spell whose first SpellVisual has no row uses its second one");
    g_casters.clear(); Tick();

    // 8. a kit that is not in SpellVisualKit.dbc
    g_casters = { Caster(1, 500) };
    Reset(); Tick();
    Check(g_plays.empty() && LogHas("SpellVisualKit 55"), "a kit id the DBC does not have: nothing is drawn, and it is logged");
    g_casters.clear(); Tick();

    // 9. channel
    std::printf("channel\n");
    g_casters = { Caster(1, 0, 300, 5) };
    Reset(); Tick();
    Check(g_plays.size() == 1 && HasPlay(5, 33, WXL_SPELLVISUAL_KIT_LOOP), "TargetChannelKit: looping kit 33 on the channel's target");
    Check(g_plays.size() == 1 && g_plays[0].p.precastCasterGuid == 0, "TargetChannelKit: not a precast kit, no caster handed over (never scaled)");
    g_casters = { Caster(1, 0, 300, 6) };
    Reset(); Tick();
    Check(HasClear(5, 300, 33) && HasPlay(6, 33, WXL_SPELLVISUAL_KIT_LOOP), "the channel's target changes: the kit moves with it");
    g_casters.clear(); Reset(); Tick();
    Check(HasClear(6, 300, 33), "the channel ends: kit taken off");
    g_casters = { Caster(1, 0, 300, 0) };
    Reset(); Tick();
    Check(g_plays.empty(), "a channel with no target object draws nothing");
    g_casters.clear(); Tick();

    // 10. cast: every unit the spell hit
    std::printf("cast\n");
    auto go = [&](uint64_t seq, uint32_t spell, std::vector<uint64_t> hits, bool player, uint32_t atMs) {
        WxlSpellVisualGoEvent e = {};
        e.sequence = seq; e.casterGuid = 1; e.spellId = spell; e.atMs = atMs; e.casterIsPlayer = player ? 1u : 0u;
        e.hitCount = uint32_t(hits.size());
        for (size_t i = 0; i < hits.size(); ++i) e.hit[i] = hits[i];
        g_go.push_back(e);
    };
    Reset();
    go(1, 100, { 7 }, false, g_now);       // went off before the module's first look at the events: not replayed
    Tick();
    go(2, 100, { 2, 3, 4 }, false, g_now);
    Reset(); Tick();
    Check(g_plays.size() == 3 && HasPlay(2, 12, WXL_SPELLVISUAL_KIT_ONCE) && HasPlay(3, 12, WXL_SPELLVISUAL_KIT_ONCE) && HasPlay(4, 12, WXL_SPELLVISUAL_KIT_ONCE),
          "TargetCastKit: a one-shot kit 12 on each of the three units hit");
    Check(!HasPlay(7, 12, WXL_SPELLVISUAL_KIT_ONCE), "a spell that went off before the module looked is not replayed");
    Reset(); Tick();
    Check(g_plays.empty(), "an event is handled once");
    go(3, 100, { 2 }, false, g_now - 5000);
    Reset(); Tick();
    Check(g_plays.empty(), "an event older than a second and a half is skipped");
    go(4, 200, { 2 }, false, g_now);
    Reset(); Tick();
    Check(g_plays.empty(), "a spell whose row has no cast kit draws nothing on go");
    g_ini["MaxTargets"] = 2; ++g_iniStamp;
    go(5, 100, { 2, 3, 4 }, false, g_now);
    Reset(); Tick(1000);
    Check(g_plays.size() == 2, "MaxTargets=2: two of the three hit units get the kit (and the ini was read again)");
    g_ini.erase("MaxTargets"); ++g_iniStamp;

    // 11. ini: own / others / switches
    std::printf("switches\n");
    g_ini["Others"] = 0; ++g_iniStamp;
    p = {}; p.objectTarget = 2; g_pending[1] = p;
    g_casters = { Caster(1, 100) };
    Reset(); Tick(1000);
    Check(g_plays.empty(), "Others=0: another unit's cast is left alone");
    g_casters = { Caster(1, 100, 0, 0, true) };
    Reset(); Tick();
    Check(HasPlay(2, 11, WXL_SPELLVISUAL_KIT_LOOP), "Others=0: the active player's own cast is still drawn");
    g_casters.clear(); Tick();
    g_ini.erase("Others"); g_ini["Precast"] = 0; ++g_iniStamp;
    g_casters = { Caster(1, 100) };
    Reset(); Tick(1000);
    Check(g_plays.empty(), "Precast=0: no precast kit");
    g_casters.clear(); Tick();
    g_ini.erase("Precast");

    g_ini["Enabled"] = 0; ++g_iniStamp;
    g_casters = { Caster(1, 100) };
    Reset(); Tick(1000);
    Check(g_plays.empty(), "Enabled=0: nothing is drawn");
    g_ini.erase("Enabled"); ++g_iniStamp;
    g_casters.clear(); Tick(1000);

    // 12. budget
    g_ini["MaxEffects"] = 1; ++g_iniStamp;
    g_casters = { Caster(1, 100), Caster(9, 100) };
    g_pending[9] = p;
    Reset(); Tick(1000);
    Check(g_plays.size() == 1, "MaxEffects=1: the second looping kit is skipped");
    g_casters.clear(); Tick();
    g_ini.erase("MaxEffects"); ++g_iniStamp; Tick(1000);

    // 12b. when a cast is over: the cast bar running out, a pushback, a cast the client dropped, the same spell again
    std::printf("end of a cast\n");
    p = {}; p.objectTarget = 2; g_pending[1] = p;
    g_casters = { Caster(1, 100) };
    Reset(); Tick();
    Check(HasPlay(2, 11, WXL_SPELLVISUAL_KIT_LOOP), "a precast is up");
    g_casters[0].castStartMs += 300; g_casters[0].castEndMs += 300;       // a pushback moves both
    Reset(); Tick();
    Check(g_plays.empty() && g_clears.empty(), "a pushback is the same cast: no second kit, nothing taken off");
    g_casters[0].castEndMs = g_now - 10;                                  // the bar has run out, the unit still says it is casting
    Reset(); Tick();
    Check(HasClear(2, 100, 11), "the cast bar ran out while the unit still lists the spell: the kit is taken off");
    Reset(); Tick();
    Check(g_plays.empty(), "and it is not played again");
    g_casters.clear(); Tick();

    g_casters = { Caster(1, 100) };
    Reset(); Tick();
    Check(HasPlay(2, 11, WXL_SPELLVISUAL_KIT_LOOP), "another precast is up");
    g_pending.erase(1);                                                   // the client dropped the cast (stopped, failed, gone off)
    Reset(); Tick();
    Check(HasClear(2, 100, 11), "the client dropped the cast's targets while the unit still lists the spell: the kit is taken off");
    g_casters.clear(); g_pending[1] = p; Tick();

    g_casters = { Caster(1, 100) };
    Reset(); Tick();
    uint32_t oldEnd = g_casters[0].castEndMs;
    g_casters[0].castStartMs = oldEnd + 10; g_casters[0].castEndMs = oldEnd + 2010;   // the same spell, cast again after the first one ended
    Reset(); Tick(2050);
    Check(HasClear(2, 100, 11) && HasPlay(2, 11, WXL_SPELLVISUAL_KIT_LOOP), "the same spell cast again: the first cast's kit comes off and the new cast gets its own");
    g_casters.clear(); Tick();

    g_casters = { Caster(1, 0, 300, 5) };
    Reset(); Tick();
    Check(HasPlay(5, 33, WXL_SPELLVISUAL_KIT_LOOP), "a channel is up");
    g_casters[0].channelEndMs = g_now - 10;
    Reset(); Tick();
    Check(HasClear(5, 300, 33), "the channel's end time passed while the unit still lists it: the kit is taken off");
    g_casters.clear(); Tick();

    // 12c. Debug=1 says what it decides
    std::printf("debug\n");
    g_ini["Debug"] = 1; ++g_iniStamp;
    g_log.clear();
    g_casters = { Caster(1, 100) };
    Reset(); Tick(1000);
    Check(LogHas("precast begins") && LogHas("targets: flags") && LogHas("play kit 11"), "Debug=1: the cast, its targets and the play are logged");
    g_casters.clear(); g_log.clear(); Tick();
    Check(LogHas("clear kit 11 of spell 100"), "Debug=1: the clear and how many effects it removed are logged");
    g_ini.erase("Debug"); ++g_iniStamp; Tick(1000);

    // 12d. decay animations: a kit is taken off with the decay flag unless DecayOnClear=0
    std::printf("decay on clear\n");
    p = {}; p.objectTarget = 2; g_pending[1] = p;
    g_casters = { Caster(1, 100) };
    Reset(); Tick();
    g_casters.clear(); Reset(); Tick();
    Check(g_clears.size() == 1 && g_clears[0].flags == WXL_SPELLVISUAL_CLEAR_DECAY, "default: the kit is cleared with the decay flag, so a decay animation plays");
    g_ini["DecayOnClear"] = 0; ++g_iniStamp; Tick(1000);
    g_casters = { Caster(1, 100) };
    Reset(); Tick();
    g_casters.clear(); Reset(); Tick();
    Check(g_clears.size() == 1 && g_clears[0].flags == 0, "DecayOnClear=0: cleared without the flag, the kit vanishes at once");
    g_ini.erase("DecayOnClear"); ++g_iniStamp; Tick(1000);

    // 12e. the birth animation is asked for on looping kits, and only there
    std::printf("birth animation\n");
    p = {}; p.objectTarget = 2; g_pending[1] = p;
    g_casters = { Caster(1, 100) };
    Reset(); Tick();
    Check(g_plays.size() == 1 && (g_plays[0].p.flags & WXL_SPELLVISUAL_PLAY_BIRTH_HOLD), "default: a looping kit is played with the birth flag (birth, then hold or stand)");
    g_casters.clear(); Tick();
    g_ini["BirthAnimation"] = 0; ++g_iniStamp; Tick(1000);
    g_casters = { Caster(1, 100) };
    Reset(); Tick();
    Check(g_plays.size() == 1 && g_plays[0].p.flags == 0, "BirthAnimation=0: no birth flag");
    g_casters.clear(); Tick();
    g_ini.erase("BirthAnimation"); ++g_iniStamp; Tick(1000);
    go(20, 100, { 2 }, false, g_now);
    Reset(); Tick();
    Check(g_plays.size() == 1 && g_plays[0].p.kitType == WXL_SPELLVISUAL_KIT_ONCE && g_plays[0].p.flags == 0, "the one-shot cast kit is played without the birth flag");

    // 13. leaving the world forgets without calling back
    std::printf("world leave\n");
    g_casters = { Caster(1, 100) };
    Reset(); Tick();
    Check(g_plays.size() == 1, "a cast is up");
    g_tick(nullptr, g_now, 1);
    g_casters.clear(); Reset(); Tick();
    Check(g_clears.empty(), "after the world was left, nothing is cleared (the effects are gone with their objects)");

    // 13b. the second projectile table the module hands the core
    std::printf("second projectiles\n");
    const std::string originalCsv = "ID;TargetPrecastKit;TargetCastKit;TargetChannelKit;TargetPrecastAreaKit\n5;11;12;0;0\n6;0;0;0;22\n7;0;0;33;0\n8;55;0;0;0\n9;61;0;0;62\n";
    Check(g_projPushes > 0 && g_projRows.empty(), "a sidecar without projectile cells: an empty table (every spell goes off as the client always did)");
    WriteCsv("ID;TargetCastKit;SecondProjectile;SecondImpactKit;ProjectileFlags\n5;12;200;300;1\n6;0;;;2\n7;0;;;\n9;0;;77;0\n");
    Tick(1200);
    Check(g_projRows.size() == 3, "the rows with a projectile cell are handed over: three of the four");
    auto findRow = [&](uint32_t id) -> const WxlSpellVisualProjectile* { for (const auto& r : g_projRows) if (r.visualId == id) return &r; return nullptr; };
    Check(findRow(5) && findRow(5)->secondVisual == 200 && findRow(5)->secondImpactKit == 300 && findRow(5)->flags == 1, "visual 5: second projectile 200, impact kit 300, alternate");
    Check(findRow(6) && findRow(6)->secondVisual == 0 && findRow(6)->flags == WXL_SPELLVISUAL_PROJ_RANDOM, "visual 6: the spell's own second visual, random");
    Check(!findRow(7) && findRow(9) && findRow(9)->secondImpactKit == 77 && findRow(9)->flags == 0, "visual 7 has no projectile cell; visual 9: impact kit only, both every time");
    Check(findRow(5) && findRow(5)->secondPrecastKit == 0 && findRow(5)->secondCastKit == 0, "no second precast or cast kit given: 0");
    WriteCsv("ID;SecondPrecastKit;SecondCastKit;SecondProjectileMotion;ProjectileFlags\n5;41;42;77;2\n8;0;43;;\n");
    Tick(1200);
    Check(g_projRows.size() == 2 && findRow(5) && findRow(5)->secondPrecastKit == 41 && findRow(5)->secondCastKit == 42 && findRow(5)->flags == WXL_SPELLVISUAL_PROJ_RANDOM,
          "visual 5: second precast kit 41, second cast kit 42, random");
    Check(findRow(5)->secondMotion == 77 && findRow(8)->secondMotion == 0, "visual 5: motion function 77 for the second projectile; visual 8: none given, 0 (the first projectile's)");
    Check(findRow(8) && findRow(8)->secondPrecastKit == 0 && findRow(8)->secondCastKit == 43 && findRow(8)->flags == 0, "visual 8: a second cast kit alone, both projectiles");
    WriteCsv("ID;TargetCastKit;SecondProjectile;SecondImpactKit;ProjectileFlags\n5;12;200;300;1\n6;0;;;2\n7;0;;;\n9;0;;77;0\n");
    Tick(1200);
    int pushes = g_projPushes;
    g_ini["Projectiles"] = 0; ++g_iniStamp; Tick(1200);
    Check(g_projPushes > pushes && g_projRows.empty(), "Projectiles=0: the table is emptied");
    g_ini.erase("Projectiles"); ++g_iniStamp; Tick(1200);
    Check(g_projRows.size() == 3, "and back when it is 1 again");
    g_ini["Enabled"] = 0; ++g_iniStamp; Tick(1200);
    Check(g_projRows.empty(), "Enabled=0: the table is emptied, the module is off");
    g_ini.erase("Enabled"); ++g_iniStamp; Tick(1200);
    WriteCsv(originalCsv);
    Tick(1200);
    Check(g_projRows.empty(), "the sidecar loses its projectile cells: the table is emptied");

    // 14. hot reload of the sidecar
    std::printf("reload\n");
    WriteCsv("ID;TargetPrecastKit\n5;77\n");
    Tick(1200);
    g_casters = { Caster(1, 100) };
    g_pending[1] = p;
    Reset(); Tick();
    Check(HasPlay(2, 77, WXL_SPELLVISUAL_KIT_LOOP), "the sidecar was saved: the new row is used without a restart");
    g_casters.clear(); Tick();

    // 14b. visual effects: the library, and the eight moments
    std::printf("visual effects\n");
    {
        auto applied = [&](uint64_t unit, uint32_t id) { for (const auto& c : g_ghost) if (c.kind == 0 && c.unit == unit && c.id == id) return true; return false; };
        auto released = [&](uint64_t unit, uint32_t id) { for (const auto& c : g_ghost) if (c.kind == 1 && c.unit == unit && c.id == id) return true; return false; };
        auto appliedCount = [&]() { int n = 0; for (const auto& c : g_ghost) if (c.kind == 0) ++n; return n; };
        auto lib = [&](uint32_t id) -> const WxlGhostEffect* { for (const auto& e : g_ghostLib) if (e.id == id) return &e; return nullptr; };

        mkdir("WXL", 0755);
        { std::ofstream f("WXL/VisualEffectsExtra.csv", std::ios::binary | std::ios::trunc);
          f << "ID;StateTransparency;AlphaRampUp;Color;ColorLevel;EffectType;FadeMs;DurationMs;KeepModel;FresnelColor;FresnelColorLevel\n1;40;60;5;1;1;300;;0;5;2\n2;70;;;;0;;1500;1\n3;50;;99;;;;;;99\n4;50;;;;;;;3\n"; }
        WriteCsv("ID;CasterPrecastEffect;TargetPrecastEffect;CasterCastEffect;TargetCastEffect;CasterChannelEffect;TargetChannelEffect;CasterStateEffect;TargetStateEffect\n5;1;2;2;1;1;2;1;2\n");
        Tick(1200);

        Check(g_ghostLib.size() == 4 && lib(1) && lib(2) && lib(3), "the effect library is handed to the core");
        Check(lib(1) && lib(1)->fresnelColorArgb == 0xFF112235u && lib(2) && lib(2)->fresnelColorArgb == 0, "the sheen color: ParticleColor 5 level 2, made opaque; empty = 0 = the default");
        Check(lib(3) && lib(3)->fresnelColorArgb == 0 && LogHas("sheen color 99 is not in ParticleColor.dbc"), "a sheen color the DBC does not have: the default, and it is said");
        Check(lib(4) && lib(4)->keepModel == WXL_GHOST_KEEP_FADE, "KeepModel 3 reaches the core as WXL_GHOST_KEEP_FADE");
        Check(lib(1) && lib(1)->alpha > 0.399f && lib(1)->alpha < 0.401f && lib(1)->ramp > 0.599f && lib(1)->ramp < 0.601f && lib(1)->type == WXL_GHOST_TYPE_FRESNEL && lib(1)->fadeMs == 300,
              "effect 1: 40% opaque, the ramp over 60% of the height, Fresnel, 300 ms fade");
        Check(lib(1) && lib(1)->colorArgb == 0xFF112234u, "its color: ParticleColor 5, level 1 (the middle color), made opaque");
        Check(lib(1) && lib(1)->fresnelPower == 3.0f && lib(1)->fresnelIntensity == 1.5f, "the Fresnel defaults when the cells are empty");
        Check(lib(2) && lib(2)->alpha > 0.699f && lib(2)->alpha < 0.701f && lib(2)->type == WXL_GHOST_TYPE_PLAIN && lib(2)->durationMs == 1500 && lib(2)->colorArgb == 0xFFFFFFFFu && lib(2)->ramp == 0.0f,
              "effect 2: 70% opaque, plain, 1500 ms duration, no color is white");
        Check(lib(1) && lib(1)->keepModel == 0 && lib(2) && lib(2)->keepModel == 1 && lib(3) && lib(3)->keepModel == 1, "KeepModel per effect: 0 replaces, 1 keeps, empty = the [Ghost] ini default (1)");
        Check(lib(3) && lib(3)->colorArgb == 0xFFFFFFFFu && LogHas("color 99 is not in ParticleColor.dbc"), "a color that the DBC does not have: grayscale, and it is said");

        // precast: the caster's and the target's effect while the cast runs
        std::printf("  precast\n");
        g_casters = { Caster(1, 100) };
        WxlSpellAreaPending fp = {}; fp.objectTarget = 2;
        g_pending[1] = fp;
        g_ghost.clear(); Reset(); Tick();
        Check(appliedCount() == 2 && applied(1, 1) && applied(2, 2), "CasterPrecastEffect 1 on the caster, TargetPrecastEffect 2 on the target");
        Tick(); Tick();
        Check(appliedCount() == 2, "applied once per cast, not once per poll");
        g_casters.clear(); Tick();
        Check(released(1, 1) && released(2, 2), "the cast ended: both effects released");

        // cast: spell go
        std::printf("  cast\n");
        { WxlSpellVisualGoEvent e = {};
          e.sequence = 100; e.casterGuid = 1; e.spellId = 100; e.atMs = g_now; e.hitCount = 2; e.hit[0] = 7; e.hit[1] = 8;
          g_go.push_back(e); }
        g_ghost.clear(); Tick();
        Check(applied(1, 2) && applied(7, 1) && applied(8, 1), "CasterCastEffect on the caster, TargetCastEffect on every unit hit");
        bool durOk = true;
        for (const auto& c : g_ghost) if (c.kind == 0) durOk = durOk && (c.id == 2 ? c.dur == 1500 : c.dur == 3000);
        Check(durOk, "a cast effect lasts its DurationMs (3000 ms when the library gives none)");

        // channel
        std::printf("  channel\n");
        g_casters = { Caster(1, 0, 100, 3) };
        g_ghost.clear(); Tick();
        Check(appliedCount() == 2 && applied(1, 1) && applied(3, 2), "CasterChannelEffect on the caster, TargetChannelEffect on the channel's target");
        g_casters.clear(); Tick();
        Check(released(1, 1) && released(3, 2), "the channel ended: both released");

        // state: auras
        std::printf("  state\n");
        g_holders = { { 9, 1, 100, 0 } };
        g_ghost.clear(); Tick(300);
        Check(appliedCount() == 2 && applied(9, 2) && applied(1, 1), "TargetStateEffect on the unit that has the aura, CasterStateEffect on who cast it");
        Tick(300); Tick(300);
        Check(appliedCount() == 2, "applied once while the aura stays");
        g_holders.clear(); Tick(300);
        Check(released(9, 2) && released(1, 1), "the aura is gone: both released");

        // shifting colors: all three levels reach the core, with the time of a round
        {
            std::string keep;       // the library the other checks use, put back afterwards
            { std::ifstream in("WXL/VisualEffectsExtra.csv", std::ios::binary); keep.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()); }
            { std::ofstream f("WXL/VisualEffectsExtra.csv", std::ios::binary | std::ios::trunc);
              f << "ID;Color;ColorLevel;ColorShiftTime;FresnelColor;FresnelColorLevel;FresnelColorShiftTime;EffectType\n6;5;-1;3000;5;-1;1500;1\n7;5;2;;5;1;;1\n8;5;-1;4000;;;;0\n"; }
            Tick(1200);
            const WxlGhostEffect* e6 = lib(6); const WxlGhostEffect* e7 = lib(7); const WxlGhostEffect* e8 = lib(8);
            Check(e6 && e6->colorShiftMs == 3000 && e6->colorCycleArgb[0] == 0xFF112233u && e6->colorCycleArgb[1] == 0xFF112234u && e6->colorCycleArgb[2] == 0xFF112235u && e6->colorArgb == 0xFF112233u,
                  "ColorLevel -1: the three levels of the ParticleColor row and the round time go to the core (colorArgb is the start level)");
            Check(e6 && e6->fresnelColorShiftMs == 1500 && e6->fresnelColorCycleArgb[0] == 0xFF112233u && e6->fresnelColorCycleArgb[1] == 0xFF112234u && e6->fresnelColorCycleArgb[2] == 0xFF112235u,
                  "FresnelColorLevel -1: the same for the sheen");
            Check(e7 && e7->colorShiftMs == 0 && e7->colorArgb == 0xFF112235u && e7->fresnelColorShiftMs == 0 && e7->fresnelColorArgb == 0xFF112234u, "a fixed level: one color each, no shift");
            Check(e8 && e8->colorShiftMs == 4000 && e8->fresnelColorArgb == 0 && e8->fresnelColorShiftMs == 0, "a shifting tint with no sheen color: the sheen is left to follow the tint");
            { std::ofstream f("WXL/VisualEffectsExtra.csv", std::ios::binary | std::ios::trunc); f << keep; }
            Tick(1200);
        }

        // an effect id the library does not have
        WriteCsv("ID;TargetPrecastEffect\n5;42\n");
        Tick(1200);
        g_casters = { Caster(1, 100) };
        g_pending[1] = fp;
        g_ghost.clear(); Reset(); Tick();
        Check(appliedCount() == 0 && LogHas("visual effect 42"), "an effect id that is not in the library: none, and it is said");
        g_casters.clear(); Tick();

        // Effects=0
        WriteCsv("ID;TargetPrecastEffect\n5;2\n");
        Tick(1200);
        const int pushes = g_ghostLibPushes;
        g_ini["Effects"] = 0; ++g_iniStamp; Tick(1200);
        Check(g_ghostLibPushes > pushes && g_ghostLib.empty(), "Effects=0: the core's library is emptied");
        g_casters = { Caster(1, 100) };
        g_pending[1] = fp;
        g_ghost.clear(); Reset(); Tick();
        Check(appliedCount() == 0, "and no effect is applied");
        g_casters.clear(); Tick();
        g_ini.erase("Effects"); ++g_iniStamp; Tick(1200);
        Check(g_ghostLib.size() == 4, "Effects=1 again: the library is back");
        std::remove("WXL/VisualEffectsExtra.csv");
    }

    // 14c. a loading screen reads both sidecars again, whatever their time stamps say
    std::printf("reload after a loading screen\n");
    {
        // (on this build the stamp is the file size, so a change of the same length is invisible to the once-a-second look)
        auto secondOf = [&](uint32_t visual) -> uint32_t { for (const auto& r : g_projRows) if (r.visualId == visual) return r.secondVisual; return 0; };
        auto effectAlpha = [&]() -> float { for (const auto& e : g_ghostLib) if (e.id == 1) return e.alpha; return -1.0f; };
        auto writeFx = [&](const char* text) { std::ofstream f("WXL/VisualEffectsExtra.csv", std::ios::binary | std::ios::trunc); f << text; };

        WriteCsv("ID;SecondProjectile;ProjectileFlags\n5;200;1\n");
        writeFx("ID;StateTransparency\n1;40\n");
        Tick(1200);
        Check(secondOf(5) == 200 && effectAlpha() > 0.399f && effectAlpha() < 0.401f, "both sidecars are loaded");

        WriteCsv("ID;SecondProjectile;ProjectileFlags\n5;300;1\n");
        writeFx("ID;StateTransparency\n1;50\n");
        Tick(1200);
        Check(secondOf(5) == 200 && effectAlpha() < 0.401f, "edited to the same size, nothing sees it: the old rows are still in use");

        g_tick(nullptr, g_now, 1);          // the world is torn down: the loading screen begins
        Tick(100);                          // the first frame after it
        Check(secondOf(5) == 300, "after the loading screen SpellVisualExtra.csv is read again");
        Check(effectAlpha() > 0.499f && effectAlpha() < 0.501f, "and so is VisualEffectsExtra.csv");
        Check(LogHas("after a loading screen"), "and the log says so");

        const int pushes = g_projPushes;
        Tick(100); Tick(100);
        Check(g_projPushes == pushes, "once: the ordinary frames after it do not read again");

        // ReloadOnLoad=0 keeps the old behavior
        g_ini["ReloadOnLoad"] = 0; ++g_iniStamp; Tick(1200);
        WriteCsv("ID;SecondProjectile;ProjectileFlags\n5;400;1\n");
        g_tick(nullptr, g_now, 1); Tick(100);
        Check(secondOf(5) == 300, "ReloadOnLoad=0: the loading screen does not read it again");
        g_ini.erase("ReloadOnLoad"); ++g_iniStamp; Tick(1200);
        g_tick(nullptr, g_now, 1); Tick(100);
        Check(secondOf(5) == 400, "ReloadOnLoad on again: the next loading screen does");

        std::remove("WXL/VisualEffectsExtra.csv");
        Tick(1200);
    }

    // 14b. the colors of the effects come from ParticleColor.dbc, which the client may not have loaded when the file is read: tried again, quietly
    {
        std::printf("colors before the DBC is there\n");
        auto writeFx = [&](const char* text) { std::ofstream f("WXL/VisualEffectsExtra.csv", std::ios::binary | std::ios::trunc); f << text; };
        auto colorOf = [&](uint32_t id) -> uint32_t { for (const auto& e : g_ghostLib) if (e.id == id) return e.colorArgb; return 0; };
        auto sheenOf = [&](uint32_t id) -> uint32_t { for (const auto& e : g_ghostLib) if (e.id == id) return e.fresnelColorArgb; return 0; };
        auto count = [&](const char* what) { size_t n = 0; for (const auto& l : g_log) if (l.find(what) != std::string::npos) ++n; return n; };
        g_dbcReady = false;
        g_log.clear();
        writeFx("ID;StateTransparency;Color;FresnelColor\n21;50;5;5\n");
        Tick(1200);
        Check(colorOf(21) == 0xFFFFFFFFu && sheenOf(21) == 0, "the DBC is not there: grayscale and the default sheen for now");
        const size_t said = count("is not in ParticleColor.dbc");
        Tick(1200); Tick(1200); Tick(1200);
        Check(count("is not in ParticleColor.dbc") == said, "the retries on the following seconds are quiet");
        g_dbcReady = true;
        const int pushes = g_ghostLibPushes;
        Tick(1200);
        Check(g_ghostLibPushes > pushes && colorOf(21) == 0xFF112233u && sheenOf(21) == 0xFF112233u, "the DBC is there: the next second has the colors, with no edit of the file");
        const int after = g_ghostLibPushes;
        Tick(1200); Tick(1200);
        Check(g_ghostLibPushes == after, "and then nothing is pushed again");
        // a color that is never there: said once the tries are used up, and the effect stays as it is
        g_dbcReady = false;
        g_log.clear();
        writeFx("ID;StateTransparency;Color\n22;50;5\n");
        Tick(1200);
        for (int i = 0; i < 70; ++i) Tick(1000);
        Check(count("effect 22: color 5 is not in ParticleColor.dbc") == 2 && colorOf(22) == 0xFFFFFFFFu, "a color that never comes: said when the file was read and once more when the tries end");
        const int stopped = g_ghostLibPushes;
        Tick(1200); Tick(1200);
        Check(g_ghostLibPushes == stopped, "and then it is left alone");
        g_dbcReady = true;
        std::remove("WXL/VisualEffectsExtra.csv");
        Tick(1200);
    }

    // 14c. no Color: the shell keeps the model's own colors (no grayscale)
    {
        std::printf("effects with no color\n");
        auto writeFx = [&](const char* text) { std::ofstream f("WXL/VisualEffectsExtra.csv", std::ios::binary | std::ios::trunc); f << text; };
        auto keepOf = [&](uint32_t id) -> int { for (const auto& e : g_ghostLib) if (e.id == id) return static_cast<int>(e.keepColors); return -1; };
        g_dbcReady = true;
        writeFx("ID;StateTransparency;Color;FresnelColor\n31;50;;\n32;50;5;\n33;50;;5\n");
        Tick(1200);
        Check(keepOf(31) == 1, "an empty Color: the effect keeps the model's colors");
        Check(keepOf(32) == 0, "a Color: the grayscale tinted by it, as before");
        Check(keepOf(33) == 1, "a sheen color alone does not give the shell a color");
        writeFx("ID;StateTransparency;TextureMode\n34;50;1\n35;50;0\n36;50;\n");
        Tick(1200);
        auto modeOf = [&](uint32_t id) -> int { for (const auto& e : g_ghostLib) if (e.id == id) return static_cast<int>(e.textureMode); return -1; };
        Check(modeOf(34) == 1 && modeOf(35) == 0 && modeOf(36) == 0, "TextureMode reaches the core: 1 swaps the environment maps, 0 and empty add a layer");
        std::remove("WXL/VisualEffectsExtra.csv");
        Tick(1200);
    }

    // 15. a missing sidecar
    std::remove("WXL/SpellVisualExtra.csv");
    g_log.clear();
    Tick(1200);
    g_casters = { Caster(1, 100) };
    Reset(); Tick();
    Check(g_plays.empty() && LogHas("not found"), "no sidecar: nothing is drawn, and the log says where it looked");

    if (shutdown) shutdown();
    Check(g_tick == nullptr, "shutdown removes the tick");
    Check(g_projRows.empty(), "shutdown empties the second projectile table");
    Check(g_ghostLib.empty(), "shutdown empties the effect library of the core");

    std::printf(g_failed ? "\n%d FAILED\n" : "\nall passed\n", g_failed);
    return g_failed ? 1 : 0;
}
