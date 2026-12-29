// AmbientLight pass Apply as a Vulkan pass (needs NVR DXVK): Effects/AmbientLight.fx.hlsl Apply (with SunShadowApply and SkyFactorAt),
// line for line (AmbientLight.glsl). variant bit 0: sky (technique AmbientLightSky); bit 1: a texture is on NVR_GridWave's stage (the
// D3D9 pass reads an empty stage as 0 for DebugView 8 and 12). Into the frame. effects/AmbientLight.cpp ExtDraw.
#version 450
#extension GL_GOOGLE_include_directive : enable
#include "AmbientLight.glsl"

layout(set = 1, binding = 0)  uniform texture2D t_source;            // TESR_SourceBuffer (LINEAR)
layout(set = 1, binding = 1)  uniform texture2D t_sunFar;            // NVR_SunFarAL (POINT)
layout(set = 1, binding = 2)  uniform texture2D t_depth;             // TESR_DepthBuffer
layout(set = 1, binding = 3)  uniform texture2D t_normals;           // TESR_NormalsBuffer
layout(set = 1, binding = 4)  uniform texture2D t_pointShadow;       // TESR_PointShadowBuffer (LINEAR)
layout(set = 1, binding = 5)  uniform texture2D t_skyVis;            // NVR_ALSkyVis (POINT)
layout(set = 1, binding = 6)  uniform texture2D t_viewModel;         // NVR_ALViewModel
layout(set = 1, binding = 7)  uniform texture2D t_occlusionHistory;  // NVR_ALOcclusionHistory (this frame's)
layout(set = 1, binding = 8)  uniform texture2D t_gridWave;          // NVR_GridWave's stage (DebugView 8, 12)
layout(set = 1, binding = 9)  uniform texture2D t_gridAccum;         // NVR_GridAccum (LINEAR)
layout(set = 1, binding = 10) uniform texture2D t_gridAccumColor;    // NVR_GridAccumColor (LINEAR)
layout(set = 1, binding = 11) uniform texture2D t_balance;           // NVR_ALBalance (NVR_ALHistory's stage)
layout(set = 1, binding = 12) uniform texture2D t_buffer;            // NVR_ALBuffer
layout(set = 1, binding = 13) uniform texture2D t_albedo;            // CapturedNormals::AlbedoTexture (cb.alFlags.z)
#ifdef NVR_GI_APPLY
layout(set = 1, binding = 14) uniform texture2D t_gi;                // NVR_AmbientLightHistory (this frame's)
layout(set = 1, binding = 15) uniform texture2D t_shadingNormals;    // NVR_ALShadingNormals (DeferredBumpedNormals; cb.alBump.x)
layout(set = 1, binding = 16) uniform texture2D t_material;          // CapturedNormals::MaterialTexture (inline metal split; cb.alBump.w)
#else
layout(set = 1, binding = 14) uniform texture2D t_shadingNormals;    // NVR_ALShadingNormals (DeferredBumpedNormals; cb.alBump.x)
layout(set = 1, binding = 15) uniform texture2D t_material;          // CapturedNormals::MaterialTexture (inline metal split; cb.alBump.w)
#endif

layout(location = 0) out vec4 o_color;

#ifdef AL_FAST_PATH
#define AL_DEBUG_VIEW (0.0)
#define AL_INTERIOR_X (0.0)
#else
#define AL_DEBUG_VIEW DebugView
#define AL_INTERIOR_X (cb.alInterior.x)
#endif

vec4 gridWaveLod(vec2 uv) { return (pc.variant & 2u) != 0u ? pointLod(t_gridWave, uv) : vec4(0.0); }

vec3 SunShadowApply(vec3 color, vec2 ruv, vec2 screenUV) {
    color *= mix(vec3(1.0), pointLod(t_sunFar, ruv).rgb, cb.sunFarFlags.x);
    if (cb.waterSettings.z == 1.0) {
        vec3 worldPos = cb.cameraPosition.xyz + toWorld(screenUV) * readDepthLod(t_depth, ruv);
        if (worldPos.z < (cb.waterSettings.x + 2.0) && worldPos.z > (cb.waterSettings.x - 2.0) && dot(GetWorldNormalLod(t_normals, ruv), vec3(0.0, 0.0, -1.0)) > 0.999)
            return color;
    }
    float darkness = max(0.0, 1.0 - cb.shadowData.y);
    vec2 shadow = linearLod(t_pointShadow, ruv).rg;
    shadow.r = mix(cb.shadowFade.x, 1.0, shadow.r);
    float ambient = mix(1.0, luma(cb.sunAmbient.rgb), darkness * cb.shadowFade.z);
    shadow.r = mix(0.0, ambient, shadow.r);
    shadow.r += shadow.g;
    shadow.r = saturate(mix(darkness, 1.0, shadow.r));
    vec3 linearColor = pows(color, 2.2);
    vec3 colorShadow = luma(linearColor) * shadow.r * pows(cb.skyColor.rgb, 2.2);
    colorShadow = mix(colorShadow, linearColor * shadow.r, saturate(shadow.r + 0.5));
    return pows(max(vec3(0.0), colorShadow), 1.0 / 2.2);
}

