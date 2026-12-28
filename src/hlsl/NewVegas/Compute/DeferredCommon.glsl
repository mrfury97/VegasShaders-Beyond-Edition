// Shared G-buffer decode and PBR BRDF helpers for the deferred compute passes
// (DeferredSun.comp, DeferredLamps.comp, FlashlightDeferred.comp).
// Included immediately after HasFlag(uint bit), the kFlag constants (kFlagPbrV2 among them) and the cb uniform block.

float shades(vec3 a, vec3 b) { return max(dot(a, b), 0.0); }

vec3 ShadowDecodeNormal(vec2 e) {
    vec3 n = vec3(e, 1.0 - abs(e.x) - abs(e.y));
    float t = clamp(-n.z, 0.0, 1.0);
    n.xy += vec2(n.x >= 0.0 ? -t : t, n.y >= 0.0 ? -t : t);
    return normalize(n);
}

vec3 ShadowFacingNormal(vec3 n, vec3 worldPos) {
    float len2 = dot(n, n);
    n = len2 > 1.0e-6 ? n * inversesqrt(len2) : vec3(0.0, 0.0, 1.0);
    return n * (dot(n, worldPos) > 0.0 ? -1.0 : 1.0);
}

float GBufferRoughness(float b) {
    return (b >= 0.0 && b <= 1.0) ? b : (b <= -1.99 && b >= -3.01) ? (-2.0 - b) : 1.0;
}

float FDModel(float r) {
    const float m = floor(r + 0.01);
    if (HasFlag(kFlagGBufferV2)) return m >= 15.5 ? m - 16.0 : m;
    return m;
}

// IEEE FP16 ULP is 1/64 in [16, 32), so 0.49 * 1.0 rounds down to 31/64 = 0.484375.
// Dividing by 0.484375 restores exact 1.0 for pure metals, and skipping model 4 prevents FD_FAR_LAND_MARK (20 + 1/64) bleeding.
float DecodeGBufferMetal(float r) {
    if (abs(FDModel(r) - 4.0) < 0.5) return 0.0;
    return clamp((r - floor(r + 0.004)) / 0.484375, 0.0, 1.0);
}

float FDLightFreeKeep(float a) {
    if (HasFlag(kFlagGBufferV2)) return saturate(a > 2.5 ? a - 3.0 : a - 1.0);
    const float base = a < 4.5 ? 3.0 : a < 6.5 ? 5.0 : 7.0;
    return saturate(a - base);
}

float FDAddedLightKeep(float a) {
    if (HasFlag(kFlagGBufferV2)) return saturate(a > 2.5 ? a - 3.0 : a > 1.0001 ? a - 1.0 : a);
    return a > 2.5 ? FDLightFreeKeep(a) : saturate(a);
}

void FDSunVisDecode(float a, out float vis, out float f0) {
    const float q = (a > 0.99 && a < 2.005) ? floor(abs(a - (a > 1.5 ? 2.0 : 1.0)) * 1024.0 + 0.5) : 0.0;
    const float s = floor((q + 0.5) / 48.0);
    vis = 1.0 - (q - 48.0 * s) / 47.0;
    f0 = s > 0.5 ? (s - 1.0) * 0.01 : 0.04;
}

float FDSpecF0Decode(float a) {
    float vis, f0;
    FDSunVisDecode(a, vis, f0);
    return f0;
}

vec3 LinColor(vec3 c) {
    if (HasFlag(kFlagLinearLighting) && cb.linearLighting.x > 1.0) return pow(max(c, vec3(0.0)), vec3(cb.linearLighting.x));
    return c;
}

float LinScale(float s) {
    if (HasFlag(kFlagLinearLighting) && cb.linearLighting.x > 1.0) return pow(max(s, 0.0), cb.linearLighting.x);
    return s;
}

vec3 ReflectivityF0(vec3 f0) { return clamp(f0 + f0 * cb.pbrMath.y, 0.0, 1.0); }

vec3 ReflectivityF0Rough(vec3 f0, float r) {
    const float s = 1.0 - clamp(r, 0.0, 1.0);
    const float yEff = cb.pbrMath.y > 0.0 ? cb.pbrMath.y * (s * s) : cb.pbrMath.y;
    return clamp(f0 + f0 * yEff, 0.0, 1.0);
}

vec3 RoughReflectivityF90(vec3 f0, float r, float metal) {
    const float s = 1.0 - clamp(r, 0.0, 1.0);
    const float yEff = cb.pbrMath.y > 0.0 ? cb.pbrMath.y * (s * s) : cb.pbrMath.y;
    const vec3 f90 = vec3(clamp(1.0 + yEff, 0.0, 1.0));
    return max(f90 * s, f0);
}

vec3 Fresnel(vec3 f0, vec3 f90, float cosT) {
    float omc = 1.0 - cosT;
    float omc2 = omc * omc;
    return f0 + (f90 - f0) * (omc2 * omc2 * omc);
}

vec3 MultiScatterMetalBoost(vec3 f0, float r, float NdotV, float metal) {
    if (metal <= 0.001) return vec3(1.0);
    const vec4 c0 = vec4(-1.0, -0.0275, -0.572, 0.022);
    const vec4 c1 = vec4(1.0, 0.0425, 1.04, -0.04);
    vec4 mixed = r * c0 + c1;
    float a004 = min(mixed.x * mixed.x, exp2(-9.28 * NdotV)) * mixed.x + mixed.y;
    vec2 ab = vec2(-1.04, 1.04) * a004 + mixed.zw;
    float ess = clamp(ab.x + ab.y, 0.12, 1.0);
    vec3 comp = 1.0 + f0 * (1.0 / ess - 1.0);
    return mix(vec3(1.0), min(comp, vec3(2.2)), metal);
}

