// UNOFFICIAL 2026-12-17: 1-tap pre-pass for RtDenoiseAtrousRgb.frag Pass 0 (GuideOnce):
// Computes GuideShade(uv) ONCE per active half-res pixel instead of 25x inside the 5x5 a-trous loop
// (turns 50 full-res 4K texture fetches + 25 pow(vec3, 2.2) per pixel into 2 fetches + 1 pow, bit-identical).
// Compile: glslangValidator -V --target-env vulkan1.1 -o RtDenoiseGuidePrep.spv RtDenoiseGuidePrep.frag
#version 450
#extension GL_GOOGLE_include_directive : enable
#include "Common.glsl"

layout(set = 1, binding = 0) uniform texture2D t_b;
layout(set = 1, binding = 1) uniform texture2D t_guideFrame;
layout(set = 1, binding = 2) uniform texture2D t_guideAlbedo;

layout(push_constant) uniform Push {
    vec4 rect;   // xy active RenderRect max uv
    uint samplerIndex;
    uint pad0;
    uint pad1;
    uint pad2;
} pc;

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o_b;

void main() {
    if (uv.x >= pc.rect.x || uv.y >= pc.rect.y) { o_b = vec4(0.0); return; }
    const vec4 cb = textureLod(sampler2D(t_b, NVR_SAMPLER(pc.samplerIndex)), uv, 0.0);
    if (cb.g <= 0.0) { o_b = vec4(cb.r, cb.g, -1.0, cb.a); return; }
    const vec3 f = pow(max(textureLod(sampler2D(t_guideFrame, NVR_SAMPLER(pc.samplerIndex)), uv, 0.0).rgb, vec3(0.0)), vec3(2.2));
    const vec4 a = textureLod(sampler2D(t_guideAlbedo, NVR_SAMPLER(pc.samplerIndex)), uv, 0.0);
    const float g0 = a.a < 0.5 ? -1.0 : luma(f) / max(luma(a.rgb), 0.02);
    o_b = vec4(cb.r, cb.g, g0, cb.a);
}
