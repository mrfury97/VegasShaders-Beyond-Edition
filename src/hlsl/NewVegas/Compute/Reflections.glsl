// Reflections as Vulkan passes (needs NVR DXVK): what every pass of Effects/Reflections.fx.hlsl shares, line for line
// (effects/Reflections.cpp ExtRender). Each technique is its own .frag (ReflectionsTrace, ...Temporal, ...Blur, ...Composite,
// ...Capture, ...Filter, ...Material) including this file; all of them declare the same bindings, and a pass's C++ binds a
// placeholder to any texture it does not read (a pass never has its own target bound as an input).
// The matrices arrive as the D3D9 effect uploads them (ID3DXEffect::SetMatrix: the logical matrix), so HLSL M[i][j] is the
// same element here, mul(v, M) is M * v and mul((float3x3)M, v) is v * mat3(M).
// The compile-time switches of the .fx (REFL_MATERIAL_ON, REFL_ADD_ON, REFL_SPECOCC_ON) are cb.flags here, set from the same
// startup values the effect was compiled with; with a switch off, its code is skipped exactly as the preprocessor drops it.
// (Each .frag starts with #version 450 and GL_GOOGLE_include_directive before including this file.)
#include "Common.glsl"

layout(set = 1, binding = 0) uniform texture2D t_rendered;     // TESR_RenderedBuffer (LINEAR)
layout(set = 1, binding = 1) uniform texture2D t_depth;        // TESR_DepthBuffer (POINT)
layout(set = 1, binding = 2) uniform texture2D t_normals;      // TESR_NormalsBuffer (POINT)
layout(set = 1, binding = 3) uniform texture2D t_viewmodel;    // TESR_DepthBufferViewModel (POINT)
layout(set = 1, binding = 4) uniform texture2D t_trace;        // TESR_ReflectionsTrace (POINT)
layout(set = 1, binding = 5) uniform texture2D t_buffer;       // TESR_ReflectionsBuffer (POINT)
layout(set = 1, binding = 6) uniform texture2D t_temp;         // TESR_ReflectionsTemp (POINT)
layout(set = 1, binding = 7) uniform texture2D t_history;      // TESR_ReflectionsHistory (POINT)
layout(set = 1, binding = 8) uniform textureCube t_capture;    // TESR_ReflectionsCapture (POINT)
layout(set = 1, binding = 9) uniform textureCube t_captureNew; // TESR_ReflectionsCaptureNew (LINEAR)
layout(set = 1, binding = 10) uniform textureCube t_env;       // TESR_ReflectionsEnv (LINEAR, MIPFILTER LINEAR)
layout(set = 1, binding = 11) uniform texture2D t_ortho;       // TESR_OrthoMapBuffer (POINT)
layout(set = 1, binding = 12) uniform texture2D t_gridLight;   // TESR_ReflectionsGridLight (LINEAR)
layout(set = 1, binding = 13) uniform texture2D t_gridColor;   // TESR_ReflectionsGridColor (LINEAR)
layout(set = 1, binding = 14) uniform texture2D t_skyVis;      // NVR_ReflectionsSkyVis (LINEAR)
layout(set = 1, binding = 15) uniform texture2D t_material;    // NVR_ReflectionsMaterial (POINT)
layout(set = 1, binding = 23) uniform texture2D t_glass;       // UNOFFICIAL 2026-10-29 TESR_GlassMask (core/GlassMask.h; a placeholder when off)
layout(set = 1, binding = 24) uniform texture2D t_matbuf;      // UNOFFICIAL 2026-10-30 TESR_MaterialBuffer (core/CapturedNormals.h; a placeholder when off)
layout(set = 1, binding = 25) uniform texture2D t_cloudSky;    // UNOFFICIAL 2026-10-30 TESR_CloudSkyProbe (VolumetricClouds RenderSkyProbe; a placeholder when off)
// (binding 26: the RT passes' Rt.Bounce, declared by them)
layout(set = 1, binding = 27) uniform texture2D t_weaponMask;  // UNOFFICIAL 2026-11-09 TESR_WeaponMask (core/WeaponMask.h): red 1 on the first-person weapon's own pixels; a placeholder unless weapon.x is 2
layout(set = 1, binding = 28) uniform texture2D t_film;        // UNOFFICIAL 2026-11-20 DeferredWetness's film (core/DeferredWetness.h FilmTexture: r round(8 murk)
                                                               // + 0.99 gloss, g roughness: never 0 where the wetness was worked out); a placeholder unless film.x is 1
layout(set = 1, binding = 29) uniform texture2D t_smoothNormals; // UNOFFICIAL 2026-11-20 TESR_NormalsBuffer itself while t_normals holds the normal-mapped normals
                                                               // (film.z 1: SmoothViewNormal); a placeholder otherwise
layout(set = 1, binding = 30) uniform texture2D t_gbAlbedo;    // UNOFFICIAL 2026-11-20 UnifiedReflections: G-buffer v2's COLOR1 (TESR_AlbedoBuffer: rgb the linear base
                                                               // colour, a 0 unwritten); a placeholder unless gbuffer.x is 1 (COLOR2 is t_matbuf, bound for it then)
layout(set = 1, binding = 31) uniform texture2D t_gbNormals;   // UNOFFICIAL 2026-11-20 UnifiedReflections: COLOR3 (TESR_CapturedNormalsBuffer: b the camera distance, a > 0.99
                                                               // written), for GBufferRecordAt; a placeholder unless gbuffer.x is 1

layout(set = 2, binding = 0, std140) uniform Constants {
    mat4 projectionTransform;   // TESR_ProjectionTransform
    mat4 viewTransform;         // TESR_ViewTransform
    mat4 shadowOrtho;           // TESR_ShadowCameraToLightTransformOrtho
    mat4 reproject;             // TESR_ReflectionsReproject
    vec4 reciprocalResolution;  // TESR_ReciprocalResolution
    vec4 skyColor;              // TESR_SkyColor
    vec4 horizonColor;          // TESR_HorizonColor
    vec4 waterSettings;         // TESR_WaterSettings
    vec4 data;                  // TESR_ReflectionsData
    vec4 data2;                 // TESR_ReflectionsData2
    vec4 data3;                 // TESR_ReflectionsData3
    vec4 data4;                 // TESR_ReflectionsData4
    vec4 layoutData;            // TESR_ReflectionsLayout
    vec4 cube2;                 // TESR_ReflectionsCube2
    vec4 grid;                  // TESR_ReflectionsGrid
    vec4 grid2;                 // TESR_ReflectionsGrid2 (w: CubeStrength, 2026-11-27 cube-visible)
    vec4 grid3;                 // TESR_ReflectionsGrid3
    vec4 material;              // TESR_ReflectionsMaterial
    vec4 depthConstants;        // TESR_DepthConstants
    vec4 cameraData;            // TESR_CameraData
    vec4 cameraPosition;        // TESR_CameraPosition
    vec4 sky;                   // NVR_ReflectionsSky (UNOFFICIAL 2026-10-31: z 1 = RT water this frame, w the water's roughness)
    vec4 flags;                 // x REFL_MATERIAL_ON, y REFL_ADD_ON, z REFL_SPECOCC_ON, w 1 = the material buffer is bound on stage 15
    vec4 material2;             // UNOFFICIAL 2026-10-30 x 1: TESR_MaterialBuffer's roughness for the floor guess (MaterialBufferRoughness),
                                // y 1: the cloud sky probe over the sky gradient (CloudSky), 2 (2026-10-31): t_cloudSky is the sky
                                // panorama (SkyPanorama, ReflectionsSkyPano.frag) instead, z the clouds' brightness (TESR_CloudsLayout.w)
    vec4 weapon;                // UNOFFICIAL 2026-10-30 RT weapon reflections ([Shaders.Reflections.RT] Weapon): x 1 on (RT traced this frame),
                                // y tan(world FOV / 2) / tan(1st-person FOV / 2), z the strength, w the roughness without material data
    vec4 renderScale;           // UNOFFICIAL 2026-11-03 TESR_RenderScale (Includes/RenderRect.hlsl): xy this frame's RenderScale rect, zw 1 / xy;
                                // (1, 1, 1, 1) in a native frame. Only the RT passes (RayGen, Resolve, SkyPano) run in rect frames.
    vec4 flashPos;              // UNOFFICIAL 2026-11-07 (perf-reflfix2) KeepFlashlight: the flashlight (FlashlightDeferred::LightParams) for the
    vec4 flashDir;              // composite: pos xyz camera-relative, w its reach (0: off this frame); dir xyz its axis, w cos of the cone's
    vec4 flashColor;            // edge; color rgb its light (the composite's linear space), w cos of the full-strength edge; look x Falloff
    vec4 flashLook;             // ([Shaders.Flashlight.Deferred]), y the cap on its highlight (linear)
    vec4 mirrorLamp;            // UNOFFICIAL 2026-11-08 (perf-reflfix3) MirrorLampHighlight (ReflLampHighlight.glsl): x 1 - MirrorLampHighlight (0: off),
    vec4 sunDirection;          // y the ring's radius (full-resolution pixels), z 1 = the sun is up (its glint kept); sunDirection xyz toward the sun (world)
    vec4 puddle;                // 2026-11-08 Puddles (src/effects/Puddles): TESR_PuddleData: x water level, y Coverage, z 1 / Size,
                                // w Quality (0: off, or ReflectionPuddles off)
    vec4 puddle2;               // x slope start, y slope full, z the water's roughness, w edge softness
    vec4 film;                  // UNOFFICIAL 2026-11-20 deferred wetness step 3 (docs/DESIGN.md "Deferred wetness design"): x 1 = t_film holds this frame's
                                // film (the wetness the surfaces were drawn with: the floors' wet look comes from it, not from the rain guess and
                                // the puddle field below), y its strength (RainWetness outdoors, 0 indoors), z 1 = t_normals holds the
                                // normal-mapped shading normals (DeferredBumpedNormals / DeferredReflections: specular anti-aliasing),
                                // w 1 / MaxRainWetness (Wetness Effects': the film's gloss of open ground in full rain counts 1)
    vec4 gbuffer;               // UNOFFICIAL 2026-11-20 UnifiedReflections (docs/DESIGN.md "Unified reflections design" step 1): x 1 = the surfaces' material is the
                                // G-buffer's (t_matbuf = COLOR2, t_gbAlbedo, t_gbNormals) and MaterialAware's copy was not made this frame; y, z the
                                // distance match's share and units (TESR_CapturedNormalsData y, z: core/FdIndirectShaders.h kShadingNormalsPS's)
    vec4 film2;                 // UNOFFICIAL 2026-11-21 damp ground to the cube: x 1 = on ([Shaders.Reflections.Main] DampTrace false),
                                // y the standing water's roughness in the film ([Shaders.Puddles.Main] Roughness; 0.05 without Puddles),
                                // z open flat ground's damp roughness now (0 = not known: no Puddles),
                                // w (2026-11-26) [Shaders.Puddles.Main] Mirror, 0-1 (0: off, or Puddles off): mirror puddles (PuddleMirror)
    vec4 wetFx;                 // 2026-11-19 WetnessEffects consolidation: x 1 = active (+2 = SkylightingMode 1), y rainWetness, z puddleWetness, w MinRainWetness
    vec4 wetFx2;                // x MaxPuddleWetness, y PuddleMaxAngle, z t_albedo valid (Composite), w t_capNormals GBufferV2 valid (Composite)
    vec4 skySh[9];              // TESR_SkyIrradianceObjects[0..8] (SkylightingMode 0 WetSkyReflection)
    vec4 skyLowColor;           // TESR_SkyLowColor (SkylightingMode 1 WetSkyReflection)
    vec4 sunPosition;           // TESR_SunPosition
    vec4 skyData;               // TESR_SkyData
    vec4 sunAmount;             // TESR_SunAmount
    vec4 sunDiskColor;          // TESR_SunDiskColor
    vec4 sunsetColor;           // TESR_SunsetColor
    vec4 refl2;                 // UNOFFICIAL 2026-11-30 unified reflections step 2: x BumpStrength, y WetWalls, z ProbeStrength * reflectivity, w TraceAllSurfaces
    vec4 worldCubeDelta;        // xyz = camNow - worldCubeFace[face].pos, w = WorldCubeReady()
    vec4 captureDelta;          // xyz = camNow - cubeCaptureFacePos[face], w = CaptureDepth ready
    vec4 depthJitter;           // UNOFFICIAL 2026-12-08 TemporalBackbone::DepthJitter() (xy) in screen-rect UV space; z continuous ripple time (sec), w RainState::Rain() (0..1)
    vec4 puddleTrace;           // UNOFFICIAL 2026-12-19 Puddles traced reflections & bounce light: x TracedReflections, y TracedBounce, z BounceRadius, w Ripples
} cb;

