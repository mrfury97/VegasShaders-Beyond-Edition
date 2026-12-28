// wading (displacement) interior water without depth map (reflection + refraction + displacement; UNOFFICIAL 2026-12-27 RenderScale fix)

uniform float4 NotUsed0 : register(c0);
uniform float4 EyePos : register(c1);
uniform float4 ShallowColor : register(c2);
uniform float4 DeepColor : register(c3);
uniform float4 ReflectionColor : register(c4);
uniform float4 FresnelRI : register(c5);
uniform float4 BlendRadius : register(c6);
uniform float4 NotUsed7 : register(c7);
uniform float4 VarAmounts : register(c8);
uniform float4 FogParam : register(c9);
uniform float4 FogColor : register(c10);
uniform float2 DepthFalloff : register(c11);
uniform float4 SunDir : register(c12);
uniform float4 SunColor : register(c13);

uniform float4 TESR_WaveParams : register(c14);
uniform float4 TESR_WaterVolume : register(c15);
uniform float4 TESR_WaterSettings : register(c16);
uniform float4 TESR_GameTime : register(c17);
uniform float4 TESR_HorizonColor : register(c18);
uniform float4 TESR_SunDirection : register(c19);
uniform float4 TESR_WaterShorelineParams : register(c20);
uniform float4 TESR_DebugVar : register(c21);
uniform float4 TESR_ShadowLightPosition[12] : register(c22);
uniform float4 TESR_LightPosition[12] : register(c34);
uniform float4 TESR_LightColor[24] : register(c46);
uniform float4 TESR_RenderScale : register(c70);
uniform float4 TESR_ReciprocalResolution : register(c71);

uniform sampler2D ReflectionMap : register(s0);
uniform sampler2D RefractionMap : register(s1);
uniform sampler2D NormalMap : register(s2);
uniform sampler2D DisplacementMap : register(s3);
uniform sampler2D DepthMap : register(s4);
uniform sampler2D TESR_samplerWater : register(s5) < string ResourceName = "Water\water_NRM.dds"; > = sampler_state { ADDRESSU = WRAP; ADDRESSV = WRAP; ADDRESSW = WRAP; MAGFILTER = ANISOTROPIC; MINFILTER = ANISOTROPIC; MIPFILTER = ANISOTROPIC; } ;

#define RT_WATER
uniform float4 TESR_RTWaterData : register(c72);
uniform row_major float4x4 TESR_RTWaterReproject : register(c73);
uniform sampler2D TESR_ReflectionsBuffer : register(s6) = sampler_state { ADDRESSU = CLAMP; ADDRESSV = CLAMP; MAGFILTER = LINEAR; MINFILTER = LINEAR; MIPFILTER = NONE; };
uniform samplerCUBE TESR_ReflectionsEnv : register(s7) = sampler_state { ADDRESSU = CLAMP; ADDRESSV = CLAMP; ADDRESSW = CLAMP; MAGFILTER = LINEAR; MINFILTER = LINEAR; MIPFILTER = LINEAR; };

#include "Includes/Helpers.hlsl"
#include "Includes/Water.hlsl"

PS_OUTPUT main(PS_INPUT pa, float2 pixel_pos : VPOS) {
    PS_OUTPUT pr;

    float4 lin_shallow_color = linearize(ShallowColor);
    float4 lin_fog_color = linearize(FogColor);

    float3 eye_vector = EyePos.xyz - pa.LTEXCOORD_0.xyz;
    float3 eye_direction = normalize(eye_vector);
    float flat_dist = length(eye_vector.xy);
    float eye_range = length(eye_vector);
    float3 posn = pa.WorldPosition.xyz;

    float interior_refraction_modifier = TESR_WaterSettings.w;
    float3 surface_normal = getWaveTexture(pa, flat_dist, TESR_WaveParams).xyz;
    surface_normal = getDisplacement(pa, BlendRadius.w, surface_normal);

    float refraction_coeff = 0.35 * ((saturate(flat_dist * 0.002) * (-4 + VarAmounts.w)) + 4);
    float4 reflection_pos = getReflectionSamplePosition(pa, surface_normal, refraction_coeff * interior_refraction_modifier);
    float4 refraction_pos = reflection_pos;
    refraction_pos.y = refraction_pos.w - reflection_pos.y;

    float4 ref_proj = refractionLookup(refraction_pos, TESR_RenderScale, TESR_ReciprocalResolution);
    float4 pix = linearize(tex2Dlod(RefractionMap, float4(ref_proj.xy / max(ref_proj.w, 1.0e-4f), 0.0f, 0.0f)));
    pix.rgb = lerp(pix.rgb, lin_shallow_color.rgb * 0.25, saturate(TESR_WaterVolume.z * 0.12));

    float4 planar_refl = linearize(tex2Dproj(ReflectionMap, reflection_pos));
    float4 int_refl_fallback = lin_fog_color * 0.20;
    float4 refl_c = getRTWaterReflection(pa, surface_normal, eye_direction, refraction_coeff * interior_refraction_modifier, planar_refl, int_refl_fallback);
    float3 int_light_dir = normalize(float3(0.25, 0.25, 1.0));
    float wave_slope = dot(surface_normal, int_light_dir);
    float3 int_wave_base = min(max(refl_c.rgb, max(lin_shallow_color.rgb * 0.14, lin_fog_color.rgb * 0.16)), 0.35);
    float wave_spec = pow(saturate(dot(surface_normal, normalize(eye_direction + int_light_dir))), 14.0);
    pix.rgb *= clamp(0.84 + (wave_slope - 0.88) * 2.0, 0.72, 1.25);
    pix.rgb += int_wave_base * (wave_spec * 0.18 + saturate(wave_slope - 0.94) * 1.1);
    pix = getFresnel(surface_normal, eye_direction, refl_c, TESR_WaveParams.w, pix);

    for (int k = 0; k < 12; k++) {
        pix = getPointLightSpecular(surface_normal, TESR_ShadowLightPosition[k], posn, eye_direction, TESR_LightColor[k].rgb * TESR_LightColor[k].w, pix);
        pix = getPointLightSpecular(surface_normal, TESR_LightPosition[k], posn, eye_direction, TESR_LightColor[12 + k].rgb * TESR_LightColor[12 + k].w, pix);
    }

    pix = delinearize(pix);

    float fog_strength = pow(1 - saturate((FogParam.x - eye_range) / FogParam.y), FresnelRI.y);

    pr.color_0.rgb = fog_strength * (FogColor.rgb - pix.rgb) + pix.rgb;
    pr.color_0.a = pa.LTEXCOORD_6.w;

    return pr;
};
