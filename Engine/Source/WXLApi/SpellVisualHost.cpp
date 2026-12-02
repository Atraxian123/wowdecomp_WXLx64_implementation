// The core's side of the spell visual extra module's engine access. See SpellVisualHost.h.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)
//
// The module asks for a kit by its SpellVisualKit.dbc id; this file hands it to the client's own CGObject_C::PlaySpellVisualKit,
// the function the client plays every spell's kits with (a caster's precast and cast kits, the impact kits on the targets, the
// area kits on the ground), so the models, scales, attachments, animations and sounds are the ones the DBCs describe.

#include "Engine/Source/WXLApi/SpellVisualHost.h"

#ifdef WXL_ALLOW_32BIT_HEADER   // the module API is 64-bit only: a 32-bit client keeps no-ops
namespace wxl::api::spellvisualhost
{
    uint32_t VisualIds(uint32_t, uint32_t*) { return 0; }
    int      KitExists(uint32_t) { return 0; }
    int      PlayKit(const WxlSpellVisualPlay*) { return 0; }
    int      ClearKit(uint64_t, uint32_t, uint32_t) { return 0; }
    int      ClearKitEx(uint64_t, uint32_t, uint32_t, uint32_t) { return 0; }
    uint32_t GoEvents(uint64_t, WxlSpellVisualGoEvent*, uint32_t) { return 0; }
    void     SetTicker(WxlSpellVisualTickFn, void*) {}
    void     SetProjectiles(const WxlSpellVisualProjectile*, uint32_t) {}
    bool     PlanProjectiles(uint64_t, uint32_t, uint8_t, const int32_t*, int32_t, bool, ProjectilePlan*) { return false; }
    bool     PlanProjectilesAtCastStart(uint64_t, uint32_t, uint8_t, const int32_t*, int32_t, bool, ProjectilePlan*) { return false; }
    uint32_t PrecastKitOverride(uint64_t, uint32_t, uint8_t) { return 0; }
    void     Tick(uint32_t) {}
    void     Reset() {}
    void     NoteSpellGo(uint64_t, uint32_t, uint32_t, const float*, uint64_t, const uint64_t*, uint32_t) {}
}
#else

#include "Engine/Source/WXL/Ini.h"
#include "Engine/Source/WXL/Log.h"
#include "Engine/Source/WXLApi/SpellVisualProjectiles.h"
#include "Engine/Source/Os/TimeManager.h"
#include "Engine/Source/Tempest/C3Vector.h"
#include "WoW/Source/DB/DBClient/DBClient.h"
#include "WoW/Source/DB/Rec/SpellRec.h"
#include "WoW/Source/DB/Rec/SpellVisualEffectNameRec.h"
#include "WoW/Source/DB/Rec/SpellVisualKitRec.h"
#include "WoW/Source/Object/ObjectClient/Effect_C.h"
#include "WoW/Source/Object/ObjectClient/Object_C.h"
#include "WoW/Source/Object/ObjectClient/Player_C.h"
#include "WoW/Source/Object/ObjectClient/Unit_C.h"
#include "WoW/Source/ObjectMgrClient/ObjectMgrClient.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <vector>

#ifdef _MSC_VER
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

namespace wxl::api::spellvisualhost
{
    namespace
    {
        WxlSpellVisualTickFn g_ticker = nullptr;
        void*                g_tickerUser = nullptr;

        // the spell visuals that have a second projectile, and the turns taken (see SpellVisualProjectiles.h)
        ProjectileTable g_projectiles;

        // The choices made when casts began, waiting for the same casts to go off (see PlanProjectilesAtCastStart).
        struct PendingPlan { uint64_t caster; uint32_t spellId; uint8_t castCount; uint32_t atMs; ProjectilePlan plan; bool used; };
        std::unordered_map<uint64_t, PendingPlan> g_pendingPlans;
        constexpr uint32_t kPendingPlanMaxAgeMs = 120000;      // no cast bar is that long: an older entry is a cast that never went off
        uint64_t PendingKey(uint64_t caster, uint32_t spellId, uint8_t castCount) { return (caster * 0x9E3779B97F4A7C15ull) ^ (static_cast<uint64_t>(spellId) << 8) ^ castCount; }

