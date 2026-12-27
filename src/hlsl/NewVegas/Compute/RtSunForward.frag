// UNOFFICIAL 2026-11-13 ForwardLookup (core/RtSunShadows.cpp PackForward): packs the traced visibility with this frame's depth into
// TESR_RtSunForward, which the object, skin and land shaders of the NEXT frame read in place of their cascade lookup:
//   red   the visibility (1 the sun reaches the pixel, 0 blocked)
//   green the pixel's view depth in game units (TESR_DepthBuffer's red x farZ; at most 60000: a half float), 0 for the sky
// Depth-aware bilateral upsample when HalfResolution is active so foreground sunlit silhouettes
// (NPCs, poles, weapons, props) never bleed visibility onto adjacent shadowed background pixels.
// Compile: glslangValidator -V --target-env vulkan1.1 -I. -o RtSunForward.spv RtSunForward.frag
#version 450
#extension GL_GOOGLE_include_directive : enable
#extension GL_EXT_samplerless_texture_functions : require
#include "Common.glsl"

layout(set = 1, binding = 0) uniform texture2D t_visibility;   // TESR_RtSunShadow (or its denoised / penumbra copy)
layout(set = 1, binding = 1) uniform texture2D t_depth;        // World-only depth (or TESR_DepthBuffer)

layout(push_constant) uniform Push {
    float farZ;              // 0: the depth buffer's unit (view z / farZ)
    uint  visibilitySampler; // 1: 0
    uint  depthSampler;      // 2: 0
    uint  pad;
} pc;

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o_color;

void main() {
    const ivec2 depthSize = textureSize(t_depth, 0);
    const ivec2 visSize   = textureSize(t_visibility, 0);
    const ivec2 fullPx    = clamp(ivec2(gl_FragCoord.xy), ivec2(0), max(depthSize - ivec2(1), ivec2(0)));

    const float linear01 = texelFetch(t_depth, fullPx, 0).r;
    const float viewZ = (linear01 > 0.0 && linear01 < 0.9999) ? min(linear01 * pc.farZ, 60000.0) : 0.0;

    if (viewZ <= 0.0) {
        o_color = vec4(1.0, 0.0, 0.0, 1.0);
        return;
    }

    // Full-resolution trace: direct 1:1 texel fetch
    if (visSize.x >= depthSize.x && visSize.y >= depthSize.y) {
        const float visibility = clamp(texelFetch(t_visibility, fullPx, 0).r, 0.0, 1.0);
        o_color = vec4(visibility, viewZ, 0.0, 1.0);
        return;
    }

    // Half-resolution trace: depth-aware bilateral 2x2 upsample matching RtSunShadow.comp's exact sourceOf(q)
    const vec2 ratio = vec2(depthSize) / max(vec2(visSize), vec2(1.0));
    const vec2 vf = (vec2(fullPx) + 0.5) / ratio - 0.5;
    const ivec2 q0 = ivec2(floor(vf));
    const vec2 frac = clamp(vf - vec2(q0), vec2(0.0), vec2(1.0));
    const ivec2 visMax = max(visSize - ivec2(1), ivec2(0));
    const ivec2 depthMax = max(depthSize - ivec2(1), ivec2(0));

    const float zTol = max(0.03 * viewZ, 4.0);
    float visSum = 0.0;
    float wSum = 0.0;
    float bestVis = 1.0;
    float bestDiff = 1.0e30;

    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            const ivec2 q = clamp(q0 + ivec2(i, j), ivec2(0), visMax);
            const ivec2 srcPx = clamp(ivec2((vec2(q) + 0.5) * ratio), ivec2(0), depthMax);
            const float tapLin = texelFetch(t_depth, srcPx, 0).r;
            const float tapZ = (tapLin > 0.0 && tapLin < 0.9999) ? min(tapLin * pc.farZ, 60000.0) : 0.0;
            const float v = clamp(texelFetch(t_visibility, q, 0).r, 0.0, 1.0);
            const float diff = (tapZ > 0.0) ? abs(tapZ - viewZ) : 1.0e20;
            if (diff < bestDiff) {
                bestDiff = diff;
                bestVis = v;
            }
            if (diff <= zTol) {
                const float bw = (i == 1 ? frac.x : (1.0 - frac.x)) * (j == 1 ? frac.y : (1.0 - frac.y));
                const float zw = 1.0 - smoothstep(0.25 * zTol, zTol, diff);
                const float w = max(bw * zw, 1.0e-4);
                visSum += v * w;
                wSum += w;
            }
        }
    }

    if (wSum > 0.0) {
        o_color = vec4(clamp(visSum / wSum, 0.0, 1.0), viewZ, 0.0, 1.0);
    } else if (bestDiff <= max(0.08 * viewZ, 8.0)) {
        o_color = vec4(bestVis, viewZ, 0.0, 1.0);
    } else {
        // Silhouette discontinuity where no half-res tap belonged to this surface: invalidate depth so
        // RtSunForwardLookup cleanly probes matching-depth neighbors instead of bleeding foreground light.
        o_color = vec4(bestVis, 0.0, 0.0, 1.0);
    }
}
