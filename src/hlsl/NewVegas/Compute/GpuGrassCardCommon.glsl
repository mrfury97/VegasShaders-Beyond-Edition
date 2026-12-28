// Shared std430 layouts and vertex math for GPU-driven vanilla grass cards (1.9-gpuworld).
// Struct layouts must match GpuDrivenWorld.cpp byte-for-byte.
#include "GpuWorldCommon.glsl"

struct GpuGrassFrame {
    vec4  vpRows[4];          // columns of cam-rel ViewProjMatrix
    vec4  frustumPlanes[6];   // normalized frustum planes in cam-rel world space
    vec4  camPos;             // xyz = CameraPosition, w = float(batchCount)
    vec4  windData;           // c4 WindData (xy = sway axis, z = mag, w = phase)
    vec4  windLanes;          // GrassWind::Lanes (xy = wave vec, z = lean, w = flutter)
    vec4  grassPairing;       // x = 1, y = sandstorm sway, z = gust clock, w = 0
    vec4  alphaParam;         // x = alphaRef fallback, y = 0, z = fadeStart, w = max(fadeRange, 1.0)
    vec4  bendData;           // xyz = cam-rel bend origin, w = 1 / radius
    vec4  translucency;       // xyz = TESR_Translucency.xyz, w = BendPush
    vec4  sunDir;             // xyz = DiffuseDir, w = AddlParams.x
    vec4  sunColor;           // xyz = DiffuseColor (stored curve), w = SkyLightScale ? 1.0 : 0.0
    vec4  ambientColor;       // xyz = AmbientColor (stored curve), w = gamma
    vec4  fogColor;           // xyz = fog RGB (stored), w = fogOn
    vec4  fogParams;          // x = fogStart, y = invFogRange, z = fogPower, w = invGamma
    vec4  brightness;         // TESR_GrassBrightness (x = Brightness, y = NightBrightness, z = 1-shade, w = class)
    vec4  pbrMisc;            // x = linearSceneOut, y = Data.z (LightScale), z = Data.w (AmbientScale), w = LinearScales.z (LinScaleSky)
    vec4  materialParams;     // x = normalStrength, y = specStrength, z = specGloss, w = bendDebug
    vec4  extraParams;        // x = falloffExp, y = mipBias, z = alphaHashLive, w = 0
    vec4  skySH[9];           // TESR_SkyIrradianceObjects[0..8]
    vec4  lightData;          // x = lampCount, y = linScale(Strength), z = deferredGrassLamps, w = debugMode
    vec4  lampPos[8];         // cam-rel LightPosition[0..7]
    vec4  lampColor[8];       // stored LightColor[0..7]
    vec4  hizOrigin;          // xyz = curCam - prevCam, w = prevHizValid
    vec4  hizSide;            // xyz = prevView.side * fu, w = Ou
    vec4  hizUp;              // xyz = prevView.up * (-fv), w = Ow
    vec4  hizFwd;             // xyz = prevView.fwd, w = prevView.n
    vec4  hizDim;             // x = prevW0, y = prevH0, z = activeW, w = activeH
    uvec4 curHizLvl[6];       // x = off, y = w, z = h, w = 0 (current-frame opaque reversed-Z MidHiz)
    uvec4 limits;             // x = maxVisibleTotal, y = batchCount, z = reversedDepth, w = (vpOriginY<<16)|vpOriginX
    vec4  alphaHash;          // AlphaHash::Constant (x=mode, y=offset, z=width+16*style, w=farCoverage)
    vec4  linSunBase;         // xyz = LinColor(sunColor * pbrMisc.y), w = dot(xyz, luma)
    vec4  fdHue;              // xyz = linSunBase / lum (or 0), w = 1/dot(fdHue, fdHue) (or 0)
    vec4  linAmbBase;         // xyz = LinColor(ambientColor * pbrMisc.z), w = exp2(mipBias)
    vec4  thinLodParams;      // x = thinStart, y = thinStrength, z = lod1Dist, w = lod2Dist
    vec4  thinRingParams;     // x = nearEnd, y = thinEnd, z = wetness (0..1), w = terrainSnapValid (0/1)
}; // 70 * 16 = 1120 bytes

