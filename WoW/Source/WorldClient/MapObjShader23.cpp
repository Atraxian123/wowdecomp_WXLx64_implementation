// WXL: shader 23 WMO materials. See MapObjShader23.h.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Event.h)

#include "WoW/Source/WorldClient/MapObjShader23.h"

#include <algorithm>
#include <cstddef>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef _MSC_VER
#include <windows.h>
#endif

#include "Engine/Source/Base/Handle.h"
#include "Engine/Source/Services/AsyncFile.h"
#include "Engine/Source/Gx/CGxBuf.h"
#include "Engine/Source/Gx/CGxPool.h"
#include "Engine/Source/Gx/CGxDevice/CGxShader.h"
#include "Engine/Source/Gx/CGxDevice/Types.h"
#include "Engine/Source/Os/TimeManager.h"
#include "Engine/Source/Storm/H/storm.h"
#include "Engine/Source/BlizzardCore/SFile2-Core.h"
#include "Engine/Source/Gx/CGxDevice/CGxDevice.h"
#include "Engine/Source/Gx/CGxTex.h"
#include "Engine/Source/Gx/Gx.h"
#include "Engine/Source/Gx/GxDiag.h"
#include "Engine/Source/Gx/CGxMatrixStack.h"
#include "Engine/Source/Gx/Types.h"
#include "Engine/Source/Model2/M2Light.h"
#include "Engine/Source/Services/Texture.h"
#include "Engine/Source/ShaderEffect/Types.h"
#include "Engine/Source/Tempest/C2Vector.h"
#include "Engine/Source/Tempest/C3Vector.h"
#include "Engine/Source/Tempest/CImVector.h"
#include "Engine/Source/WXL/Crash.h"
#include "Engine/Source/WXL/Ini.h"
#include "Engine/Source/WXL/Log.h"
#include "WoW/Source/WorldClient/DayNight.h"
#include "WoW/Source/WorldClient/DayNight__DNInfo.h"
#include "WoW/Source/WorldClient/Map.h"
#include "WoW/Source/WorldClient/MapLight.h"
#include "WoW/Source/WorldClient/MapObj.h"
#include "WoW/Source/WorldClient/MapObjGroup.h"
#include "WoW/Source/WorldClient/MapObjShader23Ps.h"
#include "WoW/Source/WorldClient/Shader23Format.h"

namespace wxl::shader23
{
    constexpr uint32_t kMaxGroupRecords = 512;
    constexpr uint32_t kMaxMaterialIndex = 0x10000;
    constexpr uint32_t kMaxGroupNumber = 0x10000;

    // A persistent GPU vertex buffer (stock PNCT layout, whole stored range) holding one layer's vertices with constant colours.
    struct LayerVB
    {
        CGxPool* pool = nullptr;
        CGxBuf* buf = nullptr;
        const void* dev = nullptr; // the device that created pool/buf: they are gone with it (see FreeVB)
        uint32_t gen = 0; // lit buffers: the LitSlot::gen its contents were built from
    };

    // [WMO] NumWMOSpecialS23 in WXLSetup.ini: how many placement orientations of one group get the persistent outdoor
    // lighting (the sun/ambient path of shader 23). Further orientations seen in the same frame fall back to the usual
    // lit-and-stream treatment. Default 2 (the former fixed value), clamped to 1..256. Read when a group's data is built.
    inline uint32_t NumLitSlots()
    {
        const int n = wxl::ini::GetInt("WMO", "NumWMOSpecialS23", 2);
        return static_cast<uint32_t>(n < 1 ? 1 : (n > 256 ? 256 : n));
    }

    // The single pass reads three vertex streams: the positions (12 bytes, shared by every layer combination of a group), the lit
    // colour (4 bytes, the only part the sun changes) and, per layer combination, BlendTexVertex: the four layer UV sets and the
    // normalised layer weights carried as two more UV sets (the fixed-function vertex stage passes every UV set to the pixel shader
    // untouched). Three streams and not two because D3D9 only accepts a vertex declaration whose elements are ordered by stream, and
    // the engine emits them in attribute order (position, colour, UV sets): position -> stream 0, colour -> stream 1, UV sets -> stream 2.
    struct BlendTexVertex
    {
        C2Vector uv[S23_LAYERS];
        C2Vector w[2];      // (w0, w1), (w2, w3)
    };

    static_assert(sizeof(BlendTexVertex) == 48, "BlendTexVertex must be tightly packed");
    static_assert(sizeof(C3Vector) == 12, "C3Vector must be 12 bytes");
    static_assert(sizeof(CImVector) == 4, "CImVector must be 4 bytes");

    // Outdoor lighting of one group for one placement orientation (copies of a WMO placed with different rotations see the
    // sun from different directions in the group's space, so they cannot share lit colours).
    struct LitSlot
    {
        int32_t rotKey[9] = {};        // quantised world rotation this slot belongs to
        int32_t lightKey[9] = {};      // quantised world sun direction + ambient/diffuse bytes `lit` was built for
        bool used = false;
        bool lightValid = false;
        int32_t lastFrame = -1;        // last frame a batch selected this slot
        uint32_t gen = 1;              // bumped whenever `lit` is recomputed
        std::vector<CImVector> lit;    // lit rgb for the stored range, indexed by absolute vertex number
        LayerVB vb[16][S23_LAYERS];    // persistent buffers: lit rgb + layer alpha, current while vb.gen == gen
        LayerVB colorVb;               // single pass: the lit colours alone (dynamic pool), current while colorVb.gen == gen
    };

    // Everything computed for one group record, built the first time a batch of that group is drawn.
    struct GroupData
    {
        uint32_t first = 0;               // first stored vertex
        uint32_t count = 0;               // stored vertices
        std::vector<C2Vector> uv[S23_MAX_UV_SETS]; // indexed by absolute vertex number (the head is zero)
        const uint8_t* weights = nullptr; // count * 4 bytes inside the file image, or null
        std::vector<CImVector> colors[16][S23_LAYERS]; // [layer mask][layer], built when first needed
        LayerVB vb[16][S23_LAYERS];       // [layer mask][layer], built when first drawn with constant colours
        LayerVB blendGeom[16];            // [layer mask]: single pass UV sets + weights (BlendTexVertex), static
        LayerVB blendPos;                 // single pass: positions, static, shared by every layer mask
        LayerVB posNormal;                // single pass lit by the device: positions and normals (the stock PN layout), static
        LayerVB baseColors;               // single pass: baked colours (alpha 1) for indoor groups / unlit materials, static
        uint32_t lastUsedMs = 0;          // last time one of the vb buffers was drawn (see Find: unused ones are freed)

        // Outdoor lighting per placement orientation, NumWMOSpecialS23 of them. Created the first time a batch is lit on the CPU
        // (AcquireLitSlot): with [WMO] Shader23GpuLighting=1 no group ever needs them (a LitSlot is about 2 KB, 256 of them half a MB).
        std::vector<LitSlot> slot;
    };

    // One root WMO's sidecar. The file is read by the async file queue; the root is only used once `ready`.
    struct Root
    {
        const CMapObj* owner = nullptr;
        uint8_t* file = nullptr;          // SMemAlloc'd, filled by the async read
        size_t fileSize = 0;
        CAsyncObject* async = nullptr;    // pending read, null once it finished or was cancelled
        bool ready = false;
        const S23Header* hdr = nullptr;
        const S23Material* mats = nullptr;
        const S23Group* groups = nullptr;
        const char* strings = nullptr;
        std::vector<int32_t> matRecord;   // MOMT index -> material record, -1 when not a shader 23 material
        std::vector<int32_t> groupRecord; // group number -> group record, -1 when the sidecar has none
        const CMapObjGroup* cacheGroup = nullptr; // batches of one group are drawn back to back: remember its record
        int32_t cacheRecord = -1;
        std::vector<CTexture*> textures;                     // [record * S23_LAYERS + layer]
        std::vector<uint8_t> textureTried;
        std::vector<std::unique_ptr<GroupData>> groupData;   // [record]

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

    namespace
    {
        std::unordered_map<const CMapObj*, std::unique_ptr<Root>> s_roots;

        bool Enabled()
        {
            return wxl::ini::GetBool("WMO", "Shader23", true);
        }

