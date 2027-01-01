// AIEngine shader: PBR-lite Cook-Torrance (GGX metallic/roughness) sun + local point/spot lights
// + procedural IBL ambient, directional shadow map (PCF), gradient sky pass, fog, filmic tone map + gamma.
// Compiled at startup by the engine with D3DCompile, so shader edits do not need a C++ rebuild.

#pragma pack_matrix(row_major)

cbuffer Frame : register(b0)
{
    float4x4 gViewProj;
    float4x4 gLightViewProj[4]; // Sprint 28: per-cascade light view-projection (row-major, 16 floats each)
    float4 gCamPos;        // xyz: camera world position
    float4 gSunDir;        // xyz: normalized direction TO the sun, w: fog density
    float4 gAmbient;       // rgb: ambient light color (sRGB-authored)
    float4 gFogColor;      // rgb: fog / horizon color (sRGB-authored)
    float4 gShadowParams;  // x: texel size, y: reserved, z: normal offset, w: enabled
    float4 gGrade;         // x: exposure, y: saturation, z: contrast, w: unused (Sprint 13)
    float4 gCamRight;      // xyz: camera right vector (billboard particles, Sprint 16)
    float4 gCamUp;         // xyz: camera up vector
    float4 gSunColor;      // rgb: sun color multiplier, w: sun intensity (Sprint 18)
    float4 gCascadeSplits; // Sprint 28: far view-depth of cascade 0..3
    float4 gCascadeParams; // x: active cascade count, y: blend fraction, zw: reserved
    float4 gCascadeBias;   // per-cascade normalized depth bias
    float4x4 gInvViewProj; // Sprint 29: inverse view-projection (SSAO world reconstruction)
    float4 gScreenParams;  // Sprint 29: xy = 1/internal W,H; zw = internal W,H
    float4 gAoParams;      // Sprint 29: x = strength 0..1 (0 disables), y = radius, z = bias
    float4 gEnvParams;     // Sprint 29: x = env map enabled, y = intensity
    float4 gLightParams;   // Sprint 35: x active lights, y tile columns, z tile rows, w max lights per tile
};

cbuffer ShadowCascade : register(b7)
{
    uint gShadowCascade;   // Sprint 28: active shadow map array slice (root constants param11)
    uint gShadowPad0;
    uint gShadowPad1;
    uint gShadowPad2;
};

cbuffer Object : register(b1)
{
    float4x4 gModel;       // mesh: model matrix; sky pass: inverse(view * projection)
};

cbuffer Material : register(b2)
{
    float4 gColor;         // rgb: base color (sRGB-authored); a: glTF normal-map flip flag
    float4 gMaterial;      // x: metallic, y: roughness, z: normal-map flag, w: ORM mode (0 none, 1 rough/metal, 2 +AO)
    float4 gExtra;         // x: opacity (1 = opaque; < 1 for alpha-blended transparent pass), y: emissiveIntensity (Sprint 26)
};

cbuffer Material2 : register(b3)
{
    float4 gEmissive;      // rgb: emissive color (sRGB-authored HDR); w: flags (bit0 = grid floor)
};

// Sprint 24: instanced draws. gInstanceMode==0 uses the b1/b2/b3 root constants (legacy/single draws);
// gInstanceMode==1 reads per-instance model matrix, color (a = glTF normal flip), emissive (w = flags)
// and extra (x = emissiveIntensity, Sprint 26; for particle sprites extra.y = soft depth fade distance
// in meters, Sprint 39, while opaque instances use extra.y = AO enable).
struct InstanceData
{
    float4x4 model;
    float4 color;
    float4 emissive;
    float4 extra;
};
StructuredBuffer<InstanceData> gInstances : register(t6);
cbuffer DrawParams : register(b6)
{
    uint gInstanceStart;
    uint gInstanceMode;   // 0 = legacy b1/b2/b3, 1 = gInstances, 2 = gInstances + GPU-skinned vertex, 3 = legacy model + GPU-skinned vertex
    uint gDrawPad0;
    uint gDrawPad1;
};

// Sprint 36: GPU skeletal skinning. The compute shader deforms one character's vertices once into the
// frame slot's output StructuredBuffer (u0, bound via the compute-only skin root signature); shadow / depth / main
// passes read the same result through t18. gDrawPad0 = part vertex base in the character region; mode 3 also uses
// gDrawPad1 = character output base.
struct SkinSourceVertex
{
    float3 pos;
    float3 nrm;
    float2 uv;
    uint4 joints;
    float4 weights;
};
struct SkinVertex
{
    float3 pos;
    float3 nrm;
    float2 uv;
};
// Explicit row_major member: #pragma pack_matrix(row_major) does not apply to a bare float4x4
// StructuredBuffer element, which otherwise reads the row-major C++ palette transposed.
struct SkinBone
{
    row_major float4x4 m;
};
StructuredBuffer<SkinSourceVertex> gSkinSource : register(t16);
RWStructuredBuffer<SkinVertex> gSkinOutput : register(u0);
StructuredBuffer<SkinBone> gSkinBones : register(t17);
StructuredBuffer<SkinVertex> gSkinnedVertices : register(t18);
cbuffer SkinParams : register(b8)
{
    uint gSkinParam0;  // compute: vertex count of this character's skin source slice
    uint gSkinParam1;  // compute: palette size (number of bone matrices bound for this character)
    uint gSkinParam2;
    uint gSkinParam3;
};

Texture2D gTexture : register(t0);
Texture2DArray gShadowMap : register(t1);  // Sprint 28: cascaded shadow map array (R32_FLOAT, one slice per cascade)
Texture2D gNormalMap : register(t3);   // tangent-space normal map (RGB, linear 0..1)
Texture2D gOrmMap : register(t4);      // R = AO, G = roughness, B = metallic
// Sprint 29: procedural HDR IBL cubemaps / BRDF LUT, single-sample depth and SSAO target.
TextureCube gEnvMap : register(t7);
TextureCube gIrradianceMap : register(t8);
Texture2D gBrdfLut : register(t9);
Texture2D gDepthMap : register(t10);
Texture2D gAoMap : register(t11);
Texture2D gAoBlurMap : register(t12);  // Sprint 34: horizontal AO blur scratch (vertical pass input)

// Sprint 35: local scene lights move to StructuredBuffers and are culled per screen tile.
// The C++ layout (SceneGpu::LightBufferEntry / LightTileEntry) uses the same 64 / 8-byte sequences.
struct LightData
{
    float4 posRange;        // xyz world position, w range
    float4 colorIntensity;  // rgb authored color, w intensity
    float4 dirType;         // xyz normalized spot direction, w type (0 point, 1 spot)
    float4 cone;            // x cos(outer), y cos(inner), zw padding
};
struct LightTile
{
    uint offset;
    uint count;
};
StructuredBuffer<LightData> gLights : register(t13);
StructuredBuffer<LightTile> gLightTiles : register(t14);
StructuredBuffer<uint> gTileLightIndices : register(t15);
SamplerState gSampler : register(s0);
SamplerComparisonState gShadowSampler : register(s1);
SamplerState gIblSampler : register(s2);

static const float kGamma = 2.2;
static const float kEmissiveGain = 1.15;

float3 toLinear(float3 srgb)
{
    return pow(max(srgb, 0.0), float3(kGamma, kGamma, kGamma));
}

float3 toGamma(float3 linearColor)
{
    return pow(saturate(linearColor), float3(1.0 / kGamma, 1.0 / kGamma, 1.0 / kGamma));
}

