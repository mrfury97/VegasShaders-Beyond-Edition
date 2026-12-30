// UNOFFICIAL: Aurora Borealis V2 half-res 3D curved-shell volumetric curtain march (Vulkan pass -> TESR_AuroraBuffer).
// Fast Nimitz-style triangular curl-fold noise + razor-sharp vertical magnetic-field ray curtains + broad sweeping
// overhead ribbons + vivid linear HDR altitude spectral ramps (calibrated for Vegas Shaders night tonemapping).
#version 450
#extension GL_GOOGLE_include_directive : enable
#include "Common.glsl"

layout(set = 2, binding = 0, std140) uniform Constants {
    mat4 viewTransform;         // TESR_ViewTransform
    mat4 projectionTransform;   // TESR_ProjectionTransform
    vec4 params0;               // x: effectiveIntensity, y: curtainHeight, z: scale, w: timeSec
    vec4 params1;               // x: striation, y: ribbonMix, z: steps, w: frameIndex
    vec4 params2;               // x: bottomBoost, y: foldBoost, z: nightSeed, w: unused
    vec4 bottomColor;           // rgb: linear lower rim color, a: bottomBandWidth
    vec4 midColor;              // rgb: linear main core color, a: curtainSharpness
    vec4 topColor;              // rgb: linear upper veil color, a: ribbonSharpness
    vec4 renderScale;           // xy: scale, zw: 1/scale
    vec4 jitter;                // xy: auroraTexelSize, zw: taaJitterUV
    vec4 reciprocalResolution;  // xy: 1/w, 1/h, zw: w, h
    vec4 gameMultisample;       // TESR_GameMultisample
} cb;

layout(push_constant) uniform Push {
    uint pointIndex;            // 0: POINT, CLAMP
    uint linearIndex;           // 4: LINEAR, CLAMP
    uint pad0;                  // 8
    uint pad1;                  // 12
} pc;

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o_color;

const float kEarthRadiusKm = 6371.0;

vec3 toWorld(vec2 tex) {
    vec3 v = vec3(cb.viewTransform[0][2], cb.viewTransform[1][2], cb.viewTransform[2][2]);
    v += (1.0 / cb.projectionTransform[0][0] * (2.0 * tex.x - 1.0)) * vec3(cb.viewTransform[0][0], cb.viewTransform[1][0], cb.viewTransform[2][0]);
    v += (-1.0 / cb.projectionTransform[1][1] * (2.0 * tex.y - 1.0)) * vec3(cb.viewTransform[0][1], cb.viewTransform[1][1], cb.viewTransform[2][1]);
    return v;
}

float ShellDistKm(float dz, float altKm) {
    return kEarthRadiusKm * (-dz + sqrt(max(dz * dz + 2.0 * altKm / kEarthRadiusKm, 1.0e-6)));
}

