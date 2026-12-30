// UNOFFICIAL: Aurora Borealis (src/effects/Aurora/Aurora.cpp) -- multi-layer 3D volumetric northern lights.
// Techniques:
//   0 Composite       (full-res fallback over sky depth in the HDR effect chain)
//   1 March           (half-res D3D9 fallback volumetric march into TESR_AuroraBuffer)
//   2 WorldSky        (pre-particles hardware far-plane depth-tested additive sky composite, before VolumetricClouds)
//   3 WaterReflection (hardware far-plane depth-tested additive reflection pass for water/rivers/Lake Mead)

float4 TESR_ReciprocalResolution;
float4 TESR_GameMultisample;
float4 TESR_AuroraParams0;       // x: effectiveIntensity, y: curtainHeight, z: scale, w: timeSec
float4 TESR_AuroraParams1;       // x: striation, y: ribbonMix, z: steps, w: frameIndex
float4 TESR_AuroraParams2;       // x: bottomBoost, y: foldBoost, z: nightSeed, w: farZ
float4 TESR_AuroraBottomColor;   // rgb: linear lower rim color, a: bottomBandWidth
float4 TESR_AuroraMidColor;      // rgb: linear main core color, a: curtainSharpness
float4 TESR_AuroraTopColor;      // rgb: linear upper veil color, a: ribbonSharpness
float4 TESR_AuroraJitter;        // xy: auroraTexelSize, zw: taaJitterUV
float4 TESR_AuroraReflectData;   // x: reflectionStrength, yz: 1/w, 1/h, w: farPlaneDepth (0 reversed, 1 normal)
float4x4 TESR_AuroraReflectInvVP;// water reflection camera clip -> world direction (no translation)

// Declared in register order: EffectRecord binds TESR_ samplers strictly by declaration order.
sampler2D TESR_RenderedBuffer : register(s0) = sampler_state { ADDRESSU = CLAMP; ADDRESSV = CLAMP; MAGFILTER = POINT; MINFILTER = POINT; MIPFILTER = NONE; };
sampler2D TESR_DepthBuffer    : register(s1) = sampler_state { ADDRESSU = CLAMP; ADDRESSV = CLAMP; MAGFILTER = POINT; MINFILTER = POINT; MIPFILTER = NONE; };
sampler2D TESR_AuroraBuffer   : register(s2) = sampler_state { ADDRESSU = CLAMP; ADDRESSV = CLAMP; MAGFILTER = LINEAR; MINFILTER = LINEAR; MIPFILTER = NONE; };

struct VSOUT { float4 vertPos : POSITION; float2 UVCoord : TEXCOORD0; };
struct VSIN  { float4 vertPos : POSITION0; float2 UVCoord : TEXCOORD0; };

VSOUT FrameVS(VSIN IN) {
    VSOUT OUT = (VSOUT)0.0f;
    OUT.vertPos = IN.vertPos;
    OUT.UVCoord = IN.UVCoord;
    return OUT;
}

VSOUT WorldSkyVS(VSIN IN) {
    VSOUT OUT = (VSOUT)0.0f;
    OUT.vertPos = float4(IN.vertPos.xy, TESR_AuroraReflectData.w, 1.0f);
    OUT.UVCoord = IN.UVCoord;
    return OUT;
}

#include "Includes/Helpers.hlsl"
#include "Includes/Depth.hlsl"
#define MSAA_SKY_EDGE_REG s3
#include "Includes/MsaaSkyEdge.hlsl"

static const float kEarthRadiusKm = 6371.0;

float ShellDistKm(float dz, float altKm) {
    return kEarthRadiusKm * (-dz + sqrt(max(dz * dz + 2.0 * altKm / kEarthRadiusKm, 1.0e-6)));
}

float IgnNoise(float2 px, float frame) {
    float2 p = px + float2(5.588238, 3.235) * frac(frame * 0.61803398875) * 64.0;
    return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
}

