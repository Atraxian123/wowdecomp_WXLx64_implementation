// The sidecar's parser: SpellVisualExtra.csv -> a table keyed by SpellVisual.dbc id. No engine, no module API: it is a
// plain function over text, so it is tested on its own (Tools/WxlModuleTest/spell_visual_extra_test.cpp).
// Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <unordered_map>
#include <vector>

namespace wxl::spellvisualextra
{
    /// One sidecar row: a SpellVisualKit.dbc id per moment, 0 for none.
    struct Row
    {
        uint32_t precast = 0;   // TargetPrecastKit:     on the target(s) while the caster is precasting
        uint32_t cast    = 0;   // TargetCastKit:        on the targets hit when the spell goes off
        uint32_t channel = 0;   // TargetChannelKit:     on the channel's target while the caster channels
        uint32_t area    = 0;   // TargetPrecastAreaKit: on the target area while the caster is precasting

        // The second projectile (see SpellVisualExtra.md). A spell visual is opted in when any of the six cells is filled in (a ProjectileFlags of 0 counts).
        uint32_t secondProjectile = 0;   // SecondProjectile:   a SpellVisual.dbc id to take the second projectile from; 0 = the spell's own second SpellVisualID
        uint32_t secondImpact     = 0;   // SecondImpactKit:    the SpellVisualKit.dbc id its impact plays; 0 = that visual's own impact kit
        uint32_t secondPrecast    = 0;   // SecondPrecastKit:   the SpellVisualKit.dbc id played on the caster during the precast when the second projectile is queued; 0 = none
        uint32_t secondCast       = 0;   // SecondCastKit:      the SpellVisualKit.dbc id played on the caster when the spell goes off with the second projectile; 0 = none
        uint32_t secondMotion     = 0;   // SecondProjectileMotion: the SpellMissileMotion.dbc id (motion function) the second projectile flies with; 0 = the first projectile's
        uint32_t projFlags        = 0;   // ProjectileFlags:    0 both projectiles every time, 1 alternate, 2 random
        bool     projectiles      = false;

        // Visual effects (VisualEffectsExtra.csv ids, 0 = none), to the right of ProjectileFlags: kFxCasterPrecast .. kFxTargetState. The caster
        // ones act on the casting unit, the target ones on the unit(s) the matching target kit goes on (see SpellVisualExtra.md).
        uint32_t fx[8]            = {};
        bool     effects          = false;
    };

    enum FxSlot : int { kFxCasterPrecast = 0, kFxCasterCast, kFxCasterChannel, kFxCasterState, kFxTargetPrecast, kFxTargetCast, kFxTargetChannel, kFxTargetState, kFxCount };

    using RowTable = std::unordered_map<uint32_t, Row>;      // keyed by SpellVisual.dbc id (the ID column) or by spell id (the SpellID column)

    namespace csv
    {
        inline std::string Trim(const std::string& s)
        {
            size_t a = 0, b = s.size();
            while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
            while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
            return s.substr(a, b - a);
        }

        /// A header name with case, spaces, '_' and '-' taken out: "Target_Precast Kit" == "targetprecastkit".
        inline std::string Key(const std::string& name)
        {
            std::string k;
            for (char c : Trim(name))
            {
                if (c == ' ' || c == '_' || c == '-' || c == '"') continue;
                k += (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
            }
            return k;
        }

        /// The separator the file uses, from its first line: ';' if the line has one (and no more commas than that), else ',' or a tab, whichever appears most.
        /// A ';' ahead of the count of tabs: a file whose columns are lined up with tabs has more of those than separators.
        inline char DetectDelimiter(const std::string& line)
        {
            size_t semi = 0, comma = 0, tab = 0;
            bool quoted = false;
            for (char c : line)
            {
                if (c == '"') quoted = !quoted;
                else if (!quoted) { if (c == ';') ++semi; else if (c == ',') ++comma; else if (c == '\t') ++tab; }
            }
            if (semi > 0 && semi >= comma) return ';';
            if (comma >= tab && comma > 0) return ',';
            if (tab > 0) return '\t';
            return ',';
        }

        inline std::vector<std::string> Split(const std::string& line, char delim)
        {
            std::vector<std::string> cells;
            std::string cur;
            bool quoted = false;
            for (char c : line)
            {
                if (c == '"') { quoted = !quoted; continue; }
                if (c == delim && !quoted) { cells.push_back(Trim(cur)); cur.clear(); continue; }
                cur += c;
            }
            cells.push_back(Trim(cur));
            return cells;
        }

        /// A whole-number cell: decimal or 0x hex, no sign, no trailing text. false for anything else (empty included).
        inline bool ParseUInt(const std::string& text, uint32_t& out)
        {
            const std::string t = Trim(text);
            if (t.empty() || t[0] == '-' || t[0] == '+') return false;
            char* end = nullptr;
            const bool hex = t.size() > 2 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X');
            const unsigned long long v = std::strtoull(t.c_str() + (hex ? 2 : 0), &end, hex ? 16 : 10);
            if (!end || *end != '\0' || v > 0xFFFFFFFFull) return false;
            out = static_cast<uint32_t>(v);
            return true;
        }
    }

