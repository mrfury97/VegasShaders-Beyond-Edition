// Experimental fork (inspired by RayEngine FogTileDepth.hlsl): per-column farthest linear depth
// for RtFogVisibility occlusion culling and surface-clamped froxel Z sampling.
// One fragment per froxel column (cols x rows, R32F); reads TESR_DepthBuffer in 2x2 quads via
// textureGather and early-outs on the first sky pixel in the tile.
#version 450
#extension GL_GOOGLE_include_directive : enable
#include "Common.glsl"

layout(set = 1, binding = 0) uniform texture2D t_depth;   // TESR_DepthBuffer (linear depth / farZ; >= 0.999 sky)

layout(push_constant) uniform Push {
    vec4 grid;          // xy: froxel grid (cols, rows), zw: active screen size (RenderRect pixels)
    vec4 invFull;       // xy: 1 / full depth texture size, z: farZ, w: unused
    uint samplerIndex;  // POINT, CLAMP
    uint pad0, pad1, pad2;
} pc;

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o_color;

void main() {
    const ivec2 col = ivec2(floor(gl_FragCoord.xy));
    const vec2 grid = max(pc.grid.xy, vec2(1.0));
    const vec2 activeSize = max(pc.grid.zw, vec2(1.0));
    const ivec2 lo = clamp(ivec2(floor(vec2(col) * activeSize / grid)), ivec2(0), ivec2(activeSize) - 1);
    const ivec2 hi = clamp(ivec2(ceil(vec2(col + 1) * activeSize / grid)), lo + 1, ivec2(activeSize));
    const vec2 maxUv = (activeSize - 0.5) * pc.invFull.xy;
    const float farZ = pc.invFull.z;

    float farthest = 0.0;
    bool hitSky = false;
    for (int y = lo.y; y < hi.y && !hitSky; y += 2) {
        for (int x = lo.x; x < hi.x; x += 2) {
            const vec2 q = min((vec2(x, y) + 1.0) * pc.invFull.xy, maxUv);
            const vec4 d4 = textureGather(sampler2D(t_depth, NVR_SAMPLER(pc.samplerIndex)), q, 0);
            const float dMin = min(min(d4.x, d4.y), min(d4.z, d4.w));
            const float dMax = max(max(d4.x, d4.y), max(d4.z, d4.w));
            if (dMin <= 0.0 || dMax >= 0.999) {
                farthest = 1.0e9;
                hitSky = true;
                break;
            }
            farthest = max(farthest, dMax * farZ);
        }
    }
    o_color = vec4(farthest, 0.0, 0.0, 1.0);
}
