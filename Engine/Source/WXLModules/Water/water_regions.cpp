#include "water_regions.h"

#include "log.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace
{
constexpr char kFileMagic[4] = {'V', 'W', 'T', '1'};
constexpr uint32_t kFormatVersion = 1;
constexpr uint32_t kMapShift = 20;
constexpr uint32_t kTileRowShift = 14;
constexpr uint32_t kTileColumnShift = 8;
constexpr uint32_t kTileMask = kMapGridTiles - 1;
constexpr uint32_t kChunkMask = kChunksPerTile * kChunksPerTile - 1;
constexpr int kMaxMapId = 1 << 12;
constexpr long kMaxFileBytes = 8L * 1024 * 1024;

struct Header
{
    char magic[4];
    uint32_t version;
    uint32_t fileSize;
    uint32_t recordCount;
};

static_assert(sizeof(Header) == 16, "layout of tools/convert_forever_water_types.py");

uint32_t KeyOf(int mapId, MapChunkPlace place)
{
    const uint32_t tileRow = static_cast<uint32_t>(place.row / kChunksPerTile);
    const uint32_t tileColumn = static_cast<uint32_t>(place.column / kChunksPerTile);
    const uint32_t chunk = static_cast<uint32_t>(place.row % kChunksPerTile * kChunksPerTile +
                                                 place.column % kChunksPerTile);
    return static_cast<uint32_t>(mapId) << kMapShift | tileRow << kTileRowShift | tileColumn << kTileColumnShift |
           chunk;
}

MapChunkPlace PlaceOfKey(uint32_t key)
{
    const int chunk = static_cast<int>(key & kChunkMask);
    return {static_cast<int>(key >> kTileColumnShift & kTileMask) * kChunksPerTile + chunk % kChunksPerTile,
            static_cast<int>(key >> kTileRowShift & kTileMask) * kChunksPerTile + chunk / kChunksPerTile};
}

bool OnTheMapGrid(MapChunkPlace place)
{
    return place.column >= 0 && place.column < kMapGridChunks && place.row >= 0 && place.row < kMapGridChunks;
}
}

MapChunkPlace MapChunkOf(const float* worldPosition)
{
    return {static_cast<int>(std::floor((kMapGridOriginYards - worldPosition[1]) / kMapChunkYards)),
            static_cast<int>(std::floor((kMapGridOriginYards - worldPosition[0]) / kMapChunkYards))};
}

void MapChunkCentre(const WaterRegionChunk& chunk, float* worldXy)
{
    worldXy[0] = kMapGridOriginYards - (static_cast<float>(chunk.row) + 0.5f) * kMapChunkYards;
    worldXy[1] = kMapGridOriginYards - (static_cast<float>(chunk.column) + 0.5f) * kMapChunkYards;
}

const char* WaterRegions::Parse(const uint8_t* bytes, size_t size)
{
    static_assert(sizeof(Record) == 8, "record of tools/convert_forever_water_types.py");
    Header header;
    if (!bytes || size < sizeof(header))
        return "shorter than its header";
    std::memcpy(&header, bytes, sizeof(header));
    if (std::memcmp(header.magic, kFileMagic, sizeof(kFileMagic)) != 0)
        return "not a water region file";
    if (header.version != kFormatVersion)
        return "unsupported format version";
    if (header.fileSize != size || header.recordCount == 0 ||
        sizeof(Header) + uint64_t{header.recordCount} * sizeof(Record) != size)
        return "truncated or padded";
    m_records.resize(header.recordCount);
    std::memcpy(m_records.data(), bytes + sizeof(Header), m_records.size() * sizeof(Record));
    for (size_t i = 1; i < m_records.size(); ++i)
        if (m_records[i - 1].key >= m_records[i].key)
            return "its chunks are out of order";
    return nullptr;
}

bool WaterRegions::LoadFromMemory(const uint8_t* bytes, size_t size)
{
    ++m_revision;
    if (const char* problem = Parse(bytes, size))
    {
        Clear();
        VF_LOG_ERROR("water region data rejected: %s; one lake and one river type everywhere", problem);
        return false;
    }
    VF_LOG_INFO("water region data: %d chunks, %u bytes", ChunkCount(), static_cast<unsigned>(size));
    return true;
}

bool WaterRegions::Load(const std::string& path)
{
    std::FILE* file = std::fopen(path.c_str(), "rb");
    if (!file)
    {
        Clear();
        VF_LOG_INFO("no water region data at %s; one lake and one river type everywhere", path.c_str());
        return false;
    }
    std::vector<uint8_t> bytes;
    std::fseek(file, 0, SEEK_END);
    const long size = std::ftell(file);
    std::fseek(file, 0, SEEK_SET);
    if (size > 0 && size <= kMaxFileBytes)
        bytes.resize(static_cast<size_t>(size));
    const size_t read = bytes.empty() ? 0 : std::fread(bytes.data(), 1, bytes.size(), file);
    std::fclose(file);
    return LoadFromMemory(bytes.data(), read);
}

std::vector<WaterRegionChunk> WaterRegions::ChunksOf(int mapId) const
{
    std::vector<WaterRegionChunk> chunks;
    for (const Record& record : m_records)
        if (static_cast<int>(record.key >> kMapShift) == mapId)
        {
            const MapChunkPlace place = PlaceOfKey(record.key);
            chunks.push_back({place.column, place.row, record.foreverLiquidId});
        }
    return chunks;
}

uint32_t WaterRegions::LiquidAt(int mapId, const float* worldPosition) const
{
    const MapChunkPlace place = MapChunkOf(worldPosition);
    if (mapId < 0 || mapId >= kMaxMapId || !OnTheMapGrid(place))
        return 0;
    const uint32_t key = KeyOf(mapId, place);
    const auto found = std::lower_bound(m_records.begin(), m_records.end(), key,
                                        [](const Record& record, uint32_t wanted) { return record.key < wanted; });
    return found != m_records.end() && found->key == key ? found->foreverLiquidId : 0;
}

WaterRegions& GlobalWaterRegions()
{
    static WaterRegions regions;
    return regions;
}
