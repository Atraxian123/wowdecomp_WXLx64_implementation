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
    bool SuppressStock(uint32_t spellId, uint64_t caster);

    /// The kit with its models, sound, shake and procedures removed, and its animations when asked.
    const SpellVisualKitRec* StripKit(const SpellVisualKitRec* kit, bool dropAnimations);

    /// True when the spell is suppressed and has its own animation rows.
    bool OwnsAnimations(uint32_t spellId, uint64_t caster);

    /// Chooses the visual of a cast before the client draws its precast.
    void Decide(uint64_t caster, uint32_t spellId, uint64_t target);

    /// Once a frame: runs the offset timers, and re-checks the conditions of lasting effects.
    void Tick();

    /// The animation an effect row is holding on this unit.
    bool HeldAnimation(uint64_t unit, uint32_t* animationId);

    /// The missiles to launch for this cast; empty for a spell that is not ours.
    struct LaunchMissile { MissileRow row; const char* modelPath; float scale; };
    std::vector<LaunchMissile> MissilesFor(uint64_t caster, uint32_t spellId);

    /// The ScreenEffect.dbc id an effect row is holding on the player's screen.
    bool ScreenOverride(int32_t* screenEffectId);

    void RuntimeDropUnit(uint64_t unit);
    void RuntimeReset();
}
