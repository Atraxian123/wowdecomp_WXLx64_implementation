// The sidecar's parser: SpellVisualExtra.csv -> a table keyed by SpellVisual.dbc id. No engine, no module API: it is a
// plain function over text, so it is tested on its own (Tools/WxlModuleTest/spell_visual_extra_test.cpp).
// Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)
#pragma once

#include "wxl_csv.hpp"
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

    // CSV reading is shared (Engine/Source/WXL/Sdk/wxl_csv.hpp); this namespace keeps the names the two parsers use.
    namespace csv
    {
        using Table   = ::wxl::csv::Table;
        using Options = ::wxl::csv::Options;

        inline std::string Trim(const std::string& s) { return ::wxl::csv::Trim(s); }

        /// A header name with case, spaces, '_' and every other non-alphanumeric taken out: "Target_Precast Kit" == "targetprecastkit".
        inline std::string Key(const std::string& name) { return ::wxl::csv::NormalizeName(name); }

        /// A whole-number cell: decimal or 0x hex, no sign, no trailing text, up to 4294967295. false for anything else (empty included).
        inline bool ParseUInt(const std::string& text, uint32_t& out)
        {
            uint64_t v = 0;
            if (!::wxl::csv::ParseU64(text.c_str(), &v) || v > 0xFFFFFFFFull) return false;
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

        // id, precast, cast, channel, area, second projectile, second impact, second precast, second cast, second motion, flags, then the eight effect cells: the cell each is in, -1 = no column
        int col[20] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19 };      // [19]: SpellID
        static const char* const kNames[19] = { "ID", "TargetPrecastKit", "TargetCastKit", "TargetChannelKit", "TargetPrecastAreaKit", "SecondProjectile", "SecondImpactKit", "SecondPrecastKit", "SecondCastKit", "SecondProjectileMotion", "ProjectileFlags",
                                                "CasterPrecastEffect", "CasterCastEffect", "CasterChannelEffect", "CasterStateEffect", "TargetPrecastEffect", "TargetCastEffect", "TargetChannelEffect", "TargetStateEffect" };
        bool first = true;

        auto problem = [&](int line, const std::string& what) { problems += "line " + std::to_string(line) + ": " + what + "\n"; };

        csv::Table table;
        csv::Options opt;
        opt.hasHeader = false;      // the first row is the header when its first cell is not a number
        opt.slashComments = true;   // '#' and '//' lines are comments
        table.Parse(text, opt);

        for (size_t rowIndex = 0; rowIndex < table.rows.size(); ++rowIndex)
        {
            const int lineNo = table.lineNos[rowIndex];
            const std::vector<std::string>& cells = table.rows[rowIndex];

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
