// UNOFFICIAL 2026-10-29 shared RT denoiser (core\RtDenoise.h), RGB mode, pass 2 (run 3 times): the edge-stopping a-trous of
// RtDenoiseAtrous.frag on rgb, the value weight from the luma's temporal variance. In / out: A = (rgb, history length),
// B = (luma second moment, view depth, 0, 0); the last iteration writes the caller's target (rgb in A's place, B to a scratch).
// Compile: glslangValidator -V --target-env vulkan1.1 -o RtDenoiseAtrousRgb.spv RtDenoiseAtrousRgb.frag
#version 450
#extension GL_GOOGLE_include_directive : enable
#include "Common.glsl"

layout(set = 1, binding = 0) uniform texture2D t_a;
layout(set = 1, binding = 1) uniform texture2D t_normals;
layout(set = 1, binding = 2) uniform texture2D t_b;
// (2026-11-07) Settings.Guide: the game's own lit frame (as stored in the scene: x^(1/2.2)) and the first surface's colour (linear); their
// ratio is the game's shading (normal maps, cracks, creases), and a tap whose shading differs from this pixel's is weighed down, so the
// smoothing stops at the edges the game's picture shows instead of only where the smooth normals or the depth change (stand-ins when off)
layout(set = 1, binding = 3) uniform texture2D t_guideFrame;
layout(set = 1, binding = 4) uniform texture2D t_guideAlbedo;
// (2026-11-07 ptaaa-denoiser) specular mode (pc.specular 1, Settings.Specular: the path tracer's specular signal): no guide; t_guideFrame
// is the roughness image (.g). A reflection on a smooth surface is sharp: the taps around a pixel weigh smoothstep(0.05, 0.4, roughness)
// (a mirror is left as the temporal pass made it), only taps of a like roughness count and the normal test is 8x stricter on smooth ones
// (NRD ReLAX's specular lobe weights, simplified)
// UNOFFICIAL 2026-11-09 (pt-mirrors) specular bit 2 (PTDenoiseMirrorSurface): t_guideAlbedo is the path tracer's raw specular image, whose
// alpha is the reflected hit distance, NEGATIVE where the reflected thing stands in for a smooth metal (RtPathTrace.comp gReflAlbedo: the
// reflected colour already divided out). Such a pixel is no longer left alone: its reflection is smoothed like a diffuse surface, over the
// marked taps of the same mirror (depth, the 8x stricter normal test: a curved mirror's taps see other directions) whose reflected hit lies
// at a like distance (the edges of the reflected things), with the usual brightness test. Bit 2 off: as before.

layout(push_constant) uniform Push {
    vec4 params;   // x step, y depth sigma, z normal power, w value sigma
    vec4 size;     // x 1 / width, y 1 / height, z >= 2: the mean's variance over up to z frames (Settings.MeanVariance), w 1: the 3 x 3 kernel
    uint samplerIndex;
    float guideSigma;   // (2026-11-07) Settings.GuideSigma: the relative shading difference that weighs a tap down by 1 / e (0 = no guide)
    uint specular;      // (2026-11-07 ptaaa-denoiser) bit 0: specular mode (above); bit 1: the symmetric brightness test (AntiFirefly, below); bit 4 (2026-11-16): Settings.Soft
    float historyFix;   // (2026-11-07 ptaaa-denoiser) Settings.HistoryFix: pixels with a history this short or shorter (frames; 0 off) are
                        // smoothed by geometry only, more the newer (NRD ReLAX's history fix): a newly seen pixel's one noisy path is not
                        // kept as a speckle by the brightness test (the trails behind a moving lamp or object)
} pc;

float GuideShade(vec2 at) {
    const vec3 f = pow(max(textureLod(sampler2D(t_guideFrame, NVR_SAMPLER(pc.samplerIndex)), at, 0.0).rgb, vec3(0.0)), vec3(2.2));
    const vec4 a = textureLod(sampler2D(t_guideAlbedo, NVR_SAMPLER(pc.samplerIndex)), at, 0.0);
    return a.a < 0.5 ? -1.0 : luma(f) / max(luma(a.rgb), 0.02);
}

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o_a;
layout(location = 1) out vec4 o_b;

const float kernel[3] = float[3](3.0 / 8.0, 1.0 / 4.0, 1.0 / 16.0);
const float kernel3[2] = float[2](1.0 / 2.0, 1.0 / 4.0);   // the 3 x 3 kernel (Settings.Kernel 3): 9 taps instead of 25

