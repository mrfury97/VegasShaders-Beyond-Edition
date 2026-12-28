// Programmable vertex-pulling shader for GPU-driven vanilla grass cards (1.9-gpuworld).
// Build: glslangValidator -V --target-env vulkan1.2 -o GpuGrassCard.vert.spv GpuGrassCard.vert
#version 450
#extension GL_GOOGLE_include_directive : enable
#include "GpuGrassCardCommon.glsl"

layout(set = 1, binding = 0, std430) readonly buffer FrameBuf    { GpuGrassFrame f; };
layout(set = 1, binding = 1, std430) readonly buffer BatchBuf    { GpuGrassBatch batches[]; };
layout(set = 1, binding = 2, std430) readonly buffer TuftBuf     { vec4 tufts[]; };
layout(set = 1, binding = 3, std430) readonly buffer VisBuf      { GpuGrassVisibleTuft vis[]; };
layout(set = 1, binding = 4, std430) readonly buffer VertexBuf   { GpuWorldVertex vertices[]; };

layout(location = 0) out vec3 v_worldPos;
layout(location = 1) out vec3 v_lightNormal;
layout(location = 2) out vec2 v_uv;
layout(location = 3) out vec4 v_color;
layout(location = 4) out vec4 v_amount;       // x = lightScale, y = lightScale*ndotl*addl, z = lightScale*addl, w = translucentF
layout(location = 5) out vec4 v_fogAndFade;   // xyz = stored fogColor, w = fade
layout(location = 6) out float v_fogAmt;
layout(location = 7) out vec3 v_ambSky;
layout(location = 8) flat out uint v_batchIdx;
layout(location = 9) out vec4 v_canopy;         // xyz = canopyAO * tuftVarTint, w = rootAo
layout(location = 10) out float v_hFrac;        // normalized root-to-tip height (0=root, 1=tip)

vec3 LinColorVS(vec3 c, float gamma) {
    return (gamma > 1.0) ? pow(max(c, vec3(0.0)), vec3(gamma)) : c;
}
vec3 SkyAmbientVS(vec3 N, float valid, float gamma) {
    if (valid <= 0.0 || f.pbrMisc.w <= 0.0) return vec3(0.0);
    const vec3 E = f.skySH[0].rgb
                 + f.skySH[1].rgb * N.y
                 + f.skySH[2].rgb * N.z
                 + f.skySH[3].rgb * N.x
                 + f.skySH[4].rgb * (N.x * N.y)
                 + f.skySH[5].rgb * (N.y * N.z)
                 + f.skySH[6].rgb * (3.0 * N.z * N.z - 1.0)
                 + f.skySH[7].rgb * (N.x * N.z)
                 + f.skySH[8].rgb * (N.x * N.x - N.y * N.y);
    return ((gamma > 1.0) ? pow(max(E, vec3(0.0)), vec3(0.5 * gamma)) : sqrt(max(E, vec3(0.0)))) * f.pbrMisc.w * valid;
}

float FoliageTranslucency(vec3 N, vec3 lback, vec3 pt, vec3 lsun) {
    const vec3 V = -pt / max(length(pt), 1.0e-6);
    const float backLit = clamp(-dot(N, lback), 0.0, 1.0);
    const float alignV = pow(clamp(dot(V, -lsun), 0.0, 1.0), max(f.translucency.y, 1.0e-4));
    const float gateF = clamp(lsun.z * f.translucency.z, 0.0, 1.0);
    return f.translucency.x * backLit * alignV * gateF;
}

