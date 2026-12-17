// AIEngine Phase 0 basic mesh shader (no textures yet).
// Compiled at startup by the engine with D3DCompile, so shader edits do not need a C++ rebuild.

#pragma pack_matrix(row_major)

cbuffer Frame : register(b0)
{
    float4x4 gViewProj;
    float4 gCamPos;    // xyz: camera world position
    float4 gSunDir;    // xyz: normalized direction TO the sun, w: fog density
    float4 gAmbient;   // rgb: ambient light color
    float4 gFogColor;  // rgb: fog / horizon color
};

cbuffer Object : register(b1)
{
    float4x4 gModel;
};

cbuffer Material : register(b2)
{
    float4 gColor;     // rgb: base color, a: 1 = grid floor
};

cbuffer Material2 : register(b3)
{
    float4 gEmissive;  // rgb: emissive color
};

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
    float3 baseColor = input.color.rgb;
    float3 emissive = gEmissive.rgb;

    // Grid lines on flagged floor geometry (anti-aliased with screen-space derivatives).
    if (gColor.a > 0.5)
    {
        float2 g = input.worldPos.xz / 2.0;
        float2 d = abs(frac(g - 0.5) - 0.5) / max(fwidth(g), 1e-5);
        float gridLine = 1.0 - saturate(min(d.x, d.y));
        float fade = saturate(1.0 - length(input.worldPos.xz) / 70.0);
        baseColor = lerp(baseColor, float3(0.10, 0.25, 0.40), gridLine * 0.85 * fade);
        emissive += float3(0.015, 0.05, 0.09) * gridLine * fade;
    }

    float3 L = normalize(gSunDir.xyz);
    float3 V = normalize(gCamPos.xyz - input.worldPos);
    float3 H = normalize(L + V);

    float ndl = saturate(dot(n, L));
    float spec = pow(saturate(dot(n, H)), 48.0) * 0.35 * ndl;
    float rim = pow(1.0 - saturate(dot(n, V)), 3.3) * 0.22;
    float hemi = 0.65 + 0.35 * saturate(n.y * 0.5 + 0.5);

    float3 sunColor = float3(1.0, 0.96, 0.88);
    float3 color = baseColor * (gAmbient.rgb * hemi + sunColor * ndl)
                 + spec * sunColor
                 + emissive
                 + rim * baseColor;

    float dist = length(gCamPos.xyz - input.worldPos);
    float fog = saturate(1.0 - exp(-dist * gSunDir.w));
    color = lerp(color, gFogColor.rgb, fog);

    return float4(saturate(color), 1.0);
}