        bool Validate(Root& r)
        {
            const uint8_t* base = r.file;
            const size_t size = r.fileSize;
            const S23Header* h = reinterpret_cast<const S23Header*>(base);

            if (h->magic != S23_MAGIC || h->version != S23_VERSION) {
                return false;
            }

            const uint64_t matEnd = static_cast<uint64_t>(h->materialsOffset) + static_cast<uint64_t>(h->materialCount) * sizeof(S23Material);
            const uint64_t grpEnd = static_cast<uint64_t>(h->groupsOffset) + static_cast<uint64_t>(h->groupCount) * sizeof(S23Group);
            const uint64_t strEnd = static_cast<uint64_t>(h->stringsOffset) + h->stringsSize;

            if (matEnd > size || grpEnd > size || strEnd > size || h->groupCount > kMaxGroupRecords) {
                return false;
            }

            r.hdr = h;
            r.mats = reinterpret_cast<const S23Material*>(base + h->materialsOffset);
            r.groups = reinterpret_cast<const S23Group*>(base + h->groupsOffset);
            r.strings = reinterpret_cast<const char*>(base + h->stringsOffset);

            uint32_t matSlots = 0;
            uint32_t groupSlots = 0;

            for (uint32_t i = 0; i < h->materialCount; i++) {
                if (r.mats[i].materialIndex < kMaxMaterialIndex) {
                    matSlots = std::max(matSlots, r.mats[i].materialIndex + 1);
                }
            }

            r.matRecord.assign(matSlots, -1);

            for (uint32_t i = 0; i < h->materialCount; i++) {
                if (r.mats[i].materialIndex < matSlots) {
                    r.matRecord[r.mats[i].materialIndex] = static_cast<int32_t>(i);
                }
            }

            for (uint32_t i = 0; i < h->groupCount; i++) {
                const S23Group& g = r.groups[i];
                const uint64_t bytes = static_cast<uint64_t>(g.vertexCount) * (g.uvSetCount * 8u + ((g.flags & S23_GROUP_HAS_WEIGHTS) ? 4u : 0u));

                if (g.uvSetCount < 1 || g.uvSetCount > S23_MAX_UV_SETS || static_cast<uint64_t>(g.dataOffset) + bytes > size || g.firstVertex + g.vertexCount > 0xFFFFu + 1u) {
                    return false;
                }

                if (g.groupIndex < kMaxGroupNumber) {
                    groupSlots = std::max(groupSlots, g.groupIndex + 1);
                }
            }

            r.groupRecord.assign(groupSlots, -1);

            for (uint32_t i = 0; i < h->groupCount; i++) {
                if (r.groups[i].groupIndex < groupSlots) {
                    r.groupRecord[r.groups[i].groupIndex] = static_cast<int32_t>(i);
                }
            }

            r.textures.assign(static_cast<size_t>(h->materialCount) * S23_LAYERS, nullptr);
            r.textureTried.assign(r.textures.size(), 0);
            r.groupData.resize(h->groupCount);
            return true;
        }

        // The group's number in its root (the NNN of the group file), or -1.
        int32_t GroupNumber(const CMapObj* mapObj, const CMapObjGroup* group)
        {
            for (int32_t i = 0; i < mapObj->m_mapObjGroupCount; i++) {
                if (mapObj->m_mapObjGroupArray[i] == group) {
                    return i;
                }
            }

            return -1;
        }

        // The layer's texture once its file is requested; null while the sidecar names none or it did not load.
        CTexture* LayerTexture(Root& r, uint32_t record, uint32_t layer)
        {
            const size_t slot = static_cast<size_t>(record) * S23_LAYERS + layer;

            if (!r.textureTried[slot]) {
                r.textureTried[slot] = 1;
                const S23Texture& t = r.mats[record].layer[layer];

                if (t.fileDataId && t.pathOffset != S23_NO_STRING && t.pathOffset < r.hdr->stringsSize) {
                    std::string path(r.strings + t.pathOffset);

                    for (char& c : path) {
                        if (c == '/') {
                            c = '\\';
                        }
                    }

                    r.textures[slot] = CMap::LoadTexture(path.c_str());
                }
            }

            return r.textures[slot];
        }

        GroupData& Group(Root& r, uint32_t record)
        {
            std::unique_ptr<GroupData>& slot = r.groupData[record];

            if (slot) {
                return *slot;
            }

            const S23Group& g = r.groups[record];
            slot = std::make_unique<GroupData>();
            slot->first = g.firstVertex;
            slot->count = g.vertexCount;

            const uint8_t* block = r.file + g.dataOffset;
            const size_t total = static_cast<size_t>(g.firstVertex) + g.vertexCount;

            for (uint32_t s = 0; s < S23_MAX_UV_SETS; s++) {
                slot->uv[s].assign(total, C2Vector());
                const uint32_t src = s < g.uvSetCount ? s : g.uvSetCount - 1; // a missing set repeats the last stored one
                std::memcpy(&slot->uv[s][g.firstVertex], block + static_cast<size_t>(src) * g.vertexCount * 8u, static_cast<size_t>(g.vertexCount) * 8u);
            }

            if (g.flags & S23_GROUP_HAS_WEIGHTS) {
                slot->weights = block + static_cast<size_t>(g.uvSetCount) * g.vertexCount * 8u;
            }

            return *slot;
        }

        // Vertex colours for layer `k` when the material has the layers in `mask`: the group's baked colour with the
        // blend alpha. The first present layer is drawn opaque (its alpha is never read); a later layer gets
        // weight[k] / (sum of the weights of the present layers up to k).
        const std::vector<CImVector>& LayerColors(GroupData& gd, const CMapObjGroup* group, uint32_t mask, uint32_t k)
        {
            std::vector<CImVector>& out = gd.colors[mask & 15][k];

            if (!out.empty()) {
                return out;
            }

            const size_t total = static_cast<size_t>(gd.first) + gd.count;
            out.assign(total, CImVector());

            CImVector base;
            base.r = base.g = base.b = (group->m_parent->m_header->m_flags & 0x2) ? 0 : 0x7F;
            base.a = 0xFF;

            for (uint32_t i = 0; i < gd.count; i++) {
                const uint32_t v = gd.first + i;
                CImVector c = group->m_colorVertexList ? group->m_colorVertexList[v] : base;
                uint32_t w[S23_LAYERS] = { 255, 0, 0, 0 };

                if (gd.weights) {
                    for (uint32_t j = 0; j < S23_LAYERS; j++) {
                        w[j] = gd.weights[i * 4 + j];
                    }
                }

                uint32_t sum = 0;
                bool first = true;

                for (uint32_t j = 0; j <= k; j++) {
                    if (mask & (1u << j)) {
                        sum += w[j];
                        first = first && j == k;
                    }
                }

                c.a = first ? 0xFF : static_cast<uint8_t>(sum ? (w[k] * 255u + sum / 2) / sum : 0);
                out[v] = c;
            }

            return out;
        }
    }

    namespace
    {
        // ---- diagnostics ---------------------------------------------------------------------------------------------
        // The breadcrumb ring is always kept (a few stores per call). The crash logger writes it to WXL.log when an access
        // violation happens, so the last steps before a crash are on record. [WMO] Shader23Debug=1 additionally logs buffer
        // creation and the first draws. [WMO] Shader23SinglePassGuard=1 (default) turns an exception inside the single pass
        // into a logged event and a fallback to the per layer draw instead of a crash.
        struct Crumb
        {
            const char* stage;
            uint32_t a, b, c;
            const void* p;
        };

        constexpr uint32_t kCrumbCount = 64; // power of two
        Crumb s_crumbs[kCrumbCount] = {};
        uint32_t s_crumbNext = 0;
        int s_debug = -1;
        bool s_faulted = false; // the single pass raised an exception: it stays off for the rest of the session

        bool DebugOn()
        {
            if (s_debug < 0) {
                s_debug = wxl::ini::GetInt("WMO", "Shader23Debug", 0);
            }

            return s_debug > 0;
        }

        void Mark(const char* stage, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0, const void* p = nullptr)
        {
            Crumb& cr = s_crumbs[s_crumbNext++ & (kCrumbCount - 1)];
            cr.stage = stage;
            cr.a = a;
            cr.b = b;
            cr.c = c;
            cr.p = p;
        }

        // Called by the crash logger (see wxl::SetCrashContextCallback): plain reads and log lines only.
        void DumpCrumbs()
        {
            wxl::LogCat("CRASH", "  [Shader23] last steps before the fault, oldest first (a/b/c are stage specific, see MapObjShader23.cpp):");

            for (uint32_t i = 0; i < kCrumbCount; i++) {
                const Crumb& cr = s_crumbs[(s_crumbNext + i) & (kCrumbCount - 1)];

                if (cr.stage) {
                    wxl::LogCat("CRASH", "    %s a=%u b=%u c=%u p=%p", cr.stage, cr.a, cr.b, cr.c, cr.p);
                }
            }
        }

        // [WMO] Shader23IdleMs (default 20000): a group's GPU buffers not drawn for this long are freed (rebuilt on demand).
        //       0 never frees idle buffers (they stay until the root WMO is unloaded). Clamped to 0 or 1000..3600000.
        // [WMO] Shader23SweepMs (default 2000): how often the idle check runs. Clamped to 100..600000.
        // Both are re-read when WXLSetup.ini changes (wxl::ini::Generation), so the console can change them live.
        uint32_t s_vbIdleMs = 20000;
        uint32_t s_vbSweepMs = 2000;
        uint32_t s_vbIniSeen = ~0u;

        void RefreshSweepSettings()
        {
            const uint32_t gen = wxl::ini::Generation();

            if (gen == s_vbIniSeen) {
                return;
            }

            s_vbIniSeen = gen;
            const int idle = wxl::ini::GetInt("WMO", "Shader23IdleMs", 20000);
            const int sweep = wxl::ini::GetInt("WMO", "Shader23SweepMs", 2000);
            s_vbIdleMs = idle <= 0 ? 0u : static_cast<uint32_t>(idle < 1000 ? 1000 : (idle > 3600000 ? 3600000 : idle));
            s_vbSweepMs = static_cast<uint32_t>(sweep < 100 ? 100 : (sweep > 600000 ? 600000 : sweep));
        }
        uint32_t s_now = 0;
        uint32_t s_lastSweep = 0;

        void FreeVB(LayerVB& vb)
        {
            if (vb.buf || vb.pool) {
                Mark("FreeVB", 0, 0, 0, vb.buf);
            }

            // At shutdown (or after the device was recreated) the pools went with the device that owned them: calling a
            // missing device crashes, and destroying them again would free them twice, so only forget them.
            const bool deviceAlive = g_theGxDevicePtr && vb.dev == g_theGxDevicePtr;

            if (!deviceAlive && (vb.buf || vb.pool)) {
                if (wxl::LogThrottle("s23.freevb.nodevice")) {
                    wxl::Log("[Shader23] releasing buffers without a live device (shutdown or device change): %s", g_theGxDevicePtr ? "device was recreated" : "no device");
                }
            }

            if (vb.buf && deviceAlive) {
                g_theGxDevicePtr->BufDestroy(vb.buf);
            }

            if (vb.pool && deviceAlive) {
                g_theGxDevicePtr->PoolDestroy(vb.pool);
            }

            vb.buf = nullptr;
            vb.pool = nullptr;
            vb.dev = nullptr;
            vb.gen = 0;
        }