        uint32_t NextRandom()
        {
            static uint32_t s = OsGetAsyncTimeMs() | 1u;     // xorshift: plenty for a coin flip
            s ^= s << 13;
            s ^= s >> 17;
            s ^= s << 5;
            return s;
        }

        constexpr uint32_t kEventRing = 64;
        WxlSpellVisualGoEvent g_events[kEventRing];
        uint64_t              g_eventCount = 0;     // events ever noted: the newest has this sequence

        CGObject_C* Object(const WOWGUID& guid)
        {
            return ClntObjMgrObjectPtr(guid, static_cast<TypeMask>(TYPEMASK_OBJECT), __FILE__, __LINE__);
        }

        // The calls into the client's kit code, each behind SEH: a fault in one (a model half loaded, an object being destroyed)
        // is logged and answered with "not done" instead of taking the client down. No C++ object with a destructor lives in them.
        bool PlayGuarded(CGObject_C* host, const PlaySpellVisuaKitData& data)
        {
#ifdef _MSC_VER
            __try { host->PlaySpellVisualKit(data); return true; }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
#else
            host->PlaySpellVisualKit(data);
            return true;
#endif
        }

        int ClearGuarded(CGObject_C* object, int32_t kitId, uint32_t spellId, bool decay)
        {
            int removed = 0;
#ifdef _MSC_VER
            __try
#endif
            {
                CEffect* effect = object->m_effectList;
                while (effect)
                {
                    CEffect* next = effect->m_next;       // MoveToDestroyList unlinks the effect
                    if (effect->m_kitRec && effect->m_kitRec->m_id == kitId && effect->m_spellId == spellId)
                    {
                        // The client's own way to end a spell's effect when its aura goes: a model with a decay animation (sequence 159)
                        // plays it and is destroyed when it ends, any other is destroyed at once. Without `decay` it is always at once.
                        if (decay) object->OnSpellEffectClear(effect);
                        else       effect->MoveToDestroyList();
                        ++removed;
                    }
                    effect = next;
                }

                // A kit's "character procedures" (SpellVisualKit.dbc CharProc columns) are kept on the unit apart from its effect list:
                // a tint (1) in the unit's proc effects, an alpha fade (14) in its aura effects. They stay until released, by spell id
                // (that is how the client itself releases them), so a kit that has them is released here too.
                if (object->m_obj->m_type & 0x8)
                {
                    CGUnit_C* unit = static_cast<CGUnit_C*>(object);
                    const SpellVisualKitRec* kit = g_spellVisualKitDB.GetRecord(kitId);
                    for (int i = 0; kit && i < 4; ++i)
                    {
                        if (kit->m_charProc[i] == 1)
                        {
                            for (const CEffect* e = unit->m_procEffects; e; e = e->m_next) if (e->m_spellId == spellId) ++removed;
                            unit->ReleaseEffectsBySpell(static_cast<int32_t>(spellId));
                        }
                        else if (kit->m_charProc[i] == 14)
                        {
                            for (const CEffect* e = unit->m_auraEffects; e; e = e->m_next) if (e->m_spellId == spellId) ++removed;
                            unit->ReleaseAurasBySpell(static_cast<int32_t>(spellId));
                        }
                    }
                }
            }
#ifdef _MSC_VER
            __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
#endif
            return removed;
        }

        bool TickGuarded(uint32_t nowMs, uint32_t reset)
        {
#ifdef _MSC_VER
            __try { g_ticker(g_tickerUser, nowMs, reset); return true; }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
#else
            g_ticker(g_tickerUser, nowMs, reset);
            return true;
#endif
        }

        void CallTicker(uint32_t nowMs, uint32_t reset)
        {
            if (!g_ticker) return;
            if (!TickGuarded(nowMs, reset))
            {
                // a fault inside the module: it is cut off for the session rather than faulting every frame
                wxl::LogCat("SVX", "the spell visual extra module faulted in its tick: it is switched off until the client restarts");
                g_ticker = nullptr;
            }
        }
    }

    uint32_t VisualIds(uint32_t spellId, uint32_t* out2)
    {
        if (!out2) return 0;
        out2[0] = out2[1] = 0;
        SpellRec spell;
        if (!spellId || !g_spellDB.GetRecord(static_cast<int32_t>(spellId), &spell)) return 0;
        uint32_t count = 0;
        for (int i = 0; i < 2; ++i)
        {
            const int32_t id = spell.m_spellVisualID[i];
            if (id > 0) { out2[i] = static_cast<uint32_t>(id); ++count; }
        }
        return count;
    }

