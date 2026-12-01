// WXL cast animation scaling switches. See CastAnim.h.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Event.h)

#include "Engine/Source/WXL/CastAnim.h"

#include "Engine/Source/WXL/Ini.h"
#include "Engine/Source/WXL/Log.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

namespace wxl::castanim
{
    namespace
    {
        int   IniInt(const char* section, const char* key, int def) { return wxl::ini::GetInt(section, key, def); }
        float IniFloat(const char* section, const char* key, float def) { return wxl::ini::GetFloat(section, key, def); }

        struct Config
        {
            bool scalePrecast = false;
            float minSpeed = 0.5f;
            float maxSpeed = 2.0f;
            bool loopShorter = false;
            bool debug = false;

            Config()
            {
                scalePrecast = IniInt("Animation", "ScalePrecastToCastTime", 0) != 0;
                minSpeed = IniFloat("Animation", "PrecastMinSpeed", 0.5f);
                maxSpeed = IniFloat("Animation", "PrecastMaxSpeed", 2.0f);
                loopShorter = IniInt("Animation", "LoopShorterAnimations", 0) != 0;
                debug = IniInt("Animation", "Debug", 0) != 0;

                // A zero, negative or inverted range would stall the animation or divide by zero later.
                if (!(minSpeed > 0.0f)) minSpeed = 0.5f;
                if (!(maxSpeed >= minSpeed)) maxSpeed = minSpeed;

                if (scalePrecast)
                    wxl::LogCat("ANIM", "precast animation scaled to cast time (speed %.2f..%.2f), shorter animations %s", minSpeed, maxSpeed, loopShorter ? "looped (slowed by negative haste first)" : "fitted too");
                else
                    wxl::LogCat("ANIM", "precast animation: stock behaviour ([Animation] ScalePrecastToCastTime is 0 or absent)");
            }
        };

        // The switches as the ini has them now. Rebuilt when the ini changes (a save, or a console override); the old
        // Config is left in place, never freed, because a thread that fetched it a moment ago may still be reading it.
        const Config& Cfg()
        {
            static std::atomic<const Config*> current{nullptr};
            static std::atomic<uint32_t> seen{0xFFFFFFFFu};
            static std::mutex m;
            const uint32_t gen = wxl::ini::Generation();
            if (seen.load(std::memory_order_acquire) != gen || !current.load(std::memory_order_acquire))
            {
                std::lock_guard<std::mutex> lock(m);
                if (seen.load(std::memory_order_relaxed) != gen || !current.load(std::memory_order_relaxed))
                {
                    current.store(new Config(), std::memory_order_release);
                    seen.store(gen, std::memory_order_release);
                }
            }
            return *current.load(std::memory_order_acquire);
        }
    }

    bool ScalePrecastEnabled() { return Cfg().scalePrecast; }
    float PrecastMinSpeed() { return Cfg().minSpeed; }
    float PrecastMaxSpeed() { return Cfg().maxSpeed; }
    bool LoopShorterAnimations() { return Cfg().loopShorter; }
    bool Debug() { return Cfg().debug; }

    void LogPrecastDecision(uint32_t spellId, uint32_t animId, uint32_t durationMs, int32_t castTimeMs, float castSpeedMod, float speedBefore, float speedAfter)
    {
        const Config& c = Cfg();
        if (!c.debug) return;
        const char* why = "scaled";
        if (durationMs == 0) why = "no sequence length: left as it was";
        else if (castTimeMs <= 0) why = "no cast time (instant): left as it was";
        else if (castTimeMs == 0x7FFFFFFF) why = "cast time is the until-cancelled placeholder: left as it was";
        else if (c.loopShorter && static_cast<double>(durationMs) * (castSpeedMod > 1.0f ? castSpeedMod : 1.0f) <= static_cast<double>(castTimeMs))
            why = "LoopShorterAnimations=1 and it fits: authored speed (slowed only by negative haste), it loops";
        else
        {
            const float wanted = static_cast<float>(durationMs) / static_cast<float>(castTimeMs);
            if (wanted < c.minSpeed) why = "fitted, but held at PrecastMinSpeed";
            else if (wanted > c.maxSpeed) why = "fitted, but held at PrecastMaxSpeed";
            else why = "fitted exactly to the cast time";
        }
        wxl::LogCat("ANIM", "precast animation %u of spell %u: sequence %u ms, cast time %d ms (cast speed modifier %.3f), limits %.2f..%.2f, loop mode %d: speed %.3f -> %.3f (%s)",
                    animId, spellId, durationMs, castTimeMs, castSpeedMod, c.minSpeed, c.maxSpeed, c.loopShorter ? 1 : 0, speedBefore, speedAfter, why);
    }

    void LogCastingAnim(uint32_t castSpellId, uint32_t channelSpellId, uint32_t animId, int32_t behaviorId, int32_t behaviorClass, bool castingFlag, float speed)
    {
        if (!Cfg().debug) return;
        wxl::LogCat("ANIM", "animation %u (behavior %d, class %d%s) started while casting: spell %u, channel %u, casting flag %d, speed %.3f", animId, behaviorId, behaviorClass,
                    behaviorClass == 31 ? ", precast: can be scaled" : ", not a precast class: never scaled", castSpellId, channelSpellId, castingFlag ? 1 : 0, speed);
    }

    void LogPrecastSkipped(uint32_t spellId, uint32_t animId, const char* reason)
    {
        if (!Cfg().debug) return;
        wxl::LogCat("ANIM", "precast animation %u (spell %u) not scaled: %s", animId, spellId, reason);
    }
}
