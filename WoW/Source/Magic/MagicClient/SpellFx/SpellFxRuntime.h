// Spell FX: the dispatcher inside the client. Main thread only.
#pragma once

#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxData.h"
#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxHub.h"

class SpellVisualKitRec;

namespace spellfx
{
    /// Listens on the hub; called once by the hooks.
    void AttachRuntime(Hub& hub);

    /// True when the stock visual of this spell must not be drawn ([SpellFx] SuppressStock, and the spell is in Spells.csv).
    bool SuppressStock(uint32_t spellId);

    /// The kit with its models, sound, shake and procedures removed; its animations stay.
    const SpellVisualKitRec* StripKit(const SpellVisualKitRec* kit);

    /// The missiles to launch for this cast; empty for a spell that is not ours.
    struct LaunchMissile { MissileRow row; const char* modelPath; float scale; };
    std::vector<LaunchMissile> MissilesFor(uint64_t caster, uint32_t spellId);

    void RuntimeDropUnit(uint64_t unit);
    void RuntimeReset();
}
