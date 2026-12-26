// Bloom post-processing: the bright parts of the 3D world bleed light into their surroundings.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)
//
// Runs on OnWorldRenderEnd: the world is drawn, floating names, chat bubbles and the interface are not yet.
//
//   frame -> copy (also resolves MSAA)
//   copy  -> level 0 (half size): upper threshold on whites, then soft threshold
//   level i-1 -> level i: 13-tap downsample, each level half the previous
//   level i+1 -> level i: 9-tap tent, blended over it by Radius
//   level 0 -> frame: screen or additive blend, scaled by Intensity and Tint
//
// Settings are [Bloom] in WXLSetup.ini and are re-read whenever the ini is saved or overridden from the console.

#include "wxl_module.hpp"
#include "wxl_d3d9_guard.hpp"

#include <d3d9.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace wxl::bloom
{
    namespace
    {
        constexpr int kMaxLevels = 8;

        // c0 = (texel x, texel y, threshold, knee), c1 = world rectangle in uv, shrunk by half a texel, c2 = (saturation, upper threshold)
        const char* kPrefilterHLSL = R"(
sampler2D s0 : register(s0);
float4 p : register(c0);
float4 r : register(c1);
float4 q : register(c2);
float4 main(float2 uv : TEXCOORD0) : COLOR0 {
  float2 a = clamp(uv - p.xy, r.xy, r.zw);
  float2 b = clamp(uv + p.xy, r.xy, r.zw);
  float3 c0 = tex2D(s0, a).rgb;
  float3 c1 = tex2D(s0, float2(b.x, a.y)).rgb;
  float3 c2 = tex2D(s0, float2(a.x, b.y)).rgb;
  float3 c3 = tex2D(s0, b).rgb;
  // weighted by 1 / (1 + luma): a single very bright pixel cannot flicker the whole halo
  float3 lum = float3(0.2126, 0.7152, 0.0722);
  float4 w = 1.0 / (1.0 + float4(dot(c0, lum), dot(c1, lum), dot(c2, lum), dot(c3, lum)));
  float3 c = (c0 * w.x + c1 * w.y + c2 * w.z + c3 * w.w) / dot(w, 1.0);
  // The frame stops at 1.0, so the range threshold .. white is stretched to 0 .. 1: white always glows fully.
  float br = max(c.r, max(c.g, c.b));
  // Upper threshold: a white or pale pixel above it glows only as much as one at it (snow, ice, clouds).
  // Strong colours (fire, spells) are left alone; in between the limit fades out.
  float sat = (br - min(c.r, min(c.g, c.b))) / max(br, 0.0001);
  float capped = lerp(br, min(br, q.y), saturate(2.5 - 4.0 * sat));
  c *= capped / max(br, 0.0001);
  br = capped;
  float soft = clamp(br - p.z + p.w, 0.0, 2.0 * p.w);
  soft = soft * soft / (4.0 * p.w + 0.0001);
  c *= saturate(max(soft, br - p.z) / max(1.0 - p.z, 0.02));
  c = max(lerp(dot(c, lum).xxx, c, q.x), 0.0);
  return float4(c, 1.0);
}
)";

        const char* kDownHLSL = R"(
sampler2D s0 : register(s0);
float4 p : register(c0);
float3 at(float2 uv, float x, float y) { return tex2D(s0, uv + p.xy * float2(x, y)).rgb; }
float4 main(float2 uv : TEXCOORD0) : COLOR0 {
  float3 c = at(uv, 0, 0) * 0.125;
  c += (at(uv, -1, -1) + at(uv, 1, -1) + at(uv, -1, 1) + at(uv, 1, 1)) * 0.125;
  c += (at(uv, -2, -2) + at(uv, 2, -2) + at(uv, -2, 2) + at(uv, 2, 2)) * 0.03125;
  c += (at(uv, 0, -2) + at(uv, -2, 0) + at(uv, 2, 0) + at(uv, 0, 2)) * 0.0625;
  return float4(c, 1.0);
}
)";

        // c0 = (texel x, texel y), c1 = colour multiplier and alpha
        const char* kTentHLSL = R"(
