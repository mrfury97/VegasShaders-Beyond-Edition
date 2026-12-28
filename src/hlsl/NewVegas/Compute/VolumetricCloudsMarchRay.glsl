// UNOFFICIAL 2026-10-30: the march's bindings and MarchRay, shared by VolumetricCloudsMarch.frag and VolumetricCloudsSkyProbe.frag
// (moved here unchanged from VolumetricCloudsMarch.frag).
layout(set = 1, binding = 0) uniform texture2D t_weather;    // TESR_CloudWeather (LINEAR, WRAP, LINEAR mips)
layout(set = 1, binding = 1) uniform texture3D t_shape;      // TESR_CloudShape (LINEAR, WRAP, LINEAR mips)
layout(set = 1, binding = 2) uniform texture3D t_detail;     // TESR_CloudDetail (LINEAR, WRAP, LINEAR mips)
layout(set = 1, binding = 3) uniform texture3D t_noise;      // TESR_NoiseVolume (LINEAR, WRAP, LINEAR mips)
layout(set = 1, binding = 4) uniform texture2D t_blueNoise;  // TESR_BlueNoiseSampler (POINT, WRAP)
layout(set = 1, binding = 5) uniform texture2D t_skyView;    // TESR_SkyViewLUT (LINEAR, CLAMP; a stand-in, never read, without PHYSICAL_SKY_ON)

#define CLOUDS_DENSITY
#include "VolumetricClouds.glsl"

float Phase(float cosT, float g) {
    return (1.0 - g * g) / pow(max(1.0 + g * g - 2.0 * g * cosT, 1e-4), 1.5);
}

// Jendersie & d'Eon (2023) approximate Mie phase function for 20 um cloud droplets (HG + Draine),
// returned in VS's 4*pi-normalized Phase() convention and clamped to prevent horizon sun-peak whiteouts.
float PhaseDraine4Pi(float cosT, float g, float alpha) {
    float g2 = g * g;
    float d = max(1.0 + g2 - 2.0 * g * cosT, 1e-4);
    return (1.0 - g2) / (d * sqrt(d)) * (1.0 + alpha * cosT * cosT) / (1.0 + alpha * (1.0 + 2.0 * g2) * (1.0 / 3.0));
}

float PhaseMie4Pi(float cosT) {
    // Pre-evaluated constants for 20 um droplets (Jendersie & d'Eon 2023):
    // gHg = exp(-0.0990567 / (20 - 1.67154)) = 0.99461, gDraine = 0.62583, alpha = 27.674, wDraine = 0.49811
    const float gHg = 0.994610;
    const float gDraine = 0.625831;
    const float alpha = 27.6740;
    const float wDraine = 0.498110;
    float mie = (1.0 - wDraine) * Phase(cosT, gHg) + wDraine * PhaseDraine4Pi(cosT, gDraine, alpha);
    // Clamp tight forward peak (1.5 deg from sun: ~23/sr -> ~289 in 4*pi units, softened to 18.0 to match VS sun exposure)
    return min(mie, 18.0);
}

