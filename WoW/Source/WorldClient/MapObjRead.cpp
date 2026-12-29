#include <cstdio>
#include "MapObjRead.h"
#include "Engine/Source/Tempest/NTempest.h"
#include "Engine/Source/Tempest/C3Ray.h"
#include "WoW/Common/AaBsp.h"
#include "Engine/Source/Storm/H/storm.h"
#include "Engine/Source/ShaderEffect/ShaderEffect.h"
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_set>
#include <unordered_map>
#include <vector>
#include "Engine/Source/WXL/Log.h"
#include "WoW/Source/WorldClient/Types.h"
#include "WoW/Source/WorldClient/DayNight.h"
#include "Engine/Source/Services/AsyncFile.h"
#include "Engine/Source/BlizzardCore/SFile2-Core.h"
#include "WoW/Source/WorldClient/Map.h"
#include "WoW/Source/WorldClient/MapObj.h"
#include "WoW/Source/WorldClient/MapObjGroup.h"
#include "WoW/Source/WorldClient/MapObjShader23.h"
#include "Engine/Source/WXL/Ini.h"
#include "WoW/Source/WorldClient/WmoRetailInterior.h"

// STATIC: 0x00ADFC4C
TSList<CMapObj, TSGetExplicitLink<CMapObj> > CMapObj::s_asyncLoadQueue = TSExplicitList<CMapObj, offsetof(CMapObj, m_asyncLoadLink)>();

// STATIC: 0x00ADFC58
TSList<CMapObjGroup, TSGetExplicitLink<CMapObjGroup> > CMapObj::s_loadedGroups = TSExplicitList<CMapObjGroup, offsetof(CMapObjGroup, m_asyncLoadLink)>();

// WXL: missing or incompatible WMO files. Load() and CreateDataPointers() read chunks by position and trust their sizes, so
// each file is checked first; a bad one is replaced by a placeholder and named in WXLMissingAssets.log.
namespace {
    const char* const kPlaceholderWmo = "world\\wmo\\Dungeon\\test\\missingwmo.wmo";
    const uint32_t kGroupHeaderEnd = 20 + 68; // MVER chunk, MOGP chunk header, group header

    constexpr uint32_t Token(const char (&t)[5]) {
        return (uint32_t(t[0]) << 24) | (uint32_t(t[1]) << 16) | (uint32_t(t[2]) << 8) | uint32_t(t[3]);
    }

    uint32_t ReadU32(const uint8_t* p) {
        uint32_t v;
        memcpy(&v, p, sizeof(v));
        return v;
    }

    // Steps over the chunk at `offset` if it is the expected one and lies wholly inside the file
    bool NextChunk(const uint8_t* data, uint32_t size, uint32_t& offset, uint32_t token, uint32_t* chunkSize = nullptr) {
        if (offset > size || size - offset < 8 || ReadU32(data + offset) != token) {
            return false;
        }

        const uint32_t length = ReadU32(data + offset + 4);

        if (length > size - offset - 8) {
            return false;
        }

        offset += 8 + length;

        if (chunkSize) {
            *chunkSize = length;
        }

        return true;
    }

    bool HasVersion17(const uint8_t* data, uint32_t size) {
        uint32_t offset = 0;
        uint32_t length = 0;
        return data && NextChunk(data, size, offset, Token("MVER"), &length) && length == 4 && ReadU32(data + 8) == 17;
    }

    // Null when the root can be loaded, else what is wrong with it
    const char* CheckRoot(const uint8_t* data, uint32_t size) {
        if (!HasVersion17(data, size)) {
            return "not a version 17 WMO";
        }

        static const uint32_t order[] = { Token("MOHD"), Token("MOTX"), Token("MOMT"), Token("MOGN"), Token("MOGI"), Token("MOSB"),
                                          Token("MOPV"), Token("MOPT"), Token("MOPR"), Token("MOVV"), Token("MOVB"), Token("MOLT"),
                                          Token("MODS"), Token("MODN"), Token("MODD"), Token("MFOG") };
        uint32_t offset = 12;

        for (uint32_t token : order) {
            uint32_t length = 0;

            if (!NextChunk(data, size, offset, token, &length)) {
                return "root chunk missing, out of order or cut short";
            }

            if ((token == Token("MOHD") && length < 64) || (token == Token("MOSB") && !length)) {
                return "root chunk too small";
            }

            if (token == Token("MOGI") && length / 32 > 512) {
                return "more than 512 groups";
            }
        }

        return nullptr;
    }

    const char* CheckGroup(const uint8_t* data, uint32_t size, uint32_t materials) {
        if (!HasVersion17(data, size) || size < kGroupHeaderEnd || ReadU32(data + 12) != Token("MOGP")) {
            return "not a version 17 WMO group";
        }

        static const uint32_t order[] = { Token("MOPY"), Token("MOVI"), Token("MOVT"), Token("MONR"), Token("MOTV"), Token("MOBA") };
        uint32_t offset = kGroupHeaderEnd;
        uint32_t length = 0;

        for (uint32_t token : order) {
            if (!NextChunk(data, size, offset, token, &length)) {
                return "group chunk missing, out of order or cut short";
            }
        }

        const uint8_t* batches = data + offset - length;

        for (uint32_t i = 0; i < length / 24; i++) {
            if (batches[i * 24 + 23] >= materials) {
                return "batch uses a material its root does not have (root and group files do not match)";
            }
        }

        return nullptr;
    }

