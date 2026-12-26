// Colour vibrancy and contrast control for the 3D world.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)
//
// Runs on OnWorldRenderEnd (after wxl_bloom, as modules load in file-name order): the frame is copied, which also resolves
// MSAA, and the world's rectangle is drawn back through one pixel shader. The interface is not yet drawn.
//
// Settings are [Vibrance] in WXLSetup.ini and are re-read whenever the ini is saved or overridden from the console.

#include "wxl_module.hpp"
#include "wxl_d3d9_guard.hpp"

#include <d3d9.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace wxl::vibrance
{
    namespace
    {
        // c0 = (vibrance, saturation, contrast)
        const char* kHLSL = R"(
sampler2D s0 : register(s0);
float4 p : register(c0);
float4 main(float2 uv : TEXCOORD0) : COLOR0 {
  float3 c = tex2D(s0, uv).rgb;
  float luma = dot(c, float3(0.2126, 0.7152, 0.0722));
  float chroma = max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b));
  // vibrance acts most on muted colours and least on already vivid ones; saturation acts on all alike
  float amount = (1.0 + p.x * (1.0 - chroma)) * p.y;
  c = saturate(lerp(luma.xxx, c, amount));
  // contrast: towards (or, below 0, away from) an S-curve; black and white stay put, so nothing clips
  float3 curve = c * c * (3.0 - 2.0 * c);
  return float4(c + (curve - c) * p.z, 1.0);
}
)";

        const WxlApi*           g_api = nullptr;
        bool                    g_enabled = false;
        float                   g_vibrance = 0.25f;
        float                   g_saturation = 1.0f;
        float                   g_contrast = 0.0f;
        uint64_t                g_stamp = 0;
        IDirect3DDevice9*       g_device = nullptr;      // owner of everything below (identity only)
        IDirect3DPixelShader9*  g_shader = nullptr;
        IDirect3DTexture9*      g_copy = nullptr;
        IDirect3DSurface9*      g_copySurface = nullptr;
        D3DSURFACE_DESC         g_copyDesc{};
        bool                    g_failed = false;        // no shader or target: wait for a reset or a new ini

        template <class T> void SafeRelease(T*& p) { if (p) { p->Release(); p = nullptr; } }

        float IniFloat(const char* key, float def, float lo, float hi)
        {
            char text[64] = {};
            if (!g_api->iniGetString("Vibrance", key, text, sizeof(text)) || !text[0]) return def;
            for (char* c = text; *c; ++c)
                if (*c == ',') *c = '.';
            char* end = nullptr;
            const float v = static_cast<float>(std::strtod(text, &end));
            if (end == text || v != v) return def;
            return std::min(std::max(v, lo), hi);
        }

        void ReadSettings()
        {
            g_enabled    = g_api->iniGetBool("Vibrance", "Enabled", 0) != 0;
            g_vibrance   = IniFloat("Vibrance", 0.25f, -1.0f, 1.0f);
            g_saturation = IniFloat("Saturation", 1.0f, 0.0f, 2.0f);
            g_contrast   = IniFloat("Contrast", 0.0f, -1.0f, 1.0f);
            wxl::LogCat("VIBRANCE", "%s: vibrance %.2f, saturation %.2f, contrast %.2f", g_enabled ? "on" : "off",
                        g_vibrance, g_saturation, g_contrast);
        }

        // D3DPOOL_DEFAULT: must be gone before the client resets the device.
        void ReleaseCopy()
        {
            SafeRelease(g_copySurface);
            SafeRelease(g_copy);
            g_copyDesc = {};
            g_failed = false;
        }

        void ReleaseAll()
        {
            ReleaseCopy();
            SafeRelease(g_shader);
        }

        // d3dcompiler is loaded on demand so the client has no import on it.
        bool EnsureShader(IDirect3DDevice9* dev)
        {
            if (g_shader) return true;
            static pD3DCompile compile = [] {
                HMODULE m = LoadLibraryA("d3dcompiler_47.dll");
                if (!m) m = LoadLibraryA("d3dcompiler_43.dll");
                return m ? reinterpret_cast<pD3DCompile>(reinterpret_cast<void*>(GetProcAddress(m, "D3DCompile"))) : nullptr;
            }();
            ID3DBlob* code = nullptr;
            ID3DBlob* error = nullptr;
            if (compile && SUCCEEDED(compile(kHLSL, std::strlen(kHLSL), "vibrance", nullptr, nullptr, "main", "ps_2_0", 0, 0,
                                             &code, &error)) && code)
                dev->CreatePixelShader(static_cast<const DWORD*>(code->GetBufferPointer()), &g_shader);
            if (!g_shader)
                wxl::LogCat("VIBRANCE", "shader unavailable: %s",
                            error ? static_cast<const char*>(error->GetBufferPointer()) : "no compiler, or ps_2_0 refused");
            SafeRelease(code);
            SafeRelease(error);
            return g_shader != nullptr;
        }

        bool EnsureCopy(IDirect3DDevice9* dev, const D3DSURFACE_DESC& frame)
        {
            if (g_copy && g_copyDesc.Width == frame.Width && g_copyDesc.Height == frame.Height &&
                g_copyDesc.Format == frame.Format)
                return true;
            ReleaseCopy();
            if (FAILED(dev->CreateTexture(frame.Width, frame.Height, 1, D3DUSAGE_RENDERTARGET, frame.Format, D3DPOOL_DEFAULT,
                                          &g_copy, nullptr)) ||
                !g_copy || FAILED(g_copy->GetSurfaceLevel(0, &g_copySurface)) || !g_copySurface)
            {
                ReleaseCopy();
                wxl::LogCat("VIBRANCE", "could not create a %ux%u render target", frame.Width, frame.Height);
                return false;
            }
            g_copyDesc = frame;
            return true;
        }

        void SetStates(IDirect3DDevice9* dev)
        {
            static const struct { D3DRENDERSTATETYPE state; DWORD value; } kStates[] = {
                { D3DRS_ZENABLE, 0 }, { D3DRS_ZWRITEENABLE, 0 }, { D3DRS_STENCILENABLE, 0 }, { D3DRS_ALPHATESTENABLE, 0 },
                { D3DRS_ALPHABLENDENABLE, 0 }, { D3DRS_CULLMODE, D3DCULL_NONE }, { D3DRS_FILLMODE, D3DFILL_SOLID },
                { D3DRS_SCISSORTESTENABLE, 0 }, { D3DRS_FOGENABLE, 0 }, { D3DRS_SRGBWRITEENABLE, 0 },
                { D3DRS_CLIPPLANEENABLE, 0 }, { D3DRS_WRAP0, 0 }, { D3DRS_MULTISAMPLEMASK, 0xFFFFFFFF },
                { D3DRS_COLORWRITEENABLE, 0x7 },   // the frame's alpha stays as the client left it
            };
            for (const auto& s : kStates) dev->SetRenderState(s.state, s.value);
            dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
            dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
            dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
            dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
            dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
            dev->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, 0);
            dev->SetVertexShader(nullptr);
            dev->SetStreamSourceFreq(0, 1);
            dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1);
        }

        void Render(IDirect3DDevice9* dev, const float* view /* left, top, right, bottom: fractions of the frame */)
        {
            // No saved state, no changes (wxl_d3d9_guard.hpp).
            wxl::d3d9guard::ScopedDeviceState state(dev);
            if (!state.Valid()) return;

            IDirect3DSurface9* frameRT = nullptr;
            IDirect3DSurface9* frameDS = nullptr;
            wxl::d3d9guard::QueryRenderTarget(dev, 0, frameRT);
            const wxl::d3d9guard::Seen ds = wxl::d3d9guard::QueryDepthStencil(dev, frameDS);
            D3DSURFACE_DESC frame{};
            if (!frameRT || !wxl::d3d9guard::Answered(ds) || FAILED(frameRT->GetDesc(&frame)))
            {
                SafeRelease(frameRT);
                SafeRelease(frameDS);
                return;
            }

            auto pixel = [](float f, UINT size) {
                return static_cast<float>(static_cast<int>(std::min(std::max(f, 0.0f), 1.0f) * size + 0.5f));
            };
            const float left = pixel(view[0], frame.Width), top = pixel(view[1], frame.Height);
            const float right = pixel(view[2], frame.Width), bottom = pixel(view[3], frame.Height);

            if (right > left && bottom > top)
            {
                if (!EnsureCopy(dev, frame))
                    g_failed = true;
                else if (SUCCEEDED(dev->StretchRect(frameRT, nullptr, g_copySurface, nullptr, D3DTEXF_NONE)))
                {
                    SetStates(dev);
                    dev->SetDepthStencilSurface(nullptr);
                    dev->SetTexture(0, g_copy);
                    dev->SetPixelShader(g_shader);
                    const float params[4] = { g_vibrance, g_saturation, g_contrast, 0.0f };
                    dev->SetPixelShaderConstantF(0, params, 1);

                    // Setting the target resets the viewport to the whole surface.
                    if (SUCCEEDED(dev->SetRenderTarget(0, frameRT)))
                    {
                        const float u0 = left / frame.Width, v0 = top / frame.Height;
                        const float u1 = right / frame.Width, v1 = bottom / frame.Height;
                        struct V { float x, y, z, rhw, u, v; };
                        const V q[4] = {   // -0.5 is D3D9's texel centre offset
                            { left - 0.5f,  top - 0.5f,    0.0f, 1.0f, u0, v0 },
                            { right - 0.5f, top - 0.5f,    0.0f, 1.0f, u1, v0 },
                            { left - 0.5f,  bottom - 0.5f, 0.0f, 1.0f, u0, v1 },
                            { right - 0.5f, bottom - 0.5f, 0.0f, 1.0f, u1, v1 },
                        };
                        dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(V));
                    }
                }
            }

            // Render targets are not part of a state block, and setting one resets the viewport: targets first.
            dev->SetRenderTarget(0, frameRT);
            dev->SetDepthStencilSurface(frameDS);
            state.Restore();
            SafeRelease(frameRT);
            SafeRelease(frameDS);
        }

        void OnWorldRenderEnd(void*, const void* args)
        {
            const auto& a = *static_cast<const WxlWorldRenderEndArgs*>(args);

            const uint64_t stamp = g_api->iniStamp();
            if (stamp != g_stamp)
            {
                g_stamp = stamp;
                ReadSettings();
                g_failed = false;                      // a saved ini retries what could not be made
                if (!g_enabled) ReleaseAll();          // switched off: give the memory back
            }
            // Neutral values would redraw the same picture: skip the work.
            if (!g_enabled || (g_vibrance == 0.0f && g_saturation == 1.0f && g_contrast == 0.0f)) return;

            auto* dev = static_cast<IDirect3DDevice9*>(a.device);
            if (!dev) return;
            if (dev != g_device)
            {
                ReleaseAll();                          // a new device: nothing of the old one can be used
                g_device = dev;
            }
            if (g_failed) return;
            if (!EnsureShader(dev)) { g_failed = true; return; }

            const float view[4] = { a.viewLeft, a.viewTop, a.viewRight, a.viewBottom };
            Render(dev, view);
        }

        void OnDeviceLost(void*, const void*) { ReleaseCopy(); }
    }

    bool Start(const WxlApi* api)
    {
        g_api = api;
        g_stamp = api->iniStamp();
        ReadSettings();
        if (api->subscribe(WXL_EVENT_DEVICE_LOST, &OnDeviceLost, nullptr) != 0) return false;
        return api->subscribe(WXL_EVENT_WORLD_RENDER_END, &OnWorldRenderEnd, nullptr) == 0;
    }
}
