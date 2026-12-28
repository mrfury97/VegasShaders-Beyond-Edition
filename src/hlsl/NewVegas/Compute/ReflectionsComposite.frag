// Reflections technique 0 (Composite, full resolution, in the frame chain) as a Vulkan pass: Effects/Reflections.fx.hlsl
// CompositePS line for line (REFL_MATERIAL_ON / REFL_SPECOCC_ON / REFL_ADD_ON: cb.flags).
#version 450
#extension GL_GOOGLE_include_directive : enable
#include "Reflections.glsl"
#include "ReflLampHighlight.glsl"   // (2026-11-08 perf-reflfix3) MirrorLampHighlight
#include "ReflMetalF0.glsl"         // (2026-11-08 perf-reflfix4) fallback metal F0 when AlbedoBuffer is unavailable
#include "SplitSumGGX.glsl"

// (2026-11-22 upstream 1.1.3 merge) upstream's t_albedo (binding 28) and t_capNormals (29) are the textures Reflections.glsl declares as
// t_gbAlbedo (30) and t_gbNormals (31), whose bindings 28 / 29 here hold this fork's film and smooth normals: read through those
#define t_albedo t_gbAlbedo          // TESR_AlbedoBuffer (CapturedNormals::AlbedoTexture; cb.wetFx2.z > 0.5)
#define t_capNormals t_gbNormals     // CapturedNormals::Texture (COLOR3, GBufferV2 FDSunVisDecode; cb.wetFx2.w > 0.5)
layout(set = 1, binding = 33) uniform texture2D t_vmCoat;      // VmCoat::CoatTex (R=clearcoat, G=flakeCov, B=pearl, A=sharpness; pc.pass & 4u)
layout(set = 1, binding = 34) uniform texture2D t_vmFlake;     // VmCoat::FlakeTex (RG=Jacobian dir, B=tiltMag, A=seed; pc.pass & 4u)

float pow5(float x) { float x2 = x * x; return x2 * x2 * x; }

