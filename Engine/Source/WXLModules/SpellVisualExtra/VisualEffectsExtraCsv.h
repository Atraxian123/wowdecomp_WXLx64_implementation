// The effect library's parser: VisualEffectsExtra.csv -> a table keyed by effect id. No engine, no module API: a plain function over
// text, tested on its own (Tools/WxlModuleTest/visual_effects_csv_test.cpp). Reads like SpellVisualExtra.csv (header in any order,
// ';' ',' or tab, '#' comments).
// Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)
#pragma once

#include "SpellVisualExtraCsv.h"

#include <cmath>
#include <cstdlib>
#include <string>
#include <unordered_map>

namespace wxl::spellvisualextra
{
    /// One effect of the library. Empty cells keep these defaults.
    struct EffectRow
    {
        uint32_t transparency = 100;     // StateTransparency: opacity in percent once ramped up (1..100); empty or 0 = 100, no transparency
        uint32_t rampUp       = 0;       // AlphaRampUp: percent of the model height, from the bottom, over which the opacity rises from 0; 0 = no ramp
        uint32_t color        = 0;       // Color: a ParticleColor.dbc id; 0 = no color (grayscale)
        int32_t  colorLevel   = 0;       // ColorLevel: 0 start, 1 middle, 2 end color of the row; -1 = the color shifts through the three (see colorShiftMs)
        uint32_t colorSlot    = 0;       // ColorSlot: 0..2, which of the row's three color slots (optional column)
        uint32_t colorShiftMs = 0;       // ColorShiftTime: with ColorLevel -1, the time of a whole round 0 -> 1 -> 2 -> 0, in ms
        uint32_t type         = 0;       // EffectType: 0 ghost (alpha, ramp, tint), 1 plus the Fresnel sheen
        float    fresnelPower = -1.0f;   // FresnelPower: < 0 = the [Ghost] ini default
        float    fresnelIntensity = -1.0f;   // FresnelIntensity: < 0 = the [Ghost] ini default
        uint32_t fadeMs       = 0;       // FadeMs: fade in and out
        uint32_t durationMs   = 0;       // DurationMs: for a cast effect, how long it lasts; 0 = the module's default
        int32_t  keepModel    = -1;      // KeepModel: 0 = the effect replaces the model, 1 = the model stays and the effect is blended over it, 3 = as 1 and the model underneath follows the effect's alpha; < 0 = the [Ghost] ini default
        uint32_t fresnelColor      = 0;  // FresnelColor: a ParticleColor.dbc id, the color of the sheen; 0 = the default (the tint, half way to white)
        int32_t  fresnelColorLevel = 0;  // FresnelColorLevel: 0 start, 1 middle, 2 end color of the row; -1 = shifts through the three
        uint32_t fresnelColorSlot  = 0;  // FresnelColorSlot: 0..2, which of the row's three color slots
        uint32_t fresnelColorShiftMs = 0;    // FresnelColorShiftTime: with FresnelColorLevel -1, the time of a whole round, in ms
        std::string overlayTexture;          // OverlayTexture: a .blp the client can open, taking the place of the model's own environment maps; empty = none
        float overlayIntensity = 1.0f;       // OverlayIntensity: how bright it is (1 = as in the file)
        float overlayScrollX = 0.0f;         // OverlayScrollX / Y: the texture moves over the surface, in texture lengths per second (either sign)
        float overlayScrollY = 0.0f;
        uint32_t textureMode = 0;            // TextureMode: 0 or empty = the overlay texture is an additive layer of the effect; 1 = it replaces the model's environment maps
        uint32_t applicationPoint = 0;   // ApplicationPoint: a bitmask of WXL_GHOST_POINT_*. 0 = the effect is on the whole unit; else only on the parts whose bits are set, ahead of the unit's other effects there:
                                         // 1 the mount, 2 the body and its armor (belt buckle, collections, helms, shoulders), 4 main-hand and two-handed weapons, 8 off-hand weapon, 16 ranged weapon,
                                         // 32 shield, 64 quiver or ammo, 2147483648 (bit 31) every other model of the unit
    };

