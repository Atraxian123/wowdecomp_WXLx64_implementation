#include "WoW/Source/WorldClient/ViewDistance.h"

#include "WoW/Source/WorldClient/World.h"
#include "WoW/Source/WorldClient/WorldParam.h"
#include "Engine/Source/ConsoleBase/ConsoleVar.h"
#include "Engine/Source/WXL/Ini.h"
#include "Engine/Source/WXL/Log.h"

#include <algorithm>

namespace {
    // The world is sorted into 64 distance buckets of 33.33 yards (CSortTable): nothing past 2133 is drawn.
    constexpr float kMaxFarClip = sizeof(void*) == 8 ? 2100.0f : 1583.0f;     // 32 bit: address space
    constexpr float kMinFarClip = 550.0f / 3.0f;                              // the client's own minimum
    constexpr float kMaxClutter = 300.0f;                                     // the client stops at 140

    struct Settings {
        float farClip = 0.0f, modelScale = 1.0f, clutterDistance = 0.0f;      // 0: keep the game's value
        int32_t clutterDensity = 0;
        bool enabled = false, scaleFog = true;
    };

    // Re-read on demand: the first far clip is asked for while the map loads, before any world frame.
    const Settings& Get() {
        static Settings s;
        static uint32_t seen = ~0u;
        const uint32_t generation = wxl::ini::Generation();

        if (generation != seen) {
            seen = generation;
            s = Settings();
            s.enabled = wxl::ini::GetBool("ViewDistance", "Enabled", false);

            if (s.enabled) {
                const float farClip = wxl::ini::GetFloat("ViewDistance", "FarClip", 0.0f);
                const float clutter = wxl::ini::GetFloat("ViewDistance", "GroundClutterDistance", 0.0f);
                const int32_t density = wxl::ini::GetInt("ViewDistance", "GroundClutterDensity", 0);

                s.farClip = farClip > 0.0f ? std::clamp(farClip, kMinFarClip, kMaxFarClip) : 0.0f;
                s.modelScale = std::clamp(wxl::ini::GetFloat("ViewDistance", "ModelDistance", 1.0f), 0.5f, 8.0f);
                s.clutterDistance = clutter > 0.0f ? std::min(clutter, kMaxClutter) : 0.0f;
                s.clutterDensity = density > 0 ? std::clamp(density, 16, 256) : 0;
                s.scaleFog = wxl::ini::GetBool("ViewDistance", "ScaleFog", true);
            }
        }

        return s;
    }
}

float ViewDistance::FarClip(float gameValue) {
    const Settings& s = Get();
    return s.farClip > 0.0f ? s.farClip : gameValue;
}

float ViewDistance::ModelScale() {
    return Get().modelScale;
}

float ViewDistance::ClutterDistance(float gameValue) {
    const Settings& s = Get();
    return s.clutterDistance > 0.0f ? s.clutterDistance : gameValue;
}

int32_t ViewDistance::ClutterDensity(int32_t gameValue) {
    const Settings& s = Get();
    return s.clutterDensity > 0 ? s.clutterDensity : gameValue;
}

uint32_t ViewDistance::ClutterBufferPairs(float distance) {
    // The client's 128 pairs up to its own maximum distance, then more with the area, capped (about 155 KB a pair).
    // Past the pool a batch is rebuilt every frame: correct, only slower.
    if (distance <= 140.0f) {
        return 128;
    }

    const float ratio = distance / 140.0f;
    return std::min(static_cast<uint32_t>(128.0f * ratio * ratio), 512u);
}

float ViewDistance::FogScale(float farClip, float gameFarClip) {
    const Settings& s = Get();

    if (!s.scaleFog || s.farClip <= 0.0f || gameFarClip <= 0.0f) {
        return 1.0f;
    }

    return std::max(farClip / gameFarClip, 1.0f);
}

void ViewDistance::Update() {
    static uint32_t applied = ~0u;
    const uint32_t generation = wxl::ini::Generation();

    if (generation == applied || !CWorldParam::cvar_farClip || !CWorldParam::cvar_environmentDetail
        || !CWorldParam::cvar_groundEffectDist || !CWorldParam::cvar_groundEffectDensity) {
        return;
    }

    applied = generation;

    // Each setter asks this file again, so handing it the game's own value applies the ini, or restores the game's.
    World::SetFarClip(CWorldParam::cvar_farClip->m_floatValue);
    CWorldScene::ScaleFadeDist(std::clamp(CWorldParam::cvar_environmentDetail->m_floatValue, 0.5f, 1.5f));
    World::SetDetailDoodadDist(CWorldParam::cvar_groundEffectDist->m_floatValue);
    World::SetDetailDoodadDensity(CWorldParam::cvar_groundEffectDensity->m_intValue);

    const Settings& s = Get();

    if (s.enabled) {
        wxl::LogCat("VIEW", "far clip %.0f, model distance x%.2f, ground clutter %.0f at density %d",
                    World::s_farClip, s.modelScale, CWorld::detailDoodadDist, World::s_detailDoodadDensity);
    }
}