#define ATROUS_RGB_TAP(OX, OY, KW, DIST) { \
    const vec2 tapUv = clamp(uv + vec2(float(OX), float(OY)) * stepPx, lo, hi); \
    const vec4 tb = textureLod(sampler2D(t_b, NVR_SAMPLER(pc.samplerIndex)), tapUv, 0.0); \
    if (tb.g > 0.0) { \
        const float dz = abs(tb.g - z); \
        if (soft0) { \
            const float softW = clamp(1.0 - dz * invSoftZ, 0.0, 1.0); \
            const vec4 ta = textureLod(sampler2D(t_a, NVR_SAMPLER(pc.samplerIndex)), tapUv, 0.0); \
            const float w = (KW) * softW; \
            sum += ta.rgb * w; moment += tb.r * w; weights += w; \
        } else if (dz <= depthCut) { \
            float gt = -1.0; \
            bool ok = true; \
            if (useGuide && guideInB) { \
                gt = tb.b; \
                ok = (g0Valid == (gt >= 0.0)); \
            } \
            if (ok) { \
                const vec3 tn = safeNormalize3(textureLod(sampler2D(t_normals, NVR_SAMPLER(pc.samplerIndex)), tapUv, 0.0).xyz * 2.0 - 1.0); \
                const float nd = dot(n, tn); \
                if (nd > minCos) { \
                    if (useGuide && !guideInB) { \
                        gt = GuideShade(tapUv); \
                        ok = (g0Valid == (gt >= 0.0)); \
                    } \
                    if (ok) { \
                        float w = (KW) * exp2((-dz * LOG2E) / (depthScale * (DIST) + 1.0e-3)); \
                        if (effNormalPower > 0.0) w *= pow(max(nd, 0.0), effNormalPower); \
                        if (spec) { \
                            const float rt = textureLod(sampler2D(t_guideFrame, NVR_SAMPLER(pc.samplerIndex)), tapUv, 0.0).g; \
                            w *= specScale * exp2(-abs(rt - r0) * invRoughDenom * LOG2E); \
                            if (mirror) { \
                                const float ht = textureLod(sampler2D(t_guideAlbedo, NVR_SAMPLER(pc.samplerIndex)), tapUv, 0.0).a; \
                                w = !(ht < 0.0) ? 0.0 : (ht > -0.9 || h0 > -0.9) ? (ht > -0.9 && h0 > -0.9 ? w : 0.0) \
                                    : w * exp2((-abs(ht - h0) * LOG2E) / (mirrorScale * (DIST) + 2.0)); \
                            } \
                        } \
                        if (useGuide && g0Valid && gt >= 0.0) w *= exp2((-abs(gt - g0) * LOG2E) / (pc.guideSigma * 0.5 * (gt + g0) + 1.0e-4)); \
                        const vec4 ta = textureLod(sampler2D(t_a, NVR_SAMPLER(pc.samplerIndex)), tapUv, 0.0); \
                        const float lt = luma(ta.rgb); \
                        float invSigmaT = invValSigma; \
                        if (symmetric) { \
                            const float tapVar = max(tb.r - lt * lt, 0.0) / (useMeanOf ? clamp(ta.a, 1.0, pc.size.z) : 1.0); \
                            invSigmaT = 1.0 / (pc.params.w * 0.5 * (ownSigma + sqrt(tapVar + boost)) + 1.0e-3); \
                        } \
                        w *= mix(exp2(-abs(lt - l) * invSigmaT * LOG2E), 1.0, fresh); \
                        sum += ta.rgb * w; \
                        moment += tb.r * w; \
                        weights += w; \
                    } \
                } \
            } \
        } \
    } \
}