vec3 HueShift(vec3 c, float angle) {
    const vec3 k = vec3(0.57735027);
    return c * cos(angle) + cross(k, c) * sin(angle) + k * dot(k, c) * (1.0 - cos(angle));
}

vec3 ApplyPearlescence(vec3 col, float NdotV, float pearl, float metal) {
    if (pearl <= 0.001 || metal <= 0.35) return col;
    vec3 c = clamp(col, vec3(0.0), vec3(1.0));
    float fMax = max(c.r, max(c.g, c.b));
    float fMin = min(c.r, min(c.g, c.b));
    float sat = (fMax - fMin) / max(fMax, 1.0e-4);
    float satMask = smoothstep(0.10, 0.40, sat);
    float omv = clamp(1.0 - NdotV, 0.0, 1.0);
    float graze = pow(omv, 1.15);
    vec3 hueShifted = HueShift(c, -0.95 * pearl * (0.20 + 0.80 * graze));
    vec3 filmWave = 0.50 + 0.50 * cos(omv * 5.2 + vec3(0.0, 2.094395, 4.18879));
    float lum = max(dot(c, vec3(0.2126, 0.7152, 0.0722)), 0.14);
    vec3 thinFilm = mix(c, lum * (0.35 + 1.15 * filmWave), clamp(0.22 + 0.78 * graze, 0.0, 1.0));
    vec3 pearlCol = mix(thinFilm, hueShifted, satMask);
    return mix(col, clamp(pearlCol, vec3(0.0), vec3(1.0)), pearl * smoothstep(0.35, 0.75, metal));
}

vec3 PearlF90Tint(vec3 metalCol, float pearl, float metal) {
    if (pearl <= 0.001 || metal <= 0.35) return vec3(1.0);
    float pTop = max(metalCol.r, max(metalCol.g, metalCol.b));
    return mix(vec3(1.0), clamp(metalCol / max(pTop, 0.25), vec3(0.0), vec3(1.0)), pearl * smoothstep(0.35, 0.75, metal) * 0.75);
}

vec3 CandyCoatAbsorption(vec3 metalCol, float NdotV, float coatAmt, float metal) {
    if (coatAmt <= 0.001 || metal <= 0.05) return vec3(1.0);
    vec3 c = clamp(metalCol, vec3(0.0), vec3(1.0));
    float fMax = max(c.r, max(c.g, c.b));
    float fMin = min(c.r, min(c.g, c.b));
    float sat = (fMax - fMin) / max(fMax, 1.0e-4);
    float satMask = smoothstep(0.14, 0.45, sat);
    vec3 tCol = mix(vec3(1.0), c / max(fMax, 1.0e-4), satMask);
    float pathLen = (1.0 / max(NdotV, 0.28) - 1.0) * 0.55;
    float metalMask = smoothstep(0.05, 0.40, metal);
    return exp(-(vec3(1.0) - tCol) * (1.85 * clamp(coatAmt, 0.0, 1.0) * satMask * metalMask * pathLen));
}

float GGXPi(float nh, float r) {
    float r2 = r * r;
    float aSq = r2 * r2;
    float dTerm = max((nh * aSq - nh) * nh + 1.0, 1.0e-5);
    return aSq / (dTerm * dTerm);
}

vec3 BRDFPi(float r, vec3 F, float nv, float nl, float nh, bool allowSmith) {
    const float dPi = GGXPi(nh, r);
    if (allowSmith && (HasFlag(kFlagSmithCorrelated) || HasFlag(kFlagSmithCorrTest))) {
        const float r2 = r * r;
        const float aSq = r2 * r2;
        const float visV = nl * sqrt(nv * nv * (1.0 - aSq) + aSq);
        const float visL = nv * sqrt(nl * nl * (1.0 - aSq) + aSq);
        const vec3 corr = dPi * (0.5 / (visV + visL)) * F;
        if (!HasFlag(kFlagSmithCorrTest)) return corr;
        const float rp1 = r + 1.0;
        const float kk = (rp1 * rp1) * 0.125;
        const float invK = 1.0 - kk;
        const vec3 legacy = dPi * (0.25 / ((nv * invK + kk) * (nl * invK + kk))) * F;
        return legacy + (corr - legacy) * cb.pbrMath.x;
    }
    const float rp1 = r + 1.0;
    const float kk = (rp1 * rp1) * 0.125;
    const float invK = 1.0 - kk;
    const float vis = 0.25 / ((nv * invK + kk) * (nl * invK + kk));
    return dPi * vis * F;
}

vec3 BRDFPi(float r, vec3 F, float nv, float nl, float nh) {
    return BRDFPi(r, F, nv, nl, nh, true);
}

float SmithCorrelatedKeep(float NdotV, float roughness) {
    const float rc = max(roughness, 0.056);
    const float sq = sqrt(clamp(NdotV, 0.02, 1.0));
    const float q0 = 0.8720785 + sq * (2.377077 + sq * (-15.78768 + sq * (20.7581 + sq * (-8.469884 + sq * 0.2183369))));
    const float q1 = -2.350215 + sq * (6.164611 + sq * (12.53951 + sq * (-24.69559 + sq * 9.321004)));
    const float q2 = -4.584592 + sq * (-17.91134 + sq * (14.6047 + sq * 0.8975321));
    const float q3 = 20.67309 + sq * (6.171803 + sq * (-8.573712));
    const float q4 = -22.05094 + sq * 2.260031;
    const float q5 = 7.527356;
    const float surplus = q0 + rc * (q1 + rc * (q2 + rc * (q3 + rc * (q4 + rc * q5))));
    const float r2 = roughness * roughness;
    const float lossClamp = 1.0 - min(1.0e5 * r2 * r2, 1.0);
    return 1.0 - clamp(surplus * (1.0 - lossClamp * lossClamp), 0.0, 1.0);
}

