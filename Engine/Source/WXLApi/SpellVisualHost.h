// The core's side of the spell visual extra module's engine access (Engine/Source/WXL/Sdk/wxl_api.h): a spell's SpellVisual
// ids, playing and clearing a SpellVisualKit on an object or at a ground point with the client's own kit code, and the spells
// that went off with the units they hit. See Engine/Source/WXLModules/SpellVisualExtra/SpellVisualExtra.md.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)
//
// Like SpellAreaHost.cpp this is a place that knows the object manager and the spell databases. Which kit goes where, and when,
// is the module's business (wxl_spellvisualextra.dll). The client's own calls into this file are in SpellVisualRender.h.
#pragma once

#include "Engine/Source/WXL/Sdk/wxl_api.h"
#include "Engine/Source/WXLApi/SpellVisualRender.h"

#include <cstdint>

namespace wxl::api::spellvisualhost
{
    uint32_t VisualIds(uint32_t spellId, uint32_t* out2);
    int      KitExists(uint32_t kitId);
    int      PlayKit(const WxlSpellVisualPlay* play);
    int      ClearKit(uint64_t hostGuid, uint32_t spellId, uint32_t kitId);
    int      ClearKitEx(uint64_t hostGuid, uint32_t spellId, uint32_t kitId, uint32_t flags);
    void     SetProjectiles(const WxlSpellVisualProjectile* rows, uint32_t count);
    uint32_t GoEvents(uint64_t afterSequence, WxlSpellVisualGoEvent* out, uint32_t max);
    void     SetTicker(WxlSpellVisualTickFn fn, void* user);
}