    /// Parses the sidecar text into `out` (which is cleared first) and returns the number of rows kept. `problems` gets one
    /// line per thing that was wrong ("line 7: ..."); a bad cell is read as "no kit", a bad row is skipped, the rest is kept.
    ///
    /// Columns (named in a header line, in any order, any case): ID, TargetPrecastKit, TargetCastKit, TargetChannelKit,
    /// TargetPrecastAreaKit, SecondProjectile, SecondImpactKit, SecondPrecastKit, SecondCastKit, SecondProjectileMotion, ProjectileFlags. Without a header line the order is the one above. The separator is ';', ',' or a tab. Lines
    /// starting with '#' or '//' and empty lines are skipped. An empty cell or 0 means no kit.
    ///
    /// The last column, SpellID, makes a row about one spell instead of every spell that shares a SpellVisual id: such a row goes to `spellOut`, keyed by the spell id, and its
    /// ID cell is not needed. It has the kits and the effects; the second-projectile cells are for rows keyed by ID only (the client launches those by visual) and are ignored
    /// in it, and said. `out` gets the ID rows, as before; the returned count is of the ID rows (use `spellOut.size()` for the others).
    inline size_t ParseSidecar(const std::string& text, RowTable& out, RowTable& spellOut, std::string& problems);

    inline size_t ParseSidecar(const std::string& text, RowTable& out, std::string& problems)
    {
        RowTable spells;
        return ParseSidecar(text, out, spells, problems);
    }

    inline size_t ParseSidecar(const std::string& text, RowTable& out, RowTable& spellOut, std::string& problems)
    {
        out.clear();
        spellOut.clear();
        problems.clear();
        size_t pos = (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF && static_cast<unsigned char>(text[1]) == 0xBB &&
                      static_cast<unsigned char>(text[2]) == 0xBF) ? 3 : 0;

        // id, precast, cast, channel, area, second projectile, second impact, second precast, second cast, second motion, flags, then the eight effect cells: the cell each is in, -1 = no column
        int col[20] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19 };      // [19]: SpellID
        static const char* const kNames[19] = { "ID", "TargetPrecastKit", "TargetCastKit", "TargetChannelKit", "TargetPrecastAreaKit", "SecondProjectile", "SecondImpactKit", "SecondPrecastKit", "SecondCastKit", "SecondProjectileMotion", "ProjectileFlags",
                                                "CasterPrecastEffect", "CasterCastEffect", "CasterChannelEffect", "CasterStateEffect", "TargetPrecastEffect", "TargetCastEffect", "TargetChannelEffect", "TargetStateEffect" };
        char delim = 0;
        bool first = true;
        int lineNo = 0;

        auto problem = [&](int line, const std::string& what) { problems += "line " + std::to_string(line) + ": " + what + "\n"; };

