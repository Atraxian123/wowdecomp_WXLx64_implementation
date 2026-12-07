// See TerrainSidecar.h.
#include "WoW/Source/WorldClient/TerrainSidecar.h"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "Engine/Source/Base/Handle.h"
#include "Engine/Source/BlizzardCore/SFile2-Core.h"
#include "Engine/Source/Gx/CGxDevice/CGxDevice.h"
#include "Engine/Source/Gx/CGxDevice/CGxShader.h"
#include "Engine/Source/Gx/Gx.h"
#include "Engine/Source/Services/AsyncFile.h"
#include "Engine/Source/Services/Texture.h"
#include "Engine/Source/Tempest/C44Matrix.h"
#include "Engine/Source/Tempest/CImVector.h"
#include "Engine/Source/WXL/Ini.h"
#include "Engine/Source/WXL/Log.h"
#include "WoW/Source/WorldClient/AdxFile.h"
#include "Engine/Source/Model2/M2Light.h"
#include "WoW/Source/WorldClient/DayNight.h"
#include "WoW/Source/WorldClient/DayNight__DNInfo.h"
#include "WoW/Source/WorldClient/MapLight.h"
#include "WoW/Source/WorldClient/Map.h"
#include "WoW/Source/WorldClient/MapArea.h"
#include "WoW/Source/WorldClient/MapChunk.h"
#include "WoW/Source/WorldClient/MapRenderChunk.h"
#include "WoW/Source/WorldClient/Types.h"
#include "WoW/Source/WorldClient/World.h"

namespace
{
    // ---- settings ----------------------------------------------------------------------------------------------
    struct Config
    {
        bool enabled = false;
        int  maxExtraLayers = 12;
        bool debugMissingTextures = false;
        bool debugTintExtra = false;
        bool specularNameFix = true;
        bool additiveBlend = true;
        bool wmoScale = true;
    };

    const Config& Cfg()
    {
        static uint32_t seen = ~0u;
        static Config cfg;
        if (wxl::ini::Generation() != seen)
        {
            seen = wxl::ini::Generation();
            cfg.enabled = wxl::ini::GetBool("TerrainSidecar", "Enabled", false);
            cfg.maxExtraLayers = std::clamp(wxl::ini::GetInt("TerrainSidecar", "MaxExtraLayers", 12), 1, 12);
            cfg.debugMissingTextures = wxl::ini::GetBool("TerrainSidecar", "DebugMissingTextures", false);
            cfg.debugTintExtra = wxl::ini::GetBool("TerrainSidecar", "DebugTintExtra", false);
            cfg.specularNameFix = wxl::ini::GetBool("TerrainSidecar", "SpecularNameFix", true);
            cfg.additiveBlend = wxl::ini::GetBool("TerrainSidecar", "AdditiveBlend", true);
            cfg.wmoScale = wxl::ini::GetBool("TerrainSidecar", "WMOScale", true);
        }
        return cfg;
    }

    // ---- per-tile state ----------------------------------------------------------------------------------------
    constexpr uint32_t kLayersPerGroup = 3;       // R, G, B of a blend texture (A is the shadow)
    constexpr uint32_t kMaxGroups = 4;            // MaxExtraLayers / 3

    // One blend texture: up to three extra layers.
    struct Group
    {
        CTexture*             texture = nullptr;
        std::vector<uint32_t> pixels;             // ARGB8888, what the texture latches from
        uint32_t              width = 0;          // 64, or 32 for the half size mip the engine uses far away
        bool                  shadowed = false;   // the shadow map was in the pixels
        uint32_t              count = 0;
        uint32_t              extra[kLayersPerGroup] = {};   // index into ChunkExtra::layers (layer k + 1 is layers[k])
    };

    // One non-base layer (1..total-1) of a chunk. Layers the converted ADT carries (index < native) are drawn by the engine;
    // the others are drawn by this module. All of them take part in the blend conversion.
    struct ExtraLayer
    {
        uint32_t             sidecarIndex = 0;    // index of the layer in the chunk's CLAY list
        uint32_t             textureId = 0;
        uint32_t             flags = 0;           // MCLY flags
        bool                 hasAlpha = false;    // the sidecar has an alpha map for it
        bool                 drawable = false;    // an extra layer this module draws (texture known, alpha present, within the cap)
        std::vector<uint8_t> alpha;               // 64 x 64, chain alpha at 8 bit (see Prepare)
    };

    struct ChunkExtra
    {
        bool                              valid = false;      // the module handles this chunk
        bool                              drawn = false;      // the extra pass has run for this chunk at least once
        bool                              swapped = false;    // the stock draw has used the converted blend texture at least once
        bool                              prepared = false;   // alpha decoded, converted, groups laid out
        uint32_t                          native = 0;         // layers in the converted ADT
        std::vector<ExtraLayer>           layers;             // layers 1 .. total-1, layers[k] is layer k + 1
        std::unique_ptr<Group>            nativeGroup;        // blend texture for the engine's own draw (layers 1 .. native-1)
        std::vector<std::unique_ptr<Group>> groups;           // blend textures of the extra layers, three per texture
    };

    // Unknown -> (file missing) Absent | (read queued on the engine's async file thread) Loading -> Ready | Bad
    enum class FileState { Unknown, Absent, Loading, Ready, Bad };

    struct AreaState;

    // One queued read of a .adx. The buffer is read by the async file thread, so it must outlive a cancelled request.
    struct LoadRequest
    {
        CMapArea*            area = nullptr;
        CAsyncObject*        object = nullptr;
        std::vector<uint8_t> data;
    };

    struct AreaState
    {
        std::string                        adxPath;
        FileState                          file = FileState::Unknown;
        std::unique_ptr<wxl::adx::TileData> tile;
        LoadRequest*                       request = nullptr;   // while file == Loading
        std::unordered_set<uint32_t>       reported;            // DebugMissingTextures: texture ids already logged
        bool                               tableChecked = false;  // DebugMissingTextures: MTEX / TEXS checked
        std::chrono::steady_clock::time_point nextPoll{};         // DebugMissingTextures: next "still loading?" scan
        std::vector<std::chrono::steady_clock::time_point> firstSeen; // per MTEX texture: when its CTexture was first seen
        uint32_t                           statBuilt = 0;         // DebugMissingTextures: summary counters
        uint32_t                           statExtraChunks = 0;
        uint32_t                           statExtraLayers = 0;
        uint32_t                           statDrawnChunks = 0;
        uint32_t                           statSwapped = 0;       // chunks whose stock draw used the converted blend texture
        std::vector<uint32_t>              nativeUse;             // per MTEX texture: layers of the converted ADT that use it
        std::vector<uint32_t>              extraUse;              // per MTEX texture: extra (sidecar only) layers that use it
        bool                               dumped = false;        // the full texture listing has been written
        std::chrono::steady_clock::time_point firstRender{};      // first time the tile was seen by the render pass
        std::unique_ptr<ChunkExtra>        chunks[wxl::adx::kChunksPerTile];
        bool                               built[wxl::adx::kChunksPerTile] = {};
    };

