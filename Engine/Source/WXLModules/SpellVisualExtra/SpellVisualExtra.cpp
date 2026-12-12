// The spell visual extra module: draws extra SpellVisualKit.dbc kits on the targets of a spell, driven by the sidecar
// SpellVisualExtra.csv. See SpellVisualExtra.md.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)
//
// The module decides what goes where and when; the core plays the kits (spellVisualPlayKit) with the client's own code and takes
// them off again (spellVisualClearKit). What the module watches is what the spell area module watches: the units that are
// casting or channeling, the targets of the cast in progress and the spells that just went off.
//
//   TargetPrecastKit      a looping kit on the target of the cast while the caster is precasting; removed when the cast ends
//   TargetCastKit         a one-shot kit on every unit the spell hit, when it goes off (SMSG_SPELL_GO)
//   TargetChannelKit      a looping kit on the target of the channel while the caster channels; removed when it ends
//   TargetPrecastAreaKit  a looping ground kit on the target area while the caster is precasting; removed when the cast ends
//
// And the visual effects (VisualEffectsExtra.csv: a library of ghost looks; the eight Caster/Target Precast/Cast/Channel/State Effect columns
// of SpellVisualExtra.csv name one for each moment): the module tells the core which unit has which effect when (ghostApply, ghostRelease) and the
// wxl_ghost module draws them.
//   Precast   from the cast's start until it ends; Channel  while the channel runs; Cast  at spell go, for the effect's DurationMs;
//   State     while a visible unit has an aura of the spell (the target one on the unit that has it, the caster one on who cast it).
#include "SpellVisualExtraCsv.h"
#include "VisualEffectsExtraCsv.h"
#include "wxl_module.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

namespace wxl::spellvisualextra
{
    namespace
    {
        const char* const kSection = "SpellVisualExtra";
        const char* const kLog     = "SVX";
        constexpr uint32_t kMaxCasters = 96;
        constexpr uint32_t kGoBatch    = 16;
        constexpr uint32_t kGoMaxAgeMs = 1500;   // a spell that went off longer ago than this is not drawn on (a hitch, a reload)

        struct Config
        {
            bool        enabled    = true;
            bool        own        = true;     // the active player's casts
            bool        others     = true;     // every other visible unit's casts
            bool        precast    = true;     // TargetPrecastKit
            bool        cast       = true;     // TargetCastKit
            bool        channel    = true;     // TargetChannelKit
            bool        area       = true;     // TargetPrecastAreaKit
            bool        birth      = true;     // BirthAnimation: a looping kit's models play their birth animation, then hold or stand on a loop
            bool        projectiles = true;    // Projectiles: the second projectile (SecondProjectile, SecondImpactKit, SecondPrecastKit, SecondCastKit, SecondProjectileMotion, ProjectileFlags)
            bool        decay      = true;     // DecayOnClear: a kit's model plays its decay animation when the kit is taken off
            bool        debug      = false;    // log what is decided and what the client answered (Debug=1)
            int         pollMs     = 33;       // how often the casters are looked at
            int         maxEffects = 64;       // kits drawn at the same time (the looping ones); one-shot kits are not counted
            int         maxTargets = 16;       // units a single spell's cast kit is drawn on
            std::string file       = "SpellVisualExtra.csv";
            bool        effects    = true;     // Effects: the visual effect columns
            std::string effectsFile = "VisualEffectsExtra.csv";
            bool        reloadOnLoad = true;   // ReloadOnLoad: both sidecars are read again after every loading screen
        };

        // A kit the module has played and must take off again: it belongs to `host`'s object.
        struct Played { uint64_t host; uint32_t spell; uint32_t kit; };

        // A visual effect the module has put on a unit and must end again: the token names it to the core.
        struct GhostH { uint64_t unit; uint32_t token; };

        // One cast being watched: a caster and its spell. A pushback moves the cast's start and end, so neither identifies it;
        // a new cast of the same spell is told by starting after the old one's end.
        struct CastState
        {
            uint64_t caster = 0;
            uint32_t spell = 0, endMs = 0;
            bool     unitDone = false, areaDone = false, fxDone = false;   // each kit and effect is played once per cast, when the cast's targets are known
            uint32_t seen = 0;
            std::vector<Played> played;
            std::vector<GhostH> ghosts;
        };

        struct ChannelState
        {
            uint64_t caster = 0;
            uint32_t spell = 0;
            uint64_t target = 0;
            bool     evaluated = false;
            uint32_t seen = 0;
            std::vector<Played> played;
            std::vector<GhostH> ghosts;
        };

        // An effect that follows an aura (the State columns): who it is on, for which spell, and whether it is the caster's or the target's one.
        struct StateFx { uint64_t unit; uint32_t spell; int kind; GhostH h; uint32_t seen; };

        Config   g_cfg;
        RowTable g_rows;                                         // keyed by SpellVisual.dbc id
        RowTable g_spellRows;                                    // keyed by spell id (the SpellID column): ahead of g_rows for that spell
        std::unordered_map<uint32_t, const Row*> g_rowCache;     // spell id -> its row or nullptr; dropped whenever g_rows changes
        std::unordered_map<uint32_t, bool>       g_kitOk;        // kit id -> exists in SpellVisualKit.dbc (asked once)
        std::vector<CastState>    g_casts;
        std::vector<ChannelState> g_channels;
        uint32_t g_pollId = 0, g_lastPoll = 0, g_lastCheck = 0;
        uint64_t g_goSeq = 0;
        bool     g_goPrimed = false, g_started = false, g_loaded = false;
        uint64_t g_iniStamp = 0, g_csvStamp = 0;

