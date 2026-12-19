// Hook point for held-weapon model resolution (CCharacterComponent::AddHandItem).
// Copyright (C) 2026 WarcraftXL (GPLv3, see Event.h)
#pragma once

#include <cstddef>
#include <cstdint>

namespace wxl::hooks
{
    /**
     * @brief Callback type: may replace the model file name the client loads for a held weapon.
     * @param displayId  the ItemDisplayInfo id of the weapon.
     * @param invSlot    the WoW inventory slot being filled (15 = main hand, 16 = off hand, 17 = ranged).
     * @param out        receives the replacement file name (bare name, no directory: the client prepends
     *                   Item\ObjectComponents\Weapon\ or ...\Shield\ itself).
     * @param outSize    capacity of out.
     * @return true when out holds a replacement the client must load instead of the record's own Model1.
     */
    using HandItemModelResolver = bool (*)(uint32_t displayId, uint32_t invSlot, char* out, size_t outSize);

    /// Registers the resolver. One resolver only; a later call replaces the earlier one.
    void SetHandItemModelResolver(HandItemModelResolver fn);

    /// Called by AddHandItem before it builds the model path. false when no resolver is set or it declines.
    bool ResolveHandItemModel(uint32_t displayId, uint32_t invSlot, char* out, size_t outSize);

    /// Set by the resolver's host when the display it just accepted is owned by the sidecar alone ([Weapons] CsvOnly): the record's own
    /// ModelTexture is then not used. Reset by every ResolveHandItemModel; AddHandItem reads it right after the call.
    void SetHandItemIgnoresRecordTexture(bool ignore);
    bool HandItemIgnoresRecordTexture();

    /**
     * @brief Callback type: true when the given CM2Model instance is rendered with a mirrored (handedness-flipping)
     *        bone palette, so its triangle winding is reversed and the renderer must swap the cull direction.
     */
    using MirroredModelQuery = bool (*)(const void* model);

    /// Registers the query. One only; a later call replaces the earlier one.
    void SetMirroredModelQuery(MirroredModelQuery fn);

    /// Called by the model renderer per material change. Cheap: false immediately when no query is set.
    bool IsModelMirrored(const void* model);
}
