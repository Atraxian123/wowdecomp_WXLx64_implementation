#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxHooks.h"

#include "Engine/Source/WXL/Ini.h"
#include "Engine/Source/WXL/Log.h"
#include "WoW/Source/DB/DBClient/DBClient.h"
#include "WoW/Source/DB/Rec/SpellRec.h"
#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxArea.h"
#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxRuntime.h"

#include <cstring>

namespace spellfx
{
    namespace
    {
        // [SpellFx] Log=1 (with [Log] Enabled=1) writes every event to WXL.log under SPELLFX.
        void LogEvent(Event event, const Context& c, void*)
        {
            if (!wxl::ini::GetBool("SpellFx", "Log", false)) return;
            static const char* const names[] = { "", "PrecastStart", "PrecastEnd", "Cast", "TravelStart", "TravelEnd", "Impact",
                                                 "AuraStart", "AuraEnd", "AreaStart", "AreaEnd", "ChannelStart", "ChannelEnd",
                                                 "OneShot", "AreaHitStart", "AreaHitEnd", "AreaAffectStart", "AreaAffectEnd" };
            wxl::LogCat("SPELLFX", "%u %s spell %u inst %llu caster %llx target %llx reason %u hits %u missile %u pos %d %.1f %.1f %.1f",
                        static_cast<uint32_t>(event), names[static_cast<uint32_t>(event)], c.spellId,
                        static_cast<unsigned long long>(c.instance), static_cast<unsigned long long>(c.caster),
                        static_cast<unsigned long long>(c.target), static_cast<uint32_t>(c.reason), c.hitCount, c.missileIndex,
                        c.hasPosition ? 1 : 0, c.position[0], c.position[1], c.position[2]);
        }

        Hub& TheHub()
        {
            static Hub hub;
            static const bool logged = (hub.Subscribe(&LogEvent, nullptr), AttachRuntime(hub), true);
            (void)logged;
            return hub;
        }

        void SetPosition(Context& c, const float* p)
        {
            if (!p) return;
            c.hasPosition = true;
            for (int i = 0; i < 3; ++i) c.position[i] = p[i];
        }

        bool GetSpell(uint32_t spellId, SpellRec& spell)
        {
            memset(&spell, 0, sizeof(spell));
            return g_spellDB.GetRecord(static_cast<int32_t>(spellId), &spell) != 0;
        }

        uint64_t MissileSlot(const void* missile) { return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(missile)); }
    }

    void Subscribe(Listener fn, void* user) { TheHub().Subscribe(fn, user); }

    void OnPrecastStart(uint64_t caster, uint32_t spellId, uint32_t castCount, uint64_t target, const float* position, uint32_t castTimeMs)
    {
        Context c;
        c.spellId = spellId; c.caster = caster; c.target = target; c.durationMs = castTimeMs;
        SetPosition(c, position);
        TheHub().Begin(Phase::Precast, caster, 0, castCount + 1u, c);     // +1: a token of 0 means "any" in End
    }

    void OnPrecastEnd(uint64_t caster, uint32_t castCount, EndReason reason) { TheHub().End(Phase::Precast, caster, 0, reason, castCount + 1u); }
    void OnCast(const Context& context) { TheHub().Emit(Event::Cast, context); }
    void OnImpact(const Context& context) { TheHub().Emit(Event::Impact, context); }

    void OnAreaHit(const Context& context)
    {
        SpellRec spell;
        if (context.target && GetSpell(context.spellId, spell) && IsBurstSpell(spell.m_effect, spell.m_effectRadiusIndex))
            TheHub().Pulse(Event::AreaHitStart, Event::AreaHitEnd, context);
    }

    void OnTravelStart(const void* missile, uint64_t caster, uint64_t target, uint32_t spellId, uint32_t missileIndex, int32_t missileSlot, const float* position)
    {
        Context c;
        c.spellId = spellId; c.caster = caster; c.target = target; c.missileIndex = missileIndex; c.missileSlot = missileSlot;
        SetPosition(c, position);
        TheHub().Begin(Phase::Travel, 0, MissileSlot(missile), 0, c);
    }

    bool OnTravelEnd(const void* missile, EndReason reason) { return TheHub().End(Phase::Travel, 0, MissileSlot(missile), reason); }

    void OnAuraStart(uint64_t unit, uint32_t slot, uint32_t spellId, uint64_t caster)
    {
        Context c;
        c.spellId = spellId; c.caster = caster; c.target = unit;
        TheHub().Begin(Phase::Aura, unit, slot, 0, c);

        SpellRec spell;
        if (GetSpell(spellId, spell) && IsZoneSpell(spell.m_effect)) TheHub().Begin(Phase::AreaAffect, unit, slot, 0, c);
        else TheHub().End(Phase::AreaAffect, unit, slot, EndReason::Replaced);     // the slot held a zone aura before
    }

    void OnAuraEnd(uint64_t unit, uint32_t slot)
    {
        TheHub().End(Phase::Aura, unit, slot, EndReason::Finished);
        TheHub().End(Phase::AreaAffect, unit, slot, EndReason::Finished);
    }

    void OnAreaStart(uint64_t object, uint64_t caster, uint32_t spellId, const float* position)
    {
        Context c;
        c.spellId = spellId; c.caster = caster;
        SetPosition(c, position);
        TheHub().Begin(Phase::Area, object, 0, 0, c);
    }

    void OnAreaEnd(uint64_t object) { TheHub().End(Phase::Area, object, 0, EndReason::Finished); }

    void OnChannel(uint64_t caster, uint32_t spellId, uint64_t target)
    {
        if (!spellId) { TheHub().End(Phase::Channel, caster, 0, EndReason::Finished); return; }
        Context c;
        c.spellId = spellId; c.caster = caster; c.target = target;
        TheHub().Begin(Phase::Channel, caster, 0, 0, c);
    }

    void OnUnitDeath(uint64_t unit)
    {
        TheHub().End(Phase::Precast, unit, 0, EndReason::Interrupted);
        TheHub().End(Phase::Channel, unit, 0, EndReason::Interrupted);
    }

    void OnUnitGone(uint64_t unit) { TheHub().EndOwner(unit, EndReason::Removed); RuntimeDropUnit(unit); }
    void OnWorldLeave() { TheHub().EndAll(EndReason::WorldLeave); RuntimeReset(); }
}