        EffectTable g_fx;                           // VisualEffectsExtra.csv
        uint64_t    g_fxStamp = 0;
        // The colors of the effects come from ParticleColor.dbc, which the client has not loaded yet when this module starts: a color that is not found is tried again,
        // quietly, once a second (CheckFiles) for kColorRetries seconds, and said only if it is still missing then.
        constexpr int kColorRetries = 60;
        bool        g_colorsMissing = false;
        int         g_colorRetries = 0;
        uint32_t    g_nextToken = 1;
        std::vector<StateFx> g_stateFx;
        bool        g_anyState = false;             // some row has a State effect: the auras are looked at
        uint32_t    g_stateId = 0, g_lastStatePoll = 0;
        bool        g_reloadAfterLoad = false;      // the world was left (a loading screen is under way): the sidecars are read again on the first frame in the next one
        constexpr uint32_t kStatePollMs = 250;
        constexpr uint32_t kMaxAuraHolders = 1024;
        constexpr uint32_t kDefaultCastFxMs = 3000;  // a Cast effect with no DurationMs

        const WxlApi* Api() { return wxl::module::Api(); }

        // The decisions and what the client answered, when [SpellVisualExtra] Debug=1.
        template <typename... Args> void Dbg(const char* fmt, Args... args)
        {
            if (g_cfg.debug) wxl::LogCat(kLog, fmt, args...);
        }

        // ------------------------------------------------------------------------------------------ files and ini
        bool FolderPath(const std::string& name, char* path, size_t cap)
        {
            if (name.find(':') != std::string::npos || name.find('\\') == 0)   // a full path as it is
                return std::snprintf(path, cap, "%s", name.c_str()) > 0;
            std::string dir = wxl::WorkingDirectory();
            if (dir.empty()) return false;
            if (dir.back() != '\\' && dir.back() != '/') dir += '\\';
            std::string full = dir + name;
#ifndef _WIN32
            for (char& c : full) if (c == '\\') c = '/';
#endif
            return std::snprintf(path, cap, "%s", full.c_str()) > 0;
        }

        uint64_t FileStamp(const char* path)
        {
#ifdef _WIN32
            WIN32_FILE_ATTRIBUTE_DATA d;
            if (!GetFileAttributesExA(path, GetFileExInfoStandard, &d)) return 0;
            return (static_cast<uint64_t>(d.ftLastWriteTime.dwHighDateTime) << 32) | d.ftLastWriteTime.dwLowDateTime;
#else
            std::ifstream f(path, std::ios::binary | std::ios::ate);   // no timestamp without the OS: the size, so a change shows
            return f ? static_cast<uint64_t>(f.tellg()) + 1 : 0;
#endif
        }

        // A bare name is looked for in <client folder>\WXL first (where the module's files live), then beside the executable.
        bool ResolvePath(const std::string& name, char* path, size_t cap)
        {
            const bool bare = name.find('\\') == std::string::npos && name.find('/') == std::string::npos && name.find(':') == std::string::npos;
            if (bare && FolderPath("WXL\\" + name, path, cap) && FileStamp(path) != 0) return true;
            return FolderPath(name, path, cap);
        }

        int IniInt(const char* key, int def) { return Api()->iniGetInt(kSection, key, def); }

        std::string IniStr(const char* key)
        {
            char out[260] = {};
            return Api()->iniGetString(kSection, key, out, sizeof(out)) ? std::string(out) : std::string();
        }

        void LoadConfig()
        {
            Config c;
            c.enabled    = IniInt("Enabled", 1) != 0;
            c.own        = IniInt("Own", 1) != 0;
            c.others     = IniInt("Others", 1) != 0;
            c.precast    = IniInt("Precast", 1) != 0;
            c.cast       = IniInt("Cast", 1) != 0;
            c.channel    = IniInt("Channel", 1) != 0;
            c.area       = IniInt("Area", 1) != 0;
            c.birth      = IniInt("BirthAnimation", 1) != 0;
            c.projectiles = IniInt("Projectiles", 1) != 0;
            c.decay      = IniInt("DecayOnClear", 1) != 0;
            c.debug      = IniInt("Debug", 0) != 0;
            c.pollMs     = std::max(0, std::min(500, IniInt("PollMs", c.pollMs)));
            c.maxEffects = std::max(1, std::min(512, IniInt("MaxEffects", c.maxEffects)));
            c.maxTargets = std::max(1, std::min(static_cast<int>(WXL_SPELLVISUAL_MAX_HITS), IniInt("MaxTargets", c.maxTargets)));
            const std::string file = IniStr("File");
            if (!file.empty()) c.file = file;
            c.effects = IniInt("Effects", 1) != 0;
            const std::string effectsFile = IniStr("EffectsFile");
            if (!effectsFile.empty()) c.effectsFile = effectsFile;
            c.reloadOnLoad = IniInt("ReloadOnLoad", 1) != 0;
            const bool was = g_cfg.enabled;
            g_cfg = c;
            if (!g_loaded || was != c.enabled)
                wxl::LogCat(kLog, "spell visual extra: %s (own %d, others %d, precast %d, cast %d, channel %d, area %d, poll %d ms, at most %d looping kits, %d targets per cast)",
                            c.enabled ? "on" : "off", c.own, c.others, c.precast, c.cast, c.channel, c.area, c.pollMs, c.maxEffects, c.maxTargets);
        }

        void LogProblems(const std::string& problems)
        {
            size_t at = 0;
            while (at < problems.size())
            {
                const size_t eol = problems.find('\n', at);
                wxl::LogCat(kLog, "%s %s", g_cfg.file.c_str(), problems.substr(at, eol - at).c_str());
                if (eol == std::string::npos) break;
                at = eol + 1;
            }
        }

