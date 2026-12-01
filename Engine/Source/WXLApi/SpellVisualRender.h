// The calls the client makes for the spell visual extra module. See SpellVisualHost.h.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)
//
// Kept apart from SpellVisualHost.h so the client's spell code can include it without the module API header (which refuses
// a 32-bit build unless told it only declares).
#pragma once

#include <cstdint>

namespace wxl::api::spellvisualhost
{
    /// Which projectiles of a spell with a second one are launched this time.
    enum ProjectileChoice : int
    {
        kProjectileNormal     = 0,   // no second projectile: the client does what it always did
        kProjectileFirstOnly  = 1,
        kProjectileSecondOnly = 2,
        kProjectileBoth       = 3,
    };

    struct ProjectilePlan
    {
        int      choice          = kProjectileNormal;
        int32_t  secondVisualId  = 0;   // the SpellVisual.dbc row the second projectile comes from
        uint32_t secondImpactKit = 0;   // the kit its impact plays instead of that row's own, 0 = the row's own
        uint32_t secondPrecastKit = 0;  // the kit played on the caster during the precast instead of the visual's own, when the second projectile is queued; 0 = the visual's own
        uint32_t secondCastKit    = 0;  // the kit played on the caster instead of the visual's own cast kit when the spell goes off and the second projectile is played; 0 = the visual's own
        bool     alternate        = false;   // the row takes turns: the turn is counted when the spell goes off, not when the cast starts
        bool     secondMotion     = false;   // ProjectileFlags bit 4: the second projectile uses its own visual's missile motion and ground-follow; false = it flies with the first visual's
    };

    /// Called once per frame from the client's spell visual update (SpellVisualsTick) with the client's millisecond clock.
    /// Runs the module's tick when there is one; costs a pointer test when the module is not loaded.
    void Tick(uint32_t nowMs);

    /// Called when the client clears its spell visuals (the world is being left): tells the module to forget what it played.
    void Reset();

    /// Called when a spell goes off, before its projectiles are launched: does this spell have a second projectile (SpellVisualExtra.csv,
    /// and a second visual in Spell.dbc or the CSV), and which of the two goes this time? `visualIds` are the spell's two SpellVisualID,
    /// `primaryVisualId` the id of the visual the client chose (it is the first projectile), `reducedViolence` whether the client's
    /// violence setting is below 2 (it then uses the second SpellVisualID as the visual, so that one is not a second projectile).
    /// False = the client does what it always did.
    /// `castCount` is the cast's count (PendingSpellCastData::m_castCount): if PlanProjectilesAtCastStart already chose for this cast, that choice is used
    /// (and its turn counted), so the second projectile goes exactly when its precast kit was played.
    bool PlanProjectiles(uint64_t caster, uint32_t spellId, uint8_t castCount, const int32_t* visualIds, int32_t primaryVisualId, bool reducedViolence, ProjectilePlan* out);

    /// The SpellVisualKit.dbc id that plays instead of the spell's own precast kit for this cast (the row's SecondPrecastKit, when the cast's
    /// plan queued the second projectile), or 0 = the spell's own precast kit. Lets the client's precast animation code (which reads the
    /// kit's animation ids) and the scaling of the precast animation to the cast time look at the kit that is really playing.
    uint32_t PrecastKitOverride(uint64_t caster, uint32_t spellId, uint8_t castCount);

    /// Called when a cast begins (its precast): chooses which projectile(s) this cast will launch, so the second projectile's precast kit can be
    /// played on the caster if the second one is queued. The choice is kept for PlanProjectiles, which the same cast calls when it goes off.
    /// True = the spell has a second projectile; `out->choice` says which goes. A cast that fails or is interrupted counts no turn.
    bool PlanProjectilesAtCastStart(uint64_t caster, uint32_t spellId, uint8_t castCount, const int32_t* visualIds, int32_t primaryVisualId, bool reducedViolence, ProjectilePlan* out);

    /// Called when a spell-go packet has been read (PendingSpellCast::OnSpellGo): the caster, the spell, what it was aimed at
    /// and the units it hit (`hits` is `hitCount` guids). `dest` is the ground point (three floats) or null. Kept for a few
    /// seconds for the module (spellVisualGoEvents); costs a few stores when nobody asks.
    void NoteSpellGo(uint64_t caster, uint32_t spellId, uint32_t targetFlags, const float* dest, uint64_t objectTarget, const uint64_t* hits, uint32_t hitCount);
}