        void FreeSlotBuffers(LitSlot& slot)
        {
            for (auto& perMask : slot.vb) {
                for (LayerVB& vb : perMask) {
                    FreeVB(vb);
                }
            }

            FreeVB(slot.colorVb);
        }

        void FreeLayerBuffers(GroupData& gd, uint32_t olderThanMs, uint32_t now)
        {
            if (olderThanMs && now - gd.lastUsedMs < olderThanMs) {
                return;
            }

            for (auto& perMask : gd.vb) {
                for (LayerVB& vb : perMask) {
                    FreeVB(vb);
                }
            }

            for (LayerVB& vb : gd.blendGeom) {
                FreeVB(vb);
            }

            FreeVB(gd.baseColors);
            FreeVB(gd.blendPos);
            FreeVB(gd.posNormal);

            for (LitSlot& slot : gd.slot) {
                FreeSlotBuffers(slot);
            }
        }

        // The persistent vertex buffer of layer `k`: position, normal, baked colour with the layer's blend alpha, UV set k.
        // Only valid for draws whose colours never change (indoor groups, unlit materials); built once, then a draw is just a
        // bind. Same life cycle as the stock group buffers (filled again when the device dropped its data).
        CGxBuf* LayerBuffer(GroupData& gd, const CMapObjGroup* group, uint32_t mask, uint32_t k)
        {
            LayerVB& vb = gd.vb[mask & 15][k];
            const uint32_t total = gd.first + gd.count;

            if (!vb.buf) {
                const uint32_t bytes = total * static_cast<uint32_t>(sizeof(CGxVertexPNCT));
                vb.dev = g_theGxDevicePtr;
                vb.pool = g_theGxDevicePtr->PoolCreate(GxPoolTarget_Vertex, GxPoolUsage_Static, static_cast<int32_t>(bytes + 4096), GxPoolHintBit_Unk3, "S23_vtx");

                if (!vb.pool) {
                    return nullptr;
                }

                vb.buf = g_theGxDevicePtr->BufCreate(vb.pool, sizeof(CGxVertexPNCT), total, 0);
            }

            gd.lastUsedMs = s_now;

            if (!vb.buf->m_hasData || !vb.buf->m_valid) {
                const std::vector<CImVector>& colors = LayerColors(gd, group, mask, k);
                CGxVertexPNCT* v = reinterpret_cast<CGxVertexPNCT*>(g_theGxDevicePtr->BufLock(vb.buf));

                if (!v) {
                    return nullptr;
                }

                const bool swapRb = g_theGxDevicePtr->Caps().m_colorFormat == GxCF_rgba;
                const C3Vector up(0.0f, 0.0f, 1.0f);

                for (uint32_t i = gd.first; i < total; i++) {
                    v[i].m_position = group->m_vertexList[i];
                    v[i].m_normal = group->m_normalList ? group->m_normalList[i] : up;
                    CImVector c = colors[i];

                    if (swapRb) {
                        std::swap(c.r, c.b);
                    }

                    v[i].m_color = c;
                    v[i].m_texture = gd.uv[k][i];
                }

                g_theGxDevicePtr->BufUnlock(vb.buf, 0);
                vb.buf->m_hasData = 1;
                vb.buf->m_valid = 1;
            }

            return vb.buf;
        }

        // At most this many vertices of lit buffers are refilled per frame when the sun moved; the rest keep their previous
        // (one colour level off) contents for a few frames. A buffer without any data is always filled.
        constexpr uint32_t kRefillBudget = 120000;
        int32_t s_budgetFrame = -1;
        uint32_t s_budgetLeft = 0;

        // Like LayerBuffer, for outdoor draws: the layer's vertices with the slot's lit colours. Dynamic pool, refilled in
        // place when the light changed (the stock group buffers are locked the same way; a one-level colour difference
        // on a frame in flight is not visible).
        CGxBuf* LayerBufferLit(GroupData& gd, LitSlot& slot, const CMapObjGroup* group, uint32_t mask, uint32_t k)
        {
            LayerVB& vb = slot.vb[mask & 15][k];
            const uint32_t total = gd.first + gd.count;

            if (!vb.buf) {
                const uint32_t bytes = total * static_cast<uint32_t>(sizeof(CGxVertexPNCT));
                vb.dev = g_theGxDevicePtr;
                vb.pool = g_theGxDevicePtr->PoolCreate(GxPoolTarget_Vertex, GxPoolUsage_Dynamic, static_cast<int32_t>(bytes + 4096), GxPoolHintBit_Unk3, "S23_lit");

                if (!vb.pool) {
                    return nullptr;
                }

                vb.buf = g_theGxDevicePtr->BufCreate(vb.pool, sizeof(CGxVertexPNCT), total, 0);
                vb.gen = 0;
            }

            gd.lastUsedMs = s_now;

            const bool fresh = !vb.buf->m_hasData || !vb.buf->m_valid;

            if (fresh || vb.gen != slot.gen) {
                const int32_t frame = g_theGxDevicePtr->m_frameCount;

                if (frame != s_budgetFrame) {
                    s_budgetFrame = frame;
                    s_budgetLeft = kRefillBudget;
                }

                if (fresh || s_budgetLeft >= gd.count) {
                    if (!fresh) {
                        s_budgetLeft -= gd.count;
                    }

                    const std::vector<CImVector>& colors = LayerColors(gd, group, mask, k); // alpha = layer weight
                    CGxVertexPNCT* v = reinterpret_cast<CGxVertexPNCT*>(g_theGxDevicePtr->BufLock(vb.buf));

                    if (!v) {
                        return nullptr;
                    }

                    const bool swapRb = g_theGxDevicePtr->Caps().m_colorFormat == GxCF_rgba;
                    const C3Vector up(0.0f, 0.0f, 1.0f);

                    for (uint32_t i = gd.first; i < total; i++) {
                        v[i].m_position = group->m_vertexList[i];
                        v[i].m_normal = group->m_normalList ? group->m_normalList[i] : up;
                        CImVector c = slot.lit[i];
                        c.a = colors[i].a;

                        if (swapRb) {
                            std::swap(c.r, c.b);
                        }

                        v[i].m_color = c;
                        v[i].m_texture = gd.uv[k][i];
                    }

                    g_theGxDevicePtr->BufUnlock(vb.buf, 0);
                    vb.buf->m_hasData = 1;
                    vb.buf->m_valid = 1;
                    vb.gen = slot.gen;
                }
            }

            return vb.buf;
        }
    }

    namespace
    {
        // Per-vertex day/night lighting of an outdoor group, computed on the CPU with the formula the stock fixed-function
        // WMO path gets from the device: the baked vertex colour is the emissive term, the material is 0x7F7F7F for both
        // ambient and diffuse, and light 0 carries the day/night ambient and sun of "light 1" (the same values
        // CMapObjGroup::SetLighting mode 1 hands to the stock draw):
        //     colour = saturate(vertexColour + 0x7F/255 * (ambient + sunDiffuse * max(0, N . toSun)))
        // It is done here instead of by the device because device lighting replaces the vertex alpha with the material
        // alpha, and the vertex alpha carries the layer weights.
        // The sun direction is a world-space direction; the vertex normals are in the group's space, so it is brought
        // into that space with the current world matrix (a rotation, possibly with a uniform scale).
        //
        // The result depends on the sun direction in the group's space and on the ambient/diffuse bytes. It is computed once
        // per placement orientation (LitSlot) for the whole stored range, and again only when the sun / ambient / diffuse
        // changed (the world direction is compared at 1/256 steps: at most half a colour level).
        struct LightState
        {
            float lx, ly, lz, len;    // toSun in the group's space (unit length when len > 0)
            float amb[3];
            float dif[3];
            int32_t rotKey[9];
            int32_t lightKey[9];
        };

