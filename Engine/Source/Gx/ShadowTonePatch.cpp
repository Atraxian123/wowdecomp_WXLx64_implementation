// The stock ps_3_0 terrain, WMO and M2 shaders all turn "how lit is this pixel" (s: 1 lit, 0 in shadow) into brightness
// with one instruction:   mad d, s, 0.3, 0.7      and end with the fog blend:   mad oC0.xyz, fog, colorMinusFog, fogColor
// The patch adds, around the first:     d -= (1 - s) * c220.x
// and before the second:                colour += (colour - luma) * (1 - s) * c220.y
// Lit pixels (s = 1) are unchanged. s holds the live shadow map and, on terrain, the baked shadow too.

#include "Engine/Source/Gx/ShadowTonePatch.h"

#include <cmath>
#include <cstring>
#include <initializer_list>

namespace wxl::shadowtone
{
    namespace
    {
        constexpr uint32_t kVersionPs30 = 0xFFFF0300;
        constexpr uint32_t kEnd = 0x0000FFFF;
        constexpr uint32_t kComment = 0xFFFE;
        constexpr uint32_t kAdd = 2, kMad = 4, kMul = 5, kDp3 = 8, kDef = 81;

        enum RegType : uint32_t { Temp = 0, Const = 2, ColorOut = 8 };

        // Free in every stock shader: they use r0..r7 and c0..c26.
        constexpr uint32_t kShadowTemp = 30, kColorTemp = 31, kWeights = 221;

        constexpr uint32_t kXYZW = 0xE4, kXXXX = 0x00, kYYYY = 0x55, kWWWW = 0xFF;
        constexpr uint32_t kNegate = 1u << 24;
        constexpr uint32_t kModifierMask = 0xFu << 24;

        uint32_t TypeOf(uint32_t t)    { return ((t >> 28) & 7) | ((t >> 8) & 0x18); }
        uint32_t NumberOf(uint32_t t)  { return t & 0x7FF; }
        uint32_t MaskOf(uint32_t t)    { return (t >> 16) & 0xF; }
        uint32_t SwizzleOf(uint32_t t) { return (t >> 16) & 0xFF; }

        uint32_t Register(RegType type, uint32_t number)
        {
            return 0x80000000u | ((type & 7u) << 28) | ((type & 0x18u) << 8) | number;
        }
        uint32_t Dst(RegType type, uint32_t number, uint32_t mask) { return Register(type, number) | (mask << 16); }
        uint32_t Src(RegType type, uint32_t number, uint32_t swizzle, uint32_t modifier = 0)
        {
            return Register(type, number) | (swizzle << 16) | modifier;
        }

        void Emit(std::vector<uint32_t>& out, uint32_t opcode, std::initializer_list<uint32_t> tokens)
        {
            out.push_back(opcode | (static_cast<uint32_t>(tokens.size()) << 24));
            out.insert(out.end(), tokens);
        }

        // The value a source token reads, if it is one component of a constant the shader defines itself.
        bool Defined(const uint32_t* const* defs, uint32_t token, float& value)
        {
            if (TypeOf(token) != Const || NumberOf(token) >= 32 || (token & kModifierMask) || !defs[NumberOf(token)])
                return false;
            const uint32_t swizzle = SwizzleOf(token);
            if (swizzle != (swizzle & 3) * 0x55) return false;
            std::memcpy(&value, defs[NumberOf(token)] + (swizzle & 3), sizeof(value));
            return true;
        }
    }

    bool Patch(const void* code, size_t bytes, std::vector<uint32_t>& out)
    {
        const size_t count = bytes / 4;
        if (!code || count < 2) return false;
        std::vector<uint32_t> in(count);
        std::memcpy(in.data(), code, count * 4);
        if (in[0] != kVersionPs30) return false;

        const uint32_t* defs[32] = {};
        size_t shade = 0, fog = 0;
        int shades = 0;

        for (size_t i = 1; i < count && in[i] != kEnd;)
        {
            const uint32_t opcode = in[i] & 0xFFFF;
            const size_t length = opcode == kComment ? (in[i] >> 16) & 0x7FFF : (in[i] >> 24) & 0xF;
            if (i + 1 + length > count) return false;

            if (opcode == kDef && length == 5 && NumberOf(in[i + 1]) < 32)
                defs[NumberOf(in[i + 1])] = &in[i + 2];
            else if (opcode == kMad && length == 4)
            {
                float a = 0.0f, b = 0.0f;
                if (Defined(defs, in[i + 3], a) && Defined(defs, in[i + 4], b) &&
                    std::fabs(a - 0.3f) < 0.001f && std::fabs(b - 0.7f) < 0.001f)
                {
                    shade = i;
                    ++shades;
                }
                const uint32_t dst = in[i + 1];
                if (TypeOf(dst) == ColorOut && NumberOf(dst) == 0 && MaskOf(dst) == 0x7) fog = i;
            }
            i += 1 + length;
        }

        if (shades != 1 || fog <= shade) return false;

        const uint32_t dst = in[shade + 1];
        const uint32_t lit = in[shade + 2];
        const uint32_t mask = MaskOf(dst);
        const uint32_t component = mask == 1 ? 0 : mask == 2 ? 1 : mask == 4 ? 2 : mask == 8 ? 3 : 4;
        const uint32_t color = in[fog + 3];
        const uint32_t fogColor = in[fog + 4];
        if (component > 3 || TypeOf(dst) != Temp || (lit & kModifierMask) || TypeOf(color) != Temp ||
            SwizzleOf(color) != kXYZW || (color & kModifierMask) || TypeOf(fogColor) != Const)
            return false;

        out.clear();
        out.reserve(count + 40);
        out.push_back(in[0]);

        const float weights[4] = { 0.2126f, 0.7152f, 0.0722f, 1.0f };   // luma, and a 1
        uint32_t w[4];
        std::memcpy(w, weights, sizeof(w));
        Emit(out, kDef, { Dst(Const, kWeights, 0xF), w[0], w[1], w[2], w[3] });

        for (size_t i = 1; i < count; ++i)
        {
            if (i == shade)   // r30.x = 1 - s, read before the mad may overwrite s
                Emit(out, kAdd, { Dst(Temp, kShadowTemp, 0x1), Src(Const, kWeights, kWWWW), lit | kNegate });

            if (i == shade + 5)   // the instruction after the mad
            {
                Emit(out, kMad, { dst, Src(Temp, kShadowTemp, kXXXX), Src(Const, kConstant, kXXXX, kNegate),
                                  Src(Temp, NumberOf(dst), component * 0x55) });
                Emit(out, kMul, { Dst(Temp, kShadowTemp, 0x2), Src(Temp, kShadowTemp, kXXXX), Src(Const, kConstant, kYYYY) });
            }

            if (i == fog)
            {
                const uint32_t rgb = Src(Temp, kColorTemp, kXYZW);
                Emit(out, kAdd, { Dst(Temp, kColorTemp, 0x7), color, fogColor });
                Emit(out, kDp3, { Dst(Temp, kColorTemp, 0x8), rgb, Src(Const, kWeights, kXYZW) });
                Emit(out, kAdd, { Dst(Temp, kColorTemp, 0x7), rgb, Src(Temp, kColorTemp, kWWWW, kNegate) });
                Emit(out, kMad, { Dst(Temp, NumberOf(color), 0x7), rgb, Src(Temp, kShadowTemp, kYYYY), color });
            }

            out.push_back(in[i]);
        }
        return true;
    }
}
