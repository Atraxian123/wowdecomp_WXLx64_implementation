// Spell FX hooks: which spells count as area spells, from their three Spell.dbc effects. No engine headers.
#pragma once

#include <cstdint>

namespace spellfx
{
    // Effects that leave an aura on whoever is inside a zone: the persistent ground aura (27) and the area auras
    // (35 party, 65 raid, 119 pet, 128 friend, 129 enemy, 143 owner).
    inline bool IsAreaAuraEffect(int32_t effect)
    {
        return effect == 27 || effect == 35 || effect == 65 || effect == 119 || effect == 128 || effect == 129 || effect == 143;
    }

    // Events 16 / 17: an aura of this spell means "inside its zone".
    inline bool IsZoneSpell(const int32_t (&effect)[3])
    {
        return IsAreaAuraEffect(effect[0]) || IsAreaAuraEffect(effect[1]) || IsAreaAuraEffect(effect[2]);
    }

    // Events 14 / 15: some effect has a radius and is not one of the zone auras.
    inline bool IsBurstSpell(const int32_t (&effect)[3], const int32_t (&radiusIndex)[3])
    {
        for (int i = 0; i < 3; ++i)
            if (effect[i] && radiusIndex[i] && !IsAreaAuraEffect(effect[i])) return true;
        return false;
    }
}