float2 EvalAuroraField(float2 pKm, float h, float tSec, float seed, float scale, float striation) {
    float2 p = pKm * (0.0020 * scale) + float2(seed * 4.3, seed * -3.1);
    float tMacro = tSec * 0.018;
    float tWave  = tSec * 0.38;
    float tSurge = tSec * 0.52;

    float2 w0 = float2(
        sin(p.y * 0.52 + tMacro + cos(p.x * 0.42 - tMacro * 0.68)),
        cos(p.x * 0.48 - tMacro * 0.62 + sin(p.y * 0.46 + tMacro * 0.52))
    );
    float2 pWarp = p + w0 * 0.96;

    // Evaluate Curtain 1 and Curtain 2 independently (zero hard-switch seams)
    float s1 = pWarp.x * 1.32 - pWarp.y * 0.34;
    float u1 = pWarp.y * 1.32 + pWarp.x * 0.34;
    float fold1 = 1.48 * sin(s1 * 0.52 + tMacro * 1.0) + 0.58 * cos(s1 * 1.02 - tMacro * 0.72)
                + 0.22 * sin(s1 * 2.15 - tWave * 0.90);
    float r1 = saturate(1.0 - abs(sin(u1 + fold1)));
    float r1p = pow(r1, 12.0);
    float pkt1 = 0.5 + 0.5 * sin(s1 * 0.92 - tSurge * 0.88);
    float surge1 = pkt1 * pkt1;
    float ray1 = 0.5 + 0.5 * sin(s1 * 18.0 - tWave * 1.15 + h * 2.6);
    float hEff1 = saturate(h + surge1 * 0.025);
    float hProf1 = smoothstep(0.0, 0.062, hEff1) * exp(-hEff1 * 2.20) * (1.0 - smoothstep(0.80, 1.0, hEff1));
    float d1 = r1p * lerp(1.0, (0.18 + 0.82 * ray1 * ray1) * (1.55 + surge1 * 1.25), striation)
             * hProf1 * (1.0 + (TESR_AuroraParams2.x + surge1 * 1.5) * exp(-pow((hEff1 - 0.070) * 14.0, 2.0))) * (0.82 + 0.65 * surge1);

    float s2 = pWarp.y * 1.14 + pWarp.x * 0.78;
    float u2 = pWarp.x * 1.14 - pWarp.y * 0.78;
    float fold2 = 1.32 * sin(s2 * 0.58 - tMacro * 0.90 + 1.15) + 0.20 * sin(s2 * 2.28 + tWave * 0.78);
    float r2 = saturate(1.0 - abs(sin(u2 + fold2 + 1.55)));
    float r2p = pow(r2, 13.0) * 0.78;
    float pkt2 = 0.5 + 0.5 * sin(s2 * 0.95 + tSurge * 0.76);
    float surge2 = pkt2 * pkt2;
    float ray2 = 0.5 + 0.5 * sin(s2 * 19.0 + tWave * 0.96 + h * 2.5);
    float d2 = r2p * lerp(1.0, (0.18 + 0.82 * ray2 * ray2) * (1.45 + surge2 * 1.05), striation) * hProf1 * (0.78 + 0.55 * surge2);

    float curtainDensity = d1 + d2;

    float2 pB = p * 0.58 + float2(2.3, -1.7) + w0 * 1.00;
    float sB = pB.x * 1.22 + pB.y * 0.66;
    float uB = pB.y * 1.22 - pB.x * 0.66;
    float bandFold = 1.72 * sin(sB * 0.58 - tMacro * 0.85) + 0.18 * sin(sB * 2.00 + tWave * 0.55);
    float rb = pow(saturate(1.0 - abs(sin(uB + bandFold))), 8.0);
    float hB = saturate((h - 0.03) / 0.88);
    float heightB = smoothstep(0.0, 0.12, hB) * exp(-hB * 1.80) * (1.0 - smoothstep(0.74, 1.0, hB));
    float ribbonDensity = rb * heightB;

    return float2(curtainDensity, ribbonDensity);
}

