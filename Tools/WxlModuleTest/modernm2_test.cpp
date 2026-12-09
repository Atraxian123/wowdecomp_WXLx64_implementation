// Host-side test of the modern M2 reader: the client's adapter (Engine/Source/Model2/ModernM2/ModernM2.cpp, built here
// against the real M2Data / CM2Shared headers) in front of the module (Engine/Source/WXLModules/ModernM2), which the
// test loads as a shared library through the C ABI exactly as the client's loader would, behind a fake core table.
// Build and run it with run_modernm2_tests.sh. It builds synthetic MD21 files and skins, so it needs no game data.
#include <cstdarg>
#include <initializer_list>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include <dlfcn.h>

#include "Engine/Source/Model2/ModernM2/ModernM2.h"
#include "Engine/Source/Model2/ModernM2/FlightAnim.h"
#include "Engine/Source/WXL/Services.h"
#include "Engine/Source/WXL/Log.h"
#define WXL_ALLOW_32BIT_HEADER 1
#include "Engine/Source/WXL/Sdk/wxl_listfile_api.h"
#include "Engine/Source/WXL/Sdk/wxl_modernm2_api.h"

// ---- stubs for engine services the module calls
namespace SIMD
{
    void* AllocA16(uint32_t size, const char*, int32_t) { return std::aligned_alloc(16, (size + 15) & ~15u); }
    void FreeA16(void* p) { std::free(p); }
}
void* OsAllocNear(const void*, size_t size) { return std::aligned_alloc(16, (size + 15) & ~size_t(15)); }
void OsFreeNear(void* p) { std::free(p); }
namespace wxl
{
    void LogCat(const char* cat, const char* fmt, ...)
    {
        std::printf("    [log %s] ", cat); va_list a; va_start(a, fmt); std::vprintf(fmt, a); va_end(a); std::printf("\n");
    }
    bool LogThrottle(const char*, unsigned, unsigned) { return true; }
}

static int g_fail = 0, g_pass = 0;
#define CHECK(c, msg) do { if (c) { ++g_pass; std::printf("  [ok] %s\n", msg); } else { ++g_fail; std::printf("  [FAIL] %s  (%s:%d)\n", msg, __FILE__, __LINE__); } } while (0)

// ---- fake listfile service
static int FakeResolve(uint32_t id, uint32_t kind, char* out, size_t cap)
{
    if (id == 100) { std::snprintf(out, cap, "world\\generic\\tex100.blp"); return WXL_LISTFILE_FOUND; }
    std::snprintf(out, cap, "WXL\\NotFound%s", kind == WXL_LISTFILE_TEXTURE ? ".blp" : "");
    return WXL_LISTFILE_NOTFOUND;
}
static WxlListfileServices g_listfile = { sizeof(WxlListfileServices), nullptr, &FakeResolve, nullptr, nullptr, nullptr, nullptr };

// ---- synthetic file builders
static void Put32(std::vector<uint8_t>& v, size_t at, uint32_t x) { std::memcpy(&v[at], &x, 4); }
static void Put16(std::vector<uint8_t>& v, size_t at, uint16_t x) { std::memcpy(&v[at], &x, 2); }
static void PutF(std::vector<uint8_t>& v, size_t at, float x) { std::memcpy(&v[at], &x, 4); }
static uint32_t Get32(const uint8_t* p) { uint32_t x; std::memcpy(&x, p, 4); return x; }
static uint16_t Get16(const uint8_t* p) { uint16_t x; std::memcpy(&x, p, 2); return x; }
static float GetF(const uint8_t* p) { float x; std::memcpy(&x, p, 4); return x; }

struct Fixture
{
    std::vector<uint8_t> file;
    uint32_t partOff, camOff, seqOff, matOff, texOff, lookupOff;
};