vec2 SkyFactorAt(vec2 ruv, vec2 scale, float depth) {
    if (!(depth < endFade)) return vec2(1.0);
    vec2 position = ruv / cb.alLayout.zw - 0.5;
    vec2 base = floor(position);
    vec2 fraction = position - base;
    vec2 sum = vec2(0.0);
    float weights = 0.0;
    vec2 maxUV = max(scale - 0.5 * cb.alLayout.zw, 0.5 * cb.alLayout.zw);
    for (int y = 0; y < 2; y++) {
        for (int x = 0; x < 2; x++) {
            vec2 tapUV = clamp((base + vec2(float(x), float(y)) + 0.5) * cb.alLayout.zw, 0.5 * cb.alLayout.zw, maxUV);
            vec3 tap = pointLod(t_skyVis, tapUV).rgb;
            float weight = (x != 0 ? fraction.x : 1.0 - fraction.x) * (y != 0 ? fraction.y : 1.0 - fraction.y);
            weight /= 1.0 + abs(tap.y - depth) / max(cb.aoData.z, 0.001);
            sum += tap.xz * weight;
            weights += weight;
        }
    }
    return clamp(sum / max(weights, 1.0e-6), 0.0, 1.0);
}

// Preserve normal-map relief and dark-crevice micro-AO when indirect bounce light (ComputeGI / RoomGI / GridBounce) arrives.
float ComputeGiBumpRelief(vec2 uv, vec2 ruv, vec2 px, vec2 minFullUV, vec2 maxFullUV, float depth,
                          bool hasCrossDepths, float dLeft, float dRight, float dUp, float dDown,
                          bool hasCenterN, vec3 centerSmooth, vec3 centerRawBumped, float centerBLen2,
                          out float cavityOnly) {
    cavityOnly = 1.0;
    if (cb.alBump.x <= 0.5) return 1.0;
    const float distFade = 1.0 - smoothstep(1800.0, 2800.0, depth);
    if (distFade <= 0.001) return 1.0;
    vec3 rawBumped = hasCenterN ? centerRawBumped : GetWorldNormalLod(t_shadingNormals, ruv);
    float bLen2 = hasCenterN ? centerBLen2 : dot(rawBumped, rawBumped);
    if (bLen2 <= 0.25) return 1.0;
    vec3 Nw = hasCenterN ? centerSmooth : normalize(GetWorldNormalLod(t_normals, ruv));
    vec3 N = rawBumped * inversesqrt(bLen2);
    vec3 P0 = N - Nw;
    float tol = max(depth * 0.02, 2.0);
    // cb.viewTransform columns 0 & 1 are already orthonormal camera right/up vectors.
    vec3 camRight = vec3(cb.viewTransform[0][0], cb.viewTransform[1][0], cb.viewTransform[2][0]);
    vec3 camUp = vec3(cb.viewTransform[0][1], cb.viewTransform[1][1], cb.viewTransform[2][1]);

    vec3 dNdx = vec3(0.0), dNdy = vec3(0.0);
    float wx = 0.0, wy = 0.0;

    vec2 pR = clamp(ruv + vec2(px.x, 0.0), minFullUV, maxFullUV);
    float zR = hasCrossDepths ? dRight : readDepthLod(t_depth, pR);
    if (abs(zR - depth) <= tol) {
        vec3 rB = GetWorldNormalLod(t_shadingNormals, pR);
        float rl2 = dot(rB, rB);
        if (rl2 > 0.25) {
            vec3 Nwn = normalize(GetWorldNormalLod(t_normals, pR));
            if (dot(Nwn, Nw) > 0.72) {
                dNdx += (rB * inversesqrt(rl2) - Nwn) - P0;
                wx += 1.0;
            }
        }
    }

    vec2 pL = clamp(ruv - vec2(px.x, 0.0), minFullUV, maxFullUV);
    float zL = hasCrossDepths ? dLeft : readDepthLod(t_depth, pL);
    if (abs(zL - depth) <= tol) {
        vec3 rB = GetWorldNormalLod(t_shadingNormals, pL);
        float rl2 = dot(rB, rB);
        if (rl2 > 0.25) {
            vec3 Nwn = normalize(GetWorldNormalLod(t_normals, pL));
            if (dot(Nwn, Nw) > 0.72) {
                dNdx -= (rB * inversesqrt(rl2) - Nwn) - P0;
                wx += 1.0;
            }
        }
    }

    vec2 pU = clamp(ruv - vec2(0.0, px.y), minFullUV, maxFullUV);
    float zU = hasCrossDepths ? dUp : readDepthLod(t_depth, pU);
    if (abs(zU - depth) <= tol) {
        vec3 rB = GetWorldNormalLod(t_shadingNormals, pU);
        float rl2 = dot(rB, rB);
        if (rl2 > 0.25) {
            vec3 Nwn = normalize(GetWorldNormalLod(t_normals, pU));
            if (dot(Nwn, Nw) > 0.72) {
                dNdy += (rB * inversesqrt(rl2) - Nwn) - P0;
                wy += 1.0;
            }
        }
    }

    vec2 pD = clamp(ruv + vec2(0.0, px.y), minFullUV, maxFullUV);
    float zD = hasCrossDepths ? dDown : readDepthLod(t_depth, pD);
    if (abs(zD - depth) <= tol) {
        vec3 rB = GetWorldNormalLod(t_shadingNormals, pD);
        float rl2 = dot(rB, rB);
        if (rl2 > 0.25) {
            vec3 Nwn = normalize(GetWorldNormalLod(t_normals, pD));
            if (dot(Nwn, Nw) > 0.72) {
                dNdy -= (rB * inversesqrt(rl2) - Nwn) - P0;
                wy += 1.0;
            }
        }
    }

    dNdx /= max(wx, 1.0);
    dNdy /= max(wy, 1.0);
    float div = clamp((dot(dNdx, camRight) + dot(dNdy, camUp)) * 3.6, -1.0, 1.0);
    float steep = 1.0 - clamp(dot(N, Nw), 0.0, 1.0);
    float nonConvex = 1.0 - smoothstep(0.0, 0.25, div);
    float giCav = (div < 0.0) ? clamp(1.0 + div * 0.85, 0.12, 1.0) : clamp(1.0 + div * 0.32, 1.0, 1.38);
    giCav *= clamp(1.0 - steep * 0.52 * nonConvex, 0.30, 1.0);
    cavityOnly = mix(1.0, giCav, distFade);
    float upDelta = clamp(N.z - Nw.z, -1.0, 1.0);
    return mix(1.0, clamp(giCav * (1.0 + 0.42 * upDelta), 0.14, 1.50), distFade);
}

