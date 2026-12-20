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
    // table: headerless, the separator comes from the first row; source line numbers; SQL comments; Unwrap
    { Table t; Options o; o.hasHeader = false; o.sqlComments = true; CHECK(t.Parse("-- export\n\n`ID`;`JumpDistance`\n2643;5,5\n# c\n12345;8\n", o)); CHECK(t.delim == ';');
      CHECK(t.rows.size() == 3); CHECK(t.lineNos[0] == 3); CHECK(t.lineNos[1] == 4); CHECK(t.lineNos[2] == 6); CHECK(t.rows[1][1] == "5,5"); CHECK(Unwrap(t.rows[0][0]) == "ID"); CHECK(Unwrap("'12'", "`'") == "12"); }
    { Table t; Options o; o.hasHeader = false; CHECK(t.Parse("1\t60\n2\t90", o)); CHECK(t.delim == '\t'); CHECK(t.rows[1][1] == "90"); }
    { Table t; Options o; o.hasHeader = false; o.perRowDelim = true; CHECK(t.Parse("1,60\n2;90\n3\t120\n", o)); CHECK(t.rows.size() == 3); CHECK(t.rows[0][1] == "60"); CHECK(t.rows[1][1] == "90"); CHECK(t.rows[2][1] == "120"); }
    // table: "//" comments, a commented-out header stays a comment when hashHeader is off, header line number and text
    { Table t; Options o; o.slashComments = true; o.hashHeader = false; CHECK(t.Parse("// note\n#Kind,DisplayId,Old\n# more\nKind;DisplayId;Gravity\nItem;5;1\n", o)); CHECK(t.delim == ';'); CHECK(!t.headerWasComment);
      CHECK(t.headerLineNo == 4); CHECK(t.headerText == "Kind;DisplayId;Gravity"); CHECK(t.rows.size() == 1); CHECK(t.lineNos[0] == 5); CHECK(t.comments.size() == 3); }
    // table: separator by count: tab-aligned comma file, decimal commas in a ';' file
    { Table t; Options o; o.hasHeader = false; CHECK(t.Parse("1,\tIDs,\tx\n2,3,4\n", o)); CHECK(t.delim == ','); CHECK(t.rows[1][2] == "4"); }
    { Table t; Options o; o.hasHeader = false; CHECK(t.Parse("5;1,5;2,5\n", o)); CHECK(t.delim == ';'); CHECK(t.rows[0][1] == "1,5"); }
    { uint64_t m = 0; CHECK(!ParseU64("+5", &m)); }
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
