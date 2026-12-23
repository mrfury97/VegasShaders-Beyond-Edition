// Programmable vertex-pulling shader for pure-Vulkan GDW ObjectMotion (Phase 7).
// Computes gl_Position identically to GpuWorld.vert (invariant) so hardware DepthCompare=EQUAL
// passes only the exact visible surface pixels with full Early-Z, and outputs world-space delta.
// Build: glslangValidator -V --target-env vulkan1.2 -o GpuWorldMotion.vert.spv GpuWorldMotion.vert
#version 450
#extension GL_GOOGLE_include_directive : enable
#include "GpuWorldCommon.glsl"

struct GpuMotionEntry {
    vec4  prevRow0; // prev-frame cam-rel object->world affine row 0 (rigid)
    vec4  prevRow1; // prev-frame cam-rel object->world affine row 1 (rigid)
    vec4  prevRow2; // prev-frame cam-rel object->world affine row 2 (rigid)
    uvec4 meta;     // x = worldInstIdx, y = prevBoneBase (skinned), z = flags, w = 0
}; // 64 bytes

layout(set = 1, binding = 0, std430) readonly buffer FrameBuf     { GpuWorldFrame f; };
layout(set = 1, binding = 1, std430) readonly buffer InstancesBuf { GpuWorldInstance instances[]; };
layout(set = 1, binding = 2, std430) readonly buffer VertexBuf    { GpuWorldVertex vertices[]; };
layout(set = 1, binding = 3, std430) readonly buffer BonesBuf     { vec4 boneRows[]; };
layout(set = 1, binding = 4, std430) readonly buffer MotionBuf    { GpuMotionEntry motions[]; };
layout(set = 1, binding = 5, std430) readonly buffer PrevBonesBuf { vec4 prevBoneRows[]; };

layout(push_constant) uniform MotionPush {
    vec4  camDeltaMaxSq; // xyz = curCam - prevCam, w = maxMoveSq (512 * 512)
    uvec4 meta;          // x = motionCount, y = worldInstCount, z = maxVerts, w = 0
} pc;

invariant gl_Position;
layout(location = 0) out vec3 v_delta;

void main() {
    const uint motionIdx = uint(gl_InstanceIndex);
    const uint vtxIdx    = uint(gl_VertexIndex);
    const uint maxVerts  = (pc.meta.z != 0u) ? pc.meta.z : 16777216u;
    if (motionIdx >= pc.meta.x || vtxIdx >= maxVerts) {
        gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
        v_delta = vec3(0.0);
        return;
    }

    const GpuMotionEntry me = motions[motionIdx];
    const uint instIdx = me.meta.x;
    if (instIdx >= pc.meta.y) {
        gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
        v_delta = vec3(0.0);
        return;
    }

    const GpuWorldInstance inst = instances[instIdx];
    const GpuWorldVertex vert = vertices[vtxIdx];

    vec4 r0 = inst.row0;
    vec4 r1 = inst.row1;
    vec4 r2 = inst.row2;

    vec4 pr0 = me.prevRow0;
    vec4 pr1 = me.prevRow1;
    vec4 pr2 = me.prevRow2;

    if ((inst.geom.w & GW_FLAG_SKINNED) != 0u) {
        const uint boneBase = (inst.geom.w >> 17u) & 0x3FFFu;
        const uint prevBoneBase = me.meta.y;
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

        const uint po0 = min(prevBoneBase + i0, 16383u) * 3u;
        const uint po1 = min(prevBoneBase + i1, 16383u) * 3u;
        const uint po2 = min(prevBoneBase + i2, 16383u) * 3u;
        const uint po3 = min(prevBoneBase + i3, 16383u) * 3u;
        pr0 = prevBoneRows[po0]      * w.x + prevBoneRows[po1]      * w.y + prevBoneRows[po2]      * w.z + prevBoneRows[po3]      * w.w;
        pr1 = prevBoneRows[po0 + 1u] * w.x + prevBoneRows[po1 + 1u] * w.y + prevBoneRows[po2 + 1u] * w.z + prevBoneRows[po3 + 1u] * w.w;
        pr2 = prevBoneRows[po0 + 2u] * w.x + prevBoneRows[po1 + 2u] * w.y + prevBoneRows[po2 + 2u] * w.z + prevBoneRows[po3 + 2u] * w.w;
    }

    vec3 lp = vec3(vert.px, vert.py, vert.pz);
    if ((inst.geom.w & GW_FLAG_SKINNED) == 0u && (inst.geom.w & GW_FLAG_PLANT_WIND) != 0u) {
        const uint wBase = min(((inst.geom.w >> 17u) & 0x1FFFu) * 6u, 49146u);
        lp += plantWindMove(lp, boneRows[wBase + 0u], boneRows[wBase + 1u], boneRows[wBase + 2u],
                            boneRows[wBase + 3u], boneRows[wBase + 4u], boneRows[wBase + 5u]);
    }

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

    // Match GpuWorld.vert bit-for-bit for hardware DepthCompare=EQUAL invariance
    const vec2 halfPxClip = vec2(1.0 / max(f.viewport.x, 1.0), 1.0 / max(f.viewport.y, 1.0)) * clip.w;
    float finalZ = clip.z;
    if (f.camWorldPos.w > 0.5 && inst.bmax.w < 0.0) {
        const float zNudge = (f.terrainAmbient.w > 0.5) ? -2.5e-5 : 2.5e-5;
        finalZ += zNudge * clip.w;
    } else if (f.camWorldPos.w <= 0.5 && (inst.geom.w & (GW_FLAG_SKINNED | GW_FLAG_PLANT_WIND)) == 0u && (inst.geom.w & GW_FLAG_DECAL) != 0u) {
        const float decalNudge = (f.terrainAmbient.w > 0.5) ? 4.0e-5 : -4.0e-5;
        finalZ += decalNudge * clip.w;
    }
    gl_Position = vec4(clip.x + halfPxClip.x, -clip.y + halfPxClip.y, finalZ, clip.w);

    const vec3 lpPrev = vec3(vert.px, vert.py, vert.pz);
    const vec3 prevWp = vec3(
        dot(pr0.xyz, lpPrev) + pr0.w,
        dot(pr1.xyz, lpPrev) + pr1.w,
        dot(pr2.xyz, lpPrev) + pr2.w);

    v_delta = (wp - prevWp) + pc.camDeltaMaxSq.xyz;
}
