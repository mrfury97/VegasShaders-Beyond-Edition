// Bindless GBufferV2 + FoliageDeferred grass card pixel shader (1.9-gpuworld).
// Mirrors GRASS23x000TMS.pso.hlsl (FOLIAGE_DEFERRED 1, GBufferV2).
// Build: glslangValidator -V --target-env vulkan1.2 -o GpuGrassCard.frag.spv GpuGrassCard.frag
#version 450
#extension GL_GOOGLE_include_directive : enable
#extension GL_EXT_nonuniform_qualifier : require
#include "GpuGrassCardCommon.glsl"

layout(set = 0, binding = 0) uniform sampler u_samplers[4];
layout(set = 0, binding = 1) uniform texture2D u_textures[];

layout(set = 1, binding = 0, std430) readonly buffer FrameBuf       { GpuGrassFrame f; };
layout(set = 1, binding = 1, std430) readonly buffer BatchBuf       { GpuGrassBatch batches[]; };
layout(set = 1, binding = 5, std430) readonly buffer TerrainSnapBuf { uvec4 terrainTiles[]; };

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
layout(location = 10) in float v_hFrac;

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
vec3 OctDecode(vec2 e) {
    vec3 n = vec3(e.x, e.y, 1.0 - abs(e.x) - abs(e.y));
    if (n.z < 0.0) {
        n.xy = (1.0 - abs(n.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    }
    return normalize(n);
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
    const float wet = clamp(f.thinRingParams.z, 0.0, 1.0);
    const float hFrac = clamp(v_hFrac, 0.0, 1.0);

    // Distance-clamped grazing cuticle specular (extends smoothly to 1600u with roughness lift + wet waxy sheen)
    vec3 fdSpec = vec3(0.0);
    const float specFade = 1.0 - smoothstep(450.0, 1600.0, grassDist);
    if ((f.materialParams.y > 0.0 || wet > 0.02) && specFade > 0.001) {
        const vec3 fdV = -v_worldPos * inversesqrt(max(grassDistSq, 1.0e-12));
        const vec3 fdL = f.sunDir.xyz;
        const vec3 fdH = normalize(fdL + fdV);
        const float ndotlS = clamp(dot(normal.xyz, fdL), 0.0, 1.0);
        const float ndothS = clamp(dot(normal.xyz, fdH), 0.0, 1.0);
        const float ndotvS = clamp(dot(normal.xyz, fdV), 0.0, 1.0);
        // Lift roughness / lower gloss exponent with distance so far blades get soft sheen without pixel-shimmer
        const float baseGloss = max(f.materialParams.z, 8.0);
        const float effGloss = mix(baseGloss, max(baseGloss * 0.25, 4.0), smoothstep(250.0, 1400.0, grassDist)) * mix(1.0, 1.45, wet);
        const float grazingF = 0.08 + 0.92 * pow(1.0 - ndotvS, 4.0);
        const float baseSpecStr = max(f.materialParams.y, wet * 0.35);
        const float wetSpecBoost = 1.0 + wet * 1.45;
        const float cuticleLobe = pow(ndothS, effGloss) * (0.45 + 0.55 * grazingF);
        fdSpec = sunCol * (v_amount.z * cuticleLobe * ndotlS * baseSpecStr * wetSpecBoost * normal.w * specFade * rootAo);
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

    const vec3 fdSun = sunCol * (sunBase * sunNightScale);
    const vec3 fdBase = LinColor(baseRgb.rgb, gamma);
    vec3 fdBaseCanopy = fdBase * canopyMul;

    // Live wetness / rain darkening: wet blades beside puddles darken naturally instead of glowing bone-dry
    if (wet > 0.001) {
        fdBaseCanopy *= mix(1.0, mix(0.60, 0.74, hFrac), wet);
    }

    // Pre-grass terrain albedo & slope-normal root blend (depth-aware bilateral 2x2 over 240x135 terrain snapshot)
    // F6-09: Skip sub-blade root grounding on far-LOD grass or beyond 2000u where root pixels are sub-pixel.
    float rootBlendMask = 0.0;
    vec3 terrainAlbSample = vec3(0.0);
    if (!isFarLod && grassDist < 2000.0 && f.thinRingParams.w > 0.5 && hFrac < 0.45 && f.hizDim.z > 0.5 && f.hizDim.w > 0.5) {
        const vec2 vpOrig = vec2(float(f.limits.w & 0xFFFFu), float((f.limits.w >> 16u) & 0xFFFFu));
        const vec2 uvScr = clamp((gl_FragCoord.xy - vpOrig) / f.hizDim.zw, vec2(0.0), vec2(0.9999));
        const vec2 gridPos = uvScr * vec2(240.0, 135.0) - vec2(0.5);
        const ivec2 g0 = ivec2(floor(gridPos));
        const vec2 gf = clamp(gridPos - vec2(g0), vec2(0.0), vec2(1.0));
        vec3 accAlb = vec3(0.0);
        vec3 accNrm = vec3(0.0);
        float accW = 0.0;
        for (int dy = 0; dy < 2; ++dy) {
            for (int dx = 0; dx < 2; ++dx) {
                const ivec2 tc = clamp(g0 + ivec2(dx, dy), ivec2(0), ivec2(239, 134));
                const uvec4 tTile = terrainTiles[uint(tc.y) * 240u + uint(tc.x)];
                const vec2 rg = unpackHalf2x16(tTile.x);
                const vec2 bv = unpackHalf2x16(tTile.y);
                if (bv.y > 0.5) {
                    const float tDist = uintBitsToFloat(tTile.w);
                    const float dOk = 1.0 - smoothstep(25.0, 90.0, abs(grassDist - tDist));
                    if (dOk > 0.001) {
                        const float bw = ((dx == 0) ? (1.0 - gf.x) : gf.x) * ((dy == 0) ? (1.0 - gf.y) : gf.y) * dOk;
                        accAlb += vec3(rg, bv.x) * bw;
                        accNrm += OctDecode(unpackHalf2x16(tTile.z)) * bw;
                        accW += bw;
                    }
                }
            }
        }
        if (accW > 0.05) {
            rootBlendMask = (1.0 - smoothstep(0.0, 0.42, hFrac)) * clamp(accW, 0.0, 1.0);
            terrainAlbSample = accAlb / accW;
            const float nLen2 = dot(accNrm, accNrm);
            const vec3 terrainN = (nLen2 > 1.0e-8) ? (accNrm * inversesqrt(nLen2)) : grassN;
            grassN = normalize(mix(grassN, terrainN, rootBlendMask * 0.55));
        }
    }

    const vec2 gOct = OctEncode(grassN);
    const float keepQ = floor(clamp(1.0 - v_fogAmt, 0.0, 1.0) * 127.0 + 0.5) / 127.0;

    // Hoist vertex tint & shade; blend terrain root albedo AFTER tint/brightness so roots match ground 1:1
    const vec3 fdHue = f.fdHue.xyz;
    const vec3 fdTint = ((batch.geom.w & 8u) == 0u)
        ? vec3(1.0)
        : ((max(fdSunBaseCol.r, max(fdSunBaseCol.g, fdSunBaseCol.b)) > 1.0e-5)
            ? clamp(sunCol / max(fdSunBaseCol, vec3(1.0e-6)), 0.0, 1.0)
            : vec3(1.0));
    const float grassShade = mix(v_amount.x, 1.0, clamp(f.brightness.z, 0.0, 1.0));
    // Tame extreme Brightness multipliers on ambient/shadowed grass (sunlit grass retains full response up to 2.2x).
    // Do NOT multiply litRest by grassShade (v_ambSky already carries lightScale = v_amount.x).
    const float ambBri = clamp(1.0 + (f.brightness.x - 1.0) * 0.30, 0.25, 1.55);
    const float sunBri = clamp(f.brightness.x, 0.25, 2.20);

    const vec3 ambBaseCol = mix(fdBaseCanopy * mix(vec3(1.0), fdTint, 0.35) * ambBri, terrainAlbSample * rootAo, rootBlendMask * 0.42);
    const vec3 litRest = fdRest * ambBaseCol;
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
    const vec3 fdAlbedo = clamp(mix(fdBaseCanopy * sunBri * fdTint * grassShade, terrainAlbSample * rootAo, rootBlendMask * 0.42), 0.0, 1.0);

    const vec3 sunBasis = fdAlbedo * fdHue;
    const float bbSun = dot(sunBasis, sunBasis);
    const vec3 sunLitCol = mix(fdBaseCanopy * sunBri, terrainAlbSample * rootAo, rootBlendMask * 0.42);
    const float sunW = (bbSun > 1.0e-12) ? max(dot(fdSun * sunLitCol, sunBasis), 0.0) / bbSun : 0.0;
    const float sunCode = 2.0 + ((gamma > 1.0 && sunW > 0.0) ? pow(sunW, invGamma) : max(sunW, 0.0));

    float hiEnc = 0.0;
    if ((f.materialParams.y > 0.0 || wet > 0.02) && specFade > 0.001) {
        const float hiW = max(dot(fdSpec * (sunNightScale * sunBri), fdHue), 0.0) * f.fdHue.w;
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
