// Screen-space ambient occlusion: creases, corners and the ground under things receive less light.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)
//
// Runs on OnWorldOpaqueDone: terrain, buildings, models and ground clutter are drawn; water, particles, spell effects and
// the interface are not, so none of them is darkened.
//
//   depth -> texture (DepthResolve)
//   occlusion pass: view-space position and normal from depth, a rotated spiral of samples
//   two blur passes that do not cross depth edges
//   multiplied into the frame (depth-aware upsample when HalfResolution=1)
//
// Settings are [AmbientOcclusion] in WXLSetup.ini, re-read when saved or overridden from the console.

#include "wxl_module.hpp"
#include "wxl_d3d9_guard.hpp"

#include "DepthResolve.h"

#include <d3d9.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace wxl::ssao
{
    namespace
    {
        const char* kVertex = R"(
struct V { float4 p : POSITION; float2 uv : TEXCOORD0; };
V main(float3 p : POSITION, float2 uv : TEXCOORD0) { V o; o.p = float4(p, 1.0); o.uv = uv; return o; }
)";

        // Shared by the occlusion and composite passes. The projection terms solve depth back to a view-space position
        // whatever the handedness of the client's matrix.
        const char* kCommon = R"(
sampler2D sDepth : register(s0);
float4 cScale : register(c0);   // m00, m11, m20, m21
float4 cZ     : register(c1);   // m22, m32, m23, m33
float4 cMove  : register(c2);   // m30, m31
float4 cRange : register(c3);   // viewport minZ, 1/(maxZ-minZ), sky threshold
float4 cRect  : register(c4);   // the world's rectangle in the depth texture: origin, size
float4 cTexel : register(c5);   // 1/width, 1/height, width, height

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
)";

        const char* kOcclusion = R"(
float4 cAo    : register(c6);   // radius, intensity, bias, power
float4 cLimit : register(c7);   // samples, max distance, fade start, radius in pixels at distance 1

float3 At(float2 uv) { return ViewPos(uv, Raw(uv)); }

float4 main(float2 uvIn : TEXCOORD0) : COLOR0 {
  float2 uv = Snap(uvIn);
  float d = Raw(uv);
  if (d >= cRange.z) return float4(1, 100000, 0, 1);            // sky
  float3 p = ViewPos(uv, d);
  float dist = abs(p.z);
  if (dist >= cLimit.y) return float4(1, dist, 0, 1);

  // normal: on each axis the neighbour nearer in depth, so that silhouettes do not tilt it
  float2 tx = float2(cTexel.x, 0), ty = float2(0, cTexel.y);
  float3 r = At(uv + tx) - p, l = p - At(uv - tx), b = At(uv + ty) - p, t = p - At(uv - ty);
  float3 dx = abs(r.z) < abs(l.z) ? r : l;
  float3 dy = abs(b.z) < abs(t.z) ? b : t;
  float3 n = normalize(cross(dx, dy));
  if (dot(n, p) > 0) n = -n;                                    // towards the camera

  float pixels = min(cLimit.w * cAo.x / dist, cTexel.w * 0.12);
  float2 pixel = floor(uv * cTexel.zw);
  float turn = frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715)))) * 6.2831853;

  float sum = 0.0;
  int count = (int)cLimit.x;
  [loop] for (int i = 0; i < 32; i++) {
    if (i >= count) break;
    float f = (i + 0.5) / cLimit.x;
    float a = turn + i * 2.3999632;                             // golden angle
    float2 off = float2(cos(a), sin(a)) * max(sqrt(f) * pixels, 1.5);
    float2 s = Snap(uv + off * cTexel.xy);
    float2 local = (s - cRect.xy) / cRect.zw;
    if (local.x < 0 || local.y < 0 || local.x > 1 || local.y > 1) continue;
    float sd = Raw(s);
    if (sd >= cRange.z) continue;
    float3 v = ViewPos(s, sd) - p;
    float len2 = max(dot(v, v), 0.0001);
    float facing = saturate((dot(v, n) * rsqrt(len2) - cAo.z) / (1.0 - cAo.z));
    sum += facing * saturate(1.0 - len2 / (cAo.x * cAo.x));     // nothing beyond the radius: no halos
  }
  float ao = saturate(1.0 - cAo.y * 3.0 * sum / cLimit.x);
  ao = pow(max(ao, 0.0001), cAo.w);
  ao = lerp(ao, 1.0, saturate((dist - cLimit.z) / max(cLimit.y - cLimit.z, 0.001)));
  return float4(ao, dist, 0, 1);
}
)";

        const char* kBlur = R"(