    std::unordered_map<CMapArea*, std::unique_ptr<AreaState>> g_areas;

    // The texture animation rates of the engine's own multipass code (MapRenderChunk.cpp).
    const float kTexAnimRate[8] = { 64.0f, 48.0f, 32.0f, 16.0f, 8.0f, 4.0f, 2.0f, 1.0f };

    // Pixel shader constant 0 selects which blend texture channel is the layer's alpha: R, G, B for layers 1, 2, 3.
    const float kChannel[3][4] = { { 1.0f, 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f, 0.0f } };

    // One entry cache: every chunk of a tile asks for the same area many times per frame. Reset when that area is purged.
    CMapArea*  g_lastKey = nullptr;
    AreaState* g_lastValue = nullptr;

    AreaState* FindArea(CMapArea* area)
    {
        if (area && area == g_lastKey && g_lastValue) return g_lastValue;
        auto it = g_areas.find(area);
        if (it == g_areas.end()) return nullptr;
        g_lastKey = area;
        g_lastValue = it->second.get();
        return g_lastValue;
    }

    CMapArea* AreaOf(CMapChunk* chunk)
    {
        auto* link = chunk->m_parentLinkList.Head();
        return link ? static_cast<CMapArea*>(link->m_ref) : nullptr;
    }

    void FreeGroup(Group& g)
    {
        if (g.texture)
        {
            HandleClose(reinterpret_cast<HOBJECT>(g.texture));
            g.texture = nullptr;
        }
    }

    void FreeChunk(ChunkExtra& c)
    {
        if (c.nativeGroup) FreeGroup(*c.nativeGroup);
        c.nativeGroup.reset();
        for (auto& g : c.groups) FreeGroup(*g);
        c.groups.clear();
        c.prepared = false;
    }

    // ---- debug: missing textures -------------------------------------------------------------------------------
    // Every message is logged once per tile and texture id. Only active with DebugMissingTextures=1.
    bool DebugOn() { return Cfg().enabled && Cfg().debugMissingTextures; }

    bool ReportOnce(AreaState& st, uint32_t textureId, uint32_t kind)
    {
        return st.reported.insert(textureId * 8u + kind).second;
    }

    bool FileExists(const char* name)
    {
        SFileImpl* f = nullptr;
        if (!name || !*name || !SFileOpenFile(name, &f) || !f) return false;
        SFileCloseFile(f);
        return true;
    }

    bool EndsWithSpecularSuffix(const char* name)
    {
        const size_t n = name ? std::strlen(name) : 0;
        if (n < 6) return false;
        const char* tail = name + n - 6;
        const char* want = "_s.blp";
        for (int i = 0; i < 6; ++i)
            if (std::tolower(uint8_t(tail[i])) != want[i]) return false;
        return true;
    }

    // "foo.blp" -> "foo_s.blp", what CMapArea::LoadTerrainTexture asks for when specular terrain is on.
    std::string SpecularVariantName(const char* name)
    {
        std::string r = name ? name : "";
        const size_t dot = r.find_last_of('.');
        if (dot != std::string::npos) r.replace(dot, std::string::npos, "_s.blp");
        return r;
    }

    std::string Normalized(const char* s)
    {
        std::string r = s ? s : "";
        for (char& c : r)
        {
            if (c == '/') c = '\\';
            c = char(std::tolower(uint8_t(c)));
        }
        return r;
    }

    // When the tile's sidecar arrives: textures the sidecar itself cannot name, and how it agrees with the ADT's MTEX.
    void DebugCheckTable(AreaState& st, CMapArea* area)
    {
        const auto& textures = st.tile->Textures();
        const uint32_t mtex = area->m_textures.m_data ? area->m_textures.Count() : 0;
        wxl::LogCat("TERRAIN", "%s [debug] TEXS has %zu textures, the ADT's MTEX has %u", st.adxPath.c_str(), textures.size(), mtex);

        // Every texture the tile names, whichever layer uses it: this is what the green placeholder comes from.
        uint32_t missing = 0;
        for (uint32_t i = 0; i < mtex; ++i)
        {
            const char* name = area->m_textures.m_data[i].m_textureName;
            if (!name || !*name)
            {
                ++missing;
                wxl::LogCat("TERRAIN", "%s [debug] MTEX texture %u has an empty name", st.adxPath.c_str(), i);
            }
            else if (!FileExists(name))
            {
                ++missing;
                ReportOnce(st, i, 2);   // so the render pass does not repeat it
                wxl::LogCat("TERRAIN", "%s [debug] MTEX texture %u '%s' is not in any archive or data folder: the engine draws its placeholder",
                            st.adxPath.c_str(), i, name);
            }
        }
        wxl::LogCat("TERRAIN", "%s [debug] %u of %u MTEX textures are missing", st.adxPath.c_str(), missing, mtex);
        for (uint32_t i = 0; i < textures.size(); ++i)
        {
            const wxl::adx::Texture& t = textures[i];
            if (t.path.empty() && t.fileDataId != 0)
                wxl::LogCat("TERRAIN", "%s [debug] texture %u: FileDataID %u is not in the listfile (no path)", st.adxPath.c_str(), i, t.fileDataId);
            if (t.path.empty() && t.fileDataId == 0)
                wxl::LogCat("TERRAIN", "%s [debug] texture %u: no FileDataID and no path", st.adxPath.c_str(), i);
            if (!t.heightPath.empty() && !FileExists(t.heightPath.c_str()))
                wxl::LogCat("TERRAIN", "%s [debug] texture %u: height texture '%s' is not in any archive or data folder (not used yet)", st.adxPath.c_str(), i, t.heightPath.c_str());
            if (t.heightPath.empty() && t.heightFileDataId != 0)
                wxl::LogCat("TERRAIN", "%s [debug] texture %u: height texture FileDataID %u is not in the listfile (no path); height blending is not applied anyway",
                            st.adxPath.c_str(), i, t.heightFileDataId);
            if (i < mtex && !t.path.empty())
            {
                const char* adtName = area->m_textures.m_data[i].m_textureName;
                if (Normalized(adtName) != Normalized(t.path.c_str()))
                    wxl::LogCat("TERRAIN", "%s [debug] texture %u: the ADT's MTEX says '%s' but the sidecar says '%s'", st.adxPath.c_str(), i, adtName ? adtName : "(null)", t.path.c_str());
            }
        }
    }