        // Hands the core the spell visuals that have a second projectile, so it launches them when such a spell goes off. Empty when the module is
        // off or Projectiles=0: the spells then go off as the client always did. Called whenever the sidecar or the ini was read.
        void PushProjectiles()
        {
            const WxlApi* api = Api();
            std::vector<WxlSpellVisualProjectile> rows;
            if (g_cfg.enabled && g_cfg.projectiles)
                for (const auto& kv : g_rows)
                    if (kv.second.projectiles) rows.push_back({ kv.first, kv.second.secondProjectile, kv.second.secondImpact, kv.second.secondPrecast, kv.second.secondCast, kv.second.secondMotion, kv.second.projFlags });

            if (!api || !WXL_API_HAS(api, spellVisualSetProjectiles))
            {
                if (!rows.empty()) wxl::LogCat(kLog, "%s: %zu spell visual(s) name a second projectile, but this core has no support for it: ignored", g_cfg.file.c_str(), rows.size());
                return;
            }
            api->spellVisualSetProjectiles(rows.empty() ? nullptr : rows.data(), static_cast<uint32_t>(rows.size()));
            Dbg("second projectiles: %zu spell visual(s) handed to the client", rows.size());
        }

        void LoadSidecar()
        {
            g_rowCache.clear();
            g_kitOk.clear();
            char path[1024] = {};
            ResolvePath(g_cfg.file, path, sizeof(path));
            g_csvStamp = FileStamp(path);
            if (!g_csvStamp)
            {
                g_rows.clear();
                g_spellRows.clear();
                wxl::LogCat(kLog, "%s: not found (looked in the WXL folder and the client folder: %s). Nothing is drawn until it exists.", g_cfg.file.c_str(), path);
                PushProjectiles();
                return;
            }
            std::ifstream f(path, std::ios::binary);
            const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            std::string problems;
            const size_t rows = ParseSidecar(text, g_rows, g_spellRows, problems);
            LogProblems(problems);
            wxl::LogCat(kLog, "%s: %zu spell visual(s) and %zu spell(s) with extra kits (%s)", g_cfg.file.c_str(), rows, g_spellRows.size(), path);
            g_anyState = false;
            for (const auto& kv : g_rows) if (kv.second.fx[kFxCasterState] || kv.second.fx[kFxTargetState]) g_anyState = true;
            for (const auto& kv : g_spellRows) if (kv.second.fx[kFxCasterState] || kv.second.fx[kFxTargetState]) g_anyState = true;
            PushProjectiles();
        }

        // ------------------------------------------------------------------------------------------ what a spell has
        // The sidecar row of a spell: the row of its own spell id (the SpellID column) if there is one, else the row of its first SpellVisual.dbc id that
        // has one (Spell.dbc keeps two). The spell's own row stands for the whole spell: it is not merged with the visual's.
        const Row* RowFor(uint32_t spell)
        {
            auto it = g_rowCache.find(spell);
            if (it != g_rowCache.end()) return it->second;
            const Row* row = nullptr;
            auto own = g_spellRows.find(spell);
            if (own != g_spellRows.end()) row = &own->second;
            uint32_t ids[2] = {};
            if (!row) Api()->spellVisualIds(spell, ids);
            for (uint32_t id : ids)
            {
                if (!id) continue;
                auto r = g_rows.find(id);
                if (r != g_rows.end()) { row = &r->second; break; }
            }
            g_rowCache.emplace(spell, row);
            return row;
        }

        bool KitUsable(uint32_t kit, uint32_t spell)
        {
            auto it = g_kitOk.find(kit);
            if (it == g_kitOk.end())
            {
                const bool ok = Api()->spellVisualKitExists(kit) != 0;
                if (!ok) wxl::LogCat(kLog, "%s: SpellVisualKit %u (used by spell %u) is not in SpellVisualKit.dbc: nothing is drawn for it", g_cfg.file.c_str(), kit, spell);
                it = g_kitOk.emplace(kit, ok).first;
            }
            return it->second;
        }

        // The radius of the spell's area for this caster (what the targeting circle shows), 0 when it has none.
        float AreaRadius(uint32_t spell, uint64_t caster)
        {
            WxlSpellAreaEffects fx = {};
            if (!Api()->spellAreaEffects(spell, caster, &fx)) return 0.0f;
            float r = 0.0f;
            for (float v : fx.radius) r = std::max(r, v);
            return std::min(r, 100.0f);
        }

        // ------------------------------------------------------------------------------------------ visual effects
        bool GhostApiOk()
        {
            const WxlApi* api = Api();
            return WXL_API_HAS(api, ghostModelBoundsZ) && api->ghostSetEffects && api->ghostApply && api->ghostRelease && api->ghostParticleColor;
        }

        float IniFloat(const char* section, const char* key, float def)
        {
            char out[64] = {};
            if (!Api()->iniGetString(section, key, out, sizeof(out))) return def;
            float v = 0;
            return csv::ParseFloat(out, v) ? v : def;
        }