#ifndef AL_FAST_PATH
// UNOFFICIAL 2026-12-14: Reactive indoor viewmodel lighting.
// Viewmodels render in their own near-depth range so screen-space AO/GI skip them (ao = 1, gi = 0),
// leaving hands, sleeves, and weapons permanently lit by the cell's unshadowed flat ambient and
// interior directional fill even in pitch-black corners. Probe nearby non-viewmodel world pixels
// (proximity-weighted toward surfaces within ~1-3 m of the camera/feet) to measure local occlusion,
// ambient/lamp brightness, and RT GI bounce color, then apply matching interior ambient attenuation
// and warm/colored room bounce while preserving direct lamp illumination and emissive sights.
vec3 ApplyInteriorViewModelLighting(vec3 lin, vec3 albedo, vec2 ruv, vec2 scale, vec2 maxHalfUV, inout vec3 gridBounce) {
    float sumW = 0.0;
    float sumAO = 0.0;
    float sumIrrad = 0.0;
    vec3 sumGI = vec3(0.0);
    const vec2 minHalfUV = 0.5 * cb.alLayout.zw;
    const float cellFillLum = max(luma(cb.alScene.rgb), 1.0e-4);

    // 3x4 balanced probe grid (12 taps) over screen span
    for (int gy = 0; gy < 3; gy++) {
        const float ty = 0.22 + 0.34 * float(gy);
        const float floorBoost = 1.0 + 0.60 * smoothstep(0.50, 0.92, ty);
        for (int gx = 0; gx < 4; gx++) {
            const float tx = 0.125 + 0.25 * float(gx);
            const vec2 tapRuv = vec2(tx, ty) * scale;
            if (IsViewModel(t_viewModel, tapRuv)) continue;

            const float d = readDepthLod(t_depth, tapRuv);
            if (!(d > 6.0 && d < 3500.0)) continue;

            const float dn = d * (1.0 / 210.0);
            const float w = floorBoost / (1.0 + dn * dn);

            const vec2 tapHalfUV = clamp(tapRuv, minHalfUV, maxHalfUV);
            const float tapAO = mix(DarkestAO, 1.0, linearLod(t_occlusionHistory, tapHalfUV).r);

            const vec3 tapLin = linearize(pointLod(t_source, tapRuv).rgb);
            const vec4 tapAlb = cb.alFlags.z > 0.5 ? pointLod(t_albedo, tapRuv) : vec4(0.0);
            const float tapAlbLum = (tapAlb.a > 0.5)
                ? max(luma(AlbedoDiffuse(tapAlb, t_material, tapRuv)), 0.04)
                : max(luma(SurfaceColourCap(tapLin, FallbackCap())), 0.04);
            const float tapIrrad = clamp(luma(tapLin) / tapAlbLum, 0.0, cellFillLum * 4.0);

            sumAO += tapAO * w;
            sumIrrad += tapIrrad * w;
#ifdef NVR_GI_APPLY
            sumGI += linearLod(t_gi, tapHalfUV).rgb * cb.data.z * w;
#endif
            sumW += w;
        }
    }

    const float localAO = (sumW > 1.0e-4) ? (sumAO / sumW) : mix(DarkestAO, 1.0, 0.5);
    const float localIrrad = (sumW > 1.0e-4) ? (sumIrrad / sumW) : cellFillLum;
    const vec3 localGI = (sumW > 1.0e-4) ? (sumGI / sumW) : vec3(0.0);

    const float linLum = max(luma(lin), 1.0e-5);
    const vec4 vmAlb4 = cb.alFlags.z > 0.5 ? pointLod(t_albedo, ruv) : vec4(0.0);
    // Protect emissive glow maps (a.rgb ~ 0 and linLum >> cellFillLum) while allowing dark unlit metal slides to darken cleanly.
    const float dimGuard = 1.0 - smoothstep(1.8 * cellFillLum, 4.0 * cellFillLum, linLum);
    const vec3 vmEffAlbedo = (vmAlb4.a > 0.5)
        ? max(AlbedoDiffuse(vmAlb4, t_material, ruv), vec3(0.18) * dimGuard)
        : albedo;
    const float vmFillScale = max(1.0 - cb.alBump.y, 1.0) * 1.45;
    const float vmAmbFrac = clamp(luma(vmEffAlbedo * cb.alScene.rgb) * vmFillScale / linLum, 0.0, 1.0);

    const float q = max(AL_INTERIOR_X - 1.0, 0.0);
    const float localLightRatio = (localIrrad + luma(localGI)) / cellFillLum;
    const float cornerDark = mix(0.62, 1.0, smoothstep(0.45, 2.00, localLightRatio));
    const float vmKeep = max((1.0 - ((1.0 - localAO) + localAO * q)) * cornerDark, 0.10);
    vec3 outLin = lin * mix(1.0, vmKeep, vmAmbFrac);
    gridBounce *= localAO * cornerDark;

#ifdef NVR_GI_APPLY
    if (dot(localGI, vec3(1.0)) > 1.0e-5) {
        // UNOFFICIAL 2026-12-16: Never apply a fake minimum albedo floor onto metallic/black viewmodel surfaces;
        // NVR_ALAlbedo already encodes baseAlbedo * (1 - metal), so metals stay free of flat yellow diffuse GI haze.
        vec3 vmBounceAlb = (vmAlb4.a > 0.5)
            ? AlbedoDiffuse(vmAlb4, t_material, ruv)
            : SurfaceColourCap(lin, FallbackCap());
        float hemiWrap = 1.0;
        if (cb.alBump.x > 0.5) {
            const vec3 rawN = GetWorldNormalLod(t_shadingNormals, ruv);
            const float nLen2 = dot(rawN, rawN);
            if (nLen2 > 0.25) {
                const vec3 vmN = rawN * inversesqrt(nLen2);
                hemiWrap = 0.80 + 0.20 * saturate(vmN.z * 0.5 + 0.5);
            }
        }
        outLin += localGI * vmBounceAlb * (0.55 * localAO * hemiWrap);
    }
#endif
    return outLin;
}
#endif

