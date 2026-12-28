// UNOFFICIAL 2026-10-29 shared RT denoiser (core\RtDenoise.h), pass 2 of 2, run 3 times (step 1, 2, 4): an edge-stopping a-trous
// wavelet (SVGF): a 5 x 5 B3 kernel at this step, each tap weighted by depth (relative to the local depth slope), the view normal and
// the value's difference against its temporal standard deviation (from the moments; fresh history gets a wider window).
// In / out RGBA16F: r = value, g = second moment, b = history length, a = linear view depth (the chain's layout); the last iteration
// may write straight into the caller's R16F target (.r = the value).
// Compile: glslangValidator -V --target-env vulkan1.1 -o RtDenoiseAtrous.spv RtDenoiseAtrous.frag
#version 450
#extension GL_GOOGLE_include_directive : enable
#include "Common.glsl"

layout(set = 1, binding = 0) uniform texture2D t_in;
layout(set = 1, binding = 1) uniform texture2D t_normals;   // TESR_NormalsBuffer: view-space normal * 0.5 + 0.5
layout(set = 1, binding = 2) uniform texture2D t_ids;       // Settings.Ids (.r: a source id, e.g. the lamp a pixel's signal is from), or a stand-in

layout(push_constant) uniform Push {
    vec4 params;   // x step (texels), y depth sigma, z normal power, w value sigma
    vec4 size;     // x 1 / width, y 1 / height, z 1: only taps with the centre's id (t_ids) count, w 1: the 3 x 3 kernel
    uint samplerIndex;
    uint pad0;
    uint rectPacked; // bits 6..18 / 19..31: active RenderRect scale (13-bit ceil unorm; 0 = full 1.0)
    uint pad2;
} pc;

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o_color;

const float kernel[3] = float[3](3.0 / 8.0, 1.0 / 4.0, 1.0 / 16.0);
const float kernel3[2] = float[2](1.0 / 2.0, 1.0 / 4.0);   // the 3 x 3 kernel (Settings.Kernel 3): 9 taps instead of 25

vec3 safeNorm3(vec3 v) { float l2 = dot(v, v); return l2 > 1.0e-8 ? v * inversesqrt(l2) : vec3(0.0, 0.0, 1.0); }

#define ATROUS_TAP(OX, OY, KW, DIST) { \
    const vec2 tapUv = clamp(uv + vec2(float(OX), float(OY)) * stepPx, lo, hi); \
    const vec4 tap = textureLod(sampler2D(t_in, NVR_SAMPLER(pc.samplerIndex)), tapUv, 0.0); \
    const float dz = abs(tap.a - z); \
    if (tap.a > 0.0 && dz <= depthCut) { \
        if (!useIds || abs(textureLod(sampler2D(t_ids, NVR_SAMPLER(pc.samplerIndex)), tapUv, 0.0).r - id) <= 0.5) { \
            const vec3 tn = safeNorm3(textureLod(sampler2D(t_normals, NVR_SAMPLER(pc.samplerIndex)), tapUv, 0.0).xyz * 2.0 - 1.0); \
            const float nd = dot(n, tn); \
            if (nd > minCos) { \
                float w = (KW) * exp2((-dz * LOG2E) / (depthScale * (DIST) + 1.0e-3)); \
                if (pc.params.z > 0.0) w *= pow(max(nd, 0.0), pc.params.z); \
                w *= exp2(-abs(tap.r - center.r) * invValueSigma * LOG2E); \
                sum += tap.rg * w; \
                weights += w; \
            } \
        } \
    } \
}

void main() {
    const vec2 rectMax = (pc.rectPacked >> 6u) != 0u
        ? vec2(float((pc.rectPacked >> 6u) & 0x1FFFu), float((pc.rectPacked >> 19u) & 0x1FFFu)) * (1.0 / 8191.0)
        : vec2(1.0);
    if (uv.x >= rectMax.x || uv.y >= rectMax.y) { o_color = vec4(0.0); return; }
    const vec4 center = textureLod(sampler2D(t_in, NVR_SAMPLER(pc.samplerIndex)), uv, 0.0);
    const vec3 n = safeNorm3(textureLod(sampler2D(t_normals, NVR_SAMPLER(pc.samplerIndex)), uv, 0.0).xyz * 2.0 - 1.0);
    const float z = center.a;
    if (z <= 0.0) { o_color = center; return; }
    const bool useIds = pc.size.z > 0.5;
    const float id = useIds ? textureLod(sampler2D(t_ids, NVR_SAMPLER(pc.samplerIndex)), uv, 0.0).r : 0.0;
    const float variance = max(center.g - center.r * center.r, 0.0);
    const float valueSigma = pc.params.w * sqrt(variance + (center.b < 4.0 ? 0.05 : 0.0)) + 1.0e-3;
    const float rawSlope = max(abs(dFdx(z)), abs(dFdy(z)));
    const float zSlope = min(rawSlope, 0.05 * z) * pc.params.x + 1.0e-2 * z;

    const bool k3 = pc.size.w > 0.5;
    const float w0 = k3 ? (0.5 * 0.5) : ((3.0 / 8.0) * (3.0 / 8.0));
    vec2 sum = center.rg * w0;
    float weights = w0;
    const vec2 lo = 0.5 * pc.size.xy;
    const vec2 hi = max(rectMax - lo, lo);
    const vec2 stepPx = pc.params.x * pc.size.xy;
    const float depthCut = max(0.15 * z, 12.0);
    const float depthScale = pc.params.y * zSlope;
    const float minCos = pc.params.z > 0.0 ? exp2(-15.0 / pc.params.z) : -2.0;
    const float invValueSigma = 1.0 / valueSigma;
    const float LOG2E = 1.44269504;
    if (k3) {
        for (int y = -1; y <= 1; y++) {
            const float ky = (y == 0) ? 0.5 : 0.25;
            for (int x = -1; x <= 1; x++) {
                if (x == 0 && y == 0) continue;
                const float kw = ((x == 0) ? 0.5 : 0.25) * ky;
                const float dist = (x != 0 && y != 0) ? 1.41421356 : 1.0;
                ATROUS_TAP(x, y, kw, dist)
            }
        }
    } else {
        for (int y = -2; y <= 2; y++) {
            const float ky = kernel[abs(y)];
            for (int x = -2; x <= 2; x++) {
                if (x == 0 && y == 0) continue;
                const float kw = kernel[abs(x)] * ky;
                const float dist = sqrt(float(x * x + y * y));
                ATROUS_TAP(x, y, kw, dist)
            }
        }
    }
    const vec2 filtered = weights > 0.0 ? sum / weights : center.rg;
    o_color = vec4(filtered.x, filtered.y, center.b, center.a);
}