sampler2D sAo : register(s0);
float4 cStep : register(c0);
float4 main(float2 uv : TEXCOORD0) : COLOR0 {
  float2 mid = tex2Dlod(sAo, float4(uv, 0, 0)).rg;
  float sum = mid.r, total = 1.0;
  [unroll] for (int i = 1; i <= 4; i++) {
    [unroll] for (int side = -1; side <= 1; side += 2) {
      float2 s = tex2Dlod(sAo, float4(uv + cStep.xy * (i * side), 0, 0)).rg;
      float w = exp(-i * i / 10.0) * saturate(1.0 - abs(s.g - mid.g) * 25.0 / max(mid.g, 1.0));
      sum += s.r * w;
      total += w;
    }
  }
  return float4(sum / total, mid.g, 0, 1);
}
)";

        const char* kComposite = R"(
sampler2D sAo : register(s1);
float4 cAoSize : register(c6);  // 1/width, 1/height, width, height of the occlusion texture
float4 main(float2 uvIn : TEXCOORD0) : COLOR0 {   // uvIn: 0..1 over the world's rectangle
  float2 uv = Snap(cRect.xy + uvIn * cRect.zw);
  float d = Raw(uv);
  if (d >= cRange.z) return float4(1, 1, 1, 1);
  float dist = abs(ViewPos(uv, d).z);
  float2 at = uvIn * cAoSize.zw - 0.5;
  float2 base = floor(at), f = at - base;
  float sum = 0.0, total = 0.0;
  [unroll] for (int y = 0; y < 2; y++) {
    [unroll] for (int x = 0; x < 2; x++) {
      float2 s = tex2Dlod(sAo, float4((base + float2(x, y) + 0.5) * cAoSize.xy, 0, 0)).rg;
      float w = (x ? f.x : 1.0 - f.x) * (y ? f.y : 1.0 - f.y) + 0.001;
      w /= 0.001 + abs(s.g - dist) / max(dist, 1.0);
      sum += s.r * w;
      total += w;
    }
  }
  float ao = sum / total;
  return float4(ao, ao, ao, 1);
}
)";

        struct Settings
        {
            bool  enabled = false, debug = false, half = false, blur = true;
            int   samples = 16;
            float radius = 1.5f, intensity = 1.0f, bias = 0.1f, power = 1.2f, maxDistance = 250.0f;
        };

        struct Target
        {
            IDirect3DTexture9* texture = nullptr;
            IDirect3DSurface9* surface = nullptr;
        };

        const WxlApi*           g_api = nullptr;
        Settings                g_set;
        uint64_t                g_stamp = 0;
        IDirect3DDevice9*       g_device = nullptr;
        IDirect3DVertexShader9* g_vs = nullptr;
        IDirect3DPixelShader9*  g_occlusion = nullptr;
        IDirect3DPixelShader9*  g_blur = nullptr;
        IDirect3DPixelShader9*  g_composite = nullptr;
        bool                    g_shaderFailed = false;
        Target                  g_ao[2];
        UINT                    g_aoW = 0, g_aoH = 0;
        bool                    g_targetsFailed = false;
        DepthResolve            g_depth;
        const char*             g_reported = nullptr;     // the depth method last written to the log

        template <class T> void SafeRelease(T*& p) { if (p) { p->Release(); p = nullptr; } }

        float IniFloat(const char* key, float def, float lo, float hi)
        {
            char text[64] = {};
            if (!g_api->iniGetString("AmbientOcclusion", key, text, sizeof(text)) || !text[0]) return def;
            for (char* c = text; *c; ++c)
                if (*c == ',') *c = '.';
            char* end = nullptr;
            const float v = static_cast<float>(std::strtod(text, &end));
            if (end == text || v != v) return def;
            return std::min(std::max(v, lo), hi);
        }

        void ReadSettings()
        {
            const char* S = "AmbientOcclusion";
            Settings s;
            s.enabled     = g_api->iniGetBool(S, "Enabled", 0) != 0;
            s.debug       = g_api->iniGetBool(S, "Debug", 0) != 0;
            s.half        = g_api->iniGetBool(S, "HalfResolution", 0) != 0;
            s.blur        = g_api->iniGetBool(S, "Blur", 1) != 0;
            s.samples     = std::min(std::max(g_api->iniGetInt(S, "Samples", s.samples), 4), 32);
            s.radius      = IniFloat("Radius", s.radius, 0.1f, 10.0f);
            s.intensity   = IniFloat("Intensity", s.intensity, 0.0f, 4.0f);
            s.bias        = IniFloat("Bias", s.bias, 0.0f, 0.6f);
            s.power       = IniFloat("Power", s.power, 0.25f, 4.0f);
            s.maxDistance = IniFloat("MaxDistance", s.maxDistance, 10.0f, 2100.0f);
            g_set = s;
            wxl::LogCat("SSAO", "%s: radius %.2f, intensity %.2f, bias %.2f, power %.2f, %d samples, to %.0f yards%s%s%s",
                        s.enabled ? "on" : "off", s.radius, s.intensity, s.bias, s.power, s.samples, s.maxDistance,
                        s.half ? ", half resolution" : "", s.blur ? "" : ", no blur", s.debug ? ", debug" : "");
        }

        // D3DPOOL_DEFAULT and NVAPI registrations: gone before the client resets the device.
        void ReleaseTargets()
        {
            for (Target& t : g_ao) { SafeRelease(t.surface); SafeRelease(t.texture); }
            g_aoW = g_aoH = 0;
            g_targetsFailed = false;
            g_depth.Release();
            g_reported = nullptr;
        }

        void ReleaseAll()
        {
            ReleaseTargets();
            SafeRelease(g_vs);
            SafeRelease(g_occlusion);
            SafeRelease(g_blur);
            SafeRelease(g_composite);
            g_shaderFailed = false;
        }

        bool EnsureTargets(IDirect3DDevice9* dev, UINT w, UINT h)
        {
            if (w == g_aoW && h == g_aoH) return !g_targetsFailed;
            for (Target& t : g_ao) { SafeRelease(t.surface); SafeRelease(t.texture); }
            g_aoW = w;
            g_aoH = h;
            g_targetsFailed = false;
            for (Target& t : g_ao)
                // two channels of float: occlusion and distance, which the blur and upsample compare
                if (FAILED(dev->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_G32R32F, D3DPOOL_DEFAULT, &t.texture,
                                              nullptr)) ||
                    FAILED(t.texture->GetSurfaceLevel(0, &t.surface)))
                {
                    g_targetsFailed = true;
                    wxl::LogCat("SSAO", "could not create the %ux%u occlusion targets", w, h);
                    break;
                }
            return !g_targetsFailed;
        }

        bool EnsureShaders(IDirect3DDevice9* dev)
        {
            if (g_composite) return true;
            if (g_shaderFailed) return false;

            HMODULE m = LoadLibraryA("d3dcompiler_47.dll");
            if (!m) m = LoadLibraryA("d3dcompiler_43.dll");
            const auto compile = m ? reinterpret_cast<pD3DCompile>(reinterpret_cast<void*>(GetProcAddress(m, "D3DCompile"))) : nullptr;

            auto build = [&](const char* head, const char* body, const char* profile, const DWORD** out, ID3DBlob** blob) {
                const size_t a = std::strlen(head), b = std::strlen(body);
                char* source = static_cast<char*>(std::malloc(a + b + 1));
                if (!source || !compile) { std::free(source); return false; }
                std::memcpy(source, head, a);
                std::memcpy(source + a, body, b + 1);
                ID3DBlob* error = nullptr;
                const HRESULT hr = compile(source, a + b, "ssao", nullptr, nullptr, "main", profile, 0, 0, blob, &error);
                std::free(source);
                if (FAILED(hr))
                    wxl::LogCat("SSAO", "shader failed: %s", error ? static_cast<const char*>(error->GetBufferPointer()) : "no message");
                SafeRelease(error);
                if (FAILED(hr) || !*blob) return false;
                *out = static_cast<const DWORD*>((*blob)->GetBufferPointer());
                return true;
            };

            const DWORD* code = nullptr;
            ID3DBlob* blob = nullptr;
            bool ok = build("", kVertex, "vs_3_0", &code, &blob) && SUCCEEDED(dev->CreateVertexShader(code, &g_vs));
            SafeRelease(blob);
            ok = ok && build(kCommon, kOcclusion, "ps_3_0", &code, &blob) && SUCCEEDED(dev->CreatePixelShader(code, &g_occlusion));
            SafeRelease(blob);
            ok = ok && build("", kBlur, "ps_3_0", &code, &blob) && SUCCEEDED(dev->CreatePixelShader(code, &g_blur));
            SafeRelease(blob);
            ok = ok && build(kCommon, kComposite, "ps_3_0", &code, &blob) && SUCCEEDED(dev->CreatePixelShader(code, &g_composite));
            SafeRelease(blob);

            g_shaderFailed = !ok;
            if (!ok) wxl::LogCat("SSAO", "shaders unavailable (needs shader model 3 and d3dcompiler_47.dll or _43.dll)");
            return ok;
        }

        // A quad over the whole viewport; the half-pixel shift is D3D9's texel centre rule.
        void Quad(IDirect3DDevice9* dev, float w, float h, float u0, float v0, float u1, float v1)
        {
            const float x = 1.0f / w, y = 1.0f / h;
            const float q[4][5] = {
                { -1.0f - x,  1.0f + y, 0.0f, u0, v0 }, { 1.0f - x,  1.0f + y, 0.0f, u1, v0 },
                { -1.0f - x, -1.0f + y, 0.0f, u0, v1 }, { 1.0f - x, -1.0f + y, 0.0f, u1, v1 },
            };
            dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(q[0]));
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
            for (DWORD i = 0; i < 2; ++i)
            {
                dev->SetSamplerState(i, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
                dev->SetSamplerState(i, D3DSAMP_MINFILTER, D3DTEXF_POINT);
                dev->SetSamplerState(i, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
                dev->SetSamplerState(i, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
                dev->SetSamplerState(i, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
                dev->SetSamplerState(i, D3DSAMP_SRGBTEXTURE, 0);
            }
            dev->SetStreamSourceFreq(0, 1);
            dev->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1);
            dev->SetVertexShader(g_vs);
        }

        void Render(IDirect3DDevice9* dev, const WxlWorldOpaqueDoneArgs& a)
        {
            // No saved state, no changes (wxl_d3d9_guard.hpp).
            wxl::d3d9guard::ScopedDeviceState state(dev);
            if (!state.Valid()) return;

            IDirect3DSurface9* frameRT = nullptr;
            IDirect3DSurface9* frameDS = nullptr;
            wxl::d3d9guard::QueryRenderTarget(dev, 0, frameRT);
            wxl::d3d9guard::QueryDepthStencil(dev, frameDS);
            D3DSURFACE_DESC frame{}, depth{};

            auto done = [&] {
                SafeRelease(frameRT);
                SafeRelease(frameDS);
            };
            if (!frameRT || !frameDS || FAILED(frameRT->GetDesc(&frame)) || FAILED(frameDS->GetDesc(&depth))) return done();

            auto pixel = [](float f, UINT size) {
                return static_cast<float>(static_cast<int>(std::min(std::max(f, 0.0f), 1.0f) * size + 0.5f));
            };
            const float left = pixel(a.viewLeft, frame.Width), top = pixel(a.viewTop, frame.Height);
            const float right = pixel(a.viewRight, frame.Width), bottom = pixel(a.viewBottom, frame.Height);
            const float w = right - left, h = bottom - top;
            if (w < 16.0f || h < 16.0f || a.maxZ <= a.minZ) return done();

            const UINT aoW = static_cast<UINT>(g_set.half ? w / 2 : w), aoH = static_cast<UINT>(g_set.half ? h / 2 : h);
            if (!EnsureTargets(dev, aoW, aoH)) return done();

            IDirect3DTexture9* depthTexture = g_depth.Acquire(dev, frameDS, depth);
            if (g_reported != g_depth.Method())
            {
                g_reported = g_depth.Method();
                wxl::LogCat("SSAO", "depth: %s (%ux%u, %d samples)", g_reported, depth.Width, depth.Height,
                            static_cast<int>(depth.MultiSampleType));
            }
            if (!depthTexture) return done();

            SetStates(dev);
            dev->SetDepthStencilSurface(nullptr);   // it is about to be read

            const float* m = a.projection;          // row-major, row vectors: m[row * 4 + column]
            const float scale[4] = { m[0], m[5], m[8], m[9] };
            const float z[4] = { m[10], m[14], m[11], m[15] };
            const float move[4] = { m[12], m[13], 0, 0 };
            const float range[4] = { a.minZ, 1.0f / (a.maxZ - a.minZ), a.maxZ - 0.000001f, 0 };
            const float tx = 1.0f / depth.Width, ty = 1.0f / depth.Height;
            const float rect[4] = { left * tx, top * ty, w * tx, h * ty };
            const float texel[4] = { tx, ty, static_cast<float>(depth.Width), static_cast<float>(depth.Height) };
            const float ao[4] = { g_set.radius, g_set.intensity, g_set.bias, g_set.power };
            const float limit[4] = { static_cast<float>(g_set.samples), g_set.maxDistance, g_set.maxDistance * 0.7f,
                                     std::fabs(m[0]) * w * 0.5f };
            const float aoSize[4] = { 1.0f / aoW, 1.0f / aoH, static_cast<float>(aoW), static_cast<float>(aoH) };
            const float* common[6] = { scale, z, move, range, rect, texel };
            for (UINT i = 0; i < 6; ++i) dev->SetPixelShaderConstantF(i, common[i], 1);

            // occlusion
            dev->SetTexture(1, nullptr);
            dev->SetTexture(0, depthTexture);
            bool ok = SUCCEEDED(dev->SetRenderTarget(0, g_ao[0].surface));
            if (ok)
            {
                dev->SetPixelShader(g_occlusion);
                dev->SetPixelShaderConstantF(6, ao, 1);
                dev->SetPixelShaderConstantF(7, limit, 1);
                Quad(dev, float(aoW), float(aoH), rect[0], rect[1], rect[0] + rect[2], rect[1] + rect[3]);
            }

            // blur: across, then down
            if (ok && g_set.blur)
            {
                dev->SetPixelShader(g_blur);
                for (int pass = 0; ok && pass < 2; ++pass)
                {
                    const float step[4] = { pass == 0 ? aoSize[0] : 0.0f, pass == 1 ? aoSize[1] : 0.0f, 0, 0 };
                    dev->SetTexture(0, g_ao[pass].texture);
                    ok = SUCCEEDED(dev->SetRenderTarget(0, g_ao[1 - pass].surface));
                    if (!ok) break;
                    dev->SetPixelShaderConstantF(0, step, 1);
                    Quad(dev, float(aoW), float(aoH), 0, 0, 1, 1);
                }
                dev->SetPixelShaderConstantF(0, scale, 1);
            }

            // multiply into the frame
            dev->SetTexture(0, depthTexture);
            dev->SetTexture(1, g_ao[0].texture);
            if (ok && SUCCEEDED(dev->SetRenderTarget(0, frameRT)))
            {
                D3DVIEWPORT9 world = { static_cast<DWORD>(left), static_cast<DWORD>(top), static_cast<DWORD>(w),
                                       static_cast<DWORD>(h), 0.0f, 1.0f };
                dev->SetViewport(&world);
                dev->SetPixelShader(g_composite);
                dev->SetPixelShaderConstantF(6, aoSize, 1);
                dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0x7);
                dev->SetRenderState(D3DRS_ALPHABLENDENABLE, g_set.debug ? 0 : 1);
                dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ZERO);
                dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_SRCCOLOR);
                Quad(dev, w, h, 0, 0, 1, 1);
            }

            dev->SetTexture(0, nullptr);
            // Targets are not part of a state block, and setting one resets the viewport: targets first.
            dev->SetRenderTarget(0, frameRT);
            dev->SetDepthStencilSurface(frameDS);
            state.Restore();
            done();
        }

        void OnWorldOpaqueDone(void*, const void* args)
        {
            const auto& a = *static_cast<const WxlWorldOpaqueDoneArgs*>(args);

            const uint64_t stamp = g_api->iniStamp();
            if (stamp != g_stamp)
            {
                g_stamp = stamp;
                ReadSettings();
                if (g_targetsFailed) ReleaseTargets();
                if (!g_set.enabled) ReleaseAll();
            }
            if (!g_set.enabled || (g_set.intensity <= 0.0f && !g_set.debug)) return;

            auto* dev = static_cast<IDirect3DDevice9*>(a.device);
            if (!dev || !a.projection) return;
            if (dev != g_device)
            {
                ReleaseAll();
                g_device = dev;
            }
            if (EnsureShaders(dev)) Render(dev, a);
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
