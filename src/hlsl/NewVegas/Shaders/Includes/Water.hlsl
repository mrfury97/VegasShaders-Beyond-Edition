

// Requires the following registers:
//
//   Name            Reg   Size
//   --------------- ----- ----
//   EyePos          const_1       1
//   shallowColor    const_2       1
//   deepColor       const_3       1
//   ReflectionColor const_4       1
//   FresnelRI       const_5       1  //x: reflectamount, y:fresnel, w: opacity, z:speed
//   BlendRadius     const_6       1
//   VarAmounts      const_8       1  // x: water glossiness y: reflectivity z: refrac, w: lod
//   FogParam        const_9       1
//   FogColor        const_10      1
//   DepthFalloff    const_11      1  // start / end depth fog
//   SunDir          const_12      1
//   SunColor        const_13      1
//   ReflectionMap   texture_0       1
//   RefractionMap   texture_1       1
//   NoiseMap        texture_2       1
//   DisplacementMap texture_3       1
//   DepthMap        texture_4       1
//   float4 TESR_WaveParams : register(c14); // x: choppiness, y:wave width, z: wave speed, w: reflectivity?
//   float4 TESR_WaterVolume : register(c15); // x: caustic strength, y:shoreFactor, w: turbidity, z: caustic strength S ?
//   float4 TESR_WaterSettings : register(c16); // x: caustic strength, y:depthDarkness, w: turbidity, z: caustic strength S ?
//   float4 TESR_GameTime : register(c17);
//   float4 TESR_SkyColor : register(c18);
//   float4 TESR_SunDirection : register(c19);
//   sampler2D TESR_samplerWater : register(s5);


// The game's water vertex shader outputs (member names are what the WATER*.pso shaders use).
struct PS_INPUT {
    float4 LTEXCOORD_0: TEXCOORD0_centroid;	// camera-relative world position (of the point under water)
    float4 LTEXCOORD_1: TEXCOORD1_centroid;	// the point on the water plane, object space
    float4 LTEXCOORD_2: TEXCOORD2_centroid;	// object-to-clip, row 0
    float4 LTEXCOORD_3: TEXCOORD3_centroid;	// row 1
    float4 LTEXCOORD_4: TEXCOORD4_centroid;	// row 2
    float4 LTEXCOORD_5: TEXCOORD5_centroid;	// row 3
    float4 LTEXCOORD_6: TEXCOORD6;	// displacement map uv
    float2 LTEXCOORD_7: TEXCOORD7;	// wave map uv
    float4 WorldPosition: TEXCOORD8;
};

struct PS_OUTPUT { float4 color_0: COLOR0; };

#include "Includes/PBR.hlsl"	// BRDF, FresnelShlick

// Screen-space position of the water point: the vertex shader passes the object-to-clip rows (TEXCOORD2-5) and the local point.
float4 getScreenpos(PS_INPUT v){
    float4 clip;
    clip.x = dot(v.LTEXCOORD_2, v.LTEXCOORD_1);
    clip.w = dot(v.LTEXCOORD_5, v.LTEXCOORD_1);
    clip.y = clip.w - dot(v.LTEXCOORD_3, v.LTEXCOORD_1);	// flipped: texture space runs down
    clip.z = dot(v.LTEXCOORD_4, v.LTEXCOORD_1);
    return clip;
}

// Three scrolling samples of the water noise map, summed and turned into a normal.
float3 getWaveTexture(PS_INPUT IN, float dist, float4 waveParams) {

    float2 uv = IN.LTEXCOORD_7;

    float width = waveParams.y;
    float chop = waveParams.x;
    float drift = TESR_GameTime.x * 0.002 * waveParams.z;
    float fineScale = 0.5;
    float broadScale = 2;
    float3 fine = expand(tex2D(TESR_samplerWater, uv * fineScale * width + normalize(float2(1, 4)) * drift)).xyz * 0.5;
    float3 mid = expand(tex2D(TESR_samplerWater, uv * broadScale * width + normalize(float2(-3, -2)) * drift)).xyz * 1;
    float3 micro = expand(tex2D(TESR_samplerWater, uv * broadScale * 2 * width + normalize(float2(2, 2)) * drift)).xyz * 0.3;

    // combine waves
    float3 combined = float3(mid.xy + fine.xy + micro.xy,  mid.z + fine.z + micro.z);
    combined.z *= 1/max(chop, 0.000001);
    // combined.z *= lerp(1, 0.5, (dist / 4096)) / max(chop, 0.000001);

    return normalize(combined);
}

