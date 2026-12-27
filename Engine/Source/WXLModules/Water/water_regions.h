#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

constexpr int kMapGridTiles = 64;
constexpr int kChunksPerTile = 16;
constexpr int kMapGridChunks = kMapGridTiles * kChunksPerTile;
constexpr float kMapGridOriginYards = 17066.666f;
constexpr float kMapChunkYards = 33.333333f;

struct WaterRegionChunk
{
    int column;
    int row;
    uint32_t foreverLiquidId;
};

struct MapChunkPlace
{
    int column;
    int row;
};

MapChunkPlace MapChunkOf(const float* worldPosition);
void MapChunkCentre(const WaterRegionChunk& chunk, float* worldXy);

class WaterRegions
{
public:
    bool Load(const std::string& path);
    bool LoadFromMemory(const uint8_t* bytes, size_t size);
    void Clear() { m_records.clear(); }

    bool Loaded() const { return !m_records.empty(); }
    uint32_t Revision() const { return m_revision; }
    int ChunkCount() const { return static_cast<int>(m_records.size()); }
    std::vector<WaterRegionChunk> ChunksOf(int mapId) const;
    uint32_t LiquidAt(int mapId, const float* worldPosition) const;

private:
    struct Record
    {
        uint32_t key;
        uint32_t foreverLiquidId;
    };

    const char* Parse(const uint8_t* bytes, size_t size);

    uint32_t m_revision = 0;
    std::vector<Record> m_records;
};

WaterRegions& GlobalWaterRegions();