    void AppendChunk(std::vector<uint8_t>& out, uint32_t token, const void* data, uint32_t length) {
        const size_t at = out.size();
        out.resize(at + 8 + length, 0);
        memcpy(&out[at], &token, 4);
        memcpy(&out[at + 4], &length, 4);

        if (data && length) {
            memcpy(&out[at + 8], data, length);
        }
    }

    // A root with no groups, for when the game's own placeholder cannot be used either
    std::vector<uint8_t> EmptyRoot() {
        std::vector<uint8_t> out;
        const uint32_t version = 17;
        AppendChunk(out, Token("MVER"), &version, 4);
        AppendChunk(out, Token("MOHD"), nullptr, 64);

        for (uint32_t token : { Token("MOTX"), Token("MOMT"), Token("MOGN"), Token("MOGI") }) {
            AppendChunk(out, token, nullptr, 0);
        }

        AppendChunk(out, Token("MOSB"), nullptr, 4);

        for (uint32_t token : { Token("MOPV"), Token("MOPT"), Token("MOPR"), Token("MOVV"), Token("MOVB"), Token("MOLT"),
                                Token("MODS"), Token("MODN"), Token("MODD"), Token("MFOG") }) {
            AppendChunk(out, token, nullptr, 0);
        }

        return out;
    }

    // A group with no geometry: empty lists and a collision tree of one empty leaf
    std::vector<uint8_t> EmptyGroup(const SMOGroupHeader& header) {
        std::vector<uint8_t> out;
        const uint32_t version = 17;
        AppendChunk(out, Token("MVER"), &version, 4);
        AppendChunk(out, Token("MOGP"), &header, sizeof(header));

        for (uint32_t token : { Token("MOPY"), Token("MOVI"), Token("MOVT"), Token("MONR"), Token("MOTV"), Token("MOBA") }) {
            AppendChunk(out, token, nullptr, 0);
        }

        uint8_t leaf[16] = {};
        leaf[0] = 4;                                // leaf
        leaf[2] = leaf[3] = leaf[4] = leaf[5] = 0xFF; // no children
        AppendChunk(out, Token("MOBN"), leaf, sizeof(leaf));
        AppendChunk(out, Token("MOBR"), nullptr, 0);

        const uint32_t mogpSize = static_cast<uint32_t>(out.size()) - 20;
        memcpy(&out[16], &mogpSize, 4);
        return out;
    }
}

static void FinishLoad(CMapObj* mapObj);

namespace {
    void ReportBadWmo(const char* fileName, const char* reason) {
        static std::unordered_set<std::string> reported;

        if (!reported.insert(fileName).second) {
            return;
        }

        if (FILE* log = fopen("WXLMissingAssets.log", "ab")) {
            fprintf(log, "WMO %s: %s\r\n", fileName, reason);
            fclose(log);
        }

        wxl::Log("[WMO] %s: %s; a placeholder is used", fileName, reason);
    }

    void* CopyToHeap(const std::vector<uint8_t>& bytes) {
        void* buffer = SMemAlloc(static_cast<uint32_t>(bytes.size()), __FILE__, __LINE__, 0);
        memcpy(buffer, bytes.data(), bytes.size());
        return buffer;
    }

    void UseEmptyRoot(CMapObj* mapObj) {
        const std::vector<uint8_t> bytes = EmptyRoot();
        mapObj->m_pWmoData = CopyToHeap(bytes);
        mapObj->m_wmoFileSize = static_cast<uint32_t>(bytes.size());
    }

    // Replaces a root that failed its check: the game's placeholder if it is present and sound, else an empty one
    void ReplaceRoot(CMapObj* mapObj) {
        SMemFree(mapObj->m_pWmoData, __FILE__, __LINE__, 0);
        mapObj->m_pWmoData = nullptr;
        wxl::shader23::Unload(mapObj);
        wxl::retailint::Unload(mapObj);
        SStrCopy(mapObj->m_wmoName, kPlaceholderWmo, STORM_MAX_STR);

        SFileImpl* file = nullptr;

        if (SFileOpenFile(kPlaceholderWmo, &file)) {
            const uint32_t size = SFileGetFileSize(file, nullptr);
            void* buffer = SMemAlloc(size ? size : 1, __FILE__, __LINE__, 0);
            uint32_t read = 0;
            SFileReadFile(file, buffer, size, &read, nullptr, 0);
            SFileCloseFile(file);

            if (!CheckRoot(static_cast<const uint8_t*>(buffer), read)) {
                mapObj->m_pWmoData = buffer;
                mapObj->m_wmoFileSize = read;
                return;
            }

            SMemFree(buffer, __FILE__, __LINE__, 0);
        }

        UseEmptyRoot(mapObj);
    }

    void UseEmptyGroup(CMapObj* mapObj, CMapObjGroup* group, uint32_t index) {
        const SMOGroupInfo& info = mapObj->m_groupInfo[index];

        SMOGroupHeader header;
        memset(&header, 0, sizeof(header));
        header.m_flags = (info.m_flags & (0x8 | 0x40 | 0x2000)) | 0x1; // as the root says: indoors or out; has a tree
        header.m_boundingBox = info.m_boundingBox;
        header.m_groupLiquid = (mapObj->m_header->m_flags & 0x4) ? 0 : 15; // none

        const std::vector<uint8_t> bytes = EmptyGroup(header);
        group->m_filePtr = CopyToHeap(bytes);
        group->m_fileSize = static_cast<uint32_t>(bytes.size());
    }

