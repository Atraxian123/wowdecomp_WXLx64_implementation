// See AdxFile.h. Standard library only.
#include "WoW/Source/WorldClient/AdxFile.h"

#include <cstring>

namespace wxl::adx
{
    namespace
    {
        constexpr uint32_t kHeaderSize  = 32;
        constexpr uint32_t kSectionSize = 16;
        constexpr uint32_t kMaxSections = 4096;
        constexpr uint32_t kTextureSize = 32;
        constexpr uint32_t kLayerSize   = 32;
        constexpr uint32_t kChdrEntry   = 128;
        constexpr uint32_t kMaxTextures = 65536;
        constexpr uint32_t kMaxLayers   = kChunksPerTile * 64; // far above anything real (a chunk has at most a few dozen)

        inline uint32_t Rd32(const uint8_t* p)
        {
            uint32_t v;
            std::memcpy(&v, p, 4); // the format is little endian; the client is x86
            return v;
        }

        inline float RdF(const uint8_t* p)
        {
            float v;
            std::memcpy(&v, p, 4);
            return v;
        }

        // a + b <= limit without overflow
        inline bool Fits(uint64_t offset, uint64_t size, uint64_t limit) { return offset + size <= limit; }

        void SetError(std::string* e, const char* msg)
        {
            if (e) *e = msg;
        }
    }

    // ------------------------------------------------------------------------------------------------------------
    // Container
    // ------------------------------------------------------------------------------------------------------------

    bool Container::Load(std::vector<uint8_t>&& file, std::string* error)
    {
        m_file = std::move(file);
        m_sections.clear();
        m_kind = m_stringsOffset = m_stringsSize = 0;

        const uint64_t size = m_file.size();
        if (size < kHeaderSize) { SetError(error, "file shorter than the header"); return false; }

        const uint8_t* h = m_file.data();
        if (Rd32(h + 0) != kMagic)   { SetError(error, "bad magic (not an .adx / .mpx)"); return false; }
        if (Rd32(h + 4) != kVersion) { SetError(error, "unsupported version"); return false; }

        m_kind                 = Rd32(h + 8);
        const uint32_t count   = Rd32(h + 12);
        const uint32_t dirOff  = Rd32(h + 16);
        m_stringsOffset        = Rd32(h + 20);
        m_stringsSize          = Rd32(h + 24);

        if (count > kMaxSections)                                  { SetError(error, "too many sections"); return false; }
        if (!Fits(dirOff, uint64_t(count) * kSectionSize, size))   { SetError(error, "section directory outside the file"); return false; }
        if (!Fits(m_stringsOffset, m_stringsSize, size))           { SetError(error, "string blob outside the file"); return false; }

        m_sections.reserve(count);
        for (uint32_t i = 0; i < count; ++i)
        {
            const uint8_t* e = h + dirOff + uint64_t(i) * kSectionSize;
            SectionInfo s;
            s.id = Rd32(e + 0);
            s.flags = Rd32(e + 4);
            s.offset = Rd32(e + 8);
            s.size = Rd32(e + 12);

            // A bad section is skipped, not fatal: new / unknown sections must never break an old reader.
            if (!Fits(s.offset, s.size, size)) continue;
            m_sections.push_back(s);
        }
        return true;
    }

    const SectionInfo* Container::Find(uint32_t sectionId, uint8_t source) const
    {
        for (const SectionInfo& s : m_sections)
            if (s.id == sectionId && (source == SrcAny || s.Source() == source))
                return &s;
        return nullptr;
    }

    const uint8_t* Container::Payload(const SectionInfo& s) const
    {
        if (!Fits(s.offset, s.size, m_file.size())) return nullptr;
        return m_file.data() + s.offset;
    }

    bool Container::TableEntry(const SectionInfo& s, uint16_t index, const uint8_t** data, uint32_t* size) const
    {
        if (!s.IsTable() || s.size < 4) return false;
        const uint8_t* p = Payload(s);
        if (!p) return false;
        const uint32_t count = Rd32(p);
        if (!Fits(4, uint64_t(count) * 12, s.size)) return false;
        for (uint32_t i = 0; i < count; ++i)
        {
            const uint8_t* e = p + 4 + uint64_t(i) * 12;
            uint16_t idx;
            std::memcpy(&idx, e, 2);
            if (idx != index) continue;
            const uint32_t off = Rd32(e + 4), len = Rd32(e + 8);
            if (!Fits(off, len, s.size)) return false;
            if (data) *data = p + off;
            if (size) *size = len;
            return true;
        }
        return false;
    }

