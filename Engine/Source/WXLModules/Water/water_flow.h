#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

constexpr int kFlowTileTexels = 256;
constexpr int kFlowWindowTiles = 3;
constexpr int kFlowWindowTexels = kFlowTileTexels * kFlowWindowTiles;
constexpr uint8_t kStillFlow = 128;
constexpr float kAdtGridOriginYards = 17066.666f;
constexpr float kAdtTileYards = 533.33333f;

struct FlowTexel
{
    uint8_t red;
    uint8_t green;
};

struct FlowTilePlace
{
    int x;
    int y;
};

struct FlowWindow
{
    int mapId = -1;
    FlowTilePlace first = {};
    bool anyFlow = false;

    bool SamePlace(const FlowWindow& other) const
    {
        return mapId == other.mapId && first.x == other.first.x && first.y == other.first.y;
    }
};

FlowTilePlace FlowTileOf(const float* worldPosition);

class WaterFlowData
{
public:
    bool Load(const std::string& path);
    bool LoadFromMemory(const uint8_t* bytes, size_t size);
    void Clear();

    bool Loaded() const { return !m_tiles.empty(); }
    uint32_t Revision() const { return m_revision; }
    int TileCount() const { return static_cast<int>(m_tiles.size()); }
    bool HasTile(int mapId, int x, int y) const { return FindTile(mapId, x, y) != nullptr; }
    void CopyTile(int mapId, int x, int y, FlowTexel* texels, size_t texelsPerRow) const;
    FlowWindow WindowAround(int mapId, const float* cameraPosition) const;

private:
    struct Tile
    {
        int32_t mapId;
        int32_t x;
        int32_t y;
        uint32_t firstBlock;
        uint8_t movingBlocks[32];
    };

    const Tile* FindTile(int mapId, int x, int y) const;
    const char* Parse(const uint8_t* bytes, size_t size);

    std::vector<Tile> m_tiles;
    std::vector<FlowTexel> m_texels;
    uint32_t m_revision = 0;
};

WaterFlowData& GlobalWaterFlow();