void main() {
    const uint visIdx = uint(gl_InstanceIndex);
    const uint vtxIdx = uint(gl_VertexIndex);
    if (visIdx >= f.limits.x || vtxIdx >= 8388608u) {
        gl_Position = vec4(2.0, 2.0, 0.5, 1.0);
        v_worldPos = vec3(0.0); v_lightNormal = vec3(0.0, 0.0, 1.0);
        v_uv = vec2(0.0); v_color = vec4(1.0); v_amount = vec4(0.0);
        v_fogAndFade = vec4(0.0); v_fogAmt = 0.0; v_ambSky = vec3(0.0); v_batchIdx = 0u;
        v_canopy = vec4(1.0);
        v_hFrac = 1.0;
        return;
    }

    const GpuGrassVisibleTuft vinfo = vis[visIdx];
    const GpuGrassBatch batch = batches[vinfo.data.x];
    const vec4 inst = tufts[vinfo.data.y];
    const float fade = uintBitsToFloat(vinfo.data.z);
    const vec2 packedW = unpackHalf2x16(vinfo.data.w);
    const float thinWiden = max(packedW.x, 1.0);
    const uint ring = uint(clamp(floor(packedW.y + 0.5), 0.0, 3.0));
    const bool isFarLod = (ring >= 3u);
    const GpuWorldVertex vert = vertices[vtxIdx];

    // Unpack D3DCOLOR (A<<24 | R<<16 | G<<8 | B)
    const uint c = vert.color;
    const bool hasVCol = (batch.geom.w & 8u) != 0u;
    const vec4 vcol = hasVCol ? vec4(
        float((c >> 16u) & 0xFFu) / 255.0,
        float((c >> 8u)  & 0xFFu) / 255.0,
        float(c          & 0xFFu) / 255.0,
        float((c >> 24u) & 0xFFu) / 255.0) : vec4(1.0);

    const vec3 relPos = inst.xyz - f.camPos.xyz;
    vec3 posW, lightN;
    float lightScale, bendReach;
    ComputeGrassLocalOffset(inst, relPos, batch, f, vert, vcol.a, thinWiden, isFarLod, posW, lightN, lightScale, bendReach);

    const vec3 wp = posW + relPos;
    const vec4 clip = vec4(
        dot(f.vpRows[0].xyz, wp) + f.vpRows[0].w,
        dot(f.vpRows[1].xyz, wp) + f.vpRows[1].w,
        dot(f.vpRows[2].xyz, wp) + f.vpRows[2].w,
        dot(f.vpRows[3].xyz, wp) + f.vpRows[3].w);

    if (f.hizDim.z > 0.5 && f.hizDim.w > 0.5) {
        const vec2 halfPxClip = vec2(1.0 / f.hizDim.z, 1.0 / f.hizDim.w) * clip.w;
        gl_Position = vec4(clip.x + halfPxClip.x, -clip.y + halfPxClip.y, clip.z, clip.w);
    } else {
        gl_Position = vec4(clip.x, -clip.y, clip.z, clip.w);
    }

    // Phase 4 + Phase B: Richer root-to-tip canopy AO anchored on mid/far hillsides + per-tuft micro-variation
    const vec2 hz = unpackHalf2x16(floatBitsToUint(batch.lodBatch.z));
    const float hFrac = clamp((vert.pz - hz.x) / max(hz.y, 1.0), 0.0, 1.0);
    const float instDist = length(relPos);
    const float distRelax = smoothstep(3500.0, 8500.0, instDist);
    const float baseAo = mix(0.32, 1.0, pow(smoothstep(0.0, 0.78, hFrac), 0.75));
    const float rootAo = mix(baseAo, 1.0, distRelax * 0.18);

    const ivec3 tuftCell = ivec3(floor(inst.xyz * 0.25));
    const float hVar1 = HashUnit3(tuftCell);
    const float hVar2 = HashUnit3(tuftCell + ivec3(17, 53, 97));
    const float varLuma = mix(0.92, 1.08, hVar1);
    const vec3  varTint = mix(vec3(0.96, 1.02, 0.96), vec3(1.04, 0.99, 0.95), hVar2) * varLuma;

    const vec3 sunDir = f.sunDir.xyz;
    float ndotl = clamp(dot(sunDir, lightN), 0.0, 1.0);
    float transF = 0.0;
    if (f.translucency.x > 0.0) {
        transF = FoliageTranslucency(lightN, sunDir, wp, sunDir) * smoothstep(0.18, 0.88, hFrac);
        ndotl += transF;
    }

    float fogAmt = 0.0;
    if (f.fogColor.w > 0.5) {
        const float fogDepth = (f.limits.z != 0u) ? (clip.w - clip.z) : clip.z;
        const float dist = length(vec3(clip.xy, fogDepth));
        const float rawFog = clamp((dist - f.fogParams.x) * f.fogParams.y, 0.0, 1.0);
        fogAmt = (rawFog > 0.0) ? pow(rawFog, max(f.fogParams.z, 1.0e-4)) : 0.0;
    }

    const float gamma = f.ambientColor.w;
    const vec3 linVcol = hasVCol ? LinColorVS(vcol.rgb, gamma) : vec3(1.0);
    const vec3 sunColVS = hasVCol ? (linVcol * f.linSunBase.xyz) : f.linSunBase.xyz;
    const float sunLumVS = hasVCol ? dot(sunColVS, vec3(0.2126, 0.7152, 0.0722)) : f.linSunBase.w;
    const float sunNightScaleVS = mix(1.0, f.brightness.y, clamp(1.0 - sunLumVS * 2.5, 0.0, 1.0));

    const vec3 baseN = normalize(lightN + vec3(0.0, 0.0, 1.0e-7));
    const vec3 skyN = normalize(mix(baseN, vec3(0.0, 0.0, 1.0), 0.15));
    const float skyScale = (f.sunColor.w > 0.5) ? lightScale : 1.0;
    const float bendDbg = bendReach * f.materialParams.w;
    const vec3 linAmb = (bendDbg <= 0.0)
        ? f.linAmbBase.xyz
        : LinColorVS(mix(f.ambientColor.rgb, vec3(1.0, 0.0, 0.0), bendDbg) * f.pbrMisc.z, gamma);

    const float addlX = f.sunDir.w;
    v_worldPos    = wp;
    v_lightNormal = lightN;
    v_uv          = vec2(vert.u, vert.v);
    v_color       = vec4(linVcol, sunNightScaleVS);
    v_amount      = vec4(lightScale, lightScale * ndotl * addlX, lightScale * addlX, transF);
    v_fogAndFade  = vec4(f.fogColor.rgb, fade);
    v_fogAmt      = fogAmt;
    v_ambSky      = (linAmb * lightScale + SkyAmbientVS(skyN, skyScale, gamma)) * f.brightness.y;
    v_batchIdx    = (vinfo.data.x & 0x1FFFFFFFu) | ((ring & 3u) << 29u) | (isFarLod ? 0x80000000u : 0u);
    v_canopy      = vec4(varTint * rootAo, rootAo);
    v_hFrac       = hFrac;
}
