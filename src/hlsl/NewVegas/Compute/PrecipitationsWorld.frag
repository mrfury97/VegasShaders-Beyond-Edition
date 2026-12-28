// UNOFFICIAL 2026-12-20: True 3D World-Space Volumetric Rain (Vulkan pass for NVR DXVK).
// Paired with effects/Precipitations/Rain.cpp (technique 1: [Shaders.Precipitations.Main] WorldSpace).
//
// Pass 2 refinements:
//  - Physically translucent glassy raindrops (delicate 1.5mm water threads, subtle night dim,
//    vivid neon/bloom backlight catching, dramatic flashlight cone illumination).
//  - Organic micro-spray impact mist bursts on exposed upward surfaces (no geometric rings).
//  - Optimized single-drop-per-cell dual-tier DDA (~3x fewer drop evals & ~6x fewer hashes).
//
// Build: glslangValidator -V --target-env vulkan1.1 -o PrecipitationsWorld.spv PrecipitationsWorld.frag
#version 450
#extension GL_GOOGLE_include_directive : enable
#include "Common.glsl"

layout(set = 1, binding = 0) uniform texture2D t_scene;   // TESR_RenderedBuffer (LINEAR, CLAMP)
layout(set = 1, binding = 1) uniform texture2D t_depth;   // TESR_DepthBuffer (LINEAR, CLAMP)
layout(set = 1, binding = 2) uniform texture2D t_ortho;   // TESR_OrthoMapBuffer (LINEAR, CLAMP)
layout(set = 1, binding = 3) uniform texture2D t_bloom;   // TESR_BloomBuffer (LINEAR, CLAMP)

layout(set = 2, binding = 0, std140) uniform RainWorldUBO {
    mat4 shadowCameraToLight; // 0
    mat4 viewTransform;       // 64
    vec4 viewScale;           // 128: x proj._11, y proj._22, z farZ, w timeWrapped
    vec4 camPos;              // 144: xyz camera world pos, w waterHeight
    vec4 rainData;            // 160: x rainAmount, y WorldDensity, z WorldSpeed, w WorldOpacity
    vec4 worldParamsA;        // 176: x WorldDropSize, y WorldStreakLength, z WorldDistance, w WorldRefraction
    vec4 worldParamsB;        // 192: x WorldSplashes, y bloomAvail, z rcpW, w rcpH
    vec4 windData;            // 208: x windKx, y windKy, z sunAmount, w WorldWind
    vec4 origin1;             // 224: xyz Tier-1 sheared wrapped origin
    vec4 origin2;             // 240: xyz Tier-2 sheared wrapped origin
    vec4 sunDirection;        // 256: xyz sunDir
    vec4 sunColor;            // 272: rgb sunColor (display)
    vec4 sunAmbient;          // 288: rgb sunAmbient (display)
    vec4 fogColor;            // 304: rgb fogColor (display)
    vec4 flashPosReach;       // 320: xyz camera-relative flashlight pos, w reach (0 = off)
    vec4 flashDirCos;         // 336: xyz flashlight axis, w cosOuter
    vec4 flashColorInner;     // 352: rgb linear flashlight color, w cosInner
} u;

layout(push_constant) uniform Push {
    uint linearClamp;
    uint pad0, pad1, pad2;
} pc;

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o_color;

const vec3 TIER1_CELL = vec3(32.0, 32.0, 96.0);
const vec3 TIER2_CELL = vec3(115.0, 115.0, 220.0);
const vec3 TIER1_INV_CELL = vec3(1.0 / 32.0, 1.0 / 32.0, 1.0 / 96.0);
const vec3 TIER2_INV_CELL = vec3(1.0 / 115.0, 1.0 / 115.0, 1.0 / 220.0);
const float GRID_REPEAT = 256.0;
const int TIER1_STEPS = 17;
const int TIER2_STEPS = 10;

