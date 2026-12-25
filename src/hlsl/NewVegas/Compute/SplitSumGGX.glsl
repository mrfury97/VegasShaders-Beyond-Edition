// Register-only analytical fit to the 16x16 split-sum GGX reflectance table
// (6 vec4 dot-products, zero array lookup / zero local-memory spill).
// Returns vec2(scale, bias) such that integrated BRDF = F0 * ab.x + F90 * ab.y.
#ifndef NVR_SPLIT_SUM_GGX_GLSL
#define NVR_SPLIT_SUM_GGX_GLSL

vec2 SplitSumGGX(float roughness, float NdotV) {
    const float r = clamp(roughness, 0.0, 1.0);
    const float nv = clamp(NdotV, 0.0, 1.0);
    const float r2 = r * r;
    const float r3 = r2 * r;
    const vec4 rv = vec4(1.0, r, r2, r3);
    const vec4 rv1 = rv * r;   // (r, r^2, r^3, r^4)

    // Total directional albedo E(r, nv) = 1 / (1 + g(r, nv))
    const float q1 = nv / (nv + 0.12);
    const float q2 = nv / (nv + 0.65);
    const float invEm1 =
          dot(rv1, vec4( 2.20504,  0.90336, -12.20514,   9.40869)) * q1
        + dot(rv1, vec4(-8.38075,  9.10781,  29.20658, -30.13678)) * q2
        + dot(rv1, vec4( 3.20519, -6.36259,  -8.23989,  13.49900)) * nv;
    const float E = 1.0 / (1.0 + max(invEm1, 0.0));

    // Fresnel bias B(r, nv)
    const float om = 1.0 - nv;
    const float om2 = om * om;
    const float om4 = om2 * om2;
    const float om5 = om4 * om;
    const float a = om5 / (1.0 + 4.5 * r2);
    const float b = om4 / (1.0 + 1.5 * r2);
    const float c = exp2(-12.0 * nv) / (1.0 + 16.0 * r2);
    const float bias = clamp(
          dot(rv, vec4( 1.51842,  0.11801, -14.51994, 12.70181)) * a
        + dot(rv, vec4(-0.25473,  1.98841,   1.22543, -3.07724)) * b
        + dot(rv, vec4(-0.27758, -3.30484,   5.74906,  0.48934)) * c,
        0.0, E);

    return vec2(max(E - bias, 0.0), bias);
}

#endif
