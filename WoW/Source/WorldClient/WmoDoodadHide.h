// WXL: switch that stops the doodads of WMOs (the models standing inside WMO groups: lamps, banners, props) from being drawn.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Event.h)
//
//   [WMO]
//   HideDoodads=0      ; 1 = no doodad of any WMO is drawn
//
// Read on every call (cheap: the ini is an in-memory snapshot), so it can be flipped while playing, including for WMOs that are
// already loaded. The doodads still load; they are only left out of the draw lists. That means no draw submission, no animation
// update, no lights and no mouse picking for them (CWorldScene::AddDoodadDefs and CWorldScene::CullDoodadsInterior, the only two
// ways a WMO group's doodads reach the scene, return at once). Doodads of the terrain (ADT) and creatures / game objects are
// not touched.
#pragma once

#include <cstdint>

#include "Engine/Source/WXL/Ini.h"

namespace wxl::wmodoodads
{
    inline bool Hidden()
    {
        static uint32_t s_generation = ~0u;
        static bool s_hidden = false;
        const uint32_t generation = wxl::ini::Generation();

        if (generation != s_generation) {
            s_generation = generation;
            s_hidden = wxl::ini::GetBool("WMO", "HideDoodads", false);
        }

        return s_hidden;
    }
}