// Sprint 25: transform a normal by the inverse-transpose of the model's 3x3 linear part.
// Model matrices are row-vector (p' = p * A); normals need n' = n * A^{-T}, computed as A^{-1} * n
// using cofactors. Degenerate transforms (zero scale, determinant ~0 or NaN/Inf) fall back to the
// original normal direction so vertices never produce NaN.
float3 transformNormal(float3 nrm, float4x4 model)
{
    float3 r0 = float3(model._m00, model._m01, model._m02);
    float3 r1 = float3(model._m10, model._m11, model._m12);
    float3 r2 = float3(model._m20, model._m21, model._m22);
    float3 c0 = cross(r1, r2);
    float3 c1 = cross(r2, r0);
    float3 c2 = cross(r0, r1);
    float det = dot(r0, c0);
    float3 transformed = c0 * nrm.x + c1 * nrm.y + c2 * nrm.z;
    float tLen = length(transformed);
    float nLen = length(nrm);
    bool finiteOk = (abs(det) < 1e30) && (tLen < 1e30) && (tLen == tLen) && (det == det);
    if (!finiteOk || !(abs(det) > 1e-12) || !(tLen > 1e-12))
    {
        return nLen > 1e-8 ? nrm / nLen : float3(0.0, 1.0, 0.0);
    }
    // transformed = det * (n * A^{-T}); divide by |transformed| to keep unit length and
    // multiply by the sign of the determinant so mirrored (negative scale) models flip the normal.
    float3 unit = transformed / tLen;
    return det < 0.0 ? -unit : unit;
}

// Filmic (ACES-like) tone mapping so bright emissive objects and highlights roll off naturally.
float3 toneMap(float3 x)
{
    x = max(x, 0.0);
    float3 n = x * (2.51 * x + 0.03);
    float3 d = x * (2.43 * x + 0.59) + 0.14;
    return saturate(n / d);
}

// Sprint 26: scene-referred linear grade shared by the separate tone-map pass.
// Exposure -> ACES-like tone map -> display gamma -> saturation (Rec.709 luma) -> contrast around display mid-gray 0.5.
// This is the only place HDR linear radiance is converted to 8-bit display color.
float3 tonemapGrade(float3 linearColor, float4 gradeParams)
{
    float3 c = toGamma(toneMap(linearColor * max(gradeParams.x, 0.0001)));
    float luma = dot(c, float3(0.2126, 0.7152, 0.0722));
    c = lerp(float3(luma, luma, luma), c, gradeParams.y);
    return saturate((c - 0.5) * gradeParams.z + 0.5);
}

// Sprint 28: 3x3 comparison-sampler PCF in one cascade slice; returns 0 (in shadow) .. 1 (lit).
float sampleShadowCascade(float3 worldPos, int cascade)
{
    float4 sp = mul(float4(worldPos, 1.0), gLightViewProj[cascade]);
    float3 ndc = sp.xyz / sp.w;
    float2 uv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    float depth = ndc.z - gCascadeBias[cascade];
    if (uv.x <= 0.0 || uv.x >= 1.0 || uv.y <= 0.0 || uv.y >= 1.0) return 1.0;
    if (depth <= 0.0 || depth >= 1.0) return 1.0;
    float sum = 0.0;
    float texel = gShadowParams.x;
    [unroll] for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll] for (int dx = -1; dx <= 1; ++dx)
        {
            // Hardware comparison sampler (s1, LESS_EQUAL, linear border): bilinear tap per grid point.
            sum += gShadowMap.SampleCmpLevelZero(gShadowSampler, float3(uv + float2(dx, dy) * texel, cascade), depth);
        }
    }
    return sum / 9.0;
}

// Cascaded shadow lookup: select the cascade by camera view-depth, then smoothly blend into the next
// cascade inside a narrow band before the split (the next cascade's slice overlaps that band).
float sampleShadow(float3 worldPos)
{
    if (gShadowParams.w < 0.5) return 1.0;
    float3 camFwd = normalize(cross(gCamUp.xyz, gCamRight.xyz));
    float viewDepth = dot(worldPos - gCamPos.xyz, camFwd);
    int cascadeCount = clamp((int)(gCascadeParams.x + 0.5), 1, 4);
    int cascade = 0;
    if (cascadeCount > 1 && viewDepth > gCascadeSplits.x) cascade = 1;
    if (cascadeCount > 2 && viewDepth > gCascadeSplits.y) cascade = 2;
    if (cascadeCount > 3 && viewDepth > gCascadeSplits.z) cascade = 3;
    float shadow = sampleShadowCascade(worldPos, cascade);
    if (cascade + 1 < cascadeCount)
    {
        float splitFar = (cascade == 0) ? gCascadeSplits.x : ((cascade == 1) ? gCascadeSplits.y : gCascadeSplits.z);
        float splitPrev = (cascade == 0) ? 0.0 : ((cascade == 1) ? gCascadeSplits.x : gCascadeSplits.y);
        float band = (splitFar - splitPrev) * max(gCascadeParams.y, 0.0);
        if (band > 1e-4 && viewDepth > splitFar - band)
        {
            float t = smoothstep(splitFar - band, splitFar, viewDepth);
            shadow = lerp(shadow, sampleShadowCascade(worldPos, cascade + 1), t);
        }
    }
    return shadow;
}

// ------------------------------------------------------------------ PBR helpers (Cook-Torrance GGX)

static const float kPI = 3.14159265;

float distributionGGX(float NdotH, float roughness)
{
    float a = max(roughness * roughness, 0.002);
    float a2 = a * a;
    float denom = NdotH * NdotH * (a2 - 1.0) + 1.0;
    return a2 / max(kPI * denom * denom, 1e-5);
}

float geometrySchlickGGX(float NdotV, float roughness)
{
    float r = roughness + 1.0;
    float k = (r * r) / 8.0;
    return NdotV / max(NdotV * (1.0 - k) + k, 1e-5);
}

float geometrySmith(float NdotV, float NdotL, float roughness)
{
    return geometrySchlickGGX(NdotV, roughness) * geometrySchlickGGX(NdotL, roughness);
}

float3 fresnelSchlick(float cosTheta, float3 F0)
{
    return F0 + (1.0 - F0) * pow(saturate(1.0 - cosTheta), 5.0);
}

float3 fresnelSchlickRoughness(float cosTheta, float3 F0, float roughness)
{
    float3 oneMinusRoughness = float3(1.0 - roughness, 1.0 - roughness, 1.0 - roughness);
    return F0 + (max(oneMinusRoughness, F0) - F0) * pow(saturate(1.0 - cosTheta), 5.0);
}

// Direct lighting from one light (radiance already includes color * intensity * attenuation).
float3 evalLight(float3 n, float3 v, float3 l, float3 radiance, float3 diffuseColor,
                 float metallic, float roughness, float3 F0)
{
    float NdotL = saturate(dot(n, l));
    if (NdotL <= 0.0) return 0.0;
    float3 h = normalize(v + l);
    float NdotV = max(saturate(dot(n, v)), 1e-4);
    float NdotH = saturate(dot(n, h));
    float VdotH = saturate(dot(v, h));

    float D = distributionGGX(NdotH, roughness);
    float G = geometrySmith(NdotV, NdotL, roughness);
    float3 F = fresnelSchlick(VdotH, F0);
    float3 spec = (D * G * F) / max(4.0 * NdotV * NdotL, 1e-4);
    float3 kd = (1.0 - F) * (1.0 - metallic);
    float3 diffuse = kd * diffuseColor / kPI;
    return (diffuse + spec) * radiance * NdotL;
}

// Sprint 35: one local point / spot light from the StructuredBuffer (shared by tiled and fallback paths).
float3 evalLocalLight(LightData ld, float3 worldPos, float3 n, float3 v, float3 diffuseColor,
                      float metallic, float roughness, float3 F0)
{
    float range = ld.posRange.w;
    if (range <= 0.0) return float3(0.0, 0.0, 0.0);
    float3 toLight = ld.posRange.xyz - worldPos;
    float dist2 = dot(toLight, toLight);
    if (dist2 >= range * range) return float3(0.0, 0.0, 0.0);
    float dist = sqrt(max(dist2, 1e-6));
    float3 l = toLight / dist;
    float att = saturate(1.0 - dist / range);
    att *= att;
    if (ld.dirType.w > 0.5)
    {
        float cone = smoothstep(ld.cone.x, ld.cone.y, dot(-l, ld.dirType.xyz));
        att *= cone;
    }
    if (att <= 0.0) return float3(0.0, 0.0, 0.0);
    float3 radiance = toLinear(saturate(ld.colorIntensity.rgb)) * ld.colorIntensity.w * att * 2.8;
    return evalLight(n, v, l, radiance, diffuseColor, metallic, roughness, F0);
}

