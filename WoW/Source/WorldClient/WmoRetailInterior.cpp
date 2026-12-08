// See WmoRetailInterior.h.
#include "WoW/Source/WorldClient/WmoRetailInterior.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "Engine/Source/Base/Handle.h"
#include "Engine/Source/BlizzardCore/SFile2-Core.h"
#include "Engine/Source/Gx/CGxBuf.h"
#include "Engine/Source/Os/TimeManager.h"
#include "Engine/Source/Services/AsyncFile.h"
#include "Engine/Source/Storm/H/storm.h"
#include "Engine/Source/Tempest/C3Vector.h"
#include "Engine/Source/Tempest/CAaBox.h"
#include "Engine/Source/Tempest/CImVector.h"
#include "Engine/Source/WXL/Ini.h"
#include "Engine/Source/WXL/Log.h"
#include "WoW/Source/WorldClient/Map.h"
#include "WoW/Source/WorldClient/MapDoodadDef.h"
#include "WoW/Source/WorldClient/MapObj.h"
#include "WoW/Source/WorldClient/MapObjDef.h"
#include "WoW/Source/WorldClient/MapObjGroup.h"
#include "WoW/Source/WorldClient/MapObjShader23.h"
#include "WoW/Source/WorldClient/Types.h"

namespace wxl::retailint
{
    namespace
    {
        // ---- the sidecar's binary layout (docs/WMO_LIGHTING_SIDECAR.md section 5, tools/read_wlx.py) --------------------------
        constexpr uint32_t kMagic = 0x31584C57; // "WLX1"
        constexpr uint32_t kVersion = 1;
        constexpr uint32_t kNoColor = 0xFFFFFFFFu;
        constexpr uint32_t kMaxGroups = 0x10000;
        constexpr uint32_t kMaxEntries = 0x100000;
        constexpr uint32_t kStatusInterior = 0x02;
        constexpr uint32_t kMnldStride = 184;     // MNLD entry
        constexpr uint32_t kMavgStride = 48;      // MAVG / MAVD entry

        struct FileHeader
        {
            uint32_t magic, version, rootVersion, groupCount, groupsMissing;
            uint32_t summaryCount, summaryOffset, entryCount, entryOffset, inventoryCount, inventoryOffset;
            uint32_t reserved[5];
        };
        static_assert(sizeof(FileHeader) == 64, "WlxHeader is 64 bytes");

        struct FileGroupSummary
        {
            uint32_t group, status, mogpFlags, mogiFlags, vertexCount, fixupSplitVertex, mocvCount[2];
            uint16_t batchCount[3], moprIndex, moprCount, reserved;
            uint8_t fogIds[4];
            uint32_t wmoGroupId, flags2, mdalColor, reserved2;
        };
        static_assert(sizeof(FileGroupSummary) == 64, "WlxGroupSummary is 64 bytes");

        struct FileEntry
        {
            char tag[4];
            uint32_t scope, group, instance, offset, size;
        };
        static_assert(sizeof(FileEntry) == 24, "WlxEntry is 24 bytes");

        // ---- what is kept of it -----------------------------------------------------------------------------------------
        struct Light
        {
            C3Vector pos;
            float r, g, b;                // 0..1, already multiplied by nothing
            float start, end, intensity;
        };

        struct GroupInfo
        {
            bool present = false;
            uint32_t status = 0;
            uint32_t vertexCount = 0;
            uint32_t mdal = kNoColor;
            const CImVector* mocv = nullptr; // the un-fixed source MOCV, set 0
            uint32_t mocvCount = 0;
        };

        struct Root
        {
            const CMapObj* owner = nullptr;
            uint8_t* file = nullptr;          // SMemAlloc'd, filled by the async read
            size_t fileSize = 0;
            CAsyncObject* async = nullptr;    // pending read, null once it finished or was cancelled
            bool ready = false;
            bool hasMavg = false;
            float mavg[3][3] = {};            // colour1..3, rgb 0..1
            float mohdAmbient[3] = {};
            std::vector<Light> lights;        // only the doodad sets asked for, spots only when SpotAsPoint
            std::vector<GroupInfo> groups;    // by group number
            uint32_t baked = 0;

            Root() = default;
            Root(const Root&) = delete;
            Root& operator=(const Root&) = delete;

            ~Root()
            {
                if (file) {
                    SMemFree(file, __FILE__, __LINE__, 0);
                }
            }
        };

