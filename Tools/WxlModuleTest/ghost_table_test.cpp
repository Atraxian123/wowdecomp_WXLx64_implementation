// Host test of the ghost effect table: the library, the sources of one unit, which one shows, fades. Engine-free.
// Build and run: Tools/WxlModuleTest/run_ghost_tests.sh
#include "Engine/Source/WXLApi/GhostColor.h"
#include "Engine/Source/WXLApi/GhostTable.h"

#include <cstdio>

using wxl::api::GhostTable;

static int g_fail = 0;
static void Check(bool ok, const char* what) { std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what); if (!ok) ++g_fail; }

static WxlGhostEffect Fx(uint32_t id, float alpha, uint32_t fade, uint32_t type = 0, uint32_t point = 0)
{
    WxlGhostEffect e = {};
    e.id = id; e.alpha = alpha; e.fadeMs = fade; e.type = type; e.colorArgb = 0xFF336699u; e.applicationPoint = point;
    return e;
}

int main()
{
    GhostTable t;
    GhostTable::Shown shown[16];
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

    std::printf("application points\n");
    {
        const uint32_t MOUNT = WXL_GHOST_POINT_MOUNT, BODY = WXL_GHOST_POINT_BODY, MAIN = WXL_GHOST_POINT_MAINHAND, OFF = WXL_GHOST_POINT_OFFHAND, RANGED = WXL_GHOST_POINT_RANGED,
                       SHIELD = WXL_GHOST_POINT_SHIELD, QUIVER = WXL_GHOST_POINT_QUIVER, OTHER = WXL_GHOST_POINT_OTHER;
        // 1, 2: whole unit, no fade   7: mount only (1), fades in over 1000 ms   8: mount only, no fade   10: 20 = main hand + ranged   11: 18 = body + ranged
        WxlGhostEffect fx[] = { Fx(1, 0.5f, 0), Fx(2, 0.6f, 0), Fx(7, 0.9f, 1000, 0, MOUNT), Fx(8, 0.8f, 0, 0, MOUNT), Fx(10, 0.7f, 0, 0, 20), Fx(11, 0.4f, 0, 0, 18) };
        t.Clear();
        t.SetEffects(fx, 6);
        // the layers a part gets (a layer is for a part when its scope is 0 or has the part's bit), and their total weight
        auto layers = [&](uint32_t n, uint32_t part) { uint32_t c = 0; for (uint32_t i = 0; i < n; ++i) if (shown[i].scope == 0 || (shown[i].scope & part)) ++c; return c; };
        auto sum = [&](uint32_t n, uint32_t part) { float s = 0; for (uint32_t i = 0; i < n; ++i) if (shown[i].scope == 0 || (shown[i].scope & part)) s += shown[i].fade; return s; };
        auto has = [&](uint32_t n, uint32_t part, uint32_t id, float minFade) { for (uint32_t i = 0; i < n; ++i) if ((shown[i].scope == 0 || (shown[i].scope & part)) && shown[i].fx->id == id && shown[i].fade >= minFade) return true; return false; };

        t.Apply(900, 1, 1, 0, 70000);
        uint32_t n = t.Resolve(70000, shown, 8);
        Check(n == 1 && shown[0].scope == WXL_GHOST_SCOPE_ALL && shown[0].fx->id == 1, "no effect with an application point: one layer, for the whole unit");

        t.Apply(900, 2, 7, 0, 71000);             // a mount-only effect begins, fading in; the ordinary one began earlier
        n = t.Resolve(71000, shown, 8);
        Check(n == 1 && shown[0].scope == WXL_GHOST_SCOPE_ALL, "at its very first moment it has nothing showing yet: the unit is still whole");
        n = t.Resolve(71500, shown, 8);
        Check(n == 3, "fading in: two groups of parts, one layer for the parts it is not on and two for the mount");
        Check(layers(n, BODY) == 1 && layers(n, MAIN) == 1 && layers(n, OFF) == 1 && layers(n, RANGED) == 1 && layers(n, WXL_GHOST_SCOPE_OTHER) == 1, "the other parts share one layer set: the ordinary effect alone");
        Check(sum(n, BODY) > 0.999f && sum(n, BODY) < 1.001f && has(n, BODY, 1, 0.999f), "the body, the weapons and the rest keep their whole effect");
        Check(layers(n, MOUNT) == 2, "the mount has two layers");
        {
            float mo = 0, ord = 0;
            for (uint32_t i = 0; i < n; ++i) if (shown[i].scope & MOUNT) (shown[i].fx->applicationPoint ? mo : ord) += shown[i].fade;
            Check(mo > 0.49f && mo < 0.51f && ord > 0.49f && ord < 0.51f, "on the mount the effect with a point takes its half, the ordinary one has what is left");
            uint32_t last = 0; bool found = false;
            for (uint32_t i = 0; i < n; ++i) if (shown[i].scope & MOUNT) { last = i; found = true; }
            Check(found && shown[last].fx->applicationPoint == MOUNT, "and it is drawn last on the mount");
        }
        n = t.Resolve(72000, shown, 8);
        Check(layers(n, MOUNT) == 1 && has(n, MOUNT, 7, 0.999f) && sum(n, MOUNT) > 0.999f, "faded in: the mount has the mount-only effect alone");
        Check(layers(n, BODY) == 1 && has(n, BODY, 1, 0.999f), "and the rest still has the ordinary effect");

        // priority is not about which started last: an ordinary effect that starts later does not take the mount
        t.Apply(900, 3, 2, 0, 73000);
        n = t.Resolve(73500, shown, 8);
        Check(has(n, MOUNT, 7, 0.999f) && layers(n, MOUNT) == 1 && has(n, BODY, 2, 0.999f) && layers(n, BODY) == 1, "an ordinary effect that starts later takes the rest, but the mount stays with the mount-only one");

        // among effects on a part the newest wins
        t.Apply(900, 4, 8, 0, 74000);
        n = t.Resolve(74100, shown, 8);
        Check(has(n, MOUNT, 8, 0.999f) && layers(n, MOUNT) == 1, "among mount-only effects the one that started last takes the mount");

        // ending: the mount gets the ordinary effect back, the rest never noticed
        t.Release(900, 4, 75000);
        t.Release(900, 2, 75000);
        n = t.Resolve(75500, shown, 8);          // effect 8 has no fade and is gone; effect 7 fades out over 1000 ms, half of it left
        {
            float mo = 0, ord = 0;
            for (uint32_t i = 0; i < n; ++i) if (shown[i].scope & MOUNT) (shown[i].fx->applicationPoint ? mo : ord) += shown[i].fade;
            Check(mo > 0.49f && mo < 0.51f && ord > 0.49f && ord < 0.51f, "fading out: the mount is handed back to the ordinary effect as the mount-only one goes");
        }
        n = t.Resolve(76000, shown, 8);
        Check(n == 1 && shown[0].scope == WXL_GHOST_SCOPE_ALL && shown[0].fx->id == 2 && shown[0].fade > 0.999f, "faded out: the unit is whole again, with its newest ordinary effect");
        t.Release(900, 3, 76100); t.Release(900, 1, 76100);
        Check(t.Resolve(76200, shown, 8) == 0, "and it ends with the rest");

        // a bitmask names several parts: 20 = main hand + ranged
        t.Clear();
        t.Apply(903, 1, 1, 0, 100000);            // a whole-unit effect underneath
        t.Apply(903, 2, 10, 0, 100000);           // 20: main hand and ranged
        n = t.Resolve(100100, shown, 8);
        Check(has(n, MAIN, 10, 0.999f) && has(n, RANGED, 10, 0.999f) && layers(n, MAIN) == 1 && layers(n, RANGED) == 1, "20: the main hand and the ranged weapon have the effect, and it comes ahead of the whole-unit one");
        Check(has(n, BODY, 1, 0.999f) && has(n, OFF, 1, 0.999f) && has(n, MOUNT, 1, 0.999f) && has(n, OTHER, 1, 0.999f) &&
              !has(n, BODY, 10, 0.0f) && !has(n, OFF, 10, 0.0f) && !has(n, MOUNT, 10, 0.0f), "the body, the shield, the mount and the rest keep the whole-unit effect and do not get it");
        Check(n == 2, "main hand and ranged are one group, the others another");
        t.Release(903, 1, 100200); t.Release(903, 2, 100200);

        // 18 = body + ranged, alone on the unit: nothing for the parts it does not name
        t.Clear();
        t.Apply(904, 1, 11, 0, 110000);
        n = t.Resolve(110100, shown, 8);
        Check(has(n, BODY, 11, 0.999f) && has(n, RANGED, 11, 0.999f), "18: the body and the ranged weapon have it");
        Check(layers(n, MAIN) == 0 && layers(n, OFF) == 0 && layers(n, MOUNT) == 0 && layers(n, WXL_GHOST_SCOPE_OTHER) == 0, "and the main hand, the off hand, the mount and the rest of the tree have nothing");

        // 20 and 18 on one unit: the ranged weapon is on both, the newest comes first there; each of the other parts has its own
        t.Apply(904, 2, 10, 0, 110500);
        n = t.Resolve(110600, shown, 8);
        Check(layers(n, RANGED) == 1 && has(n, RANGED, 10, 0.999f), "ranged is in both points: the one that started last takes it");
        Check(has(n, BODY, 11, 0.999f) && !has(n, BODY, 10, 0.0f) && has(n, MAIN, 10, 0.999f) && !has(n, MAIN, 11, 0.0f), "body keeps its effect, the main hand has the other");
        t.Release(904, 1, 111000); t.Release(904, 2, 111000);
        t.Resolve(111100, shown, 8);

        // shield (32), off-hand weapon (8), quiver (64) and everything else (bit 31) are parts of their own
        t.Clear();
        { WxlGhostEffect sx[] = { Fx(1, 0.5f, 0), Fx(40, 0.5f, 0, 0, SHIELD), Fx(41, 0.5f, 0, 0, QUIVER | OTHER) }; t.SetEffects(sx, 3); }
        t.Apply(908, 1, 1, 0, 150000);
        t.Apply(908, 2, 40, 0, 150000);
        t.Apply(908, 3, 41, 0, 150000);
        n = t.Resolve(150100, shown, 16);
        Check(has(n, SHIELD, 40, 0.999f) && !has(n, OFF, 40, 0.0f) && has(n, OFF, 1, 0.999f), "32 is the shield alone: the off-hand weapon keeps the whole-unit effect");
        Check(has(n, QUIVER, 41, 0.999f) && has(n, OTHER, 41, 0.999f) && !has(n, BODY, 41, 0.0f) && has(n, BODY, 1, 0.999f), "64 + bit 31: the quiver and the rest of the tree, not the body");
        Check(!has(n, QUIVER, 1, 0.0f) && !has(n, SHIELD, 1, 0.0f), "and they are not shared with the whole-unit effect");
        t.Clear();
        { WxlGhostEffect sx[] = { Fx(42, 0.5f, 0, 0, OFF) }; t.SetEffects(sx, 1); }
        t.Apply(909, 1, 42, 0, 160000);
        n = t.Resolve(160000, shown, 16);
        Check(has(n, OFF, 42, 0.999f) && layers(n, SHIELD) == 0 && layers(n, OTHER) == 0, "8 is the off-hand weapon, with nothing on the shield or the rest");
        t.SetEffects(fx, 6);

        // bits that are not assigned do nothing
        { WxlGhostEffect hi[] = { Fx(20, 0.5f, 0, 0, 128) }; t.SetEffects(hi, 1); }
        t.Clear(); t.Apply(905, 1, 20, 0, 120000);
        Check(t.Resolve(120000, shown, 8) == 1 && shown[0].scope == WXL_GHOST_SCOPE_ALL, "a point with only unassigned bits is the whole unit");
        t.SetEffects(fx, 6);
    }
    {
        // a unit with only a mount-only effect: the mount set only, nothing for the rest
        t.Clear();
        t.Apply(901, 1, 8, 0, 80000);
        const uint32_t n = t.Resolve(80000, shown, 8);
        Check(n == 1 && shown[0].scope == WXL_GHOST_SCOPE_MOUNT, "a unit with only a mount-only effect has a mount layer and nothing for the rest");
    }
    {
        // an ordinary effect and one with a point do not hold each other: the ordinary one that ends is not kept waiting for the other that is fading in
        t.Clear();
        t.Apply(902, 1, 1, 0, 90000);
        t.Apply(902, 2, 7, 0, 90000);             // fades in over 1000 ms
        t.Release(902, 1, 90100);                 // the ordinary one ends: it has no fade of its own
        const uint32_t n = t.Resolve(90200, shown, 8);
        bool ordinaryGone = true;
        for (uint32_t i = 0; i < n; ++i) if (!shown[i].fx->applicationPoint) ordinaryGone = false;
        Check(ordinaryGone, "an ordinary effect that ends is gone at once, not held by one with a point fading in");
    }
    {
        // two effects with points that share no part do not hold each other either; ones that share one do
        WxlGhostEffect fx2[] = { Fx(30, 0.5f, 1000, 0, WXL_GHOST_POINT_MAINHAND), Fx(31, 0.5f, 0, 0, WXL_GHOST_POINT_RANGED), Fx(32, 0.5f, 1000, 0, WXL_GHOST_POINT_MAINHAND | WXL_GHOST_POINT_OFFHAND) };
        t.Clear(); t.SetEffects(fx2, 3);
        t.Apply(906, 1, 31, 0, 130000);
        t.Apply(906, 2, 30, 0, 130000);           // fades in over 1000 ms, on another part
        t.Release(906, 1, 130100);
        uint32_t n = t.Resolve(130200, shown, 8);
        bool rangedGone = true;
        for (uint32_t i = 0; i < n; ++i) if (shown[i].fx->id == 31) rangedGone = false;
        Check(rangedGone, "effects on different parts do not hold each other");
        t.Clear();
        t.Apply(907, 1, 31, 0, 140000);
        t.Apply(907, 2, 30, 0, 140000);
        t.Apply(907, 3, 32, 0, 140000);
        t.Release(907, 2, 140100);                // 30 ends while 32, which shares the main hand, is fading in over it: 30 is kept until 32 is in
        n = t.Resolve(140600, shown, 8);
        bool mainHeld = false;
        for (uint32_t i = 0; i < n; ++i) if (shown[i].fx->id == 30) mainHeld = true;
        Check(mainHeld, "effects that share a part do hand over: the older stays until the newer has faded in");
    }
    t.Clear();
    { WxlGhostEffect fx[] = { Fx(1, 0.5f, 0), Fx(2, 0.8f, 1000, WXL_GHOST_TYPE_FRESNEL) }; t.SetEffects(fx, 2); }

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
