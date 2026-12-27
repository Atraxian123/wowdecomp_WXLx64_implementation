#include "vf_common.hlsli"

static const float kMapGridOrigin = 17066.666;
static const float kMapGridsPerYard = 1.0 / 34133.333;
static const float kRegionByteMax = 255;

float4 cRegionDepthDecode : register(c9);
float4 cRegionWanted : register(c10);

sampler2D sWaterRegions : register(s0);
sampler2D sTaggedWaterDepth : register(s1);

float TaggedWaterViewDepth(float2 pixel)
{
    float2 uv = (pixel - ViewportOrigin()) / ViewportSize();
    return dot(tex2Dlod(sTaggedWaterDepth, float4(uv, 0, 0)).rgb, cRegionDepthDecode.rgb);
}

float RegionAt(float2 worldXy)
{
    float2 gridUv = (kMapGridOrigin - worldXy.yx) * kMapGridsPerYard;
    return tex2Dlod(sWaterRegions, float4(gridUv, 0, 0)).r * kRegionByteMax;
}

float4 main(float2 pixelIndex : VPOS) : COLOR0
{
    float2 pixel = pixelIndex + 0.5;
    float3 worldRay = ViewToWorldDirection(ViewRayAtUnitDepth(pixel));
    float3 position = CameraPositionWorld() + worldRay * TaggedWaterViewDepth(pixel);
    clip(0.5 - abs(RegionAt(position.xy) - cRegionWanted.x));
    return 0;
}