    // Mean colour of a DXT texture, from its smallest mip (one 4x4 block, already the average of the whole image).
    // Reads 16 bytes at the given offset. Returns false for anything it cannot decode. rgb = 0xRRGGBB.
    bool DxtMeanColor(SFileImpl* f, uint32_t offset, uint32_t size, bool dxt1, uint32_t* rgb)
    {
        const uint32_t blockSize = dxt1 ? 8 : 16;
        if (size < blockSize) return false;
        if (SFile::SetFilePointer(f, int32_t(offset), nullptr, 0) == -1) return false;   // method 0 = from the start
        uint8_t block[16] = {};
        if (!SFileReadFile(f, block, blockSize, nullptr, nullptr, 0)) return false;

        const uint8_t* c = block + (dxt1 ? 0 : 8);   // DXT3 / DXT5: 8 bytes of alpha first
        const uint32_t c0 = c[0] | (c[1] << 8), c1 = c[2] | (c[3] << 8);
        auto expand = [](uint32_t v, uint32_t out[3]) {
            out[0] = ((v >> 11) & 31) * 255 / 31;
            out[1] = ((v >> 5) & 63) * 255 / 63;
            out[2] = (v & 31) * 255 / 31;
        };
        uint32_t pal[4][3];
        expand(c0, pal[0]);
        expand(c1, pal[1]);
        const bool fourColour = !dxt1 || c0 > c1;
        for (int k = 0; k < 3; ++k)
        {
            if (fourColour) { pal[2][k] = (2 * pal[0][k] + pal[1][k]) / 3; pal[3][k] = (pal[0][k] + 2 * pal[1][k]) / 3; }
            else            { pal[2][k] = (pal[0][k] + pal[1][k]) / 2;     pal[3][k] = 0; }
        }
        uint32_t bits;
        std::memcpy(&bits, c + 4, 4);
        uint32_t sum[3] = {};
        for (int t = 0; t < 16; ++t)
            for (int k = 0; k < 3; ++k) sum[k] += pal[(bits >> (2 * t)) & 3][k];
        *rgb = ((sum[0] / 16) << 16) | ((sum[1] / 16) << 8) | (sum[2] / 16);
        return true;
    }

    // Reads the BLP header of a texture file and says what is wrong with it, if anything. "" in *problem = looks fine.
    std::string InspectTextureFile(const char* name, std::string* problem)
    {
        problem->clear();
        SFileImpl* f = nullptr;
        if (!name || !*name || !SFileOpenFile(name, &f) || !f)
        {
            *problem = "FILE NOT FOUND";
            return "not found in any archive or data folder";
        }
        const uint32_t size = SFileGetFileSize(f, nullptr);
        uint8_t h[148] = {};
        const bool read = size >= sizeof(h) && SFileReadFile(f, h, sizeof(h), nullptr, nullptr, 0) != 0;
        if (!read) SFileCloseFile(f);

        char buf[240];
        if (!read)
        {
            *problem = "FILE TOO SHORT FOR A BLP HEADER";
            std::snprintf(buf, sizeof(buf), "%u bytes, too short for a BLP header", size);
            return buf;
        }
        uint32_t type, width, height, offsets[16], sizes[16];
        std::memcpy(&type, h + 4, 4);
        std::memcpy(&width, h + 12, 4);
        std::memcpy(&height, h + 16, 4);
        std::memcpy(offsets, h + 20, 64);
        std::memcpy(sizes, h + 84, 64);
        const uint8_t encoding = h[8], alphaDepth = h[9], alphaEncoding = h[10], hasMips = h[11];

        if (std::memcmp(h, "BLP2", 4) != 0) *problem = "NOT A BLP2 FILE";
        else if (type != 1)                 *problem = "UNKNOWN BLP TYPE";
        else if (encoding < 1 || encoding > 3) *problem = "UNKNOWN BLP ENCODING";
        else if (!width || !height || width > 8192 || height > 8192) *problem = "BAD DIMENSIONS";
        else if (encoding == 2 && alphaEncoding != 0 && alphaEncoding != 1 && alphaEncoding != 7) *problem = "UNKNOWN DXT ALPHA ENCODING";

        uint32_t mips = 0;
        for (uint32_t i = 0; i < 16; ++i)
        {
            if (!sizes[i]) continue;
            ++mips;
            if (uint64_t(offsets[i]) + sizes[i] > size && problem->empty()) *problem = "TRUNCATED (a mip level lies past the end of the file)";
        }
        if (mips == 0 && problem->empty()) *problem = "NO MIP DATA";

        // Mean colour of the file itself (DXT only): tells a texture that is really green from one that only renders green.
        char mean[40] = "";
        if (read && encoding == 2 && problem->empty())
        {
            uint32_t last = 0;
            for (uint32_t i = 0; i < 16; ++i) if (sizes[i]) last = i;
            uint32_t rgb = 0;
            if (DxtMeanColor(f, offsets[last], sizes[last], alphaEncoding == 0, &rgb))
                std::snprintf(mean, sizeof(mean), ", mean colour #%06X", rgb);
        }
        SFileCloseFile(f);

        const char* enc = encoding == 1 ? "palette" : encoding == 2 ? (alphaEncoding == 7 ? "DXT5" : alphaEncoding == 1 ? "DXT3" : "DXT1") : encoding == 3 ? "ARGB8888" : "?";
        std::snprintf(buf, sizeof(buf), "%u bytes, %.4s %s %ux%u, %u mip(s)%s, alpha %u bit%s", size, reinterpret_cast<const char*>(h), enc, width, height, mips, hasMips ? "" : " (hasMips=0)", alphaDepth, mean);
        return buf;
    }

    // One line per texture of the tile: everything that decides whether the ground shows it or the green placeholder.
    void DebugDumpTextures(AreaState& st, CMapArea* area, const char* when)
    {
        st.dumped = true;
        const uint32_t count = area->m_textures.m_data ? area->m_textures.Count() : 0;
        const auto& sidecar = st.tile ? st.tile->Textures() : std::vector<wxl::adx::Texture>();
        wxl::LogCat("TERRAIN", "%s [debug] ---- ground textures of this tile (%s): %u in MTEX ----", st.adxPath.c_str(), when, count);

        uint32_t missing = 0, suspicious = 0, notLoaded = 0, noObject = 0, unused = 0;
        for (uint32_t i = 0; i < count; ++i)
        {
            CMapAreaTexture& t = area->m_textures.m_data[i];
            std::string problem;
            const std::string file = InspectTextureFile(t.m_textureName, &problem);
            const uint32_t nat = i < st.nativeUse.size() ? st.nativeUse[i] : 0;
            const uint32_t ext = i < st.extraUse.size() ? st.extraUse[i] : 0;

            const char* state;
            if (!t.m_texture)                     { state = "NO TEXTURE OBJECT (never requested, or the load failed)"; ++noObject; }
            else if (TextureIsLoaded(t.m_texture)) state = "loaded";
            else                                   { state = "NOT LOADED"; ++notLoaded; }

            if (problem == "FILE NOT FOUND") ++missing; else if (!problem.empty()) ++suspicious;
            if (!nat && !ext) ++unused;

            // The name CMapArea::LoadTerrainTexture asks for (stock behaviour, whatever SpecularNameFix does).
            const uint8_t mtxf = area->m_textureFlags ? uint8_t(area->m_textureFlags[i]) : 0;
            std::string stockRequest = t.m_textureName ? t.m_textureName : "";
            if (!(mtxf & 0x1) && CMap::enableSpecularTerrain) stockRequest = SpecularVariantName(t.m_textureName);
            const bool stockFound = FileExists(stockRequest.c_str());
            if (!stockFound)
                wxl::LogCat("TERRAIN", "%s [debug] tex %2u: the STOCK client requests '%s' (MTXF flags %u, specular terrain %s): FILE NOT FOUND, so it draws its placeholder%s",
                            st.adxPath.c_str(), i, stockRequest.c_str(), mtxf, CMap::enableSpecularTerrain ? "on" : "off",
                            Cfg().specularNameFix ? "; SpecularNameFix loads the name as given instead" : "");

            wxl::LogCat("TERRAIN", "%s [debug] tex %2u %s'%s' | file: %s%s%s | used by %u ADT layer(s) + %u sidecar-only layer(s) | engine: %s",
                        st.adxPath.c_str(), i, problem.empty() ? "" : "** ", t.m_textureName ? t.m_textureName : "(null)", file.c_str(),
                        problem.empty() ? "" : " ** ", problem.c_str(), nat, ext, state);
            if (i < sidecar.size() && !sidecar[i].path.empty() && Normalized(sidecar[i].path.c_str()) != Normalized(t.m_textureName))
                wxl::LogCat("TERRAIN", "%s [debug] tex %2u: the sidecar names it '%s'", st.adxPath.c_str(), i, sidecar[i].path.c_str());
        }
        wxl::LogCat("TERRAIN", "%s [debug] ---- %u textures: %u file(s) missing, %u with a suspicious BLP, %u not loaded, %u without a texture object, %u not used by any examined chunk ----",
                    st.adxPath.c_str(), count, missing, suspicious, notLoaded, noObject, unused);
    }

