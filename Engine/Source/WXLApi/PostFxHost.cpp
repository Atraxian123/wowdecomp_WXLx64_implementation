// See PostFxHost.h.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)

#include "Engine/Source/WXLApi/PostFxHost.h"
#include "Engine/Source/Gx/CGxDevice/CGxDevice.h"
#include "Engine/Source/Gx/CGxDeviceD3d/CGxDeviceD3d.h"
#include "Engine/Source/Gx/CGxDeviceD3d9Ex/CGxDeviceD3d9Ex.h"
#include "Engine/Source/WXL/Event.h"
#include "Engine/Source/WXL/Hooks.h"

namespace wxl::api::postfxhost
{
    void WorldSceneDone(float x0, float x1, float y0, float y1, bool toTexture)
    {
        if (!g_theGxDevicePtr)
            return;

        void* device = nullptr;
        switch (g_theGxDevicePtr->DeviceApi())
        {
        case GxApi_D3d9:
            device = static_cast<CGxDeviceD3d*>(g_theGxDevicePtr)->m_d3dDevice;
            break;
        case GxApi_D3d9Ex:
            device = static_cast<CGxDeviceD3d9Ex*>(g_theGxDevicePtr)->m_d3dDevice;
            break;
        default:
            return;   // OpenGL and Vulkan: no Direct3D 9 device to hand over
        }

        // The same mapping as CGxDevice*::IXformSetViewport.
        const float top = toTexture ? y0 : 1.0f - y1;
        const float bottom = toTexture ? y1 : 1.0f - y0;

        wxl::events::EmitIfAny(wxl::events::Event::OnWorldRenderEnd,
                               wxl::events::WorldRenderEndArgs{ device, nullptr, 1.0f, nullptr, nullptr, x0, top, x1, bottom });
    }
}