// ------------------------------------------------------------------ SSAO depth helpers (Sprint 29/34)
static const float kAoDepthRelativeTol = 0.03;  // 3% of view depth
static const float kAoDepthMinTol = 0.05;       // world units near the camera

float3 ssaoWorldPos(float2 uv, float depth)
{
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float4 wp = mul(float4(ndc, depth, 1.0), gInvViewProj);
    return wp.xyz / wp.w;
}

float ssaoLoadDepth(int2 px, int2 maxPx)
{
    int2 q = clamp(px, int2(0, 0), maxPx);
    return gDepthMap.Load(int3(q, 0)).r;
}

float ssaoViewDepth(float2 uv, float depth)
{
    float3 p = ssaoWorldPos(uv, depth);
    float3 camFwd = normalize(cross(gCamUp.xyz, gCamRight.xyz));
    return dot(p - gCamPos.xyz, camFwd);
}

// 1 when the tap is on the same surface as the centre, smoothly falling to 0 across a depth discontinuity.
float aoDepthWeight(float centerDepth, float tapDepth)
{
    float tol = max(kAoDepthMinTol, centerDepth * kAoDepthRelativeTol);
    float x = saturate(1.0 - abs(tapDepth - centerDepth) / tol);
    return x * x;
}

// Sprint 34: depth-aware bilateral upscale of the blurred half-resolution AO to full internal resolution.
float sampleAoUpscaled(float2 fragPx, float3 worldPos)
{
    float2 fullSize = gScreenParams.zw;
    int2 maxPx = int2((int)fullSize.x - 1, (int)fullSize.y - 1);
    float2 uv = fragPx * gScreenParams.xy;
    float2 aoSize = max(floor(fullSize * 0.5), float2(1.0, 1.0));
    int2 aoMax = int2((int)aoSize.x - 1, (int)aoSize.y - 1);
    float2 aoCoord = uv * aoSize - 0.5;
    float2 base = floor(aoCoord);
    float2 f = aoCoord - base;
    int2 b = int2(base);
    float3 camFwd = normalize(cross(gCamUp.xyz, gCamRight.xyz));
    float curDepth = dot(worldPos - gCamPos.xyz, camFwd);
    float tol = max(kAoDepthMinTol, curDepth * kAoDepthRelativeTol);
    float sumW = 0.0;
    float sumV = 0.0;
    float bestDiff = 1e30;
    float bestAo = 1.0;
    [unroll] for (int ty = 0; ty < 2; ++ty)
    {
        [unroll] for (int tx = 0; tx < 2; ++tx)
        {
            int2 tap = clamp(b + int2(tx, ty), int2(0, 0), aoMax);
            float bw = ((tx == 0) ? (1.0 - f.x) : f.x) * ((ty == 0) ? (1.0 - f.y) : f.y);
            float ao = gAoMap.Load(int3(tap, 0)).r;
            float2 tapUv = (float2(tap) + 0.5) / aoSize;
            int2 fpx = clamp(int2(tapUv * fullSize), int2(0, 0), maxPx);
            float rawD = ssaoLoadDepth(fpx, maxPx);
            float diff = 1e29;
            float dw = 0.0;
            if (rawD < 0.9999)
            {
                float tapDepth = ssaoViewDepth(tapUv, rawD);
                diff = abs(tapDepth - curDepth);
                dw = aoDepthWeight(curDepth, tapDepth);
            }
            float w = bw * dw;
            sumW += w;
            sumV += ao * w;
            if (diff < bestDiff)
            {
                bestDiff = diff;
                bestAo = ao;
            }
        }
    }
    // At a sub-texel silhouette no tap may match the fragment depth; fall back to the nearest-depth tap
    // (never blend in a background texel's AO across the edge).
    if (sumW < 1e-4) return bestAo;
    return sumV / sumW;
}

// ------------------------------------------------------------------ Main mesh pass

struct VSInput
{
    float3 pos : POSITION;
    float3 nrm : NORMAL;
    float2 uv : TEXCOORD0;
};

struct PSInput
{
    float4 sv : SV_POSITION;
    float3 worldPos : TEXCOORD0;
    float3 nrm : TEXCOORD1;
    float2 uv : TEXCOORD2;
    float emissiveIntensity : TEXCOORD3;
    float aoEnable : TEXCOORD4;      // Sprint 29: 1 = apply SSAO (opaque), 0 = skip (transparent)
    float4 color : COLOR0;
    float4 emissive : COLOR1;
};

PSInput VSMain(VSInput input, uint instId : SV_InstanceID)
{
    float4x4 model = gModel;
    float4 color = gColor;
    float4 emissive = gEmissive;
    float emissiveIntensity = gExtra.y;
    float aoEnable = gExtra.z;
    if (gInstanceMode != 0)
    {
        InstanceData inst = gInstances[gInstanceStart + instId];
        model = inst.model;
        color = inst.color;
        emissive = inst.emissive;
        emissiveIntensity = inst.extra.x;
        aoEnable = inst.extra.y;
    }
    PSInput o;
    float4 world = mul(float4(input.pos, 1.0), model);
    o.worldPos = world.xyz;
    o.nrm = transformNormal(input.nrm, model);
    o.sv = mul(float4(world.xyz, 1.0), gViewProj);
    o.uv = input.uv;
    o.color = color;
    o.emissive = emissive;
    o.emissiveIntensity = max(emissiveIntensity, 0.0);
    o.aoEnable = saturate(aoEnable);
    return o;
}

// Sprint 36: GPU-skinned variant used only by psoSkin_ (gInstanceMode 2 = instanced, 3 = legacy fallback).
// Reads the already deformed vertex from t18; the non-skinned VSMain above stays byte-for-byte equivalent.
PSInput SkinVSMain(VSInput input, uint instId : SV_InstanceID, uint vertId : SV_VertexID)
{
    float4x4 model = gModel;
    float4 color = gColor;
    float4 emissive = gEmissive;
    float emissiveIntensity = gExtra.y;
    float aoEnable = gExtra.z;
    uint skinIndex;
    if (gInstanceMode == 2)
    {
        InstanceData inst = gInstances[gInstanceStart + instId];
        model = inst.model;
        color = inst.color;
        emissive = inst.emissive;
        emissiveIntensity = inst.extra.x;
        aoEnable = inst.extra.y;
        skinIndex = (uint)(inst.extra.z + 0.5) + gDrawPad0 + vertId;
    }
    else
    {
        skinIndex = gDrawPad1 + gDrawPad0 + vertId;
    }
    SkinVertex sv = gSkinnedVertices[skinIndex];
    PSInput o;
    float4 world = mul(float4(sv.pos, 1.0), model);
    o.worldPos = world.xyz;
    o.nrm = transformNormal(sv.nrm, model);
    o.sv = mul(float4(world.xyz, 1.0), gViewProj);
    o.uv = sv.uv;
    o.color = color;
    o.emissive = emissive;
    o.emissiveIntensity = max(emissiveIntensity, 0.0);
    o.aoEnable = saturate(aoEnable);
    return o;
}