// Where the planar reflection map should be sampled for this water point: the local point pushed along the wave normal, then
// through the object-to-clip rows.
float4 getReflectionSamplePosition(PS_INPUT v, float3 waveN, float bend) {
    int4 k = {0, 2, -1, 1};	// swizzle source for zeroing / doubling / flipping parts

    float4 pushed;
    pushed.xy = ((bend * waveN.xy)) + v.LTEXCOORD_1.xy;
    pushed.zw = (v.LTEXCOORD_1.z * k.wx) + k.xw;

    float4x4 toClip = float4x4(v.LTEXCOORD_2, v.LTEXCOORD_3, v.LTEXCOORD_4, v.LTEXCOORD_5);
    return mul(toClip, pushed);
}

// Unjitter projective UV when sampling the game's unjittered water DepthMap during a TAA/FSR/DLSS jittered world scene.
float2 waterDepthUV(float4 projPos, float4 jitterUV) {
    return saturate(projPos.xy / max(projPos.w, 1.0e-5) + jitterUV.xy);
}

float4 refractionLookup(float4 pos, float4 renderScale, float4 reciprocalResolution) {
    float2 last = (renderScale.x < 0.999 || renderScale.y < 0.999) ? renderScale.xy - 0.5 * reciprocalResolution.xy : 1e6;
    return float4(min(pos.xy * renderScale.xy, last * pos.w), pos.zw);
}

