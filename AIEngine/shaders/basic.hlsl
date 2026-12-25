// AIEngine shader: PBR-lite Cook-Torrance (GGX metallic/roughness) sun + local point/spot lights
// + procedural IBL ambient, directional shadow map (PCF), gradient sky pass, fog, filmic tone map + gamma.
// Compiled at startup by the engine with D3DCompile, so shader edits do not need a C++ rebuild.

#pragma pack_matrix(row_major)

cbuffer Frame : register(b0)
{
    float4x4 gViewProj;
    float4x4 gLightViewProj;
    float4 gCamPos;        // xyz: camera world position
    float4 gSunDir;        // xyz: normalized direction TO the sun, w: fog density
    float4 gAmbient;       // rgb: ambient light color (sRGB-authored)
    float4 gFogColor;      // rgb: fog / horizon color (sRGB-authored)
    float4 gShadowParams;  // x: texel size, y: depth bias, z: normal offset, w: enabled
    float4 gLightPos[8];   // xyz: world position, w: range (0 = unused)
    float4 gLightColor[8]; // rgb: authored color, w: intensity
    float4 gLightDir[8];   // xyz: normalized spot direction, w: type (0 point, 1 spot)
    float4 gLightCone[8];  // x: cos(outer), y: cos(inner)
    float4 gGrade;         // x: exposure, y: saturation, z: contrast, w: unused (Sprint 13)
    float4 gCamRight;      // xyz: camera right vector (billboard particles, Sprint 16)
    float4 gCamUp;         // xyz: camera up vector
    float4 gSunColor;      // rgb: sun color multiplier, w: sun intensity (Sprint 18)
};

cbuffer Object : register(b1)
{
    float4x4 gModel;       // mesh: model matrix; sky pass: inverse(view * projection)
};

cbuffer Material : register(b2)
{
    float4 gColor;         // rgb: base color (multiplied with texture, sRGB-authored); a: glTF normal-map flip flag
    float4 gMaterial;      // x: metallic, y: roughness, z: normal-map flag, w: ORM mode (0 none, 1 rough/metal, 2 +AO)
    float4 gExtra;         // x: opacity (1 = opaque; < 1 for alpha-blended transparent pass)
};

cbuffer Material2 : register(b3)
{
    float4 gEmissive;      // rgb: emissive color (sRGB-authored HDR); w: flags (bit0 = grid floor)
};

// Sprint 24: instanced draws. gInstanceMode==0 uses the b1/b2/b3 root constants (legacy/single draws);
// gInstanceMode==1 reads per-instance model matrix, color (a = glTF normal flip) and emissive (w = flags).
struct InstanceData
{
    float4x4 model;
    float4 color;
    float4 emissive;
};
StructuredBuffer<InstanceData> gInstances : register(t6);
cbuffer DrawParams : register(b6)
{
    uint gInstanceStart;
    uint gInstanceMode;
    uint gDrawPad0;
    uint gDrawPad1;
};

Texture2D gTexture : register(t0);
Texture2D gShadowMap : register(t1);
Texture2D gNormalMap : register(t3);   // tangent-space normal map (RGB, linear 0..1)
Texture2D gOrmMap : register(t4);      // R = AO, G = roughness, B = metallic
SamplerState gSampler : register(s0);
SamplerComparisonState gShadowSampler : register(s1);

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

// Exposure -> ACES-like tone map -> display gamma -> saturation (Rec.709 luma) -> contrast around display mid-gray 0.5.
float3 grade(float3 linearColor)
{
    float3 c = toGamma(toneMap(linearColor * max(gGrade.x, 0.0001)));
    float luma = dot(c, float3(0.2126, 0.7152, 0.0722));
    c = lerp(float3(luma, luma, luma), c, gGrade.y);
    return saturate((c - 0.5) * gGrade.z + 0.5);
}

// 3x3 PCF shadow lookup: returns 0 (in shadow) .. 1 (lit).
float sampleShadow(float3 worldPos)
{
    if (gShadowParams.w < 0.5) return 1.0;
    float4 sp = mul(float4(worldPos, 1.0), gLightViewProj);
    float3 ndc = sp.xyz / sp.w;
    float2 uv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    float depth = ndc.z - gShadowParams.y;
    if (uv.x <= 0.0 || uv.x >= 1.0 || uv.y <= 0.0 || uv.y >= 1.0) return 1.0;
    if (depth <= 0.0 || depth >= 1.0) return 1.0;
    float sum = 0.0;
    float texel = gShadowParams.x;
    [unroll] for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll] for (int dx = -1; dx <= 1; ++dx)
        {
            // Manual depth comparison (avoids comparison-sampler state; depth bias is already applied above).
            float stored = gShadowMap.SampleLevel(gSampler, uv + float2(dx, dy) * texel, 0);
            sum += (depth <= stored + 0.00002) ? 1.0 : 0.0;
        }
    }
    return sum / 9.0;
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
    float4 color : COLOR0;
    float4 emissive : COLOR1;
};