        std::unordered_map<const CMapObj*, std::unique_ptr<Root>> s_roots;

        constexpr uint32_t kBakedBit = 0x10000; // CMapObjGroup::m_unkLoadedFlag: this load of the group is already baked

        const char* const kSection = "WMO Retail Interior";

        bool LogEnabled()
        {
            return wxl::ini::GetBool(kSection, "Log", false);
        }

        // Colour u32 as the sidecar stores it: bytes B,G,R,A, i.e. 0xAARRGGBB.
        void ColorToFloat(uint32_t c, float* rgb)
        {
            rgb[0] = static_cast<float>((c >> 16) & 255u) / 255.0f;
            rgb[1] = static_cast<float>((c >> 8) & 255u) / 255.0f;
            rgb[2] = static_cast<float>(c & 255u) / 255.0f;
        }

        template <typename T>
        bool ReadAt(const Root& r, uint64_t offset, T* out)
        {
            if (offset + sizeof(T) > r.fileSize) {
                return false;
            }

            std::memcpy(out, r.file + offset, sizeof(T));
            return true;
        }

        // "0,5,12" -> {0, 5, 12}
        std::vector<uint32_t> ParseSetList(const std::string& text)
        {
            std::vector<uint32_t> out;
            size_t i = 0;

            while (i < text.size()) {
                while (i < text.size() && (text[i] < '0' || text[i] > '9')) {
                    i++;
                }

                if (i >= text.size()) {
                    break;
                }

                uint64_t v = 0;

                while (i < text.size() && text[i] >= '0' && text[i] <= '9') {
                    v = std::min<uint64_t>(v * 10 + static_cast<uint64_t>(text[i] - '0'), 0xFFFFFFu);
                    i++;
                }

                out.push_back(static_cast<uint32_t>(v));
            }

            return out;
        }

        // MNLD, root scope: 46 x 184 bytes in the sample. Layout (verified against the sample's 46 lights, see the header):
        //   +0x00 u32 type (0 point, 1 spot)   +0x04 u32 index   +0x0C u32 doodad set the light belongs to
        //   +0x10 colour (B,G,R,A)             +0x14 position (WMO local)
        //   +0x2C attenStart   +0x30 attenEnd   +0x34 intensity
        // The spot cone (rotation at +0x20, angles further on) is not decoded.
        void ParseLights(Root& r, const uint8_t* data, uint32_t size)
        {
            if (!size || size % kMnldStride) {
                if (size) {
                    wxl::LogCat("RETAILINT", "MNLD is %u bytes, not a multiple of %u: lights ignored", size, kMnldStride);
                }

                return;
            }

            const std::vector<uint32_t> sets = ParseSetList(wxl::ini::GetText(kSection, "DoodadSets", "0"));
            const bool spotAsPoint = wxl::ini::GetBool(kSection, "SpotAsPoint", true);

            for (uint32_t off = 0; off + kMnldStride <= size; off += kMnldStride) {
                uint32_t type, doodadSet, color;
                float pos[3], atten[3];
                std::memcpy(&type, data + off + 0x00, 4);
                std::memcpy(&doodadSet, data + off + 0x0C, 4);
                std::memcpy(&color, data + off + 0x10, 4);
                std::memcpy(pos, data + off + 0x14, 12);
                std::memcpy(atten, data + off + 0x2C, 12);

                if (std::find(sets.begin(), sets.end(), doodadSet) == sets.end()) {
                    continue;
                }

                if (type != 0 && !(type == 1 && spotAsPoint)) {
                    continue;
                }

                const bool finite = std::isfinite(pos[0]) && std::isfinite(pos[1]) && std::isfinite(pos[2]) && std::isfinite(atten[0]) &&
                                    std::isfinite(atten[1]) && std::isfinite(atten[2]);

                if (!finite || atten[1] <= 0.0f || atten[2] <= 0.0f) {
                    continue;
                }

                Light l;
                l.pos = C3Vector(pos[0], pos[1], pos[2]);
                float rgb[3];
                ColorToFloat(color, rgb);
                l.r = rgb[0];
                l.g = rgb[1];
                l.b = rgb[2];
                l.start = std::max(atten[0], 0.0f);
                l.end = atten[1];
                l.intensity = atten[2];
                r.lights.push_back(l);
            }
        }