float4 PSMain(PSInput input) : SV_TARGET
{
    float3 texRgb = gTexture.Sample(gSampler, input.uv).rgb;
    float3 baseSrgb = input.color.rgb * texRgb;

    // Emissive colors are authored like bright display colors; convert them to linear radiance.
    // Sprint 26: keep HDR values (> 1) linear and multiply by emissiveIntensity (no saturate here).
    float3 emissiveLin = toLinear(max(input.emissive.rgb, 0.0)) * (kEmissiveGain * input.emissiveIntensity);

    int flags = (int)(input.emissive.w + 0.5);
    if ((flags & 1) != 0)
    {
        // Grid lines on flagged floor geometry (anti-aliased with screen-space derivatives).
        float2 g = input.worldPos.xz / 2.0;
        float2 d = abs(frac(g - 0.5) - 0.5) / max(fwidth(g), 1e-5);
        float gridLine = 1.0 - saturate(min(d.x, d.y));
        float fade = saturate(1.0 - length(input.worldPos.xz) / 70.0);
        baseSrgb = lerp(baseSrgb, float3(0.085, 0.22, 0.37), gridLine * 0.78 * fade);
        emissiveLin += float3(0.0025, 0.009, 0.020) * gridLine * fade;
    }

    // World-space normal, optionally perturbed by a tangent-space normal map.
    // The tangent frame is derived per-pixel from world-position / UV screen derivatives (no vertex tangents needed).
    float3 n = normalize(input.nrm);
    if (gMaterial.z > 0.5)
    {
        float3 dp1 = ddx(input.worldPos);
        float3 dp2 = ddy(input.worldPos);
        float2 duv1 = ddx(input.uv);
        float2 duv2 = ddy(input.uv);
        float3 dp2perp = cross(dp2, n);
        float3 dp1perp = cross(n, dp1);
        float3 T = dp2perp * duv1.x + dp1perp * duv2.x;
        float3 B = dp2perp * duv1.y + dp1perp * duv2.y;
        // ddy points down the screen in D3D, so the determinant is negative here and T/B come out negated: restore the sign.
        float handedness = (dot(dp1, dp2perp) < 0.0) ? -1.0 : 1.0;
        float invmax = handedness * rsqrt(max(max(dot(T, T), dot(B, B)), 1e-8));
        float3 nt = gNormalMap.Sample(gSampler, input.uv).xyz * 2.0 - 1.0;
        if (input.color.a > 0.5) nt.y = -nt.y;  // glTF normal maps: OpenGL (+Y up) -> engine TBN (+V down)
        float ntLen = length(nt);
        nt = ntLen > 1e-5 ? nt / ntLen : float3(0.0, 0.0, 1.0);
        n = normalize(T * (nt.x * invmax) + B * (nt.y * invmax) + n * max(nt.z, 0.05));
    }

    float metallic = saturate(gMaterial.x);
    float roughness = clamp(gMaterial.y, 0.045, 1.0);
    float ao = 1.0;
    if (gMaterial.w > 0.5)
    {
        float3 orm = gOrmMap.Sample(gSampler, input.uv).rgb;
        if (gMaterial.w > 1.5) ao = saturate(orm.r);  // 1 = roughness/metallic only, 2 = R channel holds AO
        roughness = clamp(orm.g, 0.045, 1.0);
        metallic = saturate(orm.b);
    }

    float3 baseLin = toLinear(baseSrgb);
    float3 diffuseColor = baseLin * (1.0 - metallic);
    float3 F0 = lerp(float3(0.04, 0.04, 0.04), baseLin, metallic);

    float3 ambientLin = toLinear(gAmbient.rgb);
    float3 sunLin = max(gSunColor.rgb, 0.0);

    float3 L = normalize(gSunDir.xyz);
    float3 V = normalize(gCamPos.xyz - input.worldPos);
    float NdotV = max(saturate(dot(n, V)), 1e-4);

    // Sun (shadowed) + warm directional specular.
    float shadow = sampleShadow(input.worldPos);
    float3 color = evalLight(n, V, L, sunLin * max(gSunColor.w, 0.0) * shadow, diffuseColor, metallic, roughness, F0);

    // Sprint 35: local point / spot lights from the StructuredBuffer, limited per pixel by screen-tile culling.
    // The CPU includes every light sphere that intersects the tile frustum (conservative), so no seams occur.
    // If any tile exceeded its cap, lightParams.w == 0 switches this frame to the all-lights fallback below.
    {
        uint activeLights = (uint)(gLightParams.x + 0.5);
        if (gLightParams.w < 0.5)
        {
            [loop] for (uint fi = 0u; fi < activeLights; ++fi)
            {
                color += evalLocalLight(gLights[fi], input.worldPos, n, V, diffuseColor, metallic, roughness, F0);
            }
        }
        else
        {
            uint tileCols = max(1u, (uint)(gLightParams.y + 0.5));
            uint tileRows = max(1u, (uint)(gLightParams.z + 0.5));
            uint tileCap = (uint)(gLightParams.w + 0.5);
            float2 internalSize = max(gScreenParams.zw, float2(1.0, 1.0));
            float2 tileUv = input.sv.xy * float2((float)tileCols, (float)tileRows) / internalSize;
            uint2 tile = min(uint2(max(floor(tileUv), 0.0)), uint2(tileCols - 1u, tileRows - 1u));
            LightTile lt = gLightTiles[tile.y * tileCols + tile.x];
            uint count = min(lt.count, tileCap);
            [loop] for (uint li = 0u; li < count; ++li)
            {
                uint lightIndex = gTileLightIndices[lt.offset + li];
                if (lightIndex >= activeLights) continue;
                color += evalLocalLight(gLights[lightIndex], input.worldPos, n, V, diffuseColor, metallic, roughness, F0);
            }
        }
    }

    // Sprint 29: SSAO from the single-sample depth prepass (ambient/IBL only; transparent skips it).
    float screenAo = 1.0;
    if (gAoParams.x > 0.0001 && input.aoEnable > 0.5)
    {
        screenAo = sampleAoUpscaled(input.sv.xy, input.worldPos);
    }
    float ambientOcclusion = ao * screenAo;

    // Ambient / indirect lighting (AO attenuates ambient and IBL only; direct sun/local lights and emissive are untouched).
    if (gEnvParams.x > 0.5)
    {
        // HDR environment map IBL: precomputed irradiance + GGX-prefiltered reflection + BRDF LUT.
        float3 irradiance = gIrradianceMap.SampleLevel(gIblSampler, n, 0).rgb;
        color += diffuseColor * irradiance * (gEnvParams.y * ambientOcclusion);
        float3 R = reflect(-V, n);
        const float kEnvMaxMip = 4.0;
        float3 prefiltered = gEnvMap.SampleLevel(gIblSampler, R, roughness * kEnvMaxMip).rgb;
        float2 brdf = gBrdfLut.SampleLevel(gIblSampler, float2(NdotV, roughness), 0).rg;
        color += prefiltered * (F0 * brdf.x + brdf.y) * (gEnvParams.y * ambientOcclusion);
    }
    else
    {
        // Legacy procedural IBL: hemisphere ambient diffuse + rough environment reflection.
        float hemi = 0.65 + 0.35 * saturate(n.y * 0.5 + 0.5);
        color += diffuseColor * ambientLin * hemi * ambientOcclusion;

        float3 R = reflect(-V, n);
        float envUp = saturate(R.y);
        float3 envSky = ambientLin * 2.4 + float3(0.030, 0.045, 0.075);
        float3 envGround = ambientLin * 0.80;
        float3 env = lerp(envGround, envSky, pow(envUp, 0.6));
        float3 Fenv = fresnelSchlickRoughness(NdotV, F0, roughness);
        color += env * Fenv * (1.0 - roughness * 0.65) * ambientOcclusion;
    }

    color += emissiveLin;

    float distCam = length(gCamPos.xyz - input.worldPos);
    float fog = saturate(1.0 - exp(-distCam * gSunDir.w));
    color = lerp(color, toLinear(gFogColor.rgb), fog);

    // Sprint 26: write linear HDR radiance to the R16G16B16A16_FLOAT scene target (no grade/saturate here).
    return float4(color, saturate(gExtra.x));
}

// ------------------------------------------------------------------ Shadow depth pass

struct ShadowVSInput
{
    float3 pos : POSITION;
    float3 nrm : NORMAL;
};

