// Ground decals (projected textures): which WMO faces they may land on. See DecalQuery.h.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Event.h)

#include "Engine/Source/WXL/DecalQuery.h"
#include "Engine/Source/WXL/Ini.h"

#include "Engine/Source/WXL/Log.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <cstdio>
#include <cstring>

namespace wxl::decals
{
    namespace
    {
        // WXLSetup.ini sits in the WXL folder beside the client executable; a copy left beside the executable is still
        // read. The lookup is repeated here as in the other WXLCore files that read the ini.
        int IniInt(const char* section, const char* key, int def)
        {
            return wxl::ini::GetInt(section, key, def);   // the central snapshot (and the console's overrides)
        }
    }

    bool WmoCollisionFaces()
    {
        static const bool on = [] {
            const bool v = IniInt("Decals", "WmoCollisionFaces", 1) != 0;
            wxl::LogCat("DECAL", "ground decals: WMO faces flagged both render and collision %s ([Decals] WmoCollisionFaces)", v ? "count" : "are skipped, as in the stock client");
            return v;
        }();
        return on;
    }

    bool ProjectedTextureBorder()
    {
        static const bool on = [] {
            const bool v = IniInt("Decals", "ProjectedTextureBorder", 1) != 0;
            wxl::LogCat("DECAL", "projected textures: %s ([Decals] ProjectedTextureBorder)", v ? "transparent outside their rectangle, for blends that allow it" : "clamped, as in the stock client");
            return v;
        }();
        return on;
    }

    namespace
    {
        bool g_projectedBorderActive = false;
    }

    bool ProjectedBorderActive() { return g_projectedBorderActive; }
    void SetProjectedBorderActive(bool active) { g_projectedBorderActive = active; }
}