layout(push_constant) uniform Push {
    vec4 cube;                  // 0: TESR_ReflectionsCube (set per draw: the face, its size, the mip level, reset)
    uint linearIndex;           // 16: LINEAR, CLAMP
    uint pointIndex;            // 20: POINT, CLAMP
    uint mipIndex;              // 24: LINEAR, CLAMP, linear between mips (TESR_ReflectionsEnv)
    uint pass;                  // 28: Blur: 0 X (reads Temp), 1 Y (reads Trace); Composite: 1 = TESR_ReflectionsEnv is bound (DebugView 3)
} pc;

#ifdef REFL_COMPUTE
layout(set = 1, binding = 35, rgba16f) uniform image2D i_scene;
ivec2 g_compPx = ivec2(0);
#else
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o_color;
#endif

#define LINEAR_S NVR_SAMPLER(pc.linearIndex)
#define POINT_S NVR_SAMPLER(pc.pointIndex)
#define MIP_S NVR_SAMPLER(pc.mipIndex)

#define MaterialOn (cb.flags.x > 0.5)
#define AddOn (cb.flags.y > 0.5)
#define SpecOccOn (cb.flags.z > 0.5)

#define DryReflect cb.data.x
#define Wetness cb.data.y
#define DryRoughness cb.data.z
#define WetRoughness cb.data.w
#define RayLength cb.data2.x
#define Steps cb.data2.y
#define ThicknessScale cb.data2.z
#define NoiseFrame cb.data2.w
#define HistoryWeight cb.data3.x
#define BlurRadius cb.data3.y
#define DebugView cb.data3.z
#define SkyFallback cb.data3.w
#define DrawDistance cb.data4.x
#define RoofMaskOn cb.data4.y
#define LowTexel cb.layoutData.xy
#define MaterialRoughnessScale (cb.layoutData.w > 0.0 ? cb.layoutData.w : 1.0)
#define GlassRoughness (cb.gbuffer.w > 0.0 ? cb.gbuffer.w : 0.03)
#define CubeFace pc.cube.x
#define CubeSize pc.cube.y
#define CubeMip pc.cube.z
#define CubeReset pc.cube.w
#define CaptureBlend cb.cube2.x
#define CubeFade cb.cube2.y
#define CubeLastMip cb.cube2.z
#define CubeOn cb.cube2.w
#define GridOn cb.grid2.x
// UNOFFICIAL 2026-11-27 cube-visible: [Shaders.Reflections.Main] CubeStrength (0-2): how much the surroundings cube shows wherever it
// is read (EnvAlong): its share min(k, 1); above 1 its blur on smooth surfaces cut by k (CubeLod). Reflections.fx.hlsl's twin.
#define CubeStrength cb.grid2.w
#define BumpStrength cb.refl2.x
#define WetWalls cb.refl2.y
#define ProbeStrength cb.refl2.z
#define TraceAllSurfaces (cb.refl2.w > 0.5)
#define PuddleTracedRefl cb.puddleTrace.x
#define PuddleTracedBounce cb.puddleTrace.y
#define PuddleBounceRadius cb.puddleTrace.z
#define PuddleRipplesAmt cb.puddleTrace.w
#define PuddleTime cb.depthJitter.z
#define PuddleRainNow cb.depthJitter.w
const int RefineSteps = 5;
const float BrightestReflection = 16.0;   // linear: a lamp's core reflected in one texel cannot flash the whole puddle

// Includes/Depth.hlsl
#define nearZ cb.cameraData.x
#define farZ cb.cameraData.y

float readDepthLod(vec2 coord) { return textureLod(sampler2D(t_depth, POINT_S), coord, 0.0).x * farZ; }

// UNOFFICIAL 2026-11-03 RT reflections at RenderScale < 1 (docs/next/RT-RENDERSCALE.md): Includes/RenderRect.hlsl's rules, as the .fx
// follows them. In a rect frame the frame is the top-left renderScale.xy part of every screen-shaped texture: uv (texture coordinates)
// runs 0..renderScale.xy, the projection maths wants the screen point it shows (rectToScreen), and a projected point is read back at
// screenToRect of it. In a native frame renderScale is 1 and every function here changes nothing.
vec2 rectToScreen(vec2 uv) { return uv * cb.renderScale.zw; }
vec2 screenToRect(vec2 s01) { return s01 * cb.renderScale.xy; }
vec2 clampToRect(vec2 ruv, vec2 texel) {
    return clamp(ruv, 0.5 * texel, max(cb.renderScale.xy - 0.5 * texel, 0.5 * texel));
}

vec3 toWorld(vec2 tex) {
    tex = rectToScreen(tex) + cb.depthJitter.xy;   // (2026-11-03, as Includes/Depth.hlsl; + depthJitter for RenderScale < 1 unjittered ray)
    vec3 v = vec3(cb.viewTransform[0][2], cb.viewTransform[1][2], cb.viewTransform[2][2]);
    v += (1.0 / cb.projectionTransform[0][0] * (2.0 * tex.x - 1.0)) * vec3(cb.viewTransform[0][0], cb.viewTransform[1][0], cb.viewTransform[2][0]);
    v += (-1.0 / cb.projectionTransform[1][1] * (2.0 * tex.y - 1.0)) * vec3(cb.viewTransform[0][1], cb.viewTransform[1][1], cb.viewTransform[2][1]);
    return v;
}

// (smoothstep: every call in this effect has edge0 < edge1, where GLSL's is HLSL's formula.)
// HLSL fmod: x - y * trunc(x / y)
float fmodHlsl(float x, float y) { return x - y * trunc(x / y); }

// Interleaved gradient noise (Jimenez 2014) in [0, 1), moved on every frame.
float GradientNoise(vec2 pixel) {
    pixel += NoiseFrame * 5.588238;
    return fract(52.9829189 * fract(dot(pixel, vec2(0.06711056, 0.00583715))));
}

// View-space position of a screen point at a linear depth (NVR's projection has no off-centre terms).
vec3 ViewPosition(vec2 uv, float depth) {
    uv = rectToScreen(uv) + cb.depthJitter.xy;   // (2026-11-03: uv is a texture coordinate; + depthJitter matches unjittered frustum)
    return vec3((uv.x * 2.0 - 1.0) / cb.projectionTransform[0][0], (1.0 - uv.y * 2.0) / cb.projectionTransform[1][1], 1.0) * depth;
}

vec2 ToScreen(vec3 view) {
    // (2026-11-03: a texture coordinate, as in the .fx: the rect's in a rect frame; - depthJitter back into jittered depth buffer space)
    return screenToRect(vec2(view.x * cb.projectionTransform[0][0] / view.z * 0.5 + 0.5, 0.5 - view.y * cb.projectionTransform[1][1] / view.z * 0.5) - cb.depthJitter.xy);
}

bool IsWeapon(vec2 uv) {
    // The weapon's depth buffer is empty where there is no weapon: 1, or 0 with reversed depth (matching CombineDepth > 0.0).
    float viewmodelDepth = textureLod(sampler2D(t_viewmodel, POINT_S), uv, 0.0).x;
    return cb.depthConstants.z == 0.0 ? viewmodelDepth < 0.99999 : viewmodelDepth > 0.0;
}

// UNOFFICIAL 2026-10-30 RT weapon reflections: the first-person weapon's pixels reflect too (only while RT traces this frame).
#define WeaponOn (cb.weapon.x > 0.5)
// UNOFFICIAL 2026-11-09 WeaponMask: weapon.x 2 = TESR_WeaponMask holds the weapon's own pixels (core/WeaponMask.h).
#define WeaponMasked (cb.weapon.x > 1.5)
// Any pixel of the first-person model while the weapon rays run: its depth is in the first-person FOV (SurfacePosition), it moves with the camera.
bool ViewModelAt(vec2 uv) { return WeaponOn && IsWeapon(uv); }
// The pixels that reflect as the weapon: the whole first-person model (hands, arms and gun: as before), or with the mask the weapon's own only.
bool WeaponAt(vec2 uv) {
    if (!ViewModelAt(uv)) return false;
    if (WeaponMasked) return textureLod(sampler2D(t_weaponMask, POINT_S), uv, 0.0).r > 0.5;
    if (cb.material2.x >= 3.5) { // VmGBufferOn
        vec4 written = textureLod(sampler2D(t_matbuf, POINT_S), uv, 0.0);
        if (written.r > 0.5) {
            float cls = floor(written.r + 0.01);
            if (cls >= 16.0) cls -= 16.0;
            if (abs(cls - 6.0) < 0.5 || abs(cls - 3.0) < 0.5) return false;
        }
    }
    return true;
}

// UNOFFICIAL 2026-11-20 the smooth normal (the vertex normal before the normal map): TESR_NormalsBuffer, which is t_smoothNormals while
// t_normals holds the normal-mapped normals (film.z), else t_normals itself.
vec3 SmoothViewNormal(vec2 uv) {
    return cb.film.z > 0.5 ? safeNormalize3(textureLod(sampler2D(t_smoothNormals, POINT_S), uv, 0.0).xyz * 2.0 - 1.0) :
        safeNormalize3(textureLod(sampler2D(t_normals, POINT_S), uv, 0.0).xyz * 2.0 - 1.0);
}