vec3 MultiScatterMetalBoost(vec3 f0, float r, float NdotV, float metal) {
    if (metal <= 0.001) return vec3(1.0);
    vec2 ab = SplitSumGGX(r, NdotV);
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

vec3 EvalChameleonColor(vec3 baseCol, float angleCos, float chameleonAmt, float metal) {
    if (chameleonAmt <= 0.001) return baseCol;
    float shift = clamp(1.0 - clamp(angleCos, 0.0, 1.0), 0.0, 1.0);
    float baseMax = max(baseCol.r, max(baseCol.g, baseCol.b));
    float invMax = 1.0 / max(baseMax, 1.0e-4);
    float redW = smoothstep(0.0, 0.25, (baseCol.r - max(baseCol.g, baseCol.b)) * invMax);
    float grnW = smoothstep(0.0, 0.25, (baseCol.g - baseCol.r) * invMax) * smoothstep(-0.15, 0.15, (baseCol.g - baseCol.b * 0.75) * invMax);
    float bluW = smoothstep(0.0, 0.25, (baseCol.b - max(baseCol.r, baseCol.g * 0.90)) * invMax);
    float wSum = redW + grnW + bluW;
    float fbW = max(1.0 - wSum, 0.0);
    float normS = 1.0 / max(wSum + fbW, 1.0e-4);

    vec3 fbMid  = HueShift(baseCol, -1.10);
    vec3 fbFlop = HueShift(baseCol, -2.15);
    float midScale  = clamp(baseMax * 1.45 + 0.25, 0.22, 1.25);
    float flopScale = clamp(baseMax * 1.35 + 0.22, 0.18, 1.15);

    vec3 sectorMid = (vec3(0.62, 0.045, 0.48) * redW + vec3(0.03, 0.54, 0.72) * grnW + vec3(0.46, 0.07, 0.62) * bluW) * midScale + fbMid * (fbW * 1.15);
    vec3 sectorFlop = (vec3(0.06, 0.09, 0.56) * redW + vec3(0.28, 0.07, 0.68) * grnW + vec3(0.68, 0.42, 0.07) * bluW) * flopScale + fbFlop * (fbW * 1.08);
    vec3 midCol  = sectorMid * normS;
    vec3 flopCol = sectorFlop * normS;

    vec3 redBoost = vec3(0.10, 0.005, 0.015) * (baseMax * redW);
    vec3 otherBoost = baseCol * (0.10 * (1.0 - redW));
    vec3 faceCol = clamp(baseCol * 1.18 + redBoost + otherBoost, vec3(0.0), vec3(1.0));
    vec3 t1 = mix(faceCol, midCol, smoothstep(0.12, 0.54, shift));
    vec3 chamCol = mix(t1, flopCol, smoothstep(0.48, 0.90, shift));
    float w = clamp(chameleonAmt, 0.0, 1.0) * smoothstep(0.05, 0.30, max(metal, chameleonAmt * 0.6));
    return clamp(mix(baseCol, chamCol, w), vec3(0.0), vec3(1.0));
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

vec3 EnvironmentFresnelF0Tinted(float roughness, float NdotV, vec3 F0, vec3 f90Scale) {
    vec2 ab = SplitSumGGX(roughness, NdotV);
    float f90 = clamp(50.0 * dot(F0, vec3(0.3333)), 0.0, 1.0) * clamp(1.0 - roughness, 0.0, 1.0);
    vec3 F90 = max(vec3(f90) * f90Scale, F0);
    return F0 * ab.x + F90 * ab.y;
}

// Decode GBufferV2's fd-sunvis dielectric specular F0 (Includes/DeferredPixel.hlsl FDSunVisDecode: 0..0.08 in 0.01 steps, 0.04 default).
float DecodeGBufferF0(vec2 ruv) {
    float f0 = 0.04;
    if (cb.wetFx2.w > 0.5) {
        float a = textureLod(sampler2D(t_capNormals, POINT_S), ruv, 0.0).a;
        float q = (a > 0.99 && a < 2.005) ? floor(abs(a - (a > 1.5 ? 2.0 : 1.0)) * 1024.0 + 0.5) : 0.0;
        float s = floor((q + 0.5) / 48.0);
        if (s > 0.5) f0 = max((s - 1.0) * 0.01, 0.02);
    }
    if (mod(cb.material2.x, 2.0) > 0.5) {
        float b = textureLod(sampler2D(t_matbuf, POINT_S), ruv, 0.0).b;
        if (b < -1.99 && b > -3.01) f0 = 0.02;   // CapturedNoHighlight matte draw
    }
    return f0;
}

// Forward shaders' WetSkyReflection (Includes/Wetness.hlsl + SkyAmbient.hlsl) in the composite's linear space, for both SkylightingMode 0 and 1.
vec3 WetSkyReflectionLinear(vec3 r) {
    vec3 encoded;
    if (cb.wetFx.x > 1.5) {
        float height = pow(clamp(r.z * 0.5 + 0.5, 0.0, 1.0), 3.0);
        float sunUp = max(cb.sunPosition.z, 0.0);
        float haze = (1.0 - height) * (1.0 - height) * cb.skyData.x;
        float towardSun = pow(clamp(dot(r, cb.sunPosition.xyz) * 0.5 + 0.5, 0.0, 1.0), 1.0 / max(cb.skyData.y, 1.0e-4));
        vec3 sunLin = linearize(cb.sunDiskColor.rgb);
        vec3 sunsetLin = linearize(cb.sunsetColor.rgb);
        float lowSun = clamp(pow(1.0 - sunUp, 8.0), 0.0, 1.0) * cb.sunAmount.x;
        vec3 disc = (1.0 + sunUp) * sunLin + sunsetLin * lowSun * haze;
        float byDay = smoothstep(0.0, 0.5, cb.sunAmount.x);
        vec3 skyRad = mix(linearize(cb.skyLowColor.rgb), linearize(cb.skyColor.rgb), height);
        skyRad = mix(skyRad, linearize(cb.horizonColor.rgb), clamp(haze * (0.5 + towardSun * 0.5), 0.0, 1.0));
        skyRad += mix(vec3(0.0), disc * towardSun * (1.0 - sunUp) * haze * cb.skyData.z, byDay);
        float seen = 0.5 * r.z + 0.5;
        encoded = sqrt(max(skyRad, vec3(0.0))) * seen;
    } else {
        vec3 E = cb.skySh[0].rgb
               + cb.skySh[1].rgb * r.y
               + cb.skySh[2].rgb * r.z
               + cb.skySh[3].rgb * r.x
               + cb.skySh[4].rgb * (r.x * r.y)
               + cb.skySh[5].rgb * (r.y * r.z)
               + cb.skySh[6].rgb * (3.0 * r.z * r.z - 1.0)
               + cb.skySh[7].rgb * (r.x * r.z)
               + cb.skySh[8].rgb * (r.x * r.x - r.y * r.y);
        encoded = sqrt(max(E, vec3(0.0)));
    }
    return linearize(encoded);
}

float WetFilmReflectance(float NdotV, float rough, float gloss) {
    vec2 ab = SplitSumGGX(rough, NdotV);
    return clamp((0.02 * ab.x + ab.y) * gloss, 0.0, 1.0);
}

// UNOFFICIAL 2026-11-08 (perf-reflfix3) MirrorLampHighlight: the ring round the pixel (8 taps at cb.mirrorLamp.y full-resolution pixels, the
// same surface: depth within 5 % + 4 units) for ReflLampHighlightScale, and what to keep: the sun's glint (the reflected direction within
// ~2-4 degrees of the sun, while it is up) and the flashlight's (toward its light). P: the surface (view space), N, V as main's.
vec3 MirrorLampHighlight(vec2 ruv, vec3 lin, vec3 P, vec3 N, float depth, vec3 share, float roughness) {
    if (!(cb.mirrorLamp.x > 0.0) || roughness >= 0.15) return lin;
    vec3 top = vec3(0.0);
    int valid = 0;
    const vec2 px = cb.reciprocalResolution.xy * cb.mirrorLamp.y;
    for (int k = 0; k < 8; k++) {
        const float a = 0.7853982 * float(k);
        const vec2 at = ruv + vec2(cos(a), sin(a)) * px;
        if (any(lessThan(at, vec2(0.0))) || any(greaterThan(at, cb.renderScale.xy))) continue;
        if (abs(readDepthLod(at) - depth) > depth * 0.05 + 4.0) continue;
        ReflHighlightRingAdd(ReflHighlightLuma(linearize(textureLod(sampler2D(t_rendered, POINT_S), at, 0.0).rgb)), top);
        valid++;
    }
    const float ringMax = top.z;
    const vec3 R = reflect(normalize(P), N);   // (view space)
    float keep = 0.0;
    if (cb.mirrorLamp.z > 0.5) keep = smoothstep(0.9976, 0.9994, dot(R, normalize(WorldToViewDir(cb.sunDirection.xyz))));   // (cos 4 .. 2 degrees)
    if (cb.flashPos.w > 0.0) keep = max(keep, smoothstep(0.9976, 0.9994, dot(R, normalize(WorldToViewDir(cb.flashPos.xyz) - P))));
    return ReflLampHighlightScale(lin, ringMax, valid, share, roughness, cb.mirrorLamp.x, keep);
}

vec3 FlashlightHighlight(vec3 P, vec3 N, float roughness, vec3 F0) {
    if (!(cb.flashPos.w > 0.0) || cb.flashLook.z < 0.5) return vec3(0.0);
    const vec3 toLight = WorldToViewDir(cb.flashPos.xyz) - P;
    const float d = length(toLight);
    if (!(d < cb.flashPos.w) || d < 1.0e-3) return vec3(0.0);
    const vec3 L = toLight / d, V = -normalize(P);
    const float coneCos = dot(-L, WorldToViewDir(cb.flashDir.xyz));
    if (coneCos <= cb.flashDir.w) return vec3(0.0);
    const float cone = smoothstep(cb.flashDir.w, cb.flashColor.w, coneCos);
    const float q = d * d / (cb.flashPos.w * cb.flashPos.w), window = saturate(1.0 - q);
    const float falloff = cb.flashLook.x > 0.0 ? window * window / (1.0 + cb.flashLook.x * q) : window;
    const float NdotL = dot(N, L), NdotV = dot(N, V);
    if (NdotL <= 0.0 || NdotV <= 0.0) return vec3(0.0);
    const vec3 H = normalize(L + V);
    const float NdotH = saturate(dot(N, H)), VdotH = saturate(dot(V, H));
    const float a = max(roughness * roughness, 0.002), a2 = a * a;
    const float dd = NdotH * NdotH * (a2 - 1.0) + 1.0;
    const float D = a2 / (3.14159265 * dd * dd);
    const float k = a * 0.5;
    const float G = (NdotL / (NdotL * (1.0 - k) + k)) * (NdotV / (NdotV * (1.0 - k) + k));
    const float f90 = clamp(50.0 * dot(F0, vec3(0.3333)), 0.0, 1.0) * clamp(1.0 - roughness, 0.0, 1.0);
    const vec3 F = F0 + (max(vec3(f90), F0) - F0) * pow5(1.0 - VdotH);
    const vec3 spec = D * G * F / (4.0 * NdotV) * cb.flashColor.rgb * (falloff * cone * cone);
    return min(spec, vec3(cb.flashLook.y));
}

void main() {
    vec2 ruv = screenToRect(uv);
    vec4 color = textureLod(sampler2D(t_rendered, LINEAR_S), ruv, 0.0);
    float depth = readDepthLod(ruv);
    // DebugView 4: where the rain wets the ground.
    if (abs(DebugView - 4.0) < 0.5) {
        bool isFloor = ViewToWorldDir(ViewNormal(ruv)).z > 0.75 && depth < DrawDistance && depth < farZ * 0.98;
        if (!isFloor) { o_color = vec4(color.rgb * 0.15, color.a); return; }
        float open = RoofMaskOn > 0.5 ? OpenAbove(ruv, depth) : 1.0;
        o_color = open > 0.5 ? vec4(vec3(0.4 + 0.6 * saturate(Wetness)), 1.0) : vec4(0.5, 0.05, 0.05, 1.0);
        return;
    }
    // DebugView 3: the surroundings cube as seen from here, over the whole screen (an unbound cube reads black, as in D3D9).
    if (abs(DebugView - 3.0) < 0.5) {
        vec4 env = (pc.pass & 1u) != 0u ? EnvAlong(normalize(toWorld(ruv)), 0.0) : vec4(0.0);
        o_color = vec4(delinearize(env.rgb * env.a), 1.0);
        return;
    }
    // REFL_MATERIAL_ON, DebugView 7: the material buffer (an unbound one reads 0, as in D3D9).
    // (2026-11-20 UnifiedReflections: the G-buffer's material as Reflectivity decodes it; the floor rule's known materials in grey (rough) to
    // white (smooth) + green metal, as the D3D9 view shows MaterialBufferRoughness's)
    if ((MaterialOn || GBufferOn) && abs(DebugView - 7.0) < 0.5) {
        vec4 m = GBufferOn ? GBufferMaterial(ruv) : cb.flags.w > 0.5 ? textureLod(sampler2D(t_material, POINT_S), ruv, 0.0) : vec4(0.0);
        if (GBufferOn && m.b > 0.25 && m.b <= 0.75) { o_color = vec4(vec2(1.0 - m.r) * vec2(1.0 - m.g, 1.0), 1.0 - m.r, 1.0); return; }
        o_color = m.b > 0.5 ? vec4(m.r, m.g, 0.6 * (1.0 - m.r), 1.0) : vec4(color.rgb * 0.15, color.a);
        return;
    }
    // UNOFFICIAL 2026-11-09 DebugView 11 (diagnostic, core/WeaponMask.h)
    if (abs(DebugView - 11.0) < 0.5) {
        const bool model = IsWeapon(ruv);
        const vec4 dim = vec4(color.rgb * 0.25, color.a);
        if (!WeaponOn) { o_color = model ? vec4(1.0, 0.0, 1.0, 1.0) : dim; return; }
        if (!WeaponMasked) { o_color = model ? vec4(1.0, 1.0, 0.0, 1.0) : dim; return; }
        const bool set = textureLod(sampler2D(t_weaponMask, POINT_S), ruv, 0.0).r > 0.5;
        o_color = model ? (set ? vec4(1.0, 0.0, 0.0, 1.0) : vec4(0.0, 0.0, 1.0, 1.0)) : (set ? vec4(0.0, 1.0, 0.0, 1.0) : dim);
        return;
    }
    float dZ = abs(dFdx(depth)) + abs(dFdy(depth));
    if (depth >= farZ * 0.98 && !ViewModelAt(ruv)) {
        o_color = DebugView > 0.0 ? vec4(color.rgb * 0.15, color.a) : color;
        return;
    }
    vec3 N = ViewNormal(ruv);
    vec3 Ns = SmoothViewNormal(ruv);
    vec3 dNdx = dFdx(Ns);
    vec3 dNdy = dFdy(Ns);
    float normalVar = min(dot(dNdx, dNdx) + dot(dNdy, dNdy), 0.25) * step(dZ, depth * 0.05 + 2.0);
    float roughness;
    float amount = Reflectivity(ruv, depth, N, roughness);
    if (SurfaceWater) { o_color = color; return; }   // UNOFFICIAL 2026-10-31 RT water: the water shaders lay it on next frame
    if (amount <= 0.0) { o_color = DebugView > 0.0 ? vec4(color.rgb * 0.15, color.a) : color; return; }
    // UNOFFICIAL 2026-11-20 DebugView 12 (diagnostic): on the reflecting pixels, red how far the normal map bends the reflection away from the
    // smooth normal (full red at 20 degrees; 0 without the normal-mapped normals), green the roughness the reflection is blurred with (after
    // Mirror and the specular AA: 1 full green). Dimmed: no reflection.
    if (abs(DebugView - 12.0) < 0.5) {
        const float bend = acos(clamp(dot(N, SmoothViewNormal(ruv)), -1.0, 1.0));
        o_color = vec4(saturate(bend / 0.349), saturate(roughness), 0.0, 1.0);
        return;
    }

    bool pixelWeapon = WeaponAt(ruv);
    vec4 vmCoat = vec4(0.0);
    vec4 vmFlake = vec4(0.0);
    if ((pc.pass & 4u) != 0u) {
        if (pixelWeapon) {
            if ((pc.pass & 16u) != 0u) {
                vmCoat = textureLod(sampler2D(t_vmCoat, POINT_S), ruv, 0.0);
                vmFlake = textureLod(sampler2D(t_vmFlake, POINT_S), ruv, 0.0);
            }
        } else if (!IsWeapon(ruv)) {
            vec4 c = textureLod(sampler2D(t_vmCoat, POINT_S), ruv, 0.0);
            if (dot(c, vec4(1.0)) > 0.001) {
                vec4 f = textureLod(sampler2D(t_vmFlake, POINT_S), ruv, 0.0);
                float gbDist = textureLod(sampler2D(t_capNormals, POINT_S), ruv, 0.0).b;
                if (f.b > 0.001 && abs(f.b - gbDist) <= max(gbDist * 0.01, 2.0)) {
                    vmCoat = c;
                    vmFlake = f;
                }
            }
        }
    }
    bool hasCoat = dot(vmCoat, vec4(1.0)) > 0.001;
    float effRough = pixelWeapon ? sqrt(clamp(roughness * roughness + min(normalVar * 0.12, 0.03), 0.0004, 1.0)) : roughness;
    vec3 surfPos = SurfacePosition(ruv, depth);
    vec3 V = normalize(surfPos);   // (2026-10-30: the weapon's own FOV)
    vec4 reflection = vec4(0.0);
    if ((pixelWeapon || hasCoat) && (pc.pass & 2u) != 0u && DebugView < 4.5) {
        // Non-RT weapon reflections read the prefiltered cubemap directly at full resolution with the pixel's exact shading normal,
        // avoiding half-res temporal/16px-blur ghosting across steep weapon bevels.
        vec3 worldR = SpecularDominantDir(ViewToWorldDir(N), ViewToWorldDir(reflect(V, N)), effRough);
        vec4 grid = vec4(0.0), env = vec4(0.0);
        if (CubeOn > 0.0) env = EnvAlong(worldR, effRough);
        float gridFirst = smoothstep(0.15, 0.35, effRough);
        bool gridUseful = (gridFirst > 0.0 || env.a < 1.0) && !(SkyFallback > 0.0 && RoofMaskOn < 0.5 && worldR.z >= 0.15);
        if (GridOn > 0.0 && gridUseful) grid = GridAlong(ViewToWorldDir(surfPos), worldR);
        vec3 sum = vec3(0.0);
        float confidence = 0.0;
        if (CubeOn > 0.0 || GridOn > 0.0) {
            float cubeA = env.a, gridA = (1.0 - cubeA) * grid.a;
            float gridB = grid.a, cubeB = (1.0 - gridB) * env.a;
            float cubeShare = mix(cubeA, cubeB, gridFirst);
            float gridShare = mix(gridA, gridB, gridFirst);
            sum += env.rgb * cubeShare + grid.rgb * gridShare;
            confidence += cubeShare + gridShare;
        }
        if (confidence < 1.0 && SkyFallback > 0.0) {
            float skyShare = (1.0 - confidence) * smoothstep(0.0, 0.15, worldR.z);
            skyShare *= mix(1.0, mix(cb.sky.y, 1.0, textureLod(sampler2D(t_skyVis, LINEAR_S), ruv, 0.0).b), cb.sky.x);
            sum += SkyAlong(worldR) * skyShare;
            confidence += skyShare;
        }
        vec3 colour = sum / max(confidence, 1.0e-4);
        float brightest = max(colour.r, max(colour.g, colour.b));
        colour *= min(1.0, mix(4.0, 1.5, saturate(effRough * 2.0)) / max(brightest, 1.0e-4));
        reflection = vec4(Tame(colour) * confidence, confidence);
    } else if (SurfaceProbeOnly && DebugView < 0.5) {
        vec2 rectMaxTap = max(cb.renderScale.xy - 0.5 * LowTexel, 0.5 * LowTexel);
        reflection = textureLod(sampler2D(t_buffer, LINEAR_S), clamp(ruv, 0.5 * LowTexel, rectMaxTap), 0.0);
    } else {
        // Depth-aware bilinear upsample (clamped to active trace sub-rect so right/bottom RenderScale borders never read stale texels).
        vec2 position = ruv / LowTexel - 0.5;
        vec2 base = floor(position);
        vec2 fraction = position - base;
        float tolerance = depth * 0.03 + 4.0;
        vec3 centerNs = SmoothViewNormal(ruv);
        float weights = 1.0e-5;
        vec2 rectMaxTap = max(cb.renderScale.xy - 0.5 * LowTexel, 0.5 * LowTexel);
        for (int y = 0; y < 2; y++) {
            for (int x = 0; x < 2; x++) {
                vec2 at = clamp((base + vec2(x, y) + 0.5) * LowTexel, 0.5 * LowTexel, rectMaxTap);
                vec2 tapPixelUV = at - 0.5 * (LowTexel - cb.reciprocalResolution.xy);
                float tapDepth = readDepthLod(tapPixelUV);
                float weight = (x != 0 ? fraction.x : 1.0 - fraction.x) * (y != 0 ? fraction.y : 1.0 - fraction.y);
                float zDiff = abs(tapDepth - depth);
                weight *= exp(-zDiff / tolerance);
                const vec3 upRefN = SurfaceGlass ? N : centerNs;
                float nd = max(dot(upRefN, SmoothViewNormal(tapPixelUV)), 0.0);
                weight *= (SurfaceGlass && SurfaceGlassData.b > 0.5) ? max(nd * nd, 0.15) : max(pow(nd, 12.0), 1.0e-3);
                if (zDiff > tolerance * 4.0) weight *= 1.0e-4;
                if (WeaponAt(tapPixelUV) != pixelWeapon) weight *= 1.0e-4;
                vec4 tap = textureLod(sampler2D(t_buffer, POINT_S), at, 0.0);
                if (tap.a < 0.0) continue;
                reflection += tap * weight;
                weights += weight;
            }
        }
        reflection /= weights;
    }

    float NdotV = saturate(dot(-V, N));
    // (2026-11-21, Reflections.glsl FilmWetness) damp ground's reflection is the cube at the film's own roughness (0.61 at MaxRainWetness 0.5),
    // but its STRENGTH stays what the traced damp ground had (the Fresnel at most DampMaxRoughness 0.3): at that roughness the split-sum
    // Fresnel falls to a quarter at 5 degrees, the owner's test10 look ("no reflections"). A blurred sheen at the old strength, not a mirror.
    float fresnelRough = mix(effRough, min(effRough, max(DampMaxRoughness, WetRoughness)), SurfaceDamp);
    // Read AlbedoBuffer for both world and 1st-person weapon pixels; on weapons, non-PBR diffuse textures paint dark blued
    // steel at low linear values (~0.03-0.08), so remap perceptual brightness into realistic conductor F0 [0.30..0.90]
    // instead of letting dark diffuse albedo crush metal reflections down to dielectric 0.04.
    vec4 albedoSample = cb.wetFx2.z > 0.5 ? textureLod(sampler2D(t_albedo, POINT_S), ruv, 0.0) : vec4(0.0);
    bool albedoKnown = albedoSample.a > 0.5;
    float baseDielectricF0 = SurfaceGlass ? 0.04 : DecodeGBufferF0(ruv);
    // (2026-12-01 PBR puddles) Real water has IOR 1.33 -> F0 = 0.02 (~2% looking straight down so submerged mud/pebbles stay clear,
    // rising naturally to 40-85% at grazing angles), instead of dry stone's 0.04.
    float waterMask = saturate(max(SurfaceWetShare, SurfaceStanding));
    if (waterMask > 0.0) baseDielectricF0 = mix(baseDielectricF0, 0.02, waterMask);
    else if (SurfaceWetGloss > 0.0 || Wetness > 0.0) baseDielectricF0 = mix(baseDielectricF0, 0.02, max(SurfaceWetGloss, saturate(Wetness)));
    float dielectricF0 = mix(baseDielectricF0, 1.0, SurfaceMirror);
    vec3 f0 = vec3(dielectricF0);
    vec3 vmCoatShare = vec3(0.0);
    vec3 share;
    if (MaterialOn || GBufferOn || (pixelWeapon && SurfaceMetal > 0.0) || vmCoat.r > 0.001 || vmCoat.b > 0.001) {
        vec3 metalF0;
        if (pixelWeapon && !SurfaceRmaos) {
            // Non-PBR weapon diffuse textures paint dark blued steel at linear ~0.03-0.08 (sRGB 0.2-0.3); map perceptual
            // brightness into physical gunmetal conductor F0 [0.30..0.90] so blued steel reflects realistically without
            // turning black guns into chrome, while ReflMetalF0 still ramps smooth mirrors (< 0.06) to 0.95 silver.
            vec3 weaponTint;
            if (albedoKnown) {
                vec3 pCol = sqrt(clamp(albedoSample.rgb, vec3(0.0), vec3(1.0)));
                float pMax = max(pCol.r, max(pCol.g, pCol.b));
                float pMin = min(pCol.r, min(pCol.g, pCol.b));
                float sat = (pMax - pMin) / max(pMax, 1.0e-4);
                vec3 rawHue = pMax > 1.0e-4 ? pCol / pMax : vec3(1.0);
                vec3 hue = mix(vec3(1.0), rawHue, smoothstep(0.08, 0.35, pMax));
                float brightMetal = max(smoothstep(0.22, 0.72, pMax), smoothstep(0.20, 0.50, sat) * smoothstep(0.12, 0.38, pMax));
                weaponTint = hue * (pMax * mix(0.18, 0.90, brightMetal));
            } else {
                vec3 litColour = linearize(color.rgb);
                float top = max(litColour.r, max(litColour.g, litColour.b));
                float bot = min(litColour.r, min(litColour.g, litColour.b));
                vec3 rawHue = top > 1.0e-4 ? saturate(litColour / top) : vec3(1.0);
                vec3 hue = mix(vec3(1.0), rawHue, smoothstep(0.03, 0.20, top));
                float pMax = sqrt(saturate(top));
                float sat = (top - bot) / max(top, 1.0e-4);
                float brightMetal = max(smoothstep(0.22, 0.72, pMax), smoothstep(0.20, 0.50, sat) * smoothstep(0.12, 0.38, pMax));
                weaponTint = hue * (pMax * mix(0.18, 0.90, brightMetal));
            }
            metalF0 = ReflMetalF0(weaponTint, effRough);
        } else if (albedoKnown || SurfaceGBuffer) {
            // (2026-11-30 unified reflections step 1) unified G-buffer / albedo F0: true linear base colour, with ReflMetalF0 keeping
            // near-black mirror panels (< 0.06 roughness) neutral silver instead of tinting them dark.
            vec3 baseRgb = albedoKnown ? albedoSample.rgb : textureLod(sampler2D(t_gbAlbedo, POINT_S), ruv, 0.0).rgb;
            metalF0 = mix(ReflMetalF0(max(baseRgb, vec3(0.02)), effRough), vec3(1.0), SurfaceMirror);
        } else {
            vec3 litColour = linearize(color.rgb);
            vec3 tint = saturate(litColour / max(max(litColour.r, max(litColour.g, litColour.b)), 1.0e-4));
            metalF0 = ReflMetalF0(tint, effRough);
        }
        float pearlAmt = clamp(cb.sunDirection.w, 0.0, 1.0);
        metalF0 = ApplyPearlescence(metalF0, NdotV, pearlAmt, SurfaceMetal);
        if (hasCoat && vmCoat.b > 0.001) {
            metalF0 = EvalChameleonColor(metalF0, NdotV, vmCoat.b, SurfaceMetal);
            pearlAmt = max(pearlAmt, vmCoat.b);
        }
        f0 = mix(vec3(dielectricF0), metalF0, SurfaceMetal);
        // (2026-11-27 upstream 1.1.5 merge: upstream's tinted, multi-scattered base and clear coat, with our fresnelRough, the damp
        // film's smoother Fresnel, in place of the plain roughness; the multi-scatter boost keeps the metal's own roughness)
        vec3 baseFres = EnvironmentFresnelF0Tinted(fresnelRough, NdotV, f0, PearlF90Tint(metalF0, pearlAmt, SurfaceMetal)) * MultiScatterMetalBoost(metalF0, effRough, NdotV, SurfaceMetal);
        float clearcoatAmt = max(clamp(cb.mirrorLamp.w, 0.0, 1.0) * smoothstep(0.05, 0.45, SurfaceMetal), vmCoat.r);
        if (clearcoatAmt > 0.001) baseFres *= CandyCoatAbsorption(metalF0, NdotV, clearcoatAmt, SurfaceMetal);
        vec3 coatShare = clearcoatAmt > 0.001
            ? (vmCoat.r > 0.001
                ? saturate(amount * EnvironmentFresnelF0(0.025, NdotV, vec3(0.055)) * clamp(clearcoatAmt * 1.45, 0.0, 1.45)) * saturate(reflection.a)
                : saturate(amount * EnvironmentFresnelF0(0.06, NdotV, vec3(0.04)) * clearcoatAmt) * saturate(reflection.a))
            : vec3(0.0);
        if (vmCoat.r > 0.001) vmCoatShare = coatShare;
        float weaponRoughFade = pixelWeapon
            ? mix(1.0 - smoothstep(0.60, 0.92, effRough), SurfaceRmaos ? 1.0 : (1.0 - 0.65 * smoothstep(0.65, 0.95, effRough)), SurfaceMetal)
            : 1.0;
        vec3 baseShare = saturate(amount * baseFres) * weaponRoughFade * saturate(reflection.a);
        share = saturate(baseShare * (1.0 - coatShare) + coatShare);
    }
    else {
        float weaponRoughFade = pixelWeapon ? (1.0 - smoothstep(0.60, 0.92, effRough)) : 1.0;
        share = saturate(amount * EnvironmentFresnelF0(fresnelRough, NdotV, f0)) * weaponRoughFade * saturate(reflection.a);
    }
    // (2026-11-30 unified reflections step 2) Horizon occlusion: fade bumped reflections whose mirror ray dips below the smooth
    // geometric surface (prevents bright grazing rims and speckles on bumpy rocks, walls, and damp ground; exempt on mirrors/puddles).
    if (!pixelWeapon && cb.film.z > 0.5) {
        vec3 smoothN = SmoothViewNormal(ruv);
        vec3 Rview = reflect(V, N);
        float horizon = saturate(1.0 + 1.2 * dot(Rview, smoothN));
        horizon *= horizon;
        share *= mix(horizon, 1.0, max(SurfaceMirror, SurfaceStanding));
    }
    // (2026-12-01 PBR puddles) Optional PuddleMirror boost scales with grazing angle (pow(1 - NdotV, 1.5)) instead of forcing a flat
    // opaque top-down mercury sheet; at PuddleMirror = 0 standing water uses pure physical water Fresnel (F0 = 0.02).
    if (PuddleMirror > 0.0 && SurfaceStanding > 0.0) {
        float grazingBoost = pow(saturate(1.0 - NdotV), 3.2);
        float mirrorFloor = MirrorPuddleShare * saturate(PuddleMirror) * mix(0.02, 1.0, grazingBoost);
        share = max(share, vec3(mirrorFloor * SurfaceStanding * saturate(amount) * saturate(reflection.a)));
    }
    if (SurfaceGlass) {
        // UNOFFICIAL 2026-12-28: Smooth physical-plus glass Fresnel decoupled from the 0.05 MirrorSmoothOnly cliff.
        // SurfaceGlassData.a encodes glass polish class (1.0 display/poster/Vigor Tester, 0.75 exterior, 0.22 bottles, 0.0 dusty interior window).
        float polish = SurfaceGlassData.a;
        float roughKeep = 1.0 - smoothstep(0.04, 0.38, effRough);
        float glassF0 = mix(0.04, mix(0.08, 0.42, polish), roughKeep);
        float glassGraze = mix(0.55, 0.96, polish) * mix(0.55, 1.0, roughKeep);
        float fres = pow(saturate(1.0 - NdotV), mix(4.2, 2.4, polish));
        float glassFres = mix(glassF0, glassGraze, fres);
        share = vec3(saturate(amount * glassFres) * saturate(reflection.a));
    }
    vec3 reflected = Untame(reflection.rgb / max(reflection.a, 1.0e-4));
    if (any(isnan(reflected)) || any(isinf(reflected)) || isnan(reflection.a)) { o_color = color; return; }
    vec3 reflectedOut = reflected;
    if (hasCoat && vmCoat.r > 0.001 && CubeOn > 0.0) {
        vec4 coatEnv = EnvAlong(ViewToWorldDir(reflect(V, SmoothViewNormal(ruv))), 0.015);
        if (coatEnv.a > 0.001) {
            float coatFrac = clamp(dot(vmCoatShare, vec3(0.3333)) / max(dot(share, vec3(0.3333)), 1.0e-4), 0.0, 1.0);
            reflectedOut = mix(reflected, coatEnv.rgb / max(coatEnv.a, 1.0e-4), coatFrac * coatEnv.a);
        }
    }
    // REFL_SPECOCC_ON: SpecularOcclusion (world floor attenuation + roughness-aware occlusion on shadowed weapons and world metals).
    // (2026-11-26 puddle mirror) water on the surface (SurfaceWetShare: wet film, puddles) is not occluded: its darkness is the water darkening the ground
    // (2026-11-27 upstream 1.1.5 merge: upstream's weapon term 0.75 x smoothstep(0.08, 0.45), our wet share on the world)
    float worldMetalOcc = mix(1.0, 0.55 * smoothstep(0.10, 0.55, effRough), SurfaceMetal);
    float worldDielectricOcc = smoothstep(0.06, 0.42, effRough);
    float specOcc = pixelWeapon
        ? cb.data4.w * 0.75 * smoothstep(0.08, 0.45, effRough)
        : cb.data4.w * (1.0 - SurfaceMirror) * (1.0 - SurfaceWetShare) * (SurfaceGlass ? 0.0 : 1.0) * worldMetalOcc * mix(worldDielectricOcc, 1.0, step(0.01, SurfaceMetal));
    if (SpecOccOn && specOcc > 0.0) {
        float albedoDiv = albedoKnown ? mix(clamp(luma(albedoSample.rgb) / 0.35, 0.12, 1.0), 1.0, smoothstep(0.25, 0.75, SurfaceMetal)) : 1.0;
        float surfaceLight = luma(linearize(color.rgb)) / albedoDiv;
        float reflectedLight = max(luma(reflected) * cb.layoutData.z, 1.0e-6);
        float occlusion = mix(1.0, saturate(surfaceLight / reflectedLight), specOcc);
        if (abs(DebugView - 8.0) < 0.5) { o_color = vec4(saturate(surfaceLight * 8.0), saturate(reflectedLight * 8.0), occlusion, 1.0); return; }
        share *= occlusion;
    }

    if (DebugView > 4.5) { o_color = vec4(delinearize(reflected), 1.0); return; }
    if (DebugView > 1.5) { o_color = vec4(1.0 - reflection.a, reflection.a, amount * 0.5, 1.0); return; }
    if (DebugView > 0.5) { o_color = vec4(delinearize(reflected * share), color.a); return; }

    vec3 lin = linearize(color.rgb);
    // 1. Subtract forward WetSkyReflection on wet surfaces when using legacy WetFx (DeferredWetness FilmOn already strips its sky via DWSkyKeep).
    vec3 forwardEnvSpec = vec3(0.0);
    if (!FilmOn && cb.wetFx.x > 0.5 && SurfaceWetGloss > 0.0 && !IsWeapon(ruv)) {
        vec3 worldN = ViewToWorldDir(N);
        vec3 worldV = -normalize(toWorld(ruv));
        vec3 worldR = reflect(-worldV, worldN);
        float horizon = saturate(1.0 + 1.2 * dot(worldR, worldN));
        float wetRefl = WetFilmReflectance(saturate(dot(worldN, worldV)), SurfaceWetRough, SurfaceWetGloss) * horizon * horizon;
        forwardEnvSpec = WetSkyReflectionLinear(worldR) * wetRefl * saturate(reflection.a);
    }
    lin = max(lin - forwardEnvSpec, vec3(0.0));
    if (!pixelWeapon && !SurfaceProbeOnly) lin = MirrorLampHighlight(ruv, lin, surfPos, N, depth, share, effRough);
    // 2. Energy-conserving additive indirect reflection: metals keep 100% of lin (preserving direct sun & lamp GGX highlights);
    //    dielectrics attenuate only the diffuse body up to diffuseCeiling while keeping direct specular highlights un-dimmed.
    float reflectAdd = AddOn ? clamp(cb.data4.z, 0.0, 1.0) : 0.0;
    float nonMetal = clamp(1.0 - SurfaceMetal, 0.0, 1.0);
    vec3 diffuseCeiling = albedoKnown ? max(albedoSample.rgb * (SurfaceRmaos ? 1.5 : 2.0), vec3(SurfaceRmaos ? 0.15 : 0.25)) : vec3(1.0);
    vec3 bodyToDim = mix(min(lin, diffuseCeiling), lin, SurfaceMirror);
    float rmaosMetalReplace = (pixelWeapon ? (1.0 - smoothstep(0.40, 0.85, effRough)) * 0.60 : 0.0) * SurfaceMetal;
    float bodyFactor = SurfaceRmaos
        ? max(nonMetal, rmaosMetalReplace)
        : (pixelWeapon ? max(nonMetal, SurfaceMetal * 0.85) : mix(nonMetal, 1.0, SurfaceMirror));
    vec3 attenShare = share * bodyFactor * (1.0 - reflectAdd);
    lin = (lin - bodyToDim * attenShare) + reflectedOut * share;
    if (hasCoat && (pc.pass & 4u) != 0u && vmCoat.g > 0.002 && CubeOn > 0.0 && dZ < depth * 0.05 + 2.0) {
        vec2 fVec = vmFlake.rg;
        float fMag = length(fVec);
        if (fMag > 0.002) {
            vec2 fDir = fVec / fMag;
            vec3 perturb = dFdx(surfPos) * fDir.x + dFdy(surfPos) * fDir.y;
            perturb -= N * dot(perturb, N);
            float pLen2 = dot(perturb, perturb);
            vec3 N_flake = pLen2 > 1.0e-12 ? normalize(N + perturb * (inversesqrt(pLen2) * fMag)) : N;
            vec4 fEnv = EnvAlong(ViewToWorldDir(reflect(V, N_flake)), 0.03);
            if (fEnv.a > 0.001) {
                vec3 fLin = fEnv.rgb / max(fEnv.a, 1.0e-4);
                float fLum = dot(fLin, vec3(0.2126, 0.7152, 0.0722));
                float gate = smoothstep(0.08, 0.65, fLum) * (0.45 + 0.55 * vmFlake.a);
                float fCos = clamp(dot(-V, N_flake), 0.0, 1.0);
                vec3 baseAl = albedoKnown ? albedoSample.rgb : vec3(0.55, 0.05, 0.07);
                vec3 phaseCol = EvalChameleonColor(baseAl, clamp(fCos + (vmFlake.a - 0.5) * 0.45, 0.0, 1.0), vmCoat.b, 1.0);
                vec3 whiteGlint = mix(vec3(0.94, 0.98, 1.0), vec3(1.0, 0.95, 0.86), smoothstep(0.0, 0.35, baseAl.r - baseAl.b));
                vec3 fTint = mix(clamp(phaseCol * 1.45 + (phaseCol * 0.25 + vec3(0.06)) * vmCoat.a, vec3(0.14), vec3(1.0)),
                                 whiteGlint, smoothstep(0.62, 0.95, vmFlake.a) * mix(0.55, 0.88, vmCoat.a));
                lin += fLin * fTint * (gate * vmCoat.g * fEnv.a * 1.8);
            }
        }
    }
    if (SurfaceMirror > 0.0) lin += FlashlightHighlight(surfPos, N, effRough, f0) * attenShare;
    o_color = vec4(delinearize(lin), color.a);
}