        void ComputeLightState(LightState& ls)
        {
            DayNight::DNInfo* info = DayNight::GetInfo();
            const float k = 0.0039215689f;
            const C3Vector& sun = CMap::s_mapLight->m_light.m_dir; // the direction the sunlight travels
            const CGxMatrixStack& stack = g_theGxDevicePtr->m_xforms[GxXform_World];
            const C44Matrix& w = stack.m_mtx[stack.m_level];
            const bool identity = (stack.m_flags[stack.m_level] & CGxMatrixStack::F_Identity) != 0;

            const float wx = -sun.x, wy = -sun.y, wz = -sun.z;
            float lx = wx, ly = wy, lz = wz;

            // toSun in the group's space: (row-vector matrices) n_world = n * M3, so n_world . L = n . (M3 * L)
            if (!identity) {
                lx = w.a0 * wx + w.a1 * wy + w.a2 * wz;
                ly = w.b0 * wx + w.b1 * wy + w.b2 * wz;
                lz = w.c0 * wx + w.c1 * wy + w.c2 * wz;
            }

            ls.len = std::sqrt(lx * lx + ly * ly + lz * lz);

            if (ls.len > 0.0f) {
                lx /= ls.len;
                ly /= ls.len;
                lz /= ls.len;
            }

            ls.lx = lx;
            ls.ly = ly;
            ls.lz = lz;

            ls.amb[0] = info->m_light1.m_ambient.r * k;
            ls.amb[1] = info->m_light1.m_ambient.g * k;
            ls.amb[2] = info->m_light1.m_ambient.b * k;
            ls.dif[0] = info->m_light1.m_diffuse.r * k;
            ls.dif[1] = info->m_light1.m_diffuse.g * k;
            ls.dif[2] = info->m_light1.m_diffuse.b * k;

            // orientation identity: the world 3x3 divided by its (uniform) scale
            if (identity) {
                const int32_t id[9] = { 256, 0, 0, 0, 256, 0, 0, 0, 256 };
                std::memcpy(ls.rotKey, id, sizeof(id));
            } else {
                float scale = std::sqrt(w.a0 * w.a0 + w.a1 * w.a1 + w.a2 * w.a2);

                if (scale <= 0.0f) {
                    scale = 1.0f;
                }

                const float inv = 256.0f / scale;
                const float rot[9] = { w.a0, w.a1, w.a2, w.b0, w.b1, w.b2, w.c0, w.c1, w.c2 };

                for (int i = 0; i < 9; i++) {
                    ls.rotKey[i] = static_cast<int32_t>(std::lround(rot[i] * inv));
                }
            }

            ls.lightKey[0] = static_cast<int32_t>(std::lround(wx * 256.0f));
            ls.lightKey[1] = static_cast<int32_t>(std::lround(wy * 256.0f));
            ls.lightKey[2] = static_cast<int32_t>(std::lround(wz * 256.0f));
            ls.lightKey[3] = info->m_light1.m_ambient.r;
            ls.lightKey[4] = info->m_light1.m_ambient.g;
            ls.lightKey[5] = info->m_light1.m_ambient.b;
            ls.lightKey[6] = info->m_light1.m_diffuse.r;
            ls.lightKey[7] = info->m_light1.m_diffuse.g;
            ls.lightKey[8] = info->m_light1.m_diffuse.b;
        }

        // Lights vertices [from, to) into `out` (indexed by absolute vertex number).
        void LightRange(const CMapObjGroup* group, const std::vector<CImVector>& baked, const LightState& ls, uint32_t from, uint32_t to, CImVector* out)
        {
            const float k = 0.0039215689f;
            const float m = 127.0f * k;

            for (uint32_t v = from; v < to; v++) {
                const C3Vector& n = group->m_normalList[v];
                const float ndl = ls.len > 0.0f ? std::max(0.0f, n.x * ls.lx + n.y * ls.ly + n.z * ls.lz) : 0.0f;
                const CImVector& c = baked[v];
                const float in[3] = { c.r * k, c.g * k, c.b * k };
                float o[3];

                for (int i = 0; i < 3; i++) {
                    o[i] = std::min(1.0f, in[i] + m * (ls.amb[i] + ls.dif[i] * ndl));
                }

                out[v].r = static_cast<uint8_t>(o[0] * 255.0f + 0.5f);
                out[v].g = static_cast<uint8_t>(o[1] * 255.0f + 0.5f);
                out[v].b = static_cast<uint8_t>(o[2] * 255.0f + 0.5f);
                out[v].a = 0xFF; // the layer alpha is written per pass
            }
        }

        std::vector<CImVector> s_lit; // scratch for the streaming fallback

        // The slot for this placement orientation, with up to date lit colours; null when more than NumWMOSpecialS23 orientations
        // of this group are drawn in the same frame (the caller then lights and streams just its batch).
        LitSlot* AcquireLitSlot(const CMapObjGroup* group, GroupData& gd, const std::vector<CImVector>& baked, const LightState& ls)
        {
            const int32_t frame = g_theGxDevicePtr->m_frameCount;
            LitSlot* slot = nullptr;

            if (gd.slot.empty()) {
                gd.slot.resize(NumLitSlots());
            }

            for (LitSlot& s : gd.slot) {
                if (s.used && std::memcmp(s.rotKey, ls.rotKey, sizeof(s.rotKey)) == 0) {
                    slot = &s;
                    break;
                }
            }

            if (!slot) {
                LitSlot* victim = nullptr;

                for (LitSlot& s : gd.slot) {
                    if (!s.used) {
                        victim = &s;
                        break;
                    }

                    if (s.lastFrame != frame && (!victim || s.lastFrame < victim->lastFrame)) {
                        victim = &s;
                    }
                }

                if (!victim) {
                    return nullptr;
                }

                FreeSlotBuffers(*victim);
                victim->used = true;
                victim->lightValid = false;
                std::memcpy(victim->rotKey, ls.rotKey, sizeof(victim->rotKey));
                slot = victim;
            }

            slot->lastFrame = frame;
            const size_t total = static_cast<size_t>(gd.first) + gd.count;

            if (!slot->lightValid || slot->lit.size() < total || std::memcmp(slot->lightKey, ls.lightKey, sizeof(slot->lightKey)) != 0) {
                std::memcpy(slot->lightKey, ls.lightKey, sizeof(slot->lightKey));
                slot->lightValid = true;

                if (slot->lit.size() < total) {
                    slot->lit.resize(total);
                }

                LightRange(group, baked, ls, gd.first, static_cast<uint32_t>(total), slot->lit.data());
                slot->gen++;
            }

            return slot;
        }

        // ------------------------------------------------------------------------------------------------------------
        // Single pass blend: one draw per batch instead of one per layer. The pixel shader (MapObjShader23Ps.h) samples the
        // four layer textures and mixes them with the per-vertex weights, which are normalised here over the layers the
        // material has so the result is the same sum the sequential alpha blends produced.
        // ------------------------------------------------------------------------------------------------------------
        CGxShader* s_blendShader = nullptr;
        const void* s_blendShaderDevice = nullptr;
        bool s_singlePassEnabled = true;

        // The blend pixel shader, or null when the single pass cannot be used (not a D3D9 device, no ps_2_0, fewer than 6 texture
        // coordinate stages / 2 streams, shader creation failed, or switched off with [WMO] Shader23SinglePass=0).
        CGxShader* BlendShader()
        {
            CGxDevice* dev = g_theGxDevicePtr;

            if (!dev || s_faulted) {
                return nullptr;
            }

            if (s_blendShaderDevice != dev) {
                s_blendShaderDevice = dev;
                wxl::SetCrashContextCallback(&DumpCrumbs);
                s_blendShader = nullptr; // a shader of a previous device object is simply forgotten
                s_singlePassEnabled = wxl::ini::GetBool("WMO", "Shader23SinglePass", true);
                const CGxCaps& caps = dev->Caps();
                const bool d3d = dev->m_api == GxApi_D3d9 || dev->m_api == GxApi_D3d9Ex;
                wxl::Log("[Shader23] single pass: enabled=%d api=%d pixelTarget=%d tmus=%d streams=%d", s_singlePassEnabled ? 1 : 0, static_cast<int>(dev->m_api),
                         static_cast<int>(caps.m_shaderTargets[GxSh_Pixel]), static_cast<int>(caps.m_numTmus), static_cast<int>(caps.m_numStreams));

                if (s_singlePassEnabled && d3d && caps.m_shaderTargets[GxSh_Pixel] >= 3 && caps.m_numTmus >= 6 && caps.m_numStreams >= 2) {
                    CGxShader* shader = new CGxShader();
                    shader->m_target = GxSh_Pixel;
                    shader->m_code.SetCount(sizeof(kBlendPs20));
                    std::memcpy(shader->m_code.m_data, kBlendPs20, sizeof(kBlendPs20));
                    dev->IShaderCreate(shader);

                    if (shader->m_valid) {
                        s_blendShader = shader;
                        wxl::Log("[Shader23] single pass blend shader ready");
                    } else {
                        wxl::Log("[Shader23] single pass blend shader rejected by the device, using one pass per layer");
                    }
                }
            }

            return s_blendShader;
        }

