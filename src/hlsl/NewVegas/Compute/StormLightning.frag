// UNOFFICIAL 2026-12-21 StormLightning (experimental fork, Under Development):
// RDR2-inspired 3D volumetric storm lightning pass (core/StormLightning.h).
// Renders:
//   1) Volumetric cloud-deck plume & bolt-head scattering strictly masked to real VolumetricClouds opacity
//   2) True 3D fractal branched lightning bolts with GPU multi-octave micro-crackle organic displacement,
//      cloud-belly emergence feathering, hot HDR plasma core + electric blue-violet corona + depth occlusion behind ridges
//   3) Localized RDR2-style terrain illumination pools beneath strikes/plumes + physically attenuated directional flash
// Compile: glslang -V --target-env vulkan1.1 -o StormLightning.spv StormLightning.frag
#version 450
#extension GL_GOOGLE_include_directive : enable
#include "Common.glsl"

layout(set = 1, binding = 0) uniform texture2D t_rendered;
layout(set = 1, binding = 1) uniform texture2D t_depth;
layout(set = 1, binding = 2) uniform texture2D t_normals;
layout(set = 1, binding = 3) uniform texture2D t_clouds;
layout(set = 1, binding = 4) uniform texture2D t_albedo;
layout(set = 1, binding = 5) uniform texture3D t_cloudShape;
layout(set = 1, binding = 6) uniform texture3D t_cloudDetail;
layout(set = 1, binding = 7) uniform texture2D t_wetFilm;

struct GpuEvent {
    vec4 originRel; // xyz camera-relative cloud origin (world units), w cloudGlowIntensity
    vec4 targetRel; // xyz camera-relative ground target (world units), w groundPoolIntensity
    vec4 params;    // x trunkIntensity, y branchIntensity, z leaderProgress, w worldFlashIntensity
    vec4 radii;     // x cloudGlowRadius, y groundPoolRadius, z boltThicknessScale, w hazeFactor
    vec4 meta;      // x segStart, y segCount, z kind (1 strike, 2 plume), w seed
};

struct GpuSegment {
    vec4 aRel; // xyz camera-relative A, w thickness
    vec4 bRel; // xyz camera-relative B, w tOrder (+10.0 if branch)
};

layout(set = 2, binding = 0, std140) uniform Constants {
    mat4 projectionTransform;
    mat4 viewTransform;
    vec4 cameraData;           // x nearZ, y farZ
    vec4 cameraPosition;       // xyz world cam pos, w time
    vec4 reciprocalResolution;
    vec4 renderScale;          // xy scale, zw 1/scale
    vec4 cloudHistoryScale;    // xy scale, zw jitter offset
    vec4 cloudShape;           // x base (m), y thickness (m), z coverage, w density
    vec4 cloudNoise;           // x shapeTile (m), y detailTile (m), z erosion, w weatherTile (m)
    vec4 cloudWind;            // xy wind offset (m), z detail drift (m), w type bias
    vec4 colorParams;          // rgb plasma tint, w boltBrightness
    vec4 lightParams;          // x cloudGlowStr, y groundPoolStr, z worldFlashStr, w boltThickness
    vec4 countParams;          // x eventCount, y totalSegments, z cloudsValid, w albedoValid
    vec4 adaptParams;          // xyz unit world dir toward last bright strike, w postEyeDip (0..0.62)
    GpuEvent events[4];
    GpuSegment segments[160];
} cb;

layout(push_constant) uniform Push {
    uint linearSampler;
    uint pointSampler;
    uint wrapSampler;
    uint flags; // bit 0: hasClouds, bit 1: hasAlbedo, bit 2: hasCloudVolumes, bit 3: isPostPass, bit 4: hasMaterial, bit 5: hasWetFilm, bit 6: hasCloudWeather
} pc;

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o_color;

#define LINEAR_S NVR_SAMPLER(pc.linearSampler)
#define POINT_S  NVR_SAMPLER(pc.pointSampler)
#define WRAP_S   NVR_SAMPLER(pc.wrapSampler)

const float kEarthRadius = 6371000.0;
const float kMetresPerUnit = 1.0 / 70.0;

float ShellDistance(float dz, float above) {
    return kEarthRadius * (-dz + sqrt(dz * dz + 2.0 * above / kEarthRadius));
}

