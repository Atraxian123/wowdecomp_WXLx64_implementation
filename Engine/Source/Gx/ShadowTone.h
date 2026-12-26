// [Shadows] in WXLSetup.ini: darkness and colour saturation of shadowed surfaces.
#pragma once

namespace wxl::shadowtone
{
    /// Sends the settings to the pixel shaders. Call once per world frame.
    void Apply();
}