        // UV stream of the single pass for one layer combination: the group's UV sets 0..3 and the normalised weights.
        CGxBuf* BlendGeometry(GroupData& gd, const CMapObjGroup* group, uint32_t mask)
        {
            LayerVB& vb = gd.blendGeom[mask & 15];
            const uint32_t total = gd.first + gd.count;
            Mark("BlendGeometry", mask, gd.first, gd.count, &vb);

            if (!group->m_vertexList || group->m_vertexListCount < static_cast<int32_t>(total)) {
                if (wxl::LogThrottle("s23.geom.verts")) {
                    wxl::Log("[Shader23] BlendGeometry: group vertex list missing or short (%d < %u)", group->m_vertexList ? group->m_vertexListCount : -1, total);
                }

                return nullptr;
            }

            for (uint32_t k = 0; k < S23_LAYERS; k++) {
                if (gd.uv[k].size() < total) {
                    if (wxl::LogThrottle("s23.geom.uv")) {
                        wxl::Log("[Shader23] BlendGeometry: UV set %u has %zu entries, %u needed", k, gd.uv[k].size(), total);
                    }

                    return nullptr;
                }
            }

            if (!vb.buf) {
                const uint32_t bytes = total * static_cast<uint32_t>(sizeof(BlendTexVertex));
                vb.dev = g_theGxDevicePtr;
                vb.pool = g_theGxDevicePtr->PoolCreate(GxPoolTarget_Vertex, GxPoolUsage_Static, static_cast<int32_t>(bytes + 4096), GxPoolHintBit_Unk3, "S23_blend");

                if (!vb.pool) {
                    return nullptr;
                }

                vb.buf = g_theGxDevicePtr->BufCreate(vb.pool, sizeof(BlendTexVertex), total, 0);

                if (!vb.buf) {
                    wxl::Log("[Shader23] BlendGeometry: BufCreate failed (%u vertices)", total);
                    FreeVB(vb); // releases the pool
                    return nullptr;
                }

                if (DebugOn()) {
                    wxl::Log("[Shader23] blend geometry buffer: group first=%u count=%u mask=%u -> %u bytes", gd.first, gd.count, mask, total * static_cast<uint32_t>(sizeof(BlendTexVertex)));
                }
            }

            gd.lastUsedMs = s_now;

            if (!vb.buf->m_hasData || !vb.buf->m_valid) {
                BlendTexVertex* v = reinterpret_cast<BlendTexVertex*>(g_theGxDevicePtr->BufLock(vb.buf));
                Mark("BlendGeometry:locked", mask, total, 0, v);

                if (!v) {
                    if (wxl::LogThrottle("s23.geom.lock")) {
                        wxl::Log("[Shader23] BlendGeometry: BufLock returned null (%u vertices)", total);
                    }

                    return nullptr;
                }

                uint32_t firstLayer = 0;

                while (firstLayer < S23_LAYERS - 1 && !(mask & (1u << firstLayer))) {
                    firstLayer++;
                }

                for (uint32_t i = gd.first; i < total; i++) {
                    for (uint32_t k = 0; k < S23_LAYERS; k++) {
                        v[i].uv[k] = gd.uv[k][i];
                    }

                    uint32_t w[S23_LAYERS] = { 255, 0, 0, 0 };

                    if (gd.weights) {
                        for (uint32_t j = 0; j < S23_LAYERS; j++) {
                            w[j] = gd.weights[(i - gd.first) * 4 + j];
                        }
                    }

                    uint32_t sum = 0;

                    for (uint32_t j = 0; j < S23_LAYERS; j++) {
                        if (mask & (1u << j)) {
                            sum += w[j];
                        }
                    }

                    float nw[S23_LAYERS] = {};

                    if (sum) {
                        for (uint32_t j = 0; j < S23_LAYERS; j++) {
                            if (mask & (1u << j)) {
                                nw[j] = static_cast<float>(w[j]) / static_cast<float>(sum);
                            }
                        }
                    } else {
                        nw[firstLayer] = 1.0f; // no weight on a present layer: the first one shows alone, as in the sequential blend
                    }

                    v[i].w[0].x = nw[0];
                    v[i].w[0].y = nw[1];
                    v[i].w[1].x = nw[2];
                    v[i].w[1].y = nw[3];
                }

                g_theGxDevicePtr->BufUnlock(vb.buf, 0);
                vb.buf->m_hasData = 1;
                vb.buf->m_valid = 1;
            }

            return vb.buf;
        }

        // Writes `colors[first, total)` (alpha forced to 1) into a freshly locked colour stream.
        bool FillColorStream(CGxBuf* buf, const std::vector<CImVector>& colors, uint32_t first, uint32_t total)
        {
            if (!buf || colors.size() < total) {
                if (wxl::LogThrottle("s23.col.size")) {
                    wxl::Log("[Shader23] FillColorStream: colour array has %zu entries, %u needed", colors.size(), total);
                }

                return false;
            }

            CImVector* v = reinterpret_cast<CImVector*>(g_theGxDevicePtr->BufLock(buf));
            Mark("FillColorStream", first, total, 0, v);

            if (!v) {
                return false;
            }

            const bool swapRb = g_theGxDevicePtr->Caps().m_colorFormat == GxCF_rgba;

            for (uint32_t i = first; i < total; i++) {
                CImVector c = colors[i];
                c.a = 0xFF;

                if (swapRb) {
                    std::swap(c.r, c.b);
                }

                v[i] = c;
            }

            g_theGxDevicePtr->BufUnlock(buf, 0);
            buf->m_hasData = 1;
            buf->m_valid = 1;
            return true;
        }

        // Baked colours of a group (indoor groups, unlit materials): never change, shared by every layer combination.
        CGxBuf* BaseColorBuffer(GroupData& gd, const CMapObjGroup* group)
        {
            LayerVB& vb = gd.baseColors;
            const uint32_t total = gd.first + gd.count;

            if (!vb.buf) {
                const uint32_t bytes = total * static_cast<uint32_t>(sizeof(CImVector));
                vb.dev = g_theGxDevicePtr;
                vb.pool = g_theGxDevicePtr->PoolCreate(GxPoolTarget_Vertex, GxPoolUsage_Static, static_cast<int32_t>(bytes + 4096), GxPoolHintBit_Unk3, "S23_col");

                if (!vb.pool) {
                    return nullptr;
                }

                vb.buf = g_theGxDevicePtr->BufCreate(vb.pool, sizeof(CImVector), total, 0);

                if (!vb.buf) {
                    wxl::Log("[Shader23] BaseColorBuffer: BufCreate failed (%u vertices)", total);
                    FreeVB(vb);
                    return nullptr;
                }
            }

            Mark("BaseColorBuffer", gd.first, gd.count, 0, vb.buf);
            gd.lastUsedMs = s_now;

            if ((!vb.buf->m_hasData || !vb.buf->m_valid) && !FillColorStream(vb.buf, LayerColors(gd, group, 1u, 0), gd.first, total)) {
                return nullptr;
            }

            return vb.buf;
        }

        // Lit colours of an outdoor group for one placement orientation: refilled in place when the light changed (dynamic
        // pool, like the stock group buffers), within the same per-frame budget as the other lit buffers.
        CGxBuf* LitColorBuffer(GroupData& gd, LitSlot& slot)
        {
            LayerVB& vb = slot.colorVb;
            const uint32_t total = gd.first + gd.count;

            if (!vb.buf) {
                const uint32_t bytes = total * static_cast<uint32_t>(sizeof(CImVector));
                vb.dev = g_theGxDevicePtr;
                vb.pool = g_theGxDevicePtr->PoolCreate(GxPoolTarget_Vertex, GxPoolUsage_Dynamic, static_cast<int32_t>(bytes + 4096), GxPoolHintBit_Unk3, "S23_litcol");

                if (!vb.pool) {
                    return nullptr;
                }

                vb.buf = g_theGxDevicePtr->BufCreate(vb.pool, sizeof(CImVector), total, 0);
                vb.gen = 0;

                if (!vb.buf) {
                    wxl::Log("[Shader23] LitColorBuffer: BufCreate failed (%u vertices)", total);
                    FreeVB(vb);
                    return nullptr;
                }
            }

            Mark("LitColorBuffer", gd.first, gd.count, slot.gen, vb.buf);

            gd.lastUsedMs = s_now;

            const bool fresh = !vb.buf->m_hasData || !vb.buf->m_valid;

            if (fresh || vb.gen != slot.gen) {
                const int32_t frame = g_theGxDevicePtr->m_frameCount;

                if (frame != s_budgetFrame) {
                    s_budgetFrame = frame;
                    s_budgetLeft = kRefillBudget;
                }

                const uint32_t cost = gd.count / 8 + 1; // 4 bytes per vertex against the 36 of the per layer buffers

                if (fresh || s_budgetLeft >= cost) {
                    if (!fresh) {
                        s_budgetLeft -= cost;
                    }

                    if (!FillColorStream(vb.buf, slot.lit, gd.first, total)) {
                        return nullptr;
                    }

                    vb.gen = slot.gen;
                }
            }

            return vb.buf;
        }

        // Positions of a group for the single pass: static, shared by every layer combination.
        CGxBuf* BlendPositions(GroupData& gd, const CMapObjGroup* group)
        {
            LayerVB& vb = gd.blendPos;
            const uint32_t total = gd.first + gd.count;
            Mark("BlendPositions", gd.first, gd.count, 0, &vb);

            if (!group->m_vertexList || group->m_vertexListCount < static_cast<int32_t>(total)) {
                return nullptr;
            }

            if (!vb.buf) {
                const uint32_t bytes = total * static_cast<uint32_t>(sizeof(C3Vector));
                vb.dev = g_theGxDevicePtr;
                vb.pool = g_theGxDevicePtr->PoolCreate(GxPoolTarget_Vertex, GxPoolUsage_Static, static_cast<int32_t>(bytes + 4096), GxPoolHintBit_Unk3, "S23_pos");

                if (!vb.pool) {
                    return nullptr;
                }

                vb.buf = g_theGxDevicePtr->BufCreate(vb.pool, sizeof(C3Vector), total, 0);

                if (!vb.buf) {
                    wxl::Log("[Shader23] BlendPositions: BufCreate failed (%u vertices)", total);
                    FreeVB(vb);
                    return nullptr;
                }
            }

            gd.lastUsedMs = s_now;

            if (!vb.buf->m_hasData || !vb.buf->m_valid) {
                C3Vector* v = reinterpret_cast<C3Vector*>(g_theGxDevicePtr->BufLock(vb.buf));
                Mark("BlendPositions:locked", gd.first, total, 0, v);

                if (!v) {
                    return nullptr;
                }

                for (uint32_t i = gd.first; i < total; i++) {
                    v[i] = group->m_vertexList[i];
                }

                g_theGxDevicePtr->BufUnlock(vb.buf, 0);
                vb.buf->m_hasData = 1;
                vb.buf->m_valid = 1;
            }

            return vb.buf;
        }

        // Positions and normals interleaved (the stock PN layout: 24 bytes per vertex), for a single pass the device lights. Needs the group's
        // normals for every stored vertex (the `lit` test of the caller checks it).
        struct PosNormal
        {
            C3Vector p;
            C3Vector n;
        };