    // ---- asynchronous loading ----------------------------------------------------------------------------------
    // Requests the engine could not cancel (the async thread was reading into the buffer at that moment) keep their
    // buffer until the engine calls back, like CMapArea::FreeAsyncObject does for the ADT itself.
    std::unordered_map<CAsyncObject*, LoadRequest*> g_orphans;

    void FreeOrphan(CAsyncObject* object)
    {
        auto it = g_orphans.find(object);
        if (it != g_orphans.end())
        {
            delete it->second;
            g_orphans.erase(it);
        }
        AsyncFileReadDestroyObject(object);
    }

    // Runs on the main thread (the engine's poll handler) once the file has been read.
    void OnLoaded(void* arg)
    {
        LoadRequest* req = static_cast<LoadRequest*>(arg);
        CMapArea* area = req->area;
        AsyncFileReadDestroyObject(req->object);   // also closes the file
        req->object = nullptr;

        auto it = g_areas.find(area);
        AreaState* st = it != g_areas.end() ? it->second.get() : nullptr;
        if (!st || st->request != req)             // cannot happen (a purge cancels the request); never touch a stranger
        {
            delete req;
            return;
        }
        st->request = nullptr;

        std::string error;
        auto tile = std::make_unique<wxl::adx::TileData>();
        if (!tile->Load(std::move(req->data), &error))
        {
            wxl::LogCat("TERRAIN", "%s: unusable (%s)", st->adxPath.c_str(), error.c_str());
            st->file = FileState::Bad;
        }
        else
        {
            wxl::LogCat("TERRAIN", "%s: %zu textures, %zu bytes of alpha", st->adxPath.c_str(), tile->Textures().size(), tile->AlphaBytes());
            st->tile = std::move(tile);
            st->file = FileState::Ready;
        }
        delete req;
    }

    // Opens the file (a directory lookup, no data is read) and queues the read. Never blocks on the disk.
    void StartLoad(AreaState& st, CMapArea* area)
    {
        SFileImpl* file = nullptr;
        if (st.adxPath.empty() || !SFileOpenFile(st.adxPath.c_str(), &file) || !file)
        {
            st.file = FileState::Absent;           // a tile converted without "Extract sidecar": the normal case
            return;
        }

        const uint32_t size = SFileGetFileSize(file, nullptr);
        if (size == 0 || size > (256u << 20))
        {
            SFileCloseFile(file);
            wxl::LogCat("TERRAIN", "%s: unusable (size %u)", st.adxPath.c_str(), size);
            st.file = FileState::Bad;
            return;
        }

        auto* req = new LoadRequest();
        req->area = area;
        req->data.resize(size);
        req->object = AsyncFileReadAllocObject();
        req->object->m_file = file;
        req->object->m_buffer = req->data.data();
        req->object->m_size = size;
        req->object->m_userArg = req;
        req->object->m_userPostloadCallback = reinterpret_cast<void*>(&OnLoaded);
        st.request = req;
        st.file = FileState::Loading;
        AsyncFileReadObject(req->object, 0);
    }

    void CancelLoad(AreaState& st)
    {
        LoadRequest* req = st.request;
        if (!req) return;
        st.request = nullptr;
        if (AsyncFile::Cancel(req->object, FreeOrphan))
        {
            delete req;                            // not being read: file closed, object recycled
        }
        else
        {
            req->area = nullptr;                   // being read right now: FreeOrphan deletes it when the read ends
            g_orphans[req->object] = req;
        }
    }

