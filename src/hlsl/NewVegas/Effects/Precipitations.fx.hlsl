// Rain fullscreen shader for Oblivion Reloaded
#define RainLayers 15

float4x4 TESR_WorldViewProjectionTransform;
float4x4 TESR_ShadowCameraToLightTransformOrtho;
float4 TESR_ReciprocalResolution;
float4 TESR_GameTime;
float4 TESR_RainData; // x:rain amount, set by weather (0 to 1), y: vertical scale, z: speed of rainfall w: opacity
float4 TESR_RainAspect; // x:refraction amount, y: base color, w: UNOFFICIAL SkipHiddenLayers (1: on)
float4 TESR_FogColor;
float4 TESR_SunDirection;
float4 TESR_SunColor;

sampler2D TESR_SourceBuffer : register(s0) = sampler_state { ADDRESSU = CLAMP; ADDRESSV = CLAMP; MAGFILTER = LINEAR; MINFILTER = LINEAR; MIPFILTER = LINEAR; };
sampler2D TESR_RenderedBuffer : register(s1) = sampler_state { ADDRESSU = CLAMP; ADDRESSV = CLAMP; MAGFILTER = LINEAR; MINFILTER = LINEAR; MIPFILTER = LINEAR; };
sampler2D TESR_DepthBuffer : register(s2) = sampler_state { ADDRESSU = CLAMP; ADDRESSV = CLAMP; MAGFILTER = LINEAR; MINFILTER = LINEAR; MIPFILTER = LINEAR; };
sampler2D TESR_OrthoMapBuffer : register(s3) = sampler_state { ADDRESSU = CLAMP; ADDRESSV = CLAMP; MAGFILTER = LINEAR; MINFILTER = LINEAR; MIPFILTER = LINEAR; };
sampler2D TESR_BloomBuffer : register(s4) = sampler_state { ADDRESSU = CLAMP; ADDRESSV = CLAMP; MAGFILTER = LINEAR; MINFILTER = LINEAR; MIPFILTER = LINEAR; };

static const float PI = 3.14159265;
static const float timetick = TESR_GameTime.z;
static const float hscale = 0.004f * TESR_RainData.y; // low values stretch the volume vertically
static const float3x3 p = float3x3(30.323122,30.323122,30.323122,30.323122,30.323122,30.323122,30.323122,30.323122,30.323122);
static const float DEPTH = 100; // distance step between each layer
static const float SPEED = TESR_RainData.z; // speed multiplier for falling animation 

struct VSOUT
{
	float4 vertPos : POSITION;
	float2 UVCoord : TEXCOORD0;
};

struct VSIN
{
	float4 vertPos : POSITION0;
	float2 UVCoord : TEXCOORD0;
};

VSOUT FrameVS(VSIN IN)
{
	VSOUT OUT = (VSOUT)0.0f;
	OUT.vertPos = IN.vertPos;
	OUT.UVCoord = IN.UVCoord;
	return OUT;
}

#include "Includes/Depth.hlsl"
#include "Includes/Helpers.hlsl"

// convert world position to a coordinate on a cylinder around the player
float2 cylindrical(float3 world)
{
	float u = -atan2(world.y, world.x) / PI; 
	float v = world.z / length(world.xy);
	return float2(compress(u), hscale * v);
}

// checks wether a point is underneath something occluding
float GetOrtho(float4 OrthoPos) {	
	OrthoPos.xyz /= OrthoPos.w;
    float outofbounds = (OrthoPos.x < -1.0f || OrthoPos.x > 1.0f ||
        OrthoPos.y < -1.0f || OrthoPos.y > 1.0f ||
        OrthoPos.z <  0.0f || OrthoPos.z > 1.0f);
 
    OrthoPos.x = OrthoPos.x *  0.5f + 0.5f;
    OrthoPos.y = OrthoPos.y * -0.5f + 0.5f;
	// UNOFFICIAL 2026-10-17: level 0 explicitly (the ortho map has only that level), so the read may sit in Rain()'s per-layer branch.
	float Ortho = tex2Dlod(TESR_OrthoMapBuffer, float4(OrthoPos.xy, 0, 0)).r;
	return (Ortho > OrthoPos.z - 0.0001) * (1 - outofbounds); 
}