static Fixture BuildModernFile(uint32_t version)
{
    const uint32_t hdr = sizeof(M2Data);
    const uint32_t seqOff = hdr, seqBytes = 6 * sizeof(M2Sequence);
    const uint32_t matOff = seqOff + seqBytes, matBytes = 2 * sizeof(M2Material);
    const uint32_t texOff = matOff + matBytes, texBytes = 3 * sizeof(M2Texture);
    const uint32_t partOff = (texOff + texBytes + 15) & ~15u, partBytes = 2 * 0x1FC;
    const uint32_t camOff = partOff + partBytes, camBytes = 2 * 0x74;
    const uint32_t lookupOff = camOff + camBytes, lookupBytes = 600 * 2;
    const uint32_t bodySize = lookupOff + lookupBytes;

    Fixture f;
    f.partOff = partOff; f.camOff = camOff; f.seqOff = seqOff; f.matOff = matOff; f.texOff = texOff; f.lookupOff = lookupOff;
    std::vector<uint8_t> body(bodySize, 0);
    Put32(body, 0, 0x3032444D);                 // 'MD20'
    Put32(body, offsetof(M2Data, m_version), version);
    auto setArr = [&](size_t at, uint32_t count, uint32_t off) { Put32(body, at, count); Put32(body, at + 4, off); };
    setArr(offsetof(M2Data, m_sequences), 6, seqOff);
    setArr(offsetof(M2Data, m_sequenceIdxHashById), 600, lookupOff);
    setArr(offsetof(M2Data, m_materials), 2, matOff);
    setArr(offsetof(M2Data, m_textures), 3, texOff);
    setArr(offsetof(M2Data, m_particles), 2, partOff);
    setArr(offsetof(M2Data, m_cameras), 2, camOff);
    Put32(body, offsetof(M2Data, m_numSkinProfiles), 7); // LDV1-era count, must be clamped

    // sequences: #0 inline keys, #1 external (flags 0), source id 564 -> client 37, packed blend in|out
    auto* seqs = reinterpret_cast<M2Sequence*>(&body[seqOff]);
    seqs[0].m_id = 0;   seqs[0].m_flags = 0x20; seqs[0].m_blendTime = 0x00030002;
    seqs[1].m_id = 564; seqs[1].m_flags = 0x00; seqs[1].m_blendTime = 0x00050004;
    seqs[2].m_id = 548; seqs[2].m_flags = 0x20;   // source flight idle
    seqs[3].m_id = 562; seqs[3].m_flags = 0x20;   // source flight backwards
    seqs[4].m_id = 41;  seqs[4].m_flags = 0x20;   // a native swim idle the model keeps
    seqs[5].m_id = 700; seqs[5].m_flags = 0x20;   // a modern id with no client counterpart: the table covers it now
    {   // the id lookup: direct-indexed, as modern files write it
        uint16_t* lk = reinterpret_cast<uint16_t*>(&body[lookupOff]);
        for (int i = 0; i < 600; ++i) lk[i] = 0xFFFF;
        lk[0] = 0; lk[564] = 1; lk[548] = 2; lk[562] = 3; lk[41] = 4;
    }
    auto* mats = reinterpret_cast<M2Material*>(&body[matOff]);
    mats[0].m_flags = 0xFFFF; mats[0].m_blendMode = 9;
    mats[1].m_flags = 0x0003; mats[1].m_blendMode = 2;
    auto* texs = reinterpret_cast<M2Texture*>(&body[texOff]);
    texs[0].m_type = 0; texs[1].m_type = 0; texs[2].m_type = 11;

    // particles (modern stride): flags at +4, texture at +0x16, marker at +0x10
    for (uint32_t i = 0; i < 2; ++i)
    {
        const size_t r = partOff + i * 0x1FC;
        Put32(body, r + 0x10, 0xA0A00000u + i);
        Put32(body, r + 0x1D8, 0xBEEF0000u + i);                  // last client-shape dword
        Put32(body, r + 0x1DC, 0xDEAD0000u + i);                  // trailing multi-texture block
    }
    Put32(body, partOff + 4, 0x10000000);                          // multi-texture flag
    Put16(body, partOff + 0x16, 2 | (1 << 5) | (3 << 10));         // packed layers: first = 2
    Put16(body, partOff + 0x1FC + 0x16, 1);

    // cameras (modern stride): type, far, near, body marker, trailing fov track (empty)
    for (uint32_t i = 0; i < 2; ++i)
    {
        const size_t r = camOff + i * 0x74;
        Put32(body, r + 0x00, 1 + i);                 // type
        PutF(body, r + 0x04, 100.0f + i);             // far
        PutF(body, r + 0x08, 0.5f + i);               // near
        Put32(body, r + 0x0C, 0xC0DE0000u + i);       // first body dword
        Put32(body, r + 0x0C + 0x50, 0xFACE0000u + i); // last body dword
    }

    // container: MD21 chunk then TXID
    auto& out = f.file;
    auto chunk = [&](const char* tag, const std::vector<uint8_t>& payload)
    {
        const size_t at = out.size(); out.resize(at + 8 + payload.size());
        std::memcpy(&out[at], tag, 4); Put32(out, at + 4, static_cast<uint32_t>(payload.size()));
        std::memcpy(&out[at + 8], payload.data(), payload.size());
    };
    chunk("MD21", body);
    std::vector<uint8_t> txid(12); Put32(txid, 0, 100); Put32(txid, 4, 200); Put32(txid, 8, 300);
    chunk("TXID", txid);
    return f;
}

static CM2Shared* MakeShared(const std::vector<uint8_t>& file, const char* name)
{
    void* mem = std::calloc(1, sizeof(CM2Shared));
    auto* sh = static_cast<CM2Shared*>(mem);
    sh->m_data = static_cast<M2Data*>(SIMD::AllocA16(static_cast<uint32_t>(file.size()), __FILE__, __LINE__));
    std::memcpy(sh->m_data, file.data(), file.size());
    sh->m_fileSize = static_cast<uint32_t>(file.size());
    std::snprintf(sh->m_fileName, sizeof sh->m_fileName, "%s", name);
    return sh;
}


// ---- the fake core the module is loaded into: just the table members the module uses
static void FakeApiLog(const char* category, const char* message) { std::printf("    [module %s] %s\n", category, message); }
static int FakeRegisterService(const char* name, const void* table, size_t size) { return wxl::services::Register(name, table, size) ? 0 : 1; }
static const void* FakeGetService(const char* name, size_t* size) { return wxl::services::Get(name, size); }
static int FakeLogThrottle(const char*, unsigned, unsigned) { return 1; }

static void* g_moduleHandle = nullptr;
typedef void (*ShutdownFn)(void);