    std::string Container::String(uint32_t offset) const
    {
        if (offset == kNoOffset || offset >= m_stringsSize) return std::string();
        const char* base = reinterpret_cast<const char*>(m_file.data()) + m_stringsOffset;
        const uint32_t avail = m_stringsSize - offset;
        const void* nul = std::memchr(base + offset, 0, avail);
        const uint32_t len = nul ? uint32_t(static_cast<const char*>(nul) - (base + offset)) : avail;
        return std::string(base + offset, len);
    }

    // ------------------------------------------------------------------------------------------------------------
    // Alpha decoding
    // ------------------------------------------------------------------------------------------------------------

    bool DecodeAlphaBlob(const uint8_t* blob, uint32_t size, AlphaEncoding enc, uint8_t* out)
    {
        if (!blob || !out) return false;

        switch (enc)
        {
        case AlphaEncoding::Raw8:
            if (size < kAlphaTexels) return false;
            std::memcpy(out, blob, kAlphaTexels);
            return true;

        case AlphaEncoding::Raw4:
            if (size < kAlphaTexels / 2) return false;
            for (uint32_t i = 0; i < kAlphaTexels / 2; ++i)
            {
                out[2 * i]     = uint8_t((blob[i] & 0x0F) * 17); // first texel: LOW nibble
                out[2 * i + 1] = uint8_t((blob[i] >> 4) * 17);
            }
            return true;

        case AlphaEncoding::Rle:
        {
            // Retail compressed alpha: a control byte, bit 7 = fill (one value byte follows) else copy (n bytes follow),
            // low 7 bits = run length. Decodes to exactly 4096 texels; a run that overshoots is malformed.
            uint32_t in = 0, o = 0;
            while (o < kAlphaTexels)
            {
                if (in >= size) return false;
                const uint8_t control = blob[in++];
                const uint32_t n = control & 0x7F;
                if (control & 0x80)
                {
                    if (in >= size) return false;
                    const uint8_t v = blob[in++];
                    if (o + n > kAlphaTexels) return false;
                    std::memset(out + o, v, n);
                    o += n;
                }
                else
                {
                    if (!Fits(in, n, size) || o + n > kAlphaTexels) return false;
                    std::memcpy(out + o, blob + in, n);
                    in += n;
                    o += n;
                }
            }
            return true;
        }
        }
        return false;
    }

    void FixAlphaEdges(uint8_t* a)
    {
        for (uint32_t y = 0; y < kAlphaSide - 1; ++y)
            a[y * kAlphaSide + 63] = a[y * kAlphaSide + 62];
        std::memcpy(a + 63 * kAlphaSide, a + 62 * kAlphaSide, kAlphaSide);
    }

    // ------------------------------------------------------------------------------------------------------------
    // TileData
    // ------------------------------------------------------------------------------------------------------------

