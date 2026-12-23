// Programmable vertex-pulling shader for GPU-driven static world meshes (1.9-gpuworld).
// Build: glslangValidator -V --target-env vulkan1.2 -o GpuWorld.vert.spv GpuWorld.vert
#version 450
#extension GL_GOOGLE_include_directive : enable
#include "GpuWorldCommon.glsl"

layout(set = 1, binding = 0, std430) readonly buffer FrameBuf     { GpuWorldFrame f; };
layout(set = 1, binding = 1, std430) readonly buffer InstancesBuf { GpuWorldInstance instances[]; };
#ifdef OUTER_COMPACT_VERT
layout(set = 1, binding = 2, std430) readonly buffer VertexBuf    { GpuOuterVertex vertices[]; };
#else
layout(set = 1, binding = 2, std430) readonly buffer VertexBuf    { GpuWorldVertex vertices[]; };
#endif
layout(set = 1, binding = 3, std430) readonly buffer BonesBuf     { vec4 boneRows[]; };

invariant gl_Position;

layout(location = 0) out vec3 v_worldPos;
layout(location = 1) out vec3 v_smoothNormal;
layout(location = 2) out vec4 v_tangent;
layout(location = 3) out vec2 v_uv;
layout(location = 4) out vec4 v_color;
layout(location = 5) flat out uint v_instIdx;
layout(location = 6) out vec4 v_splat;

vec3 TransformVec(vec3 v, vec4 r0, vec4 r1, vec4 r2) {
    return vec3(dot(r0.xyz, v), dot(r1.xyz, v), dot(r2.xyz, v));
}