    // Works out, once per chunk, which sidecar layers the converted ADT does not have and whether they can be drawn.
    ChunkExtra* BuildChunk(AreaState& st, CMapArea* area, CMapChunk* chunk)
    {
        const uint32_t index = 16u * uint32_t(chunk->m_aIndex.y) + uint32_t(chunk->m_aIndex.x);
        if (index >= wxl::adx::kChunksPerTile) return nullptr;
        if (st.built[index]) return st.chunks[index].get();

        if (st.file == FileState::Unknown) StartLoad(st, area);
        if (st.file != FileState::Ready) return nullptr;   // Loading: ask again next time; Absent / Bad: nothing to do
        st.built[index] = true;

        if (!chunk->m_header || !area->m_header) return nullptr;

        // The ADT is processed by now (it has chunks), so its MTEX is known.
        if (DebugOn() && !st.tableChecked)
        {
            st.tableChecked = true;
            DebugCheckTable(st, area);
        }
        ++st.statBuilt;

        if (DebugOn())
        {
            const uint32_t tc = area->m_textures.Count();
            if (st.nativeUse.size() != tc)
            {
                st.nativeUse.assign(tc, 0);
                st.extraUse.assign(tc, 0);
            }
            const uint32_t nl = std::min<uint32_t>(chunk->m_header->m_nLayers, 4);
            for (uint32_t i = 0; chunk->m_layers && i < nl; ++i)
                if (chunk->m_layers[i].m_textureId < tc) ++st.nativeUse[chunk->m_layers[i].m_textureId];
        }

        uint32_t total = 0;
        const wxl::adx::Layer* layers = st.tile->Layers(index, &total);
        const uint32_t native = chunk->m_header->m_nLayers;
        if (!layers || native == 0 || native > 4 || !chunk->m_layers) return nullptr;

        // With one non-base layer a lerp chain and additive weights are the same thing; from three layers on they differ
        // (see Prepare), so every such chunk is handled. Without AdditiveBlend only chunks with layers beyond the ADT's are.
        const bool additive = Cfg().additiveBlend;
        if (additive ? (total < 3 || total < native) : (total <= native)) return nullptr;

        // The sidecar's alpha maps are always 64x64.
        if (area->m_header->m_mampValue != 0) return nullptr;

        // The first layers of the sidecar are the ones in the converted ADT, in the same order: a mismatch means the two
        // files come from different conversions ("not tied together by any checksum").
        for (uint32_t i = 0; i < native; ++i)
        {
            if (layers[i].textureId != chunk->m_layers[i].m_textureId)
            {
                wxl::LogCat("TERRAIN", "%s chunk %u: layer %u uses texture %u in the sidecar but %u in the ADT; sidecar ignored for this chunk",
                            st.adxPath.c_str(), index, i, layers[i].textureId, chunk->m_layers[i].m_textureId);
                return nullptr;
            }
        }

        auto extra = std::make_unique<ChunkExtra>();
        extra->native = native;
        const uint32_t textureCount = area->m_textures.Count();
        const uint32_t cap = uint32_t(Cfg().maxExtraLayers);
        uint32_t drawable = 0;
        for (uint32_t i = 1; i < total; ++i)
        {
            const wxl::adx::Layer& l = layers[i];
            ExtraLayer e;
            e.sidecarIndex = i;
            e.textureId = l.textureId;
            e.flags = l.flags;
            e.hasAlpha = (l.flags & wxl::adx::kLayerUsesAlpha) != 0 && l.HasAlpha();   // the engine gives any other layer alpha 0
            if (i >= native)
            {
                if (!e.hasAlpha)
                {
                    if (DebugOn())
                        wxl::LogCat("TERRAIN", "%s chunk %u [debug] layer %u (texture %u) has no alpha map and is skipped", st.adxPath.c_str(), index, i, l.textureId);
                }
                else if (l.textureId >= textureCount)
                {
                    if (DebugOn() && ReportOnce(st, l.textureId, 0))
                        wxl::LogCat("TERRAIN", "%s chunk %u [debug] layer %u uses texture id %u but the ADT's MTEX has only %u entries; layer skipped",
                                    st.adxPath.c_str(), index, i, l.textureId, textureCount);
                }
                else if (drawable < cap)
                {
                    e.drawable = true;
                    ++drawable;
                }
            }
            extra->layers.push_back(std::move(e));
        }
        extra->valid = additive || drawable > 0;
        if (extra->valid)
        {
            ++st.statExtraChunks;
            st.statExtraLayers += drawable;
            if (DebugOn())
                for (const ExtraLayer& e : extra->layers)
                    if (e.drawable && e.textureId < st.extraUse.size()) ++st.extraUse[e.textureId];
        }
        st.chunks[index] = std::move(extra);
        return st.chunks[index].get();
    }

    // True while a tile's sidecar is still being read: its chunks must not be merged yet (see ChunkHasExtraLayers).
    bool SidecarPending(CMapChunk* chunk)
    {
        if (!Cfg().enabled || !chunk) return false;
        CMapArea* area = AreaOf(chunk);
        AreaState* st = area ? FindArea(area) : nullptr;
        return st && st->file == FileState::Loading;
    }

    ChunkExtra* Lookup(CMapChunk* chunk)
    {
        if (!Cfg().enabled || !chunk) return nullptr;
        CMapArea* area = AreaOf(chunk);
        if (!area) return nullptr;
        AreaState* st = FindArea(area);
        if (!st || st->file == FileState::Absent || st->file == FileState::Bad) return nullptr;
        // Unknown starts the read, Loading returns null here: nothing is drawn until the data has arrived.
        ChunkExtra* c = BuildChunk(*st, area, chunk);
        return (c && c->valid) ? c : nullptr;
    }

    // Decodes the alpha maps, converts them, and lays the layers out in blend texture groups. Once per chunk.
    //
    // Why the conversion: the retail alpha maps are additive weights. Over a whole tile the sum of a chunk's non-base alphas
    // never exceeds 1 and is about 1 in half the texels: the base layer's weight is 1 - sum. The 3.3.5 shaders blend as a
    // lerp chain (result = lerp(result, layer i, alpha i), layer 0 first), which gives a different colour for the same
    // numbers as soon as two non-base layers overlap, and differently in two neighbouring chunks that list their layers in
    // another order: a step along the chunk border. The chain that gives exactly the additive result uses
    //     alpha'_i = w_i / (w_0 + ... + w_i)       with w_0 = 1 - sum(alpha), w_i = alpha_i   (normalised if sum > 1)
    // (by induction the result after layer i is sum(w_j * layer_j) / (w_0 + ... + w_i), which is the additive blend at the end).
    void Prepare(AreaState& st, CMapChunk* chunk, ChunkExtra& c)
    {
        c.prepared = true;
        const uint32_t index = 16u * uint32_t(chunk->m_aIndex.y) + uint32_t(chunk->m_aIndex.x);
        const size_t n = c.layers.size();
        const uint32_t texels = wxl::adx::kAlphaTexels;

        std::vector<std::vector<float>> a(n, std::vector<float>(texels, 0.0f));
        for (size_t k = 0; k < n; ++k)
        {
            ExtraLayer& l = c.layers[k];
            if (!l.hasAlpha) continue;
            uint8_t raw[wxl::adx::kAlphaTexels];
            if (st.tile->DecodeAlpha(index, l.sidecarIndex, raw))
            {
                for (uint32_t t = 0; t < texels; ++t) a[k][t] = raw[t] / 255.0f;
            }
            else
            {
                l.hasAlpha = false;
                l.drawable = false;
                if (DebugOn())
                    wxl::LogCat("TERRAIN", "%s chunk %u [debug] layer %u: the alpha map cannot be decoded; its weight is 0", st.adxPath.c_str(), index, l.sidecarIndex);
            }
        }

        const bool additive = Cfg().additiveBlend;
        for (ExtraLayer& l : c.layers) l.alpha.assign(texels, 0);
        for (uint32_t t = 0; t < texels; ++t)
        {
            if (!additive)
            {
                for (size_t k = 0; k < n; ++k) c.layers[k].alpha[t] = uint8_t(a[k][t] * 255.0f + 0.5f);
                continue;
            }
            float sum = 0.0f;
            for (size_t k = 0; k < n; ++k) sum += a[k][t];
            const float norm = std::max(sum, 1.0f);
            float running = std::max(1.0f - sum, 0.0f) / norm;   // w_0
            for (size_t k = 0; k < n; ++k)
            {
                const float w = a[k][t] / norm;
                running += w;
                const float chain = running > 1e-6f ? w / running : 0.0f;
                c.layers[k].alpha[t] = uint8_t(std::min(chain, 1.0f) * 255.0f + 0.5f);
            }
        }

        // Blend texture for the engine's own draw: its layers 1 .. native-1 take R, G, B.
        c.nativeGroup.reset();
        if (additive && c.native >= 2)
        {
            auto g = std::make_unique<Group>();
            g->count = std::min<uint32_t>(c.native - 1, kLayersPerGroup);
            for (uint32_t k = 0; k < g->count; ++k) g->extra[k] = k;
            c.nativeGroup = std::move(g);
        }

        // Blend textures for the layers this module draws, three per texture.
        c.groups.clear();
        std::vector<uint32_t> drawable;
        for (size_t k = 0; k < n; ++k)
            if (c.layers[k].drawable) drawable.push_back(uint32_t(k));
        if (drawable.size() > kMaxGroups * kLayersPerGroup) drawable.resize(kMaxGroups * kLayersPerGroup);
        for (size_t i = 0; i < drawable.size(); i += kLayersPerGroup)
        {
            auto g = std::make_unique<Group>();
            g->count = uint32_t(std::min<size_t>(kLayersPerGroup, drawable.size() - i));
            for (uint32_t k = 0; k < g->count; ++k) g->extra[k] = drawable[i + k];
            c.groups.push_back(std::move(g));
        }
        if (!c.nativeGroup && c.groups.empty()) c.valid = false;
    }