        // Hands the core the library: the effects with their colors worked out. Empty when the module or Effects is off.
        void PushEffects(bool quiet = false)
        {
            g_colorsMissing = false;
            if (!GhostApiOk())
            {
                if (!g_fx.empty()) wxl::LogCat(kLog, "%s: %zu visual effect(s), but this core has no support for them: ignored", g_cfg.effectsFile.c_str(), g_fx.size());
                return;
            }
            const float defPower = IniFloat("Ghost", "FresnelPower", 3.0f), defIntensity = IniFloat("Ghost", "FresnelIntensity", 1.5f);
            const int iniKeep = Api()->iniGetInt("Ghost", "KeepModel", 1);
            const uint32_t defKeep = iniKeep == 0 ? WXL_GHOST_KEEP_REPLACE : (iniKeep == 3 ? WXL_GHOST_KEEP_FADE : WXL_GHOST_KEEP_OVERLAY);     // the default of an effect that leaves KeepModel empty
            std::vector<WxlGhostEffect> out;
            if (g_cfg.enabled && g_cfg.effects)
                for (const auto& kv : g_fx)
                {
                    const EffectRow& r = kv.second;
                    WxlGhostEffect e = {};
                    e.id = kv.first;
                    e.alpha = static_cast<float>(r.transparency) / 100.0f;
                    e.ramp = static_cast<float>(r.rampUp) / 100.0f;
                    // the tint: one level of the row, or (ColorLevel -1) all three, which the core shifts through over ColorShiftTime
                    const bool shifts = r.color && r.colorLevel < 0;
                    uint32_t argb = r.color ? Api()->ghostParticleColor(r.color, r.colorSlot, shifts ? 0u : static_cast<uint32_t>(r.colorLevel)) : 0xFFFFFFFFu;
                    if (r.color && !argb)
                    {
                        g_colorsMissing = true;
                        if (!quiet) wxl::LogCat(kLog, "%s: effect %u: color %u is not in ParticleColor.dbc: grayscale", g_cfg.effectsFile.c_str(), kv.first, r.color);
                        argb = 0xFFFFFFFFu;
                    }
                    e.colorArgb = argb | 0xFF000000u;
                    if (shifts && argb != 0xFFFFFFFFu)
                    {
                        e.colorShiftMs = r.colorShiftMs;
                        for (uint32_t level = 0; level < 3; ++level)
                        {
                            const uint32_t c = Api()->ghostParticleColor(r.color, r.colorSlot, level);
                            e.colorCycleArgb[level] = (c ? c : argb) | 0xFF000000u;       // a level the row does not have takes the start color
                        }
                    }
                    if (r.fresnelColor)
                    {
                        const bool sheenShifts = r.fresnelColorLevel < 0;
                        const uint32_t f = Api()->ghostParticleColor(r.fresnelColor, r.fresnelColorSlot, sheenShifts ? 0u : static_cast<uint32_t>(r.fresnelColorLevel));
                        if (f)
                        {
                            e.fresnelColorArgb = f | 0xFF000000u;
                            if (sheenShifts)
                            {
                                e.fresnelColorShiftMs = r.fresnelColorShiftMs;
                                for (uint32_t level = 0; level < 3; ++level)
                                {
                                    const uint32_t c = Api()->ghostParticleColor(r.fresnelColor, r.fresnelColorSlot, level);
                                    e.fresnelColorCycleArgb[level] = (c ? c : f) | 0xFF000000u;
                                }
                            }
                        }
                        else
                        {
                            g_colorsMissing = true;
                            if (!quiet) wxl::LogCat(kLog, "%s: effect %u: sheen color %u is not in ParticleColor.dbc: the default sheen color", g_cfg.effectsFile.c_str(), kv.first, r.fresnelColor);
                        }
                    }
                    e.type = r.type ? WXL_GHOST_TYPE_FRESNEL : WXL_GHOST_TYPE_PLAIN;
                    e.fresnelPower = r.fresnelPower >= 0.0f ? r.fresnelPower : defPower;
                    e.fresnelIntensity = r.fresnelIntensity >= 0.0f ? r.fresnelIntensity : defIntensity;
                    e.fadeMs = r.fadeMs;
                    e.durationMs = r.durationMs;
                    e.keepModel = r.keepModel < 0 ? defKeep : static_cast<uint32_t>(r.keepModel);
                    e.applicationPoint = r.applicationPoint & WXL_GHOST_POINT_MASK;
                    std::strncpy(e.overlayTexture, r.overlayTexture.c_str(), sizeof(e.overlayTexture) - 1);
                    e.overlayTexture[sizeof(e.overlayTexture) - 1] = 0;
                    e.overlayIntensity = r.overlayIntensity;
                    e.overlayScrollX = r.overlayScrollX;
                    e.overlayScrollY = r.overlayScrollY;
                    e.keepColors = r.color == 0 ? 1u : 0u;       // no Color: the model keeps its own colors
                    e.textureMode = r.textureMode ? 1u : 0u;
                    out.push_back(e);
                }
            Api()->ghostSetEffects(out.empty() ? nullptr : out.data(), static_cast<uint32_t>(out.size()));
            Dbg("visual effects: %zu handed to the core", out.size());
        }

        // `quiet`: the colors that are not found are not said (see kColorRetries); the first load, at start-up, is before the DBC is there
        void LoadEffects(bool quiet = false)
        {
            g_colorRetries = 0;
            char path[1024] = {};
            ResolvePath(g_cfg.effectsFile, path, sizeof(path));
            g_fxStamp = FileStamp(path);
            g_fx.clear();
            if (g_fxStamp)
            {
                std::ifstream f(path, std::ios::binary);
                const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
                std::string problems;
                const size_t n = ParseEffects(text, g_fx, problems);
                size_t at = 0;
                while (at < problems.size())
                {
                    const size_t eol = problems.find('\n', at);
                    wxl::LogCat(kLog, "%s %s", g_cfg.effectsFile.c_str(), problems.substr(at, eol - at).c_str());
                    if (eol == std::string::npos) break;
                    at = eol + 1;
                }
                wxl::LogCat(kLog, "%s: %zu visual effect(s) (%s)", g_cfg.effectsFile.c_str(), n, path);
            }
            PushEffects(quiet);
        }

        bool FxUsable(uint32_t id, uint32_t spell)
        {
            if (g_fx.count(id)) return true;
            if (wxl::LogThrottle("svx.fx.unknown", 6, 500))
                wxl::LogCat(kLog, "%s: spell %u uses visual effect %u, which %s does not have: no effect", g_cfg.file.c_str(), spell, id, g_cfg.effectsFile.c_str());
            return false;
        }