// UNOFFICIAL 2026-11-20 how much of the normal map's bump the reflection follows (film.z: the normal-mapped normals), 0-1.
// (Unified reflections, the owner's first look at step 1: "reflections dont seem to be using the normal bump at all". Step 3's specular AA turned
// every bump into roughness: the per-pixel change of the bumped normal IS the bump, so near tiles, cobbles and dents blurred and handed over to
// the grid instead of bending the ray. Now a bump bends the ray where it is drawn larger than a pixel, and fades to the smooth normal where its
// detail would fall under a pixel (aliasing, grain):)
//  - the footprint: whole while a full-resolution pixel covers up to BumpFootNear world units, the smooth normal from BumpFootFar (at 1440p and
//    the game's FOV about 12 m and 47 m away);
//  - wet ground (deferred wetness step 3, the owner's second look: "extremely noisy" with the whole bump under the wet mirror): water levels the
//    small bumps. Standing water is already flat in the G-buffer (DeferredWetness's flatten, with Puddles compiled in), so here damp ground
//    leans: at the film's full wet share it keeps 1 - DampBumpLean of its bump. (Was 0.8, then 1 before it; 2026-11-20 owner: "make Wet ground
//    keep 100% of its bump": 0, the whole bump; the grain the owner saw on wet grass and dirt may come back, DebugView 12 shows the bend.)
//    (2026-11-21, owner's choice "Smooth-normal ray" after the speckle hunt, docs/DESIGN.md "Reflection speckle": 1. A bump-bent ray at a low angle
//    flipped between bright sky and dark ground pixel block by pixel block on damp dirt in low sun (save reflection01); the cube instead
//    cost the wet streets their crisp mirror. At the film's full wet share the ray, the blur and the Fresnel follow the smooth ground:
//    crisp, steady wet reflections; the bumps stay in the ground's own shading, on dry shiny surfaces and on partly wet ground.)
const float BumpFootNear = 0.5, BumpFootFar = 2.0;
const float DampBumpLean = 1.0;
// (2026-11-26/12-01 PBR puddles) standing-water share read back from the film's roughness: smooth feather across the shore
// (0.35..0.85 instead of razor-hard 0.85..0.98) so puddles transition naturally into the soaked rim rather than clipping like stickers.
float FilmStandingShare(float rough) {
    float share = cb.film2.z > cb.film2.y + 0.05 ? saturate((cb.film2.z - rough) / (cb.film2.z - cb.film2.y)) :
        1.0 - smoothstep(cb.film2.y + 0.02, cb.film2.y + 0.14, rough);
    return smoothstep(0.35, 0.85, share);
}
float BumpKeep(vec2 uv) {
    float footprint = readDepthLod(uv) * 2.0 * cb.reciprocalResolution.x * cb.renderScale.z / cb.projectionTransform[0][0];
    float keep = 1.0 - smoothstep(BumpFootNear, BumpFootFar, footprint);
    if (cb.film.x > 0.5 && keep > 0.0) {
        vec4 f = textureLod(sampler2D(t_film, POINT_S), uv, 0.0);
        float wet = f.g > 0.001 ? saturate(saturate((f.r - floor(f.r)) / 0.99) * cb.film.w) : 0.0;
        // Standing water fills surface micro-relief and forms a flat liquid plane: flatten underlying normal-map
        // bumps at least as strongly as damp ground (never re-expose raw 20-deg asphalt/rock normal maps inside
        // smooth puddles, especially on DW_FALLBACK roads/statics where DeferredWetness does not rewrite COLOR2).
        float stand = f.g > 0.001 ? FilmStandingShare(f.g) : 0.0;
        float wetFlatten = max(DampBumpLean * wet, smoothstep(0.03, 0.35, stand));
        keep *= 1.0 - saturate(wetFlatten);
    }
    return keep * saturate(BumpStrength);
}
// (2026-11-27, refl-projection-fix: the owner's "tilted" reflections) the bend the reflection follows starts above the normal map's own
// compression error. A BC1 / BC3 (DXT) normal map keeps red in 5 bits, so a flat texel (128) is stored as 123 (or 132): the whole surface
// tilts ~2 degrees along the map's u axis (green, 6 bits: up to ~1 degree more). The surface's own shading never shows it, but a mirror doubles
// a tilt and the reflection carries it out to what it reflects: on the ARK Computer Room's floor (95 % of its map's red texels 123) the
// door's reflection leaned and was 10-15 % narrower than the door (docs/EFFECTS.md "Reflections", bench 20261127-113547-slotA: exact with the
// smooth normal). A bend (|bumped - smooth|, about the angle in radians) up to BumpCodecFloor is left out, from BumpCodecFull it is whole;
// real detail (tile edges, dents, cobbles: 5 degrees and more) keeps bending the ray.
const float BumpCodecFloor = 0.045, BumpCodecFull = 0.09;
vec3 ViewNormal(vec2 uv) {
    vec3 n = safeNormalize3(textureLod(sampler2D(t_normals, POINT_S), uv, 0.0).xyz * 2.0 - 1.0);
    if (cb.film.z > 0.5) {
        vec3 s = SmoothViewNormal(uv);
        vec3 bend = n - s;
        float keep = BumpKeep(uv) * smoothstep(BumpCodecFloor, BumpCodecFull, length(bend));
        if (keep < 1.0) n = safeNormalize(s + bend * keep, s);
    }
    // UNOFFICIAL 2026-12-27: Transparent glass (TESR_GlassMask) does not write vertex normals to the G-buffer,
    // so TESR_NormalsBuffer holds depth-reconstructed flat triangle normals. Smooth across continuous curved
    // glass facets (cups, bottles, domes) while leaving flat windows unchanged and preserving sharp rims/edges.
    if (cb.material.w > 0.0 && textureLod(sampler2D(t_glass, POINT_S), uv, 0.0).r > 0.02) {
        float z0 = readDepthLod(uv);
        if (z0 > nearZ && z0 < farZ * 0.98) {
            vec3 baseN = SmoothViewNormal(uv);
            vec3 acc = baseN * 1.5;
            float wSum = 1.5;
            vec2 stepUv = vec2(1.0 / 1920.0, 1.0 / 1080.0) * cb.renderScale.xy;
            const vec2 kOff[12] = vec2[12](
                vec2( 2.0,  0.0), vec2(-2.0,  0.0), vec2( 0.0,  2.0), vec2( 0.0, -2.0),
                vec2( 4.5,  2.0), vec2(-4.5, -2.0), vec2(-4.5,  2.0), vec2( 4.5, -2.0),
                vec2( 8.0,  0.0), vec2(-8.0,  0.0), vec2( 0.0,  6.0), vec2( 0.0, -6.0)
            );
            const float kW[12] = float[12](
                1.0, 1.0, 1.0, 1.0,
                0.75, 0.75, 0.75, 0.75,
                0.45, 0.45, 0.45, 0.45
            );
            float zTol = z0 * 0.02 + 2.0;
            for (int i = 0; i < 12; i++) {
                vec2 q = clampToRect(uv + kOff[i] * stepUv, cb.reciprocalResolution.xy);
                if (textureLod(sampler2D(t_glass, POINT_S), q, 0.0).r <= 0.02) continue;
                float zq = readDepthLod(q);
                float dz = abs(zq - z0);
                if (dz > zTol) continue;
                vec3 nq = SmoothViewNormal(q);
                float nd = dot(nq, baseN);
                if (nd <= 0.45) continue;
                float w = kW[i] * smoothstep(0.45, 0.80, nd) * (1.0 - dz / zTol);
                acc += nq * w;
                wSum += w;
            }
            n = safeNormalize(acc / wSum, baseN);
        }
    }
    return n;
}

// View space -> world space direction: mul((float3x3)TESR_ViewTransform, v).
vec3 ViewToWorldDir(vec3 v) { return v * mat3(cb.viewTransform); }

const float RoofMargin = 40.0;   // world units; real cover (a porch roof, a marquee) is 100+ units above the floor
float OpenAbove(vec2 uv, float depth) {
    vec4 p = cb.shadowOrtho * vec4(toWorld(uv) * depth, 1.0);
    p.xyz /= p.w;
    if (abs(p.x) > 1.0 || abs(p.y) > 1.0 || p.z < 0.0 || p.z > 1.0) return 1.0;
    float top = textureLod(sampler2D(t_ortho, POINT_S), vec2(p.x * 0.5 + 0.5, p.y * -0.5 + 0.5), 0.0).r;
    // the map's depth per world unit along its view axis (Wet World's GetOrthoDepthScale)
    vec3 depthAxis = vec3(cb.shadowOrtho[0][2], cb.shadowOrtho[1][2], cb.shadowOrtho[2][2]);
    float perUnit = length(depthAxis) / max(abs(cb.shadowOrtho[3][3]), 1.0e-6);
    return top > p.z - max(RoofMargin * perUnit, 0.0001) ? 1.0 : 0.0;
}

// 2026-11-08 Puddles (src/effects/Puddles/README.md): the standing water the surface shaders draw (Shaders/Includes/Wetness.hlsl
// PuddleField), line for line, so the SSR and RT reflections mirror the same puddles at the water's roughness. Without the land's height
// term (no height map here) and the ortho map's soft edge (OpenAbove's hard test is applied by the caller). 0-1.
vec3 WetHash33(vec3 p3) {
    p3 = fract(p3 * vec3(0.1031, 0.1030, 0.0973));
    p3 += dot(p3, p3.yxz + 33.33);
    return fract((p3.xxy + p3.yxx) * p3.zyx);
}
float PuddleHash(vec2 p) { return WetHash33(vec3(p, 7.13)).x; }
float PuddleValueNoise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = p - i;
    vec2 u = f * f * (3.0 - 2.0 * f);
    float a = PuddleHash(i), b = PuddleHash(i + vec2(1.0, 0.0));
    float c = PuddleHash(i + vec2(0.0, 1.0)), d = PuddleHash(i + vec2(1.0, 1.0));
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}
#define MatBufRoughOn (mod(floor(cb.material2.x + 0.01), 2.0) > 0.5)
#define MatBufPuddleOn (mod(floor(cb.material2.x * 0.5 + 0.01), 2.0) > 0.5)
#define VmGBufferOn (cb.material2.x >= 3.5)
#define PuddlesOn (cb.puddle.w > 0.5 && cb.puddle.x > 0.001)
float PuddleStanding(vec2 uv, float depth, float worldUp) {
    if (!PuddlesOn || depth > 10240.0) return 0.0;
    // 2026-11-12 the surface shaders' own mask (TESR_MaterialBuffer a = 1 + standing water, Includes/CapturedNormals.hlsl; material2.x
    // bit 2 = bound for this): the water reflects exactly where it is drawn, height pooling, cover and debris included. A pixel no template
    // wrote (r 0: grass, effects, LOD) falls back to the field below.
    if (MatBufPuddleOn) {
        vec4 written = textureLod(sampler2D(t_matbuf, POINT_S), uv, 0.0);
        if (written.r > 0.5) return saturate(written.a - 1.0);
    }
    vec3 worldPos = cb.cameraPosition.xyz + toWorld(uv) * depth;
    vec2 p = worldPos.xy * cb.puddle.z;
    float n = PuddleValueNoise(p) * 0.62 + PuddleValueNoise(p * 2.31 + 17.7) * 0.38;
    if (cb.puddle.w > 2.5) n = n * 0.85 + PuddleValueNoise(p * 5.7 + 41.3) * 0.15;
    n = smoothstep(0.2, 0.8, n);
    float t = 1.0 - cb.puddle.x * cb.puddle.y;
    float shore = saturate((n - t) / max(cb.puddle2.w, 1.0e-3));
    float nearFactor = 1.0 - smoothstep(0.0, 10240.0, depth);
    return shore * shore * (3.0 - 2.0 * shore) * smoothstep(cb.puddle2.x, cb.puddle2.y, worldUp) * nearFactor;
}

