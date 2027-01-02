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

        // What OnPre did to the batch the client is about to draw, undone or completed in OnBatch.
        struct Pending
        {
            bool constantBlend = false;     // lit: the client's own draw, blended by a constant
            bool replaced = false;          // ramp: the client's draw is skipped, ours follows
            DWORD enable = 0, src = 0, dst = 0, op = 0, factor = 0;
            LookStack::Fade fade;
            bool dissolve = false;          // the client's draw is skipped; OnBatch redoes it behind a stencil mask
            float cutoff = 0.0f;
            int mapping = 0;
            float tileU = 1.0f, tileV = 1.0f;
            IDirect3DBaseTexture9* mask = nullptr;
        };
        IDirect3DPixelShader9* s_mask = nullptr;
        bool s_maskFailed = false;

        // Keeps the pixels whose (texture alpha x mask alpha) is above the cutoff. A cutoff below 0 keeps all.
        const char* const kMask =
            "sampler2D s0 : register(s0);\n"
            "sampler2D s1 : register(s1);\n"
            "float4 cD : register(c0);\n"       // cutoff, mapping, use the batch texture's alpha
            "float4 cT : register(c1);\n"       // mask tiling
            "float4 main(float2 uv : TEXCOORD0, float2 uv2 : TEXCOORD3, float2 env : TEXCOORD4) : COLOR0\n"
            "{\n"
            "    float2 m = cD.y < 0.5 ? env : (cD.y < 1.5 ? uv : uv2);\n"
            "    float a = lerp(1.0, tex2D(s0, uv).a, cD.z) * tex2D(s1, m * cT.xy).a;\n"
            "    clip(cD.x < 0.0 ? 1.0 : a - cD.x - 0.002);\n"
            "    return 1.0;\n"
            "}\n";
        Pending s_pending;

        const char* const kPixel =
            "sampler2D s0 : register(s0);\n"
            "float4 cA : register(c0);\n"      // colour A, strength
            "float4 cB : register(c1);\n"      // colour B, power
            "float4 cM : register(c2);\n"      // mode, z of the feet, 1 / height, intensity
            "float4 cR : register(c3);\n"      // gradient bottom, top, alpha reference
            "float4 main(float2 uv : TEXCOORD0, float rim : TEXCOORD1, float z : TEXCOORD2) : COLOR0\n"
            "{\n"
            "    float4 t = tex2D(s0, uv);\n"
            "    clip(t.a - cR.z);\n"
            "    float edge = pow(saturate(rim), max(cB.w, 0.1));\n"
            "    if (cM.x < 0.5) return float4(cA.rgb * cM.w * edge, cA.a);\n"                                   // edge glow, added
            "    if (cM.x < 1.5) return float4(cA.rgb, saturate(cA.a * cM.w * (0.5 + 0.5 * edge)));\n"           // shadowy
            "    if (cM.x > 3.5) return float4(cA.rgb, saturate(cA.a * cM.w));\n"          // outline
            "    if (cM.x > 2.5) {\n"                                                                              // model fade with a ramp
            "        float a = cA.a * saturate((z - cM.y) * cM.z / max(cR.x, 0.001));\n"
            "        return float4(t.rgb, t.a * lerp(1.0, a, cM.w));\n"
            "    }\n"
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
        IDirect3DVertexShader9* VertexShader(IDirect3DDevice9* dev, bool outline = false)
        {
            IDirect3DVertexDeclaration9* decl = nullptr;
            if (FAILED(dev->GetVertexDeclaration(&decl)) || !decl) return nullptr;
            D3DVERTEXELEMENT9 el[MAXD3DDECLLENGTH + 1] = {};
            UINT n = 0;
            const bool ok = SUCCEEDED(decl->GetDeclaration(el, &n));
            decl->Release();
            if (!ok) return nullptr;

            bool position = false, weights = false, indices = false, normal = false, uv = false, uv2 = false;
            BYTE weightType = 0, indexType = 0;
            std::string key;
            for (UINT i = 0; i < n && el[i].Stream != 0xFF; ++i)
            {
                key += std::to_string(el[i].Usage) + ':' + std::to_string(el[i].UsageIndex) + ':' + std::to_string(el[i].Type) + ';';
                if (el[i].Usage == D3DDECLUSAGE_TEXCOORD && el[i].UsageIndex == 1) uv2 = true;
                if (el[i].UsageIndex) continue;
                if (el[i].Usage == D3DDECLUSAGE_POSITION) position = true;
                if (el[i].Usage == D3DDECLUSAGE_BLENDWEIGHT) { weights = true; weightType = el[i].Type; }
                if (el[i].Usage == D3DDECLUSAGE_BLENDINDICES) { indices = true; indexType = el[i].Type; }
                if (el[i].Usage == D3DDECLUSAGE_NORMAL) normal = true;
                if (el[i].Usage == D3DDECLUSAGE_TEXCOORD) uv = true;
            }
            if (!position || !normal) return nullptr;

            if (outline) key += 'o';
            Shader& shader = s_vertex[key];
            if (shader.vs || shader.failed) return shader.vs;

            const bool skinned = weights && indices;
            std::string h = "float4 gBones[225] : register(c31);\nfloat4 gProj[4] : register(c2);\nfloat4 gOutline : register(c6);\nstruct VIn { float4 pos : POSITION; float4 n : NORMAL;";
            if (skinned) h += " float4 w : BLENDWEIGHT; float4 idx : BLENDINDICES;";
            if (uv) h += " float4 uv : TEXCOORD0;";
            if (uv2) h += " float4 uv2 : TEXCOORD1;";
            h += " };\nstruct VOut { float4 pos : POSITION; float2 uv : TEXCOORD0; float rim : TEXCOORD1; float z : TEXCOORD2; float2 uv2 : TEXCOORD3; float2 env : TEXCOORD4; };\n"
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
            if (outline)      // push each vertex outward on screen by gOutline (clip units per axis)
                h += " { float4 d = float4(normalize(vn), 0.0); float2 s = float2(dot(d, gProj[0]), dot(d, gProj[1]));\n"
                     "   s *= rsqrt(max(dot(s, s), 0.000001)); o.pos.xy += s * gOutline.xy * o.pos.w; }\n";
            h += uv ? " o.uv = i.uv.xy;\n" : " o.uv = 0.0;\n";
            h += uv2 ? " o.uv2 = i.uv2.xy;\n" : " o.uv2 = o.uv;\n";
            h += " { float3 en = normalize(vn); o.env = float2(en.x, -en.y) * 0.5 + 0.5; }\n";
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

        IDirect3DPixelShader9* MaskShader(IDirect3DDevice9* dev)
        {
            if (s_mask || s_maskFailed) return s_mask;
            if (ID3DBlob* code = Compile(kMask, "ps_2_0"))
            {
                dev->CreatePixelShader(static_cast<const DWORD*>(code->GetBufferPointer()), &s_mask);
                code->Release();
            }
            s_maskFailed = !s_mask;
            return s_mask;
        }

        bool HasStencil(IDirect3DDevice9* dev)
        {
            IDirect3DSurface9* depth = nullptr;
            if (FAILED(dev->GetDepthStencilSurface(&depth)) || !depth) return false;
            D3DSURFACE_DESC desc = {};
            depth->GetDesc(&desc);
            depth->Release();
            const bool ok = desc.Format == D3DFMT_D24S8 || desc.Format == D3DFMT_D24X4S4 || desc.Format == D3DFMT_D24FS8 ||
                            desc.Format == D3DFMT_D15S1 || desc.Format == static_cast<D3DFORMAT>(MAKEFOURCC('I', 'N', 'T', 'Z'));
            static bool told = false;
            if (!ok && !told) { told = true; wxl::LogCat("SPELLFX", "dissolve needs a stencil buffer; depth format %d has none", static_cast<int>(desc.Format)); }
            return ok;
        }

        // Restores the stencil states on leaving the batch, however it is left.
        struct StencilScope
        {
            static constexpr D3DRENDERSTATETYPE kStates[9] = { D3DRS_STENCILENABLE, D3DRS_STENCILFUNC, D3DRS_STENCILREF, D3DRS_STENCILMASK,
                D3DRS_STENCILWRITEMASK, D3DRS_STENCILPASS, D3DRS_STENCILFAIL, D3DRS_STENCILZFAIL, D3DRS_TWOSIDEDSTENCILMODE };
            IDirect3DDevice9* dev = nullptr;
            DWORD saved[9] = {};
            void Take(IDirect3DDevice9* d) { dev = d; for (int i = 0; i < 9; ++i) dev->GetRenderState(kStates[i], &saved[i]); }
            ~StencilScope() { if (dev) for (int i = 0; i < 9; ++i) dev->SetRenderState(kStates[i], saved[i]); }
        };
        constexpr D3DRENDERSTATETYPE StencilScope::kStates[9];

        // The skipped batch, drawn by the client's own shaders where the mask keeps it. Leaves the stencil test on for the looks.
        void DrawDissolved(IDirect3DDevice9* dev, const wxl::events::M2BatchDrawArgs& a, const Pending& p, StencilScope& stencil)
        {
            IDirect3DVertexShader9* vs = VertexShader(dev);
            IDirect3DPixelShader9* ps = MaskShader(dev);
            IDirect3DVertexShader9* oldVs = nullptr;
            IDirect3DPixelShader9* oldPs = nullptr;
            dev->GetVertexShader(&oldVs);
            dev->GetPixelShader(&oldPs);

            static const D3DRENDERSTATETYPE kStates[] = { D3DRS_ALPHABLENDENABLE, D3DRS_ALPHATESTENABLE, D3DRS_ZWRITEENABLE, D3DRS_COLORWRITEENABLE };
            DWORD saved[4] = {};
            for (int i = 0; i < 4; ++i) dev->GetRenderState(kStates[i], &saved[i]);
            float constants[2][4] = {};
            dev->GetPixelShaderConstantF(0, &constants[0][0], 2);

            IDirect3DBaseTexture9* oldTexture = nullptr;
            dev->GetTexture(1, &oldTexture);
            static const D3DSAMPLERSTATETYPE kSampler[] = { D3DSAMP_ADDRESSU, D3DSAMP_ADDRESSV, D3DSAMP_MINFILTER, D3DSAMP_MAGFILTER, D3DSAMP_MIPFILTER };
            static const DWORD kValue[] = { D3DTADDRESS_WRAP, D3DTADDRESS_WRAP, D3DTEXF_LINEAR, D3DTEXF_LINEAR, D3DTEXF_LINEAR };
            DWORD oldSampler[5] = {};
            for (int i = 0; i < 5; ++i) { dev->GetSamplerState(1, kSampler[i], &oldSampler[i]); dev->SetSamplerState(1, kSampler[i], kValue[i]); }

            stencil.Take(dev);
            dev->SetRenderState(D3DRS_STENCILENABLE, TRUE);
            dev->SetRenderState(D3DRS_TWOSIDEDSTENCILMODE, FALSE);
            dev->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_ALWAYS);
            dev->SetRenderState(D3DRS_STENCILMASK, 0xFF);
            dev->SetRenderState(D3DRS_STENCILWRITEMASK, 0xFF);
            dev->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_REPLACE);
            dev->SetRenderState(D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP);
            dev->SetRenderState(D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP);

            if (vs && ps)
            {
                dev->SetVertexShader(vs);
                dev->SetPixelShader(ps);
                dev->SetTexture(1, p.mask);
                dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
                dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
                dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
                dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0);

                // an opaque batch's texture alpha is not opacity: it counts only when the client alpha-tests it
                float c[2][4] = { { -1.0f, static_cast<float>(p.mapping), saved[1] ? 1.0f : 0.0f, 0.0f }, { p.tileU, p.tileV, 0.0f, 0.0f } };
                for (int pass = 0; pass < 2; ++pass)        // 0 over the whole batch, then 1 where it stays
                {
                    c[0][0] = pass ? p.cutoff : -1.0f;
                    dev->SetPixelShaderConstantF(0, &c[0][0], 2);
                    dev->SetRenderState(D3DRS_STENCILREF, pass);
                    dev->DrawIndexedPrimitive(static_cast<D3DPRIMITIVETYPE>(a.primType), a.baseVertex, a.minIndex, a.numVerts, a.startIndex, a.primCount);
                }
            }

            // the client's state back, then its own draw
            for (int i = 0; i < 4; ++i) dev->SetRenderState(kStates[i], saved[i]);
            for (int i = 0; i < 5; ++i) dev->SetSamplerState(1, kSampler[i], oldSampler[i]);
            dev->SetTexture(1, oldTexture);
            dev->SetPixelShaderConstantF(0, &constants[0][0], 2);
            dev->SetVertexShader(oldVs);
            dev->SetPixelShader(oldPs);

            dev->SetRenderState(D3DRS_STENCILFUNC, (vs && ps) ? D3DCMP_EQUAL : D3DCMP_ALWAYS);
            dev->SetRenderState(D3DRS_STENCILREF, 1);
            dev->SetRenderState(D3DRS_STENCILWRITEMASK, 0);
            dev->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_KEEP);
            dev->DrawIndexedPrimitive(static_cast<D3DPRIMITIVETYPE>(a.primType), a.baseVertex, a.minIndex, a.numVerts, a.startIndex, a.primCount);

            if (oldTexture) oldTexture->Release();
            if (oldVs) oldVs->Release();
            if (oldPs) oldPs->Release();
        }

        // Before the client draws a batch: dissolving and fading happen here.
        void OnPre(void*, const void* raw)
        {
            s_pending = Pending();
            if (s_units.empty()) return;
            const auto& a = *static_cast<const wxl::events::M2BatchDrawPreArgs*>(raw);
            auto unit = s_units.find(RootOf(a.model));
            if (unit == s_units.end() || !a.device || !a.skip) return;
            IDirect3DDevice9* dev = static_cast<IDirect3DDevice9*>(a.device);

            const Unit& u = unit->second;
            const uint32_t partBit = PartOf(a.model, u.root, u.mounted, &ModelLink, &HeldAt);

            // dissolve: every batch, blended ones too, since it only limits where the client's draw lands
            float cutoff = 0.0f;
            if (const Look* look = s_stack.Dissolve(u.guid, partBit, GetTickCount(), &cutoff))
            {
                IDirect3DVertexShader9* old = nullptr;
                if (FAILED(dev->GetVertexShader(&old)) || !old) return;
                old->Release();
                void* mask = MaskTexture(look->texture.c_str());
                if (mask && HasStencil(dev) && VertexShader(dev) && MaskShader(dev))
                {
                    s_pending.dissolve = true;
                    s_pending.cutoff = cutoff;
                    s_pending.mapping = look->mapping;
                    s_pending.tileU = look->tileU;
                    s_pending.tileV = look->tileV;
                    s_pending.mask = static_cast<IDirect3DBaseTexture9*>(mask);
                    *a.skip = true;
                    return;
                }
            }

            // blended batches keep their own blending (an additive card would turn solid or vanish)
            DWORD blending = FALSE;
            dev->GetRenderState(D3DRS_ALPHABLENDENABLE, &blending);
            if (blending) return;

            const LookStack::Fade fade = s_stack.ModelFade(u.guid, partBit, GetTickCount());
            if (fade.strength <= 0.0f) return;

            if (fade.ramp > 0.0f)
            {
                // only skip the client's draw when ours can follow
                IDirect3DVertexShader9* old = nullptr;
                if (FAILED(dev->GetVertexShader(&old)) || !old) return;
                old->Release();
                if (!VertexShader(dev) || !PixelShader(dev)) return;
                s_pending.replaced = true;
                s_pending.fade = fade;
                *a.skip = true;
                return;
            }

            dev->GetRenderState(D3DRS_ALPHABLENDENABLE, &s_pending.enable);
            dev->GetRenderState(D3DRS_SRCBLEND, &s_pending.src);
            dev->GetRenderState(D3DRS_DESTBLEND, &s_pending.dst);
            dev->GetRenderState(D3DRS_BLENDOP, &s_pending.op);
            dev->GetRenderState(D3DRS_BLENDFACTOR, &s_pending.factor);
            const float left = 1.0f + (fade.alpha - 1.0f) * fade.strength;
            const int level = static_cast<int>(left * 255.0f + 0.5f);
            const DWORD v = static_cast<DWORD>(level < 0 ? 0 : (level > 255 ? 255 : level));
            dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
            dev->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
            dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_BLENDFACTOR);
            dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVBLENDFACTOR);
            dev->SetRenderState(D3DRS_BLENDFACTOR, D3DCOLOR_ARGB(v, v, v, v));
            s_pending.constantBlend = true;
        }

        uint32_t batchOf(const Unit& u, const void* model) { return PartOf(model, u.root, u.mounted, &ModelLink, &HeldAt); }

        // Outlines: the batch again, grown outward, back faces only, so only the rim beyond the model shows.
        void DrawOutlines(IDirect3DDevice9* dev, const wxl::events::M2BatchDrawArgs& a, const Unit& u, uint32_t partBit,
                          IDirect3DVertexShader9* clientVs, IDirect3DPixelShader9* clientPs)
        {
            const uint32_t now = GetTickCount();
            bool any = false;
            for (const ActiveLook& active : s_stack.All())
                any = any || (active.unit == u.guid && active.look.type == 9 && (!active.look.parts || (active.look.parts & partBit)));
            if (!any) return;

            DWORD cull = D3DCULL_NONE;
            dev->GetRenderState(D3DRS_CULLMODE, &cull);
            if (cull == D3DCULL_NONE) return;          // two-sided cards would cover themselves

            IDirect3DVertexShader9* vs = VertexShader(dev, true);
            IDirect3DPixelShader9* ps = PixelShader(dev);
            D3DVIEWPORT9 view = {};
            if (!vs || !ps || FAILED(dev->GetViewport(&view)) || !view.Width || !view.Height) return;

            static const D3DRENDERSTATETYPE kStates[] = { D3DRS_ALPHABLENDENABLE, D3DRS_ALPHATESTENABLE, D3DRS_SRCBLEND, D3DRS_DESTBLEND,
                                                          D3DRS_BLENDOP, D3DRS_CULLMODE };
            DWORD saved[6] = {};
            for (int i = 0; i < 6; ++i) dev->GetRenderState(kStates[i], &saved[i]);
            float oldC6[4] = {}, constants[4][4] = {};
            dev->GetVertexShaderConstantF(6, oldC6, 1);
            dev->GetPixelShaderConstantF(0, &constants[0][0], 4);
            DWORD alphaRef = 0;
            dev->GetRenderState(D3DRS_ALPHAREF, &alphaRef);

            dev->SetVertexShader(vs);
            dev->SetPixelShader(ps);
            dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
            dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
            dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
            dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
            dev->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
            dev->SetRenderState(D3DRS_CULLMODE, cull == D3DCULL_CW ? D3DCULL_CCW : D3DCULL_CW);

            for (const ActiveLook& active : s_stack.All())
            {
                const Look& look = active.look;
                if (active.unit != u.guid || look.type != 9 || (look.parts && !(look.parts & partBit))) continue;
                const float strength = LookStack::Strength(active, now);
                if (strength <= 0.0f) continue;

                const float width[4] = { 2.0f * look.radius / view.Width, 2.0f * look.radius / view.Height, 0.0f, 0.0f };
                float c[4][4] = {};
                Color(look.colorA, c[0]);
                c[0][3] = strength;
                c[2][0] = 4.0f; c[2][3] = look.intensity;
                c[3][2] = saved[1] ? (alphaRef & 0xFF) / 255.0f : 0.0f;
                dev->SetVertexShaderConstantF(6, width, 1);
                dev->SetPixelShaderConstantF(0, &c[0][0], 4);
                dev->DrawIndexedPrimitive(static_cast<D3DPRIMITIVETYPE>(a.primType), a.baseVertex, a.minIndex, a.numVerts, a.startIndex, a.primCount);
            }

            for (int i = 0; i < 6; ++i) dev->SetRenderState(kStates[i], saved[i]);
            dev->SetVertexShaderConstantF(6, oldC6, 1);
            dev->SetPixelShaderConstantF(0, &constants[0][0], 4);
            dev->SetVertexShader(clientVs);
            dev->SetPixelShader(clientPs);
        }

        void OnBatch(void*, const void* raw)
        {
            const Pending pending = s_pending;
            s_pending = Pending();
            if (s_units.empty()) return;
            const auto& a = *static_cast<const wxl::events::M2BatchDrawArgs*>(raw);
            auto unit = s_units.find(RootOf(a.model));
            if (unit == s_units.end()) return;

            IDirect3DDevice9* dev = static_cast<IDirect3DDevice9*>(a.device);

            if (pending.constantBlend)
            {
                dev->SetRenderState(D3DRS_ALPHABLENDENABLE, pending.enable);
                dev->SetRenderState(D3DRS_SRCBLEND, pending.src);
                dev->SetRenderState(D3DRS_DESTBLEND, pending.dst);
                dev->SetRenderState(D3DRS_BLENDOP, pending.op);
                dev->SetRenderState(D3DRS_BLENDFACTOR, pending.factor);
            }

            StencilScope stencil;
            if (pending.dissolve) DrawDissolved(dev, a, pending, stencil);     // the looks below stay out of its holes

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

                if (pending.replaced)
                {
                    // the model itself, unlit, with the client's depth write and no bias
                    float c[4][4] = {};
                    c[0][3] = pending.fade.alpha;
                    c[2][0] = 3.0f; c[2][1] = u.zMin; c[2][2] = inverse; c[2][3] = pending.fade.strength;
                    c[3][0] = pending.fade.ramp; c[3][2] = tested ? (alphaRef & 0xFF) / 255.0f : 0.0f;
                    dev->SetPixelShaderConstantF(0, &c[0][0], 4);
                    dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
                    dev->SetRenderState(D3DRS_ZWRITEENABLE, saved[6]);
                    dev->SetRenderState(D3DRS_DEPTHBIAS, saved[8]);
                    dev->SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, saved[9]);
                    dev->DrawIndexedPrimitive(static_cast<D3DPRIMITIVETYPE>(a.primType), a.baseVertex, a.minIndex, a.numVerts, a.startIndex, a.primCount);
                    dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
                    dev->SetRenderState(D3DRS_DEPTHBIAS, biasBits);
                    dev->SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, slopeBits);
                }

                for (const ActiveLook& active : s_stack.All())
                {
                    if (active.look.type == 101 || active.look.type == 11 || active.look.type == 9) continue;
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

            if (!pending.dissolve) DrawOutlines(dev, a, unit->second, batchOf(unit->second, a.model), oldVs, oldPs);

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
            if (s_mask) s_mask->Release();
            s_mask = nullptr;
            s_maskFailed = false;
        }
    }

    void Init()
    {
        static bool done = false;
        if (done) return;
        done = true;
        wxl::events::Subscribe(wxl::events::Event::OnHandItemAttached, &OnHandItem, nullptr);
    }

    uint32_t Now() { return GetTickCount(); }

    uint32_t Add(uint64_t unit, const Look& look, bool once)
    {
        if (!s_subscribed)
        {
            s_subscribed = true;
            wxl::events::Subscribe(wxl::events::Event::OnM2BatchDrawPre, &OnPre, nullptr);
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