#ifdef RT_WATER
// UNOFFICIAL 2026-10-31 RT water reflections ([Shaders.Reflections.RT] Water, docs/next/FORK-RT-REFLECTIONS.md "Water"): last frame's
// RT reflection of this spot (TESR_ReflectionsBuffer, half resolution: Tame(colour) x confidence, confidence), found by reprojecting
// the surface point -- moved along the waves as the planar map's lookup is (refractionCoeff x the wave normal, in world units on the
// plane) -- into the frame that traced it. Where it holds nothing (off screen on fast turns, past DrawDistance, RT not running: TESR_RTWaterData.x 0)
// the planar map (y 0), the horizon colour (y 1), or the live 360-degree surroundings cubemap TESR_ReflectionsEnv (y 2, 2026-12-01 whip-pan fix).
float4 getRTWaterReflection(PS_INPUT IN, float3 surfaceNormal, float3 eyeDir, float refractionCoeff, float4 planar, float4 horizon) {
    [branch] if (TESR_RTWaterData.x < 0.5) return planar;
    // UNOFFICIAL 2026-11-03 RenderScale < 1: a rect frame traced the water into Buffer's top-left part; TESR_RTWaterReproject comes
    // pre-scaled into it (Reflections.cpp UpdateWaterConstants) and .w is that frame's scale (1 native; 0 from an older DLL: 1).
    float edge = TESR_RTWaterData.w > 0.0 ? TESR_RTWaterData.w : 1.0;
    float uvLo = 0.002;
    float uvHi = max(edge - 0.002, uvLo);

    float3 pBase = IN.LTEXCOORD_0.xyz;   // camera-relative world (the vertex shader's WorldMat)
    float4 clipBase = mul(float4(pBase, 1.0), TESR_RTWaterReproject);
    float2 uvBase = clipBase.xy / max(clipBase.w, 1.0e-4) * float2(0.5, -0.5) + 0.5;
    float3 p = pBase;
    // Gently damp wave-reprojection offset at very far LOD distances so distant shorelines/piers don't hop onto dry land
    float farWaveDamp = 1.0 / (1.0 + length(pBase) * 0.00018);
    p.xy += (refractionCoeff * 0.65 * farWaveDamp) * surfaceNormal.xy;
    float4 clip = mul(float4(p, 1.0), TESR_RTWaterReproject);
    float2 uv = clip.xy / max(clip.w, 1.0e-4) * float2(0.5, -0.5) + 0.5;

    // Never permanently fade out valid in-frame RT water pixels at left/right screen edges: only fade smoothly into
    // the 360 cubemap when fast camera pan pushes reprojection past the frame border (overDist > 1.5%..6% of screen).
    float2 over = max(max(-uvBase, uvBase - edge), float2(0.0, 0.0));
    float overDist = max(over.x, over.y);
    float edgeFade = (clipBase.w > 0.0 ? 1.0 : 0.0)
        * (TESR_RTWaterData.y > 1.5 ? (1.0 - smoothstep(0.015 * edge, 0.06 * edge, overDist)) : (overDist < 0.06 * edge ? 1.0 : 0.0));

    const float validWaterMax = -0.95;
    float2 uvC = clamp(uv, uvLo, uvHi);
    float2 uvBaseC = clamp(uvBase, uvLo, uvHi);
    float2 chosenUV = uvC;
    float4 s = tex2Dlod(TESR_ReflectionsBuffer, float4(chosenUV, 0.0, 0.0));
    [branch] if (s.a > validWaterMax) {
        float2 uvMid = lerp(uvC, uvBaseC, 0.5);
        float4 sMid = tex2Dlod(TESR_ReflectionsBuffer, float4(uvMid, 0.0, 0.0));
        if (sMid.a <= validWaterMax) { chosenUV = uvMid; s = sMid; }
        else {
            float4 sBase = tex2Dlod(TESR_ReflectionsBuffer, float4(uvBaseC, 0.0, 0.0));
            if (sBase.a <= validWaterMax) { chosenUV = uvBaseC; s = sBase; }
        }
    }

    // 4-neighbor bilinear fringe guard + nearest symmetric ring valid-water occluder fill
    const float2 fringeStep = float2(0.0025, 0.0025);
    bool needFill = (s.a > validWaterMax)
        || (tex2Dlod(TESR_ReflectionsBuffer, float4(clamp(chosenUV + float2( fringeStep.x, 0.0), uvLo, uvHi), 0.0, 0.0)).a > validWaterMax)
        || (tex2Dlod(TESR_ReflectionsBuffer, float4(clamp(chosenUV + float2(-fringeStep.x, 0.0), uvLo, uvHi), 0.0, 0.0)).a > validWaterMax)
        || (tex2Dlod(TESR_ReflectionsBuffer, float4(clamp(chosenUV + float2(0.0,  fringeStep.y), uvLo, uvHi), 0.0, 0.0)).a > validWaterMax)
        || (tex2Dlod(TESR_ReflectionsBuffer, float4(clamp(chosenUV + float2(0.0, -fringeStep.y), uvLo, uvHi), 0.0, 0.0)).a > validWaterMax);
    [branch] if (needFill) {
        static const float kRings[4] = { 0.006, 0.016, 0.034, 0.062 };
        static const float2 kDirs[8] = {
            float2(1.0, 0.0), float2(-1.0, 0.0), float2(0.0, 1.0), float2(0.0, -1.0),
            float2(0.7071, 0.7071), float2(-0.7071, 0.7071), float2(0.7071, -0.7071), float2(-0.7071, -0.7071)
        };
        [loop] for (int ri = 0; ri < 4; ri++) {
            float r = kRings[ri];
            float4 rSum = 0.0;
            float rCount = 0.0;
            [unroll] for (int di = 0; di < 8; di++) {
                float2 q = clamp(chosenUV + kDirs[di] * r, uvLo, uvHi);
                float4 tap = tex2Dlod(TESR_ReflectionsBuffer, float4(q, 0.0, 0.0));
                if (tap.a <= validWaterMax) { rSum += tap; rCount += 1.0; }
            }
            if (rCount > 0.5) { s = rSum / rCount; break; }
        }
    }

    float conf = (s.a <= validWaterMax) ? saturate(-s.a - 1.0) : 0.0;
    float share = conf * edgeFade * TESR_RTWaterData.z;
    float3 t = conf > 1.0e-4 ? max(s.rgb / conf, 0.0) : 0.0;
    float tLuma = min(dot(t, float3(0.2126, 0.7152, 0.0722)), 0.94);
    float3 traced = t / max(1.0 - tLuma, 0.06);   // firefly-clamped Untame
    float3 otherwise = TESR_RTWaterData.y > 0.5 ? horizon.rgb : planar.rgb;
    [branch] if (TESR_RTWaterData.y > 1.5 && share < 0.999) {
        float waveScale = clamp(refractionCoeff * 0.06 + 0.05, 0.05, 0.20);
        float3 cubeN = normalize(float3(surfaceNormal.xy * waveScale, max(surfaceNormal.z, 0.001)));
        float3 r = reflect(-eyeDir, cubeN);
        r.z = max(r.z, 0.015);
        float waterRough = saturate(TESR_RTWaterData.y - 2.0);
        float envLod = clamp(waterRough * 4.0, 0.0, 2.5);
        float envCoarseLod = min(envLod + 1.25, 4.0);
        float4 envSharp = texCUBElod(TESR_ReflectionsEnv, float4(r, envLod));
        float4 envCoarse = texCUBElod(TESR_ReflectionsEnv, float4(r, envCoarseLod));
        float4 envM = envSharp + envCoarse * (1.0 - saturate(envSharp.a));
        float3 envCol = envM.rgb / max(envM.a, 1.0e-4);
        otherwise = lerp(horizon.rgb, envCol, saturate(envM.a));
    }
    return float4(lerp(otherwise, traced, share), planar.a);
}
#endif