        // MAVG, root scope: 48 bytes: pos 3f, start f, end f, colour1..3 u32 at +0x14/+0x18/+0x1C, flags u32, doodad set u16 at +0x24.
        // The "global" volume of the doodad set 0 is used (else the first one): the colours are shared by every placement.
        void ParseAmbient(Root& r, const uint8_t* data, uint32_t size)
        {
            if (size < kMavgStride) {
                return;
            }

            uint32_t pick = 0;
            bool picked = false;

            for (uint32_t off = 0; off + kMavgStride <= size; off += kMavgStride) {
                uint16_t set;
                std::memcpy(&set, data + off + 0x24, 2);

                if (set == 0) {
                    pick = off;
                    picked = true;
                    break;
                }
            }

            const uint8_t* e = data + (picked ? pick : 0);
            uint32_t c[3];
            std::memcpy(&c[0], e + 0x14, 4);
            std::memcpy(&c[1], e + 0x18, 4);
            std::memcpy(&c[2], e + 0x1C, 4);

            for (int i = 0; i < 3; i++) {
                ColorToFloat(c[i], r.mavg[i]);
            }

            r.hasMavg = true;
        }

        bool Parse(Root& r)
        {
            FileHeader h;

            if (!ReadAt(r, 0, &h) || h.magic != kMagic || h.version != kVersion) {
                return false;
            }

            const uint64_t sumEnd = static_cast<uint64_t>(h.summaryOffset) + static_cast<uint64_t>(h.summaryCount) * sizeof(FileGroupSummary);
            const uint64_t entEnd = static_cast<uint64_t>(h.entryOffset) + static_cast<uint64_t>(h.entryCount) * sizeof(FileEntry);

            if (sumEnd > r.fileSize || entEnd > r.fileSize || h.entryCount > kMaxEntries || h.summaryCount > kMaxGroups) {
                return false;
            }

            for (uint32_t i = 0; i < h.summaryCount; i++) {
                FileGroupSummary s;

                if (!ReadAt(r, static_cast<uint64_t>(h.summaryOffset) + static_cast<uint64_t>(i) * sizeof(s), &s) || s.group >= kMaxGroups) {
                    return false;
                }

                if (r.groups.size() <= s.group) {
                    r.groups.resize(static_cast<size_t>(s.group) + 1);
                }

                GroupInfo& g = r.groups[s.group];
                g.present = true;
                g.status = s.status;
                g.vertexCount = s.vertexCount;
                g.mdal = s.mdalColor;
            }

            for (uint32_t i = 0; i < h.entryCount; i++) {
                FileEntry e;

                if (!ReadAt(r, static_cast<uint64_t>(h.entryOffset) + static_cast<uint64_t>(i) * sizeof(e), &e)) {
                    return false;
                }

                if (static_cast<uint64_t>(e.offset) + e.size > r.fileSize) {
                    continue; // a bad entry costs only itself
                }

                const uint8_t* data = r.file + e.offset;

                if (e.scope == 0) {
                    if (!std::memcmp(e.tag, "MNLD", 4)) {
                        ParseLights(r, data, e.size);
                    } else if (!std::memcmp(e.tag, "MAVG", 4)) {
                        ParseAmbient(r, data, e.size);
                    } else if (!std::memcmp(e.tag, "MOHD", 4) && e.size >= 0x20) {
                        uint32_t amb;
                        std::memcpy(&amb, data + 0x1C, 4);
                        ColorToFloat(amb, r.mohdAmbient);
                    }
                } else if (e.group < r.groups.size()) {
                    GroupInfo& g = r.groups[e.group];

                    if (!std::memcmp(e.tag, "MOCV", 4) && e.instance == 0 && !g.mocv && (e.offset % alignof(CImVector)) == 0) {
                        g.mocv = reinterpret_cast<const CImVector*>(data);
                        g.mocvCount = e.size / 4u;
                    }
                }
            }

            return true;
        }

        void RelightDoodads(const Root& r); // below, once Settings is known

        void AsyncFailedCallback(CAsyncObject* object)
        {
            void* buffer = object->m_buffer;
            AsyncFileReadDestroyObject(object);
            SMemFree(buffer, __FILE__, __LINE__, 0);
        }

