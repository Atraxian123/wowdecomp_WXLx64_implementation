// WXL: M2 skin / bone diagnostics. See M2Diag.h.

#include "Engine/Source/Model2/M2Diag.h"

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "Engine/Source/Model2/M2Cache.h"
#include "Engine/Source/Model2/ModernM2/ModernM2.h"
#include "Engine/Source/WXL/Ini.h"
#include "Engine/Source/WXL/Log.h"

namespace wxl::m2diag
{
    bool g_boneCheck = false;

    namespace
    {
        constexpr const char* kSection = "M2 diagnostics";
        constexpr float kHuge = 1.0e5f;         // no real vertex, pivot or matrix element is this large (yards)

        struct Settings
        {
            bool enabled = true;
            bool skinCheck = true;
            bool boneCheck = false;
            bool sanitize = false;
            bool logLoads = false;
            uint32_t maxLines = 8;
        };

        const Settings& Current()
        {
            static Settings s;
            static uint32_t generation = ~0u;
            const uint32_t now = wxl::ini::Generation();

            if (now != generation) {
                generation = now;
                s.enabled = wxl::ini::GetBool(kSection, "Enabled", true);
                s.skinCheck = wxl::ini::GetBool(kSection, "SkinCheck", true);
                s.boneCheck = wxl::ini::GetBool(kSection, "BoneCheck", false);
                s.sanitize = wxl::ini::GetBool(kSection, "Sanitize", false);
                s.logLoads = wxl::ini::GetBool(kSection, "LogLoads", false);
                const int maxLines = wxl::ini::GetInt(kSection, "MaxLines", 8);
                s.maxLines = static_cast<uint32_t>(maxLines < 1 ? 1 : (maxLines > 64 ? 64 : maxLines));
            }

            return s;
        }

        bool Bad(float v)
        {
            return !std::isfinite(v) || std::fabs(v) > kHuge;
        }

        // What has been said about one model: problems are listed up to MaxLines, each runtime bone only once.
        struct ModelLog
        {
            uint32_t listed = 0;
            uint32_t total = 0;
            std::unordered_set<uint64_t> seen;
        };

        std::unordered_map<const CM2Shared*, ModelLog> s_logs;

        void Say(const CM2Shared* shared, const char* fmt, ...)
        {
            ModelLog& m = s_logs[shared];
            m.total++;

            if (m.listed >= Current().maxLines || !wxl::LogThrottle("m2diag.lines", 2000, 100000)) {
                return;
            }

            m.listed++;
            char text[400];
            va_list args;
            va_start(args, fmt);
            std::vsnprintf(text, sizeof(text), fmt, args);
            va_end(args);
            wxl::Log("[M2DIAG] %s: %s", shared->m_fileName, text);
        }

        // Counts one kind of problem and remembers the first example of it.
        struct Count
        {
            uint32_t n = 0;
            char first[160] = {};

            void Add(const char* fmt, ...)
            {
                if (n++ == 0) {
                    va_list args;
                    va_start(args, fmt);
                    std::vsnprintf(first, sizeof(first), fmt, args);
                    va_end(args);
                }
            }
        };

        void Flush(const CM2Shared* shared, const Count& c, const char* what)
        {
            if (c.n) {
                Say(shared, "%u %s (first: %s)", c.n, what, c.first);
            }
        }
    }