    // Checks the bytes read for a group, swapping in an empty group when they cannot be parsed
    void CheckGroupData(CMapObjGroup* group) {
        CMapObj* mapObj = group->m_parent;
        const char* problem = CheckGroup(static_cast<const uint8_t*>(group->m_filePtr), group->m_fileSize, mapObj->m_materialsCount);

        if (!problem) {
            return;
        }

        for (uint32_t i = 0; i < static_cast<uint32_t>(mapObj->m_groupInfoCount); i++) {
            if (mapObj->m_mapObjGroupArray[i] != group) {
                continue;
            }

            char fileName[256];
            strcpy(fileName, mapObj->m_wmoName);
            SStrPrintf(strrchr(fileName, '.'), sizeof(fileName), "_%03d", i);
            strcat(fileName, ".wmo");
            ReportBadWmo(fileName, problem);

            SMemFree(group->m_filePtr, __FILE__, __LINE__, 0);
            UseEmptyGroup(mapObj, group, i);
            return;
        }
    }
}

// VERIFY: 477d94a9 manual
// OFFSET: 0x007D72D0
void CMapObj::CreateMaterials() {
    for (uint32_t i = 0; i < static_cast<uint32_t>(this->m_materialsCount); i++) {
        this->m_materialList[i].Textures()[0] = nullptr;
        this->m_materialList[i].Textures()[1] = nullptr;
    }
}

// VERIFY: 12bdf795 manual
// OFFSET: 0x007D7380
void CMapObjGroup::FixColorVertexAlpha() {
    uint32_t firstExterior = this->m_transparencyBatchesCount ? this->m_batchList[this->m_transparencyBatchesCount - 1].m_vertexEnd + 1 : 0;

    for (uint32_t i = 0; i < static_cast<uint32_t>(this->m_colorVertexListSize); i++) {
        CImVector& color = this->m_colorVertexList[i];

        if (i >= firstExterior) {
            uint32_t alpha = color.a;
            uint32_t r = (color.r + ((alpha * color.r) >> 6)) >> 1;
            uint32_t g = (color.g + ((alpha * color.g) >> 6)) >> 1;
            uint32_t b = (color.b + ((alpha * color.b) >> 6)) >> 1;
            color.r = r > 0xFF ? 0xFF : r;
            color.g = g > 0xFF ? 0xFF : g;
            color.b = b > 0xFF ? 0xFF : b;
            color.a = 0xFF;
        } else {
            color.r >>= 1;
            color.g >>= 1;
            color.b >>= 1;
        }
    }
}

// VERIFY: cd3ffadf manual
// OFFSET: 0x007D7470
void CMapObj::Load() {
    SIffChunk* chunk = reinterpret_cast<SIffChunk*>(static_cast<uint8_t*>(this->m_pWmoData) + 12);
    this->m_header = reinterpret_cast<SMOHeader*>(&chunk->m_data);

    chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size);
    this->m_textureNameList = reinterpret_cast<char*>(&chunk->m_data);
    this->m_texturesSize = chunk->m_size;

    chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size);
    this->m_materialList = reinterpret_cast<SMOMaterial*>(&chunk->m_data);
    this->m_materialsCount = chunk->m_size / sizeof(SMOMaterial);

    chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size);
    this->m_groupNameList = reinterpret_cast<char*>(&chunk->m_data);
    this->m_groupNameSize = chunk->m_size;

    chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size);
    this->m_groupInfo = reinterpret_cast<SMOGroupInfo*>(&chunk->m_data);
    this->m_groupInfoCount = chunk->m_size / sizeof(SMOGroupInfo);

    chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size);
    this->m_skybox = reinterpret_cast<char*>(&chunk->m_data);

    if (!this->m_skybox[0]) {
        this->m_skybox = nullptr;
    }

    chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size);

    if (!this->m_skybox) {
        for (uint32_t i = 0; i < static_cast<uint32_t>(this->m_groupInfoCount); i++) {
            this->m_groupInfo[i].m_flags &= ~0x40000;
        }
    }

    this->m_portalVertexList = reinterpret_cast<C3Vector*>(&chunk->m_data);
    this->m_planeVertCount = chunk->m_size / sizeof(C3Vector);

    chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size);
    this->m_portalList = reinterpret_cast<SMOPortal*>(&chunk->m_data);
    this->m_portalsCount = chunk->m_size / sizeof(SMOPortal);

    chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size);

    for (int32_t i = 0; i < this->m_portalsCount; i++) {
        if (std::isnan(static_cast<double>(this->m_portalList[i].m_plane.d))) {
            this->m_portalList[i].m_plane.n.x = 0.0f;
            this->m_portalList[i].m_plane.n.y = 0.0f;
            this->m_portalList[i].m_plane.n.z = 1.0f;
            this->m_portalList[i].m_plane.d = 800000.0f;
        }
    }

    this->m_portalRefList = reinterpret_cast<SMOPortalRef*>(&chunk->m_data);
    this->m_portalRefCount = chunk->m_size / sizeof(SMOPortalRef);

    chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size);
    this->m_visBlockVertList = reinterpret_cast<C3Vector*>(&chunk->m_data);
    this->m_visBlockVertCount = chunk->m_size / sizeof(C3Vector);

    chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size);
    this->m_visBlockList = reinterpret_cast<SMOVisibleBlock*>(&chunk->m_data);
    this->m_visBlockCount = chunk->m_size / sizeof(SMOVisibleBlock);

    chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size);
    this->m_lightList = reinterpret_cast<SMOLight*>(&chunk->m_data);
    this->m_ligtsCount = chunk->m_size / sizeof(SMOLight);

    chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size);
    this->m_doodadSetList = reinterpret_cast<SMODoodadSet*>(&chunk->m_data);
    this->m_doodadSetCount = chunk->m_size / sizeof(SMODoodadSet);

    chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size);
    this->m_doodadNameList = reinterpret_cast<char*>(&chunk->m_data);
    this->m_doodadNameSize = chunk->m_size;

    chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size);
    this->m_doodadDefList = reinterpret_cast<SMODoodadDef*>(&chunk->m_data);
    this->m_doodadDefCount = chunk->m_size / sizeof(SMODoodadDef);

    chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size);
    this->m_fogList = reinterpret_cast<SMOFog*>(&chunk->m_data);
    this->m_fogsCount = chunk->m_size / sizeof(SMOFog);

    uint8_t* end = static_cast<uint8_t*>(this->m_pWmoData) + this->m_wmoFileSize;
    chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size);

    if (reinterpret_cast<uint8_t*>(chunk) < end && chunk->m_token == 0x4D435650) {
        this->m_convexVolumePlanes = reinterpret_cast<C4Plane*>(&chunk->m_data);
        this->m_convexVolumePlaneCount = chunk->m_size / sizeof(C4Plane);
    }
}