void main() {
    const vec2 rectMax = (pc.specular >> 6u) != 0u
        ? vec2(float((pc.specular >> 6u) & 0x1FFFu), float((pc.specular >> 19u) & 0x1FFFu)) * (1.0 / 8191.0)
        : vec2(1.0);
    if (uv.x >= rectMax.x || uv.y >= rectMax.y) { o_a = vec4(0.0); o_b = vec4(0.0); return; }
    const vec4 ca = textureLod(sampler2D(t_a, NVR_SAMPLER(pc.samplerIndex)), uv, 0.0);
    const vec4 cb = textureLod(sampler2D(t_b, NVR_SAMPLER(pc.samplerIndex)), uv, 0.0);
    const vec3 n = safeNormalize3(textureLod(sampler2D(t_normals, NVR_SAMPLER(pc.samplerIndex)), uv, 0.0).xyz * 2.0 - 1.0);
    const float z = cb.g;
    if (z <= 0.0) { o_a = ca; o_b = cb; return; }
    const float l = luma(ca.rgb);
    const float variance = max(cb.r - l * l, 0.0);
    const bool useMeanOf = pc.size.z > 1.5;
    const float meanOf = useMeanOf ? clamp(ca.a, 1.0, pc.size.z) : 1.0;
    const float valueSigma = pc.params.w * sqrt(variance / meanOf + (ca.a < 4.0 ? 0.05 : 0.0)) + 1.0e-3;
    const float rawSlope = max(abs(dFdx(z)), abs(dFdy(z)));
    const float zSlope = min(rawSlope, 0.05 * z) * pc.params.x + 1.0e-2 * z;
    const bool spec = (pc.specular & 1u) != 0u;
    const bool symmetric = (pc.specular & 2u) != 0u;
    const float boost = ca.a < 4.0 ? 0.05 : 0.0, ownVar = variance / meanOf;
    const bool guideInB = (pc.specular & 8u) != 0u;
    const bool useGuide = pc.guideSigma > 0.0 && !spec;
    const float g0 = useGuide ? (guideInB ? cb.b : GuideShade(uv)) : -1.0;
    const bool soft0 = (pc.specular & 16u) != 0u && useGuide && g0 < 0.0;
    const float r0 = spec ? textureLod(sampler2D(t_guideFrame, NVR_SAMPLER(pc.samplerIndex)), uv, 0.0).g : 1.0;
    const float spread = spec ? smoothstep(0.05, 0.4, r0) : 1.0;
    const float normalPower = spec ? pc.params.z * mix(8.0, 1.0, spread) : pc.params.z;
    const float h0 = spec && (pc.specular & 4u) != 0u ? textureLod(sampler2D(t_guideAlbedo, NVR_SAMPLER(pc.samplerIndex)), uv, 0.0).a : 0.0;
    const bool mirror = h0 < 0.0;
    if (spec && spread <= 0.0 && !mirror) { o_a = ca; o_b = cb; return; }
    const float fresh = pc.historyFix > 0.0 ? clamp((pc.historyFix + 1.0 - ca.a) / pc.historyFix, 0.0, 1.0) : 0.0;
    const float effNormalPower = fresh > 0.0 ? mix(normalPower, min(normalPower, 10.0), fresh) : normalPower;

    const bool k3 = pc.size.w > 0.5;
    const float w0 = k3 ? (0.5 * 0.5) : ((3.0 / 8.0) * (3.0 / 8.0));
    vec3 sum = ca.rgb * w0;
    float moment = cb.r * w0, weights = w0;
    const float ownSigma = sqrt(ownVar + boost);
    const vec2 lo = 0.5 * pc.size.xy;
    const vec2 hi = max(rectMax - lo, lo);
    const vec2 stepPx = pc.params.x * pc.size.xy;
    const float depthCut = max(0.15 * z, 12.0);
    const float invSoftZ = 1.0 / (0.25 * z + 1.0e-3);
    const float depthScale = pc.params.y * zSlope;
    const float minCos = effNormalPower > 0.0 ? exp2(-15.0 / effNormalPower) : -2.0;
    const float invValSigma = 1.0 / valueSigma;
    const float invRoughDenom = 1.0 / (0.05 + 0.25 * r0);
    const float mirrorScale = 0.03 * -h0 * pc.params.x;
    const float specScale = mirror ? 1.0 : spread;
    const bool g0Valid = g0 >= 0.0;
    const float LOG2E = 1.44269504;
    if (k3) {
        // Compile-time specialized 3x3 (8 non-center taps): zero array indexing, zero sqrt
        for (int y = -1; y <= 1; y++) {
            const float ky = (y == 0) ? 0.5 : 0.25;
            for (int x = -1; x <= 1; x++) {
                if (x == 0 && y == 0) continue;
                const float kw = ((x == 0) ? 0.5 : 0.25) * ky;
                const float dist = (x != 0 && y != 0) ? 1.41421356 : 1.0;
                ATROUS_RGB_TAP(x, y, kw, dist)
            }
        }
    } else {
        // Compile-time specialized 5x5 (24 non-center taps): zero array indexing, zero sqrt
        for (int y = -2; y <= 2; y++) {
            const int ay = abs(y);
            const float ky = kernel[ay];
            for (int x = -2; x <= 2; x++) {
                if (x == 0 && y == 0) continue;
                const int ax = abs(x);
                const float kw = kernel[ax] * ky;
                const float dist = sqrt(float(x * x + y * y));
                ATROUS_RGB_TAP(x, y, kw, dist)
            }
        }
    }
    o_a = vec4((weights > 0.0 && !any(isnan(sum)) && !any(isinf(sum))) ? sum / weights : ca.rgb, ca.a);
    o_b = vec4((weights > 0.0 && !isnan(moment) && !isinf(moment)) ? moment / weights : cb.r, z, useGuide ? g0 : 0.0, 0.0);
}
