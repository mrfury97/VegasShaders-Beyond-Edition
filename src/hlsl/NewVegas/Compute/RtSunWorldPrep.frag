// World-only depth & normal prep for RT Sun Shadows ForwardLookup.
// Replaces 1st-person viewmodel pixels in TESR_DepthBuffer / TESR_NormalsBuffer with the true world surface
// behind the weapon (from TESR_DeferredDepthLinear + geometric view-space normal) so RtSunShadow.comp traces
// the actual shadowed world behind the gun instead of stamping the gun's silhouette into TESR_RtSunForward.
// Compile: glslangValidator -V --target-env vulkan1.1 -I. -o RtSunWorldPrep.spv RtSunWorldPrep.frag
#version 450
#extension GL_GOOGLE_include_directive : enable
#extension GL_EXT_samplerless_texture_functions : require
#include "Common.glsl"

layout(set = 1, binding = 0) uniform texture2D t_depth;        // TESR_DepthBuffer (viewZ / farZ, combined)
layout(set = 1, binding = 1) uniform texture2D t_normals;      // TESR_NormalsBuffer (viewNormal * 0.5 + 0.5, combined)
layout(set = 1, binding = 2) uniform texture2D t_worldLinear;  // TESR_DeferredDepthLinear (world-only viewZ in units)
layout(set = 1, binding = 3) uniform texture2D t_vmDepth;      // TESR_DepthBufferViewModel (raw device depth)

layout(push_constant) uniform Push {
    vec4 params;    // x farZ, y invP00 (1 / P._11), z invP11 (1 / P._22), w reversedZ (1.0 or 0.0)
    vec4 rect;      // x rw, y rh, z 1/rw, w 1/rh
} pc;

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o_depth;
layout(location = 1) out vec4 o_normal;

vec3 viewPosAt(ivec2 px, float vz) {
    vec2 u = (vec2(px) + 0.5) * pc.rect.zw;
    return vec3((2.0 * u.x - 1.0) * pc.params.y, (1.0 - 2.0 * u.y) * pc.params.z, 1.0) * vz;
}

void main() {
    const ivec2 px = ivec2(gl_FragCoord.xy);
    const ivec2 maxPx = max(ivec2(pc.rect.xy) - ivec2(1), ivec2(0));
    const ivec2 cpx = clamp(px, ivec2(0), maxPx);

    const float combLin = texelFetch(t_depth, cpx, 0).r;
    const vec4 combN = texelFetch(t_normals, cpx, 0);

    const float vmRaw = texelFetch(t_vmDepth, cpx, 0).r;
    const bool isVm = (pc.params.w > 0.5) ? (vmRaw > 0.0) : (vmRaw < 0.99999);
    if (!isVm) {
        o_depth = vec4(combLin, 0.0, 0.0, 1.0);
        o_normal = combN;
        return;
    }

    const float farZ = max(pc.params.x, 100.0);
    const float wz = texelFetch(t_worldLinear, cpx, 0).r;
    if (!(wz > 0.5) || wz >= farZ * 0.999) {
        o_depth = vec4(1.0, 0.0, 0.0, 1.0);
        o_normal = vec4(0.5, 0.5, 0.0, 1.0);
        return;
    }

    o_depth = vec4(clamp(wz / farZ, 0.0, 1.0), 0.0, 0.0, 1.0);

    // Reconstruct world geometric view-space normal behind the viewmodel (matches RtSunShadow.comp traceFixes)
    const ivec2 prPx = min(cpx + ivec2(1, 0), maxPx);
    const ivec2 plPx = max(cpx - ivec2(1, 0), ivec2(0));
    const ivec2 pdPx = min(cpx + ivec2(0, 1), maxPx);
    const ivec2 puPx = max(cpx - ivec2(0, 1), ivec2(0));

    const float zr = texelFetch(t_worldLinear, prPx, 0).r;
    const float zl = texelFetch(t_worldLinear, plPx, 0).r;
    const float zd = texelFetch(t_worldLinear, pdPx, 0).r;
    const float zu = texelFetch(t_worldLinear, puPx, 0).r;

    const vec3 P  = viewPosAt(cpx, wz);
    const vec3 dx = (abs(zr - wz) < abs(wz - zl)) ? (viewPosAt(prPx, zr) - P) : (P - viewPosAt(plPx, zl));
    const vec3 dy = (abs(zd - wz) < abs(wz - zu)) ? (viewPosAt(pdPx, zd) - P) : (P - viewPosAt(puPx, zu));
    vec3 nView = cross(dy, dx);
    const float nLen2 = dot(nView, nView);
    if (nLen2 > 1.0e-12) {
        nView *= inversesqrt(nLen2);
        if (dot(nView, P) > 0.0) nView = -nView; // face camera (-Z in view space)
    } else {
        nView = vec3(0.0, 0.0, -1.0);
    }
    o_normal = vec4(nView * 0.5 + 0.5, 1.0);
}