        // Puts effect `id` on `unit` until GhostsOff (or for `durationMs`); true when the core took it.
        bool GhostOnOne(GhostH& h, uint64_t unit, uint32_t id, uint32_t spell, uint32_t durationMs)
        {
            if (!id || !unit || !g_cfg.enabled || !g_cfg.effects || !GhostApiOk() || !FxUsable(id, spell)) return false;
            h.unit = unit;
            h.token = g_nextToken++;
            const int ok = Api()->ghostApply(unit, h.token, id, durationMs);
            Dbg("visual effect %u of spell %u on %llx: %s", id, spell, static_cast<unsigned long long>(unit), ok ? "applied" : "REFUSED by the core");
            return ok != 0;
        }

        void GhostOn(std::vector<GhostH>& track, uint64_t unit, uint32_t id, uint32_t spell)
        {
            GhostH h = {};
            if (GhostOnOne(h, unit, id, spell, 0)) track.push_back(h);
        }

        void GhostOff(const GhostH& h)
        {
            if (GhostApiOk()) Api()->ghostRelease(h.unit, h.token);
        }

        void GhostsOff(std::vector<GhostH>& track)
        {
            for (const GhostH& h : track) GhostOff(h);
            track.clear();
        }

        // ------------------------------------------------------------------------------------------ playing
        size_t LoopingKits()
        {
            size_t n = 0;
            for (const CastState& c : g_casts) n += c.played.size();
            for (const ChannelState& c : g_channels) n += c.played.size();
            return n;
        }

        // Plays a looping kit and remembers it so it can be taken off. False when it was not played (budget, or the object is gone).
        bool PlayTracked(std::vector<Played>& track, uint64_t host, uint32_t spell, uint32_t kit, uint32_t type, const float* pos, float radius, uint64_t precastCaster = 0)
        {
            if (LoopingKits() >= static_cast<size_t>(g_cfg.maxEffects))
            {
                if (wxl::LogThrottle("svx.budget", 4, 500))
                    wxl::LogCat(kLog, "spell %u: %d looping kits are already drawn (MaxEffects): this one is skipped", spell, g_cfg.maxEffects);
                return false;
            }
            WxlSpellVisualPlay p = {};
            p.structSize = sizeof(p);
            p.spellId    = spell;
            p.kitId      = kit;
            p.kitType    = type;
            p.hostGuid   = host;
            p.precastCasterGuid = precastCaster;   // a precast kit: the core scales its animations to this unit's cast time ([Animation] ScalePrecastToCastTime)
            if (g_cfg.birth) p.flags = WXL_SPELLVISUAL_PLAY_BIRTH_HOLD;      // the looping kits: birth -> hold or stand (loop); the clear plays the decay
            if (pos)
            {
                p.atPosition = 1;
                p.pos[0] = pos[0]; p.pos[1] = pos[1]; p.pos[2] = pos[2];
                p.radius = radius;
            }
            const int ok = Api()->spellVisualPlayKit(&p);
            Dbg("play kit %u (type %u) of spell %u on %llx%s: %s", kit, type, spell, static_cast<unsigned long long>(host),
                pos ? " at the ground point" : "", ok ? "handed to the client" : "REFUSED by the core (see the SVX lines above it)");
            if (!ok) return false;
            track.push_back({ host, spell, kit });
            return true;
        }

        void ClearPlayed(std::vector<Played>& track)
        {
            for (const Played& p : track)
            {
                // with the flag, an effect whose model has a decay animation plays it and goes when it ends; an older core only knows the plain clear
                const uint32_t flags = g_cfg.decay ? WXL_SPELLVISUAL_CLEAR_DECAY : 0u;
                const int removed = WXL_API_HAS(Api(), spellVisualClearKitEx) ? Api()->spellVisualClearKitEx(p.host, p.spell, p.kit, flags)
                                                                              : Api()->spellVisualClearKit(p.host, p.spell, p.kit);
                Dbg("clear kit %u of spell %u on %llx%s: %d effect(s) %s%s", p.kit, p.spell, static_cast<unsigned long long>(p.host), flags ? " (decay animation allowed)" : "", removed,
                    flags ? "ended" : "removed", removed ? "" : " (none left: the object is gone or the effects ended by themselves)");
            }
            track.clear();
        }

        void ClearCast(CastState& c) { ClearPlayed(c.played); GhostsOff(c.ghosts); }
        void ClearChannel(ChannelState& c) { ClearPlayed(c.played); GhostsOff(c.ghosts); }

        void ClearState()
        {
            for (const StateFx& s : g_stateFx) GhostOff(s.h);
            g_stateFx.clear();
        }

        void ForgetAll()      // the world is being left: the effects are gone with their objects
        {
            g_casts.clear();
            g_channels.clear();
            g_stateFx.clear();
            g_goPrimed = false;
        }

        void ClearAll()
        {
            for (CastState& c : g_casts) ClearCast(c);
            for (ChannelState& c : g_channels) ClearChannel(c);
            ClearState();
            ForgetAll();
        }

        // ------------------------------------------------------------------------------------------ precast
        CastState* FindCast(uint64_t caster, uint32_t spell)
        {
            for (CastState& c : g_casts) if (c.caster == caster && c.spell == spell) return &c;
            return nullptr;
        }

