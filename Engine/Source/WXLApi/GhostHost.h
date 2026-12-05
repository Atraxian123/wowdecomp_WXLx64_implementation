// The core's side of the ghost effects (Engine/Source/WXL/Sdk/wxl_api.h, the ghost* members): a library of effects, which unit has which,
// and the engine facts the renderer module needs. The state itself is GhostTable.h; this file puts the engine around it.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)
#pragma once

#include "Engine/Source/WXL/Sdk/wxl_api.h"

#include <cstdint>

namespace wxl::api::ghosthost
{
    void     SetEffects(const WxlGhostEffect* effects, uint32_t count);
    int      Apply(uint64_t unitGuid, uint32_t token, uint32_t effectId, uint32_t durationMs);
    void     Release(uint64_t unitGuid, uint32_t token);
    uint32_t States(WxlGhostState* out, uint32_t max);
    uint32_t AuraHolders(const uint32_t* spells, uint32_t spellCount, WxlGhostAuraHolder* out, uint32_t max);
    uint32_t ParticleColor(uint32_t id, uint32_t slot, uint32_t level);
    void     SetRendererActive(int active);
    int      ShadersEnabled();
    int      ModelBoundsZ(void* instance, float* minZ, float* maxZ);
    uint32_t BatchEnvUnits();

    /// The world is going away: every running effect ends (the client calls this with the spell visuals' reset).
    void     Reset();
}
