// Spell FX: the sidecar tables and their CSV reader. No engine headers. See README.md.
#pragma once

#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxLooks.h"

#include <cstdint>
#include <cstdlib>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace spellfx
{
    struct SpellRow   { uint32_t visual = 0; int priority = 0; int weight = 1; uint32_t condition[3] = { 0, 0, 0 }; std::string pickMode; };
    struct EventRow   { uint32_t start = 0, end = 0, target = 0, kit = 0; int missileSlot = -1; int startOffset = 0, endOffset = 0; };   // offsets in ms
    struct KitEffect  { uint32_t type = 0, ref = 0; int attachment = 19; float scale = 1.0f; };
    struct EffectName { std::string path; float scale = 1.0f; };
    struct Procedure  { uint32_t id = 0; int proc = -1; float param[4] = { 0, 0, 0, 0 }; };   // one CharProc slot of SpellVisualKit.dbc
    // One line of Conditions.csv. Rows of an id with the same `group` must all hold; any one group is enough.
    enum class Query : uint32_t { AuraStacks, HealthPct, Class, Race, Gender, Relation, Item, Spell, Unknown };
    struct Condition  { Query query = Query::Unknown; bool onTarget = false, negate = false; long value1 = 0, value2 = 0; std::string compare; uint32_t group = 0; };
    struct Emission   { uint32_t effectName = 0, sound = 0; float radius = 0.0f, scale = 1.0f; int interval = 250, count = 1, duration = 2000;
                        std::string pattern; };                       // radius 0 = the spell's own
    struct Barrage    { uint32_t effectName = 0, motion = 0, sound = 0; int count = 8, interval = 120, slot = 100;
                        float spread = 3.0f, speed = 0.0f; int launch = -1, impact = 34; };
    struct MissileRow { int slot = 0; uint32_t effectName = 0, motion = 0, sound = 0; int impactAttachment = 34;
                        int launchAttachment = -1; float speed = 0.0f; int followHeight = 0, followDropSpeed = 0, followApproach = 0, followFlags = 0; };

    struct Data
    {
        std::map<uint32_t, std::vector<SpellRow>>   spells;       // by SpellID
        std::map<uint32_t, uint32_t>                visualSet;    // VisualID -> MissileSetID
        std::map<uint32_t, std::vector<EventRow>>   events;       // by VisualID
        std::map<uint32_t, std::vector<KitEffect>>  kits;         // by KitID
        std::map<uint32_t, EffectName>              effectNames;  // by EffectNameID
        std::map<uint32_t, std::vector<MissileRow>> missiles;     // by MissileSetID
        std::map<uint32_t, Procedure>               procedures;   // by ProcedureID
        std::map<uint32_t, Emission>                emissions;    // by ID
        std::map<uint32_t, Barrage>                 barrages;     // by ID
        std::map<uint32_t, std::vector<Condition>>  conditions;   // by ConditionID
        std::map<std::pair<uint32_t, uint32_t>, Look> looks;      // by (EffectType, ID)
    };

    // ';' separated, the first line that is not empty or a '#' comment names the columns.
    class Csv
    {
    public:
        explicit Csv(const std::string& text)
        {
            std::istringstream in(text);
            std::string line;
            while (std::getline(in, line))
            {
                if (line.compare(0, 3, "\xEF\xBB\xBF") == 0) line.erase(0, 3);
                const std::string trimmed = Trim(line);
                if (trimmed.empty() || trimmed[0] == '#') continue;
                std::vector<std::string> cells;
                size_t from = 0;
                for (;;)
                {
                    const size_t to = line.find(';', from);
                    cells.push_back(Trim(line.substr(from, to == std::string::npos ? std::string::npos : to - from)));
                    if (to == std::string::npos) break;
                    from = to + 1;
                }
                if (m_columns.empty()) m_columns = cells; else m_rows.push_back(cells);
            }
        }

        size_t Rows() const { return m_rows.size(); }

        std::string Text(size_t row, const char* column) const
        {
            for (size_t i = 0; i < m_columns.size(); ++i)
                if (m_columns[i] == column) return i < m_rows[row].size() ? m_rows[row][i] : std::string();
            return std::string();
        }
        long Int(size_t row, const char* column, long fallback = 0) const
        {
            const std::string s = Text(row, column);
            return s.empty() ? fallback : std::strtol(s.c_str(), nullptr, 10);
        }
        // decimal or 0x hexadecimal
        uint32_t Bits(size_t row, const char* column) const
        {
            return static_cast<uint32_t>(std::strtoul(Text(row, column).c_str(), nullptr, 0));
        }
        uint32_t Color(size_t row, const char* column) const
        {
            const std::string s = Text(row, column);
            return s.empty() ? 0xFFFFFFu : static_cast<uint32_t>(std::strtoul(s.c_str(), nullptr, 0));
        }
        float Float(size_t row, const char* column, float fallback) const
        {
            const std::string s = Text(row, column);
            return s.empty() ? fallback : std::strtof(s.c_str(), nullptr);
        }

    private:
        static std::string Trim(const std::string& s)
        {
            const size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
            return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
        }
        std::vector<std::string> m_columns;
        std::vector<std::vector<std::string>> m_rows;
    };

    // `read(name)` returns the text of one file, empty when it is missing.
    template <class Read> Data LoadData(Read read)
    {
        Data d;
        { Csv c(read("Spells.csv"));
          for (size_t i = 0; i < c.Rows(); ++i)
          {
              SpellRow r;
              r.visual = c.Int(i, "VisualID"); r.priority = c.Int(i, "Priority"); r.weight = c.Int(i, "Weight", 1);
              r.condition[0] = c.Int(i, "ConditionID1"); r.condition[1] = c.Int(i, "ConditionID2"); r.condition[2] = c.Int(i, "ConditionID3");
              r.pickMode = c.Text(i, "PickMode");
              if (c.Int(i, "SpellID") && r.visual) d.spells[c.Int(i, "SpellID")].push_back(r);
          } }
        { Csv c(read("Visuals.csv"));
          for (size_t i = 0; i < c.Rows(); ++i)
              if (c.Int(i, "VisualID")) d.visualSet[c.Int(i, "VisualID")] = c.Int(i, "MissileSetID"); }
        { Csv c(read("Events.csv"));
          for (size_t i = 0; i < c.Rows(); ++i)
          {
              EventRow r;
              r.start = c.Int(i, "StartEvent"); r.end = c.Int(i, "EndEvent"); r.target = c.Int(i, "Target");
              r.kit = c.Int(i, "KitID"); r.missileSlot = c.Int(i, "MissileSlot", -1);
              r.startOffset = c.Int(i, "StartOffsetMs"); r.endOffset = c.Int(i, "EndOffsetMs");
              if (r.startOffset < 0) r.startOffset = 0;        // an effect cannot start before its event is known
              if (r.endOffset < 0) r.endOffset = 0;
              if (c.Int(i, "VisualID") && r.start && r.kit) d.events[c.Int(i, "VisualID")].push_back(r);
          } }
        { Csv c(read("KitEffects.csv"));
          for (size_t i = 0; i < c.Rows(); ++i)
          {
              KitEffect r;
              r.type = c.Int(i, "EffectType"); r.ref = c.Int(i, "Ref");
              r.attachment = c.Int(i, "Attachment", 19); r.scale = c.Float(i, "Scale", 1.0f);
              if (c.Int(i, "KitID") && r.type && (r.ref || r.type == 6 || r.type == 10))     // animation 0 is Stand
                  d.kits[c.Int(i, "KitID")].push_back(r);
          } }
        { Csv c(read("EffectNames.csv"));
          for (size_t i = 0; i < c.Rows(); ++i)
          {
              EffectName r{ c.Text(i, "ModelPath"), c.Float(i, "Scale", 1.0f) };
              if (c.Int(i, "EffectNameID") && !r.path.empty()) d.effectNames[c.Int(i, "EffectNameID")] = r;
          } }
        { Csv c(read("Missiles.csv"));
          for (size_t i = 0; i < c.Rows(); ++i)
          {
              MissileRow r;
              r.slot = c.Int(i, "Slot"); r.effectName = c.Int(i, "EffectNameID"); r.motion = c.Int(i, "MotionID");
              r.sound = c.Int(i, "SoundID"); r.impactAttachment = c.Int(i, "ImpactAttachment", 34);
              r.launchAttachment = c.Int(i, "LaunchAttachment", -1);
              r.followHeight = c.Int(i, "FollowHeight"); r.followDropSpeed = c.Int(i, "FollowDropSpeed");
              r.followApproach = c.Int(i, "FollowApproach"); r.followFlags = c.Int(i, "FollowFlags");
              if (c.Int(i, "MissileSetID") && r.effectName) d.missiles[c.Int(i, "MissileSetID")].push_back(r);
          } }
        { Csv c(read("SpellVisualProcedures.csv"));
          for (size_t i = 0; i < c.Rows(); ++i)
          {
              Procedure r;
              r.id = c.Int(i, "ProcedureID"); r.proc = c.Int(i, "CharProc", -1);
              r.param[0] = c.Float(i, "CharParamZero", 0.0f); r.param[1] = c.Float(i, "CharParamOne", 0.0f);
              r.param[2] = c.Float(i, "CharParamTwo", 0.0f);  r.param[3] = c.Float(i, "CharParamThree", 0.0f);
              if (r.id && r.proc >= 0) d.procedures[r.id] = r;
          } }
        { Csv c(read("Conditions.csv"));
          for (size_t i = 0; i < c.Rows(); ++i)
          {
              static const char* const types[] = { "aura", "hp_pct", "class", "race", "gender", "relation", "item", "spell" };
              static const char* const words[] = { "self", "party", "friend", "enemy" };
              Condition r;
              const std::string type = c.Text(i, "Type");
              for (uint32_t t = 0; t < 8; ++t) if (type == types[t]) r.query = static_cast<Query>(t);
              r.onTarget = c.Text(i, "Target") == "target";
              r.value1 = static_cast<long>(c.Bits(i, "Value1")); r.value2 = c.Int(i, "Value2", 1);
              if (r.query == Query::Relation)
              {
                  r.value1 = 0;
                  for (int w = 0; w < 4; ++w) if (c.Text(i, "Value1") == words[w]) r.value1 = 1 << w;
              }
              r.compare = c.Text(i, "Compare");
              r.negate = c.Int(i, "Negate") != 0; r.group = c.Int(i, "ElseGroup");
              if (c.Int(i, "ConditionID")) d.conditions[c.Int(i, "ConditionID")].push_back(r);
          } }
        const struct { uint32_t type; const char* file; } looks[] = { { 7, "ShadowyEffects.csv" }, { 12, "EdgeGlowEffects.csv" }, { 16, "GradientEffects.csv" }, { 101, "ModelFadeEffects.csv" }, { 11, "DissolveEffects.csv" }, { 20, "DecalEffects.csv" }, { 9, "OutlineEffects.csv" } };
        for (const auto& kind : looks)
        {
            Csv c(read(kind.file));
            for (size_t i = 0; i < c.Rows(); ++i)
            {
                Look l;
                l.type = kind.type;
                l.colorA = c.Color(i, kind.type == 16 ? "ColorBottom" : "Color");
                l.colorB = c.Color(i, "ColorTop");
                l.parts = c.Bits(i, "ApplicationPoint");
                l.intensity = c.Float(i, kind.type == 12 ? "Intensity" : "Opacity", kind.type == 12 ? 1.0f : 0.5f);
                l.power = c.Float(i, "Power", 2.0f);
                l.bottom = c.Float(i, "Bottom", 0.0f); l.top = c.Float(i, "Top", 1.0f);
                l.fadeIn = c.Float(i, "FadeIn", 0.3f); l.fadeOut = c.Float(i, "FadeOut", 0.3f); l.duration = c.Float(i, "Duration", 1.0f);
                if (kind.type == 101)
                {
                    l.intensity = c.Float(i, "Alpha", 0.5f);
                    l.bottom = c.Float(i, "Ramp", 0.0f);
                }
                if (kind.type == 11)
                {
                    l.texture = c.Text(i, "Texture");
                    const std::string mapping = c.Text(i, "Mapping");
                    l.mapping = mapping == "uv1" ? 1 : (mapping == "uv2" ? 2 : 0);
                    l.cutStart = c.Float(i, "CutoffStart", 0.0f); l.cutEnd = c.Float(i, "CutoffEnd", 1.0f);
                    l.fadeIn = c.Float(i, "FadeMs", 1000.0f) / 1000.0f;
                    l.duration = c.Float(i, "HoldMs", 0.0f) / 1000.0f;
                    l.fadeOut = c.Float(i, "ReturnMs", 0.0f) / 1000.0f;
                    l.tileU = c.Float(i, "TileU", 1.0f); l.tileV = c.Float(i, "TileV", 1.0f);
                    if (l.texture.empty()) continue;
                }
                if (kind.type == 20)
                {
                    l.texture = c.Text(i, "Texture");
                    l.radius = c.Float(i, "Radius", 5.0f); l.spin = c.Float(i, "Spin", 0.0f);
                    l.intensity = c.Float(i, "Opacity", 1.0f);
                    if (l.texture.empty() || l.radius <= 0.0f) continue;
                }
                if (kind.type == 9)
                {
                    l.intensity = c.Float(i, "Opacity", 1.0f);
                    l.radius = c.Float(i, "Width", 2.0f);
                    if (l.radius <= 0.0f) continue;
                }
                if (c.Int(i, "ID")) d.looks[{ kind.type, static_cast<uint32_t>(c.Int(i, "ID")) }] = l;
            }
        }
        { Csv c(read("EmissionEffects.csv"));
          for (size_t i = 0; i < c.Rows(); ++i)
          {
              Emission r;
              r.effectName = c.Int(i, "EffectNameID"); r.sound = c.Int(i, "SoundID");
              r.radius = c.Float(i, "Radius", 0.0f); r.scale = c.Float(i, "Scale", 1.0f);
              r.interval = c.Int(i, "IntervalMs", 250); r.count = c.Int(i, "Count", 1); r.duration = c.Int(i, "DurationMs", 2000);
              r.pattern = c.Text(i, "Pattern");
              if (r.interval < 50) r.interval = 50;               // bounds: every spawn is a model
              if (r.count < 1) r.count = 1; else if (r.count > 10) r.count = 10;
              if (c.Int(i, "ID") && r.effectName) d.emissions[c.Int(i, "ID")] = r;
          } }
        { Csv c(read("BarrageEffects.csv"));
          for (size_t i = 0; i < c.Rows(); ++i)
          {
              Barrage r;
              r.effectName = c.Int(i, "EffectNameID"); r.motion = c.Int(i, "MotionID"); r.sound = c.Int(i, "SoundID");
              r.count = c.Int(i, "Count", 8); r.interval = c.Int(i, "IntervalMs", 120); r.slot = c.Int(i, "Slot", 100);
              r.spread = c.Float(i, "Spread", 3.0f); r.speed = c.Float(i, "Speed", 0.0f);
              r.launch = c.Int(i, "LaunchAttachment", -1); r.impact = c.Int(i, "ImpactAttachment", 34);
              if (r.interval < 30) r.interval = 30;
              if (r.count < 1) r.count = 1; else if (r.count > 50) r.count = 50;
              if (c.Int(i, "ID") && r.effectName) d.barrages[c.Int(i, "ID")] = r;
          } }
        return d;
    }
}