float4 MarchAuroraRay(float3 dir, float jitter) {
    float intensity = TESR_AuroraParams0.x;
    [branch] if (intensity <= 1.0e-4 || dir.z <= 0.008) return float4(0.0, 0.0, 0.0, 0.0);

    float curtainHeight = max(TESR_AuroraParams0.y, 0.35);
    float scale         = max(TESR_AuroraParams0.z, 0.25);
    float tSec          = TESR_AuroraParams0.w;
    float striation     = saturate(TESR_AuroraParams1.x);
    float ribbonMix     = saturate(TESR_AuroraParams1.y);
    float foldBoost     = TESR_AuroraParams2.y;
    float nightSeed     = TESR_AuroraParams2.z;

    float botAltKm = 95.0;
    float topAltKm = botAltKm + 165.0 * curtainHeight;
    float tStart = ShellDistKm(dir.z, botAltKm);
    float tEnd   = ShellDistKm(dir.z, topAltKm);
    float span   = max(tEnd - tStart, 1.0);
    float invSteps = 1.0 / 6.0;

    float3 botCol = TESR_AuroraBottomColor.rgb;
    float3 midCol = TESR_AuroraMidColor.rgb;
    float3 topCol = TESR_AuroraTopColor.rgb;
    float botWidth = clamp(TESR_AuroraBottomColor.a, 0.12, 0.48);

    float3 accum = float3(0.0, 0.0, 0.0);
    float accumDensity = 0.0;

    [unroll]
    for (int i = 0; i < 6; ++i) {
        float fracStep = ((float)i + jitter) * invSteps;
        float h = lerp(fracStep, fracStep * fracStep, 0.28);
        float t = tStart + h * span;
        float dh = lerp(1.0, 2.0 * fracStep, 0.28) * invSteps;

        float2 pKm = dir.xy * t;
        float2 dens = EvalAuroraField(pKm, h, tSec, nightSeed, scale, striation);
        float dCurtain = dens.x * (1.25 - 0.50 * ribbonMix);
        float dRibbon  = dens.y * (0.25 + 1.15 * ribbonMix);
        float d = max(dCurtain + dRibbon, 0.0);

        float wBot = smoothstep(botWidth, 0.03, h);
        float wTop = smoothstep(0.42, 0.94, h);
        float3 col = lerp(midCol, botCol, wBot);
        col = lerp(col, topCol, wTop);

        float ribShare = dRibbon / max(d, 1.0e-4);
        col = lerp(col, lerp(midCol, topCol, wTop * 0.65), ribShare * 0.35);

        float peakGlow = smoothstep(0.45, 1.45, d) * foldBoost;
        col = lerp(col, float3(0.76, 1.0, 0.96), peakGlow * 0.42);

        float stepEmit = d * dh * 9.5;
        float trans = exp(-accumDensity * 0.30);
        accum += col * (stepEmit * trans);
        accumDensity += stepEmit * 0.35;
    }

    float horizonFade = smoothstep(0.006, 0.095, dir.z);
    float atmExtinct  = exp(-0.045 / max(dir.z, 0.08));
    float elevBoost   = lerp(0.88, 1.38, smoothstep(0.18, 0.68, dir.z));

    float3 radiance = accum * (intensity * horizonFade * atmExtinct * elevBoost);
    radiance = radiance / (1.0 + radiance * 0.20);
    return float4(max(radiance, 0.0), saturate(accumDensity * horizonFade));
}

float3 SampleAuroraSmooth(float2 at) {
    float2 tx = TESR_AuroraJitter.xy * 0.75;
    float3 c0 = tex2Dlod(TESR_AuroraBuffer, float4(at, 0, 0)).rgb;
    float3 c1 = tex2Dlod(TESR_AuroraBuffer, float4(at + float2( tx.x,  tx.y), 0, 0)).rgb;
    float3 c2 = tex2Dlod(TESR_AuroraBuffer, float4(at + float2(-tx.x,  tx.y), 0, 0)).rgb;
    float3 c3 = tex2Dlod(TESR_AuroraBuffer, float4(at + float2( tx.x, -tx.y), 0, 0)).rgb;
    float3 c4 = tex2Dlod(TESR_AuroraBuffer, float4(at + float2(-tx.x, -tx.y), 0, 0)).rgb;
    return max(c0 * 0.40 + (c1 + c2 + c3 + c4) * 0.15, 0.0);
}

