// Rewrites the client's shadowed ps_3_0 shaders so that darkness and saturation inside shadows can be tuned.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace wxl::shadowtone
{
    /// The one pixel constant the patched shaders read: x = 0.3 * (darkness - 1), y = saturation - 1.
    /// All zero (the device's initial state) draws exactly like the unpatched shader.
    constexpr uint32_t kConstant = 220;

    /// True, with the new bytecode in out, when code is a shader that lights a surface with a shadow term.
    bool Patch(const void* code, size_t bytes, std::vector<uint32_t>& out);
}