// Tilts the wave normal by the displacement map (its zw), scaled by the blend radius.
float3 getDisplacement(PS_INPUT v, float radius, float3 waveN){
    float4 dmap = tex2D(DisplacementMap, v.LTEXCOORD_6.xy);
    dmap.xy = (dmap.zw - 0.5) * radius / 2;
    float3 dN = normalize(reconstructZ(dmap.xy));

    float3 tilted = float3(waveN.xy + dN.xy * 2, waveN.z * dN.z);
    return normalize(tilted);
}

// Light that came up through the water column: tinted from the shallow toward the deep colour with depth (y), and never fully
// passed (at most 0.7 of it at depth x = 0), so the water always absorbs a little.
float4 getLightTravel(float3 depths, float4 shallowTint, float4 deepTint, float sunY, float4 settings, float4 under){
    float4 tint = lerp(shallowTint, deepTint, depths.y);
    float clarity = saturate(pows((1 - settings.y), 3));	// depth darkness: high setting, low clarity
    float shallowAtten = lerp(1.0, 0.7, smoothstep(0.0, 0.04, depths.x));
    float3 passed = under.rgb * lerp(shallowAtten, lerp(tint.rgb * clarity, 1, clarity), depths.x);
    return float4(passed, 1);
}

// Murky water: fog from the game's water fog range over depth, by turbidity.
float4 getTurbidityFog(float3 depths, float4 shallowTint, float4 volume, float sunY, float4 under){
    float murk = volume.z;
    float amount = 1 - saturate((FogParam.z - (depths.x * FogParam.z)) / FogParam.w);
    float3 fogTint = shallowTint.rgb * sunY;
    return float4(lerp(under.rgb, fogTint.rgb, saturate(amount * FogColor.a * murk)), 1);
}

// Sunlit diffuse term (not used by the water shaders at the moment): stronger far away and at low view angles.
float4 getDiffuse(float3 waveN, float3 toSun, float3 toEye, float distance, float4 tint, float4 under){
    float grazing = (1 - shades(toEye, float3(0, 0, 1)));
    float distFade = smoothstep(0, 1, distance * 0.001);
    float amount = shades(toSun, waveN) * grazing * distFade;
    return float4(lerp(under.rgb, tint.rgb, saturate(amount)), 1);
}

