// WXL: finds M2 models whose skin or bones are broken (scrambled triangles, pieces stretched across the screen) and logs the model.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Event.h)
//
//   [M2 diagnostics]
//   Enabled=1        ; master switch
//   SkinCheck=1      ; when a model's skin is loaded: indices, bone indices, sections, bones (once per model, costs nothing later)
//   BoneCheck=0      ; every frame, for every bone the shaders use: index in range, matrix finite (about 20 ns per bone)
//   Sanitize=0       ; BoneCheck only: draw an invalid bone as identity instead of whatever is in memory
//   LogLoads=0       ; one line per loaded skin (name, sizes), to match a model on screen to its file
//   MaxLines=8       ; problems listed per model (the rest is only counted)
//
// Lines go to WXL.log with the prefix [M2DIAG] and always start with the model's file name.
#pragma once

#include <cstdint>

#include "Engine/Source/Model2/M2Data.h"
#include "Engine/Source/Model2/M2Model.h"
#include "Engine/Source/Model2/M2Shared.h"
#include "Engine/Source/Tempest/C44Matrix.h"

namespace wxl::m2diag
{
    /// Checks the skin and bones of a model whose skin profile has just been finalized, before the engine builds buffers from it.
    void CheckSkin(CM2Shared* shared);

    /// [M2 diagnostics] BoneCheck as of the last CheckSkin call (models load constantly, so this follows the ini within moments).
    extern bool g_boneCheck;

    const C44Matrix& CheckedBoneSlow(const CM2Model* model, const M2Data* data, uint32_t comboSlot);

    /// The bone matrix the shaders use for slot `comboSlot` of the model's bone combos: model->m_boneMatrices[data->m_boneCombos[comboSlot]].
    /// With BoneCheck on, an invalid slot or bone index is logged (once per model and bone) and drawn as identity, and so is
    /// a NaN / infinite / huge matrix when Sanitize=1.
    inline const C44Matrix& CheckedBone(const CM2Model* model, const M2Data* data, uint32_t comboSlot)
    {
        if (!g_boneCheck) {
            return model->m_boneMatrices[data->m_boneCombos[comboSlot]];
        }

        return CheckedBoneSlow(model, data, comboSlot);
    }
}