// UNOFFICIAL 2026-11-20 deferred wetness step 3 (docs/DESIGN.md "Deferred wetness design", "one system"): in a frame DeferredWetness drew its film (the
// lighting-free records' pixels from its pass inside the sun pass, every other pixel from its fallback pass before the wet screen pass), the
// floors' wet look is the film's: how much water (gloss, which already holds the rain's cover and the puddles' fill) and how rough (the water's
// roughness under standing water, the film's elsewhere), so the mirror sits on the water the player sees and is as blurred as its highlight.
// The rain guess (Wetness) and the puddle field (PuddleStanding) are then not used; a pixel without a film (the sky, skin, grass, the first
// person, the far land) is dry here. The normal under standing water is already flat: DeferredWetness flattened the G-buffer's shading normal,
// which t_normals holds with DeferredBumpedNormals (the smooth normals otherwise).
#define FilmOn (cb.film.x > 0.5)
// The film's water at a pixel (0-1, x the strength) and its roughness; 0 where no film was worked out.
// (2026-11-20, owner's first look at step 3: no reflections at all) The film's own roughness (Wetness Effects' damp ground lerp(1, 0.22,
// rain), 0.61 at the owner's MaxRainWetness 0.5; the Puddles Roughness, 0.36, under standing water) is past the 0.35 where the trace hands
// over to the light grid, so nothing on screen showed. The film decides WHERE the water is and how much (its gloss over MaxRainWetness:
// full rain on open ground counts 1, as the rain guess did); the mirror's blur stays WetRoughness, at most the film's (a smoother puddle keeps
// its own). The grain of a sharp mirror on bumpy ground is NormalVarianceRoughness's to take out.
// (2026-11-21, slot run + owner: "it looks grainy" on damp dirt) WetRoughness on every wet pixel made damp ground as sharp a mirror as a
// puddle, through the dirt's bumps: a speckled sky. The blur is now the film's own, held between WetRoughness (standing water: the
// owner's sharp puddles) and DampMaxRoughness (damp ground: blurred, yet under the 0.35 hand-over, so it still shows).
const float DampMaxRoughness = 0.3;
// (2026-11-21, owner's save reflection01: the damp dirt's reflection still broke into white speckles at mid distance; docs/DESIGN.md "Reflection speckle")
// Damp ground is no longer traced (owner: "Yes, try it"): a ray bent by one pixel's bump at a low angle flips between bright sky and dark
// ground block by block, which no blur averages. As Community Shaders does wet ground, damp ground reads the surroundings cube (pre-blurred
// by roughness), then the light grid and the sky, at the film's OWN roughness, along the plain mirror direction; only standing water keeps the
// trace at the sharp blur above. Which is which: under standing water the film's roughness is the Puddles Roughness (cb.film2.y), damp
// ground is rougher (Wetness Effects' lerp(1, 0.22, rain)); the soaked rim (0.12) sits between and blends. SurfaceDamp carries the damp share
// of the pixel's reflection to the trace passes (0 = traced as before, 1 = cube only). DampTrace (cb.film2.x 0) keeps the old way.
float SurfaceDamp = 0.0;
// (2026-11-26 puddle mirror) the share of the pixel's reflection that is water on the surface (the rain's wet film and standing puddles, not
// bumpy damp ground): the composite leaves it out of SpecularOcclusion, since a puddle is dark from the water darkening the ground, not from
// lacking light, and the occlusion took the bright sky out of every puddle (dark holes instead of mirrors). Set by Reflectivity.
float SurfaceWetShare = 0.0;
float FilmDamp = 0.0;   // FilmWetness's damp share of the film itself (Reflectivity scales it by the wet part of the amount into SurfaceDamp)
// (2026-11-26 mirror puddles, owner: "see if puddles can be made to be this reflective", a flooded GTA V street as a near-perfect mirror)
// [Shaders.Puddles.Main] Mirror (cb.film2.w, 0 = off: as before). Two things held standing water back from a mirror:
//  - its blur: in a frame with DeferredWetness's film, FilmWetness kept every wet pixel at WetRoughness or rougher (the owner's 0.099),
//    whatever the Puddles Roughness (theirs 0.022): RT and SSR spread their rays over a 0.1 lobe and the denoiser / blur smoothed it.
//    With Mirror, standing water takes the Puddles Roughness itself (the menu's blur slider; default 0.02 since settings step 102): under
//    the 0.03 mirror threshold (ReflectionsRayGen / ReflectionsTrace mirrorPixel) the ray is the exact mirror ray and no history smears it;
//  - its strength: water's Fresnel (F0 0.02-0.04) gives 3-15 % at the angles a standing player sees the street at, so the darkened
//    ground showed through and the reflection read as a faint sheen. The composite gives standing water at least
//    MirrorPuddleShare x Mirror of the reflection (more at grazing angles, where the Fresnel is higher anyway): an art choice, not physics,
//    which is what the reference does.
// Damp ground and the soaked rim are not touched (SurfaceStanding is the standing share only).
#define PuddleMirror cb.film2.w
const float MirrorPuddleShare = 0.8;
float FilmStanding = 0.0;      // FilmWetness's standing-water share of the film itself
float SurfaceStanding = 0.0;   // the standing-water share of the pixel's reflection (Reflectivity), for the composite's mirror floor
float SurfaceBloodLiquid = 0.0; // UNOFFICIAL 2026-12-15 BloodFluid liquid reflection strength (0..1 from model=15+spec)
float FilmWetness(vec2 uv, out float roughness) {
    vec4 f = textureLod(sampler2D(t_film, POINT_S), uv, 0.0);
    float wetScale = WetRoughness < 0.08 ? saturate((WetRoughness - 0.02) / 0.06) : 1.0;
    float baseSharp = clamp(f.g, min(WetRoughness, DampMaxRoughness), DampMaxRoughness);
    float sharp = WetRoughness < 0.08 ? mix(WetRoughness, baseSharp, wetScale) : max(baseSharp, WetRoughness);
    // (2026-11-21, slot A/B) the standing share read back from the film's roughness, which Puddles makes lerp(damp, standing, share):
    // a puddle's soft edge (share 0.3-0.6 and more) stays traced, as its core; below that it is damp ground. Without Puddles (z 0): the
    // roughness alone, as the first build.
    float share = cb.film2.z > cb.film2.y + 0.05 ? saturate((cb.film2.z - f.g) / (cb.film2.z - cb.film2.y)) : 1.0 - smoothstep(cb.film2.y + 0.02, cb.film2.y + 0.12, f.g);   // (FilmStandingShare's, before its smoothstep)
    FilmDamp = cb.film2.x > 0.5 && f.g > 0.001 ? 1.0 - smoothstep(0.25, 0.6, share) : 0.0;
    // (2026-11-21, slot A/B: the Strip's wet asphalt lost its mirror of the robots, benches and lamp posts) only BUMPY damp ground goes to
    // the cube: the speckle needs a bump to bend the ray. How bumpy: the bumped normal's mean bend from the smooth one over five taps two
    // pixels apart (1 - cos: 0.01 is about 8 degrees, 0.04 about 16). Smooth damp ground (asphalt, concrete, packed earth) keeps the trace
    // as before; without the bumped normals (film.z 0) the trace never speckled, so nothing goes to the cube.
    if (FilmDamp > 0.0) {
        float bend = 0.0;
        if (cb.film.z > 0.5) {
            vec2 px = 2.0 * cb.reciprocalResolution.xy;
            for (int k = 0; k < 5; k++) {
                vec2 q = uv + (k == 0 ? vec2(0.0) : k == 1 ? vec2(px.x, 0.0) : k == 2 ? vec2(-px.x, 0.0) : k == 3 ? vec2(0.0, px.y) : vec2(0.0, -px.y));
                vec3 nb = safeNormalize3(textureLod(sampler2D(t_normals, POINT_S), q, 0.0).xyz * 2.0 - 1.0);
                vec3 ns = safeNormalize3(textureLod(sampler2D(t_smoothNormals, POINT_S), q, 0.0).xyz * 2.0 - 1.0);
                bend += 1.0 - dot(nb, ns);
            }
            bend *= 0.2;
        }
        FilmDamp *= smoothstep(0.01, 0.04, bend);
    }
    float dampScale = WetRoughness < 0.08 ? mix(0.25, 1.0, wetScale) : mix(1.0, 2.0, saturate((WetRoughness - 0.08) / 0.92));
    float bumpyRough = clamp(max(f.g, 0.01) * dampScale, 0.05, 1.0);
    if (WetRoughness > 0.08) bumpyRough = max(bumpyRough, WetRoughness);
    roughness = mix(sharp, bumpyRough, FilmDamp);
    // (2026-12-01 PBR puddles) standing water always uses its own Puddles Roughness (cb.film2.y), even with Mirror = 0.
    FilmStanding = f.g > 0.001 ? FilmStandingShare(f.g) * (1.0 - FilmDamp) : 0.0;
    roughness = mix(roughness, cb.film2.y, FilmStanding);
    return f.g > 0.001 ? saturate(saturate((f.r - floor(f.r)) / 0.99) * cb.film.w) * cb.film.y : 0.0;
}

// UNOFFICIAL 2026-10-30 a reflecting pixel's view-space position: ViewPosition, except on the first-person weapon, which the game draws
// with its own (narrower) field of view from the same eye: the same depth, the sideways offsets shrunk by the two FOVs' ratio.
vec3 SurfacePosition(vec2 uv, float depth) {
    vec3 p = ViewPosition(uv, depth);
    if (ViewModelAt(uv)) p.xy /= cb.weapon.y;   // (2026-11-09: every pixel of the first-person model, the hands too: they are drawn with the same FOV)
    return p;
}

// UNOFFICIAL 2026-11-05 (rtrefl-dir, the demo room's polished marble): a normal map with tilted tiles (ULInnerFloor) sends the mirror
// direction under the floor at a low view angle (half the disc's rays went down: the screen march found the floor itself, a blurred copy
// of the tiles, and RT rays met nothing). The reflected direction is kept above the real surface, the plane the depth buffer shows (from
// the neighbours' depths, the side with the smaller step at an edge): a direction under it is bent to just over it. Directions above
// the surface are unchanged. p: this pixel's view position (ViewPosition), R: the reflected direction, both view space.
vec3 AboveSurface(vec2 uv, vec3 p, vec3 R) {
    bool w0 = IsWeapon(uv);
    vec2 dx = vec2(LowTexel.x, 0.0), dy = vec2(0.0, LowTexel.y);
    vec2 uvXp = clampToRect(uv + dx, cb.reciprocalResolution.xy), uvXm = clampToRect(uv - dx, cb.reciprocalResolution.xy);
    vec2 uvYp = clampToRect(uv + dy, cb.reciprocalResolution.xy), uvYm = clampToRect(uv - dy, cb.reciprocalResolution.xy);
    vec3 xp = SurfacePosition(uvXp, readDepthLod(uvXp)), xm = SurfacePosition(uvXm, readDepthLod(uvXm));
    vec3 yp = SurfacePosition(uvYp, readDepthLod(uvYp)), ym = SurfacePosition(uvYm, readDepthLod(uvYm));
    bool wXp = IsWeapon(uvXp) == w0, wXm = IsWeapon(uvXm) == w0;
    bool wYp = IsWeapon(uvYp) == w0, wYm = IsWeapon(uvYm) == w0;
    if (!(wXp || wXm) || !(wYp || wYm)) return R;
    vec3 ddx = (!wXm || (wXp && abs(xp.z - p.z) < abs(p.z - xm.z))) ? xp - p : p - xm;
    vec3 ddy = (!wYm || (wYp && abs(yp.z - p.z) < abs(p.z - ym.z))) ? yp - p : p - ym;
    vec3 n = cross(ddx, ddy);
    float len = length(n);
    if (!(len > 1.0e-6)) return R;
    n /= len;
    if (dot(n, p) > 0.0) n = -n;   // toward the eye
    float above = dot(R, n);
    const float minAbove = 0.03;   // ~2 degrees over the plane
    return above >= minAbove ? R : normalize(R + n * (minAbove - above));
}