        while (pos <= text.size())
        {
            const size_t eol = text.find('\n', pos);
            const std::string raw = text.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
            pos = eol == std::string::npos ? text.size() + 1 : eol + 1;
            ++lineNo;

            const std::string line = csv::Trim(raw);
            if (line.empty() || line[0] == '#' || line.compare(0, 2, "//") == 0) continue;

            if (!delim) delim = csv::DetectDelimiter(line);
            const std::vector<std::string> cells = csv::Split(line, delim);

            uint32_t probe = 0;
            if (first)
            {
                first = false;
                if (!csv::ParseUInt(cells[0], probe))     // the first cell is not a number: it is the header
                {
                    for (int& c : col) c = -1;
                    for (size_t i = 0; i < cells.size(); ++i) if (csv::Key(cells[i]) == "spellid") col[19] = static_cast<int>(i);
                    for (size_t i = 0; i < cells.size(); ++i)
                    {
                        const std::string k = csv::Key(cells[i]);
                        if (k == "id" || k == "spellvisualid" || k == "visualid") col[0] = static_cast<int>(i);
                        else if (k == "targetprecastkit")     col[1] = static_cast<int>(i);
                        else if (k == "targetcastkit")        col[2] = static_cast<int>(i);
                        else if (k == "targetchannelkit")     col[3] = static_cast<int>(i);
                        else if (k == "targetprecastareakit") col[4] = static_cast<int>(i);
                        else if (k == "secondprojectile")     col[5] = static_cast<int>(i);
                        else if (k == "secondimpactkit")      col[6] = static_cast<int>(i);
                        else if (k == "secondprecastkit")     col[7] = static_cast<int>(i);
                        else if (k == "secondcastkit")        col[8] = static_cast<int>(i);
                        else if (k == "secondprojectilemotion") col[9] = static_cast<int>(i);
                        else if (k == "projectileflags")      col[10] = static_cast<int>(i);
                        else
                            for (int f = 0; f < kFxCount; ++f)
                                if (k == csv::Key(kNames[11 + f])) col[11 + f] = static_cast<int>(i);
                    }
                    if (col[0] < 0 && col[19] < 0)
                    {
                        problem(lineNo, "the header has no ID column (and no SpellID column): the file is ignored");
                        return 0;
                    }
                    bool anyColumn = false;
                    for (int c = 1; c < 19; ++c) anyColumn = anyColumn || col[c] >= 0;
                    if (!anyColumn)
                        problem(lineNo, "the header names none of the kit, projectile or effect columns (TargetPrecastKit, TargetCastKit, TargetChannelKit, TargetPrecastAreaKit, SecondProjectile, SecondImpactKit, SecondPrecastKit, SecondCastKit, SecondProjectileMotion, ProjectileFlags, Caster/Target Precast/Cast/Channel/State Effect)");
                    continue;
                }
            }

            auto cell = [&](int index) -> std::string { return index >= 0 && static_cast<size_t>(index) < cells.size() ? cells[static_cast<size_t>(index)] : std::string(); };

            // a row about one spell (SpellID filled in) or about a SpellVisual id (ID)
            uint32_t id = 0, spellId = 0;
            bool bySpell = false;
            {
                const std::string sc = cell(col[19]);
                if (!sc.empty())
                {
                    if (!csv::ParseUInt(sc, spellId) || spellId == 0)
                    {
                        problem(lineNo, "the SpellID '" + sc + "' is not a spell id (a whole number above 0): row skipped");
                        continue;
                    }
                    bySpell = true;
                }
            }
            if (!bySpell && (!csv::ParseUInt(cell(col[0]), id) || id == 0))
            {
                problem(lineNo, "the ID '" + cell(col[0]) + "' is not a SpellVisual.dbc id (a whole number above 0): row skipped");
                continue;
            }

            Row row;
            uint32_t* const dst[4] = { &row.precast, &row.cast, &row.channel, &row.area };
            for (int k = 0; k < 4; ++k)
            {
                const std::string c = cell(col[k + 1]);
                if (c.empty()) continue;
                uint32_t v = 0;
                if (csv::ParseUInt(c, v)) *dst[k] = v;
                else problem(lineNo, std::string(kNames[k + 1]) + " '" + c + "' is not a whole number: read as no kit");
            }

            // the second projectile's six cells: a visual id, three kits, a motion function and the flags (a flags cell that is filled in, even with 0, opts the spell visual in)
            uint32_t* const proj[6] = { &row.secondProjectile, &row.secondImpact, &row.secondPrecast, &row.secondCast, &row.secondMotion, &row.projFlags };
            for (int k = 0; k < 6; ++k)
            {
                const std::string c = cell(col[k + 5]);
                if (c.empty()) continue;
                uint32_t v = 0;
                if (csv::ParseUInt(c, v)) { *proj[k] = v; if (k == 5) row.projectiles = true; }
                else problem(lineNo, std::string(kNames[k + 5]) + " '" + c + "' is not a whole number: read as empty");
            }
            if (row.secondProjectile || row.secondImpact || row.secondPrecast || row.secondCast || row.secondMotion) row.projectiles = true;

            // the eight effect cells: ids of VisualEffectsExtra.csv
            for (int k = 0; k < kFxCount; ++k)
            {
                const std::string c = cell(col[11 + k]);
                if (c.empty()) continue;
                uint32_t v = 0;
                if (csv::ParseUInt(c, v)) { row.fx[k] = v; if (v) row.effects = true; }
                else problem(lineNo, std::string(kNames[11 + k]) + " '" + c + "' is not a whole number: read as no effect");
            }

            if (bySpell && (row.projectiles || row.secondProjectile || row.secondImpact || row.secondPrecast || row.secondCast || row.secondMotion || row.projFlags))
            {
                problem(lineNo, "SpellID " + std::to_string(spellId) + ": the second projectile cells only work in a row keyed by ID (the client launches projectiles by SpellVisual id): ignored");
                row.secondProjectile = row.secondImpact = row.secondPrecast = row.secondCast = row.secondMotion = row.projFlags = 0;
                row.projectiles = false;
            }
            if (!row.precast && !row.cast && !row.channel && !row.area && !row.projectiles && !row.effects) continue;      // nothing to draw: not worth a row
            RowTable& dstTable = bySpell ? spellOut : out;
            const uint32_t key = bySpell ? spellId : id;
            if (dstTable.count(key)) problem(lineNo, std::string(bySpell ? "SpellID " : "ID ") + std::to_string(key) + " is listed again: this row replaces the earlier one");
            dstTable[key] = row;
        }
        return out.size();
    }
}