sampler2D s0 : register(s0);
float4 p : register(c0);
float4 m : register(c1);
float3 at(float2 uv, float x, float y) { return tex2D(s0, uv + p.xy * float2(x, y)).rgb; }
float4 main(float2 uv : TEXCOORD0) : COLOR0 {
  float3 c = at(uv, 0, 0) * 0.25;
  c += (at(uv, -1, 0) + at(uv, 1, 0) + at(uv, 0, -1) + at(uv, 0, 1)) * 0.125;
  c += (at(uv, -1, -1) + at(uv, 1, -1) + at(uv, -1, 1) + at(uv, 1, 1)) * 0.0625;
  return float4(c * m.rgb, m.a);
}
)";

        struct Settings
        {
            bool  enabled = false;
            bool  debug = false;
            bool  additive = false;
            int   levels = 6;
            float intensity = 1.5f;
            float threshold = 0.75f;
            float upperThreshold = 0.85f;
            float softKnee = 0.5f;
            float radius = 0.7f;
            float saturation = 1.0f;
            float tint[3] = { 1.0f, 1.0f, 1.0f };
        };

        struct Target
        {
            IDirect3DTexture9* texture = nullptr;
            IDirect3DSurface9* surface = nullptr;
            UINT width = 0, height = 0;
        };

        const WxlApi*           g_api = nullptr;
        Settings                g_set;
        uint64_t                g_stamp = 0;
        IDirect3DDevice9*       g_device = nullptr;      // owner of everything below (identity only)
        IDirect3DPixelShader9*  g_prefilter = nullptr;
        IDirect3DPixelShader9*  g_down = nullptr;
        IDirect3DPixelShader9*  g_tent = nullptr;
        Target                  g_scene;
        Target                  g_chain[kMaxLevels];
        int                     g_levels = 0;            // levels that exist
        D3DFORMAT               g_sceneFormat = D3DFMT_UNKNOWN;
        UINT                    g_worldW = 0, g_worldH = 0;
        int                     g_wantedLevels = 0;
        bool                    g_failed = false;        // a resource could not be made: wait for a reset or a new ini

        template <class T> void SafeRelease(T*& p) { if (p) { p->Release(); p = nullptr; } }

        // ---- settings ----

        float IniFloat(const char* key, float def, float lo, float hi)
        {
            char text[64] = {};
            if (!g_api->iniGetString("Bloom", key, text, sizeof(text)) || !text[0]) return def;
            for (char* c = text; *c; ++c)
                if (*c == ',') *c = '.';
            char* end = nullptr;
            const float v = static_cast<float>(std::strtod(text, &end));
            if (end == text || v != v) return def;
            return std::min(std::max(v, lo), hi);
        }

        void ReadSettings()
        {
            Settings s;
            s.enabled    = g_api->iniGetBool("Bloom", "Enabled", 0) != 0;
            s.debug      = g_api->iniGetBool("Bloom", "Debug", 0) != 0;
            s.levels     = std::min(std::max(g_api->iniGetInt("Bloom", "Levels", s.levels), 1), kMaxLevels);
            s.intensity  = IniFloat("Intensity", s.intensity, 0.0f, 10.0f);
            s.threshold  = IniFloat("Threshold", s.threshold, 0.0f, 1.0f);
            s.upperThreshold = IniFloat("UpperThreshold", s.upperThreshold, 0.0f, 1.0f);
            s.softKnee   = IniFloat("SoftKnee", s.softKnee, 0.0f, 1.0f);
            s.radius     = IniFloat("Radius", s.radius, 0.0f, 0.95f);
            s.saturation = IniFloat("Saturation", s.saturation, 0.0f, 3.0f);

            char text[32] = {};
            if (g_api->iniGetString("Bloom", "BlendMode", text, sizeof(text)))
                s.additive = text[0] == 'a' || text[0] == 'A';
            if (g_api->iniGetString("Bloom", "Tint", text, sizeof(text)) && text[0])
            {
                char* end = nullptr;
                const unsigned long rgb = std::strtoul(text, &end, 16);
                if (end == text + 6)
                {
                    s.tint[0] = ((rgb >> 16) & 0xFF) / 255.0f;
                    s.tint[1] = ((rgb >> 8) & 0xFF) / 255.0f;
                    s.tint[2] = (rgb & 0xFF) / 255.0f;
                }
                else wxl::LogCat("BLOOM", "[Bloom] Tint \"%s\" is not RRGGBB hex, using white", text);
            }
            g_set = s;
            wxl::LogCat("BLOOM", "%s: intensity %.2f, threshold %.2f, upper %.2f, knee %.2f, radius %.2f, levels %d, saturation %.2f, %s%s",
                        s.enabled ? "on" : "off", s.intensity, s.threshold, s.upperThreshold, s.softKnee, s.radius, s.levels, s.saturation,
                        s.additive ? "add" : "screen", s.debug ? ", debug" : "");
        }

        // ---- resources ----

        void ReleaseTarget(Target& t) { SafeRelease(t.surface); SafeRelease(t.texture); t.width = t.height = 0; }

        // Everything in D3DPOOL_DEFAULT: must be gone before the client resets the device.
        void ReleaseTargets()
        {
            ReleaseTarget(g_scene);
            for (Target& t : g_chain) ReleaseTarget(t);
            g_levels = g_wantedLevels = 0;
            g_worldW = g_worldH = 0;
            g_failed = false;
        }

        void ReleaseAll()
        {
            ReleaseTargets();
            SafeRelease(g_prefilter);
            SafeRelease(g_down);
            SafeRelease(g_tent);
        }

        bool CreateTarget(IDirect3DDevice9* dev, Target& t, UINT w, UINT h, D3DFORMAT format)
        {
            if (FAILED(dev->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, format, D3DPOOL_DEFAULT, &t.texture, nullptr)) ||
                !t.texture || FAILED(t.texture->GetSurfaceLevel(0, &t.surface)) || !t.surface)
            {
                ReleaseTarget(t);
                return false;
            }
            t.width = w;
            t.height = h;
            return true;
        }

        // 16 bit float keeps the wide, dim part of the halo free of banding; 8 bit where the card cannot filter and blend it.
        D3DFORMAT ChainFormat(IDirect3DDevice9* dev)
        {
            D3DFORMAT format = D3DFMT_A8R8G8B8;
            IDirect3D9* d3d = nullptr;
            D3DDEVICE_CREATION_PARAMETERS cp{};
            D3DDISPLAYMODE mode{};
            if (SUCCEEDED(dev->GetDirect3D(&d3d)) && d3d && SUCCEEDED(dev->GetCreationParameters(&cp)) &&
                SUCCEEDED(dev->GetDisplayMode(0, &mode)) &&
                SUCCEEDED(d3d->CheckDeviceFormat(cp.AdapterOrdinal, cp.DeviceType, mode.Format,
                    D3DUSAGE_RENDERTARGET | D3DUSAGE_QUERY_FILTER | D3DUSAGE_QUERY_POSTPIXELSHADER_BLENDING,
                    D3DRTYPE_TEXTURE, D3DFMT_A16B16G16R16F)))
                format = D3DFMT_A16B16G16R16F;
            SafeRelease(d3d);
            return format;
        }

        bool EnsureTargets(IDirect3DDevice9* dev, const D3DSURFACE_DESC& frame, UINT worldW, UINT worldH)
        {
            const bool same = g_scene.width == frame.Width && g_scene.height == frame.Height && g_sceneFormat == frame.Format &&
                              g_worldW == worldW && g_worldH == worldH && g_wantedLevels == g_set.levels;
            if (same) return !g_failed;

            ReleaseTargets();
            g_sceneFormat = frame.Format;
            g_worldW = worldW;
            g_worldH = worldH;
            g_wantedLevels = g_set.levels;

            if (!CreateTarget(dev, g_scene, frame.Width, frame.Height, frame.Format))
                g_failed = true;

            const D3DFORMAT format = ChainFormat(dev);
            UINT w = worldW / 2, h = worldH / 2;
            while (!g_failed && g_levels < g_set.levels && w >= 4 && h >= 4)
            {
                if (!CreateTarget(dev, g_chain[g_levels], w, h, format))
                    break;
                ++g_levels;
                w /= 2;
                h /= 2;
            }
            if (g_levels == 0) g_failed = true;

            if (g_failed)
                wxl::LogCat("BLOOM", "could not create the render targets (%ux%u, format %u): off until the next device reset or ini change",
                            frame.Width, frame.Height, static_cast<unsigned>(frame.Format));
            else
                wxl::LogCat("BLOOM", "targets: frame %ux%u, world %ux%u, %d levels, %s", frame.Width, frame.Height, worldW, worldH,
                            g_levels, format == D3DFMT_A16B16G16R16F ? "16 bit float" : "8 bit");
            return !g_failed;
        }

        // d3dcompiler is loaded on demand so the client has no import on it: a machine without it just gets no bloom.
        IDirect3DPixelShader9* Compile(IDirect3DDevice9* dev, const char* hlsl, const char* name, const char* profile = "ps_2_0")
        {
            static pD3DCompile compile = [] {
                HMODULE m = LoadLibraryA("d3dcompiler_47.dll");
                if (!m) m = LoadLibraryA("d3dcompiler_43.dll");
                return m ? reinterpret_cast<pD3DCompile>(reinterpret_cast<void*>(GetProcAddress(m, "D3DCompile"))) : nullptr;
            }();
            if (!compile) return nullptr;

            ID3DBlob* code = nullptr;
            ID3DBlob* error = nullptr;
            IDirect3DPixelShader9* shader = nullptr;
            const HRESULT hr = compile(hlsl, std::strlen(hlsl), name, nullptr, nullptr, "main", profile, 0, 0, &code, &error);
            if (SUCCEEDED(hr) && code)
                dev->CreatePixelShader(static_cast<const DWORD*>(code->GetBufferPointer()), &shader);
            if (!shader)
                wxl::LogCat("BLOOM", "shader '%s' failed: %s", name,
                            error ? static_cast<const char*>(error->GetBufferPointer()) : "no message");
            SafeRelease(code);
            SafeRelease(error);
            return shader;
        }

        bool EnsureShaders(IDirect3DDevice9* dev)
        {
            static bool failed = false;
            static IDirect3DDevice9* failedOn = nullptr;
            if (failed && failedOn == dev) return false;
            if (!g_prefilter) g_prefilter = Compile(dev, kPrefilterHLSL, "bloom_prefilter", "ps_2_b");   // 2.b: 2.0 has only 64 arithmetic slots
            if (!g_down)      g_down      = Compile(dev, kDownHLSL, "bloom_down");
            if (!g_tent)      g_tent      = Compile(dev, kTentHLSL, "bloom_tent");
            failed = !(g_prefilter && g_down && g_tent);
            failedOn = dev;
            if (failed) wxl::LogCat("BLOOM", "shaders unavailable (d3dcompiler_47.dll / _43.dll missing or ps_2_0 / ps_2_b refused): no bloom");
            return !failed;
        }

        // ---- drawing ----

        // Pre-transformed quad; -0.5 is D3D9's texel centre offset.
        void Quad(IDirect3DDevice9* dev, float x0, float y0, float x1, float y1,
                  float u0 = 0.0f, float v0 = 0.0f, float u1 = 1.0f, float v1 = 1.0f)
        {
            struct V { float x, y, z, rhw, u, v; };
            const V q[4] = {
                { x0 - 0.5f, y0 - 0.5f, 0.0f, 1.0f, u0, v0 },
                { x1 - 0.5f, y0 - 0.5f, 0.0f, 1.0f, u1, v0 },
                { x0 - 0.5f, y1 - 0.5f, 0.0f, 1.0f, u0, v1 },
                { x1 - 0.5f, y1 - 0.5f, 0.0f, 1.0f, u1, v1 },
            };
            dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(V));
        }

        // Binds the source before the target, so that no surface is ever both. False: nothing may be drawn, or the pass
        // would land in the frame.
        bool Pass(IDirect3DDevice9* dev, const Target& source, const Target& target)
        {
            dev->SetTexture(0, source.texture);
            if (FAILED(dev->SetRenderTarget(0, target.surface))) return false;
            const float texel[4] = { 1.0f / source.width, 1.0f / source.height, 0.0f, 0.0f };
            dev->SetPixelShaderConstantF(0, texel, 1);
            return true;
        }

        void SetStates(IDirect3DDevice9* dev)
        {
            static const struct { D3DRENDERSTATETYPE state; DWORD value; } kStates[] = {
                { D3DRS_ZENABLE, 0 }, { D3DRS_ZWRITEENABLE, 0 }, { D3DRS_STENCILENABLE, 0 }, { D3DRS_ALPHATESTENABLE, 0 },
                { D3DRS_ALPHABLENDENABLE, 0 }, { D3DRS_SEPARATEALPHABLENDENABLE, 0 }, { D3DRS_BLENDOP, D3DBLENDOP_ADD },
                { D3DRS_CULLMODE, D3DCULL_NONE }, { D3DRS_FILLMODE, D3DFILL_SOLID }, { D3DRS_SCISSORTESTENABLE, 0 },
                { D3DRS_FOGENABLE, 0 }, { D3DRS_SRGBWRITEENABLE, 0 }, { D3DRS_CLIPPLANEENABLE, 0 }, { D3DRS_WRAP0, 0 },
                { D3DRS_COLORWRITEENABLE, 0xF }, { D3DRS_MULTISAMPLEMASK, 0xFFFFFFFF },
            };
            for (const auto& s : kStates) dev->SetRenderState(s.state, s.value);
            dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
            dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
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

            // The world's rectangle in pixels (the interface may give the world frame less than the whole window).
            auto pixel = [](float f, UINT size) {
                return static_cast<float>(static_cast<int>(std::min(std::max(f, 0.0f), 1.0f) * size + 0.5f));
            };
            const float left = pixel(view[0], frame.Width), top = pixel(view[1], frame.Height);
            const float right = pixel(view[2], frame.Width), bottom = pixel(view[3], frame.Height);
            const UINT worldW = right > left ? static_cast<UINT>(right - left) : 0;
            const UINT worldH = bottom > top ? static_cast<UINT>(bottom - top) : 0;

            // The copy is taken 1:1 over the whole surface, which every driver accepts from a multisampled source.
            if (worldW >= 8 && worldH >= 8 && EnsureTargets(dev, frame, worldW, worldH) &&
                SUCCEEDED(dev->StretchRect(frameRT, nullptr, g_scene.surface, nullptr, D3DTEXF_NONE)))
            {
                SetStates(dev);
                dev->SetDepthStencilSurface(nullptr);   // a multisampled depth buffer does not fit the targets

                bool ok = true;

                // threshold
                const float tx = 1.0f / frame.Width, ty = 1.0f / frame.Height;
                const float knee = (1.0f - g_set.threshold) * g_set.softKnee;
                const float params[4] = { tx, ty, g_set.threshold, knee };
                const float bounds[4] = { (left + 0.5f) * tx, (top + 0.5f) * ty, (right - 0.5f) * tx, (bottom - 0.5f) * ty };
                const float extra[4] = { g_set.saturation, g_set.upperThreshold, 0.0f, 0.0f };
                dev->SetTexture(0, g_scene.texture);
                ok = SUCCEEDED(dev->SetRenderTarget(0, g_chain[0].surface));
                if (ok)
                {
                    dev->SetPixelShader(g_prefilter);
                    dev->SetPixelShaderConstantF(0, params, 1);
                    dev->SetPixelShaderConstantF(1, bounds, 1);
                    dev->SetPixelShaderConstantF(2, extra, 1);
                    Quad(dev, 0.0f, 0.0f, float(g_chain[0].width), float(g_chain[0].height),
                         left * tx, top * ty, right * tx, bottom * ty);
                }

                // down
                dev->SetPixelShader(g_down);
                for (int i = 1; ok && i < g_levels; ++i)
                {
                    ok = Pass(dev, g_chain[i - 1], g_chain[i]);
                    if (ok) Quad(dev, 0.0f, 0.0f, float(g_chain[i].width), float(g_chain[i].height));
                }

                // up: level i = lerp(level i, blur of level i+1, radius), so nothing grows with the number of levels
                dev->SetPixelShader(g_tent);
                dev->SetRenderState(D3DRS_ALPHABLENDENABLE, 1);
                dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
                dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
                const float mix[4] = { 1.0f, 1.0f, 1.0f, g_set.radius };
                dev->SetPixelShaderConstantF(1, mix, 1);
                for (int i = g_levels - 2; ok && i >= 0; --i)
                {
                    ok = Pass(dev, g_chain[i + 1], g_chain[i]);
                    if (ok) Quad(dev, 0.0f, 0.0f, float(g_chain[i].width), float(g_chain[i].height));
                }

                // composite
                dev->SetTexture(0, g_chain[0].texture);
                if (ok && SUCCEEDED(dev->SetRenderTarget(0, frameRT)))
                {
                    const float texel[4] = { 1.0f / g_chain[0].width, 1.0f / g_chain[0].height, 0.0f, 0.0f };
                    const float scale[4] = { g_set.tint[0] * g_set.intensity, g_set.tint[1] * g_set.intensity,
                                             g_set.tint[2] * g_set.intensity, 1.0f };
                    dev->SetPixelShaderConstantF(0, texel, 1);
                    dev->SetPixelShaderConstantF(1, scale, 1);
                    dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0x7);   // the frame's alpha stays as the client left it
                    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, g_set.debug ? 0 : 1);
                    // screen: frame + bloom * (1 - frame), which cannot clip to flat white
                    dev->SetRenderState(D3DRS_SRCBLEND, g_set.additive ? D3DBLEND_ONE : D3DBLEND_INVDESTCOLOR);
                    dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
                    Quad(dev, left, top, right, bottom);
                }
            }

            // Render targets are not part of a state block, and setting one resets the viewport: targets first.
            dev->SetRenderTarget(0, frameRT);
            dev->SetDepthStencilSurface(frameDS);
            state.Restore();
            SafeRelease(frameRT);
            SafeRelease(frameDS);
        }

        // ---- events ----

        void OnWorldRenderEnd(void*, const void* args)
        {
            const auto& a = *static_cast<const WxlWorldRenderEndArgs*>(args);

            const uint64_t stamp = g_api->iniStamp();
            if (stamp != g_stamp)
            {
                g_stamp = stamp;
                ReadSettings();
                if (g_failed) ReleaseTargets();        // a saved ini retries what could not be made
                if (!g_set.enabled) ReleaseAll();      // switched off: give the memory back
            }
            if (!g_set.enabled || (g_set.intensity <= 0.0f && !g_set.debug)) return;

            auto* dev = static_cast<IDirect3DDevice9*>(a.device);
            if (!dev) return;
            if (dev != g_device)
            {
                ReleaseAll();                          // a new device: nothing of the old one can be used
                g_device = dev;
            }
            if (!EnsureShaders(dev)) return;

            const float view[4] = { a.viewLeft, a.viewTop, a.viewRight, a.viewBottom };
            Render(dev, view);
        }

        void OnDeviceLost(void*, const void*) { ReleaseTargets(); }
    }

    bool Start(const WxlApi* api)
    {
        g_api = api;
        g_stamp = api->iniStamp();
        ReadSettings();
        // An older client does not know the event: the subscription fails and the module is unloaded again.
        if (api->subscribe(WXL_EVENT_DEVICE_LOST, &OnDeviceLost, nullptr) != 0) return false;
        return api->subscribe(WXL_EVENT_WORLD_RENDER_END, &OnWorldRenderEnd, nullptr) == 0;
    }
}