float4 ShadowVSMain(ShadowVSInput input, uint instId : SV_InstanceID) : SV_POSITION
{
    float4x4 model = gModel;
    if (gInstanceMode != 0) model = gInstances[gInstanceStart + instId].model;
    float4 world = mul(float4(input.pos, 1.0), model);
    // Offset slightly along the world-space normal (inverse-transpose) to reduce shadow acne.
    world.xyz += transformNormal(input.nrm, model) * (gShadowParams.z * 0.6);
    return mul(float4(world.xyz, 1.0), gLightViewProj[gShadowCascade]);
}

// Sprint 36: GPU-skinned shadow variant (used only by shadowSkinPso_).
float4 SkinShadowVSMain(ShadowVSInput input, uint instId : SV_InstanceID, uint vertId : SV_VertexID) : SV_POSITION
{
    float4x4 model = gModel;
    uint skinIndex;
    if (gInstanceMode == 2)
    {
        InstanceData inst = gInstances[gInstanceStart + instId];
        model = inst.model;
        skinIndex = (uint)(inst.extra.z + 0.5) + gDrawPad0 + vertId;
    }
    else
    {
        skinIndex = gDrawPad1 + gDrawPad0 + vertId;
    }
    SkinVertex sv = gSkinnedVertices[skinIndex];
    float4 world = mul(float4(sv.pos, 1.0), model);
    world.xyz += transformNormal(sv.nrm, model) * (gShadowParams.z * 0.6);
    return mul(float4(world.xyz, 1.0), gLightViewProj[gShadowCascade]);
}

// Sprint 29: single-sample depth prepass (opaque geometry) before SSAO.
float4 DepthVSMain(ShadowVSInput input, uint instId : SV_InstanceID) : SV_POSITION
{
    float4x4 model = gModel;
    if (gInstanceMode != 0) model = gInstances[gInstanceStart + instId].model;
    return mul(mul(float4(input.pos, 1.0), model), gViewProj);
}

// Sprint 36: GPU-skinned depth prepass variant (used only by depthPrepassSkinPso_).
float4 SkinDepthVSMain(ShadowVSInput input, uint instId : SV_InstanceID, uint vertId : SV_VertexID) : SV_POSITION
{
    float4x4 model = gModel;
    uint skinIndex;
    if (gInstanceMode == 2)
    {
        InstanceData inst = gInstances[gInstanceStart + instId];
        model = inst.model;
        skinIndex = (uint)(inst.extra.z + 0.5) + gDrawPad0 + vertId;
    }
    else
    {
        skinIndex = gDrawPad1 + gDrawPad0 + vertId;
    }
    return mul(mul(float4(gSkinnedVertices[skinIndex].pos, 1.0), model), gViewProj);
}

// ------------------------------------------------------------------ Sprint 36: GPU skinning compute
// One dispatch deforms one character's packed skinned vertices into the frame slot's output buffer
// (gSkinOutput). The same result is reused by the shadow cascades, depth prepass and main pass.
// Math matches the CPU reference skinGltfVertices(): weighted position/normal sum, divide by the
// valid weight sum, normalize the normal, skip non-finite / degenerate results.

[numthreads(64, 1, 1)]
void SkinCS(uint3 tid : SV_DispatchThreadID)
{
    uint i = tid.x;
    if (i >= gSkinParam0) return;
    SkinSourceVertex v = gSkinSource[i];
    float4 pos = float4(0.0, 0.0, 0.0, 0.0);
    float4 nrm = float4(0.0, 0.0, 0.0, 0.0);
    float wsum = 0.0;
    [unroll] for (int k = 0; k < 4; ++k)
    {
        float w = v.weights[k];
        if (!(w > 0.0)) continue;
        uint ji = v.joints[k];
        if (ji >= gSkinParam1) continue;
        float4x4 m = gSkinBones[ji].m;
        pos += w * mul(float4(v.pos, 1.0), m);
        nrm += w * mul(float4(v.nrm, 0.0), m);
        wsum += w;
    }
    SkinVertex o;
    o.pos = v.pos;
    o.nrm = v.nrm;
    o.uv = v.uv;
    if (wsum > 1e-6)
    {
        float inv = 1.0 / wsum;
        float3 p = pos.xyz * inv;
        if (abs(p.x) < 3.0e38 && abs(p.y) < 3.0e38 && abs(p.z) < 3.0e38 && p.x == p.x && p.y == p.y && p.z == p.z)
            o.pos = p;
        float3 nRaw = nrm.xyz * inv;
        float nlen = length(nRaw);
        if (nlen > 1e-8 && nlen < 3.0e38 && nlen == nlen)
            o.nrm = nRaw / nlen;
    }
    gSkinOutput[i] = o;
}

// ------------------------------------------------------------------ Sky pass
// Fullscreen triangle drawn before geometry (depth disabled). gModel carries inverse(view * projection).

struct SkyVSOut
{
    float4 sv : SV_POSITION;
    float2 ndc : TEXCOORD0;
};

SkyVSOut SkyVSMain(uint vid : SV_VertexID)
{
    float2 p = float2((vid == 1) ? 3.0 : -1.0, (vid == 2) ? 3.0 : -1.0);
    SkyVSOut o;
    o.ndc = p;
    o.sv = float4(p, 1.0, 1.0);
    return o;
}

float4 SkyPSMain(SkyVSOut input) : SV_TARGET
{
    float4 farW = mul(float4(input.ndc, 1.0, 1.0), gModel);
    float3 dir = normalize(farW.xyz / farW.w - gCamPos.xyz);

    float3 horizonLin = toLinear(gFogColor.rgb);
    // Zenith is a deeper blue than the horizon; both stay in linear space until the final grade.
    float3 zenithLin = horizonLin * 2.0 + float3(0.004, 0.012, 0.040);

    float up = saturate(dir.y);
    float t = pow(up, 0.50);
    float3 sky = lerp(horizonLin, zenithLin, t);

    // Warm glow around the sun direction (subtle horizon light).
    float3 L = normalize(gSunDir.xyz);
    float sunDot = saturate(dot(dir, L));
    sky += float3(1.0, 0.50, 0.20) * (pow(sunDot, 220.0) * 1.2 + pow(sunDot, 10.0) * 0.10);

    // Below the horizon (visible past the floor edge) keep the fog color.
    sky = lerp(horizonLin, sky, saturate(dir.y * 12.0 + 0.15));

    // Faint stars in the upper sky using a hashed grid on the view direction.
    if (dir.y > 0.04)
    {
        float3 g = dir * 190.0;
        float3 cell = floor(g);
        float3 f = frac(g) - 0.5;
        float h = frac(sin(dot(cell, float3(12.9898, 78.233, 37.719))) * 43758.5453);
        float star = step(0.9965, h) * saturate(1.0 - length(f) * 3.2);
        sky += float3(0.7, 0.8, 1.0) * star * 0.55 * saturate(dir.y * 3.0);
    }

    // Sprint 26: linear HDR sky; exposure/tonemap/gamma are applied in the separate tone-map pass.
    return float4(max(sky, 0.0), 1.0);
}

// ------------------------------------------------------------------ HUD / 2D UI pass
// Root constants at b4: x = target width, y = target height. Texture t2 = glyph atlas (RGB white, A = coverage).
cbuffer HudConstants : register(b4)
{
    float4 gHudScreen;
};

Texture2D gHudTexture : register(t2);
SamplerState gHudSampler : register(s2);

struct HudVSInput
{
    float2 pos : POSITION;
    float2 uv : TEXCOORD0;
    float4 color : COLOR0;
};

struct HudPSInput
{
    float4 sv : SV_POSITION;
    float2 uv : TEXCOORD0;
    float4 color : COLOR0;
};

HudPSInput HudVSMain(HudVSInput input)
{
    HudPSInput o;
    float2 ndc = float2(input.pos.x / gHudScreen.x * 2.0 - 1.0, 1.0 - input.pos.y / gHudScreen.y * 2.0);
    o.sv = float4(ndc, 0.0, 1.0);
    o.uv = input.uv;
    o.color = input.color;
    return o;
}

float4 HudPSMain(HudPSInput input) : SV_TARGET
{
    float coverage = gHudTexture.Sample(gHudSampler, input.uv).a;
    return float4(input.color.rgb, input.color.a * coverage);
}