// Reflection mixed in by Schlick's falloff, with a little extra where the reflection is brighter than the water.
float4 getFresnel(float3 waveN, float3 toEye, float4 reflected, float strength, float4 under){
    float schlick = saturate(pow(saturate(1.0f - saturate(dot(toEye, waveN))), 5));
    float reflY = luma(reflected);
    float brighter = saturate(reflY - luma(under));
    float3 mixed = lerp(under.rgb, reflected.rgb, saturate((schlick * 0.8 + 0.2 * brighter) * strength));
    return float4(mixed, 1);
}

// Sun highlight: the PBR BRDF with a fixed very smooth surface and water's reflectance.
float4 getSpecular(float3 waveN, float3 toSun, float3 toEye, float3 sunTint, float4 under){
    float boost = 10;
    float3 N = safeNormalize(waveN, float3(0, 0, 1));
    float3 H = safeNormalize(toEye + toSun, N);
    float cosH = shades(N, H);
    float cosL = shades(N, toSun);
    float cosV = shades(N, toEye);
    float3 F = FresnelShlick(0.08, H, toEye);
    return float4(under.rgb + BRDF(0.02, F, cosV, cosL, cosH) * sunTint * boost * cosL, 1);
}

// Experimental fork (RayEngine Glitter.h — Cox & Munk 1954 + Deliot & Belcour 2023):
// Aliasing-free microfacet sun glints on sunlit water: world-locked capillary cells with
// soft round sparks up close that converge analytically to the Cox-Munk glitter path at distance.
float waterGlintHash(float3 p3) {
    p3 = frac(p3 * 0.1031f);
    p3 += dot(p3, p3.yzx + 33.33f);
    return frac((p3.x + p3.y) * p3.z);
}

float waterGlintDot(float2 inCell, float2 cid, float seed) {
    float radius = 0.34f + 0.14f * waterGlintHash(float3(cid, seed + 2.0f));
    float room = 1.0f - 2.0f * radius;
    float2 center = float2(
        radius + room * waterGlintHash(float3(cid, seed + 3.0f)),
        radius + room * waterGlintHash(float3(cid.yx, seed + 4.0f)));
    float edge = saturate((length(inCell - center) / radius - 0.65f) * (1.0f / 0.35f));
    return (1.0f - edge * edge * (3.0f - 2.0f * edge)) / (0.727f * 3.14159265f * radius * radius);
}

float waterGlintLevel(float2 uv, float cell, float level, float perArea, float tSec, float roundAmt) {
    float2 scaled = uv / cell;
    float2 cid = floor(scaled);
    float2 cidW = frac(cid * (1.0f / 256.0f)) * 256.0f;
    float mean = perArea * cell * cell;
    if (mean <= 1.0e-5f) return 0.0f;
    float turns = tSec + waterGlintHash(float3(cidW, level * 17.3f + 5.1f));
    float whole = floor(turns);
    float fade = turns - whole;
    fade = fade * fade * (3.0f - 2.0f * fade);
    float t0 = frac(whole * (1.0f / 256.0f)) * 256.0f;
    float t1 = frac((whole + 1.0f) * (1.0f / 256.0f)) * 256.0f;
    float u0 = waterGlintHash(float3(cidW, level * 31.7f + t0 * 7.13f));
    float u1 = waterGlintHash(float3(cidW, level * 31.7f + t1 * 7.13f));
    float pHit = 1.0f - exp(-mean);
    float invMean = min(1.0f / max(mean, 0.045f), 7.5f);
    float invSqrtM = rsqrt(max(mean, 1.0f));
    float a = (mean > 4.0f) ? clamp(1.0f + (u0 - 0.5f) * 2.0f * invSqrtM, 0.0f, 3.0f) : ((u0 < pHit) ? invMean : 0.0f);
    float b = (mean > 4.0f) ? clamp(1.0f + (u1 - 0.5f) * 2.0f * invSqrtM, 0.0f, 3.0f) : ((u1 < pHit) ? invMean : 0.0f);
    if (roundAmt > 0.0f) {
        float2 inCell = scaled - cid;
        if (a > 0.0f) a *= 1.0f + roundAmt * (waterGlintDot(inCell, cidW, level * 19.1f + t0 * 11.7f) - 1.0f);
        if (b > 0.0f) b *= 1.0f + roundAmt * (waterGlintDot(inCell, cidW, level * 19.1f + t1 * 11.7f) - 1.0f);
    }
    return lerp(a, b, fade);
}

