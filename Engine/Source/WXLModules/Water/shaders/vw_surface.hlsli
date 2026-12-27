static const float kPi = 3.14159265;
static const float kShallowTileAmplitude = 800;
static const float kMaxTanhArgument = 10;
static const float kAdtGridOrigin = 17066.666;
static const float kAdtTilesPerYard = 0.001875;
static const float kSlopeToAdtUv = 0.001;
static const float kMinFoamFade = 1e-4;
static const float kMinRayRise = 1e-4;
static const float kRippleSlopeScale = 3;
static const float kRippleFullDetailTexels = 2;
static const float kRippleDetailFadeTexels = 2;
static const float kFlowTileTexels = 256;
static const float kFlowWindowTexels = 768;
static const float kFlowDecode = 1.9921875;
static const float kFlowSpeedScale = 0.70710677;
static const float kFlowTravelYards = 50;
static const float kFlowReachYards = 533;
static const float kFlowFadeYards = 133;
static const float kFlowWaveBoost = 20;
static const float kSlowestFlow = 0.001;
static const float kRapidsOnset = 0.22;
static const float kRapidsRise = 3.030303;
static const float kRapidsSecondTapShift = 0.1;

struct WaterFlow
{
    float2 firstTap;
    float2 secondTap;
    float secondWeight;
    float speed;
};

struct WaterPixel
{
    float2 uv;
    float waterZ;
    float sceneZ;
    float3 position;
    float3 toCamera;
    float cameraDistance;
    float columnDepth;
    float2 footprintX;
    float2 footprintY;
};

struct WaveState
{
    float4 moments;
    float2 foam;
};

struct RippleSample
{
    float height;
    float2 slope;
    float coverage;
};

float2 CopyUv(float2 pixel)
{
    return (pixel - ViewportOrigin()) / ViewportSize();
}

float CopiedViewDepth(sampler2D copy, float2 uv)
{
    return dot(tex2Dlod(copy, float4(uv, 0, 0)).rgb, cDepthDecode.rgb);
}

float3 GammaToLinear(float3 colour)
{
    return pow(max(colour, 0), 2.2);
}

float3 LinearToGamma(float3 colour)
{
    return pow(saturate(colour), 1 / 2.2);
}

float2 PlaneFootprint(float3 ray, float3 rayStep, float viewZ)
{
    float rise = ray.z < 0 ? min(ray.z, -kMinRayRise) : max(ray.z, kMinRayRise);
    return viewZ * (rayStep.xy - ray.xy * rayStep.z / rise);
}

WaterPixel ReconstructWaterPixel(float2 pixel)
{
    WaterPixel w;
    w.uv = CopyUv(pixel);
    w.waterZ = CopiedViewDepth(sWaterDepth, w.uv);
    w.sceneZ = max(CopiedViewDepth(sSceneDepth, w.uv), w.waterZ);
    float3 worldRay = ViewToWorldDirection(ViewRayAtUnitDepth(pixel));
    w.position = CameraPositionWorld() + worldRay * w.waterZ;
    w.toCamera = normalize(-worldRay);
    w.cameraDistance = w.waterZ * length(worldRay);
    w.columnDepth = max(0, (w.sceneZ - w.waterZ) * -worldRay.z);
    float3 rayStepX = ViewToWorldDirection(ViewRayAtUnitDepth(pixel + float2(1, 0))) - worldRay;
    float3 rayStepY = ViewToWorldDirection(ViewRayAtUnitDepth(pixel + float2(0, 1))) - worldRay;
    w.footprintX = PlaneFootprint(worldRay, rayStepX, w.waterZ);
    w.footprintY = PlaneFootprint(worldRay, rayStepY, w.waterZ);
    return w;
}

float4 SampleTile(sampler2D tile, WaterPixel w, float2 position, float inverseSize)
{
    return tex2Dgrad(tile, position * inverseSize, w.footprintX * inverseSize, w.footprintY * inverseSize);
}

float2 SampleFoamState(sampler2D state, float2 position, float inverseSize)
{
    return tex2Dlod(state, float4(position * inverseSize, 0, 0)).xy;
}

float2 FlowVector(WaterPixel w)
{
    float2 tilePosition = (kAdtGridOrigin - w.position.yx) * kAdtTilesPerYard;
    float2 tile = floor(tilePosition);
    float2 texel = (tile - FlowWindowFirstTile()) * kFlowTileTexels + 0.5 +
                   (tilePosition - tile) * (kFlowTileTexels - 1);
    float2 redGreen = tex2Dlod(sFlow, float4(texel / kFlowWindowTexels, 0, 0)).ra;
    return redGreen * kFlowDecode - 1;
}

