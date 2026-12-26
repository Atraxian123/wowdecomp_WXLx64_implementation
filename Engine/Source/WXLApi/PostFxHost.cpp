// See PostFxHost.h.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)

#include "Engine/Source/WXLApi/PostFxHost.h"
#include "Engine/Source/Gx/CGxDevice/CGxDevice.h"
#include "Engine/Source/Gx/Gx.h"
#include "Engine/Source/Gx/CGxDeviceD3d/CGxDeviceD3d.h"
#include "Engine/Source/Gx/CGxDeviceD3d9Ex/CGxDeviceD3d9Ex.h"
#include "Engine/Source/WXL/Event.h"
#include "Engine/Source/WXL/Hooks.h"
#include "Engine/Source/Model2/M2Light.h"
#include "Engine/Source/Model2/M2Scene.h"
#include "WoW/Source/WorldClient/World.h"

#include <algorithm>
#include <cmath>
#include <vector>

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

        struct ViewLight { float x, y, z, radius, r, g, b, pad; };

        // Every point light stamped this frame, in view space, nearest first.
        void GatherLights(CM2Scene* scene, std::vector<ViewLight>& out)
        {
            out.clear();
            if (!scene || !scene->m_lightGrid)
                return;

            for (uint32_t cell = 0; cell < 64 * 64; ++cell)
            {
                for (CM2Light* light = scene->m_lightGrid[cell]; light; light = light->m_lightNext)
                {
                    if (!light->m_visible || light->m_stamp != scene->m_frameStamp)
                        continue;

                    const C3Vector p = light->m_pos * scene->m_view;

                    // Radius: where the client's own falloff, 1 / (c + l d + q d^2), is down to 1/20.
                    const float c = light->m_constantAttenuation - 20.0f, l = light->m_linearAttenuation,
                                q = light->m_quadraticAttenuation;
                    float radius = 0.0f;
                    if (q > 0.00001f)
                        radius = (-l + std::sqrt(std::max(l * l - 4.0f * q * c, 0.0f))) / (2.0f * q);
                    else if (l > 0.00001f)
                        radius = -c / l;
                    radius = std::min(std::max(radius, 0.0f), 40.0f);

                    const C3Vector& color = light->m_dirColor;
                    if (radius <= 0.0f || (color.x <= 0.0f && color.y <= 0.0f && color.z <= 0.0f))
                        continue;

                    out.push_back({ p.x, p.y, p.z, radius, color.x, color.y, color.z, 0.0f });
                }
            }

            std::sort(out.begin(), out.end(), [](const ViewLight& a, const ViewLight& b) {
                return a.x * a.x + a.y * a.y + a.z * a.z < b.x * b.x + b.y * b.y + b.z * b.z;
            });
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

        static std::vector<ViewLight> lights;
        uint32_t replaced = 0;
        GatherLights(World::s_m2Scene, lights);

        wxl::events::EmitIfAny(wxl::events::Event::OnWorldOpaqueDone,
                               wxl::events::WorldOpaqueDoneArgs{ device, &projection.a0, minZ, maxZ, x0, top, x1, low,
                                                                 lights.empty() ? nullptr : &lights[0].x,
                                                                 static_cast<uint32_t>(lights.size()), &replaced });

        // Takes effect from the next frame's terrain and models.
        CM2Lighting::s_screenLit = replaced ? World::s_m2Scene : nullptr;
    }
}