// UNOFFICIAL 2026-10-31 RT water ([Shaders.Reflections.RT] Water): on a frame RT traces the water, water pixels reflect (RayGen casts,
// Resolve shades, the blurs run), but the composite leaves them alone: the water shaders read Buffer next frame in place of the planar map.
#define WaterRtOn (cb.sky.z > 0.5)
#define WaterPlanarSkipped (cb.sky.z > 1.5)   // UNOFFICIAL 2026-11-05: WaterSkipPlanar (no planar map for a water miss to fall back on)
bool SurfaceWater = false;    // set by Reflectivity: this pixel is the water (with WaterRtOn)
bool SurfaceGlass = false;    // set by Reflectivity: this pixel is in TESR_GlassMask
vec4 SurfaceGlassData = vec4(0.0); // UNOFFICIAL 2026-12-28: r strength, g min roughness, b curved flag, a polish boost
float WaterReflectivity(float depth, out float roughness) {
    if (!WaterRtOn) return 0.0;
    SurfaceWater = true;
    roughness = cb.sky.w;
    return 1.0;   // out to the far plane (rtrefl-24 og-lake: past DrawDistance the far water took the horizon colour, a bright band)
}

// REFL_MATERIAL_ON: the material buffer.
float SurfaceMetal = 0.0;     // set by Reflectivity: the surface's metal (0 without material data)
bool SurfaceRmaos = false;     // true when surface material came explicitly from an _rmaos map
float SurfaceWetGloss = 0.0;  // 2026-11-19 WetnessEffects water film gloss (0..1)
float SurfaceWetRough = 1.0;  // 2026-11-19 WetnessEffects water film roughness
vec4 MaterialAt(vec2 uv) { return cb.material.x > 0.5 ? textureLod(sampler2D(t_material, POINT_S), uv, 0.0) : vec4(0.0); }

// UNOFFICIAL 2026-11-20 UnifiedReflections ([Main.Main.Quality], test only; docs/DESIGN.md "Unified reflections design" step 1): with the renderer in
// mode 2 the surface's material is the G-buffer's own record, read here per pixel (no copy pass, no scene-alpha rule), decoded into the layout
// of MaterialAware's copy so the rules below stay one: r roughness, g metal, b 1 = reflects by its smoothness whatever way it faces (objects,
// worn gear and cloth the game lights with a highlight: COLOR2's specular bit, models 1-3), b 0.5 = a known material for the floor rule (the
// rest written; plants, skin, grass, hair and eyes as rough, roughness 1, metal 0: their b is not a roughness for every record), 0 = none.
// None also where the G-buffer does not hold the surface on screen: COLOR1 unwritten, or COLOR3's camera distance not the depth buffer's
// (the game's own shaders, water, glass, grass and the first person drawn over it: core/CapturedNormals.h's readers' rule). Those pixels keep
// the floor rule with the Look's roughness, as a pixel without material data always did. (The decode is core/FdIndirectShaders.h
// kReflMaterialPS's, DeferredReflections' copy pass.)
#define GBufferOn (cb.gbuffer.x > 0.5)
bool SurfaceGBuffer = false;   // set by Reflectivity: this pixel's material is the G-buffer's (the composite takes a metal's colour from COLOR1)
bool SurfaceProbeOnly = false; // UNOFFICIAL 2026-11-30 step 2: true = skip SSR march & RT ray, sample live cube + light grid + sky directly
bool GBufferRecordAt(vec2 uv) {
    if (textureLod(sampler2D(t_gbAlbedo, POINT_S), uv, 0.0).a < 0.5) return false;
    vec4 c = textureLod(sampler2D(t_gbNormals, POINT_S), uv, 0.0);
    float z = readDepthLod(uv);
    if (!(c.a > 0.99) || z >= farZ * 0.99) return false;
    float d = length(ViewPosition(uv, z));
    return abs(c.b - d) <= d * cb.gbuffer.y + cb.gbuffer.z;
}
vec4 GBufferMaterial(vec2 uv) {
    vec4 gn = textureLod(sampler2D(t_gbNormals, POINT_S), uv, 0.0);
    // SM3002/SM3003 opaqueHair writes FLASH_BEAM_FAR (60000) to COLOR3.b so deferred lights skip the scalp behind hair.
    if (gn.b > 55000.0) return vec4(1.0, 0.0, -1.0, 0.0);
    if (textureLod(sampler2D(t_gbAlbedo, POINT_S), uv, 0.0).a < 0.5) return vec4(0.0);
    float z = readDepthLod(uv);
    float d = length(ViewPosition(uv, z));
    // Stale G-buffer record: a non-G-buffer draw (blended hair, forward grass) wrote closer depth over a deferred surface.
    if (!(gn.a > 0.99) || z >= farZ * 0.99 || abs(gn.b - d) > d * cb.gbuffer.y + cb.gbuffer.z) return vec4(1.0, 0.0, -1.0, 0.0);
    vec4 m = textureLod(sampler2D(t_matbuf, POINT_S), uv, 0.0);
    if (!(m.r > 0.5)) return vec4(0.0);
    float c = floor(m.r + 0.01);
    float spec = c >= 15.5 ? 1.0 : 0.0;
    float model = c - 16.0 * spec;
    // Skin (6), grass (7), hair (8), eyes (9), unlit (10): never reflect (marked b = -1 so caller skips).
    if (model > 5.5 && model < 10.5) return vec4(1.0, 0.0, -1.0, 0.0);
    // Plants/foliage (5): rough unless wet.
    if (abs(model - 5.0) < 0.5) return vec4(1.0, 0.0, 0.5, 0.0);
    float b = m.b < -1.99 && m.b > -3.01 ? -2.0 - m.b : m.b;   // (the path tracer's matte code back to the roughness)
    if (b < 0.0) return vec4(0.0);                              // no roughness recorded
    // UNOFFICIAL 2026-12-15 BloodFluid wet liquid (model = 15 + spec 16): carry liquid reflectivity in .g and exact liquid roughness in .r (kind = 1.5)
    if (abs(model - 15.0) < 0.5 && spec > 0.5) {
        float bloodRefl = saturate((m.r - floor(m.r + 0.004)) / 0.49);
        return vec4(saturate(b), bloodRefl, 1.5, 0.0);
    }
    float metal = abs(model - 4.0) < 0.5 ? 0.0 : saturate((m.r - floor(m.r + 0.004)) / 0.484375);
    // Terrain (4) uses floor/wet rule (0.5); solid world/gear/cloth/SSS objects (1..3, 11..14) get 1.0 (all-surface) when specular or metal,
    // and 0.6 when diffuse-only (eligible for wet walls & gentle probe tier).
    float kind = abs(model - 4.0) < 0.5 ? 0.5 : (spec > 0.5 || metal > 0.02 ? 1.0 : 0.6);
    return vec4(saturate(b), metal, kind, 0.0);
}
// The surface's material for Reflectivity: the G-buffer's with UnifiedReflections, else MaterialAware's copy.
vec4 SurfaceMaterialAt(vec2 uv) {
    if (!GBufferOn) return MaterialAt(uv);
    vec4 m = GBufferMaterial(uv);
    SurfaceGBuffer = m.b > 0.25;
    return m;
}

void ComputeWetFxFilm(vec2 uv, float depth, vec3 worldNormal) {
    SurfaceWetGloss = 0.0;
    SurfaceWetRough = 1.0;
    if (cb.wetFx.x < 0.5 || depth >= DrawDistance || depth >= farZ * 0.98 || depth > 10240.0 || IsWeapon(uv)) return;
    float open = RoofMaskOn > 0.5 ? OpenAbove(uv, depth) : 1.0;
    if (open <= 0.0) return;
    float nearFactor = 1.0 - smoothstep(0.0, 10240.0, depth);
    float minAngle = saturate(max(cb.wetFx.w, worldNormal.z));
    float rain = saturate(cb.wetFx.y * minAngle) * open * nearFactor;
    float standing = PuddleStanding(uv, depth, worldNormal.z) * open;
    if (PuddlesOn) {
        SurfaceWetGloss = saturate(max(rain, standing));
        float dampR = max(mix(1.0, 0.22, rain), 0.05);
        if (abs(WetRoughness - 0.08) > 1.0e-3) {
            float ws = saturate((WetRoughness - 0.02) / 0.06);
            dampR = WetRoughness < 0.08 ? mix(WetRoughness, dampR, ws) : max(dampR, WetRoughness);
        }
        SurfaceWetRough = mix(dampR, max(cb.puddle2.z, 0.01), standing);
    } else {
        float puddle = max(rain, saturate(cb.wetFx.z * minAngle * cb.wetFx2.x * 0.5) * open * nearFactor);
        SurfaceWetGloss = saturate(puddle);
        float dampR = max(1.0 - SurfaceWetGloss, 0.05);
        if (abs(WetRoughness - 0.08) > 1.0e-3) {
            float ws = saturate((WetRoughness - 0.02) / 0.06);
            dampR = WetRoughness < 0.08 ? mix(WetRoughness, dampR, ws) : max(dampR, WetRoughness);
        }
        SurfaceWetRough = dampR;
    }
}