        CGxBuf* PosNormalBuffer(GroupData& gd, const CMapObjGroup* group)
        {
            LayerVB& vb = gd.posNormal;
            const uint32_t total = gd.first + gd.count;
            Mark("PosNormalBuffer", gd.first, gd.count, 0, &vb);

            if (!group->m_vertexList || group->m_vertexListCount < static_cast<int32_t>(total) || !group->m_normalList || group->m_normalListCount < static_cast<int32_t>(total)) {
                return nullptr;
            }

            if (!vb.buf) {
                const uint32_t bytes = total * static_cast<uint32_t>(sizeof(PosNormal));
                vb.dev = g_theGxDevicePtr;
                vb.pool = g_theGxDevicePtr->PoolCreate(GxPoolTarget_Vertex, GxPoolUsage_Static, static_cast<int32_t>(bytes + 4096), GxPoolHintBit_Unk3, "S23_posn");

                if (!vb.pool) {
                    return nullptr;
                }

                vb.buf = g_theGxDevicePtr->BufCreate(vb.pool, sizeof(PosNormal), total, 0);

                if (!vb.buf) {
                    wxl::Log("[Shader23] PosNormalBuffer: BufCreate failed (%u vertices)", total);
                    FreeVB(vb);
                    return nullptr;
                }
            }

            gd.lastUsedMs = s_now;

            if (!vb.buf->m_hasData || !vb.buf->m_valid) {
                PosNormal* v = reinterpret_cast<PosNormal*>(g_theGxDevicePtr->BufLock(vb.buf));
                Mark("PosNormalBuffer:locked", gd.first, total, 0, v);

                if (!v) {
                    return nullptr;
                }

                for (uint32_t i = gd.first; i < total; i++) {
                    v[i].p = group->m_vertexList[i];
                    v[i].n = group->m_normalList[i];
                }

                g_theGxDevicePtr->BufUnlock(vb.buf, 0);
                vb.buf->m_hasData = 1;
                vb.buf->m_valid = 1;
            }

            return vb.buf;
        }

        // [WMO] Shader23GpuLighting (default on): the outdoor sun lighting of the single pass is done by the device (fixed-function lights), the way the
        // stock path lights a WMO when shaders are off, instead of on the CPU into per orientation colour buffers (LitSlot).
        bool GpuLightingEnabled()
        {
            static const bool enabled = wxl::ini::GetBool("WMO", "Shader23GpuLighting", true);
            return enabled;
        }

        // The stock "mode 1" lighting (CMapObjGroup::SetLighting, the fixed-function branch) for one draw: the vertex colour is the emissive term,
        // the material is 0x7F7F7F, light 0 is the day/night sun with the group's ambient and diffuse. D3D then computes
        //   saturate(vertex colour + 0x7F/255 * (ambient + sunDiffuse * max(0, N.L)))
        // per vertex, which is what LightRange computes on the CPU. The vertex alpha comes out as the material's (1).
        void ApplyDeviceSun()
        {
            DayNight::DNInfo* info = DayNight::GetInfo();
            const float k = 0.0039215689f;
            C3Vector diffuse(info->m_light1.m_diffuse.r * k, info->m_light1.m_diffuse.g * k, info->m_light1.m_diffuse.b * k);
            C3Vector ambient(info->m_light1.m_ambient.r * k, info->m_light1.m_ambient.g * k, info->m_light1.m_ambient.b * k);

            g_theGxDevicePtr->RsSet(GxRs_ColorMaterial, static_cast<int32_t>(2));
            g_theGxDevicePtr->RsSet(GxRs_MatDiffuse, static_cast<int32_t>(0xFF7F7F7F));
            g_theGxDevicePtr->RsSet(GxRs_NormalizeNormals, 1);                  // a placement can carry a scale
            g_theGxDevicePtr->RsSet(GxRs_Lighting, 1);

            CM2Light* light = &CMap::s_mapLight->m_light;

            // The device only marks light 0 dirty when a value changed (CGxApiLight::operator=), so setting it again costs no D3D call, but
            // building and copying the light for every batch is still work. Most batches find light 0 already holding this sun: skip then.
            const CGxApiLight& deviceLight = g_theGxDevicePtr->m_lights[0];
            const bool sunAlreadySet = deviceLight.m_enable != 0 && deviceLight.m_dir.w == 0.0f
                && deviceLight.m_dir.x == light->m_dir.x && deviceLight.m_dir.y == light->m_dir.y && deviceLight.m_dir.z == light->m_dir.z
                && deviceLight.m_dirColor.x == diffuse.x && deviceLight.m_dirColor.y == diffuse.y && deviceLight.m_dirColor.z == diffuse.z
                && deviceLight.m_ambColor.x == ambient.x && deviceLight.m_ambColor.y == ambient.y && deviceLight.m_ambColor.z == ambient.z;

            if (!sunAlreadySet) {
                const C3Vector dirColor = light->m_dirColor;
                const C3Vector ambColor = light->m_ambColor;
                light->m_dirColor = diffuse;
                light->m_ambColor = ambient;
                light->GxLightSet(0);
                light->m_dirColor = dirColor;
                light->m_ambColor = ambColor;
            }

            // the stock path caches the mode it last set; light 0 holds mode 1 now, so make the next SetLighting set its own
            CMapObj::s_lightingMode = -1;
        }

        void RestoreFixedFunction();

        // The single pass draw of one batch. Returns false (nothing drawn, no render state left behind) when it cannot be used, so
        // the caller falls back to the per layer draw.
        bool DrawSinglePass(GroupData& gd, const CMapObjGroup* group, uint32_t mask, bool lit, bool gpuLit, LitSlot* slot, CGxTex* const* gxTex, CGxShader* blend, CGxBatch& draw)
        {
            // gpuLit: positions + normals and the static baked colours, lit by the device; else positions and the CPU lit (or constant) colours
            CGxBuf* pos = gpuLit ? PosNormalBuffer(gd, group) : BlendPositions(gd, group);
            CGxBuf* geom = pos ? BlendGeometry(gd, group, mask) : nullptr;
            CGxBuf* col = geom ? ((lit && !gpuLit) ? LitColorBuffer(gd, *slot) : BaseColorBuffer(gd, group)) : nullptr;

            if (!pos || !geom || !col) {
                return false;
            }

            // the device binds the D3D buffer of each stream's pool: all three must exist, or the draw would run on a missing stream
            if (!pos->m_pool || !pos->m_pool->m_apiSpecific || !geom->m_pool || !geom->m_pool->m_apiSpecific || !col->m_pool || !col->m_pool->m_apiSpecific) {
                if (wxl::LogThrottle("s23.sp.pool")) {
                    wxl::Log("[Shader23] single pass: a stream has no device buffer (pos pool %p, uv pool %p, colour pool %p), using one pass per layer", pos->m_pool, geom->m_pool, col->m_pool);
                }

                return false;
            }

            // a layer the material does not have still needs a texture bound (its weight is 0): reuse a present one
            CGxTex* anyTex = nullptr;

            for (uint32_t k = 0; k < S23_LAYERS && !anyTex; k++) {
                anyTex = gxTex[k];
            }

            if (!anyTex) {
                return false;
            }

            Mark("SP:textures", mask, 0, 0, anyTex);

            for (uint32_t k = 0; k < S23_LAYERS; k++) {
                CGxTex* tex = gxTex[k] ? gxTex[k] : anyTex;
                GxTexSetWrap(tex, GxTex_Wrap, GxTex_Wrap); // the layers tile
                g_theGxDevicePtr->RsSet(static_cast<EGxRenderState>(GxRs_Texture0 + k), tex);
            }

            // the shader reads UV set k as texture coordinate k (and the weights as 4 and 5): plain pass through
            for (uint32_t tmu = 1; tmu <= 5; tmu++) {
                g_theGxDevicePtr->RsSet(static_cast<EGxRenderState>(GxRs_TextureShader0 + tmu), 0);
                g_theGxDevicePtr->RsSet(static_cast<EGxRenderState>(GxRs_TexGen0 + tmu), 0);
                g_theGxDevicePtr->RsSet(static_cast<EGxRenderState>(GxRs_TextureCoord0 + tmu), static_cast<int32_t>(tmu));
            }

            Mark("SP:shader", 0, 0, 0, blend);
            g_theGxDevicePtr->RsSet(GxRs_PixelShader, static_cast<void*>(blend));
            g_theGxDevicePtr->RsSet(GxRs_BlendingMode, static_cast<int32_t>(GxBlend_Opaque));

            // stream 0: positions, stream 1: colours, stream 2: UV sets 0..3 and the weights (see BlendTexVertex). The device numbers the
            // streams by the first attribute that uses a buffer, in attribute order, which is what keeps the declaration ordered by stream.
            const uint32_t texStride = static_cast<uint32_t>(sizeof(BlendTexVertex));
            const CGxVertexAttrib posAttrib = { GxVA_Position, 4, 0, static_cast<uint32_t>(sizeof(C3Vector)) };
            const CGxVertexAttrib posNormalAttribs[2] = {
                { GxVA_Position, 4, static_cast<uint32_t>(offsetof(PosNormal, p)), static_cast<uint32_t>(sizeof(PosNormal)) },
                { GxVA_Normal, 4, static_cast<uint32_t>(offsetof(PosNormal, n)), static_cast<uint32_t>(sizeof(PosNormal)) }
            };
            const CGxVertexAttrib colorAttrib = { GxVA_Color0, 0, 0, static_cast<uint32_t>(sizeof(CImVector)) };
            const CGxVertexAttrib texAttribs[6] = {
                { GxVA_TexCoord0, 3, static_cast<uint32_t>(offsetof(BlendTexVertex, uv)), texStride },
                { GxVA_TexCoord1, 3, static_cast<uint32_t>(offsetof(BlendTexVertex, uv) + sizeof(C2Vector)), texStride },
                { GxVA_TexCoord2, 3, static_cast<uint32_t>(offsetof(BlendTexVertex, uv) + 2 * sizeof(C2Vector)), texStride },
                { GxVA_TexCoord3, 3, static_cast<uint32_t>(offsetof(BlendTexVertex, uv) + 3 * sizeof(C2Vector)), texStride },
                { GxVA_TexCoord4, 3, static_cast<uint32_t>(offsetof(BlendTexVertex, w)), texStride },
                { GxVA_TexCoord5, 3, static_cast<uint32_t>(offsetof(BlendTexVertex, w) + sizeof(C2Vector)), texStride }
            };

            Mark("SP:format", 0, 0, 0, geom);
            g_theGxDevicePtr->PrimVertexFormat(pos, gpuLit ? posNormalAttribs : &posAttrib, gpuLit ? 2 : 1);
            g_theGxDevicePtr->PrimVertexFormat(col, &colorAttrib, 1);
            g_theGxDevicePtr->PrimVertexFormat(geom, texAttribs, 6);
            g_theGxDevicePtr->PrimVertexMask((1u << GxVA_Position) | (gpuLit ? (1u << GxVA_Normal) : 0u) | (1u << GxVA_Color0) | (0x3Fu << GxVA_TexCoord0));

            if (gpuLit) {
                ApplyDeviceSun();
            }

            Mark("SP:draw", static_cast<uint32_t>(draw.m_start), static_cast<uint32_t>(draw.m_count), static_cast<uint32_t>(draw.m_maxIndex), col);
            wxl::gx::SetVertexDeclRejected(false);
            g_theGxDevicePtr->Draw(&draw, 1);
            Mark("SP:done");

            if (gpuLit) {
                g_theGxDevicePtr->RsSet(GxRs_Lighting, 0); // the rest of the batch's state is popped by the caller
            }

            // The device skips a draw whose vertex declaration D3D9 refused. That is the self test of this layout: nothing was
            // drawn, so switch the single pass off for the session and let the caller draw this batch the per layer way.
            if (wxl::gx::VertexDeclRejected()) {
                wxl::gx::SetVertexDeclRejected(false);
                s_faulted = true;
                s_blendShader = nullptr;
                wxl::Log("[Shader23] the device rejected the single pass vertex layout: single pass switched off, falling back to one pass per layer");
                RestoreFixedFunction();
                return false;
            }

            if (DebugOn() && wxl::LogThrottle("s23.sp.draw", 16, 5000)) {
                wxl::Log("[Shader23] single pass draw: mask=%u lit=%d (%s) indices=%u..+%u vertices=%u..%u", mask, lit ? 1 : 0, gpuLit ? "device lighting" : "colours from the CPU", static_cast<uint32_t>(draw.m_start),
                         static_cast<uint32_t>(draw.m_count), static_cast<uint32_t>(draw.m_minIndex), static_cast<uint32_t>(draw.m_maxIndex));
            }

            return true;
        }

