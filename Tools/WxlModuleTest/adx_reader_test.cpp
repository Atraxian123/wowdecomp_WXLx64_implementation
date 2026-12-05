// Test of the .adx sidecar reader (WoW/Source/WorldClient/AdxFile.cpp) against real converter output.
//
//   Tools/WxlModuleTest/run_adx_tests.sh <folder with 2805.mpx, 2805_*_*.adt, 2805_*_*.adx>
//
// Checks, for every .adx in the folder: it parses; TEXS has as many entries as the converted ADT's MTEX and the same
// paths; every chunk has at least as many layers as the converted ADT's MCNK and the first ones use the same texture
// ids; every layer flagged "uses alpha" decodes to 4096 texels. Then synthetic blobs for the three alpha encodings,
// malformed input, and a bit-flip fuzz over a real file (run it under ASan / UBSan: nothing may read out of bounds).
#include "WoW/Source/WorldClient/AdxFile.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace wxl::adx;

namespace
{
    int g_failed = 0;
    void Check(bool ok, const char* what)
    {
        std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what);
        if (!ok) ++g_failed;
    }

    std::vector<uint8_t> ReadAll(const fs::path& p)
    {
        std::ifstream f(p, std::ios::binary);
        return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    }

    uint32_t Rd32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }

    // Chunk names are stored reversed on disk (MTEX appears as the bytes XETM).
    constexpr uint32_t DiskTag(char a, char b, char c, char d) { return uint32_t(uint8_t(a)) << 24 | uint32_t(uint8_t(b)) << 16 | uint32_t(uint8_t(c)) << 8 | uint32_t(uint8_t(d)); }

    // What the converted (3.3.5a) ADT says about a tile.
    struct Converted
    {
        std::vector<std::string> mtex;
        struct Chunk { uint32_t nLayers = 0; std::vector<uint32_t> textureIds; };
        std::vector<Chunk> chunks;
    };

    bool ParseConverted(const std::vector<uint8_t>& d, Converted& out)
    {
        size_t o = 0;
        while (o + 8 <= d.size())
        {
            const uint32_t tag = Rd32(&d[o]), size = Rd32(&d[o + 4]);
            if (o + 8 + size > d.size()) return false;
            const uint8_t* data = &d[o + 8];
            if (tag == DiskTag('M', 'T', 'E', 'X'))
            {
                size_t s = 0;
                while (s < size)
                {
                    std::string str(reinterpret_cast<const char*>(data + s));
                    if (!str.empty()) out.mtex.push_back(str);
                    s += str.size() + 1;
                }
            }
            else if (tag == DiskTag('M', 'C', 'N', 'K'))
            {
                Converted::Chunk c;
                c.nLayers = Rd32(data + 12);
                const uint32_t ofsLayer = Rd32(data + 0x1C); // from the start of the chunk including its 8 byte header
                if (ofsLayer && ofsLayer + 8 + uint64_t(c.nLayers) * 16 <= size + 8)
                    for (uint32_t i = 0; i < c.nLayers; ++i)
                        c.textureIds.push_back(Rd32(data - 8 + ofsLayer + 8 + i * 16));
                out.chunks.push_back(c);
            }
            o += 8 + size;
        }
        return true;
    }

    std::string Lower(std::string s) { for (char& c : s) c = char(std::tolower(uint8_t(c))); return s; }
    std::string Slash(std::string s) { for (char& c : s) if (c == '\\') c = '/'; return s; }
}