float3 getWaterGlints(PS_INPUT v, float3 waveN, float3 toSun, float3 toEye, float3 sunTint, float sunAmt) {
    // Compute screen-space UV footprint unconditionally before branching (valid quad derivatives)
    float2 glintUv = v.LTEXCOORD_7;
    float glintFp = max(max(length(ddx(glintUv)), length(ddy(glintUv))), 0.0022f);
    [branch] if (sunAmt <= 0.02f || toSun.z <= 0.02f) return float3(0.0f, 0.0f, 0.0f);
    float3 N = normalize(waveN);
    if (N.z < 0.35f) return float3(0.0f, 0.0f, 0.0f);
    float3 hSum = toEye + toSun;
    float hLen2 = dot(hSum, hSum);
    if (hLen2 < 1.0e-6f) return float3(0.0f, 0.0f, 0.0f);
    float3 H = hSum * rsqrt(hLen2);
    float cosV = dot(toEye, N);
    float cosH = dot(H, N);
    if (H.z < 0.04f || cosV <= 0.02f || cosH <= 0.02f) return float3(0.0f, 0.0f, 0.0f);
    const float varS = 0.0085f;
    float2 slope = -H.xy / H.z + N.xy / N.z;
    float reach = dot(slope, slope) / varS;
    [branch] if (reach > 11.0f) return float3(0.0f, 0.0f, 0.0f);
    float cosH2 = cosH * cosH;
    float share = exp(-0.5f * reach) / (6.28318531f * varS * 4.0f * max(cosV, 0.05f) * cosH2 * cosH2);
    float catching = min(share * max(cosV, 0.05f) * cosH * 3.14159265f * 0.0065f * 0.0065f, 1.0f);
    // ~1.4e5 capillary facets per unit LTEXCOORD_7^2 (1 UV tile ~= 4m x 4m => ~8500 facets/m^2)
    float perArea = 140000.0f * catching;
    float sz = log2(glintFp);
    float lo = floor(sz);
    float blend = sz - lo;
    float cellA = exp2(lo);
    float cellB = cellA * 2.0f;
    float ra = saturate(cellA / glintFp - 1.5f);
    float rb = saturate(cellB / glintFp - 1.5f);
    float tSec = TESR_GameTime.x * 2.5f;
    float ratio = lerp(
        waterGlintLevel(glintUv, cellA, lo, perArea, tSec, ra),
        waterGlintLevel(glintUv, cellB, lo + 1.0f, perArea, tSec, rb),
        blend);
    float omh = 1.0f - saturate(dot(toEye, H));
    float omh2 = omh * omh;
    float fresnel = 0.02f + 0.98f * (omh2 * omh2 * omh);
    float intensity = min(share * min(ratio, 5.5f) * fresnel * 0.14f, 3.5f) * sunAmt;
    return sunTint * intensity;
}

