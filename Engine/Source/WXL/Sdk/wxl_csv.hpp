// Shared CSV reading for the client modules and the core: one tokenizer, one column lookup, one set of number parsers.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)
//
// Before this header the equip, weapon and creature modules each carried a byte-identical copy of these helpers. Header-only
// (standard library only), so every module DLL that already includes wxl_module.hpp can include it without linking anything.
//
// What it reads
//   * the field separator is ',' or ';' (tab too for Table::Parse), chosen PER FILE from its header line, never per row, so a
//     geoset list such as 401,2301 keeps its commas in a ';' file;
//   * double quotes group a field ("a;b", "" = a quote); a line ends at CR or LF unless it is inside quotes;
//   * column names match without regard to case, spaces, '_' and any other non-alphanumeric: "spell_id" == "SpellID";
//   * Table::Parse also skips empty lines and '#' comment lines (kept in Table::comments), accepts a header written as a comment
//     ("#ID,ConeDegrees") and a UTF-8 BOM.
#pragma once

#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace wxl::csv
{
    /// Spaces and tabs off the front, spaces, tabs, CR and LF off the back.
    inline std::string Trim(std::string value)
    {
        size_t first = 0;
        while (first < value.size() && (value[first] == ' ' || value[first] == '\t')) ++first;
        size_t last = value.size();
        while (last > first)
        {
            const char c = value[last - 1];
            if (c != ' ' && c != '\t' && c != '\r' && c != '\n') break;
            --last;
        }
        return value.substr(first, last - first);
    }

    /// Lower-cased letters and digits only: the key two column names are compared by.
    inline std::string NormalizeName(const std::string& value)
    {
        std::string out;
        out.reserve(value.size());
        for (char c : value)
        {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out.push_back(c);
        }
        return out;
    }

    /// ';' when the header line has one outside quotes (column names never contain a separator), otherwise ','.
    inline char DelimiterOf(const char* headerLine)
    {
        bool quoted = false;
        for (const char* p = headerLine; p && *p && *p != '\r' && *p != '\n'; ++p)
        {
            if (*p == '"') quoted = !quoted;
            else if (!quoted && *p == ';') return ';';
        }
        return ',';
    }

    /// One line into trimmed fields. The last field is always added, so "a,b," is three fields.
    inline std::vector<std::string> ParseLine(const char* line, char delim = ',')
    {
        std::vector<std::string> fields;
        std::string field;
        bool quoted = false;
        for (const char* p = line; *p; ++p)
        {
            char c = *p;
            if (c == '\r' || c == '\n')
            {
                if (!quoted) break;
            }
            if (quoted)
            {
                if (c == '"')
                {
                    if (p[1] == '"') { field.push_back('"'); ++p; }
                    else quoted = false;
                }
                else field.push_back(c);
            }
            else
            {
                if (c == '"') quoted = true;
                else if (c == delim) { fields.push_back(Trim(field)); field.clear(); }
                else field.push_back(c);
            }
        }
        fields.push_back(Trim(field));
        return fields;
    }

    /// Index of the column called name (NormalizeName comparison), -1 when the header has none.
    inline int FindColumn(const std::vector<std::string>& header, const char* name)
    {
        const std::string wanted = NormalizeName(name);
        for (size_t i = 0; i < header.size(); ++i)
            if (NormalizeName(header[i]) == wanted)
                return static_cast<int>(i);
        return -1;
    }

    /// The cell of a row, "" when the column is -1 or the row is shorter.
    inline const char* Field(const std::vector<std::string>& row, int column) noexcept
    {
        if (column < 0 || static_cast<size_t>(column) >= row.size()) return "";
        return row[static_cast<size_t>(column)].c_str();
    }

    /// Decimal digits at the start of text (strtoul semantics: leading sign/space accepted, trailing text ignored).
    inline bool ParseU32(const char* text, uint32_t* out) noexcept
    {
        if (!text || !*text || !out) return false;
        char* end = nullptr;
        unsigned long value = std::strtoul(text, &end, 10);
        if (end == text) return false;
        *out = static_cast<uint32_t>(value);
        return true;
    }

    /// Decimal or 0x hex, the whole text (surrounding blanks allowed). For masks such as the spell custom attributes.
    inline bool ParseU64(const char* text, uint64_t* out) noexcept
    {
        if (!text || !out) return false;
        while (*text == ' ' || *text == '\t') ++text;
        if (!*text || *text == '-' || *text == '+') return false;
        char* end = nullptr;
        const unsigned long long value = std::strtoull(text, &end, (text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) ? 16 : 10);
        if (end == text) return false;
        while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') ++end;
        if (*end) return false;
        *out = value;
        return true;
    }

    /// A number with a decimal point allowed, the whole text.
    inline bool ParseFloat(const char* text, float* out) noexcept
    {
        if (!text || !*text || !out) return false;
        char* end = nullptr;
        const float value = std::strtof(text, &end);
        if (end == text) return false;
        while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') ++end;
        if (*end) return false;
        *out = value;
        return true;
    }

    /// Removes any of the wrapper characters from both ends of a cell: the backticks, apostrophes and quotes a SQL export leaves
    /// around names and values ("`ID`", "'12'").
    inline std::string Unwrap(std::string cell, const char* wrappers = "`")
    {
        auto is = [wrappers](char c) { for (const char* w = wrappers; *w; ++w) if (*w == c) return true; return false; };
        while (!cell.empty() && is(cell.front())) cell.erase(cell.begin());
        while (!cell.empty() && is(cell.back())) cell.pop_back();
        return cell;
    }

    struct Options
    {
        char delim = 0;           ///< 0 = take it from the header line (';', tab, ','); headerless: from the first row (';', tab, ',')
        bool hasHeader = true;    ///< false: every non-comment line is a row (SpellCone.csv style, columns by position)
        bool sqlComments = false; ///< lines starting with "--" are comments too (an export pasted from a SQL console)
        bool slashComments = false; ///< lines starting with "//" are comments too
        bool hashHeader = true;   ///< a '#' line made of bare column names is the header ("#ID,ConeDegrees"); false: '#' lines are only comments
        bool perRowDelim = false; ///< headerless only: every row picks its own separator (tab, else ';', else ','), as the spell area files always did
    };

    /// A whole file: comments, header, rows. Loaders that need the rows only (and their own log lines) use ParseLine on the lines.
    struct Table
    {
        char delim = ',';
        bool headerWasComment = false; ///< the header was written as "#Name,Name"
        std::vector<std::string> header;
        int headerLineNo = 0;              ///< 1-based line of the header
        std::string headerText;            ///< the header line as written (trimmed, without a leading '#'), for messages
        std::vector<std::vector<std::string>> rows;
        std::vector<int> lineNos;          ///< 1-based line of the file each row came from (comments and blank lines count), for messages
        std::vector<std::string> comments; ///< every '#' line that is not the header, without the line break

        int col(const char* name) const { return FindColumn(header, name); }

        /// Splits text into lines and fills the table. Returns false when hasHeader is set and no header line was found.
        bool Parse(std::string_view text, const Options& opt = {})
        {
            *this = Table{};
            if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF && static_cast<unsigned char>(text[1]) == 0xBB &&
                static_cast<unsigned char>(text[2]) == 0xBF)
                text.remove_prefix(3);

            bool haveHeader = !opt.hasHeader;
            bool delimKnown = opt.delim != 0 || opt.hasHeader; // headerless: taken from the first row
            delim = opt.delim ? opt.delim : ',';
            int lineNo = 0;
            size_t pos = 0;
            while (pos < text.size())
            {
                size_t end = text.find_first_of("\r\n", pos);
                if (end == std::string_view::npos) end = text.size();
                const std::string line(text.substr(pos, end - pos));
                pos = end;
                if (pos < text.size() && text[pos] == '\r' && pos + 1 < text.size() && text[pos + 1] == '\n') ++pos;
                if (pos < text.size()) ++pos;

                ++lineNo;
                const std::string t = Trim(line);
                if (t.empty()) continue;
                if (opt.sqlComments && t.compare(0, 2, "--") == 0) { comments.push_back(line); continue; }
                if (opt.slashComments && t.compare(0, 2, "//") == 0) { comments.push_back(line); continue; }

                if (!haveHeader)
                {
                    const bool commented = t[0] == '#';
                    const std::string body = commented ? t.substr(1) : t;
                    const char d = opt.delim ? opt.delim : DetectDelimiter(body);
                    if (commented && (!opt.hashHeader || !LooksLikeHeader(body, d)))
                    {
                        comments.push_back(line);
                        continue;
                    }
                    delim = d;
                    header = ParseLine(body.c_str(), d);
                    headerWasComment = commented;
                    headerLineNo = lineNo;
                    headerText = Trim(body);
                    haveHeader = true;
                    continue;
                }
                if (t[0] == '#') { comments.push_back(line); continue; }
                if (opt.perRowDelim && !opt.hasHeader && !opt.delim) delim = t.find('\t') != std::string::npos ? '\t' : t.find(';') != std::string::npos ? ';' : ',';
                else if (!delimKnown) { delim = DetectDelimiter(t); delimKnown = true; }
                rows.push_back(ParseLine(line.c_str(), delim));
                lineNos.push_back(lineNo);
            }
            return haveHeader && (!opt.hasHeader || !header.empty());
        }

    private:
        static char DetectDelimiter(const std::string& line)
        {
            bool quoted = false;
            size_t semi = 0, tab = 0, comma = 0;
            for (char c : line)
            {
                if (c == '"') quoted = !quoted;
                else if (!quoted) { if (c == ';') ++semi; else if (c == '\t') ++tab; else if (c == ',') ++comma; }
            }
            // ';' wins when it is at least as common as ',' (a ';' file may hold decimal commas); then ',' over a tab, because a file
            // whose columns are lined up with tabs has more of those than separators
            if (semi > 0 && semi >= comma) return ';';
            if (comma >= tab && comma > 0) return ',';
            if (tab > 0) return '\t';
            return ',';
        }

        // A '#' line is the header when it has at least two fields and every field is a bare identifier (letters, digits, '_');
        // "# spell id, degrees" and "# SpellVisualExtra.csv: put it in ..." are comments.
        static bool LooksLikeHeader(const std::string& body, char d)
        {
            const std::vector<std::string> f = ParseLine(body.c_str(), d);
            if (f.size() < 2) return false;
            for (const std::string& name : f)
            {
                if (name.empty()) return false;
                for (char c : name)
                    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return false;
            }
            return true;
        }
    };
}