    int KitExists(uint32_t kitId)
    {
        return kitId && g_spellVisualKitDB.GetRecord(static_cast<int32_t>(kitId)) ? 1 : 0;
    }

    int PlayKit(const WxlSpellVisualPlay* p)
    {
        if (!p || p->structSize < offsetof(WxlSpellVisualPlay, radius) + sizeof(p->radius) || !p->hostGuid || !p->spellId || !p->kitId) return 0;
        switch (p->kitType)
        {
            case WXL_SPELLVISUAL_KIT_ONCE: case WXL_SPELLVISUAL_KIT_AREA_ONCE: case WXL_SPELLVISUAL_KIT_LOOP: case WXL_SPELLVISUAL_KIT_AREA_LOOP: break;
            default: return 0;
        }

        SpellRec spell;
        if (!g_spellDB.GetRecord(static_cast<int32_t>(p->spellId), &spell))
        {
            if (wxl::LogThrottle("svx.play.spell", 4, 500)) wxl::LogCat("SVX", "play kit %u: spell %u is not in Spell.dbc", p->kitId, p->spellId);
            return 0;
        }
        const SpellVisualKitRec* kit = g_spellVisualKitDB.GetRecord(static_cast<int32_t>(p->kitId));
        if (!kit)
        {
            if (wxl::LogThrottle("svx.play.kit", 4, 500)) wxl::LogCat("SVX", "play kit %u (spell %u): the kit is not in SpellVisualKit.dbc", p->kitId, p->spellId);
            return 0;
        }
        CGObject_C* host = Object(WOWGUID{ p->hostGuid });
        if (!host || !host->m_obj)
        {
            if (wxl::LogThrottle("svx.play.host", 4, 500)) wxl::LogCat("SVX", "play kit %u (spell %u): the object %llx is not there (out of range?)", p->kitId, p->spellId, static_cast<unsigned long long>(p->hostGuid));
            return 0;
        }
        // a ground kit hangs on the caster's effect list and the client wants a unit there (CEffect::InitFromUnit)
        if (p->atPosition && !(host->m_obj->m_type & 0x8))
        {
            if (wxl::LogThrottle("svx.play.unit", 4, 500)) wxl::LogCat("SVX", "play kit %u (spell %u) at a ground point: the carrying object %llx is not a unit", p->kitId, p->spellId, static_cast<unsigned long long>(p->hostGuid));
            return 0;
        }

        // what the kit holds, once per kit: the first thing to look at when a kit does not behave
        static std::vector<int32_t> described;
        if (std::find(described.begin(), described.end(), kit->m_id) == described.end())
        {
            described.push_back(kit->m_id);
            wxl::LogCat("SVX", "SpellVisualKit %d holds: effect names head %d chest %d base %d hands %d/%d breath %d weapons %d/%d special %d/%d/%d world %d; sound %d, shake %d; "
                        "character procedures %d %d %d %d (1 = tint, 14 = alpha fade, 13 = flash); anim %d/%d; flags 0x%x", kit->m_id, kit->m_headEffect, kit->m_chestEffect,
                        kit->m_baseEffect, kit->m_leftHandEffect, kit->m_rightHandEffect, kit->m_breathEffect, kit->m_leftWeaponEffect, kit->m_rightWeaponEffect,
                        kit->m_specialEffect[0], kit->m_specialEffect[1], kit->m_specialEffect[2], kit->m_worldEffect, kit->m_soundID, kit->m_shakeID,
                        kit->m_charProc[0], kit->m_charProc[1], kit->m_charProc[2], kit->m_charProc[3], kit->m_startAnimID, kit->m_animID, static_cast<uint32_t>(kit->m_flags));
        }

        // what the object already carries, so the effects this call adds can be told apart afterwards
        std::vector<const CEffect*> before;
        for (const CEffect* e = host->m_effectList; e; e = e->m_next) before.push_back(e);

        PlaySpellVisuaKitData data(&spell, kit, p->kitType);
        data.m_playAnim = 0;                    // the kit's animation ids are for a caster, never for a target
        C3Vector position(0.0f, 0.0f, 0.0f);
        if (p->atPosition)
        {
            position = C3Vector(p->pos[0], p->pos[1], p->pos[2]);
            data.m_position = &position;
            data.m_someGUID = WOWGUID{ p->hostGuid };   // what the client's own targeting kit passes: the object that carries the effects
        }

        if (!PlayGuarded(host, data))
        {
            if (wxl::LogThrottle("svx.play.fault", 4, 500))
                wxl::LogCat("SVX", "playing SpellVisualKit %u for spell %u faulted inside the client: skipped", p->kitId, p->spellId);
            return 0;
        }

        // What the call added to the object: the effects of a ground kit with a radius are told to cover it, as a dynamic object
        // (Blizzard, Consecration) is scaled; effects this call did not add are left alone.
        const bool birth = p->structSize >= offsetof(WxlSpellVisualPlay, flags) + sizeof(p->flags) && (p->flags & WXL_SPELLVISUAL_PLAY_BIRTH_HOLD) != 0;
        const uint64_t precastCaster = (p->structSize >= offsetof(WxlSpellVisualPlay, precastCasterGuid) + sizeof(p->precastCasterGuid) &&
                                        (p->kitType == WXL_SPELLVISUAL_KIT_LOOP || p->kitType == WXL_SPELLVISUAL_KIT_AREA_LOOP)) ? p->precastCasterGuid : 0;
        uint32_t added = 0, onGround = 0;      // effects this call created; of them, the ones placed in the world (CEffect::InitFromUnit sets 0x8000)
        for (CEffect* e = host->m_effectList; e; e = e->m_next)
        {
            if (e->m_kitRec != kit || std::find(before.begin(), before.end(), e) != before.end()) continue;
            ++added;
            e->m_wxlScaleCaster = WOWGUID{ precastCaster };   // before the sequences start: CEffect::WxlPrecastSpeed scales them to that caster's cast time
            if (birth) e->WxlBeginBirthHold();        // birth -> hold or stand on a loop (a no-op for an effect without a model)
            if (!(e->m_flags & 0x8000)) continue;
            ++onGround;
            if (p->atPosition && p->radius > 0.0f)
                e->m_wxlAreaRadius = std::max(0.1f, std::min(100.0f, p->radius));   // CEffect::TransformPosition scales the model to cover it once it has loaded
        }
        if (p->atPosition ? !onGround : !added)
        {
            if (wxl::LogThrottle("svx.play.none", 4, 500))
                wxl::LogCat("SVX", "kit %u (spell %u, type %u) was played but created no effect %s", p->kitId, p->spellId, p->kitType,
                            p->atPosition ? "on the ground: a ground kit needs a world effect (or a base effect) in SpellVisualKit.dbc, and its effect name needs a model; head, chest and hand effects are not placed on the ground"
                                          : "(the kit names no effect for this object, or its effect names have no model)");
        }
        return 1;
    }