    bool TileData::Load(std::vector<uint8_t>&& file, std::string* error)
    {
        m_textures.clear();
        m_layers.clear();
        m_alpha.clear();
        std::memset(m_first, 0, sizeof(m_first));
        std::memset(m_count, 0, sizeof(m_count));
        std::memset(m_chunkFlags, 0, sizeof(m_chunkFlags));

        Container c;
        if (!c.Load(std::move(file), error)) return false;
        if (c.Kind() != kKindTile) { SetError(error, "not a tile sidecar (.adx)"); return false; }

        // ---- TEXS: optional (a tile without textures has none, and then has no layers either) ----
        if (const SectionInfo* t = c.Find(id::TEXS, SrcTex0))
        {
            const uint8_t* p = c.Payload(*t);
            if (t->size < 8) { SetError(error, "TEXS too short"); return false; }
            const uint32_t n = Rd32(p);
            if (n > kMaxTextures || !Fits(8, uint64_t(n) * kTextureSize, t->size)) { SetError(error, "TEXS table outside the section"); return false; }
            m_textures.resize(n);
            for (uint32_t i = 0; i < n; ++i)
            {
                const uint8_t* e = p + 8 + uint64_t(i) * kTextureSize;
                Texture& tx = m_textures[i];
                tx.fileDataId       = Rd32(e + 0);
                tx.path             = c.String(Rd32(e + 4));
                tx.heightFileDataId = Rd32(e + 8);
                tx.heightPath       = c.String(Rd32(e + 12));
                tx.mtxpFlags        = Rd32(e + 16);
                tx.heightScale      = RdF(e + 20);
                tx.heightOffset     = RdF(e + 24);
                tx.mtxpUnknown      = Rd32(e + 28);
            }
        }

        // ---- CHDR: only the flags are kept ----
        if (const SectionInfo* h = c.Find(id::CHDR))
        {
            if (h->size >= uint64_t(kChunksPerTile) * kChdrEntry)
            {
                const uint8_t* p = c.Payload(*h);
                for (uint32_t i = 0; i < kChunksPerTile; ++i)
                    m_chunkFlags[i] = Rd32(p + uint64_t(i) * kChdrEntry);
            }
        }

        // ---- CLAY + ALPH ----
        const SectionInfo* cl = c.Find(id::CLAY, SrcTex0);
        const SectionInfo* al = c.Find(id::ALPH, SrcTex0);
        if (!cl) return true;                    // no textures on this tile: nothing to draw, but not an error
        if (!al) { SetError(error, "CLAY without ALPH"); return false; }

        const uint8_t* p = c.Payload(*cl);
        const uint64_t tableBytes = 8 + uint64_t(kChunksPerTile) * 8;
        if (cl->size < tableBytes) { SetError(error, "CLAY too short"); return false; }
        const uint32_t total = Rd32(p);
        if (total > kMaxLayers || !Fits(tableBytes, uint64_t(total) * kLayerSize, cl->size)) { SetError(error, "CLAY layer table outside the section"); return false; }

        m_layers.resize(total);
        for (uint32_t i = 0; i < total; ++i)
        {
            const uint8_t* e = p + tableBytes + uint64_t(i) * kLayerSize;
            Layer& l = m_layers[i];
            l.textureId     = Rd32(e + 0);
            l.flags         = Rd32(e + 4);
            l.effectId      = Rd32(e + 8);
            l.alphaOffset   = Rd32(e + 12);
            l.alphaSize     = Rd32(e + 16);
            l.alphaEncoding = Rd32(e + 20);
        }

        for (uint32_t i = 0; i < kChunksPerTile; ++i)
        {
            const uint32_t first = Rd32(p + 8 + uint64_t(i) * 8), n = Rd32(p + 12 + uint64_t(i) * 8);
            if (!Fits(first, n, total)) continue; // leaves count 0: this chunk is simply not extended
            m_first[i] = first;
            m_count[i] = n;
        }

        // The alpha blobs are kept as one compressed block (a copy: the file buffer is released).
        const uint8_t* ap = c.Payload(*al);
        m_alpha.assign(ap, ap + al->size);

        // A layer pointing outside ALPH loses its alpha instead of failing the whole tile.
        for (Layer& l : m_layers)
            if (l.alphaOffset != kNoOffset && !Fits(l.alphaOffset, l.alphaSize, m_alpha.size()))
            {
                l.alphaOffset = kNoOffset;
                l.alphaSize = 0;
            }
        return true;
    }

    const Layer* TileData::Layers(uint32_t chunk, uint32_t* count) const
    {
        if (chunk >= kChunksPerTile || m_count[chunk] == 0)
        {
            if (count) *count = 0;
            return nullptr;
        }
        if (count) *count = m_count[chunk];
        return m_layers.data() + m_first[chunk];
    }

    uint32_t TileData::LayerCount(uint32_t chunk) const
    {
        return chunk < kChunksPerTile ? m_count[chunk] : 0;
    }

    bool TileData::DecodeAlpha(uint32_t chunk, uint32_t layerIndex, uint8_t* out) const
    {
        uint32_t n = 0;
        const Layer* layers = Layers(chunk, &n);
        if (!layers || layerIndex >= n || !out) return false;

        const Layer& l = layers[layerIndex];
        if (!l.HasAlpha() || l.alphaEncoding > uint32_t(AlphaEncoding::Raw4)) return false;
        if (!DecodeAlphaBlob(m_alpha.data() + l.alphaOffset, l.alphaSize, AlphaEncoding(l.alphaEncoding), out)) return false;

        if (!(m_chunkFlags[chunk] & kChunkAlphaIsFull))
            FixAlphaEdges(out);
        return true;
    }
}
