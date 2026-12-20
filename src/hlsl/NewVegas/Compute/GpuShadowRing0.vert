// Vertex-pulling shadow shader reading persistent Ring-0 GpuWorldInstance records directly (Tier 3 Step 5).
// Pair with GpuShadowOpaque.frag or GpuShadowAlpha.frag.
#version 450
#extension GL_GOOGLE_include_directive : enable
#include "GpuWorldCommon.glsl"

layout(set = 1, binding = 0, std430) readonly buffer Ring0InstancesBuf { GpuWorldInstance instances[]; };
layout(set = 1, binding = 1, std430) readonly buffer VertexBuf         { GpuWorldVertex vertices[]; };

layout(push_constant) uniform ShadowRing0Push {
    vec4  vpRows[4];   // transposed D3DXMATRIX lightVP
    vec4  anchorDelta; // xyz = curCam - r0Anchor, w = 0
    uvec4 meta;        // x = maxInstances, y = maxVertices
} pc;

layout(location = 0) out vec2 v_clipZW;
layout(location = 1) out vec2 v_uv;
layout(location = 2) flat out uint v_texSlot;

void main() {
    const uint instIdx = uint(gl_InstanceIndex);
    const uint vtxIdx  = uint(gl_VertexIndex);
    const uint maxVerts = (pc.meta.y != 0u) ? pc.meta.y : 8388608u;
    if (instIdx >= pc.meta.x || vtxIdx >= maxVerts) {
        gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
        v_clipZW = vec2(0.0, 1.0);
        v_uv = vec2(0.0);
        v_texSlot = 0u;
        return;
    }

    const GpuWorldInstance inst = instances[instIdx];
    const GpuWorldVertex vert = vertices[vtxIdx];
    const vec3 lp = vec3(vert.px, vert.py, vert.pz);
    const vec3 wp = vec3(
        dot(inst.row0.xyz, lp) + inst.row0.w,
        dot(inst.row1.xyz, lp) + inst.row1.w,
        dot(inst.row2.xyz, lp) + inst.row2.w) - pc.anchorDelta.xyz;

    const vec4 clip = vec4(
        dot(pc.vpRows[0].xyz, wp) + pc.vpRows[0].w,
        dot(pc.vpRows[1].xyz, wp) + pc.vpRows[1].w,
        dot(pc.vpRows[2].xyz, wp) + pc.vpRows[2].w,
        dot(pc.vpRows[3].xyz, wp) + pc.vpRows[3].w);

    const float pz = max(clip.z, 0.0);
    gl_Position = vec4(clip.x, -clip.y, pz, clip.w);

    v_clipZW = vec2(pz, clip.w);
    v_uv = vec2(vert.u, vert.v);
    v_texSlot = inst.tex.x;
}