float DiffuseEnergyKeep(float NdotV, float roughness) {
    if (HasFlag(kFlagSmithCorrTest)) return 1.0 + (SmithCorrelatedKeep(NdotV, roughness) - 1.0) * cb.pbrMath.x;
    if (HasFlag(kFlagSmithCorrelated)) return SmithCorrelatedKeep(NdotV, roughness);
    if (!HasFlag(kFlagDiffuseKeep)) return 1.0;
    const float tv = clamp((NdotV - 0.055) * (1.0 / 0.525), 0.0, 1.0);
    const float rx = clamp((0.53 - roughness) * (1.0 / 0.461), 0.0, 1.0);
    const float lowRough = clamp((roughness - 0.02) * (1.0 / 0.05), 0.0, 1.0);
    const float inv = 1.0 - tv;
    const float bump = rx * lowRough * tv * inv * inv * ((0.10380582 + 0.69366243 * rx) + tv * (0.27762281 - 0.88561283 * rx));
    return cb.pbrMath.x > 0.5 ? 1.0 - bump * (1.0 / 0.95) : 1.0;
}


// ---- PBR v2 (PbrCore.glsl; [Shaders.PBR.Main] PbrV2, each pass's kFlagPbrV2) ----------------------------------------------
// What the passes share to call the one BRDF: the pixel's surface from the values they already decode, and one light with the
// metal paint extras (pearlescence, candy coat) the old path had.
#define PBR_DFG(i) cb.pbrDfg[i].xyz
#include "PbrCore.glsl"

struct PbrV2Pixel {
    PbrSurf s;
    vec3  metalCol;
    float metal;
    float clearcoat;
};

// graded: the albedo after the saturation setting. dielF0: the non-metal's head-on reflectance (the G-buffer's, or 0.04).
// The Reflectivity setting scales F0 as before (rough surfaces take less of a boost); F90 stays 1.
PbrV2Pixel PbrV2Setup(vec3 graded, float metal, float r, float dielF0, vec3 N, vec3 V, float clearcoat, float pearl) {
    PbrV2Pixel p;
    const float NdotV = dot(N, V);
    p.metalCol = ApplyPearlescence(graded, max(NdotV, 0.00001), pearl, metal);
    p.metal = metal;
    p.clearcoat = (clearcoat > 0.001 && metal > 0.05) ? clearcoat : 0.0;
    const vec3 f0 = ReflectivityF0Rough(mix(vec3(dielF0), p.metalCol, metal), r);
    p.s.NdotV = clamp(NdotV, 1.0e-4, 1.0);
    p.s.alpha = PbrAlpha(r);
    p.s.a2 = p.s.alpha * p.s.alpha;
    p.s.f0 = f0;
    p.s.visVBase = sqrt(p.s.NdotV * p.s.NdotV * (1.0 - p.s.a2) + p.s.a2);
    const float g = clamp((1.0 / 18.0) * log2(2.0 / p.s.a2 - 1.0), 0.0, 1.0);
    p.s.chanFdV = 1.0 - 0.75 * PbrPow5(1.0 - p.s.NdotV);
    p.s.chanFdMix = clamp(2.2 * g - 0.5, 0.0, 1.0);
    p.s.chanFbScale = (34.5 * g - 59.0) * g + 24.5;
    p.s.chanFbExp = -max(73.2 * g - 21.2, 8.9);
    const vec3 dfg = PbrDfg(p.s.NdotV, r);
    const float ess = max(dfg.x + dfg.y, 1.0e-3);
    p.s.specScale = vec3(1.0) + f0 * (1.0 / ess - 1.0);
    const float f0Max = max(f0.x, max(f0.y, f0.z));
    // PbrDfgLut.h is pre-integrated for F90 = 1.0; keep analytic F90 = clamp(50 * f0Max, 0, 1) to match Kulla-Conty specScale
    // while reserving roughness-damped F90 strictly for PbrV2IblEnvSpec. Preserve VanillaBridge's capped dielectric diffuse F0 split.
    p.s.f90 = clamp(50.0 * f0Max, 0.0, 1.0);
    p.s.envSpec = (f0 * dfg.x + vec3(p.s.f90 * dfg.y)) * p.s.specScale;
    const vec3 f0Diff = (metal < 0.05 && dielF0 > 0.04) ? ReflectivityF0Rough(mix(vec3(0.04), p.metalCol, metal), r) : f0;
    const vec3 specScaleDiff = (metal < 0.05 && dielF0 > 0.04) ? (vec3(1.0) + f0Diff * (1.0 / ess - 1.0)) : p.s.specScale;
    const vec3 envSpecDiff = (metal < 0.05 && dielF0 > 0.04) ? ((f0Diff * dfg.x + vec3(p.s.f90 * dfg.y)) * specScaleDiff) : p.s.envSpec;
    const vec3 kD = max(vec3(1.0) - envSpecDiff, vec3(0.0)) * (1.0 - metal);
    p.s.diffuse = graded * kD * dfg.z;
    return p;
}