// VERIFY: 4e3ee2fd auto
// OFFSET: 0x007D7710
void CMapObj::CreateMaterial(uint8_t texture) {
    SMOMaterial& material = this->m_materialList[texture];

    if (material.Textures()[0]) {
        return;
    }

    const char* texture1 = &this->m_textureNameList[material.m_texture1];
    const char* texture2 = &this->m_textureNameList[material.m_texture2];

    if (!*texture1) {
        char what[400];
        snprintf(what, sizeof(what), "%s, material %u", this->m_wmoName,
                 static_cast<uint32_t>(&material - this->m_materialList));
        WxlReportMissingAsset(what, "material has no texture name");
        texture1 = "createcrappygreentexture.blp";
    }

    if (!CShaderEffect::s_enableShaders) {
        texture2 = "";
    }

    switch (material.m_shader) {
        case 3:
        case 5:
        case 6:
            if (*texture2) {
                break;
            }

            material.m_shader = 4;
            texture2 = nullptr;
            break;

        case 0:
        case 1:
        case 2:
        case 4:
            texture2 = nullptr;
            break;

        default:
            break;
    }

    material.Textures()[0] = CMap::LoadTexture(texture1);

    if (texture2) {
        material.Textures()[1] = CMap::LoadTexture(texture2);
    } else {
        material.Textures()[1] = nullptr;
    }
}

// VERIFY: 03cc8920 manual
// OFFSET: 0x007D78C0
CMapObjGroup* CMapObj::AttenTransVerts(CMapObjGroup* group) {
    group->m_unkLoadedFlag |= 0x2;

    if (!group->m_transparencyBatchesCount) {
        return group;
    }

    uint32_t vertexEnd = group->m_batchList[group->m_transparencyBatchesCount - 1].m_vertexEnd;

    // WXL: the fade below is only right for the two-pass interior/exterior mix. A transition batch that is drawn once
    // (a material with a blend mode, or a shader 23 one) would show the faded colour as full-bright baked light, and the
    // mix weight as its opacity. Those vertices keep their baked colour and are made opaque.
    std::vector<bool> singlePass(vertexEnd + 1, false);

    for (uint32_t b = 0; b < static_cast<uint32_t>(group->m_transparencyBatchesCount); b++) {
        const SMOBatch& batch = group->m_batchList[b];

        if (!wxl::shader23::HasSidecar(this) || wxl::ini::GetBool("WMO", "StockBatches", false)) {
            break;
        }

        if (!this->m_materialList[batch.m_texture].m_blendMode && !wxl::shader23::IsLayered(this, batch.m_texture)) {
            continue;
        }

        for (uint32_t i = batch.m_vertexStart; i <= batch.m_vertexEnd && i <= vertexEnd; i++) {
            singlePass[i] = true;
        }
    }

    // WXL: MOHD flag 0x1: the root asks for no portal fade, so its baked colours and mix weights stay as authored
    if (this->m_header->m_flags & 0x1) {
        for (uint32_t i = 0; i <= vertexEnd; i++) {
            if (singlePass[i]) {
                group->m_colorVertexList[i].a = 0xFF;
            }
        }

        return group;
    }

    for (uint32_t i = 0; i <= vertexEnd; i++) {
        C3Vector& vert = group->m_vertexList[i];
        CImVector& color = group->m_colorVertexList[i];
        float atten = 0.0f;

        if (singlePass[i]) {
            color.a = 0xFF;
            continue;
        }

        if (group->m_portalCount) {
            uint32_t p;

            for (p = 0; p < static_cast<uint32_t>(group->m_portalCount); p++) {
                SMOPortalRef& ref = this->m_portalRefList[p + group->m_portalStart];
                SMOPortal& portal = this->m_portalList[ref.m_portalIndex];
                C3Vector onPlane = vert;
                float side = portal.m_plane.n.z * vert.z + portal.m_plane.n.y * vert.y + portal.m_plane.n.x * vert.x + portal.m_plane.d;

                if (side > 0.001f) {
                    C3Vector end(vert.x - portal.m_plane.n.x, vert.y - portal.m_plane.n.y, vert.z - portal.m_plane.n.z);
                    NTempest::Intersect(C3Ray::FromStartEnd(vert, end, false), portal.m_plane, nullptr, &onPlane, 0.01f);
                } else if (side < -0.001f) {
                    C3Vector end(portal.m_plane.n.x + vert.x, portal.m_plane.n.y + vert.y, portal.m_plane.n.z + vert.z);
                    NTempest::Intersect(C3Ray::FromStartEnd(vert, end, false), portal.m_plane, nullptr, &onPlane, 0.01f);
                }

                C3Vector* portalVerts = &this->m_portalVertexList[portal.m_startVertex];
                float dist;

                if (NTempest::Intersect(onPlane, portalVerts, portal.m_count, portal.m_plane.n.MajorAxis())) {
                    dist = portal.m_plane.n.z * vert.z + portal.m_plane.n.y * vert.y + portal.m_plane.n.x * vert.x + portal.m_plane.d;

                    if (ref.m_side != 1) {
                        dist = dist * -1.0f;
                    }
                } else {
                    dist = NTempest::DistanceFromPolygonEdge(vert, portalVerts, portal.m_count);
                }

                if (this->m_groupInfo[ref.m_groupIndex].m_flags & 0x48) {
                    if (dist < 0.0f) {
                        dist = 0.0f;
                    }

                    float weight = 1.0f - dist * 0.15f;

                    if (weight > 0.001f) {
                        atten = weight + atten;
                    }
                } else if (dist > -1.0f && dist < 1.0f) {
                    atten = 0.0f;
                    break;
                }
            }

            if (p == static_cast<uint32_t>(group->m_portalCount)) {
                if (atten <= 0.001f) {
                    atten = 0.0f;
                } else if (atten > 1.0f) {
                    atten = 1.0f;
                }
            }
        }

        color.r = static_cast<uint8_t>(atten * (127.0f - color.r) + color.r);
        color.g = static_cast<uint8_t>(color.g + (127.0f - color.g) * atten);
        color.b = static_cast<uint8_t>(color.b + (127.0f - color.b) * atten);
        color.a = static_cast<uint8_t>(atten * 255.0f);
    }

    return group;
}