    void CheckSkin(CM2Shared* shared)
    {
        const Settings& s = Current();
        g_boneCheck = s.enabled && s.boneCheck;

        if (!s.enabled || !shared) {
            return;
        }

        const M2Data* data = shared->m_data;
        const M2SkinProfile* skin = shared->m_skinData;

        if (!data || !skin) {
            return;
        }

        s_logs.erase(shared); // a model that loads again starts over

        const uint32_t nVerts = data->m_vertices.m_count;
        const uint32_t nBones = data->m_bones.m_count;
        const uint32_t nCombos = data->m_boneCombos.m_count;
        const uint32_t sv = skin->m_vertices.m_count;
        const uint32_t si = skin->m_indices.m_count;
        const uint32_t ss = skin->m_skinSections.m_count;

        if (s.logLoads) {
            wxl::Log("[M2DIAG] %s: skin loaded: %u vertices (%u in the skin), %u triangles, %u section(s), %u batch(es), %u bone(s), %u bone combo(s)",
                     shared->m_fileName, nVerts, sv, si / 3, ss, skin->m_batches.m_count, nBones, nCombos);
        }

        if (!s.skinCheck) {
            return;
        }

        // the same rule the index buffer is built with (CM2Shared::SetIndices)
        const bool sharedVertices = shared->m_cache && ((shared->m_cache->m_flags & 8) || (nBones == 1 && (shared->m_cache->m_flags & 0x40)));
        const wxl::modernm2::State* wide = shared->m_wxl;
        const bool wideStarts = wide && !wide->sourceStart.empty() && wide->sourceStart.size() == ss;

        // ---- skin vertex list: every entry must name a vertex of the model ----
        Count vertexRef;

        for (uint32_t j = 0; j < sv; j++) {
            if (skin->m_vertices[j] >= nVerts) {
                vertexRef.Add("skin vertex %u names model vertex %u of %u", j, static_cast<unsigned>(skin->m_vertices[j]), nVerts);
            }
        }

        Flush(shared, vertexRef, "skin vertices point outside the model's vertex list (garbage geometry, pieces flung away)");

        // ---- sections ----
        for (uint32_t i = 0; i < ss; i++) {
            const M2SkinSection& sec = skin->m_skinSections[i];
            const uint32_t indexStart = wideStarts ? wide->sourceStart[i] : sec.m_indexStart;
            const uint32_t vEnd = static_cast<uint32_t>(sec.m_vertexStart) + sec.m_vertexCount;
            const uint32_t iEnd = indexStart + sec.m_indexCount;
            bool rangesOk = true;

            if (vEnd > sv) {
                Say(shared, "section %u: vertices %u..%u run past the skin's %u vertices", i, sec.m_vertexStart, vEnd, sv);
                rangesOk = false;
            }

            if (iEnd > si) {
                Say(shared, "section %u: indices %u..%u run past the skin's %u indices", i, indexStart, iEnd, si);
                rangesOk = false;
            }

            if (sec.m_indexCount % 3 != 0) {
                Say(shared, "section %u: %u indices is not a whole number of triangles (the rest is scrambled)", i, sec.m_indexCount);
            }

            if (static_cast<uint32_t>(sec.m_boneComboIndex) + sec.m_boneCount > nCombos) {
                Say(shared, "section %u: bone combos %u..%u run past the model's %u combos (bones read from garbage)", i, sec.m_boneComboIndex, sec.m_boneComboIndex + sec.m_boneCount, nCombos);
            }

            if (!rangesOk) {
                continue;
            }

            // triangle indices: inside the skin, and (with per-section vertex buffers) inside this section's own vertices
            Count outside;

            for (uint32_t k = indexStart; k < iEnd; k++) {
                const uint32_t v = skin->m_indices[k];

                if (v >= sv) {
                    outside.Add("index[%u]=%u, the skin has %u vertices", k, v, sv);
                } else if (!sharedVertices && (v < sec.m_vertexStart || v >= vEnd)) {
                    outside.Add("index[%u]=%u, the section's vertices are %u..%u", k, v, sec.m_vertexStart, vEnd);
                }
            }

            if (outside.n) {
                Say(shared, "section %u: %u of %u triangle indices point outside the section's vertices - scrambled triangles (first: %s)", i, outside.n, sec.m_indexCount, outside.first);
            }

            // vertex bone indices: a bone byte with weight must lie inside the section's palette (boneCount matrices)
            Count boneByte;
            Count noWeight;

            for (uint32_t j = sec.m_vertexStart; j < vEnd; j++) {
                const uint32_t source = skin->m_vertices[j];

                if (source >= nVerts) {
                    continue; // already reported
                }

                const M2Vertex& vertex = data->m_vertices[source];
                const ubyte4& bones = skin->m_bones[j];
                uint32_t weightSum = 0;

                for (int k = 0; k < 4; k++) {
                    weightSum += vertex.m_weights.b[k];

                    if (vertex.m_weights.b[k] && bones.b[k] >= sec.m_boneCount) {
                        boneByte.Add("vertex %u uses palette bone %u of %u", j, static_cast<unsigned>(bones.b[k]), sec.m_boneCount);
                    }
                }

                if (weightSum == 0) {
                    noWeight.Add("vertex %u", j);
                }
            }

            if (boneByte.n) {
                Say(shared, "section %u: %u vertex bone indices are beyond the section's %u palette bones - those vertices read stale shader constants and stretch (first: %s)", i, boneByte.n, sec.m_boneCount, boneByte.first);
            }

            if (noWeight.n) {
                Say(shared, "section %u: %u vertices have no bone weight at all (first: %s)", i, noWeight.n, noWeight.first);
            }

            // bone combos of this section
            const uint32_t cEnd = std::min<uint32_t>(static_cast<uint32_t>(sec.m_boneComboIndex) + sec.m_boneCount, nCombos);
            Count combo;

            for (uint32_t c = sec.m_boneComboIndex; c < cEnd; c++) {
                if (data->m_boneCombos[c] >= nBones) {
                    combo.Add("combo %u names bone %u of %u", c, static_cast<unsigned>(data->m_boneCombos[c]), nBones);
                }
            }

            if (combo.n) {
                Say(shared, "section %u: %u bone combos name a bone the model does not have (first: %s)", i, combo.n, combo.first);
            }
        }

        // ---- batches ----
        for (uint32_t b = 0; b < skin->m_batches.m_count; b++) {
            if (skin->m_batches[b].m_skinSectionIndex >= ss) {
                Say(shared, "batch %u uses section %u, the skin has %u", b, skin->m_batches[b].m_skinSectionIndex, ss);
            }
        }

        // ---- the model's own vertices ----
        Count position;
        Count normal;

        for (uint32_t v = 0; v < nVerts; v++) {
            const M2Vertex& vertex = data->m_vertices[v];

            if (Bad(vertex.m_position.x) || Bad(vertex.m_position.y) || Bad(vertex.m_position.z)) {
                position.Add("vertex %u at (%g, %g, %g)", v, vertex.m_position.x, vertex.m_position.y, vertex.m_position.z);
            }

            if (!std::isfinite(vertex.m_normal.x) || !std::isfinite(vertex.m_normal.y) || !std::isfinite(vertex.m_normal.z)) {
                normal.Add("vertex %u", v);
            }
        }

        Flush(shared, position, "vertices have a NaN / infinite / absurd position");
        Flush(shared, normal, "vertices have a NaN normal");

        // ---- the bone tree ----
        const uint32_t checkedBones = std::min<uint32_t>(nBones, 1024);
        Count parent;
        Count cycle;
        Count pivot;

        for (uint32_t b = 0; b < checkedBones; b++) {
            const M2CompBone& bone = data->m_bones[b];

            if (bone.m_parentIndex != 0xFFFF && bone.m_parentIndex >= nBones) {
                parent.Add("bone %u has parent %u of %u", b, bone.m_parentIndex, nBones);
            } else if (bone.m_parentIndex == b) {
                cycle.Add("bone %u is its own parent", b);
            } else {
                uint32_t at = bone.m_parentIndex;
                uint32_t steps = 0;

                while (at != 0xFFFF && at < nBones && steps <= nBones) {
                    at = data->m_bones[at].m_parentIndex;
                    steps++;
                }

                if (steps > nBones) {
                    cycle.Add("bone %u is in a parent loop", b);
                }
            }

            if (Bad(bone.m_pivot.x) || Bad(bone.m_pivot.y) || Bad(bone.m_pivot.z)) {
                pivot.Add("bone %u pivot (%g, %g, %g)", b, bone.m_pivot.x, bone.m_pivot.y, bone.m_pivot.z);
            }
        }

        Flush(shared, parent, "bones have a parent that does not exist");
        Flush(shared, cycle, "bones are their own ancestor (their matrices never settle)");
        Flush(shared, pivot, "bones have a NaN / infinite / absurd pivot");

        const auto it = s_logs.find(shared);

        if (it != s_logs.end() && it->second.total > it->second.listed) {
            wxl::Log("[M2DIAG] %s: %u more problem(s) not listed (MaxLines=%u)", shared->m_fileName, it->second.total - it->second.listed, s.maxLines);
        }
    }