// Non-SPECULAR vanilla meshes lack an authored specular gloss mask (DXT1 normal maps read alpha = 1.0 -> r ~ 0.043).
// Under PbrV2, give them physical rough-dielectric shading instead of zero-specular Lambert: treat < 0.08 as unauthored
// matte (0.78), otherwise preserve per-texel variation within [0.55, 0.92], with subtle dielectric F0 = 0.025 (IOR ~1.38).
const float kPbrV2MatteF0 = 0.025;
float PbrV2MatteRough(float r) { return r < 0.08 ? 0.78 : clamp(r, 0.55, 0.92); }

// Unified IBL helpers (Lagarde 2014 Eq. 69 dominant direction + premultiplied cube unpack + local-light energy match + SpecularOcc).
vec3 PbrV2DominantDir(vec3 N, vec3 V, float rough) {
    const float s = clamp(1.0 - rough, 0.0, 1.0);
    const float f = s * (sqrt(s) + rough);
    return PbrNormalize(mix(N, reflect(-V, N), f));
}
float PbrV2CubeLod(float rough, float maxMip, float invCubeStrength) {
    return rough * maxMip * mix(invCubeStrength, 1.0, clamp((rough - 0.2) / 0.3, 0.0, 1.0));
}
vec3 PbrV2MatchEnvCube(vec3 localEnv, vec4 sharp, vec4 coarse, float cubeWeight, float localLum, float invCubeStrength, float metal) {
    vec4 m = sharp + coarse * (1.0 - clamp(sharp.a, 0.0, 1.0));
    vec3 liveLin = max(m.rgb / max(m.a, 1.0e-4), vec3(0.0));
    liveLin /= 1.0 + max(liveLin.r, max(liveLin.g, liveLin.b)) * 0.25;
    const float liveLum = dot(liveLin, vec3(0.2126, 0.7152, 0.0722));
    const float ratio = clamp((localLum * mix(2.0, 2.5, metal)) / max(liveLum * invCubeStrength, 1.0e-4), 0.0, 1.0);
    const float occ = mix(1.0, ratio, mix(1.0, 0.85, metal));
    return mix(localEnv, liveLin * occ, cubeWeight * clamp(m.a, 0.0, 1.0));
}
// Roughness-damped grazing F90 for split-sum IBL (matches Reflections.glsl EnvironmentFresnelF0):
// prevents rough matte surfaces (r = 0.75..0.95) from picking up a bright grey milky film from
// a single room-wide probe, while keeping glossy dielectrics and all metals rich and crisp.
vec3 PbrV2IblEnvSpec(PbrV2Pixel p, float rough) {
    const vec2 dfg = PbrDfg(p.s.NdotV, rough).xy;
    const float s = clamp(1.0 - rough, 0.0, 1.0);
    const float f0Max = max(p.s.f0.x, max(p.s.f0.y, p.s.f0.z));
    const float f0Avg = dot(p.s.f0, vec3(0.3333333));
    const float f90Base = clamp(50.0 * f0Avg, 0.0, 1.0);
    const float dielF90 = f90Base * (s * s);
    const float metalF90 = mix(f0Max, f90Base, s * s * smoothstep(0.03, 0.25, f0Max));
    const vec3 F90 = max(vec3(mix(dielF90, metalF90, p.metal)), p.s.f0);
    const float roughDamp = mix(smoothstep(0.95, 0.25, rough), smoothstep(0.95, 0.45, rough), p.metal);
    return (p.s.f0 * dfg.x + F90 * dfg.y) * p.s.specScale * roughDamp;
}
// UNOFFICIAL 2026-12-24: Color-preserving soft-knee HDR specular ceiling.
// Keeps 0..knee 100% linear/untouched while smoothly rolling off extreme low-roughness / grazing GGX
// and clearcoat spikes so smooth PBR/metal highlights stay crisp and grounded instead of exploding
// into oversized floaty bloom clouds.
vec3 SoftCapHdrColor(vec3 c, float knee, float ceilVal) {
    c = min(max(c, vec3(0.0)), vec3(65504.0));
    const float peak = max(c.r, max(c.g, c.b));
    if (isnan(peak) || isinf(peak)) return vec3(0.0);
    if (peak <= knee) return c;
    const float excess = peak - knee;
    const float headroom = max(ceilVal - knee, 1.0e-4);
    const float compressed = knee + headroom * (excess / (excess + headroom));
    return c * (compressed / peak);
}

vec3 PbrV2EvalIblSpecWithEnv(PbrV2Pixel p, vec3 envSpecIbl, vec3 N, vec3 Nw, vec3 V, float rough, float metal, float ao, vec3 envRad, float reflScale,
                             float dielReflScale, vec3 coatEnvRad, float coatHorizon) {
    const float horizon = PbrHorizonOcc(reflect(-V, N), Nw);
    const float specOcc = PbrSpecularOcc(p.s.NdotV, ao, rough);
    vec3 spec = envSpecIbl * envRad * (horizon * specOcc * mix(dielReflScale, reflScale, metal));
    if (p.clearcoat > 0.0) {
        spec *= CandyCoatAbsorption(p.metalCol, p.s.NdotV, p.clearcoat, p.metal);
        const float coatW = p.clearcoat * p.metal;
        const float coatFc = 0.04 + 0.96 * PbrPow5(1.0 - p.s.NdotV);
        const float coatOcc = PbrSpecularOcc(p.s.NdotV, ao, 0.06);
        spec = spec * (1.0 - coatW * coatFc) + coatEnvRad * (coatFc * coatOcc * coatHorizon * coatW * 1.15);
    }
    return SoftCapHdrColor(spec, 3.0, 7.0);
}
vec3 PbrV2EvalIblSpec(PbrV2Pixel p, vec3 N, vec3 Nw, vec3 V, float rough, float metal, float ao, vec3 envRad, float reflScale,
                      float dielReflScale, vec3 coatEnvRad, float coatHorizon) {
    return PbrV2EvalIblSpecWithEnv(p, PbrV2IblEnvSpec(p, rough), N, Nw, V, rough, metal, ao, envRad, reflScale, dielReflScale, coatEnvRad, coatHorizon);
}