void main() {
    const uint instIdx = uint(gl_InstanceIndex);
    const uint vtxIdx  = uint(gl_VertexIndex);
    if (instIdx >= uint(f.misc.x + 0.5) || vtxIdx >= 16777216u) {
        gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
        v_worldPos = vec3(0.0); v_smoothNormal = vec3(0.0, 0.0, 1.0);
        v_tangent = vec4(0.0); v_uv = vec2(0.0); v_color = vec4(0.0); v_instIdx = 0u; v_splat = vec4(1.0, 0.0, 0.0, 0.0);
        return;
    }
    const GpuWorldInstance inst = instances[instIdx];

    vec4 r0 = inst.row0;
    vec4 r1 = inst.row1;
    vec4 r2 = inst.row2;

#ifdef OUTER_COMPACT_VERT
    const GpuOuterVertex vert = vertices[vtxIdx];
    const vec3 lp   = vec3(vert.px, vert.py, vert.pz);
    const vec3 ln   = UnpackOctSnorm2x16(vert.normOct);
    const vec4 tan4 = unpackSnorm4x8(vert.tanSnorm);
    const vec2 uv   = unpackHalf2x16(vert.uvHalf);
    const uint c    = vert.color;
    const uint sw   = vert.splat;
#else
    const GpuWorldVertex vert = vertices[vtxIdx];
    if ((inst.geom.w & GW_FLAG_SKINNED) != 0u) {
        const uint boneBase = (inst.geom.w >> 17u) & 0x3FFFu;
        const uint bIdx = vert.boneIdx;
        const uint bWt  = vert.boneWt;
        const uint i0 = bIdx & 0xFFu;
        const uint i1 = (bIdx >> 8u)  & 0xFFu;
        const uint i2 = (bIdx >> 16u) & 0xFFu;
        const uint i3 = (bIdx >> 24u) & 0xFFu;
        vec4 w = vec4(
            float(bWt & 0xFFu),
            float((bWt >> 8u)  & 0xFFu),
            float((bWt >> 16u) & 0xFFu),
            float((bWt >> 24u) & 0xFFu));
        const float wSum = w.x + w.y + w.z + w.w;
        w = (wSum > 0.0) ? (w / wSum) : vec4(1.0, 0.0, 0.0, 0.0);
        const uint o0 = min(boneBase + i0, 16383u) * 3u;
        const uint o1 = min(boneBase + i1, 16383u) * 3u;
        const uint o2 = min(boneBase + i2, 16383u) * 3u;
        const uint o3 = min(boneBase + i3, 16383u) * 3u;
        r0 = boneRows[o0]      * w.x + boneRows[o1]      * w.y + boneRows[o2]      * w.z + boneRows[o3]      * w.w;
        r1 = boneRows[o0 + 1u] * w.x + boneRows[o1 + 1u] * w.y + boneRows[o2 + 1u] * w.z + boneRows[o3 + 1u] * w.w;
        r2 = boneRows[o0 + 2u] * w.x + boneRows[o1 + 2u] * w.y + boneRows[o2 + 2u] * w.z + boneRows[o3 + 2u] * w.w;
    }

    vec3 lp = vec3(vert.px, vert.py, vert.pz);
    if ((inst.geom.w & GW_FLAG_SKINNED) == 0u && (inst.geom.w & GW_FLAG_PLANT_WIND) != 0u) {
        const uint wBase = min(((inst.geom.w >> 17u) & 0x1FFFu) * 6u, 49146u);
        lp += plantWindMove(lp, boneRows[wBase + 0u], boneRows[wBase + 1u], boneRows[wBase + 2u],
                            boneRows[wBase + 3u], boneRows[wBase + 4u], boneRows[wBase + 5u]);
    }
    const vec3 ln   = UnpackOctSnorm2x16(vert.normOct);
    const vec4 tan4 = unpackSnorm4x8(vert.tanSnorm);
    const vec2 uv   = vec2(vert.u, vert.v);
    const uint c    = vert.color;
    const uint sw   = vert.boneIdx;
#endif

    const vec3 delta = (f.camWorldPos.w > 0.5 || f.outerDelta.w > 0.5) ? f.outerDelta.xyz : vec3(0.0);
    const vec3 wp = vec3(
        dot(r0.xyz, lp) + r0.w,
        dot(r1.xyz, lp) + r1.w,
        dot(r2.xyz, lp) + r2.w) - delta;

    const vec4 clip = vec4(
        dot(f.vpRows[0].xyz, wp) + f.vpRows[0].w,
        dot(f.vpRows[1].xyz, wp) + f.vpRows[1].w,
        dot(f.vpRows[2].xyz, wp) + f.vpRows[2].w,
        dot(f.vpRows[3].xyz, wp) + f.vpRows[3].w);

    // Match DXVK's D3D9 half-pixel center convention (+0.5 px in X and Y in active render viewport)
    const vec2 halfPxClip = vec2(1.0 / max(f.viewport.x, 1.0), 1.0 / max(f.viewport.y, 1.0)) * clip.w;
    float finalZ = clip.z;
    if (f.camWorldPos.w > 0.5 && inst.bmax.w < 0.0) {
        // Push handing-off outer terrain & outer objects slightly further from camera so newly loaded inner 5x5 geometry wins Z cleanly without fighting
        const float zNudge = (f.terrainAmbient.w > 0.5) ? -2.5e-5 : 2.5e-5;
        finalZ += zNudge * clip.w;
    } else if (f.camWorldPos.w <= 0.5 && (inst.geom.w & (GW_FLAG_SKINNED | GW_FLAG_PLANT_WIND)) == 0u && (inst.geom.w & GW_FLAG_DECAL) != 0u) {
        // Match Gamebryo BSSP_DECAL polygon offset toward camera so static decals never Z-fight
        const float decalNudge = (f.terrainAmbient.w > 0.5) ? 4.0e-5 : -4.0e-5;
        finalZ += decalNudge * clip.w;
    }
    gl_Position = vec4(clip.x + halfPxClip.x, -clip.y + halfPxClip.y, finalZ, clip.w);

    v_worldPos     = wp;
    v_smoothNormal = TransformVec(ln, r0, r1, r2);
    v_tangent      = vec4(TransformVec(tan4.xyz, r0, r1, r2), tan4.w);
    v_uv           = uv;

    // Unpack D3DCOLOR (A<<24 | R<<16 | G<<8 | B)
    v_color = vec4(
        float((c >> 16u) & 0xFFu) / 255.0,
        float((c >> 8u)  & 0xFFu) / 255.0,
        float(c          & 0xFFu) / 255.0,
        float((c >> 24u) & 0xFFu) / 255.0);
    v_instIdx = instIdx;
    v_splat = vec4(
        float(sw          & 0xFFu),
        float((sw >> 8u)  & 0xFFu),
        float((sw >> 16u) & 0xFFu),
        float((sw >> 24u) & 0xFFu)) * (1.0 / 255.0);
}