// VERIFY: 5789fe57 manual
// OFFSET: 0x007D7C30
void CMapObjGroup::CreateOptionalDataPointers(SIffChunk* dataChunk) {
    SIffChunk* chunk = dataChunk;
    uint32_t flags = this->m_flags;

    if (flags & 0x200) {
        this->m_lightRefList = reinterpret_cast<uint16_t*>(&chunk->m_data);
        this->m_lightRefListCount = chunk->m_size >> 1;
        chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size);
    }

    if (flags & 0x800) {
        this->m_doodadRefList = reinterpret_cast<uint16_t*>(&chunk->m_data);
        this->m_doodadRefListCount = chunk->m_size >> 1;
        chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size);
    }

    if (flags & 0x1) {
        uint32_t nodeSize = chunk->m_size;
        CAaBspNode* nodes = reinterpret_cast<CAaBspNode*>(&chunk->m_data);
        chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + nodeSize);
        uint32_t faceSize = chunk->m_size;
        uint16_t* faces = reinterpret_cast<uint16_t*>(&chunk->m_data);
        chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + faceSize);
        this->m_cAaBspNodePtr1.Set(nodes, nodeSize >> 4, faces, faceSize >> 1, this->m_bbox);
    }

    if (this->m_flags & 0x400) {
        for (uint32_t i = 0; i < 4; i++) {
            chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size);
        }
    }

    if (this->m_flags & 0x4) {
        CMapObj* parent = this->m_parent;
        this->m_colorVertexList = reinterpret_cast<CImVector*>(&chunk->m_data);
        this->m_colorVertexListSize = chunk->m_size >> 2;
        chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size);

        if (!(parent->m_header->m_flags & 0x8)) {
            this->FixColorVertexAlpha();
        }
    }

    if (this->m_flags & 0x1000) {
        uint32_t* header = reinterpret_cast<uint32_t*>(&chunk->m_data);
        this->m_liquidVerts.x = header[0];
        this->m_liquidVerts.y = header[1];
        this->m_liquidTiles.x = header[2];
        this->m_liquidTiles.y = header[3];
        this->m_liquidCorner = *reinterpret_cast<C3Vector*>(&header[4]);

        uint16_t materialId = *reinterpret_cast<uint16_t*>(&header[7]);
        uint8_t* data = reinterpret_cast<uint8_t*>(&header[7]) + 2;
        this->m_liquidVertexList = reinterpret_cast<SMOLiquidVert*>(data);
        data += 8 * this->m_liquidVerts.x * this->m_liquidVerts.y;
        this->m_liquidTileList = reinterpret_cast<SMOLTile*>(data);
        data += this->m_liquidTiles.x * this->m_liquidTiles.y;
        chunk = reinterpret_cast<SIffChunk*>(data);
        this->m_liquidMaterialId = materialId;

        if (!this->m_liquidType) {
            this->m_liquidType = this->GetLiquidType(this->FindLiquidType());
        }

        CMapObjGroup::AllocVertArray(&this->m_liquidVertArray, this->m_liquidVerts.x * this->m_liquidVerts.y);
        this->GenLiquidVerts();
    }

    if (this->m_flags & 0x20000) {
        this->m_stripIndices = reinterpret_cast<uint16_t*>(&chunk->m_data);
        this->m_stripIndexCount = chunk->m_size >> 1;
        chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size + 8);
        this->m_stripBatches = reinterpret_cast<uint8_t*>(chunk);

        if (CMap::s_enableTriangleStrips) {
            for (uint32_t i = 0; i < static_cast<uint32_t>(this->m_batchListCount); i++) {
                this->m_batchList[i].m_indexStart = *reinterpret_cast<uint32_t*>(&this->m_stripBatches[8 * i]);
                this->m_batchList[i].m_indexCount = *reinterpret_cast<uint16_t*>(&this->m_stripBatches[8 * i + 4]);
            }
        }
    }

    flags = this->m_flags;

    if (flags & 0x2000000) {
        this->m_textureVertexList2 = reinterpret_cast<C2Vector*>(&chunk->m_data);
        this->m_textureVertexList2Count = chunk->m_size >> 3;
        chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size);
    }

    if (flags & 0x1000000) {
        this->m_colorVertexListExtra = reinterpret_cast<CImVector*>(&chunk->m_data);
        this->m_colorVertexListExtraSize = chunk->m_size >> 2;
    }
}

