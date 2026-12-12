// Host test of VisualEffectsExtra.csv's parser and of the effect columns of SpellVisualExtra.csv. No engine.
// Build and run: Tools/WxlModuleTest/run_ghost_tests.sh
#include "Engine/Source/WXLModules/SpellVisualExtra/VisualEffectsExtraCsv.h"

#include <cstdio>

using namespace wxl::spellvisualextra;

static int g_fail = 0;
static void Check(bool ok, const char* what) { std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what); if (!ok) ++g_fail; }

int main()
{
    EffectTable t;
    std::string prob;

    std::printf("effect library\n");
    size_t n = ParseEffects("ID;StateTransparency;AlphaRampUp;Color;ColorLevel;EffectType\n1;40;60;5;1;1\n2;;;;;\n", t, prob);
    Check(n == 2 && t.count(1) && t.count(2), "two effects");
    Check(t[1].transparency == 40 && t[1].rampUp == 60 && t[1].color == 5 && t[1].colorLevel == 1 && t[1].type == 1 && t[1].colorSlot == 0, "the cells are read");
    Check(t[2].transparency == 100 && t[2].rampUp == 0 && t[2].color == 0 && t[2].type == 0 && t[2].fresnelPower < 0 && t[2].fadeMs == 0, "an empty row is the plain defaults");

    n = ParseEffects("ID;FresnelColor;FresnelColorLevel;FresnelColorSlot\n1;7;2;1\n2;;;\n3;x;9;9\n", t, prob);
    Check(n == 3 && t[1].fresnelColor == 7 && t[1].fresnelColorLevel == 2 && t[1].fresnelColorSlot == 1 && t[2].fresnelColor == 0 && t[3].fresnelColor == 0 && t[3].fresnelColorLevel == 0 && t[3].fresnelColorSlot == 0 && !prob.empty(), "FresnelColor, level and slot: read, empty = 0 = the default sheen color, bad = 0");

    n = ParseEffects("ID;KeepModel\n1;0\n2;1\n3;\n4;5\n5;x\n6;3\n7;2\n", t, prob);
    Check(n == 7 && t[1].keepModel == 0 && t[2].keepModel == 1 && t[3].keepModel < 0 && t[4].keepModel < 0 && t[5].keepModel < 0 && t[6].keepModel == 3 && t[7].keepModel < 0 && !prob.empty(), "KeepModel: 0 replaces, 1 keeps, 3 keeps and fades the model, empty or bad (also 2) = the ini default");

    n = ParseEffects("ID;EffectType;ColorSlot;FresnelPower;FresnelIntensity;FadeMs;DurationMs;Color\n7;1;2;3.5;0.75;300;2500;9\n", t, prob);
    Check(n == 1 && t[7].colorSlot == 2 && t[7].fresnelPower == 3.5f && t[7].fresnelIntensity == 0.75f && t[7].fadeMs == 300 && t[7].durationMs == 2500 && t[7].color == 9, "columns by name, in any order, the optional ones too");

    n = ParseEffects("1;50;20;3;2;0\n", t, prob);
    Check(n == 1 && t[1].transparency == 50 && t[1].rampUp == 20 && t[1].color == 3 && t[1].colorLevel == 2 && t[1].colorSlot == 0, "no header: the columns in the order of the documentation");

    std::printf("shifting colors\n");
    n = ParseEffects("ID;Color;ColorLevel;ColorShiftTime;FresnelColor;FresnelColorLevel;FresnelColorShiftTime;EffectType\n1;5;-1;3000;6;-1;1500;1\n2;5;1;;6;2;;1\n", t, prob);
    Check(n == 2 && t[1].colorLevel == -1 && t[1].colorShiftMs == 3000 && t[1].fresnelColorLevel == -1 && t[1].fresnelColorShiftMs == 1500, "ColorLevel and FresnelColorLevel -1 with their shift times");
    Check(t[2].colorLevel == 1 && t[2].colorShiftMs == 0 && t[2].fresnelColorLevel == 2 && t[2].fresnelColorShiftMs == 0 && prob.empty(), "a fixed level has no shift time and nothing to say");
    n = ParseEffects("ID;Color;ColorLevel;ColorShiftTime;FresnelColor;FresnelColorLevel;FresnelColorShiftTime\n1;5;-1;;6;-1;\n2;0;-1;1000;0;-1;1000\n3;5;-2;;;;\n", t, prob);
    Check(n == 3 && t[1].colorLevel == 0 && t[1].fresnelColorLevel == 0 && prob.find("ColorLevel -1 needs a ColorShiftTime") != std::string::npos && prob.find("FresnelColorLevel -1 needs a FresnelColorShiftTime") != std::string::npos,
          "-1 without a shift time is read as level 0, and said");
    Check(t[2].colorLevel == 0 && t[2].fresnelColorLevel == 0 && prob.find("ColorLevel -1 has no Color to shift") != std::string::npos && prob.find("FresnelColorLevel -1 has no FresnelColor to shift") != std::string::npos,
          "-1 with no color to shift is read as level 0, and said");
    Check(t[3].colorLevel == 0 && prob.find("ColorLevel '-2'") != std::string::npos, "-2 is not a level: read as empty, and named");
    n = ParseEffects("1;50;20;3;-1;0;3000;1\n", t, prob);
    Check(n == 1 && t[1].color == 3 && t[1].colorLevel == -1 && t[1].colorSlot == 0 && t[1].colorShiftMs == 3000 && t[1].type == 1, "no header: ColorShiftTime comes right after ColorSlot");
    n = ParseEffects("1;50;20;3;0;0;0;1;3;2;100;1000;;7;-1;1;2500\n", t, prob);
    Check(n == 1 && t[1].fresnelColor == 7 && t[1].fresnelColorLevel == -1 && t[1].fresnelColorSlot == 1 && t[1].fresnelColorShiftMs == 2500, "no header: FresnelColorShiftTime comes right after FresnelColorSlot, at the end");

    n = ParseEffects("ID;StateTransparency;ColorLevel;EffectType;AlphaRampUp\n1;150;5;9;250\n", t, prob);
    Check(n == 1 && t[1].transparency == 100 && t[1].colorLevel == 0 && t[1].type == 0 && t[1].rampUp == 100, "out of range values are brought back");
    Check(prob.find("StateTransparency above 100") != std::string::npos && prob.find("ColorLevel") != std::string::npos && prob.find("EffectType 9") != std::string::npos, "and said so");

    n = ParseEffects("ID;StateTransparency;FresnelPower\n0;50;1\nx;50;1\n3;abc;1.x\n4;30;2\n", t, prob);
    Check(n == 2 && t.count(3) && t.count(4) && !t.count(0), "ids that are not numbers above 0 skip the row");
    Check(t[3].transparency == 100 && t[3].fresnelPower < 0 && prob.find("'abc'") != std::string::npos && prob.find("'1.x'") != std::string::npos, "bad cells are read as empty and named");

    n = ParseEffects("# a comment\n\nID,StateTransparency\n1,30\n", t, prob);
    Check(n == 1 && t[1].transparency == 30, "comments, blank lines and a comma separated file");
    n = ParseEffects("Name;StateTransparency\n1;30\n", t, prob);
    Check(n == 0 && prob.find("no ID column") != std::string::npos, "a header with no ID column ignores the file");

    std::printf("delimiter\n");
    // a file whose columns are lined up with tabs has more tabs than separators in its header: the ';' is still the separator
    n = ParseEffects("\tID;\tStateTransparency;\t\t\t\tAlphaRampUp;\t\t\tColor\n\t1;\t50;\t\t\t\t30;\t\t\t1\n", t, prob);
    Check(n == 1 && t[1].transparency == 50 && t[1].rampUp == 30 && t[1].color == 1 && prob.empty(), "tab-aligned columns with ';' separators: read as ';'");
    n = ParseEffects("ID\tStateTransparency\tAlphaRampUp\n1\t50\t30\n", t, prob);
    Check(n == 1 && t[1].transparency == 50 && t[1].rampUp == 30, "a tab-separated file is still read");
    n = ParseEffects("ID,StateTransparency,AlphaRampUp\n1,50,30\n", t, prob);
    Check(n == 1 && t[1].transparency == 50 && t[1].rampUp == 30, "a comma-separated file is still read");

    std::printf("Overlay\n");
    n = ParseEffects("ID;StateTransparency;OverlayTexture;OverlayIntensity;OverlayScrollX;OverlayScrollY\n1;50;Spells\\Env\\Shine.blp;1.5;0.25;-0.5\n2;50;;;;\n3;50;a.blp;x;1e;--1\n4;50;a.blp;200;500;0.1\n5;50;+b.blp;0;+0.5;-2\n", t, prob);
    Check(n == 5 && t[1].overlayTexture == "Spells\\Env\\Shine.blp" && t[1].overlayIntensity == 1.5f && t[1].overlayScrollX == 0.25f && t[1].overlayScrollY == -0.5f, "an overlay: the path, the intensity and the signed scroll speeds");
    Check(t[2].overlayTexture.empty() && t[2].overlayIntensity == 1.0f && t[2].overlayScrollX == 0.0f && t[2].overlayScrollY == 0.0f, "empty cells: no overlay, intensity 1, no movement");
    Check(t[3].overlayTexture == "a.blp" && t[3].overlayIntensity == 1.0f && t[3].overlayScrollX == 0.0f && t[3].overlayScrollY == 0.0f &&
          prob.find("OverlayIntensity 'x'") != std::string::npos && prob.find("OverlayScrollX '1e'") != std::string::npos && prob.find("OverlayScrollY '--1'") != std::string::npos, "text in the numbers is read as empty, and named");
    Check(t[4].overlayIntensity == 100.0f && t[4].overlayScrollX == 0.0f && prob.find("OverlayIntensity above 100") != std::string::npos && prob.find("OverlayScrollX '500'") != std::string::npos, "an intensity above 100 is 100; a speed beyond +-100 is read as empty");
    Check(t[5].overlayIntensity == 0.0f && t[5].overlayScrollX == 0.5f && t[5].overlayScrollY == -2.0f, "a sign is fine on a speed (and 0 intensity is read as 0: the core treats it as 1)");
    n = ParseEffects("ID;StateTransparency;OverlayTexture\n1;50;" + std::string(100, 'x') + "\n", t, prob);
    Check(n == 1 && t[1].overlayTexture.empty() && prob.find("longer than 95") != std::string::npos, "a path that does not fit is read as empty, and said");
    n = ParseEffects("ID;StateTransparency\n1;50\n", t, prob);
    Check(n == 1 && t[1].overlayTexture.empty() && t[1].overlayIntensity == 1.0f, "a file with no overlay columns: no overlay");
    n = ParseEffects("1;50;20;3;0;0;0;1;3;2;100;1000;;7;-1;1;2500;1;Env.blp;2;0.1;0.2\n", t, prob);
    Check(n == 1 && t[1].overlayTexture == "Env.blp" && t[1].overlayIntensity == 2.0f && t[1].overlayScrollX == 0.1f && t[1].overlayScrollY == 0.2f && t[1].applicationPoint == 1, "no header: the overlay cells follow ApplicationPoint");

    std::printf("TextureMode\n");
    n = ParseEffects("ID;StateTransparency;TextureMode\n1;50;1\n2;50;0\n3;50;\n4;50;2\n5;50;x\n", t, prob);
    Check(n == 5 && t[1].textureMode == 1 && t[2].textureMode == 0 && t[3].textureMode == 0, "TextureMode 1 is the environment swap, 0 and empty the additive layer");
    Check(t[4].textureMode == 0 && prob.find("TextureMode 2 is not 0 or 1") != std::string::npos, "2 is not a mode: read as empty, and said");
    Check(t[5].textureMode == 0 && prob.find("TextureMode 'x'") != std::string::npos, "text is read as empty, and named");
    n = ParseEffects("1;50;20;3;0;0;0;1;3;2;100;1000;;7;-1;1;2500;1;Env.blp;2;0.1;0.2;1\n", t, prob);
    Check(n == 1 && t[1].overlayScrollY == 0.2f && t[1].textureMode == 1, "no header: TextureMode follows OverlayScrollY, as the last column");

    std::printf("ApplicationPoint\n");
    n = ParseEffects("ID;StateTransparency;ApplicationPoint\n1;50;1\n2;50;0\n3;50;\n4;50;2\n5;50;x\n6;50;20\n7;50;18\n8;50;31\n9;50;17\n10;50;132\n11;50;4\n12;50;8\n13;50;16\n14;50;32\n15;50;64\n16;50;2147483648\n17;50;2147483652\n", t, prob);
    Check(n == 17 && t[1].applicationPoint == 1 && t[2].applicationPoint == 0 && t[3].applicationPoint == 0, "1 is the mount, 0 and empty are the whole unit");
    Check(t[4].applicationPoint == 2 && t[11].applicationPoint == 4 && t[12].applicationPoint == 8 && t[13].applicationPoint == 16, "2 is the body and armor, 4 main hand, 8 off-hand weapon, 16 ranged");
    Check(t[14].applicationPoint == 32 && t[15].applicationPoint == 64 && t[16].applicationPoint == 0x80000000u && t[17].applicationPoint == 0x80000004u, "32 is the shield, 64 the quiver, bit 31 everything else, and they combine");
    Check(t[6].applicationPoint == 20 && t[7].applicationPoint == 18 && t[8].applicationPoint == 31 && t[9].applicationPoint == 17, "bits are added together: 20 is main hand + ranged, 18 body + ranged, 17 mount + ranged");
    Check(t[5].applicationPoint == 0 && prob.find("ApplicationPoint 'x'") != std::string::npos, "text is read as empty, and named");
    Check(t[10].applicationPoint == 4 && prob.find("ApplicationPoint 132 has bits that are not assigned") != std::string::npos, "bits that are not assigned are dropped, and said (132 keeps its 4)");
    n = ParseEffects("ID;StateTransparency\n1;50\n", t, prob);
    Check(n == 1 && t[1].applicationPoint == 0, "a file with no ApplicationPoint column: the whole unit");
    n = ParseEffects("ID;StateTransparency;MountOnly\n1;50;1\n2;50;0\n", t, prob);
    Check(n == 2 && t[1].applicationPoint == 1 && t[2].applicationPoint == 0, "the old column name MountOnly is still read: 1 is the mount");
    n = ParseEffects("1;50;20;3;0;0;0;1;3;2;100;1000;;7;-1;1;2500;1\n", t, prob);
    Check(n == 1 && t[1].applicationPoint == 1 && t[1].fresnelColorShiftMs == 2500, "no header: ApplicationPoint comes right after FresnelColorShiftTime, as the last column");

    std::printf("SpellVisualExtra.csv effect columns\n");
    RowTable r;
    n = ParseSidecar("ID;TargetPrecastKit;ProjectileFlags;CasterPrecastEffect;CasterCastEffect;CasterChannelEffect;CasterStateEffect;TargetPrecastEffect;TargetCastEffect;TargetChannelEffect;TargetStateEffect\n"
                     "10;0;;1;2;3;4;5;6;7;8\n11;0;;;;;;;;;\n12;22;;;;;;9;;;\n", r, prob);
    Check(n == 2 && r.count(10) && r.count(12) && !r.count(11), "a row with only effects is kept; one with nothing is not");
    Check(r[10].effects && r[10].fx[kFxCasterPrecast] == 1 && r[10].fx[kFxCasterCast] == 2 && r[10].fx[kFxCasterChannel] == 3 && r[10].fx[kFxCasterState] == 4 &&
          r[10].fx[kFxTargetPrecast] == 5 && r[10].fx[kFxTargetCast] == 6 && r[10].fx[kFxTargetChannel] == 7 && r[10].fx[kFxTargetState] == 8, "the eight cells land in their slots");
    Check(r[12].precast == 22 && r[12].fx[kFxTargetPrecast] == 9 && r[12].effects, "kits and effects together");

    n = ParseSidecar("10;0;0;0;0;0;0;0;0;0;0;1;2;3;4;5;6;7;8\n", r, prob);
    Check(n == 1 && r[10].fx[0] == 1 && r[10].fx[7] == 8 && r[10].projectiles, "no header: the effect cells follow ProjectileFlags");
    n = ParseSidecar("ID;TargetStateEffect;ProjectileFlags\n1;5;1\n2;x;\n", r, prob);
    Check(n == 1 && r[1].fx[kFxTargetState] == 5 && r[1].projectiles && prob.find("TargetStateEffect 'x'") != std::string::npos, "any order; a bad cell is named");
    n = ParseSidecar("ID;TargetPrecastKit;TargetStateEffect\n1;5;0\n", r, prob);
    Check(n == 1 && !r[1].effects, "an effect id of 0 is none");

    std::printf("\n%s\n", g_fail ? "FAILED" : "all passed");
    return g_fail ? 1 : 0;
}
