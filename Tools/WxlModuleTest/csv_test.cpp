// Tests of Engine/Source/WXL/Sdk/wxl_csv.hpp. g++ -std=c++17 -I Engine/Source/WXL/Sdk csv_test.cpp && ./a.out [file.csv ...]
// With file arguments it also prints how each file parses (header, delimiter, rows, comments).
#include "wxl_csv.hpp"
#include <cstdio>
#include <fstream>
#include <sstream>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++g_fail; } } while (0)

int main(int argc, char** argv)
{
    using namespace wxl::csv;
    // tokenizer
    { auto f = ParseLine("a, b ,\"c,d\",\"e\"\"f\","); CHECK(f.size() == 5); CHECK(f[1] == "b"); CHECK(f[2] == "c,d"); CHECK(f[3] == "e\"f"); CHECK(f[4] == ""); }
    { auto f = ParseLine("71015;;Gloves;401,2301;19", ';'); CHECK(f.size() == 5); CHECK(f[3] == "401,2301"); CHECK(f[1] == ""); }
    { auto f = ParseLine("\"a;b\";c", ';'); CHECK(f.size() == 2); CHECK(f[0] == "a;b"); }
    CHECK(DelimiterOf("DisplayID;Slot;Model\r\n") == ';'); CHECK(DelimiterOf("DisplayID,Slot") == ','); CHECK(DelimiterOf("\"a;b\",c") == ',');
    // columns
    { auto h = ParseLine("DisplayID,Model1Path, Animations"); CHECK(FindColumn(h, "displayid") == 0); CHECK(FindColumn(h, "Model_1_Path") == 1);
      CHECK(FindColumn(h, "Animations") == 2); CHECK(FindColumn(h, "Nope") == -1); CHECK(std::string(Field(h, 7)) == ""); CHECK(std::string(Field(h, -1)) == ""); }
    // numbers
    { uint32_t u = 0; CHECK(ParseU32("123abc", &u) && u == 123); CHECK(!ParseU32("", &u)); CHECK(!ParseU32("x1", &u));
      uint64_t m = 0; CHECK(ParseU64("0x10", &m) && m == 16); CHECK(ParseU64(" 2147483648 ", &m) && m == 2147483648ull); CHECK(!ParseU64("12x", &m)); CHECK(!ParseU64("-1", &m));
      float x = 0; CHECK(ParseFloat("0.08", &x) && x > 0.079f); CHECK(!ParseFloat("Default", &x)); CHECK(!ParseFloat("1.5x", &x)); }
    // table: plain comma file, CRLF
    { Table t; CHECK(t.Parse("DisplayID,Slot\r\n1,Head\r\n\r\n2,Chest\r\n")); CHECK(t.delim == ','); CHECK(t.rows.size() == 2); CHECK(t.col("slot") == 1); CHECK(t.rows[1][1] == "Chest"); }
    // table: ';' file, geoset commas survive, BOM, LF only, no final newline
    { Table t; CHECK(t.Parse("\xEF\xBB\xBF" "DisplayID;Geosets;Attach\n71015;401,2301;19")); CHECK(t.delim == ';'); CHECK(t.rows.size() == 1); CHECK(t.rows[0][1] == "401,2301"); CHECK(t.rows[0][2] == "19"); }
    // table: header written as a comment, comment lines before and after
    { Table t; CHECK(t.Parse("# spell id, degrees\n#ID,ConeDegrees\n4520,53\n# note\n5010,53\n")); CHECK(t.headerWasComment); CHECK(t.header.size() == 2);
      CHECK(t.col("ConeDegrees") == 1); CHECK(t.rows.size() == 2); CHECK(t.comments.size() == 2); }
    // table: documentation comment block is not mistaken for the header; ';' separated; tabs around cells
    { Table t; CHECK(t.Parse("# SpellVisualExtra.csv: put it in the WXL folder\n#\n# TargetCastKit   drawn once\n\tID;\tTargetCastKit;\tSpellID\n\t5;\t100;\t\n")); CHECK(t.delim == ';');
      CHECK(!t.headerWasComment); CHECK(t.col("SpellID") == 2); CHECK(t.rows.size() == 1); CHECK(t.rows[0][1] == "100"); CHECK(t.comments.size() == 3); }
    // table: headerless file, columns by position
    { Table t; Options o; o.hasHeader = false; CHECK(t.Parse("# spell id, degrees\n2643,60\n12345;90\n", o)); CHECK(t.rows.size() == 2); CHECK(t.rows[0][1] == "60"); CHECK(t.comments.size() == 1); }
    // table: no header at all in a file that needs one
    { Table t; CHECK(!t.Parse("# only a comment\n")); }
    for (int i = 1; i < argc; ++i)
    {
        std::ifstream in(argv[i], std::ios::binary); std::stringstream ss; ss << in.rdbuf(); Table t;
        const bool ok = t.Parse(ss.str());
        std::printf("%-40s ok=%d delim='%c' header=%zu cols rows=%zu comments=%zu%s\n", argv[i], ok, t.delim == '\t' ? 'T' : t.delim, t.header.size(), t.rows.size(), t.comments.size(), t.headerWasComment ? " (header is a comment)" : "");
    }
    std::printf(g_fail ? "%d FAILED\n" : "all csv tests passed\n", g_fail);
    return g_fail ? 1 : 0;
}