// ------------------------------------------------------------------ Additive billboard particles (Sprint 16)
// Shares the main root signature/cbuffers: b1 model = Scaling * RotationY * Translation, b2 color, b3 emissive.
struct ParticleVSOut
{
    float4 sv : SV_POSITION;
    float2 uv : TEXCOORD0;
    float emissiveIntensity : TEXCOORD1;
    float4 color : COLOR0;
    float4 emissive : COLOR1;
    float viewDepth : TEXCOORD2;    // Sprint 39: camera view-space Z of this sprite vertex (world units)
    float softDistance : TEXCOORD3; // Sprint 39: soft depth fade distance in meters (0 = disabled)
};

ParticleVSOut ParticleVSMain(VSInput input, uint instId : SV_InstanceID)
{
    float4x4 model = gModel;
    float4 color = gColor;
    float4 emissive = gEmissive;
    float emissiveIntensity = gExtra.y;
    float softDistance = gExtra.w;  // legacy particle path: b2 gExtra.w carries softDistance (Sprint 39)
    if (gInstanceMode != 0)
    {
        InstanceData inst = gInstances[gInstanceStart + instId];
        model = inst.model;
        color = inst.color;
        emissive = inst.emissive;
        emissiveIntensity = inst.extra.x;
        softDistance = inst.extra.y;  // Sprint 39: per-sprite soft depth fade distance
    }
    float3 center = float3(model._m30, model._m31, model._m32);
    float sx = length(float3(model._m00, model._m01, model._m02));
    float sy = length(float3(model._m10, model._m11, model._m12));
    float3 world = center + gCamRight.xyz * (input.pos.x * sx) + gCamUp.xyz * (input.pos.z * sy);
    // Same view-depth convention as SSAO / cascaded shadows: dot(world - eye, camera forward).
    float3 camFwd = normalize(cross(gCamUp.xyz, gCamRight.xyz));
    ParticleVSOut o;
    o.sv = mul(float4(world, 1.0), gViewProj);
    o.uv = input.uv;
    o.emissiveIntensity = max(emissiveIntensity, 0.0);
    o.color = color;
    o.emissive = emissive;
    o.viewDepth = dot(world - gCamPos.xyz, camFwd);
    o.softDistance = max(softDistance, 0.0);
    return o;
}

float4 ParticlePSMain(ParticleVSOut input) : SV_TARGET
{
    float2 q = input.uv * 2.0 - 1.0;
    float r = saturate(1.0 - length(q));
    // Sprint 38: the sprite texture (t0) modulates the round glow. The default white 1x1 texture leaves it
    // unchanged. Luminance (linearized like base color) times alpha supports both RGB glow maps on black and
    // white RGBA sprites whose shape lives in the alpha channel. Additive blend is ONE/ONE; alpha is unused.
    float4 sprite = gTexture.Sample(gSampler, input.uv);
    float3 spriteLin = toLinear(saturate(sprite.rgb));
    float spriteLum = dot(spriteLin, float3(0.2126, 0.7152, 0.0722));
    float spriteMask = saturate(spriteLum * sprite.a);
    float glow = r * r * spriteMask;
    float3 baseLin = toLinear(saturate(input.color.rgb));
    // Sprint 26: linear HDR additive glow (no saturate/tone map here; tonemapped by the post pass).
    float3 emLin = toLinear(max(input.emissive.rgb, 0.0)) * (kEmissiveGain * 1.5 * input.emissiveIntensity);
    float3 col = (baseLin * 0.55 + emLin) * glow;
    // Sprint 39: soft particles. Fade the sprite where its view depth approaches the opaque scene depth.
    // gDepthMap (t10) is the single-sample 1x depth prepass at internal resolution, so this works the same
    // with 4x MSAA and the 1x fallback (no MSAA depth resolve needed). Background (cleared to 1.0) and
    // softDistance == 0 leave the sprite unchanged.
    if (input.softDistance > 1e-5)
    {
        int2 maxPx = int2((int)gScreenParams.z - 1, (int)gScreenParams.w - 1);
        int2 px = clamp(int2(input.sv.xy), int2(0, 0), maxPx);
        float sceneRaw = gDepthMap.Load(int3(px, 0)).r;
        if (sceneRaw < 0.9999)
        {
            float sceneViewZ = ssaoViewDepth(input.sv.xy * gScreenParams.xy, sceneRaw);
            float softFade = saturate((sceneViewZ - input.viewDepth) / input.softDistance);
            col *= softFade;
        }
    }
    return float4(max(col, 0.0), 1.0);
}

// ------------------------------------------------------------------ Post passes (Sprint 26: HDR bloom -> tone map -> FXAA)
// Separate root signature: b5 root constants (16 dwords), t5 source SRV table, t6 bloom SRV table,
// t7 exposure SRV table (Sprint 41), static s5 linear clamp.
cbuffer PostConstants : register(b5)
{
    float4 gPost;   // x: source texel X, y: source texel Y, z: bloom strength, w: HDR linear bloom threshold
    float4 gPost2;  // x: FXAA enabled (0/1), y: exposure (manual; auto-exposure seed), z: saturation, w: contrast
    float4 gPost3;  // x: bloom upsample weight, y: auto-exposure speed (1/s), z: auto-exposure key, w: adaptation dt (s)
    float4 gPost4;  // x: auto-exposure enabled (0/1), y: exposure history invalid (0/1), z: auto min, w: auto max
};

Texture2D gPostSource : register(t5);     // HDR scene target (bloom / tone map) or LDR image (FXAA)
Texture2D gPostBloom : register(t6);      // HDR bloom accumulation (tone map)
Texture2D gPostExposure : register(t7);   // Sprint 41: previous / current adapted exposure (1x1 R32_FLOAT)
SamplerState gPostSampler : register(s5);

struct PostVSOut
{
    float4 sv : SV_POSITION;
    float2 uv : TEXCOORD0;
};

PostVSOut PostVSMain(uint vid : SV_VertexID)
{
    float2 p = float2((vid == 1) ? 3.0 : -1.0, (vid == 2) ? 3.0 : -1.0);
    PostVSOut o;
    o.sv = float4(p, 0.0, 1.0);
    o.uv = float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5);
    return o;
}

static const float3 kLuma = float3(0.299, 0.587, 0.114);

float3 samplePost(float2 uv)
{
    return max(gPostSource.SampleLevel(gPostSampler, uv, 0).rgb, 0.0);
}

// Bright-pass with soft knee on linear HDR luminance.
float3 prefilterSample(float2 uv)
{
    float3 c = samplePost(uv);
    float br = max(c.r, max(c.g, c.b));
    float knee = max(gPost.w * 0.5, 1e-4);
    float soft = clamp(br - gPost.w + knee, 0.0, 2.0 * knee);
    soft = soft * soft / (4.0 * knee);
    float contrib = max(soft, br - gPost.w) / max(br, 1e-4);
    return c * contrib;
}

// Bright-pass + half-resolution downsample (4 bilinear taps covering the 2x2 footprint).
float4 BloomPrefilterPSMain(PostVSOut input) : SV_TARGET
{
    float2 texel = gPost.xy;
    float2 uv = input.uv;
    float3 sum = prefilterSample(uv + texel * float2(-0.5, -0.5)) +
                 prefilterSample(uv + texel * float2(0.5, -0.5)) +
                 prefilterSample(uv + texel * float2(-0.5, 0.5)) +
                 prefilterSample(uv + texel * float2(0.5, 0.5));
    return float4(sum * 0.25, 1.0);
}