float MaterialReflectivity(vec2 uv, float depth, float floorShare, vec4 material, out float roughness) {
    float worldZ = cb.cameraPosition.z + toWorld(uv).z * depth;
    // UNOFFICIAL 2026-12-15 BloodFluid wet liquid pools & splatters (kind = 1.5): real water/puddle-grade RT/SSR/Cube/Sky reflections
    if (material.b > 1.25) {
        float bloodRefl = saturate(material.g);
        if (bloodRefl <= 0.005) return 0.0;
        roughness = clamp(material.r, 0.015, 0.55);
        SurfaceMetal = 0.0;
        SurfaceRmaos = false;
        SurfaceDamp = 0.0;
        SurfaceWetShare = 1.0;
        SurfaceStanding = 0.0;
        SurfaceBloodLiquid = bloodRefl;
        SurfaceProbeOnly = (Steps < 0.5);
        float fade = 1.0 - smoothstep(0.7 * DrawDistance, DrawDistance, depth);
        return min(saturate(bloodRefl * 2.0) * 1.25, 1.5) * fade;
    }
    roughness = clamp(material.r * MaterialRoughnessScale, 0.02, 1.0);
    // UNOFFICIAL 2026-12-27: Real FNV water never writes a fresh G-buffer record; skip the waterHeight plane test on
    // deferred solid geometry (e.g. sloped roads/sidewalks crossing the exterior cell's dummy waterHeight in Primm).
    if (!(GBufferOn && SurfaceGBuffer) && floorShare > 0.0 && abs(worldZ - cb.waterSettings.x) < max(3.0, depth * 0.004)) return WaterReflectivity(depth, roughness);   // water reflects on its own (RT water: rays)
    // Diffuse-only G-buffer objects (kind == 0.6: spec == 0 and metal <= 0.02) have no game specular and often carry white unauthored normal alpha;
    // keep them ineligible for dry MaterialReflect / ProbeStrength / GroundSheen so matte rocks and plaster only reflect when wet.
    bool hasSpec = (material.b > 0.75);
    float maxRough = max(cb.material.y, 0.05);
    float traceMask = TraceAllSurfaces ? 1.0 : floorShare;
    float floorDry = hasSpec ? DryReflect * floorShare * (1.0 - smoothstep(0.65, 0.90, roughness)) : 0.0;
    float dryTrace = hasSpec ? cb.material.z * (1.0 - smoothstep(0.6 * maxRough, maxRough, roughness)) * traceMask : 0.0;
    dryTrace = max(dryTrace, floorDry);
    float wetness = 0.0, standing = 0.0, wetRoughness = WetRoughness;
    FilmDamp = 0.0; FilmStanding = 0.0;
    float wetMask = mix(floorShare, 1.0, saturate(WetWalls));
    if (FilmOn) { if (wetMask > 0.0) wetness = FilmWetness(uv, wetRoughness) * wetMask; }   // 2026-11-20/30 unified film (floors + WetWalls)
    else {
    wetness = Wetness * floorShare;
    standing = floorShare > 0.0 ? PuddleStanding(uv, depth, ViewToWorldDir(ViewNormal(uv)).z) : 0.0;   // 2026-11-08 Puddles
    if ((wetness > 0.0 || standing > 0.0) && RoofMaskOn > 0.5) { float open = OpenAbove(uv, depth); wetness *= open; standing *= open; }   // the rain wets open ground only
    wetness = max(max(wetness, standing), SurfaceWetGloss);   // (upstream 1.1.1: Wetness Effects' forward film, ComputeWetFxFilm)
    if (cb.wetFx.x > 0.5 && SurfaceWetGloss > 0.0) wetRoughness = SurfaceWetRough;
    }
    // UNOFFICIAL 2026-11-30 step 2: Probe-only tier (live 3D world cube + light grid + sky, zero ray marching) covers all metals (0..1)
    // and smooth-to-satin dielectrics (fading out 0.55..0.85 so matte dirt/concrete stays matte), replacing forward getSurfaceIBL on G-buffer pixels.
    float metal = material.g;
    float probeWeight = max(metal, 1.0 - smoothstep(0.55, 0.85, roughness));
    float dryProbe = hasSpec ? ProbeStrength * probeWeight : 0.0;
    float dry = max(dryTrace, dryProbe);
    bool wantTrace = (Steps >= 0.5) && ((dryTrace > 0.01) || (wetness > 0.01 && (wetRoughness <= maxRough || FilmStanding > 0.05 || standing > 0.05)));
    SurfaceProbeOnly = !wantTrace;

    float amount = dry + wetness;
    if (amount <= 0.001) return 0.0;
    roughness = mix(roughness, wetRoughness, wetness / max(amount, 1.0e-4));
    roughness = mix(roughness, cb.puddle2.z, standing);
    SurfaceDamp = FilmDamp * wetness / max(amount, 1.0e-4);   // (2026-11-21, FilmWetness)
    SurfaceWetShare = saturate(wetness / max(amount, 1.0e-4)) * (1.0 - FilmDamp);   // (2026-11-26 puddle mirror)
    SurfaceStanding = saturate(max(FilmStanding * SurfaceWetShare, standing));   // (2026-11-26 mirror puddles)
    SurfaceMetal = metal;
    SurfaceRmaos = (material.a > 0.5);
    float fade = 1.0 - smoothstep(0.7 * DrawDistance, DrawDistance, depth);
    return min(amount, 2.0) * fade;
}

// UNOFFICIAL 2026-10-29 glass ([Shaders.Reflections.Main] GlassReflect = cb.material.w, 0 off; GlassRoughness = cb.gbuffer.w): the glass mask's pixels are smooth glass
// facing any way (the depth and the rebuilt normal there are the glass's: FNV's glass writes depth). The Fresnel of the composite does the rest.

// How much a surface reflects (before Fresnel) and how rough it is. 0 where it never reflects.
float ReflectivityOwn(vec2 uv, float depth, vec3 viewNormal, out float roughness) {
    roughness = DryRoughness;
    SurfaceWetGloss = 0.0;
    SurfaceWetRough = 1.0;
    SurfaceRmaos = false;
    SurfaceProbeOnly = false;
    SurfaceGlass = false;
    SurfaceGlassData = vec4(0.0);
    if (MaterialOn || GBufferOn) SurfaceMetal = 0.0;
    SurfaceGBuffer = false;
    // UNOFFICIAL 2026-10-31 RT water: the water (flat, at the water height) at any distance, before DrawDistance's cut.
    // UNOFFICIAL 2026-12-27: Never misclassify a fresh G-buffer road/terrain/floor pixel as water when it crosses waterHeight.
    if (WaterRtOn && depth < farZ * 0.98 && !IsWeapon(uv) && !(GBufferOn && GBufferRecordAt(uv)) && ViewToWorldDir(viewNormal).z > 0.75 &&
        abs(cb.cameraPosition.z + toWorld(uv).z * depth - cb.waterSettings.x) < max(3.0, depth * 0.004)) return WaterReflectivity(depth, roughness);
    if (depth >= DrawDistance || depth >= farZ * 0.98) return 0.0;
    if (IsWeapon(uv)) {
        // UNOFFICIAL 2026-10-30 RT weapon reflections (2026-11-20 intuitive tuning):
        // Weapon (cb.weapon.z), WeaponRoughness (cb.weapon.w), and WeaponMetal (cb.material2.w) always drive the
        // weapon's reflections even when GBufferV2 (DeferredReflections) or _rmaos maps are present. Per-part
        // material data modulates gloss/metal variation (steel slide vs matte grip/stock) instead of overriding sliders.
        // (2026-11-09 WeaponMask: with the mask, only the weapon's own pixels; the hands, gloves and arms do not reflect)
        if (!WeaponAt(uv)) return 0.0;
        float partRough = 0.5;
        bool hasPartRough = false;
        float partMetal = -1.0;
        bool explicitRmaos = false;
        if (MaterialOn) {
            vec4 material = MaterialAt(uv);
            if (material.b > 0.25) {
                partRough = saturate(material.r);
                hasPartRough = true;
                if (material.a > 0.5) { partMetal = material.g; explicitRmaos = true; }
                else if (material.g > 0.01) partMetal = material.g;
            }
        }
        bool hasGbSpec = true;
        if (!hasPartRough && (MatBufRoughOn || GBufferOn) && VmGBufferOn) {
            vec4 written = textureLod(sampler2D(t_matbuf, POINT_S), uv, 0.0);
            float wb = written.b < -1.99 && written.b > -3.01 ? -2.0 - written.b : written.b;
            if (written.r > 0.5 && wb >= 0.0) {
                partRough = saturate(wb);
                partMetal = saturate((written.r - floor(written.r + 0.004)) / 0.484375);
                hasPartRough = true;
                // Spec=0 weapons without _rmaos store their wear/scratches in the game's env-map mask (_s.dds),
                // not in GBufferV2. Skip RT reflection override so EnvTemplate (LiveCube x _s.dds) renders cleanly.
                if (GBufferOn) hasGbSpec = floor(written.r + 0.01) >= 15.5;
            }
        }
        if (!explicitRmaos && !hasGbSpec) return 0.0;
        SurfaceRmaos = explicitRmaos;
        if (explicitRmaos || hasPartRough) {
            if (explicitRmaos && (MatBufRoughOn || GBufferOn) && VmGBufferOn) {
                vec4 written = textureLod(sampler2D(t_matbuf, POINT_S), uv, 0.0);
                float wb = written.b < -1.99 && written.b > -3.01 ? -2.0 - written.b : written.b;
                if (written.r > 0.5 && wb >= 0.0) {
                    partRough = saturate(wb);
                    partMetal = saturate((written.r - floor(written.r + 0.004)) / 0.484375);
                }
            }
            float baseRough = clamp(partRough * MaterialRoughnessScale, 0.02, 1.0);
            roughness = (cb.weapon.w <= 0.28)
                ? mix(0.02, baseRough, saturate((cb.weapon.w - 0.02) / (0.28 - 0.02)))
                : mix(baseRough, 1.0, saturate((cb.weapon.w - 0.28) / (1.0 - 0.28)));
            SurfaceMetal = (cb.material2.w > 0.0 && partMetal >= 0.0) ? saturate(partMetal * cb.material2.w) : 0.0;
            return cb.weapon.z;
        }
        roughness = cb.weapon.w;
        vec3 weaponLit = vec3(0.0);
        float weaponTop = 0.0;
        float weaponPMax = 0.0;
#ifdef REFL_COMPUTE
        weaponLit = linearize(imageLoad(i_scene, g_compPx).rgb);
#else
        weaponLit = linearize(textureLod(sampler2D(t_rendered, POINT_S), uv, 0.0).rgb);
#endif
        weaponTop = max(weaponLit.r, max(weaponLit.g, weaponLit.b));
        weaponPMax = sqrt(saturate(weaponTop));
        {
            float wScale = cb.weapon.w / 0.28;
            float brightMetal = smoothstep(0.22, 0.72, weaponPMax);
            float modulated = clamp(mix(max(roughness, 0.34 * wScale), max(roughness * 0.75, 0.12 * wScale), brightMetal), 0.02, 1.0);
            roughness = mix(roughness, modulated, smoothstep(0.02, 0.08, cb.weapon.w));
        }
        if (cb.material2.w > 0.0) {
            float saturation = weaponTop > 1.0e-4 ? (weaponTop - min(weaponLit.r, min(weaponLit.g, weaponLit.b))) / weaponTop : 0.0;
            float satMetal = (1.0 - smoothstep(0.12, 0.35, saturation)) * smoothstep(0.06, 0.24, weaponPMax);
            float baseMetal = partMetal >= 0.0 ? max(partMetal, satMetal * 0.75) : satMetal;
            SurfaceMetal = saturate(cb.material2.w * baseMetal);
        }
        return cb.weapon.z;
    }
    if (cb.material.w > 0.0) {
        vec4 gm = textureLod(sampler2D(t_glass, POINT_S), uv, 0.0);
        if (gm.r > 0.02) {
            SurfaceGlass = true;
            SurfaceGlassData = gm;
            roughness = max(GlassRoughness, gm.g);
            return cb.material.w * gm.r * (1.0 - smoothstep(0.7 * DrawDistance, DrawDistance, depth));
        }
    }
    vec3 worldNormal = ViewToWorldDir(viewNormal);
    ComputeWetFxFilm(uv, depth, worldNormal);
    float floorShare = saturate((worldNormal.z - 0.75) / 0.2);
    vec4 material = vec4(0.0);   // (2026-11-20 UnifiedReflections: read once, the floor rule below takes it too)
    if (MaterialOn || GBufferOn) {
        material = SurfaceMaterialAt(uv);
        if (material.b < -0.5) return 0.0;   // skin, grass, hair, eyes, unlit: never reflect
        if (material.b > 0.55) return MaterialReflectivity(uv, depth, floorShare, material, roughness);
    }
    float worldZ = cb.cameraPosition.z + toWorld(uv).z * depth;
    if (floorShare > 0.0 && abs(worldZ - cb.waterSettings.x) < max(3.0, depth * 0.004)) return WaterReflectivity(depth, roughness);   // water reflects on its own (RT water: rays)
    float fade = 1.0 - smoothstep(0.7 * DrawDistance, DrawDistance, depth);
    // Walls and steep slopes (terrain cliffs, diffuse surfaces, non-G-buffer walls): wet film when FilmOn & WetWalls > 0, else forward WetFx fallback.
    if (floorShare <= 0.0) {
        if (FilmOn && WetWalls > 0.0) {
            float wetRoughness = WetRoughness;
            FilmDamp = 0.0; FilmStanding = 0.0;
            float wetness = FilmWetness(uv, wetRoughness) * saturate(WetWalls);
            if (wetness > 0.001) {
                if (MaterialOn || GBufferOn) { vec4 merged = material; if (merged.b > 0.25 && merged.b <= 0.75) { SurfaceMetal = merged.g; SurfaceRmaos = (merged.a > 0.5); } }
                roughness = wetRoughness;
                SurfaceProbeOnly = (Steps < 0.5) || (wetRoughness > max(cb.material.y, 0.05) && FilmStanding <= 0.05);
                SurfaceDamp = FilmDamp;
                SurfaceWetShare = 1.0 - FilmDamp;
                SurfaceStanding = FilmStanding * SurfaceWetShare;
                return min(wetness, 2.0) * fade;
            }
        }
        if (!FilmOn && SurfaceWetGloss > 0.01) {
            if (MaterialOn || GBufferOn) { vec4 merged = material; if (merged.b > 0.25 && merged.b <= 0.75) { SurfaceMetal = merged.g; SurfaceRmaos = (merged.a > 0.5); } }
            roughness = SurfaceWetRough;
            SurfaceProbeOnly = (Steps < 0.5) || (SurfaceWetRough > max(cb.material.y, 0.05));
            return SurfaceWetGloss * (1.0 - smoothstep(0.35, 0.75, SurfaceWetRough)) * fade;
        }
        return 0.0;
    }
    float wetness = 0.0, standing = 0.0, wetRoughness = WetRoughness;
    if (FilmOn) wetness = FilmWetness(uv, wetRoughness);   // 2026-11-20 the film (FilmWetness)
    else {
    wetness = Wetness;
    standing = PuddleStanding(uv, depth, worldNormal.z);   // 2026-11-08 Puddles: the standing water mirrors after the rain too
    if ((wetness > 0.0 || standing > 0.0) && RoofMaskOn > 0.5) { float open = OpenAbove(uv, depth); wetness *= open; standing *= open; }   // the rain wets open ground only
    wetness = max(max(wetness, standing), SurfaceWetGloss);   // (upstream 1.1.1: Wetness Effects' forward film, ComputeWetFxFilm)
    if (cb.wetFx.x > 0.5 && SurfaceWetGloss > 0.0) wetRoughness = SurfaceWetRough;
    }
    // UNOFFICIAL 2026-10-30 MaterialBufferRoughness: keep authored per-material roughness scaled by MaterialRoughnessScale
    // alone (never crush matte 0.85+ terrain by DryRoughness / 0.4 when Roughness is tuned low for flat surfaces), and
    // attenuate GroundSheen by smoothness so matte desert dirt/rock stays matte while puddles & wet film keep full reflectiveness.
    float dryReflect = (GBufferOn && material.b < 0.25) ? 0.0 : DryReflect;
    float dryRoughness = DryRoughness;
    float matRough = -1.0;
    if (MaterialOn || GBufferOn) {
        vec4 merged = material;
        if (merged.b > 0.25 && merged.b <= 0.75) { matRough = max(merged.r, 0.02); SurfaceMetal = merged.g; SurfaceRmaos = (merged.a > 0.5); }
    }
    if (MatBufRoughOn) {
        vec4 written = textureLod(sampler2D(t_matbuf, POINT_S), uv, 0.0);
        float wb = written.b < -1.99 && written.b > -3.01 ? -2.0 - written.b : written.b;
        if (written.r > 0.5 && wb >= 0.0) matRough = saturate(wb);
    }
    if (matRough >= 0.0) {
        dryRoughness = clamp(matRough * MaterialRoughnessScale, 0.02, 1.0);
        dryReflect *= (1.0 - smoothstep(0.65, 0.90, dryRoughness));
    }
    float amount = dryReflect + wetness;
    if (amount <= 0.001) return 0.0;
    roughness = mix(dryRoughness, wetRoughness, wetness / max(amount, 1.0e-4));
    roughness = mix(roughness, cb.puddle2.z, standing);
    SurfaceDamp = FilmDamp * wetness / max(amount, 1.0e-4);   // (2026-11-21, FilmWetness)
    SurfaceWetShare = saturate(wetness / max(amount, 1.0e-4)) * (1.0 - FilmDamp);   // (2026-11-26 puddle mirror)
    SurfaceStanding = saturate(max(FilmStanding * SurfaceWetShare, standing));   // (2026-11-26 mirror puddles)
    if (Steps < 0.5) SurfaceProbeOnly = true;
    return min(amount, 2.0) * floorShare * fade;   // above 1: stronger than a real surface, for taste
}