/// dlopen the module, check its ABI and init it the way wxl::api::LoadModules does.
static bool LoadModule(const char* path)
{
    g_moduleHandle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!g_moduleHandle) { std::printf("  [FAIL] dlopen: %s\n", dlerror()); return false; }
    auto abi  = reinterpret_cast<WxlModuleAbiVersionFn>(dlsym(g_moduleHandle, "WxlModuleAbiVersion"));
    auto init = reinterpret_cast<WxlModuleInitFn>(dlsym(g_moduleHandle, "WxlModuleInit"));
    if (!abi || !init || abi() != WXL_ABI_VERSION) { std::printf("  [FAIL] not a module / wrong ABI\n"); return false; }

    static WxlApi api = {};
    api.abiVersion      = WXL_ABI_VERSION;
    api.structSize      = sizeof(WxlApi);
    api.log             = &FakeApiLog;
    api.logThrottle     = &FakeLogThrottle;
    api.registerService = &FakeRegisterService;
    api.getService      = &FakeGetService;
    WxlModuleInfo info = {};
    info.structSize = sizeof(info);
    const int rc = init(&api, &info);
    CHECK(rc == 0, "module init accepted");
    CHECK(std::strcmp(info.name, "modernm2") == 0, "module names itself modernm2");
    return rc == 0;
}

static void TestModuleLifecycle()
{
    std::printf("module lifecycle\n");
    size_t size = 0;
    CHECK(!wxl::services::Get(WXL_SERVICE_MODERNM2, &size) && !wxl::modernm2::ModuleLoaded(), "before the module loads: no service");

    // An MD21 file with no module: refused like an absent file, nothing swapped, no state.
    std::vector<uint8_t> md21(64, 0);
    std::memcpy(md21.data(), "MD21", 4);
    CM2Shared* shared = MakeShared(md21, "Creature\\Test\\NoModule.m2");
    M2Data* before = shared->m_data;
    CHECK(wxl::modernm2::PrepareLoad(shared) == wxl::modernm2::LoadResult::Failed && shared->m_data == before && !shared->m_wxl,
          "no module: an MD21 file is refused and left untouched");
    std::vector<uint8_t> flat(64, 0);
    CM2Shared* stock = MakeShared(flat, "Creature\\Test\\Stock.m2");
    CHECK(wxl::modernm2::PrepareLoad(stock) == wxl::modernm2::LoadResult::NotModern, "no module: a stock model is not affected");
    SIMD::FreeA16(shared->m_data); std::free(shared);
    SIMD::FreeA16(stock->m_data);  std::free(stock);
}

