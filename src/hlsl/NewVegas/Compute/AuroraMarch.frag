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
float AuroraTriNoise(vec2 p, float tSec) {
    const mat2 m2 = mat2(0.95534, 0.29552, -0.29552, 0.95534);
    float z = 1.65;
    float rz = 0.0;
    vec2 bp = p;
    for (int i = 0; i < 3; ++i) {
        vec2 dg = Tri2(bp * 1.85) * 0.75;
        dg = mat2(cos(tSec * 0.14), -sin(tSec * 0.14), sin(tSec * 0.14), cos(tSec * 0.14)) * dg;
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

    // Precompute slow time phases once per pixel
    float tSlow = tSec * 0.065;
    float tMed  = tSec * 0.14;
    float tRay  = tSec * 0.32;
    vec2 seedOff = vec2(nightSeed * 4.3, nightSeed * -3.1);

    // Precompute azimuth-aligned magnetic ray coordinate once per pixel so vertical rays stay razor-crisp!
    // Projecting along horizontal bearing gives coherent parallel vertical shafts rising toward zenith (Shots 1 & 3).
    vec2 azDir = dir.xy / max(length(dir.xy), 1.0e-4);
    float azAngle = atan(azDir.y, azDir.x);

    vec3 accum = vec3(0.0);
    float accumOpt = 0.0;
    float lastCurtain = 0.0;

    for (int i = 0; i < 36; ++i) {
        if (i >= steps) break;
        float frac = (float(i) + jit) * invSteps;
        // Concentrate steps gently toward the crisp luminous lower curtain rim
        float h = mix(frac, frac * frac, 0.34);
        float t = tStart + h * span;
        float dh = mix(1.0, 2.0 * frac, 0.34) * invSteps;

        // Horizontal shell coordinate in normalized aurora units
        vec2 p = dir.xy * (t * 0.0020 * scale) + seedOff;

        // Large-scale organic S-curve domain warp (cheap 2-trig curl)
        vec2 warp = vec2(
            sin(p.y * 0.62 + tSlow + cos(p.x * 0.48 - tSlow * 0.7)),
            cos(p.x * 0.58 - tSlow * 0.6 + sin(p.y * 0.52 + tSlow * 0.5))
        );
        vec2 pw = p + warp * 1.05;

        // ---- Layer A: Tall crisp vertically-striated curtains (Shots 1 & 3) ----
        // Two crossing sinuous curtain spines with sharp thin walls so rays extrude vertically instead of blurring
        float fold1 = 1.65 * sin(pw.x * 0.85 + pw.y * 0.52 + tMed * 0.55) + 0.75 * cos(pw.y * 1.45 - tMed * 0.4);
        float w1 = sin(pw.y * 1.55 + pw.x * 0.38 + fold1);
        float w2 = sin(pw.x * 1.22 - pw.y * 0.88 + fold1 * 0.78 + 1.55);

        float r1 = pow(saturate(1.0 - abs(w1)), curtainSharp);
        float r2 = pow(saturate(1.0 - abs(w2)), curtainSharp + 1.2) * 0.82;
        float wall = max(r1, r2);

        // Only pay for silky filament detail & vertical ray striations where a curtain wall actually exists
        float dCurtain = 0.0;
        if (wall > 0.015) {
            float envA = smoothstep(0.18, 0.75, SoftWave2(p * 0.42 + vec2(tSlow * 0.4, 1.8)));
            // Crisp vertical ray striations: fine parallel shafts along curtain azimuth + shimmering TriNoise
            float rayPhase = azAngle * (24.0 + striation * 22.0) + fold1 * 2.8 + tRay * 0.45;
            float rayShafts = 0.5 + 0.5 * sin(rayPhase) * cos(rayPhase * 0.57 + sin(azAngle * 11.0 - tRay * 0.3));
            float rayFine   = 0.5 + 0.5 * sin(azAngle * (58.0 + striation * 36.0) + pw.x * 6.0 - tRay * 0.85);
            float rays = mix(1.0, (0.20 + 0.80 * pow(rayShafts, 1.6) * (0.45 + 0.55 * rayFine)) * 1.85, striation);

            // Razor-sharp bright lower edge -> graceful exponential upward fade
            float hProfA = smoothstep(0.0, 0.075, h) * exp(-h * 2.25) * (1.0 - smoothstep(0.78, 1.0, h));
            float eDist = (h - 0.085) * 11.5;
            float rimKick = 1.0 + bottomBoost * 1.45 * exp(-(eDist * eDist));

            // Extra silky micro-filament modulation
            float silk = 0.65 + 0.55 * AuroraTriNoise(pw * 0.85 + vec2(0.0, tMed * 0.25), tSec);
            dCurtain = wall * (0.35 + 0.85 * envA) * rays * hProfA * rimKick * silk;
        }

        // ---- Layer B: Broad sweeping sinuous overhead ribbons (Shots 2 & 3) ----
        // Crisp undulating S-curve arcs with clean dark starry sky between ribbons (Shot 2!)
        vec2 pB = p * 0.64 + vec2(2.3, -1.7) + warp * 1.15;
        float bandFold = 1.95 * sin(pB.x * 0.82 - pB.y * 0.68 - tMed * 0.42) + 0.78 * sin(pB.y * 1.42 + tSlow * 0.8);
        float bw = sin(pB.y * 1.48 - pB.x * 0.74 + bandFold);
        float bandWall = pow(saturate(1.0 - abs(bw)), ribbonSharp);
        // Sculpt cleaner ribbon edges so bright glowing bands contrast dramatically against dark starry sky
        bandWall = smoothstep(0.06, 0.82, bandWall);

        float dRibbon = 0.0;
        if (bandWall > 0.01) {
            float silkB = AuroraTriNoise(pB * 1.25 + vec2(tSlow * 0.45, -tSlow * 0.30), tSec * 1.15);
            float envB = smoothstep(0.26, 0.78, SoftWave2(pB * 0.58 + vec2(4.1, -tSlow * 0.35)));
            float hB = saturate((h - 0.05) / 0.85);
            float hProfB = smoothstep(0.0, 0.13, hB) * exp(-hB * 1.75) * (1.0 - smoothstep(0.74, 1.0, hB));
            // Subtle vertical streamers hanging beneath sweeping ribbon (Shot 2)
            float bandRay = mix(1.0, 0.58 + 0.62 * (0.5 + 0.5 * sin(azAngle * 30.0 + bandFold * 2.2 + tRay * 0.35)), striation * 0.55);
            dRibbon = bandWall * (0.38 + 0.92 * silkB) * (0.28 + 0.90 * envB) * hProfB * bandRay;
        }

        float wCurt = 1.30 - 0.45 * ribbonMix;
        float wRibb = 0.35 + 1.10 * ribbonMix;
        float d = dCurtain * wCurt + dRibbon * wRibb;

        if (d > 1.0e-4) {
            // Altitude spectral color ramp: crisp lower rim -> vivid glowing core -> soft upper veil
            float wBot = smoothstep(botWidth, 0.025, h);
            float wTop = smoothstep(0.38, 0.90, h);
            vec3 col = mix(midCol, botCol, wBot);
            col = mix(col, topCol, wTop);

            // Sweeping overhead ribbons hold rich emerald/aqua core color cleanly
            float ribShare = (dRibbon * wRibb) / max(d, 1.0e-4);
            col = mix(col, mix(midCol, topCol, wTop * 0.55), ribShare * 0.38);

            // Luminous incandescent highlight on bright folded ridges & sharp curtain crests (Shots 1 & 2)
            float crest = smoothstep(0.42, 1.40, d + lastCurtain * 0.45) * foldBoost;
            vec3 crestTint = mix(vec3(0.68, 1.0, 0.94), vec3(0.95, 0.76, 1.0), wBot * 0.45);
            col = mix(col, crestTint, crest * 0.52);

            // Calibrated linear HDR emission gain (vivid glow + bloom on crests while keeping dark starry sky crisp)
            float stepEmit = d * dh * 12.0;
            float trans = exp(-accumOpt * 0.28);
            accum += col * (stepEmit * trans);
            accumOpt += stepEmit * 0.35;
        }
        lastCurtain = d;
    }

    // Horizon extinction: smooth fade right down to mountain skylines (Shots 1 & 3) without harsh line
    float horizonFade = smoothstep(0.006, 0.095, dir.z);
    float atmExtinct  = exp(-0.045 / max(dir.z, 0.08));
    // Gentle balance so high overhead ribbons (Shot 2) stay equally vivid alongside horizon curtains (Shot 1 & 3)
    float elevBoost   = mix(0.88, 1.38, smoothstep(0.18, 0.68, dir.z));

    vec3 radiance = accum * (intensity * horizonFade * atmExtinct * elevBoost);
    // Smooth HDR knee: preserves bright glowing cores for bloom while keeping rich chroma under AgX/ACES
    radiance = radiance / (1.0 + radiance * 0.20);

    o_color = vec4(safeHdr3(radiance), saturate(accumOpt * horizonFade));
}