// Fast periodic hash on cell mod 256 so CPU origin wrapping is 100% seamless
vec3 hash33(vec3 p) {
    p = fract(p * (1.0 / GRID_REPEAT)) * GRID_REPEAT;
    p = fract(p * vec3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return fract((p.xxy + p.yxx) * p.zyx);
}

vec3 hash33Free(vec3 p) {
    p = fract(p * vec3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return fract((p.xxy + p.yxx) * p.zyx);
}

vec3 toWorld(vec2 tex) {
    vec3 v = vec3(u.viewTransform[0][2], u.viewTransform[1][2], u.viewTransform[2][2]);
    v += (1.0 / u.viewScale.x * (2.0 * tex.x - 1.0)) * vec3(u.viewTransform[0][0], u.viewTransform[1][0], u.viewTransform[2][0]);
    v += (-1.0 / u.viewScale.y * (2.0 * tex.y - 1.0)) * vec3(u.viewTransform[0][1], u.viewTransform[1][1], u.viewTransform[2][1]);
    return v;
}

// Shelter / roof occlusion test from pre-transformed ortho ray coordinates (avoids mat4 mul per hit).
float wsExposedClip(vec4 q) {
    q.xyz /= max(q.w, 1e-6);
    if (abs(q.x) > 1.0 || abs(q.y) > 1.0 || q.z < 0.0 || q.z > 1.0) return 1.0;
    vec2 ouv = vec2(q.x * 0.5 + 0.5, q.y * -0.5 + 0.5);
    float ortho = textureLod(sampler2D(t_ortho, NVR_SAMPLER(pc.linearClamp)), ouv, 0.0).r;
    return smoothstep(q.z - 0.00022, q.z - 0.00004, ortho);
}

float wsExposed(vec3 camRelPos) {
    return wsExposedClip(u.shadowCameraToLight * vec4(camRelPos, 1.0));
}

// Flashlight illumination at a camera-relative 3D point
float evalFlashlight(vec3 camRelPos) {
    float reach = u.flashPosReach.w;
    if (reach <= 0.0) return 0.0;
    vec3 toP = camRelPos - u.flashPosReach.xyz;
    float d2 = dot(toP, toP);
    if (d2 >= reach * reach || d2 < 4.0) return 0.0;
    float d = sqrt(d2);
    float nd = dot(toP / d, u.flashDirCos.xyz);
    float cosOuter = u.flashDirCos.w;
    if (nd <= cosOuter) return 0.0;
    float cosInner = max(u.flashColorInner.w, cosOuter + 0.01);
    float cone = smoothstep(cosOuter, cosInner, nd);
    float rNorm = d / reach;
    float win = max(1.0 - rNorm * rNorm, 0.0);
    float att = (win * win) / (1.0 + 0.000012 * d2);
    return cone * att;
}

// Evaluate one 3D velocity-aligned translucent rain streak inside a cell.
void evalDrop(
    vec3 cell, vec3 cellSize, vec3 originSheared,
    vec2 windK, vec3 rayDir, vec3 streakDir, vec3 rayShearedDot, vec3 streakShearedDot,
    float da, float invDenom,
    vec4 orthoStart, vec4 orthoDir,
    vec3 camRight, vec3 camUp, float rayPixelWidth, float time,
    float maxTravel, float sceneTravel,
    float nearFadeStart, float nearFadeEnd, float farFadeStart, float farFadeEnd,
    float baseRadius, float baseHalfLen, float spawnProb,
    float layerAlphaScale,
    inout float accumAlpha, inout vec2 accumRefract, inout float accumFlash, inout float accumGlint
) {
    vec3 h1 = hash33(cell);
    if (h1.z >= spawnProb + 0.05) return;

    // Position inside sheared cell with safe Z margin so streaks never clip across cell faces
    vec3 relSheared = (cell + vec3(0.14 + 0.72 * h1.x, 0.14 + 0.72 * h1.y, 0.25 + 0.50 * h1.z)) * cellSize - originSheared;

    // Derive secondary randomness via cheap 3-FMA bit mix instead of a 2nd hash33
    vec3 h2 = fract(h1 * vec3(17.31, 31.73, 47.19) + h1.yzx);
    float halfLen = baseHalfLen * mix(0.74, 1.28, h2.y);

    // Exact 3D ray-to-segment closest approach directly in sheared coordinates (avoids building relWorld on misses)
    float dp = dot(rayShearedDot, relSheared);
    float ap = dot(streakShearedDot, relSheared);
    float uSeg = clamp((dp * da - ap) * invDenom, -halfLen, halfLen);
    float t = dp + uSeg * da;
    if (t < nearFadeStart || t >= maxTravel) return;

    vec3 relWorld = vec3(relSheared.x - windK.x * relSheared.z, relSheared.y - windK.y * relSheared.z, relSheared.z);
    vec3 hitOnRay = rayDir * t;
    vec3 diff = hitOnRay - (relWorld + streakDir * uSeg);
    float distSq = dot(diff, diff);

    // Delicate physical width + energy-conserving sub-pixel AA (min ~0.78 px)
    float rTrue = baseRadius * mix(0.70, 1.35, h2.x);
    float minR = t * rayPixelWidth * 0.78;
    float rRender = max(rTrue, minR);
    if (distSq >= rRender * rRender) return;

    float spawn = 1.0 - smoothstep(spawnProb - 0.05, spawnProb + 0.05, h1.z);
    // Ortho shelter check ONLY on actual streak hits (<2% of cells!), using hoisted ortho ray
    float exposed = wsExposedClip(orthoStart + orthoDir * t);
    if (exposed <= 0.001) return;

    float dist = sqrt(distSq);
    float aaCov = pow(clamp(rTrue / rRender, 0.0, 1.0), 0.78);

    // Crisp liquid filament cross-section (slender bright center + feathery glass falloff)
    float normR = dist / rRender;
    float radial = 1.0 - smoothstep(0.0, 1.0, normR);
    radial = radial * radial;

    // Axial motion-blur profile: brightest near leading bottom head (v ~ 0.78), wispy tail above (v -> 0)
    float v = (uSeg / max(halfLen, 1e-3)) * 0.5 + 0.5;
    float axial = smoothstep(0.0, 0.58, v) * (1.0 - smoothstep(0.84, 1.0, v));
    // Subtle liquid oscillation bead shimmer
    float osc = 0.76 + 0.24 * sin(v * 14.0 + h2.z * 31.4 + time * 16.0);

    // Distance & soft depth-intersection fades
    float fade = smoothstep(nearFadeStart, nearFadeEnd, t);
    fade *= 1.0 - smoothstep(farFadeStart, farFadeEnd, t);
    fade *= smoothstep(0.0, 14.0, sceneTravel - t);

    float dropAlpha = clamp(radial * axial * osc * aaCov * spawn * exposed * fade * layerAlphaScale * mix(0.65, 1.18, h2.z), 0.0, 0.65);
    if (dropAlpha <= 0.001) return;

    // Front-to-back transmittance
    float w = (1.0 - accumAlpha) * dropAlpha;
    accumAlpha += w;

    // Cylindrical water lens lateral refraction
    vec2 screenDiff = vec2(dot(diff, camRight), -dot(diff, camUp)) / max(rRender, 1e-3);
    accumRefract += screenDiff * w;

    accumGlint += w * (0.55 + 0.85 * v * osc);
    if (u.flashPosReach.w > 0.0) {
        accumFlash += w * evalFlashlight(hitOnRay);
    }
}

// Organic surface impact micro-spray mist burst (tiny specular impact fleck + scattered micro-mist, NO hard ring!)
float evalSplash(vec2 worldXY, float cellSize, float footprint, float time, float intensity) {
    vec2 cell = floor(worldXY / cellSize);
    vec3 ph = hash33Free(vec3(cell, 11.0));
    float period = mix(0.45, 1.15, ph.x);
    float lifetime = mix(0.18, 0.28, ph.y);
    float phase = time / period + ph.z;
    float eventIdx = floor(phase);
    float ageSec = fract(phase) * period;
    if (ageSec >= lifetime) return 0.0;

    vec3 ev = hash33Free(vec3(cell + vec2(13.0, 29.0), eventIdx + 37.0));
    if (ev.z > clamp(0.60 * intensity, 0.0, 0.90)) return 0.0;

    float age = ageSec / lifetime; // 0..1
    vec2 center = (cell + 0.22 + ev.xy * 0.56) * cellSize;
    float maxRad = mix(0.9, 1.7, ev.x);
    vec2 d = worldXY - center;
    float r = length(d);
    if (r > maxRad * 1.15) return 0.0;

    // Fade gracefully when sub-pixel so distant surfaces never sparkle
    float pxAcross = (2.0 * maxRad) / max(footprint, 1e-4);
    float resolved = smoothstep(0.8, 2.6, pxAcross);
    if (resolved <= 0.001) return 0.0;

    float nr = r / maxRad;
    // Crisp tiny central impact glint (fast flash)
    float core = exp(-nr * nr * 10.0) * (1.0 - smoothstep(0.0, 0.55, age));
    // Soft broken micro-spray flecks thrown radially outward (no continuous geometric ring!)
    float ang = atan(d.y, d.x) + ev.z * 6.2831853;
    float sprayR = mix(0.20, 0.85, sqrt(age));
    float radialBand = exp(-pow((nr - sprayR) * 5.2, 2.0));
    float lobes = pow(max(0.0, cos(ang * 2.5 + ev.x * 6.283)), 5.0)
                + 0.7 * pow(max(0.0, sin(ang * 3.5 + ev.y * 6.283)), 6.0);
    float mist = radialBand * clamp(lobes, 0.0, 1.0) * (1.0 - smoothstep(0.35, 1.0, age)) * 0.72;
    float env = smoothstep(0.0, 0.10, age);
    return clamp(max(core * 0.95, mist) * env * resolved, 0.0, 1.0);
}

void main() {
    vec4 sceneTexel = texture(sampler2D(t_scene, NVR_SAMPLER(pc.linearClamp)), uv);
    float intensity = clamp(u.rainData.x, 0.0, 1.0);

    // Compute view ray and screen-space derivatives unconditionally before any branch
    vec3 rayRaw = toWorld(uv);
    vec3 rayDir = normalize(rayRaw);
    float rayPixelWidth = max(length(dFdx(rayDir)), length(dFdy(rayDir)));

    float sceneDepthZ = texture(sampler2D(t_depth, NVR_SAMPLER(pc.linearClamp)), uv).x * u.viewScale.z;
    vec3 relSurface = rayRaw * sceneDepthZ;
    vec3 dpdx = dFdx(relSurface);
    vec3 dpdy = dFdy(relSurface);
    float surfFootprint = max(length(dpdx.xy), length(dpdy.xy));

    if (intensity <= 0.001 || (u.rainData.w <= 0.001 && u.worldParamsB.x <= 0.001)) {
        o_color = sceneTexel;
        return;
    }

    vec3 camRight   = normalize(vec3(u.viewTransform[0][0], u.viewTransform[1][0], u.viewTransform[2][0]));
    vec3 camUp      = normalize(vec3(u.viewTransform[0][1], u.viewTransform[1][1], u.viewTransform[2][1]));
    vec3 camForward = normalize(vec3(u.viewTransform[0][2], u.viewTransform[1][2], u.viewTransform[2][2]));
    float rayForward = max(dot(rayDir, camForward), 1e-4);
    float farZ = u.viewScale.z;
    bool isSky = sceneDepthZ >= farZ * 0.998;
    float sceneTravel = isSky ? 1e6 : (sceneDepthZ / rayForward);

    float densitySetting = u.rainData.y;
    float speedSetting   = u.rainData.z;
    float opacitySetting = u.rainData.w;
    float dropSize       = u.worldParamsA.x;
    float streakLen      = u.worldParamsA.y;
    float maxDistance     = u.worldParamsA.z;
    float refractStr     = u.worldParamsA.w;
    float splashStr      = u.worldParamsB.x;
    float bloomAvail     = u.worldParamsB.y;
    float time           = u.viewScale.w;

    vec3 sceneLin = linearize(sceneTexel.rgb);
    vec3 sunLin   = linearize(u.sunColor.rgb);
    vec3 ambLin   = linearize(u.sunAmbient.rgb);
    vec3 fogLin   = linearize(u.fogColor.rgb);
    float dayFac  = clamp(u.windData.z, 0.0, 1.0);

    // -------------------------------------------------------------------------
    // 1. World-Space Surface Impact Micro-Spray (single pass, zero extra RT!)
    // -------------------------------------------------------------------------
    if (splashStr > 0.001 && !isSky && sceneTravel > 44.0 && sceneTravel < 820.0) {
        vec3 worldSurface = u.camPos.xyz + relSurface;
        if (worldSurface.z > u.camPos.w + 1.0) {
            vec3 surfN = cross(dpdx, dpdy);
            float nLen2 = dot(surfN, surfN);
            if (nLen2 > 1e-8) {
                surfN *= inversesqrt(nLen2);
                if (dot(surfN, -rayDir) < 0.0) surfN = -surfN;
                float upMask = smoothstep(0.72, 0.92, surfN.z);
                if (upMask > 0.001) {
                    // Evaluate cheap procedural splash BEFORE t_ortho lookup (skips >97% of upward pixels!)
                    float sp = evalSplash(worldSurface.xy, 13.0, surfFootprint, time, intensity * densitySetting);
                    if (sp > 0.001) {
                        float distMask = smoothstep(44.0, 74.0, sceneTravel) * (1.0 - smoothstep(480.0, 820.0, sceneTravel));
                        float exposed = wsExposed(relSurface + vec3(0.0, 0.0, 2.5));
                        float splashAlpha = clamp(sp * upMask * distMask * exposed * splashStr * 0.24 * smoothstep(0.0, 0.2, intensity), 0.0, 0.42);
                        if (splashAlpha > 0.001) {
                            float flashS = evalFlashlight(relSurface);
                            vec3 bloomHere = bloomAvail > 0.5 ? texture(sampler2D(t_bloom, NVR_SAMPLER(pc.linearClamp)), uv).rgb : vec3(0.0);
                            // Tint micro-spray by local wet surface brightness + sky sheen + flashlight
                            vec3 splashLight = sceneLin * 1.35 + (ambLin * 0.35 + fogLin * 0.20 + sunLin * 0.22) * mix(0.14, 0.62, dayFac);
                            splashLight += bloomHere * 0.55 + u.flashColorInner.rgb * flashS * 1.25;
                            sceneLin = mix(sceneLin, splashLight, splashAlpha);
                        }
                    }
                }
            }
        }
    }

    // -------------------------------------------------------------------------
    // 2. Wind-Sheared True 3D World-Space Rain DDA (Tier 1 Hero + Tier 2 Curtain)
    // -------------------------------------------------------------------------
    float opacityRamp = smoothstep(0.0, 0.16, intensity);
    float accumAlpha = 0.0;
    vec2 accumRefract = vec2(0.0);
    float accumFlash = 0.0;
    float accumGlint = 0.0;

    if (opacitySetting > 0.001 && densitySetting > 0.001) {
        vec2 windK = u.windData.xy;
        vec3 streakDir = normalize(vec3(windK.x, windK.y, -1.0));
        float da = dot(rayDir, streakDir);
        float invDenom = 1.0 / max(1.0 - da * da, 1e-4);
        vec3 rayShearedDot = vec3(rayDir.x, rayDir.y, rayDir.z - rayDir.x * windK.x - rayDir.y * windK.y);
        vec3 streakShearedDot = vec3(streakDir.x, streakDir.y, streakDir.z - streakDir.x * windK.x - streakDir.y * windK.y);
        vec4 orthoStart = u.shadowCameraToLight * vec4(0.0, 0.0, 0.0, 1.0);
        vec4 orthoDir   = u.shadowCameraToLight * vec4(rayDir, 0.0);

        vec3 raySheared = vec3(rayDir.x + windK.x * rayDir.z, rayDir.y + windK.y * rayDir.z, rayDir.z);
        vec3 stepSign = vec3(raySheared.x >= 0.0 ? 1.0 : -1.0, raySheared.y >= 0.0 ? 1.0 : -1.0, raySheared.z >= 0.0 ? 1.0 : -1.0);
        vec3 safeAbsRay = max(abs(raySheared), vec3(1e-6));
        vec3 invRaySheared = stepSign / safeAbsRay;

        float effDensity = intensity * densitySetting;
        float speedStreakBoost = mix(0.78, 1.30, clamp((speedSetting - 0.2) / 2.8, 0.0, 1.0));

        // ---- TIER 1: Near / Mid Hero 3D Rain Streaks (28 .. 640 units) ----
        float t1Max = min(min(maxDistance, 640.0), sceneTravel);
        if (t1Max > 28.0) {
            float entry = 28.0;
            vec3 origin1 = u.origin1.xyz;
            vec3 cell = floor((origin1 + raySheared * entry) * TIER1_INV_CELL);
            vec3 boundary = (cell + step(vec3(0.0), raySheared)) * TIER1_CELL;
            vec3 nextCross = (boundary - origin1) * invRaySheared;
            vec3 crossStep = TIER1_CELL / safeAbsRay;

            float t1Radius  = 0.12 * dropSize;
            float t1HalfLen = clamp(13.5 * streakLen * speedStreakBoost, 4.0, 22.0);
            float prob = clamp(0.84 * effDensity, 0.0, 0.96);
            float t1FarStart = min(maxDistance * 0.55, 420.0);
            float t1FarEnd   = min(maxDistance, 640.0);

            for (int iter = 0; iter < TIER1_STEPS; ++iter) {
                if (entry >= t1Max || accumAlpha > 0.85) break;
                float exitT = min(nextCross.x, min(nextCross.y, nextCross.z));

                evalDrop(cell, TIER1_CELL, origin1, windK, rayDir, streakDir, rayShearedDot, streakShearedDot, da, invDenom,
                         orthoStart, orthoDir,
                         camRight, camUp, rayPixelWidth, time, t1Max, sceneTravel,
                         28.0, 92.0, t1FarStart, t1FarEnd, t1Radius, t1HalfLen, prob, 0.56,
                         accumAlpha, accumRefract, accumFlash, accumGlint);

                vec3 adv = step(nextCross, vec3(exitT + 1e-4));
                cell += stepSign * adv;
                nextCross += crossStep * adv;
                entry = exitT;
            }
        }

        // ---- TIER 2: Mid / Far Atmospheric Rain Curtains (340 .. WorldDistance) ----
        float t2Max = min(maxDistance, sceneTravel);
        if (t2Max > 340.0 && accumAlpha < 0.80) {
            float entry = 340.0;
            vec3 origin2 = u.origin2.xyz;
            vec3 cell = floor((origin2 + raySheared * entry) * TIER2_INV_CELL);
            vec3 boundary = (cell + step(vec3(0.0), raySheared)) * TIER2_CELL;
            vec3 nextCross = (boundary - origin2) * invRaySheared;
            vec3 crossStep = TIER2_CELL / safeAbsRay;

            float t2Radius  = 0.25 * dropSize;
            float t2HalfLen = clamp(28.0 * streakLen * speedStreakBoost, 9.0, 48.0);
            float prob = clamp(0.84 * effDensity, 0.0, 0.96);
            float t2FarStart = max(maxDistance * 0.60, 650.0);

            for (int iter = 0; iter < TIER2_STEPS; ++iter) {
                if (entry >= t2Max || accumAlpha > 0.85) break;
                float exitT = min(nextCross.x, min(nextCross.y, nextCross.z));

                evalDrop(cell + vec3(23.0, 89.0, 41.0), TIER2_CELL, origin2, windK, rayDir, streakDir, rayShearedDot, streakShearedDot, da, invDenom,
                         orthoStart, orthoDir,
                         camRight, camUp, rayPixelWidth, time, t2Max, sceneTravel,
                         340.0, 600.0, t2FarStart, maxDistance, t2Radius, t2HalfLen, prob, 0.34,
                         accumAlpha, accumRefract, accumFlash, accumGlint);

                vec3 adv = step(nextCross, vec3(exitT + 1e-4));
                cell += stepSign * adv;
                nextCross += crossStep * adv;
                entry = exitT;
            }
        }
    }

    // -------------------------------------------------------------------------
    // 3. Translucent Water Optics: Refraction + Neon/Bloom + Sun/Sky + Flashlight
    // -------------------------------------------------------------------------
    float flashFactor = accumFlash / max(accumAlpha, 1e-3);
    // Flashlight beam boosts visibility of illuminated raindrops inside the dark cone!
    float totalRain = clamp(accumAlpha * opacitySetting * opacityRamp * (1.0 + flashFactor * 1.15), 0.0, 0.88);
    if (totalRain > 0.001) {
        vec2 refractShift = clamp(accumRefract * (0.0095 * refractStr), vec2(-0.016), vec2(0.016));
        vec2 refrUV = clamp(uv + refractShift, vec2(0.001), vec2(0.999));
        vec3 refractedScene = linearize(texture(sampler2D(t_scene, NVR_SAMPLER(pc.linearClamp)), refrUV).rgb);
        vec3 bloomLight = bloomAvail > 0.5 ? texture(sampler2D(t_bloom, NVR_SAMPLER(pc.linearClamp)), refrUV).rgb : vec3(0.0);

        // Mie-like forward scatter toward sun + cool sky/fog ambient, properly dimmed at night
        float cosSun = clamp(dot(rayDir, normalize(u.sunDirection.xyz + vec3(1e-6))), 0.0, 1.0);
        float phase = 0.22 + 1.45 * pow(cosSun, 5.0) + 0.32 * pow(cosSun, 1.5);
        float sunWeight = mix(0.06, 0.34, smoothstep(0.05, 0.35, dayFac));
        vec3 envScatter = ambLin * 0.42 + fogLin * 0.28 + sunLin * (sunWeight * phase);
        vec3 waterTint = mix(vec3(0.72, 0.80, 0.94), vec3(0.90, 0.94, 1.00), dayFac);
        vec3 dropLit = envScatter * waterTint * mix(0.22, 0.78, dayFac);

        // Glassy transmission of the scene behind the drop + strong neon/lamp bloom catch
        float glintNorm = accumGlint / max(accumAlpha, 1e-3);
        vec3 refractedTransmission = refractedScene * (0.94 + 0.18 * refractStr * glintNorm)
                                   + bloomLight * (0.65 + 0.75 * refractStr) * glintNorm;

        // Live flashlight beam vividly illuminating falling rain streaks inside the cone!
        vec3 flashLit = u.flashColorInner.rgb * flashFactor * 2.15;

        // Mostly translucent water transmission + delicate Fresnel scatter + bright flashlight/neon catch
        vec3 rainColor = refractedTransmission * 0.82 + dropLit * (0.48 + 0.32 * glintNorm) + flashLit;
        sceneLin = mix(sceneLin, rainColor, totalRain);
    }

    o_color = vec4(delinearize(max(sceneLin, vec3(0.0))), sceneTexel.a);
}