        void StartCastKits(const WxlSpellAreaCaster& c, const Row& row, CastState& st, bool wantUnit, bool wantArea, bool wantFx)
        {
            WxlSpellAreaPending p = {};
            if (!Api()->spellAreaPendingCast(c.guid, c.castSpell, &p))
            {
                Dbg("spell %u of %llx: the client does not know the cast's targets yet, trying again", c.castSpell, static_cast<unsigned long long>(c.guid));
                return;                                                           // not known yet: next poll
            }
            const bool dest = (p.targetFlags & WXL_SPELLAREA_TARGET_DEST) != 0;
            Dbg("spell %u of %llx: targets: flags 0x%x, object %llx, ground point %s (%.1f, %.1f, %.1f); row: precast %u, area %u", c.castSpell,
                static_cast<unsigned long long>(c.guid), p.targetFlags, static_cast<unsigned long long>(p.objectTarget), dest ? "yes" : "no", p.dest[0], p.dest[1], p.dest[2],
                row.precast, row.area);

            // the unit the cast is aimed at; a cast with no target at all (a self buff, an area around the caster) is aimed at the caster
            const uint64_t target = p.objectTarget ? p.objectTarget : (dest ? 0 : c.guid);

            if (wantFx && !st.fxDone)
            {
                st.fxDone = true;
                GhostOn(st.ghosts, c.guid, row.fx[kFxCasterPrecast], c.castSpell);
                GhostOn(st.ghosts, target, row.fx[kFxTargetPrecast], c.castSpell);
            }

            if (wantUnit && !st.unitDone)
            {
                st.unitDone = true;
                if (!target) Dbg("spell %u: a ground cast has no unit target: no precast kit", c.castSpell);
                else if (KitUsable(row.precast, c.castSpell))
                    PlayTracked(st.played, target, c.castSpell, row.precast, WXL_SPELLVISUAL_KIT_LOOP, nullptr, 0.0f, c.guid);
            }

            if (wantArea && !st.areaDone)
            {
                st.areaDone = true;
                // the target area: the ground point, else where the target unit stands, else around the caster
                float pos[3] = {}, facing = 0.0f;
                bool placed = false;
                if (dest) { pos[0] = p.dest[0]; pos[1] = p.dest[1]; pos[2] = p.dest[2]; placed = true; }
                else placed = Api()->spellAreaObjectPose(p.objectTarget ? p.objectTarget : c.guid, pos, &facing) != 0;
                const float radius = AreaRadius(c.castSpell, c.guid);
                Dbg("spell %u: target area %s at (%.1f, %.1f, %.1f), radius %.1f", c.castSpell, placed ? "found" : "NOT FOUND (no ground point, no pose of the target)", pos[0], pos[1], pos[2], radius);
                if (placed && KitUsable(row.area, c.castSpell))
                    PlayTracked(st.played, c.guid, c.castSpell, row.area, WXL_SPELLVISUAL_KIT_AREA_LOOP, pos, radius, c.guid);
            }
        }

        // True while the client still has the cast's targets: a cast whose pending data is gone was stopped, failed or has gone off.
        bool CastStillPending(const WxlSpellAreaCaster& c)
        {
            WxlSpellAreaPending p = {};
            return Api()->spellAreaPendingCast(c.guid, c.castSpell, &p) != 0;
        }

        void HandleCast(const WxlSpellAreaCaster& c, uint32_t nowMs)
        {
            const Row* row = RowFor(c.castSpell);
            const bool wantUnit = g_cfg.precast && row && row->precast;
            const bool wantArea = g_cfg.area && row && row->area;
            const bool wantFx = g_cfg.effects && row && (row->fx[kFxCasterPrecast] || row->fx[kFxTargetPrecast]);
            if (!wantUnit && !wantArea && !wantFx) return;

            // The client leaves a unit's casting spell set until something clears it, so "casting" is "the cast bar has not run out":
            // a cast whose end time has passed is not in its precast any more, and its kits are taken off.
            const bool running = static_cast<int32_t>(nowMs - c.castEndMs) < 0;

            CastState* st = FindCast(c.guid, c.castSpell);
            if (st && st->endMs && c.castStartMs >= st->endMs)    // the same spell cast again, after the earlier cast ended
            {
                Dbg("spell %u of %llx: cast again: the earlier cast's kits are taken off first", c.castSpell, static_cast<unsigned long long>(c.guid));
                ClearCast(*st);
                g_casts.erase(g_casts.begin() + (st - g_casts.data()));
                st = nullptr;
            }
            if (!running) return;      // over: whatever it has up stays unseen this poll and is taken off below

            if (!st)
            {
                g_casts.push_back(CastState());
                st = &g_casts.back();
                st->caster = c.guid;
                st->spell = c.castSpell;
                Dbg("spell %u of %llx: precast begins (cast bar ends in %d ms)", c.castSpell, static_cast<unsigned long long>(c.guid), static_cast<int>(c.castEndMs - nowMs));
            }
            st->endMs = c.castEndMs;                                // a pushback moves it

            if ((st->unitDone || st->areaDone || st->fxDone) && !CastStillPending(c))
            {
                Dbg("spell %u of %llx: the client dropped the cast's targets: the cast is over", c.castSpell, static_cast<unsigned long long>(c.guid));
                return;                                             // left unseen: cleared below
            }
            st->seen = g_pollId;
            if ((wantUnit && !st->unitDone) || (wantArea && !st->areaDone) || (wantFx && !st->fxDone)) StartCastKits(c, *row, *st, wantUnit, wantArea, wantFx);
        }