    // ---- blend textures ----------------------------------------------------------------------------------------
    void LatchGroupTexture(EGxTexCommand cmd, uint32_t w, uint32_t, uint32_t, uint32_t, void* userArg, uint32_t& texelStrideInBytes, const void*& texels)
    {
        if (cmd != GxTex_Latch) return;
        const Group* g = static_cast<const Group*>(userArg);
        texelStrideInBytes = 4 * w;
        texels = g->pixels.data();
    }

    // Builds (or rebuilds, after a mip / shadow switch) the blend texture of one group, with the engine's own unpacker.
    void BuildGroupTexture(CMapRenderChunk* rc, CMapChunk* chunk, ChunkExtra& c, Group& g)
    {
        const bool mip = (rc->m_renderFlags & 0x8) != 0;
        const uint32_t width = mip ? 32 : 64;
        const bool shadowOn = (chunk->m_header->m_flags & 0x1) && (CWorld::enables & Enable_Shadow);

        if (g.texture && g.width == width && g.shadowed == shadowOn) return;
        FreeGroup(g);

        CMapRenderChunk::SLayerAlpha cursors[4];
        cursors[0].m_flags = 0;
        cursors[0].m_alphaData = nullptr;
        for (uint32_t k = 0; k < kLayersPerGroup; ++k)
        {
            if (k < g.count)
            {
                cursors[k + 1].m_flags = wxl::adx::kLayerUsesAlpha;   // raw 8 bit, not compressed
                cursors[k + 1].m_alphaData = c.layers[g.extra[k]].alpha.data();
            }
            else
            {
                cursors[k + 1].m_flags = 0;
                cursors[k + 1].m_alphaData = nullptr;
            }
        }

        uint8_t* shadowMap = shadowOn ? chunk->m_shadowMap : nullptr;

        // Same call as CMapRenderChunk::CreateShaderTexture: generation format 2 (ARGB8888), alpha already 64x64.
        rc->UnpackAlphaShadowBits(CMapRenderChunk::s_defaultTex, 0, int32_t(width), 64, cursors, 0, shadowMap, 2, 1);

        g.width = width;
        g.shadowed = shadowOn;
        g.pixels.assign(CMapRenderChunk::s_defaultTex, CMapRenderChunk::s_defaultTex + width * width);

        g.texture = CMapRenderChunk::AllocTexture(width, width, &g, LatchGroupTexture, GxTex_Argb8888, GxTex_Argb8888);
        if (g.texture)
        {
            // GxTexCreate can refuse (and leave no GPU texture); never hand a null CGxTex to GxTexUpdate.
            if (CGxTex* gx = TextureGetGxTex(g.texture, 1, nullptr)) GxTexUpdate(gx, 0, 0, int32_t(width), int32_t(width), 1);
        }
    }

    // Textures whose CTexture exists but is still not loaded 5 s after it was first seen: the file is there but the engine
    // cannot use it (undecodable BLP, ...), which also ends in the placeholder. Scans a tile every 2 s.
    void DebugPoll(CMapArea* area, AreaState& st)
    {
        using clock = std::chrono::steady_clock;
        const auto now = clock::now();
        if (st.firstRender == clock::time_point{}) st.firstRender = now;
        if (!st.dumped && now - st.firstRender >= std::chrono::seconds(3)) DebugDumpTextures(st, area, "3 s after the tile was first drawn");
        if (now < st.nextPoll) return;
        st.nextPoll = now + std::chrono::seconds(2);

        const uint32_t count = area->m_textures.m_data ? area->m_textures.Count() : 0;
        if (st.firstSeen.size() != count) st.firstSeen.assign(count, clock::time_point{});
        for (uint32_t i = 0; i < count; ++i)
        {
            CMapAreaTexture& t = area->m_textures.m_data[i];
            if (!t.m_texture) continue;
            if (st.firstSeen[i] == clock::time_point{}) { st.firstSeen[i] = now; continue; }
            if (TextureIsLoaded(t.m_texture) || now - st.firstSeen[i] < std::chrono::seconds(5)) continue;
            if (ReportOnce(st, i, 3))
                wxl::LogCat("TERRAIN", "%s [debug] texture %u '%s' exists but is still not loaded 5 s after it was requested: the engine keeps drawing its placeholder",
                            st.adxPath.c_str(), i, t.m_textureName ? t.m_textureName : "(null)");
        }
    }

    // DebugTintExtra: a flat colour texture per layer number, so the extra pass can be told apart from the engine's own.
    //   layer 4 red, 5 blue, 6 yellow, 7 magenta, 8 and up cyan.
    // Made with the engine's TextureCreateSolid (cached, 8x8): GxTexCreate refuses anything smaller than 8x8 and returns no
    // GPU texture, which is what crashed the first version of this (a hand made 4x4 texture).
    CTexture* g_tintTexture[5] = {};

    CTexture* TintTexture(uint32_t layerIndex)
    {
        const uint32_t slot = std::min<uint32_t>(layerIndex < 4 ? 0 : layerIndex - 4, 4);
        if (!g_tintTexture[slot])
        {
            static const CImVector colors[5] = {
                CImVector(0x00, 0x00, 0xFF, 0xFF),   // red      (b, g, r, a)
                CImVector(0xFF, 0x00, 0x00, 0xFF),   // blue
                CImVector(0x00, 0xFF, 0xFF, 0xFF),   // yellow
                CImVector(0xFF, 0x00, 0xFF, 0xFF),   // magenta
                CImVector(0xFF, 0xFF, 0x00, 0xFF),   // cyan
            };
            g_tintTexture[slot] = TextureCreateSolid(colors[slot]);
        }
        return g_tintTexture[slot];
    }