// UNOFFICIAL 2026-12-15: Reactive exterior viewmodel lighting.
// Outdoors, viewmodels render in their own near-depth range so AO, Skylighting (SkyTake),
// ExteriorBalance, and RT GI skip them (ao = 1, skyFactor = 1, gi = 0), while GridBounce
// still adds coarse-cell bounce at ao = 1. Under dark rock overhangs, caves, alleys, or night
// shadows, high-albedo skin and surfaces stay lit by full unoccluded sky + ambient light.
// Probe nearby non-viewmodel world pixels (proximity-weighted toward close surfaces around
// the player) to measure local AO, sky visibility, irradiance, and RT GI bounce, then scale
// only the unoccluded ambient/sky share (preserving direct sun, lamps, and emissive sights).
vec3 ApplyExteriorViewModelLighting(vec3 lin, vec3 albedo, vec2 ruv, vec2 scale, vec2 maxHalfUV, bool sky, inout vec3 gridBounce) {
    float sumW = 0.0;
    float sumAO = 0.0;
    float sumIrrad = 0.0;
    vec2 sumSky = vec2(0.0);
    vec3 sumGI = vec3(0.0);
    const vec2 minHalfUV = 0.5 * cb.alLayout.zw;

    const float extAmbScale = cb.alInterior.w > 0.0 ? cb.alInterior.w : 0.45;
    const vec3 extAmbRgb = cb.alScene.rgb * extAmbScale + linearize(cb.skyColor.rgb) * 0.30;
    const float extAmbLum = max(luma(extAmbRgb), 1.0e-4);

    // 3x4 balanced probe grid + hardware linearLod(t_skyVis)
    for (int gy = 0; gy < 3; gy++) {
        const float ty = 0.22 + 0.34 * float(gy);
        const float floorBoost = 1.0 + 0.65 * smoothstep(0.50, 0.92, ty);
        for (int gx = 0; gx < 4; gx++) {
            const float tx = 0.125 + 0.25 * float(gx);
            const vec2 tapRuv = vec2(tx, ty) * scale;
            if (IsViewModel(t_viewModel, tapRuv)) continue;

            const float d = readDepthLod(t_depth, tapRuv);
            if (!(d > 6.0 && d < 3500.0)) continue;

            const float dn = d * (1.0 / 240.0);
            const float w = floorBoost / (1.0 + dn * dn);

            const vec2 tapHalfUV = clamp(tapRuv, minHalfUV, maxHalfUV);
            const float tapAO = mix(DarkestAO, 1.0, linearLod(t_occlusionHistory, tapHalfUV).r);

            const vec3 tapLin = linearize(pointLod(t_source, tapRuv).rgb);
            const vec4 tapAlb = cb.alFlags.z > 0.5 ? pointLod(t_albedo, tapRuv) : vec4(0.0);
            const float tapAlbLum = (tapAlb.a > 0.5)
                ? max(luma(AlbedoDiffuse(tapAlb, t_material, tapRuv)), 0.04)
                : max(luma(SurfaceColourCap(tapLin, FallbackCap())), 0.04);
            const float tapIrrad = clamp(luma(tapLin) / tapAlbLum, 0.0, extAmbLum * 6.0);

            sumAO += tapAO * w;
            sumIrrad += tapIrrad * w;
            if (sky) sumSky += (d < endFade ? clamp(linearLod(t_skyVis, tapHalfUV).xz, 0.0, 1.0) : vec2(1.0)) * w;
#ifdef NVR_GI_APPLY
            sumGI += linearLod(t_gi, tapHalfUV).rgb * cb.data.z * w;
#endif
            sumW += w;
        }
    }

    if (sumW <= 1.0e-4) return lin;

    const float localAO = sumAO / sumW;
    const float localIrrad = sumIrrad / sumW;
    const vec2 localSky = sky ? (sumSky / sumW) : vec2(1.0);
    const vec3 localGI = sumGI / sumW;

    const float linLum = max(luma(lin), 1.0e-5);
    const vec4 vmAlb4 = cb.alFlags.z > 0.5 ? pointLod(t_albedo, ruv) : vec4(0.0);
    const float dimGuard = 1.0 - smoothstep(1.8 * extAmbLum, 4.0 * extAmbLum, linLum);
    const vec3 vmEffAlbedo = (vmAlb4.a > 0.5)
        ? max(AlbedoDiffuse(vmAlb4, t_material, ruv), vec3(0.14) * dimGuard)
        : albedo;
    const float vmAmbFrac = clamp(luma(vmEffAlbedo * extAmbRgb) * 1.65 / linLum, 0.0, 1.0);

    const float localLightRatio = (localIrrad + luma(localGI)) / extAmbLum;
    const float shadeAtten = mix(0.20, 1.0, smoothstep(0.08, 1.15, localLightRatio));

    float vmKeep = localAO * shadeAtten;
    if (cb.alInterior.w > 0.0) {
        const float keepShare = 1.0 - cb.alInterior.y * (1.0 - cb.alInterior.z);
        vmKeep *= keepShare;
    }
    vmKeep = clamp(vmKeep, 0.12, 1.0);

    vec3 outLin = lin * mix(1.0, vmKeep, vmAmbFrac);
    if (sky) {
        vec3 skyDark = SkyTake(outLin, max(localSky.x, DarkestAO), localSky.y, cb.aoSky5.x, cb.aoSky5.w);
        outLin = mix(outLin, skyDark, vmAmbFrac);
    }

    gridBounce *= localAO * mix(0.18, 1.0, smoothstep(0.10, 1.10, localLightRatio));

#ifdef NVR_GI_APPLY
    if (dot(localGI, vec3(1.0)) > 1.0e-5) {
        vec3 vmBounceAlb = (vmAlb4.a > 0.5)
            ? AlbedoDiffuse(vmAlb4, t_material, ruv)
            : SurfaceColourCap(lin, FallbackCap());
        float hemiWrap = 1.0;
        if (cb.alBump.x > 0.5) {
            const vec3 rawN = GetWorldNormalLod(t_shadingNormals, ruv);
            const float nLen2 = dot(rawN, rawN);
            if (nLen2 > 0.25) {
                const vec3 vmN = rawN * inversesqrt(nLen2);
                hemiWrap = 0.80 + 0.20 * saturate(vmN.z * 0.5 + 0.5);
            }
        }
        outLin += localGI * vmBounceAlb * (0.55 * hemiWrap);
    }
#endif
    return outLin;
}