        // ------------------------------------------------------------------------------------------ channel
        void HandleChannel(const WxlSpellAreaCaster& c, uint32_t nowMs)
        {
            const Row* row = RowFor(c.channelSpell);
            const bool wantKit = g_cfg.channel && row && row->channel;
            const bool wantFx = g_cfg.effects && row && (row->fx[kFxCasterChannel] || row->fx[kFxTargetChannel]);
            if (!wantKit && !wantFx) return;

            // like a cast, a channel is over once its end time has passed, whatever the unit still says
            if (static_cast<int32_t>(nowMs - c.channelEndMs) >= 0) return;      // left unseen: cleared at the end of the poll

            ChannelState* st = nullptr;
            for (ChannelState& s : g_channels) if (s.caster == c.guid && s.spell == c.channelSpell) { st = &s; break; }
            if (!st)
            {
                g_channels.push_back(ChannelState());
                st = &g_channels.back();
                st->caster = c.guid;
                st->spell = c.channelSpell;
            }
            st->seen = g_pollId;

            // the channel's target can arrive a moment after the channel itself, or change: the kit follows it
            if (!st->evaluated || st->target != c.channelObject)
            {
                ClearChannel(*st);
                st->evaluated = true;
                st->target = c.channelObject;
                Dbg("spell %u of %llx: channel target %llx, channel kit %u", c.channelSpell, static_cast<unsigned long long>(c.guid), static_cast<unsigned long long>(st->target), row->channel);
                if (wantFx)
                {
                    GhostOn(st->ghosts, c.guid, row->fx[kFxCasterChannel], c.channelSpell);
                    GhostOn(st->ghosts, st->target, row->fx[kFxTargetChannel], c.channelSpell);
                }
                if (wantKit && st->target && KitUsable(row->channel, c.channelSpell))
                    PlayTracked(st->played, st->target, c.channelSpell, row->channel, WXL_SPELLVISUAL_KIT_LOOP, nullptr, 0.0f);
            }
        }

        void PollCasters(uint32_t nowMs)
        {
            ++g_pollId;
            WxlSpellAreaCaster casters[kMaxCasters];
            const uint32_t n = Api()->spellAreaCasters(casters, kMaxCasters);
            for (uint32_t i = 0; i < n; ++i)
            {
                const WxlSpellAreaCaster& c = casters[i];
                if (c.isPlayer ? !g_cfg.own : !g_cfg.others) continue;
                if (c.castSpell)    HandleCast(c, nowMs);
                if (c.channelSpell) HandleChannel(c, nowMs);
            }

            // whatever was not seen casting or channeling this time has ended, or its caster is gone: take its kits off
            for (size_t i = g_casts.size(); i-- > 0;)
                if (g_casts[i].seen != g_pollId) { ClearCast(g_casts[i]); g_casts.erase(g_casts.begin() + static_cast<std::ptrdiff_t>(i)); }
            for (size_t i = g_channels.size(); i-- > 0;)
                if (g_channels[i].seen != g_pollId) { ClearChannel(g_channels[i]); g_channels.erase(g_channels.begin() + static_cast<std::ptrdiff_t>(i)); }
        }

        // ------------------------------------------------------------------------------------------ cast (spell go)
        void HandleGo(const WxlSpellVisualGoEvent& e, uint32_t nowMs)
        {
            if (e.casterIsPlayer ? !g_cfg.own : !g_cfg.others) return;
            if (static_cast<int32_t>(nowMs - e.atMs) > static_cast<int32_t>(kGoMaxAgeMs)) return;
            const Row* row = RowFor(e.spellId);
            const bool wantKit = g_cfg.cast && row && row->cast && KitUsable(row->cast, e.spellId);
            const bool wantFx = g_cfg.effects && row && (row->fx[kFxCasterCast] || row->fx[kFxTargetCast]);
            if (!wantKit && !wantFx) return;

            const uint32_t count = std::min<uint32_t>(std::min<uint32_t>(e.hitCount, WXL_SPELLVISUAL_MAX_HITS), static_cast<uint32_t>(g_cfg.maxTargets));

            if (wantFx)      // each lasts its own DurationMs (the core ends it, with its fade); nothing to remember
            {
                auto lastsMs = [&](uint32_t id) { auto it = g_fx.find(id); return it != g_fx.end() && it->second.durationMs ? it->second.durationMs : kDefaultCastFxMs; };
                GhostH h = {};
                if (row->fx[kFxCasterCast]) GhostOnOne(h, e.casterGuid, row->fx[kFxCasterCast], e.spellId, lastsMs(row->fx[kFxCasterCast]));
                if (row->fx[kFxTargetCast])
                    for (uint32_t i = 0; i < count; ++i) GhostOnOne(h, e.hit[i], row->fx[kFxTargetCast], e.spellId, lastsMs(row->fx[kFxTargetCast]));
            }
            if (!wantKit) return;

            Dbg("spell %u went off: %u unit(s) hit, the cast kit %u goes on %u of them", e.spellId, e.hitCount, row->cast, count);
            for (uint32_t i = 0; i < count; ++i)
            {
                WxlSpellVisualPlay p = {};
                p.structSize = sizeof(p);
                p.spellId    = e.spellId;
                p.kitId      = row->cast;
                p.kitType    = WXL_SPELLVISUAL_KIT_ONCE;
                p.hostGuid   = e.hit[i];
                const int ok = Api()->spellVisualPlayKit(&p);   // plays once and fades by itself: nothing to remember
                Dbg("cast kit %u of spell %u on %llx: %s", row->cast, e.spellId, static_cast<unsigned long long>(e.hit[i]), ok ? "handed to the client" : "REFUSED by the core");
            }
        }

        void PollGo(uint32_t nowMs)
        {
            WxlSpellVisualGoEvent ev[kGoBatch];
            if (!g_goPrimed)      // start from now: the spells that went off before the module looked are not replayed
            {
                g_goSeq = 0;
                for (;;)
                {
                    const uint32_t n = Api()->spellVisualGoEvents(g_goSeq, ev, kGoBatch);
                    if (n) g_goSeq = ev[n - 1].sequence;
                    if (n < kGoBatch) break;
                }
                g_goPrimed = true;
                return;
            }
            for (;;)
            {
                const uint32_t n = Api()->spellVisualGoEvents(g_goSeq, ev, kGoBatch);
                for (uint32_t i = 0; i < n; ++i) { g_goSeq = ev[i].sequence; HandleGo(ev[i], nowMs); }
                if (n < kGoBatch) break;
            }
        }

