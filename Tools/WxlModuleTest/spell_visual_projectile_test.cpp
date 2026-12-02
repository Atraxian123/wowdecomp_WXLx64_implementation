// Test of the second projectile selection (Engine/Source/WXLApi/SpellVisualProjectiles.h): plain C++, no client.
//
//   R=<repo root>; g++ -std=c++17 -O1 -I $R $R/Tools/WxlModuleTest/spell_visual_projectile_test.cpp -o spell_visual_projectile_test && ./spell_visual_projectile_test
#include "Engine/Source/WXLApi/SpellVisualProjectiles.h"

#include <cstdio>
#include <vector>

using namespace wxl::api::spellvisualhost;

namespace
{
    int g_failed = 0;
    void Check(bool ok, const char* what) { std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what); if (!ok) ++g_failed; }

    WxlSpellVisualProjectile Row(uint32_t visual, uint32_t second, uint32_t impact, uint32_t flags, uint32_t precast = 0, uint32_t cast = 0, uint32_t motion = 0) { WxlSpellVisualProjectile r = {}; r.visualId = visual; r.secondVisual = second; r.secondImpactKit = impact; r.secondPrecastKit = precast; r.secondCastKit = cast; r.secondMotion = motion; r.flags = flags; return r; }
}

int main()
{
    ProjectileTable table;
    ProjectilePlan plan;
    const int32_t spellVisuals[2] = { 100, 200 };      // a spell with a second SpellVisualID in Spell.dbc
    const int32_t noSecond[2]     = { 100, 0 };

    std::printf("no rows\n");
    Check(!table.Plan(1, 5, spellVisuals, 100, false, 0, plan) && plan.choice == kProjectileNormal, "an empty table: the client does what it always did");

    std::printf("both\n");
    { WxlSpellVisualProjectile rows[] = { Row(100, 0, 0, 0) }; table.Set(rows, 1); }
    Check(table.Plan(1, 5, spellVisuals, 100, false, 0, plan) && plan.choice == kProjectileBoth && plan.secondVisualId == 200 && plan.secondImpactKit == 0, "flags 0: both projectiles, the second from the spell's second SpellVisualID");
    Check(table.Plan(1, 5, spellVisuals, 100, false, 0, plan) && plan.choice == kProjectileBoth, "and again, every time");
    Check(!table.Plan(1, 5, noSecond, 100, false, 0, plan) && plan.choice == kProjectileNormal, "no second visual in the DBC and none in the row: the client does what it always did");
    Check(!table.Plan(1, 5, spellVisuals, 100, true, 0, plan), "reduced violence: the client already uses the second SpellVisualID as the visual, so there is no second projectile");
    Check(!table.Plan(1, 5, spellVisuals, 200, false, 0, plan), "the second visual is the one the client chose: nothing to add");
    { const int32_t other[2] = { 300, 0 }; Check(!table.Plan(1, 5, other, 300, false, 0, plan), "a spell visual that is not in the table is left alone"); }
    { const int32_t viaSecond[2] = { 300, 100 }; Check(table.Plan(1, 5, viaSecond, 300, false, 0, plan) && plan.secondVisualId == 100, "a row is found through either SpellVisualID"); }

    std::printf("second projectile from the row\n");
    { WxlSpellVisualProjectile rows[] = { Row(100, 777, 888, 0) }; table.Set(rows, 1); }
    Check(table.Plan(1, 5, noSecond, 100, false, 0, plan) && plan.choice == kProjectileBoth && plan.secondVisualId == 777 && plan.secondImpactKit == 888, "the row names the second projectile and its impact kit: no second SpellVisualID needed");
    Check(table.Plan(1, 5, spellVisuals, 100, false, 0, plan) && plan.secondVisualId == 777, "the row wins over the DBC's second SpellVisualID");
    Check(table.Plan(1, 5, spellVisuals, 100, true, 0, plan) && plan.secondVisualId == 777, "reduced violence: a second projectile the row names still goes");

    std::printf("alternate\n");
    { WxlSpellVisualProjectile rows[] = { Row(100, 0, 0, WXL_SPELLVISUAL_PROJ_ALTERNATE) }; table.Set(rows, 1); }
    std::vector<int> seq;
    for (int i = 0; i < 6; ++i) { table.Plan(1, 5, spellVisuals, 100, false, 0, plan); seq.push_back(plan.choice); }
    Check(seq == std::vector<int>({ kProjectileFirstOnly, kProjectileSecondOnly, kProjectileFirstOnly, kProjectileSecondOnly, kProjectileFirstOnly, kProjectileSecondOnly }), "the first shot is the first projectile, the second shot the second, and so on");
    table.Plan(2, 5, spellVisuals, 100, false, 0, plan);
    Check(plan.choice == kProjectileFirstOnly, "another caster has its own turns");
    table.Plan(1, 6, spellVisuals, 100, false, 0, plan);
    Check(plan.choice == kProjectileFirstOnly, "another spell of the same caster has its own turns");
    table.Plan(1, 5, spellVisuals, 100, false, 0, plan);
    Check(plan.choice == kProjectileFirstOnly, "the first caster's spell is back at its place in the turns (it had made six shots)");
    table.ResetTurns();
    table.Plan(1, 5, spellVisuals, 100, false, 0, plan);
    Check(plan.choice == kProjectileFirstOnly, "turns are forgotten when the world is left");
    table.Plan(1, 5, spellVisuals, 100, false, 0, plan);
    Check(plan.choice == kProjectileSecondOnly, "and counted again from there");

    std::printf("second precast and cast kits\n");
    { WxlSpellVisualProjectile rows[] = { Row(100, 0, 0, WXL_SPELLVISUAL_PROJ_ALTERNATE, 41, 42) }; table.Set(rows, 1); }
    Check(table.Plan(1, 5, spellVisuals, 100, false, 0, plan, false) && plan.secondPrecastKit == 41 && plan.secondCastKit == 42 && plan.alternate, "the plan carries the second precast and cast kits");
    Check(plan.choice == kProjectileFirstOnly, "a cast that has just begun: the first turn is the first projectile");
    table.Plan(1, 5, spellVisuals, 100, false, 0, plan, false);
    Check(plan.choice == kProjectileFirstOnly, "peeking (advance = false) does not take the turn: still the first projectile's");
    table.Advance(1, 5);
    table.Plan(1, 5, spellVisuals, 100, false, 0, plan, false);
    Check(plan.choice == kProjectileSecondOnly, "once the spell has gone off (Advance) it is the second projectile's turn");
    table.Plan(1, 5, spellVisuals, 100, false, 0, plan);
    Check(plan.choice == kProjectileSecondOnly, "taking the turn (advance = true) answers the same, then moves on");
    table.Plan(1, 5, spellVisuals, 100, false, 0, plan, false);
    Check(plan.choice == kProjectileFirstOnly, "and the next cast is the first projectile's again");
    { WxlSpellVisualProjectile rows[] = { Row(100, 0, 0, 0, 0, 42) }; table.Set(rows, 1); }
    Check(table.Plan(1, 5, spellVisuals, 100, false, 0, plan, false) && plan.choice == kProjectileBoth && plan.secondCastKit == 42 && plan.secondPrecastKit == 0 && !plan.alternate,
          "both projectiles: the second kits go with the second projectile every time");

    std::printf("second projectile motion\n");
    { WxlSpellVisualProjectile rows[] = { Row(100, 0, 0, 0, 0, 0, 555) }; table.Set(rows, 1); }
    Check(table.Plan(1, 5, spellVisuals, 100, false, 0, plan, false) && plan.secondMotion == 555, "the plan carries the second projectile's motion function");
    { WxlSpellVisualProjectile rows[] = { Row(100, 0, 0, 0) }; table.Set(rows, 1); }
    Check(table.Plan(1, 5, spellVisuals, 100, false, 0, plan, false) && plan.secondMotion == 0, "no motion function given: 0 (the first projectile's)");

    std::printf("random\n");
    { WxlSpellVisualProjectile rows[] = { Row(100, 0, 0, WXL_SPELLVISUAL_PROJ_RANDOM) }; table.Set(rows, 1); }
    table.Plan(1, 5, spellVisuals, 100, false, 0, plan); const int a = plan.choice;
    table.Plan(1, 5, spellVisuals, 100, false, 1, plan); const int b = plan.choice;
    Check(a == kProjectileFirstOnly && b == kProjectileSecondOnly, "the random bits pick one of the two");
    int firsts = 0, seconds = 0;
    for (uint32_t i = 0; i < 1000; ++i) { table.Plan(1, 5, spellVisuals, 100, false, i * 2654435761u >> 7, plan); (plan.choice == kProjectileFirstOnly ? firsts : seconds)++; }
    Check(firsts > 300 && seconds > 300 && firsts + seconds == 1000, "over many shots both come up");

    std::printf("both flags set\n");
    { WxlSpellVisualProjectile rows[] = { Row(100, 0, 0, WXL_SPELLVISUAL_PROJ_ALTERNATE | WXL_SPELLVISUAL_PROJ_RANDOM) }; table.Set(rows, 1); }
    table.Plan(1, 5, spellVisuals, 100, false, 1, plan); const int c1 = plan.choice;
    table.Plan(1, 5, spellVisuals, 100, false, 1, plan); const int c2 = plan.choice;
    Check(c1 == kProjectileSecondOnly && c2 == kProjectileSecondOnly, "random wins when both bits are set (it does not take turns)");

    std::printf("table\n");
    { WxlSpellVisualProjectile rows[] = { Row(0, 5, 5, 0), Row(100, 0, 0, 0), Row(100, 0, 9, 0) }; table.Set(rows, 3); }
    Check(table.Size() == 1, "a row with no visual id is dropped, a repeated id keeps the later row");
    table.Plan(1, 5, spellVisuals, 100, false, 0, plan);
    Check(plan.secondImpactKit == 9, "the later row of a repeated id is the one used");
    table.Set(nullptr, 0);
    Check(table.Size() == 0 && !table.Plan(1, 5, spellVisuals, 100, false, 0, plan), "an empty set empties the table");

    std::printf(g_failed ? "\n%d FAILED\n" : "\nall passed\n", g_failed);
    return g_failed ? 1 : 0;
}