// 13-tap progressive downsample (weights sum to 1).
float4 BloomDownPSMain(PostVSOut input) : SV_TARGET
{
    float2 texel = gPost.xy;
    float2 uv = input.uv;
    float3 A = samplePost(uv + texel * float2(-2.0, -2.0));
    float3 B = samplePost(uv + texel * float2(0.0, -2.0));
    float3 C = samplePost(uv + texel * float2(2.0, -2.0));
    float3 D = samplePost(uv + texel * float2(-2.0, 0.0));
    float3 E = samplePost(uv);
    float3 F = samplePost(uv + texel * float2(2.0, 0.0));
    float3 G = samplePost(uv + texel * float2(-2.0, 2.0));
    float3 H = samplePost(uv + texel * float2(0.0, 2.0));
    float3 I = samplePost(uv + texel * float2(2.0, 2.0));
    float3 J = samplePost(uv + texel * float2(-1.0, -1.0));
    float3 K = samplePost(uv + texel * float2(1.0, -1.0));
    float3 L = samplePost(uv + texel * float2(-1.0, 1.0));
    float3 M = samplePost(uv + texel * float2(1.0, 1.0));
    float3 res = E * 0.125 + (A + C + G + I) * 0.03125 + (B + D + F + H) * 0.0625 + (J + K + L + M) * 0.125;
    return float4(res, 1.0);
}

// 3x3 tent upsample; the pipeline adds the result onto the next larger mip (ONE/ONE additive blend).
float4 BloomUpPSMain(PostVSOut input) : SV_TARGET
{
    float2 texel = gPost.xy;
    float2 uv = input.uv;
    float3 c = samplePost(uv) * 4.0;
    c += (samplePost(uv + texel * float2(-1.0, 0.0)) + samplePost(uv + texel * float2(1.0, 0.0)) +
          samplePost(uv + texel * float2(0.0, -1.0)) + samplePost(uv + texel * float2(0.0, 1.0))) * 2.0;
    c += samplePost(uv + texel * float2(-1.0, -1.0)) + samplePost(uv + texel * float2(1.0, -1.0)) +
         samplePost(uv + texel * float2(-1.0, 1.0)) + samplePost(uv + texel * float2(1.0, 1.0));
    return float4(c * (0.0625 * max(gPost3.x, 0.0)), 1.0);
}

// HDR scene + HDR bloom -> exposure / ACES tone map / gamma / saturation / contrast. Only 8-bit conversion point.
float4 TonemapPSMain(PostVSOut input) : SV_TARGET
{
    float3 hdr = samplePost(input.uv);
    float3 bloom = 0.0;
    if (gPost.z > 0.0)
    {
        bloom = max(gPostBloom.SampleLevel(gPostSampler, input.uv, 0).rgb, 0.0);
    }
    float3 combined = max(hdr + bloom * gPost.z, 0.0);
    // Sprint 41: adapted exposure when auto exposure is enabled, otherwise the manual render.exposure value.
    float3 gradeParams = float3(gPost2.y, gPost2.z, gPost2.w);
    if (gPost4.x > 0.5)
    {
        gradeParams.x = gPostExposure.Load(int3(0, 0, 0));
    }
    float3 ldr = tonemapGrade(combined, float4(gradeParams, 1.0));
    return float4(ldr, 1.0);
}

// FXAA 3.11-style edge-directed blend on the tone-mapped LDR image (after the tone-map pass).
float3 fxaaSample(float2 uv)
{
    return gPostSource.SampleLevel(gPostSampler, uv, 0).rgb;
}

float4 FxaaPSMain(PostVSOut input) : SV_TARGET
{
    float2 uv = input.uv;
    float2 texel = gPost.xy;
    float3 rgbM = fxaaSample(uv);
    if (gPost2.x < 0.5) return float4(rgbM, 1.0);

    float3 rgbNW = fxaaSample(uv + float2(-1.0, -1.0) * texel);
    float3 rgbNE = fxaaSample(uv + float2(1.0, -1.0) * texel);
    float3 rgbSW = fxaaSample(uv + float2(-1.0, 1.0) * texel);
    float3 rgbSE = fxaaSample(uv + float2(1.0, 1.0) * texel);

    float lumaM = dot(rgbM, kLuma);
    float lumaNW = dot(rgbNW, kLuma);
    float lumaNE = dot(rgbNE, kLuma);
    float lumaSW = dot(rgbSW, kLuma);
    float lumaSE = dot(rgbSE, kLuma);
    float lumaMin = min(lumaM, min(min(lumaNW, lumaNE), min(lumaSW, lumaSE)));
    float lumaMax = max(lumaM, max(max(lumaNW, lumaNE), max(lumaSW, lumaSE)));
    if ((lumaMax - lumaMin) < max(0.0312, lumaMax * 0.125)) return float4(rgbM, 1.0);

    float2 dir;
    dir.x = -((lumaNW + lumaNE) - (lumaSW + lumaSE));
    dir.y = ((lumaNW + lumaSW) - (lumaNE + lumaSE));
    float dirReduce = max((lumaNW + lumaNE + lumaSW + lumaSE) * 0.03125, 0.0078125);
    float rcpDirMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + dirReduce);
    dir = clamp(dir * rcpDirMin, float2(-8.0, -8.0), float2(8.0, 8.0)) * texel;

    float3 rgbA = 0.5 * (fxaaSample(uv + dir * (1.0 / 3.0 - 0.5)) + fxaaSample(uv + dir * (2.0 / 3.0 - 0.5)));
    float3 rgbB = rgbA * 0.5 + 0.25 * (fxaaSample(uv - dir * 0.5) + fxaaSample(uv + dir * 0.5));
    float lumaB = dot(rgbB, kLuma);
    if (lumaB < lumaMin || lumaB > lumaMax) return float4(rgbA, 1.0);
    return float4(rgbB, 1.0);
}

// ------------------------------------------------------------------ Auto exposure (Sprint 41)
// Fixed 32x18 sample grid over the resolved HDR scene target (independent of output / internal resolution).
static const int kAutoExposureCols = 32;
static const int kAutoExposureRows = 18;
static const float kAutoExposureLumMin = 1e-4;   // floor of the log2 domain (pure black pixels)
static const float kAutoExposureLumMax = 64.0;   // clamp very bright outliers (emitters / sun glints)

// 1x1 pass: luminance measurement + temporal adaptation in one draw. Reads the resolved HDR scene (t5, linear
// radiance before bloom / exposure / tone map) and the previous adapted exposure (t7), writes the new adapted
// exposure (R32_FLOAT). The next exposure is lerp(prev, clamp(key / logAvgLum, min, max), 1 - exp(-speed * dt)).
float4 AutoExposurePSMain(PostVSOut input) : SV_TARGET
{
    float sumLog = 0.0;
    int count = 0;
    [loop] for (int y = 0; y < kAutoExposureRows; ++y)
    {
        [loop] for (int x = 0; x < kAutoExposureCols; ++x)
        {
            float2 uv = (float2(x, y) + 0.5) / float2(kAutoExposureCols, kAutoExposureRows);
            float3 c = gPostSource.SampleLevel(gPostSampler, uv, 0).rgb;
            // Ignore non-finite samples and clamp negatives / extremes before the geometric mean.
            if (any(isnan(c)) || any(isinf(c))) continue;
            c = max(c, 0.0);
            float lum = dot(c, float3(0.2126, 0.7152, 0.0722));
            lum = clamp(lum, kAutoExposureLumMin, kAutoExposureLumMax);
            sumLog += log2(lum);
            ++count;
        }
    }
    float avgLog = (count > 0) ? (sumLog / (float)count) : log2(kAutoExposureLumMin);
    float avgLum = exp2(avgLog);
    float minExp = gPost4.z;
    float maxExp = gPost4.w;
    float key = max(gPost3.z, 1e-4);
    float target = clamp(key / max(avgLum, 1e-6), minExp, maxExp);
    // History: the previous frame's adapted exposure, or the manual render.exposure on the first adapted frame.
    float prev = (gPost4.y > 0.5) ? clamp(gPost2.y, minExp, maxExp)
                                  : clamp(gPostExposure.Load(int3(0, 0, 0)), minExp, maxExp);
    float dt = max(gPost3.w, 0.0);
    float t = 1.0 - exp(-max(gPost3.y, 0.0) * dt);
    float adapted = clamp(lerp(prev, target, t), minExp, maxExp);
    return float4(adapted, 0.0, 0.0, 1.0);
}