// One light, times pi, N.L in. Lspec and areaNorm as PbrDirectLobes takes them (L and 1 for a point light).
vec3 PbrV2Light(PbrV2Pixel p, vec3 N, vec3 V, vec3 L, vec3 Lspec, float areaNorm) {
    PbrLobes o = PbrDirectLobes(p.s, N, V, L, Lspec, areaNorm);
    o.specular = SoftCapHdrColor(o.specular, 4.0, 10.0);
    if (p.clearcoat <= 0.0) return o.diffuse + o.specular;
    // Candy coat: a clear layer (F0 0.04, roughness 0.06) over the metal. The paint absorbs along the path through it, and
    // what the coat reflects never reaches the metal.
    vec3 total = o.diffuse + o.specular * CandyCoatAbsorption(p.metalCol, p.s.NdotV, p.clearcoat, p.metal);
    const float NdotLs = dot(N, Lspec);
    if (NdotLs > 0.0) {
        const vec3 H = PbrNormalize(V + Lspec);
        const vec3 NxH = cross(N, H);
        const float VdotH = clamp(dot(V, H), 0.0, 1.0);
        const float coatAlpha = PbrAlpha(0.06);
        const float coatW = p.clearcoat * p.metal;
        const float Fc = PbrCoatFresnel(0.04, VdotH);
        // The light's size against the coat's own (much narrower) lobe: sqrt(areaNorm) = alpha / alpha' gives the widening back.
        const float widen = areaNorm >= 1.0 ? 0.0 : p.s.alpha * (inversesqrt(max(areaNorm, 1.0e-8)) - 1.0);
        const float coatRatio = coatAlpha / clamp(coatAlpha + widen, 1.0e-4, 1.0);
        const float coatSpec = PbrCoatLobeH(0.04, 0.06, p.s.NdotV, NdotLs, clamp(dot(N, H), 0.0, 1.0), dot(NxH, NxH), VdotH, coatRatio * coatRatio);
        total = total * (1.0 - coatW * Fc) + SoftCapHdrColor(vec3(coatSpec * coatW), 4.0, 9.0);
    }
    return total;
}

// A lamp with a bulb of some size (world units). toLamp: surface to the bulb's centre, not normalised.
vec3 PbrV2Lamp(PbrV2Pixel p, vec3 N, vec3 V, vec3 toLamp, float dist, float bulbRadius) {
    return PbrV2Light(p, N, V, toLamp * (1.0 / dist), PbrSphereSpecDir(N, V, toLamp, bulbRadius), PbrAreaNorm(p.s.alpha, bulbRadius / dist));
}

// Multi-layer weapon finish helpers (VmCoat): hue-adaptive multi-tone chameleon color shift + UV-locked micro-flake normal + sparkle + glossy clearcoat.
vec3 EvalChameleonColor(vec3 baseCol, float angleCos, float chameleonAmt, float metal) {
    if (chameleonAmt <= 0.001) return baseCol;
    const float shift = clamp(1.0 - clamp(angleCos, 0.0, 1.0), 0.0, 1.0);
    const float baseMax = max(baseCol.r, max(baseCol.g, baseCol.b));
    const float invMax = 1.0 / max(baseMax, 1.0e-4);
    const float redW = smoothstep(0.0, 0.25, (baseCol.r - max(baseCol.g, baseCol.b)) * invMax);
    const float grnW = smoothstep(0.0, 0.25, (baseCol.g - baseCol.r) * invMax) * smoothstep(-0.15, 0.15, (baseCol.g - baseCol.b * 0.75) * invMax);
    const float bluW = smoothstep(0.0, 0.25, (baseCol.b - max(baseCol.r, baseCol.g * 0.90)) * invMax);
    const float wSum = redW + grnW + bluW;
    const float fbW = max(1.0 - wSum, 0.0);
    const float normS = 1.0 / max(wSum + fbW, 1.0e-4);

    const vec3 fbMid  = HueShift(baseCol, -1.10);
    const vec3 fbFlop = HueShift(baseCol, -2.15);
    const float midScale  = clamp(baseMax * 1.45 + 0.25, 0.22, 1.25);
    const float flopScale = clamp(baseMax * 1.35 + 0.22, 0.18, 1.15);

    const vec3 sectorMid = (vec3(0.62, 0.045, 0.48) * redW + vec3(0.03, 0.54, 0.72) * grnW + vec3(0.46, 0.07, 0.62) * bluW) * midScale + fbMid * (fbW * 1.15);
    const vec3 sectorFlop = (vec3(0.06, 0.09, 0.56) * redW + vec3(0.28, 0.07, 0.68) * grnW + vec3(0.68, 0.42, 0.07) * bluW) * flopScale + fbFlop * (fbW * 1.08);
    const vec3 midCol  = sectorMid * normS;
    const vec3 flopCol = sectorFlop * normS;

    const vec3 redBoost = vec3(0.10, 0.005, 0.015) * (baseMax * redW);
    const vec3 otherBoost = baseCol * (0.10 * (1.0 - redW));
    const vec3 faceCol = clamp(baseCol * 1.18 + redBoost + otherBoost, vec3(0.0), vec3(1.0));
    const vec3 t1 = mix(faceCol, midCol, smoothstep(0.12, 0.54, shift));
    const vec3 chamCol = mix(t1, flopCol, smoothstep(0.48, 0.90, shift));
    const float w = clamp(chameleonAmt, 0.0, 1.0) * smoothstep(0.05, 0.30, max(metal, chameleonAmt * 0.6));
    return clamp(mix(baseCol, chamCol, w), vec3(0.0), vec3(1.0));
}

