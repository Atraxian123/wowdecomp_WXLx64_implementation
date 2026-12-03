// Host test of the ghost effect table: the library, the sources of one unit, which one shows, fades. Engine-free.
// Build and run: Tools/WxlModuleTest/run_ghost_tests.sh
#include "Engine/Source/WXLApi/GhostTable.h"

#include <cstdio>

using wxl::api::GhostTable;

static int g_fail = 0;
static void Check(bool ok, const char* what) { std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what); if (!ok) ++g_fail; }

static WxlGhostEffect Fx(uint32_t id, float alpha, uint32_t fade, uint32_t type = 0)
{
    WxlGhostEffect e = {};
    e.id = id; e.alpha = alpha; e.fadeMs = fade; e.type = type; e.colorArgb = 0xFF336699u;
    return e;
}

int main()
{
    GhostTable t;
    GhostTable::Shown shown[8];
    std::printf("library\n");
    { WxlGhostEffect fx[] = { Fx(1, 0.5f, 0), Fx(2, 0.8f, 1000, WXL_GHOST_TYPE_FRESNEL) }; t.SetEffects(fx, 2); }
    Check(t.Known(1) && t.Known(2) && !t.Known(3), "the library knows its ids");
    Check(!t.Apply(100, 1, 3, 0, 0), "an unknown effect id is refused");
    Check(!t.Apply(0, 1, 1, 0, 0), "unit 0 is refused");

    std::printf("one source\n");
    Check(t.Apply(100, 1, 1, 0, 1000), "apply effect 1 on unit 100");
    Check(t.Resolve(1500, shown, 8) == 1 && shown[0].unit == 100 && shown[0].fx->id == 1 && shown[0].fade == 1.0f, "it shows, no fade");
    t.Release(100, 1, 2000);
    Check(t.Resolve(2000, shown, 8) == 0, "released with no fade: gone at once");
    Check(t.Entries() == 0, "and dropped");

    std::printf("fade\n");
    t.Apply(100, 1, 2, 0, 5000);
    t.Resolve(5000, shown, 8);
    Check(t.Resolve(5500, shown, 8) == 1 && shown[0].fade > 0.49f && shown[0].fade < 0.51f, "halfway through the fade in");
    Check(t.Resolve(6000, shown, 8) == 1 && shown[0].fade == 1.0f, "faded in");
    t.Release(100, 1, 7000);
    Check(t.Resolve(7500, shown, 8) == 1 && shown[0].fade > 0.49f && shown[0].fade < 0.51f, "halfway through the fade out");
    Check(t.Resolve(8000, shown, 8) == 0, "faded out and gone");

    std::printf("duration\n");
    t.Apply(200, 5, 2, 1000, 10000);
    Check(t.Resolve(10500, shown, 8) == 1, "within its duration");
    Check(t.Resolve(11500, shown, 8) == 1 && shown[0].fade < 1.0f, "past the duration it fades out");
    Check(t.Resolve(12100, shown, 8) == 0, "then it is gone");

    std::printf("several sources on one unit\n");
    t.Apply(300, 1, 1, 0, 20000);
    t.Apply(300, 2, 2, 0, 21000);
    Check(t.Resolve(21500, shown, 8) == 1 && shown[0].fx->id == 2, "the latest started shows");
    t.Release(300, 2, 22000);
    Check(t.Resolve(23500, shown, 8) == 1 && shown[0].fx->id == 1 && shown[0].fade == 1.0f, "when it has ended the earlier one is back");
    t.Release(300, 1, 24000);
    Check(t.Resolve(24100, shown, 8) == 0, "and when that ends the unit has none");

    std::printf("same source again\n");
    t.Apply(400, 1, 1, 0, 30000);
    Check(t.Apply(400, 1, 2, 0, 30500), "the same source takes another effect");
    Check(t.Entries() == 1, "still one entry");
    Check(t.Resolve(30600, shown, 8) == 1 && shown[0].fx->id == 2, "the new effect shows");
    t.Release(400, 1, 31000);
    t.Apply(400, 1, 2, 0, 31200);
    Check(t.Resolve(32500, shown, 8) == 1 && shown[0].fade == 1.0f, "applied again while ending: it starts over");

    std::printf("units and limits\n");
    t.Clear();
    t.Apply(1, 1, 1, 0, 40000); t.Apply(2, 1, 1, 0, 40000); t.Apply(3, 1, 1, 0, 40000);
    Check(t.Resolve(40100, shown, 8) == 3, "three units show");
    Check(t.Resolve(40100, shown, 2) == 2, "max limits the answer");
    { WxlGhostEffect fx[] = { Fx(1, 0.5f, 0) }; t.SetEffects(fx, 1); }
    Check(t.Resolve(40200, shown, 8) == 3, "a library change keeps the entries of effects it still has");
    t.SetEffects(nullptr, 0);
    Check(t.Resolve(40300, shown, 8) == 0 && t.Entries() == 0, "an empty library ends everything");

    std::printf("\n%s\n", g_fail ? "FAILED" : "all passed");
    return g_fail ? 1 : 0;
}