float4 Rain( VSOUT IN ) : COLOR0
{
	float4 color = linearize(tex2D(TESR_SourceBuffer, IN.UVCoord));
	int iterations = RainLayers;

	// calculating the ray along which the  volumetric rain will be calculated
	
    float3 rayStart = toWorld(IN.UVCoord);
    float3 rayEnd = rayStart * DEPTH * iterations;
    float4 orthoStart = mul(float4(rayStart.xyz, 1.0f), TESR_ShadowCameraToLightTransformOrtho);
    float4 orthoEnd = mul(float4(rayEnd.xyz, 1.0f), TESR_ShadowCameraToLightTransformOrtho);
    float4 step = (orthoEnd - orthoStart) / iterations;
	
	// each iteration adds a cylindrical layer of drops
    float depth = readDepth(IN.UVCoord);
	float2 uv = cylindrical(rayStart.xyz); // converts world coordinates to cylinder coordinates around the player

	float totalRain = 0.0f;

	[unroll]
	for (int i = 1; i < iterations; i++){
		// UNOFFICIAL 2026-10-17 SkipHiddenLayers (TESR_RainAspect.w): a layer behind the pixel adds exactly 0 (the drop is multiplied
		// by (depth > DEPTH * i) below), so its work is skipped. Off: every layer is worked out as before.
		[branch] if (depth > DEPTH * i || TESR_RainAspect.w < 0.5f) {
		float2 noiseSurfacePosition = uv * (1.0f + i * DEPTH); // scale cylinder coordinates with iterations
		noiseSurfacePosition += float2(noiseSurfacePosition.y * (fmod(i * 107.238917f, 1.0f) - 0.5f), SPEED * timetick); // animate y offset, not sure what x does?

		// creating the noise with magic
		float3 m = float3(floor(noiseSurfacePosition), i); // places the drops at the same distance from the camera?
		float3 mp = m/max(frac(mul(p, m)), 1e-4); // bayer matrix? grid of grey values stretch depending on the world positions
		// UNOFFICIAL 2026-10-16: every row of p is the same, so mul(p, m) = 30.32 x (m.x + m.y + m.z) and frac() is exactly 0 in the
		// cells where that sum is 0 (reachable: the x offset above can go negative): a divide by 0 (inf/NaN drops). Guarded.
		float3 rainNoise = frac(mp); //r.x is a random generated grid of different darknesses

        // determin drop shape
		float2 shape = abs(fmod(noiseSurfacePosition, 1.0f) + rainNoise.xy - 1.0f);
		shape += 0.01f * abs(2.0f * frac(10.0f * noiseSurfacePosition.yx) - 1.0f); // shape is a horizontal gradient on each square 
		float dropGradient = 0.6f * max(shape.x - shape.y, shape.x + shape.y) + max(shape.x, shape.y) - 0.01f; // creates a circular gradient on each square of the noise grid to focus the drop
		float edge = 0.005f + 0.05f * min(1.0f * i, 4.0f * TESR_RainData.x); // can't be 0 or smoothstep will fail. the smaller this value, the smaller the drops

		// add new drop influence to the fragment, by extracting the brightest spots in the gradients grid using the edge parameter
		float drop = smoothstep(edge, -edge, dropGradient) * (rainNoise.x / (1.0f + 0.2f * i)); // fade opacity with each iteration
		drop *= GetOrtho(orthoStart + step * i) * (depth > DEPTH * i); // depth and ortho check for rain
		totalRain += drop;
		}
	}

	// a rain tint color that scales with the sun direction
	float4 sunColor = linearize(TESR_SunColor);
	float4 rainColor = lerp(float(0.5).xxxx, sunColor * 2, pow(shades(normalize(rayStart.xyz), TESR_SunDirection.xyz), 2));

	// sample the bloom buffer and the source buffer with refracted UV to shade the rain with
	float2 refractedUV = IN.UVCoord + float2(totalRain * TESR_RainAspect.x, -totalRain * TESR_RainAspect.x);
	float4 refractedColor = linearize(tex2D(TESR_SourceBuffer, refractedUV));
	refractedColor += tex2D(TESR_BloomBuffer, refractedUV);

	return delinearize(lerp(color, refractedColor + rainColor * TESR_RainAspect.y * 0.02, totalRain* TESR_RainData.w));
}








technique
{

	
	

	pass
	{
		VertexShader = compile vs_3_0 FrameVS();
		PixelShader = compile ps_3_0 Rain();
	}
}

// =====================================================================================================================
// UNOFFICIAL 2026-12-20: World-Space Volumetric Rain ([Shaders.Precipitations.Main] WorldSpace, technique 1).
// D3D9 ps_3_0 fallback matching Compute/PrecipitationsWorld.frag (the NVR DXVK Vulkan pass runs full dual-tier + splashes).
// Technique 0 above is untouched.
// =====================================================================================================================
float4 TESR_RainWorldData;     // x density, y speed, z opacity, w dropSize
float4 TESR_RainWorldAspect;   // x streakLength, y maxDistance, z refraction, w splashes
float4 TESR_RainWorldWind;     // x windKx, y windKy, z timeWrapped, w worldWind
float4 TESR_RainWorldOrigin1;  // xyz Tier-1 sheared wrapped origin, w waterHeight
float4 TESR_RainWorldOrigin2;  // xyz Tier-2 sheared wrapped origin, w sunAmount
float4 TESR_RainFlashPos;      // xyz camera-relative flashlight pos, w reach
float4 TESR_RainFlashDir;      // xyz flashlight axis, w cosOuter
float4 TESR_RainFlashColor;    // rgb linear flashlight color, w cosInner
float4 TESR_SunAmbient;