namespace {
    // WXL: the per vertex lists of a group are read by index up to the vertex count (the vertex buffer builders, the primitive pointers). A group whose
    // normal, texture coordinate or colour list is shorter than its vertex list (a file cut short, or chunks the fixed reading order does not expect) made
    // them read past the end of the file buffer: an access violation. The missing entries are padded here instead (zero texture coordinates, an up normal,
    // the neutral colour) and the group is named in the log, so the bad file can be found. The copies live here until the group is cleared.
    struct GroupPadding {
        std::vector<C3Vector> normals;
        std::vector<C2Vector> uvs;
        std::vector<uint32_t> colors;
        std::vector<uint32_t> colorsExtra;
    };

    std::unordered_map<const CMapObjGroup*, GroupPadding> s_groupPadding;
}

namespace wxl {
    void ReleaseGroupPadding(const CMapObjGroup* group) {
        if (!s_groupPadding.empty()) {
            s_groupPadding.erase(group);
        }
    }
}

// VERIFY: 182a9a50 manual
// OFFSET: 0x007D7F50
void CMapObjGroup::CreateDataPointers(SIffChunk* dataChunk) {
    SIffChunk* chunk = dataChunk;
    this->m_polyList = reinterpret_cast<SMOPoly*>(&chunk->m_data);
    this->m_polyListSize = chunk->m_size >> 1;

    chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size);
    this->m_indices = reinterpret_cast<uint16_t*>(&chunk->m_data);
    this->m_indicesCount = chunk->m_size >> 1;

    chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size);
    this->m_vertexList = reinterpret_cast<C3Vector*>(&chunk->m_data);
    this->m_vertexListCount = chunk->m_size / sizeof(C3Vector);

    chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size);
    this->m_normalList = reinterpret_cast<C3Vector*>(&chunk->m_data);
    this->m_normalListCount = chunk->m_size / sizeof(C3Vector);

    chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size);
    this->m_textureVertexList = reinterpret_cast<C2Vector*>(&chunk->m_data);
    this->m_textureVertexListCount = chunk->m_size >> 3;

    chunk = reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size);
    this->m_batchList = reinterpret_cast<SMOBatch*>(&chunk->m_data);
    this->m_batchListCount = chunk->m_size / sizeof(SMOBatch);

    this->CreateOptionalDataPointers(reinterpret_cast<SIffChunk*>(reinterpret_cast<uint8_t*>(&chunk->m_data) + chunk->m_size));

    // WXL: lists shorter than the vertex list are padded (see GroupPadding)
    const int32_t vertices = this->m_vertexListCount;

    if (vertices > 0 && (this->m_normalListCount < vertices || this->m_textureVertexListCount < vertices ||
                         (this->m_colorVertexList && this->m_colorVertexListSize < vertices) ||
                         (this->m_textureVertexList2 && this->m_textureVertexList2Count < vertices) ||
                         (this->m_colorVertexListExtra && this->m_colorVertexListExtraSize < vertices))) {
        const char* wmo = this->m_parent ? this->m_parent->m_wmoName : "?";
        wxl::Log("[WMO] %s group '%s': %d vertices but %d normals, %d texture coordinates (%d second set), %d colours (%d second set): file cut short or malformed; the missing entries are padded",
                 wmo, this->m_groupName ? this->m_groupName : "?", vertices, this->m_normalListCount, this->m_textureVertexListCount, this->m_textureVertexList2Count,
                 this->m_colorVertexListSize, this->m_colorVertexListExtraSize);

        GroupPadding& pad = s_groupPadding[this];
        const size_t n = static_cast<size_t>(vertices);

        if (this->m_normalListCount < vertices) {
            pad.normals.assign(n, C3Vector(0.0f, 0.0f, 1.0f));

            for (int32_t i = 0; i < this->m_normalListCount && this->m_normalList; i++) {
                pad.normals[i] = this->m_normalList[i];
            }

            this->m_normalList = pad.normals.data();
            this->m_normalListCount = vertices;
        }

        if (this->m_textureVertexListCount < vertices) {
            pad.uvs.assign(n, C2Vector(0.0f, 0.0f));

            for (int32_t i = 0; i < this->m_textureVertexListCount && this->m_textureVertexList; i++) {
                pad.uvs[i] = this->m_textureVertexList[i];
            }

            this->m_textureVertexList = pad.uvs.data();
            this->m_textureVertexListCount = vertices;
        }

        if (this->m_textureVertexList2 && this->m_textureVertexList2Count < vertices) {
            // a second set that is cut short is dropped: the builders draw a missing second set as zero coordinates
            this->m_textureVertexList2 = nullptr;
            this->m_textureVertexList2Count = 0;
        }

        if (this->m_colorVertexList && this->m_colorVertexListSize < vertices) {
            pad.colors.assign(n, 0xFF7F7F7Fu);

            for (int32_t i = 0; i < this->m_colorVertexListSize; i++) {
                pad.colors[i] = reinterpret_cast<const uint32_t*>(this->m_colorVertexList)[i];
            }

            this->m_colorVertexList = reinterpret_cast<CImVector*>(pad.colors.data());
            this->m_colorVertexListSize = vertices;
        }

        if (this->m_colorVertexListExtra && this->m_colorVertexListExtraSize < vertices) {
            pad.colorsExtra.assign(n, 0xFF7F7F7Fu);

            for (int32_t i = 0; i < this->m_colorVertexListExtraSize; i++) {
                pad.colorsExtra[i] = reinterpret_cast<const uint32_t*>(this->m_colorVertexListExtra)[i];
            }

            this->m_colorVertexListExtra = reinterpret_cast<CImVector*>(pad.colorsExtra.data());
            this->m_colorVertexListExtraSize = vertices;
        }
    }
}

