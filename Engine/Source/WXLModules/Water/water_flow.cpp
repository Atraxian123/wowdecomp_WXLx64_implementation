#include "water_flow.h"

#include "log.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace
{
constexpr char kFileMagic[4] = {'V', 'W', 'R', '1'};
constexpr uint32_t kFormatVersion = 1;
constexpr uint32_t kBlockSide = 16;
constexpr uint32_t kBlocksPerSide = kFlowTileTexels / kBlockSide;
constexpr uint32_t kBlocksPerTile = kBlocksPerSide * kBlocksPerSide;
constexpr uint32_t kBlockTexels = kBlockSide * kBlockSide;
constexpr int32_t kMapGridSide = 64;
constexpr long kMaxFileBytes = 32L * 1024 * 1024;

struct Header
{
    char magic[4];
    uint32_t version;
    uint32_t fileSize;
    uint32_t tileCount;
    uint32_t blockCount;
    uint32_t blockSide;
};

static_assert(sizeof(Header) == 24 && sizeof(FlowTexel) == 2, "layout of tools/convert_forever_flow.py");

bool BlockMoves(const uint8_t* movingBlocks, uint32_t block)
{
    return (movingBlocks[block / 8] >> (block % 8)) & 1u;
}

uint32_t MovingBlockCount(const uint8_t* movingBlocks)
{
    uint32_t count = 0;
    for (uint32_t block = 0; block < kBlocksPerTile; ++block)
        count += BlockMoves(movingBlocks, block) ? 1u : 0u;
    return count;
}
}

FlowTilePlace FlowTileOf(const float* worldPosition)
{
    return {static_cast<int>(std::floor((kAdtGridOriginYards - worldPosition[1]) / kAdtTileYards)),
            static_cast<int>(std::floor((kAdtGridOriginYards - worldPosition[0]) / kAdtTileYards))};
}

const char* WaterFlowData::Parse(const uint8_t* bytes, size_t size)
{
    static_assert(sizeof(Tile) == 48, "tile record of tools/convert_forever_flow.py");
    Header header;
    if (!bytes || size < sizeof(header))
        return "shorter than its header";
    std::memcpy(&header, bytes, sizeof(header));
    if (std::memcmp(header.magic, kFileMagic, sizeof(kFileMagic)) != 0)
        return "not a water flow file";
    if (header.version != kFormatVersion || header.blockSide != kBlockSide)
        return "unsupported format version";
    const uint64_t expected = sizeof(Header) + uint64_t{header.tileCount} * sizeof(Tile) +
                              uint64_t{header.blockCount} * kBlockTexels * sizeof(FlowTexel);
    if (header.fileSize != size || expected != size || header.tileCount == 0)
        return "truncated or padded";
    m_tiles.resize(header.tileCount);
    std::memcpy(m_tiles.data(), bytes + sizeof(Header), m_tiles.size() * sizeof(Tile));
    uint32_t nextBlock = 0;
    for (const Tile& tile : m_tiles)
    {
        if (tile.x < 0 || tile.x >= kMapGridSide || tile.y < 0 || tile.y >= kMapGridSide ||
            tile.firstBlock != nextBlock)
            return "a tile leaves the map grid or its blocks are out of order";
        nextBlock += MovingBlockCount(tile.movingBlocks);
    }
    if (nextBlock != header.blockCount)
        return "the tiles do not account for every block";
    m_texels.resize(static_cast<size_t>(header.blockCount) * kBlockTexels);
    if (!m_texels.empty())
        std::memcpy(m_texels.data(), bytes + sizeof(Header) + m_tiles.size() * sizeof(Tile),
                    m_texels.size() * sizeof(FlowTexel));
    return nullptr;
}

bool WaterFlowData::LoadFromMemory(const uint8_t* bytes, size_t size)
{
    ++m_revision;
    if (const char* problem = Parse(bytes, size))
    {
        Clear();
        VF_LOG_ERROR("river flow data rejected: %s; rivers stay still", problem);
        return false;
    }
    VF_LOG_INFO("river flow data: %d tiles, %u bytes", TileCount(), static_cast<unsigned>(size));
    return true;
}

bool WaterFlowData::Load(const std::string& path)
{
    std::FILE* file = std::fopen(path.c_str(), "rb");
    if (!file)
    {
        Clear();
        VF_LOG_INFO("no river flow data at %s; rivers stay still", path.c_str());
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

void WaterFlowData::Clear()
{
    m_tiles.clear();
    m_texels.clear();
}

const WaterFlowData::Tile* WaterFlowData::FindTile(int mapId, int x, int y) const
{
    for (const Tile& tile : m_tiles)
        if (tile.mapId == mapId && tile.x == x && tile.y == y)
            return &tile;
    return nullptr;
}

void WaterFlowData::CopyTile(int mapId, int x, int y, FlowTexel* texels, size_t texelsPerRow) const
{
    for (int row = 0; row < kFlowTileTexels; ++row)
        std::fill_n(texels + row * texelsPerRow, kFlowTileTexels, FlowTexel{kStillFlow, kStillFlow});
    const Tile* tile = FindTile(mapId, x, y);
    if (!tile)
        return;
    const FlowTexel* source = m_texels.data() + static_cast<size_t>(tile->firstBlock) * kBlockTexels;
    for (uint32_t block = 0; block < kBlocksPerTile; ++block)
    {
        if (!BlockMoves(tile->movingBlocks, block))
            continue;
        FlowTexel* corner = texels + (block / kBlocksPerSide) * kBlockSide * texelsPerRow +
                            (block % kBlocksPerSide) * kBlockSide;
        for (uint32_t row = 0; row < kBlockSide; ++row, source += kBlockSide)
            std::copy_n(source, kBlockSide, corner + row * texelsPerRow);
    }
}

FlowWindow WaterFlowData::WindowAround(int mapId, const float* cameraPosition) const
{
    const FlowTilePlace centre = FlowTileOf(cameraPosition);
    FlowWindow window;
    window.mapId = mapId;
    window.first = {centre.x - kFlowWindowTiles / 2, centre.y - kFlowWindowTiles / 2};
    for (int y = 0; y < kFlowWindowTiles; ++y)
        for (int x = 0; x < kFlowWindowTiles; ++x)
            window.anyFlow = window.anyFlow || HasTile(mapId, window.first.x + x, window.first.y + y);
    return window;
}

WaterFlowData& GlobalWaterFlow()
{
    static WaterFlowData data;
    return data;
}