// UNOFFICIAL 2026-11-20 specular anti-aliasing (cb.film.z: the normal-mapped normals are in use). The roughness is widened by how much the
// SMOOTH normal bends across the pixel's footprint (Kaplanyan & Hoffman 2016, Tokuyoshi & Kaplanyan 2019: alpha^2 + min(2 sigma^2 |dn|^2,
// kappa), alpha = roughness^2), from the right and lower neighbours at full resolution; a neighbour on another surface (a depth jump) does not
// count. The geometry's own curvature (a small pipe, a sphere's rim far away) is what aliases a sharp mirror there; flat floors and walls add
// nothing. (Step 3 measured the normal-mapped normal, which made every bump a roughness: the owner saw no bumps; the bump's aliasing is
// BumpKeep's fade now.)
float NormalVarianceRoughness(vec2 uv, float depth, float roughness) {
    const float Sigma2 = 0.15915494;   // 1 / (2 pi)
    const float Kappa = 0.015;         // the most the footprint may add (alpha^2; was 0.18 on the bumped normal): 0.35^4, so the AA alone never
                                       // pushes a mirror past the trace's hand-over to the grid (ReflectionsTrace.frag)
    vec3 n = SmoothViewNormal(uv);
    float sum = 0.0;
    vec2 px = cb.reciprocalResolution.xy;
    for (int i = 0; i < 2; i++) {
        vec2 q = uv + (i == 0 ? vec2(px.x, 0.0) : vec2(0.0, px.y));
        if (abs(readDepthLod(q) - depth) > depth * 0.02 + 1.0) continue;
        vec3 d = SmoothViewNormal(q) - n;
        sum += dot(d, d);
    }
    float a = roughness * roughness;
    return sqrt(sqrt(saturate(a * a + min(2.0 * Sigma2 * sum, Kappa))));
}

// UNOFFICIAL 2026-11-05 [Shaders.Reflections.Main] Mirror (cb.grid3.w): the roughness the surface's own material gives (the game's
// shader in TESR_MaterialBuffer, MaterialAware's maps) used to win over the Look's Roughness, so "Mirror (showcase)" left the demo room's
// marble rough tile by tile (its gloss map): rays scattered, most pixels borrowed a neighbour's, their reach cut by RoughReach, and with RT
// alone almost nothing showed (rtrefl-only). With Mirror on, every reflecting surface but the water and the weapon is pulled toward the
// Look's Roughness by Mirror (only ever smoother). Mirror 0: as before.
// (2026-11-06) MirrorSmoothOnly (cb.grid3.w negative): only surfaces whose own roughness is under 0.05 (a mirror panel, roughness 0.02 by
// RoughnessOverrides) get Mirror; the rest reflect as with Mirror 0. SurfaceMirror carries the surface's share to the composite.
float SurfaceMirror = 0.0;
float Reflectivity(vec2 uv, float depth, vec3 viewNormal, out float roughness) {
    SurfaceDamp = 0.0; FilmDamp = 0.0; SurfaceWetShare = 0.0;   // (2026-11-21: set again below only on a filmed floor)
    FilmStanding = 0.0; SurfaceStanding = 0.0;                  // (2026-11-26 mirror puddles)
    SurfaceBloodLiquid = 0.0;                                   // (2026-12-15 BloodFluid liquid reflections)
    float amount = ReflectivityOwn(uv, depth, viewNormal, roughness);
    float mirror = saturate(abs(cb.grid3.w));
    if (cb.grid3.w < 0.0 && roughness >= 0.05) mirror = 0.0;
    if (amount <= 0.0 || SurfaceWater || SurfaceGlass || IsWeapon(uv) || SurfaceProbeOnly || SurfaceBloodLiquid > 0.001) mirror = 0.0;
    // (2026-12-01 PBR puddles) Never let the showcase Reflections.Main.Mirror slider turn rain puddles / wet ground into opaque chrome.
    mirror *= 1.0 - saturate(max(SurfaceWetShare, SurfaceStanding));
    SurfaceMirror = mirror;
    if (mirror > 0.0 && amount > 0.0 && !SurfaceWater && !IsWeapon(uv)) roughness = mix(roughness, min(roughness, DryRoughness), mirror);
    // (2026-11-20) the geometry's curvature over the pixel's footprint (NormalVarianceRoughness), after Mirror: it is the pixel's, not the material's
    // (2026-12-27) Skip raw depth-normal variance on glass: transparent glass lacks vertex normals so facet seams would spike roughness into stippled lines.
    if (cb.film.z > 0.5 && amount > 0.0 && !SurfaceWater && !IsWeapon(uv) && !SurfaceGlass) roughness = NormalVarianceRoughness(uv, depth, roughness);
    return amount;
}

// Split-sum environment BRDF (Karis's fit) with roughness-damped grazing F90 (so rough dirt/rock gets no chalky white horizon rim).
vec3 EnvironmentFresnelF0(float roughness, float NdotV, vec3 F0) {
    const vec4 c0 = vec4(-1.0, -0.0275, -0.572, 0.022);
    const vec4 c1 = vec4(1.0, 0.0425, 1.04, -0.04);
    vec4 r = roughness * c0 + c1;
    float a004 = min(r.x * r.x, exp2(-9.28 * NdotV)) * r.x + r.y;
    vec2 ab = vec2(-1.04, 1.04) * a004 + r.zw;
    float f90 = clamp(50.0 * dot(F0, vec3(0.3333)), 0.0, 1.0) * clamp(1.0 - roughness, 0.0, 1.0);
    vec3 F90 = max(vec3(f90), F0);
    return F0 * ab.x + F90 * ab.y;
}

float EnvironmentFresnel(float roughness, float NdotV) {
    return EnvironmentFresnelF0(roughness, NdotV, vec3(0.04)).x;
}

// UNOFFICIAL 2026-10-31 SkyPanorama ([Shaders.Reflections.RT]): the sky as seen (ReflectionsSkyPano.frag), hemi-octahedral, z up; below
// the horizon the horizon's (a ray that met nothing heading slightly down still ends in the far haze, not in black).
#define SkyPanoOn (cb.material2.y > 1.5)
vec3 PanoAlong(vec3 worldDir) {
    vec3 d = normalize(vec3(worldDir.xy, max(worldDir.z, 0.0)) + vec3(0.0, 0.0, 1.0e-4));
    vec3 v = d / (abs(d.x) + abs(d.y) + d.z);
    return textureLod(sampler2D(t_cloudSky, LINEAR_S), vec2(v.x + v.y, v.x - v.y) * 0.5 + 0.5, 0.0).rgb;
}

// The sky along a world direction, not faded at the horizon: the sky panorama, or the gradient with the clouds over it.
// (2026-11-24 review: shared by SkyAlong and the surroundings cube's backdrop, ReflectionsCapture.frag CubeBackdrop.)
vec3 SkyGradientAlong(vec3 worldDir) {
    if (SkyPanoOn) return PanoAlong(worldDir);
    float up = saturate(worldDir.z);
    vec3 sky = mix(linearize(cb.horizonColor.rgb), linearize(cb.skyColor.rgb), sqrt(up));
    // UNOFFICIAL 2026-10-30 CloudSky: the clouds over that part of the sky, from the cloud sky probe (hemi-octahedral, z up), laid on as
    // the clouds' own composite lays them on the screen (sky x transmittance + their light x brightness).
    if (cb.material2.y > 0.5 && worldDir.z > 0.0) {
        vec3 v = worldDir / (abs(worldDir.x) + abs(worldDir.y) + worldDir.z);
        vec4 clouds = textureLod(sampler2D(t_cloudSky, LINEAR_S), vec2(v.x + v.y, v.x - v.y) * 0.5 + 0.5, 0.0);
        sky = sky * clouds.a + clouds.rgb * cb.material2.z;
    }
    return sky;
}