    /// The assigned bits of ApplicationPoint (WXL_GHOST_POINT_MASK in wxl_api.h): 1 mount, 2 body, 4 main hand, 8 off hand, 16 ranged, 32 shield, 64 quiver, bit 31 everything else.
    constexpr uint32_t kApplicationPointMask = 0x8000007Fu;

    using EffectTable = std::unordered_map<uint32_t, EffectRow>;

    namespace csv
    {
        /// A color level cell: 0, 1, 2, or -1 (the color shifts through the three).
        inline bool ParseLevel(const std::string& s, int32_t& out)
        {
            const std::string t = Trim(s);
            if (t == "-1") { out = -1; return true; }
            uint32_t v = 0;
            if (!ParseUInt(t, v) || v > 0x7FFFFFFFu) return false;
            out = static_cast<int32_t>(v);
            return true;
        }

        /// A decimal number cell that may have a sign ("-0.5", "+2", "1.5"): no trailing text.
        inline bool ParseSignedFloat(const std::string& s, float& out)
        {
            const std::string t = Trim(s);
            if (t.empty()) return false;
            char* end = nullptr;
            const double v = std::strtod(t.c_str(), &end);
            if (!end || *end != 0 || v != v) return false;
            out = static_cast<float>(v);
            return true;
        }

        /// A decimal number cell ("2", "1.5"): no sign, no trailing text.
        inline bool ParseFloat(const std::string& s, float& out)
        {
            const std::string t = Trim(s);
            if (t.empty() || t[0] == '-' || t[0] == '+') return false;
            char* end = nullptr;
            const double v = std::strtod(t.c_str(), &end);
            if (!end || *end != 0) return false;
            out = static_cast<float>(v);
            return true;
        }
    }

    /// Parses the file. Returns the number of effects; `problems` gets one line per cell or row that was left out or read as empty.
    inline size_t ParseEffects(const std::string& text, EffectTable& out, std::string& problems)
    {
        out.clear();
        problems.clear();
        size_t pos = (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF && static_cast<unsigned char>(text[1]) == 0xBB &&
                      static_cast<unsigned char>(text[2]) == 0xBF) ? 3 : 0;

        // the cells in the order of a file with no header; the two ...ShiftTime columns come right after the ...ColorSlot ones
        enum Cell { kId, kTransparency, kRampUp, kColor, kColorLevel, kColorSlot, kColorShift, kType, kFresnelPower, kFresnelIntensity, kFade, kDuration, kKeep,
                    kFresnelColor, kFresnelColorLevel, kFresnelColorSlot, kFresnelColorShift, kApplicationPoint, kOverlayTexture, kOverlayIntensity, kOverlayScrollX, kOverlayScrollY, kTextureMode, kCellCount };
        static const char* const kNames[kCellCount] = { "ID", "StateTransparency", "AlphaRampUp", "Color", "ColorLevel", "ColorSlot", "ColorShiftTime", "EffectType",
                                                        "FresnelPower", "FresnelIntensity", "FadeMs", "DurationMs", "KeepModel",
                                                        "FresnelColor", "FresnelColorLevel", "FresnelColorSlot", "FresnelColorShiftTime", "ApplicationPoint",
                                                        "OverlayTexture", "OverlayIntensity", "OverlayScrollX", "OverlayScrollY", "TextureMode" };
        int col[kCellCount];                                                     // the cell each is in, -1 = no column
        for (int i = 0; i < kCellCount; ++i) col[i] = i;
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
                if (!csv::ParseUInt(cells[0], probe))      // not a number: the header
                {
                    for (int& c : col) c = -1;
                    for (size_t i = 0; i < cells.size(); ++i)
                    {
                        const std::string k = csv::Key(cells[i]);
                        if (k == "effectid") { col[0] = static_cast<int>(i); continue; }
                        if (k == "mountonly") { col[kApplicationPoint] = static_cast<int>(i); continue; }     // the column's old name: 0 and 1 mean the same as they did
                        for (int f = 0; f < kCellCount; ++f)
                            if (k == csv::Key(kNames[f])) col[f] = static_cast<int>(i);
                    }
                    if (col[0] < 0)
                    {
                        problem(lineNo, "the header has no ID column: the file is ignored");
                        return 0;
                    }
                    continue;
                }
            }