        // Runs on the main thread from the async file poll handler once the read finished.
        void PostloadCallback(void* arg)
        {
            Root* r = static_cast<Root*>(arg);
            AsyncFileReadDestroyObject(r->async);
            r->async = nullptr;

            if (Parse(*r)) {
                r->ready = true;

                if (LogEnabled()) {
                    wxl::LogCat("RETAILINT", "sidecar loaded: %zu light(s) used, ambient volume %s, %zu group record(s)", r->lights.size(), r->hasMavg ? "yes" : "no",
                                r->groups.size());
                }

                RelightDoodads(*r);
            } else {
                wxl::LogCat("RETAILINT", "not a usable version %u sidecar, ignored", kVersion);
                SMemFree(r->file, __FILE__, __LINE__, 0);
                r->file = nullptr;
            }
        }

        struct Settings
        {
            float ambientScale, lightScale, mocvScale, maxBright, wrap;
        };

        Settings ReadSettings()
        {
            Settings s;
            s.ambientScale = std::max(0.0f, wxl::ini::GetFloat(kSection, "AmbientScale", 1.0f));
            s.lightScale = std::max(0.0f, wxl::ini::GetFloat(kSection, "LightScale", 1.0f));
            s.mocvScale = std::max(0.0f, wxl::ini::GetFloat(kSection, "MocvScale", 1.0f));
            s.maxBright = std::clamp(wxl::ini::GetFloat(kSection, "MaxBright", 1.5f), 0.1f, 2.0f);
            s.wrap = std::clamp(wxl::ini::GetFloat(kSection, "Wrap", 0.25f), 0.0f, 1.0f);
            return s;
        }

        float Lerp(float a, float b, float t)
        {
            return a + (b - a) * t;
        }

        uint8_t ToStored(float displayed, float maxBright)
        {
            // the client modulates by stored * 2: stored 127.5 is the texture's own colour
            const float v = std::clamp(displayed, 0.0f, maxBright) * 127.5f;
            return static_cast<uint8_t>(std::min(v + 0.5f, 255.0f));
        }

        bool DoodadsEnabled()
        {
            return wxl::ini::GetBool(kSection, "Doodads", true);
        }

        // What reaches a doodad standing at `p` (WMO space) in group `groupIndex`, on the 0..255 scale the client's doodad
        // lighting takes (what a MODD colour is): the ambient (all three MAVG colours, the sideways one twice, as a model is lit
        // from every side) plus every light in range (falloff squared, so the nearest lamp dominates), scaled by the brightest channel when the sum passes 1 so the hue survives. No facing term: the model's own normals do that. False
        // when the sidecar does not describe the group as an interior it has lighting data for.
        bool DoodadColor(const Root& r, const Settings& s, int32_t groupIndex, const C3Vector& p, CImVector* out)
        {
            if (groupIndex < 0 || static_cast<size_t>(groupIndex) >= r.groups.size()) {
                return false;
            }

            const GroupInfo& info = r.groups[groupIndex];

            if (!info.present || !(info.status & kStatusInterior)) {
                return false;
            }

            const bool flat = info.mdal != kNoColor;

            if (!flat && !r.hasMavg && r.lights.empty()) {
                return false;
            }

            float rgb[3];

            if (flat) {
                ColorToFloat(info.mdal, rgb);
            } else if (r.hasMavg) {
                for (int c = 0; c < 3; c++) {
                    rgb[c] = (r.mavg[0][c] + 2.0f * r.mavg[1][c] + r.mavg[2][c]) * 0.25f;
                }
            } else {
                rgb[0] = r.mohdAmbient[0];
                rgb[1] = r.mohdAmbient[1];
                rgb[2] = r.mohdAmbient[2];
            }

            for (int c = 0; c < 3; c++) {
                rgb[c] *= s.ambientScale;
            }

            if (s.lightScale > 0.0f) {
                for (const Light& l : r.lights) {
                    const float dx = l.pos.x - p.x;
                    const float dy = l.pos.y - p.y;
                    const float dz = l.pos.z - p.z;
                    const float d2 = dx * dx + dy * dy + dz * dz;

                    if (d2 >= l.end * l.end) {
                        continue;
                    }

                    const float d = std::sqrt(d2);
                    const float fall = d <= l.start ? 1.0f : (l.end - d) / (l.end - l.start);
                    // squared falloff: the nearest lights dominate, so a doodad takes the colour of the lamp it stands under
                    const float f = std::clamp(fall, 0.0f, 1.0f);
                    const float k = s.lightScale * l.intensity * f * f;
                    rgb[0] += l.r * k;
                    rgb[1] += l.g * k;
                    rgb[2] += l.b * k;
                }
            }

            // Many overlapping lights add up past 1 in every channel, and clamping each channel would turn that white. Scale by
            // the brightest channel instead: the hue stays, and the client's AdjustLightmap sets the brightness of a doodad.
            const float peak = std::max({rgb[0], rgb[1], rgb[2]});

            if (peak > 1.0f) {
                for (int c = 0; c < 3; c++) {
                    rgb[c] /= peak;
                }
            }

            out->r = static_cast<uint8_t>(std::clamp(rgb[0], 0.0f, 1.0f) * 255.0f + 0.5f);
            out->g = static_cast<uint8_t>(std::clamp(rgb[1], 0.0f, 1.0f) * 255.0f + 0.5f);
            out->b = static_cast<uint8_t>(std::clamp(rgb[2], 0.0f, 1.0f) * 255.0f + 0.5f);
            out->a = 0xFF;
            return true;
        }