// Highlight from a point light (lightPos.w = radius, 0 = no light), with the windowed falloff of Pointlights.hlsl's lisyarusAtt
// (https://lisyarus.github.io/blog/graphics/2022/07/30/point-light-attenuation.html).
float4 getPointLightSpecular(float3 waveN, float4 lightPos, float3 surfacePos, float3 toEye, float3 lightTint, float4 under){
    if (lightPos.w == 0) return under;

    float3 offset = lightPos.xyz - surfacePos;
    float rel = length(offset) / lightPos.w;
    float d2 = saturate(rel * rel);
    float falloff = saturate(((1 - d2) * (1 - d2)) / (1 + 5.0 * d2));

    float3 L = safeNormalize(offset, float3(0, 0, 1));
    float3 H = safeNormalize(L + toEye, safeNormalize(waveN, float3(0, 0, 1)));
    float cosL = shades(waveN, L);
    float cosV = shades(waveN, toEye);
    float cosH = shades(waveN, H);
    float3 F = FresnelShlick(0.08, H, toEye);
    under.rgb += BRDF(0.02, F, cosV, cosL, cosH) * lightTint * falloff * cosL;
    return under;
}

// Shoreline: alpha fades smoothly in shallow water with a subtle non-grid ripple perturbation.
float4 getShoreFade(PS_INPUT v, float depth, float speed, float reach, float4 under){
    float tile = 0.07f;
    float rate = speed * 0.1f;
    float baseSpan = clamp(reach * 0.015f, 0.005f, 0.12f);
    float2 p = v.LTEXCOORD_7.xy / tile;
    float wave = 0.5f * sin(dot(p, float2(0.83f, 0.56f)) + TESR_GameTime.x * rate)
               + 0.5f * sin(dot(p, float2(-0.42f, 0.91f)) - TESR_GameTime.x * rate * 0.73f);
    float shoreSpan = baseSpan * (0.85f + 0.15f * wave);
    float edge = smoothstep(shoreSpan, 0.0f, depth);
    under.a = 1.0f - edge;
    return under;
}

// One layer of rain rings from the ripple texture (x ring mask, yz ring normal, w per-drop time offset).
float3 ComputeRipple(sampler2D rippleMap, float2 uv, float time, float strength)
{
    float4 drop = tex2D(rippleMap, uv);
    drop.yz = expand(drop.yz);

    float age = frac(drop.w + time);
    float ringPhase = age - 1.0f + drop.x;
    float alive = saturate(0.2f + strength * 0.8f - age);
    float height = alive * drop.x * sin(clamp(ringPhase * 9.0f, 0.0f, 3.0f) * PI);
    return float3(drop.yz * height * 0.35f, 1.0f);
}

// Four ripple layers at different scales and speeds, by rain amount, faded out with distance, added to the wave normal.
float3 getRipples(PS_INPUT v, sampler2D rippleMap, float3 waveN, float distance, float rain){
    float closeness = 1 - saturate(invlerp(0, 3500, distance));
    if (!rain || !closeness) return waveN;

    float4 speeds = float4(0.96f, 0.97f, 0.98f, 0.99f) * 0.07;
    float2 uv = v.LTEXCOORD_7 * 5;
    float4 layerW = float4(1, 0.75, 0.5, 0.25) * rain;
    layerW = saturate(layerW * 4) * 2 * closeness;
    float3 a = ComputeRipple(rippleMap, uv + float2(0.25f, 0.0f), speeds.x * TESR_GameTime.x, layerW.x);
    float3 b = ComputeRipple(rippleMap, uv * 1.1 + float2(-0.55f, 0.3f), speeds.y * TESR_GameTime.x, layerW.y);
    float3 c = ComputeRipple(rippleMap, uv * 1.3 + float2(0.6f, 0.85f), speeds.z * TESR_GameTime.x, layerW.z);
    float3 d = ComputeRipple(rippleMap, uv * 1.5 + float2(0.5f, -0.75f), speeds.w * TESR_GameTime.x, layerW.w);

    float4 zParts = lerp(1, float4(a.z, b.z, c.z, d.z), layerW);
    float3 ringN = normalize(float3(layerW.x * a.xy + layerW.y * b.xy + layerW.z * c.xy + layerW.w * d.xy, zParts.x * zParts.y * zParts.z * zParts.w));
    return normalize(float3(ringN.xy + waveN.xy, waveN.z));
}