PbrV2Pixel PbrV2SetupCoat(vec3 graded, float metal, float r, float dielF0, vec3 N, vec3 V, float clearcoat, float pearl, bool allowNonMetalCoat) {
    const float NdotV = dot(N, V);
    if (allowNonMetalCoat && pearl > 0.001) {
        const vec3 chamBase = EvalChameleonColor(graded, max(NdotV, 0.0001), pearl, metal);
        const vec3 blendedAlbedo = mix(graded, chamBase, 0.35);
        PbrV2Pixel p = PbrV2Setup(blendedAlbedo, metal, r, dielF0, N, V, clearcoat, 0.0);
        p.metalCol = chamBase;
        if (metal > 0.001) {
            const vec3 f0 = ReflectivityF0Rough(mix(vec3(dielF0), chamBase, metal), r);
            const vec3 dfg = PbrDfg(p.s.NdotV, r);
            const float ess = max(dfg.x + dfg.y, 1.0e-3);
            p.s.f0 = f0;
            p.s.specScale = vec3(1.0) + f0 * (1.0 / ess - 1.0);
            p.s.f90 = clamp(50.0 * max(f0.x, max(f0.y, f0.z)), 0.0, 1.0);
            p.s.envSpec = (f0 * dfg.x + vec3(p.s.f90 * dfg.y)) * p.s.specScale;
            const vec3 kD = max(vec3(1.0) - p.s.envSpec, vec3(0.0)) * (1.0 - metal);
            p.s.diffuse = blendedAlbedo * kD * dfg.z;
        }
        if (clearcoat > 0.001) p.clearcoat = clearcoat;
        return p;
    }
    PbrV2Pixel p = PbrV2Setup(graded, metal, r, dielF0, N, V, clearcoat, pearl);
    if (allowNonMetalCoat && clearcoat > 0.001) p.clearcoat = clearcoat;
    return p;
}

vec3 EvalVmFlakeNormal(vec3 ray, vec3 dRayDx, vec3 dRayDy, vec3 N, vec3 Nw, vec4 vmFlake) {
    const vec2 fVec = vmFlake.rg;
    const float fMag = length(fVec);
    if (fMag <= 1.0e-4) return N;
    const vec2 fDir = fVec / fMag;
    const float rDotN = dot(ray, Nw);
    const float denom = rDotN < 0.0 ? min(rDotN, -0.05) : max(rDotN, 0.05);
    const vec3 dPdx = dRayDx - ray * (dot(dRayDx, Nw) / denom);
    const vec3 dPdy = dRayDy - ray * (dot(dRayDy, Nw) / denom);
    vec3 perturb = dPdx * fDir.x + dPdy * fDir.y;
    perturb -= N * dot(perturb, N);
    const float pLen2 = dot(perturb, perturb);
    return pLen2 > 1.0e-12 ? PbrNormalize(N + perturb * (inversesqrt(pLen2) * fMag)) : N;
}

vec3 VmFlakeF0(vec3 graded, float seed, float foilSharp, float angleCos, float chameleonAmt) {
    const vec3 phaseCol = EvalChameleonColor(graded, clamp(angleCos + (seed - 0.5) * 0.45, 0.0, 1.0), chameleonAmt, 1.0);
    const vec3 baseTint = clamp(phaseCol * 1.45 + (phaseCol * 0.25 + vec3(0.06)) * foilSharp, vec3(0.14), vec3(1.0));
    const vec3 secondTint = mix(baseTint, clamp(phaseCol * 1.35 + vec3(0.18), vec3(0.18), vec3(1.0)), smoothstep(0.32, 0.72, seed) * 0.45);
    const vec3 whiteGlint = mix(vec3(0.94, 0.98, 1.0), vec3(1.0, 0.95, 0.86), smoothstep(0.0, 0.35, graded.r - graded.b));
    return mix(secondTint, whiteGlint, smoothstep(0.62, 0.95, seed) * mix(0.55, 0.88, foilSharp));
}

vec3 EvalVmFlakeDirect(vec3 flakeF0, float flakeRough, vec3 N_flake, vec3 V, vec3 Lspec, float areaNorm, float flakeMask) {
    const float NdotLs = dot(N_flake, Lspec);
    if (!(NdotLs > 0.0) || flakeMask <= 0.001) return vec3(0.0);
    const float NdotV = clamp(dot(N_flake, V), 1.0e-4, 1.0);
    PbrSurf s = PbrSetup(vec3(0.0), flakeF0, 1.0, flakeRough, NdotV);
    const vec3 H = PbrNormalize(V + Lspec);
    const float NdotHs = clamp(dot(N_flake, H), 0.0, 1.0);
    const float VdotHs = clamp(dot(V, H), 0.0, 1.0);
    const vec3 NxH = cross(N_flake, H);
    const vec3 spec = PbrSpecularLobe(s, min(NdotLs, 1.0), NdotHs, dot(NxH, NxH), VdotHs, areaNorm) * (NdotLs * flakeMask * 5.2);
    return min(spec, vec3(26.0));
}

