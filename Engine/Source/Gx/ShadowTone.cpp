#include "Engine/Source/Gx/ShadowTone.h"
#include "Engine/Source/Gx/ShadowTonePatch.h"

#include "Engine/Source/Gx/Gx.h"
#include "Engine/Source/WXL/Ini.h"

#include <algorithm>

namespace wxl::shadowtone
{
    void Apply()
    {
        static uint32_t seen = ~0u;
        static float values[4] = {};

        if (wxl::ini::Generation() != seen)
        {
            seen = wxl::ini::Generation();
            const bool enabled = wxl::ini::GetBool("Shadows", "Enabled", false);
            const float darkness = std::min(std::max(wxl::ini::GetFloat("Shadows", "Darkness", 1.0f), 0.0f), 3.0f);
            const float saturation = std::min(std::max(wxl::ini::GetFloat("Shadows", "Saturation", 1.0f), 0.0f), 2.0f);
            values[0] = enabled ? 0.3f * (darkness - 1.0f) : 0.0f;
            values[1] = enabled ? saturation - 1.0f : 0.0f;
        }

        // Every frame: a device reset forgets it. The device layer only uploads what changed.
        GxShaderConstantsSet(GxSh_Pixel, kConstant, values, 1);
    }
}
