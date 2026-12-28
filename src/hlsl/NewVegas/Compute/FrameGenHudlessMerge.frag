// UNOFFICIAL 2026-12-27: ReShade-compatible FrameGen HUDLess synthesizer.
// Given PreHud (before HUD, before ReShade), PostHud (after HUD, before ReShade), and PostReShade (after HUD, after ReShade):
//   - On non-HUD 3D scene pixels (PostHud == PreHud), outputs PostReShade bit-for-bit so ReShade color grading never triggers
//     false UI extraction in FSR 3.1.4 FG or DLSS-G.
//   - On HUD/menu pixels (PostHud != PreHud), outputs PreHud (the clean 3D scene behind the HUD) so FSR 3.1.4 / DLSS-G's
//     native HUDLessColor extraction sees a pixel-exact HUD mask and keeps HUD text/icons razor-sharp in motion.
// Compile: glslang -V --target-env vulkan1.1 -o FrameGenHudlessMerge.spv FrameGenHudlessMerge.frag
#version 450
#extension GL_EXT_samplerless_texture_functions : enable

layout(set = 1, binding = 0) uniform texture2D t_preHud;
layout(set = 1, binding = 1) uniform texture2D t_postHud;
layout(set = 1, binding = 2) uniform texture2D t_postReShade;

layout(location = 0) out vec4 o_hudless;

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec3 pre  = texelFetch(t_preHud, p, 0).rgb;
    vec3 post = texelFetch(t_postHud, p, 0).rgb;
    vec3 rs   = texelFetch(t_postReShade, p, 0).rgb;
    vec3 diff = abs(post - pre);
    float isHud = step(0.008, max(diff.r, max(diff.g, diff.b)));
    o_hudless = vec4(mix(rs, pre, isHud), 1.0);
}