        // Back to the fixed-function state the per layer path expects, after the single pass was abandoned half way.
        void RestoreFixedFunction()
        {
            g_theGxDevicePtr->RsSet(GxRs_Lighting, 0);
            g_theGxDevicePtr->RsSet(GxRs_PixelShader, static_cast<void*>(nullptr));
            g_theGxDevicePtr->RsSet(GxRs_Texture1, static_cast<void*>(nullptr));
            g_theGxDevicePtr->RsSet(GxRs_Texture2, static_cast<void*>(nullptr));
            g_theGxDevicePtr->RsSet(GxRs_Texture3, static_cast<void*>(nullptr));
        }

#ifdef _MSC_VER
        int SinglePassFilter(unsigned long code, EXCEPTION_POINTERS* ep)
        {
            if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_IN_PAGE_ERROR && code != EXCEPTION_ILLEGAL_INSTRUCTION) {
                return EXCEPTION_CONTINUE_SEARCH;
            }

            const EXCEPTION_RECORD* rec = ep->ExceptionRecord;
            wxl::Log("[Shader23] exception 0x%08lX at %p inside the single pass draw (fault address 0x%llX): single pass switched off, falling back to one pass per layer", code,
                     rec->ExceptionAddress, rec->NumberParameters >= 2 ? static_cast<unsigned long long>(rec->ExceptionInformation[1]) : 0ull);
            return EXCEPTION_EXECUTE_HANDLER;
        }
#endif

        bool SinglePassGuardEnabled()
        {
            static const bool enabled = wxl::ini::GetBool("WMO", "Shader23SinglePassGuard", true);
            return enabled;
        }

        bool GuardedSinglePass(GroupData& gd, const CMapObjGroup* group, uint32_t mask, bool lit, bool gpuLit, LitSlot* slot, CGxTex* const* gxTex, CGxShader* blend, CGxBatch& draw)
        {
#ifdef _MSC_VER
            if (SinglePassGuardEnabled()) {
                __try {
                    return DrawSinglePass(gd, group, mask, lit, gpuLit, slot, gxTex, blend, draw);
                } __except (SinglePassFilter(GetExceptionCode(), GetExceptionInformation())) {
                    s_faulted = true;
                    s_blendShader = nullptr;
                    RestoreFixedFunction();
                    return false;
                }
            }
#endif
            return DrawSinglePass(gd, group, mask, lit, gpuLit, slot, gxTex, blend, draw);
        }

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

            if (Validate(*r)) {
                r->ready = true;
                wxl::Log("[Shader23] sidecar loaded: %u material(s), %u group(s)", r->hdr->materialCount, r->hdr->groupCount);
            } else {
                wxl::Log("[Shader23] not a usable version %u sidecar, ignored", S23_VERSION);
                SMemFree(r->file, __FILE__, __LINE__, 0);
                r->file = nullptr;
            }
        }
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

        path.replace(dot, std::string::npos, ".s23");

        SFileImpl* file = nullptr;

        if (!SFileOpenFile(path.c_str(), &file) || !file) {
            return; // no sidecar: an ordinary WMO
        }

        const uint32_t size = SFileGetFileSize(file, nullptr);

        if (size < sizeof(S23Header) || size >= (1u << 30)) {
            SFileCloseFile(file);
            return;
        }

        // The read goes through the async file queue like the root WMO's own (same priority, queued right behind it), and
        // the sidecar is only used once it is validated in the postload callback on the main thread. Until then
        // HasData() is false and the stock draw runs.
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

        for (auto& gd : r.groupData) {
            if (gd) {
                FreeLayerBuffers(*gd, 0, 0);
            }
        }

        for (CTexture*& t : r.textures) {
            if (t) {
                HandleClose(reinterpret_cast<HOBJECT>(t));
                t = nullptr;
            }
        }