static void TestLoad()
{
    std::printf("modern container load\n");
    wxl::services::Register(WXL_SERVICE_LISTFILE, &g_listfile, sizeof g_listfile);

    Fixture f = BuildModernFile(272);
    CM2Shared* sh = MakeShared(f.file, "Creature\\Test\\Test.m2");
    auto result = wxl::modernm2::PrepareLoad(sh);
    CHECK(result == wxl::modernm2::LoadResult::Modern, "container recognized");
    const uint8_t* b = reinterpret_cast<const uint8_t*>(sh->m_data);
    CHECK(Get32(b) == 0x3032444D && Get32(b + offsetof(M2Data, m_version)) == 272, "flat MD20 body at base, version kept");
    CHECK(sh->m_fileSize == f.lookupOff + 600 * 2, "file size is the body size (container header and trailing chunks dropped)");
    CHECK(sh->m_data->m_numSkinProfiles == 1, "oversized skin-profile count clamped");

    const auto* seqs = reinterpret_cast<const M2Sequence*>(b + f.seqOff);
    CHECK(seqs[0].m_blendTime == 0x0002 && seqs[1].m_blendTime == 0x0004, "split blend times masked to the single value");
    CHECK(seqs[1].m_id == 37, "source anim id 564 remapped to client 37");
    CHECK(seqs[2].m_id == 270 && seqs[3].m_id == 274, "source flight ids 548 / 562 filed under the flight twins 0x10E / 0x112");
    CHECK(seqs[4].m_id == 41, "the model's own swim idle is left alone (flight does not replace swim)");
    CHECK(seqs[5].m_id == 700, "a modern id above the old table keeps its own number (ANIM_COUNT covers it now)");
    {
        const uint16_t* lk = reinterpret_cast<const uint16_t*>(b + f.lookupOff);
        CHECK(lk[270] == 2 && lk[274] == 3, "id lookup points the flight twins at the flight sequences");
        CHECK(lk[41] == 4, "id lookup still points swim idle at the swim sequence");
    }
    const auto* mats = reinterpret_cast<const M2Material*>(b + f.matOff);
    CHECK(mats[0].m_blendMode == 4 && (mats[0].m_flags & 0x5) == 0x5 && (mats[0].m_flags & ~0x1Fu) == 0, "out-of-table blend mode clamped to Add, flags masked");
    CHECK(mats[1].m_blendMode == 2 && mats[1].m_flags == 3, "in-range material untouched");

    // particles: shrunk to the client stride in place
    const uint8_t* p0 = b + f.partOff;
    const uint8_t* p1 = b + f.partOff + 0x1DC;
    CHECK(Get32(p0 + 0x10) == 0xA0A00000u && Get32(p1 + 0x10) == 0xA0A00001u, "particle records re-strided to 0x1DC");
    CHECK(Get32(p1 + 0x1D8) == 0xBEEF0001u, "second particle's last client dword carried");
    CHECK(Get16(p0 + 0x16) == 2, "multi-texture packed id reduced to its first layer");
    CHECK(Get16(p1 + 0x16) == 1, "single-texture id untouched");

    // cameras: fov float inserted, body shifted one float
    const uint8_t* c0 = b + f.camOff;
    const uint8_t* c1 = b + f.camOff + 0x64;
    CHECK(Get32(c0) == 1 && Get32(c1) == 2, "camera types carried");
    CHECK(GetF(c0 + 0x08) == 100.0f && GetF(c0 + 0x0C) == 0.5f, "camera far/near clip moved to the client slots");
    CHECK(GetF(c0 + 0x04) > 0.78f && GetF(c0 + 0x04) < 0.79f, "camera with no addressable fov key gets the 45-degree default");
    CHECK(Get32(c0 + 0x10) == 0xC0DE0000u && Get32(c1 + 0x10) == 0xC0DE0001u, "camera track bodies re-strided to 0x64");
    CHECK(Get32(c1 + 0x10 + 0x50) == 0xFACE0001u, "second camera body complete");

    // TXID -> listfile
    char path[260];
    M2Texture hard{}; hard.m_type = 0; M2Texture dyn{}; dyn.m_type = 11;
    CHECK(wxl::modernm2::TextureName(sh, 0, hard, path, sizeof path) && std::strcmp(path, "world\\generic\\tex100.blp") == 0, "TXID[0] resolved through the listfile service");
    CHECK(wxl::modernm2::TextureName(sh, 1, hard, path, sizeof path) && std::strcmp(path, "WXL\\NotFound.blp") == 0, "unknown id yields the listfile's not-found texture name");
    CHECK(!wxl::modernm2::TextureName(sh, 2, dyn, path, sizeof path), "dynamic texture slot is not given a file");
    CHECK(!wxl::modernm2::TextureName(sh, 5, hard, path, sizeof path), "index past the TXID list: no answer");

    wxl::modernm2::Destroy(sh);
    SIMD::FreeA16(sh->m_data);
    std::free(sh);

    // refusals
    std::printf("refusals\n");
    Fixture bad = BuildModernFile(264 + 3);                         // 267: outside the window
    CM2Shared* s2 = MakeShared(bad.file, "x.m2");
    CHECK(wxl::modernm2::PrepareLoad(s2) == wxl::modernm2::LoadResult::Failed, "version outside the window refused");
    std::free(s2->m_data); std::free(s2);

    std::vector<uint8_t> stock(64, 0); Put32(stock, 0, 0x3032444D);
    CM2Shared* s3 = MakeShared(stock, "stock.m2");
    CHECK(wxl::modernm2::PrepareLoad(s3) == wxl::modernm2::LoadResult::NotModern && !s3->m_wxl, "plain MD20 left alone, no state");
    std::free(s3->m_data); std::free(s3);

    Fixture trunc = BuildModernFile(272); trunc.file.resize(trunc.file.size() / 2);
    CM2Shared* s4 = MakeShared(trunc.file, "t.m2");
    CHECK(wxl::modernm2::PrepareLoad(s4) == wxl::modernm2::LoadResult::Failed, "truncated container refused");
    std::free(s4->m_data); std::free(s4);
}

// ---- skin
struct SkinFixture { std::vector<uint8_t> block; };

static SkinFixture BuildSkin(uint32_t verts, uint32_t indices, uint32_t sections, uint32_t batches)
{
    const uint32_t hdr = sizeof(M2SkinProfile);
    size_t at = (hdr + 15) & ~15u;
    const size_t offV = at;  at += verts * 2;       at = (at + 15) & ~15u;
    const size_t offI = at;  at += indices * 2;     at = (at + 15) & ~15u;
    const size_t offB = at;  at += verts * 4;       at = (at + 15) & ~15u;
    const size_t offS = at;  at += sections * sizeof(M2SkinSection); at = (at + 15) & ~15u;
    const size_t offT = at;  at += batches * sizeof(M2Batch);        at = (at + 15) & ~15u;
    SkinFixture f; f.block.assign(at, 0);
    auto* sk = reinterpret_cast<M2SkinProfile*>(f.block.data());
    sk->m_magic = 0x4E494B53;
    sk->m_vertices.m_count = verts;  sk->m_vertices.Set(reinterpret_cast<uint16_t*>(&f.block[offV]));
    sk->m_indices.m_count = indices; sk->m_indices.Set(reinterpret_cast<uint16_t*>(&f.block[offI]));
    sk->m_bones.m_count = verts;     sk->m_bones.Set(reinterpret_cast<ubyte4*>(&f.block[offB]));
    sk->m_skinSections.m_count = sections; sk->m_skinSections.Set(reinterpret_cast<M2SkinSection*>(&f.block[offS]));
    sk->m_batches.m_count = batches; sk->m_batches.Set(reinterpret_cast<M2Batch*>(&f.block[offT]));
    sk->m_boneCountMax = 256;
    return f;
}