    // What the terrain is lit with: the map light (filled every frame from the zone's Light / LightParams data by
    // CWorldScene), the sun constants the terrain vertex shader gets from it, and the fog colour. A light that is nearly a
    // single colour makes every ground texture come out that colour whatever the textures contain.
    // Logged every 5 s while a tile is drawn (DebugMissingTextures=1).
    void DebugLogTerrainLight()
    {
        using clock = std::chrono::steady_clock;
        static clock::time_point next{};
        const auto now = clock::now();
        if (now < next) return;
        next = now + std::chrono::seconds(5);

        if (!CMap::s_mapLight) return;
        const CM2Light& l = CMap::s_mapLight->m_light;
        DayNight::DNInfo* info = DayNight::GetInfo();
        const CMapRenderChunk::SVertexShaderConstants& c = CMapRenderChunk::s_vertexShaderConsts;

        auto tinted = [](const C3Vector& v) {
            const float hi = std::max(v.x, std::max(v.y, v.z)), lo = std::min(v.x, std::min(v.y, v.z));
            return hi > 0.1f && lo < 0.25f * hi;
        };
        wxl::LogCat("TERRAIN",
                    "[debug] terrain light: map ambient (%.2f %.2f %.2f)%s, diffuse (%.2f %.2f %.2f)%s, specular (%.2f %.2f %.2f) | "
                    "vertex shader sun ambient (%.2f %.2f %.2f), diffuse (%.2f %.2f %.2f) | fog #%02X%02X%02X | lightParams override %u",
                    l.m_ambColor.x, l.m_ambColor.y, l.m_ambColor.z, tinted(l.m_ambColor) ? " ** STRONGLY TINTED" : "",
                    l.m_dirColor.x, l.m_dirColor.y, l.m_dirColor.z, tinted(l.m_dirColor) ? " ** STRONGLY TINTED" : "",
                    l.m_specColor.x, l.m_specColor.y, l.m_specColor.z,
                    c.m_sunAmbient.x, c.m_sunAmbient.y, c.m_sunAmbient.z, c.m_sunDiffuse.x, c.m_sunDiffuse.y, c.m_sunDiffuse.z,
                    info->m_fog.m_color.r, info->m_fog.m_color.g, info->m_fog.m_color.b, info->m_overrideLightParamsId);
    }

    void LogOnce(bool& said, const char* what)
    {
        if (said) return;
        said = true;
        wxl::LogCat("TERRAIN", "extra layers are not drawn: %s", what);
    }
}

namespace TerrainSidecar
{
    float WmoScale(uint16_t raw)
    {
        if (!Cfg().wmoScale || raw == 0 || raw == 1024)
        {
            return 1.0f;
        }

        return std::clamp(static_cast<float>(raw) / 1024.0f, 0.01f, 32.0f);
    }

    void OnAreaLoad(CMapArea* area, const char* adtFileName)
    {
        if (!area) return;
        OnAreaPurge(area);

        auto st = std::make_unique<AreaState>();
        if (adtFileName)
        {
            st->adxPath = adtFileName;
            const size_t dot = st->adxPath.find_last_of('.');
            if (dot == std::string::npos || st->adxPath.size() - dot != 4)
                st->adxPath.clear();
            else
                st->adxPath.replace(dot + 1, 3, "adx");
        }
        g_areas[area] = std::move(st);
    }

    void OnAreaPurge(CMapArea* area)
    {
        auto it = g_areas.find(area);
        if (it == g_areas.end()) return;
        // No texture or file access here: a tile is purged during map unload / shutdown, when the texture and file
        // systems may already be gone. The listing is written while the tile is on screen (DebugPoll) instead.
        if (DebugOn() && it->second->statBuilt > 0)
            wxl::LogCat("TERRAIN", "%s [debug] unloaded: %u chunks examined, %u handled by the sidecar (%u extra layers), the stock draw used the converted blend for %u, the extra pass ran for %u",
                        it->second->adxPath.c_str(), it->second->statBuilt, it->second->statExtraChunks, it->second->statExtraLayers, it->second->statSwapped, it->second->statDrawnChunks);
        CancelLoad(*it->second);
        for (auto& c : it->second->chunks)
            if (c) FreeChunk(*c);
        if (g_lastKey == area)
        {
            g_lastKey = nullptr;
            g_lastValue = nullptr;
        }
        g_areas.erase(it);
    }

    namespace
    {
        CMapRenderChunk* g_swapRender = nullptr;
        CTexture*        g_swapSaved = nullptr;
    }

    void BeginChunk(CMapRenderChunk* rc)
    {
        if (!Cfg().enabled || !Cfg().additiveBlend || !rc || g_swapRender) return;
        if (rc->m_mapChunks[1]) return;                       // merged render chunks never carry the fix (CanMergeChunkLayers)
        CMapChunk* chunk = rc->m_mapChunks[0];
        ChunkExtra* c = Lookup(chunk);
        if (!c) return;
        CMapArea* area = AreaOf(chunk);
        AreaState* st = area ? FindArea(area) : nullptr;
        if (!st) return;
        if (!c->prepared) Prepare(*st, chunk, *c);
        if (!c->valid || !c->nativeGroup) return;

        BuildGroupTexture(rc, chunk, *c, *c->nativeGroup);
        if (!c->nativeGroup->texture) return;

        // Every stock terrain path binds renderChunk->m_terrainBlendTexture at draw time: give it the converted alphas
        // (8 bit, chain form of the additive weights, same shadow channel) for the duration of the stock draw only.
        g_swapRender = rc;
        g_swapSaved = rc->m_terrainBlendTexture;
        rc->m_terrainBlendTexture = c->nativeGroup->texture;
        if (!c->swapped)
        {
            c->swapped = true;
            ++st->statSwapped;
        }
    }

    void EndChunk(CMapRenderChunk* rc)
    {
        if (!g_swapRender || g_swapRender != rc) return;
        rc->m_terrainBlendTexture = g_swapSaved;
        g_swapRender = nullptr;
        g_swapSaved = nullptr;
    }

    bool UseTextureNameAsIs(const char* name)
    {
        if (!Cfg().enabled || !Cfg().specularNameFix || !name || !*name) return false;
        if (EndsWithSpecularSuffix(name)) return true;          // retail style: the MTEX name already is the _s texture
        return !FileExists(SpecularVariantName(name).c_str());  // no _s variant on disk: the name as given is all there is
    }

    bool ChunkHasExtraLayers(CMapChunk* chunk)
    {
        // Lookup starts the read the first time. While the file is still on its way the answer is "maybe": such chunks are
        // not merged, so they can still be drawn with their extra layers once the data arrives.
        return Lookup(chunk) != nullptr || SidecarPending(chunk);
    }

