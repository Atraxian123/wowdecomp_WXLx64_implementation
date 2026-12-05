// Reader for the .adx (tile) / .mpx (map) sidecar files written by the WarcraftXL retail -> 3.3.5a converter.
// Format reference: adx_format_reference.md (WarcraftXL converter, AdtSidecarFormat.h).
//
// This file has NO engine dependencies (standard library only), so it can be unit tested outside the client:
// see Tools/WxlModuleTest/adx_reader_test.cpp and run_adx_tests.sh.
//
// Everything read from a file is bounds checked: a truncated or hostile file makes Load() fail (or makes one
// chunk / layer unusable), it never reads outside the buffer.
//
// What a TileData keeps, and what it throws away
// ----------------------------------------------
// A tile .adx is 1.5 - 2.7 MB, mostly _lod data and alpha maps. The terrain renderer needs only:
//   TEXS  the texture table (paths, height textures, MTXP data)
//   CLAY  every MCLY layer of every chunk (no 4 / 8 layer cap)
//   ALPH  the unreduced alpha maps (kept compressed, decoded one layer at a time on request)
//   CHDR  only the 32-bit MCNK flags of each chunk (bit 0x8000 = alpha map is already the full 64x64)
// Every other section is dropped after parsing; use Container directly when you need one of them.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace wxl::adx
{
    constexpr uint32_t kMagic       = 0x58415857; // "WXAX" read as a little endian u32
    constexpr uint32_t kVersion     = 1;
    constexpr uint32_t kKindTile    = 1;
    constexpr uint32_t kKindMap     = 2;
    constexpr uint32_t kChunksPerTile = 256;
    constexpr uint32_t kAlphaSide   = 64;
    constexpr uint32_t kAlphaTexels = kAlphaSide * kAlphaSide; // 4096
    constexpr uint32_t kNoOffset    = 0xFFFFFFFFu;

    /// Section ids are the chunk name packed like the converter's FourCC: 'abcd' -> (a<<24)|(b<<16)|(c<<8)|d.
    constexpr uint32_t FourCC(char a, char b, char c, char d)
    {
        return (uint32_t(uint8_t(a)) << 24) | (uint32_t(uint8_t(b)) << 16) | (uint32_t(uint8_t(c)) << 8) | uint32_t(uint8_t(d));
    }

    namespace id
    {
        constexpr uint32_t TEXS = FourCC('T', 'E', 'X', 'S');
        constexpr uint32_t CHDR = FourCC('C', 'H', 'D', 'R');
        constexpr uint32_t CLAY = FourCC('C', 'L', 'A', 'Y');
        constexpr uint32_t ALPH = FourCC('A', 'L', 'P', 'H');
        constexpr uint32_t MH2O = FourCC('M', 'H', '2', 'O');
        constexpr uint32_t MPHD = FourCC('M', 'P', 'H', 'D');
    }

    /// ADXSection::flags bits 0-3.
    enum Source : uint8_t
    {
        SrcRoot = 0, SrcTex0 = 1, SrcObj0 = 2, SrcObj1 = 3, SrcLod = 4, SrcWdt = 5,
        SrcWdl = 6, SrcLgt = 7, SrcFogs = 8, SrcMpv = 9, SrcOcc = 10, SrcTex = 11,
        SrcAny = 0xFF, // Find(): do not filter on the source file
    };

    struct SectionInfo
    {
        uint32_t id = 0;
        uint32_t flags = 0;
        uint32_t offset = 0;
        uint32_t size = 0;
        uint8_t  Source() const { return uint8_t(flags & 0xF); }
        bool     IsTable() const { return (flags & 0x10) != 0; }
    };

    /// The common container: header, section directory, string blob. Used for .adx and .mpx alike.
    class Container
    {
    public:
        /// Takes ownership of the file contents. False (and *error filled) when the magic / version / directory is bad.
        bool Load(std::vector<uint8_t>&& file, std::string* error = nullptr);

        uint32_t Kind() const { return m_kind; }
        const std::vector<SectionInfo>& Sections() const { return m_sections; }

        /// First section with this id (and source, unless SrcAny). nullptr when absent.
        const SectionInfo* Find(uint32_t id, uint8_t source = SrcAny) const;

        /// Payload of a section; nullptr only if the section is not from this container.
        const uint8_t* Payload(const SectionInfo& s) const;

        /// Entry `index` of an indexed blob table section (flag 0x10); false if absent or malformed.
        bool TableEntry(const SectionInfo& s, uint16_t index, const uint8_t** data, uint32_t* size) const;

        /// NUL terminated string from the string blob; "" for kNoOffset or an offset outside the blob.
        std::string String(uint32_t offset) const;

        const std::vector<uint8_t>& Bytes() const { return m_file; }

    private:
        std::vector<uint8_t>     m_file;
        std::vector<SectionInfo> m_sections;
        uint32_t                 m_kind = 0;
        uint32_t                 m_stringsOffset = 0;
        uint32_t                 m_stringsSize = 0;
    };

    /// One entry of TEXS. Entry i is the texture of textureId i in every layer, in the .adx and in the converted ADT's MTEX.
    struct Texture
    {
        uint32_t    fileDataId = 0;       // MDID (0 when the tile names the texture through MTEX)
        std::string path;                 // "" when the FileDataID is not in the listfile
        uint32_t    heightFileDataId = 0; // MHID, 0 = none
        std::string heightPath;
        uint32_t    mtxpFlags = 0;        // unmasked MTXP flags
        float       heightScale = 0.0f;
        float       heightOffset = 1.0f;
        uint32_t    mtxpUnknown = 0;

        /// MTXP bits 4-7. In the retail data this is log2(texture size / 256): 512 px = 1, 1024 px = 2, 2048 px = 3.
        /// The renderer does not apply it yet (see TerrainSidecar.cpp).
        uint32_t UvScaleExponent() const { return (mtxpFlags >> 4) & 0xF; }
    };

    enum class AlphaEncoding : uint32_t
    {
        Raw8 = 0,   // 4096 bytes, 64x64 row major
        Rle = 1,    // retail compressed stream, verbatim; decodes to 4096 bytes
        Raw4 = 2,   // 2048 bytes, first texel in the LOW nibble, texel = nibble * 17
    };

    constexpr uint32_t kLayerUsesAlpha   = 0x100;
    constexpr uint32_t kLayerCompressed  = 0x200;
    constexpr uint32_t kChunkAlphaIsFull = 0x8000; // MCNK flag do_not_fix_alpha_map

    struct Layer
    {
        uint32_t textureId = 0;
        uint32_t flags = 0;        // MCLY flags, all 32 bits
        uint32_t effectId = 0;     // ground effect id, not clamped
        uint32_t alphaOffset = kNoOffset;
        uint32_t alphaSize = 0;
        uint32_t alphaEncoding = 0;
        bool     HasAlpha() const { return alphaOffset != kNoOffset && alphaSize != 0; }
    };

    class TileData
    {
    public:
        /// Parses a tile .adx. Fails for a map (.mpx) file, or when TEXS / CLAY / ALPH is missing or malformed.
        bool Load(std::vector<uint8_t>&& file, std::string* error = nullptr);

        const std::vector<Texture>& Textures() const { return m_textures; }

        /// Layers of chunk n (0..255, order of appearance, IndexX = n % 16, IndexY = n / 16), in MCLY order.
        /// Count is 0 for a chunk whose layer range did not validate.
        const Layer* Layers(uint32_t chunk, uint32_t* count) const;
        uint32_t     LayerCount(uint32_t chunk) const;

        /// MCNK flags of the retail chunk header (0 when CHDR is missing).
        uint32_t ChunkFlags(uint32_t chunk) const { return chunk < kChunksPerTile ? m_chunkFlags[chunk] : 0; }

        /// Decodes the alpha of one layer to 64x64 8 bit (out must hold kAlphaTexels bytes). Layer 0 of a chunk has no
        /// alpha map normally; for any layer without one this returns false. When the chunk's MCNK flag 0x8000 is clear
        /// the retail data is the old 63x63 layout and the usual edge fix is applied.
        bool DecodeAlpha(uint32_t chunk, uint32_t layerIndex, uint8_t* out) const;

        size_t AlphaBytes() const { return m_alpha.size(); }

    private:
        std::vector<Texture>  m_textures;
        std::vector<Layer>    m_layers;
        uint32_t              m_first[kChunksPerTile] = {};
        uint32_t              m_count[kChunksPerTile] = {};
        uint32_t              m_chunkFlags[kChunksPerTile] = {};
        std::vector<uint8_t>  m_alpha;
    };

    /// Decodes one alpha blob (any encoding) to 4096 bytes without the edge fix. Exposed for tests.
    bool DecodeAlphaBlob(const uint8_t* blob, uint32_t size, AlphaEncoding enc, uint8_t* out);

    /// The "old 63x63 layout" fix: copies column 62 into 63 and row 62 into 63.
    void FixAlphaEdges(uint8_t* alpha4096);
}