// ------------------------------------------------------------------ SSAO (Sprint 29) + blur (Sprint 34)
// Reads the single-sample depth prepass (t10) and writes visibility into a half-resolution R8 target. Uses the main
// root signature (b0 Frame + table t7..t12); PostVSMain provides the fullscreen triangle.
float4 SsaoPSMain(PostVSOut input) : SV_TARGET
{
    if (gAoParams.x <= 0.0001) return float4(1.0, 1.0, 1.0, 1.0);
    float2 fullSize = gScreenParams.zw;
    float2 screenUV = input.uv;
    int2 maxPx = int2((int)fullSize.x - 1, (int)fullSize.y - 1);
    int2 px = clamp(int2(screenUV * fullSize), int2(0, 0), maxPx);
    float depth = ssaoLoadDepth(px, maxPx);
    if (depth >= 0.9999) return float4(1.0, 1.0, 1.0, 1.0);
    float3 p = ssaoWorldPos(screenUV, depth);

    // Normal from the nearer neighbor on each axis (robust at depth discontinuities).
    float2 texel = gScreenParams.xy;
    float dR = ssaoLoadDepth(px + int2(1, 0), maxPx);
    float dL = ssaoLoadDepth(px + int2(-1, 0), maxPx);
    float dD = ssaoLoadDepth(px + int2(0, 1), maxPx);
    float dU = ssaoLoadDepth(px + int2(0, -1), maxPx);
    float3 pR = ssaoWorldPos(screenUV + float2(texel.x, 0.0), dR);
    float3 pL = ssaoWorldPos(screenUV - float2(texel.x, 0.0), dL);
    float3 pD = ssaoWorldPos(screenUV + float2(0.0, texel.y), dD);
    float3 pU = ssaoWorldPos(screenUV - float2(0.0, texel.y), dU);
    float3 dx = (abs(dR - depth) < abs(dL - depth)) ? (pR - p) : (p - pL);
    float3 dy = (abs(dD - depth) < abs(dU - depth)) ? (pD - p) : (p - pU);
    float3 n = cross(dx, dy);
    float nLen = length(n);
    float3 toCam = gCamPos.xyz - p;
    float3 V = toCam / max(length(toCam), 1e-4);
    if (nLen < 1e-9)
        n = V;
    else
    {
        n /= nLen;
        if (dot(n, V) < 0.0) n = -n;
    }

    // Rotated tangent frame (interleaved gradient noise).
    float noise = frac(52.9829189 * frac(0.06711056 * px.x + 0.00583715 * px.y));
    float angle = noise * 6.28318530718;
    float cs = cos(angle);
    float sn = sin(angle);
    float3 axis = (abs(n.y) < 0.99) ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    float3 t0 = normalize(cross(axis, n));
    float3 b0 = cross(n, t0);
    float3 T = normalize(t0 * cs + b0 * sn);
    float3 B = cross(n, T);

    float radius = max(gAoParams.y, 0.01);
    float bias = max(gAoParams.z, 0.0);
    float3 camFwd = normalize(cross(gCamUp.xyz, gCamRight.xyz));
    const int kSampleCount = 16;
    float occ = 0.0;
    [loop] for (int i = 0; i < kSampleCount; ++i)
    {
        float u = (i + 0.5) / kSampleCount;
        float v = frac((i + 0.5) * 0.61803398875);
        float r = sqrt(u);
        float phi = 6.28318530718 * v;
        float3 local = float3(r * cos(phi), r * sin(phi), sqrt(max(0.0, 1.0 - u)));
        float scale = lerp(0.15, 1.0, (i + 0.5) / kSampleCount);
        float3 sampleDir = normalize(T * local.x + B * local.y + n * local.z);
        float3 sp = p + n * bias + sampleDir * (radius * scale);
        float4 clip = mul(float4(sp, 1.0), gViewProj);
        if (clip.w <= 0.0) continue;
        float2 suv = float2(clip.x / clip.w * 0.5 + 0.5, 0.5 - clip.y / clip.w * 0.5);
        if (suv.x <= 0.0 || suv.x >= 1.0 || suv.y <= 0.0 || suv.y >= 1.0) continue;
        int2 spx = clamp(int2(suv * fullSize), int2(0, 0), maxPx);
        float sceneD = ssaoLoadDepth(spx, maxPx);
        if (sceneD >= 0.9999) continue;
        float3 sceneP = ssaoWorldPos(suv, sceneD);
        float sceneViewZ = dot(sceneP - gCamPos.xyz, camFwd);
        float sampleViewZ = dot(sp - gCamPos.xyz, camFwd);
        float depthDelta = sampleViewZ - sceneViewZ;
        if (depthDelta > bias && depthDelta < radius)
        {
            float rangeCheck = smoothstep(1.0, 0.4, length(sceneP - p) / radius);
            occ += rangeCheck;
        }
    }
    float ao = saturate(1.0 - (occ / kSampleCount) * gAoParams.x);
    return float4(ao, ao, ao, 1.0);
}

// Sprint 34: separable 5-tap depth-aware Gaussian blur of the half-res AO target.
// Horizontal reads t11 (gAoMap) and writes aoBlurTarget_; vertical reads t12 (gAoBlurMap) and writes aoTarget_.
float4 aoBlurMain(PostVSOut input, int2 dir, bool readBlur)
{
    if (gAoParams.x <= 0.0001) return float4(1.0, 1.0, 1.0, 1.0);
    float2 fullSize = gScreenParams.zw;
    float2 aoSize = max(floor(fullSize * 0.5), float2(1.0, 1.0));
    int2 maxPx = int2((int)fullSize.x - 1, (int)fullSize.y - 1);
    int2 aoMax = int2((int)aoSize.x - 1, (int)aoSize.y - 1);
    int2 centerPx = clamp(int2(input.uv * aoSize), int2(0, 0), aoMax);
    float2 centerUv = (float2(centerPx) + 0.5) / aoSize;
    int2 fpx = clamp(int2(centerUv * fullSize), int2(0, 0), maxPx);
    float rawCenter = ssaoLoadDepth(fpx, maxPx);
    if (rawCenter >= 0.9999) return float4(1.0, 1.0, 1.0, 1.0);
    float centerDepth = ssaoViewDepth(centerUv, rawCenter);
    static const float kWeights[5] = {0.06136, 0.24477, 0.38774, 0.24477, 0.06136};
    float sumW = 0.0;
    float sumV = 0.0;
    [unroll] for (int i = -2; i <= 2; ++i)
    {
        int2 tapPx = clamp(centerPx + dir * i, int2(0, 0), aoMax);
        float ao = readBlur ? gAoBlurMap.Load(int3(tapPx, 0)).r : gAoMap.Load(int3(tapPx, 0)).r;
        float2 tapUv = (float2(tapPx) + 0.5) / aoSize;
        int2 tfpx = clamp(int2(tapUv * fullSize), int2(0, 0), maxPx);
        float rawD = ssaoLoadDepth(tfpx, maxPx);
        float dw = 0.0;
        if (rawD < 0.9999)
        {
            float tapDepth = ssaoViewDepth(tapUv, rawD);
            dw = aoDepthWeight(centerDepth, tapDepth);
        }
        float w = kWeights[i + 2] * dw;
        sumW += w;
        sumV += ao * w;
    }
    if (sumW < 1e-5)
    {
        float fallback = readBlur ? gAoBlurMap.Load(int3(centerPx, 0)).r : gAoMap.Load(int3(centerPx, 0)).r;
        return float4(fallback, fallback, fallback, 1.0);
    }
    float result = sumV / sumW;
    return float4(result, result, result, 1.0);
}

float4 AoBlurHPSMain(PostVSOut input) : SV_TARGET
{
    return aoBlurMain(input, int2(1, 0), false);
}

float4 AoBlurVPSMain(PostVSOut input) : SV_TARGET
{
    return aoBlurMain(input, int2(0, 1), true);
}