static void TestSkinSplit()
{
    std::printf("skin finalize: bone split + modern contract\n");
    Fixture f = BuildModernFile(272);
    CM2Shared* sh = MakeShared(f.file, "Creature\\Big\\Big.m2");
    CHECK(wxl::modernm2::PrepareLoad(sh) == wxl::modernm2::LoadResult::Modern, "loaded");
    M2Data* md = sh->m_data;

    // relocate the arrays the finalize reads (what the stock walk does), and give the model 100 bone combos
    uint8_t* base = reinterpret_cast<uint8_t*>(md);
    const uint32_t reserve = (sh->m_fileSize + 15) & ~15u;
    (void)reserve;
    md->m_materials.Relocate(base);
    md->m_textures.Relocate(base);
    // bone combos live in the body's own tail would need a larger fixture: park them in a malloc'd region by
    // using a far block the way the reader does, here simply through the reserve at the end of the model block
    // (the reader's reserve starts after the body; take the last 512 bytes so it cannot collide).
    uint16_t* combos = reinterpret_cast<uint16_t*>(base + reserve + 4096 - 256);
    for (int i = 0; i < 100; ++i) combos[i] = static_cast<uint16_t>(i + 10);
    md->m_boneCombos.m_count = 100; md->m_boneCombos.Set(combos);

    const uint32_t V = 300, T = 100; // 100 triangles over 300 vertices
    SkinFixture sf = BuildSkin(V, T * 3, 1, 2);
    auto* sk = reinterpret_cast<M2SkinProfile*>(sf.block.data());
    for (uint32_t i = 0; i < V; ++i)
    {
        sk->m_vertices.Data()[i] = static_cast<uint16_t>(i);
        ubyte4& b = sk->m_bones.Data()[i];
        for (int j = 0; j < 4; ++j) b.b[j] = static_cast<uint8_t>((i + j * 7) % 100);
    }
    for (uint32_t i = 0; i < T * 3; ++i) sk->m_indices.Data()[i] = static_cast<uint16_t>(i);
    M2SkinSection& sec = sk->m_skinSections.Data()[0];
    sec.m_vertexCount = V; sec.m_indexCount = T * 3; sec.m_boneCount = 100; sec.m_boneComboIndex = 0; sec.m_boneInfluences = 4;
    M2Batch* batches = sk->m_batches.Data();
    batches[0].m_shader = 0x8000;            // source effect 0 (env) 
    batches[0].m_textureCount = 2; batches[0].m_skinSectionIndex = 0;
    batches[1].m_shader = 0x4011;            // packed two-texture blend
    batches[1].m_textureCount = 2; batches[1].m_skinSectionIndex = 0;

    sh->m_skinData = static_cast<M2SkinProfile*>(SIMD::AllocA16(static_cast<uint32_t>(sf.block.size()), __FILE__, __LINE__));
    std::memcpy(sh->m_skinData, sf.block.data(), sf.block.size());
    const M2SkinProfile* oldSkin = sh->m_skinData;
    (void)oldSkin;

    wxl::modernm2::FinalizeSkin(sh, static_cast<uint32_t>(sf.block.size()));

    sk = sh->m_skinData;
    const uint32_t n = sk->m_skinSections.m_count;
    CHECK(n > 1, "the 100-bone submesh was split into several draws");
    bool allUnder = true; uint32_t idxTotal = 0, vertTotal = 0;
    for (uint32_t i = 0; i < n; ++i)
    {
        const M2SkinSection& s = sk->m_skinSections.Data()[i];
        if (s.m_boneCount > wxl::modernm2::kMaxBonesPerDraw) allUnder = false;
        idxTotal += s.m_indexCount; vertTotal += s.m_vertexCount;
    }
    CHECK(allUnder, "every sub-section holds at most 64 bones");
    CHECK(idxTotal == T * 3, "all triangles survive the split");
    CHECK(sk->m_batches.m_count == n * 2, "each original batch repeated once per sub-section");

    // bone remap correctness: every vertex keeps the same global bones
    bool bonesOk = true, idxOk = true;
    const uint16_t* newCombos = md->m_boneCombos.Data();
    for (uint32_t i = 0; i < n && bonesOk; ++i)
    {
        const M2SkinSection& s = sk->m_skinSections.Data()[i];
        for (uint32_t v = s.m_vertexStart; v < s.m_vertexStart + s.m_vertexCount; ++v)
        {
            const uint32_t orig = sk->m_vertices.Data()[v];
            for (int j = 0; j < 4; ++j)
            {
                const uint32_t want = (orig + j * 7) % 100 + 10;
                const uint32_t got = newCombos[s.m_boneComboIndex + sk->m_bones.Data()[v].b[j]];
                if (got != want) { bonesOk = false; break; }
            }
        }
        for (uint32_t k = 0; k < s.m_indexCount; ++k)
        {
            const uint32_t v = sk->m_indices.Data()[s.m_indexStart + k];
            if (v < s.m_vertexStart || v >= s.m_vertexStart + s.m_vertexCount) idxOk = false;
        }
    }
    CHECK(bonesOk, "every vertex still resolves to its original global bones through the new combos");
    CHECK(idxOk, "every index stays inside its sub-section's vertex block");

    // contract rebuild
    CHECK((md->m_flags & 0x8) != 0 && md->m_textureCoordCombos.m_count > 0 && md->m_textureCombinerCombos.m_count > 0,
          "texture-unit lookups and combiner combos synthesized, combiner flag set");
    const M2Batch& b0 = sk->m_batches.Data()[0];
    const M2Batch& b1 = sk->m_batches.Data()[1];
    CHECK(b0.m_shader == (0x8000 | 1), "source env effect 0 re-based to engine effect 1");
    CHECK(b1.m_textureCount == 2 && b1.m_shader != 0x4011, "packed blend shader id decoded into a combiner entry");
    CHECK(sh->m_billboardBoneCount >= 1, "shadow animate gate forced");
    for (uint32_t i = 0; i < n; ++i)
        if (sk->m_skinSections.Data()[i].m_boneInfluences == 0) { CHECK(false, "boneInfluences lifted"); break; }

    wxl::modernm2::Destroy(sh);
    SIMD::FreeA16(sh->m_skinData); SIMD::FreeA16(sh->m_data); std::free(sh);
}