float IgnNoise(vec2 px, float frame) {
    vec2 p = px + vec2(5.588238, 3.235) * fract(frame * 0.61803398875) * 64.0;
    return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

// Ultra-fast silky 2D triangular wave noise (Nimitz aurora basis: ~6x faster than hash FBM, produces organic curtain wisps)
float Tri(float x) { return abs(fract(x) - 0.5); }
vec2 Tri2(vec2 p) { return vec2(Tri(p.x) + Tri(p.y), Tri(p.y + Tri(p.x))); }

// 3-octave silky curl-warped aurora filament noise in [0, ~1.2]
// Drifts smoothly along the curtain tangent rather than rotating in place.
float AuroraTriNoise(vec2 p, float tSec) {
    const mat2 m2 = mat2(0.95534, 0.29552, -0.29552, 0.95534);
    float z = 1.65;
    float rz = 0.0;
    vec2 bp = p;
    float ang = tSec * 0.12;
    mat2 rot = mat2(cos(ang), -sin(ang), sin(ang), cos(ang));
    for (int i = 0; i < 3; ++i) {
        vec2 dg = rot * (Tri2(bp * 1.85 + vec2(tSec * 0.04, -tSec * 0.03)) * 0.72);
        p -= dg / z;
        bp *= 1.32;
        z *= 0.45;
        p *= 1.21 + (rz - 1.0) * 0.02;
        rz += Tri(p.x + Tri(p.y)) * z;
        p = m2 * p;
    }
    return clamp(1.0 / (rz * 22.0 + 0.35), 0.0, 2.2);
}

// Smooth cheap 2-wave value field for large-scale ribbon folding & envelope
float SoftWave2(vec2 p) {
    return 0.5 + 0.28 * sin(p.x * 1.15 + sin(p.y * 0.92)) + 0.22 * cos(p.y * 1.37 - sin(p.x * 1.08 + 1.2));
}

void main() {
    float intensity = cb.params0.x;
    if (intensity <= 1.0e-4) {
        o_color = vec4(0.0);
        return;
    }

    vec3 dir = safeNormalize3(toWorld(uv + cb.jitter.zw));
    if (dir.z <= 0.005) {
        o_color = vec4(0.0);
        return;
    }

    float curtainHeight = max(cb.params0.y, 0.35);
    float scale         = max(cb.params0.z, 0.25);
    float tSec          = cb.params0.w;
    float striation     = saturate(cb.params1.x);
    float ribbonMix     = saturate(cb.params1.y);
    int   steps         = clamp(int(cb.params1.z + 0.5), 10, 36);
    float frameIdx      = cb.params1.w;
    float bottomBoost   = cb.params2.x;
    float foldBoost     = cb.params2.y;
    float nightSeed     = cb.params2.z;

    // Curved-earth shell: 100 km base -> 255 km top
    float botAltKm = 100.0;
    float topAltKm = botAltKm + 155.0 * curtainHeight;
    float tStart   = ShellDistKm(dir.z, botAltKm);
    float tEnd     = ShellDistKm(dir.z, topAltKm);
    float span     = max(tEnd - tStart, 1.0);

    float jit = IgnNoise(gl_FragCoord.xy, frameIdx);
    float invSteps = 1.0 / float(steps);

    vec3 botCol = cb.bottomColor.rgb;
    vec3 midCol = cb.midColor.rgb;
    vec3 topCol = cb.topColor.rgb;
    float botWidth     = clamp(cb.bottomColor.a, 0.14, 0.45);
    float curtainSharp = max(cb.midColor.a, 2.0);
    float ribbonSharp  = max(cb.topColor.a, 1.4);

    // Three-timescale real-time Iceland aurora motion hierarchy (note: tSec advances at TunedClockRate = 2.0x real seconds):
    //   tMacro : stately billowing & unfurling of macro S-curves (~30-50s real time; stays gracefully anchored)
    //   tWave  : smooth transverse whip ripples gliding horizontally along each curtain spine
    //   tSurge : luminous geomagnetic wave packets racing along folds, brightening lower rims & igniting pillars
    //   tClimb : upward-climbing vertical ray shimmer (bright lower rim ignites first, vertical streak shoots upward)
    float tMacro = tSec * 0.018;
    float tWave  = tSec * 0.38;
    float tSurge = tSec * 0.52;
    float tClimb = tSec * 1.05;
    vec2 seedOff = vec2(nightSeed * 4.3, nightSeed * -3.1);

    // Paper-thin, sculptural 3D curtains so vertical ray streaks stay razor-sharp & dark starry sky frames the folds
    float sharp1 = clamp(curtainSharp * 2.85, 11.0, 22.0);
    float sharp2 = sharp1 + 3.0;
    float sharpB = clamp(ribbonSharp * 2.45, 8.0, 16.0);

    vec3 accum = vec3(0.0);
    float accumOpt = 0.0;
    float lastCurtain = 0.0;

    for (int i = 0; i < 36; ++i) {
        if (i >= steps) break;
        float frac = (float(i) + jit) * invSteps;
        // Concentrate steps toward the razor-sharp luminous lower curtain border
        float h = mix(frac, frac * frac, 0.38);
        float t = tStart + h * span;
        float dh = mix(1.0, 2.0 * frac, 0.38) * invSteps;

        // Horizontal 3D shell coordinate in normalized aurora units (invariant along vertical magnetic field lines)
        vec2 p = dir.xy * (t * 0.0020 * scale) + seedOff;

        // Stately macro S-curve domain warp
        vec2 warp = vec2(
            sin(p.y * 0.52 + tMacro + cos(p.x * 0.42 - tMacro * 0.68)),
            cos(p.x * 0.48 - tMacro * 0.62 + sin(p.y * 0.46 + tMacro * 0.52))
        );
        vec2 pw = p + warp * 0.96;

        // ---- Curtain 1: Primary bright folded dancing curtain ----
        // Evaluated independently (zero hard-switch seams!)
        float s1 = pw.x * 1.32 - pw.y * 0.34;
        float u1 = pw.y * 1.32 + pw.x * 0.34;
        float fold1 = 1.48 * sin(s1 * 0.52 + tMacro * 1.0)
                    + 0.58 * cos(s1 * 1.02 - tMacro * 0.72)
                    + 0.22 * sin(s1 * 2.15 - tWave * 0.90 + 0.65 * sin(s1 * 0.80 + tMacro * 0.85));
        float w1 = sin(u1 + fold1);
        float r1 = pow(saturate(1.0 - abs(w1)), sharp1);

        float d1 = 0.0;
        float surge1 = 0.0;
        if (r1 > 0.006) {
            // Traveling geomagnetic energy wave packets gliding sideways along Curtain 1
            float pkt1A = 0.5 + 0.5 * sin(s1 * 0.92 - tSurge * 0.88 + 0.85 * sin(s1 * 0.40 + tMacro * 1.2));
            float pkt1B = 0.5 + 0.5 * sin(s1 * 1.65 - tSurge * 1.32 - 0.65 * cos(s1 * 0.54 - tMacro));
            surge1 = pow(saturate(pkt1A * (0.38 + 0.62 * pkt1B)), 1.60);

            float env1 = smoothstep(0.14, 0.72, SoftWave2(p * 0.38 + vec2(tMacro * 0.40, 1.8 - tMacro * 0.22)));

            // High-definition 3D vertical ray pillars along s1 with upward-climbing phase lag (- h * 2.8)
            float climb1 = tClimb * 0.68 - h * 2.80;
            float ray1Broad = 0.5 + 0.5 * sin(s1 * (12.0 + striation * 9.0) - tWave * 1.15 + sin(s1 * 3.8 + tMacro * 1.8) * 1.35);
            float ray1Fine  = 0.5 + 0.5 * sin(s1 * (26.0 + striation * 18.0) - climb1 + sin(s1 * 7.2 - tWave * 0.60) * 1.10);
            float ray1Shape = pow(ray1Broad, 1.55 + surge1 * 1.35) * (0.28 + 0.72 * pow(ray1Fine, 1.20 + surge1 * 0.95));
            float rays1 = mix(1.0, (0.14 + 0.86 * ray1Shape) * (1.75 + surge1 * 1.65), striation);

            // High-energy surges penetrate deeper -> razor-bright curved lower crescent rim + tall climbing pillars
            float hEff1 = saturate(h + surge1 * 0.025);
            float hProf1 = smoothstep(0.0, 0.058, hEff1) * exp(-hEff1 * (2.20 - surge1 * 0.55)) * (1.0 - smoothstep(0.80, 1.0, hEff1));
            float eDist1 = (hEff1 - 0.070) * 15.5;
            float rim1 = 1.0 + (bottomBoost * 1.40 + surge1 * 2.10) * exp(-(eDist1 * eDist1));

            float silk1 = 0.68 + 0.46 * AuroraTriNoise(vec2(s1 * 0.62 - tWave * 0.14, u1 * 0.55 + tMacro * 0.20), tSec);
            d1 = r1 * (0.34 + 0.86 * env1) * rays1 * hProf1 * rim1 * silk1 * (0.82 + 0.75 * surge1);
        }

        // ---- Curtain 2: Crossing translucent secondary curtain (independent phase & opposite drift) ----
        float s2 = pw.y * 1.14 + pw.x * 0.78;
        float u2 = pw.x * 1.14 - pw.y * 0.78;
        float fold2 = 1.32 * sin(s2 * 0.58 - tMacro * 0.90 + 1.15)
                    + 0.52 * cos(s2 * 1.12 + tMacro * 0.65)
                    + 0.20 * sin(s2 * 2.28 + tWave * 0.78 - 0.55 * cos(s2 * 0.85 - tMacro * 0.75));
        float w2 = sin(u2 + fold2 + 1.55);
        float r2 = pow(saturate(1.0 - abs(w2)), sharp2) * 0.78;

        float d2 = 0.0;
        float surge2 = 0.0;
        if (r2 > 0.006) {
            float pkt2A = 0.5 + 0.5 * sin(s2 * 0.95 + tSurge * 0.76 + 0.80 * cos(s2 * 0.42 - tMacro * 1.1));
            float pkt2B = 0.5 + 0.5 * sin(s2 * 1.65 + tSurge * 1.18 + 0.60 * sin(s2 * 0.55 + tMacro * 0.9));
            surge2 = pow(saturate(pkt2A * (0.40 + 0.60 * pkt2B)), 1.60);

            float env2 = smoothstep(0.18, 0.76, SoftWave2(p * 0.44 + vec2(-tMacro * 0.35 + 2.7, -1.4)));

            float climb2 = -tClimb * 0.62 - h * 2.65;
            float ray2Broad = 0.5 + 0.5 * sin(s2 * (12.5 + striation * 9.0) + tWave * 0.96 + sin(s2 * 4.0 - tMacro * 1.5) * 1.30);
            float ray2Fine  = 0.5 + 0.5 * sin(s2 * (27.0 + striation * 18.0) - climb2 + cos(s2 * 7.5 + tWave * 0.55) * 1.05);
            float ray2Shape = pow(ray2Broad, 1.50 + surge2 * 1.25) * (0.30 + 0.70 * pow(ray2Fine, 1.15 + surge2 * 0.85));
            float rays2 = mix(1.0, (0.16 + 0.84 * ray2Shape) * (1.65 + surge2 * 1.40), striation);

            float hEff2 = saturate(h + surge2 * 0.020);
            float hProf2 = smoothstep(0.0, 0.068, hEff2) * exp(-hEff2 * (2.15 - surge2 * 0.45)) * (1.0 - smoothstep(0.78, 1.0, hEff2));
            float eDist2 = (hEff2 - 0.075) * 14.0;
            float rim2 = 1.0 + (bottomBoost * 1.15 + surge2 * 1.45) * exp(-(eDist2 * eDist2));

            float silk2 = 0.68 + 0.44 * AuroraTriNoise(vec2(s2 * 0.65 + tWave * 0.12, u2 * 0.55 - tMacro * 0.18), tSec * 0.95);
            d2 = r2 * (0.32 + 0.86 * env2) * rays2 * hProf2 * rim2 * silk2 * (0.78 + 0.65 * surge2);
        }

        float dCurtain = d1 + d2;
        float activeSurge = (d1 * surge1 + d2 * surge2) / max(dCurtain, 1.0e-4);

        // ---- Layer B: Drifting translucent sweeping ribbons & lower hanging vertical sheets ----
        vec2 pB = p * 0.58 + vec2(2.3, -1.7) + warp * 1.00;
        float sB = pB.x * 1.22 + pB.y * 0.66;
        float uB = pB.y * 1.22 - pB.x * 0.66;
        float bandFold = 1.72 * sin(sB * 0.58 - tMacro * 0.85)
                       + 0.68 * sin(sB * 1.10 + tMacro * 0.70)
                       + 0.18 * sin(sB * 2.00 + tWave * 0.55);
        float bw = sin(uB + bandFold);
        float bandWall = pow(saturate(1.0 - abs(bw)), sharpB);
        bandWall = smoothstep(0.08, 0.88, bandWall);

        float dRibbon = 0.0;
        float bandSurge = 0.0;
        if (bandWall > 0.01) {
            float bPkt = 0.5 + 0.5 * sin(sB * 1.00 + tSurge * 0.52 + 0.70 * cos(sB * 0.42 - tMacro));
            bandSurge = pow(bPkt, 1.50);
            float silkB = AuroraTriNoise(vec2(sB * 0.78 + tWave * 0.12, uB * 0.78 - tMacro * 0.16), tSec * 1.0);
            float envB = smoothstep(0.24, 0.76, SoftWave2(pB * 0.54 + vec2(4.1, -tMacro * 0.40)));
            float hB = saturate((h - 0.020) / 0.88);
            float hProfB = smoothstep(0.0, 0.10, hB) * exp(-hB * 1.85) * (1.0 - smoothstep(0.76, 1.0, hB));
            // Tall translucent hanging vertical streamers drifting beneath & alongside the main curtain
            float bandRay = mix(1.0, (0.28 + 0.92 * pow(0.5 + 0.5 * sin(sB * 16.5 + tWave * 0.82 - hB * 2.3), 1.65)), striation * 0.82);
            dRibbon = bandWall * (0.34 + 0.84 * silkB) * (0.26 + 0.90 * envB) * hProfB * bandRay * (0.72 + 0.50 * bandSurge);
        }

        float wCurt = 1.65 - 0.45 * ribbonMix;
        float wRibb = 0.25 + 0.82 * ribbonMix;
        float d = dCurtain * wCurt + dRibbon * wRibb;

        if (d > 1.0e-4) {
            // Altitude spectral color ramp: crisp lower rim -> vivid glowing core -> soft upper veil
            float wBot = smoothstep(botWidth, 0.025, h);
            float wTop = smoothstep(0.36, 0.88, h);
            vec3 col = mix(midCol, botCol, wBot);
            col = mix(col, topCol, wTop);

            // Sweeping overhead ribbons hold rich emerald/aqua core color cleanly
            float ribShare = (dRibbon * wRibb) / max(d, 1.0e-4);
            col = mix(col, mix(midCol, topCol, wTop * 0.55), ribShare * 0.35);

            // Localized incandescent pale-white core ONLY on narrow bright surge peaks & active lower crescent rim
            float surgeEnergy = mix(activeSurge, bandSurge, ribShare);
            float crest = smoothstep(0.72, 2.05, d + lastCurtain * 0.35 + surgeEnergy * 0.45) * foldBoost;
            vec3 hotCore = normalize(max(midCol, vec3(0.05))) * 0.50 + vec3(0.62, 0.82, 0.70);
            vec3 crestTint = mix(hotCore, vec3(0.96, 0.82, 1.0), wBot * 0.28);
            col = mix(col, crestTint, saturate(crest * 0.55 + surgeEnergy * wBot * 0.28));

            // Calibrated linear HDR emission gain (crisp sculptural rays + blazing surge cores, clean dark starry sky)
            float stepEmit = d * dh * 16.5;
            float trans = exp(-accumOpt * 0.36);
            accum += col * (stepEmit * trans);
            accumOpt += stepEmit * 0.42;
        }
        lastCurtain = d;
    }

    // Horizon extinction + overhead thickness balance (prevents zenith washout while keeping overhead curtains vivid)
    float horizonFade = smoothstep(0.006, 0.095, dir.z);
    float atmExtinct  = exp(-0.045 / max(dir.z, 0.08));
    float elevBalance = mix(1.05, 0.68, smoothstep(0.28, 0.82, dir.z));

    vec3 radiance = accum * (intensity * horizonFade * atmExtinct * elevBalance);
    // Smooth HDR knee: preserves bright glowing surge cores for bloom while keeping rich chroma under AgX/ACES
    radiance = radiance / (1.0 + radiance * 0.26);

    o_color = vec4(safeHdr3(radiance), saturate(accumOpt * horizonFade));
}