static const float3 RW_CELL = float3(32.0f, 32.0f, 96.0f);
static const int    RW_STEPS = 22;

float3 RW_Hash(float3 cell) {
	cell -= floor(cell * (1.0f / 256.0f)) * 256.0f;
	float3 q = frac(cell * float3(0.1031f, 0.1030f, 0.0973f));
	q += dot(q, q.yxz + 33.33f);
	return frac((q.xxy + q.yxx) * q.zyx);
}

float RW_Exposed(float3 camRelPos) {
	float4 q = mul(float4(camRelPos, 1.0f), TESR_ShadowCameraToLightTransformOrtho);
	q.xyz /= max(q.w, 1e-6f);
	if (any(abs(q.xy) > 1.0f) || q.z < 0.0f || q.z > 1.0f) return 1.0f;
	float2 ouv = q.xy * float2(0.5f, -0.5f) + 0.5f;
	return step(q.z - 0.00015f, tex2Dlod(TESR_OrthoMapBuffer, float4(ouv, 0, 0)).r);
}

float4 RainWorld(VSOUT IN) : COLOR0 {
	float4 src = tex2D(TESR_SourceBuffer, IN.UVCoord);
	float intensity = saturate(TESR_RainData.x);
	float3 rayRaw = toWorld(IN.UVCoord);
	float3 rayDir = normalize(rayRaw);
	float rayPx = max(length(ddx(rayDir)), length(ddy(rayDir)));
	if (intensity <= 0.001f || TESR_RainWorldData.z <= 0.001f) return src;

	float3 camRight   = normalize(float3(TESR_ViewTransform[0][0], TESR_ViewTransform[1][0], TESR_ViewTransform[2][0]));
	float3 camUp      = normalize(float3(TESR_ViewTransform[0][1], TESR_ViewTransform[1][1], TESR_ViewTransform[2][1]));
	float3 camForward = normalize(float3(TESR_ViewTransform[0][2], TESR_ViewTransform[1][2], TESR_ViewTransform[2][2]));
	float rayFwd = max(dot(rayDir, camForward), 1e-4f);
	float sceneDepth = readDepth(IN.UVCoord);
	float sceneTravel = (sceneDepth >= farZ * 0.998f) ? 1e6f : (sceneDepth / rayFwd);

	float maxDist = min(min(TESR_RainWorldAspect.y, 900.0f), sceneTravel);
	float2 windK = TESR_RainWorldWind.xy;
	float3 streakDir = normalize(float3(windK.x, windK.y, -1.0f));
	float da = dot(rayDir, streakDir);
	float invDenom = 1.0f / max(1.0f - da * da, 1e-4f);

	float3 raySheared = float3(rayDir.x + windK.x * rayDir.z, rayDir.y + windK.y * rayDir.z, rayDir.z);
	float3 stepSign = float3(raySheared.x >= 0.0f ? 1.0f : -1.0f, raySheared.y >= 0.0f ? 1.0f : -1.0f, raySheared.z >= 0.0f ? 1.0f : -1.0f);
	float3 safeAbs = max(abs(raySheared), 1e-6f);
	float3 invRay = stepSign / safeAbs;

	float entry = 28.0f;
	float3 origin1 = TESR_RainWorldOrigin1.xyz;
	float3 cell = floor((origin1 + raySheared * entry) / RW_CELL);
	float3 nextCross = ((cell + step(0.0f, raySheared)) * RW_CELL - origin1) * invRay;
	float3 crossStep = RW_CELL / safeAbs;

	float baseRad = 0.12f * TESR_RainWorldData.w;
	float baseHalfLen = clamp(13.5f * TESR_RainWorldAspect.x, 4.0f, 22.0f);
	float spawnProb = saturate(0.84f * intensity * TESR_RainWorldData.x);

	float accumAlpha = 0.0f;
	float2 accumRefract = 0.0f;
	float accumFlash = 0.0f;

	[loop]
	for (int iter = 0; iter < RW_STEPS; ++iter) {
		if (entry >= maxDist || accumAlpha > 0.85f) break;
		float exitT = min(nextCross.x, min(nextCross.y, nextCross.z));
		float3 h1 = RW_Hash(cell);
		[branch] if (h1.z < spawnProb) {
			float3 cS = (cell + float3(0.14f + 0.72f * h1.x, 0.14f + 0.72f * h1.y, 0.25f + 0.50f * h1.z)) * RW_CELL - origin1;
			float3 relW = float3(cS.x - windK.x * cS.z, cS.y - windK.y * cS.z, cS.z);
			float dp = dot(rayDir, relW);
			float ap = dot(streakDir, relW);
			float uSeg = clamp((dp * da - ap) * invDenom, -baseHalfLen, baseHalfLen);
			float t = dp + uSeg * da;
			float3 hitRay = rayDir * t;
			float3 diff = hitRay - (relW + streakDir * uSeg);
			float distSq = dot(diff, diff);
			float rRender = max(baseRad, t * rayPx * 0.78f);
			[branch] if (t >= 28.0f && t < maxDist && distSq < rRender * rRender) {
				float expSky = RW_Exposed(hitRay);
				float aa = pow(saturate(baseRad / rRender), 0.78f);
				float radial = 1.0f - smoothstep(0.0f, rRender, sqrt(distSq));
				float v = (uSeg / max(baseHalfLen, 1e-3f)) * 0.5f + 0.5f;
				float axial = smoothstep(0.0f, 0.58f, v) * (1.0f - smoothstep(0.84f, 1.0f, v));
				float fade = smoothstep(28.0f, 92.0f, t) * (1.0f - smoothstep(maxDist * 0.60f, maxDist, t)) * smoothstep(0.0f, 14.0f, sceneTravel - t);
				float a = saturate(radial * radial * axial * aa * expSky * fade * 0.56f);
				float w = (1.0f - accumAlpha) * a;
				accumAlpha += w;
				accumRefract += float2(dot(diff, camRight), -dot(diff, camUp)) / max(rRender, 1e-3f) * w;
				if (TESR_RainFlashPos.w > 0.0f) {
					float3 toP = hitRay - TESR_RainFlashPos.xyz;
					float d = length(toP);
					float nd = dot(toP / max(d, 1.0f), TESR_RainFlashDir.xyz);
					float cone = smoothstep(TESR_RainFlashDir.w, max(TESR_RainFlashColor.w, TESR_RainFlashDir.w + 0.01f), nd);
					float rN = saturate(1.0f - (d / TESR_RainFlashPos.w) * (d / TESR_RainFlashPos.w));
					accumFlash += w * cone * rN * rN / (1.0f + 0.000012f * d * d);
				}
			}
		}
		float3 adv = step(nextCross, exitT.xxx + 1e-4f);
		cell += stepSign * adv;
		nextCross += crossStep * adv;
		entry = exitT;
	}

	float flashFac = accumFlash / max(accumAlpha, 1e-3f);
	float totalRain = saturate(accumAlpha * TESR_RainWorldData.z * smoothstep(0.0f, 0.16f, intensity) * (1.0f + flashFac * 1.15f));
	if (totalRain <= 0.001f) return src;

	float dayFac = saturate(TESR_RainWorldOrigin2.w);
	float3 sceneLin = linearize(src.rgb);
	float2 maxRectUV = max(TESR_RenderScale.xy - 0.001f, 0.001f);
	float2 refrUV = clamp(IN.UVCoord + clamp(accumRefract * (0.0095f * TESR_RainWorldAspect.z), -0.016f, 0.016f), 0.001f, maxRectUV);
	float3 refrLin = linearize(tex2D(TESR_SourceBuffer, refrUV).rgb);
	float3 bloomLin = tex2D(TESR_BloomBuffer, refrUV).rgb;
	float3 sunLin = linearize(TESR_SunColor.rgb);
	float3 ambLin = linearize(TESR_SunAmbient.rgb);
	float3 fogLin = linearize(TESR_FogColor.rgb);
	float cosSun = saturate(dot(rayDir, normalize(TESR_SunDirection.xyz + 1e-6f)));
	float phase = 0.22f + 1.45f * pow(cosSun, 5.0f);
	float sunW = lerp(0.06f, 0.34f, smoothstep(0.05f, 0.35f, dayFac));
	float3 envLight = (ambLin * 0.42f + fogLin * 0.28f + sunLin * (sunW * phase)) * lerp(float3(0.72f, 0.80f, 0.94f), float3(0.90f, 0.94f, 1.0f), dayFac) * lerp(0.22f, 0.78f, dayFac);
	float3 flashLit = TESR_RainFlashColor.rgb * flashFac * 2.15f;
	float3 rainCol = (refrLin * 0.96f + bloomLin * (0.65f + 0.75f * TESR_RainWorldAspect.z)) * 0.82f + envLight * 0.65f + flashLit;
	return float4(delinearize(max(lerp(sceneLin, rainCol, totalRain), 0.0f)), src.a);
}

technique RainWorldSpace
{
	pass
	{
		VertexShader = compile vs_3_0 FrameVS();
		PixelShader = compile ps_3_0 RainWorld();
	}
}