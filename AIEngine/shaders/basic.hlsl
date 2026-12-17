// AIEngine mesh + sky shader (Sprint 1: gradient sky, linear lighting, filmic tone mapping, gamma).
// Compiled at startup by the engine with D3DCompile, so shader edits do not need a C++ rebuild.

#pragma pack_matrix(row_major)

cbuffer Frame : register(b0)
{
    float4x4 gViewProj;
    float4 gCamPos;    // xyz: camera world position
    float4 gSunDir;    // xyz: normalized direction TO the sun, w: fog density
    float4 gAmbient;   // rgb: ambient light color (sRGB-authored)
    float4 gFogColor;  // rgb: fog / horizon color (sRGB-authored)
};

cbuffer Object : register(b1)
{
    float4x4 gModel;   // mesh: model matrix; sky pass: inverse(view * projection)
};

cbuffer Material : register(b2)
{
    float4 gColor;     // rgb: base color (sRGB-authored), a: 1 = grid floor
};

cbuffer Material2 : register(b3)
{
    float4 gEmissive;  // rgb: emissive radiance (linear HDR)
};

static const float kExposure = 1.0;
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

// Filmic (ACES-like) tone mapping so bright emissive objects and highlights roll off naturally.
float3 toneMap(float3 x)
{
    x = max(x, 0.0);
    float3 n = x * (2.51 * x + 0.03);
    float3 d = x * (2.43 * x + 0.59) + 0.14;
    return saturate(n / d);
}

float3 grade(float3 linearColor)
{
    return toGamma(toneMap(linearColor * kExposure));
}

struct VSInput
{
    float3 pos : POSITION;
    float3 nrm : NORMAL;
};

struct PSInput
{
    float4 sv : SV_POSITION;
    float3 worldPos : TEXCOORD0;
    float3 nrm : TEXCOORD1;
    float4 color : COLOR0;
};

PSInput VSMain(VSInput input)
{
    PSInput o;
    float4 world = mul(float4(input.pos, 1.0), gModel);
    o.worldPos = world.xyz;
    o.nrm = mul(float4(input.nrm, 0.0), gModel).xyz;
    o.sv = mul(float4(world.xyz, 1.0), gViewProj);
    o.color = gColor;
    return o;
}

float4 PSMain(PSInput input) : SV_TARGET
{
    float3 n = normalize(input.nrm);
    float3 baseSrgb = input.color.rgb;

    // Emissive colors are authored like bright display colors; convert them to linear radiance.
    float3 emissiveLin = toLinear(saturate(gEmissive.rgb)) * kEmissiveGain;

    // Grid lines on flagged floor geometry (anti-aliased with screen-space derivatives).
    if (gColor.a > 0.5)
    {
        float2 g = input.worldPos.xz / 2.0;
        float2 d = abs(frac(g - 0.5) - 0.5) / max(fwidth(g), 1e-5);
        float gridLine = 1.0 - saturate(min(d.x, d.y));
        float fade = saturate(1.0 - length(input.worldPos.xz) / 70.0);
        baseSrgb = lerp(baseSrgb, float3(0.085, 0.22, 0.37), gridLine * 0.78 * fade);
        emissiveLin += float3(0.0025, 0.009, 0.020) * gridLine * fade;
    }

    float3 baseLin = toLinear(baseSrgb);
    float3 ambientLin = toLinear(gAmbient.rgb);
    float3 sunLin = float3(1.0, 0.93, 0.80);

    float3 L = normalize(gSunDir.xyz);
    float3 V = normalize(gCamPos.xyz - input.worldPos);
    float3 H = normalize(L + V);

    float ndl = saturate(dot(n, L));
    float spec = pow(saturate(dot(n, H)), 48.0) * 0.50 * ndl;
    float rim = pow(1.0 - saturate(dot(n, V)), 3.3) * 0.45;
    float hemi = 0.65 + 0.35 * saturate(n.y * 0.5 + 0.5);

    float3 color = baseLin * (ambientLin * hemi + sunLin * ndl)
                 + sunLin * spec
                 + emissiveLin
                 + baseLin * rim;

    float dist = length(gCamPos.xyz - input.worldPos);
    float fog = saturate(1.0 - exp(-dist * gSunDir.w));
    color = lerp(color, toLinear(gFogColor.rgb), fog);

    return float4(grade(color), 1.0);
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
