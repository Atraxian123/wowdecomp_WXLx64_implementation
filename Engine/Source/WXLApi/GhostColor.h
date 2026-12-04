// The ghost effects' color that shifts over time (ColorLevel -1 / FresnelColorLevel -1 of VisualEffectsExtra.csv), with no engine in it.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)
//
// Tested on its own (Tools/WxlModuleTest/ghost_table_test.cpp).
#pragma once

#include <cstdint>

namespace wxl::api
{
    /// The color of a shifting effect `ageMs` after its layer began: it goes level 0 -> 1 -> 2 -> back to 0 and round again, a full round taking
    /// `periodMs` (so each of the three legs takes a third of it), blending the channels linearly. It starts on level 0. `levels` are 0xAARRGGBB;
    /// the result's alpha is the blend of theirs. A period of 0 gives level 0.
    inline uint32_t ShiftedColor(const uint32_t levels[3], uint32_t periodMs, uint32_t ageMs)
    {
        if (!periodMs) return levels[0];

        // where on the round: 0 .. 3, the whole part is the leg and the rest how far along it
        const uint64_t into = static_cast<uint64_t>(ageMs % periodMs) * 3u;
        const uint32_t leg = static_cast<uint32_t>(into / periodMs);              // 0, 1 or 2
        const uint32_t part = static_cast<uint32_t>(into % periodMs);             // 0 .. periodMs - 1
        const uint32_t from = levels[leg], to = levels[(leg + 1) % 3];

        uint32_t out = 0;
        for (int shift = 0; shift < 32; shift += 8)
        {
            const uint32_t a = (from >> shift) & 0xFFu, b = (to >> shift) & 0xFFu;
            const int64_t mixed = static_cast<int64_t>(a) * periodMs + (static_cast<int64_t>(b) - static_cast<int64_t>(a)) * part;
            out |= static_cast<uint32_t>((mixed + periodMs / 2) / periodMs) << shift;      // rounded to the nearest
        }
        return out;
    }
}
