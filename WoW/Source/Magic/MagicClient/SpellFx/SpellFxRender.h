// Spell FX: draws the looks over units. Main (render) thread only.
#pragma once

#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxLooks.h"

namespace spellfx::render
{
    uint32_t Add(uint64_t unit, const Look& look, bool once);   // 0 = not added
    void Remove(uint32_t handle);                               // fades out
    void Clear();
    /// Starts listening for held items; call early, so none is missed.
    void Init();

    // ---- answered by SpellFxRuntime.cpp, so this file needs no game headers ----
    /// The root model of the unit and its height range in model space; false when the unit has no loaded model.
    bool UnitModel(uint64_t unit, const void** root, bool* mounted, float* zMin, float* zMax);
    /// The model at the top of the attachment chain.
    const void* RootOf(const void* model);
    /// The device texture of a client path, or null (SpellFxTexture.cpp).
    void* MaskTexture(const char* path);
    /// The client's texture of a path, clamped, for a ground decal; null until it can be loaded.
    void* DecalTexture(const char* path);
    /// The clock the looks and decals run on, in milliseconds.
    uint32_t Now();
    /// What a model is attached to; false when it is attached to nothing.
    bool ModelLink(const void* model, const void** parent, uint32_t* attachId);
}