        // The doodad's ambient and diffuse colour, from DoodadColor through the client's own AdjustLightmap with the limits
        // CMap::CreateDoodadDef uses for a MODD colour (diffuse at least 112 bright, ambient at most 96).
        bool ApplyToDoodad(const Root& r, const Settings& s, int32_t groupIndex, const C3Vector& localPos, CMapDoodadDef* doodad)
        {
            CImVector color;

            if (!DoodadColor(r, s, groupIndex, localPos, &color)) {
                return false;
            }

            color.a = doodad->m_m2DiffuseColor.a;
            CImVector limit;
            *reinterpret_cast<uint32_t*>(&limit) = 112;
            doodad->AdjustLightmap(&color, &doodad->m_m2DiffuseColor, limit, &doodad->m_m2AmbientColor, 96);
            return true;
        }

        // The sidecar arrived after the WMO's doodads were made: light the interior ones of every placement of this WMO now.
        void RelightDoodads(const Root& r)
        {
            if (!DoodadsEnabled()) {
                return;
            }

            const Settings s = ReadSettings();
            uint32_t done = 0;

            for (CMapObjDef* def = CMap::mapObjDefHash.m_fulllist.Head(); def; def = CMap::mapObjDefHash.m_fulllist.Next(def)) {
                if (def->m_owner != r.owner) {
                    continue;
                }

                for (CMapBaseObjLink* link = def->m_mapObjDefGroupLinkList.Head(); link; link = def->m_mapObjDefGroupLinkList.Next(link)) {
                    CMapObjDefGroup* defGroup = static_cast<CMapObjDefGroup*>(link->m_owner);

                    for (CMapBaseObjLink* dl = defGroup->m_doodadDefLinkList.Head(); dl; dl = defGroup->m_doodadDefLinkList.Next(dl)) {
                        CMapDoodadDef* doodad = static_cast<CMapDoodadDef*>(dl->m_owner);

                        if (!(doodad->m_flags & MAPOBJ_FLAG_INTERIOR)) {
                            continue;
                        }

                        // the doodad's own matrix holds its position in WMO space (CMap::CreateDoodadDef)
                        const C3Vector local(doodad->m_identity.d0, doodad->m_identity.d1, doodad->m_identity.d2);

                        if (ApplyToDoodad(r, s, static_cast<int32_t>(defGroup->m_groupNum), local, doodad)) {
                            done++;
                        }
                    }
                }
            }

            if (done && LogEnabled()) {
                wxl::LogCat("RETAILINT", "%u doodad(s) lit from the sidecar's lights", done);
            }
        }