    int ClearKit(uint64_t hostGuid, uint32_t spellId, uint32_t kitId)
    {
        return ClearKitEx(hostGuid, spellId, kitId, 0);
    }

    int ClearKitEx(uint64_t hostGuid, uint32_t spellId, uint32_t kitId, uint32_t flags)
    {
        if (!hostGuid || !spellId || !kitId) return 0;
        CGObject_C* object = Object(WOWGUID{ hostGuid });
        if (!object || !object->m_obj) return 0;       // gone: its effects went with it
        const int removed = ClearGuarded(object, static_cast<int32_t>(kitId), spellId, (flags & WXL_SPELLVISUAL_CLEAR_DECAY) != 0);
        if (removed < 0)
        {
            if (wxl::LogThrottle("svx.clear.fault", 4, 500)) wxl::LogCat("SVX", "clearing SpellVisualKit %u of spell %u faulted inside the client", kitId, spellId);
            return 0;
        }
        return removed;
    }

    uint32_t GoEvents(uint64_t afterSequence, WxlSpellVisualGoEvent* out, uint32_t max)
    {
        if (!out || !max) return 0;
        const uint64_t oldest = g_eventCount > kEventRing ? g_eventCount - kEventRing + 1 : 1;
        const uint64_t first = std::max(afterSequence + 1, oldest);
        uint32_t count = 0;
        for (uint64_t seq = first; seq <= g_eventCount && count < max; ++seq)
            out[count++] = g_events[(seq - 1) % kEventRing];
        return count;
    }

