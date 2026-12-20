// See PhysicsOverrides.hpp.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)

#include "PhysicsOverrides.hpp"
#include "wxl_csv.hpp"

#include <cctype>
#include <cstdio>
#include <vector>

namespace wxl::equip::physics::overrides
{
    namespace csv = ::wxl::csv; // shared CSV reading: Engine/Source/WXL/Sdk/wxl_csv.hpp

    namespace
    {
        bool EqualsNoCase(const std::string& a, const char* b)
        {
            size_t i = 0;
            for (; i < a.size() && b[i]; ++i)
                if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
            return i == a.size() && !b[i];
        }

        bool ParseId(const std::string& text, uint32_t* out)
        {
            if (text.empty() || text.size() > 10) return false;
            uint64_t v = 0;
            for (char c : text)
            {
                if (c < '0' || c > '9') return false;
                v = v * 10 + uint64_t(c - '0');
            }
            if (v == 0 || v > 0x7FFFFFFFu) return false;
            *out = static_cast<uint32_t>(v);
            return true;
        }

        // A cell that says "use the ini's value": empty is handled by the caller, these are the spelled-out forms
        // (NA, N/A, a spreadsheet's #N/A, Default, Ini, or a lone dash).
        bool IsUseIniToken(const std::string& cell)
        {
            static const char* const tokens[] = { "na", "n/a", "#n/a", "default", "ini", "-" };
            for (const char* t : tokens)
                if (EqualsNoCase(cell, t)) return true;
            return false;
        }

        bool IsSilentColumn(const std::string& name)
        {
            static const char* const names[] = { "note", "notes", "comment", "comments", "name", "description" };
            for (const char* n : names)
                if (EqualsNoCase(name, n)) return true;
            return false;
        }

        struct Problems
        {
            std::string* out;
            void Add(size_t line, const char* fmt, const std::string& a = std::string(), const std::string& b = std::string())
            {
                if (!out) return;
                char buf[400];
                std::snprintf(buf, sizeof(buf), fmt, a.c_str(), b.c_str());
                *out += "PhysicsOverride.csv line " + std::to_string(line) + ": " + buf + "\n";
            }
        };
    }

    const tuning::Overrides* Table::Find(Kind kind, uint32_t displayId) const
    {
        const auto& map = kind == Kind::Item ? items : creatures;
        const auto it = map.find(displayId);
        return it == map.end() ? nullptr : &it->second;
    }

    Table Parse(const std::string& textIn, std::string* problemsOut)
    {
        Table table;
        Problems problems{ problemsOut };

        // '#' and '//' lines are comments (a commented-out header stays one); the first other line is the header, its separator
        // (',' or ';', tab too) decides the whole file.
        csv::Table file;
        csv::Options opt;
        opt.hashHeader = false;
        opt.slashComments = true;
        if (!file.Parse(textIn, opt))
        {
            if (problems.out) *problems.out += "PhysicsOverride.csv: no header line; nothing was read\n";
            return table;
        }

        int kindCol = -1, idCol = -1;
        std::vector<int> keyOfColumn;   // column -> multiplier key index, -1 for none
        {
            const size_t lineNo = static_cast<size_t>(file.headerLineNo);
            const std::vector<std::string>& cols = file.header;
            keyOfColumn.assign(cols.size(), -1);
            uint32_t seen = 0;
            for (size_t c = 0; c < cols.size(); ++c)
            {
                if (EqualsNoCase(cols[c], "kind")) kindCol = int(c);
                else if (EqualsNoCase(cols[c], "displayid") || EqualsNoCase(cols[c], "display_id")) idCol = int(c);
                else if (cols[c].empty() || IsSilentColumn(cols[c])) continue;
                else
                {
                    const int key = tuning::FindKey(cols[c].c_str());
                    if (key >= 0)
                    {
                        if (seen & (1u << key))
                            problems.Add(lineNo, "column '%s' is listed twice; the later one is used%s", cols[c]);
                        seen |= 1u << key;
                        keyOfColumn[c] = key;
                    }
                    else problems.Add(lineNo, "unknown column '%s' ignored (the parameters are named like the ini keys, e.g. GravityScale)", cols[c]);
                }
            }
            if (kindCol < 0 || idCol < 0)
            {
                problems.Add(lineNo, "the header needs the columns Kind and DisplayId (found: '%s'); nothing was read", file.headerText);
                return Table{};
            }
            // the whole set is required: a row then states every parameter, or says to use the ini's value
            const uint32_t all = (1u << tuning::kKeyCount) - 1;
            if ((seen & all) != all)
            {
                std::string missing;
                for (int k = 0; k < tuning::kKeyCount; ++k)
                    if (!(seen & (1u << k))) missing += (missing.empty() ? "" : ", ") + std::string(tuning::KeyName(k));
                problems.Add(lineNo, "the header must list the whole set of parameters; missing: %s (see PhysicsOverride.example.csv); nothing was read", missing);
                return Table{};
            }
        }

        for (size_t rowIndex = 0; rowIndex < file.rows.size(); ++rowIndex)
        {
            const size_t lineNo = static_cast<size_t>(file.lineNos[rowIndex]);
            const std::vector<std::string>& cells = file.rows[rowIndex];
            if (size_t(kindCol) >= cells.size() || size_t(idCol) >= cells.size())
            {
                problems.Add(lineNo, "row too short (needs Kind and DisplayId); skipped%s", std::string());
                continue;
            }

            Kind kind;
            if (EqualsNoCase(cells[kindCol], "item")) kind = Kind::Item;
            else if (EqualsNoCase(cells[kindCol], "creature")) kind = Kind::Creature;
            else
            {
                problems.Add(lineNo, "unknown Kind '%s' (use Item or Creature); skipped", cells[kindCol]);
                continue;
            }
            uint32_t id = 0;
            if (!ParseId(cells[idCol], &id))
            {
                problems.Add(lineNo, "DisplayId '%s' is not a whole number above 0; skipped", cells[idCol]);
                continue;
            }

            tuning::Overrides row;
            for (size_t c = 0; c < cells.size() && c < keyOfColumn.size(); ++c)
            {
                const int key = keyOfColumn[c];
                if (key < 0 || cells[c].empty() || IsUseIniToken(cells[c])) continue;   // the ini's value stays
                float v = 1.0f;
                bool clamped = false;
                if (!tuning::ParseKeyValue(key, cells[c].c_str(), &v, &clamped))
                {
                    problems.Add(lineNo, (std::string(tuning::KeyName(key)) + "='%s' is not a number (use 1.25, or 1,25 in a ';' file; leave it empty, or write NA or Default, for the ini's value); that cell is ignored%s").c_str(),
                                 cells[c]);
                    continue;
                }
                if (clamped)
                {
                    char buf[32];
                    std::snprintf(buf, sizeof(buf), "%g", v);
                    problems.Add(lineNo, (std::string(tuning::KeyName(key)) + "='%s' is outside its range; clamped to %s").c_str(), cells[c], buf);
                }
                tuning::SetOverride(row, key, v);
            }
            if (!row.Any())
            {
                problems.Add(lineNo, "every parameter of this row is empty, NA or Default (nothing to override); skipped%s", std::string());
                continue;
            }

            auto& map = kind == Kind::Item ? table.items : table.creatures;
            if (map.count(id))
                problems.Add(lineNo, "this display is listed twice; the later row wins%s", std::string());
            map[id] = row;
        }
        return table;
    }
}
