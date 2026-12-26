// See PostFxHost.h.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)

#include "Engine/Source/WXLApi/PostFxHost.h"
#include "Engine/Source/Gx/CGxDevice/CGxDevice.h"
#include "Engine/Source/Gx/Gx.h"
#include "Engine/Source/Gx/CGxDeviceD3d/CGxDeviceD3d.h"
#include "Engine/Source/Gx/CGxDeviceD3d9Ex/CGxDeviceD3d9Ex.h"
#include "Engine/Source/WXL/Event.h"
#include "Engine/Source/WXL/Hooks.h"

namespace wxl::api::postfxhost
{
    namespace
    {
        void* D3dDevice()
        {
            if (!g_theGxDevicePtr)
                return nullptr;

            switch (g_theGxDevicePtr->DeviceApi())
            {
            case GxApi_D3d9:
                return static_cast<CGxDeviceD3d*>(g_theGxDevicePtr)->m_d3dDevice;
            case GxApi_D3d9Ex:
                return static_cast<CGxDeviceD3d9Ex*>(g_theGxDevicePtr)->m_d3dDevice;
            default:
                return nullptr;   // OpenGL and Vulkan: no Direct3D 9 device to hand over
            }
        }
    }

    void WorldSceneDone(float x0, float x1, float y0, float y1, bool toTexture)
    {
        void* device = D3dDevice();
        if (!device)
            return;

        // The same mapping as CGxDevice*::IXformSetViewport.
        const float top = toTexture ? y0 : 1.0f - y1;
        const float bottom = toTexture ? y1 : 1.0f - y0;

        wxl::events::EmitIfAny(wxl::events::Event::OnWorldRenderEnd,
                               wxl::events::WorldRenderEndArgs{ device, nullptr, 1.0f, nullptr, nullptr, x0, top, x1, bottom });
    }

    void OpaqueWorldDone(float x0, float x1, float y0, float y1, bool toTexture)
    {
        void* device = D3dDevice();
        if (!device)
            return;

        float left = 0.0f, right = 0.0f, bottom = 0.0f, upper = 0.0f, minZ = 0.0f, maxZ = 1.0f;
        GxXformViewport(left, right, bottom, upper, minZ, maxZ);

        const C44Matrix projection = g_theGxDevicePtr->m_projNative;
        const float top = toTexture ? y0 : 1.0f - y1;
        const float low = toTexture ? y1 : 1.0f - y0;

        wxl::events::EmitIfAny(wxl::events::Event::OnWorldOpaqueDone,
                               wxl::events::WorldOpaqueDoneArgs{ device, &projection.a0, minZ, maxZ, x0, top, x1, low });
    }
}
