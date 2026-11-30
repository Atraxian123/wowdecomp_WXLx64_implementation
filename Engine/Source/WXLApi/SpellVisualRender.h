// The calls the client makes for the spell visual extra module. See SpellVisualHost.h.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)
//
// Kept apart from SpellVisualHost.h so the client's spell code can include it without the module API header (which refuses
// a 32-bit build unless told it only declares).
#pragma once

#include <cstdint>

namespace wxl::api::spellvisualhost
{
    /// Called once per frame from the client's spell visual update (SpellVisualsTick) with the client's millisecond clock.
    /// Runs the module's tick when there is one; costs a pointer test when the module is not loaded.
    void Tick(uint32_t nowMs);

    /// Called when the client clears its spell visuals (the world is being left): tells the module to forget what it played.
    void Reset();

    /// Called when a spell-go packet has been read (PendingSpellCast::OnSpellGo): the caster, the spell, what it was aimed at
    /// and the units it hit (`hits` is `hitCount` guids). `dest` is the ground point (three floats) or null. Kept for a few
    /// seconds for the module (spellVisualGoEvents); costs a few stores when nobody asks.
    void NoteSpellGo(uint64_t caster, uint32_t spellId, uint32_t targetFlags, const float* dest, uint64_t objectTarget, const uint64_t* hits, uint32_t hitCount);
}