vec4 Apply(vec2 uv, bool sky) {
    vec2 scale = cb.renderScale.x > 0.0 && cb.renderScale.y > 0.0 ? cb.renderScale.xy : vec2(1.0);
    vec2 ruv = uv * scale;
    vec4 color = texture(sampler2D(t_source, LINEAR_S), ruv);
    bool viewModel = IsViewModel(t_viewModel, ruv);
    if (!viewModel && cb.alFlags.x > 0.5) color = vec4(SunShadowApply(color.rgb, ruv, uv), color.a);
    float depth = texture(sampler2D(t_depth, POINT_S), ruv).x * farZ;   // readDepth
    float zSlope = max(abs(dFdx(depth)), abs(dFdy(depth)));
    vec2 skyFactor = vec2(1.0);
    if (sky && !viewModel) skyFactor = SkyFactorAt(ruv, scale, depth);
    if (!viewModel && (depth < NearFade || depth > DrawDistance)) {
        if (sky) color.rgb = pows(SkyTake(pows(color.rgb, 2.2), max(skyFactor.x, DarkestAO), skyFactor.y, cb.aoSky5.x, cb.aoSky5.w), 1.0 / 2.2);
        return AL_DEBUG_VIEW > 0.5 ? vec4(0.0, 0.0, 0.0, 1.0) : color;
    }

    vec2 position = ruv / cb.alLayout.zw - 0.5;
    vec2 base = floor(position);
    vec2 fraction = position - base;
    float tolerance = max(depth * 0.03, 2.0) + min(zSlope * 2.5, depth * 0.12);
    vec4 sum = vec4(0.0);
    float weights = 1.0e-5;
    // UNOFFICIAL 2026-11-01 EdgeReject (AmbientLight.fx.hlsl Apply, line for line; alFlags.w)
    float edgeReject = cb.alFlags.w > 0.5 ? 1.0 : 0.0;
    float nearestCloseness = 1.0e9;
    vec4 nearestValue = vec4(0.0, 0.0, 0.0, 1.0);
    vec2 maxHalfUV = max(scale - 0.5 * cb.alLayout.zw, 0.5 * cb.alLayout.zw);
    const bool nearVm = depth < 160.0;
    bool fastBilinear = false;
    vec4 ambient;
    vec3 bentWorld = vec3(0.0, 0.0, 1.0);
    {
        vec2 uv00 = clamp((base + 0.5) * cb.alLayout.zw, 0.5 * cb.alLayout.zw, maxHalfUV);
        vec2 uv10 = clamp((base + vec2(1.5, 0.5)) * cb.alLayout.zw, 0.5 * cb.alLayout.zw, maxHalfUV);
        vec2 uv01 = clamp((base + vec2(0.5, 1.5)) * cb.alLayout.zw, 0.5 * cb.alLayout.zw, maxHalfUV);
        vec2 uv11 = clamp((base + 1.5) * cb.alLayout.zw, 0.5 * cb.alLayout.zw, maxHalfUV);
        vec2 dBias = 0.5 * max(cb.alLayout.zw - cb.reciprocalResolution.xy, vec2(0.0));
        float d00 = readDepthLod(t_depth, uv00 - dBias);
        float d10 = readDepthLod(t_depth, uv10 - dBias);
        float d01 = readDepthLod(t_depth, uv01 - dBias);
        float d11 = readDepthLod(t_depth, uv11 - dBias);
        float maxDiff = max(max(abs(d00 - depth), abs(d10 - depth)), max(abs(d01 - depth), abs(d11 - depth)));
        fastBilinear = !nearVm && maxDiff < tolerance * 0.75;
        if (fastBilinear) {
            vec2 linUV = clamp(position + 0.5, vec2(0.5), scale / cb.alLayout.zw - 0.5) * cb.alLayout.zw;
            ambient = vec4(0.0, 0.0, 0.0, linearLod(t_occlusionHistory, linUV).r);
            // Point-sample octahedral bent normal (already spatially+temporally smoothed in Accumulate) to avoid z<0 oct wrap seams.
            bentWorld = OctDecode(clamp(pointLod(t_occlusionHistory, linUV).ba, 0.0, 1.0));
#ifdef NVR_GI_APPLY
            ambient.rgb = linearLod(t_gi, linUV).rgb;
#endif
        } else {
            vec3 bentSum = vec3(0.0);
            vec3 nearestBent = vec3(0.0, 0.0, 1.0);
            for (int y = 0; y < 2; y++) {
                for (int x = 0; x < 2; x++) {
                    vec2 tapUV = (y == 0) ? ((x == 0) ? uv00 : uv10) : ((x == 0) ? uv01 : uv11);
                    vec2 tapDepthUV = tapUV - dBias;
                    if (nearVm && !viewModel && IsViewModel(t_viewModel, tapDepthUV)) continue;
                    float tapDepth = (y == 0) ? ((x == 0) ? d00 : d10) : ((x == 0) ? d01 : d11);
                    float weight = (x != 0 ? fraction.x : 1.0 - fraction.x) * (y != 0 ? fraction.y : 1.0 - fraction.y);
                    float closeness = abs(tapDepth - depth) / tolerance;
                    weight *= mix(1.0 / (1.0 + closeness), saturate(1.0 - closeness), edgeReject);
                    vec4 occTap = pointLod(t_occlusionHistory, tapUV);
                    vec4 value = vec4(0.0, 0.0, 0.0, occTap.r);
#ifdef NVR_GI_APPLY
                    value.rgb = pointLod(t_gi, tapUV).rgb;
#endif
                    vec3 tapBent = OctDecode(clamp(occTap.ba, 0.0, 1.0));
                    sum += value * weight;
                    bentSum += tapBent * weight;
                    weights += weight;
                    if (closeness < nearestCloseness) { nearestCloseness = closeness; nearestValue = value; nearestBent = tapBent; }
                }
            }
            ambient = sum / weights;
            bentWorld = safeNormalize(bentSum, nearestBent);
            if (edgeReject > 0.5 && weights < 0.01) {
                ambient = nearestCloseness < 1.0e8 ? nearestValue : vec4(0.0, 0.0, 0.0, 1.0);
                bentWorld = nearestCloseness < 1.0e8 ? nearestBent : vec3(0.0, 0.0, 1.0);
            }
        }
    }

    vec3 lin = linearize(color.rgb);
    float shadedLuma = luma(lin);
    float ao = mix(DarkestAO, 1.0, ambient.a);
    bool balanced = (AL_INTERIOR_X > 0.5) || (cb.alInterior.w > 0.0);
    if (!balanced) ao = mix(ao, 1.0, smoothstep(BrightFade * 0.5, BrightFade * 1.5 + 0.15, shadedLuma));
    vec2 px = cb.reciprocalResolution.xy;
    vec2 minFullUV = 0.5 * px, maxFullUV = max(scale - 0.5 * px, minFullUV);
    float busy = 0.0;
    const bool hasCrossDepths = (!fastBilinear && ao < 0.99) || AL_DEBUG_VIEW > 10.5;
    float dLeft = 0.0, dRight = 0.0, dUp = 0.0, dDown = 0.0;
    if (hasCrossDepths) {
        dLeft = readDepthLod(t_depth, clamp(ruv - vec2(px.x, 0.0), minFullUV, maxFullUV));
        dRight = readDepthLod(t_depth, clamp(ruv + vec2(px.x, 0.0), minFullUV, maxFullUV));
        dUp = readDepthLod(t_depth, clamp(ruv - vec2(0.0, px.y), minFullUV, maxFullUV));
        dDown = readDepthLod(t_depth, clamp(ruv + vec2(0.0, px.y), minFullUV, maxFullUV));
        // True 2-sided thin-feature curvature: zero on flat grazing planes (floors/tops) and 1-sided solid edges, intact on grass/wires
        float bendX = min(abs(dLeft + dRight - 2.0 * depth), 2.0 * min(abs(dLeft - depth), abs(dRight - depth)));
        float bendY = min(abs(dUp + dDown - 2.0 * depth), 2.0 * min(abs(dUp - depth), abs(dDown - depth)));
        busy = saturate((bendX + bendY) / depth * 20.0 - 0.1);
    }
#ifdef NVR_GI_APPLY
    vec3 giLight = viewModel ? vec3(0.0) : (ambient.rgb * cb.data.z);
    if (AL_DEBUG_VIEW > 12.5) return delinearize(vec4(giLight, 1.0));   // the light arriving (before the surface colour)
#endif
    if (AL_DEBUG_VIEW > 11.5) {
        vec3 c = floor((toWorld(uv) * depth - cb.gridOrigin.xyz) / cb.gridOrigin.w);
        vec4 m = gridWaveLod(CellUV(clamp(c, vec3(0.0), vec3(GridX, GridY, GridZ) - 1.0)));
        return vec4(saturate(m.xyz * cb.gridStep.y), 1.0);
    }
    if (AL_DEBUG_VIEW > 10.5) return vec4(vec3(busy), 1.0);
    // Preserve GTAO contact shadows at close-up grass clump bases (<=180u) while damping mid/far swaying blade shimmer
    const float busyKeep = mix(0.62, 0.25, smoothstep(180.0, 650.0, depth));
    ao = viewModel ? 1.0 : mix(ao, mix(1.0, ao, busyKeep), busy);
    // Fetch t_albedo once and reuse across SurfaceAlbedo, MultiBounceAO, and NVR_GI_APPLY.
    const bool needAlbedo = viewModel || (cb.alBump.z > 0.5) || (cb.gridData.x > 0.0) || (AL_INTERIOR_X > 0.5) || (cb.alInterior.w > 0.0) || (AL_DEBUG_VIEW > 0.5);
#ifdef NVR_GI_APPLY
    const bool needAlbTex = (needAlbedo || !viewModel) && (cb.alFlags.z > 0.5);
#else
    const bool needAlbTex = needAlbedo && (cb.alFlags.z > 0.5);
#endif
    const vec4 albTex4 = needAlbTex ? pointLod(t_albedo, ruv) : vec4(0.0);
    vec3 albedo = needAlbedo ? (albTex4.a > 0.5 ? AlbedoDiffuse(albTex4, t_material, ruv) : SurfaceColourCap(lin, FallbackCap())) : vec3(0.0);
    vec3 aoRgb = (cb.alBump.z > 0.5) ? MultiBounceAO(ao, albedo) : vec3(ao);
    vec3 gridBounce = vec3(0.0);
    bool giReliefComputed = false;
    float giReliefCached = 1.0;
    float giCavCached = 1.0;
    bool hasCenterN = false;
    vec3 centerSmooth = vec3(0.0), centerRawBumped = vec3(0.0);
    float centerBLen2 = 0.0;
    const bool needSmoothN = (cb.gridData.x > 0.0) || (!viewModel && AL_INTERIOR_X <= 0.5);
    vec3 smoothNormal = needSmoothN ? normalize(GetWorldNormalLod(t_normals, ruv)) : vec3(0.0, 0.0, 1.0);
    if (cb.gridData.x > 0.0) {
        vec3 cameraRelative = viewModel ? vec3(0.0) : toWorld(uv) * depth;
        vec3 normal = viewModel ? smoothNormal : normalize(mix(smoothNormal, bentWorld, 0.45));
        if (cb.alBump.x > 0.5) {
            vec3 rawBumped = GetWorldNormalLod(t_shadingNormals, ruv);
            float bLen2 = dot(rawBumped, rawBumped);
            hasCenterN = true;
            centerSmooth = smoothNormal;
            centerRawBumped = rawBumped;
            centerBLen2 = bLen2;
            if (bLen2 > 0.25) {
                vec3 bumpedNormal = rawBumped * inversesqrt(bLen2);
                normal = normalize(mix(normal, bumpedNormal, 0.65));
            }
        }
        gridBounce = GridBounce(t_gridAccum, t_gridAccumColor, cameraRelative, normal) * (cb.gridData.x * ao);
        // Skip 15-fetch ComputeGiBumpRelief when gridBounce is zero (e.g. night/shadows).
        if (cb.alBump.x > 0.5 && !viewModel && dot(gridBounce, vec3(1.0)) > 1.0e-5) {
            giReliefCached = ComputeGiBumpRelief(uv, ruv, px, minFullUV, maxFullUV, depth,
                hasCrossDepths, dLeft, dRight, dUp, dDown,
                hasCenterN, centerSmooth, centerRawBumped, centerBLen2, giCavCached);
            giReliefComputed = true;
            gridBounce *= giCavCached;
        }
    }
    if (AL_DEBUG_VIEW > 8.5) return delinearize(vec4(AL_DEBUG_VIEW < 9.5 ? gridBounce : albedo, 1.0));
    if (AL_INTERIOR_X > 0.5 && cb.gridData.x > 0.0) gridBounce *= pointLod(t_balance, vec2(0.5, 0.5)).x;
#ifdef NVR_GI_APPLY
    // Hybrid GI energy conservation: where SSGI/RTGI provides local bounce, smoothly dial LightGrid back to off-screen fill.
    if (!viewModel && cb.gridData.x > 0.0 && cb.data.z > 0.0) {
        gridBounce *= mix(1.0, 0.35, saturate(luma(giLight) * 2.5));
    }
#endif
    if (AL_DEBUG_VIEW > 7.5) {
        vec3 cameraRelative = toWorld(uv) * depth;
        vec3 c = floor((cameraRelative - cb.gridOrigin.xyz) / cb.gridOrigin.w);
        vec4 m = gridWaveLod(CellUV(clamp(c, vec3(0.0), vec3(GridX, GridY, GridZ) - 1.0)));
        return vec4(saturate(m.x * 4.0), m.x != 0.0 ? 0.5 : 0.0, saturate(gridBounce.b * 4.0), 1.0);
    }
    if (AL_DEBUG_VIEW > 6.5) return delinearize(vec4(gridBounce * albedo, 1.0));
    if (AL_DEBUG_VIEW > 2.5) return vec4(pointLod(t_buffer, ruv).rgb, 1.0);
#ifdef NVR_GI_APPLY
    if (AL_DEBUG_VIEW > 0.5) return delinearize(vec4(AL_DEBUG_VIEW < 1.5 ? vec3(ao) : (giLight + gridBounce) * albedo, 1.0));
#else
    if (AL_DEBUG_VIEW > 0.5) return delinearize(vec4(AL_DEBUG_VIEW < 1.5 ? vec3(ao) : gridBounce * albedo, 1.0));
#endif
    // UNOFFICIAL 2026-11-12 AmbientReplaceInterior (RoomGI; AmbientLight.fx.hlsl Apply, line for line; cb.alBump.y mirrors NVR_ALRoom.x)
    if (viewModel) {
#ifndef AL_FAST_PATH
        if (AL_INTERIOR_X > 0.5) {
            lin = ApplyInteriorViewModelLighting(lin, albedo, ruv, scale, maxHalfUV, gridBounce);
        } else {
            lin = ApplyExteriorViewModelLighting(lin, albedo, ruv, scale, maxHalfUV, sky, gridBounce);
        }
#else
        lin = ApplyExteriorViewModelLighting(lin, albedo, ruv, scale, maxHalfUV, sky, gridBounce);
#endif
        lin = lin + gridBounce * albedo;
    } else if (AL_INTERIOR_X > 0.5) {
        const float linLum = max(luma(lin), 1.0e-5);
        float ambFrac = clamp(luma(albedo * cb.alScene.rgb * (1.0 - cb.alBump.y)) / linLum, 0.0, 1.0);
        // Refrain 3: Water draws before AmbientLight and does not write to TESR_AlbedoBuffer (albTex4.a <= 0.5),
        // so AlbedoFallbackCap (0.12) starved ambFrac and left interior water glowing with un-darkened vanilla
        // RefractionMap ambient while the surrounding tunnel darkened by 75%. Match AmbientReplaceInterior on
        // flat upward-facing non-G-buffer water planes while naturally preserving bright specular highlights.
        if (albTex4.a <= 0.5) {
            const float wnZ = GetWorldNormalLod(t_normals, ruv).z;
            const float wz = cb.cameraPosition.z + toWorld(uv).z * depth;
            const bool isIntWater = (wnZ > 0.85) || (abs(wz - cb.waterSettings.x) < max(8.0, depth * 0.01));
            if (isIntWater) {
                const float waterAmbFrac = clamp(luma(cb.alScene.rgb * (1.0 - cb.alBump.y)) * 0.85 / linLum, 0.0, 1.0);
                ambFrac = max(ambFrac, waterAmbFrac);
            }
        }
        const float q = max(AL_INTERIOR_X - 1.0, 0.0);
        lin = lin * (vec3(1.0) - ((vec3(1.0) - aoRgb) + aoRgb * q) * ambFrac) + gridBounce * albedo;
    } else {
        // ExteriorBalance + AmbientReplace + MultiBounce Colored GTAO + Occlusion-Attenuated Bent-Normal Sky Bias
        const float bentSkyScale = mix(1.0, clamp(1.0 + (bentWorld.z - smoothNormal.z) * 0.30, 0.75, 1.12), saturate((1.0 - ao) * 2.0));
        const vec3 aoExt = clamp(aoRgb * bentSkyScale, vec3(DarkestAO), vec3(1.0));
        vec3 lit;
        if (cb.alInterior.w > 0.0) {
            const float linLum = max(luma(lin), 1.0e-5);
            const float ambFrac = clamp(luma(albedo * cb.alScene.rgb * cb.alInterior.w) / linLum, 0.0, 1.0);
            const float keepShare = 1.0 - cb.alInterior.y * (1.0 - cb.alInterior.z);
            lit = lin * (vec3(1.0) - vec3(ambFrac) + keepShare * ambFrac * aoExt);
        } else {
            lit = lin * aoExt;
        }
        if (sky) lit = SkyTake(lit, max(skyFactor.x, DarkestAO), skyFactor.y, cb.aoSky5.x, cb.aoSky5.w);
        lin = lit + gridBounce * albedo;
    }
#ifdef NVR_GI_APPLY
    if (!viewModel) {
        vec3 bounceAlbedo;
        if (albTex4.a > 0.5) {
            bounceAlbedo = AlbedoDiffuse(albTex4, t_material, ruv);
        } else {
            vec3 c0 = linearize(pointLod(t_source, ruv).rgb);
            vec3 localSum = c0;
            float localWeight = 1.0;
            for (int i = 0; i < 4; i++) {
                vec2 o = vec2((i & 1) != 0 ? 4.0 : -4.0, (i & 2) != 0 ? 4.0 : -4.0) * px;
                vec2 tap = clamp(ruv + o, minFullUV, maxFullUV);
                float w = step(abs(readDepthLod(t_depth, tap) - depth), max(depth * 0.02, 1.0));
                localSum += linearize(pointLod(t_source, tap).rgb) * w;
                localWeight += w;
            }
            vec3 localLin = localSum / localWeight;
            float shade = shadedLuma / max(luma(c0), 1.0e-4);
            float detail = clamp(luma(c0) / max(luma(localLin), 1.0e-4), 0.0, 2.0);
            bounceAlbedo = SurfaceColourCap(localLin * shade, FallbackCap()) * detail;
        }
        float giRelief = 1.0;
        if (cb.alBump.x > 0.5 && dot(giLight, vec3(1.0)) > 0.002) {
            if (!giReliefComputed) {
                giReliefCached = ComputeGiBumpRelief(uv, ruv, px, minFullUV, maxFullUV, depth,
                    hasCrossDepths, dLeft, dRight, dUp, dDown,
                    hasCenterN, centerSmooth, centerRawBumped, centerBLen2, giCavCached);
                giReliefComputed = true;
            }
            giRelief = giReliefCached;
        }
        lin += giLight * bounceAlbedo * giRelief;
    }
#endif
    return delinearize(vec4(lin, color.a));
}

void main() { o_color = Apply((floor(gl_FragCoord.xy) + 0.5) * pc.frame.xy, (pc.variant & 1u) != 0u); }