PSInput VSMain(VSInput input, uint instId : SV_InstanceID)
{
    float4x4 model = gModel;
    float4 color = gColor;
    float4 emissive = gEmissive;
    if (gInstanceMode != 0)
    {
        InstanceData inst = gInstances[gInstanceStart + instId];
        model = inst.model;
        color = inst.color;
        emissive = inst.emissive;
    }
    PSInput o;
    float4 world = mul(float4(input.pos, 1.0), model);
    o.worldPos = world.xyz;
    o.nrm = transformNormal(input.nrm, model);
    o.sv = mul(float4(world.xyz, 1.0), gViewProj);
    o.uv = input.uv;
    o.color = color;
    o.emissive = emissive;
    return o;
}

float4 PSMain(PSInput input) : SV_TARGET
{
    float3 texRgb = gTexture.Sample(gSampler, input.uv).rgb;
    float3 baseSrgb = input.color.rgb * texRgb;

    // Emissive colors are authored like bright display colors; convert them to linear radiance.
    float3 emissiveLin = toLinear(saturate(input.emissive.rgb)) * kEmissiveGain;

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

    // Local point / spot lights (max 8, no per-light shadows yet).
    [loop] for (int i = 0; i < 8; ++i)
    {
        float range = gLightPos[i].w;
        if (range <= 0.0) continue;
        float3 toLight = gLightPos[i].xyz - input.worldPos;
        float dist2 = dot(toLight, toLight);
        if (dist2 >= range * range) continue;
        float dist = sqrt(max(dist2, 1e-6));
        float3 l = toLight / dist;
        float att = saturate(1.0 - dist / range);
        att *= att;
        if (gLightDir[i].w > 0.5)
        {
            float cone = smoothstep(gLightCone[i].x, gLightCone[i].y, dot(-l, gLightDir[i].xyz));
            att *= cone;
        }
        if (att <= 0.0) continue;
        float3 radiance = toLinear(saturate(gLightColor[i].rgb)) * gLightColor[i].w * att * 2.8;
        color += evalLight(n, V, l, radiance, diffuseColor, metallic, roughness, F0);
    }

    // Procedural IBL: hemisphere ambient diffuse + rough environment reflection (AO attenuates indirect light only).
    float hemi = 0.65 + 0.35 * saturate(n.y * 0.5 + 0.5);
    color += diffuseColor * ambientLin * hemi * ao;

    float3 R = reflect(-V, n);
    float envUp = saturate(R.y);
    float3 envSky = ambientLin * 2.4 + float3(0.030, 0.045, 0.075);
    float3 envGround = ambientLin * 0.80;
    float3 env = lerp(envGround, envSky, pow(envUp, 0.6));
    float3 Fenv = fresnelSchlickRoughness(NdotV, F0, roughness);
    color += env * Fenv * (1.0 - roughness * 0.65) * ao;

    color += emissiveLin;

    float distCam = length(gCamPos.xyz - input.worldPos);
    float fog = saturate(1.0 - exp(-distCam * gSunDir.w));
    color = lerp(color, toLinear(gFogColor.rgb), fog);

    return float4(grade(color), saturate(gExtra.x));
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
    return mul(float4(world.xyz, 1.0), gLightViewProj);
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

    return float4(grade(sky), 1.0);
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
    float4 color : COLOR0;
    float4 emissive : COLOR1;
};

ParticleVSOut ParticleVSMain(VSInput input, uint instId : SV_InstanceID)
{
    float4x4 model = gModel;
    float4 color = gColor;
    float4 emissive = gEmissive;
    if (gInstanceMode != 0)
    {
        InstanceData inst = gInstances[gInstanceStart + instId];
        model = inst.model;
        color = inst.color;
        emissive = inst.emissive;
    }
    float3 center = float3(model._m30, model._m31, model._m32);
    float sx = length(float3(model._m00, model._m01, model._m02));
    float sy = length(float3(model._m10, model._m11, model._m12));
    float3 world = center + gCamRight.xyz * (input.pos.x * sx) + gCamUp.xyz * (input.pos.z * sy);
    ParticleVSOut o;
    o.sv = mul(float4(world, 1.0), gViewProj);
    o.uv = input.uv;
    o.color = color;
    o.emissive = emissive;
    return o;
}