    void SetTicker(WxlSpellVisualTickFn fn, void* user)
    {
        g_ticker = fn;
        g_tickerUser = user;
    }

    void Tick(uint32_t nowMs)
    {
        if (g_ticker) CallTicker(nowMs, 0);
    }

    void Reset()
    {
        g_projectiles.ResetTurns();
        g_pendingPlans.clear();
        if (g_ticker) CallTicker(OsGetAsyncTimeMs(), 1);
    }

    void SetProjectiles(const WxlSpellVisualProjectile* rows, uint32_t count)
    {
        g_projectiles.Set(rows, count);
        g_pendingPlans.clear();
        wxl::LogCat("SVX", "second projectiles: %zu spell visual(s)", g_projectiles.Size());
    }

    // The plan of a spell as far as the DBCs allow: false when it has no second projectile (or the DBCs lack what it names). `advance` false
    // chooses without taking an alternating spell's turn.
    static bool MakePlan(uint64_t caster, uint32_t spellId, const int32_t* visualIds, int32_t primaryVisualId, bool reducedViolence, bool advance, ProjectilePlan& plan)
    {
        if (!g_projectiles.Size()) return false;                // the module has no second projectile to offer: nothing to look at

        if (!g_projectiles.Plan(caster, spellId, visualIds, primaryVisualId, reducedViolence, NextRandom(), plan, advance)) return false;

        if (!g_spellVisualDB.GetRecord(plan.secondVisualId))
        {
            if (wxl::LogThrottle("svx.proj.visual", 4, 500))
                wxl::LogCat("SVX", "spell %u: the second projectile's SpellVisual %d is not in SpellVisual.dbc: the spell goes off as usual", spellId, plan.secondVisualId);
            return false;
        }
        if (plan.secondImpactKit && !g_spellVisualKitDB.GetRecord(static_cast<int32_t>(plan.secondImpactKit)))
        {
            if (wxl::LogThrottle("svx.proj.kit", 4, 500))
                wxl::LogCat("SVX", "spell %u: the second projectile's impact kit %u is not in SpellVisualKit.dbc: that visual's own impact kit is used", spellId, plan.secondImpactKit);
            plan.secondImpactKit = 0;
        }
        if (plan.secondPrecastKit && !g_spellVisualKitDB.GetRecord(static_cast<int32_t>(plan.secondPrecastKit)))
        {
            if (wxl::LogThrottle("svx.proj.precast", 4, 500))
                wxl::LogCat("SVX", "spell %u: the second projectile's precast kit %u is not in SpellVisualKit.dbc: none is played", spellId, plan.secondPrecastKit);
            plan.secondPrecastKit = 0;
        }
        if (plan.secondMotion && !g_spellMissileMotionDB.GetRecord(static_cast<int32_t>(plan.secondMotion)))
        {
            if (wxl::LogThrottle("svx.proj.motion", 4, 500))
                wxl::LogCat("SVX", "spell %u: the second projectile's motion function %u is not in SpellMissileMotion.dbc: it flies with the first projectile's", spellId, plan.secondMotion);
            plan.secondMotion = 0;
        }
        if (plan.secondCastKit && !g_spellVisualKitDB.GetRecord(static_cast<int32_t>(plan.secondCastKit)))
        {
            if (wxl::LogThrottle("svx.proj.cast", 4, 500))
                wxl::LogCat("SVX", "spell %u: the second projectile's cast kit %u is not in SpellVisualKit.dbc: none is played", spellId, plan.secondCastKit);
            plan.secondCastKit = 0;
        }
        return true;
    }

    static void LogPlan(const char* when, uint64_t caster, uint32_t spellId, const ProjectilePlan& plan)
    {
        if (!wxl::ini::GetInt("SpellVisualExtra", "Debug", 0)) return;
        static const char* const kNames[] = { "normal", "the first projectile only", "the second projectile only", "both projectiles" };
        wxl::LogCat("SVX", "spell %u of %llx (%s): %s (second: SpellVisual %d, impact kit %u, precast kit %u, cast kit %u, motion %u)", spellId, static_cast<unsigned long long>(caster), when,
                    kNames[plan.choice & 3], plan.secondVisualId, plan.secondImpactKit, plan.secondPrecastKit, plan.secondCastKit, plan.secondMotion);
    }

