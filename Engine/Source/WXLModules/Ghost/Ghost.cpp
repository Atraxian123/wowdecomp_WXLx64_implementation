// wxl-ghost: draws the units the ghost effects are on (VisualEffectsExtra.csv, SpellVisualExtra.csv) as translucent, monochrome shells with an
// unlit sheen on the edges, fading out toward the bottom of each model.
// A render script: it owns its shaders and logic and draws with the client's own device; it never touches an offset or installs a hook.
// Copyright (C) 2026 WarcraftXL
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program. If not, see <https://www.gnu.org/licenses/>.
//
// How it draws. The core says which units have an effect (ghostStates: the root model of each, with the look; a unit that is handing over from
// one effect to another has two entries, each with the share it has of the unit). For every model batch of such a unit the core's device raises
// OnM2BatchDrawPre before its own draw, and OnM2BatchDraw after it with the same parameters and the buffers still bound; there the module draws
// the batch as a ghost layer. Each effect says which way (KeepModel column of VisualEffectsExtra.csv, WxlGhostState::keepModel). With 1 the client's
// own draw is left alone and the layer is blended OVER it: where the effect is faded (the ramp from the bottom, the fade in and out, a hand-over
// to another effect) the unit's normal look shows through, and the effect grows out of it. With 0 the module stops the client's draw and the
// layer replaces it, so what is faded is see-through. A unit whose layers disagree (a hand-over between the two kinds) has the client's draw
// stopped while any of its layers replaces it.
// KeepModel 3 is 1 plus the model underneath following the effect: the module also stops the client's draw and draws the batch itself, unlit, with
// the same opacity and ramp the effect has, as far as the effect has faded in (opacity = 1 - sum of weight * (1 - alpha * ramp)), so it eases in
// when the effect starts and back to the normal look when it ends. The effect is then blended over it as with 1.
// Each layer is blended the way the client blends the batch (BlendModes=1): an additive batch is added, so its black stays see-through; an alpha batch
// keeps its texture alpha; one the client multiplies (a shadow, a decal) is left to the client.
// The layer is drawn:
//   * its own vertex shader, which repeats what the client's does for M2 models (the bone palette from c31, the projection from c2..c5, see
//     ShaderEffect.cpp) and also gives the pixel shader the view-space normal (for the sheen) and the height of the vertex in its model (for
//     the fade toward the bottom). It is built from the vertex declaration that is bound, so it takes the vertex format as the client set it.
//   * its own pixel shader: the batch's texture as grayscale, tinted, the sheen added unlit on what faces away from the camera, alpha ramped.
//   * a depth-only pass first, so a batch shows one layer even where the model folds over itself (the batches of a model are still drawn in the
//     order the client draws them: one that is drawn before the one in front of it blends under it).
// Environment textures (OverlayTexture of VisualEffectsExtra.csv): the effect does not add a texture, it takes the place of the model's own environment maps. The
// core names the texture units of each batch that are environment-mapped (ghostBatchEnvUnits, read off the batch's shader id). On such a unit the effect's
// texture is read by the direction the surface faces (the view-space normal, as a sphere map is) and moved by the scroll offsets: in the layers, a unit 0
// environment map is the batch's texture (grayscale and tint as always, at the intensity), a unit 1 one is added to the layer's color; in the model underneath
// (KeepModel 3), the unit 0 one is its texture; and in the client's own draw (KeepModel 1, TextureMode 1) the texture on that stage is the
// effect's for the draw, the scroll put on its texture matrix, everything put back after it. A batch with no environment map is left as it is.
// Everything the draw changes is put back from a state block. If the client is not drawing M2 models with its vertex shaders, or anything
// the module needs cannot be made, it does nothing and the models draw as they always did.

#include "wxl_d3d9_guard.hpp"
#include "wxl_module.hpp"