// VERIFY: aea1ef5e manual
// OFFSET: 0x007D8050
void CMapObj::PostloadCallback(void* arg) {
    CMapObj* mapObj = static_cast<CMapObj*>(arg);

    AsyncFileReadDestroyObject(mapObj->m_asyncObject);
    mapObj->m_asyncObject = nullptr;
    mapObj->m_asyncLoadLink.Unlink();

    if (const char* problem = CheckRoot(static_cast<const uint8_t*>(mapObj->m_pWmoData), mapObj->m_wmoFileSize)) {
        ReportBadWmo(mapObj->m_wmoName, problem);
        ReplaceRoot(mapObj);
    }

    FinishLoad(mapObj);
}

// WXL: the rest of PostloadCallback, also used for a placeholder that needs no read
static void FinishLoad(CMapObj* mapObj) {
    mapObj->Load();
    mapObj->CreateMaterials();
    mapObj->m_argbColor = *reinterpret_cast<CImVector*>(&mapObj->m_header->m_ambColor);
    mapObj->m_bbox = mapObj->m_header->m_boundingBox;
    mapObj->m_mapObjGroupCount = mapObj->m_groupInfoCount;

    for (uint32_t i = 0; i < static_cast<uint32_t>(mapObj->m_groupInfoCount); i++) {
        mapObj->m_mapObjGroupArray[i] = CMap::AllocMapObjGroup();
    }

    mapObj->m_isGroupLoaded = 1;
}

// VERIFY: 737e6a62 manual
// OFFSET: 0x007D80C0
bool CMapObj::Read(char* fileName) {
    SStrCopy(this->m_wmoName, fileName, STORM_MAX_STR);

    SFileImpl* file = nullptr;

    // WXL: a missing file is not fatal
    if (!SFileOpenFile(fileName, &file)) {
        ReportBadWmo(fileName, "file not found");
        SStrCopy(this->m_wmoName, kPlaceholderWmo, STORM_MAX_STR);

        if (!SFileOpenFile(kPlaceholderWmo, &file)) {
            UseEmptyRoot(this);
            FinishLoad(this);
            return true;
        }
    }

    this->m_wmoFileSize = SFileGetFileSize(file, nullptr);
    this->m_pWmoData = SMemAlloc(this->m_wmoFileSize, __FILE__, __LINE__, 0);

    this->m_asyncObject = AsyncFileReadAllocObject();
    this->m_asyncObject->m_file = file;
    this->m_asyncObject->m_userArg = this;
    this->m_asyncObject->m_buffer = this->m_pWmoData;
    this->m_asyncObject->m_size = this->m_wmoFileSize;
    this->m_asyncObject->m_userPostloadCallback = reinterpret_cast<void*>(CMapObj::PostloadCallback);
    this->m_asyncObject->m_priority = 124;
    AsyncFileReadObject(this->m_asyncObject, 0);

    CMapObj::s_asyncLoadQueue.LinkToTail(this);

    // WXL: "<root>.s23" beside the root WMO carries the layers, UV sets and weights of its shader 23 materials
    wxl::shader23::Load(this, this->m_wmoName);

    // WXL: "<root>.wlx" beside the root WMO carries the retail lighting data of its interiors (WmoRetailInterior.h)
    wxl::retailint::Load(this, this->m_wmoName);

    return true;
}

// VERIFY: a3a005c2 manual
// OFFSET: 0x007D81C0
void CMapObjGroup::HandleAntiportal() {
    for (uint32_t i = 0; i < static_cast<uint32_t>(this->m_polyListSize); i++) {
        C3Vector* verts[3];
        verts[0] = &this->m_vertexList[this->m_indices[3 * i]];
        verts[1] = &this->m_vertexList[this->m_indices[3 * i + 1]];
        verts[2] = &this->m_vertexList[this->m_indices[3 * i + 2]];

        float height = (verts[1]->z + verts[2]->z + verts[0]->z) * 0.33333334f;
        uint32_t above[3];
        uint32_t count = 0;

        if (height < verts[0]->z) {
            above[count++] = 0;
        }

        if (height < verts[1]->z) {
            above[count++] = 1;
        }

        if (height < verts[2]->z) {
            above[count++] = 2;
        }

        if (count >= 2) {
            CMapObjOccluder* occluder = CMapObj::AllocOccluder();
            occluder->m_start = *verts[above[0]];
            occluder->m_end = *verts[above[1]];
            this->m_occluderList.LinkToTail(occluder);
        }
    }

    this->m_extBatchCount = 0;
    this->m_intBatchCount = 0;
}

