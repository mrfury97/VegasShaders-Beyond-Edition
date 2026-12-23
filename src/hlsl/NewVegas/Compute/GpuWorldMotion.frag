// Pure-Vulkan GDW ObjectMotion fragment shader (Phase 7).
// Runs with hardware DepthTest=TRUE, DepthWrite=FALSE, DepthCompare=EQUAL against world depth:
// early_fragment_tests rejects occluded, background, and alpha-discarded pixels before fragment execution.
// Build: glslangValidator -V --target-env vulkan1.2 -o GpuWorldMotion.frag.spv GpuWorldMotion.frag
#version 450

layout(early_fragment_tests) in;

layout(push_constant) uniform MotionPush {
    vec4  camDeltaMaxSq; // xyz = curCam - prevCam, w = maxMoveSq (512 * 512)
    uvec4 meta;          // x = motionCount, y = worldInstCount, z = maxVerts, w = 0
} pc;

layout(location = 0) in vec3 v_delta;
layout(location = 0) out vec4 o_color;

void main() {
    if (dot(v_delta, v_delta) > pc.camDeltaMaxSq.w) {
        discard;
    }
    o_color = vec4(v_delta, 1.0);
}
