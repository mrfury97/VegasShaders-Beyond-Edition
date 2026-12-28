// UNOFFICIAL 2026-11-07 RT reflection denoiser, core 0 ("ours"), pass 3 of 4: the spatial blur (ReBLUR-style, written from the
// published design). Over the accumulated signal, 12 golden-angle taps (turned every frame) in a disc of the specular lobe's size on
// screen: (hit distance / (view z + hit distance)) x the lobe's angle (2 roughness^2) / the angle of a grid pixel, capped at
// params2.z, times params2.w + (1 - params2.w) x the hit's share (sharp where the reflected thing touches the surface), and shrunk as
// the history grows (x sqrt(4 / history length), at least 0.25: a settled history needs little blur). Weights: the surface's plane,
// normal and roughness, and the hit distance (a reflection of something else blurs no further).
// Inputs: t_in0 this frame's moments (x accumulated hit distance, y history length), t_in1 the accumulated signal, t_in2 this frame's guide.
// Outputs: 0 the blurred signal, 1 (x the radius in grid pixels, for the debug view).
// Compile: glslangValidator -V --target-env vulkan1.1 -o RtReflDenoiseOursBlur.spv RtReflDenoiseOursBlur.frag
#version 450
#extension GL_GOOGLE_include_directive : enable
#include "RtReflDenoise.glsl"

layout(location = 0) out vec4 o_blurred;
layout(location = 1) out vec4 o_radius;