static void TestExtendedStart()
{
    std::printf("skin finalize: extended index start\n");
    std::vector<uint8_t> stock(64, 0); Put32(stock, 0, 0x3032444D);
    CM2Shared* sh = MakeShared(stock, "Character\\Human\\Male\\HumanMale.m2");
    // minimal model data block big enough for the header
    std::free(sh->m_data);
    sh->m_data = static_cast<M2Data*>(SIMD::AllocA16(sizeof(M2Data) + 64, __FILE__, __LINE__));
    std::memset(sh->m_data, 0, sizeof(M2Data) + 64);

    const uint32_t I = 66000;
    SkinFixture sf = BuildSkin(300, I, 2, 0);
    auto* sk = reinterpret_cast<M2SkinProfile*>(sf.block.data());
    M2SkinSection* s = sk->m_skinSections.Data();
    s[0].m_indexCount = 300; s[0].m_indexStart = 0x0010; s[0].m_skinSectionId = (1u << 16) | 5; // start 0x10010, id 5
    s[0].m_boneCount = 10; s[0].m_boneInfluences = 4;
    s[1].m_indexCount = 300; s[1].m_indexStart = 0x0200; s[1].m_skinSectionId = 7;               // start 0x200, id 7
    s[1].m_boneCount = 10; s[1].m_boneInfluences = 0;

    sh->m_skinData = static_cast<M2SkinProfile*>(SIMD::AllocA16(static_cast<uint32_t>(sf.block.size()), __FILE__, __LINE__));
    std::memcpy(sh->m_skinData, sf.block.data(), sf.block.size());
    wxl::modernm2::FinalizeSkin(sh, static_cast<uint32_t>(sf.block.size()));

    sk = sh->m_skinData;
    CHECK(sh->m_wxl && sh->m_wxl->sourceStart.size() == 2, "full starts kept for the model");
    CHECK(sh->m_wxl->sourceStart[0] == 0x10010u && sh->m_wxl->sourceStart[1] == 0x200u, "high half taken from the section level");
    CHECK((sk->m_skinSections.Data()[0].m_skinSectionId >> 16) == 0 && (sk->m_skinSections.Data()[0].m_skinSectionId & 0xFFFF) == 5,
          "section id no longer carries the level (geoset ids stay plain)");
    CHECK(sk->m_skinSections.Data()[1].m_boneInfluences == 1, "boneInfluences 0 lifted to 1");
    sh->m_skinSections = sk->m_skinSections.Data(); // the shared's copy, as InitializeSkinProfile makes it
    sh->m_wxl->sectionStart = sh->m_wxl->sourceStart;
    CHECK(wxl::modernm2::SectionIndexStart(sh, &sh->m_skinSections[0]) == 0x10010u, "draw start of section 0 is the full 32-bit value");
    CHECK(wxl::modernm2::SkinIndexStart(sh, 1, &sk->m_skinSections.Data()[1]) == 0x200u, "file-order lookup agrees");

    wxl::modernm2::Destroy(sh);
    SIMD::FreeA16(sh->m_skinData); SIMD::FreeA16(sh->m_data); std::free(sh);
}

