// Host test of the ghost effect table: the library, the sources of one unit, which one shows, fades. Engine-free.
// Build and run: Tools/WxlModuleTest/run_ghost_tests.sh
#include "Engine/Source/WXLApi/GhostColor.h"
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
    {
        const uint32_t n = t.Resolve(21500, shown, 8);
        Check(n == 2 && shown[0].fx->id == 1 && shown[1].fx->id == 2, "the latest started shows over the earlier one, which is drawn first");
        Check(n == 2 && shown[1].fade > 0.49f && shown[1].fade < 0.51f && shown[0].fade + shown[1].fade > 0.999f && shown[0].fade + shown[1].fade < 1.001f,
              "halfway through its fade in the two share the unit and add up to 1");
        Check(t.Resolve(22000, shown, 8) == 1 && shown[0].fx->id == 2 && shown[0].fade == 1.0f, "once it has faded in it is alone");
    }
    t.Release(300, 2, 22500);
    Check(t.Resolve(23500, shown, 8) == 1 && shown[0].fx->id == 1 && shown[0].fade == 1.0f, "when it has ended the earlier one is back");
    t.Release(300, 1, 24000);
    Check(t.Resolve(24100, shown, 8) == 0, "and when that ends the unit has none");

    std::printf("same source again\n");
    t.Apply(400, 1, 1, 0, 30000);
    Check(t.Apply(400, 1, 2, 0, 30500), "the same source takes another effect");
    Check(t.Entries() == 2, "the earlier effect stays until the new one has faded in");
    {
        const uint32_t n = t.Resolve(30600, shown, 8);
        Check(n == 2 && shown[0].fx->id == 1 && shown[1].fx->id == 2, "both show while it hands over");
    }
    Check(t.Resolve(31500, shown, 8) == 1 && shown[0].fx->id == 2, "and then only the new one");
    t.Release(400, 1, 32000);
    t.Resolve(32400, shown, 8);                  // 400 ms into the 1000 ms fade out: 0.6 visible
    t.Apply(400, 1, 2, 0, 32400);
    Check(t.Resolve(32400, shown, 8) == 1 && shown[0].fade > 0.59f && shown[0].fade < 0.61f, "applied again while ending: it goes on from how visible it is, not from nothing");
    Check(t.Resolve(34000, shown, 8) == 1 && shown[0].fade == 1.0f, "and fades back in");

    std::printf("hand-over between effects\n");
    t.Clear();
    t.Apply(500, 1, 2, 0, 50000);
    t.Apply(500, 2, 2, 0, 50000 + 2000);         // the same effect again from another source: no dip
    t.Release(500, 1, 50000 + 2010);             // the old source is let go right after
    {
        float lowest = 2.0f;
        for (uint32_t at = 52000; at <= 53200; at += 50)
        {
            const uint32_t n = t.Resolve(at, shown, 8);
            float sum = 0; for (uint32_t i = 0; i < n; ++i) sum += shown[i].fade;
            if (sum < lowest) lowest = sum;
        }
        Check(lowest > 0.999f, "the unit keeps its full effect all through a hand-over to the same effect");
    }
    t.Clear();
    t.Apply(600, 1, 1, 0, 60000);                // effect 1 has no fade of its own
    t.Apply(600, 2, 2, 0, 60500);                // effect 2 fades in over 1000 ms
    t.Release(600, 1, 60500);                    // and the source of the first one lets go at that moment
    {
        float lowest = 2.0f;
        for (uint32_t at = 60500; at <= 61600; at += 50)
        {
            const uint32_t n = t.Resolve(at, shown, 8);
            float sum = 0; for (uint32_t i = 0; i < n; ++i) sum += shown[i].fade;
            if (sum < lowest) lowest = sum;
        }
        Check(lowest > 0.999f, "an effect with no fade of its own is not cut before the next one is there");
        Check(t.Resolve(61600, shown, 8) == 1 && shown[0].fx->id == 2 && shown[0].fade == 1.0f, "and is gone afterwards");
    }

    std::printf("age of a layer\n");
    t.Clear();
    t.Apply(500, 1, 1, 0, 50000);
    Check(t.Resolve(50000, shown, 8) == 1 && shown[0].ageMs == 0, "a layer that has just begun is 0 ms old");
    Check(t.Resolve(52500, shown, 8) == 1 && shown[0].ageMs == 2500, "and 2500 ms old 2500 ms later (what a shifting color is measured from)");
    t.Apply(500, 1, 1, 0, 53000);
    Check(t.Resolve(53500, shown, 8) == 1 && shown[0].ageMs == 3500, "the same source applying the same effect again keeps when it began");

    std::printf("shifting colors\n");
    {
        const uint32_t lv[3] = { 0xFF0000FFu, 0xFF00FF00u, 0xFFFF0000u };       // blue, green, red
        using wxl::api::ShiftedColor;
        Check(ShiftedColor(lv, 3000, 0) == lv[0], "a round begins on level 0");
        Check(ShiftedColor(lv, 3000, 1000) == lv[1], "a third of the way: level 1");
        Check(ShiftedColor(lv, 3000, 2000) == lv[2], "two thirds: level 2");
        Check(ShiftedColor(lv, 3000, 3000) == lv[0], "a whole round later: back on level 0");
        Check(ShiftedColor(lv, 3000, 3000 * 7 + 1000) == lv[1], "and round and round");
        Check(ShiftedColor(lv, 3000, 500) == 0xFF007F7Fu || ShiftedColor(lv, 3000, 500) == 0xFF008080u, "half way from level 0 to 1: the channels half way (blue 0xFF -> 0, green 0 -> 0xFF)");
        const uint32_t half = ShiftedColor(lv, 3000, 2500);
        Check(((half >> 16) & 0xFF) >= 0x7F && ((half >> 16) & 0xFF) <= 0x80 && (half & 0xFF) >= 0x7F && (half & 0xFF) <= 0x80 && ((half >> 8) & 0xFF) == 0, "level 2 (red) to level 0 (blue): red and blue at about half, no green");
        Check(ShiftedColor(lv, 0, 12345) == lv[0], "no period: level 0");
        const uint32_t alpha[3] = { 0x00112233u, 0xFF112233u, 0xFF112233u };
        Check((ShiftedColor(alpha, 3000, 500) >> 24) >= 0x7F && (ShiftedColor(alpha, 3000, 500) >> 24) <= 0x80, "the alpha is blended like the rest");
        Check(ShiftedColor(lv, 3000, 4000000000u) != 0u, "a very large age does not overflow");
    }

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