vec3 PbrV2LightDualCoat(PbrV2Pixel p, vec3 N, vec3 Ncoat, vec3 V, vec3 L, vec3 Lspec, float areaNorm, bool allowNonMetalCoat) {
    PbrLobes o = PbrDirectLobes(p.s, N, V, L, Lspec, areaNorm);
    o.specular = SoftCapHdrColor(o.specular, 4.0, 10.0);
    if (p.clearcoat <= 0.0) return o.diffuse + o.specular;
    vec3 total = o.diffuse + o.specular * CandyCoatAbsorption(p.metalCol, p.s.NdotV, p.clearcoat, p.metal);
    const float NdotLs = dot(Ncoat, Lspec);
    if (NdotLs > 0.0) {
        const vec3 H = PbrNormalize(V + Lspec);
        const vec3 NxH = cross(Ncoat, H);
        const float VdotH = clamp(dot(V, H), 0.0, 1.0);
        const float coatNdotV = clamp(dot(Ncoat, V), 1.0e-4, 1.0);
        const float coatAlpha = PbrAlpha(0.028);
        const float coatW = allowNonMetalCoat ? p.clearcoat : (p.clearcoat * p.metal);
        const float Fc = PbrCoatFresnel(0.055, VdotH);
        const float widen = areaNorm >= 1.0 ? 0.0 : p.s.alpha * (inversesqrt(max(areaNorm, 1.0e-8)) - 1.0);
        const float coatRatio = coatAlpha / clamp(coatAlpha + widen, 1.0e-4, 1.0);
        const float coatSpec = PbrCoatLobeH(0.055, 0.028, coatNdotV, NdotLs, clamp(dot(Ncoat, H), 0.0, 1.0), dot(NxH, NxH), VdotH, coatRatio * coatRatio);
        total = total * (1.0 - coatW * Fc) + SoftCapHdrColor(vec3(coatSpec * coatW * 1.85), 4.0, 9.0);
    }
    return total;
}

void ApplyPbrV2ClothSheen(inout vec3 total, vec3 albedo, vec3 N, vec3 V, vec3 L, float rough, float metal, float sheenStrength, vec3 rad) {
    if (metal > 0.35 || sheenStrength <= 1.0e-4) return;
    const float NdotL = dot(N, L);
    if (!(NdotL > 0.0)) return;
    const float NdotV = clamp(dot(N, V), 1.0e-4, 1.0);
    const float clothW = clamp((1.0 - metal) * smoothstep(0.20, 0.55, rough) * sheenStrength, 0.0, 0.85);
    if (clothW <= 1.0e-4) return;
    const float albLuma = dot(albedo, vec3(0.2126, 0.7152, 0.0722));
    const vec3 sheenTint = mix(albedo, vec3(albLuma), 0.35);
    const vec3 sheenCol = clamp(sheenTint * clothW, vec3(0.0), vec3(0.85));
    const float sheenRough = clamp(max(rough, 0.45), 0.25, 1.0);
    const float atten = PbrClothSheenAtten(sheenCol, sheenRough, NdotV, min(NdotL, 1.0));
    total = total * atten + PbrClothSheenLobe(sheenCol, sheenRough, N, V, L) * rad;
}

const float kFdFoliageLeafBase = 16.0;
const float kFdFoliageGrassBase = 32.0;
const float kFdFoliageGrassTop = 1024.0;

float FDFoliageIsGrass(float g) { return (g > kFdFoliageGrassBase - 0.01 && g < kFdFoliageGrassTop) ? 1.0 : 0.0; }

float FDFoliageGrassIndex(float g) {
    const float o = (g >= 63.99 ? 1.0 : 0.0) + (g >= 127.99 ? 1.0 : 0.0) + (g >= 255.99 ? 1.0 : 0.0) + (g >= 511.99 ? 1.0 : 0.0);
    const float p = kFdFoliageGrassBase * (o > 0.5 ? 2.0 : 1.0) * (o > 1.5 ? 2.0 : 1.0) * (o > 2.5 ? 2.0 : 1.0) * (o > 3.5 ? 2.0 : 1.0);
    return 1024.0 * o + floor((g / p - 1.0) * 1024.0 + 0.5);
}

float FDFoliageKeep(float g) {
    return g < kFdFoliageGrassBase - 0.01 ? saturate(floor((g - kFdFoliageLeafBase) * 64.0 + 0.5) / 1023.0)
                                          : floor(FDFoliageGrassIndex(g) / 40.0 + 1.0e-3) / 127.0;
}

#ifdef DEFERRED_HAS_SUN_AND_FOLIAGE
const float kSunRadius = 0.00918043;
const float kFoliageSunCode = 2.0;
const float kFoliageHighlightMax = 1.0;

bool FDSunDeferredPixel(float a, float r) {
    if (HasFlag(kFlagGBufferV2)) {
        const float model = FDModel(r);
        if (HasFlag(kFlagHairEnabled)) return a > 1.0001 && a < 2.0005 && (model < 8.5 || model > 10.5);
        return a > 1.0001 && a < 2.0005 && (model < 7.5 || model > 10.5);
    }
    return a > 2.5 && a < 6.5;
}

float FDSunSpecular(float a, float r) {
    if (HasFlag(kFlagGBufferV2)) return floor(r + 0.01) >= 15.5 ? 1.0 : 0.0;
    return a < 4.5 ? 1.0 : 0.0;
}

float FDFoliageHighlightEnc(float g) {
    const float i = FDFoliageGrassIndex(g);
    return (i - 40.0 * floor(i / 40.0 + 1.0e-3)) / 39.0;
}