int main(int argc, char** argv)
{
    if (argc < 2) { std::printf("usage: adx_reader_test <folder>\n"); return 2; }
    const fs::path dir = argv[1];

    // ---- synthetic alpha blobs ----
    std::printf("alpha encodings\n");
    {
        uint8_t out[kAlphaTexels];

        std::vector<uint8_t> raw8(4096);
        for (int i = 0; i < 4096; ++i) raw8[i] = uint8_t(i * 7);
        Check(DecodeAlphaBlob(raw8.data(), 4096, AlphaEncoding::Raw8, out) && !std::memcmp(out, raw8.data(), 4096), "raw 8 bit is copied");
        Check(!DecodeAlphaBlob(raw8.data(), 4095, AlphaEncoding::Raw8, out), "raw 8 bit: short blob rejected");

        std::vector<uint8_t> raw4(2048);
        for (int i = 0; i < 2048; ++i) raw4[i] = uint8_t(((i & 15) << 4) | ((i + 1) & 15));
        Check(DecodeAlphaBlob(raw4.data(), 2048, AlphaEncoding::Raw4, out), "raw 4 bit decodes");
        Check(out[0] == (raw4[0] & 15) * 17 && out[1] == (raw4[0] >> 4) * 17, "raw 4 bit: first texel is the LOW nibble, value = nibble * 17");
        Check(out[4094] == (raw4[2047] & 15) * 17 && out[4095] == (raw4[2047] >> 4) * 17, "raw 4 bit: last texel");

        // 4096 texels = 32 fills of 128 (0x80|0x00 count is 0..127, so use 127 + 1 runs): 32 * 128 -> 4096 via 127 + 1 pairs
        std::vector<uint8_t> rle;
        for (int i = 0; i < 32; ++i) { rle.push_back(0x80 | 127); rle.push_back(uint8_t(i)); rle.push_back(0x80 | 1); rle.push_back(uint8_t(i)); }
        Check(DecodeAlphaBlob(rle.data(), uint32_t(rle.size()), AlphaEncoding::Rle, out), "rle fill runs decode");
        Check(out[0] == 0 && out[127] == 0 && out[128] == 1 && out[4095] == 31, "rle fill values land in the right place");

        std::vector<uint8_t> copy;
        for (int i = 0; i < 4096 / 64; ++i) { copy.push_back(64); for (int k = 0; k < 64; ++k) copy.push_back(uint8_t(i + k)); }
        Check(DecodeAlphaBlob(copy.data(), uint32_t(copy.size()), AlphaEncoding::Rle, out) && out[64] == 1 && out[4095] == 63 + 63, "rle copy runs decode");

        std::vector<uint8_t> over = {0x80 | 127, 5};
        for (int i = 0; i < 40; ++i) { over.push_back(0x80 | 127); over.push_back(9); }
        Check(!DecodeAlphaBlob(over.data(), uint32_t(over.size()), AlphaEncoding::Rle, out), "rle: a run that overshoots 4096 is rejected");
        std::vector<uint8_t> trunc = {0x80 | 127, 5};
        Check(!DecodeAlphaBlob(trunc.data(), uint32_t(trunc.size()), AlphaEncoding::Rle, out), "rle: a stream that ends early is rejected");
        std::vector<uint8_t> shortCopy = {64, 1, 2, 3};
        Check(!DecodeAlphaBlob(shortCopy.data(), uint32_t(shortCopy.size()), AlphaEncoding::Rle, out), "rle: a copy run past the end is rejected");

        uint8_t a[kAlphaTexels];
        for (int i = 0; i < 4096; ++i) a[i] = uint8_t(i);
        FixAlphaEdges(a);
        Check(a[63] == a[62] && a[64 * 10 + 63] == a[64 * 10 + 62] && a[64 * 63 + 5] == a[64 * 62 + 5] && a[4095] == a[64 * 62 + 63], "edge fix copies column 62 / row 62");
    }

    std::printf("malformed input\n");
    {
        Container c; TileData t; std::string err;
        Check(!c.Load({}, &err), "empty file rejected");
        std::vector<uint8_t> bad(64, 0);
        Check(!c.Load(std::vector<uint8_t>(bad), &err), "bad magic rejected");
        std::vector<uint8_t> hdr(32, 0);
        uint32_t v[8] = { kMagic, 2, kKindTile, 0, 32, 32, 0, 0 };
        std::memcpy(hdr.data(), v, 32);
        Check(!c.Load(std::vector<uint8_t>(hdr), &err), "unknown version rejected");
        v[1] = 1; v[3] = 1000000;
        std::memcpy(hdr.data(), v, 32);
        Check(!c.Load(std::vector<uint8_t>(hdr), &err), "section count past the file rejected");
        v[3] = 0;
        std::memcpy(hdr.data(), v, 32);
        Check(t.Load(std::vector<uint8_t>(hdr), &err) && t.LayerCount(0) == 0, "a tile with no sections loads, with no layers");
        v[2] = kKindMap;
        std::memcpy(hdr.data(), v, 32);
        Check(!t.Load(std::vector<uint8_t>(hdr), &err), "a map file is not a tile");
    }

    // ---- real data ----
    std::printf("real tiles in %s\n", dir.string().c_str());
    std::vector<fs::path> adx;
    for (auto& e : fs::directory_iterator(dir))
        if (e.path().extension() == ".adx") adx.push_back(e.path());
    Check(!adx.empty(), "found .adx files");

    uint64_t totalLayers = 0, extraLayers = 0, chunksWithExtras = 0, alphaMaps = 0, maxLayers = 0;
    uint64_t enc[3] = {};
    bool sawReference = false;
    uint64_t referenceSum = 0, referenceCount = 0;
    std::vector<uint8_t> fuzzSource;

    for (const fs::path& path : adx)
    {
        fs::path adtPath = path; adtPath.replace_extension(".adt");
        TileData tile; std::string err;
        std::vector<uint8_t> bytes = ReadAll(path);
        if (fuzzSource.empty()) fuzzSource = bytes;
        if (!tile.Load(std::move(bytes), &err)) { std::printf("  [FAIL] %s: %s\n", path.filename().string().c_str(), err.c_str()); ++g_failed; continue; }

        Converted conv;
        const bool haveAdt = fs::exists(adtPath) && ParseConverted(ReadAll(adtPath), conv);
        bool ok = haveAdt && conv.chunks.size() == 256;
        if (!ok) std::printf("    converted ADT: parsed=%d chunks=%zu mtex=%zu\n", int(haveAdt), conv.chunks.size(), conv.mtex.size());
        if (ok)
        {
            ok = conv.mtex.size() == tile.Textures().size();
            for (size_t i = 0; ok && i < conv.mtex.size(); ++i)
                ok = Lower(Slash(conv.mtex[i])) == Lower(Slash(tile.Textures()[i].path));
            if (!ok) std::printf("    texture table differs: ADT MTEX %zu, TEXS %zu\n", conv.mtex.size(), tile.Textures().size());
        }
        bool layersOk = ok, alphaOk = true;
        uint64_t tileSum = 0, tileMaps = 0;
        for (uint32_t ch = 0; ok && ch < 256; ++ch)
        {
            uint32_t n = 0;
            const Layer* layers = tile.Layers(ch, &n);
            const Converted::Chunk& cc = conv.chunks[ch];
            if (n < cc.nLayers) { layersOk = false; std::printf("    chunk %u: sidecar has %u layers, ADT has %u\n", ch, n, cc.nLayers); }
            for (uint32_t i = 0; layersOk && i < cc.textureIds.size() && i < n; ++i)
                if (layers[i].textureId != cc.textureIds[i]) { layersOk = false; std::printf("    chunk %u layer %u: texture id %u vs ADT %u\n", ch, i, layers[i].textureId, cc.textureIds[i]); }
            totalLayers += n;
            if (n > maxLayers) maxLayers = n;
            if (n > cc.nLayers) { ++chunksWithExtras; extraLayers += n - cc.nLayers; }
            for (uint32_t i = 0; i < n; ++i)
            {
                if (layers[i].textureId >= tile.Textures().size()) { layersOk = false; std::printf("    chunk %u layer %u: texture id out of range\n", ch, i); }
                if (layers[i].alphaEncoding < 3) ++enc[layers[i].alphaEncoding];
                const bool wants = (layers[i].flags & kLayerUsesAlpha) != 0;
                uint8_t a[kAlphaTexels];
                const bool decoded = tile.DecodeAlpha(ch, i, a);
                if (wants != decoded) { alphaOk = false; std::printf("    chunk %u layer %u: flag says alpha=%d, decode=%d\n", ch, i, wants, decoded); }
                if (decoded) { ++alphaMaps; ++tileMaps; for (uint32_t k = 0; k < kAlphaTexels; ++k) tileSum += a[k]; }
            }
        }
        std::printf("  %s: %zu textures, %llu alpha maps\n", path.filename().string().c_str(), tile.Textures().size(), (unsigned long long)tileMaps);
        Check(ok && layersOk, "  layers and textures agree with the converted ADT");
        Check(alphaOk, "  every layer flagged 'uses alpha' decodes, no other layer does");
        if (path.filename() == "2805_36_20.adx") { sawReference = true; referenceSum = tileSum; referenceCount = tileMaps; }
    }

    std::printf("summary: %llu layers, up to %llu per chunk, %llu chunks carry layers the stock client cannot draw (%llu layers), %llu alpha maps (raw8 %llu, rle %llu, raw4 %llu)\n",
                (unsigned long long)totalLayers, (unsigned long long)maxLayers, (unsigned long long)chunksWithExtras, (unsigned long long)extraLayers,
                (unsigned long long)alphaMaps, (unsigned long long)enc[0], (unsigned long long)enc[1], (unsigned long long)enc[2]);
    Check(chunksWithExtras > 0, "the sample contains chunks with more layers than the converted ADT");

    if (sawReference) // computed by an independent Python decoder over the same file
        Check(referenceSum == 168525360ull && referenceCount == 498, "2805_36_20: alpha checksum equals the independent Python decoder");

    // ---- the map file ----
    {
        fs::path mpx;
        for (auto& e : fs::directory_iterator(dir)) if (e.path().extension() == ".mpx") mpx = e.path();
        if (!mpx.empty())
        {
            std::printf("map file %s\n", mpx.filename().string().c_str());
            Container c;
            Check(c.Load(ReadAll(mpx)) && c.Kind() == kKindMap, "kind is map");
        }
    }

    // ---- fuzz: flip bytes of a real file, nothing may crash or read out of bounds ----
    if (!fuzzSource.empty())
    {
        std::printf("fuzz\n");
        std::mt19937 rng(12345);
        int loaded = 0, rejected = 0;
        for (int iter = 0; iter < 400; ++iter)
        {
            std::vector<uint8_t> f = fuzzSource;
            const int flips = 1 + int(rng() % 24);
            for (int k = 0; k < flips; ++k)
            {
                // half of the flips hit the first 64 KB (header, directory, tables), the rest anywhere
                const size_t span = (rng() & 1) ? std::min<size_t>(f.size(), 65536) : f.size();
                f[rng() % span] = uint8_t(rng());
            }
            if (iter % 7 == 0) f.resize(rng() % f.size()); // truncation
            TileData t;
            if (!t.Load(std::move(f))) { ++rejected; continue; }
            ++loaded;
            uint8_t a[kAlphaTexels];
            for (uint32_t ch = 0; ch < 256; ++ch)
            {
                uint32_t n = 0;
                const Layer* layers = t.Layers(ch, &n);
                for (uint32_t i = 0; layers && i < n; ++i) t.DecodeAlpha(ch, i, a);
            }
        }
        std::printf("  %d files loaded, %d rejected, no crash\n", loaded, rejected);
        Check(true, "fuzzed files handled");
    }

    std::printf(g_failed ? "FAILED (%d)\n" : "all passed\n", g_failed);
    return g_failed ? 1 : 0;
}
