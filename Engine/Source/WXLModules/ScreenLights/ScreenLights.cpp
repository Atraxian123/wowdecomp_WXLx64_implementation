// Point lights drawn over the opaque world from its depth: per pixel, on terrain, buildings and models alike.
// Each light is one additive draw, scissored to the part of the screen it can reach. A copy of the frame, taken
// before the first, stands in for the surfaces' own colour.
// Settings are [ScreenLights] in WXLSetup.ini. No blur, no sharpening.

#include "wxl_module.hpp"
#include "wxl_d3d9_guard.hpp"

#include "DepthResolve.h"

#include <d3d9.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <vector>

namespace wxl::screenlights
{
    namespace
    {
        constexpr int kMaxLights = 512;
        constexpr int kDefaultLights = 128;

        const char* kVertex = R"(
struct V { float4 p : POSITION; float2 uv : TEXCOORD0; };
V main(float3 p : POSITION, float2 uv : TEXCOORD0) { V o; o.p = float4(p, 1.0); o.uv = uv; return o; }
)";

        const char* kPixel = R"(
sampler2D sDepth : register(s0);
float4 cScale : register(c0);   // m00, m11, m20, m21
float4 cZ     : register(c1);   // m22, m32, m23, m33
float4 cMove  : register(c2);   // m30, m31
float4 cRange : register(c3);   // viewport minZ, 1/(maxZ-minZ), sky threshold
float4 cRect  : register(c4);   // the world's rectangle in the depth texture: origin, size
float4 cTexel : register(c5);   // 1/width, 1/height, width, height
float4 cSet   : register(c6);   // intensity, unused, max distance, debug
float4 cFrame : register(c7);   // depth size / frame size
float4 cPos   : register(c8);   // view position + radius
float4 cColor : register(c9);
sampler2D sFrame : register(s1);

float2 Snap(float2 uv) { return (floor(uv * cTexel.zw) + 0.5) * cTexel.xy; }
float Raw(float2 uv) { return tex2Dlod(sDepth, float4(uv, 0, 0)).r; }
float3 ViewPos(float2 uv, float d) {
  float nz = (d - cRange.x) * cRange.y;
  float z = (cZ.y - nz * cZ.w) / (nz * cZ.z - cZ.x);
  float w = z * cZ.z + cZ.w;
  float2 local = (uv - cRect.xy) / cRect.zw;
  float2 ndc = float2(local.x * 2.0 - 1.0, 1.0 - local.y * 2.0);
  return float3((ndc * w - z * cScale.zw - cMove.xy) / cScale.xy, z);
}
float3 At(float2 uv) { return ViewPos(uv, Raw(uv)); }

float4 main(float2 uvIn : TEXCOORD0) : COLOR0 {
  float2 uv = Snap(uvIn);
  float d = Raw(uv);
  if (d >= cRange.z) return float4(0, 0, 0, 0);                  // sky
  float3 p = ViewPos(uv, d);
  float2 tx = float2(cTexel.x, 0), ty = float2(0, cTexel.y);
  float3 r = At(uv + tx) - p, l = p - At(uv - tx), b = At(uv + ty) - p, t = p - At(uv - ty);
  float3 dx = abs(r.z) < abs(l.z) ? r : l;
  float3 dy = abs(b.z) < abs(t.z) ? b : t;
  float3 n = normalize(cross(dx, dy));
  if (dot(n, p) > 0) n = -n;

  float3 v = cPos.xyz - p;
  float len2 = dot(v, v);
  float reach = saturate(1.0 - len2 / max(cPos.w * cPos.w, 0.0001));
  float facing = saturate((dot(n, v) * rsqrt(max(len2, 0.0001)) + 0.3) / 1.3);
  float fade = saturate((cSet.z - abs(p.z)) / (cSet.z * 0.25));
  float3 light = cColor.rgb * (reach * reach * facing * cSet.x * fade);
  float3 base = tex2Dlod(sFrame, float4(uv * cFrame.xy, 0, 0)).rgb;
  return float4(cSet.w > 0.5 ? light : light * base, 1);
}
)";

        struct Settings
        {
            bool  enabled = false, debug = false;
            int   maxLights = kDefaultLights;
            float intensity = 1.0f, radius = 1.0f, maxDistance = 200.0f;
        };

        const WxlApi*           g_api = nullptr;
        Settings                g_set;
        uint64_t                g_stamp = 0;
        IDirect3DDevice9*       g_device = nullptr;
        IDirect3DVertexShader9* g_vs = nullptr;
        IDirect3DPixelShader9*  g_ps = nullptr;
        bool                    g_shaderFailed = false;
        wxl::ssao::DepthResolve g_depth;
        IDirect3DTexture9*      g_frame = nullptr;       // the frame before any light
        IDirect3DSurface9*      g_frameSurface = nullptr;
        UINT                    g_frameW = 0, g_frameH = 0;
        D3DFORMAT               g_frameFormat = D3DFMT_UNKNOWN;

        template <class T> void SafeRelease(T*& p) { if (p) { p->Release(); p = nullptr; } }

        float IniFloat(const char* key, float def, float lo, float hi)
        {
            char text[64] = {};
            if (!g_api->iniGetString("ScreenLights", key, text, sizeof(text)) || !text[0]) return def;
            char* end = nullptr;
            const float v = static_cast<float>(std::strtod(text, &end));
            if (end == text || v != v) return def;
            return std::min(std::max(v, lo), hi);
        }

        void ReadSettings()
        {
            Settings s;
            s.enabled     = g_api->iniGetBool("ScreenLights", "Enabled", 0) != 0;
            s.debug       = g_api->iniGetBool("ScreenLights", "Debug", 0) != 0;
            s.maxLights   = std::min(std::max(g_api->iniGetInt("ScreenLights", "MaxLights", kDefaultLights), 1), kMaxLights);
            s.intensity   = IniFloat("Intensity", s.intensity, 0.0f, 8.0f);
            s.radius      = IniFloat("Radius", s.radius, 0.1f, 4.0f);
            s.maxDistance = IniFloat("MaxDistance", s.maxDistance, 20.0f, 2000.0f);
            g_set = s;
            wxl::LogCat("LIGHTS", "screen lights %s: up to %d, to %.0f yards", s.enabled ? "on" : "off", s.maxLights,
                        s.maxDistance);
        }

        // D3DPOOL_DEFAULT: gone before the client resets the device.
        void ReleaseTargets()
        {
            SafeRelease(g_frameSurface);
            SafeRelease(g_frame);
            g_frameW = g_frameH = 0;
            g_depth.Release();
        }

        // Copies the frame (resolving MSAA) into a texture.
        bool CopyFrame(IDirect3DDevice9* dev, IDirect3DSurface9* source, const D3DSURFACE_DESC& desc)
        {
            if (desc.Width != g_frameW || desc.Height != g_frameH || desc.Format != g_frameFormat || !g_frame)
            {
                SafeRelease(g_frameSurface);
                SafeRelease(g_frame);
                if (FAILED(dev->CreateTexture(desc.Width, desc.Height, 1, D3DUSAGE_RENDERTARGET, desc.Format, D3DPOOL_DEFAULT,
                                              &g_frame, nullptr))
                    || FAILED(g_frame->GetSurfaceLevel(0, &g_frameSurface)))
                    return false;
                g_frameW = desc.Width;
                g_frameH = desc.Height;
                g_frameFormat = desc.Format;
            }
            return SUCCEEDED(dev->StretchRect(source, nullptr, g_frameSurface, nullptr, D3DTEXF_NONE));
        }

        // The screen rectangle of a light's bounding box, or the whole view when the box reaches behind the camera.
        // False when it covers no pixel.
        bool LightRect(const float* m, const float* light, float left, float top, float w, float h, RECT& out)
        {
            float minX = 1.0f, minY = 1.0f, maxX = -1.0f, maxY = -1.0f;
            for (int corner = 0; corner < 8; ++corner)
            {
                const float x = light[0] + (corner & 1 ? light[3] : -light[3]);
                const float y = light[1] + (corner & 2 ? light[3] : -light[3]);
                const float z = light[2] + (corner & 4 ? light[3] : -light[3]);
                const float cw = x * m[3] + y * m[7] + z * m[11] + m[15];
                if (cw < 0.1f) { minX = minY = -1.0f; maxX = maxY = 1.0f; break; }
                const float nx = (x * m[0] + y * m[4] + z * m[8] + m[12]) / cw;
                const float ny = (x * m[1] + y * m[5] + z * m[9] + m[13]) / cw;
                minX = std::min(minX, nx);
                maxX = std::max(maxX, nx);
                minY = std::min(minY, ny);
                maxY = std::max(maxY, ny);
            }
            minX = std::max(minX, -1.0f);
            minY = std::max(minY, -1.0f);
            maxX = std::min(maxX, 1.0f);
            maxY = std::min(maxY, 1.0f);
            if (minX >= maxX || minY >= maxY) return false;

            out.left   = static_cast<LONG>(std::floor(left + (minX * 0.5f + 0.5f) * w));
            out.right  = static_cast<LONG>(std::ceil(left + (maxX * 0.5f + 0.5f) * w));
            out.top    = static_cast<LONG>(std::floor(top + (0.5f - maxY * 0.5f) * h));
            out.bottom = static_cast<LONG>(std::ceil(top + (0.5f - minY * 0.5f) * h));
            return true;
        }

        void ReleaseAll()
        {
            ReleaseTargets();
            SafeRelease(g_vs);
            SafeRelease(g_ps);
            g_shaderFailed = false;
        }

        // False when a light's sphere lies wholly outside the camera's view, so it cannot touch any pixel. The planes are
        // w +/- x >= 0 and w +/- y >= 0 of the clip space the projection m (row vectors) makes.
        bool InView(const float* m, const float* p, float radius)
        {
            for (int axis = 0; axis < 2; ++axis)
                for (float side = -1.0f; side <= 1.0f; side += 2.0f)
                {
                    const float nx = m[3] + side * m[axis], ny = m[7] + side * m[4 + axis], nz = m[11] + side * m[8 + axis];
                    const float d = m[15] + side * m[12 + axis];
                    if (nx * p[0] + ny * p[1] + nz * p[2] + d < -radius * std::sqrt(nx * nx + ny * ny + nz * nz)) return false;
                }
            return true;
        }

        // Fills out with up to max of the lights that can be seen, those reaching nearest the camera first. When there
        // are more, the ones close to the cut are dimmed, so that none switches on or off in one step.
        int SelectLights(const WxlWorldOpaqueDoneArgs& a, const Settings& set, float* out)
        {
            std::vector<std::pair<float, uint32_t>> seen;   // distance to the light's reach, index
            for (uint32_t i = 0; i < a.lightCount; ++i)
            {
                const float* in = a.lights + 8 * i;
                const float radius = in[3] * set.radius;
                const float key = std::sqrt(in[0] * in[0] + in[1] * in[1] + in[2] * in[2]) - radius;
                if (key > set.maxDistance || !InView(a.projection, in, radius)) continue;
                seen.push_back({ std::max(key, 0.0f), i });
            }
            std::sort(seen.begin(), seen.end());

            const int count = static_cast<int>(std::min<size_t>(seen.size(), set.maxLights));
            const bool over = seen.size() > static_cast<size_t>(count);
            const float cut = over ? seen[count].first : 0.0f;

            for (int i = 0; i < count; ++i)
            {
                float* light = out + 8 * i;
                std::memcpy(light, a.lights + 8 * seen[i].second, 8 * sizeof(float));
                light[3] *= set.radius;
                if (over && cut > 0.0f)
                {
                    const float weight = std::min((cut - seen[i].first) / (0.25f * cut), 1.0f);
                    for (int k = 4; k < 7; ++k) light[k] *= weight;
                }
            }
            return count;
        }

        bool EnsureShaders(IDirect3DDevice9* dev)
        {
            if (g_ps) return true;
            if (g_shaderFailed) return false;

            HMODULE m = LoadLibraryA("d3dcompiler_47.dll");
            if (!m) m = LoadLibraryA("d3dcompiler_43.dll");
            const auto compile = m ? reinterpret_cast<pD3DCompile>(reinterpret_cast<void*>(GetProcAddress(m, "D3DCompile"))) : nullptr;

            auto build = [&](const char* source, const char* profile, ID3DBlob** blob) {
                if (!compile) return false;
                ID3DBlob* error = nullptr;
                const HRESULT hr = compile(source, std::strlen(source), "screenlights", nullptr, nullptr, "main", profile,
                                           0, 0, blob, &error);
                if (FAILED(hr))
                    wxl::LogCat("LIGHTS", "shader failed: %s", error ? static_cast<const char*>(error->GetBufferPointer()) : "no message");
                SafeRelease(error);
                return SUCCEEDED(hr) && *blob;
            };

            ID3DBlob* vs = nullptr;
            ID3DBlob* ps = nullptr;
            const bool ok = build(kVertex, "vs_3_0", &vs) && build(kPixel, "ps_3_0", &ps)
                && SUCCEEDED(dev->CreateVertexShader(static_cast<const DWORD*>(vs->GetBufferPointer()), &g_vs))
                && SUCCEEDED(dev->CreatePixelShader(static_cast<const DWORD*>(ps->GetBufferPointer()), &g_ps));
            SafeRelease(vs);
            SafeRelease(ps);
            g_shaderFailed = !ok;
            return ok;
        }

        // True when the lights were drawn.
        bool Render(IDirect3DDevice9* dev, const WxlWorldOpaqueDoneArgs& a)
        {
            wxl::d3d9guard::ScopedDeviceState state(dev);
            if (!state.Valid()) return false;

            IDirect3DSurface9* frameRT = nullptr;
            IDirect3DSurface9* frameDS = nullptr;
            wxl::d3d9guard::QueryRenderTarget(dev, 0, frameRT);
            wxl::d3d9guard::QueryDepthStencil(dev, frameDS);
            D3DSURFACE_DESC frame{}, depth{};
            auto done = [&](bool result) {
                SafeRelease(frameRT);
                SafeRelease(frameDS);
                return result;
            };
            if (!frameRT || !frameDS || FAILED(frameRT->GetDesc(&frame)) || FAILED(frameDS->GetDesc(&depth))) return done(false);

            auto pixel = [](float f, UINT size) {
                return static_cast<float>(static_cast<int>(std::min(std::max(f, 0.0f), 1.0f) * size + 0.5f));
            };
            const float left = pixel(a.viewLeft, frame.Width), top = pixel(a.viewTop, frame.Height);
            const float w = pixel(a.viewRight, frame.Width) - left, h = pixel(a.viewBottom, frame.Height) - top;
            if (w < 16.0f || h < 16.0f || a.maxZ <= a.minZ) return done(false);

            IDirect3DTexture9* depthTexture = g_depth.Acquire(dev, frameDS, depth);
            if (!depthTexture) return done(false);

            static float lights[kMaxLights * 8];
            const int count = SelectLights(a, g_set, lights);
            if (count == 0) return done(true);
            if (!CopyFrame(dev, frameRT, frame)) return done(false);

            const float* m = a.projection;
            const float tx = 1.0f / depth.Width, ty = 1.0f / depth.Height;
            const float c[8][4] = {
                { m[0], m[5], m[8], m[9] },
                { m[10], m[14], m[11], m[15] },
                { m[12], m[13], 0, 0 },
                { a.minZ, 1.0f / (a.maxZ - a.minZ), a.maxZ - 0.000001f, 0 },
                { left * tx, top * ty, w * tx, h * ty },
                { tx, ty, static_cast<float>(depth.Width), static_cast<float>(depth.Height) },
                { g_set.intensity, 0, g_set.maxDistance, g_set.debug ? 1.0f : 0.0f },
                { static_cast<float>(depth.Width) / frame.Width, static_cast<float>(depth.Height) / frame.Height, 0, 0 },
            };

            static const struct { D3DRENDERSTATETYPE state; DWORD value; } kStates[] = {
                { D3DRS_ZENABLE, 0 }, { D3DRS_ZWRITEENABLE, 0 }, { D3DRS_STENCILENABLE, 0 }, { D3DRS_ALPHATESTENABLE, 0 },
                { D3DRS_SEPARATEALPHABLENDENABLE, 0 }, { D3DRS_BLENDOP, D3DBLENDOP_ADD }, { D3DRS_CULLMODE, D3DCULL_NONE },
                { D3DRS_FILLMODE, D3DFILL_SOLID }, { D3DRS_SCISSORTESTENABLE, 1 }, { D3DRS_FOGENABLE, 0 },
                { D3DRS_SRGBWRITEENABLE, 0 }, { D3DRS_CLIPPLANEENABLE, 0 }, { D3DRS_WRAP0, 0 },
                { D3DRS_COLORWRITEENABLE, 0x7 }, { D3DRS_MULTISAMPLEMASK, 0xFFFFFFFF },
            };
            for (const auto& s : kStates) dev->SetRenderState(s.state, s.value);
            dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
            dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
            dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
            dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
            dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
            dev->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, 0);

            // Every light adds (frame copy * light) on its own, so lights do not compound one another.
            dev->SetRenderState(D3DRS_ALPHABLENDENABLE, 1);
            dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
            dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
            dev->SetSamplerState(1, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
            dev->SetSamplerState(1, D3DSAMP_MINFILTER, D3DTEXF_POINT);
            dev->SetSamplerState(1, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
            dev->SetSamplerState(1, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
            dev->SetSamplerState(1, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
            dev->SetSamplerState(1, D3DSAMP_SRGBTEXTURE, 0);

            dev->SetDepthStencilSurface(nullptr);   // it is about to be read
            dev->SetTexture(0, depthTexture);
            dev->SetTexture(1, g_frame);
            dev->SetStreamSourceFreq(0, 1);
            dev->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1);
            dev->SetVertexShader(g_vs);
            dev->SetPixelShader(g_ps);
            dev->SetPixelShaderConstantF(0, &c[0][0], 8);

            D3DVIEWPORT9 world = { static_cast<DWORD>(left), static_cast<DWORD>(top), static_cast<DWORD>(w),
                                   static_cast<DWORD>(h), 0.0f, 1.0f };
            dev->SetViewport(&world);

            const float x = 1.0f / w, y = 1.0f / h;     // D3D9's half-pixel rule
            const float u0 = c[4][0], v0 = c[4][1], u1 = u0 + c[4][2], v1 = v0 + c[4][3];
            const float q[4][5] = {
                { -1.0f - x,  1.0f + y, 0.0f, u0, v0 }, { 1.0f - x,  1.0f + y, 0.0f, u1, v0 },
                { -1.0f - x, -1.0f + y, 0.0f, u0, v1 }, { 1.0f - x, -1.0f + y, 0.0f, u1, v1 },
            };
            // Debug shows the light alone, on black.
            if (g_set.debug) {
                const RECT whole = { static_cast<LONG>(left), static_cast<LONG>(top), static_cast<LONG>(left + w),
                                     static_cast<LONG>(top + h) };
                dev->SetScissorRect(&whole);
                dev->Clear(0, nullptr, D3DCLEAR_TARGET, 0, 1.0f, 0);
            }

            bool drawn = true;
            for (int i = 0; i < count && drawn; ++i) {
                RECT rect;
                if (!LightRect(a.projection, lights + 8 * i, left, top, w, h, rect)) continue;
                dev->SetScissorRect(&rect);
                dev->SetPixelShaderConstantF(8, lights + 8 * i, 2);
                drawn = SUCCEEDED(dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(q[0])));
            }

            dev->SetTexture(0, nullptr);
            dev->SetTexture(1, nullptr);
            dev->SetDepthStencilSurface(frameDS);
            state.Restore();
            return done(drawn);
        }

        void OnWorldOpaqueDone(void*, const void* args)
        {
            const auto& a = *static_cast<const WxlWorldOpaqueDoneArgs*>(args);

            const uint64_t stamp = g_api->iniStamp();
            if (stamp != g_stamp)
            {
                g_stamp = stamp;
                ReadSettings();
                if (!g_set.enabled) ReleaseAll();
            }
            if (!g_set.enabled) return;

            auto* dev = static_cast<IDirect3DDevice9*>(a.device);
            if (!dev || !a.projection || !a.replaced) return;
            if (dev != g_device)
            {
                ReleaseAll();
                g_device = dev;
            }
            if (EnsureShaders(dev) && Render(dev, a)) *a.replaced = 1;
        }

        void OnDeviceLost(void*, const void*) { ReleaseTargets(); }
    }

    bool Start(const WxlApi* api)
    {
        g_api = api;
        g_stamp = api->iniStamp();
        ReadSettings();
        if (api->subscribe(WXL_EVENT_DEVICE_LOST, &OnDeviceLost, nullptr) != 0) return false;
        return api->subscribe(WXL_EVENT_WORLD_OPAQUE_DONE, &OnWorldOpaqueDone, nullptr) == 0;
    }
}