void main() {
    ivec2 px = ivec2(gl_FragCoord.xy);
    if (any(greaterThanEqual(px, ACTIVE_GRID))) {
        o_blurred = vec4(0.0); o_radius = vec4(0.0);
        return;
    }
    vec2 rectUv = (vec2(px) + 0.5) * pc.size.zw;
    vec4 centre = Fetch(t_in1, px);
    o_blurred = centre;
    o_radius = vec4(0.0);
    vec4 g = Fetch(t_in2, px);
    if (g.x == 0.0 || IsMirror(g.y) || g.y <= 0.026 || centre.a < 0.0) return;
    vec4 m = Fetch(t_in0, px);
    float z = abs(g.x), r = g.y, hit = max(m.x, 0.0), n = max(m.y, 1.0);
    bool centerWeapon;
    StripRoughness(Fetch(t_ray, px).y, centerWeapon);
    vec3 normal = OctDecodeN(g.zw);
    vec3 point = PointAtSurface(rectUv, z, centerWeapon);
    float a = r * r;
    float pixelAngle = 2.0 * length(pc.right.xyz) * (pc.size.z / max(pc.rect.x, 1.0e-4));
    if (centerWeapon && pc.activeSize.w > 1.0e-3) pixelAngle /= pc.activeSize.w;
    float roughBlurT = smoothstep(0.03, 0.25, r);
    float minScale = mix(0.25, 0.65, roughBlurT);
    float lobe = hit / (z + hit) * 2.0 * a / pixelAngle;
    // On rough surfaces where some stochastic rays hit near obstacles while others hit far lights, ensure
    // the spatial blur keeps enough reach to dissolve 1-SPP glossy static cleanly.
    float roughMinRadius = mix(0.0, min(pc.params2.z * 0.55, 5.5), roughBlurT);
    float radius = min(max(lobe, roughMinRadius), pc.params2.z) * clamp(sqrt(4.0 / n), minScale, 1.0);
    o_radius = vec4(radius, lobe, 0.0, 0.0);
    if (radius < 0.5) return;
    float rotation = 6.2831853 * fract(52.9829189 * fract(dot(vec2(px) + pc.params3.w * 5.588238, vec2(0.06711056, 0.00583715))));
    // Read the 8x8 local average (already computed in Pass 2 and bound at t_avg) using exact full-grid UV
    // (t_avg is sized (fullW+7)/8 x (fullH+7)/8 even under RenderScale < 1.0!) to suppress isolated 1-SPP spikes.
    float spikeT = smoothstep(0.025, 0.10, r);
    vec2 avgUv = (vec2(px) + 0.5) / max(vec2(textureSize(sampler2D(t_avg, POINT_S), 0)) * 8.0, vec2(8.0));
    vec4 avg8 = textureLod(sampler2D(t_avg, LINEAR_S), avgUv, 0.0);
    if (!Finite(avg8) || avg8.a < 0.0) avg8 = centre;
    float avgPeak = max(luma(avg8.rgb), 0.60 * max(avg8.r, max(avg8.g, avg8.b)));
    float spikeCap = max(avgPeak * mix(5.0, 2.0, spikeT) + mix(0.12, 0.008, spikeT), 0.008);
    float cPeak = max(luma(centre.rgb), 0.60 * max(centre.r, max(centre.g, centre.b)));
    vec4 centreClamped = centre;
    if (spikeT > 0.05 && cPeak > spikeCap) {
        centreClamped.rgb *= mix(1.0, spikeCap / max(cPeak, 1.0e-4), spikeT);
    }
    vec4 sum = centreClamped;
    float weights = 1.0;
    float planeTolerance = 0.01 * z + 2.0;
    if (centerWeapon) planeTolerance = max(planeTolerance, max(z * 0.04, 0.5));
    // Roughness-adaptive normal & hit-distance edge stops: crisp on near-mirrors, lobe-matched on bumpy rough
    // surfaces so normal-mapped wet asphalt/metals/rocks are not starved of blur taps into isolated static.
    float minNd = mix(0.84, 0.58, roughBlurT);
    float nExp = mix(32.0, 6.0, roughBlurT);
    float hitRelax = smoothstep(0.06, 0.24, r);
    float hitDenom = mix(0.3, 3.0, hitRelax) * hit + 0.12 * z + 6.0;
    vec2 maxActiveUv = (vec2(ACTIVE_GRID) - 0.5) * pc.size.zw;
    const float kT[16] = float[16](
        0.17677670, 0.30618622, 0.39528471, 0.46770717, 0.53033009, 0.58630197, 0.63737744, 0.68465320,
        0.72886899, 0.77055175, 0.81009259, 0.84779125, 0.88388348, 0.91855865, 0.95197164, 0.98425098
    );
    const float kG[16] = float[16](
        0.93941306, 0.82902912, 0.73161563, 0.64564853, 0.56978282, 0.50283158, 0.44374731, 0.39160563,
        0.34559075, 0.30498277, 0.26914635, 0.23752082, 0.20961139, 0.18498140, 0.16324551, 0.14406366
    );
    for (int k = 0; k < 16; k++) {
        float ang = rotation + float(k) * 2.39996323;
        vec2 o = vec2(cos(ang), sin(ang)) * kT[k] * radius;
        ivec2 q = px + ivec2(round(o));
        if (q == px || any(lessThan(q, ivec2(0))) || any(greaterThanEqual(q, ACTIVE_GRID))) continue;
        vec4 gq = Fetch(t_in2, q);
        if (gq.x == 0.0) continue;
        float nd = dot(OctDecodeN(gq.zw), normal);
        if (nd <= minNd) continue;
        bool tapWeapon;
        StripRoughness(Fetch(t_ray, q).y, tapWeapon);
        if (tapWeapon != centerWeapon) continue;
        vec3 pq = PointAtSurface((vec2(q) + 0.5) * pc.size.zw, abs(gq.x), tapWeapon);
        float plane = abs(dot(pq - point, normal)) / planeTolerance;
        if (plane >= 1.0) continue;
        float nw = exp2(nExp * log2(max(nd, 1.0e-4)));
        float hitW = mix(exp(-abs(Fetch(t_in0, q).x - hit) / hitDenom), 1.0, hitRelax);
        float w = kG[k] * (1.0 - plane) * nw
                * exp(-abs(gq.y - r) / (0.05 + 0.2 * r))
                * hitW;
        // On smooth contact surfaces use exact point tap; on rough lobes use hardware bilinear tap to integrate
        // a 2x2 quad per sample (4x area coverage, eliminating sparse rotating-tap dot chatter).
        vec4 v = (spikeT > 0.35 && plane < 0.35)
            ? textureLod(sampler2D(t_in1, LINEAR_S), clamp((vec2(px) + 0.5 + o) * pc.size.zw, 0.5 * pc.size.zw, maxActiveUv), 0.0)
            : Fetch(t_in1, q);
        if (!Finite(v) || v.a < 0.0 || w <= 0.0) continue;
        if (spikeT > 0.05) {
            float vPeak = max(luma(v.rgb), 0.60 * max(v.r, max(v.g, v.b)));
            if (vPeak > spikeCap) v.rgb *= mix(1.0, spikeCap / max(vPeak, 1.0e-4), spikeT);
        }
        sum += v * w; weights += w;
    }
    o_blurred = sum / weights;
}