static void TestExtendedStartFromData()
{
    std::printf("skin finalize: extended index start found from the data\n");

    auto make = [](const char* name, uint32_t indices, uint32_t sections, SkinFixture& sf)
    {
        std::vector<uint8_t> stock(64, 0); Put32(stock, 0, 0x3032444D);
        CM2Shared* sh = MakeShared(stock, name);
        std::free(sh->m_data);
        sh->m_data = static_cast<M2Data*>(SIMD::AllocA16(sizeof(M2Data) + 64, __FILE__, __LINE__));
        std::memset(sh->m_data, 0, sizeof(M2Data) + 64);
        sf = BuildSkin(300, indices, sections, 0);
        return sh;
    };
    auto finish = [](CM2Shared* sh, SkinFixture& sf)
    {
        sh->m_skinData = static_cast<M2SkinProfile*>(SIMD::AllocA16(static_cast<uint32_t>(sf.block.size()), __FILE__, __LINE__));
        std::memcpy(sh->m_skinData, sf.block.data(), sf.block.size());
        wxl::modernm2::FinalizeSkin(sh, static_cast<uint32_t>(sf.block.size()));
    };
    auto setSection = [](M2SkinProfile* sk, uint32_t i, uint32_t count, uint16_t start, uint16_t level, uint16_t id)
    {
        M2SkinSection& s = sk->m_skinSections.Data()[i];
        s.m_indexCount = static_cast<uint16_t>(count); s.m_indexStart = start; s.m_skinSectionId = (static_cast<uint32_t>(level) << 16) | id;
        s.m_boneCount = 10; s.m_boneInfluences = 4;
    };

    {
        // a doodad: three submeshes tile 73000 indices, the last starts at 70000 = 65536 + 4464 (level 1). 40000 and 30000 are counts above the
        // 16 bit count limit only in sum, so the counts are kept at 16 bits: 40000 + 25000 + 5000 + 3000
        SkinFixture sf;
        CM2Shared* sh = make("World\\Generic\\Doodad\\BigRock.m2", 73000, 4, sf);
        auto* sk = reinterpret_cast<M2SkinProfile*>(sf.block.data());
        setSection(sk, 0, 40000, 0, 0, 1);
        setSection(sk, 1, 25000, 40000, 0, 2);       // ends at 65000
        setSection(sk, 2, 5000, 65000, 0, 3);         // 65000 fits 16 bits; ends at 70000
        setSection(sk, 3, 3000, 4464, 1, 4);          // 65536 + 4464 = 70000; ends at 73000
        finish(sh, sf);
        CHECK(sh->m_wxl && sh->m_wxl->sourceStart.size() == 4, "a doodad whose submeshes tile the indices through the level is expanded");
        CHECK(sh->m_wxl && sh->m_wxl->sourceStart[3] == 70000u && sh->m_wxl->sourceStart[2] == 65000u && sh->m_wxl->sourceStart[0] == 0u, "the full starts are the running sums");
        CHECK((sh->m_skinData->m_skinSections.Data()[3].m_skinSectionId >> 16) == 0 && (sh->m_skinData->m_skinSections.Data()[3].m_skinSectionId & 0xFFFF) == 4,
              "the level is taken out of the section id");
        wxl::modernm2::Destroy(sh);
        SIMD::FreeA16(sh->m_skinData); SIMD::FreeA16(sh->m_data); std::free(sh);
    }
    {
        // a legacy LOD skin: the level > 0 sub-batch restarts inside the section it refines; it does not tile, so the old reading stays
        SkinFixture sf;
        CM2Shared* sh = make("World\\Generic\\Doodad\\Torch.m2", 600, 2, sf);
        auto* sk = reinterpret_cast<M2SkinProfile*>(sf.block.data());
        setSection(sk, 0, 300, 0, 0, 1);
        setSection(sk, 1, 100, 16, 1, 1);             // (1 << 16) | 16 is not where section 0 ends
        finish(sh, sf);
        CHECK(!sh->m_wxl || sh->m_wxl->sourceStart.empty(), "a level > 0 sub-batch that does not tile is left as a LOD marker");
        wxl::modernm2::Destroy(sh);
        SIMD::FreeA16(sh->m_skinData); SIMD::FreeA16(sh->m_data); std::free(sh);
    }
    {
        // sections that tile with no level at all are an ordinary skin: nothing to expand
        SkinFixture sf;
        CM2Shared* sh = make("World\\Generic\\Doodad\\Plain.m2", 600, 2, sf);
        auto* sk = reinterpret_cast<M2SkinProfile*>(sf.block.data());
        setSection(sk, 0, 300, 0, 0, 1);
        setSection(sk, 1, 300, 300, 0, 2);
        finish(sh, sf);
        CHECK(!sh->m_wxl || sh->m_wxl->sourceStart.empty(), "no level, nothing to expand");
        wxl::modernm2::Destroy(sh);
        SIMD::FreeA16(sh->m_skinData); SIMD::FreeA16(sh->m_data); std::free(sh);
    }
}