WaterFlow FlowAt(WaterPixel w)
{
    WaterFlow flow;
    flow.firstTap = w.position.xy;
    flow.secondTap = w.position.xy;
    flow.secondWeight = 0;
    flow.speed = 0;
    float2 away = abs(w.position.xy - CameraPositionWorld().xy);
    float reach = FlowStrength() * saturate((kFlowReachYards - max(away.x, away.y)) / kFlowFadeYards);
    [branch] if (reach > 0)
    {
        float2 vectorHere = FlowVector(w) * reach;
        float speed = length(vectorHere) * kFlowSpeedScale;
        float2 travel = float2(vectorHere.y, -vectorHere.x) * kFlowTravelYards;
        flow.speed = speed > kSlowestFlow ? speed : 0;
        flow.firstTap += travel * FlowPhase();
        flow.secondTap += travel * frac(FlowPhase() + 0.5);
        flow.secondWeight = 2 * abs(FlowPhase() - 0.5);
    }
    return flow;
}

float Tanh(float x)
{
    float e = exp(2 * min(x, kMaxTanhArgument));
    return (e - 1) / (e + 1);
}

float ShallowTileWeight(float inverseTileSize, float columnDepth)
{
    float shallowAmplitude = kShallowTileAmplitude * inverseTileSize * inverseTileSize;
    return saturate(lerp(shallowAmplitude, 1, Tanh(4 * kPi * columnDepth * inverseTileSize)));
}

float RippleHeight(float2 uv)
{
    float2 state = tex2Dlod(sRipples, float4(uv, 0, 0)).rg;
    return lerp(state.g, state.r, RippleWeight());
}

float RippleCoverage(WaterPixel w, float2 uv)
{
    float2 fromCentre = abs(uv - 0.5) * RippleExtent();
    float window = saturate((RippleFadeEnd() - max(fromCentre.x, fromCentre.y)) * RippleInverseFadeWidth());
    float footprintTexels = max(length(w.footprintX), length(w.footprintY)) / RippleTexelYards();
    return window * saturate(1 - (footprintTexels - kRippleFullDetailTexels) / kRippleDetailFadeTexels);
}

RippleSample SampleRipples(WaterPixel w)
{
    RippleSample ripples = (RippleSample)0;
    float2 uv = (w.position.xy - RippleOrigin()) * RippleInverseExtent();
    ripples.coverage = RippleGain() > 0 ? RippleCoverage(w, uv) : 0;
    [branch] if (ripples.coverage > 0)
    {
        float step = RippleTexelUv();
        ripples.height = RippleHeight(uv);
        float dx = RippleHeight(uv + float2(step, 0)) - ripples.height;
        float dy = RippleHeight(uv + float2(0, step)) - ripples.height;
        float2 gradient = float2(dx, dy) * rsqrt((1 + dx * dx) * (1 + dy * dy));
        ripples.slope = gradient * kRippleSlopeScale * RippleGain() * ripples.coverage;
    }
    return ripples;
}

WaveState SampleWavesAt(WaterPixel w, float2 position, float4 weight)
{
    float4 inverseSize = cInverseTileSizes;
    WaveState waves;
    waves.moments = weight.x * SampleTile(sSurface0, w, position, inverseSize.x) +
                    weight.y * SampleTile(sSurface1, w, position, inverseSize.y) +
                    weight.z * SampleTile(sSurface2, w, position, inverseSize.z) +
                    weight.w * SampleTile(sSurface3, w, position, inverseSize.w);
    waves.foam = weight.x * SampleFoamState(sFoamState0, position, inverseSize.x) +
                 weight.y * SampleFoamState(sFoamState1, position, inverseSize.y) +
                 weight.z * SampleFoamState(sFoamState2, position, inverseSize.z) +
                 weight.w * SampleFoamState(sFoamState3, position, inverseSize.w);
    return waves;
}

WaveState SampleWaves(WaterPixel w, WaterFlow flow, float2 rippleSlope)
{
    float4 inverseSize = cInverseTileSizes;
    float4 weight = float4(ShallowTileWeight(inverseSize.x, w.columnDepth),
                           ShallowTileWeight(inverseSize.y, w.columnDepth),
                           ShallowTileWeight(inverseSize.z, w.columnDepth),
                           ShallowTileWeight(inverseSize.w, w.columnDepth));
    WaveState waves = SampleWavesAt(w, flow.firstTap, weight);
    [branch] if (flow.speed > 0)
    {
        // two samples half a period apart, so each can jump back while the other is shown
        WaveState second = SampleWavesAt(w, flow.secondTap, weight);
        float boost = 1 + kFlowWaveBoost * flow.speed;
        waves.moments = lerp(waves.moments, second.moments, flow.secondWeight) *
                        float4(boost, boost, boost * boost, boost * boost);
        waves.foam = lerp(waves.foam, second.foam, flow.secondWeight) * boost;
    }
    waves.moments.xy += rippleSlope;
    return waves;
}