    bool PlanProjectilesAtCastStart(uint64_t caster, uint32_t spellId, uint8_t castCount, const int32_t* visualIds, int32_t primaryVisualId, bool reducedViolence, ProjectilePlan* out)
    {
        if (!out) return false;
        *out = ProjectilePlan();

        ProjectilePlan plan;
        if (!MakePlan(caster, spellId, visualIds, primaryVisualId, reducedViolence, false, plan)) return false;

        const uint32_t now = OsGetAsyncTimeMs();
        if (g_pendingPlans.size() > 256)                       // casts that never went off: forget the old ones
            for (auto it = g_pendingPlans.begin(); it != g_pendingPlans.end();)
                it = (now - it->second.atMs > kPendingPlanMaxAgeMs) ? g_pendingPlans.erase(it) : std::next(it);
        if (g_pendingPlans.size() > 1024) g_pendingPlans.clear();

        g_pendingPlans[PendingKey(caster, spellId, castCount)] = { caster, spellId, castCount, now, plan, false };
        LogPlan("cast starts", caster, spellId, plan);
        *out = plan;
        return true;
    }

    uint32_t PrecastKitOverride(uint64_t caster, uint32_t spellId, uint8_t castCount)
    {
        if (g_pendingPlans.empty()) return 0;
        auto it = g_pendingPlans.find(PendingKey(caster, spellId, castCount));
        if (it == g_pendingPlans.end()) return 0;
        const PendingPlan& p = it->second;
        if (p.caster != caster || p.spellId != spellId || p.castCount != castCount || OsGetAsyncTimeMs() - p.atMs > kPendingPlanMaxAgeMs) return 0;
        return p.plan.choice != kProjectileFirstOnly ? p.plan.secondPrecastKit : 0;
    }

    bool PlanProjectiles(uint64_t caster, uint32_t spellId, uint8_t castCount, const int32_t* visualIds, int32_t primaryVisualId, bool reducedViolence, ProjectilePlan* out)
    {
        if (!out) return false;
        *out = ProjectilePlan();

        // the same cast chose when it began: keep that choice, so the precast kit and the projectile agree
        // (the entry stays, marked used, until it is old: the client's precast animation code may still ask PrecastKitOverride while the cast is being cleared)
        auto pending = g_pendingPlans.find(PendingKey(caster, spellId, castCount));
        if (pending != g_pendingPlans.end() && !pending->second.used)
        {
            const PendingPlan found = pending->second;
            pending->second.used = true;
            if (found.caster == caster && found.spellId == spellId && found.castCount == castCount && OsGetAsyncTimeMs() - found.atMs <= kPendingPlanMaxAgeMs &&
                found.plan.secondVisualId != primaryVisualId)
            {
                if (found.plan.alternate) g_projectiles.Advance(caster, spellId);
                LogPlan("goes off", caster, spellId, found.plan);
                *out = found.plan;
                return true;
            }
        }

        ProjectilePlan plan;
        if (!MakePlan(caster, spellId, visualIds, primaryVisualId, reducedViolence, true, plan)) return false;
        LogPlan("goes off", caster, spellId, plan);
        *out = plan;
        return true;
    }

    void NoteSpellGo(uint64_t caster, uint32_t spellId, uint32_t targetFlags, const float* dest, uint64_t objectTarget, const uint64_t* hits, uint32_t hitCount)
    {
        if (!g_ticker) return;      // nobody is listening: not even the ring is kept
        WxlSpellVisualGoEvent e = {};
        e.sequence     = g_eventCount + 1;
        e.casterGuid   = caster;
        e.objectTarget = objectTarget;
        e.spellId      = spellId;
        e.targetFlags  = targetFlags;
        if (dest) { e.dest[0] = dest[0]; e.dest[1] = dest[1]; e.dest[2] = dest[2]; }
        e.atMs         = OsGetAsyncTimeMs();
        const WOWGUID player = ClntObjMgrGetActivePlayer();
        e.casterIsPlayer = caster && player.m_guid == caster ? 1u : 0u;
        e.hitCount     = std::min<uint32_t>(hits ? hitCount : 0, WXL_SPELLVISUAL_MAX_HITS);
        for (uint32_t i = 0; i < e.hitCount; ++i) e.hit[i] = hits[i];
        g_events[g_eventCount % kEventRing] = e;
        ++g_eventCount;
    }
}
#endif