    const C44Matrix& CheckedBoneSlow(const CM2Model* model, const M2Data* data, uint32_t comboSlot)
    {
        static C44Matrix identity;
        static bool identityReady = false;

        if (!identityReady) {
            identity.Identity();
            identityReady = true;
        }

        const CM2Shared* shared = model->m_shared;
        const bool sanitize = Current().sanitize;
        const uint32_t nCombos = data->m_boneCombos.m_count;
        const uint32_t nBones = data->m_bones.m_count;

        if (comboSlot >= nCombos) {
            ModelLog& m = s_logs[shared];

            if (m.seen.insert((1ull << 40) | comboSlot).second) {
                Say(shared, "bone combo slot %u is outside the model's %u combos at draw time (bone matrix read from garbage)", comboSlot, nCombos);
            }

            return identity;
        }

        const uint32_t bone = data->m_boneCombos[comboSlot];

        if (bone >= nBones) {
            ModelLog& m = s_logs[shared];

            if (m.seen.insert((2ull << 40) | bone).second) {
                Say(shared, "bone combo %u names bone %u, the model has %u: the matrix is read from garbage", comboSlot, bone, nBones);
            }

            return identity;
        }

        const C44Matrix& matrix = model->m_boneMatrices[bone];
        static_assert(sizeof(C44Matrix) == 16 * sizeof(float), "C44Matrix is 16 floats");
        const float* f = reinterpret_cast<const float*>(&matrix);

        for (int k = 0; k < 16; k++) {
            if (Bad(f[k])) {
                ModelLog& m = s_logs[shared];

                if (m.seen.insert((3ull << 40) | bone).second) {
                    const uint16_t parentIndex = data->m_bones[bone].m_parentIndex;
                    Say(shared, "bone %u (parent %d) has a NaN / infinite / huge matrix: element %d = %g - the pieces skinned to it stretch", bone, parentIndex == 0xFFFF ? -1 : static_cast<int>(parentIndex), k, f[k]);
                }

                return sanitize ? identity : matrix;
            }
        }

        return matrix;
    }
}