vec4 MarchRay(vec3 dir, float jitter, float stepScale, bool fixedExit, bool towers) {
    float steps = max(Steps * stepScale, 4.0);
    // (2026-10-25 Towering, as the .fx) the storm techniques march with at least the 64 steps the D3D9 loop allows. UNOFFICIAL 2026-10-27
    // (user: towering clouds noisy at Steps 256, "changing cloud steps seems to do nothing"): it was ALWAYS 64, whatever Steps said; here
    // (no loop limit) Steps counts (the CPU's count, already a quarter more for each extra layer depth).
    if (towers) steps = max(max(Steps, 64.0) * stepScale, 4.0);
    vec3 camera = cb.cameraPosition.xyz * MetresPerUnit;
    float baseAbove = max(Base - camera.z, 50.0);
    float tStart = ShellDistance(dir.z, baseAbove);
    float tEnd = ShellDistance(dir.z, baseAbove + Thickness);
    if (dir.z < -0.15 || tStart > MaxDistance) return vec4(0.0, 0.0, 0.0, 1.0);
    tEnd = min(tEnd, tStart + 4.0 * Thickness + 8000.0);
    float dt = (tEnd - tStart) / steps;

    vec3 light = normalize(cb.sunDirection.xyz);
    float day = saturate(cb.sunAmount.x);
    float cosT = dot(dir, light);
    // UNOFFICIAL PhysicalMoonlight (push physicalMoonlight): all the weather's light at night, as the .fx (off: 15% at night, as before).
    vec3 sun = linearize(cb.sunColor.rgb) * SunStrength * (pc.physicalMoonlight != 0u ? 1.0 : mix(0.15, 1.0, day)) * (1.0 - 0.6 * RainDark);
    vec3 skyTop = linearize(cb.skyColor.rgb);
    vec3 skyLow = linearize(cb.horizonColor.rgb);
    vec3 ambientTop = skyTop * AmbientStrength * (1.0 - 0.4 * RainDark);
    vec3 ambientBottom = mix(skyLow, skyTop, 0.5) * AmbientStrength * 0.5 * (1.0 - 0.6 * RainDark);
    // #if PHYSICAL_SKY_ON
    if (pc.physicalSky != 0u && cb.physSky.x > 0.0) {
        float share = cb.physSky.x, tint = cb.physSky.z, tableScale = 0.001 * cb.physSky.y;
        vec3 through = exp(-AtmSunDepth(AtmGround + Base + 0.5 * Thickness, cb.physSkySun.z, cb.physSky.w));
        vec3 physSun = luma(sun) * through / max(luma(through), 1e-4);
        sun = mix(sun, mix(physSun, sun, tint), share);
        // UNOFFICIAL PhysicalSkyLight (push physicalSkyLight): the sky light at the physical sky's own brightness, as the .fx; off, as before.
        if (pc.physicalSkyLight != 0u) {
            // Physical sky light (see VolumetricClouds.fx.hlsl): sky-view table radiance per unit sunlight, integrated over
            // the hemisphere each part of the cloud faces, times the sunlight above the air. AmbientStrength: 1 = physical.
            float sunTOA = luma(sun) / max(luma(through), 1e-4);
            vec3 up = vec3(0.0);
            for (int ub = 0; ub < 3; ub++) {
                float bandV = ub == 0 ? 0.35 : (ub == 1 ? 0.632 : 0.882);
                float bandW = ub == 2 ? 0.234 : 0.383;
                up += (LINEAR_LOD(t_skyView, vec2(0.0, bandV)).rgb + LINEAR_LOD(t_skyView, vec2(0.5, bandV)).rgb
                    + LINEAR_LOD(t_skyView, vec2(1.0, bandV)).rgb) * (bandW / 3.0);
            }
            up *= 0.001;
            float groundAlbedo = cb.physSkySun.w > 0.0 ? cb.physSkySun.w : 0.3 /* ground reflectance when the physical sky sets none (desert soil) */;
            vec3 sunAtGround = exp(-AtmSunDepth(AtmGround, cb.physSkySun.z, cb.physSky.w)) * max(cb.physSkySun.z, 0.0);
            vec3 groundRad = groundAlbedo / AtmPi * (sunAtGround + AtmPi * up);
            vec3 physTopAbs = up * (sunTOA * 2.0 * AtmPi);
            vec3 physLowAbs = groundRad * (sunTOA * 2.0 * AtmPi);
            vec3 physTop = mix(physTopAbs, luma(physTopAbs) * skyTop / max(luma(skyTop), 1e-6), tint);
            vec3 physLow = mix(physLowAbs, luma(physLowAbs) * skyLow / max(luma(skyLow), 1e-6), tint);
            ambientTop = mix(ambientTop, physTop * AmbientStrength * (1.0 - 0.4 * RainDark), share);
            ambientBottom = mix(ambientBottom, physLow * AmbientStrength * (1.0 - 0.6 * RainDark), share);
        }
        else {
            vec3 zenith = LINEAR_LOD(t_skyView, vec2(0.5, 1.0)).rgb * tableScale;
            vec3 low = (LINEAR_LOD(t_skyView, vec2(0.0, 0.35)).rgb + LINEAR_LOD(t_skyView, vec2(0.5, 0.35)).rgb +
                LINEAR_LOD(t_skyView, vec2(1.0, 0.35)).rgb) * (tableScale / 3.0);
            zenith *= luma(skyTop) / max(luma(zenith), 1e-6);
            low *= luma(skyLow) / max(luma(low), 1e-6);
            vec3 physTop = mix(zenith, skyTop, tint);
            vec3 physLow = mix(low, skyLow, tint);
            ambientTop = mix(ambientTop, physTop * AmbientStrength * (1.0 - 0.4 * RainDark), share);
            ambientBottom = mix(ambientBottom, mix(physLow, physTop, 0.5) * AmbientStrength * 0.5 * (1.0 - 0.6 * RainDark), share);
        }
    }
    float lightStep = (towers ? BaseThickness : Thickness) / 12.0;   // (Towering: the ordinary clouds keep their light march)
    float lightRise = max(light.z, 0.1);

    vec3 wind = vec3(cb.wind.xy, 0.0);
    // cosT and Forward are invariant along the ray: precompute multi-scattering phase weights once.
    // Blend Jendersie & d'Eon (2023) Mie-Draine droplet lobe with VS's Forward-parameterized dual-HG
    // so preset brightness stays balanced while backlit rims gain authentic silver lining & glory.
    const float mie4Pi = PhaseMie4Pi(cosT);
    const float mieMix = 0.35 * saturate(Forward);
    const float ph0 = mix(0.5 * (Phase(cosT, Forward) + Phase(cosT, -0.3)), 0.5 * mie4Pi, mieMix);
    const float ph1 = mix(0.25 * (Phase(cosT, Forward * 0.5) + Phase(cosT, -0.15)), 0.25 * (0.65 * mie4Pi + 0.35), mieMix);
    const float ph2 = 0.125 * (Phase(cosT, Forward * 0.25) + Phase(cosT, -0.075));
    vec3 scattered = vec3(0.0);
    float transmittance = 1.0;
    float depthSum = 0.0, depthWeight = 0.0;

    // Vulkan ray-march speedup (keeps existing 3-octave HG phase and cloud look unchanged):
    //  1) Respect tEnd and always exit early once opaque (transmittance < 0.01) — removes wasted steps past cloud top.
    //  2) Conservative coarse-to-fine empty-sky skipping (2x coarse step with cheap=true probe, step back on hit).
    //  3) Adaptive step lengthening in wispy/thin clouds (up to 2.5x baseDt when optical depth per step < 0.15).
    //  4) Sun-march caching: recompute the 6-tap sun march on alternating lit steps while transmittance >= 0.25.
    const float baseDt = dt;
    const float coarseDt = 2.0 * baseDt;
    const float clearRun = 3.0 * coarseDt;
    const int maxIters = int(ceil(steps * 2.0)) + 16;
    float t = tStart + jitter * baseDt;
    float fineLeft = 0.0;
    uint litSteps = 0u;
    vec3 cachedSunLight = vec3(0.0);

    for (int iter = 0; iter < maxIters && t < tEnd && transmittance >= 0.01; ++iter) {
        const bool fine = fineLeft > 0.0;
        const float stepLen = fine ? baseDt : coarseDt;
        const float altitude = camera.z + t * dir.z + t * t / (2.0 * EarthRadius);
        const float h = (altitude - Base) / Thickness;
        const vec3 p = vec3(camera.xy + dir.xy * t, altitude) + wind;
        const float lod = saturate(t / 40000.0) * 2.0 * (1.0 - 0.5 * saturate(Sharpness));
        const float density = CloudDensity(p, h, lod, !fine, towers);
        if (!(density > 0.0)) {
            if (fine) fineLeft -= stepLen;
            t += stepLen;
            continue;
        }
        if (!fine) {
            fineLeft = clearRun;
            t = max(t - coarseDt, tStart + jitter * baseDt);
            continue;
        }
        fineLeft = clearRun;
        const float sigma = Extinction * density;
        const float taken = min(baseDt * clamp(0.15 / max(sigma * baseDt, 1e-6), 1.0, 2.5), max(tEnd - t, 1e-4));
        t += taken;

        if (litSteps == 0u || ((litSteps & 1u) == 0u && transmittance >= 0.25)) {
            float opticalDepth = 0.0;
            float reach = 0.0;
            if (towers) {
                float stepLength = lightStep * 0.5;
                for (float j = 0.0; j < 6.0; j += 1.0) {
                    reach += stepLength;
                    vec3 q = p + light * reach;
                    float hq = h + reach * lightRise / Thickness;
                    opticalDepth += CloudDensity(q, hq, lod + 1.0, j > 2.5, true) * stepLength;
                    stepLength *= 2.0;
                }
            }
            else {
                for (int j = 0; j < 6; j++) {
                    float stepLength = lightStep * exp2(float(j)) * 0.5;
                    reach += stepLength;
                    vec3 q = p + light * reach;
                    float hq = h + reach * lightRise / Thickness;
                    opticalDepth += CloudDensity(q, hq, lod + 1.0, j > 2, false) * stepLength;
                }
            }
            if (towers) opticalDepth *= 1.0 - 0.8 * Towering * saturate((h * InvTowerShare - 0.5) / 1.5);
            float e2 = exp(-Extinction * opticalDepth * 0.0625);
            float e1 = e2 * e2; e1 *= e1;
            float e0 = e1 * e1; e0 *= e0;
            cachedSunLight = vec3(e0 * ph0 + e1 * ph1 + e2 * ph2);
        }
        ++litSteps;

        float powder = 1.0 - exp(-2.0 * Extinction * density * 40.0);
        float hb = towers ? h * InvTowerShare : h;
        vec3 ambient = mix(ambientBottom, ambientTop, saturate(hb));
        if (towers) ambient = mix(ambient, vec3(luma(ambient) * 1.15), 0.7 * Towering * saturate((hb - 0.5) / 1.5));
        float lowLight = mix(1.0, mix(0.75, 1.0, smoothstep(0.0, 0.2, hb)), Cumulus);
        // Subtle crevice darkening in thin wisps so cloud lumps retain crisp 3D outline contrast
        float thinContrast = 1.0 - 0.18 * (1.0 - min(density * 1.5, 1.0));
        vec3 radiance = (sun * cachedSunLight * mix(0.5, 1.0, powder) + ambient) * (lowLight * thinContrast);
        float stepTransmittance = exp(-sigma * taken);
        float w = transmittance * (1.0 - stepTransmittance);
        scattered += w * radiance;
        depthSum += (t - 0.5 * taken) * w;
        depthWeight += w;
        transmittance *= stepTransmittance;
    }
    // (2026-10-25 WeatherTint, as the .fx) the weather's own cloud colour at this hour, brightness unchanged.
    scattered *= mix(vec3(1.0), cb.tint.rgb, cb.tint.w);
    float dist = depthWeight > 0.0 ? depthSum / depthWeight : tStart;
    // (Towering) the high tops of towers far off show through less of the low haze.
    if (towers) {
        float hitAltitude = camera.z + dist * dir.z + dist * dist / (2.0 * EarthRadius);
        dist *= 1.0 - 0.75 * Towering * saturate(3.0 * (hitAltitude - Base - 0.5 * BaseThickness) / max(Thickness - BaseThickness, 1.0));
    }
    float haze = exp(-(dist * dist) / (HazeDistance * HazeDistance)) * saturate((MaxDistance - dist) / (0.4 * MaxDistance));
    scattered *= haze;
    transmittance = mix(1.0, transmittance, haze);
    return vec4(scattered, transmittance);
}

