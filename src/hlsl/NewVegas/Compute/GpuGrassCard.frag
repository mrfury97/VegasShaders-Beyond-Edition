// Bindless GBufferV2 + FoliageDeferred grass card pixel shader (1.9-gpuworld).
// Mirrors GRASS23x000TMS.pso.hlsl (FOLIAGE_DEFERRED 1, GBufferV2).
// Build: glslangValidator -V --target-env vulkan1.2 -o GpuGrassCard.frag.spv GpuGrassCard.frag
#version 450
#extension GL_GOOGLE_include_directive : enable
#extension GL_EXT_nonuniform_qualifier : require
#include "GpuGrassCardCommon.glsl"

layout(set = 0, binding = 0) uniform sampler u_samplers[4];
layout(set = 0, binding = 1) uniform texture2D u_textures[];

layout(set = 1, binding = 0, std430) readonly buffer FrameBuf { GpuGrassFrame f; };
layout(set = 1, binding = 1, std430) readonly buffer BatchBuf { GpuGrassBatch batches[]; };

layout(location = 0) in vec3 v_worldPos;
layout(location = 1) in vec3 v_lightNormal;
layout(location = 2) in vec2 v_uv;
layout(location = 3) in vec4 v_color;
layout(location = 4) in vec4 v_amount;
layout(location = 5) in vec4 v_fogAndFade;
layout(location = 6) in float v_fogAmt;
layout(location = 7) in vec3 v_ambSky;
layout(location = 8) flat in uint v_batchIdx;
layout(location = 9) in vec4 v_canopy;

layout(location = 0) out vec4 o_color;
layout(location = 1) out vec4 o_albedo;
layout(location = 2) out vec4 o_material;
layout(location = 3) out vec4 o_normal;