float SlopeVariance(float4 moments)
{
    float2 meanSlope = moments.xy * InverseTileCount();
    return 0.5 * max(0, moments.z * InverseTileCount() - dot(meanSlope, meanSlope));
}

float CrestTilt(float4 moments)
{
    float coarseSlope = moments.w * InverseTileCount();
    return sqrt(coarseSlope / (coarseSlope + 1));
}

float2 AdtUv(float3 position, float2 slope)
{
    return (kAdtGridOrigin - position.yx) * kAdtTilesPerYard + slope * kSlopeToAdtUv;
}

float4 TintedFoam(int slot, float maskCoverage)
{
    float coverage = maskCoverage * MaskPresent(slot);
    return float4(lerp(MaskTintLow(slot), MaskTintHigh(slot), coverage), coverage);
}

float4 FoamLayer(sampler2D mask, int slot, float2 uv, float2 dx, float2 dy)
{
    float4 texel = tex2Dgrad(mask, uv, dx, dy);
    float ownColours = MaskHoldsColours(slot);
    float4 tinted = TintedFoam(slot, lerp(texel.r, texel.a, ownColours));
    return float4(lerp(tinted.rgb, GammaToLinear(texel.rgb), ownColours), tinted.a);
}

float FoamFade(float distance, float fadeDistance)
{
    float t = saturate(1 - distance / max(fadeDistance, kMinFoamFade));
    float eased = t * t * (3 - 2 * t);
    eased *= eased;
    return eased * eased;
}

float4 WaveFoam(float2 adtUv, float2 dx, float2 dy, float f)
{
    float3 scale = cWaveFoamScaling.xyz;
    float4 high = TintedFoam(kHighFoamSlot, tex2Dgrad(sWaveFoamMasks, adtUv * scale.x + cFoamScroll.xy, dx * scale.x,
                                                      dy * scale.x).r);
    float4 mid = TintedFoam(kMidFoamSlot, tex2Dgrad(sWaveFoamMasks, adtUv * scale.y + cFoamScroll.xy, dx * scale.y,
                                                    dy * scale.y).g);
    float4 low = TintedFoam(kLowFoamSlot, tex2Dgrad(sWaveFoamMasks, adtUv * scale.z + cFoamScroll.xy, dx * scale.z,
                                                    dy * scale.z).b);
    float rootF = sqrt(f);
    return saturate(low * rootF + mid * f * rootF + high * pow(f, 4.5)) * WaveFoamIntensity();
}

float4 RapidsTap(WaterPixel w, float2 position, float shift)
{
    float scale = RapidsFoamScale();
    float coverage = tex2Dgrad(sWaveFoamMasks, position * scale + RapidsFoamScroll() + shift, w.footprintX * scale,
                               w.footprintY * scale).a;
    return float4(lerp(cRapidsTintLow.rgb, cRapidsTintHigh.rgb, coverage), coverage);
}

float RapidsAmount(float speed)
{
    float t = saturate((sqrt(speed) - kRapidsOnset) * kRapidsRise);
    return t * t * (3 - 2 * t) * RapidsFoamIntensity();
}

float4 FoamAlbedo(WaterPixel w, WaterFlow flow, WaveState waves)
{
    float2 adtUv = AdtUv(w.position, waves.moments.xy);
    float2 dx = -w.footprintX.yx * kAdtTilesPerYard;
    float2 dy = -w.footprintY.yx * kAdtTilesPerYard;
    float f = max(waves.foam.x, 0);
    float shoreWeight = cShoreFoam.x * FoamFade(w.columnDepth * ShoreDistancePerDepth(), cShoreFoam.z);
    float depthWeight = cDepthFadeFoam.x * FoamFade(w.sceneZ - w.waterZ, cDepthFadeFoam.z);
    float4 foam = 0;
    [branch] if (f * WaveFoamIntensity() > 0)
        foam = WaveFoam(adtUv, dx, dy, f);
    [branch] if (shoreWeight > 0)
        foam += shoreWeight * FoamLayer(sShoreFoamMask, kShoreFoamSlot, adtUv * cShoreFoam.y + cFoamScroll.zw,
                                        dx * cShoreFoam.y, dy * cShoreFoam.y);
    [branch] if (depthWeight > 0)
        foam += depthWeight * FoamLayer(sDepthFoamMask, kDepthFoamSlot, adtUv * cDepthFadeFoam.y + cDepthFoamScroll.xy,
                                        dx * cDepthFadeFoam.y, dy * cDepthFadeFoam.y);
    float rapids = RapidsAmount(flow.speed);
    [branch] if (rapids > 0)
        foam += rapids * lerp(RapidsTap(w, flow.firstTap, 0), RapidsTap(w, flow.secondTap, kRapidsSecondTapShift),
                              flow.secondWeight);
    return saturate(foam);
}