#include <windows.h>
#include <d3d9.h>
#include <d3dcompiler.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace wxl::ghost
{
    namespace ev = wxl::events;

    namespace
    {
        const char* const kSection = "Ghost";
        const char* const kLog     = "GHOST";

        // The client's vertex shader constants for M2 models (ShaderEffect.cpp): the projection in c2..c5 (one row of the transposed matrix per
        // register, so dp4 of a view-space position with c2+i is clip component i) and the bone palette from c31, three registers a bone (the
        // rows of the model -> view matrix, so dp4 with the position is a view-space component). A model with no skin uses c31..c33 as its one
        // matrix. The palette may use EVERY register from c31 to the end of the vs_2_0 file (c255): the client lets a draw carry up to 75 bones
        // (kMaxBonesPerDraw in ModernM2), so the array below must span all 75 * 3 registers and nothing of ours may live inside that range. (It
        // used to be 150 registers, 50 bones, with a parameter at c200, inside the palette: a vertex weighted to a bone the array did not cover,
        // or to bone 56 whose second row the parameter overwrote, was skinned with the wrong matrix and the model came out distorted.)
        // The vertex shader therefore has no constants of its own: what the fade needs goes to the pixel shader.
        constexpr int kProjReg = 2, kBoneReg = 31, kMaxBones = 75, kBoneRegs = kMaxBones * 3;
        constexpr int kPsTintReg = 10;
        // ghostBatchEnvUnits: the batch's texture units that are environment maps (wxl_api.h)
        constexpr uint32_t kEnvUnit0 = 1u, kEnvUnit1 = 2u, kEnvMatrixStage1 = 16u;
        static_assert(kBoneReg + kBoneRegs <= 256, "the bone palette must fit the vs_2_0 constant file");

        int IniInt(const char* key, int def)
        {
            const WxlApi* api = wxl::module::Api();
            return api && api->iniGetInt ? api->iniGetInt(kSection, key, def) : def;
        }

        float IniFloat(const char* key, float def)
        {
            const WxlApi* api = wxl::module::Api();
            char out[64] = {};
            if (!api || !api->iniGetString || !api->iniGetString(kSection, key, out, sizeof(out)) || !out[0]) return def;
            char* end = nullptr;
            const double v = std::strtod(out, &end);
            return end == out ? def : static_cast<float>(v);
        }

        template <class T> void SafeRelease(T*& p)
        {
            if (p) { p->Release(); p = nullptr; }
        }

        // d3dcompiler is loaded on demand so the client has no import on it: a machine without it just gets no ghosts.
        ID3DBlob* Compile(const std::string& hlsl, const char* profile, const char* name)
        {
            using CompileFn = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
            static CompileFn compile = [] {
                HMODULE m = LoadLibraryA("d3dcompiler_47.dll");
                if (!m) m = LoadLibraryA("d3dcompiler_43.dll");
                return m ? reinterpret_cast<CompileFn>(GetProcAddress(m, "D3DCompile")) : nullptr;
            }();
            if (!compile) return nullptr;

            ID3DBlob* code = nullptr; ID3DBlob* err = nullptr;
            const HRESULT hr = compile(hlsl.data(), hlsl.size(), name, nullptr, nullptr, "main", profile, 0, 0, &code, &err);
            if (FAILED(hr) || !code)
            {
                wxl::LogCat(kLog, "shader '%s' did not compile: %s", name, err ? static_cast<const char*>(err->GetBufferPointer()) : "no message");
                SafeRelease(err);
                SafeRelease(code);
                return nullptr;
            }
            SafeRelease(err);
            return code;
        }

        // The pixel shader: the batch's texture as grayscale, tinted; the sheen on top, unlit; the alpha with the ramp toward the bottom.
        // With GHOST_ENV defined (a second compile of the same source, used for the batches that have an environment map and an effect texture):
        //   c18 = x: 1 when unit 0 is an environment map (s0 is then the effect's texture, read by the normal instead of the batch's coordinates),
        //         y, z: the texture's scroll offsets, w: 1 when unit 1 is an environment map (s1 is the effect's texture, added to the color)
        //   c19.x = the intensity (brightness of the texture), y = 1 when the texture is the additive layer of TextureMode 0: its own alpha multiplies what it adds
        //   c10 = tint (rgb) and opacity (a)   c11 = Fresnel power, Fresnel intensity, ramp fraction (0 = none), alpha reference
        //   c12 = brightness of the grayscale, z of the bottom of the model, 1 / height of the model (both 0 when unknown), w = 1 when the effect has no color:
        //         the batch's texture is kept as it is (no grayscale, no tint); the sheen, the opacity and the ramp are the effect's all the same
        //   c13 = FlatCurvature (the sheen fades out below it: 0 = no such fade), debug flag (shows the fade as green = sheen, red = flat)
        //   c14 = the sheen's color (rgb), and 1 when the effect has one (0: the default, the tint half way to white)
        //   c15 = how the client blends this batch: x = 1 when the batch's own texture alpha is part of its opacity (alpha-blended, and additive with the
        //         source alpha), y = 1 for an additive batch (its black is see-through: the grayscale is the brightest channel, with no floor, and the
        //         sheen is held back where the texture is dark, so what the client left transparent stays transparent), z = 1 for a later alpha-blended
        //         material of a mesh whose opaque material already has its layer under it (the client's draw of this one covers that layer by the texture's alpha, so
        //         the opacity is raised to what puts the layer back to the effect's own: a * t / (1 - (1 - t) * a), and the shell keeps its opacity whatever the alpha)
        // With GHOST_FLAT defined (ps_2_a, which has the derivatives) the sheen is scaled by how much the surface curves: the change of the normal per unit of
        // distance across the screen. A flat surface (a flag, a banner, a cloak seen flat) has none, so it gets no sheen, where a plain Fresnel would turn it
        // uniformly white as soon as it faces away from the viewer.
        const char* const kPixelHLSL =
            "sampler2D s0 : register(s0);\n"
            "float4 cTint : register(c10);\n"
            "float4 cP    : register(c11);\n"
            "float4 cQ    : register(c12);\n"
            "float4 cF    : register(c13);\n"
            "float4 cR    : register(c14);\n"
            "float4 cB    : register(c15);\n"
            "#ifdef GHOST_ENV\n"
            "sampler2D s1 : register(s1);\n"
            "float4 cE    : register(c18);\n"
            "float4 cS    : register(c19);\n"
            "#endif\n"
            "float4 main(float2 uv : TEXCOORD0, float rim : TEXCOORD1, float h : TEXCOORD2, float3 n : TEXCOORD3, float3 p : TEXCOORD4) : COLOR0\n"
            "{\n"
            "#ifdef GHOST_ENV\n"
            "    float2 ev = float2(n.x * 0.5 + 0.5, 0.5 - n.y * 0.5) + cE.yz;\n"
            "    float4 t = tex2D(s0, lerp(uv, ev, cE.x));\n"
            "    t.rgb *= lerp(1.0, cS.x, cE.x);\n"
            "#else\n"
            "    float4 t = tex2D(s0, uv);\n"
            "#endif\n"
            "    clip(t.a - cP.w);\n"
            "    float lum = dot(t.rgb, float3(0.299, 0.587, 0.114));\n"
            "    float v = lerp(lum, max(t.r, max(t.g, t.b)), cB.y);\n"
            "    float3 col = lerp(cTint.rgb * (lerp(0.3, 0.0, cB.y) + v * cQ.x), t.rgb, cQ.w);\n"
            "    float ramp = (cP.z > 0.0) ? saturate(((h - cQ.y) * cQ.z) / cP.z) : 1.0;\n"
            "    float r = pow(saturate(rim), max(cP.x, 0.1)) * cP.y;\n"
            "    r *= lerp(1.0, saturate(v * 2.0), cB.y);\n"
            "#ifdef GHOST_FLAT\n"
            "    float3 dn1 = ddx(n); float3 dn2 = ddy(n); float3 dp1 = ddx(p); float3 dp2 = ddy(p);\n"
            "    float curv = sqrt(dot(dn1, dn1) + dot(dn2, dn2)) / max(sqrt(dot(dp1, dp1) + dot(dp2, dp2)), 0.00001);\n"
            "    float sh = (cF.x > 0.0) ? smoothstep(0.0, max(cF.x, 0.00001), curv) : 1.0;\n"
            "    r *= sh;\n"
            "#endif\n"
            "    float3 rc = lerp(lerp(cTint.rgb, float3(1.0, 1.0, 1.0), 0.5), cR.rgb, cR.w);\n"
            "    col += rc * r;\n"
            "#ifdef GHOST_ENV\n"
            "    float4 o = tex2D(s1, ev);\n"
            "    col += o.rgb * lerp(1.0, o.a, cS.y) * (cS.x * cE.w);\n"
            "#endif\n"
            "    float a = saturate((cTint.a + r) * ramp);\n"
            "    float ta = lerp(1.0, t.a, cB.x);\n"
            "    a = (cB.z > 0.0) ? (a * ta) / max(1.0 - (1.0 - ta) * a, 0.0001) : a * ta;\n"
            "#ifdef GHOST_FLAT\n"
            "    if (cF.y > 0.0) return float4(1.0 - sh, sh, 0.0, 1.0);\n"
            "#endif\n"
            "    return float4(col, a);\n"
            "}\n";

        // The pixel shader of the model underneath an effect with KeepModel 3: the batch's texture as it is, with the opacity the effects of the unit give it.
        //   c11.w = alpha reference   c12.yz = z of the bottom of the model, 1 / height of the model (0 when unknown)
        //   c13..c16 = up to four layers: weight (how far it has faded in), alpha, ramp fraction (0 = none); the opacity is 1 - sum weight * (1 - alpha * ramp)
        //   c17.x = 1 when the batch's own texture alpha is part of its opacity (as c15.x of the pixel shader above)
        // With GHOST_ENV defined: c18 = x: 1 when unit 0 is an environment map (s0 is the effect's texture, read by the normal), y, z: scroll offsets;
        //   c19.x = intensity
        const char* const kUnderHLSL =
            "sampler2D s0 : register(s0);\n"
            "float4 cP    : register(c11);\n"
            "float4 cQ    : register(c12);\n"
            "float4 cL[4] : register(c13);\n"
            "float4 cB    : register(c17);\n"
            "#ifdef GHOST_ENV\n"
            "float4 cE    : register(c18);\n"
            "float4 cS    : register(c19);\n"
            "float4 main(float2 uv : TEXCOORD0, float rim : TEXCOORD1, float h : TEXCOORD2, float3 n : TEXCOORD3) : COLOR0\n"
            "#else\n"
            "float4 main(float2 uv : TEXCOORD0, float rim : TEXCOORD1, float h : TEXCOORD2) : COLOR0\n"
            "#endif\n"
            "{\n"
            "#ifdef GHOST_ENV\n"
            "    float2 ev = float2(n.x * 0.5 + 0.5, 0.5 - n.y * 0.5) + cE.yz;\n"
            "    float4 t = tex2D(s0, lerp(uv, ev, cE.x));\n"
            "    t.rgb *= lerp(1.0, cS.x, cE.x);\n"
            "#else\n"
            "    float4 t = tex2D(s0, uv);\n"
            "#endif\n"
            "    clip(t.a - cP.w);\n"
            "    float hn = (h - cQ.y) * cQ.z;\n"
            "    float o = 1.0;\n"
            "    for (int i = 0; i < 4; ++i)\n"
            "    {\n"
            "        float r = (cL[i].z > 0.0) ? saturate(hn / cL[i].z) : 1.0;\n"
            "        o -= cL[i].x * (1.0 - cL[i].y * r);\n"
            "    }\n"
            "    return float4(t.rgb, saturate(o) * lerp(1.0, t.a, cB.x));\n"
            "}\n";

        // What the bound vertex declaration carries, as far as the shader cares.
        struct VertexShape
        {
            bool pos = false, weights = false, indices = false, normal = false, uv = false;
            DWORD weightsType = 0, indicesType = 0;
            std::string key;
        };

        bool ReadShape(IDirect3DDevice9* dev, VertexShape& s)
        {
            IDirect3DVertexDeclaration9* decl = nullptr;
            if (FAILED(dev->GetVertexDeclaration(&decl)) || !decl) return false;
            D3DVERTEXELEMENT9 el[MAXD3DDECLLENGTH + 1] = {};
            UINT n = 0;
            const bool ok = SUCCEEDED(decl->GetDeclaration(el, &n));
            decl->Release();
            if (!ok) return false;

            for (UINT i = 0; i < n && el[i].Stream != 0xFF; ++i)
            {
                char part[48];
                std::snprintf(part, sizeof(part), "%u:%u:%u;", static_cast<unsigned>(el[i].Usage), static_cast<unsigned>(el[i].UsageIndex), static_cast<unsigned>(el[i].Type));
                s.key += part;
                if (el[i].UsageIndex != 0) continue;
                switch (el[i].Usage)
                {
                    case D3DDECLUSAGE_POSITION:     s.pos = true; break;
                    case D3DDECLUSAGE_BLENDWEIGHT:  s.weights = true; s.weightsType = el[i].Type; break;
                    case D3DDECLUSAGE_BLENDINDICES: s.indices = true; s.indicesType = el[i].Type; break;
                    case D3DDECLUSAGE_NORMAL:       s.normal = true; break;
                    case D3DDECLUSAGE_TEXCOORD:     s.uv = true; break;
                    default: break;
                }
            }
            return s.pos;
        }

        // The vertex shader for that vertex shape. All inputs are read as float4: the device expands what the declaration says.
        std::string VertexHLSL(const VertexShape& s)
        {
            const bool skinned = s.weights && s.indices;
            std::string h;
            h += "float4 gBones[" + std::to_string(kBoneRegs) + "] : register(c" + std::to_string(kBoneReg) + ");\n";
            for (int i = 0; i < 4; ++i) h += "float4 gProj" + std::to_string(i) + " : register(c" + std::to_string(kProjReg + i) + ");\n";
            h += "struct VIn {\n    float4 pos : POSITION;\n";
            if (skinned) h += "    float4 w : BLENDWEIGHT;\n    float4 idx : BLENDINDICES;\n";
            if (s.normal) h += "    float4 n : NORMAL;\n";
            if (s.uv) h += "    float4 uv : TEXCOORD0;\n";
            h += "};\n";
            h += "struct VOut {\n    float4 pos : POSITION;\n    float2 uv : TEXCOORD0;\n    float rim : TEXCOORD1;\n    float h : TEXCOORD2;\n    float3 n : TEXCOORD3;\n    float3 p : TEXCOORD4;\n};\n";
            h += "VOut main(VIn i)\n{\n    VOut o;\n    float4 p = float4(i.pos.xyz, 1.0);\n    float3 vp = float3(0.0, 0.0, 0.0);\n    float3 vn = float3(0.0, 0.0, 0.0);\n";
            if (skinned)
            {
                // the weights and the bone numbers as the declaration stores them (a D3DCOLOR comes swizzled and normalized)
                h += s.weightsType == D3DDECLTYPE_D3DCOLOR ? "    float4 w = i.w.zyxw;\n" : (s.weightsType == D3DDECLTYPE_UBYTE4 ? "    float4 w = i.w / 255.0;\n" : "    float4 w = i.w;\n");
                h += s.indicesType == D3DDECLTYPE_D3DCOLOR ? "    float4 ix = floor(i.idx.zyxw * 255.0 + 0.5);\n" : "    float4 ix = floor(i.idx + 0.5);\n";
                static const char* const kc = "xyzw";
                for (int k = 0; k < 4; ++k)
                {
                    const std::string c(1, kc[k]);
                    h += "    {\n        int b = (int)(ix." + c + ") * 3;\n";
                    h += "        float4 r0 = gBones[b]; float4 r1 = gBones[b + 1]; float4 r2 = gBones[b + 2];\n";
                    h += "        vp += w." + c + " * float3(dot(p, r0), dot(p, r1), dot(p, r2));\n";
                    if (s.normal) h += "        vn += w." + c + " * float3(dot(i.n.xyz, r0.xyz), dot(i.n.xyz, r1.xyz), dot(i.n.xyz, r2.xyz));\n";
                    h += "    }\n";
                }
            }
            else
            {
                h += "    float4 r0 = gBones[0]; float4 r1 = gBones[1]; float4 r2 = gBones[2];\n";
                h += "    vp = float3(dot(p, r0), dot(p, r1), dot(p, r2));\n";
                if (s.normal) h += "    vn = float3(dot(i.n.xyz, r0.xyz), dot(i.n.xyz, r1.xyz), dot(i.n.xyz, r2.xyz));\n";
            }
            h += "    float4 v = float4(vp, 1.0);\n";
            h += "    o.pos = float4(dot(v, gProj0), dot(v, gProj1), dot(v, gProj2), dot(v, gProj3));\n";
            h += s.uv ? "    o.uv = i.uv.xy;\n" : "    o.uv = float2(0.0, 0.0);\n";
            // the sheen: how far the surface turns away from the viewer (view space: the viewer is at the origin)
            // (the absolute value: a surface seen from its back, a two-sided flag, is as turned away as it is from the front, not 0 and so all rim)
            if (s.normal) h += "    o.rim = 1.0 - abs(dot(normalize(vn), normalize(-vp)));\n";
            else          h += "    o.rim = 0.0;\n";
            h += s.normal ? "    o.n = normalize(vn);\n" : "    o.n = float3(0.0, 0.0, 1.0);\n";
            h += "    o.p = vp;\n";
            h += "    o.h = i.pos.z;\n    return o;\n}\n";
            return h;
        }

        float ArgbChannel(uint32_t argb, int shift) { return static_cast<float>((argb >> shift) & 0xFFu) / 255.0f; }
    }

    class Ghost final : public ev::EventScript
    {
    public:
        // How the client blends the batch it is about to draw (read from the device in OnM2BatchDrawPre, where its state is set for that batch).
        enum class Blend { Opaque, Alpha, Additive };

        struct Options
        {
            bool  prepass = true;       // [Ghost] DepthPrepass
            bool  blendModes = true;    // [Ghost] BlendModes: a batch the client blends is drawn blended the same way (additive stays additive)
            bool  meshAlpha = true;     // [Ghost] MeshAlpha (needs BlendModes): alpha is judged as the client uses it, across all the materials of a mesh
            bool  debug = false;        // [Ghost] Debug
            float alphaRef = 0.35f;     // [Ghost] AlphaRef: texture alpha below this is cut out (fur, wings, hair cards)
            float brightness = 1.0f;    // [Ghost] Brightness: how bright the grayscale is before the tint
            float flatCurvature = 0.3f; // [Ghost] FlatCurvature: below this curvature (1 / yards) a surface gets no sheen; 0 = every surface gets it
            bool  flatDebug = false;    // [Ghost] FlatDebug: show the sheen's fade as a color
        };

        Ghost()
        {
            Reconfigure();
            on<&Ghost::OnPre>(ev::Event::OnM2BatchDrawPre);
            on<&Ghost::OnBatch>(ev::Event::OnM2BatchDraw);
            on<&Ghost::OnEndScene>(ev::Event::OnEndScene);
            on<&Ghost::OnDeviceLost>(ev::Event::OnDeviceLost);
            on<&Ghost::OnHandItem>(ev::Event::OnHandItemAttached);
        }

    private:
        struct VsEntry { IDirect3DVertexShader9* vs = nullptr; bool failed = false; VertexShape shape; };
        struct Bounds { bool ok = false; float zMin = 0, zMax = 0; };

        void Reconfigure()
        {
            o_.prepass    = IniInt("DepthPrepass", 1) != 0;
            o_.blendModes = IniInt("BlendModes", 1) != 0;
            o_.meshAlpha  = IniInt("MeshAlpha", 1) != 0;
            o_.debug      = IniInt("Debug", 0) != 0;
            o_.alphaRef   = IniFloat("AlphaRef", 0.35f);
            o_.brightness = IniFloat("Brightness", 1.0f);
            o_.flatCurvature = IniFloat("FlatCurvature", 0.3f);
            if (o_.flatCurvature < 0.0f) o_.flatCurvature = 0.0f;
            o_.flatDebug  = IniInt("FlatDebug", 0) != 0;
        }

        void OnEndScene(const ev::EndSceneArgs&)
        {
            // the ini is looked at again whenever it changes
            const uint64_t stamp = wxl::module::Api()->iniStamp ? wxl::module::Api()->iniStamp() : 0;
            if (stamp != iniStamp_) { iniStamp_ = stamp; Reconfigure(); }

            // who has an effect for the next frame; the cached answers of this frame are dropped
            const WxlApi* api = wxl::module::Api();
            const uint32_t n = api->ghostStates(states_, kMaxStates);
            count_ = n;
            match_.clear();
            bounds_.clear();
            meshes_.clear();
            const bool active = n > 0;
            if (active != active_) { active_ = active; api->ghostSetRendererActive(active ? 1 : 0); }
            pendingModel_ = nullptr;
            frameDraws_ = 0;
        }

        void OnDeviceLost(const ev::DeviceResetArgs&)
        {
            SafeRelease(ps_);
            SafeRelease(psUnder_);
            psUnderFailed_ = false;
            SafeRelease(psEnv_);
            psEnvFailed_ = false;
            SafeRelease(psUnderEnv_);
            psUnderEnvFailed_ = false;
            RestoreNativeEnv(false);
            for (auto& kv : vs_) SafeRelease(kv.second.vs);
            vs_.clear();
            psFailed_ = false;
            pendingModel_ = nullptr;
        }

        // The root of a model's tree, followed through the parents (a rider's root is its mount): that is what ghostStates names.
        const void* RootOf(void* model)
        {
            const WxlApi* api = wxl::module::Api();
            void* cur = model;
            for (int hop = 0; hop < 8 && cur; ++hop)
            {
                WxlModelInfo mi = {};
                mi.structSize = sizeof(mi);
                if (api->modelInfo(cur, &mi) != 0 || !mi.parent) break;
                cur = mi.parent;
            }
            return cur;
        }

        // ---- application points (WxlGhostEffect::applicationPoint) ----------------------------------------------------------------------------------------
        // Which part of a unit a model is: the mount (the root of a mounted unit), the body (the character's own model, and the armor attached to it: shoulders, helm,
        // belt buckle, collections), the main-hand, off-hand or ranged weapon model, or none of those. A model that hangs on the character is told by the attachment
        // point it hangs on, and for a held item by what the client said it attached there (OnHandItemAttached: the inventory slot), which is the only way to tell a
        // ranged weapon from an off-hand one when both are held in the left hand.
        struct HandRec { void* wearer; uint32_t slot; int32_t link; };
        std::vector<HandRec> hands_;

        // A held item was attached (or taken off) on `wearer`: remember which inventory slot sits at which attachment point of it.
        void OnHandItem(const ev::HandItemAttachedArgs& a)
        {
            if (!a.model) return;
            for (size_t i = 0; i < hands_.size(); ++i)
                if (hands_[i].wearer == a.model && hands_[i].slot == a.invSlot) { hands_.erase(hands_.begin() + i); break; }      // the slot's earlier item
            if (a.removed || a.attachLink < 0) return;
            if (hands_.size() >= 512) hands_.erase(hands_.begin(), hands_.begin() + 128);        // wearers that are gone: the oldest go first
            hands_.push_back({ a.model, a.invSlot, a.attachLink });
        }

        static uint32_t PartOfSlot(uint32_t invSlot, uint32_t link)
        {
            switch (invSlot)
            {
            case 15: return WXL_GHOST_SCOPE_MAINHAND;      // main hand, and a two-handed weapon
            case 16: return (link == 0 || link == 28) ? WXL_GHOST_SCOPE_SHIELD : WXL_GHOST_SCOPE_OFFHAND;   // the off-hand slot holds a shield (attachment 0, its sheath 28) or a weapon
            case 17: return WXL_GHOST_SCOPE_RANGED;
            default: return WXL_GHOST_SCOPE_OTHER;
            }
        }

        // The part of the unit a model hangs on the character at `attachId` belongs to.
        uint32_t PartOfAttachment(void* wearer, uint32_t attachId) const
        {
            for (const HandRec& h : hands_)
                if (h.wearer == wearer && static_cast<uint32_t>(h.link) == attachId) return PartOfSlot(h.slot, attachId);
            // no held item reported there (a creature's weapons, a model made before the module was there): by the attachment point (M2 attachment ids of this client)
            switch (attachId)
            {
            case 0:  case 28: return WXL_GHOST_SCOPE_SHIELD;                                   // the shield, and its sheath
            case 2:  case 27: case 33: return WXL_GHOST_SCOPE_OFFHAND;                         // left hand, the off-hand sheath, the left hip
            case 3:  return WXL_GHOST_SCOPE_RANGED;                                            // the ranged weapon of the extended equipment (bow, gun)
            case 4:  return WXL_GHOST_SCOPE_QUIVER;                                            // the quiver or ammo model of the extended equipment
            case 1:  case 26: case 30: case 31: case 32: return WXL_GHOST_SCOPE_MAINHAND;     // right hand, the main-hand sheath, the large-weapon points, the right hip
            case 5:  case 6:  case 11: case 19: case 53: return WXL_GHOST_SCOPE_BODY;         // shoulders, helm, the root (collections and capes), the waist (belt buckle)
            default: return WXL_GHOST_SCOPE_OTHER;
            }
        }

        // The part `model` is, for a unit whose tree ends at `root` (`mounted`: the root is its mount, and the character hangs on it).
        uint32_t PartOf(void* model, const void* root, bool mounted)
        {
            if (model == root) return mounted ? WXL_GHOST_SCOPE_MOUNT : WXL_GHOST_SCOPE_BODY;
            const WxlApi* api = wxl::module::Api();
            // the chain from the model up to the one that hangs directly on the root, with the attachment point each hangs on
            void*    chain[8];
            uint32_t attach[8];
            int      n = 0;
            void*    cur = model;
            bool     reached = false;
            for (; n < 8 && cur; ++n)
            {
                WxlModelInfo mi = {};
                mi.structSize = sizeof(mi);
                mi.attachId = 0xFFFFFFFFu;         // what a core that does not know attachId leaves
                if (api->modelInfo(cur, &mi) != 0 || !mi.parent) return WXL_GHOST_SCOPE_OTHER;
                chain[n] = cur;
                attach[n] = mi.attachId;
                if (mi.parent == root) { ++n; reached = true; break; }
                cur = mi.parent;
            }
            if (!reached) return WXL_GHOST_SCOPE_OTHER;
            // not mounted: the character is the root and chain[n - 1] hangs on it. Mounted: chain[n - 1] is the character and chain[n - 2] hangs on it.
            void* wearer = mounted ? chain[n - 1] : const_cast<void*>(root);
            const int item = mounted ? n - 2 : n - 1;
            if (item < 0) return WXL_GHOST_SCOPE_BODY;         // the character itself
            if (attach[item] == 0xFFFFFFFFu) return WXL_GHOST_SCOPE_OTHER;
            return PartOfAttachment(wearer, attach[item]);
        }

        // The layers (indices into states_, oldest first) of the unit a model belongs to: empty when it has no effect. A layer with a scope is only for the parts of the
        // unit it names: an effect with an application point leaves the other parts alone.
        const std::vector<int>& FindStates(void* model)
        {
            auto it = match_.find(model);
            if (it != match_.end()) return it->second;
            std::vector<int> found;
            const void* root = RootOf(model);
            uint32_t part = 0;
            bool partKnown = false;
            for (uint32_t i = 0; i < count_; ++i)
            {
                if (states_[i].model != root) continue;
                const uint32_t scope = states_[i].scope;
                if (scope != WXL_GHOST_SCOPE_ALL)
                {
                    if (!partKnown) { part = PartOf(model, root, states_[i].mount != nullptr); partKnown = true; }
                    if (!(scope & part)) continue;
                }
                found.push_back(static_cast<int>(i));
            }
            return match_.emplace(model, std::move(found)).first->second;
        }

        bool EnsurePixelShader(IDirect3DDevice9* dev)
        {
            if (ps_) return true;
            if (psFailed_) return false;
            // ps_2_a first, with the derivatives that tell a flat surface from a curved one; without it the sheen is the plain one
            ID3DBlob* code = Compile((std::string("#define GHOST_FLAT 1\n") + kPixelHLSL).c_str(), "ps_2_a", "ghost.ps");
            flatOk_ = code != nullptr;
            if (!code)
            {
                wxl::LogCat(kLog, "ps_2_a is not available: the sheen is drawn on flat surfaces too (FlatCurvature does nothing)");
                code = Compile(kPixelHLSL, "ps_2_0", "ghost.ps");
            }
            if (code)
            {
                dev->CreatePixelShader(static_cast<const DWORD*>(code->GetBufferPointer()), &ps_);
                code->Release();
            }
            if (!ps_)
            {
                psFailed_ = true;
                wxl::LogCat(kLog, "the pixel shader could not be made: no ghost effects are drawn");
                return false;
            }
            return true;
        }

        // The pixel shader with the environment swap compiled in (GHOST_ENV): the same source, so everything else it does is the plain shader's. Made when the first
        // batch with an environment map and an effect texture needs it; if it cannot be made those batches are drawn with the plain one, as before.
        bool EnsureEnvShader(IDirect3DDevice9* dev)
        {
            if (psEnv_) return true;
            if (psEnvFailed_) return false;
            ID3DBlob* code = nullptr;
            if (flatOk_) code = Compile(std::string("#define GHOST_ENV 1\n#define GHOST_FLAT 1\n") + kPixelHLSL, "ps_2_a", "ghost.env.ps");
            if (!code) code = Compile(std::string("#define GHOST_ENV 1\n") + kPixelHLSL, "ps_2_0", "ghost.env.ps");
            if (code)
            {
                dev->CreatePixelShader(static_cast<const DWORD*>(code->GetBufferPointer()), &psEnv_);
                code->Release();
            }
            if (!psEnv_)
            {
                psEnvFailed_ = true;
                wxl::LogCat(kLog, "the pixel shader of the environment textures could not be made: effects do not swap the environment maps of the model");
                return false;
            }
            return true;
        }

        bool EnsureUnderEnvShader(IDirect3DDevice9* dev)
        {
            if (psUnderEnv_) return true;
            if (psUnderEnvFailed_) return false;
            ID3DBlob* code = Compile(std::string("#define GHOST_ENV 1\n") + kUnderHLSL, "ps_2_0", "ghost.under.env.ps");
            if (code)
            {
                dev->CreatePixelShader(static_cast<const DWORD*>(code->GetBufferPointer()), &psUnderEnv_);
                code->Release();
            }
            if (!psUnderEnv_)
            {
                psUnderEnvFailed_ = true;
                wxl::LogCat(kLog, "the pixel shader of the model underneath with environment textures could not be made: its environment maps stay the model's");
                return false;
            }
            return true;
        }

        // The layer of the unit whose texture the client's own draw is given: of those that have one, the one that has faded in the furthest (the newest on a tie).
        const WxlGhostState* EnvSource(const std::vector<int>& layers) const
        {
            const WxlGhostState* best = nullptr;
            for (int i : layers)
            {
                const WxlGhostState& st = states_[i];
                if (st.textureMode != 1 || !st.overlayTexture || !(st.overlayIntensity > 0.0f) || !(st.fade > 0.0f)) continue;      // only TextureMode 1 swaps environment maps
                if (!best || st.fade >= best->fade) best = &st;
            }
            return best;
        }

        // The client's own draw of a batch, with the effect's texture on the stages of its environment maps: the texture and its wrapping, and the scroll put on the
        // client's texture matrix of that stage (c6 + 2 * stage, two rows: the translation is the last column). RestoreNativeEnv puts all of it back after the draw.
        // The rule of wxl_d3d9_guard.hpp: the client's device may not answer a Get, so everything needed to undo the change is read first and every read is checked;
        // if one failed nothing is changed (the scroll alone needs its constants: without them the texture is swapped and does not move).
        void SwapNativeEnv(IDirect3DDevice9* dev, uint32_t units, const WxlGhostState& src)
        {
            RestoreNativeEnv();
            IDirect3DBaseTexture9* sel = static_cast<IDirect3DBaseTexture9*>(src.overlayTexture);
            const bool scroll = src.overlayU != 0.0f || src.overlayV != 0.0f;
            bool ok = true;
            for (int u = 0; u < 2 && ok; ++u)
            {
                if (!(units & (1u << u))) continue;
                NativeSwap::Unit& s = swap_.unit[u];
                ok = SUCCEEDED(dev->GetTexture(u, &s.tex)) && SUCCEEDED(dev->GetSamplerState(u, D3DSAMP_ADDRESSU, &s.addrU)) &&
                     SUCCEEDED(dev->GetSamplerState(u, D3DSAMP_ADDRESSV, &s.addrV));
                s.set = ok;
                if (ok && scroll)
                {
                    NativeSwap::Matrix& m = swap_.matrix[u];
                    m.reg = 6u + 2u * ((u == 0 && (units & kEnvMatrixStage1)) ? 1u : static_cast<uint32_t>(u));
                    m.set = SUCCEEDED(dev->GetVertexShaderConstantF(m.reg, m.old, 2));
                }
            }
            if (!ok)
            {
                for (int u = 0; u < 2; ++u) { SafeRelease(swap_.unit[u].tex); swap_.unit[u].set = false; swap_.matrix[u].set = false; }
                if (wxl::LogThrottle("ghost.envread", 3, 2000)) wxl::LogCat(kLog, "the device did not answer a read of the stage state: the model's own environment maps are left as they are");
                return;
            }
            swap_.dev = dev;
            for (int u = 0; u < 2; ++u)
            {
                if (!swap_.unit[u].set) continue;
                dev->SetTexture(u, sel);
                dev->SetSamplerState(u, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
                dev->SetSamplerState(u, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);
                NativeSwap::Matrix& m = swap_.matrix[u];
                if (m.set)
                {
                    float rows[8];
                    std::memcpy(rows, m.old, sizeof(rows));
                    rows[3] += src.overlayU;
                    rows[7] += src.overlayV;
                    dev->SetVertexShaderConstantF(m.reg, rows, 2);
                }
            }
            swap_.active = true;
        }

        // `put` false: the device is gone, only let go of what was held.
        void RestoreNativeEnv(bool put = true)
        {
            if (!swap_.active) return;
            IDirect3DDevice9* dev = swap_.dev;
            for (int u = 0; u < 2; ++u)
            {
                NativeSwap::Unit& s = swap_.unit[u];
                if (s.set && put && dev)
                {
                    dev->SetTexture(u, s.tex);
                    dev->SetSamplerState(u, D3DSAMP_ADDRESSU, s.addrU);
                    dev->SetSamplerState(u, D3DSAMP_ADDRESSV, s.addrV);
                }
                SafeRelease(s.tex);
                s.set = false;
                NativeSwap::Matrix& m = swap_.matrix[u];
                if (m.set && put && dev) dev->SetVertexShaderConstantF(m.reg, m.old, 2);
                m.set = false;
            }
            swap_.active = false;
            swap_.dev = nullptr;
        }

        bool EnsureUnderShader(IDirect3DDevice9* dev)
        {
            if (psUnder_) return true;
            if (psUnderFailed_) return false;
            ID3DBlob* code = Compile(kUnderHLSL, "ps_2_0", "ghost.under.ps");
            if (code)
            {
                dev->CreatePixelShader(static_cast<const DWORD*>(code->GetBufferPointer()), &psUnder_);
                code->Release();
            }
            if (!psUnder_)
            {
                psUnderFailed_ = true;
                wxl::LogCat(kLog, "the pixel shader of the model underneath (KeepModel 3) could not be made: those effects leave the model to the client");
                return false;
            }
            return true;
        }

        // The vertex shader for the bound vertex declaration, made once per shape. null: this batch is left to the client.
        VsEntry* VertexShaderFor(IDirect3DDevice9* dev)
        {
            VertexShape shape;
            if (!ReadShape(dev, shape)) return nullptr;
            auto it = vs_.find(shape.key);
            if (it == vs_.end())
            {
                VsEntry e;
                e.shape = shape;
                const std::string hlsl = VertexHLSL(shape);
                if (ID3DBlob* code = Compile(hlsl, "vs_2_0", "ghost.vs"))
                {
                    dev->CreateVertexShader(static_cast<const DWORD*>(code->GetBufferPointer()), &e.vs);
                    code->Release();
                }
                e.failed = e.vs == nullptr;
                if (e.failed) wxl::LogCat(kLog, "the vertex shader for the vertex format %s could not be made: those batches are left to the client", shape.key.c_str());
                else if (o_.debug)
                    wxl::LogCat(kLog, "vertex format %s: %s, %s, %s", shape.key.c_str(), shape.weights && shape.indices ? "skinned" : "not skinned",
                                shape.normal ? "normals" : "NO normals (no sheen)", shape.uv ? "texture coordinates" : "NO texture coordinates");
                it = vs_.emplace(shape.key, e).first;
            }
            return it->second.failed ? nullptr : &it->second;
        }

        Bounds BoundsOf(void* model)
        {
            auto it = bounds_.find(model);
            if (it != bounds_.end()) return it->second;
            Bounds b;
            float lo = 0, hi = 0;
            if (wxl::module::Api()->ghostModelBoundsZ(model, &lo, &hi) && hi > lo) { b.ok = true; b.zMin = lo; b.zMax = hi; }
            bounds_[model] = b;
            return b;
        }

        // The client's blending of the batch about to draw: none (opaque, or alpha-tested), alpha (source alpha over the inverse), additive (the destination
        // kept as it is). False for anything else (the multiplying modes of shadows and decals): those batches are left to the client.
        static bool ReadBlend(IDirect3DDevice9* dev, Blend& cls, bool& srcAlpha, bool& alphaTest)
        {
            DWORD on = 0, src = 0, dst = 0, test = 1;
            srcAlpha = false;
            alphaTest = !SUCCEEDED(dev->GetRenderState(D3DRS_ALPHATESTENABLE, &test)) || test != 0;     // unknown: cut, as before
            if (FAILED(dev->GetRenderState(D3DRS_ALPHABLENDENABLE, &on))) return false;
            if (!on) { cls = Blend::Opaque; return true; }
            if (FAILED(dev->GetRenderState(D3DRS_SRCBLEND, &src)) || FAILED(dev->GetRenderState(D3DRS_DESTBLEND, &dst))) return false;
            if (dst == D3DBLEND_ONE) { cls = Blend::Additive; srcAlpha = src == D3DBLEND_SRCALPHA; return true; }
            if (dst == D3DBLEND_INVSRCALPHA) { cls = Blend::Alpha; srcAlpha = true; return true; }
            return false;
        }

        // Before the client's own draw: note the batch (and take it over when one of its effects replaces the model), when it is a ghost's and everything for it is ready.
        void OnPre(const ev::M2BatchDrawPreArgs& a)
        {
            RestoreNativeEnv();          // what a draw whose OnBatch never came left changed
            pendingModel_ = nullptr;
            pendingEnv_ = 0;
            if (!count_ || !a.device || !a.model || !a.skip) return;
            const std::vector<int>& layers = FindStates(a.model);
            if (layers.empty()) return;
            if (!wxl::module::Api()->ghostShadersEnabled()) return;       // the client is on its fixed pipeline: nothing to build on

            IDirect3DDevice9* dev = static_cast<IDirect3DDevice9*>(a.device);
            if (!EnsurePixelShader(dev)) return;
            VsEntry* vs = VertexShaderFor(dev);
            if (!vs) return;

            // how the client blends this batch: the layers are drawn the same way, so an additive mesh stays see-through where it is black
            Blend cls = Blend::Opaque;
            bool srcAlpha = false, alphaTest = true;
            if (o_.blendModes && !ReadBlend(dev, cls, srcAlpha, alphaTest))
            {
                if (o_.debug && wxl::LogThrottle("ghost.blend", 4, 500)) wxl::LogCat(kLog, "a batch the client blends by multiplying (a shadow or decal) is left to the client");
                return;
            }
            if (o_.debug && wxl::LogThrottle("ghost.blendkind", 6, 2000))
                wxl::LogCat(kLog, "a ghost batch the client draws %s", cls == Blend::Additive ? (srcAlpha ? "additive, with the source alpha" : "additive, ignoring the source alpha") : (cls == Blend::Alpha ? "alpha-blended" : "opaque or alpha-tested"));
            pendingBlend_ = cls;
            pendingSrcAlpha_ = srcAlpha;
            pendingAlphaTest_ = alphaTest;

            bool replaces = false, fades = false;
            for (int i : layers)
            {
                const uint32_t k = states_[i].keepModel;
                if (k == WXL_GHOST_KEEP_REPLACE) replaces = true;
                if (k == WXL_GHOST_KEEP_FADE) fades = true;
            }
            if (fades)
            {
                if (!EnsureUnderShader(dev)) return;      // no way to draw the model underneath: all of it is left to the client
                replaces = true;                          // the module draws the model itself, with the alpha
            }
            if (replaces) *a.skip = 1;   // an effect replaces the client's draw: OnM2BatchDraw follows and draws it (else the client's draw stays under it)

            // the batch's environment maps (the core reads them off its shader id). The client's own draw, where it is not stopped, is given the effect's texture on them
            const WxlApi* api = wxl::module::Api();
            pendingEnv_ = WXL_API_HAS(api, ghostBatchEnvUnits) && api->ghostBatchEnvUnits ? api->ghostBatchEnvUnits() : 0;
            if (pendingEnv_ && !replaces)
                if (const WxlGhostState* src = EnvSource(layers)) SwapNativeEnv(dev, pendingEnv_, *src);
            pendingModel_ = a.model;
            pendingLayers_ = &layers;
            pendingVs_ = vs;
        }

        // After the native draw (skipped when an effect replaces the model): the same draw, as a ghost layer per effect the unit has.
        void OnBatch(const ev::M2BatchDrawArgs& a)
        {
            RestoreNativeEnv();          // the client's draw is done: its textures, wrapping and texture matrix are as it set them
            if (!pendingModel_ || a.model != pendingModel_) { pendingModel_ = nullptr; return; }
            pendingModel_ = nullptr;
            IDirect3DDevice9* dev = static_cast<IDirect3DDevice9*>(a.device);
            if (!dev || !ps_ || !pendingVs_ || !pendingVs_->vs) return;
            const std::vector<int>& layers = *pendingLayers_;
            const Bounds b = BoundsOf(a.model);

            d3d9guard::ScopedDeviceState saved(dev);
            if (!saved.Valid())
            {
                if (wxl::LogThrottle("ghost.state", 3, 300)) wxl::LogCat(kLog, "the device state could not be saved: a ghost batch was not drawn");
                return;
            }

            // parameters, all for the pixel shader (the vertex shader's registers belong to the bone palette): the look, and where the model's
            // bottom is and 1 / its height, to turn the vertex height it is handed into the fade
            dev->SetVertexShader(pendingVs_->vs);
            dev->SetPixelShader(ps_);

            // the environment maps of this batch: what stages 0 and 1 hold (and how they wrap) as the client set them, so a layer that has no effect texture for a stage
            // puts them back after one that had
            // TextureMode 0: no environment map is swapped; the effect's texture is added to the color of every surface batch (not an additive one: that is light) instead
            // (per effect, TextureMode: 1 = its texture takes the place of the environment maps, 0 = it is a layer added on every surface batch)
            uint32_t envUnits = pendingEnv_;
            bool addTex = pendingBlend_ != Blend::Additive && pendingVs_->shape.normal;
            struct StageHold
            {
                IDirect3DBaseTexture9* tex = nullptr;
                DWORD addrU = D3DTADDRESS_WRAP, addrV = D3DTADDRESS_WRAP;
                ~StageHold() { if (tex) tex->Release(); }
            } stage[2];
            if (envUnits || addTex)
            {
                // (wxl_d3d9_guard.hpp: a Get may go unanswered; then there is no way to put a stage back between two layers, so the layers keep the model's own textures)
                bool read = true;
                for (int s = 0; s < 2 && read; ++s)
                    read = SUCCEEDED(dev->GetTexture(s, &stage[s].tex)) && SUCCEEDED(dev->GetSamplerState(s, D3DSAMP_ADDRESSU, &stage[s].addrU)) &&
                           SUCCEEDED(dev->GetSamplerState(s, D3DSAMP_ADDRESSV, &stage[s].addrV));
                if (!read) { envUnits = 0; addTex = false; }
            }
            auto bindStage = [&](int s, IDirect3DBaseTexture9* effectTex)
            {
                dev->SetTexture(s, effectTex ? effectTex : stage[s].tex);
                dev->SetSamplerState(s, D3DSAMP_ADDRESSU, effectTex ? D3DTADDRESS_WRAP : stage[s].addrU);
                dev->SetSamplerState(s, D3DSAMP_ADDRESSV, effectTex ? D3DTADDRESS_WRAP : stage[s].addrV);
            };

            // the client's own blending of this batch decides the layer's: an additive batch is added (what is black adds nothing, so it stays see-through),
            // the others are blended over; the texture's alpha takes part in the opacity where the client's blending uses it
            const Blend cls = pendingBlend_;
            const bool additive = cls == Blend::Additive;
            const bool blended = cls != Blend::Opaque;
            // MeshAlpha: the other materials of this mesh that already have a layer. A later opaque or alpha-blended material is not a second shell on the same
            // triangles: it adds to what the first left uncovered (a replacing layer) or puts back what its draw covered (a layer over the client's draw).
            MeshState* mesh = nullptr;
            if (o_.meshAlpha && o_.blendModes && !additive)
                mesh = &meshes_[MeshKey{ a.model, a.baseVertex, a.minIndex, a.numVerts, a.startIndex, a.primCount }];
            const bool secondary = mesh && mesh->opaqueShell;
            const float blendParams[4] = { (cls == Blend::Alpha || (additive && pendingSrcAlpha_)) ? 1.0f : 0.0f, additive ? 1.0f : 0.0f, (secondary && cls == Blend::Alpha) ? 1.0f : 0.0f, 0.0f };
            // a blended batch is not cut out by the alpha reference (its soft edges are the point), and writes no depth in the depth-only pass (what it
            // draws where it is see-through must not hide what is behind it). With MeshAlpha an opaque material that the client does not alpha-test is not cut
            // out either: its texture's alpha is not part of its opacity (it often carries something else, a gloss or an environment mask)
            const bool cutOut = !(o_.meshAlpha && cls == Blend::Opaque && !pendingAlphaTest_);
            const float alphaRef = (blended || !cutOut) ? 0.0f : o_.alphaRef;
            const bool prepass = o_.prepass && !blended;

            dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
            dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
            dev->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
            dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
            dev->SetRenderState(D3DRS_DESTBLEND, additive ? D3DBLEND_ONE : D3DBLEND_INVSRCALPHA);
            dev->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);

            const D3DPRIMITIVETYPE prim = static_cast<D3DPRIMITIVETYPE>(a.primType);
            // what the client had, for a layer that replaces the model after a layer that kept it (which changes these)
            DWORD zWrite0 = TRUE, bias0 = 0, slope0 = 0;
            dev->GetRenderState(D3DRS_ZWRITEENABLE, &zWrite0);
            dev->GetRenderState(D3DRS_DEPTHBIAS, &bias0);
            dev->GetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, &slope0);
            bool firstReplace = true;
            // MeshAlpha, a replacing layer of a later material of a mesh that has an opaque one: it is drawn only where nothing of the mesh is drawn yet (the
            // same triangles are at the same depth, so a strict depth test tells), and then writes its own depth for the materials after it
            const bool dedupe = secondary && !additive && zWrite0 != 0;
            bool dedupeDrawn = false;
            // a layer that keeps the model sits over the client's own draw of this batch: the same triangles, so they sit at the same depth; no depth
            // write (the layers of a unit must all pass, and so must what is drawn after), and a small bias toward the viewer so the two draws, which do
            // not round their positions identically, do not fight (the sign follows the depth function the client uses, as the outline's does)
            DWORD zFunc = D3DCMP_LESSEQUAL;
            const bool reversed = SUCCEEDED(dev->GetRenderState(D3DRS_ZFUNC, &zFunc)) && (zFunc == D3DCMP_GREATER || zFunc == D3DCMP_GREATEREQUAL);
            const float sign = reversed ? 1.0f : -1.0f;
            const DWORD strictFunc = reversed ? D3DCMP_GREATER : D3DCMP_LESS;
            const float keepBias = sign * 1.0e-5f, keepSlope = sign * 1.0f;
            DWORD keepBiasBits = 0, keepSlopeBits = 0;
            std::memcpy(&keepBiasBits, &keepBias, sizeof(keepBiasBits));
            std::memcpy(&keepSlopeBits, &keepSlope, sizeof(keepSlopeBits));

            // KeepModel 3: the model underneath, drawn here (the client's draw was stopped) with the opacity of the effects that ask for it
            {
                float lay[4][4] = {};
                int nFade = 0;
                for (size_t layer = 0; layer < layers.size() && nFade < 4; ++layer)
                {
                    const WxlGhostState& st = states_[layers[layer]];
                    if (st.keepModel != WXL_GHOST_KEEP_FADE || st.fade <= 0.0f) continue;
                    lay[nFade][0] = st.fade;
                    lay[nFade][1] = st.alpha / st.fade;               // the effect's own alpha (alpha is it times the fade)
                    lay[nFade][2] = b.ok ? st.ramp : 0.0f;
                    ++nFade;
                }
                bool wantsUnder = false;
                for (int i : layers) if (states_[i].keepModel == WXL_GHOST_KEEP_FADE) wantsUnder = true;
                if (wantsUnder)
                {
                    const float ub[2][4] = { { 0.0f, 0.0f, 0.0f, alphaRef }, { 0.0f, b.ok ? b.zMin : 0.0f, b.ok ? 1.0f / (b.zMax - b.zMin) : 0.0f, 0.0f } };
                    // a batch whose unit 0 is an environment map: the model underneath has the effect's texture there
                    const WxlGhostState* underEnvSrc = (envUnits & kEnvUnit0) && pendingVs_->shape.normal ? EnvSource(layers) : nullptr;
                    const bool underEnv = underEnvSrc && EnsureUnderEnvShader(dev);
                    dev->SetPixelShader(underEnv ? psUnderEnv_ : psUnder_);
                    if (underEnv)
                    {
                        const float ce[2][4] = { { 1.0f, underEnvSrc->overlayU, underEnvSrc->overlayV, 0.0f }, { underEnvSrc->overlayIntensity, 0.0f, 0.0f, 0.0f } };
                        dev->SetPixelShaderConstantF(18, &ce[0][0], 2);
                        bindStage(0, static_cast<IDirect3DBaseTexture9*>(underEnvSrc->overlayTexture));
                    }
                    dev->SetPixelShaderConstantF(11, &ub[0][0], 2);
                    dev->SetPixelShaderConstantF(13, &lay[0][0], 4);
                    dev->SetPixelShaderConstantF(17, blendParams, 1);
                    dev->SetRenderState(D3DRS_DEPTHBIAS, bias0);
                    dev->SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, slope0);
                    if (prepass)
                    {
                        // depth only first: one layer of the model per pixel, as with the effects that replace it
                        dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
                        dev->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
                        dev->DrawIndexedPrimitive(prim, a.baseVertex, a.minIndex, a.numVerts, a.startIndex, a.primCount);
                        dev->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA);
                        dev->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
                    }
                    dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
                    dev->DrawIndexedPrimitive(prim, a.baseVertex, a.minIndex, a.numVerts, a.startIndex, a.primCount);
                    ++frameDraws_;
                    dev->SetPixelShader(ps_);
                    if (underEnv) bindStage(0, nullptr);
                    firstReplace = false;      // the depth of this batch is already written
                }
            }

            for (size_t layer = 0; layer < layers.size(); ++layer)
            {
                const WxlGhostState& st = states_[layers[layer]];
                // the effect's texture on the batch's environment maps: unit 0 is read by the normal in place of the model's own texture, unit 1's is added to the color.
                // Needs the surface's normals; a layer with no texture draws the batch as it is
                const bool envLayer = envUnits && st.textureMode == 1 && st.overlayTexture && st.overlayIntensity > 0.0f && pendingVs_->shape.normal && EnsureEnvShader(dev);
                const bool envFirst = envLayer && (envUnits & kEnvUnit0) != 0;
                // TextureMode 0: the texture is a layer of its own, added to the color on stage 1 (the pixel shader's second-unit term); its brightness goes through the layer's alpha,
                // which carries the fresnel sheen, so the rim brightens it as it does the rest of the effect
                const bool addLayer = addTex && st.textureMode == 0 && st.overlayTexture && st.overlayIntensity > 0.0f && EnsureEnvShader(dev);
                const bool envSecond = (envLayer && (envUnits & kEnvUnit1) != 0) || addLayer;
                const bool useEnvShader = envLayer || addLayer;
                IDirect3DBaseTexture9* envTex = useEnvShader ? static_cast<IDirect3DBaseTexture9*>(st.overlayTexture) : nullptr;
                dev->SetPixelShader(useEnvShader ? psEnv_ : ps_);
                if (envUnits || addTex)
                {
                    bindStage(0, envFirst ? envTex : nullptr);
                    bindStage(1, envSecond ? envTex : nullptr);
                }
                if (useEnvShader)
                {
                    const float ce[2][4] = { { envFirst ? 1.0f : 0.0f, st.overlayU, st.overlayV, envSecond ? 1.0f : 0.0f }, { st.overlayIntensity, addLayer ? 1.0f : 0.0f, 0.0f, 0.0f } };
                    dev->SetPixelShaderConstantF(18, &ce[0][0], 2);
                }
                const bool sheen = st.type == WXL_GHOST_TYPE_FRESNEL && pendingVs_->shape.normal;
                const float psParams[3][4] = {
                    { ArgbChannel(st.colorArgb, 16), ArgbChannel(st.colorArgb, 8), ArgbChannel(st.colorArgb, 0), st.alpha },
                    { st.fresnelPower, sheen ? st.fresnelIntensity : 0.0f, b.ok ? st.ramp : 0.0f, alphaRef },
                    { o_.brightness, b.ok ? b.zMin : 0.0f, b.ok ? 1.0f / (b.zMax - b.zMin) : 0.0f, st.keepColors ? 1.0f : 0.0f },
                };
                dev->SetPixelShaderConstantF(kPsTintReg, &psParams[0][0], 3);
                const float flatParams[4] = { flatOk_ ? o_.flatCurvature : 0.0f, flatOk_ && o_.flatDebug ? 1.0f : 0.0f, 0.0f, 0.0f };
                dev->SetPixelShaderConstantF(13, flatParams, 1);
                const float sheenColor[4] = { ArgbChannel(st.fresnelColorArgb, 16), ArgbChannel(st.fresnelColorArgb, 8), ArgbChannel(st.fresnelColorArgb, 0), st.fresnelColorArgb ? 1.0f : 0.0f };
                dev->SetPixelShaderConstantF(14, sheenColor, 1);
                dev->SetPixelShaderConstantF(15, blendParams, 1);

                if (st.keepModel)
                {
                    dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
                    dev->SetRenderState(D3DRS_DEPTHBIAS, keepBiasBits);
                    dev->SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, keepSlopeBits);
                    if (dedupe) dev->SetRenderState(D3DRS_ZFUNC, zFunc);
                }
                else
                {
                    // replaces the model: the client's state (an earlier layer that kept it changed these)
                    dev->SetRenderState(D3DRS_ZWRITEENABLE, dedupe ? FALSE : zWrite0);
                    dev->SetRenderState(D3DRS_DEPTHBIAS, bias0);
                    dev->SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, slope0);
                    if (dedupe) dev->SetRenderState(D3DRS_ZFUNC, strictFunc);     // not where the mesh's earlier material is
                }

                if (!st.keepModel && prepass && firstReplace && !dedupe)
                {
                    // depth only: the nearest layer of the batch is what the color pass then keeps
                    dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
                    dev->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
                    dev->DrawIndexedPrimitive(prim, a.baseVertex, a.minIndex, a.numVerts, a.startIndex, a.primCount);
                    dev->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA);
                    dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
                    dev->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
                }
                dev->DrawIndexedPrimitive(prim, a.baseVertex, a.minIndex, a.numVerts, a.startIndex, a.primCount);
                if (!st.keepModel) { firstReplace = false; if (dedupe) dedupeDrawn = true; }
                ++frameDraws_;
            }

            if (dedupeDrawn)
            {
                // the depth of what this material drew (only where it passed the strict test, so only what is its own), for the materials after it
                dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
                dev->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
                dev->SetRenderState(D3DRS_ZFUNC, strictFunc);
                dev->SetRenderState(D3DRS_DEPTHBIAS, bias0);
                dev->SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, slope0);
                dev->DrawIndexedPrimitive(prim, a.baseVertex, a.minIndex, a.numVerts, a.startIndex, a.primCount);
                dev->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA);
            }
            if (mesh && cls == Blend::Opaque) mesh->opaqueShell = true;
            if (o_.debug && secondary && wxl::LogThrottle("ghost.mesh", 4, 2000))
                wxl::LogCat(kLog, "a later material of a mesh (%s): %s", cls == Blend::Alpha ? "alpha-blended" : "opaque or alpha-tested",
                            dedupe ? "drawn only where the earlier material left it uncovered" : (cls == Blend::Alpha ? "its layer's alpha puts back what the client's draw covered" : "drawn as it is"));

            if (o_.debug && !diagnosed_)
            {
                // once: what the vertex shader read, for the first ghost batch (the client's constants as they stand now)
                diagnosed_ = true;
                float c[4][4] = {}, bones[3][4] = {};
                dev->GetVertexShaderConstantF(kProjReg, &c[0][0], 4);
                dev->GetVertexShaderConstantF(kBoneReg, &bones[0][0], 3);
                wxl::LogCat(kLog, "first ghost batch: projection c2..c5 = [%.3f %.3f %.3f %.3f] [%.3f %.3f %.3f %.3f] [%.3f %.3f %.3f %.3f] [%.3f %.3f %.3f %.3f]",
                            c[0][0], c[0][1], c[0][2], c[0][3], c[1][0], c[1][1], c[1][2], c[1][3], c[2][0], c[2][1], c[2][2], c[2][3], c[3][0], c[3][1], c[3][2], c[3][3]);
                wxl::LogCat(kLog, "first ghost batch: bone 0 c31..c33 = [%.3f %.3f %.3f %.3f] [%.3f %.3f %.3f %.3f] [%.3f %.3f %.3f %.3f], model height z %.3f..%.3f (%s), %u verts, %u prims",
                            bones[0][0], bones[0][1], bones[0][2], bones[0][3], bones[1][0], bones[1][1], bones[1][2], bones[1][3], bones[2][0], bones[2][1], bones[2][2], bones[2][3],
                            b.zMin, b.zMax, b.ok ? "known" : "UNKNOWN: no ramp", a.numVerts, a.primCount);
            }
            // `saved` puts the whole device state back as this scope ends
        }

        static constexpr uint32_t kMaxStates = 256;      // a unit with effects that have an application point has a set of layers for each group of its parts
        WxlGhostState states_[kMaxStates] = {};
        uint32_t count_ = 0;
        bool     active_ = false;
        std::unordered_map<void*, std::vector<int>> match_;
        std::unordered_map<void*, Bounds> bounds_;
        IDirect3DPixelShader9* ps_ = nullptr;
        IDirect3DPixelShader9* psEnv_ = nullptr;        // the pixel shader with the environment textures
        bool psEnvFailed_ = false;
        IDirect3DPixelShader9* psUnderEnv_ = nullptr;   // the model underneath (KeepModel 3), with them
        bool psUnderEnvFailed_ = false;
        IDirect3DPixelShader9* psUnder_ = nullptr;   // KeepModel 3: the model underneath
        bool psUnderFailed_ = false;
        bool flatOk_ = false;           // the pixel shader is the ps_2_a one that can tell flat surfaces
        bool psFailed_ = false;
        std::unordered_map<std::string, VsEntry> vs_;
        void*    pendingModel_ = nullptr;
        const std::vector<int>* pendingLayers_ = nullptr;
        VsEntry* pendingVs_ = nullptr;
        Blend    pendingBlend_ = Blend::Opaque;
        bool     pendingSrcAlpha_ = false;
        bool     pendingAlphaTest_ = true;
        uint32_t pendingEnv_ = 0;           // the environment-mapped units of the batch (kEnvUnit0 / kEnvUnit1)
        // What SwapNativeEnv changed for the client's own draw, to put back in OnBatch
        struct NativeSwap
        {
            struct Unit { bool set = false; IDirect3DBaseTexture9* tex = nullptr; DWORD addrU = 0, addrV = 0; };
            struct Matrix { bool set = false; uint32_t reg = 0; float old[8] = {}; };
            bool active = false;
            IDirect3DDevice9* dev = nullptr;
            Unit unit[2];
            Matrix matrix[2];
        } swap_;
        // The materials of a mesh: batches of one model that draw the same triangles (a mesh with an opaque material, an additive sheen and an alpha overlay
        // is drawn three times). Kept for the frame: what the first opaque material of a mesh has drawn is what the later ones are judged against.
        struct MeshKey
        {
            void* model; int32_t baseVertex; uint32_t minIndex, numVerts, startIndex, primCount;
            bool operator==(const MeshKey& o) const { return model == o.model && baseVertex == o.baseVertex && minIndex == o.minIndex && numVerts == o.numVerts && startIndex == o.startIndex && primCount == o.primCount; }
        };
        struct MeshKeyHash
        {
            size_t operator()(const MeshKey& k) const
            {
                size_t h = reinterpret_cast<size_t>(k.model);
                for (uint64_t v : { static_cast<uint64_t>(static_cast<uint32_t>(k.baseVertex)), static_cast<uint64_t>(k.minIndex), static_cast<uint64_t>(k.numVerts), static_cast<uint64_t>(k.startIndex), static_cast<uint64_t>(k.primCount) })
                    h = h * 1099511628211ull ^ static_cast<size_t>(v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2));
                return h;
            }
        };
        struct MeshState { bool opaqueShell = false; };    // a layer was drawn for an opaque (or alpha-tested) material of the mesh
        std::unordered_map<MeshKey, MeshState, MeshKeyHash> meshes_;
        uint32_t frameDraws_ = 0;
        bool     diagnosed_ = false;
        uint64_t iniStamp_ = 0;
        Options  o_;
    };

    bool Start()
    {
        if (IniInt("Enabled", 1) == 0)
        {
            wxl::LogCat(kLog, "ghost effects off ([Ghost] Enabled=0): the effects of VisualEffectsExtra.csv are not drawn");
            return false;
        }
        static Ghost s_ghost;
        wxl::LogCat(kLog, "ghost effects ready: they draw once a unit has an effect (VisualEffectsExtra.csv + SpellVisualExtra.csv)");
        return true;
    }
}
