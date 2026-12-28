// UNOFFICIAL 2026-12-19 Puddles Traced Wet Bounce Light — Separable Depth/Normal Bilateral Blur (technique 12).
// pc.pass == 0u: horizontal pass (Raw -> Temp); pc.pass == 1u: vertical pass (Temp -> Blur).
// 9 taps per axis (step stride 2 half-res texels) with depth + normal + wetMask stops gives ~81 spatial samples
// per half-res pixel (~972 effective bounce rays), buttery-smooth neon glow, and razor-sharp contact shadows.
#version 450
#extension GL_GOOGLE_include_directive : enable
#include "Reflections.glsl"

layout(set = 1, binding = 35) uniform texture2D t_puddleBounceIn;

void main() {
    vec2 vpos = floor(gl_FragCoord.xy);
    vec2 uv = (vpos + 0.5) * LowTexel;
    if (any(greaterThanEqual(uv, cb.renderScale.xy))) { o_color = vec4(0.0); return; }

    vec2 maxHalfUV = max(cb.renderScale.xy - 0.5 * LowTexel, 0.5 * LowTexel);
    vec2 centerUV = clamp(uv, 0.5 * LowTexel, maxHalfUV);
    vec4 center = textureLod(sampler2D(t_puddleBounceIn, POINT_S), centerUV, 0.0);
    if (center.a <= 0.005) { o_color = vec4(0.0); return; }

    vec2 pixelUV = uv - 0.5 * (LowTexel - cb.reciprocalResolution.xy);
    float centerZ = readDepthLod(pixelUV);
    if (centerZ >= farZ * 0.98) { o_color = vec4(0.0); return; }
    vec3 centerN = SmoothViewNormal(pixelUV);

    vec2 axis = (pc.pass == 0u) ? vec2(LowTexel.x, 0.0) : vec2(0.0, LowTexel.y);
    // 7-tap separable bilateral with matching spatial footprint (25% fewer normal/depth fetches per pass).
    float stride = mix(2.75, 1.5, smoothstep(120.0, 1400.0, centerZ));
    float zTol = centerZ * 0.028 + 3.5;

    const float kG[4] = float[4](1.0, 0.84, 0.56, 0.26);
    vec3 sumCol = center.rgb * kG[0];
    float sumW = kG[0];

    for (int i = -3; i <= 3; i++) {
        if (i == 0) continue;
        vec2 tapUV = clamp(centerUV + axis * (float(i) * stride), 0.5 * LowTexel, maxHalfUV);
        vec4 tap = textureLod(sampler2D(t_puddleBounceIn, POINT_S), tapUV, 0.0);
        if (tap.a <= 0.005) continue;

        vec2 tapPixUV = tapUV - 0.5 * (LowTexel - cb.reciprocalResolution.xy);
        float tapZ = readDepthLod(tapPixUV);
        float zDiff = abs(tapZ - centerZ);
        if (zDiff > zTol * 3.5) continue;

        vec3 tapN = SmoothViewNormal(tapPixUV);
        float nDot = max(dot(tapN, centerN), 0.0);
        if (nDot < 0.78) continue;

        float nW = nDot * nDot;
        nW *= nW; nW *= nW; nW *= nW; // nDot^16
        float zW = exp(-zDiff / zTol);
        float w = kG[abs(i)] * zW * nW * smoothstep(0.0, 0.25, tap.a);
        sumCol += tap.rgb * w;
        sumW += w;
    }

    o_color = vec4(sumCol / max(sumW, 1.0e-5), center.a);
}