        s_roots.erase(it);
    }

    Root* Find(const CMapObj* mapObj)
    {
        if (s_roots.empty()) {
            return nullptr;
        }

        // called once per group render: keeps the clock the layer buffers are stamped with, and every couple of seconds
        // frees the buffers of groups that have not been drawn for a while (out of range / behind walls)
        s_now = OsGetAsyncTimeMs();

        RefreshSweepSettings();

        if (s_vbIdleMs && s_now - s_lastSweep > s_vbSweepMs) {
            s_lastSweep = s_now;

            for (auto& entry : s_roots) {
                for (auto& gd : entry.second->groupData) {
                    if (gd) {
                        FreeLayerBuffers(*gd, s_vbIdleMs, s_now);
                    }
                }
            }
        }

        const auto it = s_roots.find(mapObj);
        return it != s_roots.end() && it->second->ready ? it->second.get() : nullptr;
    }

    bool IsLayered(const CMapObj* mapObj, uint32_t material)
    {
        const Root* root = Find(mapObj);
        return root && material < root->matRecord.size() && root->matRecord[material] >= 0;
    }

    bool HasSidecar(const CMapObj* mapObj)
    {
        return s_roots.find(mapObj) != s_roots.end();
    }

    bool HasData(const CMapObj* mapObj)
    {
        return Find(mapObj) != nullptr;
    }

    void InvalidateColors(const CMapObj* mapObj, const CMapObjGroup* group)
    {
        const auto it = s_roots.find(mapObj);

        if (it == s_roots.end()) {
            return;
        }

        Root& r = *it->second;
        const int32_t groupNumber = GroupNumber(mapObj, group);

        if (groupNumber < 0 || static_cast<size_t>(groupNumber) >= r.groupRecord.size()) {
            return;
        }

        const int32_t record = r.groupRecord[groupNumber];

        if (record < 0 || static_cast<size_t>(record) >= r.groupData.size() || !r.groupData[record]) {
            return;
        }

        GroupData& gd = *r.groupData[record];

        for (auto& perMask : gd.colors) {
            for (std::vector<CImVector>& layer : perMask) {
                layer.clear();
            }
        }

        FreeLayerBuffers(gd, 0, 0);
    }

    bool DrawBatch(Root* root, CMapObj* mapObj, CMapObjGroup* group, const SMOBatch& batch, const SMOMaterial& material, int32_t fogMode)
    {
        if (!root) {
            return false;
        }

        // a material with a blend mode of its own (additive, alpha, ...) keeps the stock draw: the layer blend is opaque
        if (material.m_blendMode != 0) {
            return false;
        }

        Root& r = *root;
        const int32_t matRecord = batch.m_texture < r.matRecord.size() ? r.matRecord[batch.m_texture] : -1;

        if (matRecord < 0) {
            return false;
        }

        const uint32_t mask = r.mats[matRecord].layerMask & 15u;

        if (!mask) {
            return false;
        }

        if (r.cacheGroup != group) {
            const int32_t groupNumber = GroupNumber(mapObj, group);
            r.cacheGroup = group;
            r.cacheRecord = groupNumber >= 0 && static_cast<size_t>(groupNumber) < r.groupRecord.size() ? r.groupRecord[groupNumber] : -1;
        }

        const int32_t grpRecord = r.cacheRecord;

        if (grpRecord < 0) {
            return false;
        }

        // the batch's vertices must all be inside the stored range, and the group's own arrays must cover the stored range
        // (the per-vertex colour / normal arrays are read over all of it)
        const S23Group& stored = r.groups[grpRecord];

        if (!stored.vertexCount || batch.m_vertexStart < stored.firstVertex || static_cast<uint32_t>(batch.m_vertexEnd) >= stored.firstVertex + stored.vertexCount
            || static_cast<int32_t>(stored.firstVertex + stored.vertexCount) > group->m_vertexListCount) {
            return false;
        }

        GroupData& gd = Group(r, static_cast<uint32_t>(grpRecord));

        // every layer texture has to be ready, so a layer never shows up half-way through streaming in
        CGxTex* gxTex[S23_LAYERS] = {};
        bool ready = true;

        for (uint32_t k = 0; k < S23_LAYERS; k++) {
            if (!(mask & (1u << k))) {
                continue;
            }

            CTexture* t = LayerTexture(r, static_cast<uint32_t>(matRecord), k);
            gxTex[k] = t ? TextureGetGxTex(t, 0, nullptr) : nullptr;
            ready = ready && gxTex[k] != nullptr;
        }

        if (!ready) {
            return false;
        }

        GxRsSet(GxRs_Culling, static_cast<int32_t>((material.m_flags & 0x4) == 0));

        g_theGxDevicePtr->RsPush();

        // The stock calls feed shader constants; this draw runs in the fixed-function pipeline.
        g_theGxDevicePtr->RsSet(GxRs_VertexShader, static_cast<void*>(nullptr));
        g_theGxDevicePtr->RsSet(GxRs_PixelShader, static_cast<void*>(nullptr));
        g_theGxDevicePtr->RsSet(GxRs_Lighting, 0);
        g_theGxDevicePtr->RsSet(GxRs_AlphaRef, 0);

        // Outdoor groups (0x8 exterior, 0x40 exterior lit) are drawn the way the stock outdoor path draws them: lit by
        // the day/night sun and ambient (see ComputeLightState), always with the exterior fog and ignoring the "unfogged"
        // flag. A material with the unlit flag (0x1) and every indoor group keep the baked colours only.
        const bool outdoor = (group->m_flags & 0x48) != 0;
        const bool lit = outdoor && !(material.m_flags & 0x1) && group->m_normalList && static_cast<int32_t>(gd.first + gd.count) <= group->m_normalListCount;

        if (outdoor) {
            fogMode = 2;
        }

        int32_t fogOn = 0;

        if ((outdoor || !(material.m_flags & 0x2)) && g_theGxDevicePtr->MasterEnable(GxMasterEnable_Fog)) {
            DayNight::DNInfo* info = DayNight::GetInfo();
            DNFogInfo* fog = (fogMode & 0x2) ? &info->m_fog : &info->m_fogInterior;
            g_theGxDevicePtr->RsSet(GxRs_FogStart, fog->m_start);
            g_theGxDevicePtr->RsSet(GxRs_FogEnd, fog->m_end);
            g_theGxDevicePtr->RsSet(GxRs_FogColor, *reinterpret_cast<const int32_t*>(&fog->m_color));
            fogOn = 1;
        }

        g_theGxDevicePtr->RsSet(GxRs_Fog, fogOn);

        // Stage 0 only: layer texture * vertex colour * 2 (the baked colours are centred on 0x7F), alpha from the vertices.
        g_theGxDevicePtr->RsSet(GxRs_ColorOp0, static_cast<int32_t>(GxTexOp_Mod2x));
        g_theGxDevicePtr->RsSet(GxRs_AlphaOp0, static_cast<int32_t>(GxTexOp_PassThru));
        g_theGxDevicePtr->RsSet(GxRs_TextureShader0, 0);
        g_theGxDevicePtr->RsSet(GxRs_TexGen0, 0);
        g_theGxDevicePtr->RsSet(GxRs_TextureCoord0, 0);
        g_theGxDevicePtr->RsSet(GxRs_Texture1, static_cast<void*>(nullptr));
        g_theGxDevicePtr->RsSet(GxRs_Texture2, static_cast<void*>(nullptr));
        g_theGxDevicePtr->RsSet(GxRs_Texture3, static_cast<void*>(nullptr));

        CGxBatch draw;
        draw.m_primType = GxPrim_Triangles;
        draw.m_start = batch.m_indexStart;
        draw.m_count = batch.m_indexCount;
        draw.m_minIndex = batch.m_vertexStart;
        draw.m_maxIndex = batch.m_vertexEnd;

        // Only the vertices this batch references are streamed (indices stay absolute: the stream is sized for
        // vertexEnd + 1 but only [vertexStart, vertexEnd] is written).
        const uint32_t firstVertex = batch.m_vertexStart;
        const uint32_t rangeCount = static_cast<uint32_t>(batch.m_vertexEnd) - firstVertex + 1;
        bool firstLayer = true;

        // Single pass, outdoor, [WMO] Shader23GpuLighting: the device lights the batch (positions + normals + the static baked colours), so no per
        // orientation colour buffers are built and nothing is refilled when the sun moves. If it cannot be drawn this way the CPU lit path below runs.
        bool drawn = false;
        CGxShader* blend = BlendShader();

        if (blend && lit && GpuLightingEnabled()) {
            Mark("DrawBatch:gpu", mask, gd.first, gd.count, group);
            drawn = GuardedSinglePass(gd, group, mask, true, true, nullptr, gxTex, blend, draw);

            static bool said = false;

            if (drawn && !said) {
                said = true;
                wxl::Log("[Shader23] outdoor WMO sun lighting is done by the device (single pass); [WMO] Shader23GpuLighting=0 goes back to the CPU lit colours");
            }
        }

        // outdoor: lit colours for this placement orientation (rebuilt only when the light changed); only the alpha differs
        // per layer. With no free slot (more orientations than slots in one frame) just this batch is lit and streamed.
        LitSlot* slot = nullptr;

        if (lit && !drawn) {
            LightState ls;
            ComputeLightState(ls);
            const std::vector<CImVector>& baked = LayerColors(gd, group, mask, 0); // the group's baked colours (alpha unused)
            slot = AcquireLitSlot(group, gd, baked, ls);

            if (!slot) {
                const uint32_t end = static_cast<uint32_t>(batch.m_vertexEnd) + 1;

                if (s_lit.size() < end) {
                    s_lit.resize(end);
                }

                LightRange(group, baked, ls, firstVertex, end, s_lit.data());
            }
        }

        // Single pass: one draw for the whole batch, the pixel shader blends the layers. Needs the shader, the batch's
        // geometry stream and a colour stream; otherwise (or with the caps missing) the layer loop below draws it.
        if (!drawn && blend && (!lit || slot)) {
            Mark("DrawBatch", mask, gd.first, gd.count, group);
            drawn = GuardedSinglePass(gd, group, mask, lit, false, slot, gxTex, blend, draw);
        }

        for (uint32_t k = 0; k < S23_LAYERS && !drawn; k++) {
            if (!(mask & (1u << k))) {
                continue;
            }

            GxTexSetWrap(gxTex[k], GxTex_Wrap, GxTex_Wrap); // the layers tile
            g_theGxDevicePtr->RsSet(GxRs_Texture0, gxTex[k]);
            g_theGxDevicePtr->RsSet(GxRs_BlendingMode, static_cast<int32_t>(firstLayer ? GxBlend_Opaque : GxBlend_Alpha));

            // the layer's persistent buffer: no per-frame copy at all (constant colours: indoor group / unlit material; outdoor: the
            // slot's lit colours, refilled only when the light changed)
            CGxBuf* persistent = !lit ? LayerBuffer(gd, group, mask, k) : (slot ? LayerBufferLit(gd, *slot, group, mask, k) : nullptr);

            if (persistent) {
                GxPrimVertexPtr(persistent, GxVBF_PNCT);
            } else {
                const std::vector<CImVector>* colors = &LayerColors(gd, group, mask, k);

                if (lit) {
                    // each draw streams its vertices right away, so the layer's alpha can be written over the shared array
                    std::vector<CImVector>& litColors = slot ? slot->lit : s_lit;

                    for (uint32_t v = firstVertex; v < firstVertex + rangeCount; v++) {
                        litColors[v].a = (*colors)[v].a;
                    }

                    colors = &litColors;
                }

                GxPrimVertexPtrRange(firstVertex, rangeCount, group->m_vertexList, sizeof(C3Vector), group->m_normalList, sizeof(C3Vector), colors->data(), sizeof(CImVector),
                                     gd.uv[k].data(), sizeof(C2Vector), nullptr, 0);
            }

            g_theGxDevicePtr->Draw(&draw, 1);
            firstLayer = false;
        }

        g_theGxDevicePtr->RsPop();

        // the rest of the group's batches read the group's own vertex stream
        group->SetVertexVB();
        return true;
    }
}