// The sky along a world direction (below the horizon, nothing). (2026-10-31: the panorama keeps the old fallbacks' horizon fade.)
vec3 SkyAlong(vec3 worldDir) {
    return SkyGradientAlong(worldDir) * smoothstep(0.0, 0.15, worldDir.z);
}

// Karis's reversible compression for averaging HDR samples: c / (1 + luminance), and back.
vec3 Tame(vec3 c) { return c / (1.0 + dot(c, vec3(0.2126, 0.7152, 0.0722))); }
vec3 Untame(vec3 t) {
    t = max(t, vec3(0.0));
    return t / max(1.0 - dot(t, vec3(0.2126, 0.7152, 0.0722)), 1.0 / (1.0 + BrightestReflection));
}

// World direction through texel st (-1..1, s right, t down) of a cube face, in Direct3D's face order and layout.
vec3 FaceDirection(float face, vec2 st) {
    if (face < 0.5) return vec3(1.0, -st.y, -st.x);
    if (face < 1.5) return vec3(-1.0, -st.y, st.x);
    if (face < 2.5) return vec3(st.x, 1.0, st.y);
    if (face < 3.5) return vec3(st.x, -1.0, -st.y);
    if (face < 4.5) return vec3(st.x, -st.y, 1.0);
    return vec3(-st.x, -st.y, -1.0);
}

// mul(float4(w, 0.0), TESR_ViewTransform).xyz
vec3 WorldToViewDir(vec3 w) { return (cb.viewTransform * vec4(w, 0.0)).xyz; }

// The reflection cube along a world direction, blurred for the roughness: rgb colour, a how much of it was ever seen.
// (2026-11-27 cube-visible) the mip for a roughness: with CubeStrength k above 1, smooth surfaces (up to roughness 0.2) read k times
// sharper, back to the plain lod in a straight ramp by 0.5, so rough dry ground keeps its blur (Includes/LiveCube.hlsl the same rule).
// The share (EnvAlong's a) is never above the cube's own.
float CubeLod(float roughness) {
    float sharpen = 1.0 / max(CubeStrength, 1.0);
    return roughness * CubeLastMip * mix(sharpen, 1.0, saturate((roughness - 0.2) / 0.3));
}

// Frostbite/UE4 specular dominant direction shift toward N by roughness so rough cubemap reads stay physically grounded.
vec3 SpecularDominantDir(vec3 N, vec3 R, float roughness) {
    float s = saturate(1.0 - roughness);
    return normalize(mix(N, R, s * (sqrt(s) + roughness)));
}

vec4 EnvAlong(vec3 worldDir, float roughness) {
    float lod = CubeLod(roughness);
    vec4 sharp = textureLod(samplerCube(t_env, MIP_S), worldDir, lod);
    vec4 coarse = textureLod(samplerCube(t_env, MIP_S), worldDir, min(lod + 2.0, CubeLastMip));
    vec4 m = sharp + coarse * (1.0 - saturate(sharp.a));
    return vec4(m.rgb / max(m.a, 1.0e-4), saturate(m.a) * saturate(CubeStrength));
}

// ---- The light grid (AmbientLight's GridBounce) as the far / off-screen fallback ----
const float GridX = 32.0, GridY = 32.0, GridZ = 16.0;
const float GridAlbedo = 0.4;   // a typical surface (desert ground, plaster) for the ambient share
const float GridIrradianceScale = 1.5;   // AmbientLight's GridBounce reads the grid x 1.5 (its spreading loses light)
vec4 GridShBasis(vec3 d) { return vec4(0.282095, 0.488603 * d); }
vec2 GridCellUV(vec3 c) { return (vec2(fmodHlsl(c.z, 4.0), floor(c.z / 4.0)) * 32.0 + c.xy + 0.5) / vec2(256.0, 128.0); }

// 1 where the top-down ortho map has something above the camera-relative point p, 0 in the open or outside the map's square.
float CoveredAt(vec3 p) {
    vec4 m = cb.shadowOrtho * vec4(p, 1.0);
    m.xyz /= m.w;
    if (abs(m.x) > 1.0 || abs(m.y) > 1.0 || m.z < 0.0 || m.z > 1.0) return 0.0;
    float top = textureLod(sampler2D(t_ortho, POINT_S), vec2(m.x * 0.5 + 0.5, m.y * -0.5 + 0.5), 0.0).r;
    vec3 depthAxis = vec3(cb.shadowOrtho[0][2], cb.shadowOrtho[1][2], cb.shadowOrtho[2][2]);
    float perUnit = length(depthAxis) / max(abs(cb.shadowOrtho[3][3]), 1.0e-6);
    return top < m.z - max(RoofMargin * perUnit, 0.0001) ? 1.0 : 0.0;
}

// (2026-11-26 mirror puddles) the screen trace's ray, from camera-relative start along worldR, goes up into open sky: nothing above it in the
// top-down ortho map at 64, 256, 1024 and 4096 units out (a building or a tree beside the puddle covers some of those points). Such a
// near-mirror ray then takes the sky panorama (the sky as drawn) instead of the surroundings cube, as Resolve's RT misses do: the cube is a
// small copy of the screen and showed the sky overhead as hard blocks of cloud in a mirror puddle (bench run 20261126-200637-slotA: gone
// while the cube refilled after a reset). Needs the ortho map (RoofMaskOn); without it the cube stays first.
bool OpenSkyAlong(vec3 start, vec3 worldR) {
    if (RoofMaskOn < 0.5) return false;
    for (int k = 0; k < 4; k++)
        if (CoveredAt(start + worldR * (64.0 * exp2(2.0 * float(k)))) > 0.5) return false;
    return true;
}
// The share of a ray's missing reflection the panorama takes first (0: the old order, cube / grid / sky).
// (2026-12-01) Disabled when the 3D world cubemap is active (CubeOn > 2.5): the 3D world cube already fills open sky from the fixed
// SkyPanorama backdrop while occluding it cleanly with 3D world geometry, eliminating the hard 90-degree ortho-box cutout seam.
float OpenSkyShare(vec3 start, vec3 worldR, float roughness) {
    if (CubeOn > 2.5) return 0.0;
    if (!SkyPanoOn || SkyFallback <= 0.0 || worldR.z < 0.05 || roughness >= 0.15 || !OpenSkyAlong(start, worldR)) return 0.0;
    return (1.0 - smoothstep(0.05, 0.15, roughness)) * smoothstep(0.05, 0.15, worldR.z);
}

// UNOFFICIAL 2026-10-30 (RT hit shading, HitAmbientGrid): the light arriving at camera-relative point p on a surface facing worldN, from
// the grid's cell there (one trilinear read); a: how far inside the grid p is (0 outside).
vec4 GridIrradianceAt(vec3 p, vec3 worldN) {
    float size = cb.grid.w;
    vec3 dims = vec3(GridX, GridY, GridZ);
    vec3 g = (p - cb.grid.xyz) / size - 0.5;
    vec3 edge = min(g + 0.5, dims - 0.5 - g);
    float fade = saturate(min(min(edge.x, edge.y), edge.z) / 2.0);
    if (fade <= 0.0) return vec4(0.0);
    g = clamp(g, vec3(0.0), dims - 1.0);
    float z0 = floor(g.z), z1 = min(z0 + 1.0, GridZ - 1.0);
    vec4 sh = mix(textureLod(sampler2D(t_gridLight, LINEAR_S), GridCellUV(vec3(g.xy, z0)), 0.0),
        textureLod(sampler2D(t_gridLight, LINEAR_S), GridCellUV(vec3(g.xy, z1)), 0.0), g.z - z0);
    float light = max(dot(sh, GridShBasis(-worldN)), 0.0);
    vec3 hue = vec3(1.0);
    if (cb.grid2.z > 0.5) {
        vec4 colour = textureLod(sampler2D(t_gridColor, LINEAR_S), GridCellUV(vec3(g.xy, floor(g.z + 0.5))), 0.0);
        if (colour.a > 1.0e-5) { hue = max(colour.rgb / colour.a, 0.0); hue = min(hue / max(luma(hue), 1.0e-4), 3.0); }
    }
    return vec4((light * GridIrradianceScale + cb.grid3.rgb) * hue * cb.grid2.y, fade);   // light arriving (the hit multiplies by its albedo)
}

// The light reaching a surface at camera-relative position start from world direction worldR, out of the grid.
vec4 GridAlong(vec3 start, vec3 worldR) {
    float size = cb.grid.w;
    vec3 dims = vec3(GridX, GridY, GridZ);
    vec4 toward = GridShBasis(-worldR);
    float light = 0.0, weight = 0.0, inside = 0.0, covered = 0.0;
    vec4 colour = vec4(0.0);
    bool open = true;   // nothing met yet along the ray (the ortho map's test)
    for (float k = 0.0; k < 3.5; k += 1.0) {
        float t = size * (k < 0.5 ? 0.75 : exp2(k));   // 0.75, 2, 4, 8 cells out
        vec3 p = start + worldR * t;
        vec3 g = (p - cb.grid.xyz) / size - 0.5;
        vec3 edge = min(g + 0.5, dims - 0.5 - g);
        float fade = saturate(min(min(edge.x, edge.y), edge.z) / 2.0);
        if (open && fade > 0.0) {
            g = clamp(g, vec3(0.0), dims - 1.0);
            float z0 = floor(g.z), z1 = min(z0 + 1.0, GridZ - 1.0);
            vec4 sh = mix(textureLod(sampler2D(t_gridLight, LINEAR_S), GridCellUV(vec3(g.xy, z0)), 0.0),
                textureLod(sampler2D(t_gridLight, LINEAR_S), GridCellUV(vec3(g.xy, z1)), 0.0), g.z - z0);
            light += max(dot(sh, toward), 0.0) * fade;
            // the colour from the nearer layer (one read; HLSL round on ps_3_0 = floor(x + 0.5), g.z >= 0)
            if (cb.grid2.z > 0.5) colour += textureLod(sampler2D(t_gridColor, LINEAR_S), GridCellUV(vec3(g.xy, floor(g.z + 0.5))), 0.0) * fade;
            weight += fade;
            inside = max(inside, fade);
            if (RoofMaskOn > 0.5) {
                float c = CoveredAt(p);
                covered = max(covered, c * fade);
                open = c < 0.5;
            }
        }
    }
    if (weight <= 0.0) return vec4(0.0);
    vec3 hue = vec3(1.0);
    if (colour.a > 1.0e-5) {
        hue = max(colour.rgb / colour.a, 0.0);
        hue = min(hue / max(luma(hue), 1.0e-4), 3.0);
    }
    vec3 radiance = (light / weight * GridIrradianceScale + cb.grid3.rgb * GridAlbedo) * hue * cb.grid2.y;
    float share = inside;
    if (SkyFallback > 0.0) share *= max(covered, 1.0 - smoothstep(0.0, 0.15, worldR.z));
    return vec4(radiance, share);
}
