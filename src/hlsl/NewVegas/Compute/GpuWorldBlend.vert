// Vertex-pulling shader for Phase D2 single-target order-independent static blended overlays.
// Uses set=1 bindings 0 (FrameBuf), 1 (BlendInstBuf), 2 (VertexBuf).
#version 450
#extension GL_GOOGLE_include_directive : enable
#include "GpuWorldCommon.glsl"

layout(set = 1, binding = 0, std430) readonly buffer FrameBuf     { GpuWorldFrame f; };
layout(set = 1, binding = 1, std430) readonly buffer InstancesBuf { GpuWorldInstance instances[]; };
layout(set = 1, binding = 2, std430) readonly buffer VertexBuf    { GpuWorldVertex vertices[]; };

layout(location = 0) out vec3 v_worldPos;
layout(location = 1) out vec2 v_uv;
layout(location = 2) out vec4 v_color;
layout(location = 3) flat out uint v_instIdx;

void main() {
    const uint instIdx = uint(gl_InstanceIndex);
    const uint vtxIdx  = uint(gl_VertexIndex);
    if (instIdx >= 4096u || vtxIdx >= 16777216u) {
        gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
        v_worldPos = vec3(0.0);
        v_uv = vec2(0.0);
        v_color = vec4(0.0);
        v_instIdx = 0u;
        return;
    }
    const GpuWorldInstance inst = instances[instIdx];
    const GpuWorldVertex vert = vertices[vtxIdx];
    const vec3 lp = vec3(vert.px, vert.py, vert.pz);
    const vec3 wp = vec3(
        dot(inst.row0.xyz, lp) + inst.row0.w,
        dot(inst.row1.xyz, lp) + inst.row1.w,
        dot(inst.row2.xyz, lp) + inst.row2.w);

    const vec4 clip = vec4(
        dot(f.vpRows[0].xyz, wp) + f.vpRows[0].w,
        dot(f.vpRows[1].xyz, wp) + f.vpRows[1].w,
        dot(f.vpRows[2].xyz, wp) + f.vpRows[2].w,
        dot(f.vpRows[3].xyz, wp) + f.vpRows[3].w);

    const vec2 halfPxClip = vec2(1.0 / max(f.viewport.x, 1.0), 1.0 / max(f.viewport.y, 1.0)) * clip.w;
    float finalZ = clip.z;
    if ((inst.geom.w & GW_FLAG_DECAL) != 0u) {
        const float decalNudge = (f.terrainAmbient.w > 0.5) ? 4.0e-5 : -4.0e-5;
        finalZ += decalNudge * clip.w;
    }
    gl_Position = vec4(clip.x + halfPxClip.x, -clip.y + halfPxClip.y, finalZ, clip.w);

    v_worldPos = wp;
    v_uv       = vec2(vert.u, vert.v);
    const uint c = vert.color;
    // Match GpuWorld.vert RGBA unpack order (ABGR packed in D3D9 vertex color).
    v_color = vec4(
        float((c >> 16u) & 0xFFu) / 255.0,
        float((c >>  8u) & 0xFFu) / 255.0,
        float((c >>  0u) & 0xFFu) / 255.0,
        float((c >> 24u) & 0xFFu) / 255.0);
    v_instIdx = instIdx;
}
