// Shared std430 layouts for GPU-driven static world rendering (1.9-gpuworld).
// Must match structs in src/core/GpuDrivenWorld.cpp byte-for-byte.

struct GpuWorldVertex {
    float px, py, pz; // object-space pos (12 B)
    float u, v;       // full FP32 UVs (8 B)
    uint  normOct;    // packSnorm2x16(octEncode(normal)) (4 B)
    uint  tanSnorm;   // packSnorm4x8(tan.xyz, hasTangent) (4 B)
    uint  color;      // packed ABGR vertex color (4 B)
    uint  boneIdx;    // packed 4xuint8 local bone indices or terrain splat weights (4 B)
    uint  boneWt;     // packed 4xunorm8 bone weights (4 B)
}; // 40 bytes

struct GpuOuterVertex {
    float px, py, pz; // object-space pos (explicit float3 avoids std430 vec3 padding ambiguity)
    uint  uvHalf;     // packHalf2x16(u, v)
    uint  normOct;    // packSnorm2x16(octEncode(normal))
    uint  tanSnorm;   // packSnorm4x8(tan.xyz, hasTangent)
    uint  color;      // packed D3DCOLOR (A<<24 | R<<16 | G<<8 | B)
    uint  splat;      // packed 4xuint8 terrain splat weights
}; // 32 bytes