        // Rebuilds group->m_colorVertexList. False when the sidecar has nothing usable for this group (it is left as it was).
        bool Bake(Root& r, CMapObjGroup* group, int32_t groupIndex, uint32_t* lightsUsed)
        {
            if (groupIndex < 0 || static_cast<size_t>(groupIndex) >= r.groups.size()) {
                return false;
            }

            const GroupInfo& info = r.groups[groupIndex];
            const int32_t count = group->m_vertexListCount;

            // the sidecar record must describe this very group: same vertex count in the sidecar, the client's arrays and the
            // source MOCV, and the sidecar must call it an interior group
            if (!info.present || !(info.status & kStatusInterior) || count <= 0 || info.vertexCount != static_cast<uint32_t>(count) || !group->m_colorVertexList ||
                group->m_colorVertexListSize != count || !group->m_vertexList) {
                return false;
            }

            const bool flatAmbient = info.mdal != kNoColor;
            float flat[3] = {};

            if (flatAmbient) {
                ColorToFloat(info.mdal, flat);
            }

            // classic WMO: no ambient volume, no group colour, no lights; its MOCV is already the lighting
            if (!flatAmbient && !r.hasMavg && r.lights.empty()) {
                return false;
            }

            const Settings s = ReadSettings();
            const bool haveMocv = info.mocv && info.mocvCount == static_cast<uint32_t>(count) && s.mocvScale > 0.0f;

            // the lights that can reach this group at all
            std::vector<const Light*> reach;
            const CAaBox& box = group->m_bbox;

            if (s.lightScale > 0.0f) {
                for (const Light& l : r.lights) {
                    const float cx = std::clamp(l.pos.x, box.b.x, box.t.x) - l.pos.x;
                    const float cy = std::clamp(l.pos.y, box.b.y, box.t.y) - l.pos.y;
                    const float cz = std::clamp(l.pos.z, box.b.z, box.t.z) - l.pos.z;

                    if (cx * cx + cy * cy + cz * cz < l.end * l.end) {
                        reach.push_back(&l);
                    }
                }
            }

            // baseline when the group has neither an MDAL colour nor an ambient volume: the root's own ambient
            const float* mohd = r.mohdAmbient;

            for (int32_t i = 0; i < count; i++) {
                const C3Vector& p = group->m_vertexList[i];
                C3Vector n(0.0f, 0.0f, 1.0f);

                if (group->m_normalList && i < group->m_normalListCount) {
                    n = group->m_normalList[i];
                }

                float rgb[3];

                if (flatAmbient) {
                    rgb[0] = flat[0];
                    rgb[1] = flat[1];
                    rgb[2] = flat[2];
                } else if (r.hasMavg) {
                    const float t = std::clamp(n.z, -1.0f, 1.0f);
                    const float* edge = t >= 0.0f ? r.mavg[0] : r.mavg[2];
                    const float w = std::fabs(t);

                    for (int c = 0; c < 3; c++) {
                        rgb[c] = Lerp(r.mavg[1][c], edge[c], w);
                    }
                } else {
                    rgb[0] = mohd[0];
                    rgb[1] = mohd[1];
                    rgb[2] = mohd[2];
                }

                for (int c = 0; c < 3; c++) {
                    rgb[c] *= s.ambientScale;
                }

                if (haveMocv) {
                    const CImVector& m = info.mocv[i];
                    rgb[0] += s.mocvScale * 2.0f * static_cast<float>(m.r) / 255.0f;
                    rgb[1] += s.mocvScale * 2.0f * static_cast<float>(m.g) / 255.0f;
                    rgb[2] += s.mocvScale * 2.0f * static_cast<float>(m.b) / 255.0f;
                }

                for (const Light* l : reach) {
                    const float dx = l->pos.x - p.x;
                    const float dy = l->pos.y - p.y;
                    const float dz = l->pos.z - p.z;
                    const float d2 = dx * dx + dy * dy + dz * dz;

                    if (d2 >= l->end * l->end) {
                        continue;
                    }

                    const float d = std::sqrt(d2);
                    const float fall = d <= l->start ? 1.0f : (l->end - d) / (l->end - l->start);
                    float facing = 1.0f;

                    if (d > 1.0e-4f) {
                        const float nl = (n.x * dx + n.y * dy + n.z * dz) / d;
                        facing = std::clamp((nl + s.wrap) / (1.0f + s.wrap), 0.0f, 1.0f);
                    }

                    const float k = s.lightScale * l->intensity * std::clamp(fall, 0.0f, 1.0f) * facing;
                    rgb[0] += l->r * k;
                    rgb[1] += l->g * k;
                    rgb[2] += l->b * k;
                }

                CImVector& out = group->m_colorVertexList[i];
                out.r = ToStored(rgb[0], s.maxBright);
                out.g = ToStored(rgb[1], s.maxBright);
                out.b = ToStored(rgb[2], s.maxBright);
                // out.a stays: it is the transition batches' exterior / interior blend weight
            }

            *lightsUsed = static_cast<uint32_t>(reach.size());
            return true;
        }
    }

    bool Enabled()
    {
        return wxl::ini::GetBool(kSection, "WMORetailInterior", wxl::ini::GetBool(kSection, "WMORetaiInterior", false));
    }