float4 ParticlePSMain(ParticleVSOut input) : SV_TARGET
{
    float2 q = input.uv * 2.0 - 1.0;
    float r = saturate(1.0 - length(q));
    float glow = r * r;
    float3 baseLin = toLinear(saturate(input.color.rgb));
    float3 emLin = toLinear(saturate(input.emissive.rgb)) * (kEmissiveGain * 1.5);
    float3 col = (baseLin * 0.55 + emLin) * glow;
    return float4(col, 1.0);
}

// ------------------------------------------------------------------ Post pass (Sprint 9: FXAA + lightweight bloom)
// Separate root signature: b5 root constants, t5 sceneColor_ SRV, s5 linear-clamp sampler.
cbuffer PostConstants : register(b5)
{
    float4 gPost;   // x: texel size X, y: texel size Y, z: bloom strength (0 = off), w: bloom threshold
    float4 gPost2;  // x: FXAA enabled (0/1)
};

Texture2D gPostSource : register(t5);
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

// FXAA 3.11-style edge-directed blur over the tone-mapped LDR image.
float3 postFxaa(float2 uv, float2 texel)
{
    float3 rgbM = gPostSource.Sample(gPostSampler, uv).rgb;
    if (gPost2.x < 0.5) return rgbM;

    float3 rgbNW = gPostSource.Sample(gPostSampler, uv + float2(-1.0, -1.0) * texel).rgb;
    float3 rgbNE = gPostSource.Sample(gPostSampler, uv + float2(1.0, -1.0) * texel).rgb;
    float3 rgbSW = gPostSource.Sample(gPostSampler, uv + float2(-1.0, 1.0) * texel).rgb;
    float3 rgbSE = gPostSource.Sample(gPostSampler, uv + float2(1.0, 1.0) * texel).rgb;

    float lumaM = dot(rgbM, kLuma);
    float lumaNW = dot(rgbNW, kLuma);
    float lumaNE = dot(rgbNE, kLuma);
    float lumaSW = dot(rgbSW, kLuma);
    float lumaSE = dot(rgbSE, kLuma);
    float lumaMin = min(lumaM, min(min(lumaNW, lumaNE), min(lumaSW, lumaSE)));
    float lumaMax = max(lumaM, max(max(lumaNW, lumaNE), max(lumaSW, lumaSE)));
    if ((lumaMax - lumaMin) < max(0.0312, lumaMax * 0.125)) return rgbM;

    float2 dir;
    dir.x = -((lumaNW + lumaNE) - (lumaSW + lumaSE));
    dir.y = ((lumaNW + lumaSW) - (lumaNE + lumaSE));
    float dirReduce = max((lumaNW + lumaNE + lumaSW + lumaSE) * 0.03125, 0.0078125);
    float rcpDirMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + dirReduce);
    dir = clamp(dir * rcpDirMin, float2(-8.0, -8.0), float2(8.0, 8.0)) * texel;

    float3 rgbA = 0.5 * (gPostSource.Sample(gPostSampler, uv + dir * (1.0 / 3.0 - 0.5)).rgb +
                         gPostSource.Sample(gPostSampler, uv + dir * (2.0 / 3.0 - 0.5)).rgb);
    float3 rgbB = rgbA * 0.5 + 0.25 * (gPostSource.Sample(gPostSampler, uv - dir * 0.5).rgb +
                                       gPostSource.Sample(gPostSampler, uv + dir * 0.5).rgb);
    float lumaB = dot(rgbB, kLuma);
    if (lumaB < lumaMin || lumaB > lumaMax) return rgbA;
    return rgbB;
}

// Lightweight single-pass bloom: 8 radial directions x 2 radii, bright-pass on LDR luminance.
float3 postBloom(float2 uv, float2 texel)
{
    if (gPost.z <= 0.0) return 0.0;
    float3 acc = 0.0;
    [unroll] for (int i = 0; i < 8; ++i)
    {
        float ang = i * 0.78539816;
        float2 d = float2(cos(ang), sin(ang)) * texel;
        float3 c1 = gPostSource.Sample(gPostSampler, uv + d * 5.0).rgb;
        float3 c2 = gPostSource.Sample(gPostSampler, uv + d * 13.0).rgb;
        float b1 = max(dot(c1, kLuma) - gPost.w, 0.0);
        float b2 = max(dot(c2, kLuma) - gPost.w, 0.0);
        acc += c1 * b1 + c2 * (b2 * 0.65);
    }
    return acc * (gPost.z * 0.125);
}

float4 PostPSMain(PostVSOut input) : SV_TARGET
{
    float2 uv = input.uv;
    float2 texel = gPost.xy;
    float3 col = postFxaa(uv, texel);
    col += postBloom(uv, texel);
    return float4(saturate(col), 1.0);
}
