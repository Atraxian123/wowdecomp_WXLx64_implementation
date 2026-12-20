// The SpellVisualExtra.csv and VisualEffectsExtra.csv parsers, which read through the shared wxl_csv.hpp.
// Built and run by run_csv_tests.sh.
#include "SpellVisualExtraCsv.h"
#include "VisualEffectsExtraCsv.h"
#include <cstdio>

using namespace wxl::spellvisualextra;
static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++g_fail; } } while (0)

int main()
{
    // SpellVisualExtra: ';' header, a comment block before it, an ID row and a SpellID row, 0x hex, a bad cell, a row without id
    {
        RowTable byId, bySpell; std::string problems;
        const char* text = "\xEF\xBB\xBF" "# documentation, with commas, and ; separators\n// c\n\tID;\tTargetCastKit;\tCasterCastEffect;\tSpellID\n"
                           "\t5;\t0x10;\t7;\t\n;\t200;\t;\t77\n9;abc;;\nx;1;;\n";
        const size_t n = ParseSidecar(text, byId, bySpell, problems);
        CHECK(n == 1); CHECK(byId.size() == 1); CHECK(bySpell.size() == 1);   // n counts ID rows; the 9 row has only a bad cell
        CHECK(byId.count(5) && byId[5].cast == 16 && byId[5].fx[kFxCasterCast] == 7);
        CHECK(bySpell.count(77));
        CHECK(problems.find("line 7") != std::string::npos);   // 'x' is not an id; line numbers count comments and the header too
    }
    // SpellVisualExtra: no header (columns by position), comma separated, and a file whose header has no ID column
    {
        RowTable byId, bySpell; std::string problems;
        CHECK(ParseSidecar("3,10,20\n4,11\n", byId, bySpell, problems) == 2); CHECK(byId.count(3) && byId.count(4));
        CHECK(ParseSidecar("Foo;Bar\n1;2\n", byId, bySpell, problems) == 0); CHECK(problems.find("line 1") != std::string::npos);
    }
    // VisualEffectsExtra: names in any case, "-1" levels, hex ApplicationPoint, a tab-aligned ';' file, an unknown first cell
    {
        EffectTable fx; std::string problems;
        const char* text = "# a comment\n\tID;\tstate_transparency;\tColor;\tColorLevel;\tColorShiftTime;\tApplicationPoint;\tOverlayTexture\n"
                           "\t1;\t50;\t454;\t-1;\t1000;\t0x14;\tSpells\\\\Shine.blp\n\t2;\t75;\t;\t2;\t;\t;\t\n\t0;\t5\n";
        CHECK(ParseEffects(text, fx, problems) == 2);
        CHECK(fx.count(1) && fx[1].transparency == 50 && fx[1].colorLevel == -1 && fx[1].applicationPoint == 20);
        CHECK(fx.count(2) && fx[2].colorLevel == 2 && fx[2].overlayTexture.empty());
        CHECK(problems.find("line 5") != std::string::npos);   // the row with id 0
    }
    {
        EffectTable fx; std::string problems;
        CHECK(ParseEffects("1,60\n2,70\n", fx, problems) == 2);                      // no header: the documented column order
        CHECK(ParseEffects("Foo;Bar\n1;2\n", fx, problems) == 0);                      // a header without an ID column
    }
    std::printf(g_fail ? "%d FAILED\n" : "all csv reader tests passed\n", g_fail);
    return g_fail ? 1 : 0;
}
