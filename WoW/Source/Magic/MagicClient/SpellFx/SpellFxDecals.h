// Spell FX: ground decals (effect type 20), drawn with the client's projected texture pass. Main thread only.
#pragma once

#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxLooks.h"

namespace spellfx::decals
{
    uint32_t Add(uint64_t unit, const float* position, const Look& look, bool once);   // unit 0 = stays at `position`
    void Remove(uint32_t handle);
    void Clear();
    /// Called by the world render, with the flags it gives the spell areas.
    void Render(uint32_t triFlags, uint32_t projectFlags);
}
