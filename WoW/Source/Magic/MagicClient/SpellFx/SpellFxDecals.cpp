#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxDecals.h"
#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxRender.h"

#include "Engine/Source/WXLApi/SpellAreaHost.h"

#include <cstring>

namespace spellfx::decals
{
    namespace
    {
        LookStack s_decals;
    }

    uint32_t Add(uint64_t unit, const float* position, const Look& look, bool once)
    {
        const uint32_t handle = s_decals.Add(unit, look, render::Now(), once);
        if (handle && position) s_decals.Place(handle, position);
        return handle;
    }

    void Remove(uint32_t handle) { s_decals.Remove(handle, render::Now()); }
    void Clear() { s_decals.Clear(); }

    void Render(uint32_t triFlags, uint32_t projectFlags)
    {
        const uint32_t now = render::Now();
        s_decals.Expire(now);

        for (const ActiveLook& active : s_decals.All()) {
            const Look& look = active.look;
            float position[3] = { active.position[0], active.position[1], active.position[2] };
            float facing = 0.0f;

            if (active.unit && !wxl::api::spellareahost::ObjectPose(active.unit, position, &facing)) continue;

            const float alpha = look.intensity * LookStack::Strength(active, now);
            void* texture = render::DecalTexture(look.texture.c_str());
            if (!texture || alpha <= 0.0f) continue;

            const float turn = look.spin * 3.14159265f / 180.0f * (static_cast<float>(now - active.start) / 1000.0f);

            WxlSpellAreaDraw draw;
            std::memset(&draw, 0, sizeof(draw));
            draw.structSize = sizeof(draw);
            draw.pos[0] = position[0];
            draw.pos[1] = position[1];
            draw.pos[2] = position[2];
            draw.half = look.radius;
            draw.facing = facing + turn;
            draw.rotate = 1;
            draw.r = static_cast<uint8_t>((look.colorA >> 16) & 0xFF);
            draw.g = static_cast<uint8_t>((look.colorA >> 8) & 0xFF);
            draw.b = static_cast<uint8_t>(look.colorA & 0xFF);
            draw.a = static_cast<uint8_t>((alpha > 1.0f ? 1.0f : alpha) * 255.0f + 0.5f);
            draw.triFlags = triFlags;
            draw.projectFlags = projectFlags;
            wxl::api::spellareahost::DrawTexture(&draw, texture);
        }
    }
}