struct GpuGrassBatch {
    vec4  scaleMask;          // xyz = ScaleMask c2, w = tuftBoundRadius
    vec4  lodBatch;           // x = lodX, y = lodY, z = packHalf2x16(bminZ, heightSpan), w = alphaRef
    uvec4 geom;               // x = firstIndex, y = indexCount, z = vertexOffset, w = flags (bits 0..1 variant, bit 2 twoSided, bit 3 hasVColor, bit 4 isStatic, bits 5..6 smpIdx, bit 7 hasLod1, bit 8 hasLod2, bits 16..23 chunkFade 0..255)
    uvec4 texAndTufts;        // x = diffuseTexSlot, y = normalTexSlot, z = tuftOffset, w = tuftCount
}; // 64 bytes

struct GpuGrassVisibleTuft {
    uvec4 data;               // x = batchIdx, y = globalTuftIdx, z = floatBitsToUint(fade), w = packHalf2x16(vec2(thinWiden, float(ring)))
}; // 16 bytes

// World-locked deterministic hash (independent of batch sort order or camera orientation)
float HashUnit3(ivec3 cell) {
    const uvec3 u = uvec3(cell) ^ uvec3(0x9E3779B9u, 0x85EBCA6Bu, 0xC2B2AE35u);
    uint h = u.x * 374761393u + u.y * 668265263u + u.z * 2147483647u;
    h = (h ^ (h >> 13u)) * 1274126177u;
    h ^= (h >> 16u);
    return float(h & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

vec3 GrassWindMove(vec4 inst, vec4 lanes, float clock, float swing, vec4 windData, float weight, float height) {
    const float lenSq = dot(lanes.xy, lanes.xy);
    const vec2 dir = lanes.xy * inversesqrt(max(lenSq, 1.0e-12));
    const float gustPhase = clock * 0.25;
    const float along = dot(inst.xy, lanes.xy);
    const float front = 0.5 + 0.5 * sin(gustPhase - along);
    const float patchW = 0.75 + 0.25 * sin(gustPhase - 0.5 * (along + inst.y * lanes.x - inst.x * lanes.y));
    const float flAngle = 2.0 * clock + inst.w + (inst.x - inst.y) * 0.0078125;
    const vec2 flutter = vec2(sin(flAngle), cos(flAngle));
    const float alongWind = swing * length(windData.xy) + lanes.z * front * front * patchW + lanes.w * flutter.x;
    const vec2 xy = (dir * alongWind + vec2(-dir.y, dir.x) * (lanes.w * 0.5 * flutter.y)) * (windData.z * weight);
    const float h = max(height, 1.0e-6);
    return vec3(xy, -min(dot(xy, xy) * 0.5 / h, h));
}

vec3 GrassBend(vec3 rootRel, vec3 offset, vec4 bend, float push, out float reached) {
    const vec2 away = rootRel.xy + offset.xy - bend.xy;
    const float invLen = inversesqrt(dot(away, away) + 1.0);
    float falloff = max(1.0 - bend.w / invLen, 0.0);
    falloff *= falloff;
    reached = falloff;
    return vec3(away * invLen * (falloff * push * max(offset.z, 0.0)), 0.0);
}

// Radial distance LOD fade (100% invariant to camera yaw & pitch in both main and shadow passes)
float GrassLODFade(float instDist, float heightScale, vec4 lodBatch) {
    return (lodBatch.x > 0.0) ? clamp(lodBatch.x * heightScale / max(instDist, 1.0) - lodBatch.y, 0.0, 1.0) : 1.0;
}

void ComputeGrassLocalOffset(
    in vec4 inst,
    in vec3 relPos,
    in GpuGrassBatch batch,
    in GpuGrassFrame f,
    in GpuWorldVertex vert,
    in float vertAlpha,
    in float thinWiden,
    in bool isFarLod,
    out vec3 outPosOffset,
    out vec3 outLightNormal,
    out float outLightScale,
    out float outBendReach)
{
    const uint variant = batch.geom.w & 3u;
    const vec4 ff = fract(inst);
    const vec3 locOrient = (ff.xyz - 0.5) * 2.0;
    outLightScale = ff.w * 0.75 + 0.25;

    const float isStaticFlag = ((batch.geom.w & 16u) != 0u) ? 1.0 : 0.0;
    vec3 scl = (0.01 * inst.w) * batch.scaleMask.xyz + 1.0;
    // Mild horizontal fullness (+8%, down from +22%) so remeshed blades keep natural silhouettes without bloated sticks
    scl.xy *= max(thinWiden, 1.0) * ((isStaticFlag < 0.5) ? 1.08 : 1.0);
    const vec3 localP = scl * vec3(vert.px, vert.py, vert.pz);
    const vec3 vn = UnpackOctSnorm2x16(vert.normOct);

    vec3 basePos;
    if (variant >= 2u) {
        const bool useAlt = (abs(locOrient.y) >= abs(locOrient.x)) && (abs(locOrient.z) >= abs(locOrient.x));
        const vec3 locPerp = useAlt ? vec3(0.0, -locOrient.z, locOrient.y) : vec3(-locOrient.z, 0.0, locOrient.x);
        const vec3 tanVec = normalize(locPerp);
        const vec3 binVec = cross(tanVec, locOrient);
        basePos = binVec * localP.x + tanVec * localP.y + locOrient * localP.z;
        outLightNormal = (variant == 3u)
            ? (binVec * vn.x + tanVec * vn.y + locOrient * vn.z)
            : locOrient;
    } else {
        basePos = localP;
        outLightNormal = (variant == 1u) ? vn : locOrient;
    }

    float ph = (inst.x + inst.y) * 0.0078125 + f.windData.w;
    ph = fract(ph * 0.159154937 + 0.5) * 6.28318548 - 3.14159274;
    float swingF = sin(ph);
    if (f.grassPairing.y > 0.0) {
        const float gustF = 0.75 + 0.25 * sin(f.grassPairing.z * 0.25 - dot(inst.xy, f.windData.xy) * 0.0078125);
        const float flutterF = sin(f.grassPairing.z + (inst.x - inst.y) * 0.0078125);
        swingF = swingF * (1.0 + f.grassPairing.y) + 1.5 * f.grassPairing.y * (0.75 * gustF + 0.25 * flutterF);
    }
    const float wWeight = vertAlpha * vertAlpha;
    const float isStatic = ((batch.geom.w & 16u) != 0u) ? 1.0 : 0.0;
    vec3 posW = basePos;
    if (dot(f.windLanes.xy, f.windLanes.xy) > 0.0 && isStatic < 0.5) {
        posW += GrassWindMove(inst, f.windLanes, f.grassPairing.z, swingF, f.windData, wWeight, localP.z);
    } else {
        const float swayF = swingF * f.windData.z * wWeight * (1.0 - isStatic);
        posW.xy += swayF * f.windData.xy;
    }

    outBendReach = 0.0;
    if (!isFarLod && isStatic < 0.5 && f.translucency.w > 0.0) {
        const vec2 bDiff = relPos.xy - f.bendData.xy;
        if (dot(bDiff, bDiff) * (f.bendData.w * f.bendData.w) < 2.25) {
            posW += GrassBend(relPos, posW, f.bendData, f.translucency.w, outBendReach) * (1.0 - isStatic);
        }
    }
    // World-space wind normal tilt: gently tip blade shading normals along wind/bend sway so sunlit gusts sweep across fields
    if (isStatic < 0.5) {
        const vec2 swayXY = posW.xy - basePos.xy;
        if (dot(swayXY, swayXY) > 1.0e-4) {
            const vec3 tiltedN = outLightNormal + vec3(swayXY * 0.045, 0.0);
            const float tLen2 = dot(tiltedN, tiltedN);
            if (tLen2 > 1.0e-8) outLightNormal = tiltedN * inversesqrt(tLen2);
        }
    }
    outPosOffset = posW;
}