// VERIFY: 579978be manual
// OFFSET: 0x007D82E0
void CMapObjGroup::Create() {
    SMOGroupHeader* header = reinterpret_cast<SMOGroupHeader*>(static_cast<uint8_t*>(this->m_filePtr) + 20);
    this->m_parent->m_mapObjGroupList.LinkToTail(this);

    CMapObj* parent = this->m_parent;
    this->m_groupName = &parent->m_groupNameList[header->m_groupName];
    this->m_flags = header->m_flags;

    if (!parent->m_skybox) {
        this->m_flags &= ~0x40000;
    }

    this->m_bbox = header->m_boundingBox;
    this->m_portalStart = header->m_portalStart;
    this->m_portalCount = header->m_portalCount;
    this->m_transparencyBatchesCount = header->m_transBatchCount;
    this->m_intBatchCount = header->m_intBatchCount;
    this->m_extBatchCount = header->m_extBatchCount;
    memcpy(this->m_fogs, header->m_fogIds, sizeof(this->m_fogs));
    this->m_wmoGroupId = header->m_uniqueID;

    if (parent->m_header->m_flags & 0x4) {
        this->m_liquidType = this->GetLiquidType(header->m_groupLiquid);
    } else {
        this->m_liquidType = this->GetLiquidType(header->m_groupLiquid == 15 ? 0 : header->m_groupLiquid + 1);
    }

    this->CreateDataPointers(reinterpret_cast<SIffChunk*>(header + 1));

    CMapObj* mapObj = this->m_parent;

    for (uint32_t i = 0; i < static_cast<uint32_t>(this->m_batchListCount); i++) {
        mapObj->CreateMaterial(this->m_batchList[i].m_texture);
    }

    // WXL: 0x10000 = the retail interior bake of the previous load of this group no longer applies to the fresh colours
    this->m_unkLoadedFlag = (this->m_unkLoadedFlag & ~(0x2u | 0x10000u)) | 0x1;

    if (mapObj->m_header->m_flags & 0x1) {
        this->m_unkLoadedFlag |= 0x2;
    }

    if (!SStrCmp(this->m_groupName, "antiportal", STORM_MAX_STR)) {
        this->HandleAntiportal();
    }

    this->m_unkLoadedFlag |= 0x4;

    uint32_t batchCount = this->m_batchListCount;

    if (!batchCount) {
        return;
    }

    this->m_indexMin = 0xFFFFFFFF;
    this->m_indexMax = 0;
    this->m_vertexMin = 0xFFFF;
    this->m_vertexMax = 0;

    for (uint32_t i = 0; i < batchCount; i++) {
        SMOBatch& batch = this->m_batchList[i];

        if (mapObj->m_materialList[batch.m_texture].m_blendMode) {
            this->m_unkLoadedFlag &= ~0x4;
            break;
        }

        uint32_t indexEnd = batch.m_indexCount + batch.m_indexStart - 1;

        if (this->m_vertexMax < batch.m_vertexEnd) {
            this->m_vertexMax = batch.m_vertexEnd;
        }

        if (this->m_vertexMin > batch.m_vertexStart) {
            this->m_vertexMin = batch.m_vertexStart;
        }

        if (this->m_indexMin > batch.m_indexStart) {
            this->m_indexMin = batch.m_indexStart;
        }

        if (this->m_indexMax < indexEnd) {
            this->m_indexMax = indexEnd;
        }
    }

    for (uint32_t i = 0; i < batchCount; i++) {
        if (mapObj->m_materialList[this->m_batchList[i].m_texture].m_shader == 6) {
            this->m_unkLoadedFlag |= 0x8;
            return;
        }
    }
}

// VERIFY: 2026a068 auto
// OFFSET: 0x007D8570
void CMapObjGroup::AsyncPostloadCallback(void* arg) {
    CMapObjGroup* group = static_cast<CMapObjGroup*>(arg);
    AsyncFileReadDestroyObject(group->m_asyncObjPtr);
    group->m_asyncObjPtr = nullptr;
    group->m_asyncLoadLink.Unlink();
    CheckGroupData(group);
    group->Create();
}

// VERIFY: 1fdd96d9 manual
// OFFSET: 0x007D85E0
void CMapObj::ReadGroup(uint32_t index, bool preLoad) {
    CMapObjGroup* group = this->m_mapObjGroupArray[index];

    char fileName[256];
    strcpy(fileName, this->m_wmoName);
    SStrPrintf(strrchr(fileName, '.'), sizeof(fileName), "_%03d", index);
    strcat(fileName, ".wmo");

    SFileImpl* file = nullptr;
    group->m_parent = this;

    // WXL: a missing group file is not fatal
    if (!SFileOpenFile(fileName, &file)) {
        ReportBadWmo(fileName, "file not found");
        UseEmptyGroup(this, group, index);
        group->Create();
        return;
    }

    group->m_fileSize = SFileGetFileSize(file, nullptr);
    group->m_filePtr = SMemAlloc(group->m_fileSize, __FILE__, __LINE__, 0);
    group->m_parent = this;

    if (preLoad) {
        CMap::SafeRead(fileName, file, group->m_filePtr, group->m_fileSize);
        CheckGroupData(group);
        group->Create();
        SFileCloseFile(file);
        return;
    }

    CAsyncObject* object = AsyncFileReadAllocObject();
    object->m_file = file;
    object->m_buffer = group->m_filePtr;
    object->m_size = group->m_fileSize;
    object->m_userArg = group;
    object->m_userPostloadCallback = reinterpret_cast<void*>(CMapObjGroup::AsyncPostloadCallback);
    group->m_asyncObjPtr = object;
    AsyncFileReadObject(object, 0);

    CMapObj::s_loadedGroups.LinkToTail(group);
}