vec3 LinColor(vec3 c, float gamma) {
    return (gamma > 1.0) ? pow(max(c, vec3(0.0)), vec3(gamma)) : c;
}
vec3 LinEncode(vec3 c, float gamma, float invGamma) {
    return (gamma > 1.0) ? pow(max(c, vec3(0.0)), vec3(invGamma)) : c;
}
float LinFalloff(float a, float gamma, float falloffExp) {
    return (gamma > 1.0) ? pow(max(a, 0.0), falloffExp) : a;
}
vec2 OctEncode(vec3 n) {
    n /= max(abs(n.x) + abs(n.y) + abs(n.z), 1.0e-6);
    vec2 e = n.xy;
    if (n.z < 0.0) e = (1.0 - abs(e.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    return e;
}

vec4 SampleGrassTex(uint texSlot, uint smpIdx, vec2 uv, float bias) {
    if (smpIdx == 0u) return texture(sampler2D(u_textures[nonuniformEXT(texSlot)], u_samplers[0]), uv, bias);
    if (smpIdx == 1u) return texture(sampler2D(u_textures[nonuniformEXT(texSlot)], u_samplers[1]), uv, bias);
    if (smpIdx == 2u) return texture(sampler2D(u_textures[nonuniformEXT(texSlot)], u_samplers[2]), uv, bias);
    return texture(sampler2D(u_textures[nonuniformEXT(texSlot)], u_samplers[3]), uv, bias);
}
vec4 SampleGrassTexGrad(uint texSlot, uint smpIdx, vec2 uv, vec2 gx, vec2 gy) {
    if (smpIdx == 0u) return textureGrad(sampler2D(u_textures[nonuniformEXT(texSlot)], u_samplers[0]), uv, gx, gy);
    if (smpIdx == 1u) return textureGrad(sampler2D(u_textures[nonuniformEXT(texSlot)], u_samplers[1]), uv, gx, gy);
    if (smpIdx == 2u) return textureGrad(sampler2D(u_textures[nonuniformEXT(texSlot)], u_samplers[2]), uv, gx, gy);
    return textureGrad(sampler2D(u_textures[nonuniformEXT(texSlot)], u_samplers[3]), uv, gx, gy);
}

void main() {
    const uint batchIdx = v_batchIdx & 0x1FFFFFFFu;
    const uint ring = (v_batchIdx >> 29u) & 3u;
    const bool isFarLod = (v_batchIdx & 0x80000000u) != 0u;
    const GpuGrassBatch batch = batches[batchIdx];

    // Top-level screen derivatives before discard (only needed when normal maps are active)
    const bool needNormDeriv = !isFarLod && (batch.texAndTufts.y != 0u) && (f.materialParams.x > 0.0);
    const vec3 dp1 = needNormDeriv ? dFdx(v_worldPos) : vec3(0.0);
    const vec3 dp2 = needNormDeriv ? dFdy(v_worldPos) : vec3(0.0);
    const vec2 duv1 = needNormDeriv ? dFdx(v_uv) : vec2(0.0);
    const vec2 duv2 = needNormDeriv ? dFdy(v_uv) : vec2(0.0);

    const uint smpIdx = (batch.geom.w >> 5u) & 3u;
    vec4 baseRgb = vec4(1.0);
    if (batch.texAndTufts.x != 0u) {
        baseRgb = SampleGrassTex(batch.texAndTufts.x, smpIdx, v_uv, f.extraParams.y);
    }

    const float rawAlphaRef = (batch.lodBatch.w > 0.0) ? batch.lodBatch.w : 0.4;
    // Relax grass cutout slightly (0.72x) so thin blade fringes stay lush instead of clipped wispy
    const float alphaRef = max(rawAlphaRef * 0.72, 0.12);
    float cutAlpha = (baseRgb.a > alphaRef) ? 1.0 : 0.0;
    if (!isFarLod && f.extraParams.z > 0.5 && f.alphaHash.x > 0.5) {
        // Keep blade interiors 100% solid opaque (never Mode-2 screen-door transparency on a >= alphaRef);
        // only smooth-hash the narrow anti-aliased fringe centered at alphaRef.
        const float alphaFw = fwidth(baseRgb.a);
        const float style = floor(f.alphaHash.z * (1.0 / 16.0));
        const float width = max(alphaFw * max(f.alphaHash.z - 16.0 * style, 1.0), 0.06);
        const float coverage = clamp((baseRgb.a - alphaRef) / width + 0.5, 0.0, 1.0);
        if (coverage >= 0.996) {
            cutAlpha = 1.0;
        } else if (coverage <= 0.004) {
            cutAlpha = 0.0;
        } else {
            const vec2 vpos = gl_FragCoord.xy - vec2(0.5);
            const vec2 p = vpos + (style < 0.5 ? f.alphaHash.y : 0.0) + vec2(37.0);
            const float noise = fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))) + (style < 0.5 ? 0.0 : f.alphaHash.y));
            cutAlpha = (coverage > noise) ? 1.0 : 0.0;
        }
    }
    if (cutAlpha < 0.5)
        discard;
    if (v_fogAndFade.w < 0.999) {
        // Static screen-locked IGN (matches D3D9 GRASS23x000TMS.pso and GpuGrassCardShadow.frag; avoids 60 Hz fade shimmer).
        // Positive fade keeps top interval (1 - ign < fade); negative fade (incoming LOD crossfade ring) keeps
        // complementary bottom interval (ign < -fade), partitioning pixels 100% disjointly with zero double-coverage.
        const vec2 fadePos = gl_FragCoord.xy - vec2(0.5);
        const float ign = fract(52.9829189 * fract(dot(fadePos, vec2(0.06711056, 0.00583715))));
        if (v_fogAndFade.w < 0.0) {
            if (ign >= -v_fogAndFade.w)
                discard;
        } else if ((1.0 - ign) >= v_fogAndFade.w) {
            discard;
        }
    }

    const float gamma = f.ambientColor.w;
    const float invGamma = f.fogParams.w;

    const float grassDistSq = dot(v_worldPos, v_worldPos);
    const float grassDist = sqrt(grassDistSq);
    const float detailFade = 1.0 - smoothstep(180.0, 340.0, grassDist);

    const vec3 baseN = normalize(v_lightNormal + vec3(0.0, 0.0, 1.0e-7));
    vec4 normal = vec4(baseN, 1.0);
    float sunBase = v_amount.y;
    if (needNormDeriv && detailFade > 0.001) {
        const vec3 dp2perp = cross(dp2, normal.xyz);
        const vec3 dp1perp = cross(normal.xyz, dp1);
        const vec3 T = dp2perp * duv1.x + dp1perp * duv2.x;
        const vec3 B = dp2perp * duv1.y + dp1perp * duv2.y;
        const float frame = inversesqrt(max(max(dot(T, T), dot(B, B)), 1.0e-20));
        const float mipScale = f.linAmbBase.w;
        vec4 m = SampleGrassTexGrad(batch.texAndTufts.y, smpIdx, v_uv, duv1 * mipScale, duv2 * mipScale);
        m.xyz = m.xyz * 2.0 - 1.0;
        normal = vec4(normalize(normal.xyz + (T * m.x + B * m.y) * (frame * f.materialParams.x * detailFade)), m.a);
        sunBase = v_amount.z * (clamp(dot(f.sunDir.xyz, normal.xyz), 0.0, 1.0) + v_amount.w);
    }

    const vec3 canopyMul = v_canopy.rgb;
    const float rootAo = v_canopy.a;

    const vec3 fdSunBaseCol = f.linSunBase.xyz;
    const vec3 sunCol = ((batch.geom.w & 8u) == 0u)
        ? fdSunBaseCol
        : (v_color.rgb * fdSunBaseCol);
    const float sunNightScale = v_color.a;

    // Specular highlight (smooth radial fade + root canopy weighting; no hard 250-unit pop)
    vec3 fdSpec = vec3(0.0);
    if (f.materialParams.y > 0.0 && detailFade > 0.001) {
        const vec3 fdL = f.sunDir.xyz;
        const vec3 fdH = normalize(fdL - v_worldPos * inversesqrt(max(grassDistSq, 1.0e-12)));
        fdSpec = sunCol * (v_amount.z * pow(clamp(dot(normal.xyz, fdH), 0.0, 1.0), f.materialParams.z) * clamp(dot(normal.xyz, fdL), 0.0, 1.0) * f.materialParams.y * normal.w * detailFade * rootAo);
    }

    // View-invariant SkyAmbient & ambient base hoisted per-vertex across ALL rings
    vec3 fdRest = v_ambSky;
    if (!isFarLod && f.lightData.x > 0.0 && f.lightData.z < 0.5) {
        const int count = int(min(f.lightData.x, 8.0));
        vec3 lamps = vec3(0.0);
        for (int i = 0; i < count; i++) {
            const vec3 toL = f.lampPos[i].xyz - v_worldPos;
            const float d2 = dot(toL, toL);
            const float rad = f.lampPos[i].w;
            const float att = clamp(1.0 - d2 / (rad * rad), 0.0, 1.0);
            if (att > 0.0) {
                const vec3 dir = toL * inversesqrt(max(d2, 1.0));
                const float wrap = clamp((dot(normal.xyz, dir) + 0.35) / 1.35, 0.0, 1.0);
                lamps += f.lampColor[i].rgb * (LinFalloff(att, gamma, f.extraParams.x) * wrap);
            }
        }
        fdRest += lamps * f.lightData.y * v_amount.x;
    }

    // View-invariant upward-biased world normal (no camera-vector tilt in OctEncode G-buffer)
    vec3 grassN = baseN;
    grassN.z = max(grassN.z, 0.15);
    grassN = normalize(grassN);
    const vec2 gOct = OctEncode(grassN);

    const vec3 fdSun = sunCol * (sunBase * sunNightScale);
    const vec3 fdBase = LinColor(baseRgb.rgb, gamma);
    const vec3 fdBaseCanopy = fdBase * canopyMul;
    const float keepQ = floor(clamp(1.0 - v_fogAmt, 0.0, 1.0) * 127.0 + 0.5) / 127.0;

    const vec3 litRest = fdRest * fdBaseCanopy * f.brightness.x;
    const int dbgMode = int(f.lightData.w + 0.5);
    vec3 outColor;
    if (dbgMode == 1 || dbgMode == 2 || dbgMode == 3) {
        vec3 dbgCol = vec3(0.20, 0.95, 0.35);
        if (dbgMode == 2) {
            dbgCol = (ring == 0u) ? vec3(0.15, 0.95, 0.25)
                   : (ring == 1u) ? vec3(0.15, 0.85, 0.95)
                   : (ring == 2u) ? vec3(0.98, 0.88, 0.15)
                                  : vec3(0.95, 0.20, 0.85);
        } else if (dbgMode == 3) {
            dbgCol = mix(vec3(0.05, 0.02, 0.02), grassN * 0.5 + 0.5, rootAo);
        }
        outColor = (f.pbrMisc.x > 0.5 && gamma > 1.0) ? pow(max(dbgCol, vec3(0.0)), vec3(gamma)) : dbgCol;
    } else if (f.pbrMisc.x > 0.5 && keepQ >= 0.9999) {
        outColor = max(litRest, vec3(0.0));
    } else {
        const vec3 outShaded = mix(LinEncode(litRest, gamma, invGamma), v_fogAndFade.rgb, 1.0 - keepQ);
        outColor = (f.pbrMisc.x > 0.5 && gamma > 1.0) ? pow(max(outShaded, vec3(0.0)), vec3(gamma)) : outShaded;
    }

    // Albedo & FoliageDeferred codes (matches FoliageDeferred.hlsl + DeferredPixel.hlsl)
    const vec3 fdHue = f.fdHue.xyz;
    const vec3 fdTint = ((batch.geom.w & 8u) == 0u)
        ? vec3(1.0)
        : ((max(fdSunBaseCol.r, max(fdSunBaseCol.g, fdSunBaseCol.b)) > 1.0e-5)
            ? clamp(sunCol / max(fdSunBaseCol, vec3(1.0e-6)), 0.0, 1.0)
            : vec3(1.0));
    const float grassShade = mix(v_amount.x, 1.0, clamp(f.brightness.z, 0.0, 1.0));
    const vec3 fdAlbedo = clamp(fdBaseCanopy * f.brightness.x * fdTint * grassShade, 0.0, 1.0);

    const vec3 sunBasis = fdAlbedo * fdHue;
    const float bbSun = dot(sunBasis, sunBasis);
    const float sunW = (bbSun > 1.0e-12) ? max(dot(fdSun * fdBaseCanopy * f.brightness.x, sunBasis), 0.0) / bbSun : 0.0;
    const float sunCode = 2.0 + ((gamma > 1.0 && sunW > 0.0) ? pow(sunW, invGamma) : max(sunW, 0.0));

    float hiEnc = 0.0;
    if (f.materialParams.y > 0.0 && detailFade > 0.001) {
        const float hiW = max(dot(fdSpec * (sunNightScale * f.brightness.x), fdHue), 0.0) * f.fdHue.w;
        if (hiW > 0.0) hiEnc = (gamma > 1.0) ? pow(min(hiW, 1.0), invGamma) : min(hiW, 1.0);
    }

    const float codeI = 40.0 * floor(clamp(keepQ, 0.0, 1.0) * 127.0 + 0.5) + floor(clamp(hiEnc, 0.0, 1.0) * 39.0 + 0.5);
    const float oct = floor(codeI / 1024.0 + 1.0e-4);
    const float p2 = 32.0 * exp2(oct);
    const float grassCode = p2 * (1.0 + (codeI - 1024.0 * oct) / 1024.0);

    const float grassClass = (f.brightness.w > 0.5) ? f.brightness.w : 7.0;

    o_color    = vec4(outColor, 1.0);
    o_albedo   = vec4(fdAlbedo, 1.0);
    o_material = vec4(grassClass, grassCode, sunCode, 1.0);
    o_normal   = vec4(gOct.x, gOct.y, grassDist, 1.0);
}