float4 MarchPS(VSOUT IN, float2 vpos : VPOS) : COLOR0 {
    float3 dir = normalize(toWorld(IN.UVCoord + TESR_AuroraJitter.zw));
    float jit = IgnNoise(vpos, TESR_AuroraParams1.w);
    return MarchAuroraRay(dir, jit);
}

float4 CompositePS(VSOUT IN) : COLOR0 {
    float2 ruv = clampToRectIfOn(IN.UVCoord, TESR_ReciprocalResolution.xy);
    float2 suv = rectToScreen(ruv);
    float4 color = tex2Dlod(TESR_RenderedBuffer, float4(ruv, 0, 0));
    float depth = tex2Dlod(TESR_DepthBuffer, float4(ruv, 0, 0)).x;
    bool sky = depth >= 0.996;
    [branch] if (MsaaEdgeFixOn()) {
        float share = MsaaSkyCoverage(ruv);
        [branch] if (share > MsaaNoSky && share < MsaaAllSky) {
            float3 aurora = SampleAuroraSmooth(suv);
            float3 behind = MsaaSkyBehind(ruv, color.rgb);
            float3 skyBefore = delinearize(max(behind, 0.0));
            float3 skyAfter = delinearize(max(behind + aurora, 0.0));
            float3 c = max(color.rgb, 0.0);
            return float4(c - min(share * skyBefore, c) + share * skyAfter, color.a);
        }
        sky = share >= MsaaAllSky;
    }
    if (!sky) return color;
    float3 aurora = SampleAuroraSmooth(suv);
    float3 bgLin = linearize(max(color.rgb, 0.0));
    return float4(delinearize(max(bgLin + aurora, 0.0)), color.a);
}

float4 WorldSkyPS(VSOUT IN, float2 vpos : VPOS) : COLOR0 {
    float2 ruv = (vpos + 0.5) * TESR_ReciprocalResolution.xy;
    float2 suv = rectToScreen(ruv);
    float4 color = tex2Dlod(TESR_RenderedBuffer, float4(ruv, 0, 0));
    float3 aurora = SampleAuroraSmooth(suv);
    float3 bgLin = linearize(max(color.rgb, 0.0));
    return float4(delinearize(max(bgLin + aurora, 0.0)), color.a);
}

float4 WaterReflectionPS(VSOUT IN, float2 vpos : VPOS) : COLOR0 {
    float2 ndc = float2((vpos.x + 0.5) * TESR_AuroraReflectData.y * 2.0 - 1.0,
                        1.0 - (vpos.y + 0.5) * TESR_AuroraReflectData.z * 2.0);
    float4 farPt = mul(float4(ndc, 0.5, 1.0), TESR_AuroraReflectInvVP);
    float3 dir = normalize(farPt.xyz / (abs(farPt.w) > 1.0e-5 ? farPt.w : 1.0));
    if (dir.z <= 0.008) return float4(0.0, 0.0, 0.0, 0.0);
    float jit = IgnNoise(vpos, TESR_AuroraParams1.w);
    float3 rad = MarchAuroraRay(dir, jit).rgb * TESR_AuroraReflectData.x;
    return float4(delinearize(max(rad, 0.0)), 1.0);
}

technique Composite {
    pass {
        VertexShader = compile vs_3_0 FrameVS();
        PixelShader  = compile ps_3_0 CompositePS();
    }
}

technique March {
    pass {
        VertexShader = compile vs_3_0 FrameVS();
        PixelShader  = compile ps_3_0 MarchPS();
    }
}

technique WorldSky {
    pass {
        VertexShader = compile vs_3_0 WorldSkyVS();
        PixelShader  = compile ps_3_0 WorldSkyPS();
    }
}

technique WaterReflection {
    pass {
        VertexShader = compile vs_3_0 WorldSkyVS();
        PixelShader  = compile ps_3_0 WaterReflectionPS();
    }
}