    void RenderExtraLayers(CMapRenderChunk* rc)
    {
        if (!Cfg().enabled || !rc) return;
        CMapChunk* chunk = rc->m_mapChunks[0];
        if (DebugOn()) DebugLogTerrainLight();
        if (DebugOn() && chunk)
        {
            CMapArea* a = AreaOf(chunk);
            AreaState* s = a ? FindArea(a) : nullptr;
            if (s && s->file == FileState::Ready) DebugPoll(a, *s);
        }
        if (rc->m_mapChunks[1]) return; // merged render chunks never carry extras (CanMergeChunkLayers)
        ChunkExtra* c = Lookup(chunk);
        if (!c) return;

        if (CMap::header.m_flags & 0x4) { static bool said = false; LogOnce(said, "big alpha terrain (MPHD flag 0x4) is not supported"); return; }
        if (!CMap::gTerrainPixelShadersValid || !CMapRenderChunk::s_pixelShader[0]) { static bool said = false; LogOnce(said, "terrain pixel shaders are not in use (fixed function path)"); return; }

        CMapArea* area = AreaOf(chunk);
        AreaState* st = area ? FindArea(area) : nullptr;
        if (!st) return;

        if (!c->prepared) Prepare(*st, chunk, *c);
        if (!c->valid || c->groups.empty()) return;

        for (auto& g : c->groups) BuildGroupTexture(rc, chunk, *c, *g);
        if (!c->drawn)
        {
            c->drawn = true;
            ++st->statDrawnChunks;
            static bool legend = false;
            if (Cfg().debugTintExtra && !legend)
            {
                legend = true;
                wxl::LogCat("TERRAIN", "[debug] DebugTintExtra: extra layers are drawn as flat colours: layer 4 red, 5 blue, 6 yellow, 7 magenta, 8+ cyan. "
                                       "Ground that is still green is drawn by the engine's own layers 0-3, not by this module.");
            }
        }

        const bool vertexShader = CMap::enableTerrainShaderVertex != 0;
        CMapRenderChunk::SVertexShaderConstants& consts = CMapRenderChunk::s_vertexShaderConsts;
        C4Vector white;
        white.x = 1.0f;
        white.y = 1.0f;
        white.z = 1.0f;
        white.w = 1.0f;
        const float zero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

        // The tint textures are allocated here, outside the pushed render state, like the engine allocates its own
        // blend textures in RenderSetup and never in the middle of a pass.
        if (Cfg().debugTintExtra)
            for (uint32_t i = 4; i < 9; ++i) TintTexture(i);

        g_theGxDevicePtr->RsPush();

        // Same state as the engine's multipass shader path for a layer after the first (RenderMultiPass(Vertex)PixelShader).
        C44Matrix layerMatrix;
        C44Matrix alphaMatrix;
        if (!vertexShader)
        {
            C3Vector offset = CWorldScene::s_activeWorldView - rc->m_vec1;
            CMapRenderChunk::ComputeTexMatrices(layerMatrix, alphaMatrix, offset, -CMapChunk::s_geoToTex);
            GxXformSet(GxXform_Tex0, layerMatrix);
            GxXformSet(GxXform_Tex1, alphaMatrix);
        }

        GxRsSet(GxRs_BlendingMode, GxBlend_Alpha);
        GxUpdateAlphaRef(GxRs_AlphaRef);
        g_theGxDevicePtr->RsSet(GxRs_PixelShader, CMapRenderChunk::s_pixelShader[0]);
        if (vertexShader) CMapRenderChunk::SetVertexShader(rc, 2, 0);

        for (auto& gp : c->groups)
        {
            Group& g = *gp;
            if (!g.texture) continue;
            CGxTex* blendTex = TextureGetGxTex(g.texture, 1, nullptr);
            if (!blendTex) continue;
            g_theGxDevicePtr->RsSet(GxRs_Texture1, blendTex);

            for (uint32_t k = 0; k < g.count; ++k)
            {
                const ExtraLayer& layer = c->layers[g.extra[k]];
                if (layer.textureId >= area->m_textures.Count()) continue;

                CMapAreaTexture* areaTexture = &area->m_textures.m_data[layer.textureId];
                if (!areaTexture->m_texture) area->LoadTerrainTexture(areaTexture, int32_t(layer.textureId));
                if (!areaTexture->m_texture)
                {
                    if (DebugOn() && ReportOnce(*st, layer.textureId, 1))
                        wxl::LogCat("TERRAIN", "%s [debug] texture %u ('%s') could not be loaded; its layers are skipped", st->adxPath.c_str(), layer.textureId,
                                    areaTexture->m_textureName ? areaTexture->m_textureName : "(null)");
                    continue;
                }
                if (DebugOn() && ReportOnce(*st, layer.textureId, 2) && !FileExists(areaTexture->m_textureName))
                    wxl::LogCat("TERRAIN", "%s [debug] texture %u ('%s') is not in any archive or data folder; the engine draws its default texture",
                                st->adxPath.c_str(), layer.textureId, areaTexture->m_textureName ? areaTexture->m_textureName : "(null)");

                CTexture* drawTexture = areaTexture->m_texture;
                if (Cfg().debugTintExtra)
                    if (CTexture* tint = TintTexture(layer.sidecarIndex)) drawTexture = tint;
                // TextureGetGxTex returns nullptr while the texture is still loading (a texture used only by the extra layers is
                // first requested right here), and CGxDevice::TexSetWrap does not check for null: skip the layer until it is ready.
                // The debug tint textures are procedural and must exist now, so those wait (wait = 1) like the group textures do.
                CGxTex* gxTex = TextureGetGxTex(drawTexture, drawTexture == areaTexture->m_texture ? 0 : 1, nullptr);
                if (!gxTex) continue;
                g_theGxDevicePtr->RsSet(GxRs_Texture0, gxTex);
                GxTexSetWrap(gxTex, GxTex_Wrap, GxTex_Wrap);

                if (layer.flags & 0x80)                  // not lit
                {
                    if (vertexShader) GxShaderConstantsSet(GxSh_Vertex, 25, &white.x, 1);
                    else GxRsSet(GxRs_Lighting, 0);
                }

                if (layer.flags & 0x40)                  // animated
                {
                    const C4Vector dir = World::texVect[layer.flags & 7];
                    const float moveScale = 1.0f / CMapChunk::s_geoToTex / kTexAnimRate[(layer.flags >> 3) & 7];
                    if (vertexShader)
                    {
                        consts.m_texOffset[0].x = -(dir.x * moveScale * 0.125f);
                        consts.m_texOffset[0].y = -(dir.y * moveScale * 0.125f);
                        GxShaderConstantsSet(GxSh_Vertex, 13, &consts.m_texOffset[0].x, 1);
                    }
                    else
                    {
                        C3Vector move(dir);
                        move.x *= moveScale;
                        move.y *= moveScale;
                        move.z *= moveScale;
                        GxXformTranslate(GxXform_Tex0, move);
                    }
                }

                GxShaderConstantsSet(GxSh_Pixel, 0, kChannel[k], 1);
                g_theGxDevicePtr->Draw(&rc->m_batch, 1);

                if (layer.flags & 0x80)
                {
                    if (vertexShader) GxShaderConstantsSet(GxSh_Vertex, 25, &consts.m_sunAmbient.x, 1);
                    else GxRsSet(GxRs_Lighting, 1);
                }

                if (layer.flags & 0x40)
                {
                    if (vertexShader)
                    {
                        consts.m_texOffset[0].x = 0.0f;
                        consts.m_texOffset[0].y = 0.0f;
                        GxShaderConstantsSet(GxSh_Vertex, 13, &consts.m_texOffset[0].x, 1);
                    }
                    else
                    {
                        GxXformSet(GxXform_Tex0, layerMatrix);
                    }
                }
            }
        }

        GxShaderConstantsSet(GxSh_Pixel, 0, zero, 1);
        g_theGxDevicePtr->RsSet(GxRs_Texture0, static_cast<CGxTex*>(nullptr));
        g_theGxDevicePtr->RsSet(GxRs_Texture1, static_cast<CGxTex*>(nullptr));
        g_theGxDevicePtr->RsPop();
    }
}