// VolumetricClouds-matched 3D cloud density for true volumetric lightning illumination (t_wetFilm holds TESR_CloudWeather in Pass 1)
// Uses irrational-angle 3D domain warping (never axis-aligned Cartesian tiling!) so cloud ridges & crevices are 100% organic
// with zero parallel grid stripes, zero quadrilateral repetition, and zero sharp cutoff edges.
float CloudDensityVol(vec3 pM, float h, bool hasWeather, float coverage, float shapeTile, float detailTile, float erosion, float weatherTile, float typeBias, float detailDrift, out float outDetailCrest) {
    outDetailCrest = 0.0;
    if (h <= 0.0 || h >= 1.0) return 0.0;

    // Irrational-angle 2D rotations (37 deg & 71 deg) break all world-aligned Cartesian X/Y grid periodicity!
    const mat2 rot37 = mat2( 0.7986355, -0.6018150,  0.6018150,  0.7986355);
    const mat2 rot71 = mat2( 0.3255682, -0.9455186,  0.9455186,  0.3255682);

    // Smooth large-scale 3D organic domain warp from rotated low-freq volume taps
    vec3 wCoordA = vec3(rot37 * pM.xy, pM.z * 1.15) / (shapeTile * 1.65);
    vec3 wCoordB = vec3(rot71 * pM.xy, pM.z * 0.85) / (shapeTile * 1.18) + vec3(0.37, 0.61, 0.23);
    float wx = textureLod(sampler3D(t_cloudShape, WRAP_S), wCoordA, 0.0).r - 0.5;
    float wy = textureLod(sampler3D(t_cloudShape, WRAP_S), wCoordB, 0.0).r - 0.5;
    vec3 pWarp = pM + vec3(wx, wy, (wx - wy) * 0.25) * (shapeTile * 0.22);

    float local = max(coverage, 0.58);
    float ctype = clamp(0.55 + typeBias, 0.0, 1.0);
    if (hasWeather) {
        vec4 w = textureLod(sampler2D(t_wetFilm, WRAP_S), pWarp.xy / weatherTile, 0.0);
        float effCov = max(coverage, 0.58);
        float wLocal = saturate((w.r - (1.0 - effCov)) / max(effCov, 0.08));
        // Softly blend weather coverage so low-res weather map texels never create hard square blocks
        local = mix(0.62, wLocal, 0.45);
        ctype = saturate(w.g + typeBias);
    }
    if (local <= 0.005) return 0.0;

    float top = mix(0.45, 1.0, ctype);
    float bot = mix(0.06, 0.14, ctype);
    float hp = smoothstep(0.0, bot, h) * (1.0 - smoothstep(top * 0.58, top, h));

    // Domain-warped macro cumulus shape + golden-ratio rotated billow octave (never repeats on a grid!)
    float shapeA = textureLod(sampler3D(t_cloudShape, WRAP_S), pWarp / shapeTile, 0.0).r;
    vec3 pRot = vec3(rot37 * pWarp.xy, pWarp.z * 1.12) / (shapeTile * 0.618034) + vec3(0.19, 0.53, 0.41);
    float shapeB = textureLod(sampler3D(t_cloudShape, WRAP_S), pRot, 0.0).r;
    float shape = shapeA * 0.64 + shapeB * 0.36;

    float base = saturate((shape * hp - (1.0 - local * 0.90)) / max(local * 0.86, 0.08)) * local;
    if (base <= 0.002) return 0.0;

    // Rotated & warped 3D fine cumulus wisps and fractal crevices
    vec3 dp = vec3(rot71 * (pWarp.xy + vec2(detailDrift, detailDrift * 0.35)), pWarp.z) / (detailTile * 0.95);
    float det = textureLod(sampler3D(t_cloudDetail, WRAP_S), dp, 0.0).r;
    outDetailCrest = det;
    float erodeAmt = mix(0.34, 0.64, erosion) * (1.0 - 0.44 * base);
    float d = saturate(base - (1.0 - det) * erodeAmt);
    return pow(d, 1.32);
}

vec3 toWorld(vec2 screenUv) {
    vec3 fwd = vec3(cb.viewTransform[0][2], cb.viewTransform[1][2], cb.viewTransform[2][2]);
    vec3 rgt = vec3(cb.viewTransform[0][0], cb.viewTransform[1][0], cb.viewTransform[2][0]);
    vec3 upv = vec3(cb.viewTransform[0][1], cb.viewTransform[1][1], cb.viewTransform[2][1]);
    vec3 v = fwd;
    v += (1.0 / cb.projectionTransform[0][0] * (2.0 * screenUv.x - 1.0)) * rgt;
    v += (-1.0 / cb.projectionTransform[1][1] * (2.0 * screenUv.y - 1.0)) * upv;
    return v;
}

// Removed synthetic 2D cloud swirl noise: real VolumetricClouds radiance & transmittance provide 100% of the cloud detail,
// giving tight, flat, horizontal RDR2-style cloud-deck illumination with zero fake swirls, zero cones, and zero grid lines.

// Lightweight deterministic hash per event seed (for unique asymmetric multi-lobe cloud discharge geometry — never used per-pixel!)
float hash11(float x) {
    x = fract(x * 0.1031);
    x *= x + 33.33;
    x *= x + x;
    return fract(x);
}

// 1D jagged crackle displacement (continuous across segment interior, zeroed smoothly at endpoints via sin(u*pi)
// so macro polyline joints stay 100% seamless while every straight segment turns into crisp organic RDR2 lightning).
float crackle1D(float s) {
    float n1 = sin(s * 1.0) * 0.52;
    float n2 = sin(s * 2.37 + 1.7) * 0.28;
    float n3 = sin(s * 5.41 + 3.1) * 0.14;
    float n4 = sin(s * 11.8 + 0.9) * 0.06;
    return n1 + n2 + n3 + n4;
}

// Closest point on 3D segment A->B with GPU organic micro-crackle perpendicular displacement.
vec3 RaySegmentCrackle(vec3 D, vec3 A, vec3 B, float seed, float segId, out vec3 outSegPt) {
    vec3 S = B - A;
    float ss = max(dot(S, S), 1.0e-4);
    float ds = dot(D, S);
    float da = dot(D, A);
    float sa = dot(S, A);
    float denom = max(ss - ds * ds, 1.0e-5);
    float u = clamp((da * ds - sa) / denom, 0.0, 1.0);
    outSegPt = A + S * u;
    float t = dot(outSegPt, D);
    if (t <= 1.0) {
        return vec3(10.0, -1.0, u);
    }

    // Organic perpendicular crackle offset in the view-facing plane around the segment
    float segLen = sqrt(ss);
    vec3 segDir = S / max(segLen, 1.0);
    vec3 side = cross(segDir, D);
    float sideLen = length(side);
    vec3 diff = outSegPt - D * t;
    if (sideLen > 1.0e-3) {
        side /= sideLen;
        float env = sin(u * 3.14159265); // exact 0 at u=0 and u=1 -> zero breaks at segment vertices
        float phase = (segId * 7.13 + u * 6.2831853 * 1.65) + seed * 3.7;
        float kink = crackle1D(phase) * env * segLen * 0.145;
        diff += side * kink;
    }
    float ang = length(diff) / t;
    return vec3(ang, t, u);
}

