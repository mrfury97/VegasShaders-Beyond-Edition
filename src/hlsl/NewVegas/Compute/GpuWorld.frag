// Bindless GBufferV2 + ambient/emissive/fog writer for GPU-driven static world meshes (1.9-gpuworld).
// Build: glslangValidator -V --target-env vulkan1.2 -o GpuWorld.frag.spv GpuWorld.frag
#version 450
#extension GL_GOOGLE_include_directive : enable
#extension GL_EXT_nonuniform_qualifier : require
#define GW_STAGE_FRAG 1
#include "GpuWorldCommon.glsl"
#ifdef GPU_WORLD_OPAQUE
layout(early_fragment_tests) in;
#endif

layout(set = 0, binding = 0) uniform sampler u_samplers[4];
layout(set = 0, binding = 1) uniform texture2D u_textures[];
layout(set = 0, binding = 2) uniform textureCube u_cubes[];

layout(set = 1, binding = 0, std430) readonly buffer FrameBuf     { GpuWorldFrame f; };
layout(set = 1, binding = 1, std430) readonly buffer InstancesBuf { GpuWorldInstance instances[]; };
layout(set = 1, binding = 4, std430) readonly buffer MaterialsBuf { GpuMaterialDesc materials[]; };

layout(push_constant) uniform Push {
    uvec4 params; // x = passTag (1 = Pass1, 2 = Pass2)
} pc;

layout(location = 0) in vec3 v_worldPos;
layout(location = 1) in vec3 v_smoothNormal;
layout(location = 2) in vec4 v_tangent;
layout(location = 3) in vec2 v_uv;
layout(location = 4) in vec4 v_color;
layout(location = 5) flat in uint v_instIdx;
layout(location = 6) in vec4 v_splat;

layout(location = 0) out vec4 o_color;
layout(location = 1) out vec4 o_albedo;
layout(location = 2) out vec4 o_material;
layout(location = 3) out vec4 o_normal;

#include "GpuWorldBindless.glsl"