    void Load(CMapObj* mapObj, const char* wmoName)
    {
        Unload(mapObj);

        if (!Enabled() || !wmoName) {
            return;
        }

        std::string path(wmoName);
        const size_t dot = path.find_last_of('.');

        if (dot == std::string::npos) {
            return;
        }

        path.replace(dot, std::string::npos, ".wlx");

        SFileImpl* file = nullptr;

        if (!SFileOpenFile(path.c_str(), &file) || !file) {
            return; // no sidecar: an ordinary WMO
        }

        const uint32_t size = SFileGetFileSize(file, nullptr);

        if (size < sizeof(FileHeader) || size >= (1u << 30)) {
            SFileCloseFile(file);
            return;
        }

        // Same protocol as the shader 23 sidecar: the read goes through the async file queue right behind the root WMO's own,
        // and the sidecar is used once it is parsed in the postload callback on the main thread.
        auto root = std::make_unique<Root>();
        root->owner = mapObj;
        root->fileSize = size;
        root->file = static_cast<uint8_t*>(SMemAlloc(size, __FILE__, __LINE__, 0));

        CAsyncObject* object = AsyncFileReadAllocObject();
        object->m_file = file;
        object->m_buffer = root->file;
        object->m_size = size;
        object->m_userArg = root.get();
        object->m_userPostloadCallback = reinterpret_cast<void*>(PostloadCallback);
        object->m_priority = 124;
        root->async = object;

        s_roots[mapObj] = std::move(root);
        AsyncFileReadObject(object, 0);
    }

    void Unload(CMapObj* mapObj)
    {
        const auto it = s_roots.find(mapObj);

        if (it == s_roots.end()) {
            return;
        }

        Root& r = *it->second;

        if (r.async) {
            // same protocol as CMapObj::Clear: when the read is in flight the cancel callback frees the buffer later
            const int32_t freeData = AsyncFile::Cancel(r.async, AsyncFailedCallback);
            r.async = nullptr;

            if (!freeData) {
                r.file = nullptr;
            }
        }

        s_roots.erase(it);
    }

    void LightDoodad(CMapObj* mapObj, uint32_t groupNum, const C3Vector& localPos, CMapDoodadDef* doodad)
    {
        if (s_roots.empty() || !DoodadsEnabled()) {
            return;
        }

        const auto it = s_roots.find(mapObj);

        if (it == s_roots.end() || !it->second->ready) {
            return; // done by RelightDoodads when the sidecar is there
        }

        ApplyToDoodad(*it->second, ReadSettings(), static_cast<int32_t>(groupNum), localPos, doodad);
    }

    void PrepareGroup(CMapObj* mapObj, CMapObjGroup* group, int32_t groupIndex)
    {
        if (s_roots.empty() || (group->m_unkLoadedFlag & kBakedBit)) {
            return;
        }

        const auto it = s_roots.find(mapObj);

        if (it == s_roots.end() || !it->second->ready) {
            return; // no sidecar, or still on its way: the group is baked when it is there
        }

        // exterior groups keep the stock world lighting; a group whose colours are not loaded yet is looked at again next frame
        if (!(group->m_unkLoadedFlag & 0x1) || (group->m_flags & 0x8) || !(group->m_flags & 0x2000) || !group->m_colorVertexList) {
            return;
        }

        Root& r = *it->second;
        const auto start = OsGetAsyncTimeMs();
        uint32_t lightsUsed = 0;
        const bool baked = Bake(r, group, groupIndex, &lightsUsed);

        // decided for this load of the group, either way (a reload of the group clears the bit, see CMapObjGroup::Create)
        group->m_unkLoadedFlag |= kBakedBit;

        if (!baked) {
            return;
        }

        r.baked++;

        // The group may have been drawn before its colours changed (the sidecar arrived late): refill the stock vertex buffer,
        // drop shader 23's cached copies of the colours, and let the client's portal fade run again on the new colours.
        if (group->m_vertsBlock && group->m_vertsBlock->m_buffer) {
            group->m_vertsBlock->m_buffer->m_hasData = 0;
        }

        wxl::shader23::InvalidateColors(mapObj, group);

        if (!(mapObj->m_header->m_flags & 0x1)) {
            group->m_unkLoadedFlag &= ~0x2u;
        }

        if (LogEnabled()) {
            wxl::LogCat("RETAILINT", "group %d '%s': %d vertices lit by %u light(s) in %u ms", groupIndex, group->m_groupName ? group->m_groupName : "", group->m_vertexListCount,
                        lightsUsed, static_cast<uint32_t>(OsGetAsyncTimeMs() - start));
        }
    }
}