void main() {
    vec2 scale = cb.renderScale.x > 0.0 ? cb.renderScale.xy : vec2(1.0);
    vec2 ruv = uv * scale;
    vec4 sceneColor = textureLod(sampler2D(t_rendered, POINT_S), ruv, 0.0);
    vec3 linScene = linearize(max(sceneColor.rgb, vec3(0.0)));

    int eventCount = int(cb.countParams.x + 0.5);
    float postEyeDip = clamp(cb.adaptParams.w, 0.0, 0.96);
    bool isPostPass = (pc.flags & 8u) != 0u;
    bool hasMaterial = (pc.flags & 16u) != 0u;
    if (!isPostPass && eventCount <= 0) {
        o_color = sceneColor;
        return;
    }
    if (isPostPass && eventCount <= 0 && postEyeDip <= 0.002) {
        o_color = sceneColor;
        return;
    }

    float farZ = max(cb.cameraData.y, 1000.0);
    float depth = textureLod(sampler2D(t_depth, POINT_S), ruv, 0.0).x * farZ;
    bool isSky = depth >= farZ * 0.996;

    vec3 eyeRay = toWorld(uv);
    float eyeLen = length(eyeRay);
    vec3 D = eyeRay / max(eyeLen, 1.0e-5);
    vec3 camFwdW = normalize(vec3(cb.viewTransform[0][2], cb.viewTransform[1][2], cb.viewTransform[2][2]));

    float pixelAng = (2.0 / max(cb.projectionTransform[0][0], 0.1)) * cb.reciprocalResolution.x * cb.renderScale.z;

    vec3 plasmaTint = max(cb.colorParams.rgb, vec3(0.15));
    // Richer electric blue-violet outer corona vs blazing white-blue core (matching RDR2 Stills 1, 3, 5, 6)
    vec3 coronaTint = plasmaTint * vec3(0.76, 0.86, 1.12);
    vec3 coreWhite = mix(vec3(1.0), plasmaTint, 0.12);
    float boltBright = cb.colorParams.w;
    float cloudGlowStr = cb.lightParams.x;
    float groundPoolStr = cb.lightParams.y;
    float worldFlashStr = cb.lightParams.z;
    float thicknessMul = cb.lightParams.w;

    bool hasClouds = (pc.flags & 1u) != 0u;
    bool hasAlbedo = (pc.flags & 2u) != 0u;

    // =========================================================================
    // PASS 1 (Step 17): Sky dome illumination + 3D clouds + 3D lightning bolts
    // =========================================================================
    if (!isPostPass) {

    // Sample real VolumetricClouds opacity directly (clear starry sky stays dark; ONLY real clouds illuminate!)
    float cloudOpacity = 0.72;
    if (isSky && hasClouds) {
        vec2 cloudUv = clamp(uv + cb.cloudHistoryScale.zw, vec2(0.001), vec2(0.999));
        vec4 cTap = textureLod(sampler2D(t_clouds, LINEAR_S), cloudUv, 0.0);
        cloudOpacity = saturate(1.0 - cTap.a);
    }

    // 1) True 3D Volumetric Cloud-Geometry Lightning Raymarch (replaces the old ovular pad!)
    // Marches 8 jittered slices through VolumetricClouds' actual 3D Perlin-Worley volumes (t_cloudShape + t_cloudDetail + t_cloudWeather)
    // so lightning illuminates wide expanses of real 3D storm-cloud geometry: bright backlit crevices, wispy glowing ridges,
    // and dramatic dark foreground cloud bellies silhouetted against the glowing interior — while unlit night clouds stay black!
    vec3 cloudAdd = vec3(0.0);
    vec3 skySweepAdd = vec3(0.0);
    float lowerCloudTrans = 1.0; // foreground lower cloud transmittance (veils in-cloud spider crawlers behind dark cloud bellies)
    if (isSky && (cloudGlowStr > 0.001 || worldFlashStr > 0.001)) {
        const bool hasVol = (pc.flags & 4u) != 0u;
        const bool hasWeather = (pc.flags & 64u) != 0u;
        const vec3 camM = cb.cameraPosition.xyz * kMetresPerUnit;
        const float baseM = max(cb.cloudShape.x, 300.0);
        const float thickM = max(cb.cloudShape.y, 400.0);
        const float coverage = clamp(cb.cloudShape.z, 0.25, 0.98);
        const float baseAboveM = max(baseM - camM.z, 80.0);
        const float shapeTile = max(cb.cloudNoise.x, 1000.0);
        const float detailTile = max(cb.cloudNoise.y, 300.0);
        const float erosion = clamp(cb.cloudNoise.z, 0.15, 0.75);
        const float weatherTile = max(cb.cloudNoise.w, 5000.0);
        const vec3 windM = vec3(cb.cloudWind.xy, 0.0);
        const float detailDrift = cb.cloudWind.z;
        const float typeBias = cb.cloudWind.w;

        // Precompute per-event 3D discharge core positions tucked inside the lower-mid cloud layer
        // (behind/above hanging foreground cloud bellies so thick foreground clumps silhouette darkly!)
        vec3 evCoreM[4];
        vec3 evOrgDir[4];
        float evRadM[4];
        float evDrive[4];
        float evIsPlume[4];
        int activeCloudEvents = 0;
        for (int e = 0; e < eventCount; ++e) {
            evDrive[e] = 0.0;
            float cInt = cb.events[e].originRel.w;
            if (cInt <= 0.001) continue;
            vec3 org = cb.events[e].originRel.xyz;
            float orgLen = max(length(org), 1.0);
            vec3 orgDir = org / orgLen;
            evOrgDir[e] = orgDir;
            float cosAng = dot(D, orgDir);
            if (cosAng < -0.25) continue;

            float haze = cb.events[e].radii.w;
            float atten = 1.0 - haze * 0.30;
            float isPlume = step(1.5, cb.events[e].meta.z);
            float seed = cb.events[e].meta.w;
            // Place discharge core mid-layer inside the clouds (h ~ 0.38..0.56) so dense hanging foreground bellies
            // at h = 0.05..0.34 sit BETWEEN camera and core -> dramatic dark silhouetted cloud clumps with glowing rims!
            vec3 orgM = camM + org * kMetresPerUnit + windM;
            float coreAlt = baseM + thickM * mix(0.38, 0.56, hash11(seed * 1.73 + 0.5));
            evCoreM[e] = vec3(orgM.xy, coreAlt);
            // Wide physical 3D cloud illumination reach with smooth asymptotic decay (zero hard edges!)
            evRadM[e] = clamp(max(cb.events[e].radii.x, 12000.0) * kMetresPerUnit * 1.32, 2400.0, 9600.0);
            evDrive[e] = cInt * cloudGlowStr * atten;
            evIsPlume[e] = isPlume;
            activeCloudEvents++;
        }

        // Authentic dark-storm night lightning palette (matches real night-storm photography):
        // blazing white-violet backlit crevices -> rich dusty violet-lavender billows -> deep plum outer wisps
        const vec3 colCore  = mix(plasmaTint, vec3(1.0, 0.94, 1.0), 0.62);
        const vec3 colMid   = plasmaTint * vec3(0.82, 0.70, 0.98);
        const vec3 colOuter = plasmaTint * vec3(0.46, 0.36, 0.66);

        if (activeCloudEvents > 0 && hasVol && D.z > 0.015 && (!hasClouds || cloudOpacity > 0.015)) {
            const float tStartM = ShellDistance(D.z, baseAboveM);
            const float tEndM = ShellDistance(D.z, baseAboveM + thickM * 0.92);
            const float spanM = min(tEndM - tStartM, 3.8 * thickM + 7500.0);
            // 24 deterministic (unjittered!) smooth volumetric slices: ZERO screen-space IGN dot-matrix grid,
            // ZERO slice contour rings, and ~75 m step spacing through the cloud shell!
            const int kSteps = 24;
            const float stepM = max(spanM / float(kSteps), 14.0);

            float camTrans = 1.0;
            vec3 volLit = vec3(0.0);

            for (int i = 0; i < kSteps; ++i) {
                const float t = tStartM + (float(i) + 0.5) * stepM;
                const float alt = camM.z + t * D.z + t * t / (2.0 * kEarthRadius);
                const float h = (alt - baseM) / thickM;
                const vec3 pM = vec3(camM.xy + D.xy * t, alt) + windM;

                float detCrest = 0.0;
                const float dens = CloudDensityVol(pM, h, hasWeather, coverage, shapeTile, detailTile, erosion, weatherTile, typeBias, detailDrift, detCrest);
                if (dens > 0.001) {
                    // Strong foreground optical extinction so thick low hanging cloud clumps stay dramatically dark silhouettes
                    // while thin cloud edges and gaps let the blazing backlit interior blast through!
                    const float sigma = 0.0046 * dens;
                    const float stepTrans = exp(-sigma * stepM);
                    // Crisp silver-lining rim contrast: thin wisp borders & detail crests catch vivid light, thick bellies stay dark
                    const float wispRim = mix(1.60, 0.22, smoothstep(0.14, 0.74, dens));
                    const float crestPop = mix(0.60, 1.45, smoothstep(0.25, 0.85, detCrest));

                    vec3 stepRad = vec3(0.0);
                    for (int e = 0; e < eventCount; ++e) {
                        if (evDrive[e] <= 0.001) continue;
                        const vec3 toCore = evCoreM[e] - pM;
                        const float d3 = length(vec3(toCore.xy, toCore.z * 1.15));
                        const float rad = evRadM[e];
                        const float rCore = d3 / rad;

                        // Pure smooth asymptotic falloff (ZERO hard cutoff line, ZERO square boundary!)
                        const float distFall = (1.0 / (1.0 + rCore * rCore * 1.85)) * exp(-rCore * 0.62)
                                             + 0.22 * exp(-rCore * 0.42);
                        if (distFall < 0.002) continue;

                        // 2-tap in-cloud optical depth toward discharge core + foreground belly self-shadowing
                        const vec3 q1 = mix(pM, evCoreM[e], 0.26);
                        const vec3 q2 = mix(pM, evCoreM[e], 0.62);
                        const float occ1 = textureLod(sampler3D(t_cloudShape, WRAP_S), q1 / shapeTile, 0.0).r;
                        const float occ2 = textureLod(sampler3D(t_cloudShape, WRAP_S), q2 / shapeTile, 0.0).r;
                        // Thick cloud bellies BELOW the core self-shadow strongly on their camera-facing underside -> dark foreground clumps!
                        const float bellyShade = (1.0 - smoothstep(0.04, 0.38, h)) * dens * 2.45;
                        const float tauL = (occ1 * 0.58 + occ2 * 0.42) * min(d3 * 0.0020, 5.8) + bellyShade;

                        // High-contrast backlit scattering: crisp white crevices + rich violet billows + dark foreground silhouettes
                        const float directScat = exp(-tauL * 3.3);
                        const float multiScat  = 0.30 * exp(-tauL * 0.72);
                        const float cosDir = clamp(dot(D, evOrgDir[e]), 0.0, 1.0);
                        const float fwdBoost = 0.62 + 0.68 * pow(cosDir, 2.8);

                        const vec3 midCol = mix(colMid, colOuter, smoothstep(0.45, 2.0, rCore));
                        const vec3 evCol = (colCore * (directScat * 1.85) + midCol * (multiScat * 0.92))
                                         * (distFall * wispRim * crestPop * fwdBoost * mix(1.0, 1.08, evIsPlume[e]));
                        stepRad += evCol * evDrive[e];
                    }

                    volLit += camTrans * (1.0 - stepTrans) * stepRad * 2.25;
                    camTrans *= stepTrans;
                    if (camTrans < 0.015) {
                        if (i <= 7) lowerCloudTrans = camTrans;
                        break;
                    }
                }
                if (i == 7) lowerCloudTrans = camTrans;
            }

            // Filmic-friendly HDR rolloff preserves rich cloud contrast & dark foreground silhouettes inside the core (no flat whiteout!)
            volLit = volLit / (vec3(1.0) + volLit * 0.52);

            // Strictly mask volumetric illumination to real VolumetricClouds occupancy (clear starry gaps stay pitch dark!)
            const float realCloudGate = hasClouds ? smoothstep(0.015, 0.28, cloudOpacity) : 1.0;
            const float horizonSoft = smoothstep(0.015, 0.085, D.z);
            cloudAdd += volLit * (realCloudGate * horizonSoft);
        }

        // Subtle, strictly localized atmospheric scatter around the bolt exit & return stroke (NO smooth UFO oval!)
        for (int e = 0; e < eventCount; ++e) {
            const float cInt = cb.events[e].originRel.w;
            if (cInt <= 0.001) continue;
            const vec3 org = cb.events[e].originRel.xyz;
            const float orgLen = max(length(org), 1.0);
            const vec3 orgDir = org / orgLen;
            const float cosAng = dot(D, orgDir);
            const float haze = cb.events[e].radii.w;
            const float isPlume = step(1.5, cb.events[e].meta.z);

            // Tight backlit plasma breakthrough veiled by foreground cloud bellies (only where crevices open!)
            if (cosAng > 0.92 && isPlume < 0.5) {
                const float ang = acos(clamp(cosAng, -1.0, 1.0));
                const float tightExit = exp(-ang * ang / 0.00038) * lowerCloudTrans;
                const float cGate = hasClouds ? smoothstep(0.04, 0.35, cloudOpacity) : 0.7;
                cloudAdd += colCore * (tightExit * cInt * cloudGlowStr * cGate * (1.0 - haze * 0.35) * 0.38);
            }

            // Subtle directional return-stroke sky-dome atmospheric bounce (preserves deep dark night sky contrast!)
            const float strokeDrive = max(cb.events[e].params.x, cInt * 0.18);
            const float skyDistAtten = mix(1.0, 0.20, haze);
            const float skyFlashDrive = strokeDrive * skyDistAtten * worldFlashStr * mix(1.0, 0.30, isPlume);
            if (skyFlashDrive > 0.01) {
                const vec3 midSrc = (isPlume > 0.5) ? org : mix(org, cb.events[e].targetRel.xyz, 0.35);
                const vec3 midDir = normalize(midSrc);
                const float cosMid = clamp(dot(D, midDir), -1.0, 1.0);
                const float dirSweep = pow(max(0.0, cosMid), 2.8);
                const float elevSoft = 0.25 + 0.75 * smoothstep(-0.01, 0.10, D.z);
                const float clearShare = hasClouds ? (1.0 - smoothstep(0.08, 0.55, cloudOpacity)) : 0.4;
                const vec3 atmTint = mix(vec3(0.30, 0.38, 0.72), colMid, 0.50);
                skySweepAdd += atmTint * (skyFlashDrive * dirSweep * elevSoft * (0.032 + 0.065 * clearShare));
            }
        }
        cloudAdd += skySweepAdd / (vec3(1.0) + skySweepAdd * 1.4);
    }

    // 2) 3D Fractal + GPU Micro-Crackled Lightning Bolts (ground strikes + in-cloud spider crawlers)
    vec3 boltAdd = vec3(0.0);
    if (boltBright > 0.001) {
        for (int e = 0; e < eventCount; ++e) {
            float trunkI = cb.events[e].params.x;
            float branchI = cb.events[e].params.y;
            if (trunkI <= 0.001 && branchI <= 0.001) continue;

            int segStart = int(cb.events[e].meta.x + 0.5);
            int segCount = int(cb.events[e].meta.y + 0.5);
            if (segCount <= 0) continue;

            vec3 orgRel = cb.events[e].originRel.xyz;
            vec3 tgtRel = cb.events[e].targetRel.xyz;
            vec3 midPt = 0.5 * (orgRel + tgtRel);
            float midLen = max(length(midPt), 1.0);
            float orgLen = max(length(orgRel), 1.0);
            float spanAng = max(
                (length(orgRel - tgtRel) * 0.78) / midLen + 0.16,
                (max(cb.events[e].radii.x, 12000.0) * 1.20) / orgLen + 0.22
            );
            float angToMid = min(acos(clamp(dot(D, midPt / midLen), -1.0, 1.0)),
                                 acos(clamp(dot(D, orgRel / orgLen), -1.0, 1.0)));
            if (angToMid > spanAng) continue;

            float leaderP = cb.events[e].params.z;
            float boltScale = cb.events[e].radii.z * thicknessMul;
            float haze = cb.events[e].radii.w;
            float seed = cb.events[e].meta.w;

            float bestCore = 0.0;
            float coronaSum = 0.0;
            float wideGlow = 0.0;

            for (int s = 0; s < segCount; ++s) {
                int idx = segStart + s;
                if (idx >= 160) break;
                vec4 aRel = cb.segments[idx].aRel;
                vec4 bRel = cb.segments[idx].bRel;

                bool isCrawler = bRel.w >= 15.0;
                bool isBranch = bRel.w >= 5.0;
                float tOrder = isCrawler ? (bRel.w - 20.0) : (isBranch ? (bRel.w - 10.0) : bRel.w);
                float segInt = isCrawler ? max(branchI, cb.events[e].originRel.w * 0.58) : (isBranch ? branchI : trunkI);
                if (segInt <= 0.001) continue;

                if (tOrder > leaderP + 0.07) continue;
                float leaderGate = 1.0 - smoothstep(leaderP - 0.02, leaderP + 0.06, tOrder);
                float tipBoost = (leaderP < 0.98 && !isBranch) ? (1.0 + 0.85 * exp(-abs(tOrder - leaderP) * 28.0)) : 1.0;

                vec3 segPt;
                vec3 res = RaySegmentCrackle(D, aRel.xyz, bRel.xyz, seed, float(s), segPt);
                float ang = res.x;
                float rayDist = res.y;
                float segU = res.z;
                if (rayDist <= 0.0 || ang > 0.15) continue;

                // Softly feather the top 10% of the trunk so it emerges organically from INSIDE the glowing volumetric cloud belly
                float approxT = max(0.0, tOrder - (1.0 - segU) * 0.0625);
                float cloudEmerge = isBranch ? 1.0 : smoothstep(0.0, 0.10, approxT);
                // In-cloud spider crawlers weave behind dark silhouetted foreground cloud bellies and peek crisply through crevices!
                float inCloudSoften = 1.0;
                if (isCrawler) {
                    const float cVis = hasClouds ? smoothstep(0.03, 0.30, cloudOpacity) : 0.85;
                    inCloudSoften = mix(0.14, 1.0, lowerCloudTrans) * cVis;
                } else if (isSky && hasClouds && approxT < 0.22) {
                    inCloudSoften = mix(1.0, mix(0.45, 1.0, lowerCloudTrans), 1.0 - smoothstep(0.04, 0.22, approxT));
                }

                float boltViewZ = dot(segPt, camFwdW);
                float vis = 1.0;
                if (!isSky) {
                    // Strict depth occlusion against mountains, hills, and buildings (no farZ pull-forward clamp!)
                    float margin = max(depth * 0.008, 90.0);
                    vis = 1.0 - smoothstep(depth - margin, depth, boltViewZ);
                }

                float baseW = mix(0.00046, 0.00118, 1.0 - haze) * aRel.w * boltScale;
                float coreW = max(baseW, pixelAng * (isCrawler ? 0.55 : (isBranch ? 0.65 : 0.88)));

                float rCore = ang / coreW;
                float core = exp(-rCore * rCore * 1.65) * segInt * leaderGate * tipBoost * vis * cloudEmerge * inCloudSoften * (isCrawler ? 1.15 : 1.0);

                float rCor = ang / (coreW * (isCrawler ? 3.2 : 4.2));
                float cor = (1.0 / (1.0 + rCor * rCor * 1.45)) * (isCrawler ? 0.34 : 0.42) * segInt * leaderGate * vis * mix(0.5, 1.0, cloudEmerge) * (isCrawler ? inCloudSoften : 1.0);

                float rWide = ang / (coreW * 22.0);
                // Strictly respect terrain occlusion (0.0 behind mountains — never bleed ghost trails through solid hills!)
                float wGlow = exp(-rWide * 1.65) * 0.068 * segInt * leaderGate * vis * (isCrawler ? 0.15 * inCloudSoften : (isBranch ? 0.32 : 1.0));

                bestCore = max(bestCore, core);
                coronaSum += cor;
                wideGlow += wGlow;
            }

            coronaSum = min(coronaSum, 1.55);
            wideGlow = min(wideGlow, 0.78);

            float hazeCoreAtten = mix(1.0, 0.44, haze);
            float hazeGlowAtten = mix(1.0, 0.60, haze);
            vec3 evCol = coreWhite * (bestCore * 14.0 * hazeCoreAtten)
                       + coronaTint * (coronaSum * 3.1 * hazeGlowAtten + wideGlow * 1.20 * hazeGlowAtten);
            boltAdd += evCol * boltBright;
        }
    }

    vec3 outLin = linScene + cloudAdd + boltAdd;
    o_color = vec4(delinearize(max(outLin, vec3(0.0))), sceneColor.a);
    return;
    }

    // =========================================================================
    // PASS 2 (Step 38.5 — AFTER Shadows, AO, Puddles/Wetness, Traced Reflections, VolumetricFog; BEFORE Bloom):
    //   1) Full hemispheric sky-dome bounce light on the entire world in lockstep with the lit sky
    //   2) Directional strike key light + localized RDR2 ground illumination pool
    //   3) Wet/puddle/glossy Fresnel specular reflection of the lit sky dome + elongated bolt reflection streak
    //   4) Luminous periwinkle-blue atmospheric aerial haze wrapping distant hills/trees/structures
    //   5) Authentic HDR post-flash camera/eye auto-exposure dip (blackens dark sky & unlit world for ~0.25s
    //      while preserving bright lights, traced reflections bouncing on wet surfaces, moonlight highlights,
    //      and the thin fading lightning bolt filament!)
    // =========================================================================
    vec3 worldAdd = vec3(0.0);
    if (!isSky && eventCount > 0 && (groundPoolStr > 0.001 || worldFlashStr > 0.001)) {
        vec3 P_w = eyeRay * depth;
        vec3 nView = textureLod(sampler2D(t_normals, POINT_S), ruv, 0.0).xyz * 2.0 - 1.0;
        vec3 nW = nView * mat3(cb.viewTransform);
        float nWLen2 = dot(nW, nW);
        vec3 N_w = nWLen2 > 1.0e-8 ? (nW * inversesqrt(nWLen2)) : vec3(0.0, 0.0, 1.0);

        vec3 surfAlb = vec3(0.24, 0.24, 0.20);
        if (hasAlbedo) {
            vec4 alb4 = textureLod(sampler2D(t_albedo, POINT_S), ruv, 0.0);
            if (alb4.a > 0.5) {
                surfAlb = clamp(alb4.rgb, vec3(0.03), vec3(0.82));
            }
            else {
                float scMax = max(linScene.r, max(linScene.g, linScene.b));
                vec3 scHue = scMax > 1.0e-4 ? (linScene / scMax) : vec3(0.95, 0.98, 0.88);
                surfAlb = mix(vec3(0.24, 0.24, 0.20), scHue * 0.34, smoothstep(0.003, 0.04, scMax));
            }
        }
        else {
            float scMax = max(linScene.r, max(linScene.g, linScene.b));
            vec3 scHue = scMax > 1.0e-4 ? (linScene / scMax) : vec3(0.95, 0.98, 0.88);
            surfAlb = mix(vec3(0.24, 0.24, 0.20), scHue * 0.34, smoothstep(0.003, 0.04, scMax));
        }

        // Decode true per-pixel surface class, PBR roughness, metalness, water plane, and real standing puddles:
        // Never blanket rough dirt/sand/grass terrain with fake wet gloss — only real water, real standing puddles
        // (from DeferredWetness::FilmTexture), smooth wet PBR concrete/asphalt roads, and smooth metal reflect crisply!
        const bool hasWetFilm = (pc.flags & 32u) != 0u;
        float matRough = 0.88;
        float matMetal = 0.0;
        bool isLand = false;
        bool isMatteOrganic = false;
        if (hasMaterial) {
            vec4 matSample = textureLod(sampler2D(t_clouds, POINT_S), ruv, 0.0);
            if (matSample.r > 0.5) {
                float c = floor(matSample.r + 0.01);
                float specBit = (c >= 15.5) ? 1.0 : 0.0;
                float model = c - 16.0 * specBit;
                isLand = abs(model - 4.0) < 0.5;
                isMatteOrganic = (abs(model - 3.0) < 0.5) || (model > 4.5 && model < 10.5); // cloth, plants, skin, grass, hair, eyes, unlit
                if (isLand || isMatteOrganic) {
                    matRough = 0.92;
                    matMetal = 0.0;
                } else {
                    matMetal = clamp(fract(matSample.r) / 0.49, 0.0, 1.0);
                    float decodedRough = 0.85;
                    if (matSample.b >= 0.0 && matSample.b <= 1.05) {
                        decodedRough = clamp(matSample.b, 0.04, 1.0);
                    } else if (matSample.b <= -1.9 && matSample.b >= -3.1) {
                        decodedRough = clamp(-2.0 - matSample.b, 0.04, 1.0);
                    }
                    // Non-specular, non-metal diffuse solids remain matte; PBR roads/concrete/painted/metal keep real roughness
                    matRough = (specBit > 0.5 || matMetal > 0.02) ? decodedRough : max(decodedRough, 0.78);
                }
            }
        }

        // Detect actual water planes via world Z vs TESR_WaterSettings.x
        float waterZ = cb.cameraData.z;
        bool isWaterPlane = (waterZ > -1.0e8) && (N_w.z > 0.75) && (abs(cb.cameraPosition.z + P_w.z - waterZ) < max(4.0, depth * 0.003));

        // Sample real per-pixel wetness & standing puddles from DeferredWetness::FilmTexture (slot 7)
        float filmGloss = 0.0;
        float filmRough = 1.0;
        float standingPuddle = 0.0;
        if (hasWetFilm) {
            vec4 wf = textureLod(sampler2D(t_wetFilm, POINT_S), ruv, 0.0);
            if (wf.g > 0.001) {
                filmGloss = clamp(fract(wf.r) / 0.99, 0.0, 1.0);
                filmRough = clamp(wf.g, 0.015, 1.0);
                // Standing water puddles have flattened low roughness (~0.02..0.10); damp dirt stays rough
                standingPuddle = (1.0 - smoothstep(0.03, 0.14, filmRough)) * filmGloss;
            }
        }

        float rainWet = clamp(cb.cameraData.w, 0.0, 1.0);
        float worldMask = smoothstep(28.0, 95.0, depth);
        float effRough = matRough;
        if (isWaterPlane) {
            effRough = 0.025;
        } else if (isLand || isMatteOrganic) {
            // Rough dirt/sand/grass terrain stays matte even in rain; ONLY genuine standing puddles reflect!
            float dampDirtRough = mix(0.92, 0.78, filmGloss * 0.55);
            effRough = mix(dampDirtRough, min(filmRough, 0.08), standingPuddle * worldMask);
        } else {
            // PBR concrete/asphalt roads, structures, vehicles, metal: scale wetness smoothing by underlying PBR smoothness
            float pbrSmoothBias = 1.0 - smoothstep(0.20, 0.86, matRough);
            float wetDrive = hasWetFilm ? filmGloss : (rainWet * smoothstep(0.35, 0.90, N_w.z) * worldMask);
            float dampTarget = hasWetFilm ? max(filmRough, matRough * 0.48) : (matRough * 0.55);
            float dampRough = mix(matRough, min(matRough, dampTarget), wetDrive * pbrSmoothBias);
            effRough = mix(dampRough, min(filmRough, 0.08), standingPuddle * worldMask);
        }

        vec3 skyLightCol = mix(vec3(0.52, 0.66, 1.0), mix(plasmaTint, vec3(0.90, 0.94, 1.0), 0.35), 0.45);
        vec3 groundLightCol = mix(vec3(0.76, 0.85, 1.0), plasmaTint, 0.42);
        float distFade = 1.0 - smoothstep(farZ * 0.72, farZ * 0.995, depth) * 0.25;

        vec3 R_w = reflect(D, N_w);
        float NdotV = saturate(dot(N_w, -D));
        float fresnel = mix(0.03, 1.0, pow(1.0 - NdotV, 4.2));
        float smoothness = saturate(1.0 - effRough);
        // Physical GGX-like smoothness rolloff: ~0.004 on rough dirt (0.78), ~0.34 on wet PBR concrete/asphalt (0.26), ~0.93 on puddles/water (0.02)
        float specPower = pow(smoothness, 3.6);
        // Elongated bolt reflection streak strictly gated to smooth surfaces (puddles, water, smooth wet PBR concrete/asphalt, metal)
        float streakMask = 1.0 - smoothstep(0.04, 0.45, effRough);
        float reflUp = smoothstep(-0.08, 0.14, R_w.z);
        float hemiUp = 0.22 + 0.78 * saturate(N_w.z * 0.85 + 0.15);

        float skyDomeRaw = 0.0;
        vec3 directSum = vec3(0.0);
        vec3 boltReflSum = vec3(0.0);
        float aerialDirSum = 0.0;

        for (int e = 0; e < eventCount; ++e) {
            float poolI = cb.events[e].targetRel.w;
            float flashI = cb.events[e].params.w;
            float trunkI = cb.events[e].params.x;
            float cInt = cb.events[e].originRel.w;
            if (poolI <= 0.001 && flashI <= 0.001 && trunkI <= 0.001 && cInt <= 0.001) continue;

            vec3 targetRel = cb.events[e].targetRel.xyz;
            vec3 originRel = cb.events[e].originRel.xyz;
            float poolRad = max(cb.events[e].radii.y, 12000.0);
            float haze = cb.events[e].radii.w;
            float isPlume = step(1.5, cb.events[e].meta.z);

            // Match Pass 1's exact sky-dome flash energy so the world ALWAYS reacts proportionally to the lit sky!
            float strokeDrive = max(trunkI, cInt * 0.38);
            float skyDistAtten = mix(1.0, 0.26, haze);
            float skyFlashDrive = strokeDrive * skyDistAtten * worldFlashStr * mix(1.0, 0.52, isPlume);
            skyDomeRaw += skyFlashDrive;

            vec3 midCol = mix(targetRel, originRel, 0.45);
            vec3 midDir = normalize(midCol);
            float dirToward = 0.25 + 0.75 * pow(0.5 + 0.5 * clamp(dot(D, midDir), -1.0, 1.0), 1.4);
            aerialDirSum += skyFlashDrive * dirToward;

            // (a) Localized RDR2 ground illumination pool right under the strike / cloud plume
            float poolTerm = 0.0;
            if (poolI > 0.001 && groundPoolStr > 0.001) {
                float dXY = length(P_w.xy - targetRel.xy);
                float rPool = dXY / poolRad;
                if (rPool < 2.5) {
                    vec3 toLight = normalize(vec3(targetRel.x, targetRel.y, targetRel.z + poolRad * 0.65) - P_w);
                    float ndl = 0.30 + 0.70 * saturate(dot(N_w, toLight));
                    float falloff = exp(-rPool * rPool * 2.1) * (1.0 - smoothstep(1.75, 2.5, rPool));
                    poolTerm = poolI * groundPoolStr * falloff * ndl * 1.95;
                }
            }

            // (b) Directional strike key light across surfaces facing the bolt/cloud source
            float dirKey = 0.0;
            if (skyFlashDrive > 0.005) {
                vec3 toBolt = normalize(midCol - P_w);
                float facing = pow(saturate(dot(N_w, toBolt)), 1.25);
                dirKey = (skyFlashDrive * 0.68 + flashI * worldFlashStr * 0.55) * (0.10 + 0.90 * facing) * hemiUp;
            }
            directSum += surfAlb * groundLightCol * ((poolTerm + dirKey) * distFade);

            // (c) Elongated glossy specular reflection streak of the vertical lightning bolt strictly on smooth surfaces (puddles, water, wet PBR roads, metal)
            if (isPlume < 0.5 && trunkI > 0.01 && streakMask > 0.005 && reflUp > 0.01) {
                vec3 bDirH = normalize(vec3(midCol.x, midCol.y, 0.0) + vec3(1.0e-5, 0.0, 0.0));
                vec3 rDirH = normalize(vec3(R_w.x, R_w.y, 0.0) + vec3(1.0e-5, 0.0, 0.0));
                float cosAz = clamp(dot(bDirH, rDirH), -1.0, 1.0);
                float azAng = acos(cosAz);
                float streakW = mix(0.012, 0.12, effRough * effRough);
                float streak = exp(-(azAng * azAng) / (streakW * streakW + 1.0e-5));
                float boltElevMax = clamp(normalize(originRel).z + 0.12, 0.15, 0.95);
                float elevMatch = smoothstep(-0.04, 0.04, R_w.z) * (1.0 - smoothstep(boltElevMax, boltElevMax + 0.22, R_w.z));
                float specAmp = streak * elevMatch * fresnel * streakMask * specPower * reflUp * trunkI * skyDistAtten * worldFlashStr;
                boltReflSum += mix(plasmaTint, vec3(1.0), 0.55) * (specAmp * 2.2);
            }
        }

        // Soft-compress sky-dome bounce energy identically to Pass 1 so Triple volleys stay rich and balanced
        float skyDomeComp = skyDomeRaw / (1.0 + skyDomeRaw * 1.15);
        float aerialComp  = aerialDirSum / (1.0 + aerialDirSum * 1.15);

        // (d) Hemispheric periwinkle blue-white sky-dome diffuse light (physical matte diffuse — never washes out like specular!)
        vec3 hemiDiffuse = surfAlb * skyLightCol * (skyDomeComp * hemiUp * 0.72 * distFade);

        // (e) Physically roughness-scaled Fresnel reflection of the illuminated blue-white sky dome
        vec3 F0 = mix(vec3(0.04), surfAlb, matMetal);
        vec3 specTint = mix(F0, vec3(1.0), fresnel);
        vec3 skySpecRefl = specTint * skyLightCol * (skyDomeComp * specPower * reflUp * 0.92);

        // (f) Luminous periwinkle-blue atmospheric aerial haze wrapping distant hills, trees, and structures during flash
        float aerialFog = (1.0 - exp(-depth / 24000.0)) * smoothstep(250.0, 2600.0, depth);
        vec3 aerialAdd = skyLightCol * (aerialComp * aerialFog * 0.34);

        worldAdd = hemiDiffuse + directSum + skySpecRefl + boltReflSum + aerialAdd;
    }

    vec3 outLin = linScene + worldAdd;

    // Authentic post-flash camera/eye auto-exposure dip (Image 2 -> Image 3 -> Image 4):
    // Runs AFTER Reflections, Puddles, VolumetricFog, and Bolts! Right after a blinding flash drops off,
    // exposure pulls dark sky & unlit world deep dark (~2.7 stops) for a few frames while bright lights,
    // traced reflections bouncing on wet surfaces, strong moonlight highlights, and the fading bolt filament
    // remain vividly visible — then smoothly recovers back to the normal colored world.
    if (postEyeDip > 0.002) {
        float scLuma = dot(max(outLin, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722));
        float brightKeep = smoothstep(0.030, 0.38, scLuma);
        float stops = postEyeDip * mix(2.90, 0.30, brightKeep);
        outLin *= exp2(-stops);
    }

    o_color = vec4(delinearize(max(outLin, vec3(0.0))), sceneColor.a);
}