static void TestFlightChoice()
{
    std::printf("flight animation choice\n");
    namespace fa = wxl::flightanim;
    auto none = [](uint32_t) { return false; };
    auto onlyFlight = [](uint32_t id) { return fa::IsFlightSet(id); };
    auto has = [](std::initializer_list<uint32_t> ids) { return [ids](uint32_t id) { for (uint32_t i : ids) if (i == id) return true; return false; }; };

    CHECK(fa::kFlightSwimIdle == 270 && fa::kFlightSwimBackwards == 274 && fa::kFlightOffset == 229, "flight twin ids are 0x10E-0x112");
    for (uint32_t id = 41; id <= 45; ++id)
    {
        CHECK(fa::Prefer(id, true, onlyFlight) == id + 229, "flying, model has the flight twin: flight twin chosen");
        CHECK(fa::Prefer(id, true, none) == id, "flying, model has no flight twin: plain swim chosen");
        CHECK(fa::Prefer(id, false, onlyFlight) == id, "swimming, not flying: swim chosen even when the model has the flight twin");
    }
    CHECK(fa::Prefer(42, true, has({ 271 })) == 271 && fa::Prefer(42, true, has({ 270 })) == 42,
          "only the twin of the requested id counts (idle's twin does not answer a forward request)");
    CHECK(fa::Prefer(272, true, none) == 43 && fa::Prefer(272, false, none) == 43, "a flight-twin request on a model without it falls back to swim");
    CHECK(fa::Prefer(272, true, onlyFlight) == 272, "a flight-twin request on a model that has it is kept");
    CHECK(fa::Prefer(0, true, onlyFlight) == 0 && fa::Prefer(135, true, onlyFlight) == 135 && fa::Prefer(40, true, onlyFlight) == 40
          && fa::Prefer(46, true, onlyFlight) == 46 && fa::Prefer(269, true, none) == 269 && fa::Prefer(275, true, none) == 275,
          "ids outside the swim set, its twin and the mount flight set are never touched");

    // the MOUNT_FLIGHT layer: first, then the twin, then swim
    const uint32_t mount[5] = { 548, 556, 552, 554, 562 };
    CHECK(fa::kMountFlightIdle == 548 && fa::kMountFlight == 556 && fa::kMountFlightLeft == 552 && fa::kMountFlightRight == 554 && fa::kMountFlightBackwards == 562,
          "MOUNT_FLIGHT ids");
    for (uint32_t i = 0; i < 5; ++i)
    {
        const uint32_t swim = 41 + i, twin = swim + 229;
        CHECK(fa::MountFlightForSwim(swim) == mount[i] && fa::SwimIdFor(mount[i]) == swim && fa::SwimIdFor(twin) == swim && fa::SwimIdFor(swim) == swim, "slots line up");
        CHECK(fa::Prefer(swim, true, has({ mount[i], twin })) == mount[i], "flying, model has both: MOUNT_FLIGHT wins over the twin");
        CHECK(fa::Prefer(swim, true, has({ mount[i] })) == mount[i], "flying, MOUNT_FLIGHT only: MOUNT_FLIGHT");
        CHECK(fa::Prefer(swim, true, has({ twin })) == twin, "flying, no MOUNT_FLIGHT: the FLY_SWIM twin");
        CHECK(fa::Prefer(swim, true, has({ swim })) == swim && fa::Prefer(swim, true, none) == swim, "flying, neither: swim");
        CHECK(fa::Prefer(swim, false, has({ mount[i], twin })) == swim, "swimming: swim, whatever flight sequences the model has");
        CHECK(fa::Prefer(twin, true, has({ mount[i] })) == mount[i], "a twin request (rider resolved first) still finds the model's MOUNT_FLIGHT");
        CHECK(fa::Prefer(mount[i], true, none) == swim && fa::Prefer(mount[i], true, has({ twin })) == twin && fa::Prefer(mount[i], true, has({ mount[i] })) == mount[i],
              "a MOUNT_FLIGHT request falls through twin and swim in turn");
    }
    CHECK(fa::Prefer(42, true, has({ 548, 270 })) == 42, "only the slot's own ids count (idle's MOUNT_FLIGHT and twin do not answer a forward request)");
    CHECK(fa::Prefer(558, true, has({ 558 })) == 558 && fa::Prefer(560, true, none) == 560 && fa::Prefer(564, true, none) == 564,
          "sprint, walk and start of the mount set are not part of the chain");
    CHECK(fa::FlightIdForSource(548) == 270 && fa::FlightIdForSource(556) == 271 && fa::FlightIdForSource(552) == 272
          && fa::FlightIdForSource(554) == 273 && fa::FlightIdForSource(562) == 274 && fa::FlightIdForSource(564) == 0 && fa::FlightIdForSource(41) == 0,
          "source ids map idle / forward / left / right / backwards onto the twins, nothing else");
}

static void TestAnimAndCaps()
{
    std::printf("anim unwrap, caps\n");
    std::vector<uint8_t> a(8 + 16, 0);
    std::memcpy(&a[0], "AFM2", 4); Put32(a, 4, 16);
    for (int i = 0; i < 16; ++i) a[8 + i] = static_cast<uint8_t>(0x40 + i);
    uint32_t size = static_cast<uint32_t>(a.size());
    CHECK(wxl::modernm2::UnwrapAnim(a.data(), size) && size == 16 && a[0] == 0x40 && a[15] == 0x4F, "AFM2 payload slid onto the buffer base");
    std::vector<uint8_t> flat(16, 7); uint32_t fs = 16;
    CHECK(!wxl::modernm2::UnwrapAnim(flat.data(), fs) && fs == 16 && flat[0] == 7, "a flat anim file is left alone");
    std::vector<uint8_t> lie(8 + 4, 0); std::memcpy(&lie[0], "AFM2", 4); Put32(lie, 4, 9999); uint32_t ls = 12;
    CHECK(!wxl::modernm2::UnwrapAnim(lie.data(), ls), "chunk size past the file refused");
    CHECK(wxl::modernm2::DoodadInstanceCap(10) == 6 && wxl::modernm2::DoodadInstanceCap(100) == 1 && wxl::modernm2::DoodadInstanceCap(75) == 1,
          "doodad instance cap: 64 / bones, at least 1");
}

int main(int argc, char** argv)
{
    if (argc < 2) { std::printf("usage: modernm2_test <libwxl_modernm2.so>\n"); return 2; }
    TestModuleLifecycle();
    if (!LoadModule(argv[1])) return 1;
    CHECK(wxl::modernm2::ModuleLoaded(), "the adapter finds the module's service");
    const auto* svc = static_cast<const WxlModernM2Services*>(wxl::services::Get(WXL_SERVICE_MODERNM2));
    CHECK(svc && svc->versionMin == wxl::modernm2::kVersionMin && svc->versionMax == wxl::modernm2::kVersionMax,
          "the module's version window equals the client's");
    TestLoad();
    TestSkinSplit();
    TestExtendedStart();
    TestExtendedStartFromData();
    TestAnimAndCaps();
    TestFlightChoice();
    if (auto shutdown = reinterpret_cast<ShutdownFn>(dlsym(g_moduleHandle, "WxlModuleShutdown"))) shutdown();
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