float dustHash(vec2 p) {
    vec3 p3 = fract(p.xyx * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

float dustNoise(vec2 p) {
    const vec2 i = floor(p);
    const vec2 f = fract(p);
    const vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(mix(dustHash(i), dustHash(i + vec2(1.0, 0.0)), u.x),
               mix(dustHash(i + vec2(0.0, 1.0)), dustHash(i + vec2(1.0)), u.x), u.y);
}

vec3 dustCover(vec3 albedo, vec3 worldN, vec3 camRelPos) {
    if (f.dustData.x <= 0.0 || worldN.z <= f.dustData.z) return albedo;
    const float up = smoothstep(f.dustData.z, f.dustData.w, worldN.z);
    float patches = 1.0;
    if (f.dustColor.w > 0.0) {
        const vec2 w = (camRelPos.xy + f.dustOrigin.xy) * f.dustData.y;
        float noise = dustNoise(w) * 0.7 + dustNoise(w * 4.3 + 11.7) * 0.3;
        if (f.dustOrigin.w > 0.0)
            noise *= mix(1.0, mix(0.3, 1.5, dustNoise(w * 0.19 + 5.3)), f.dustOrigin.w);
        patches = mix(1.0, clamp(noise * 2.4 - 0.7, 0.0, 1.0), f.dustColor.w);
    }
    const float cover = clamp(up * patches * f.dustData.x, 0.0, 1.0);
    const float aLum = dot(albedo, vec3(0.2126, 0.7152, 0.0722));
    const float dLum = max(dot(f.dustColor.rgb, vec3(0.2126, 0.7152, 0.0722)), 1.0e-3);
    const float detail = aLum / dLum;
    return mix(albedo, f.dustColor.rgb * mix(1.0, clamp(detail, 0.25, 2.0), 0.33), cover);
}

vec2 encodeNormal(vec3 n) {
    n /= max(abs(n.x) + abs(n.y) + abs(n.z), 1.0e-6);
    vec2 e = n.xy;
    if (n.z < 0.0) e = (1.0 - abs(e.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    return e;
}

vec3 skyAmbientRadiance(vec3 N) {
    vec3 E = f.skySH[0].rgb
           + f.skySH[1].rgb * N.y
           + f.skySH[2].rgb * N.z
           + f.skySH[3].rgb * N.x
           + f.skySH[4].rgb * (N.x * N.y)
           + f.skySH[5].rgb * (N.y * N.z)
           + f.skySH[6].rgb * (3.0 * N.z * N.z - 1.0)
           + f.skySH[7].rgb * (N.x * N.z)
           + f.skySH[8].rgb * (N.x * N.x - N.y * N.y);
    return sqrt(max(E, vec3(0.0)));
}

vec3 skyTerrainRadiance(vec3 N) {
    vec3 E = f.terrainSkySH[0].rgb
           + f.terrainSkySH[1].rgb * N.y
           + f.terrainSkySH[2].rgb * N.z
           + f.terrainSkySH[3].rgb * N.x
           + f.terrainSkySH[4].rgb * (N.x * N.y)
           + f.terrainSkySH[5].rgb * (N.y * N.z)
           + f.terrainSkySH[6].rgb * (3.0 * N.z * N.z - 1.0)
           + f.terrainSkySH[7].rgb * (N.x * N.z)
           + f.terrainSkySH[8].rgb * (N.x * N.x - N.y * N.y);
    return sqrt(max(E, vec3(0.0)));
}

float macroHash(vec2 p) {
    vec3 p3 = fract(p.xyx * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

float macroNoise(vec2 p) {
    const vec2 i = floor(p);
    const vec2 g = fract(p);
    const vec2 u = g * g * (3.0 - 2.0 * g);
    return mix(mix(macroHash(i), macroHash(i + vec2(1.0, 0.0)), u.x),
               mix(macroHash(i + vec2(0.0, 1.0)), macroHash(i + vec2(1.0)), u.x), u.y);
}

vec3 macroVary(vec3 color, vec2 worldXY) {
    if (f.terrainMacro.x <= 0.0) return color;
    const vec2 w = worldXY * f.terrainMacro.y;
    const float brightness = clamp(((macroNoise(w) * 0.65 + macroNoise(w * 3.7 + 17.3) * 0.35) - 0.5) * 3.0, -1.0, 1.0);
    const float tint = clamp((macroNoise(w * 0.37 + 5.1) - 0.5) * 2.5, -1.0, 1.0);
    if (f.terrainMacro.x > 1.5) return vec3(0.25 + 0.2 * brightness);
    const vec3 varied = color * exp2(brightness * f.terrainMacro.z + tint * f.terrainMacro.w * vec3(0.6, 0.05, -0.6));
    return mix(color, max(varied, vec3(0.0)), clamp(f.terrainMacro.x, 0.0, 1.0));
}

void main() {
    // Hoist all implicit screen-space derivatives before any conditional discard.
    const vec3 dp1 = dFdx(v_worldPos);
    const vec3 dp2 = dFdy(v_worldPos);
    const vec2 duv1 = dFdx(v_uv);
    const vec2 duv2 = dFdy(v_uv);
    const float mipBias = f.texParams.x;
    const float objGradScale = exp2(mipBias);
    const vec2 objGx = duv1 * objGradScale;
    const vec2 objGy = duv2 * objGradScale;

    const GpuWorldInstance inst = instances[v_instIdx];
    const uint flags = inst.geom.w;

    const bool twoSided    = (flags & GW_FLAG_TWO_SIDED) != 0u;
    const bool alphaTest   = (flags & GW_FLAG_ALPHA_TEST) != 0u;
    const bool hasSpec     = (flags & GW_FLAG_SPECULAR) != 0u;
    const bool hasSun      = (flags & GW_FLAG_HAS_SUN) != 0u;
    const bool clampU      = (flags & GW_FLAG_CLAMP_U) != 0u;
    const bool clampV      = (flags & GW_FLAG_CLAMP_V) != 0u;
    const bool noHighlight = (flags & GW_FLAG_NO_HIGHLIGHT) != 0u;
    const bool hasVColor   = (flags & GW_FLAG_HAS_VCOLOR) != 0u;
    const bool isExterior  = (flags & GW_FLAG_IS_EXTERIOR) != 0u;
    const bool hasGlow     = (flags & GW_FLAG_HAS_GLOW) != 0u;
    const uint matCls         = (flags >> 8u) & 0xFu;
    const bool isTerrainSplat = (matCls == 4u) && ((flags & GW_FLAG_SKINNED) == 0u);
    const bool isOuterGrass   = (f.camWorldPos.w > 0.5) && ((flags & GW_FLAG_SKINNED) == 0u) && ((flags & GW_FLAG_OUTER_GRASS) != 0u);
    const bool isOuterBush    = (f.camWorldPos.w > 0.5) && ((flags & GW_FLAG_SKINNED) == 0u) && ((flags & GW_FLAG_OUTER_BUSH) != 0u);
    const bool isOuterWater   = (f.camWorldPos.w > 0.5) && ((flags & GW_FLAG_SKINNED) == 0u) && ((flags & GW_FLAG_OUTER_WATER) != 0u);
    const uint smpIdx         = (clampU ? 1u : 0u) | (clampV ? 2u : 0u);

#ifndef GPU_WORLD_OPAQUE
    const vec2 vpos = gl_FragCoord.xy - vec2(0.5);
    const bool ditherDrop = evalOuterOrFadeDiscard(f, inst, v_worldPos, vpos, isTerrainSplat, isOuterWater, isOuterGrass, isOuterBush);
    if (isTerrainSplat || isOuterWater) {
        if (ditherDrop) discard;
    }
#endif

    if (isOuterWater) {
        const float dist = length(v_worldPos);
        const vec3 V = safeNormalize(-v_worldPos, vec3(0.0, 0.0, 1.0));
        const vec2 wXY = v_worldPos.xy + f.camWorldPos.xy;
        const float t = f.texParams.z;
        vec2 waveXY = vec2(0.0);
        if (inst.tex.y != 0u) {
            const vec2 w1x = dp1.xy * (0.0018 * objGradScale);
            const vec2 w1y = dp2.xy * (0.0018 * objGradScale);
            const vec2 w2x = dp1.xy * (0.0041 * objGradScale);
            const vec2 w2y = dp2.xy * (0.0041 * objGradScale);
            const vec3 n1 = sampleBindlessGrad(inst.tex.y, 0u, wXY * 0.0018 + vec2( 0.014,  0.029) * t, w1x, w1y).xyz * 2.0 - 1.0;
            const vec3 n2 = sampleBindlessGrad(inst.tex.y, 0u, wXY * 0.0041 + vec2(-0.026, -0.017) * t, w2x, w2y).xyz * 2.0 - 1.0;
            waveXY = (n1.xy * 0.65 + n2.xy * 0.35);
        }
        const float waveAmp = mix(0.30, 0.10, smoothstep(6000.0, 36000.0, dist));
        const vec3 smoothN = vec3(0.0, 0.0, 1.0);
        const vec3 shadeN  = safeNormalize(vec3(waveXY * waveAmp, 1.0), smoothN);

        const float gamma = f.ambientColor.w;
        const float invGamma = f.fogParams.w;
        const vec3 deepRaw = vec3(inst.matParams.z, inst.matParams.w, inst.matParams2.x);
        const bool hasShallow = (v_color.r < 0.99 || v_color.g < 0.99 || v_color.b < 0.99);
        const vec3 shallowRaw = hasShallow ? v_color.rgb : clamp(deepRaw * 1.8, vec3(0.0), vec3(1.0));
        const vec3 shallowLin = (gamma > 1.0) ? pow(max(shallowRaw, vec3(0.0)), vec3(gamma)) : shallowRaw;
        const vec3 deepLin    = (gamma > 1.0) ? pow(max(deepRaw,    vec3(0.0)), vec3(gamma)) : deepRaw;
        const vec3 waterBody  = mix(shallowLin, deepLin, smoothstep(0.0, 0.85, clamp(v_color.a, 0.0, 1.0)));

        const float NdotV = clamp(dot(shadeN, V), 0.0, 1.0);
        const float reflScale = clamp(f.texParams.w, 0.25, 1.25);
        const float fresnel = clamp((0.02 + 0.98 * pow(clamp(1.0 - NdotV, 0.0, 1.0), 5.0)) * reflScale, 0.02, 0.95);
        vec3 R = reflect(-V, shadeN);
        R.z = max(R.z, 0.03);
        R = safeNormalize(R, vec3(0.0, 0.0, 1.0));
        vec3 skyRefl = skyAmbientRadiance(R);
        if (gamma > 1.0) skyRefl = pow(max(skyRefl, vec3(0.0)), vec3(gamma));
        vec3 skyUp = skyAmbientRadiance(smoothN);
        if (gamma > 1.0) skyUp = pow(max(skyUp, vec3(0.0)), vec3(gamma));
        const vec3 amb = f.ambientColor.rgb * f.misc2.x + ((isExterior && f.sunDir.w > 0.0) ? skyUp * f.sunDir.w : vec3(0.0));
        vec3 lighting = mix(waterBody * amb, skyRefl * 1.15, fresnel);
        if (dot(f.sunDir.xyz, f.sunDir.xyz) > 1.0e-6) {
            const vec3 Lsun = safeNormalize(f.sunDir.xyz, vec3(0.0, 0.0, 1.0));
            if (Lsun.z > 0.02) {
                const vec3 Hsun = safeNormalize(Lsun + V, shadeN);
                const float sunGlint = pow(max(dot(shadeN, Hsun), 0.0), 192.0) * smoothstep(0.02, 0.15, Lsun.z) * (0.45 * reflScale);
                lighting += max(skyRefl, vec3(0.35)) * sunGlint;
            }
        }

        vec3 shaded = (gamma > 1.0) ? pow(max(lighting, vec3(0.0)), vec3(invGamma)) : lighting;
        if (f.fogColor.w > 0.5) {
            const float rawFog = clamp((dist - f.fogParams.x) * f.fogParams.y, 0.0, 1.0);
            const float fogAmt = (rawFog > 0.0) ? pow(rawFog, max(f.fogParams.z, 1.0e-4)) : 0.0;
            shaded = mix(shaded, f.fogColor.rgb, fogAmt);
        }
        const int dbg = int(f.misc.y + 0.5);
        if (dbg == 1) shaded = vec3(0.15, 0.85, 0.95);
        else if (dbg == 2) shaded = (pc.params.x == 1u) ? vec3(0.15, 0.90, 0.25) : vec3(0.95, 0.85, 0.15);

        const vec3 outColor = (f.misc.z > 0.5 && gamma > 1.0) ? pow(max(shaded, vec3(0.0)), vec3(gamma)) : shaded;
        const vec2 shadeOct  = encodeNormal(shadeN);
        const vec2 smoothOct = encodeNormal(smoothN);
        const float waterRough = mix(0.055, 0.14, smoothstep(6000.0, 36000.0, dist));

        o_color    = vec4(outColor, 1.0);
        o_albedo   = vec4(waterBody * (1.0 - fresnel), 1.0);
        o_material = vec4(1.0 + 16.0, shadeOct.x, waterRough, shadeOct.y);
        o_normal   = vec4(smoothOct.x, smoothOct.y, min(dist, 65000.0), 1.0 + (48.0 * 3.0) / 1024.0);
        return;
    }

    vec4 diffSample = vec4(1.0);
    vec4 normSample = vec4(0.5, 0.5, 1.0, 0.0);
    bool hasNormTex = false;

    // Triangle-flipped smooth normal up front (used by Parallax tangent frame, ObjectDust, and GBuffer).
    const vec3 faceN = cross(dp1, dp2);
    const float lenN2 = dot(v_smoothNormal, v_smoothNormal);
    float tFlip = 1.0;
    vec3 smoothN;
    if (lenN2 >= 1.0e-6) {
        const vec3 rawN = v_smoothNormal * inversesqrt(lenN2);
        tFlip = triangleFlip(rawN, v_worldPos, faceN);
        smoothN = rawN * tFlip;
    } else {
        smoothN = safeNormalize(faceN * (dot(faceN, v_worldPos) > 0.0 ? -1.0 : 1.0), vec3(0.0, 0.0, 1.0));
    }

    const bool isParallax = !isTerrainSplat && ((flags & (GW_FLAG_SKINNED | GW_FLAG_PLANT_WIND)) == 0u) &&
                            ((flags & GW_FLAG_PARALLAX) != 0u) && (inst.tex.w != 0u) && (f.parallaxData.x > 0.0);
    vec2 objUV = v_uv;
    float parallaxH = -1.0;
    float baseAAKernel = 0.0;

    if (isTerrainSplat) {
        vec4 w = max(v_splat, vec4(0.0));
        const float wSum = w.x + w.y + w.z + w.w;
        w = (wSum > 1.0e-5) ? (w / wSum) : vec4(1.0, 0.0, 0.0, 0.0);
        const uvec4 dSlots = inst.tex;
        const uvec4 nSlots = floatBitsToUint(inst.matParams);

        const float terBias = mipBias - 1.0;
        const float terScale = exp2(terBias);
        const vec2 tgx = duv1 * terScale;
        const vec2 tgy = duv2 * terScale;
        const float varDist = length(v_worldPos);
        const float varBlend = (f.terrainVarData.x > 0.0)
            ? clamp((varDist - f.terrainVarData.z) / max(f.terrainVarData.w, 1.0), 0.0, 1.0)
            : 0.0;
        TerVarOffsets so;
        if (varBlend > 0.01) so = computeTerVarOffsets(v_uv, f.terrainVarData.x);

        vec3 dAccum = vec3(0.0);
        vec4 nAccum = vec4(0.0);
        float dW = 0.0;
        float nW = 0.0;
        for (int li = 0; li < 4; li++) {
            const float wi = w[li];
            const uint ds = dSlots[li];
            if (wi <= 0.004 || ds == 0u) continue;
            const uint ns = nSlots[li];
            vec3 dc;
            float sw = 1.0;
            if (varBlend > 0.01) {
                const vec4 s1 = sampleBindlessGrad(ds, 0u, v_uv + so.off1, tgx, tgy);
                const vec4 s2 = sampleBindlessGrad(ds, 0u, v_uv + so.off2, tgx, tgy);
                sw = terVarWeight(s1, s2, so.tap1W, f.terrainVarData.y);
                const vec3 dStoch = mix(s2.rgb, s1.rgb, sw);
                dc = (varBlend < 0.99) ? mix(sampleBindlessGrad(ds, 0u, v_uv, tgx, tgy).rgb, dStoch, varBlend) : dStoch;
            } else {
                dc = sampleBindlessGrad(ds, 0u, v_uv, tgx, tgy).rgb;
            }
            dAccum += dc * wi;
            dW += wi;
            if (ns != 0u) {
                vec4 nc;
                if (f.terrainVarExtra.x > 0.5 && varBlend > 0.01) {
                    const vec4 n1 = sampleBindlessGrad(ns, 0u, v_uv + so.off1, tgx, tgy);
                    const vec4 n2 = sampleBindlessGrad(ns, 0u, v_uv + so.off2, tgx, tgy);
                    const vec4 nStoch = mix(n2, n1, sw);
                    nc = (varBlend < 0.99) ? mix(sampleBindlessGrad(ns, 0u, v_uv, tgx, tgy), nStoch, varBlend) : nStoch;
                } else {
                    nc = sampleBindlessGrad(ns, 0u, v_uv, tgx, tgy);
                }
                nAccum += nc * wi;
                nW += wi;
            }
        }
        diffSample = vec4(dW > 1.0e-5 ? (dAccum / dW) : vec3(0.45, 0.39, 0.31), 1.0);
        if (nW > 1.0e-5) {
            normSample = nAccum / nW;
            hasNormTex = true;
        }
    } else {
        if (isParallax) {
            objUV = computeParallaxUV(v_worldPos, smoothN, dp1, dp2, duv1, duv2, v_uv, objGx, objGy, inst.tex.w, smpIdx, parallaxH);
        }
        if (inst.tex.x != 0u)
            diffSample = sampleBindlessGrad(inst.tex.x, smpIdx, objUV, objGx, objGy);
        if (inst.tex.y != 0u) {
            normSample = sampleBindlessGrad(inst.tex.y, smpIdx, objUV, objGx, objGy);
            hasNormTex = true;
            baseAAKernel = specularAAKernel(normSample.xyz * 2.0 - 1.0);
        }

#ifndef GPU_WORLD_OPAQUE
        bool cutDrop = false;
        if (alphaTest && inst.tex.x != 0u) {
            float alphaRefVal = 0.0;
            const vec2 texSz = vec2(textureSize(sampler2D(u_textures[nonuniformEXT(inst.tex.x)], u_samplers[0]), 0));
            const float cutAlpha = evalAlphaCutoutPreHash(f, inst, diffSample.a, v_color.a, mipBias, texSz, duv1, duv2, alphaRefVal);
            const float alphaFw = fwidth(cutAlpha);
            cutDrop = evalAlphaCutoutDiscard(f, flags, cutAlpha, alphaRefVal, alphaFw, vpos);
        }
        if (ditherDrop || cutDrop)
            discard;
#endif
    }

    // Canonical GpuMaterialDesc lookup (moved above albedoStored so Phase C FaceGen blends before gamma decode).
    const uint matIdx = (!isTerrainSplat && !isOuterWater && inst.matParams2.y > 0.5) ? uint(inst.matParams2.y + 0.5) : 0u;
    const GpuMaterialDesc mat = materials[matIdx];
    const uint matFlags = mat.meta.w;
    const bool isSkin = !isTerrainSplat && !isOuterWater && ((matFlags & GW_MAT_SKIN) != 0u);
    if (isSkin && ((matFlags & GW_MAT_FACEGEN) != 0u) && mat.env.x != 0u && mat.env.y != 0u) {
        // Exact SkinTemplate.hlsl:489 FaceGen blend: 2 * ((expand(fg0) + base) * (2 * fg1))
        const vec3 fg0 = sampleBindlessGrad(mat.env.x, smpIdx, objUV, objGx, objGy).rgb;
        const vec3 fg1 = sampleBindlessGrad(mat.env.y, smpIdx, objUV, objGx, objGy).rgb;
        diffSample.rgb = 2.0 * (((fg0 - 0.5) * 2.0 + diffSample.rgb) * (2.0 * fg1));
    }
    if (isSkin) {
        // UNOFFICIAL 2026-12-27: Automatic head-to-body skin color match ([Shaders.Skin.Main] MatchBodyToHead).
        const vec3 bodyMatch = vec3(inst.matParams.z, inst.matParams.w, inst.matParams2.x);
        if (bodyMatch.r > 0.01 && bodyMatch.g > 0.01 && bodyMatch.b > 0.01) {
            diffSample.rgb = clamp(diffSample.rgb * bodyMatch, vec3(0.0), vec3(1.5));
        }
    }

    const vec3 albedoStored = hasVColor ? (diffSample.rgb * v_color.rgb) : diffSample.rgb;
    const float gamma = f.ambientColor.w;
    const float invGamma = f.fogParams.w;
    vec3 baseColor = (gamma > 1.0) ? pow(max(albedoStored, vec3(0.0)), vec3(gamma)) : albedoStored;
    if (isSkin) {
        const float skinLum = dot(baseColor, vec3(0.2126, 0.7152, 0.0722));
        baseColor = max(mix(vec3(skinLum), baseColor, f.skinColor.x), vec3(0.0));
    }
    const float matClassPre = float((flags >> 8u) & 0xFu);
    const bool isActorGear = (matClassPre > 1.5 && matClassPre < 2.5) || ((flags & GW_FLAG_SKINNED) != 0u);
    if (isTerrainSplat) {
        baseColor = macroVary(baseColor, v_worldPos.xy + f.camWorldPos.xy);
    } else if (isOuterGrass) {
        // Match inner GpuGrassCard wetness darkening gently when world wetness is active
        if (f.vanillaBridge.w > 0.5) baseColor *= 0.80;
    } else if (!isSkin && !isActorGear && !isOuterBush && !isOuterWater && f.dustData.x > 0.0) {
        baseColor = dustCover(baseColor, smoothN, v_worldPos);
    }

    // Normal-mapped shading normal (object-space MSN when flagged, else tangent-space CapturedDerivFrame)
    vec3 shadeN = smoothN;
    vec3 skinWorldNsoft = smoothN;
    float fdSkinSoft = 1.0;
    if (hasNormTex) {
        if ((flags & GW_FLAG_SKINNED) == 0u && (flags & GW_FLAG_MODEL_SPACE_NORM) != 0u) {
            const vec3 msN = normSample.xyz * 2.0 - 1.0;
            const vec3 wMsn = vec3(dot(inst.row0.xyz, msN), dot(inst.row1.xyz, msN), dot(inst.row2.xyz, msN));
            const float msnLen2 = dot(wMsn, wMsn);
            if (msnLen2 > 1.0e-6) {
                shadeN = wMsn * inversesqrt(msnLen2);
                if (dot(shadeN, smoothN) < 0.0) shadeN = -shadeN;
            }
        } else {
            const vec3 tsN = normSample.xyz * 2.0 - 1.0;
            const vec3 dp2perp = cross(dp2, smoothN);
            const vec3 dp1perp = cross(smoothN, dp1);
            const vec3 t = dp2perp * duv1.x + dp1perp * duv2.x;
            const vec3 b = dp2perp * duv1.y + dp1perp * duv2.y;
            const float invmax = inversesqrt(max(max(dot(t, t), dot(b, b)), 1.0e-30));
            // Match CapturedDerivNormalFront: two-sided backfaces keep the tangent frame on front side and flip z.
            const vec3 nz = (twoSided && tFlip < 0.0) ? -smoothN : smoothN;
            shadeN = safeNormalize((t * tsN.x + b * tsN.y) * (-invmax) + nz * tsN.z, nz);
            if (isSkin && inst.tex.y != 0u) {
                // Exact SkinTemplate.hlsl:497 + SkinDeferred.hlsl:56-62: +2 mip bias blurred normal
                const vec3 nSoftTS = safeNormalize(sampleBindlessGrad(inst.tex.y, smpIdx, objUV, objGx * 4.0, objGy * 4.0).xyz * 2.0 - 1.0, vec3(0.0, 0.0, 1.0));
                const vec3 tsNnorm = safeNormalize(tsN, vec3(0.0, 0.0, 1.0));
                skinWorldNsoft = safeNormalize((t * nSoftTS.x + b * nSoftTS.y) * (-invmax) + nz * nSoftTS.z, nz);
                const float nr = length(tsNnorm.xy);
                if (nr >= 1.0e-3) {
                    const float np = dot(nSoftTS.xy, tsNnorm.xy) / nr;
                    const float nden = nr * nSoftTS.z + np * (1.0 - tsNnorm.z);
                    fdSkinSoft = (nden > 1.0e-5) ? clamp(np / nden, 0.0, 1.0) : 1.0;
                }
            }
        }
    }

    if (isSkin) {
        // Exact Skin.hlsl:91-106 + SkinAmbient:275-294 + SkinDeferred.hlsl:30-37 (DeferredSun/Lamps add direct light via FD_SKIN).
        const float skinWet = clamp(f.skinLook.y, 0.0, 1.0);
        const float skinRough = clamp(applySpecularAA(baseAAKernel, mix(f.skinMaterial.y, f.skinMaterial.y * 0.55, skinWet)), 0.08, 1.0);
        const vec3 dNx = dFdx(smoothN);
        const vec3 dNy = dFdy(smoothN);
        const float skinCurv = max(0.5 * (dot(dNx, dp1) / max(dot(dp1, dp1), 1.0e-8) + dot(dNy, dp2) / max(dot(dp2, dp2), 1.0e-8)), 0.0) / 14.2857;
        const float skinThin = clamp(skinCurv * 2.0, 0.0, 1.0);
        const float skinMask = hasNormTex ? clamp(normSample.a, 0.0, 1.0) : 0.5;
        const float mq = floor(skinMask * 31.0 + 0.5);
        const float cq = floor(sqrt(skinThin) * 23.0 + 0.5);
        const float bq = floor(clamp(fdSkinSoft, 0.0, 1.0) * 15.0 + 0.5);
        const float fdIdx = (mq * 24.0 + cq) * 16.0 + bq;
        const float fdOct = floor(fdIdx / 1024.0 + 1.0e-4);
        const float fdCode = 4.0 * exp2(fdOct) * (1.0 + (fdIdx - 1024.0 * fdOct) / 1024.0);

        vec3 skinFlat = f.ambientColor.rgb * f.misc2.x;
        if (f.skinColor.y > 0.0) {
            const float flatLum = dot(skinFlat, vec3(0.2126, 0.7152, 0.0722));
            if (flatLum > 1.0e-6) {
                const vec3 softFlat = pow(max(skinFlat, vec3(0.0)), vec3(f.skinColor.y));
                const float softLum = dot(softFlat, vec3(0.2126, 0.7152, 0.0722));
                if (softLum > 1.0e-6) skinFlat = softFlat * (flatLum / softLum);
            }
        }
        // UNOFFICIAL 2026-12-27: Decode gamma-encoded skyAmbientRadiance() with pow(..., gamma) matching
        // Skin.hlsl SkinAmbient() & world objects, and guard with isExterior. Without pow(..., gamma),
        // linear-lighting body/arm/hand skin received ~3x too much sky ambient + warm ground bounce vs D3D9 heads!
        vec3 skinSky = vec3(0.0);
        vec3 warmGround = vec3(0.0);
        if (isExterior && f.sunDir.w > 0.0) {
            vec3 skySharp = skyAmbientRadiance(shadeN);
            vec3 skySoft  = skyAmbientRadiance(skinWorldNsoft);
            if (gamma > 1.0) {
                skySharp = pow(max(skySharp, vec3(0.0)), vec3(gamma));
                skySoft  = pow(max(skySoft,  vec3(0.0)), vec3(gamma));
            }
            skySharp *= f.sunDir.w;
            skySoft  *= f.sunDir.w;
            skinSky = vec3(skySoft.r, mix(skySharp.g, skySoft.g, 0.6), mix(skySharp.b, skySoft.b, 0.3));
            const float skyLum = dot(skinSky, vec3(0.2126, 0.7152, 0.0722));
            const float groundW = clamp(0.55 - 0.55 * skinWorldNsoft.z, 0.0, 1.0);
            warmGround = vec3(1.05, 0.78, 0.58) * (skyLum * groundW * 0.55);
        }
        const vec3 skinLit = (skinFlat + skinSky + warmGround) * baseColor;
        vec3 skinShaded = (gamma > 1.0) ? pow(max(skinLit, vec3(0.0)), vec3(invGamma)) : skinLit;
        float skinFogKeep = 1.0;
        if (f.fogColor.w > 0.5) {
            const float distS = length(v_worldPos);
            const float rawFogS = clamp((distS - f.fogParams.x) * f.fogParams.y, 0.0, 1.0);
            const float fogAmtS = (rawFogS > 0.0) ? pow(rawFogS, max(f.fogParams.z, 1.0e-4)) : 0.0;
            skinShaded = mix(skinShaded, f.fogColor.rgb, fogAmtS);
            skinFogKeep = 1.0 - fogAmtS;
        }
        const int dbgS = int(f.misc.y + 0.5);
        if (dbgS == 1) skinShaded = vec3(0.15, 0.85, 0.95);
        else if (dbgS == 2) skinShaded = (pc.params.x == 1u) ? vec3(0.15, 0.90, 0.25) : vec3(0.95, 0.85, 0.15);
        const vec3 skinOut = (f.misc.z > 0.5 && gamma > 1.0) ? pow(max(skinShaded, vec3(0.0)), vec3(gamma)) : skinShaded;
        const vec2 sShadeOct = encodeNormal(shadeN);
        const vec2 sSmoothOct = encodeNormal(smoothN);
        o_color    = vec4(skinOut, 1.0);
        o_albedo   = vec4(baseColor, 1.0 + skinFogKeep); // FD_LF_CODE(FD_LF_SPEC, skinFogKeep)
        o_material = vec4(6.0, sShadeOct.x, skinRough, sShadeOct.y);
        o_normal   = vec4(sSmoothOct.x, sSmoothOct.y, min(length(v_worldPos), 65000.0), fdCode);
        return;
    }

    const bool isUnlit = !isTerrainSplat && ((matFlags & GW_MAT_UNLIT) != 0u);
    if (isUnlit) {
        const vec3 emitColU = vec3(inst.matParams.z, inst.matParams.w, inst.matParams2.x);
        vec3 unlitTint = vec3(1.0);
        if (any(greaterThan(emitColU, vec3(0.0)))) {
            const float emitPeak = max(emitColU.r, max(emitColU.g, emitColU.b));
            const float emitScale = max(emitPeak, 1.0);
            const vec3 emitNorm = emitColU / emitScale;
            unlitTint = ((gamma > 1.0) ? pow(max(emitNorm, vec3(0.0)), vec3(gamma)) : emitNorm) * min(emitScale, 4.0);
        }
        vec3 unlitLit = baseColor * unlitTint;
        vec3 unlitShaded = (gamma > 1.0) ? pow(max(unlitLit, vec3(0.0)), vec3(invGamma)) : unlitLit;
        if (f.fogColor.w > 0.5) {
            const float distU = length(v_worldPos);
            const float rawFogU = clamp((distU - f.fogParams.x) * f.fogParams.y, 0.0, 1.0);
            const float fogAmtU = (rawFogU > 0.0) ? pow(rawFogU, max(f.fogParams.z, 1.0e-4)) : 0.0;
            unlitShaded = mix(unlitShaded, f.fogColor.rgb, fogAmtU);
        }
        const int dbgU = int(f.misc.y + 0.5);
        if (dbgU == 1) unlitShaded = vec3(0.95, 0.35, 0.95);
        else if (dbgU == 2) unlitShaded = (pc.params.x == 1u) ? vec3(0.15, 0.90, 0.25) : vec3(0.95, 0.85, 0.15);
        const vec3 unlitOut = (f.misc.z > 0.5 && gamma > 1.0) ? pow(max(unlitShaded, vec3(0.0)), vec3(gamma)) : unlitShaded;
        const vec2 unlitOct = encodeNormal(smoothN);
        // Zero albedo prevents DeferredSun from adding sun; normAlpha = 2.0 (>= 1.5) tells DeferredLamps to skip as forward/unlit.
        o_color    = vec4(unlitOut, 1.0);
        o_albedo   = vec4(0.0, 0.0, 0.0, 1.0);
        o_material = vec4(matClassPre, unlitOct.x, 1.0, unlitOct.y);
        o_normal   = vec4(unlitOct.x, unlitOct.y, min(length(v_worldPos), 65000.0), 2.0);
        return;
    }
    const uint rmaosSlot = mat.meta.x;
    const uint envMaskSlot = mat.meta.y;

    const bool hasRmaos = !isTerrainSplat && (rmaosSlot != 0u);
    vec4 rmaos = vec4(1.0, 0.0, 1.0, 1.0);
    float rmaosAmb = 1.0;
    if (hasRmaos) {
        rmaos = sampleBindlessGrad(rmaosSlot, smpIdx, objUV, objGx, objGy);
        if ((matFlags & GW_MAT_HAS_RULE) != 0u && mat.pbr0.z <= 0.0) {
            if (rmaos.g > 0.10 && rmaos.g < 0.62 && mat.pbr0.x > 0.0)
                rmaos.r = max(rmaos.r, mat.pbr0.x * 0.85);
            rmaos.g *= smoothstep(0.58, 0.75, rmaos.g);
        }
        rmaosAmb = mix(1.0, rmaos.b, clamp(mat.pbr1.y, 0.0, 1.0));
    }

    // Roughness, env/rule/_rmaos metalness, VanillaBridge computed BEFORE ambient so metals attenuate diffuse ambient/sky by (1 - metal).
    const float gloss = normSample.a;
    float rough = isTerrainSplat
        ? clamp((1.0 - gloss) * f.terrainData.y, 0.0, 1.0)
        : clamp(max(0.043, 1.0 - gloss) * f.misc2.y, 0.02, 1.0);
    const bool hasRoughRule = !isTerrainSplat && (mat.pbr0.x >= 0.0);
    if (hasRoughRule) {
        rough = clamp(mix(mat.pbr0.x, mat.pbr0.y, clamp(1.0 - gloss, 0.0, 1.0)), 0.02, 1.0);
    }

    float bridgeT = 0.0;
    float bridgeTMap = 0.0;
    float bridgeRough = rough;
    float bridgeF0 = 0.04;
    if (!isTerrainSplat && hasSpec && f.vanillaBridge.x > 0.0) {
        const float shine = clamp(abs(inst.matParams2.z), 2.0, 2048.0);
        const bool replaceAuthored = ((matFlags & GW_MAT_REPLACE_AUTHORED) != 0u) || (inst.matParams2.z < 0.0);
        const float a2 = 2.0 / (shine + 2.0);
        bridgeRough = clamp(max(sqrt(sqrt(a2)), 0.043) * f.misc2.y, 0.0, 1.0);
        bridgeF0 = min(4.0 * a2 * clamp(gloss, 0.0, 1.0), 1.0);
        const bool overMaps = f.vanillaBridge.y > 0.5;
        const float t = replaceAuthored ? 0.0 : clamp(gloss * 25.0, 0.0, 1.0) * f.vanillaBridge.x;
        bridgeTMap = (hasRmaos && overMaps) ? t : 0.0;
        bridgeT = (hasRmaos && !overMaps) ? 0.0 : t;
        if (!hasRmaos && bridgeT > 0.0) {
            if (f.vanillaBridge.z < 0.999) {
                const float bridgeRoughW = bridgeT * clamp(f.vanillaBridge.z / max(2.0 * a2, 1.0e-4), 0.0, 1.0);
                const float rSafe = hasRoughRule ? rough : max(rough, min(bridgeRough, 0.40));
                rough = clamp(mix(rSafe, bridgeRough, bridgeRoughW), 0.02, 1.0);
            } else {
                rough = clamp(mix(rough, bridgeRough, bridgeT), 0.02, 1.0);
            }
        }
    }
    if (!isTerrainSplat) {
        rough = applySpecularAA(baseAAKernel, rough);
    }

    const float deferredSheen = f.misc.w;
    const bool ruleReflective = (matFlags & GW_MAT_RULE_REFLECTIVE) != 0u;
    bool outSpecBit = isTerrainSplat ? true : (hasSpec || hasRmaos || ruleReflective);
    if (!isTerrainSplat && !hasSpec && deferredSheen > 0.0) {
        outSpecBit = true;
        rough = deferredSheen;
    }

    float metal = 0.0;
    if (!isTerrainSplat) {
        const bool matUseEnvMap = (matFlags & GW_MAT_USE_ENV_MAP) != 0u;
        const int metalMode = int((matFlags >> 8u) & 0xFu);
        if (hasRmaos) {
            rough = max(rmaos.r, 0.02);
            if (bridgeTMap > 0.0) {
                rough = clamp(mix(rough, bridgeRough, bridgeTMap), 0.02, 1.0);
            }
            rough = applySpecularAA(baseAAKernel, rough);
            // Match Object.hlsl:586 -- [Shaders.PBR.Metal] World = 0 disables metal even for _rmaos meshes.
            if (f.pbrEnv.w > 0.0) {
                const bool metalFromMap = (matFlags & GW_MAT_RMAOS_METAL_MAP) != 0u;
                if (metalFromMap) {
                    metal = clamp(rmaos.g, 0.0, 1.0);
                } else if (matUseEnvMap) {
                    const float envMaskVal = (envMaskSlot != 0u)
                        ? sampleBindlessGrad(envMaskSlot, smpIdx, objUV, objGx, objGy).r
                        : mix(gloss, 1.0, mat.pbr1.x);
                    metal = clamp(mat.pbr0.w * envMaskVal, 0.0, 1.0) * f.pbrEnv.w;
                } else if (metalMode == 3) {
                    metal = clamp(mat.pbr0.z, 0.0, 1.0);
                } else if (metalMode == 2 && envMaskSlot != 0u) {
                    metal = clamp(sampleBindlessGrad(envMaskSlot, smpIdx, objUV, objGx, objGy).r * mat.pbr0.z, 0.0, 1.0);
                } else if (metalMode == 1 || metalMode == 2 || metalMode == 4) {
                    const float peak = max(max(albedoStored.r, albedoStored.g), albedoStored.b);
                    const float chroma = (peak - min(min(albedoStored.r, albedoStored.g), albedoStored.b)) / max(peak, 0.001);
                    const float greyness = 1.0 - smoothstep(f.pbrMetal.z, max(f.pbrMetal.w, f.pbrMetal.z + 0.001), chroma);
                    const float maskMix = mix(f.pbrMetal.y, 1.0, smoothstep(0.05, 0.45, gloss));
                    const float strength = (metalMode == 4) ? f.pbrEnv.w : mat.pbr0.z;
                    metal = clamp(greyness * maskMix * strength, 0.0, 1.0);
                }
            }
        } else if (matUseEnvMap) {
            const float envMaskVal = (envMaskSlot != 0u)
                ? sampleBindlessGrad(envMaskSlot, smpIdx, objUV, objGx, objGy).r
                : mix(gloss, 1.0, mat.pbr1.x);
            metal = clamp(mat.pbr0.w * envMaskVal, 0.0, 1.0) * f.pbrEnv.w;
            if (metal > 0.001) {
                const float mMask = smoothstep(0.05, 0.45, gloss);
                float metalRough = clamp((mat.pbr0.x >= 0.0)
                    ? mix(mat.pbr0.y, mat.pbr0.x, mMask)
                    : mix(f.pbrEnv.y, f.pbrEnv.z, mMask), 0.02, 1.0);
                if (bridgeT > 0.0) {
                    metalRough = mix(metalRough, min(metalRough, bridgeRough), bridgeT * mMask);
                }
                metalRough = applySpecularAA(baseAAKernel, metalRough);
                rough = mix(rough, metalRough, metal);
            }
        } else {
            if (metalMode == 3) {
                metal = clamp(mat.pbr0.z, 0.0, 1.0);
            } else if (metalMode == 2 && envMaskSlot != 0u) {
                const float maskR = sampleBindlessGrad(envMaskSlot, smpIdx, objUV, objGx, objGy).r;
                metal = clamp(maskR * mat.pbr0.z, 0.0, 1.0);
            } else if (metalMode == 1 || metalMode == 2 || metalMode == 4) {
                const float peak = max(max(albedoStored.r, albedoStored.g), albedoStored.b);
                const float chroma = (peak - min(min(albedoStored.r, albedoStored.g), albedoStored.b)) / max(peak, 0.001);
                const float greyness = 1.0 - smoothstep(f.pbrMetal.z, max(f.pbrMetal.w, f.pbrMetal.z + 0.001), chroma);
                const float maskMix = mix(f.pbrMetal.y, 1.0, smoothstep(0.05, 0.45, gloss));
                const float strength = (metalMode == 4) ? f.pbrEnv.w : mat.pbr0.z;
                metal = clamp(greyness * maskMix * strength, 0.0, 1.0);
            }
            if (metal > 0.001) {
                const float mMask = smoothstep(0.05, 0.45, gloss);
                float metalRough = clamp((mat.pbr0.x >= 0.0)
                    ? mix(mat.pbr0.y, mat.pbr0.x, mMask)
                    : mix(f.pbrEnv.y, f.pbrEnv.z, mMask), 0.02, 1.0);
                if (bridgeT > 0.0) {
                    metalRough = mix(metalRough, min(metalRough, bridgeRough), bridgeT * mMask);
                }
                metalRough = applySpecularAA(baseAAKernel, metalRough);
                rough = mix(rough, metalRough, metal);
            }
        }
        if (metal > 0.001) outSpecBit = true;
    }
    if (isOuterGrass) {
        metal = 0.0;
        rough = 0.88;
        outSpecBit = false;
    }

    // Ambient lighting (flat ambient + SH skylight in exteriors, scaled by _rmaos occlusion and (1 - metal))
    vec3 lighting;
    if (isTerrainSplat) {
        const float lumaVal = dot(baseColor, vec3(0.2126, 0.7152, 0.0722));
        const vec3 graded = mix(vec3(lumaVal), baseColor, f.terrainData.w);
        vec3 terAmb = f.terrainAmbient.rgb * f.terrainData.x;
        if (isExterior && f.terrainData.z > 0.0) {
            vec3 skyT = skyTerrainRadiance(smoothN);
            if (gamma > 1.0) skyT = pow(max(skyT, vec3(0.0)), vec3(gamma));
            terAmb += skyT * f.terrainData.z;
        }
        lighting = terAmb * graded;
    } else if (isOuterGrass) {
        // Match inner GpuGrassCard: use terrain ambient + terrain SH skylight with 15% zenith blend so
        // outer-ring grass transitions seamlessly across the 5x5 cell border with zero brightness/hue jump.
        const vec3 skyGrassN = safeNormalize(mix(smoothN, vec3(0.0, 0.0, 1.0), 0.15), vec3(0.0, 0.0, 1.0));
        vec3 grassAmb = f.terrainAmbient.rgb * f.terrainData.x;
        if (isExterior && f.terrainData.z > 0.0) {
            vec3 skyG = skyTerrainRadiance(skyGrassN);
            if (gamma > 1.0) skyG = pow(max(skyG, vec3(0.0)), vec3(gamma));
            grassAmb += skyG * f.terrainData.z;
        }
        lighting = grassAmb * baseColor;
    } else {
        const vec3 diffBase = baseColor * (1.0 - metal);
        lighting = f.ambientColor.rgb * f.misc2.x * diffBase * rmaosAmb;
        if (isExterior && f.sunDir.w > 0.0) {
            vec3 sky = skyAmbientRadiance(smoothN);
            if (gamma > 1.0) sky = pow(max(sky, vec3(0.0)), vec3(gamma));
            lighting += sky * f.sunDir.w * diffBase * rmaosAmb;
        }
    }

    // Emissive / glow-map contribution
    const vec3 emitCol = isTerrainSplat ? vec3(0.0) : vec3(inst.matParams.z, inst.matParams.w, inst.matParams2.x);
    float glowDecouple = 0.0;
    if (!isTerrainSplat && hasGlow && inst.tex.z != 0u) {
        const vec3 glowTex = sampleBindlessGrad(inst.tex.z, smpIdx, objUV, objGx, objGy).rgb;
        const vec3 glowRaw = glowTex * emitCol;
        const bool decoupleOn = (f.pbrEnv.x > 0.0);
        glowDecouple = decoupleOn ? clamp(max(glowRaw.r, max(glowRaw.g, glowRaw.b)), 0.0, 1.0) : 0.0;
        const float glowFactor = decoupleOn ? max(f.pbrEnv.x - 1.0e-4, 0.0) : 1.0;
        const vec3 glowLin = (gamma > 1.0) ? pow(max(glowRaw, vec3(0.0)), vec3(gamma)) : glowRaw;
        lighting = lighting * (1.0 - glowDecouple) + baseColor * glowLin * glowFactor;
    } else if (any(greaterThan(emitCol, vec3(0.0)))) {
        const float emitPeak = max(emitCol.r, max(emitCol.g, emitCol.b));
        const float emitScale = max(emitPeak, 1.0);
        const vec3 emitNorm = emitCol / emitScale;
        vec3 emitLin = ((gamma > 1.0) ? pow(max(emitNorm, vec3(0.0)), vec3(gamma)) : emitNorm) * min(emitScale, 4.0);
        lighting += baseColor * emitLin;
    }

    // Fog in stored curve + LinearSceneOut decode
    vec3 shaded = (gamma > 1.0) ? pow(max(lighting, vec3(0.0)), vec3(invGamma)) : lighting;
    float fogKeep = 1.0;
    if (f.fogColor.w > 0.5) {
        const float dist = length(v_worldPos);
        const float rawFog = clamp((dist - f.fogParams.x) * f.fogParams.y, 0.0, 1.0);
        const float fogAmt = (rawFog > 0.0) ? pow(rawFog, max(f.fogParams.z, 1.0e-4)) : 0.0;
        shaded = mix(shaded, f.fogColor.rgb, fogAmt);
        fogKeep = 1.0 - fogAmt;
    }

    const int dbg = int(f.misc.y + 0.5);
    if (dbg == 1) {
        shaded = vec3(0.15, 0.85, 0.95);
    } else if (dbg == 2) {
        shaded = (pc.params.x == 1u) ? vec3(0.15, 0.90, 0.25) : vec3(0.95, 0.85, 0.15);
    }

    vec3 outColor = (f.misc.z > 0.5 && gamma > 1.0) ? pow(max(shaded, vec3(0.0)), vec3(gamma)) : shaded;
    if (dbg != 1 && dbg != 2 && !isTerrainSplat && (matFlags & GW_MAT_LEGACY_ENV) != 0u && mat.env.x != 0u) {
        // Match EnvTemplate.hlsl:77-78 (10x bump flatten) and :280-286 (0.75 soft-knee, fogKeep, LinearSceneOut additive).
        const vec3 envN = hasNormTex ? safeNormalize(mix(smoothN, shadeN, 0.1), smoothN) : smoothN;
        vec3 toEye = safeNormalize(-v_worldPos, vec3(0.0, 0.0, 1.0));
        if ((mat.env.y & 1u) != 0u) toEye = -toEye;
        const vec3 reflDir = reflect(-toEye, envN);
        const vec3 cubeCol = texture(samplerCube(u_cubes[nonuniformEXT(mat.env.x)], u_samplers[0]), reflDir).rgb;
        const float envMaskVal = (envMaskSlot != 0u)
            ? sampleBindlessGrad(envMaskSlot, smpIdx, objUV, objGx, objGy).r
            : (hasNormTex ? normSample.a : 1.0);
        const float rawEnvScale = uintBitsToFloat(mat.env.z);
        vec3 refl = cubeCol * (envMaskVal * rawEnvScale);
        if ((mat.env.y & 2u) != 0u) refl *= v_color.rgb;
        // GDW-05: Match EnvTemplate.hlsl:193-195,286 in stored curve (ambientColor & sunDir.w are linear when gamma > 1.0)
        // and guard skyRefl with isExterior so exterior sky SH never leaks onto interior envmaps.
        const vec3 ambStored = (gamma > 1.0) ? pow(max(f.ambientColor.rgb, vec3(0.0)), vec3(invGamma)) : f.ambientColor.rgb;
        const float skyScaleStored = (gamma > 1.0) ? pow(max(f.sunDir.w, 0.0), invGamma) : f.sunDir.w;
        const vec3 skyRefl = (isExterior && f.sunDir.w > 0.0) ? skyAmbientRadiance(reflDir) : vec3(0.0);
        const vec3 surr = ambStored * f.misc2.x + skyRefl * skyScaleStored;
        refl *= min(mix(vec3(1.0), surr * f.legacyEnvParams.y, f.legacyEnvParams.x), vec3(1.0));
        refl *= mix(1.0, f.legacyEnvParams.z, clamp(f.pbrMetal.x, 0.0, 1.0));
        refl *= f.legacyEnvParams.w;
        refl = max(refl, vec3(0.0));
        const float reflPeak = max(refl.r, max(refl.g, refl.b));
        if (reflPeak > 1.0) {
            const float ex = reflPeak - 1.0;
            refl *= (1.0 + 0.75 * (ex / (ex + 0.75))) / reflPeak;
        }
        const vec3 reflFog = refl * fogKeep;
        outColor += (f.misc.z > 0.5 && gamma > 1.0) ? pow(max(reflFog, vec3(0.0)), vec3(gamma)) : reflFog;
    }

    const vec3 outAlbedo = baseColor * (1.0 - glowDecouple);
    rough = mix(rough, 1.0, glowDecouple);
    metal *= (1.0 - glowDecouple);

    const float gbv2Rough = (noHighlight && metal <= 0.0) ? (-2.0 - rough) : rough;

    const float matClass = isOuterGrass ? 7.0 : matClassPre;
    const float specBit  = outSpecBit ? 16.0 : 0.0;
    const float farLandMark = 0.0;
    const vec2 shadeOct  = encodeNormal(shadeN);
    const vec2 smoothOct = encodeNormal(smoothN);

    float sCode = 0.0;
    if (!isTerrainSplat && (hasRmaos || bridgeT > 0.001 || glowDecouple > 0.001)) {
        const float plainF0 = hasRmaos ? (0.04 * rmaos.a) : 0.04;
        const float cappedBridgeF0 = min(bridgeF0, f.vanillaBridge.z);
        const float f0 = clamp(mix(plainF0, cappedBridgeF0, bridgeT) * (1.0 - glowDecouple), 0.0, 0.08);
        sCode = 1.0 + floor(clamp(f0 * 12.5, 0.0, 1.0) * 8.0 + 0.5);
    }
    float sunVis = 1.0;
    if (!isTerrainSplat && hasRmaos && f.microShadow.x > 0.0 && f.microShadow.z < 1.5 && hasSun && dot(f.sunDir.xyz, f.sunDir.xyz) > 1.0e-6) {
        const float aoStrMs = clamp(mat.pbr1.y, 0.0, 4.0);
        const float msAO = clamp(1.0 - (1.0 - rmaos.b) * f.microShadow.x * aoStrMs, 0.0, 1.0);
        if (msAO < 1.0) {
            const vec3 Lsun = safeNormalize(f.sunDir.xyz, vec3(0.0, 0.0, 1.0));
            const float msShade = clamp(abs(dot(shadeN, Lsun)) + 2.0 * msAO * msAO - 1.0, 0.0, 1.0);
            sunVis *= msShade + (1.0 - msShade) * f.microShadow.y;
        }
    }
    if (isParallax && hasSun && f.microShadow.w < 0.5 && f.parallaxData.z > 0.0 && dot(f.sunDir.xyz, f.sunDir.xyz) > 1.0e-6) {
        sunVis *= computeParallaxShadow(v_worldPos, smoothN, dp1, dp2, duv1, duv2, objUV, objGx, objGy, inst.tex.w, smpIdx, parallaxH);
    }
    const float vCode = floor((1.0 - clamp(sunVis, 0.0, 1.0)) * 47.0 + 0.5);
    const float qCode = 48.0 * sCode + vCode;
    // All GDW geometry (including actor gear / weapons / skinned actors) is 100% deferred:
    // keep normAlpha < 1.5 so DeferredLamps lights it (DeferredLamps clips norm4.a >= 1.5 as forward-lit).
    // Actor gear exclusion for dust/wetness/puddles/snow stays handled via !isActorGear and matClass == 2 in o_material.r.
    const float normAlpha = (qCode > 0.0) ? (1.0 + qCode / 1024.0) : 1.0;
    const bool outerWetLand = isTerrainSplat && (f.vanillaBridge.w > 0.5);
    const float matR = outerWetLand ? 4.5 : (matClass + specBit + farLandMark + 0.49 * metal);

    o_color    = vec4(outColor, 1.0);
    o_albedo   = vec4(outAlbedo, (hasSun ? 1.0 : 3.0) + fogKeep);
    o_material = vec4(matR, shadeOct.x, gbv2Rough, shadeOct.y);
    o_normal   = vec4(smoothOct.x, smoothOct.y, min(length(v_worldPos), 65000.0), normAlpha);
}