        // ------------------------------------------------------------------------------------------ state (auras)
        // The units that carry an aura of a spell with a State effect get it (TargetStateEffect), and so do the units that cast such an aura
        // (CasterStateEffect). An effect goes when the aura has not been seen on the unit for a poll.
        void TouchState(uint64_t unit, uint32_t spell, int kind, uint32_t fxId)
        {
            if (!unit || !fxId) return;
            for (StateFx& s : g_stateFx)
                if (s.unit == unit && s.spell == spell && s.kind == kind) { s.seen = g_stateId; return; }
            StateFx s = { unit, spell, kind, {}, g_stateId };
            if (GhostOnOne(s.h, unit, fxId, spell, 0)) g_stateFx.push_back(s);
        }

        void PollState(uint32_t nowMs)
        {
            if (!g_anyState || !g_cfg.effects || !GhostApiOk() || !WXL_API_HAS(Api(), ghostAuraHolders)) return;
            if (nowMs - g_lastStatePoll < kStatePollMs) return;
            g_lastStatePoll = nowMs;

            static WxlGhostAuraHolder holders[kMaxAuraHolders];
            const uint32_t n = Api()->ghostAuraHolders(nullptr, 0, holders, kMaxAuraHolders);
            ++g_stateId;
            for (uint32_t i = 0; i < n; ++i)
            {
                const Row* row = RowFor(holders[i].spellId);
                if (!row || !row->effects) continue;
                TouchState(holders[i].unit, holders[i].spellId, 0, row->fx[kFxTargetState]);
                if (holders[i].caster) TouchState(holders[i].caster, holders[i].spellId, 1, row->fx[kFxCasterState]);
            }
            for (size_t i = g_stateFx.size(); i-- > 0;)
                if (g_stateFx[i].seen != g_stateId) { GhostOff(g_stateFx[i].h); g_stateFx.erase(g_stateFx.begin() + static_cast<std::ptrdiff_t>(i)); }
        }

        // ------------------------------------------------------------------------------------------ the tick
        // Reads the ini and the sidecar again whenever they are saved; looks once a second.
        void CheckFiles()
        {
            const uint64_t iniStamp = Api()->iniStamp ? Api()->iniStamp() : 0;
            bool reload = false;
            if (iniStamp != g_iniStamp) { g_iniStamp = iniStamp; LoadConfig(); reload = true; }
            char path[1024] = {};
            ResolvePath(g_cfg.file, path, sizeof(path));
            if (FileStamp(path) != g_csvStamp) reload = true;
            if (reload) LoadSidecar();

            char fxPath[1024] = {};
            ResolvePath(g_cfg.effectsFile, fxPath, sizeof(fxPath));
            if (reload || FileStamp(fxPath) != g_fxStamp) LoadEffects();       // the ini (Effects, the Fresnel defaults) and the library file
            else if (g_colorsMissing && g_colorRetries < kColorRetries)
            {
                // a color was not in ParticleColor.dbc: the DBC may not have been loaded when the file was read (the first load is at start-up)
                ++g_colorRetries;
                PushEffects(g_colorRetries < kColorRetries);
            }
        }

        // Reads both sidecars again whatever their time stamps say (a file replaced by one of the same age, a copy that kept its date, an edit a network
        // drive showed late): what the player changed while the loading screen was up is in the next world.
        void ReloadSidecars()
        {
            wxl::LogCat(kLog, "after a loading screen: %s and %s are read again", g_cfg.file.c_str(), g_cfg.effectsFile.c_str());
            LoadSidecar();
            LoadEffects();
        }

        void OnTick(void*, uint32_t nowMs, uint32_t reset)
        {
            // The client clears its spell visuals when the world is torn down, which is what a loading screen starts with, and ticks again only
            // once there is a world: the first ordinary tick after the reset is the first frame after the loading screen.
            if (reset) { ForgetAll(); g_reloadAfterLoad = g_cfg.reloadOnLoad; return; }
            if (g_reloadAfterLoad)
            {
                g_reloadAfterLoad = false;
                if (g_loaded) ReloadSidecars();      // before the first look at the files there is nothing to read again
            }

            if (!g_loaded || nowMs - g_lastCheck >= 1000u) { g_lastCheck = nowMs; CheckFiles(); g_loaded = true; }

            if (!g_cfg.enabled)
            {
                if (!g_casts.empty() || !g_channels.empty() || !g_stateFx.empty()) ClearAll();   // switched off while kits were up: take them off
                return;
            }
            if (!g_cfg.effects && !g_stateFx.empty()) ClearState();

            if (g_rows.empty() && g_spellRows.empty() && g_casts.empty() && g_channels.empty() && g_stateFx.empty()) return;     // no sidecar: nothing to look at
            if (nowMs - g_lastPoll < static_cast<uint32_t>(g_cfg.pollMs)) return;
            g_lastPoll = nowMs;

            PollCasters(nowMs);
            PollGo(nowMs);
            PollState(nowMs);
        }
    }

    bool Start()
    {
        const WxlApi* api = Api();
        if (!api || !api->setSpellVisualTicker) return false;
        LoadConfig();
        g_iniStamp = api->iniStamp ? api->iniStamp() : 0;
        LoadSidecar();
        LoadEffects(true);
        g_loaded = true;
        g_started = true;
        api->setSpellVisualTicker(&OnTick, nullptr);
        return true;
    }

    void Stop()
    {
        const WxlApi* api = Api();
        if (api && api->setSpellVisualTicker) api->setSpellVisualTicker(nullptr, nullptr);
        if (api && WXL_API_HAS(api, spellVisualSetProjectiles)) api->spellVisualSetProjectiles(nullptr, 0);   // the spells go off as the client always did
        if (api && GhostApiOk()) { ClearState(); api->ghostSetEffects(nullptr, 0); }                          // and the units lose their effects
        // no clearing here: at exit the objects the kits live on may already be gone, and a kit that stays is not a harm
        g_casts.clear();
        g_channels.clear();
        g_started = false;
    }
}