vec3 UnpackOctSnorm2x16(uint p) {
    vec2 e = unpackSnorm2x16(p);
    vec3 n = vec3(e.x, e.y, 1.0 - abs(e.x) - abs(e.y));
    if (n.z < 0.0) {
        n.xy = (1.0 - abs(n.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    }
    return normalize(n);
}

struct GpuWorldInstance {
    vec4  row0;       // cam-rel object->world affine row 0
    vec4  row1;       // cam-rel object->world affine row 1
    vec4  row2;       // cam-rel object->world affine row 2
    vec4  bmin;       // xyz = object-space AABB min, w = alphaRef (0..1)
    vec4  bmax;       // xyz = object-space AABB max, w = instance fade alpha (0..1, 1.0 = solid)
    uvec4 geom;       // x = firstIndex, y = indexCount, z = vertexOffset, w = flags
    uvec4 tex;        // x = diffuseSlot, y = normalSlot, z = glowSlot, w = envMaskSlot
    vec4  matParams;  // x = rule roughMin (<0: none), y = envStrength (or rule metal), z = emitR, w = emitG
    vec4  matParams2; // x = emitB, y = envNoMask, z = specPower, w = rule roughMax
}; // 144 bytes

struct DrawIndexedIndirectCmd {
    uint indexCount;
    uint instanceCount;
    uint firstIndex;
    int  vertexOffset;
    uint firstInstance;
}; // 20 bytes

struct GpuWorldFrame {
    vec4  vpRows[4];       // columns of WorldViewProjMatrix (cam-rel world -> D3D9 clip)
    vec4  frustumPlanes[6];// normalized frustum planes in cam-rel world space
    vec4  hizOrigin;       // xyz = curCam - prevCam, w = prevHizValid (> 0.5)
    vec4  hizSide;         // xyz = prevView.side * fu, w = Ou
    vec4  hizUp;           // xyz = prevView.up * (-fv), w = Ow
    vec4  hizFwd;          // xyz = prevView.fwd, w = prevView.n
    vec4  hizDim;          // x = prevW0, y = prevH0, z = curW0, w = curH0
    uvec4 prevHizLvl[6];   // x = off, y = w, z = h, w = 0
    uvec4 curHizLvl[6];    // x = off, y = w, z = h, w = 0
    vec4  ambientColor;    // rgb = cell ambient (linear), w = linearGamma
    vec4  fogColor;        // rgb = fog color (stored), w = fogEnabled
    vec4  fogParams;       // x = fogStart, y = invFogRange, z = fogPower, w = invLinearGamma
    vec4  skySH[9];        // TESR_SkyIrradianceObjects[0..8]
    vec4  sunDir;          // xyz = sunDir, w = linScaleSky
    vec4  misc;            // x = instanceCount, y = debugMode, z = linearSceneOut, w = deferredSheen
    vec4  misc2;           // x = linScaleAmbient, y = pbrRoughnessScale, z = twoPassEnabled, w = maxDrawCap
    vec4  viewport;        // x = rectW, y = rectH, z = depthTexW, w = depthTexH
    vec4  pbrEnv;          // x = glowScale (TESR_LinearScales.w), y = metalLookBare, z = metalLookPolished, w = pbrMetalStrength
    vec4  alphaHash;       // AlphaHash::Constant (x=mode, y=noiseOffset, z=edgeWidth+16*style, w=farCoverage)
    vec4  texParams;       // x = mipBias (TAAEffect::WorldMipBias(), <= 0), y = alphaHashLive (0/1), z = waterTimeSec, w = waterReflectivity
    vec4  terrainSkySH[9]; // TESR_SkyIrradianceTerrain[0..8]
    vec4  terrainData;     // x = LinScale(Data.w), y = Data.y (roughScale), z = LinScale(SkyData.x), w = ExtraData.y (saturation)
    vec4  terrainAmbient;  // rgb = linearized sunAmbient, w = reversedDepth (1.0/0.0)
    vec4  terrainMacro;    // TESR_TerrainMacroData (x=strength, y=1/size, z=brightness, w=tint)
    vec4  camWorldPos;     // xyz = sCamOrigin, w = isOuterPass (1.0 outer, 0.0 near)
    vec4  outerObjClip;    // x = outerObjRadius (0 off), y = invFeather, z = ditherFrameOff, w = active
    vec4  outerTerClip;    // x = outerTerRadius (0 off), y = invFeather, z = ditherFrameOff, w = active
    vec4  outerGrassFade;  // x = innerStart, y = innerEnd, z = outerStart, w = outerEnd
    vec4  vanillaBridge;   // x = amount (0..1, 0 off), y = overMaps (0/1), z = dielectricMax, w = wetNow (0/1)
    vec4  dustData;        // TESR_DustData: x=amount (0 off), y=1/size, z=upFrom, w=upFull
    vec4  dustColor;       // TESR_DustColor: rgb=linear dust color, w=patchiness
    vec4  dustOrigin;      // TESR_DustOrigin: xyz=camWorldPos, w=variation
    vec4  microShadow;     // TESR_MicroShadow: x=strength, y=bounce, z=flags (<1.5 microShadow on), w=parallaxShadowOff
    vec4  terrainVarData;  // TESR_TerrainVariationData: x=latticeScale (0 off), y=heightInfluence, z=startDist, w=fadeRange
    vec4  terrainVarExtra; // TESR_TerrainVariationExtra: x=normalMapsOn
    vec4  parallaxData;    // TESR_ParallaxData: x=heightScale (0 off), y=pbrOn, z=0, w=parallaxLite
    vec4  outerDelta;      // xyz = curCam - anchor, w = applyDelta (>0.5 applies outerDelta even when camWorldPos.w <= 0.5, used by Ring-0)
    vec4  pbrMetal;        // TESR_PBRMetal (x=worldStrength, y=worldGreyMetal, z=colourStart, w=colourEnd)
    vec4  legacyEnvParams; // TESR_PBREnv (x=Lighting, y=Strength, z=WithMetal, w=1+Reflectivity)
    vec4  skinMaterial;    // TESR_SkinMaterial (x=SpecularStrength, y=Roughness, z=Scattering, w=Translucency)
    vec4  skinLook;        // TESR_SkinLook (x=SkyReflection, y=wetness, z=ShadowScatter, w=VanillaMatchedHighlights)
    vec4  skinColor;       // TESR_SkinColor (x=Saturation, y=interiorAmbientChromaPower, z=blurTakes, w=active) (total 1216 bytes)
};

// Canonical GPU material descriptor (std430, 64 bytes = 4 x 16B, matching C++ MaterialResolver::GpuMaterialDesc)
struct GpuMaterialDesc {
    uvec4 meta; // x=rmaosSlot, y=envMaskSlot, z=coatSlot, w=flags | (metalMode << 8)
    vec4  pbr0; // x=roughMin, y=roughMax, z=metalStrength, w=envScale
    vec4  pbr1; // x=envNoMask, y=rmaosAoStr, z=reflMult, w=clearcoat
    uvec4 env;  // x=extSlot0 (cubeSlot|fg0), y=extSlot1 (envFlags|fg1), z=floatBits(extVal0), w=extSlot2 (skSlot)
};

#define GW_MAT_HAS_RULE           0x0001u
#define GW_MAT_USE_ENV_MAP        0x0002u
#define GW_MAT_RMAOS_METAL_MAP    0x0004u
#define GW_MAT_REPLACE_AUTHORED   0x0008u
#define GW_MAT_RULE_REFLECTIVE    0x0010u
#define GW_MAT_HAS_COAT           0x0020u
#define GW_MAT_UNLIT              0x0040u
#define GW_MAT_LEGACY_ENV         0x0080u
#define GW_MAT_SKIN               0x1000u
#define GW_MAT_FACEGEN            0x2000u

// geom.w flags:
// bit 0: twoSided
// bit 1: alphaTest
// bit 2: specular
// bit 3: hasSun
// bit 4: clampU
// bit 5: clampV
// bit 6: hasTangent
// bit 7: noHighlight
// bits 8..11: materialClass (1..15)
// bit 12: hasVColor
// bit 13: isExterior
// bit 14: envMapped (FromGameData)
// bit 15: hasGlow (tex[2])
// bit 16: skinned (BonesBuf palette)
// bits 17..30: boneBase when skinned (0..16383, 14-bit)
// rigid outer pass: bits 17..19 = outerGrass/outerBush/outerWater
// rigid near pass: bit 28 = GW_FLAG_DECAL, bit 29 = GW_FLAG_PARALLAX, bit 30 = GW_FLAG_PLANT_WIND (bits 17..29 = windSlot, vec4Base = windSlot * 6), bit 31 = GW_FLAG_MODEL_SPACE_NORM
#define GW_FLAG_TWO_SIDED        0x0001u
#define GW_FLAG_ALPHA_TEST       0x0002u
#define GW_FLAG_SPECULAR         0x0004u
#define GW_FLAG_HAS_SUN          0x0008u
#define GW_FLAG_CLAMP_U          0x0010u
#define GW_FLAG_CLAMP_V          0x0020u
#define GW_FLAG_HAS_TANGENT      0x0040u
#define GW_FLAG_NO_HIGHLIGHT     0x0080u
#define GW_FLAG_HAS_VCOLOR       0x1000u
#define GW_FLAG_IS_EXTERIOR      0x2000u
#define GW_FLAG_ENV_MAPPED       0x4000u
#define GW_FLAG_HAS_GLOW         0x8000u
#define GW_FLAG_SKINNED          0x00010000u
#define GW_FLAG_OUTER_GRASS      0x00020000u
#define GW_FLAG_OUTER_BUSH       0x00040000u
#define GW_FLAG_OUTER_WATER      0x00080000u
#define GW_FLAG_CASTS_SHADOW     0x00100000u
#define GW_FLAG_DECAL            0x10000000u
#define GW_FLAG_PARALLAX         0x20000000u
#define GW_FLAG_PLANT_WIND       0x40000000u
#define GW_FLAG_MODEL_SPACE_NORM 0x80000000u

vec3 plantWindMove(vec3 p, vec4 pA, vec4 pB, vec4 pC, vec4 pD, vec4 pE, vec4 pF) {
    const float h = dot(p, pE.xyz) + pE.w;
    float w = clamp(h * pA.w, 0.0, 1.0);
    w *= w;
    const float front = 0.5 + 0.5 * sin(pB.w - dot(p, pB.xyz));
    const float patchW = 0.75 + 0.25 * sin(pC.w - dot(p, pC.xyz));
    const float flPhase = pD.w + dot(p, pD.xyz);
    const float along = (pA.y * front * front * patchW + pA.z * sin(flPhase)) * w;
    const float across = pA.z * 0.5 * cos(flPhase) * w;
    const float s2 = max(dot(pE.xyz, pE.xyz), 1.0e-8);
    const vec3 side = cross(pE.xyz, pF.xyz) * inversesqrt(s2);
    const float drop = min((along * along + across * across) * 0.5 / max(h, 1.0), max(h, 0.0));
    return pF.xyz * along + side * across - pE.xyz * (drop / s2);
}

vec3 safeNormalize(vec3 v, vec3 fallback) {
    const float len2 = dot(v, v);
    return (len2 > 1.0e-12) ? (v * inversesqrt(len2)) : fallback;
}

float ignNoise(vec2 vpos, float frameOff) {
    const vec2 p = vpos + vec2(frameOff);
    return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

vec2 coatHash22(vec2 p) {
    vec3 p3 = fract(p.xyx * vec3(0.1031, 0.1030, 0.0973));
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.xx + p3.yz) * p3.zy);
}

float triangleFlip(vec3 n, vec3 p, vec3 face) {
    const float ff = dot(face, face);
    const float side = dot(face, p);
    const float nf = dot(n, face);
    const bool usable = side * side > 1.0e-8 * ff * dot(p, p);
    const float test = usable ? (nf * nf > 0.01 * dot(n, n) * ff ? nf * side : -1.0) : dot(n, p);
    return test > 0.0 ? -1.0 : 1.0;
}

#ifdef GW_STAGE_FRAG
float specularAAKernel(vec3 n) {
    const vec3 dnDx = dFdx(n);
    const vec3 dnDy = dFdy(n);
    const float v = dot(dnDx, dnDx) + dot(dnDy, dnDy);
    return (v > 0.0 && v < 1.0e12) ? min(0.045, 0.08 * v) : 0.0;
}
#endif

float applySpecularAA(float kernelRough, float r) {
    return sqrt(clamp(r * r + kernelRough, 0.0, 1.0));
}

vec2 terVarHash(vec2 s) {
    s = fract(s * vec2(1271.5151, 3337.8237));
    s += dot(s, s.yx + 19.19);
    return fract((s.xx + s.yy) * s.yx);
}

struct TerVarOffsets {
    vec2 off1;
    vec2 off2;
    float tap1W;
};

TerVarOffsets computeTerVarOffsets(vec2 uv, float scale) {
    const vec2 uvs = uv * scale;
    // Match TerrainVariation.hlsl mul(float2x2(1.0, 0.0, -0.57735027, 1.15470054), uvs).
    const vec2 skewUV = vec2(uvs.x, -0.57735027 * uvs.x + 1.15470054 * uvs.y);
    const vec2 vxID = floor(skewUV);
    const vec2 fr = fract(skewUV);
    const float bz = 1.0 - fr.x - fr.y;
    vec3 c0, c1, c2;
    if (bz > 0.0) {
        c0 = vec3(vxID, bz);
        c1 = vec3(vxID + vec2(0.0, 1.0), fr.y);
        c2 = vec3(vxID + vec2(1.0, 0.0), fr.x);
    } else {
        c0 = vec3(vxID + 1.0, -bz);
        c1 = vec3(vxID + vec2(1.0, 0.0), 1.0 - fr.y);
        c2 = vec3(vxID + vec2(0.0, 1.0), 1.0 - fr.x);
    }
    vec3 tmp;
    if (c1.z > c0.z) { tmp = c0; c0 = c1; c1 = tmp; }
    if (c2.z > c0.z) { tmp = c0; c0 = c2; c2 = tmp; }
    if (c2.z > c1.z) { tmp = c1; c1 = c2; c2 = tmp; }
    float w1 = clamp(c0.z, 0.0, 1.0);
    w1 *= w1;
    float w2 = clamp(c1.z, 0.0, 1.0);
    w2 *= w2;
    const float rankFade = smoothstep(0.0, 0.1, c1.z - c2.z);
    const float domGuard = smoothstep(0.0, 0.02, c0.z - c1.z);
    w2 *= mix(1.0, rankFade, domGuard);
    TerVarOffsets o;
    o.off1 = terVarHash(c0.xy);
    o.off2 = terVarHash(c1.xy);
    o.tap1W = w1 / max(w1 + w2, 1.0e-8);
    return o;
}

float terVarWeight(vec4 s1, vec4 s2, float tap1W, float inf) {
    const vec3 kLuma = vec3(0.2126, 0.7152, 0.0722);
    const float h1 = mix(dot(s1.rgb, kLuma), s1.a, step(0.001, s1.a));
    const float h2 = mix(dot(s2.rgb, kLuma), s2.a, step(0.001, s2.a));
    const float w1 = tap1W * (1.0 + inf * h1);
    const float w2 = (1.0 - tap1W) * (1.0 + inf * h2);
    return w1 / max(w1 + w2, 1.0e-8);
}

bool evalOuterOrFadeDiscard(
    GpuWorldFrame f, GpuWorldInstance inst, vec3 worldPos, vec2 vpos,
    bool isTerrainSplat, bool isOuterWater, bool isOuterGrass, bool isOuterBush
) {
    // 1. Per-instance fade alpha (> 0 fade-in: keep ign < absFade; < 0 OuterRing handoff: keep 1 - ign < absFade).
    const float absFade = abs(inst.bmax.w);
    if (absFade < 0.999) {
        const float ign = ignNoise(vpos, f.outerObjClip.z);
        const float n = (inst.bmax.w < 0.0) ? (1.0 - ign) : ign;
        if (absFade <= 0.001 || n >= absFade)
            return true;
    }
    // 2. Outer-ring circular horizon complementary IGN dither.
    if (f.camWorldPos.w > 0.5) {
        const float rDist = length(worldPos.xy);
        if (isTerrainSplat || isOuterWater) {
            if (f.outerTerClip.x > 0.0) {
                const float dOuter = (f.outerTerClip.x - rDist) * f.outerTerClip.y;
                if (dOuter <= 0.0) return true;
                if (dOuter < 1.0 && ignNoise(vpos, f.outerTerClip.z) >= dOuter) return true;
            }
        } else if (isOuterGrass) {
            if (f.outerGrassFade.w <= 0.0) return true;
            if (f.outerGrassFade.y > f.outerGrassFade.x) {
                const float gIn  = clamp((rDist - f.outerGrassFade.x) / max(f.outerGrassFade.y - f.outerGrassFade.x, 1.0), 0.0, 1.0);
                const float gOut = (f.outerGrassFade.w > f.outerGrassFade.z)
                    ? clamp((f.outerGrassFade.w - rDist) / max(f.outerGrassFade.w - f.outerGrassFade.z, 1.0), 0.0, 1.0)
                    : 1.0;
                const float gCov = min(gIn, gOut);
                if (gCov <= 0.001) return true;
                if (gCov < 0.999 && ignNoise(vpos, f.outerObjClip.z) >= gCov) return true;
            }
        } else if (isOuterBush) {
            if (f.outerGrassFade.w <= 0.0) return true;
            if (f.outerGrassFade.w > f.outerGrassFade.z) {
                const float bOut = clamp((f.outerGrassFade.w - rDist) / max(f.outerGrassFade.w - f.outerGrassFade.z, 1.0), 0.0, 1.0);
                if (bOut <= 0.001) return true;
                if (bOut < 0.999 && ignNoise(vpos, f.outerObjClip.z) >= bOut) return true;
            }
        } else {
            if (f.outerObjClip.x > 0.0) {
                const float dOuter = (f.outerObjClip.x - rDist) * f.outerObjClip.y;
                if (dOuter <= 0.0) return true;
                if (dOuter < 1.0 && ignNoise(vpos, f.outerObjClip.z) >= dOuter) return true;
            }
        }
    }
    return false;
}

bool isFoliageCutout(uint instFlags) {
    if ((instFlags & GW_FLAG_SKINNED) != 0u) return false;
    const uint matCls = (instFlags >> 8u) & 0xFu;
    return (matCls == 5u) || ((instFlags & (GW_FLAG_PLANT_WIND | GW_FLAG_OUTER_GRASS | GW_FLAG_OUTER_BUSH)) != 0u);
}

float evalAlphaCutoutPreHash(
    GpuWorldFrame f, GpuWorldInstance inst, float diffAlpha, float vColorAlpha,
    float mipBias, vec2 texSz, vec2 duv1, vec2 duv2, out float alphaRefVal
) {
    const bool hasVAlpha = inst.bmin.w < -1.0;
    alphaRefVal = hasVAlpha ? (-inst.bmin.w - 2.0) : inst.bmin.w;
    float cutAlpha = hasVAlpha ? (diffAlpha * vColorAlpha) : diffAlpha;
    if (f.texParams.y > 0.5 && f.alphaHash.w > 0.0 && (f.alphaHash.x < 1.5 || isFoliageCutout(inst.geom.w)) && inst.tex.x != 0u) {
        const float q = floor(f.alphaHash.w * 0.5);
        const float scale = f.alphaHash.w - 2.0 * q;
        const vec2 dx = duv1 * texSz;
        const vec2 dy = duv2 * texSz;
        const float footprint = max(dot(dx, dx), dot(dy, dy));
        const float mip = 0.5 * log2(max(footprint, 1.0e-12)) + mipBias;
        cutAlpha = clamp(cutAlpha * (1.0 + max(mip, 0.0) * scale), 0.0, 1.0);
    }
    return cutAlpha;
}

bool evalAlphaCutoutDiscard(GpuWorldFrame f, uint instFlags, float cutAlpha, float alphaRefVal, float alphaFw, vec2 vpos) {
    if (f.texParams.y > 0.5 && f.alphaHash.x > 0.5) {
        const float style = floor(f.alphaHash.z * (1.0 / 16.0));
        const float edgeMul = max(f.alphaHash.z - 16.0 * style, 1.0 / 255.0);
        const float ref = alphaRefVal;
        const bool foliage = isFoliageCutout(instFlags);
        float coverage;
        if (f.alphaHash.x > 1.5 && !foliage) {
            const float band = style > 5.5 ? 3.0 : style > 4.5 ? 1.5 : style > 2.5 ? 2.0 : 1.0;
            coverage = clamp((cutAlpha - ref) * band + ref, 0.0, 1.0);
        } else {
            // Mode 1 & World Foliage: keep solid leaf/needle cores 100% opaque (no Mode-2 screen-door sky bleed),
            // smoothing only the narrow anti-aliased fringe centered at alphaRefVal (matches GpuGrassCard.frag).
            const float width = max(alphaFw * edgeMul, foliage ? 0.06 : (1.0 / 255.0));
            coverage = clamp((cutAlpha - ref) / width + 0.5, 0.0, 1.0);
            if (foliage) {
                if (coverage >= 0.996) return false;
                if (coverage <= 0.004) return true;
            }
        }
        const vec2 p = vpos + (style < 0.5 ? f.alphaHash.y : 0.0);
        const float noise = fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))) + (style < 0.5 ? 0.0 : f.alphaHash.y));
        cutAlpha = (coverage > noise) ? 1.0 : -1.0;
    }
    return cutAlpha < alphaRefVal;
}
