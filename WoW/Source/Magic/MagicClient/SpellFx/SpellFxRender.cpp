// The device work follows WXLModules/Ghost (bone palette at c31, projection at c2..c5, the client's own M2 layout).
// Each look is one more pass over a batch the client just drew, so lighting and texture animation of the model stay as they are.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d9.h>
#include <d3dcompiler.h>

#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxRender.h"

#include "Engine/Source/WXL/Event.h"
#include "Engine/Source/WXL/Log.h"

#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace spellfx::render
{
    namespace
    {
        struct Unit { const void* root; uint64_t guid; bool mounted; float zMin, zMax; };
        struct HandItem { const void* wearer; uint32_t slot; uint32_t link; };

        std::vector<HandItem> s_hands;
        struct Shader { IDirect3DVertexShader9* vs = nullptr; bool failed = false; };

        LookStack s_stack;
        std::unordered_map<const void*, Unit> s_units;          // by root model, rebuilt every frame
        std::unordered_map<std::string, Shader> s_vertex;
        IDirect3DPixelShader9* s_pixel = nullptr;
        bool s_pixelFailed = false;
        bool s_subscribed = false;

        const char* const kPixel =
            "sampler2D s0 : register(s0);\n"
            "float4 cA : register(c0);\n"      // colour A, strength
            "float4 cB : register(c1);\n"      // colour B, power
            "float4 cM : register(c2);\n"      // mode, z of the feet, 1 / height, intensity
            "float4 cR : register(c3);\n"      // gradient bottom, top, alpha reference
            "float4 main(float2 uv : TEXCOORD0, float rim : TEXCOORD1, float z : TEXCOORD2) : COLOR0\n"
            "{\n"
            "    clip(tex2D(s0, uv).a - cR.z);\n"
            "    float edge = pow(saturate(rim), max(cB.w, 0.1));\n"
            "    if (cM.x < 0.5) return float4(cA.rgb * cM.w * edge, cA.a);\n"                                   // edge glow, added
            "    if (cM.x < 1.5) return float4(cA.rgb, saturate(cA.a * cM.w * (0.5 + 0.5 * edge)));\n"           // shadowy
            "    float h = saturate(((z - cM.y) * cM.z - cR.x) / max(cR.y - cR.x, 0.001));\n"                    // gradient
            "    return float4(lerp(cA.rgb, cB.rgb, h), saturate(cA.a * cM.w));\n"
            "}\n";

        ID3DBlob* Compile(const std::string& hlsl, const char* profile)
        {
            using Fn = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
            static Fn compile = [] {
                HMODULE m = LoadLibraryA("d3dcompiler_47.dll");
                if (!m) m = LoadLibraryA("d3dcompiler_43.dll");
                return m ? reinterpret_cast<Fn>(GetProcAddress(m, "D3DCompile")) : nullptr;
            }();
            if (!compile) return nullptr;

            ID3DBlob* code = nullptr;
            ID3DBlob* error = nullptr;
            const HRESULT hr = compile(hlsl.data(), hlsl.size(), "spellfx", nullptr, nullptr, "main", profile, 0, 0, &code, &error);
            if (FAILED(hr)) wxl::LogCat("SPELLFX", "shader did not compile: %s", error ? static_cast<const char*>(error->GetBufferPointer()) : "no message");
            if (error) error->Release();
            return SUCCEEDED(hr) ? code : nullptr;
        }

        // The vertex shader for the bound declaration: skinning as the client does it.
        IDirect3DVertexShader9* VertexShader(IDirect3DDevice9* dev)
        {
            IDirect3DVertexDeclaration9* decl = nullptr;
            if (FAILED(dev->GetVertexDeclaration(&decl)) || !decl) return nullptr;
            D3DVERTEXELEMENT9 el[MAXD3DDECLLENGTH + 1] = {};
            UINT n = 0;
            const bool ok = SUCCEEDED(decl->GetDeclaration(el, &n));
            decl->Release();
            if (!ok) return nullptr;

            bool position = false, weights = false, indices = false, normal = false, uv = false;
            BYTE weightType = 0, indexType = 0;
            std::string key;
            for (UINT i = 0; i < n && el[i].Stream != 0xFF; ++i)
            {
                key += std::to_string(el[i].Usage) + ':' + std::to_string(el[i].UsageIndex) + ':' + std::to_string(el[i].Type) + ';';
                if (el[i].UsageIndex) continue;
                if (el[i].Usage == D3DDECLUSAGE_POSITION) position = true;
                if (el[i].Usage == D3DDECLUSAGE_BLENDWEIGHT) { weights = true; weightType = el[i].Type; }
                if (el[i].Usage == D3DDECLUSAGE_BLENDINDICES) { indices = true; indexType = el[i].Type; }
                if (el[i].Usage == D3DDECLUSAGE_NORMAL) normal = true;
                if (el[i].Usage == D3DDECLUSAGE_TEXCOORD) uv = true;
            }
            if (!position || !normal) return nullptr;

            Shader& shader = s_vertex[key];
            if (shader.vs || shader.failed) return shader.vs;

            const bool skinned = weights && indices;
            std::string h = "float4 gBones[225] : register(c31);\nfloat4 gProj[4] : register(c2);\nstruct VIn { float4 pos : POSITION; float4 n : NORMAL;";
            if (skinned) h += " float4 w : BLENDWEIGHT; float4 idx : BLENDINDICES;";
            if (uv) h += " float4 uv : TEXCOORD0;";
            h += " };\nstruct VOut { float4 pos : POSITION; float2 uv : TEXCOORD0; float rim : TEXCOORD1; float z : TEXCOORD2; };\n"
                 "VOut main(VIn i)\n{\n VOut o;\n float4 p = float4(i.pos.xyz, 1.0);\n float3 vp = 0.0, vn = 0.0;\n";
            if (skinned)
            {
                h += weightType == D3DDECLTYPE_D3DCOLOR ? " float4 w = i.w.zyxw;\n" : (weightType == D3DDECLTYPE_UBYTE4 ? " float4 w = i.w / 255.0;\n" : " float4 w = i.w;\n");
                h += indexType == D3DDECLTYPE_D3DCOLOR ? " float4 ix = floor(i.idx.zyxw * 255.0 + 0.5);\n" : " float4 ix = floor(i.idx + 0.5);\n";
                for (const char c : { 'x', 'y', 'z', 'w' })
                {
                    const std::string s(1, c);
                    h += " { int b = (int)(ix." + s + ") * 3;\n  float4 r0 = gBones[b], r1 = gBones[b + 1], r2 = gBones[b + 2];\n"
                         "  vp += w." + s + " * float3(dot(p, r0), dot(p, r1), dot(p, r2));\n"
                         "  vn += w." + s + " * float3(dot(i.n.xyz, r0.xyz), dot(i.n.xyz, r1.xyz), dot(i.n.xyz, r2.xyz)); }\n";
                }
            }
            else
            {
                h += " vp = float3(dot(p, gBones[0]), dot(p, gBones[1]), dot(p, gBones[2]));\n"
                     " vn = float3(dot(i.n.xyz, gBones[0].xyz), dot(i.n.xyz, gBones[1].xyz), dot(i.n.xyz, gBones[2].xyz));\n";
            }
            h += " float4 v = float4(vp, 1.0);\n o.pos = float4(dot(v, gProj[0]), dot(v, gProj[1]), dot(v, gProj[2]), dot(v, gProj[3]));\n";
            h += uv ? " o.uv = i.uv.xy;\n" : " o.uv = 0.0;\n";
            h += " o.rim = 1.0 - abs(dot(normalize(vn), normalize(-vp)));\n o.z = i.pos.z;\n return o;\n}\n";

            if (ID3DBlob* code = Compile(h, "vs_2_0"))
            {
                dev->CreateVertexShader(static_cast<const DWORD*>(code->GetBufferPointer()), &shader.vs);
                code->Release();
            }
            shader.failed = !shader.vs;
            return shader.vs;
        }

        IDirect3DPixelShader9* PixelShader(IDirect3DDevice9* dev)
        {
            if (s_pixel || s_pixelFailed) return s_pixel;
            if (ID3DBlob* code = Compile(kPixel, "ps_2_0"))
            {
                dev->CreatePixelShader(static_cast<const DWORD*>(code->GetBufferPointer()), &s_pixel);
                code->Release();
            }
            s_pixelFailed = !s_pixel;
            return s_pixel;
        }

        void Color(uint32_t rgb, float* out)
        {
            out[0] = ((rgb >> 16) & 0xFF) / 255.0f;
            out[1] = ((rgb >> 8) & 0xFF) / 255.0f;
            out[2] = (rgb & 0xFF) / 255.0f;
        }

        void OnHandItem(void*, const void* raw)
        {
            const auto& a = *static_cast<const wxl::events::HandItemAttachedArgs*>(raw);
            if (!a.model) return;
            for (size_t i = 0; i < s_hands.size(); ++i)
                if (s_hands[i].wearer == a.model && s_hands[i].slot == a.invSlot) { s_hands.erase(s_hands.begin() + i); break; }
            if (a.removed || a.attachLink < 0) return;
            if (s_hands.size() >= 512) s_hands.erase(s_hands.begin(), s_hands.begin() + 128);    // the oldest: wearers that are gone
            s_hands.push_back({ a.model, a.invSlot, static_cast<uint32_t>(a.attachLink) });
        }

        uint32_t HeldAt(const void* wearer, uint32_t attachId)
        {
            for (const HandItem& h : s_hands)
                if (h.wearer == wearer && h.link == attachId) return PartOfSlot(h.slot, h.link);
            return 0;
        }

        void OnBatch(void*, const void* raw)
        {
            if (s_units.empty()) return;
            const auto& a = *static_cast<const wxl::events::M2BatchDrawArgs*>(raw);
            auto unit = s_units.find(RootOf(a.model));
            if (unit == s_units.end()) return;

            IDirect3DDevice9* dev = static_cast<IDirect3DDevice9*>(a.device);

            // only solid and alpha-tested batches: blended ones are mostly spell models and particles-like cards
            DWORD blending = FALSE;
            dev->GetRenderState(D3DRS_ALPHABLENDENABLE, &blending);
            if (blending) return;

            IDirect3DVertexShader9* oldVs = nullptr;
            if (FAILED(dev->GetVertexShader(&oldVs)) || !oldVs) return;     // not the client's shader path
            IDirect3DPixelShader9* oldPs = nullptr;
            dev->GetPixelShader(&oldPs);

            IDirect3DVertexShader9* vs = VertexShader(dev);
            IDirect3DPixelShader9* ps = PixelShader(dev);
            if (vs && ps)
            {
                static const D3DRENDERSTATETYPE kStates[] = {
                    D3DRS_ALPHABLENDENABLE, D3DRS_ALPHATESTENABLE, D3DRS_SRCBLEND, D3DRS_DESTBLEND, D3DRS_BLENDOP,
                    D3DRS_SEPARATEALPHABLENDENABLE, D3DRS_ZWRITEENABLE, D3DRS_ZFUNC, D3DRS_DEPTHBIAS, D3DRS_SLOPESCALEDEPTHBIAS };
                constexpr int kCount = sizeof(kStates) / sizeof(kStates[0]);
                DWORD saved[kCount] = {};
                for (int i = 0; i < kCount; ++i) dev->GetRenderState(kStates[i], &saved[i]);
                float constants[4][4] = {};
                dev->GetPixelShaderConstantF(0, &constants[0][0], 4);

                const DWORD zFunc = saved[7], tested = saved[1];
                DWORD alphaRef = 0;
                dev->GetRenderState(D3DRS_ALPHAREF, &alphaRef);

                // the same triangles again: no depth write, and a small bias toward the viewer
                const bool reversed = zFunc == D3DCMP_GREATER || zFunc == D3DCMP_GREATEREQUAL;
                const float bias = reversed ? 1.0e-5f : -1.0e-5f, slope = reversed ? 1.0f : -1.0f;
                DWORD biasBits, slopeBits;
                std::memcpy(&biasBits, &bias, 4);
                std::memcpy(&slopeBits, &slope, 4);

                dev->SetVertexShader(vs);
                dev->SetPixelShader(ps);
                dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
                dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
                dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
                dev->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
                dev->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
                dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
                dev->SetRenderState(D3DRS_DEPTHBIAS, biasBits);
                dev->SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, slopeBits);

                const Unit& u = unit->second;
                const float inverse = u.zMax > u.zMin ? 1.0f / (u.zMax - u.zMin) : 0.0f;
                const uint32_t now = GetTickCount();
                const uint32_t batchPart = PartOf(a.model, u.root, u.mounted, &ModelLink, &HeldAt);

                for (const ActiveLook& active : s_stack.All())
                {
                    if (active.unit != u.guid) continue;
                    if (active.look.parts && !(active.look.parts & batchPart)) continue;
                    const float strength = LookStack::Strength(active, now);
                    if (strength <= 0.0f) continue;

                    const Look& look = active.look;
                    const float mode = look.type == 12 ? 0.0f : (look.type == 7 ? 1.0f : 2.0f);
                    float c[4][4] = {};
                    Color(look.colorA, c[0]);
                    c[0][3] = strength;
                    Color(look.colorB, c[1]);
                    c[1][3] = look.power;
                    c[2][0] = mode; c[2][1] = u.zMin; c[2][2] = inverse; c[2][3] = look.intensity;
                    c[3][0] = look.bottom; c[3][1] = look.top; c[3][2] = tested ? (alphaRef & 0xFF) / 255.0f : 0.0f;
                    dev->SetPixelShaderConstantF(0, &c[0][0], 4);
                    dev->SetRenderState(D3DRS_DESTBLEND, look.type == 12 ? D3DBLEND_ONE : D3DBLEND_INVSRCALPHA);
                    dev->DrawIndexedPrimitive(static_cast<D3DPRIMITIVETYPE>(a.primType), a.baseVertex, a.minIndex, a.numVerts, a.startIndex, a.primCount);
                }

                // the client caches its device state: put back exactly what was there
                for (int i = 0; i < kCount; ++i) dev->SetRenderState(kStates[i], saved[i]);
                dev->SetPixelShaderConstantF(0, &constants[0][0], 4);
                dev->SetVertexShader(oldVs);
                dev->SetPixelShader(oldPs);
            }

            if (oldVs) oldVs->Release();
            if (oldPs) oldPs->Release();
        }

        void OnFrameEnd(void*, const void*)
        {
            s_stack.Expire(GetTickCount());
            s_units.clear();
            for (const ActiveLook& a : s_stack.All())
            {
                Unit u{ nullptr, a.unit, false, 0.0f, 0.0f };
                if (UnitModel(a.unit, &u.root, &u.mounted, &u.zMin, &u.zMax)) s_units[u.root] = u;
            }
        }

        void OnDeviceLost(void*, const void*)
        {
            for (auto& kv : s_vertex) if (kv.second.vs) kv.second.vs->Release();
            s_vertex.clear();
            if (s_pixel) s_pixel->Release();
            s_pixel = nullptr;
            s_pixelFailed = false;
        }
    }

    void Init()
    {
        static bool done = false;
        if (done) return;
        done = true;
        wxl::events::Subscribe(wxl::events::Event::OnHandItemAttached, &OnHandItem, nullptr);
    }

    uint32_t Add(uint64_t unit, const Look& look, bool once)
    {
        if (!s_subscribed)
        {
            s_subscribed = true;
            wxl::events::Subscribe(wxl::events::Event::OnM2BatchDraw, &OnBatch, nullptr);
            wxl::events::Subscribe(wxl::events::Event::OnEndScene, &OnFrameEnd, nullptr);
            wxl::events::Subscribe(wxl::events::Event::OnDeviceLost, &OnDeviceLost, nullptr);
        }
        return s_stack.Add(unit, look, GetTickCount(), once);
    }

    void Remove(uint32_t handle) { s_stack.Remove(handle, GetTickCount()); }

    void Clear()
    {
        s_stack.Clear();
        s_units.clear();
    }
}
