// UNOFFICIAL: Aurora Borealis full-res sky composite (Vulkan fallback when WorldSky pre-particles did not draw).
// RenderRect-safe: samples TESR_RenderedBuffer & TESR_DepthBuffer at ruv = uv * renderScale, TESR_AuroraBuffer at screen uv.
#version 450
#extension GL_GOOGLE_include_directive : enable
#include "Common.glsl"

layout(set = 1, binding = 0) uniform texture2D t_rendered; // TESR_RenderedBuffer (POINT, CLAMP)
layout(set = 1, binding = 1) uniform texture2D t_depth;    // TESR_DepthBuffer (POINT, CLAMP)
layout(set = 1, binding = 2) uniform texture2D t_aurora;   // TESR_AuroraBuffer (LINEAR, CLAMP)
layout(set = 1, binding = 3) uniform texture2D t_skycov;   // TESR_SkyCoverage (POINT, CLAMP; depth when MSAA is off)

layout(set = 2, binding = 0, std140) uniform Constants {
    mat4 viewTransform;
    mat4 projectionTransform;
    vec4 params0;
    vec4 params1;
    vec4 params2;               // w: farZ
    vec4 bottomColor;
    vec4 midColor;
    vec4 topColor;
    vec4 renderScale;
    vec4 jitter;
    vec4 reciprocalResolution;
    vec4 gameMultisample;
} cb;

layout(push_constant) uniform Push {
    uint pointIndex;            // 0: POINT, CLAMP
    uint linearIndex;           // 4: LINEAR, CLAMP
    uint pad0;                  // 8
    uint pad1;                  // 12
} pc;

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o_color;

#define POINT_LOD(t, coord)  textureLod(sampler2D(t, NVR_SAMPLER(pc.pointIndex)), (coord), 0.0)
#define LINEAR_LOD(t, coord) textureLod(sampler2D(t, NVR_SAMPLER(pc.linearIndex)), (coord), 0.0)
#define farZ (max(cb.params2.w, 1.0))

float readDepthLod(vec2 coord) { return POINT_LOD(t_depth, coord).x * farZ; }

#include "MsaaSkyEdge.glsl"

vec3 SampleAuroraSmooth(vec2 at) {
    vec2 tx = cb.jitter.xy * 0.75;
    vec3 c0 = LINEAR_LOD(t_aurora, at).rgb;
    vec3 c1 = LINEAR_LOD(t_aurora, at + vec2( tx.x,  tx.y)).rgb;
    vec3 c2 = LINEAR_LOD(t_aurora, at + vec2(-tx.x,  tx.y)).rgb;
    vec3 c3 = LINEAR_LOD(t_aurora, at + vec2( tx.x, -tx.y)).rgb;
    vec3 c4 = LINEAR_LOD(t_aurora, at + vec2(-tx.x, -tx.y)).rgb;
    return c0 * 0.40 + (c1 + c2 + c3 + c4) * 0.15;
}

void main() {
    vec2 scale = cb.renderScale.x > 0.0 ? cb.renderScale.xy : vec2(1.0);
    vec2 ruv = uv * scale;
    vec4 color = POINT_LOD(t_rendered, ruv);
    float depth = POINT_LOD(t_depth, ruv).x;
    bool sky = depth >= 0.996;
    if (MsaaEdgeFixOn()) {
        float share = MsaaSkyCoverage(ruv);
        if (share > MsaaNoSky && share < MsaaAllSky) {
            vec3 aurora = max(SampleAuroraSmooth(uv), vec3(0.0));
            vec3 behind = MsaaSkyBehind(ruv, color.rgb);
            vec3 skyBefore = delinearize(max(behind, vec3(0.0)));
            vec3 skyAfter = delinearize(safeHdr3(behind + aurora));
            vec3 c = max(color.rgb, vec3(0.0));
            o_color = vec4(c - min(share * skyBefore, c) + share * skyAfter, color.a);
            return;
        }
        sky = share >= MsaaAllSky;
    }
    if (!sky) {
        o_color = color;
        return;
    }
    vec3 aurora = max(SampleAuroraSmooth(uv), vec3(0.0));
    vec3 bgLin = linearize(max(color.rgb, vec3(0.0)));
    vec3 outLin = safeHdr3(bgLin + aurora);
    o_color = vec4(delinearize(outLin), color.a);
}