            auto cell = [&](int index) -> std::string { return index >= 0 && static_cast<size_t>(index) < cells.size() ? cells[static_cast<size_t>(index)] : std::string(); };

            uint32_t id = 0;
            if (!csv::ParseUInt(cell(col[0]), id) || id == 0)
            {
                problem(lineNo, "the ID '" + cell(col[0]) + "' is not an effect id (a whole number above 0): row skipped");
                continue;
            }

            EffectRow row;
            auto readUInt = [&](int which, uint32_t& dst) {
                const std::string c = cell(col[which]);
                if (c.empty()) return;
                uint32_t v = 0;
                if (csv::ParseUInt(c, v)) dst = v;
                else problem(lineNo, std::string(kNames[which]) + " '" + c + "' is not a whole number: read as empty");
            };
            auto readLevel = [&](int which, int32_t& dst) {
                const std::string c = cell(col[which]);
                if (c.empty()) return;
                int32_t v = 0;
                if (csv::ParseLevel(c, v)) dst = v;
                else problem(lineNo, std::string(kNames[which]) + " '" + c + "' is not 0, 1, 2 or -1: read as empty");
            };
            auto readSignedFloat = [&](int which, float& dst) {
                const std::string c = cell(col[which]);
                if (c.empty()) return;
                float v = 0;
                if (csv::ParseSignedFloat(c, v) && std::fabs(v) <= 100.0f) dst = v;
                else problem(lineNo, std::string(kNames[which]) + " '" + c + "' is not a number between -100 and 100: read as empty");
            };
            auto readFloat = [&](int which, float& dst) {
                const std::string c = cell(col[which]);
                if (c.empty()) return;
                float v = 0;
                if (csv::ParseFloat(c, v)) dst = v;
                else problem(lineNo, std::string(kNames[which]) + " '" + c + "' is not a number: read as empty");
            };

