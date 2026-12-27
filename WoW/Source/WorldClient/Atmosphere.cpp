#include "WoW/Source/WorldClient/Atmosphere.h"

#include "WoW/Source/WorldClient/DayNight.h"
#include "Engine/Source/Tempest/CImVector.h"
#include "Engine/Source/WXL/Ini.h"
#include "Engine/Source/WXL/Log.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace {
    enum Value {
        kFogBrightness, kFogSaturation, kFogColorMix, kFogDistance, kFogStart,
        kAmbientBrightness, kAmbientSaturation, kSunBrightness, kSunSaturation, kSkyBrightness, kSkySaturation,
        kFogR, kFogG, kFogB, kAmbientR, kAmbientG, kAmbientB, kSunR, kSunG, kSunB, kSkyR, kSkyG, kSkyB,
        kCount
    };

    struct Number { const char* key; float neutral, low, high; };
    const Number kNumbers[] = {     // in the order of Value
        { "FogBrightness", 1.0f, 0.0f, 3.0f }, { "FogSaturation", 1.0f, 0.0f, 3.0f }, { "FogColorMix", 0.0f, 0.0f, 1.0f },
        { "FogDistance", 1.0f, 0.1f, 4.0f }, { "FogStart", 0.0f, -1.0f, 1.0f },
        { "AmbientBrightness", 1.0f, 0.0f, 3.0f }, { "AmbientSaturation", 1.0f, 0.0f, 3.0f },
        { "SunBrightness", 1.0f, 0.0f, 3.0f }, { "SunSaturation", 1.0f, 0.0f, 3.0f },
        { "SkyBrightness", 1.0f, 0.0f, 3.0f }, { "SkySaturation", 1.0f, 0.0f, 3.0f },
    };
    const char* const kColors[] = { "FogColor", "AmbientTint", "SunTint", "SkyTint" };    // from kFogR, three each

    struct State {
        uint32_t generation = ~0u, zone = ~0u;
        bool enabled = false, log = false, started = false, active = false;
        float target[kCount] = {}, now[kCount] = {};
        std::chrono::steady_clock::time_point nextLog{};
    } s;

    int volumetricFrames = 0;   // counts down, so the client's fog returns when the module stops drawing

    void Read(const char* section) {
        for (int i = 0; i < kFogR; i++) {
            const Number& n = kNumbers[i];
            s.target[i] = std::clamp(wxl::ini::GetFloat(section, n.key, s.target[i]), n.low, n.high);
        }

        for (int i = 0; i < 4; i++) {
            char text[16] = {};
            if (!wxl::ini::GetString(section, kColors[i], text, sizeof(text))) continue;
            char* end = nullptr;
            const unsigned long rgb = std::strtoul(text, &end, 16);
            if (end != text + 6) continue;
            s.target[kFogR + 3 * i] = ((rgb >> 16) & 0xFF) / 255.0f;
            s.target[kFogR + 3 * i + 1] = ((rgb >> 8) & 0xFF) / 255.0f;
            s.target[kFogR + 3 * i + 2] = (rgb & 0xFF) / 255.0f;
        }
    }

    void Load(uint32_t zone) {
        for (int i = 0; i < kFogR; i++) s.target[i] = kNumbers[i].neutral;
        for (int i = kFogR; i < kCount; i++) s.target[i] = 1.0f;

        s.enabled = wxl::ini::GetBool("Atmosphere", "Enabled", false);
        s.log = wxl::ini::GetBool("Atmosphere", "Log", false);

        if (s.enabled) {
            Read("Atmosphere");
            Read(("Atmosphere.Zone." + std::to_string(zone)).c_str());   // keys given here replace the global ones
        }
    }

    // Saturation, then brightness and tint.
    void Adjust(CImVector& color, float saturation, float brightness, const float* tint) {
        const float r = color.r / 255.0f, g = color.g / 255.0f, b = color.b / 255.0f;
        const float grey = 0.2126f * r + 0.7152f * g + 0.0722f * b;
        auto channel = [&](float c, float t) {
            return static_cast<uint8_t>(std::clamp((grey + (c - grey) * saturation) * brightness * t, 0.0f, 1.0f) * 255.0f + 0.5f);
        };
        color.r = channel(r, tint ? tint[0] : 1.0f);
        color.g = channel(g, tint ? tint[1] : 1.0f);
        color.b = channel(b, tint ? tint[2] : 1.0f);
    }
}