float FoliageSunWeightOf(float b) { return LinColor(vec3(max(b - kFoliageSunCode, 0.0))).x; }
float FoliageHighlightOf(float enc) { return kFoliageHighlightMax * LinColor(vec3(saturate(enc))).x; }

float SunDiscAreaNorm(float r) {
    const float alpha = max(r * r, 0.002);
    const float ratio = alpha / clamp(alpha + 0.5 * kSunRadius, 0.0, 1.0);
    return ratio * ratio;
}

vec3 PBRSun(float metal, float r, vec3 baseColor, vec3 N, vec3 V, vec3 L, vec3 radiance, float specF0Diel, bool allowSmith, float clearcoat, float pearl) {
    const float dielDiff = min(specF0Diel, 0.04);
    const vec3 nrm = normalize(N);
    const vec3 viewV = normalize(V);
    const vec3 toLight = normalize(L);
    const vec3 mirrorDir = reflect(-viewV, nrm);
    const float discSin = sin(kSunRadius);
    const float discCos = cos(kSunRadius);
    const float LdotR = dot(toLight, mirrorDir);
    const vec3 offAxis = mirrorDir - LdotR * toLight;
    const vec3 offAxisDir = dot(offAxis, offAxis) > 1.0e-12 ? normalize(offAxis) : vec3(0.0);
    const vec3 sunDirV = LdotR < discCos ? safeNormalize(discCos * toLight + offAxisDir * discSin, toLight) : mirrorDir;

    const vec3 halfV = safeNormalize(viewV + sunDirV, nrm);
    const float rawNdotS = shades(nrm, sunDirV);
    const float NdotS = max(rawNdotS, 0.00001);
    const float NdotV = max(shades(nrm, viewV), 0.00001);
    const float NdotH = shades(nrm, halfV);
    const float NdotL = shades(nrm, toLight);
    const float LdotH = shades(toLight, halfV);

    const vec3 metalCol = ApplyPearlescence(baseColor, NdotV, pearl, metal);
    const vec3 pearlF90Tint = PearlF90Tint(metalCol, pearl, metal);
    const vec3 f0Base = ReflectivityF0Rough(mix(vec3(dielDiff), metalCol, metal), r);
    const vec3 fres = Fresnel(f0Base, max(RoughReflectivityF90(f0Base, r, metal) * pearlF90Tint, f0Base), LdotH);
    const float diffKeep = DiffuseEnergyKeep(NdotV, r);
    const vec3 diff = (1.0 - metal) * (1.0 - fres) * baseColor * diffKeep;

    vec3 fresSpec = fres;
    if (specF0Diel != dielDiff) {
        const vec3 f0Spec = ReflectivityF0Rough(mix(vec3(specF0Diel), metalCol, metal), r);
        fresSpec = Fresnel(f0Spec, max(RoughReflectivityF90(f0Spec, r, metal) * pearlF90Tint, f0Spec), LdotH);
    }
    vec3 specOut = BRDFPi(r, fresSpec, NdotV, NdotS, NdotH, allowSmith) * MultiScatterMetalBoost(f0Base, r, NdotV, metal);
    if (allowSmith && (HasFlag(kFlagSmithCorrelated) || HasFlag(kFlagSmithCorrTest))) {
        const float areaNorm = SunDiscAreaNorm(r);
        specOut *= HasFlag(kFlagSmithCorrTest) ? mix(1.0, areaNorm, cb.pbrMath.x) : areaNorm;
    }
    if (clearcoat > 0.001 && metal > 0.05) {
        specOut *= CandyCoatAbsorption(metalCol, NdotV, clearcoat, metal);
    }
    vec3 total = (diff * NdotL + SoftCapHdrColor(specOut * rawNdotS, 4.0, 10.0)) * radiance;
    if (clearcoat > 0.001 && metal > 0.05 && rawNdotS > 0.0) {
        const float coatW = clearcoat * metal;
        const float omc = 1.0 - LdotH;
        const float omc2 = omc * omc;
        const float Fc = 0.04 + 0.96 * (omc2 * omc2 * omc);
        float coatSpec = BRDFPi(0.06, vec3(Fc), NdotV, NdotS, NdotH, allowSmith).x * rawNdotS;
        if (allowSmith && (HasFlag(kFlagSmithCorrelated) || HasFlag(kFlagSmithCorrTest))) {
            const float coatAreaNorm = SunDiscAreaNorm(0.06);
            coatSpec *= HasFlag(kFlagSmithCorrTest) ? mix(1.0, coatAreaNorm, cb.pbrMath.x) : coatAreaNorm;
        }
        total = total * (1.0 - 0.25 * coatW * Fc) + radiance * SoftCapHdrColor(vec3(coatSpec * coatW), 4.0, 9.0);
    }
    return total;
}

// PBR v2 sun: diffuse from the disc's centre, highlight from the disc's point nearest the mirror ray, energy kept by
// (alpha / alpha')^2. Returns the light already times radiance.
vec3 PbrV2Sun(float metal, float r, vec3 graded, vec3 N, vec3 V, vec3 L, vec3 radiance, float dielF0, float clearcoat, float pearl) {
    const vec3 nrm = normalize(N);
    const vec3 viewV = normalize(V);
    const vec3 toLight = normalize(L);
    const PbrV2Pixel p = PbrV2Setup(graded, metal, r, dielF0, nrm, viewV, clearcoat, pearl);
    return PbrV2Light(p, nrm, viewV, toLight, PbrSphereSpecDir(nrm, viewV, toLight, kSunRadius), PbrAreaNorm(p.s.alpha, kSunRadius)) * radiance;
}
#endif