            readUInt(kTransparency, row.transparency);
            readUInt(kRampUp, row.rampUp);
            readUInt(kColor, row.color);
            readLevel(kColorLevel, row.colorLevel);
            readUInt(kColorSlot, row.colorSlot);
            readUInt(kColorShift, row.colorShiftMs);
            readUInt(kType, row.type);
            readFloat(kFresnelPower, row.fresnelPower);
            readFloat(kFresnelIntensity, row.fresnelIntensity);
            readUInt(kFade, row.fadeMs);
            readUInt(kDuration, row.durationMs);
            {
                const std::string c = cell(col[kKeep]);
                if (!c.empty())
                {
                    uint32_t v = 0;
                    if (!csv::ParseUInt(c, v)) problem(lineNo, "KeepModel '" + c + "' is not a whole number: read as empty");
                    else if (v != 0 && v != 1 && v != 3) problem(lineNo, "KeepModel " + std::to_string(v) + " is not known (0 replaces the model, 1 keeps it, 3 keeps it and fades it with the effect): read as empty");
                    else row.keepModel = static_cast<int32_t>(v);
                }
            }
            readUInt(kFresnelColor, row.fresnelColor);
            readLevel(kFresnelColorLevel, row.fresnelColorLevel);
            readUInt(kFresnelColorSlot, row.fresnelColorSlot);
            readUInt(kFresnelColorShift, row.fresnelColorShiftMs);
            {
                const std::string path = cell(col[kOverlayTexture]);
                if (path.size() >= 96) problem(lineNo, "OverlayTexture is longer than 95 characters: read as empty");
                else row.overlayTexture = path;
            }
            readFloat(kOverlayIntensity, row.overlayIntensity);
            if (row.overlayIntensity > 100.0f) { problem(lineNo, "OverlayIntensity above 100: read as 100"); row.overlayIntensity = 100.0f; }
            readSignedFloat(kOverlayScrollX, row.overlayScrollX);
            readSignedFloat(kOverlayScrollY, row.overlayScrollY);
            {
                const std::string c = cell(col[kTextureMode]);
                if (!c.empty())
                {
                    uint32_t v = 0;
                    if (!csv::ParseUInt(c, v)) problem(lineNo, "TextureMode '" + c + "' is not a whole number: read as empty");
                    else if (v > 1) problem(lineNo, "TextureMode " + std::to_string(v) + " is not 0 or 1: read as empty");
                    else row.textureMode = v;
                }
            }
            {
                const std::string c = cell(col[kApplicationPoint]);
                if (!c.empty())
                {
                    uint32_t v = 0;
                    if (!csv::ParseUInt(c, v)) problem(lineNo, "ApplicationPoint '" + c + "' is not a whole number: read as empty");
                    else
                    {
                        if (v & ~kApplicationPointMask) problem(lineNo, "ApplicationPoint " + std::to_string(v) + " has bits that are not assigned (the bits are 1 mount, 2 body and armor, 4 main hand, 8 off-hand weapon, 16 ranged, 32 shield, 64 quiver, 2147483648 everything else): they are dropped");
                        row.applicationPoint = v & kApplicationPointMask;
                    }
                }
            }

            // keep the values to what the renderer takes
            if (row.transparency == 0) row.transparency = 100;
            if (row.transparency > 100) { problem(lineNo, "StateTransparency above 100: read as 100"); row.transparency = 100; }
            if (row.rampUp > 100) { problem(lineNo, "AlphaRampUp above 100: read as 100"); row.rampUp = 100; }
            if (row.colorLevel > 2 || row.colorLevel < -1) { problem(lineNo, "ColorLevel is 0, 1, 2 or -1 (shift through the three): read as 0"); row.colorLevel = 0; }
            if (row.colorLevel == -1 && !row.colorShiftMs) { problem(lineNo, "ColorLevel -1 needs a ColorShiftTime above 0: read as 0"); row.colorLevel = 0; }
            if (row.colorLevel == -1 && !row.color) { problem(lineNo, "ColorLevel -1 has no Color to shift: read as 0"); row.colorLevel = 0; }
            if (row.colorSlot > 2) { problem(lineNo, "ColorSlot is 0, 1 or 2: read as 0"); row.colorSlot = 0; }
            if (row.fresnelColorLevel > 2 || row.fresnelColorLevel < -1) { problem(lineNo, "FresnelColorLevel is 0, 1, 2 or -1 (shift through the three): read as 0"); row.fresnelColorLevel = 0; }
            if (row.fresnelColorLevel == -1 && !row.fresnelColorShiftMs) { problem(lineNo, "FresnelColorLevel -1 needs a FresnelColorShiftTime above 0: read as 0"); row.fresnelColorLevel = 0; }
            if (row.fresnelColorLevel == -1 && !row.fresnelColor) { problem(lineNo, "FresnelColorLevel -1 has no FresnelColor to shift: read as 0"); row.fresnelColorLevel = 0; }
            if (row.fresnelColorSlot > 2) { problem(lineNo, "FresnelColorSlot is 0, 1 or 2: read as 0"); row.fresnelColorSlot = 0; }
            if (row.type > 1) { problem(lineNo, "EffectType " + std::to_string(row.type) + " is not known (0 or 1): read as 0"); row.type = 0; }

            if (out.count(id)) problem(lineNo, "ID " + std::to_string(id) + " is listed again: this row replaces the earlier one");
            out[id] = row;
        }
        return out.size();
    }
}
