// Alpha-tested bindless fragment shader for 3D reflection world cubemap (matches ReflCube.pso.hlsl a < 0.5).
// Build: glslangValidator -V --target-env vulkan1.2 -o GpuReflCubeAlpha.frag.spv GpuReflCubeAlpha.frag
#version 450
#extension GL_EXT_nonuniform_qualifier : require

layout(set = 0, binding = 0) uniform sampler u_samplers[4];
layout(set = 0, binding = 1) uniform texture2D u_textures[];

// psConsts[0..20]: sunDir, sunColor, ambient, skyTop, skyHorizon, lampPos[0..7], lampColor[0..7]
layout(set = 1, binding = 3, std430) readonly buffer ReflCubeParamsBuf { vec4 p[21]; } rc;

layout(location = 0) in vec4 v_worldN_dist;
layout(location = 1) in vec2 v_uv;
layout(location = 2) in vec3 v_relPos;
layout(location = 3) flat in uvec2 v_texSlots;
layout(location = 4) in vec3 v_vcol;

layout(location = 0) out vec4 o_color;

void main() {
    vec3 albedo = vec3(0.25);
    if (v_texSlots.x != 0u) {
        vec4 diffuse = texture(sampler2D(u_textures[nonuniformEXT(v_texSlots.x)], u_samplers[0]), v_uv, 1.0);
        if (diffuse.a < 0.5) discard;
        albedo = pow(max(diffuse.rgb, vec3(0.0)), vec3(2.2));
    }
    albedo *= v_vcol;

    float nLen2 = dot(v_worldN_dist.xyz, v_worldN_dist.xyz);
    vec3 N = nLen2 > 1.0e-4 ? v_worldN_dist.xyz * inversesqrt(nLen2) : vec3(0.0, 0.0, 1.0);

    vec3 direct = rc.p[1].rgb * (rc.p[0].w * clamp(dot(N, rc.p[0].xyz), 0.0, 1.0));
    vec3 hemi = mix(rc.p[2].rgb * 0.65, rc.p[2].rgb + rc.p[3].rgb * 0.55, N.z * 0.5 + 0.5);

    vec3 lamps = vec3(0.0);
    for (int i = 0; i < 8; i++) {
        if (float(i) >= rc.p[4].w) break;
        vec3 d = rc.p[5 + i].xyz - v_relPos;
        float d2 = dot(d, d);
        float att = clamp(1.0 - d2 * rc.p[5 + i].w, 0.0, 1.0);
        att *= att;
        vec3 L = d * inversesqrt(max(d2, 1.0e-4));
        float NdotL = clamp(dot(N, L) * 0.75 + 0.25, 0.0, 1.0);
        lamps += rc.p[13 + i].rgb * (att * NdotL);
    }

    vec3 glow = vec3(0.0);
    if (v_texSlots.y != 0u) {
        glow = albedo * pow(max(texture(sampler2D(u_textures[nonuniformEXT(v_texSlots.y)], u_samplers[0]), v_uv, 2.0).rgb, vec3(0.0)), vec3(2.2)) * 2.0;
    }

    vec3 lit = albedo * (direct + hemi + lamps) + glow;
    float fogT = clamp((v_worldN_dist.w - rc.p[1].w) * rc.p[2].w, 0.0, 1.0);
    lit = mix(lit, rc.p[4].rgb, fogT * 0.85);
    lit = clamp(lit, vec3(0.0), vec3(16.0));
    o_color = vec4(lit, clamp(v_worldN_dist.w, 16.0, 16384.0));
}