void Atmosphere::Grade(DayNight::CurrentLight& bands, uint32_t zoneId, float deltaSec) {
    const uint32_t generation = wxl::ini::Generation();
    const bool saved = generation != s.generation;

    if (saved || zoneId != s.zone) {
        s.generation = generation;
        s.zone = zoneId;
        Load(zoneId);
    }

    // A save shows at once; crossing into another zone eases over about two seconds.
    const float step = saved || !s.started ? 1.0f : std::clamp(1.0f - std::exp(-deltaSec * 2.0f), 0.0f, 1.0f);
    s.started = true;
    s.active = false;

    for (int i = 0; i < kCount; i++) {
        s.now[i] += (s.target[i] - s.now[i]) * step;
        const float neutral = i < kFogR ? kNumbers[i].neutral : 1.0f;
        // FogColor on its own does nothing until FogColorMix is above 0.
        if (!(i >= kFogR && i <= kFogB) && std::fabs(s.now[i] - neutral) > 0.001f) s.active = true;
    }

    if (s.log && std::chrono::steady_clock::now() >= s.nextLog) {
        s.nextLog = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        const CImVector& fog = bands.m_skyColors[5];
        wxl::LogCat("ATMOS", "zone %u, DBC fog %02X%02X%02X end %.0f start x%.2f, ambient %02X%02X%02X, sun %02X%02X%02X",
                    zoneId, fog.r, fog.g, fog.b, bands.m_fogEnd, bands.m_fogStartMul,
                    bands.m_ambient.r, bands.m_ambient.g, bands.m_ambient.b,
                    bands.m_diffuse.r, bands.m_diffuse.g, bands.m_diffuse.b);
    }

    if (!s.active) return;

    Adjust(bands.m_ambient, s.now[kAmbientSaturation], s.now[kAmbientBrightness], &s.now[kAmbientR]);
    Adjust(bands.m_diffuse, s.now[kSunSaturation], s.now[kSunBrightness], &s.now[kSunR]);

    for (int i = 0; i < 5; i++) {
        Adjust(bands.m_skyColors[i], s.now[kSkySaturation], s.now[kSkyBrightness], &s.now[kSkyR]);
    }

    // Sky colour 5 is the fog colour: first moved toward FogColor, then graded.
    CImVector& fog = bands.m_skyColors[5];
    const float mix = s.now[kFogColorMix];
    fog.r = static_cast<uint8_t>(fog.r + (s.now[kFogR] * 255.0f - fog.r) * mix + 0.5f);
    fog.g = static_cast<uint8_t>(fog.g + (s.now[kFogG] * 255.0f - fog.g) * mix + 0.5f);
    fog.b = static_cast<uint8_t>(fog.b + (s.now[kFogB] * 255.0f - fog.b) * mix + 0.5f);
    Adjust(fog, s.now[kFogSaturation], s.now[kFogBrightness], nullptr);
}

void Atmosphere::Range(float& start, float& end) {
    if (s.active) {
        const float mul = end != 0.0f ? start / end : 0.0f;
        end *= s.now[kFogDistance];
        start = end * std::clamp(mul + s.now[kFogStart], -1.0f, 0.99f);
    }

    // The thin band left still hides geometry popping in at the far clip.
    if (volumetricFrames > 0) {
        volumetricFrames--;
        start = end * 0.92f;
    }
}

void Atmosphere::VolumetricFogDrawn() {
    volumetricFrames = 3;
}
