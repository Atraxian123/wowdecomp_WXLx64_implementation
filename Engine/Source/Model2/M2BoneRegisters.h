#pragma once

#include <cstdint>
#include "Engine/Source/Model2/ModernM2/ModernM2.h"
#include "Engine/Source/WXL/Log.h"

// WXL: M2 bone palette limits.
// The vertex shader constants are c0..c255 (CGxDevice::s_shadowConstants[1], 256 float4). The bone palette starts at c31 with
// 3 registers per bone, and CShadowCache writes its 12 shadow matrix registers at c224..c235, so the palette stops at c223:
// (224 - 31) / 3 = 64 bones per draw. The shadow array is a plain static with no bounds check and the device pointer sits right
// behind it, so a palette that runs past c255 overwrites g_theGxDevicePtr (crash in CGxDevice::PoolCreate some draws later).
// The bone-budget split (wxl_modernm2.dll, Skin.cpp) keeps every skin section under the budget; every palette upload still checks
// BoneRegistersFit() as the last line of defence.
namespace m2bones
{
    constexpr uint32_t kFirstRegister = 31;
    constexpr uint32_t kRegisterLimit = 224;          // first register the palette must not touch (shadow matrices)
    constexpr uint32_t kRegistersPerBone = 3;
    constexpr uint32_t kMaxBones = (kRegisterLimit - kFirstRegister) / kRegistersPerBone;

    // The module (Internal.hpp) keeps its own copy of the budget: they must agree or sections get split for the wrong size.
    static_assert(kMaxBones == wxl::modernm2::kMaxBonesPerDraw, "bone budget: M2BoneRegisters.h and ModernM2.h disagree");

    /// True if one more bone still fits after `bonesWritten` bones (counted over every instance of the upload).
    inline bool BoneRegistersFit(uint32_t bonesWritten)
    {
        return kFirstRegister + kRegistersPerBone * (bonesWritten + 1) <= kRegisterLimit;
    }

    inline void ReportOverflow(const char* model, uint32_t sectionBones, uint32_t instances)
    {
        if (wxl::LogThrottle("m2.bonepalette")) {
            wxl::Log("[M2] bone palette does not fit the vertex constants: model=%s section bones=%u instances=%u, limit %u bones per draw; extra bones dropped (is wxl_modernm2.dll in WXL\\Modules? its skin finalize splits sections to the budget)",
                     model ? model : "?", sectionBones, instances, kMaxBones);
        }
    }
}
