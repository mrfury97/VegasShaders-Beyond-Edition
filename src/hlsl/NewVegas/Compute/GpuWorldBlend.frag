// Fragment shader for Phase D2 single-target order-independent static blended overlays.
// Push constant params.x: 0 = alpha, 1 = addPremul (SRC_ALPHA/ONE), 2 = addStraight (ONE/ONE), 3 = multiply.
#version 450
#extension GL_GOOGLE_include_directive : enable
#extension GL_EXT_nonuniform_qualifier : enable
#define GW_STAGE_FRAG
#include "GpuWorldCommon.glsl"

layout(set = 0, binding = 0) uniform sampler u_samplers[];
layout(set = 0, binding = 1) uniform texture2D u_textures[];

layout(set = 1, binding = 0, std430) readonly buffer FrameBuf     { GpuWorldFrame f; };
layout(set = 1, binding = 1, std430) readonly buffer InstancesBuf { GpuWorldInstance instances[]; };

layout(push_constant) uniform PushConsts {
    uvec4 params; // x = blendMode (0=alpha, 1=addPremul, 2=addStraight, 3=multiply)
} pc;

layout(location = 0) in vec3 v_worldPos;
layout(location = 1) in vec2 v_uv;
layout(location = 2) in vec4 v_color;
layout(location = 3) flat in uint v_instIdx;

layout(location = 0) out vec4 o_color;

void main() {
    const GpuWorldInstance inst = instances[v_instIdx];
    const uint flags = inst.geom.w;
    const uint mode = pc.params.x;

    uint smpIdx = 0u;
    if ((flags & GW_FLAG_CLAMP_U) != 0u) smpIdx |= 1u;
    if ((flags & GW_FLAG_CLAMP_V) != 0u) smpIdx |= 2u;

    vec4 texCol = vec4(1.0);
    if (inst.tex.x != 0u) {
        const float mipBias = f.texParams.x;
        const float mipScale = exp2(mipBias);
        texCol = textureGrad(sampler2D(u_textures[nonuniformEXT(inst.tex.x)], u_samplers[nonuniformEXT(smpIdx)]),
                             v_uv, dFdx(v_uv) * mipScale, dFdy(v_uv) * mipScale);
    }

    const bool hasVColor = (flags & GW_FLAG_HAS_VCOLOR) != 0u;
    vec3 rgb = hasVColor ? (texCol.rgb * v_color.rgb) : texCol.rgb;
    float alpha = (hasVColor ? (texCol.a * v_color.a) : texCol.a) * inst.bmax.w;

    const vec3 emitCol = vec3(inst.matParams.z, inst.matParams.w, inst.matParams2.x);
    if (any(greaterThan(emitCol, vec3(0.0)))) {
        rgb *= emitCol;
    }

    if ((flags & GW_FLAG_ALPHA_TEST) != 0u && alpha < inst.bmin.w) {
        discard;
    }

    if (f.fogColor.w > 0.5) {
        const float dist = length(v_worldPos);
        const float rawFog = clamp((dist - f.fogParams.x) * f.fogParams.y, 0.0, 1.0);
        const float fogAmt = (rawFog > 0.0) ? pow(rawFog, max(f.fogParams.z, 1.0e-4)) : 0.0;
        if (mode == 0u) {
            rgb = mix(rgb, f.fogColor.rgb, fogAmt);
        } else if (mode == 1u || mode == 2u) {
            rgb *= (1.0 - fogAmt);
        } else {
            rgb = mix(rgb, vec3(1.0), fogAmt);
        }
    }

    const float gamma = f.ambientColor.w;
    if (f.misc.z > 0.5 && gamma > 1.0) {
        rgb = pow(max(rgb, vec3(0.0)), vec3(gamma));
    }

    if (mode == 1u) {
        // FNV SRC_ALPHA/ONE additive rendered with DXVK ONE/ONE pipeline.
        rgb *= clamp(alpha, 0.0, 1.0);
    }

    o_color = vec4(max(rgb, vec3(0.0)), clamp(alpha, 0.0, 1.0));
}
