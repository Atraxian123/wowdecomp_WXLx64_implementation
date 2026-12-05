// Tests of M2EnvUnits (Engine/Source/WXL/DrawContext.h): which texture units of a model batch are environment-mapped.
// g++ -std=c++17 -I . Tools/WxlModuleTest/env_units_test.cpp -o env_units_test && ./env_units_test

#include "Engine/Source/WXL/DrawContext.h"

#include <cstdio>
#include <cstring>
#include <string>

using namespace wxl::events;

static int g_fail = 0;
static void Check(bool ok, const char* what) { std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what); if (!ok) ++g_fail; }

// The vertex shader the client picks for a batch, as CM2Shared::GetEffect(textureCount, shader, ...) writes it (the T1/T2 choice for one texture needs the
// texture coordinate combo; it does not matter here, both are not environment maps). Also the three fixed combiners (shader & 0x8000), which use Diffuse_T1_Env.
static std::string ClientVertexShader(uint32_t textureCount, uint32_t shader)
{
    if (shader & 0x8000u)
    {
        const uint32_t id = shader & 0x7FFFu;
        return (id >= 1 && id <= 3) ? "Diffuse_T1_Env" : "";
    }
    if (textureCount == 1) return (shader & 0x80u) ? "Diffuse_Env" : "Diffuse_T1";
    if (shader & 0x80u) return (shader & 8u) ? "Diffuse_Env_Env" : "Diffuse_Env_T2";
    return (shader & 8u) ? "Diffuse_T1_Env" : "Diffuse_T1_T2";
}

static uint32_t UnitsOfName(const std::string& vs)
{
    // the unit that is an "Env" in the name: the name lists the first unit, then the second
    if (vs == "Diffuse_Env") return kEnvUnit0;
    if (vs == "Diffuse_Env_Env") return kEnvUnit0 | kEnvUnit1;
    if (vs == "Diffuse_Env_T2") return kEnvUnit0;
    if (vs == "Diffuse_T1_Env") return kEnvUnit1;
    return 0;
}

int main()
{
    std::printf("single cases\n");
    Check(M2EnvUnits(0x0000, 1) == 0, "an ordinary single-texture batch has none");
    Check(M2EnvUnits(0x0080, 1) == kEnvUnit0, "0x80 on one texture: unit 0 is an environment map");
    Check(M2EnvUnits(0x0008, 1) == 0, "0x08 on one texture: there is no second unit");
    Check(M2EnvUnits(0x0088, 2) == (kEnvUnit0 | kEnvUnit1), "0x88 on two textures: both");
    Check(M2EnvUnits(0x0008, 2) == kEnvUnit1, "0x08 on two textures: the second only");
    Check(M2EnvUnits(0x0080, 2) == kEnvUnit0, "0x80 on two textures: the first only");
    Check(M2EnvUnits(0x8001, 2) == kEnvUnit1 && M2EnvUnits(0x8002, 2) == kEnvUnit1 && M2EnvUnits(0x8003, 2) == kEnvUnit1, "the fixed combiners 1..3: the second unit");
    Check(M2EnvUnits(0x8000, 2) == 0 && M2EnvUnits(0x8004, 2) == 0, "the other fixed ids: none");
    Check(M2EnvUnits(0x8001, 1) == 0, "a fixed combiner with one texture has no second unit");
    Check(M2EnvUnits(0x4080, 1) == (kEnvUnit0 | kEnvMatrixStage1), "one environment texture on a 0x4000 batch: its matrix is stage 1's");
    Check(M2EnvUnits(0x4080, 2) == kEnvUnit0, "with two textures the matrix stays on stage 0");
    Check(M2EnvUnits(0x4000, 1) == 0, "0x4000 alone is not an environment map");

    std::printf("against the client's own choice of vertex shader\n");
    bool agree = true;
    int checked = 0;
    for (uint32_t tex = 1; tex <= 2; ++tex)
        for (uint32_t shader = 0; shader < 0x400; ++shader)
        {
            const uint32_t units = M2EnvUnits(shader, tex) & (kEnvUnit0 | kEnvUnit1);
            if (units != UnitsOfName(ClientVertexShader(tex, shader))) { agree = false; std::printf("      differs: %u textures, shader 0x%X\n", tex, shader); }
            ++checked;
        }
    for (uint32_t id = 0; id < 16; ++id)
    {
        const uint32_t shader = 0x8000u | id;
        if ((M2EnvUnits(shader, 2) & (kEnvUnit0 | kEnvUnit1)) != UnitsOfName(ClientVertexShader(2, shader))) { agree = false; std::printf("      differs: fixed 0x%X\n", shader); }
        ++checked;
    }
    Check(agree, "every shader id of one and two textures (and the fixed ones) agrees with the client's \"Env\" vertex shaders");
    std::printf("      (%d combinations)\n", checked);

    std::printf("the context\n");
    Check(CurrentM2EnvUnits() == 0, "none outside a batch");
    {
        ScopedM2EnvUnits a(kEnvUnit1);
        Check(CurrentM2EnvUnits() == kEnvUnit1, "named inside a batch");
        {
            ScopedM2EnvUnits b(kEnvUnit0);
            Check(CurrentM2EnvUnits() == kEnvUnit0, "a nested one replaces it");
        }
        Check(CurrentM2EnvUnits() == kEnvUnit1, "and gives it back");
    }
    Check(CurrentM2EnvUnits() == 0, "none again afterwards");

    std::printf(g_fail ? "FAILED: %d\n" : "all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
