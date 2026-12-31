// Spell FX hooks: what the client calls, and how to listen. See README.md. Main thread only.
#pragma once

#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxHub.h"

namespace spellfx
{
    /// Adds a listener for every event, for the life of the process.
    void Subscribe(Listener fn, void* user);

    // ---- called by the client; nothing else should call these ----
    void OnPrecastStart(uint64_t caster, uint32_t spellId, uint32_t castCount, uint64_t target, const float* position, uint32_t castTimeMs);
    void OnPrecastEnd(uint64_t caster, uint32_t castCount, EndReason reason);
    void OnCast(const Context& context);
    void OnImpact(const Context& context);
    void OnAreaHit(const Context& context);      // a unit hit by an instant spell; raises 14 and 15 if it is an area spell
    void OnTravelStart(const void* missile, uint64_t caster, uint64_t target, uint32_t spellId, uint32_t missileIndex, int32_t missileSlot, const float* position);
    bool OnTravelEnd(const void* missile, EndReason reason);      // false: that missile was not travelling
    void OnAuraStart(uint64_t unit, uint32_t slot, uint32_t spellId, uint64_t caster);
    void OnAuraEnd(uint64_t unit, uint32_t slot);
    void OnAreaStart(uint64_t object, uint64_t caster, uint32_t spellId, const float* position);
    void OnAreaEnd(uint64_t object);
    void OnChannel(uint64_t caster, uint32_t spellId, uint64_t target);   // spellId 0 = the unit channels nothing
    void OnUnitDeath(uint64_t unit);
    void OnUnitGone(uint64_t unit);
    void OnWorldLeave();
}
