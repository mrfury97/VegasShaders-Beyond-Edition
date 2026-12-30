#pragma once

// UNOFFICIAL 2026-11-28 BloodFluid: Greenfield FP32 Vulkan Compute viscous blood fluid simulation
// + Deferred G-buffer injection + Post-lighting 3D Brutal-Doom gore jets/bursts/lens splatters:
//   - Compute\BloodCapture.spv : static/terrain G-buffer height capture (classes 1 & 4 only)
//   - Compute\BloodSim.spv     : 3-substep equilibrium-clamped FP32 thin-film PDE + wakes
//   - Compute\BloodApply.spv   : pre-lighting G-buffer surface blood (pools, walls/drips, bootprints)
//   - Compute\BloodJets.spv    : post-lighting 3D multi-stream arterial geysers, gib bursts & lens drops

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "GpuProfiler.h"
#include "CapturedNormals.h"
#include "DeferredDepth.h"
#include "DeferredRenderer.h"
#include "DxvkCompute.h"
#include "LinearScene.h"
#include "ManyLamps.h"
#include "RenderRect.h"
#include "RtLightUnits.h"
#include "../effects/Puddles/PuddleMap.h"

namespace BloodFluid {

	inline constexpr int kMaxPatches = 256;          // 16x16 grid of 128x128 tiles in 2048x2048 persistent world atlas
	inline constexpr int kMaxGpuPatches = 64;        // Nearest/active in-frustum patches uploaded to GPU UBOs per frame
	inline constexpr int kMaxEmitters = 96;
	inline constexpr int kMaxWakes = 16;
	inline constexpr int kMaxGeysers = 16;
	inline constexpr int kMaxJetLamps = 8;
	inline constexpr int kMaxBursts = 24;
	inline constexpr int kMaxMicroSplashes = 16;
	inline constexpr int kMaxSplats = 256;
	inline constexpr int kMaxFootprints = 64;
	inline constexpr int kMaxStoredSplats = 512;
	inline constexpr int kMaxStoredFootprints = 512;
	inline constexpr int kMaxLensDrops = 24;
	inline constexpr int kMaxGibChunks = 48;
	inline constexpr int kTileSize = 128;
	inline constexpr int kAtlasDim = 2048; // 16x16 grid of 128x128 tiles
	inline constexpr float kTexelSize = 1.75f; // ~224x224 world units per patch
	inline constexpr float kGravityZ = -386.0f;
	inline constexpr UInt32 kProcessListsAddr = 0x011E0E80;

	// G-buffer/sim GPU resources
	inline IDirect3DDevice9* CreatedDevice = nullptr;
	inline ID3D9NvrExtPipeline* CapturePipe = nullptr;
	inline ID3D9NvrExtPipeline* SimPipe = nullptr;
	inline ID3D9NvrExtPipeline* ApplyPipe = nullptr;
	inline ID3D9NvrExtPipeline* JetsPipe = nullptr;
	inline ID3D9NvrExtBuffer* CaptureUbo = nullptr;
	inline ID3D9NvrExtBuffer* SimUbo = nullptr;
	inline ID3D9NvrExtBuffer* ApplyUbo = nullptr;
	inline ID3D9NvrExtBuffer* JetsUbo = nullptr;
	inline IDirect3DTexture9* FluidTex[2] = {};
	inline IDirect3DTexture9* GroundTex[2] = {};
	inline IDirect3DTexture9* DummyRt0Tex = nullptr;
	inline IDirect3DSurface9* DummyRt0Surf = nullptr;
	inline IDirect3DTexture9* JetsWorkTex = nullptr;
	inline IDirect3DSurface9* JetsWorkSurf = nullptr;
	inline UINT JetsWorkW = 0;
	inline UINT JetsWorkH = 0;
	inline int FluidIdx = 0;
	inline int GroundIdx = 0;
	inline bool InitTried = false;
	inline bool InitFailed = false;

	// std140 UBO structures matching BloodCapture.comp, BloodSim.comp, BloodApply.comp, BloodJets.comp
	struct GpuPatchInfo {
		float origin[4]; // ox, oy, originZ, texelSize
		float meta[4];   // slopeX, slopeY, flags (bit0 = clear), atlas slot (0..15)
	};
	static_assert(sizeof(GpuPatchInfo) == 32, "GpuPatchInfo std140 mismatch");

	struct GpuEmitter {
		float posRad[4];  // wx, wy, wz, radius
		float velRate[4]; // vx, vy, deposit rate, atlas slot
	};
	static_assert(sizeof(GpuEmitter) == 32, "GpuEmitter std140 mismatch");

	struct GpuWake {
		float posRad[4]; // wx, wy, wz, radius
		float velStr[4]; // vx, vy, splash strength, atlas slot
	};
	static_assert(sizeof(GpuWake) == 32, "GpuWake std140 mismatch");

	struct GpuGeyser {
		float originAge[4]; // xyz = stump world pos, w = age (s)
		float velPress[4];  // xyz = initial ballistic velocity, w = pressure scale
		float meta[4];      // gravity, streamRadius, heartbeat phase, duration (s)
	};
	static_assert(sizeof(GpuGeyser) == 48, "GpuGeyser std140 mismatch");

	struct GpuBurst {
		float originAge[4]; // xyz = burst world pos, w = age (s)
		float dirPower[4];  // xyz = bias direction, w = power/radius scale
		float meta[4];      // duration (s), seed, gore chunk speed, mist intensity
		float color[4];     // linear blood RGB, 1
	};
	static_assert(sizeof(GpuBurst) == 64, "GpuBurst std140 mismatch");

	struct GpuSplat {
		float originRad[4]; // xyz = blast origin, w = cone end radius
		float dirReach[4];  // xyz = normalized blast dir, w = max reach
		float ageMeta[4];   // age, seed, strength, maxDripLength
		float color[4];     // linear blood RGB, 1
	};
	static_assert(sizeof(GpuSplat) == 64, "GpuSplat std140 mismatch");

	struct GpuFootprint {
		float posYaw[4]; // xyz = world foot center, w = yaw radians
		float meta[4];   // wetness, age, side (-1/+1), scale
		float color[4];  // linear blood RGB, 1
	};
	static_assert(sizeof(GpuFootprint) == 48, "GpuFootprint std140 mismatch");

	struct GpuLensDrop {
		float uvRad[4]; // u, v, radius, aspect
		float meta[4];  // age, maxAge, seed, dripLen
		float color[4]; // linear blood RGB, 1
	};
	static_assert(sizeof(GpuLensDrop) == 48, "GpuLensDrop std140 mismatch");

	struct GpuGibChunk {
		float posRad[4];    // world x, y, z, bounding radius (<0 = settled)
		float rotFade[4];   // euler rot x, y, z, opacity fade (0..1)
		float scaleSeed[4]; // semi-axes x, y, z, abs=seed (<0 exposes bone tip)
		float velTrail[4];  // world velocity x, y, z, w = airborne flag (>0.5)
		float color[4];     // linear blood RGB, 1
	};
	static_assert(sizeof(GpuGibChunk) == 80, "GpuGibChunk std140 mismatch");

	struct GpuMicroSplash {
		float originAge[4]; // xyz = foot impact world pos, w = age (s)
		float dirPower[4];  // xy = walker horizontal vel dir, z = launch speed scale, w = signed strength (>0 water, <0 blood)
		float color[4];     // rgb = blood hue (or water tint), w = decal level
		float meta[4];      // x = duration (s), y = seed, z = radial crown mode (0=step, 1=landing), w = 0
	};
	static_assert(sizeof(GpuMicroSplash) == 64, "GpuMicroSplash std140 mismatch");

	struct CapturePush {
		UINT pointSampler;
		UINT pad0, pad1, pad2;
	};
	struct CaptureConstants {
		int   viewport[4];
		int   counts[4]; // x = activeCount, y = geyserCount, z = bMovieMode, w = 0
		float cam[6][4];
		float world[4];  // xyz = camPos, w = depthMode
		float simDt[4];  // x = dt, y = poolVol, z = 0, w = 0
		GpuPatchInfo patches[kMaxGpuPatches];
		GpuGeyser    geysers[kMaxGeysers];
		float        patchColor[kMaxGpuPatches][4];
		float        geyserColor[kMaxGeysers][4];
	};
	static_assert(sizeof(CaptureConstants) == 4256, "CaptureConstants layout mismatch");

	struct SimConstants {
		float simParams[4];  // dtSub, spreadSpeed, viscosity, dryTime
		float simParams2[4]; // pinStrength, heightScale, activeCount, emitterCount
		float simParams3[4]; // wakeCount, bMovieMode, 0, 0
		GpuPatchInfo patches[kMaxGpuPatches];
		GpuEmitter emitters[kMaxEmitters];
		GpuWake wakes[kMaxWakes];
	};
	static_assert(sizeof(SimConstants) == 5680, "SimConstants layout mismatch");

	struct ApplyPush {
		UINT pointSampler;
		UINT linearSampler;
		UINT noiseSampler;
		UINT pad0;
	};
	struct ApplyConstants {
		int   viewport[4];
		int   texSize[4];  // w, h, activePatchCount, debugView
		int   counts2[4];  // 0, splatCount, footprintCount, bMovieMode
		float cam[6][4];
		float world[4];    // xyz = camPos, w = isExterior
		float params[4];   // strength, meniscus, fadeStart, fadeEnd
		float params2[4];  // dryTime, timeSec, wallSplatScale, 0
		float gamma[4];    // gamma, 1/gamma, isLinear, depthMode
		float ambient[4];
		float skySH[9][4];
		GpuPatchInfo patches[kMaxGpuPatches];
		GpuSplat     splats[kMaxSplats];
		GpuFootprint footprints[kMaxFootprints];
		float        patchColor[kMaxGpuPatches][4];
		// (2026-12-09, pool sheen) the sun glint on pools, with the jets' sun shadow (same sources as JetsConstants)
		float sunDir[4];             // toSun.xyz, w = sun valid (exterior)
		float sunColor[4];           // linear sun radiance
		float sheen[4];              // x = Sheen setting
		float shadowNear[16];
		float shadowMiddle[16];
		float shadowNearCenter[4];
		float shadowMiddleCenter[4];
		float shadowInfo[4];         // as JetsConstants
		float footShape[4];          // UNOFFICIAL 2026-12-09 Footprints: TESR_FootShapeData (x left, y right sole ready, z span, w on)
	};
	static_assert(sizeof(ApplyConstants) == 23136, "ApplyConstants layout mismatch");

	struct JetsPush {
		UINT pointSampler;
		UINT noiseSampler;
		UINT linearSampler;
		UINT pad1;
	};
	struct JetsConstants {
		int   viewport[4];
		int   counts[4];   // geyserCount, burstCount, lensCount, bMovieMode
		int   counts2[4];  // gibChunkCount, hasSpatterAtlas, isPostTonemap, stageMode (0=all, 1=world 3D, 2=lens)
		float cam[6][4];
		float world[4];    // camPos.xyz, isExterior
		float params[4];   // strength, fadeStart, fadeEnd, timeSec
		float sunDir[4];   // toSun.xyz, sunIntensity
		float sunColor[4]; // sunCol.rgb, 0
		float gamma[4];    // gamma, 1/gamma, isLinear, depthMode
		float ambient[4];
		float skySH[9][4];
		float shadowNear[16];        // TESR_ShadowCameraToLightTransformNear
		float shadowMiddle[16];      // TESR_ShadowCameraToLightTransformMiddle
		float shadowNearCenter[4];   // TESR_ShadowNearCenter
		float shadowMiddleCenter[4]; // TESR_ShadowMiddleCenter
		float shadowInfo[4];         // x = shadowBlur.x (1/atlasW), y = shadowFade.x, z = shadowActive (0/1), w = hasShadowAtlas (0/1)
		float exposureInfo[4];       // x = pivot / GT7Limit, y = strength / GT7AEStrength, z = mode (0/1), w = applyExposure (0/1)
		GpuGeyser   geysers[kMaxGeysers];
		GpuBurst    bursts[kMaxBursts];
		GpuLensDrop lensDrops[kMaxLensDrops];
		GpuGibChunk gibChunks[kMaxGibChunks];
		float       geyserColor[kMaxGeysers][4];
		int         lampCounts[4];              // x = lampCount (0..8), y = microSplashCount (0..16), zw = 0
		float       lampPosRad[kMaxJetLamps][4]; // xyz = world pos, w = radius (reach)
		float       lampCol[kMaxJetLamps][4];    // rgb = linear light color (scaled by linearScales.x), w = 0
		float       fogNear[4];                  // x = effOpacity, y = startDist, z = invRange, w = heightFalloff
		float       fogNear2[4];                 // x = sunScatter, y = noiseStrength, z = saturation, w = nightNoiseStrength
		float       fogBaseCol[4];               // rgb = baseNearCol (sRGB-linear), w = nearSunScale
		float       fogSunCol[4];                // rgb = sunColorLin (sRGB-linear), w = fogActive (0/1)
		float       fogWind[4];                  // xy = windOffset.xy, z = invNoiseScaleQuarter, w = shadowStrength
		float       fogGame[4];                  // x = gameNear, y = invSpan, z = fogPower, w = gameFogFloor strength
		float       fogGameCol[4];               // rgb = haze/volumetric fog color (sRGB-linear), w = volNightAmount
		float       fogVol[4];                   // x = nvrBase (BaseDensity*tod*night), y = nvrExtra (sunsetBump + weatherImpact*vanillaStr), z = fogStartDistance, w = volFogPower
		float       fogVol2[4];                  // x = nightExt, y = nightIns, z = 0, w = 0
		float       fogShape[4];                 // x = (-1/LayerThickness if HeightLayer else nightHeightFalloff), y = (layerBase if HeightLayer else nightMaxHeight), z = HeightInfluence, w = MinDensityFloor
		GpuMicroSplash microSplashes[kMaxMicroSplashes];
	};
	static_assert(sizeof(JetsConstants) == 9584, "JetsConstants layout mismatch");

	// UNOFFICIAL 2026-12-09 (decal colour): every blood colour is 4 floats. rgb = the hue, scaled so its brightest channel is about
	// 0.68 (the CPU merge/compare thresholds and BloodJets expect that scale); [3] = the LEVEL: the linear albedo of the brightest
	// channel of the game's blood decal (texture grey x the decal's tint, decoded as SM3005 does). BloodApply.comp draws
	// rgb / max(rgb) * level, so surface blood takes the decal's own colour and darkness instead of a made-up one.
	// (2026-12-09, owner's in-game check) the texture's own mean (0.0108) gave a near-black albedo: what showed was the ground's grey
	// sheen, a pale see-through stain. Calibrated instead on the owner's screenshot: a dense vanilla blood decal reads at about 18% of
	// the concrete's red on screen, so a pool of the game's usual tint (0.667) gets a linear red albedo of about 0.06.
	inline constexpr float kDecalTexLin = 0.146f;        // level per linear tint channel (calibrated on screen, see above)
	inline constexpr float kDefaultBloodLevel = 0.06f;   // no decal seen yet: the usual tint's level
	inline constexpr float kDefaultBloodColor[4] = { 0.68f, 0.10f, 0.10f, kDefaultBloodLevel };
	inline constexpr float kInsectBloodColor[4]  = { 0.42f, 0.66f, 0.05f, 0.0586f };   // level 0.146 x 0.66^2.2 until a decal supplies it
	inline constexpr float kGlowingBloodColor[4] = { 0.44f, 0.72f, 0.06f, 0.0710f };   // level 0.146 x 0.72^2.2
	inline float LevelScale = 1.0f;	// [Shaders.BloodFluid.Main] BrightnessExterior / BrightnessInterior, read each frame; multiplies the level where colours go to the GPU
	inline float SheenScale = 1.0f;	// [Shaders.BloodFluid.Main] SheenExterior / SheenInterior, read each frame: the pools' wet sheen (BloodApply only)
	inline float ReflectivityScale = 1.0f;	// [Shaders.BloodFluid.Main] Reflectivity (0..2), read each frame: liquid reflections via GBufferV2 + Reflections

	// Copies all 4 floats (hue + level): every source and destination must be a 4-float blood colour.
	inline void CopyBloodColor(float dst[4], const float src[4]) {
		dst[0] = src[0]; dst[1] = src[1]; dst[2] = src[2]; dst[3] = src[3];
	}
	// Level for a hue that has no decal behind it (path keywords): the hue's max treated as the tint, 0.0108 x max^2.2.
	inline float HueOnlyLevel(const float c[3]) {
		const float mx = (std::max)(c[0], (std::max)(c[1], c[2]));
		return kDecalTexLin * powf(std::clamp(mx, 0.0f, 1.0f), 2.2f);
	}
	// A colour changed enough to re-colour this actor's live blood: hue as before, or the level by more than 10%.
	inline bool BloodColorChanged(const float a[4], const float b[4]) {
		return (fabsf(a[0] - b[0]) + fabsf(a[1] - b[1]) + fabsf(a[2] - b[2])) > 0.05f ||
			fabsf(a[3] - b[3]) > 0.1f * (std::max)(a[3], b[3]);
	}
	inline float ColorDiffL1(const float a[3], const float b[3]) {
		return fabsf(a[0] - b[0]) + fabsf(a[1] - b[1]) + fabsf(a[2] - b[2]);
	}

	// Patch slot state (indexed 0..63; slot i occupies tile (i&7, i>>3) in the 1024x1024 atlases)
	struct PatchSlot {
		bool   active = false;
		bool   needsClear = false;
		UInt32 spaceKey = 0;
		float  ox = 0.0f, oy = 0.0f, originZ = 0.0f;
		float  slopeX = 0.0f, slopeY = 0.0f;
		float  color[4] = { 0.68f, 0.02f, 0.015f, kDefaultBloodLevel };
		double bornAt = 0.0;
		double lastEmitAt = 0.0;
		double lastSeenAt = 0.0;
		double wetSince = 0.0;
	};
	inline PatchSlot Patches[kMaxPatches] = {};

	struct GeyserState {
		bool   active = false;
		UInt32 refID = 0;
		int    limbIdx = 0;
		bool   isHead = false;
		double startAt = 0.0;
		double duration = 11.0;
		float  origin[3] = {};
		float  groundZ = 0.0f;
		float  groundSlope[2] = {};
		float  dir[3] = {};
		float  launchSpeed = 160.0f;
		float  phase = 0.0f;
		int    patchSlot = -1;
		float  color[4] = { 0.68f, 0.02f, 0.015f, kDefaultBloodLevel };
	};

	struct BurstState {
		UInt32 ownerRefID = 0;
		double startAt = 0.0;
		double duration = 0.95;
		float  origin[3] = {};
		float  dir[3] = {};
		float  power = 1.0f;
		float  speed = 210.0f;
		float  mist = 1.0f;
		float  seed = 0.0f;
		float  color[4] = { 0.68f, 0.02f, 0.015f, kDefaultBloodLevel };
	};

	struct GibChunkState {
		UInt32 ownerRefID = 0;
		double bornAt = 0.0;
		double settledAt = -1.0;
		float  stayDur = 5.5f;
		float  pos[3] = {};
		float  vel[3] = {};
		float  rot[3] = {};
		float  angVel[3] = {};
		float  scale[3] = {};
		float  groundZ = 0.0f;
		float  slopeX = 0.0f, slopeY = 0.0f;
		float  refX = 0.0f, refY = 0.0f;
		float  seed = 0.0f;
		int    bounces = 0;
		bool   hasBone = false;
		bool   sliding = false;
		float  trailWidth = 0.0f; // 0 = no ground smear, 0.30..1.45 = thin streak to thick juicy smear
		float  skidDist = 0.0f;
		UInt32 spaceKey = 0;
		float  color[4] = { 0.68f, 0.02f, 0.015f, kDefaultBloodLevel };
	};

	struct BloodBlobState {
		UInt32 ownerRefID = 0;
		float  pos[3] = {};
		float  vel[3] = {};
		float  groundZ = 0.0f;
		float  slopeX = 0.0f, slopeY = 0.0f;
		float  refX = 0.0f, refY = 0.0f;
		float  radius = 7.0f;
		float  volume = 0.65f;
		float  seed = 0.0f;
		bool   spatterOnly = false;
		bool   addSpatter = true;
		UInt32 spaceKey = 0;
		double bornAt = 0.0;
		double landedAt = -1.0;
		float  spreadDur = 0.0f;
		int    patchSlot = -1;
		float  color[4] = { 0.68f, 0.02f, 0.015f, kDefaultBloodLevel };
	};

	struct LensDropState {
		UInt32 ownerRefID = 0;
		double bornAt = 0.0;
		double maxAge = 4.5;
		float  u = 0.5f, v = 0.5f, rad = 0.02f;
		float  seed = 0.0f;
		float  dripLen = 0.12f;
		float  color[4] = { 0.68f, 0.02f, 0.015f, kDefaultBloodLevel };
	};

	struct SplatState {
		UInt32 ownerRefID = 0;
		double bornAt = 0.0;
		UInt32 spaceKey = 0;
		float  origin[3] = {};
		float  dir[3] = {};
		float  radius = 40.0f;
		float  reach = 110.0f;
		float  seed = 0.0f;
		float  strength = 1.0f;
		float  maxDrip = 75.0f;
		float  color[4] = { 0.68f, 0.02f, 0.015f, kDefaultBloodLevel };
	};

	struct FootprintState {
		double bornAt = 0.0;
		UInt32 spaceKey = 0;
		float  pos[3] = {};
		float  yaw = 0.0f;
		float  wetness = 0.0f;
		float  side = 1.0f;
		float  scale = 1.0f;
		int    style = 0; // 0=CombatBoot, 1=PowerArmor, 2=Dress/Cowboy, 3=Barefoot, 4=CreaturePaw
		float  color[4] = { 0.68f, 0.02f, 0.015f, kDefaultBloodLevel };
	};

	struct FootwearCacheEntry {
		int    style = 0;
		float  scaleMul = 1.0f;
		double checkedAt = -1e9;
	};
	inline std::unordered_map<UInt32, FootwearCacheEntry> FootwearCache;

	struct WetZone {
		float  x = 0.0f, y = 0.0f, z = 0.0f;
		float  radius = 28.0f;
		double expireAt = 0.0;
		int    patchSlot = -1;
		UInt32 spaceKey = 0;
		float  color[4] = { 0.68f, 0.02f, 0.015f, kDefaultBloodLevel };
	};

	struct WalkerState {
		double seenAt = 0.0;
		float  lastPos[3] = {};
		bool   hasLast = false;
		float  wetBoots = 0.0f;
		float  stepAccum = 0.0f;
		float  nextSide = 1.0f;
		float  lastYaw = 0.0f;
		float  lastVz = 0.0f;
		bool   wasFalling = false;
		double lastAudioAt = -10.0;
		float  color[4] = { 0.68f, 0.02f, 0.015f, kDefaultBloodLevel };
	};

	struct MicroSplashState {
		double startAt = 0.0;
		double duration = 0.48;
		float  origin[3] = {};
		float  dir[2] = {};
		float  speedScale = 1.0f;
		float  signedStrength = 1.0f; // >0 = clear water puddle, <0 = wet blood pool
		float  radialMode = 0.0f;     // 0 = directional footstep kick, 1 = 360 jump landing
		float  seed = 0.0f;
		float  color[4] = { 0.68f, 0.02f, 0.015f, kDefaultBloodLevel };
	};

	// Actor & skeleton state
	struct RawActor {
		UInt32 refID = 0;
		UInt32 baseFormID = 0;
		UInt32 lifeState = 0;
		UInt32 criticalStage = 0;
		UInt8  creatureType = 0xFF;
		UInt32 materialType = 6;
		int    footStyle = 0;
		float  footScale = 1.0f;
		bool   bleeds = false;
		bool   disintegrated = false;
		bool   isGlowing = false;
		bool   hasFormBloodColor = false;
		bool   hasBody = false;
		float  formBloodColor[4] = { 0.68f, 0.02f, 0.015f, kDefaultBloodLevel };
		float  worldPos[3] = {};
		float  rotZ = 0.0f;	// UNOFFICIAL 2026-12-09 Footprints: the actor's facing (rot.z), for its prints' heading
		float  boundCenter[3] = {};
		float  spine[3] = {};
		float  boundRadius = 0.0f;
		float  minZ = 1e30f;
		float  groundZ = 0.0f;
		float  groundSlope[2] = {};
		UInt16 dismembered = 0;
		float  partPos[16][3] = {};
		float  partAxis[16][3] = {};
		bool   partFound[16] = {};
		// UNOFFICIAL 2026-12-09 (geyser log): the node each stump matched (copied: the walk cache outlives the node) and how:
		// 1 exact name, 2 substring, 3 head fallback (no neck); +8 = placed at the stored cut-joint offset (partRest, round 2).
		char   partNode[16][20] = {};
		UInt8  partMatch[16] = {};
		float  partRest[16][3] = {};	// the stored offset used, in the parent node's space (log only)
	};

	struct FormBloodInfo {
		bool   bleeds = true;
		bool   hasColor = false;
		UInt8  creatureType = 0xFF;
		UInt32 materialType = 6;
		float  color[4] = { 0.68f, 0.02f, 0.015f, kDefaultBloodLevel };
	};

	struct WalkCache {
		float center[3] = {};
		float radius = 0.0f;
		UInt16 dismembered = 0;
		double time = -1e9;
		RawActor result;
	};

	struct BodyState {
		bool   seenAlive = false;
		bool   bleedArmed = false;
		bool   deathBurstDone = false;
		bool   totalGibDone = false;
		bool   suppressed = false;
		bool   hasBloodColor = false;
		double deadAt = -1.0;
		double seenAt = 0.0;
		int    patchSlot = -1;
		float  lastPos[3] = {};
		float  smoothVel[2] = {};
		bool   hasLastPos = false;
		float  bloodColor[4] = { 0.68f, 0.02f, 0.015f, kDefaultBloodLevel };
		UInt16 dismemberMask = 0;
		double limbCutAt[16] = {};
	};

	inline std::unordered_map<UInt32, WalkCache> Walks;
	inline std::unordered_map<UInt32, BodyState> Bodies;
	inline std::unordered_map<UInt32, WalkerState> Walkers;
	inline std::unordered_map<UInt32, FormBloodInfo> FormBloodCache;
	inline std::unordered_map<UInt32, std::array<float, 4>> SpeciesBloodColor;	// hue + level (CopyBloodColor)
	inline std::unordered_map<void*, std::array<float, 5>> BloodTexSetCache;	// hue + level, [4] = 0 not blood, 1 blood, 2 blood with a path colour
	inline std::vector<GeyserState> Geysers;
	inline std::vector<BurstState> Bursts;
	inline std::vector<MicroSplashState> MicroSplashes;
	inline std::vector<GibChunkState> GibChunks;
	inline std::vector<BloodBlobState> BloodBlobs;
	inline std::vector<LensDropState> LensDrops;
	inline std::vector<SplatState> Splats;
	inline std::vector<FootprintState> Footprints;
	inline std::vector<WetZone> WetZones;
	inline size_t SplatWriteCursor = 0;
	inline size_t FootprintWriteCursor = 0;
	inline size_t LensWriteCursor = 0;
	inline size_t GibWriteCursor = 0;
	inline size_t SplashWriteCursor = 0;

	// Per-frame handoff from Apply() (pre-lighting) to ApplyJets() (pre/post-tonemap)
	struct PendingJetsFrame {
		bool valid = false;
		bool worldDone = false;
		bool isExterior = false;
		bool bMovie = false;
		float strength = 1.0f;
		float maxDist = 1800.0f;
		float depthMode = 0.0f;
		float timeSec = 0.0f;
		float camPos[3] = {};
		RECT  box = {};
		UINT  texW = 0, texH = 0;
		D3DXVECTOR4 camFrame[6] = {};
		float sunDir[4] = {};
		float sunColor[4] = {};
		float ambient[4] = {};
		float skySH[9][4] = {};
		float shadowNear[16] = {};
		float shadowMiddle[16] = {};
		float shadowNearCenter[4] = {};
		float shadowMiddleCenter[4] = {};
		float shadowInfo[4] = {};
		float exposureInfo[4] = {};
		int   lampCount = 0;
		float lampPosRad[kMaxJetLamps][4] = {};
		float lampCol[kMaxJetLamps][4] = {};
		IDirect3DBaseTexture9* depthBind = nullptr;
		IDirect3DBaseTexture9* shadowAtlasTex = nullptr;
		IDirect3DBaseTexture9* avgLumaTex = nullptr;
		std::vector<GpuGeyser>             geysers;
		std::vector<std::array<float, 4>>  geyserColors;
		std::vector<GpuBurst>              bursts;
		std::vector<GpuMicroSplash>        microSplashes;
		std::vector<GpuGibChunk>           gibChunks;
		std::vector<GpuLensDrop>           lensDrops;
	};
	inline PendingJetsFrame PendingJets;

	inline double SimClock = 0.0;
	inline double LastRealClock = -1.0;
	inline double LastPruneClock = -1.0;
	inline double LastGameDays = -1.0;
	inline float  ClockCheckGameHour = -1.0f;
	inline double ClockCheckGameDays = -1.0;
	inline double ClockCheckRealAccum = 0.0;
	inline bool   GameClockFrozen = false;
	inline UInt32 LastSpaceKey = 0;
	inline bool HasSpaceKey = false;
	inline bool LastExterior = false;
	inline bool HasLastCam = false;
	inline float LastCamPos[3] = {};

	// Intact parent stump bone still attached to the ragdoll torso for each FNV dismemberment bit.
	// Note: bit indices map 1:1 with BSExtraData kExtraData_DismemberedLimbs flags.
	inline const char* const kStumpNode[16] = {
		nullptr,
		"Bip01 Neck",        // 1:  Head1
		"Bip01 Neck",        // 2:  Head2
		"Bip01 L Clavicle",  // 3:  L UpperArm
		"Bip01 L UpperArm",  // 4:  L Forearm
		"Bip01 R Clavicle",  // 5:  R UpperArm
		"Bip01 R UpperArm",  // 6:  R Forearm
		"Bip01 Pelvis",      // 7:  L Thigh
		"Bip01 L Thigh",     // 8:  L Calf
		"Bip01 L Calf",      // 9:  L Foot
		"Bip01 Pelvis",      // 10: R Thigh
		"Bip01 R Thigh",     // 11: R Calf
		"Bip01 R Calf",      // 12: R Foot
		"Bip01 Neck",        // 13: Brain
		nullptr, nullptr
	};

	// Distal offset (world units) along the intact stump bone axis to reach the open cut wound.
	// (2026-12-09 round 2: only when no cut-joint offset was stored, see LimbRest.)
	inline constexpr float kStumpDistal[16] = {
		0.0f, 6.5f, 6.5f, 7.5f, 14.5f, 7.5f, 14.5f, 6.5f, 18.5f, 16.5f, 6.5f, 18.5f, 16.5f, 6.5f, 0.0f, 0.0f
	};

	// Anatomical limb chain group (0=Head, 1=L-Arm, 2=R-Arm, 3=L-Leg, 4=R-Leg) for deduplication.
	inline constexpr int kLimbGroup[16] = {
		-1, 0, 0, 1, 1, 2, 2, 3, 3, 3, 4, 4, 4, 0, -1, -1
	};

	// UNOFFICIAL 2026-12-09 round 2 (owner: "geysers come out of the giblets"). The joint each cut bit severs: it and its children
	// leave with the giblet, its parent (kStumpNode) stays on the body. Actor_DismemberLimb (FNV 0x008B52A0, read in the decomp, no code
	// taken) collects the limb part's bone nodes (CollectLimbBones, "MAX_LIMB_BONES"), clones the part into a new node attached last
	// under the actor's root (UpdateDismemberedLimbs finds these by the "DismemberedLimb" prefix) and throws it with an impulse. Inferred,
	// not confirmed: the clone carries copies of the limb's bones, and our depth-first walk (last child first) met the giblet's
	// "Bip01 L Thigh" before the body's; that fits the owner's 12-09 log (spurt at the Thigh node, riding on the gib). Either way the
	// parent bone never belongs to the giblet, so the spurt is placed from it.
	inline const char* const kCutChildNode[16] = {
		nullptr,
		"Bip01 Head",        // 1:  Head1 (2 and 13 collapse onto 1)
		nullptr,
		"Bip01 L UpperArm",  // 3:  L UpperArm, parent L Clavicle
		"Bip01 L Forearm",   // 4:  L Forearm, parent L UpperArm
		"Bip01 R UpperArm",  // 5
		"Bip01 R Forearm",   // 6
		"Bip01 L Thigh",     // 7:  L Thigh, parent Pelvis
		"Bip01 L Calf",      // 8:  L Calf, parent L Thigh
		"Bip01 L Foot",      // 9:  L Foot, parent L Calf
		"Bip01 R Thigh",     // 10
		"Bip01 R Calf",      // 11
		"Bip01 R Foot",      // 12
		nullptr, nullptr, nullptr
	};

	// UNOFFICIAL 2026-12-09 round 7 (owner: geysers sometimes do not follow the logical direction): the next joint down the cut limb.
	// Cut joint -> this node is the line the lost limb ran along, so the spurt leaves the stump where the limb was (a thigh cut points
	// down the leg, not sideways out of the pelvis along the pelvis -> hip offset that round 2 used).
	inline const char* const kCutGrandNode[16] = {
		nullptr,
		nullptr,             // 1:  Head (the neck -> head offset already points out of the neck)
		nullptr,
		"Bip01 L Forearm",   // 3:  L UpperArm -> elbow
		"Bip01 L Hand",      // 4:  L Forearm -> wrist
		"Bip01 R Forearm",   // 5
		"Bip01 R Hand",      // 6
		"Bip01 L Calf",      // 7:  L Thigh -> knee
		"Bip01 L Foot",      // 8:  L Calf -> ankle
		"Bip01 L Toe0",      // 9:  L Foot -> toes
		"Bip01 R Calf",      // 10
		"Bip01 R Foot",      // 11
		"Bip01 R Toe0",      // 12
		nullptr, nullptr, nullptr
	};

	// Where each cut joint sits in its parent's own space, recorded while that limb chain is whole. After the cut the spurt sits at
	// parent world transform x this offset (the stump end on the body) and leaves along it, so it follows the body, never the giblet.
	// Bone offsets are skeleton constants, so living actors are recorded too (a kill shot cuts the limb before the first corpse walk).
	struct LimbRest {
		float  off[16][3] = {};	// child origin in the parent's local space (parent world scale removed)
		bool   have[16] = {};
		float  dir[16][3] = {};	// round 7: cut joint -> next joint down the limb, in the parent's local space (unit length)
		bool   haveDir[16] = {};
		double time = -1e9;
	};
	inline std::unordered_map<UInt32, LimbRest> LimbRests;
	inline double WalkClock = 0.0;	// ReadActors' clock, for LimbRest.time

	inline bool IsGibContainerName(const char* name) {
		return name && _strnicmp(name, "DismemberedLimb", 15) == 0;
	}

	// Per walk: the exact-name parent and child nodes of every cut bit, outside any giblet.
	struct LimbNodeHits {
		const NiTransform* parent[16] = {};
		const NiTransform* child[16] = {};
		const NiTransform* grand[16] = {};
	};

	inline void MatchLimbNodes(const char* name, NiAVObject* obj, LimbNodeHits& hits) {
		for (int k = 1; k <= 12; k++) {
			if (!kCutChildNode[k]) continue;
			if (!hits.parent[k] && strcmp(name, kStumpNode[k]) == 0) hits.parent[k] = &obj->m_worldTransform;
			if (!hits.child[k] && strcmp(name, kCutChildNode[k]) == 0) hits.child[k] = &obj->m_worldTransform;
			if (kCutGrandNode[k] && !hits.grand[k] && strcmp(name, kCutGrandNode[k]) == 0) hits.grand[k] = &obj->m_worldTransform;
		}
	}

	// Records the chains with no cut bit at all (rawCut = the actor's raw dismember mask); always refreshes the entry's time, so an actor
	// without these bones is not walked again every frame.
	inline void StoreLimbRest(UInt32 refID, UInt16 rawCut, const LimbNodeHits& hits) {
		if (!refID) return;
		UInt8 cutGroups = 0;
		for (int b = 1; b < 14; b++) {
			if ((rawCut & (1u << b)) && kLimbGroup[b] >= 0) cutGroups |= (UInt8)(1u << kLimbGroup[b]);
		}
		LimbRest& r = LimbRests[refID];
		r.time = WalkClock;
		for (int k = 1; k <= 12; k++) {
			if (!kCutChildNode[k] || !hits.parent[k] || !hits.child[k]) continue;
			if (cutGroups & (1u << kLimbGroup[k])) continue;
			const NiTransform& p = *hits.parent[k];
			const NiTransform& c = *hits.child[k];
			const float d[3] = { c.pos.x - p.pos.x, c.pos.y - p.pos.y, c.pos.z - p.pos.z };
			const float invS = 1.0f / ((p.scale > 1e-3f) ? p.scale : 1.0f);
			// world = R * (s * local) + t, R = rot.data[row][col]: local = R^T * (child - parent) / s
			for (int j = 0; j < 3; j++) {
				r.off[k][j] = (p.rot.data[0][j] * d[0] + p.rot.data[1][j] * d[1] + p.rot.data[2][j] * d[2]) * invS;
			}
			r.have[k] = (d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) > 0.01f;
			r.haveDir[k] = false;
			if (hits.grand[k]) {
				const NiTransform& g = *hits.grand[k];
				const float e[3] = { g.pos.x - c.pos.x, g.pos.y - c.pos.y, g.pos.z - c.pos.z };
				float l[3];
				for (int j = 0; j < 3; j++) l[j] = p.rot.data[0][j] * e[0] + p.rot.data[1][j] * e[1] + p.rot.data[2][j] * e[2];
				const float lLen = sqrtf(l[0] * l[0] + l[1] * l[1] + l[2] * l[2]);
				if (lLen > 0.1f) {
					for (int j = 0; j < 3; j++) r.dir[k][j] = l[j] / lLen;
					r.haveDir[k] = true;
				}
			}
		}
	}

	// Living actors: a walk for the limb offsets only, at most every 5 s per actor (ReadActors).
	inline void RecordLimbRestWalk(NiAVObject* root, UInt32 refID, UInt16 rawCut) {
		NiAVObject* stack[128];
		bool stackGib[128];
		int top = 0, seen = 0;
		LimbNodeHits hits;
		stack[top] = root; stackGib[top] = false; top++;
		while (top > 0 && seen < 512) {
			--top;
			NiAVObject* obj = stack[top];
			const bool parentGib = stackGib[top];
			if (!obj) continue;
			seen++;
			NiNode* node = obj->IsNiNode();
			if (!node) continue;
			const char* name = obj->m_pcName;
			const bool inGib = parentGib || IsGibContainerName(name);
			if (!inGib && obj != root && name && name[0]) MatchLimbNodes(name, obj, hits);
			for (UInt32 i = 0; i < node->m_children.end && top < 128; i++) {
				if (node->m_children.data[i]) { stack[top] = node->m_children.data[i]; stackGib[top] = inGib; top++; }
			}
		}
		StoreLimbRest(refID, rawCut, hits);
	}

	inline UInt16 CanonicalDismemberMask(UInt16 rawMask) {
		UInt16 m = rawMask & 0x3FFEu; // clear bits 0, 14, 15
		// Collapse Head1 / Head2 / Brain onto single neck bit (1)
		if (m & ((1u << 1) | (1u << 2) | (1u << 13))) {
			m = (m & (UInt16)~((1u << 2) | (1u << 13))) | (1u << 1);
		}
		// Keep most proximal cut per limb chain
		if (m & (1u << 3)) m &= (UInt16)~(1u << 4);
		if (m & (1u << 5)) m &= (UInt16)~(1u << 6);
		if (m & (1u << 7)) m &= (UInt16)~((1u << 8) | (1u << 9));
		else if (m & (1u << 8)) m &= (UInt16)~(1u << 9);
		if (m & (1u << 10)) m &= (UInt16)~((1u << 11) | (1u << 12));
		else if (m & (1u << 11)) m &= (UInt16)~(1u << 12);
		return m;
	}

	inline bool IsTotallyGibbed(UInt16 rawMask, UInt16 fullCanonMask) {
		if ((rawMask & 1u) != 0) return true; // torso / full-body Bloody Mess explosion
		int groups = 0;
		if (fullCanonMask & (1u << 1)) groups++;
		if (fullCanonMask & ((1u << 3) | (1u << 4))) groups++;
		if (fullCanonMask & ((1u << 5) | (1u << 6))) groups++;
		if (fullCanonMask & ((1u << 7) | (1u << 8) | (1u << 9))) groups++;
		if (fullCanonMask & ((1u << 10) | (1u << 11) | (1u << 12))) groups++;
		return groups >= 3;
	}

	inline float Hash01(UInt32 x) {
		x ^= x >> 16; x *= 0x7feb352du;
		x ^= x >> 15; x *= 0x846ca68bu;
		x ^= x >> 16;
		return (float)(x & 0xFFFFFFu) / 16777216.0f;
	}

	// Two-pass ridge-regularized lower-bone plane fit for initial seed height & slope
	inline void GroundUnderBones(const float (*bones)[3], const bool* isBone, int count, const float* centre, float minZ, float* outGround) {
		outGround[0] = minZ - 1.5f;
		outGround[1] = 0.0f;
		outGround[2] = 0.0f;
		int boneCount = 0;
		for (int i = 0; i < count; i++) if (isBone[i]) boneCount++;
		if (boneCount < 6) return;

		float slope[2] = { 0.0f, 0.0f };
		bool use[160] = {};
		for (int i = 0; i < count && i < 160; i++) use[i] = isBone[i];

		for (int pass = 0; pass < 2; pass++) {
			double n = 0.0, mx = 0.0, my = 0.0, mz = 0.0;
			for (int i = 0; i < count && i < 160; i++) {
				if (!use[i]) continue;
				n += 1.0;
				mx += bones[i][0] - centre[0];
				my += bones[i][1] - centre[1];
				mz += bones[i][2];
			}
			if (n < 4.0) break;
			mx /= n; my /= n; mz /= n;

			double sxx = 0.0, sxy = 0.0, syy = 0.0, sxz = 0.0, syz = 0.0;
			for (int i = 0; i < count && i < 160; i++) {
				if (!use[i]) continue;
				const double x = (bones[i][0] - centre[0]) - mx;
				const double y = (bones[i][1] - centre[1]) - my;
				const double z = bones[i][2] - mz;
				sxx += x * x; sxy += x * y; syy += y * y;
				sxz += x * z; syz += y * z;
			}
			const double ridge = n * 100.0;
			sxx += ridge; syy += ridge;
			const double det = sxx * syy - sxy * sxy;
			if (!(det > 1e-6)) break;

			slope[0] = (float)((sxz * syy - syz * sxy) / det);
			slope[1] = (float)((syz * sxx - sxz * sxy) / det);
			const float steep = sqrtf(slope[0] * slope[0] + slope[1] * slope[1]);
			if (steep > 0.6f) {
				slope[0] *= 0.6f / steep;
				slope[1] *= 0.6f / steep;
			}
			if (pass > 0) break;

			const float level = (float)mz - slope[0] * (float)mx - slope[1] * (float)my;
			for (int i = 0; i < count && i < 160; i++) {
				use[i] = isBone[i] && (bones[i][2] - (level + slope[0] * (bones[i][0] - centre[0]) + slope[1] * (bones[i][1] - centre[1]))) <= 0.0f;
			}
		}

		float lowest = 1e30f;
		for (int i = 0; i < count && i < 160; i++) {
			const float d = bones[i][2] - slope[0] * (bones[i][0] - centre[0]) - slope[1] * (bones[i][1] - centre[1]);
			if (d < lowest) lowest = d;
		}
		if (!(lowest < 1e29f)) return;
		outGround[0] = lowest - 1.5f;
		outGround[1] = slope[0];
		outGround[2] = slope[1];
	}

	inline bool ContainsLowerSubstr(const char* str, const char* needle) {
		if (!str || !needle || !needle[0]) return false;
		const size_t nLen = strlen(needle);
		for (const char* p = str; *p; p++) {
			size_t i = 0;
			while (i < nLen && p[i] && (char)tolower((unsigned char)p[i]) == needle[i]) i++;
			if (i == nLen) return true;
		}
		return false;
	}

	inline bool IsRobotNodeName(const char* name) {
		return ContainsLowerSubstr(name, "securitron") || ContainsLowerSubstr(name, "protectron") ||
			ContainsLowerSubstr(name, "sentrybot") || ContainsLowerSubstr(name, "eyebot") ||
			ContainsLowerSubstr(name, "mrhandy") || ContainsLowerSubstr(name, "mrgutsy") ||
			ContainsLowerSubstr(name, "robobrain") || ContainsLowerSubstr(name, "turret") ||
			ContainsLowerSubstr(name, "nvrobot") || ContainsLowerSubstr(name, "hologram") ||
			ContainsLowerSubstr(name, "roboscorpion") || ContainsLowerSubstr(name, "tumbleweed") ||
			ContainsLowerSubstr(name, "braintank");
	}

	inline bool IsAshOrGooNodeName(const char* name) {
		return ContainsLowerSubstr(name, "ashpile") || ContainsLowerSubstr(name, "goopile") ||
			ContainsLowerSubstr(name, "plasmagoo") || ContainsLowerSubstr(name, "laserash") ||
			ContainsLowerSubstr(name, "disintegrate") || ContainsLowerSubstr(name, "ash_pile") ||
			ContainsLowerSubstr(name, "goo_pile");
	}

	inline bool IsReddishBloodColor(const float c[3]) {
		return c[0] > 0.35f && c[1] < 0.14f && c[2] < 0.14f;
	}

	// UNOFFICIAL 2026-12-09 (decal colour): a plain decode of the decal's sRGB tint. out[0..2] = the hue (linear tint over its brightest
	// channel, x 0.68, NOT re-saturated any more); out[3] = the level, the decal's linear albedo in that channel: texture grey (kDecalTexLin)
	// x tint. False (untinted white/grey) as before: ReadBloodDecals skips those decals, the BPTD probe keeps looking.
	inline bool SrgbDecalTintToBloodColor(float sr, float sg, float sb, float out[4]) {
		if (!_finite(sr) || !_finite(sg) || !_finite(sb)) return false;
		const float r = std::clamp(sr, 0.0f, 1.0f);
		const float g = std::clamp(sg, 0.0f, 1.0f);
		const float b = std::clamp(sb, 0.0f, 1.0f);
		const float lr = powf(r, 2.2f);
		const float lg = powf(g, 2.2f);
		const float lb = powf(b, 2.2f);
		const float mx = (std::max)(lr, (std::max)(lg, lb));
		const float mn = (std::min)(lr, (std::min)(lg, lb));
		if (mx <= 0.02f) {
			// near-black tint: a black-blood hue as before; the level keeps the decal's (very dark) albedo
			out[0] = 0.06f; out[1] = 0.06f; out[2] = 0.07f;
			out[3] = kDecalTexLin * mx;
			return true;
		}
		if ((mx - mn) <= 0.03f) return false; // untinted white/grey

		const float scale = 0.68f / mx;
		out[0] = std::clamp(lr * scale, 0.005f, 0.95f);
		out[1] = std::clamp(lg * scale, 0.005f, 0.95f);
		out[2] = std::clamp(lb * scale, 0.005f, 0.95f);
		// (2026-12-09) a red tint keeps some green and blue, as the vanilla decal reads on screen (maroon, not pure red)
		if (out[0] >= out[1] && out[0] >= out[2]) { out[1] = (std::max)(out[1], 0.10f); out[2] = (std::max)(out[2], 0.10f); }
		out[3] = kDecalTexLin * mx;
		return true;
	}

	inline bool ExtractPathBloodColor(const char* lowerPath, float out[4]) {
		if (!lowerPath || !lowerPath[0]) return false;
		if (ContainsLowerSubstr(lowerPath, "yellow")) {
			out[0] = 0.62f; out[1] = 0.56f; out[2] = 0.04f; out[3] = HueOnlyLevel(out);
			return true;
		}
		if (ContainsLowerSubstr(lowerPath, "impactdecalfleshglowing")) {
			CopyBloodColor(out, kInsectBloodColor);
			return true;
		}
		if (ContainsLowerSubstr(lowerPath, "glow")) {
			CopyBloodColor(out, kGlowingBloodColor);
			return true;
		}
		if (ContainsLowerSubstr(lowerPath, "green") || ContainsLowerSubstr(lowerPath, "slime") ||
			ContainsLowerSubstr(lowerPath, "ooze") || ContainsLowerSubstr(lowerPath, "insect") ||
			ContainsLowerSubstr(lowerPath, "scorpion") || ContainsLowerSubstr(lowerPath, "cazador") ||
			ContainsLowerSubstr(lowerPath, "ant") || ContainsLowerSubstr(lowerPath, "mantis") ||
			ContainsLowerSubstr(lowerPath, "bloat") || ContainsLowerSubstr(lowerPath, "fly") ||
			ContainsLowerSubstr(lowerPath, "bug") || ContainsLowerSubstr(lowerPath, "roach")) {
			CopyBloodColor(out, kInsectBloodColor);
			return true;
		}
		if (ContainsLowerSubstr(lowerPath, "blue") || ContainsLowerSubstr(lowerPath, "alien") || ContainsLowerSubstr(lowerPath, "zetan")) {
			out[0] = 0.04f; out[1] = 0.24f; out[2] = 0.68f; out[3] = HueOnlyLevel(out);
			return true;
		}
		if (ContainsLowerSubstr(lowerPath, "purple") || ContainsLowerSubstr(lowerPath, "violet")) {
			out[0] = 0.46f; out[1] = 0.06f; out[2] = 0.64f; out[3] = HueOnlyLevel(out);
			return true;
		}
		if (ContainsLowerSubstr(lowerPath, "black") || ContainsLowerSubstr(lowerPath, "tar") || ContainsLowerSubstr(lowerPath, "ichor")) {
			out[0] = 0.06f; out[1] = 0.06f; out[2] = 0.07f; out[3] = HueOnlyLevel(out);
			return true;
		}
		return false;
	}

	inline void ReadFormBloodRaw(TESForm* base, FormBloodInfo& out) {
		out = FormBloodInfo{};
		__try {
			if (!base) return;
			if (base->formType == TESForm::kFormType_Creature) {
				UInt8* c = (UInt8*)base;
				for (int hop = 0; hop < 4; hop++) {
					if (*(void**)(c + 0x144) != nullptr) break;
					TESForm* tmpl = *(TESForm**)(c + 0x128);
					if (!tmpl || tmpl->formType != TESForm::kFormType_Creature || (UInt8*)tmpl == c) break;
					c = (UInt8*)tmpl;
				}
				out.creatureType = *(UInt8*)(c + 0x12C);
				out.materialType = *(UInt32*)(c + 0x148);
				const char* modelPath = *(const char**)(c + 0xE0);
				if (out.creatureType == 6 ||
					(out.materialType <= 11u && out.materialType != 6u && out.materialType != 10u && out.materialType != 11u) ||
					(modelPath && IsRobotNodeName(modelPath))) {
					out.bleeds = false;
					return;
				}

				int robotSpouts = 0, organicSpouts = 0;
				bool haveNonRed = false, haveAnyCol = false;
				float nonRedCol[4] = {}, anyCol[4] = {};

				UInt8* bptd = *(UInt8**)(c + 0x144);
				if (bptd && *(UInt8*)(bptd + 0x04) == 0x57u) {
					const UInt32 pref = out.materialType < 12u ? out.materialType : 6u;
					const UInt32 probeOrder[15] = { pref, 10u, 11u, 6u, 0u, 1u, 2u, 3u, 4u, 5u, 7u, 8u, 9u };
					for (int p = 0; p < 15; p++) {
						UInt8* bp = *(UInt8**)(bptd + 0x34 + p * 4);
						if (!bp) continue;
						UInt8* dsList[2] = { *(UInt8**)(bp + 0xA0), *(UInt8**)(bp + 0xA4) };
						for (int di = 0; di < 2; di++) {
							UInt8* ds = dsList[di];
							if (!ds || *(UInt8*)(ds + 0x04) != 0x5Fu) continue;
							bool probed[12] = {};
							for (int oi = 0; oi < 13; oi++) {
								const UInt32 slot = probeOrder[oi];
								if (slot >= 12u || probed[slot]) continue;
								probed[slot] = true;
								UInt8* imp = *(UInt8**)(ds + 0x1C + slot * 4);
								if (!imp || *(UInt8*)(imp + 0x04) != 0x5Eu) continue;

								const char* txPath = nullptr;
								UInt8* texSet = *(UInt8**)(imp + 0x48);
								if (texSet && *(UInt8*)(texSet + 0x04) == 0x04u) {
									txPath = *(const char**)(texSet + 0x3C);
								}
								if (txPath && (ContainsLowerSubstr(txPath, "scorch") || ContainsLowerSubstr(txPath, "spark") ||
									ContainsLowerSubstr(txPath, "oil") || ContainsLowerSubstr(txPath, "metal"))) {
									robotSpouts++;
									continue;
								}

								float cand[4] = {};
								const UInt8 r8 = *(UInt8*)(imp + 0x74);
								const UInt8 g8 = *(UInt8*)(imp + 0x75);
								const UInt8 b8 = *(UInt8*)(imp + 0x76);
								if (SrgbDecalTintToBloodColor((float)r8 / 255.0f, (float)g8 / 255.0f, (float)b8 / 255.0f, cand)) {
									organicSpouts++;
									if (!IsReddishBloodColor(cand)) {
										if (!haveNonRed) { CopyBloodColor(nonRedCol, cand); haveNonRed = true; }
									} else if (!haveAnyCol) {
										CopyBloodColor(anyCol, cand); haveAnyCol = true;
									}
								} else if (txPath && ContainsLowerSubstr(txPath, "impactdecalfleshglowing")) {
									organicSpouts++;
									if (!haveNonRed) {
										CopyBloodColor(nonRedCol, out.materialType == 11u ? kGlowingBloodColor : kInsectBloodColor);
										haveNonRed = true;
									}
								} else if (txPath && ContainsLowerSubstr(txPath, "glow")) {
									organicSpouts++;
									if (!haveNonRed) {
										CopyBloodColor(nonRedCol, kGlowingBloodColor);
										haveNonRed = true;
									}
								} else if (txPath && (ContainsLowerSubstr(txPath, "blood") || ContainsLowerSubstr(txPath, "flesh"))) {
									organicSpouts++;
								}
							}
						}
					}
				}

				if (robotSpouts > 0 && organicSpouts == 0) {
					out.bleeds = false;
					return;
				}
				if (haveNonRed) {
					CopyBloodColor(out.color, nonRedCol);
					out.hasColor = true;
				} else if (out.materialType == 11u) {
					CopyBloodColor(out.color, kGlowingBloodColor);
					out.hasColor = true;
				} else if (out.materialType == 10u || out.creatureType == 2u) {
					CopyBloodColor(out.color, kInsectBloodColor);
					out.hasColor = true;
				} else if (haveAnyCol) {
					CopyBloodColor(out.color, anyCol);
					out.hasColor = !IsReddishBloodColor(anyCol);
				} else {
					CopyBloodColor(out.color, kDefaultBloodColor);
					out.hasColor = false;
				}
			} else if (base->formType == TESForm::kFormType_NPC) {
				out.materialType = *(UInt32*)((UInt8*)base + 0x1E4);
				if (out.materialType <= 11u && out.materialType != 6u && out.materialType != 10u && out.materialType != 11u) {
					out.bleeds = false;
					return;
				}
				if (out.materialType == 11u) {
					CopyBloodColor(out.color, kGlowingBloodColor);
					out.hasColor = true;
				} else if (out.materialType == 10u) {
					CopyBloodColor(out.color, kInsectBloodColor);
					out.hasColor = true;
				} else {
					CopyBloodColor(out.color, kDefaultBloodColor);
					out.hasColor = false;
				}
			}
		} __except (EXCEPTION_EXECUTE_HANDLER) {}
	}

	inline FormBloodInfo ResolveActorFormBlood(TESForm* base, UInt32 baseFormID) {
		if (baseFormID != 0) {
			auto it = FormBloodCache.find(baseFormID);
			if (it != FormBloodCache.end()) return it->second;
		}
		FormBloodInfo info;
		ReadFormBloodRaw(base, info);
		if (baseFormID != 0) {
			if (FormBloodCache.size() > 1024) FormBloodCache.clear();
			FormBloodCache.emplace(baseFormID, info);
		}
		return info;
	}

	struct BloodDecalSample {
		uintptr_t ptr = 0;
		float origin[3];
		float normal[3];
		float color[4];	// hue + level (CopyBloodColor)
		bool  hasNormal = false;
		bool  hasColor = false;
	};

	inline std::unordered_set<uintptr_t> SeenBloodDecalPtrs;
	inline UInt32 LastDecalSpaceKey = 0;
	inline bool   DecalTrackerPrimed = false;
	inline bool   HideVanillaDecalsActive = false;

	inline int ReadBloodDecals(BloodDecalSample* out, int maxOut) {
		struct DecalListNode { void* Item; DecalListNode* Next; };
		auto readList = [&](UInt32 listAddr, int n) -> int {
			__try {
				DecalListNode* node = (DecalListNode*)listAddr;
				for (int guard = 0; node && guard < 16384 && n < maxOut; node = node->Next, guard++) {
					UInt8* e = (UInt8*)node->Item;
					if (!e || *(UInt32*)e != 0x1069DDCu) continue; // BSTempEffectSimpleDecal vtbl
					if (!*(bool*)(e + 0x2D)) continue;
					if (*(bool*)(e + 0x140)) continue; // skip local
					void* texSet = *(void**)(e + 0x30);
					if (!texSet) continue;

					auto cached = BloodTexSetCache.find(texSet);
					if (cached == BloodTexSetCache.end()) {
						char path[260] = {};
						const char* rawPath = *(const char**)((UInt8*)texSet + 0x3C);
						if (rawPath) {
							int j = 0;
							for (; j < (int)sizeof(path) - 1 && rawPath[j]; j++) path[j] = (char)tolower((unsigned char)rawPath[j]);
							path[j] = 0;
						}
						const bool isBlood = (strstr(path, "blood") != nullptr || strstr(path, "impactdecalflesh") != nullptr) &&
							strstr(path, "spark") == nullptr && strstr(path, "oil") == nullptr && strstr(path, "scorch") == nullptr;
						float pathCol[4] = {};
						const bool hasPathCol = isBlood && ExtractPathBloodColor(path, pathCol);
						std::array<float, 5> entry = {
							hasPathCol ? pathCol[0] : kDefaultBloodColor[0],
							hasPathCol ? pathCol[1] : kDefaultBloodColor[1],
							hasPathCol ? pathCol[2] : kDefaultBloodColor[2],
							hasPathCol ? pathCol[3] : kDefaultBloodColor[3],
							isBlood ? (hasPathCol ? 2.0f : 1.0f) : 0.0f
						};
						if (BloodTexSetCache.size() > 1024) BloodTexSetCache.clear();
						cached = BloodTexSetCache.emplace(texSet, entry).first;
					}
					if (cached->second[4] < 0.5f) continue;

					float orig[3], nrm[3], tint[3];
					memcpy(orig, e + 0x34, 12);
					memcpy(nrm, e + 0x40, 12);
					memcpy(tint, e + 0x134, 12);
					if (!_finite(orig[0]) || !_finite(orig[1]) || !_finite(orig[2])) continue;

					float col[4] = {};
					bool hasCol = false;
					if (SrgbDecalTintToBloodColor(tint[0], tint[1], tint[2], col)) {
						// Valid chromatic/black tint: hue + the decal's own level
						hasCol = true;
					} else if (cached->second[4] > 1.5f) {
						col[0] = cached->second[0]; col[1] = cached->second[1]; col[2] = cached->second[2]; col[3] = cached->second[3];
						hasCol = true;
					} else {
						CopyBloodColor(col, kDefaultBloodColor);
					}

					BloodDecalSample& ds = out[n++];
					ds.ptr = (uintptr_t)e;
					ds.origin[0] = orig[0]; ds.origin[1] = orig[1]; ds.origin[2] = orig[2];
					ds.hasNormal = false;
					ds.normal[0] = 0.0f; ds.normal[1] = 0.0f; ds.normal[2] = 1.0f;
					if (_finite(nrm[0]) && _finite(nrm[1]) && _finite(nrm[2])) {
						const float n2 = nrm[0] * nrm[0] + nrm[1] * nrm[1] + nrm[2] * nrm[2];
						if (n2 >= 0.64f && n2 <= 1.44f) {
							const float invN = 1.0f / sqrtf(n2);
							ds.normal[0] = nrm[0] * invN;
							ds.normal[1] = nrm[1] * invN;
							ds.normal[2] = nrm[2] * invN;
							ds.hasNormal = true;
						}
					}
					ds.hasColor = hasCol;
					CopyBloodColor(ds.color, col);
				}
			} __except (EXCEPTION_EXECUTE_HANDLER) {}
			return n;
		};
		int n = readList(0x11E0E80u + 0x58u, 0);
		n = readList(0x11D6A30u, n);
		return n;
	}

	inline int WalkNodes(NiAVObject* root, float& minZ, float* outSpine, float* outGround, const float* bound, float reach, RawActor* parts, RawActor* meta = nullptr) {
		NiAVObject* stack[128];
		bool stackGib[128];	// UNOFFICIAL 2026-12-09 round 2: inside a "DismemberedLimb<N>" giblet: no anchor or stump is taken there
		int top = 0, seen = 0, nodes = 0, pointCount = 0;
		float sum[3] = {}, spine[3] = {}, spine2[3] = {}, neck[3] = {}, pelvis[3] = {}, lClav[3] = {}, rClav[3] = {};
		float spine2Rot[3][3] = {};
		bool haveSpine = false, haveSpine2 = false, haveSpine2Exact = false;
		bool haveNeck = false, haveNeckExact = false;
		bool havePelvis = false, havePelvisExact = false;
		bool haveLClav = false, haveRClav = false;
		LimbNodeHits limbHits;
		float stumpPos[16][3] = {};
		float stumpRot[16][3][3] = {};
		float stumpScale[16] = {};
		bool partExact[16] = {};
		bool partFallback[16] = {};
		float points[160][3] = {};
		bool isBone[160] = {};
		const UInt16 canonCut = parts ? CanonicalDismemberMask(parts->dismembered) : 0;

		stack[top] = root; stackGib[top] = false; top++;
		while (top > 0 && seen < 512) {
			--top;
			NiAVObject* obj = stack[top];
			const bool parentGib = stackGib[top];
			if (!obj) continue;
			seen++;
			const NiPoint3& at = obj->m_worldTransform.pos;
			const float dx = at.x - bound[0], dy = at.y - bound[1], dz = at.z - bound[2];
			const bool inReach = (dx * dx + dy * dy + dz * dz) <= reach * reach;
			if (inReach && at.z < minZ) minZ = at.z;

			NiNode* node = obj->IsNiNode();
			if (inReach && pointCount < 160) {
				points[pointCount][0] = at.x;
				points[pointCount][1] = at.y;
				points[pointCount][2] = at.z;
				isBone[pointCount++] = (node != nullptr && obj != root);
			}
			if (!node) continue;

			const char* name = obj->m_pcName;
			const bool inGib = parentGib || IsGibContainerName(name);
			if (meta && name && name[0]) {
				if (IsRobotNodeName(name)) meta->bleeds = false;
				if (ContainsLowerSubstr(name, "glowingone") || ContainsLowerSubstr(name, "feralglow")) meta->isGlowing = true;
			}
			if (obj != root && inReach) {
				sum[0] += at.x; sum[1] += at.y; sum[2] += at.z;
				nodes++;
				if (!haveSpine && !inGib && name && strstr(name, "Spine")) {
					spine[0] = at.x; spine[1] = at.y; spine[2] = at.z;
					haveSpine = true;
				}
			}

			// Collect intact torso calibration anchors & stump matrices across human & creature skeletons
			if (obj != root && !inGib && name && name[0]) {
				MatchLimbNodes(name, obj, limbHits);
				const bool exactS2 = strcmp(name, "Bip01 Spine2") == 0;
				if (exactS2 || (!haveSpine2Exact && strstr(name, "Spine2")) || (!haveSpine2 && strstr(name, "Spine1"))) {
					spine2[0] = at.x; spine2[1] = at.y; spine2[2] = at.z;
					memcpy(spine2Rot, obj->m_worldTransform.rot.data, sizeof(spine2Rot));
					haveSpine2 = true;
					if (exactS2 || strstr(name, "Spine2")) haveSpine2Exact = true;
				}
				const bool exactNeck = strcmp(name, "Bip01 Neck") == 0;
				if (exactNeck || (!haveNeckExact && strstr(name, "Neck"))) {
					neck[0] = at.x; neck[1] = at.y; neck[2] = at.z;
					haveNeck = true;
					if (exactNeck) haveNeckExact = true;
				}
				const bool exactPelvis = strcmp(name, "Bip01 Pelvis") == 0;
				if (exactPelvis || (!havePelvisExact && strstr(name, "Pelvis"))) {
					pelvis[0] = at.x; pelvis[1] = at.y; pelvis[2] = at.z;
					havePelvis = true;
					if (exactPelvis) havePelvisExact = true;
				}
				if ((!haveLClav && (strcmp(name, "Bip01 L Clavicle") == 0 || strstr(name, "L Clavicle")))) {
					lClav[0] = at.x; lClav[1] = at.y; lClav[2] = at.z;
					haveLClav = true;
				}
				if ((!haveRClav && (strcmp(name, "Bip01 R Clavicle") == 0 || strstr(name, "R Clavicle")))) {
					rClav[0] = at.x; rClav[1] = at.y; rClav[2] = at.z;
					haveRClav = true;
				}
				if (parts && canonCut != 0) {
					for (int k = 0; k < 16; k++) {
						if (!(canonCut & (1u << k)) || !kStumpNode[k]) continue;
						const bool exact = (strcmp(name, kStumpNode[k]) == 0);
						const char* token = (strncmp(kStumpNode[k], "Bip01 ", 6) == 0) ? (kStumpNode[k] + 6) : kStumpNode[k];
						if (exact || (!partExact[k] && !parts->partFound[k] && strstr(name, token))) {
							stumpPos[k][0] = at.x; stumpPos[k][1] = at.y; stumpPos[k][2] = at.z;
							memcpy(stumpRot[k], obj->m_worldTransform.rot.data, sizeof(stumpRot[k]));
							stumpScale[k] = obj->m_worldTransform.scale;
							parts->partFound[k] = true;
							if (exact) partExact[k] = true;
							strncpy_s(parts->partNode[k], sizeof(parts->partNode[k]), name, _TRUNCATE);
							parts->partMatch[k] = exact ? 1 : 2;
						}
					}
				}
			}

			for (UInt32 i = 0; i < node->m_children.end && top < 128; i++) {
				if (node->m_children.data[i]) { stack[top] = node->m_children.data[i]; stackGib[top] = inGib; top++; }
			}
		}

		// UNOFFICIAL 2026-12-09 round 2: record the whole chains' cut-joint offsets (the cut ones keep what was stored before the cut)
		const LimbRest* rest = nullptr;
		if (meta && meta->refID) {
			StoreLimbRest(meta->refID, meta->dismembered, limbHits);
			auto rIt = LimbRests.find(meta->refID);
			if (rIt != LimbRests.end()) rest = &rIt->second;
		}

		if (haveSpine) {
			outSpine[0] = spine[0]; outSpine[1] = spine[1]; outSpine[2] = spine[2];
		} else if (nodes > 0) {
			outSpine[0] = sum[0] / (float)nodes;
			outSpine[1] = sum[1] / (float)nodes;
			outSpine[2] = sum[2] / (float)nodes;
		}

		if (parts && canonCut != 0) {
			// Self-calibrate distal bone matrix column & sign dynamically against Spine2 -> Neck
			int bestCol = 0;
			float bestSign = 1.0f;
			if (haveSpine2 && haveNeck) {
				float nx = neck[0] - spine2[0], ny = neck[1] - spine2[1], nz = neck[2] - spine2[2];
				const float nLen = sqrtf(nx * nx + ny * ny + nz * nz);
				if (nLen > 0.5f) {
					nx /= nLen; ny /= nLen; nz /= nLen;
					float bestDot = -1.0f;
					for (int c = 0; c < 3; c++) {
						const float d = spine2Rot[0][c] * nx + spine2Rot[1][c] * ny + spine2Rot[2][c] * nz;
						if (fabsf(d) > bestDot) {
							bestDot = fabsf(d);
							bestCol = c;
							bestSign = d >= 0.0f ? 1.0f : -1.0f;
						}
					}
				}
			}

			// Fallback anchor for creature skeletons or mods (e.g. LiveDismember) with detached/renamed stump bones.
			// UNOFFICIAL 2026-12-09 (owner: spurts on a limb that is not cut off): the head only. An arm or leg whose stump bone was not
			// found gets no spurt (the old chest / pelvis / spine anchors put one where no limb was cut).
			for (int k = 0; k < 16; k++) {
				if (!(canonCut & (1u << k)) || parts->partFound[k]) continue;
				if (k != 1) continue;
				if (haveNeck) {
					stumpPos[1][0] = neck[0]; stumpPos[1][1] = neck[1]; stumpPos[1][2] = neck[2];
				} else if (haveSpine2) {
					stumpPos[1][0] = spine2[0]; stumpPos[1][1] = spine2[1]; stumpPos[1][2] = spine2[2];
				} else {
					stumpPos[1][0] = outSpine[0]; stumpPos[1][1] = outSpine[1]; stumpPos[1][2] = outSpine[2] + 8.0f;
				}
				parts->partFound[1] = true;
				partFallback[1] = true;
				strncpy_s(parts->partNode[1], sizeof(parts->partNode[1]), haveNeck ? "(neck)" : (haveSpine2 ? "(spine2)" : "(spine+8)"), _TRUNCATE);
				parts->partMatch[1] = 3;
			}

			for (int k = 0; k < 16; k++) {
				if (!parts->partFound[k]) continue;
				float dx = 0.0f, dy = 0.0f, dz = 1.0f;
				float px = stumpPos[k][0], py = stumpPos[k][1], pz = stumpPos[k][2];

				// UNOFFICIAL 2026-12-09 round 2: the spurt sits where the cut joint was on the body: the parent bone's current world
				// transform x the joint's stored offset in that bone's space, and leaves along that parent -> joint line (rotated with the
				// parent, so it follows the body). Never a node of the giblet. With nothing stored (an actor never walked whole, or a
				// skeleton without these exact names): the old estimates below, all from body-side bones; thigh cuts at the pelvis itself.
				const bool useRest = rest && k <= 12 && rest->have[k] && partExact[k] && !partFallback[k];
				if (useRest) {
					const float* o = rest->off[k];
					const float sc = (stumpScale[k] > 1e-3f) ? stumpScale[k] : 1.0f;
					float w[3];
					for (int i = 0; i < 3; i++) w[i] = (stumpRot[k][i][0] * o[0] + stumpRot[k][i][1] * o[1] + stumpRot[k][i][2] * o[2]) * sc;
					px += w[0]; py += w[1]; pz += w[2];
					const float wLen = sqrtf(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
					if (rest->haveDir[k]) {
						// round 7: along the lost limb (cut joint -> next joint), turned with the parent bone
						const float* u = rest->dir[k];
						float v[3];
						for (int i = 0; i < 3; i++) v[i] = stumpRot[k][i][0] * u[0] + stumpRot[k][i][1] * u[1] + stumpRot[k][i][2] * u[2];
						const float vLen = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
						if (vLen > 0.05f) { dx = v[0] / vLen; dy = v[1] / vLen; dz = v[2] / vLen; }
						else if (wLen > 0.05f) { dx = w[0] / wLen; dy = w[1] / wLen; dz = w[2] / wLen; }
					} else if (wLen > 0.05f) { dx = w[0] / wLen; dy = w[1] / wLen; dz = w[2] / wLen; }
					parts->partMatch[k] |= 8;
					parts->partRest[k][0] = o[0]; parts->partRest[k][1] = o[1]; parts->partRest[k][2] = o[2];
				} else if (k == 1) {
					if (haveNeck && haveSpine2) {
						dx = neck[0] - spine2[0]; dy = neck[1] - spine2[1]; dz = neck[2] - spine2[2];
					} else if (haveNeck && !partFallback[1]) {
						dx = bestSign * stumpRot[1][0][bestCol];
						dy = bestSign * stumpRot[1][1][bestCol];
						dz = bestSign * stumpRot[1][2][bestCol];
					} else if (haveSpine2) {
						dx = spine2[0] - outSpine[0]; dy = spine2[1] - outSpine[1]; dz = spine2[2] - outSpine[2];
					}
					const float dLen = sqrtf(dx * dx + dy * dy + dz * dz + 1e-4f);
					if (dLen > 0.05f) { dx /= dLen; dy /= dLen; dz /= dLen; }
					else { dx = 0.0f; dy = 0.0f; dz = 1.0f; }
					const float off = haveNeck ? 5.0f : 6.5f;
					px += dx * off; py += dy * off; pz += dz * off;
				} else if ((k == 3 || k == 5) && haveSpine2 && !partFallback[k]) {
					dx = px - spine2[0]; dy = py - spine2[1]; dz = pz - spine2[2];
					const float dLen = sqrtf(dx * dx + dy * dy + dz * dz + 1e-4f);
					dx /= dLen; dy /= dLen; dz /= dLen;
					px += dx * 6.5f; py += dy * 6.5f; pz += dz * 6.5f;
				} else if ((k == 7 || k == 10) && havePelvis) {
					float downX = pelvis[0] - outSpine[0], downY = pelvis[1] - outSpine[1], downZ = pelvis[2] - outSpine[2];
					const float dLen = sqrtf(downX * downX + downY * downY + downZ * downZ + 1e-4f);
					downX /= dLen; downY /= dLen; downZ /= dLen;
					float leftX = 0.0f, leftY = 0.0f, leftZ = 0.0f;
					if (haveLClav && haveRClav) {
						leftX = lClav[0] - rClav[0]; leftY = lClav[1] - rClav[1]; leftZ = lClav[2] - rClav[2];
						const float lLen = sqrtf(leftX * leftX + leftY * leftY + leftZ * leftZ + 1e-4f);
						leftX /= lLen; leftY /= lLen; leftZ /= lLen;
					}
					const float side = (k == 7) ? 1.0f : -1.0f;
					dx = downX + leftX * (side * 0.28f);
					dy = downY + leftY * (side * 0.28f);
					dz = downZ + leftZ * (side * 0.28f);
					const float invD = 1.0f / sqrtf(dx * dx + dy * dy + dz * dz + 1e-4f);
					dx *= invD; dy *= invD; dz *= invD;
					// at the pelvis itself (round 1's "Bip01 L/R Thigh" node rode on the giblet)
				} else if (partFallback[k]) {
					dx = 0.0f; dy = 0.0f; dz = 1.0f;
				} else {
					dx = bestSign * stumpRot[k][0][bestCol];
					dy = bestSign * stumpRot[k][1][bestCol];
					dz = bestSign * stumpRot[k][2][bestCol];
					const float dLen = sqrtf(dx * dx + dy * dy + dz * dz + 1e-4f);
					dx /= dLen; dy /= dLen; dz /= dLen;
					px += dx * kStumpDistal[k];
					py += dy * kStumpDistal[k];
					pz += dz * kStumpDistal[k];
				}

				parts->partPos[k][0] = px; parts->partPos[k][1] = py; parts->partPos[k][2] = pz;
				parts->partAxis[k][0] = dx; parts->partAxis[k][1] = dy; parts->partAxis[k][2] = dz;
			}
		}

		GroundUnderBones(points, isBone, pointCount, outSpine, minZ, outGround);
		return nodes ? seen : 0;
	}

	inline void ScanActorFootwearSafe(Actor* actor, UInt8 creatureType, int& outStyle, float& outScaleMul);

	inline int ReadActors(RawActor* out, int maxActors, double now) {
		WalkClock = now;
		if (now - LastPruneClock > 10.0) {
			LastPruneClock = now;
			for (auto it = Walks.begin(); it != Walks.end();) {
				if (now - it->second.time > 10.0) it = Walks.erase(it);
				else ++it;
			}
			for (auto it = LimbRests.begin(); it != LimbRests.end();) {
				if (now - it->second.time > 60.0) it = LimbRests.erase(it);
				else ++it;
			}
			for (auto it = FootwearCache.begin(); it != FootwearCache.end();) {
				if (now - it->second.checkedAt > 30.0) it = FootwearCache.erase(it);
				else ++it;
			}
		}

		int n = 0;
		__try {
			UInt8* lists = (UInt8*)kProcessListsAddr;
			Actor** data = *(Actor***)(lists + 0x08);
			if (!data) return 0;

			for (int level = 0; level < 2; level++) {
				const UInt32 begin = *(UInt32*)(lists + 0x14 + level * 4);
				const UInt32 end = *(UInt32*)(lists + 0x24 + level * 4);
				if (end < begin || end - begin > 4096) continue;

				for (UInt32 i = begin; i < end && n < maxActors; i++) {
					Actor* actor = data[i];
					if (!actor || (TESObjectREFR*)actor == (TESObjectREFR*)Player) continue;

					RawActor& a = out[n];
					a = RawActor{};
					a.refID = actor->refID;
					a.lifeState = actor->lifeState;
					a.criticalStage = actor->criticalStage;
					a.worldPos[0] = actor->pos.x;
					a.worldPos[1] = actor->pos.y;
					a.worldPos[2] = actor->pos.z;
					a.rotZ = _finite(actor->rot.z) ? actor->rot.z : 0.0f;
					a.bleeds = true;

					TESForm* base = actor->baseForm;
					a.baseFormID = base ? base->refID : 0;
					const FormBloodInfo fbi = ResolveActorFormBlood(base, a.baseFormID);
					a.creatureType = fbi.creatureType;
					a.materialType = fbi.materialType;
					a.bleeds = fbi.bleeds;
					a.hasFormBloodColor = fbi.hasColor;
					CopyBloodColor(a.formBloodColor, fbi.color);
					if ((actor->flags & 0x800) != 0) a.bleeds = false; // disabled
					// Energy weapon disintegration / plasma gooification (criticalStage: 1=GooStart, 2=GooEnd, 3=DisintegrateStart, 4=DisintegrateEnd)
					if (a.criticalStage >= 1u && a.criticalStage <= 4u) {
						a.disintegrated = true;
						a.bleeds = false;
					}

					if ((a.lifeState == 1 || a.lifeState == 2) && a.bleeds) {
						NiNode* root = actor->GetNode();
						if (root && IsRobotNodeName(root->m_pcName)) a.bleeds = false;
						if (root && IsAshOrGooNodeName(root->m_pcName)) { a.disintegrated = true; a.bleeds = false; }
						if (root && a.bleeds && root->m_kWorldBound) {
							const NiBound* bound = root->m_kWorldBound;
							const float boundAt[3] = { bound->Center.x, bound->Center.y, bound->Center.z };
							a.boundCenter[0] = boundAt[0]; a.boundCenter[1] = boundAt[1]; a.boundCenter[2] = boundAt[2];
							a.spine[0] = boundAt[0]; a.spine[1] = boundAt[1]; a.spine[2] = boundAt[2];
							a.boundRadius = bound->Radius;

							if (BSExtraData* cut = actor->extraDataList.GetExtraData(BSExtraData::ExtraDataType::kExtraData_DismemberedLimbs))
								a.dismembered = *(UInt16*)((UInt8*)cut + 0x0C);

							bool hasActiveGeyser = false;
							for (const auto& g : Geysers) {
								if (g.refID == a.refID) { hasActiveGeyser = true; break; }
							}
							WalkCache* cached = nullptr;
							if (!hasActiveGeyser) {
								auto it = Walks.find(a.refID);
								if (it != Walks.end()) {
									WalkCache& w = it->second;
									const float dx = w.center[0] - boundAt[0], dy = w.center[1] - boundAt[1], dz = w.center[2] - boundAt[2];
									if (w.dismembered == a.dismembered && (dx * dx + dy * dy + dz * dz) < 0.25f &&
										fabsf(w.radius - bound->Radius) < 0.5f && (now - w.time) < 0.25) {
										cached = &w;
									}
								}
							}
							if (cached) {
								const UInt32 refID = a.refID, life = a.lifeState, crit = a.criticalStage, bfID = a.baseFormID;
								const UInt8 cType = a.creatureType;
								const UInt32 mType = a.materialType;
								const bool fBleeds = a.bleeds;
								const bool fDisint = a.disintegrated;
								const bool fHasCol = a.hasFormBloodColor;
								float fCol[4]; CopyBloodColor(fCol, a.formBloodColor);
								const float wp[3] = { a.worldPos[0], a.worldPos[1], a.worldPos[2] };
								a = cached->result;
								a.refID = refID;
								a.baseFormID = bfID;
								a.creatureType = cType;
								a.materialType = mType;
								a.bleeds = fBleeds && cached->result.bleeds;
								a.disintegrated = fDisint || cached->result.disintegrated;
								a.hasFormBloodColor = fHasCol;
								CopyBloodColor(a.formBloodColor, fCol);
								a.lifeState = life;
								a.criticalStage = crit;
								a.worldPos[0] = wp[0]; a.worldPos[1] = wp[1]; a.worldPos[2] = wp[2];
							} else {
								float ground[3] = {};
								a.hasBody = WalkNodes(root, a.minZ, a.spine, ground, boundAt, bound->Radius * 1.5f + 16.0f, a.dismembered ? &a : nullptr, &a) > 4
									&& a.boundRadius > 1.0f && a.minZ < 1e29f && a.minZ >(boundAt[2] - bound->Radius * 1.5f - 16.0f);
								a.groundZ = ground[0];
								a.groundSlope[0] = ground[1];
								a.groundSlope[1] = ground[2];

								WalkCache& w = Walks[a.refID];
								w.center[0] = boundAt[0]; w.center[1] = boundAt[1]; w.center[2] = boundAt[2];
								w.radius = bound->Radius;
								w.dismembered = a.dismembered;
								w.time = now;
								w.result = a;
							}
						}
					} else if (a.bleeds) {
						// UNOFFICIAL 2026-12-09 round 2: living actors are not walked above, and a kill shot sets the cut bit before the
						// first corpse walk; record the limb joints' offsets now (skeleton constants: at most every 5 s per actor)
						auto lr = LimbRests.find(a.refID);
						if (lr == LimbRests.end() || (now - lr->second.time) > 5.0) {
							NiNode* root = actor->GetNode();
							if (root && !IsRobotNodeName(root->m_pcName)) {
								UInt16 rawCut = 0;
								if (BSExtraData* cut = actor->extraDataList.GetExtraData(BSExtraData::ExtraDataType::kExtraData_DismemberedLimbs))
									rawCut = *(UInt16*)((UInt8*)cut + 0x0C);
								RecordLimbRestWalk(root, a.refID, rawCut);
							}
						}
						if (!WetZones.empty()) {
							ScanActorFootwearSafe(actor, a.creatureType, a.footStyle, a.footScale);
						}
					}
					n++;
				}
			}
		} __except (EXCEPTION_EXECUTE_HANDLER) {}
		return n;
	}

	// Pure POD node walk (no STL allocation) safe to call inside SEH.
	inline void ScanActorFootwearSafe(Actor* actor, UInt8 creatureType, int& outStyle, float& outScaleMul) {
		outStyle = 0;
		outScaleMul = 1.0f;
		if (!actor) return;
		int style = 0;
		float scaleMul = 1.0f;
		if (creatureType != 0xFF && creatureType != 3) {
			// Non-humanoid beasts/animals/ghouls/insects
			if (creatureType == 4) { style = 3; scaleMul = 0.94f; } // feral ghoul -> barefoot
			else { style = 4; scaleMul = 1.05f; } // creature paw/claw
		} else {
			bool hasPowerArmor = false, hasCombatBoot = false, hasDress = false, hasBarefoot = false, hasPaw = false, hasOutfit = false, hasSuperMutant = false;
			auto inspectStr = [&](const char* s) {
				if (!s || !s[0]) return;
				if (ContainsLowerSubstr(s, "powerarmor") || ContainsLowerSubstr(s, "t45") || ContainsLowerSubstr(s, "t51") ||
					ContainsLowerSubstr(s, "enclave") || ContainsLowerSubstr(s, "remnant") || ContainsLowerSubstr(s, "hellfire") ||
					ContainsLowerSubstr(s, "tesla") || ContainsLowerSubstr(s, "scorchedsierra") || ContainsLowerSubstr(s, "gannon") ||
					ContainsLowerSubstr(s, "salvagedpa")) {
					hasPowerArmor = true; hasOutfit = true;
				} else if (ContainsLowerSubstr(s, "combatarmor") || ContainsLowerSubstr(s, "ranger") || ContainsLowerSubstr(s, "riot") ||
					ContainsLowerSubstr(s, "recon") || ContainsLowerSubstr(s, "leather") || ContainsLowerSubstr(s, "metalarmor") ||
					ContainsLowerSubstr(s, "raider") || ContainsLowerSubstr(s, "merc") || ContainsLowerSubstr(s, "vault") ||
					ContainsLowerSubstr(s, "ncrtrooper") || ContainsLowerSubstr(s, "legion") || ContainsLowerSubstr(s, "boot") ||
					ContainsLowerSubstr(s, "armor") || ContainsLowerSubstr(s, "stealth")) {
					hasCombatBoot = true; hasOutfit = true;
				} else if (ContainsLowerSubstr(s, "suit") || ContainsLowerSubstr(s, "formal") || ContainsLowerSubstr(s, "dress") ||
					ContainsLowerSubstr(s, "prewar") || ContainsLowerSubstr(s, "duster") || ContainsLowerSubstr(s, "gambler") ||
					ContainsLowerSubstr(s, "benny") || ContainsLowerSubstr(s, "king") || ContainsLowerSubstr(s, "tux") ||
					ContainsLowerSubstr(s, "cowboy") || ContainsLowerSubstr(s, "settler") || ContainsLowerSubstr(s, "wanderer") ||
					ContainsLowerSubstr(s, "sheriff") || ContainsLowerSubstr(s, "sleepwear") || ContainsLowerSubstr(s, "robe") ||
					ContainsLowerSubstr(s, "shoe") || ContainsLowerSubstr(s, "outfit")) {
					hasDress = true; hasOutfit = true;
				} else if (ContainsLowerSubstr(s, "supermutant") || ContainsLowerSubstr(s, "nightkin")) {
					hasSuperMutant = true; hasOutfit = true;
				} else if (ContainsLowerSubstr(s, "feral") || ContainsLowerSubstr(s, "barefoot") || ContainsLowerSubstr(s, "tribal") ||
					ContainsLowerSubstr(s, "whitelegs") || ContainsLowerSubstr(s, "sorrows") || ContainsLowerSubstr(s, "deadhorses")) {
					hasBarefoot = true;
				} else if (ContainsLowerSubstr(s, "dog") || ContainsLowerSubstr(s, "coyote") || ContainsLowerSubstr(s, "deathclaw") ||
					ContainsLowerSubstr(s, "gecko") || ContainsLowerSubstr(s, "yaoguai") || ContainsLowerSubstr(s, "molerat") ||
					ContainsLowerSubstr(s, "nightstalker")) {
					hasPaw = true;
				}
			};
			NiNode* root = actor->GetNode();
			if (root) {
				NiAVObject* stack[128];
				int top = 0, seen = 0;
				stack[top++] = root;
				while (top > 0 && seen < 256) {
					NiAVObject* obj = stack[--top];
					if (!obj) continue;
					seen++;
					inspectStr(obj->m_pcName);
					if (NiNode* node = obj->IsNiNode()) {
						for (UInt32 ci = 0; ci < node->m_children.end && top < 128; ci++) {
							if (node->m_children.data[ci]) stack[top++] = node->m_children.data[ci];
						}
					} else if (obj->IsGeometry()) {
						NiGeometry* geo = (NiGeometry*)obj;
						BSShaderProperty* prop = (BSShaderProperty*)geo->GetProperty(NiProperty::PropertyType::kType_Shade);
						if (prop) {
							const UInt32 vt = *(UInt32*)prop;
							if (vt == 0x10AE0D0u || vt == 0x10B9910u) {
								BSShaderPPLightingProperty* lp = (BSShaderPPLightingProperty*)prop;
								const NiSourceTexture* diff = lp->ppTextures[0] ? lp->ppTextures[0][0] : nullptr;
								if (diff && diff->ddsPath1) inspectStr(diff->ddsPath1);
							}
						}
					}
				}
			}
			if (hasPaw) { style = 4; scaleMul = 1.05f; }
			else if (hasPowerArmor) { style = 1; scaleMul = 1.32f; }
			else if (hasSuperMutant) { style = 1; scaleMul = 1.38f; }
			else if (hasCombatBoot) { style = 0; scaleMul = 1.0f; }
			else if (hasDress) { style = 2; scaleMul = 0.94f; }
			else if (hasBarefoot || !hasOutfit) { style = 3; scaleMul = 0.92f; }
		}
		outStyle = style;
		outScaleMul = scaleMul;
	}

	inline bool ReadPlayerPosRaw(float* outPos, float& outYaw, int& outFootStyle, float& outFootScale, bool scanFootwear) {
		__try {
			if (Player) {
				outPos[0] = Player->pos.x;
				outPos[1] = Player->pos.y;
				outPos[2] = Player->pos.z;
				outYaw = -Player->rot.z;
				if (scanFootwear) ScanActorFootwearSafe((Actor*)Player, 0xFF, outFootStyle, outFootScale);
				return true;
			}
		} __except (EXCEPTION_EXECUTE_HANDLER) {}
		return false;
	}

	inline bool ReadPlayerPos(float* outPos, float& outYaw, int& outFootStyle, float& outFootScale, double now) {
		outFootStyle = 0;
		outFootScale = 1.0f;
		auto it = FootwearCache.find(0x14u);
		const bool cached = (it != FootwearCache.end() && (now - it->second.checkedAt) < 2.0);
		if (cached) {
			outFootStyle = it->second.style;
			outFootScale = it->second.scaleMul;
		}
		if (!ReadPlayerPosRaw(outPos, outYaw, outFootStyle, outFootScale, !cached)) return false;
		if (!cached) FootwearCache[0x14u] = { outFootStyle, outFootScale, now };
		return true;
	}

	inline UInt32 ReadSpaceKey(bool isExterior) {
		__try {
			if (Player && Player->parentCell) {
				if (Player->parentCell->IsInterior()) return Player->parentCell->refID;
				return Player->parentCell->worldSpace ? Player->parentCell->worldSpace->refID : 0x0000003Cu;
			}
		} __except (EXCEPTION_EXECUTE_HANDLER) {}
		return isExterior ? 0x0000003Cu : 0xFFFFFFFFu;
	}

	struct TestPoolState {
		double startAt = 0.0;
		double duration = 4.5;
		int    patchSlot = -1;
		UInt32 spaceKey = 0;
		float  pos[3] = {};
		bool   justSpawned = false;
	};
	inline std::vector<TestPoolState> TestPools;

	inline std::atomic<bool> PendingReset{ false };
	inline std::atomic<bool> PendingRewet{ false };
	inline std::atomic<bool> PendingTestPool{ false };
	inline int RewetGpuFrames = 0;
	inline bool TestPoolPulseFrame = false;

	inline void RequestReset() { PendingReset.store(true, std::memory_order_release); }
	inline void RequestRewet() { PendingRewet.store(true, std::memory_order_release); }
	inline void RequestTestPool() { PendingTestPool.store(true, std::memory_order_release); }

	inline void PurgeActorBlood(UInt32 refID, BodyState& b, double now) {
		for (auto it = Geysers.begin(); it != Geysers.end();) {
			if (it->refID == refID) it = Geysers.erase(it); else ++it;
		}
		for (auto it = Bursts.begin(); it != Bursts.end();) {
			if (it->ownerRefID == refID) it = Bursts.erase(it); else ++it;
		}
		for (auto it = GibChunks.begin(); it != GibChunks.end();) {
			if (it->ownerRefID == refID) it = GibChunks.erase(it); else ++it;
		}
		for (auto it = BloodBlobs.begin(); it != BloodBlobs.end();) {
			if (it->ownerRefID == refID) it = BloodBlobs.erase(it); else ++it;
		}
		for (auto it = Splats.begin(); it != Splats.end();) {
			if (it->ownerRefID == refID) it = Splats.erase(it); else ++it;
		}
		for (auto it = LensDrops.begin(); it != LensDrops.end();) {
			if (it->ownerRefID == refID) it = LensDrops.erase(it); else ++it;
		}
		if (b.patchSlot >= 0 && b.patchSlot < kMaxPatches && Patches[b.patchSlot].active &&
			(b.deadAt < 0.0 || (now - b.deadAt) < 2.5)) {
			const int slot = b.patchSlot;
			Patches[slot].active = false;
			Patches[slot].needsClear = true;
			for (auto it = WetZones.begin(); it != WetZones.end();) {
				if (it->patchSlot == slot) it = WetZones.erase(it); else ++it;
			}
			b.patchSlot = -1;
		}
	}

	inline void ClearTransientFx() {
		Walks.clear();
		LimbRests.clear();
		Geysers.clear();
		Bursts.clear();
		MicroSplashes.clear();
		GibChunks.clear();
		BloodBlobs.clear();
		LensDrops.clear();
		PendingJets.valid = false;
	}

	inline void ResetSimulation() {
		for (int i = 0; i < kMaxPatches; i++) Patches[i] = PatchSlot{};
		Bodies.clear();
		Walks.clear();
		LimbRests.clear();
		Walkers.clear();
		FormBloodCache.clear();
		SpeciesBloodColor.clear();
		Geysers.clear();
		Bursts.clear();
		MicroSplashes.clear();
		GibChunks.clear();
		BloodBlobs.clear();
		LensDrops.clear();
		Splats.clear();
		SeenBloodDecalPtrs.clear();
		DecalTrackerPrimed = false;
		Footprints.clear();
		WetZones.clear();
		TestPools.clear();
		RewetGpuFrames = 0;
		TestPoolPulseFrame = false;
		SplatWriteCursor = 0;
		FootprintWriteCursor = 0;
		LensWriteCursor = 0;
		GibWriteCursor = 0;
		SplashWriteCursor = 0;
		PendingJets.valid = false;
		PuddleMap::ResetStepRipples();
		LastGameDays = -1.0;
		ClockCheckGameHour = -1.0f;
		ClockCheckGameDays = -1.0;
		ClockCheckRealAccum = 0.0;
		GameClockFrozen = false;
	}

	inline int AllocatePatch(float centerX, float centerY, float groundZ, float slopeX, float slopeY, UInt32 spaceKey, double now, const float* camPos, const float* camFwd, bool allowEvict = true, const float* bloodCol = nullptr) {
		int bestSlot = -1;
		for (int i = 0; i < kMaxPatches; i++) {
			if (!Patches[i].active) { bestSlot = i; break; }
		}
		if (bestSlot < 0) {
			if (!allowEvict) return -1;
			const float fLen = camFwd ? sqrtf(camFwd[0] * camFwd[0] + camFwd[1] * camFwd[1]) : 0.0f;
			const float fx = fLen > 1e-4f ? (camFwd[0] / fLen) : 0.0f;
			const float fy = fLen > 1e-4f ? (camFwd[1] / fLen) : 0.0f;
			double bestScore = -1e30;
			for (int i = 0; i < kMaxPatches; i++) {
				const PatchSlot& p = Patches[i];
				const float cx = p.ox + 0.5f * kTileSize * kTexelSize;
				const float cy = p.oy + 0.5f * kTileSize * kTexelSize;
				const float dx = cx - camPos[0], dy = cy - camPos[1];
				const float dist = sqrtf(dx * dx + dy * dy);
				const float invD = dist > 1.0f ? (1.0f / dist) : 0.0f;
				const float fwdDot = (fLen > 1e-4f && dist > 1.0f) ? ((dx * fx + dy * fy) * invD) : 0.0f;
				const double quietAge = (std::min)(now - p.lastEmitAt, 300.0);
				const double otherSpaceBonus = (p.spaceKey != spaceKey) ? 1000000.0 : 0.0;
				const double behindBonus = (fwdDot < -0.15f && dist > 180.0f) ? 4000.0 : 0.0;
				const double score = otherSpaceBonus + behindBonus + (double)dist * 4.0 + quietAge * 1.5;
				if (score > bestScore) { bestScore = score; bestSlot = i; }
			}
		}
		if (bestSlot < 0) return -1;

		const float halfSpan = 0.5f * (float)kTileSize * kTexelSize;
		PatchSlot& s = Patches[bestSlot];
		s.active = true;
		s.needsClear = true;
		s.spaceKey = spaceKey;
		s.ox = floorf((centerX - halfSpan) / kTexelSize) * kTexelSize;
		s.oy = floorf((centerY - halfSpan) / kTexelSize) * kTexelSize;
		s.originZ = groundZ;
		s.slopeX = slopeX;
		s.slopeY = slopeY;
		CopyBloodColor(s.color, bloodCol ? bloodCol : kDefaultBloodColor);
		s.bornAt = now;
		s.lastEmitAt = now;
		s.lastSeenAt = now;
		s.wetSince = now;
		return bestSlot;
	}

	inline bool PointInsidePatchSafe(const PatchSlot& p, float wx, float wy, float marginTexels) {
		if (!p.active) return false;
		const float minX = p.ox + marginTexels * kTexelSize;
		const float maxX = p.ox + ((float)kTileSize - marginTexels) * kTexelSize;
		const float minY = p.oy + marginTexels * kTexelSize;
		const float maxY = p.oy + ((float)kTileSize - marginTexels) * kTexelSize;
		return wx >= minX && wx <= maxX && wy >= minY && wy <= maxY;
	}

	inline int FindOrAllocPatchAt(float wx, float wy, float groundZ, float slopeX, float slopeY, float margin, UInt32 spaceKey, double now, const float* camPos, const float* camFwd, bool allowEvict = true, const float* bloodCol = nullptr) {
		const float* col = bloodCol ? bloodCol : kDefaultBloodColor;
		for (int i = 0; i < kMaxPatches; i++) {
			if (Patches[i].spaceKey == spaceKey && PointInsidePatchSafe(Patches[i], wx, wy, margin) &&
				fabsf(groundZ - Patches[i].originZ) < 58.0f && ColorDiffL1(Patches[i].color, col) < 0.25f) {
				return i;
			}
		}
		return AllocatePatch(wx, wy, groundZ, slopeX, slopeY, spaceKey, now, camPos, camFwd, allowEvict, col);
	}

	inline void AddWetZone(float x, float y, float z, float radius, double expireAt, int patchSlot, UInt32 spaceKey, const float* bloodCol = nullptr) {
		const float* col = bloodCol ? bloodCol : kDefaultBloodColor;
		for (WetZone& wz : WetZones) {
			if (wz.spaceKey != spaceKey) continue;
			const float dx = wz.x - x, dy = wz.y - y;
			if ((dx * dx + dy * dy) < 28.0f * 28.0f && fabsf(wz.z - z) < 24.0f && ColorDiffL1(wz.color, col) < 0.25f) {
				wz.radius = (std::max)(wz.radius, radius);
				wz.expireAt = (std::max)(wz.expireAt, expireAt);
				return;
			}
		}
		if (WetZones.size() >= 256) {
			size_t oldest = 0;
			for (size_t i = 1; i < WetZones.size(); i++) if (WetZones[i].expireAt < WetZones[oldest].expireAt) oldest = i;
			WetZones.erase(WetZones.begin() + (ptrdiff_t)oldest);
		}
		WetZone wz = {};
		wz.x = x; wz.y = y; wz.z = z;
		wz.radius = radius;
		wz.expireAt = expireAt;
		wz.patchSlot = patchSlot;
		wz.spaceKey = spaceKey;
		CopyBloodColor(wz.color, col);
		WetZones.push_back(wz);
	}

	inline void PushSplat(const SplatState& s) {
		if (Splats.size() < (size_t)kMaxStoredSplats) {
			Splats.push_back(s);
		} else {
			Splats[SplatWriteCursor % kMaxStoredSplats] = s;
			SplatWriteCursor++;
		}
	}

	inline void PushFootprint(const FootprintState& fp) {
		if (Footprints.size() < (size_t)kMaxStoredFootprints) {
			Footprints.push_back(fp);
		} else {
			Footprints[FootprintWriteCursor % kMaxStoredFootprints] = fp;
			FootprintWriteCursor++;
		}
	}

	inline void PushLensDrop(const LensDropState& ld) {
		if (LensDrops.size() < (size_t)kMaxLensDrops) {
			LensDrops.push_back(ld);
		} else {
			LensDrops[LensWriteCursor % kMaxLensDrops] = ld;
			LensWriteCursor++;
		}
	}

	inline void PushGibChunk(const GibChunkState& gc) {
		if (GibChunks.size() < (size_t)kMaxGibChunks) {
			GibChunks.push_back(gc);
		} else {
			GibChunks[GibWriteCursor % kMaxGibChunks] = gc;
			GibWriteCursor++;
		}
	}

	inline void PushMicroSplash(const MicroSplashState& ms) {
		if (MicroSplashes.size() < (size_t)kMaxMicroSplashes) {
			MicroSplashes.push_back(ms);
		} else {
			MicroSplashes[SplashWriteCursor % kMaxMicroSplashes] = ms;
			SplashWriteCursor++;
		}
	}

	// UNOFFICIAL 2026-12-25 Native FNV 3D Sound Playback via BSAudioManager (verified against FNV 1.4.0.525 / JIP LN):
	// Vanilla FalloutNV.esm SOUN FormIDs:
	//   FSTWaterSneakL = 0x00020617, FSTWaterSneakR = 0x00020618
	//   FSTWaterWalkL  = 0x00020615, FSTWaterWalkR  = 0x00020616
	//   FSTWaterRunL   = 0x00027051, FSTWaterRunR   = 0x00027052
	//   FSTWaterLand   = 0x00020619
	struct FnvSoundHandle {
		UInt32 id;
		UInt8  byte04;
		UInt8  pad[3];
		UInt32 unk08;
	};
	static_assert(sizeof(FnvSoundHandle) == 12, "FnvSoundHandle size mismatch");

	inline void PlayFnvSound3D(UInt32 formID, float x, float y, float z) {
		if (formID == 0 || !TheSettingManager || TheSettingManager->GameLoading) return;
		__try {
			TESForm* form = CdeclCall<TESForm*>(0x004839C0u, formID);
			if (!form) return;
			FnvSoundHandle snd = { 0xFFFFFFFFu, 0, { 0, 0, 0 }, 0 };
			using InitSoundFn = void(__thiscall*)(void*, FnvSoundHandle*, UInt32, UInt32);
			using SetPosFn    = void(__thiscall*)(FnvSoundHandle*, float, float, float);
			using PlayFn      = void(__thiscall*)(FnvSoundHandle*, UInt32);
			((InitSoundFn)0x00AE5870u)((void*)0x011F6EF0u, &snd, formID, 0x00000102u);
			if (snd.id != 0xFFFFFFFFu) {
				((SetPosFn)0x00AD8B60u)(&snd, x, y, z);
				((PlayFn)0x00AD8830u)(&snd, 0u);
			}
		} __except (EXCEPTION_EXECUTE_HANDLER) {}
	}

	struct PuddleStepContext {
		bool  active = false;
		bool  visuals = false;
		bool  audio = false;
		float strength = 1.0f;
		float level = 0.0f;
		float coverage = 0.0f;
		float edgeSoftness = 0.1f;
		float invSize = 1.0f / 250.0f;
		float quality = 0.0f;
	};

	struct BloodStepContext {
		bool footprints = true;
		bool splashVisuals = true;
		bool splashAudio = true;
	};

	inline void SpawnLensDroplets(const float* origin, const float* playerPos, UInt32 seedBase, int dropCount, bool bMovie, double now, const float* bloodCol = nullptr, UInt32 ownerRefID = 0) {
		const float* col = bloodCol ? bloodCol : kDefaultBloodColor;
		const float dx = origin[0] - playerPos[0], dy = origin[1] - playerPos[1], dz = origin[2] - playerPos[2];
		const float dist = sqrtf(dx * dx + dy * dy + dz * dz + 1e-4f);
		const float lensReach = bMovie ? 440.0f : 275.0f;
		if (dist >= lensReach) return;

		const float prox = 1.0f - (dist / lensReach);
		for (int i = 0; i < dropCount; i++) {
			const float ang = Hash01(seedBase * 7u + i * 97u) * 6.28318f;
			const float ring = 0.27f + 0.21f * Hash01(seedBase * 13u + i * 61u);
			LensDropState ld = {};
			ld.ownerRefID = ownerRefID;
			ld.bornAt = now;
			ld.maxAge = (3.8f + 2.6f * Hash01(seedBase + i * 43u)) * (bMovie ? 1.3f : 1.0f);
			ld.u = std::clamp(0.5f + cosf(ang) * ring * 1.15f, 0.05f, 0.95f);
			ld.v = std::clamp(0.5f + sinf(ang) * ring * 0.95f, 0.06f, 0.86f);
			ld.rad = (0.007f + 0.008f * Hash01(seedBase + i * 31u)) * (0.72f + 0.35f * prox) * (bMovie ? 1.12f : 0.95f);
			ld.seed = Hash01(seedBase + i * 151u) * 50.0f;
			ld.dripLen = (0.04f + 0.07f * Hash01(seedBase + i * 83u)) * (bMovie ? 1.20f : 1.0f);
			CopyBloodColor(ld.color, col);
			PushLensDrop(ld);
		}
	}

	inline void SpawnGibBurstAndLens(const float* origin, float groundZ, float slopeX, float slopeY, UInt32 spaceKey,
		const float* playerPos, float power, bool dismembered, UInt32 seedBase, bool burstsOn, bool lensOn, bool bMovie, double now, const float* bloodCol = nullptr, UInt32 ownerRefID = 0) {
		const float* col = bloodCol ? bloodCol : kDefaultBloodColor;

		float awayX = origin[0] - playerPos[0];
		float awayY = origin[1] - playerPos[1];
		float awayZ = origin[2] - playerPos[2];
		const float distSq = awayX * awayX + awayY * awayY + awayZ * awayZ;
		const float dist = sqrtf(distSq + 1e-4f);

		if (burstsOn && Bursts.size() < (size_t)kMaxBursts) {
			BurstState bs = {};
			bs.ownerRefID = ownerRefID;
			bs.startAt = now;
			bs.duration = (dismembered ? 1.05 : 0.78) * (bMovie ? 1.25 : 1.0);
			bs.origin[0] = origin[0];
			bs.origin[1] = origin[1];
			bs.origin[2] = origin[2] + 10.0f;
			bs.dir[0] = awayX / dist;
			bs.dir[1] = awayY / dist;
			bs.dir[2] = 0.28f;
			bs.power = power * (bMovie ? 1.38f : 1.0f);
			bs.speed = (dismembered ? 245.0f : 185.0f) * (bMovie ? 1.25f : 1.0f);
			bs.mist = (dismembered ? 1.15f : 0.75f) * (bMovie ? 1.25f : 1.0f);
			bs.seed = Hash01(seedBase * 19u + 7u) * 200.0f;
			CopyBloodColor(bs.color, col);
			Bursts.push_back(bs);
		}

		// Directional ballistic floor spatter fan + surrounding micro-droplet spray ring
		// Radiates outward past the pool shoreline so kills have crisp gritty splatter on dirt/concrete even with HideVanillaDecals=true
		{
			const float baseAng = atan2f(awayY, awayX);
			const int fanSpats = dismembered ? (bMovie ? 5 : 4) : (bMovie ? 4 : 3);
			for (int i = 0; i < fanSpats; i++) {
				const UInt32 h = seedBase * 67u + (UInt32)i * 157u;
				const float spread = (Hash01(h + 1u) - 0.5f) * (i < 2 ? 1.25f : 3.20f);
				const float ang = baseAng + spread;
				const float rOff = (i < 2 ? 24.0f : 36.0f) + 52.0f * Hash01(h + 2u);
				SplatState fs = {};
				fs.ownerRefID = ownerRefID;
				fs.bornAt = now;
				fs.spaceKey = spaceKey;
				fs.origin[0] = origin[0] + cosf(ang) * rOff;
				fs.origin[1] = origin[1] + sinf(ang) * rOff;
				fs.origin[2] = groundZ + slopeX * (fs.origin[0] - origin[0]) + slopeY * (fs.origin[1] - origin[1]);
				fs.dir[0] = cosf(ang); fs.dir[1] = sinf(ang); fs.dir[2] = 0.0f;
				fs.radius = (22.0f + 24.0f * Hash01(h + 3u)) * (dismembered ? 1.18f : 1.0f) * (bMovie ? 1.25f : 1.0f);
				fs.reach = 1.45f + 1.05f * Hash01(h + 4u);
				fs.seed = Hash01(h + 5u) * 200.0f;
				fs.strength = 1.10f + 0.35f * Hash01(h + 6u);
				fs.maxDrip = -1.0f; // floor spatter sentinel
				CopyBloodColor(fs.color, col);
				PushSplat(fs);
			}
			// Wide surrounding spray-mist / satellite droplet halo around the body
			const int ringSpats = dismembered ? 3 : 2;
			for (int i = 0; i < ringSpats; i++) {
				const UInt32 h = seedBase * 109u + (UInt32)i * 223u;
				const float ang = baseAng + ((float)i - 0.5f * (float)(ringSpats - 1)) * 2.1f + (Hash01(h + 1u) - 0.5f) * 0.9f;
				const float rOff = 18.0f + 42.0f * Hash01(h + 2u);
				SplatState fs = {};
				fs.ownerRefID = ownerRefID;
				fs.bornAt = now;
				fs.spaceKey = spaceKey;
				fs.origin[0] = origin[0] + cosf(ang) * rOff;
				fs.origin[1] = origin[1] + sinf(ang) * rOff;
				fs.origin[2] = groundZ + slopeX * (fs.origin[0] - origin[0]) + slopeY * (fs.origin[1] - origin[1]);
				fs.dir[0] = cosf(ang); fs.dir[1] = sinf(ang); fs.dir[2] = 0.0f;
				fs.radius = (34.0f + 26.0f * Hash01(h + 3u)) * (bMovie ? 1.20f : 1.0f);
				fs.reach = 1.20f + 0.65f * Hash01(h + 4u);
				fs.seed = Hash01(h + 5u) * 200.0f + 37.0f;
				fs.strength = 0.85f + 0.25f * Hash01(h + 6u);
				fs.maxDrip = -2.0f; // fine micro-spray halo sentinel (< -1.5)
				CopyBloodColor(fs.color, col);
				PushSplat(fs);
			}
		}

		// Extra temporary 3D tumbling gore meat/bone chunks that bounce on the floor & fade after landing
		if (burstsOn && dismembered) {
			const int chunkCount = bMovie ? 12 : 7;
			for (int i = 0; i < chunkCount; i++) {
				const UInt32 h = seedBase * 73u + (UInt32)i * 193u;
				const float ang = Hash01(h + 1u) * 6.28318f;
				const float spd = (95.0f + 135.0f * Hash01(h + 2u)) * (bMovie ? 1.20f : 1.0f);
				const float up = 135.0f + 150.0f * Hash01(h + 3u);
				GibChunkState gc = {};
				gc.ownerRefID = ownerRefID;
				gc.bornAt = now;
				gc.settledAt = -1.0;
				gc.stayDur = 1.4f + 1.2f * Hash01(h + 4u);
				gc.pos[0] = origin[0] + cosf(ang) * 6.0f;
				gc.pos[1] = origin[1] + sinf(ang) * 6.0f;
				gc.pos[2] = origin[2] + 12.0f + 10.0f * Hash01(h + 5u);
				gc.vel[0] = cosf(ang) * spd + (awayX / dist) * 45.0f;
				gc.vel[1] = sinf(ang) * spd + (awayY / dist) * 45.0f;
				gc.vel[2] = up;
				gc.rot[0] = Hash01(h + 6u) * 6.28f;
				gc.rot[1] = Hash01(h + 7u) * 6.28f;
				gc.rot[2] = Hash01(h + 8u) * 6.28f;
				gc.angVel[0] = (Hash01(h + 9u) - 0.5f) * 18.0f;
				gc.angVel[1] = (Hash01(h + 10u) - 0.5f) * 18.0f;
				gc.angVel[2] = (Hash01(h + 11u) - 0.5f) * 18.0f;
				const float sz = 1.15f + 1.15f * Hash01(h + 12u);
				gc.scale[0] = sz * (1.0f + 0.55f * Hash01(h + 13u));
				gc.scale[1] = sz * (0.70f + 0.40f * Hash01(h + 14u));
				gc.scale[2] = sz * (0.55f + 0.35f * Hash01(h + 15u));
				gc.groundZ = groundZ;
				gc.slopeX = slopeX;
				gc.slopeY = slopeY;
				gc.refX = origin[0];
				gc.refY = origin[1];
				gc.seed = 1.0f + Hash01(h + 16u) * 90.0f;
				gc.hasBone = (i % 3 == 0);
				const float trU = Hash01(h + 17u);
				gc.trailWidth = (trU < 0.25f) ? 0.0f : (0.30f + 1.15f * powf((trU - 0.25f) / 0.75f, 1.35f));
				gc.spaceKey = spaceKey;
				CopyBloodColor(gc.color, col);
				PushGibChunk(gc);
			}
		}

		// Close-range impact lens droplets (Brutal Doom visor splatter, biased toward outer visor ring)
		if (lensOn) {
			SpawnLensDroplets(origin, playerPos, seedBase, dismembered ? (bMovie ? 6 : 4) : (bMovie ? 3 : 2), bMovie, now, col, ownerRefID);
		}
	}

	inline void SpawnWallBlasts(const float* origin, const float* playerPos, float strength, float sizeScale, float bMovieScale, UInt32 seedBase, bool dismembered, UInt32 spaceKey, double now, const float* bloodCol = nullptr, UInt32 ownerRefID = 0) {
		const float* col = bloodCol ? bloodCol : kDefaultBloodColor;
		float awayX = origin[0] - playerPos[0];
		float awayY = origin[1] - playerPos[1];
		float len = sqrtf(awayX * awayX + awayY * awayY);
		if (len < 1.0f) {
			const float a = Hash01(seedBase) * 6.28318f;
			awayX = cosf(a); awayY = sinf(a);
		} else {
			awayX /= len; awayY /= len;
		}

		const int count = dismembered ? (bMovieScale > 1.2f ? 4 : 3) : (bMovieScale > 1.2f ? 2 : 1);
		for (int i = 0; i < count; i++) {
			SplatState s = {};
			s.ownerRefID = ownerRefID;
			s.bornAt = now;
			s.spaceKey = spaceKey;
			s.origin[0] = origin[0];
			s.origin[1] = origin[1];
			s.origin[2] = origin[2] + (i == 1 ? 20.0f : 6.0f);

			const float yawOff = (Hash01(seedBase + i * 71u) - 0.5f) * (i == 0 ? 0.55f : 2.9f);
			const float c = cosf(yawOff), sn = sinf(yawOff);
			float dx = awayX * c - awayY * sn;
			float dy = awayX * sn + awayY * c;
			float dz = (i == 2) ? (0.75f + 0.4f * Hash01(seedBase + 99u)) : (-0.12f + 0.42f * Hash01(seedBase + i * 37u));
			const float invL = 1.0f / sqrtf(dx * dx + dy * dy + dz * dz + 1e-6f);
			s.dir[0] = dx * invL; s.dir[1] = dy * invL; s.dir[2] = dz * invL;

			s.radius = (48.0f + 28.0f * Hash01(seedBase + i * 19u)) * sizeScale * bMovieScale;
			s.reach = (135.0f + 65.0f * Hash01(seedBase + i * 23u)) * sizeScale * (0.90f + 0.30f * bMovieScale);
			s.seed = Hash01(seedBase + i * 113u) * 100.0f;
			s.strength = strength * (i == 0 ? 1.15f : 0.92f) * (0.95f + 0.25f * bMovieScale);
			// Logical drip probability: heavy/primary blasts almost always carry enough pooled mass to drip (~86%),
			// while lighter/secondary spray hits drip ~68% of the time (~32% cling cleanly without dripping).
			const float dripChance = (dismembered && i == 0) ? 0.88f : (dismembered ? 0.72f : 0.65f);
			const float dripRoll = Hash01(seedBase + i * 67u + 17u);
			if (dripRoll < dripChance) {
				const float dripU = Hash01(seedBase + i * 53u);
				// Organic distribution from short sluggish runs to heavy arterial streaks
				s.maxDrip = (34.0f + 68.0f * powf(dripU, 1.25f)) * sizeScale * bMovieScale;
			} else {
				s.maxDrip = 0.0f;
			}
			CopyBloodColor(s.color, col);
			PushSplat(s);
		}
	}

	inline void SpawnTotalGibExplosion(const float* origin, float groundZ, float slopeX, float slopeY, UInt32 spaceKey,
		const float* playerPos, float wallSplatScale, bool wallSplatsOn, bool burstsOn, bool lensOn, bool bMovie, UInt32 seedBase, double now, const float* bloodCol = nullptr, UInt32 ownerRefID = 0) {
		const float* col = bloodCol ? bloodCol : kDefaultBloodColor;

		const float baseZ = (std::max)(origin[2], groundZ + 12.0f);

		// Two overlapping 360-degree chunky blood-blob burst waves (negative power signals blob mode in BloodJets.comp)
		if (burstsOn) {
			for (int wave = 0; wave < 2 && Bursts.size() < (size_t)kMaxBursts; wave++) {
				BurstState bs = {};
				bs.ownerRefID = ownerRefID;
				bs.startAt = now;
				bs.duration = (wave == 0 ? (bMovie ? 1.95 : 1.55) : (bMovie ? 2.10 : 1.70));
				bs.origin[0] = origin[0];
				bs.origin[1] = origin[1];
				bs.origin[2] = baseZ + (wave == 0 ? 10.0f : 6.0f);
				bs.dir[0] = 0.0f;
				bs.dir[1] = 0.0f;
				bs.dir[2] = 0.35f;
				bs.power = -(wave == 0 ? (bMovie ? 2.15f : 1.65f) : (bMovie ? 2.45f : 1.95f));
				bs.speed = (wave == 0 ? (bMovie ? 340.0f : 290.0f) : (bMovie ? 235.0f : 195.0f));
				bs.mist = (wave == 0) ? (bMovie ? 1.55f : 1.25f) : 0.0f;
				bs.seed = Hash01(seedBase * 29u + (UInt32)wave * 97u + 13u) * 200.0f;
				CopyBloodColor(bs.color, col);
				Bursts.push_back(bs);
			}

			// Omnidirectional bouncing meat & bone chunks
			const int chunkCount = bMovie ? 20 : 14;
			for (int i = 0; i < chunkCount; i++) {
				const UInt32 h = seedBase * 89u + (UInt32)i * 211u;
				const float ang = ((float)i + 0.75f * Hash01(h + 1u)) * (6.28318f / (float)chunkCount);
				const float spd = (105.0f + 180.0f * Hash01(h + 2u)) * (bMovie ? 1.22f : 1.0f);
				const float up = 155.0f + 180.0f * Hash01(h + 3u);
				GibChunkState gc = {};
				gc.ownerRefID = ownerRefID;
				gc.bornAt = now;
				gc.settledAt = -1.0;
				gc.stayDur = 1.4f + 1.2f * Hash01(h + 4u);
				gc.pos[0] = origin[0] + cosf(ang) * 7.0f;
				gc.pos[1] = origin[1] + sinf(ang) * 7.0f;
				gc.pos[2] = baseZ + 8.0f * Hash01(h + 5u);
				gc.vel[0] = cosf(ang) * spd;
				gc.vel[1] = sinf(ang) * spd;
				gc.vel[2] = up;
				gc.rot[0] = Hash01(h + 6u) * 6.28f;
				gc.rot[1] = Hash01(h + 7u) * 6.28f;
				gc.rot[2] = Hash01(h + 8u) * 6.28f;
				gc.angVel[0] = (Hash01(h + 9u) - 0.5f) * 20.0f;
				gc.angVel[1] = (Hash01(h + 10u) - 0.5f) * 20.0f;
				gc.angVel[2] = (Hash01(h + 11u) - 0.5f) * 20.0f;
				const float sz = 1.20f + 1.25f * Hash01(h + 12u);
				gc.scale[0] = sz * (1.0f + 0.6f * Hash01(h + 13u));
				gc.scale[1] = sz * (0.72f + 0.42f * Hash01(h + 14u));
				gc.scale[2] = sz * (0.55f + 0.38f * Hash01(h + 15u));
				gc.groundZ = groundZ;
				gc.slopeX = slopeX;
				gc.slopeY = slopeY;
				gc.refX = origin[0];
				gc.refY = origin[1];
				gc.seed = 1.0f + Hash01(h + 16u) * 90.0f;
				gc.hasBone = (i % 3 == 0);
				const float trU = Hash01(h + 17u);
				gc.trailWidth = (trU < 0.25f) ? 0.0f : (0.30f + 1.15f * powf((trU - 0.25f) / 0.75f, 1.35f));
				gc.spaceKey = spaceKey;
				CopyBloodColor(gc.color, col);
				PushGibChunk(gc);
			}

			// Ballistic blood blobs tracked on CPU: skewed 3-tier sizes landing as crisp ground spatters & irregular pools
			const int blobCount = bMovie ? 34 : 22;
			for (int i = 0; i < blobCount; i++) {
				if (BloodBlobs.size() >= 256) BloodBlobs.erase(BloodBlobs.begin());
				const UInt32 h = seedBase * 137u + (UInt32)i * 251u;
				const float ang = ((float)i + 0.85f * Hash01(h + 1u)) * (6.28318f / (float)blobCount);
				const float szU = Hash01(h + 5u);
				float blobRad, blobVol, spdMin, spdSpan, upMin, upSpan;
				bool spatterOnly = false;
				bool addSpatter = true;
				if (szU < 0.48f) {
					const float t = szU / 0.48f;
					blobRad = 2.8f + 2.7f * t;
					blobVol = 0.22f + 0.20f * t;
					spdMin = 135.0f; spdSpan = 175.0f;
					upMin = 135.0f; upSpan = 175.0f;
					spatterOnly = true;
				} else if (szU < 0.82f) {
					const float t = (szU - 0.48f) / 0.34f;
					blobRad = 6.0f + 5.0f * t;
					blobVol = 0.48f + 0.37f * t;
					spdMin = 95.0f; spdSpan = 145.0f;
					upMin = 115.0f; upSpan = 160.0f;
					spatterOnly = (Hash01(h + 7u) < 0.45f);
				} else {
					const float t = (szU - 0.82f) / 0.18f;
					blobRad = 12.0f + 6.5f * t;
					blobVol = 0.90f + 0.55f * t;
					spdMin = 60.0f; spdSpan = 110.0f;
					upMin = 85.0f; upSpan = 130.0f;
					spatterOnly = false;
				}
				const float spd = (spdMin + spdSpan * Hash01(h + 2u)) * (bMovie ? 1.18f : 1.0f);
				const float up = upMin + upSpan * Hash01(h + 3u);
				BloodBlobState bb = {};
				bb.ownerRefID = ownerRefID;
				bb.pos[0] = origin[0] + cosf(ang) * 5.0f;
				bb.pos[1] = origin[1] + sinf(ang) * 5.0f;
				bb.pos[2] = baseZ + 6.0f * Hash01(h + 4u);
				bb.vel[0] = cosf(ang) * spd;
				bb.vel[1] = sinf(ang) * spd;
				bb.vel[2] = up;
				bb.groundZ = groundZ;
				bb.slopeX = slopeX;
				bb.slopeY = slopeY;
				bb.refX = origin[0];
				bb.refY = origin[1];
				bb.radius = blobRad * (bMovie ? 1.20f : 1.0f);
				bb.volume = blobVol * (bMovie ? 1.25f : 1.0f);
				bb.seed = Hash01(h + 8u) * 200.0f;
				bb.spatterOnly = spatterOnly;
				bb.addSpatter = addSpatter;
				bb.spaceKey = spaceKey;
				bb.bornAt = now;
				CopyBloodColor(bb.color, col);
				BloodBlobs.push_back(bb);
			}
		}

		// Omnidirectional 360-degree wall & rock splatters
		if (wallSplatsOn) {
			const int splatCount = bMovie ? 6 : 5;
			const float bMovieScale = bMovie ? 1.45f : 1.0f;
			for (int i = 0; i < splatCount; i++) {
				const UInt32 h = seedBase * 59u + (UInt32)i * 179u;
				const float ang = ((float)i + 0.45f * (Hash01(h + 1u) - 0.5f)) * (6.28318f / (float)splatCount);
				const float dz = 0.05f + 0.50f * Hash01(h + 2u);
				float dx = cosf(ang), dy = sinf(ang);
				const float invL = 1.0f / sqrtf(dx * dx + dy * dy + dz * dz + 1e-6f);
				SplatState s = {};
				s.ownerRefID = ownerRefID;
				s.bornAt = now;
				s.spaceKey = spaceKey;
				s.origin[0] = origin[0];
				s.origin[1] = origin[1];
				s.origin[2] = baseZ + 6.0f * Hash01(h + 3u);
				s.dir[0] = dx * invL; s.dir[1] = dy * invL; s.dir[2] = dz * invL;
				s.radius = (52.0f + 30.0f * Hash01(h + 4u)) * wallSplatScale * bMovieScale;
				s.reach = (145.0f + 70.0f * Hash01(h + 5u)) * wallSplatScale * (0.90f + 0.30f * bMovieScale);
				s.seed = Hash01(h + 6u) * 100.0f;
				s.strength = 1.22f * (0.95f + 0.25f * bMovieScale);
				// ~76% of omnidirectional gib wall hits drip with varied lengths; ~24% cling cleanly as non-dripping spray
				if (Hash01(h + 9u) < 0.76f) {
					const float dripU = Hash01(h + 7u);
					s.maxDrip = (36.0f + 70.0f * powf(dripU, 1.25f)) * wallSplatScale * bMovieScale;
				} else {
					s.maxDrip = 0.0f;
				}
				CopyBloodColor(s.color, col);
				PushSplat(s);
			}
		}

		if (lensOn) {
			SpawnLensDroplets(origin, playerPos, seedBase ^ 0x9E3779B9u, bMovie ? 7 : 5, bMovie, now, col, ownerRefID);
		}
	}

	inline uint32_t PlayerPrintSeq = 0;	// UNOFFICIAL 2026-12-09 Footprints: the last foot event the blood took

	inline void TrackWalker(UInt32 refID, const float* pos, float defaultYaw, float walkScale, float maxDistSq, const float* camPos,
		UInt32 spaceKey, double now, float dt, float dryTime, bool bMovie, std::vector<GpuWake>& outWakes,
		const BloodStepContext& bloodCtx, const PuddleStepContext& puddleCtx, int footStyle = 0) {

		const float cdx = pos[0] - camPos[0], cdy = pos[1] - camPos[1], cdz = pos[2] - camPos[2];
		if ((cdx * cdx + cdy * cdy + cdz * cdz) > maxDistSq) return;

		WalkerState& w = Walkers[refID];
		w.seenAt = now;
		if (dt <= 1e-5f) {
			w.lastPos[0] = pos[0]; w.lastPos[1] = pos[1]; w.lastPos[2] = pos[2];
			w.hasLast = true;
			return;
		}

		float distXY = 0.0f, yaw = defaultYaw, vx = 0.0f, vy = 0.0f, vz = 0.0f;
		bool landedHard = false;
		if (w.hasLast) {
			const float dx = pos[0] - w.lastPos[0], dy = pos[1] - w.lastPos[1], dz = pos[2] - w.lastPos[2];
			distXY = sqrtf(dx * dx + dy * dy);
			if (distXY > 80.0f || fabsf(dz) > 96.0f) {
				w.lastPos[0] = pos[0]; w.lastPos[1] = pos[1]; w.lastPos[2] = pos[2];
				w.wasFalling = false;
				w.lastVz = 0.0f;
				return;
			}
			if (dt > 1e-4f) {
				vx = dx / dt;
				vy = dy / dt;
				vz = dz / dt;
			}
			if (vz < -95.0f) {
				w.wasFalling = true;
			} else if (w.wasFalling && fabsf(vz) < 28.0f) {
				landedHard = true;
				w.wasFalling = false;
			} else if (vz > 20.0f) {
				w.wasFalling = false;
			}
			w.lastVz = vz;

			if (distXY > 0.35f) {
				yaw = atan2f(dy, dx);
				w.lastYaw = yaw;
			} else {
				yaw = w.lastYaw;
			}
		} else {
			w.lastYaw = defaultYaw;
		}
		w.lastPos[0] = pos[0]; w.lastPos[1] = pos[1]; w.lastPos[2] = pos[2];
		w.hasLast = true;

		const float speedXY = sqrtf(vx * vx + vy * vy);
		const float dirX = speedXY > 1.0f ? (vx / speedXY) : cosf(yaw);
		const float dirY = speedXY > 1.0f ? (vy / speedXY) : sinf(yaw);

		int inPatchSlot = -1;
		bool inWetBlood = false;
		const float* wetCol = nullptr;
		for (const WetZone& wz : WetZones) {
			if (wz.spaceKey != spaceKey || now >= wz.expireAt) continue;
			const float dx = pos[0] - wz.x, dy = pos[1] - wz.y;
			if ((dx * dx + dy * dy) <= wz.radius * wz.radius && fabsf(pos[2] - wz.z) < 28.0f) {
				inWetBlood = true;
				inPatchSlot = wz.patchSlot;
				wetCol = wz.color;
				break;
			}
		}

		if (inWetBlood) {
			w.wetBoots = 1.0f;
			if (wetCol) CopyBloodColor(w.color, wetCol);
			if (inPatchSlot >= 0 && Patches[inPatchSlot].active && Patches[inPatchSlot].spaceKey == spaceKey &&
				(distXY > 0.5f || landedHard) && (int)outWakes.size() < kMaxWakes) {
				GpuWake wk = {};
				wk.posRad[0] = pos[0];
				wk.posRad[1] = pos[1];
				wk.posRad[2] = pos[2];
				wk.posRad[3] = (landedHard ? 24.0f : 16.0f) * walkScale;
				wk.velStr[0] = std::clamp(vx * 0.25f, -24.0f, 24.0f);
				wk.velStr[1] = std::clamp(vy * 0.25f, -24.0f, 24.0f);
				wk.velStr[2] = landedHard ? 1.85f : std::clamp(distXY / (std::max)(dt * 120.0f, 1.0f), 0.35f, 1.6f);
				wk.velStr[3] = (float)inPatchSlot;
				outWakes.push_back(wk);
			}
		}

		// Helper to emit a puddle or blood microsplash + expanding puddle ripple + FNV 3D water audio
		auto emitStepSplash = [&](float fx, float fy, float fz, bool isLanding, bool isRightFoot, UInt32 seedVal) {
			const bool nearCam = (cdx * cdx + cdy * cdy + cdz * cdz) < (1400.0f * 1400.0f);
			if (!nearCam) return;

			const float gaitScale = isLanding
				? 1.45f
				: std::clamp(0.58f + (speedXY / 230.0f) * 0.72f, 0.55f, 1.45f);

			if (inWetBlood) {
				if (bloodCtx.splashVisuals) {
					MicroSplashState ms = {};
					ms.startAt = now;
					ms.duration = isLanding ? 0.54 : 0.44;
					ms.origin[0] = fx; ms.origin[1] = fy; ms.origin[2] = fz;
					ms.dir[0] = dirX; ms.dir[1] = dirY;
					ms.speedScale = gaitScale * (bMovie ? 1.22f : 0.95f);
					ms.signedStrength = -(gaitScale * (bMovie ? 1.25f : 0.95f)); // negative => wet blood liquid
					ms.radialMode = isLanding ? 1.0f : 0.0f;
					ms.seed = Hash01(seedVal) * 200.0f;
					CopyBloodColor(ms.color, w.color);
					PushMicroSplash(ms);
				}
				if (bloodCtx.splashAudio && (now - w.lastAudioAt) >= 0.16) {
					w.lastAudioAt = now;
					// Subtle shallow squelch/splash using vanilla FSTWaterSneak (walk) / FSTWaterWalk (run) / FSTWaterLand (landing)
					UInt32 fid = 0x00020617u;
					if (isLanding) fid = 0x00020619u;
					else if (speedXY > 210.0f) fid = isRightFoot ? 0x00020616u : 0x00020615u;
					else fid = isRightFoot ? 0x00020618u : 0x00020617u;
					PlayFnvSound3D(fid, fx, fy, fz);
				}
				return;
			}

			if (puddleCtx.active) {
				const float standing = PuddleMap::SampleStandingWater(fx, fy, fz, puddleCtx.level, puddleCtx.coverage, puddleCtx.edgeSoftness, puddleCtx.invSize, puddleCtx.quality);
				if (standing > 0.18f) {
					const float depthScale = std::clamp(0.55f + standing * 0.65f, 0.55f, 1.20f);
					const float str = gaitScale * depthScale * puddleCtx.strength;
					if (puddleCtx.visuals && str > 0.05f) {
						PuddleMap::PushStepRipple(fx, fy, now, str * (isLanding ? 1.35f : 0.95f));
						MicroSplashState ms = {};
						ms.startAt = now;
						ms.duration = isLanding ? 0.56 : 0.44;
						ms.origin[0] = fx; ms.origin[1] = fy; ms.origin[2] = fz;
						ms.dir[0] = dirX; ms.dir[1] = dirY;
						ms.speedScale = gaitScale * (0.85f + 0.30f * standing);
						ms.signedStrength = str; // positive => clear rainwater droplet
						ms.radialMode = isLanding ? 1.0f : 0.0f;
						ms.seed = Hash01(seedVal ^ 0x5A3C91u) * 200.0f;
						ms.color[0] = 0.85f; ms.color[1] = 0.92f; ms.color[2] = 1.0f; ms.color[3] = standing;
						PushMicroSplash(ms);
					}
					if (puddleCtx.audio && (now - w.lastAudioAt) >= 0.16) {
						w.lastAudioAt = now;
						UInt32 fid = 0x00020615u;
						if (isLanding) fid = 0x00020619u; // FSTWaterLand
						else if (speedXY > 210.0f) fid = isRightFoot ? 0x00027052u : 0x00027051u; // FSTWaterRunR/L
						else if (speedXY > 105.0f) fid = isRightFoot ? 0x00020616u : 0x00020615u; // FSTWaterWalkR/L
						else fid = isRightFoot ? 0x00020618u : 0x00020617u; // FSTWaterSneakR/L
						PlayFnvSound3D(fid, fx, fy, fz);
					}
				}
			}
		};

		if (landedHard) {
			emitStepSplash(pos[0], pos[1], pos[2], true, false, refID * 73u + (UInt32)(now * 100.0));
		}

		const bool needStepTrack = (bloodCtx.footprints && w.wetBoots > 0.08f) || inWetBlood || puddleCtx.active;
		if (!needStepTrack) return;

		w.stepAccum += distXY;
		const float stepLen = 40.0f * walkScale;
		if (w.stepAccum >= stepLen) {
			w.stepAccum = fmodf(w.stepAccum, stepLen);
			const float rightX = sinf(yaw);
			const float rightY = -cosf(yaw);
			const bool isRight = w.nextSide >= 0.0f;
			const UInt32 stepSeed = refID * 37u + (UInt32)(now * 100.0) + (isRight ? 13u : 71u);
			// Natural slight outward toe splay (~4.5 deg) + tiny human step jitter so prints never look machine-stamped
			const float splay = w.nextSide * (0.075f + 0.035f * (Hash01(stepSeed) - 0.5f));
			const float latOff = w.nextSide * (6.6f + 0.9f * (Hash01(stepSeed + 3u) - 0.5f)) * walkScale;
			const float footX = pos[0] + rightX * latOff;
			const float footY = pos[1] + rightY * latOff;
			const float footZ = pos[2];

			emitStepSplash(footX, footY, footZ, false, isRight, stepSeed);

			if (bloodCtx.footprints && w.wetBoots > 0.08f) {
				FootprintState fp = {};
				fp.bornAt = now;
				fp.spaceKey = spaceKey;
				fp.pos[0] = footX;
				fp.pos[1] = footY;
				fp.pos[2] = footZ;
				fp.yaw = yaw + splay;
				fp.wetness = w.wetBoots;
				fp.side = w.nextSide;
				fp.scale = walkScale;
				fp.style = footStyle;
				CopyBloodColor(fp.color, w.color);
				PushFootprint(fp);
			}

			w.nextSide = -w.nextSide;
			if (!inWetBlood) w.wetBoots *= (bMovie ? 0.87f : 0.80f);
		}
	}

	// UNOFFICIAL 2026-12-09 (owner: spurts on a limb that is not cut off): one line per new cut, at most 50 per session, naming the stump
	// node the spurt sits on, so the next report says which limb bit was set and where the spurt went.
	inline int GeyserLogLines = 0;
	inline void LogGeyserSpawn(const RawActor& a, int k) {
		if (GeyserLogLines >= 50) return;
		GeyserLogLines++;
		if (!a.partFound[k]) {
			Logger::Log("UNOFFICIAL BloodFluid: spurt %d/50: ref %08X cut bit %d: stump node \"%s\" not found: no spurt",
				GeyserLogLines, a.refID, k, kStumpNode[k] ? kStumpNode[k] : "?");
			return;
		}
		const float dx = a.partPos[k][0] - a.spine[0], dy = a.partPos[k][1] - a.spine[1], dz = a.partPos[k][2] - a.spine[2];
		const UInt8 m = a.partMatch[k];
		const char* how = (m & 7) == 1 ? "exact" : ((m & 7) == 2 ? "substring" : ((m & 7) == 3 ? "head fallback" : "?"));
		const char* child = (k < 16 && kCutChildNode[k]) ? kCutChildNode[k] : "?";
		// round 2: the parent node is the body-side stump bone; the cut joint (it and its children go with the giblet) is placed from
		// the offset stored while the limb was whole, or the spurt sits on the parent itself when nothing was stored
		if (m & 8) {
			Logger::Log("UNOFFICIAL BloodFluid: spurt %d/50: ref %08X cut bit %d: parent node \"%s\" (%s match), cut joint \"%s\" at the stored offset (%.1f %.1f %.1f) in the parent's space, %.1f units from the spine, dir (%.2f %.2f %.2f)",
				GeyserLogLines, a.refID, k, a.partNode[k], how, child, a.partRest[k][0], a.partRest[k][1], a.partRest[k][2],
				sqrtf(dx * dx + dy * dy + dz * dz), a.partAxis[k][0], a.partAxis[k][1], a.partAxis[k][2]);
		} else {
			Logger::Log("UNOFFICIAL BloodFluid: spurt %d/50: ref %08X cut bit %d: parent node \"%s\" (%s match), no stored offset for \"%s\": at the parent node, %.1f units from the spine, dir (%.2f %.2f %.2f)",
				GeyserLogLines, a.refID, k, a.partNode[k], how, child,
				sqrtf(dx * dx + dy * dy + dz * dz), a.partAxis[k][0], a.partAxis[k][1], a.partAxis[k][2]);
		}
	}

	inline void ComputeStumpDir(const RawActor& a, int limbIdx, bool isHead, float outDir[3]) {
		// Trust WalkNodes' self-calibrated bone axis 100% (no spine override when limbs fold)
		float bx = a.partAxis[limbIdx][0];
		float by = a.partAxis[limbIdx][1];
		float bz = a.partAxis[limbIdx][2];
		const float len = sqrtf(bx * bx + by * by + bz * bz);
		if (len > 0.1f) {
			bx /= len; by /= len; bz /= len;
		} else {
			bx = a.partPos[limbIdx][0] - a.spine[0];
			by = a.partPos[limbIdx][1] - a.spine[1];
			bz = a.partPos[limbIdx][2] - a.spine[2];
			const float sLen = sqrtf(bx * bx + by * by + bz * bz + 1e-4f);
			bx /= sLen; by /= sLen; bz /= sLen;
		}

		// UNOFFICIAL 2026-12-09 (owner: spurts don't follow the bone): the forced upward arc (+0.58/+0.42 up, at least 0.36/0.24) is gone;
		// the spurt leaves along the stump's own line.
		(void)isHead;
		const float inv = 1.0f / sqrtf(bx * bx + by * by + bz * bz + 1e-6f);
		outDir[0] = bx * inv;
		outDir[1] = by * inv;
		outDir[2] = bz * inv;
	}

	inline void UpdateSimulation(double now, float dt, const float* camPos, const float* camFwd, bool isExterior, float maxDist,
		bool bloodEnabled, const PuddleStepContext& puddleCtx,
		std::vector<int>& outActiveSlots, std::vector<GpuEmitter>& outEmitters, std::vector<GpuWake>& outWakes,
		std::vector<GpuGeyser>& outGeysers, std::vector<std::array<float, 4>>& outGeyserColors,
		std::vector<GpuBurst>& outBursts, std::vector<GpuMicroSplash>& outMicroSplashes, std::vector<GpuSplat>& outSplats,
		std::vector<GpuFootprint>& outFootprints, std::vector<GpuLensDrop>& outLensDrops,
		std::vector<GpuGibChunk>& outGibChunks, bool& outBMovie, float& outPoolVol) {

		outActiveSlots.clear();
		outEmitters.clear();
		outWakes.clear();
		outGeysers.clear();
		outGeyserColors.clear();
		outBursts.clear();
		outMicroSplashes.clear();
		outSplats.clear();
		outFootprints.clear();
		outLensDrops.clear();
		outGibChunks.clear();

		const UInt32 curSpaceKey = ReadSpaceKey(isExterior);
		if (HasSpaceKey && (curSpaceKey != LastSpaceKey || isExterior != LastExterior)) {
			if (!isExterior || !LastExterior) {
				// Entering, leaving, or switching interior cells: clear all blood cleanly
				ResetSimulation();
			} else {
				ClearTransientFx();
			}
		} else if (HasLastCam) {
			const float dx = camPos[0] - LastCamPos[0], dy = camPos[1] - LastCamPos[1], dz = camPos[2] - LastCamPos[2];
			const float jumpSq = dx * dx + dy * dy + dz * dz;
			if (jumpSq > 2500.0f * 2500.0f) {
				// Preserve settled pools/splats/footprints/corpses across exterior fast travel
				ClearTransientFx();
			}
		}
		LastSpaceKey = curSpaceKey;
		HasSpaceKey = true;
		LastExterior = isExterior;
		LastCamPos[0] = camPos[0]; LastCamPos[1] = camPos[1]; LastCamPos[2] = camPos[2];
		HasLastCam = true;

		auto readOptF = [](const char* section, const char* key, float def, float lo, float hi) {
			SettingManager::Configuration::ConfigNode node;
			return TheSettingManager->Config.FillNode(&node, section, key)
				? std::clamp(node.FloatValue, lo, hi) : def;
		};
		auto readOptB = [](const char* section, const char* key, bool def) {
			SettingManager::Configuration::ConfigNode node;
			return TheSettingManager->Config.FillNode(&node, section, key)
				? node.BoolValue : def;
		};

		outBMovie = bloodEnabled && TheSettingManager->GetSettingI("Shaders.BloodFluid.Main", "BMovieMode") != 0;
		{
			LevelScale = readOptF("Shaders.BloodFluid.Main", isExterior ? "BrightnessExterior" : "BrightnessInterior", 1.0f, 0.0f, 4.0f);
			SheenScale = readOptF("Shaders.BloodFluid.Main", isExterior ? "SheenExterior" : "SheenInterior", 1.0f, 0.0f, 4.0f);
			ReflectivityScale = readOptF("Shaders.BloodFluid.Main", "Reflectivity", 1.0f, 0.0f, 2.0f);
		}
		const float bMovieMult = outBMovie ? 1.85f : 1.0f;

		const float poolVol = std::clamp(TheSettingManager->GetSettingF("Shaders.BloodFluid.Main", "PoolVolume"), 0.1f, 4.0f) * bMovieMult;
		outPoolVol = poolVol;
		const float dryTime = std::clamp(TheSettingManager->GetSettingF("Shaders.BloodFluid.Main", "DryTime"), 0.0f, 1200.0f);
		const float wetZoneDur = dryTime > 0.5f ? dryTime * 0.85f : 600.0f;
		const bool dragSmears = TheSettingManager->GetSettingI("Shaders.BloodFluid.Main", "DragSmears") != 0;
		const float dismemberBoost = std::clamp(TheSettingManager->GetSettingF("Shaders.BloodFluid.Main", "DismemberBoost"), 0.0f, 4.0f) * bMovieMult;
		const bool geysersOn = TheSettingManager->GetSettingI("Shaders.BloodFluid.Main", "Geysers") != 0;
		const float geyserStr = std::clamp(TheSettingManager->GetSettingF("Shaders.BloodFluid.Main", "GeyserStrength"), 0.0f, 3.0f) * (outBMovie ? 1.45f : 1.0f);
		const bool wallSplatsOn = TheSettingManager->GetSettingI("Shaders.BloodFluid.Main", "WallSplats") != 0;
		const float wallSplatScale = std::clamp(TheSettingManager->GetSettingF("Shaders.BloodFluid.Main", "WallSplatSize"), 0.2f, 3.0f);
		const bool footprintsOn = bloodEnabled && (TheSettingManager->GetSettingI("Shaders.BloodFluid.Main", "Footprints") != 0);
		const bool gibBurstsOn = TheSettingManager->GetSettingI("Shaders.BloodFluid.Main", "GibBursts") != 0;
		const bool lensSplatsOn = TheSettingManager->GetSettingI("Shaders.BloodFluid.Main", "LensSplats") != 0;
		const float spawnDist = (std::max)(maxDist, readOptF("Shaders.BloodFluid.Main", "SpawnDistance", 6000.0f, 1000.0f, 12000.0f));
		BloodStepContext bloodStepCtx = {};
		bloodStepCtx.footprints = footprintsOn;
		bloodStepCtx.splashVisuals = bloodEnabled && readOptB("Shaders.BloodFluid.Main", "SplashEffects", true);
		bloodStepCtx.splashAudio = bloodEnabled && readOptB("Shaders.BloodFluid.Main", "SplashAudio", true);

		float playerPos[3] = { camPos[0], camPos[1], camPos[2] };
		float playerYaw = 0.0f;
		int playerFootStyle = 0;
		float playerFootScale = 1.0f;
		const bool havePlayer = ReadPlayerPos(playerPos, playerYaw, playerFootStyle, playerFootScale, now);

		// Fast path when BloodFluid is disabled and only Puddle footstep microsplashes/ripples/audio are running
		if (!bloodEnabled) {
			if (puddleCtx.active) {
				RawActor walkActors[64];
				const int walkCount = ReadActors(walkActors, 64, now);
				const float puddleRangeSq = 1500.0f * 1500.0f;
				for (int i = 0; i < walkCount; i++) {
					if (walkActors[i].lifeState == 0) {
						TrackWalker(walkActors[i].refID, walkActors[i].worldPos, 0.0f, 0.95f * walkActors[i].footScale, puddleRangeSq, camPos, curSpaceKey, now, dt, 600.0f, false, outWakes, bloodStepCtx, puddleCtx, walkActors[i].footStyle);
					}
				}
				if (havePlayer) {
					TrackWalker(0x14u, playerPos, playerYaw, playerFootScale, puddleRangeSq, camPos, curSpaceKey, now, dt, 600.0f, false, outWakes, bloodStepCtx, puddleCtx, playerFootStyle);
				}
			}
			for (auto it = MicroSplashes.begin(); it != MicroSplashes.end();) {
				const float age = (float)(now - it->startAt);
				if (age < 0.0f || age >= (float)it->duration) {
					it = MicroSplashes.erase(it);
					continue;
				}
				if ((int)outMicroSplashes.size() < kMaxMicroSplashes) {
					GpuMicroSplash gm = {};
					gm.originAge[0] = it->origin[0]; gm.originAge[1] = it->origin[1]; gm.originAge[2] = it->origin[2]; gm.originAge[3] = age;
					gm.dirPower[0] = it->dir[0]; gm.dirPower[1] = it->dir[1]; gm.dirPower[2] = it->speedScale; gm.dirPower[3] = it->signedStrength;
					gm.color[0] = it->color[0]; gm.color[1] = it->color[1]; gm.color[2] = it->color[2]; gm.color[3] = it->color[3];
					gm.meta[0] = (float)it->duration; gm.meta[1] = it->seed; gm.meta[2] = it->radialMode; gm.meta[3] = 0.0f;
					outMicroSplashes.push_back(gm);
				}
				++it;
			}
			for (auto it = Walkers.begin(); it != Walkers.end();) {
				if (now - it->second.seenAt > 30.0) it = Walkers.erase(it);
				else ++it;
			}
			return;
		}

		// Live tuning tools: Re-wet All & Spawn Test Pool
		TestPoolPulseFrame = false;
		if (PendingRewet.exchange(false, std::memory_order_acq_rel)) {
			for (int i = 0; i < kMaxPatches; i++) {
				if (Patches[i].active && Patches[i].spaceKey == curSpaceKey) {
					Patches[i].wetSince = now;
				}
			}
			for (auto& sp : Splats) {
				if (sp.spaceKey == curSpaceKey) sp.bornAt = now;
			}
			for (auto& fp : Footprints) {
				if (fp.spaceKey == curSpaceKey) fp.bornAt = now;
			}
			for (auto& wz : WetZones) {
				if (wz.spaceKey == curSpaceKey) wz.expireAt = now + wetZoneDur;
			}
			RewetGpuFrames = 2;
		}
		if (PendingTestPool.exchange(false, std::memory_order_acq_rel)) {
			float fx = 0.0f, fy = 1.0f;
			if (camFwd) {
				const float hLen = sqrtf(camFwd[0] * camFwd[0] + camFwd[1] * camFwd[1]);
				if (hLen > 1e-4f) { fx = camFwd[0] / hLen; fy = camFwd[1] / hLen; }
			} else if (havePlayer) {
				fx = sinf(playerYaw); fy = cosf(playerYaw);
			}
			const float baseZ = havePlayer ? playerPos[2] : (camPos[2] - 115.0f);
			const float tx = (havePlayer ? playerPos[0] : camPos[0]) + fx * 92.0f;
			const float ty = (havePlayer ? playerPos[1] : camPos[1]) + fy * 92.0f;
			const int slot = AllocatePatch(tx, ty, baseZ, 0.0f, 0.0f, curSpaceKey, now, camPos, camFwd, true, kDefaultBloodColor);
			if (slot >= 0) {
				Patches[slot].lastEmitAt = now;
				Patches[slot].wetSince = now;
				AddWetZone(tx, ty, baseZ, outBMovie ? 48.0f : 36.0f, now + wetZoneDur, slot, curSpaceKey, kDefaultBloodColor);
				TestPoolState tp = {};
				tp.startAt = now;
				tp.duration = 4.5;
				tp.patchSlot = slot;
				tp.spaceKey = curSpaceKey;
				tp.pos[0] = tx; tp.pos[1] = ty; tp.pos[2] = baseZ;
				tp.justSpawned = true;
				TestPools.push_back(tp);
				TestPoolPulseFrame = true;

				// Companion floor spatters + forward wall blast for live tuning without killing NPCs
				const float perpX = -fy, perpY = fx;
				for (int sIdx = 0; sIdx < 2; sIdx++) {
					const float side = (sIdx == 0) ? -1.0f : 1.0f;
					SplatState fs = {};
					fs.bornAt = now;
					fs.spaceKey = curSpaceKey;
					fs.origin[0] = tx + perpX * (side * 24.0f) + fx * (sIdx == 0 ? 12.0f : -10.0f);
					fs.origin[1] = ty + perpY * (side * 24.0f) + fy * (sIdx == 0 ? 12.0f : -10.0f);
					fs.origin[2] = baseZ;
					fs.dir[0] = perpX * side; fs.dir[1] = perpY * side; fs.dir[2] = 0.0f;
					fs.radius = (11.0f + 4.0f * (float)sIdx) * (outBMovie ? 1.2f : 1.0f);
					fs.reach = 1.45f;
					fs.seed = 17.3f + (float)sIdx * 31.7f + (float)fmod(now * 13.0, 100.0);
					fs.strength = 1.25f;
					fs.maxDrip = -1.0f; // floor spatter
					CopyBloodColor(fs.color, kDefaultBloodColor);
					PushSplat(fs);
				}
				if (wallSplatsOn) {
					SplatState ws = {};
					ws.bornAt = now;
					ws.spaceKey = curSpaceKey;
					ws.origin[0] = tx; ws.origin[1] = ty; ws.origin[2] = baseZ + 38.0f;
					ws.dir[0] = fx; ws.dir[1] = fy; ws.dir[2] = 0.08f;
					ws.radius = 48.0f * wallSplatScale;
					ws.reach = 165.0f * wallSplatScale;
					ws.seed = 41.9f + (float)fmod(now * 7.0, 100.0);
					ws.strength = 1.25f;
					ws.maxDrip = 72.0f * wallSplatScale;
					CopyBloodColor(ws.color, kDefaultBloodColor);
					PushSplat(ws);
				}
			}
		}

		// Step active live test pools (emits starter burst even while paused, then flows normally as time runs)
		for (auto it = TestPools.begin(); it != TestPools.end();) {
			const float age = (float)(now - it->startAt);
			if (it->spaceKey != curSpaceKey || it->patchSlot < 0 || !Patches[it->patchSlot].active ||
				Patches[it->patchSlot].spaceKey != curSpaceKey || age < -0.1f || age > (float)it->duration) {
				it = TestPools.erase(it);
				continue;
			}
			if ((dt > 1e-4f || it->justSpawned) && (int)outEmitters.size() < kMaxEmitters) {
				const float curve = it->justSpawned ? 2.4f : (0.95f * expf(-age / 2.2f) + 0.18f);
				Patches[it->patchSlot].lastEmitAt = now;
				Patches[it->patchSlot].wetSince = now;
				GpuEmitter te = {};
				te.posRad[0] = it->pos[0]; te.posRad[1] = it->pos[1]; te.posRad[2] = it->pos[2];
				te.posRad[3] = 11.5f;
				te.velRate[2] = 0.90f * poolVol * curve;
				te.velRate[3] = (float)it->patchSlot;
				outEmitters.push_back(te);
				it->justSpawned = false;
			}
			++it;
		}

		static std::vector<RawActor> actorsBuf;
		actorsBuf.resize(160);
		RawActor* actors = actorsBuf.data();
		const int count = ReadActors(actors, 160, now);

		static BloodDecalSample decals[512];
		const int decalCount = (count > 0 && dt > 1e-5f) ? ReadBloodDecals(decals, 512) : 0;

		std::unordered_map<UInt32, const RawActor*> actorById;
		actorById.reserve((size_t)count);
		for (int i = 0; i < count; i++) actorById[actors[i].refID] = &actors[i];

		const float maxDistSq = maxDist * maxDist;
		const float spawnDistSq = spawnDist * spawnDist;

		for (int i = 0; i < count; i++) {
			const RawActor& a = actors[i];
			auto [itBody, firstSeen] = Bodies.emplace(a.refID, BodyState{});
			BodyState& b = itBody->second;
			b.seenAt = now;

			float prevCol[4];
			CopyBloodColor(prevCol, b.bloodColor);

			if (a.hasFormBloodColor) {
				CopyBloodColor(b.bloodColor, a.formBloodColor);
				b.hasBloodColor = true;
			} else if (a.isGlowing) {
				CopyBloodColor(b.bloodColor, kGlowingBloodColor);
				b.hasBloodColor = true;
			} else {
				if (!b.hasBloodColor && a.baseFormID != 0) {
					auto spIt = SpeciesBloodColor.find(a.baseFormID);
					if (spIt != SpeciesBloodColor.end()) {
						CopyBloodColor(b.bloodColor, spIt->second.data());
						b.hasBloodColor = true;
					}
				}
				if (a.bleeds && a.lifeState != 0 && decalCount > 0) {
					// UNOFFICIAL 2026-12-09 (decal colour): red blood takes the game's decal too (hue and level), not only non-red.
					// A non-red decal still wins (as before: a green creature finds its own); a red one is taken only by an actor whose
					// blood is red so far and that is not an insect, so a neighbour's red decal never turns green blood red.
					const float* refPos = a.hasBody ? a.spine : a.worldPos;
					float bestD2 = 65.0f * 65.0f, bestRedD2 = 65.0f * 65.0f;
					int bestDecal = -1, bestRed = -1;
					for (int di = 0; di < decalCount; di++) {
						if (!decals[di].hasColor) continue;
						const float dx = decals[di].origin[0] - refPos[0];
						const float dy = decals[di].origin[1] - refPos[1];
						const float dz = decals[di].origin[2] - refPos[2];
						const float d2 = dx * dx + dy * dy + dz * dz;
						if (IsReddishBloodColor(decals[di].color)) {
							if (d2 < bestRedD2) { bestRedD2 = d2; bestRed = di; }
						} else if (d2 < bestD2) { bestD2 = d2; bestDecal = di; }
					}
					if (bestDecal >= 0) {
						CopyBloodColor(b.bloodColor, decals[bestDecal].color);
						b.hasBloodColor = true;
						if (a.baseFormID != 0) {
							SpeciesBloodColor[a.baseFormID] = { b.bloodColor[0], b.bloodColor[1], b.bloodColor[2], b.bloodColor[3] };
						}
					} else if (bestRed >= 0 && a.creatureType != 2 && IsReddishBloodColor(b.bloodColor)) {
						CopyBloodColor(b.bloodColor, decals[bestRed].color);
						b.hasBloodColor = true;
					}
				}
				if (!b.hasBloodColor) {
					if (a.creatureType == 2) CopyBloodColor(b.bloodColor, kInsectBloodColor);
					else CopyBloodColor(b.bloodColor, a.formBloodColor);	// default red, or a red creature's own BPTD decal tint and level
				}
			}

			if (BloodColorChanged(prevCol, b.bloodColor)) {	// (2026-12-09: the level too, so a pool laid before its decal was seen gets it)
				if (b.patchSlot >= 0 && Patches[b.patchSlot].active && Patches[b.patchSlot].spaceKey == curSpaceKey) {
					CopyBloodColor(Patches[b.patchSlot].color, b.bloodColor);
					for (WetZone& wz : WetZones) {
						if (wz.patchSlot == b.patchSlot) CopyBloodColor(wz.color, b.bloodColor);
					}
				}
				for (auto& g : Geysers) {
					if (g.refID == a.refID) CopyBloodColor(g.color, b.bloodColor);
				}
				for (auto& bs : Bursts) {
					if (bs.ownerRefID == a.refID) CopyBloodColor(bs.color, b.bloodColor);
				}
				for (auto& gc : GibChunks) {
					if (gc.ownerRefID == a.refID) CopyBloodColor(gc.color, b.bloodColor);
				}
				for (auto& bb : BloodBlobs) {
					if (bb.ownerRefID == a.refID) CopyBloodColor(bb.color, b.bloodColor);
				}
				for (auto& sp : Splats) {
					if (sp.ownerRefID == a.refID) CopyBloodColor(sp.color, b.bloodColor);
				}
				for (auto& ld : LensDrops) {
					if (ld.ownerRefID == a.refID) CopyBloodColor(ld.color, b.bloodColor);
				}
			}

			if (firstSeen && a.lifeState != 0) {
				// Already-dead/dismembered corpse on save load or cell entry: record state silently so it stays settled
				b.seenAlive = false;
				b.bleedArmed = false;
				b.deathBurstDone = true;
				b.dismemberMask = CanonicalDismemberMask(a.dismembered);
				b.totalGibDone = IsTotallyGibbed(a.dismembered, b.dismemberMask);
				b.deadAt = now;
				b.lastPos[0] = a.hasBody ? a.spine[0] : a.worldPos[0];
				b.lastPos[1] = a.hasBody ? a.spine[1] : a.worldPos[1];
				b.lastPos[2] = a.hasBody ? a.spine[2] : a.worldPos[2];
				b.hasLastPos = true;
				continue;
			}

			if (a.lifeState == 0) {
				b.seenAlive = true;
				b.suppressed = false;
				b.deadAt = -1.0;
				b.hasLastPos = false;
				b.deathBurstDone = false;
				b.totalGibDone = false;
				b.patchSlot = -1;
				b.dismemberMask = CanonicalDismemberMask(a.dismembered);

				if (!WetZones.empty() || puddleCtx.active) {
					TrackWalker(a.refID, a.worldPos, 0.0f, 0.95f * a.footScale, maxDistSq, camPos, curSpaceKey, now, dt, dryTime > 0.5f ? dryTime : 600.0f, outBMovie, outWakes, bloodStepCtx, puddleCtx, a.footStyle);
				}
				continue;
			}

			// Suppress ALL blood when actor is disintegrated / plasma-gooified (even if criticalStage arrives 1-2 frames after death)
			if (a.disintegrated) {
				b.suppressed = true;
				b.bleedArmed = false;
				b.deathBurstDone = true;
				b.totalGibDone = true;
				PurgeActorBlood(a.refID, b, now);
				continue;
			}
			if (b.suppressed || !a.bleeds || !a.hasBody) continue;
			if (dt <= 1e-5f) continue;

			const UInt16 canonMask = CanonicalDismemberMask(a.dismembered);
			const bool totalGib = IsTotallyGibbed(a.dismembered, (UInt16)(canonMask | b.dismemberMask));
			if (totalGib) {
				for (auto git = Geysers.begin(); git != Geysers.end();) {
					if (git->refID == a.refID) git = Geysers.erase(git);
					else ++git;
				}
			}

			const UInt16 newCuts = canonMask & (UInt16)~b.dismemberMask;
			if (totalGib) {
				if (!b.totalGibDone) {
					b.totalGibDone = true;
					b.dismemberMask |= canonMask;
					b.bleedArmed = true;
					b.deathBurstDone = true;
					SpawnTotalGibExplosion(a.spine, a.groundZ, a.groundSlope[0], a.groundSlope[1], curSpaceKey,
						playerPos, wallSplatScale, wallSplatsOn, gibBurstsOn, lensSplatsOn, outBMovie, a.refID ^ (UInt32)a.dismembered, now, b.bloodColor, a.refID);
				} else if (newCuts != 0) {
					b.dismemberMask |= canonMask;
				}
			} else if (newCuts != 0) {
				for (int k = 0; k < 16; k++) {
					if (!(newCuts & (1u << k))) continue;
					b.limbCutAt[k] = now;

					if (geysersOn && geyserStr > 0.05f) {
						const int grp = kLimbGroup[k];
						for (auto git = Geysers.begin(); git != Geysers.end();) {
							if (git->refID == a.refID && kLimbGroup[git->limbIdx] == grp) git = Geysers.erase(git);
							else ++git;
						}
						// UNOFFICIAL 2026-12-09: no stump bone, no spurt (it used to fall back to the spine, where no limb was cut)
						LogGeyserSpawn(a, k);
						if (!a.partFound[k]) continue;
						if (Geysers.size() < (size_t)kMaxGeysers) {
							const bool isHead = (grp == 0);

							GeyserState gs = {};
							gs.active = true;
							gs.refID = a.refID;
							gs.limbIdx = k;
							gs.isHead = isHead;
							gs.startAt = now;
							gs.duration = outBMovie ? 15.0 : 10.0;
							gs.origin[0] = a.partPos[k][0];
							gs.origin[1] = a.partPos[k][1];
							gs.origin[2] = (std::max)(a.partPos[k][2], a.groundZ + 6.0f);
							gs.groundZ = a.groundZ;
							gs.groundSlope[0] = a.groundSlope[0];
							gs.groundSlope[1] = a.groundSlope[1];
							ComputeStumpDir(a, k, isHead, gs.dir);
							gs.launchSpeed = (isHead ? 225.0f : 170.0f) * geyserStr * (0.88f + 0.24f * Hash01(a.refID + (UInt32)k));
							gs.phase = Hash01(a.refID * 131u + (UInt32)k * 17u) * 6.28318f;
							gs.patchSlot = -1;
							CopyBloodColor(gs.color, b.bloodColor);
							Geysers.push_back(gs);
						}
					}
				}
				b.dismemberMask |= canonMask;
				b.bleedArmed = true;

				if (wallSplatsOn) {
					SpawnWallBlasts(a.spine, playerPos, 1.20f, wallSplatScale, outBMovie ? 1.45f : 1.0f, a.refID ^ (UInt32)newCuts, true, curSpaceKey, now, b.bloodColor, a.refID);
				}
				SpawnGibBurstAndLens(a.spine, a.groundZ, a.groundSlope[0], a.groundSlope[1], curSpaceKey, playerPos, 1.55f, true, a.refID ^ (UInt32)newCuts, gibBurstsOn, lensSplatsOn, outBMovie, now, b.bloodColor, a.refID);
			}

			if (!b.bleedArmed && b.seenAlive) b.bleedArmed = true;
			if (!b.bleedArmed) continue;

			if (b.deadAt < 0.0) b.deadAt = now;
			const float deadAge = (float)(now - b.deadAt);

			if (b.seenAlive && !b.deathBurstDone) {
				b.deathBurstDone = true;
				if (wallSplatsOn) {
					SpawnWallBlasts(a.spine, playerPos, 1.0f, wallSplatScale, outBMovie ? 1.35f : 1.0f, a.refID, false, curSpaceKey, now, b.bloodColor, a.refID);
				}
				if (newCuts == 0) {
					SpawnGibBurstAndLens(a.spine, a.groundZ, a.groundSlope[0], a.groundSlope[1], curSpaceKey, playerPos, 1.0f, false, a.refID, gibBurstsOn, lensSplatsOn, outBMovie, now, b.bloodColor, a.refID);
				}
			}

			const float cx = a.spine[0] - camPos[0], cy = a.spine[1] - camPos[1], cz = a.spine[2] - camPos[2];
			if ((cx * cx + cy * cy + cz * cz) > spawnDistSq) continue;

			float speedXY = 0.0f, dirX = 0.0f, dirY = 0.0f;
			if (b.hasLastPos && dt > 1e-4f && dt < 0.5f) {
				const float instVx = (a.spine[0] - b.lastPos[0]) / dt;
				const float instVy = (a.spine[1] - b.lastPos[1]) / dt;
				const float alpha = 1.0f - expf(-12.0f * dt);
				b.smoothVel[0] += (instVx - b.smoothVel[0]) * alpha;
				b.smoothVel[1] += (instVy - b.smoothVel[1]) * alpha;
				speedXY = sqrtf(b.smoothVel[0] * b.smoothVel[0] + b.smoothVel[1] * b.smoothVel[1]);
				if (speedXY > 1e-3f) { dirX = b.smoothVel[0] / speedXY; dirY = b.smoothVel[1] / speedXY; }
			}
			b.lastPos[0] = a.spine[0]; b.lastPos[1] = a.spine[1]; b.lastPos[2] = a.spine[2];
			b.hasLastPos = true;

			// UNOFFICIAL 2026-12-25: Scale blood pool volume, emitter size, bleed duration, and wet zone by creature size
			// (a small Bark Scorpion or Giant Mantis at boundRadius ~20..28 bleeds ~40-55% of a 48u human so pools stay
			// clearly visible without flooding the ground like a human corpse).
			const float sizeNorm = std::clamp(a.boundRadius / 48.0f, 0.38f, 1.45f);
			const float volScale = std::clamp(powf(sizeNorm, 1.25f), 0.38f, 1.45f);
			const float bleedDur = 34.0f * std::clamp(sizeNorm, 0.58f, 1.15f);

			bool anyLimbBleeding = false;
			if (dismemberBoost > 0.01f && !totalGib) {
				for (int k = 0; k < 16; k++) {
					if ((b.dismemberMask & (1u << k)) && a.partFound[k] && b.limbCutAt[k] > 0.0 && (now - b.limbCutAt[k]) < 24.0) {
						anyLimbBleeding = true;
						break;
					}
				}
			}
			const bool bodyBleeding = b.seenAlive && (deadAge < bleedDur);
			if (!bodyBleeding && !anyLimbBleeding) continue;

			bool needNewPatch = (b.patchSlot < 0 || !Patches[b.patchSlot].active || Patches[b.patchSlot].spaceKey != curSpaceKey ||
				ColorDiffL1(Patches[b.patchSlot].color, b.bloodColor) >= 0.25f);
			if (!needNewPatch) {
				const PatchSlot& cur = Patches[b.patchSlot];
				if (!PointInsidePatchSafe(cur, a.spine[0], a.spine[1], 24.0f) || fabsf(a.groundZ - cur.originZ) > 58.0f) {
					needNewPatch = true;
				}
			}
			if (needNewPatch) {
				// Share an existing compatible 224x224 patch only when corpse lands near its interior (44-texel margin),
				// so piled-up explosions merge cleanly without ever pinning a new corpse into a tile's corner!
				b.patchSlot = FindOrAllocPatchAt(a.spine[0], a.spine[1], a.groundZ, a.groundSlope[0], a.groundSlope[1], 44.0f, curSpaceKey, now, camPos, camFwd, true, b.bloodColor);
			}
			if (b.patchSlot < 0) continue;

			Patches[b.patchSlot].lastEmitAt = now;
			if (deadAge < 3.5f) Patches[b.patchSlot].wetSince = now;
			AddWetZone(a.spine[0], a.spine[1], a.groundZ, (outBMovie ? 46.0f : 34.0f) * std::clamp(sizeNorm, 0.55f, 1.35f), now + wetZoneDur, b.patchSlot, curSpaceKey, b.bloodColor);

			const float heightAboveFloor = (std::max)(0.0f, a.spine[2] - a.groundZ);
			const float groundProx = std::clamp(1.0f - (std::max)(0.0f, heightAboveFloor - 20.0f) / 36.0f, 0.08f, 1.0f);

			if (bodyBleeding && (int)outEmitters.size() < kMaxEmitters) {
				const float curve = 0.65f * expf(-deadAge / 4.8f) + 0.20f * expf(-deadAge / 19.0f);
				const float bodyRate = 0.68f * poolVol * volScale * curve * groundProx;
				if (bodyRate > 0.002f) {
					GpuEmitter e = {};
					e.posRad[0] = a.spine[0];
					e.posRad[1] = a.spine[1];
					e.posRad[2] = a.groundZ;
					e.posRad[3] = 7.6f * std::clamp(sizeNorm, 0.52f, 1.45f);
					e.velRate[2] = bodyRate;
					e.velRate[3] = (float)b.patchSlot;
					outEmitters.push_back(e);
				}

				if (dragSmears && speedXY > 12.0f && heightAboveFloor < 34.0f && (int)outEmitters.size() < kMaxEmitters) {
					const float clampedSpd = (std::min)(speedXY, 140.0f);
					const float dragVelMag = (std::min)(clampedSpd * 0.25f, 20.0f);
					const float smearRate = (0.34f + 0.30f * (clampedSpd / 140.0f)) * poolVol * volScale * expf(-deadAge / 22.0f);
					GpuEmitter e = {};
					e.posRad[0] = a.spine[0];
					e.posRad[1] = a.spine[1];
					e.posRad[2] = a.groundZ;
					e.posRad[3] = 5.2f * std::clamp(sizeNorm, 0.55f, 1.35f);
					e.velRate[0] = dirX * dragVelMag;
					e.velRate[1] = dirY * dragVelMag;
					e.velRate[2] = smearRate;
					e.velRate[3] = (float)b.patchSlot;
					outEmitters.push_back(e);
				}
			}

			if (anyLimbBleeding) {
				for (int k = 0; k < 16 && (int)outEmitters.size() < kMaxEmitters; k++) {
					if (!(b.dismemberMask & (1u << k)) || !a.partFound[k] || b.limbCutAt[k] <= 0.0) continue;
					const float cutAge = (float)(now - b.limbCutAt[k]);
					if (cutAge >= 24.0f) continue;

					const float sx = a.partPos[k][0], sy = a.partPos[k][1], sz = a.partPos[k][2];
					const float stumpAbove = (std::max)(0.0f, sz - a.groundZ);
					const float stumpProx = std::clamp(1.0f - (std::max)(0.0f, stumpAbove - 18.0f) / 34.0f, 0.12f, 1.0f);
					const float stumpRate = 0.48f * dismemberBoost * poolVol * volScale * expf(-cutAge / 7.2f) * stumpProx;
					if (stumpRate <= 0.002f) continue;

					int targetSlot = b.patchSlot;
					if (Patches[targetSlot].spaceKey != curSpaceKey || !PointInsidePatchSafe(Patches[targetSlot], sx, sy, 10.0f) ||
						ColorDiffL1(Patches[targetSlot].color, b.bloodColor) >= 0.25f) {
						targetSlot = FindOrAllocPatchAt(sx, sy, a.groundZ, a.groundSlope[0], a.groundSlope[1], 10.0f, curSpaceKey, now, camPos, camFwd, true, b.bloodColor);
					}
					if (targetSlot < 0) continue;
					Patches[targetSlot].lastEmitAt = now;
					Patches[targetSlot].wetSince = now;
					AddWetZone(sx, sy, a.groundZ, outBMovie ? 40.0f : 28.0f, now + wetZoneDur, targetSlot, curSpaceKey, b.bloodColor);

					GpuEmitter e = {};
					e.posRad[0] = sx;
					e.posRad[1] = sy;
					e.posRad[2] = a.groundZ;
					e.posRad[3] = 4.8f;
					e.velRate[0] = dirX * 6.0f;
					e.velRate[1] = dirY * 6.0f;
					e.velRate[2] = stumpRate;
					e.velRate[3] = (float)targetSlot;
					outEmitters.push_back(e);
				}
			}
		}

		if (havePlayer && (!WetZones.empty() || Walkers.count(0x14) || puddleCtx.active)) {
			TrackWalker(0x14u, playerPos, playerYaw, playerFootScale, (std::max)(maxDistSq, 1600.0f * 1600.0f), camPos, curSpaceKey, now, dt, dryTime, outBMovie, outWakes, bloodStepCtx, puddleCtx, playerFootStyle);
		}

		// Update active 3D pulsing arterial geysers & feed floor landing patches
		for (auto it = Geysers.begin(); it != Geysers.end();) {
			const double ageD = now - it->startAt;
			if (!geysersOn || geyserStr <= 0.05f || ageD >= it->duration || ageD < 0.0) {
				it = Geysers.erase(it);
				continue;
			}
			const float age = (float)ageD;
			const float lifeFrac = (float)(ageD / it->duration);
			const float pressDecay = powf(1.0f - lifeFrac, 0.72f);

			auto aIt = actorById.find(it->refID);
			if (aIt != actorById.end() && aIt->second->partFound[it->limbIdx]) {
				const RawActor& act = *aIt->second;
				it->origin[0] = act.partPos[it->limbIdx][0];
				it->origin[1] = act.partPos[it->limbIdx][1];
				it->origin[2] = (std::max)(act.partPos[it->limbIdx][2], act.groundZ + 6.0f);
				it->groundZ = act.groundZ;
				it->groundSlope[0] = act.groundSlope[0];
				it->groundSlope[1] = act.groundSlope[1];

				float targetDir[3];
				ComputeStumpDir(act, it->limbIdx, it->isHead, targetDir);
				const float blend = (dt > 0.0f && dt < 0.25f) ? (1.0f - expf(-16.0f * dt)) : 1.0f;
				float nx = it->dir[0] + (targetDir[0] - it->dir[0]) * blend;
				float ny = it->dir[1] + (targetDir[1] - it->dir[1]) * blend;
				float nz = it->dir[2] + (targetDir[2] - it->dir[2]) * blend;
				const float invD = 1.0f / sqrtf(nx * nx + ny * ny + nz * nz + 1e-6f);
				it->dir[0] = nx * invD;
				it->dir[1] = ny * invD;
				it->dir[2] = nz * invD;
			}

			const float sway = sinf(age * 5.2f + it->phase) * 0.045f + sinf(age * 11.7f + it->phase * 2.1f) * 0.025f;
			const float curSpeed = it->launchSpeed * (0.45f + 0.55f * pressDecay);
			const float vx = (it->dir[0] + sway * it->dir[1]) * curSpeed;
			const float vy = (it->dir[1] - sway * it->dir[0]) * curSpeed;
			const float vz = it->dir[2] * curSpeed;

			GpuGeyser gg = {};
			gg.originAge[0] = it->origin[0];
			gg.originAge[1] = it->origin[1];
			gg.originAge[2] = it->origin[2];
			gg.originAge[3] = age;
			gg.velPress[0] = vx;
			gg.velPress[1] = vy;
			gg.velPress[2] = vz;
			gg.velPress[3] = (0.38f + 0.62f * pressDecay) * geyserStr;
			gg.meta[0] = kGravityZ;
			gg.meta[1] = (it->isHead ? 1.15f : 0.85f) * (outBMovie ? 1.25f : 1.0f);
			gg.meta[2] = it->phase;
			gg.meta[3] = (float)it->duration;
			if ((int)outGeysers.size() < kMaxGeysers) {
				outGeysers.push_back(gg);
				outGeyserColors.push_back({ it->color[0], it->color[1], it->color[2], it->color[3] * LevelScale });
			}

			if (dt > 1e-4f) {
				const float dz0 = it->origin[2] - it->groundZ;
				const float disc = vz * vz - 2.0f * kGravityZ * dz0;
				if (disc > 0.0f) {
					const float tLand = std::clamp((-vz - sqrtf(disc)) / kGravityZ, 0.08f, 1.4f);
					const float hitX = it->origin[0] + vx * tLand;
					const float hitY = it->origin[1] + vy * tLand;
					const float hitZ = it->groundZ + it->groundSlope[0] * (hitX - it->origin[0]) + it->groundSlope[1] * (hitY - it->origin[1]);

					int slot = it->patchSlot;
					if (slot < 0 || Patches[slot].spaceKey != curSpaceKey || !PointInsidePatchSafe(Patches[slot], hitX, hitY, 10.0f) ||
						ColorDiffL1(Patches[slot].color, it->color) >= 0.25f) {
						slot = FindOrAllocPatchAt(hitX, hitY, hitZ, it->groundSlope[0], it->groundSlope[1], 10.0f, curSpaceKey, now, camPos, camFwd, true, it->color);
						it->patchSlot = slot;
					}
					if (slot >= 0) {
						Patches[slot].lastEmitAt = now;
						AddWetZone(hitX, hitY, hitZ, 28.0f, now + dryTime * 0.85, slot, curSpaceKey, it->color);
						const bool inViewFront = camFwd &&
							((it->origin[0] - camPos[0]) * camFwd[0] + (it->origin[1] - camPos[1]) * camFwd[1] + (it->origin[2] - camPos[2]) * camFwd[2]) > 0.0f;
						// Only use CPU planar landing emitter when geyser is behind camera; otherwise BloodCapture.comp pools at exact 3D depth hit
						if (!inViewFront && (int)outEmitters.size() < kMaxEmitters) {
							const float beat = (std::max)(0.0f, sinf(age * 11.8f + it->phase));
							const float jetRate = 0.62f * poolVol * pressDecay * (0.28f + 0.85f * beat * beat);
							if (jetRate > 0.005f) {
								GpuEmitter e = {};
								e.posRad[0] = hitX;
								e.posRad[1] = hitY;
								e.posRad[2] = hitZ;
								e.posRad[3] = outBMovie ? 9.0f : 6.6f;
								e.velRate[0] = std::clamp(vx * 0.14f, -14.0f, 14.0f);
								e.velRate[1] = std::clamp(vy * 0.14f, -14.0f, 14.0f);
								e.velRate[2] = jetRate;
								e.velRate[3] = (float)slot;
								outEmitters.push_back(e);
							}
						}
					}
				}
			}

			++it;
		}

		// Update Brutal-Doom gib-explosion bursts
		for (auto it = Bursts.begin(); it != Bursts.end();) {
			const float age = (float)(now - it->startAt);
			if (!gibBurstsOn || age < 0.0f || age >= it->duration) {
				it = Bursts.erase(it);
				continue;
			}
			GpuBurst gb = {};
			gb.originAge[0] = it->origin[0]; gb.originAge[1] = it->origin[1]; gb.originAge[2] = it->origin[2]; gb.originAge[3] = age;
			gb.dirPower[0] = it->dir[0]; gb.dirPower[1] = it->dir[1]; gb.dirPower[2] = it->dir[2]; gb.dirPower[3] = it->power;
			gb.meta[0] = (float)it->duration; gb.meta[1] = it->seed; gb.meta[2] = it->speed; gb.meta[3] = it->mist;
			gb.color[0] = it->color[0]; gb.color[1] = it->color[1]; gb.color[2] = it->color[2]; gb.color[3] = it->color[3] * LevelScale;
			if ((int)outBursts.size() < kMaxBursts) outBursts.push_back(gb);
			++it;
		}

		// Step temporary 3D bouncing gore gib chunks and fade them shortly after landing
		for (auto it = GibChunks.begin(); it != GibChunks.end();) {
			if (!gibBurstsOn || it->spaceKey != curSpaceKey || now < it->bornAt) {
				it = GibChunks.erase(it);
				continue;
			}
			if (dt > 1e-4f && dt < 0.25f) {
				if (it->settledAt < 0.0) {
					if (!it->sliding) {
						it->vel[2] += kGravityZ * dt;
						it->pos[0] += it->vel[0] * dt;
						it->pos[1] += it->vel[1] * dt;
						it->pos[2] += it->vel[2] * dt;
						it->rot[0] += it->angVel[0] * dt;
						it->rot[1] += it->angVel[1] * dt;
						it->rot[2] += it->angVel[2] * dt;

						const float slopeOff = std::clamp(it->slopeX * (it->pos[0] - it->refX) + it->slopeY * (it->pos[1] - it->refY), -18.0f, 10.0f);
						const float floorZ = it->groundZ + slopeOff + it->scale[2] * 0.65f;
						if (it->pos[2] <= floorZ && it->vel[2] < 0.0f) {
							it->pos[2] = floorZ;
							it->bounces++;
							const float hSpd = sqrtf(it->vel[0] * it->vel[0] + it->vel[1] * it->vel[1]);
							const float hitScale = std::clamp(0.45f + it->trailWidth * 0.65f, 0.35f, 1.35f);
							if ((int)outEmitters.size() < kMaxEmitters) {
								const int slot = FindOrAllocPatchAt(it->pos[0], it->pos[1], it->pos[2], it->slopeX, it->slopeY, 6.0f, curSpaceKey, now, camPos, camFwd, false, it->color);
								if (slot >= 0) {
									Patches[slot].lastEmitAt = now;
									GpuEmitter ge = {};
									ge.posRad[0] = it->pos[0]; ge.posRad[1] = it->pos[1]; ge.posRad[2] = it->pos[2];
									ge.posRad[3] = 4.2f * hitScale;
									ge.velRate[0] = std::clamp(it->vel[0] * 0.1f, -10.0f, 10.0f);
									ge.velRate[1] = std::clamp(it->vel[1] * 0.1f, -10.0f, 10.0f);
									ge.velRate[2] = 0.22f * poolVol * hitScale;
									ge.velRate[3] = (float)slot;
									outEmitters.push_back(ge);
								}
							}
							{
								const float chunkRad = (std::max)(it->scale[0], (std::max)(it->scale[1], it->scale[2]));
								SplatState gibSplat = {};
								gibSplat.bornAt = now;
								gibSplat.spaceKey = curSpaceKey;
								gibSplat.origin[0] = it->pos[0];
								gibSplat.origin[1] = it->pos[1];
								gibSplat.origin[2] = it->groundZ + slopeOff;
								if (hSpd > 2.0f) {
									gibSplat.dir[0] = it->vel[0] / hSpd;
									gibSplat.dir[1] = it->vel[1] / hSpd;
								} else {
									const float ra = Hash01((UInt32)(it->seed * 191.0f + (float)it->bounces * 37.0f)) * 6.28318f;
									gibSplat.dir[0] = cosf(ra);
									gibSplat.dir[1] = sinf(ra);
								}
								gibSplat.dir[2] = 0.0f;
								gibSplat.radius = (3.8f + chunkRad * 2.0f * hitScale) * (outBMovie ? 1.15f : 1.0f);
								gibSplat.reach = std::clamp(1.10f + hSpd / (fabsf(it->vel[2]) + 70.0f) * 1.10f, 1.10f, 2.35f);
								gibSplat.seed = it->seed + (float)it->bounces * 17.3f;
								gibSplat.strength = 1.15f;
								gibSplat.maxDrip = -1.0f; // floor spatter sentinel
								CopyBloodColor(gibSplat.color, it->color);
								PushSplat(gibSplat);
							}
							if (it->bounces >= 2 || fabsf(it->vel[2]) < 55.0f) {
								if (hSpd > 18.0f) {
									it->vel[0] *= 0.72f;
									it->vel[1] *= 0.72f;
									it->vel[2] = 0.0f;
									it->sliding = true;
								} else {
									it->vel[0] = it->vel[1] = it->vel[2] = 0.0f;
									it->angVel[0] = it->angVel[1] = it->angVel[2] = 0.0f;
									it->settledAt = now;
								}
							} else {
								it->vel[0] *= 0.48f;
								it->vel[1] *= 0.48f;
								it->vel[2] = -it->vel[2] * 0.32f;
								it->angVel[0] *= 0.45f; it->angVel[1] *= 0.45f; it->angVel[2] *= 0.45f;
							}
						}
					} else {
						// Skidding along floor leaving a random varying-thickness blood smear
						it->pos[0] += it->vel[0] * dt;
						it->pos[1] += it->vel[1] * dt;
						const float slopeOff = std::clamp(it->slopeX * (it->pos[0] - it->refX) + it->slopeY * (it->pos[1] - it->refY), -18.0f, 10.0f);
						it->pos[2] = it->groundZ + slopeOff + it->scale[2] * 0.65f;

						const float fric = expf(-dt * (2.6f + 2.2f * Hash01((UInt32)(it->seed * 53.0f))));
						it->vel[0] *= fric;
						it->vel[1] *= fric;
						it->vel[2] = 0.0f;
						const float rotFric = expf(-dt * 4.5f);
						it->rot[0] += it->angVel[0] * dt;
						it->rot[1] += it->angVel[1] * dt;
						it->rot[2] += it->angVel[2] * dt;
						it->angVel[0] *= rotFric; it->angVel[1] *= rotFric; it->angVel[2] *= rotFric;

						const float hSpd = sqrtf(it->vel[0] * it->vel[0] + it->vel[1] * it->vel[1]);
						it->skidDist += hSpd * dt;

						if (it->trailWidth > 0.05f && hSpd > 14.0f) {
							const int slot = FindOrAllocPatchAt(it->pos[0], it->pos[1], it->groundZ + slopeOff, it->slopeX, it->slopeY, 6.0f, curSpaceKey, now, camPos, camFwd, false, it->color);
							if (slot >= 0 && (int)outEmitters.size() < kMaxEmitters) {
								Patches[slot].lastEmitAt = now;
								GpuEmitter smear = {};
								smear.posRad[0] = it->pos[0]; smear.posRad[1] = it->pos[1]; smear.posRad[2] = it->groundZ + slopeOff;
								smear.posRad[3] = 2.0f + it->trailWidth * 3.4f;
								smear.velRate[0] = std::clamp(it->vel[0] * 0.16f, -18.0f, 18.0f);
								smear.velRate[1] = std::clamp(it->vel[1] * 0.16f, -18.0f, 18.0f);
								smear.velRate[2] = (0.12f + 0.30f * it->trailWidth) * poolVol * std::clamp(hSpd / 70.0f, 0.25f, 1.0f);
								smear.velRate[3] = (float)slot;
								outEmitters.push_back(smear);
							}
							if (it->skidDist >= (10.0f + it->trailWidth * 4.5f)) {
								it->skidDist = 0.0f;
								if (slot < 0) {
									SplatState smearSplat = {};
									smearSplat.bornAt = now;
									smearSplat.spaceKey = curSpaceKey;
									smearSplat.origin[0] = it->pos[0];
									smearSplat.origin[1] = it->pos[1];
									smearSplat.origin[2] = it->groundZ + slopeOff;
									smearSplat.dir[0] = it->vel[0] / hSpd;
									smearSplat.dir[1] = it->vel[1] / hSpd;
									smearSplat.dir[2] = 0.0f;
									smearSplat.radius = (2.2f + it->trailWidth * 2.8f) * (outBMovie ? 1.15f : 1.0f);
									smearSplat.reach = 2.1f + 0.8f * Hash01((UInt32)(it->seed * 41.0f + it->pos[0]));
									smearSplat.seed = it->seed + it->pos[0] * 0.31f + it->pos[1] * 0.17f;
									smearSplat.strength = 0.95f;
									smearSplat.maxDrip = -1.0f;
									CopyBloodColor(smearSplat.color, it->color);
									PushSplat(smearSplat);
								}
							}
						}

						if (hSpd < 12.0f || (now - it->bornAt) > 2.6) {
							it->vel[0] = it->vel[1] = it->vel[2] = 0.0f;
							it->angVel[0] = it->angVel[1] = it->angVel[2] = 0.0f;
							it->sliding = false;
							it->settledAt = now;
						}
					}
				}
			}
			// Retire unsettled/sliding chunks thrown off cliffs or past lifetime instead of freezing them
			if (it->settledAt < 0.0 && (now - it->bornAt) > 3.2) {
				it = GibChunks.erase(it);
				continue;
			}

			float fade = 1.0f;
			if (it->settledAt >= 0.0) {
				const float settleAge = (float)(now - it->settledAt);
				if (settleAge >= it->stayDur + 0.9f) {
					it = GibChunks.erase(it);
					continue;
				}
				if (settleAge > it->stayDur) {
					fade = std::clamp(1.0f - (settleAge - it->stayDur) / 0.9f, 0.0f, 1.0f);
				}
			}

			if ((int)outGibChunks.size() < kMaxGibChunks) {
				GpuGibChunk gg = {};
				gg.posRad[0] = it->pos[0]; gg.posRad[1] = it->pos[1]; gg.posRad[2] = it->pos[2];
				const float rad = (std::max)(it->scale[0], (std::max)(it->scale[1], it->scale[2]));
				gg.posRad[3] = (it->settledAt >= 0.0) ? -rad : rad;
				gg.rotFade[0] = it->rot[0]; gg.rotFade[1] = it->rot[1]; gg.rotFade[2] = it->rot[2]; gg.rotFade[3] = fade;
				gg.scaleSeed[0] = it->scale[0]; gg.scaleSeed[1] = it->scale[1]; gg.scaleSeed[2] = it->scale[2];
				gg.scaleSeed[3] = it->hasBone ? -it->seed : it->seed;
				gg.velTrail[0] = it->vel[0]; gg.velTrail[1] = it->vel[1]; gg.velTrail[2] = it->vel[2];
				gg.velTrail[3] = (!it->sliding && it->settledAt < 0.0) ? 1.0f : 0.0f;
				gg.color[0] = it->color[0]; gg.color[1] = it->color[1]; gg.color[2] = it->color[2]; gg.color[3] = it->color[3] * LevelScale;
				outGibChunks.push_back(gg);
			}
			++it;
		}

		// Step ballistic total-gib blood blobs and gradually ooze fluid puddles where each blob strikes the ground
		for (auto it = BloodBlobs.begin(); it != BloodBlobs.end();) {
			if (!gibBurstsOn || it->spaceKey != curSpaceKey || now < it->bornAt) {
				it = BloodBlobs.erase(it);
				continue;
			}
			if (it->landedAt < 0.0) {
				if ((now - it->bornAt) > 3.5) {
					it = BloodBlobs.erase(it);
					continue;
				}
				if (dt > 1e-4f && dt < 0.25f) {
					it->vel[2] += kGravityZ * dt;
					it->pos[0] += it->vel[0] * dt;
					it->pos[1] += it->vel[1] * dt;
					it->pos[2] += it->vel[2] * dt;
					const float slopeOff = std::clamp(it->slopeX * (it->pos[0] - it->refX) + it->slopeY * (it->pos[1] - it->refY), -18.0f, 10.0f);
					const float floorZ = it->groundZ + slopeOff;
					if (it->pos[2] <= floorZ && it->vel[2] < 0.0f) {
						if (it->addSpatter) {
							const float hSpd = sqrtf(it->vel[0] * it->vel[0] + it->vel[1] * it->vel[1]);
							SplatState fs = {};
							fs.ownerRefID = it->ownerRefID;
							fs.bornAt = now;
							fs.spaceKey = curSpaceKey;
							fs.origin[0] = it->pos[0];
							fs.origin[1] = it->pos[1];
							fs.origin[2] = floorZ;
							if (hSpd > 2.0f) {
								fs.dir[0] = it->vel[0] / hSpd;
								fs.dir[1] = it->vel[1] / hSpd;
							} else {
								const float ra = Hash01((UInt32)(it->seed * 173.0f)) * 6.28318f;
								fs.dir[0] = cosf(ra); fs.dir[1] = sinf(ra);
							}
							fs.dir[2] = 0.0f;
							const float rScale = outBMovie ? 1.15f : 1.0f;
							fs.radius = (it->spatterOnly ? it->radius * 2.00f : it->radius * 1.15f) * rScale;
							fs.reach = std::clamp(1.05f + hSpd / (fabsf(it->vel[2]) + 60.0f) * 1.15f, 1.05f, 2.55f);
							fs.seed = it->seed;
							fs.strength = it->spatterOnly ? 1.25f : 1.10f;
							fs.maxDrip = -1.0f; // floor spatter sentinel
							CopyBloodColor(fs.color, it->color);
							PushSplat(fs);
						}
						if (it->spatterOnly) {
							it = BloodBlobs.erase(it);
							continue;
						}
						const int slot = FindOrAllocPatchAt(it->pos[0], it->pos[1], floorZ, it->slopeX, it->slopeY, 8.0f, curSpaceKey, now, camPos, camFwd, false, it->color);
						if (slot < 0) {
							it = BloodBlobs.erase(it);
							continue;
						}
						it->landedAt = now;
						it->patchSlot = slot;
						it->pos[2] = floorZ;
						it->vel[0] = std::clamp(it->vel[0] * 0.14f, -18.0f, 18.0f);
						it->vel[1] = std::clamp(it->vel[1] * 0.14f, -18.0f, 18.0f);
						it->vel[2] = 0.0f;
						it->spreadDur = std::clamp(0.75f + it->radius * 0.035f, 0.85f, 1.55f);
						Patches[slot].lastEmitAt = now;
						Patches[slot].wetSince = now;
						AddWetZone(it->pos[0], it->pos[1], floorZ, it->radius * 2.5f, now + wetZoneDur, slot, curSpaceKey, it->color);
					}
				}
			}
			if (it->landedAt >= 0.0) {
				const float landedAge = (float)(now - it->landedAt);
				if (landedAge >= it->spreadDur || it->patchSlot < 0 || !Patches[it->patchSlot].active || Patches[it->patchSlot].spaceKey != curSpaceKey) {
					it = BloodBlobs.erase(it);
					continue;
				}
				if (dt > 1e-4f && dt < 0.25f && (int)outEmitters.size() < kMaxEmitters) {
					const float u = std::clamp(landedAge / (std::max)(it->spreadDur, 0.1f), 0.0f, 1.0f);
					const float decay = (1.0f - u) * (1.0f - u);
					Patches[it->patchSlot].lastEmitAt = now;
					Patches[it->patchSlot].wetSince = now;
					GpuEmitter be = {};
					be.posRad[0] = it->pos[0]; be.posRad[1] = it->pos[1]; be.posRad[2] = it->pos[2];
					be.posRad[3] = it->radius * (0.38f + 0.34f * u);
					be.velRate[0] = it->vel[0] * (1.0f - u);
					be.velRate[1] = it->vel[1] * (1.0f - u);
					be.velRate[2] = (it->volume * 0.48f) * poolVol * decay;
					be.velRate[3] = (float)it->patchSlot;
					outEmitters.push_back(be);
				}
			}
			++it;
		}

		// Update dripping camera-lens droplets
		for (auto it = LensDrops.begin(); it != LensDrops.end();) {
			const float age = (float)(now - it->bornAt);
			if (!lensSplatsOn || age < 0.0f || age >= it->maxAge) {
				it = LensDrops.erase(it);
				continue;
			}
			GpuLensDrop gl = {};
			gl.uvRad[0] = it->u; gl.uvRad[1] = it->v; gl.uvRad[2] = it->rad; gl.uvRad[3] = 1.7777f;
			gl.meta[0] = age; gl.meta[1] = (float)it->maxAge; gl.meta[2] = it->seed; gl.meta[3] = it->dripLen;
			gl.color[0] = it->color[0]; gl.color[1] = it->color[1]; gl.color[2] = it->color[2]; gl.color[3] = it->color[3] * LevelScale;
			if ((int)outLensDrops.size() < kMaxLensDrops) outLensDrops.push_back(gl);
			++it;
		}

		// UNOFFICIAL 2026-12-27: When HideVanillaDecals is on, convert newly spawned vanilla hit blood decals
		// (e.g. blunt melee or non-gibbing hits on already-dead corpses, or non-lethal hits) into crisp,
		// non-pooling BloodFluid splatters so hits always give visual blood feedback without creating new pools.
		if (curSpaceKey != LastDecalSpaceKey) {
			SeenBloodDecalPtrs.clear();
			DecalTrackerPrimed = false;
			LastDecalSpaceKey = curSpaceKey;
		}
		if (dt > 1e-5f && count > 0) {
			std::unordered_set<uintptr_t> liveDecalPtrs;
			liveDecalPtrs.reserve((size_t)decalCount + 8);
			int hitSplatsSpawned = 0;
			for (int di = 0; di < decalCount; di++) {
				const BloodDecalSample& ds = decals[di];
				liveDecalPtrs.insert(ds.ptr);
				if (!DecalTrackerPrimed || !HideVanillaDecalsActive) continue;
				if (hitSplatsSpawned >= 4) continue;
				if (SeenBloodDecalPtrs.find(ds.ptr) != SeenBloodDecalPtrs.end()) continue;

				const float dCamX = ds.origin[0] - camPos[0], dCamY = ds.origin[1] - camPos[1], dCamZ = ds.origin[2] - camPos[2];
				if ((dCamX * dCamX + dCamY * dCamY + dCamZ * dCamZ) > spawnDistSq) continue;

				// Check nearest actor: inherit species blood color and skip if covered by a recent death/gib burst
				bool recentMajorBurst = false;
				float bestActorD2 = 95.0f * 95.0f;
				const RawActor* nearActor = nullptr;
				const BodyState* nearBody = nullptr;
				for (int ai = 0; ai < count; ai++) {
					const RawActor& a = actors[ai];
					const float* rp = a.hasBody ? a.spine : a.worldPos;
					const float dx = ds.origin[0] - rp[0], dy = ds.origin[1] - rp[1], dz = ds.origin[2] - rp[2];
					const float d2 = dx * dx + dy * dy + dz * dz;
					if (d2 >= 95.0f * 95.0f) continue;
					auto bit = Bodies.find(a.refID);
					if (bit != Bodies.end()) {
						const BodyState& bs = bit->second;
						if (bs.deadAt > 0.0 && (now - bs.deadAt) < 0.85) { recentMajorBurst = true; break; }
						for (int k = 0; k < 16; k++) {
							if (bs.limbCutAt[k] > 0.0 && (now - bs.limbCutAt[k]) < 0.85) { recentMajorBurst = true; break; }
						}
						if (recentMajorBurst) break;
						if (d2 < bestActorD2) { bestActorD2 = d2; nearActor = &a; nearBody = &bs; }
					} else if (d2 < bestActorD2) {
						bestActorD2 = d2; nearActor = &a;
					}
				}
				if (recentMajorBurst) continue;

				float hitCol[4];
				if (ds.hasColor) CopyBloodColor(hitCol, ds.color);
				else if (nearBody && nearBody->hasBloodColor) CopyBloodColor(hitCol, nearBody->bloodColor);
				else CopyBloodColor(hitCol, kDefaultBloodColor);

				const UInt32 hSeed = (UInt32)(ds.ptr ^ (UInt32)(now * 1000.0)) * 2654435761u;
				float awayX = ds.origin[0] - playerPos[0];
				float awayY = ds.origin[1] - playerPos[1];
				const float awayLen = sqrtf(awayX * awayX + awayY * awayY);
				if (awayLen > 1e-3f) { awayX /= awayLen; awayY /= awayLen; }
				else {
					const float ra = Hash01(hSeed + 1u) * 6.28318f;
					awayX = cosf(ra); awayY = sinf(ra);
				}

				const bool isWallDecal = ds.hasNormal && fabsf(ds.normal[2]) < 0.45f;
				if (isWallDecal && wallSplatsOn) {
					SplatState ws = {};
					ws.ownerRefID = nearActor ? nearActor->refID : 0u;
					ws.bornAt = now;
					ws.spaceKey = curSpaceKey;
					ws.origin[0] = ds.origin[0] + ds.normal[0] * 10.0f;
					ws.origin[1] = ds.origin[1] + ds.normal[1] * 10.0f;
					ws.origin[2] = ds.origin[2] + ds.normal[2] * 10.0f;
					ws.dir[0] = -ds.normal[0];
					ws.dir[1] = -ds.normal[1];
					ws.dir[2] = -ds.normal[2];
					ws.radius = (11.0f + 7.0f * Hash01(hSeed + 2u)) * wallSplatScale * (outBMovie ? 1.18f : 1.0f);
					ws.reach = 26.0f + 12.0f * Hash01(hSeed + 3u);
					ws.seed = Hash01(hSeed + 4u) * 200.0f;
					ws.strength = 0.95f + 0.25f * Hash01(hSeed + 5u);
					ws.maxDrip = (Hash01(hSeed + 6u) > 0.45f) ? (12.0f + 14.0f * Hash01(hSeed + 7u)) : 0.0f;
					CopyBloodColor(ws.color, hitCol);
					PushSplat(ws);
					hitSplatsSpawned++;
				} else {
					const float floorZ = (nearActor && nearActor->hasBody && fabsf(ds.origin[2] - nearActor->groundZ) < 28.0f)
						? nearActor->groundZ : ds.origin[2];
					SplatState fs = {};
					fs.ownerRefID = nearActor ? nearActor->refID : 0u;
					fs.bornAt = now;
					fs.spaceKey = curSpaceKey;
					fs.origin[0] = ds.origin[0];
					fs.origin[1] = ds.origin[1];
					fs.origin[2] = floorZ;
					fs.dir[0] = awayX; fs.dir[1] = awayY; fs.dir[2] = 0.0f;
					fs.radius = (13.0f + 8.0f * Hash01(hSeed + 2u)) * (outBMovie ? 1.20f : 1.0f);
					fs.reach = 1.25f + 0.55f * Hash01(hSeed + 3u);
					fs.seed = Hash01(hSeed + 4u) * 200.0f;
					fs.strength = 1.05f + 0.25f * Hash01(hSeed + 5u);
					fs.maxDrip = -1.0f; // crisp non-pooling floor spatter
					CopyBloodColor(fs.color, hitCol);
					PushSplat(fs);

					SplatState mist = fs;
					mist.origin[0] = ds.origin[0] + awayX * (6.0f + 8.0f * Hash01(hSeed + 6u));
					mist.origin[1] = ds.origin[1] + awayY * (6.0f + 8.0f * Hash01(hSeed + 6u));
					mist.radius = (19.0f + 10.0f * Hash01(hSeed + 7u)) * (outBMovie ? 1.18f : 1.0f);
					mist.reach = 1.15f + 0.40f * Hash01(hSeed + 8u);
					mist.seed = fs.seed + 41.3f;
					mist.strength = 0.78f + 0.20f * Hash01(hSeed + 9u);
					mist.maxDrip = -2.0f; // fine satellite droplet mist
					PushSplat(mist);
					hitSplatsSpawned++;
				}
			}
			if (decalCount < 512) SeenBloodDecalPtrs = std::move(liveDecalPtrs);
			else for (uintptr_t p : liveDecalPtrs) SeenBloodDecalPtrs.insert(p);
			DecalTrackerPrimed = true;
		}

		for (auto it = Splats.begin(); it != Splats.end();) {
			const bool isFloorSplat = it->maxDrip < -0.5f;
			if (!isFloorSplat && !wallSplatsOn) {
				it = Splats.erase(it);
				continue;
			}
			if (it->spaceKey == curSpaceKey && (int)outSplats.size() < kMaxSplats) {
				const float dx = it->origin[0] - camPos[0], dy = it->origin[1] - camPos[1];
				const float distSq = dx * dx + dy * dy;
				if (distSq <= (maxDist + 260.0f) * (maxDist + 260.0f)) {
					GpuSplat gs = {};
					gs.originRad[0] = it->origin[0]; gs.originRad[1] = it->origin[1]; gs.originRad[2] = it->origin[2]; gs.originRad[3] = it->radius;
					gs.dirReach[0] = it->dir[0]; gs.dirReach[1] = it->dir[1]; gs.dirReach[2] = it->dir[2]; gs.dirReach[3] = it->reach;
					gs.ageMeta[0] = (float)(now - it->bornAt); gs.ageMeta[1] = it->seed; gs.ageMeta[2] = it->strength; gs.ageMeta[3] = it->maxDrip;
					gs.color[0] = it->color[0]; gs.color[1] = it->color[1]; gs.color[2] = it->color[2]; gs.color[3] = it->color[3] * LevelScale;	// [3] = the decal level (BloodApply.comp)
					outSplats.push_back(gs);
				}
			}
			++it;
		}

		for (auto it = Footprints.begin(); it != Footprints.end();) {
			if (!footprintsOn) {
				it = Footprints.erase(it);
				continue;
			}
			if (it->spaceKey == curSpaceKey && (int)outFootprints.size() < kMaxFootprints) {
				const float dx = it->pos[0] - camPos[0], dy = it->pos[1] - camPos[1];
				if ((dx * dx + dy * dy) <= (maxDist + 260.0f) * (maxDist + 260.0f)) {
					GpuFootprint gf = {};
					gf.posYaw[0] = it->pos[0]; gf.posYaw[1] = it->pos[1]; gf.posYaw[2] = it->pos[2]; gf.posYaw[3] = it->yaw;
					// Encode footwear style (1..5) in magnitude of meta.z, left/right in sign
					const float sideSign = it->side >= 0.0f ? 1.0f : -1.0f;
					gf.meta[0] = it->wetness; gf.meta[1] = (float)(now - it->bornAt); gf.meta[2] = sideSign * (float)(it->style + 1); gf.meta[3] = it->scale;
					gf.color[0] = it->color[0]; gf.color[1] = it->color[1]; gf.color[2] = it->color[2]; gf.color[3] = it->color[3] * LevelScale;
					outFootprints.push_back(gf);
				}
			}
			++it;
		}

		// Update active 3D footstep/landing microsplashes (water puddles & wet blood pools)
		for (auto it = MicroSplashes.begin(); it != MicroSplashes.end();) {
			const float age = (float)(now - it->startAt);
			if (age < 0.0f || age >= (float)it->duration) {
				it = MicroSplashes.erase(it);
				continue;
			}
			if ((int)outMicroSplashes.size() < kMaxMicroSplashes) {
				GpuMicroSplash gm = {};
				gm.originAge[0] = it->origin[0]; gm.originAge[1] = it->origin[1]; gm.originAge[2] = it->origin[2]; gm.originAge[3] = age;
				gm.dirPower[0] = it->dir[0]; gm.dirPower[1] = it->dir[1]; gm.dirPower[2] = it->speedScale; gm.dirPower[3] = it->signedStrength;
				gm.color[0] = it->color[0]; gm.color[1] = it->color[1]; gm.color[2] = it->color[2];
				gm.color[3] = (it->signedStrength < 0.0f) ? (it->color[3] * LevelScale) : it->color[3];
				gm.meta[0] = (float)it->duration; gm.meta[1] = it->seed; gm.meta[2] = it->radialMode; gm.meta[3] = 0.0f;
				outMicroSplashes.push_back(gm);
			}
			++it;
		}

		// Prioritize up to kMaxGpuPatches (64) slots from the 256-slot persistent atlas:
		// 1) Actively simulating / freshly allocated patches (even at distant SpawnDistance so distant kills finish pooling before sleeping)
		// 2) Nearest in-frustum settled patches within render Distance (offscreen settled pools cost 0 GPU time!)
		{
			const float renderLimSq = (maxDist + 260.0f) * (maxDist + 260.0f);
			const float spawnLimSq = (spawnDist + 260.0f) * (spawnDist + 260.0f);
			const float fLen = camFwd ? sqrtf(camFwd[0] * camFwd[0] + camFwd[1] * camFwd[1]) : 0.0f;
			const float fx = fLen > 1e-4f ? (camFwd[0] / fLen) : 0.0f;
			const float fy = fLen > 1e-4f ? (camFwd[1] / fLen) : 0.0f;

			struct CandPatch { int slot; bool activeSim; float distSq; };
			std::vector<CandPatch> cands;
			cands.reserve(kMaxPatches);
			for (int i = 0; i < kMaxPatches; i++) {
				PatchSlot& p = Patches[i];
				if (!p.active || p.spaceKey != curSpaceKey) continue;
				const float cx = p.ox + 0.5f * kTileSize * kTexelSize;
				const float cy = p.oy + 0.5f * kTileSize * kTexelSize;
				const float dx = cx - camPos[0], dy = cy - camPos[1];
				const float dSq = dx * dx + dy * dy;
				const bool activeSim = p.needsClear || (now - p.lastEmitAt) < 22.0;
				if (!activeSim) {
					if (dSq > renderLimSq) continue;
					// Frustum/behind-camera cull settled pools beyond close proximity (keeps 224u patch radius margin)
					if (fLen > 1e-4f && dSq > 320.0f * 320.0f) {
						const float fwdProj = dx * fx + dy * fy;
						if (fwdProj < -240.0f) continue;
					}
				} else {
					if (dSq > spawnLimSq) continue;
				}
				cands.push_back({ i, activeSim, dSq });
			}
			std::sort(cands.begin(), cands.end(), [](const CandPatch& a, const CandPatch& b) {
				if (a.activeSim != b.activeSim) return a.activeSim > b.activeSim;
				return a.distSq < b.distSq;
			});
			const size_t keep = (std::min)(cands.size(), (size_t)kMaxGpuPatches);
			outActiveSlots.reserve(keep);
			for (size_t k = 0; k < keep; k++) {
				Patches[cands[k].slot].lastSeenAt = now;
				outActiveSlots.push_back(cands[k].slot);
			}
		}

		for (auto it = WetZones.begin(); it != WetZones.end();) {
			if (it->spaceKey == curSpaceKey && now >= it->expireAt) it = WetZones.erase(it);
			else ++it;
		}
		while (Bodies.size() > 512) {
			auto oldest = Bodies.begin();
			for (auto it = Bodies.begin(); it != Bodies.end(); ++it) {
				if (it->second.seenAt < oldest->second.seenAt) oldest = it;
			}
			Bodies.erase(oldest);
		}
		for (auto it = Walkers.begin(); it != Walkers.end();) {
			if (now - it->second.seenAt > 30.0) it = Walkers.erase(it);
			else ++it;
		}
	}

	inline double IdleSince = -1.0;

	inline void ParkAtlasTextures() {
		bool released = false;
		for (int i = 0; i < 2; i++) {
			if (FluidTex[i])  { FluidTex[i]->Release();  FluidTex[i]  = nullptr; released = true; }
			if (GroundTex[i]) { GroundTex[i]->Release(); GroundTex[i] = nullptr; released = true; }
		}
		if (released) {
			Logger::Log("UNOFFICIAL BloodFluid: parked idle fluid/ground atlases (-192 MiB VRAM)");
		}
	}

	inline void ReleaseResources() {
		DxvkCompute::Drop(CapturePipe);
		DxvkCompute::Drop(SimPipe);
		DxvkCompute::Drop(ApplyPipe);
		DxvkCompute::Drop(JetsPipe);
		DxvkCompute::Drop(CaptureUbo);
		DxvkCompute::Drop(SimUbo);
		DxvkCompute::Drop(ApplyUbo);
		DxvkCompute::Drop(JetsUbo);
		for (int i = 0; i < 2; i++) {
			if (FluidTex[i]) { FluidTex[i]->Release(); FluidTex[i] = nullptr; }
			if (GroundTex[i]) { GroundTex[i]->Release(); GroundTex[i] = nullptr; }
		}
		if (DummyRt0Surf) { DummyRt0Surf->Release(); DummyRt0Surf = nullptr; }
		if (DummyRt0Tex) { DummyRt0Tex->Release(); DummyRt0Tex = nullptr; }
		if (JetsWorkSurf) { JetsWorkSurf->Release(); JetsWorkSurf = nullptr; }
		if (JetsWorkTex) { JetsWorkTex->Release(); JetsWorkTex = nullptr; }
		JetsWorkW = JetsWorkH = 0;
		CreatedDevice = nullptr;
		InitTried = false;
		IdleSince = -1.0;
	}

	inline bool EnsureJetsWorkSurface(IDirect3DDevice9* d, UINT w, UINT h) {
		if (!d || w == 0 || h == 0) return false;
		if (JetsWorkSurf && JetsWorkTex && JetsWorkW == w && JetsWorkH == h) return true;
		if (JetsWorkSurf) { JetsWorkSurf->Release(); JetsWorkSurf = nullptr; }
		if (JetsWorkTex) { JetsWorkTex->Release(); JetsWorkTex = nullptr; }
		JetsWorkW = JetsWorkH = 0;
		if (FAILED(d->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &JetsWorkTex, nullptr)) ||
			FAILED(JetsWorkTex->GetSurfaceLevel(0, &JetsWorkSurf))) {
			if (JetsWorkSurf) { JetsWorkSurf->Release(); JetsWorkSurf = nullptr; }
			if (JetsWorkTex) { JetsWorkTex->Release(); JetsWorkTex = nullptr; }
			return false;
		}
		JetsWorkW = w;
		JetsWorkH = h;
		return true;
	}

	inline bool EnsureResources(IDirect3DDevice9* d) {
		if (InitFailed) return false;
		if (CreatedDevice && CreatedDevice != d) {
			ReleaseResources();
			ResetSimulation();
			InitTried = false;
		}
		if (!DxvkCompute::PassesOnRect() || !DxvkCompute::Available()) return false;

		if (!CapturePipe) {
			if (InitTried) return false;
			InitTried = true;

			if (!DxvkCompute::HasSpirv("BloodCapture") || !DxvkCompute::HasSpirv("BloodSim") ||
				!DxvkCompute::HasSpirv("BloodApply") || !DxvkCompute::HasSpirv("BloodJets")) {
				InitFailed = true;
				Logger::Log("[WARNING] UNOFFICIAL BloodFluid: missing Compute\\Blood{Capture,Sim,Apply,Jets}.spv; disabled");
				return false;
			}

			static const NVR_EXT_BINDING_DESC kCapBindings[] = {
				{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE,  0, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_normals
				{ 1, 1, NVR_EXT_BIND_SAMPLED_IMAGE,  1, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_depth
				{ 1, 2, NVR_EXT_BIND_SAMPLED_IMAGE,  2, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_material
				{ 1, 3, NVR_EXT_BIND_SAMPLED_IMAGE,  3, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_albedo
				{ 1, 4, NVR_EXT_BIND_STORAGE_IMAGE,  4, NVR_EXT_VIEW_2D, TRUE,  0 }, // i_groundIn
				{ 1, 5, NVR_EXT_BIND_STORAGE_IMAGE,  5, NVR_EXT_VIEW_2D, TRUE,  0 }, // i_groundOut
				{ 1, 6, NVR_EXT_BIND_STORAGE_IMAGE,  6, NVR_EXT_VIEW_2D, TRUE,  0 }, // i_fluidOut
				{ 2, 0, NVR_EXT_BIND_UNIFORM_BUFFER, 0, NVR_EXT_VIEW_2D, FALSE, 0 }, // CaptureUBO
				{ 0, 0, NVR_EXT_BIND_SAMPLER,        0, NVR_EXT_VIEW_2D, FALSE, 0 }, // pointSampler
			};
			static const NVR_EXT_BINDING_DESC kSimBindings[] = {
				{ 1, 0, NVR_EXT_BIND_STORAGE_IMAGE,  0, NVR_EXT_VIEW_2D, TRUE,  0 }, // i_fluidIn
				{ 1, 1, NVR_EXT_BIND_STORAGE_IMAGE,  1, NVR_EXT_VIEW_2D, TRUE,  0 }, // i_fluidOut
				{ 1, 2, NVR_EXT_BIND_STORAGE_IMAGE,  2, NVR_EXT_VIEW_2D, TRUE,  0 }, // i_groundIn
				{ 1, 3, NVR_EXT_BIND_STORAGE_IMAGE,  3, NVR_EXT_VIEW_2D, TRUE,  0 }, // i_groundOut
				{ 2, 0, NVR_EXT_BIND_UNIFORM_BUFFER, 0, NVR_EXT_VIEW_2D, FALSE, 0 }, // SimUBO
			};
			static const NVR_EXT_BINDING_DESC kApplyBindings[] = {
				{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE,  0, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_normals
				{ 1, 1, NVR_EXT_BIND_SAMPLED_IMAGE,  1, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_depth
				{ 1, 2, NVR_EXT_BIND_SAMPLED_IMAGE,  2, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_fluidAtlas
				{ 1, 3, NVR_EXT_BIND_SAMPLED_IMAGE,  3, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_groundAtlas
				{ 1, 4, NVR_EXT_BIND_SAMPLED_IMAGE,  4, NVR_EXT_VIEW_3D, FALSE, 0 }, // t_noise
				{ 1, 5, NVR_EXT_BIND_STORAGE_IMAGE,  5, NVR_EXT_VIEW_2D, TRUE,  0 }, // i_scene
				{ 1, 6, NVR_EXT_BIND_STORAGE_IMAGE,  6, NVR_EXT_VIEW_2D, TRUE,  0 }, // i_albedo
				{ 1, 7, NVR_EXT_BIND_STORAGE_IMAGE,  7, NVR_EXT_VIEW_2D, TRUE,  0 }, // i_material
				{ 1, 8, NVR_EXT_BIND_SAMPLED_IMAGE,  8, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_spatterAtlas
				{ 1, 9, NVR_EXT_BIND_SAMPLED_IMAGE,  9, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_shadowAtlas (2026-12-09, pool sheen)
				{ 1, 10, NVR_EXT_BIND_STORAGE_IMAGE, 10, NVR_EXT_VIEW_2D, TRUE,  0 }, // i_payload (Tier 3 MaterialPayload sidecar)
				{ 2, 0, NVR_EXT_BIND_UNIFORM_BUFFER, 0, NVR_EXT_VIEW_2D, FALSE, 0 }, // ApplyUBO
				{ 0, 0, NVR_EXT_BIND_SAMPLER,        0, NVR_EXT_VIEW_2D, FALSE, 0 }, // pointSampler
				{ 0, 0, NVR_EXT_BIND_SAMPLER,        1, NVR_EXT_VIEW_2D, FALSE, 4 }, // linearSampler
				{ 0, 0, NVR_EXT_BIND_SAMPLER,        2, NVR_EXT_VIEW_2D, FALSE, 8 }, // noiseSampler
			};
			static const NVR_EXT_BINDING_DESC kJetsBindings[] = {
				{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE,  0, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_normals
				{ 1, 1, NVR_EXT_BIND_SAMPLED_IMAGE,  1, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_depth
				{ 1, 2, NVR_EXT_BIND_SAMPLED_IMAGE,  2, NVR_EXT_VIEW_3D, FALSE, 0 }, // t_noise
				{ 1, 3, NVR_EXT_BIND_STORAGE_IMAGE,  3, NVR_EXT_VIEW_2D, TRUE,  0 }, // i_scene
				{ 1, 4, NVR_EXT_BIND_SAMPLED_IMAGE,  4, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_spatterAtlas
				{ 1, 5, NVR_EXT_BIND_SAMPLED_IMAGE,  5, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_shadowAtlas
				{ 1, 6, NVR_EXT_BIND_SAMPLED_IMAGE,  6, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_avgLuma
				{ 2, 0, NVR_EXT_BIND_UNIFORM_BUFFER, 0, NVR_EXT_VIEW_2D, FALSE, 0 }, // JetsUBO
				{ 0, 0, NVR_EXT_BIND_SAMPLER,        0, NVR_EXT_VIEW_2D, FALSE, 0 }, // pointSampler
				{ 0, 0, NVR_EXT_BIND_SAMPLER,        1, NVR_EXT_VIEW_2D, FALSE, 4 }, // noiseSampler
				{ 0, 0, NVR_EXT_BIND_SAMPLER,        2, NVR_EXT_VIEW_2D, FALSE, 8 }, // linearSampler
			};

			CapturePipe = DxvkCompute::CreatePipeline("BloodCapture", kCapBindings, _countof(kCapBindings), sizeof(CapturePush), true);
			SimPipe     = DxvkCompute::CreatePipeline("BloodSim",     kSimBindings, _countof(kSimBindings), 0, false);
			ApplyPipe   = DxvkCompute::CreatePipeline("BloodApply",   kApplyBindings, _countof(kApplyBindings), sizeof(ApplyPush), true);
			JetsPipe    = DxvkCompute::CreatePipeline("BloodJets",    kJetsBindings, _countof(kJetsBindings), sizeof(JetsPush), true);

			CaptureUbo = DxvkCompute::CreateBuffer(sizeof(CaptureConstants), NVR_EXT_BUFFER_UNIFORM | NVR_EXT_BUFFER_TRANSFER_DST, "BloodCapture UBO");
			SimUbo     = DxvkCompute::CreateBuffer(sizeof(SimConstants),     NVR_EXT_BUFFER_UNIFORM | NVR_EXT_BUFFER_TRANSFER_DST, "BloodSim UBO");
			ApplyUbo   = DxvkCompute::CreateBuffer(sizeof(ApplyConstants),   NVR_EXT_BUFFER_UNIFORM | NVR_EXT_BUFFER_TRANSFER_DST, "BloodApply UBO");
			JetsUbo    = DxvkCompute::CreateBuffer(sizeof(JetsConstants),    NVR_EXT_BUFFER_UNIFORM | NVR_EXT_BUFFER_TRANSFER_DST, "BloodJets UBO");

			bool texOk = true;
			if (FAILED(d->CreateTexture(1, 1, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &DummyRt0Tex, nullptr)) ||
				FAILED(DummyRt0Tex->GetSurfaceLevel(0, &DummyRt0Surf))) {
				texOk = false;
			}

			if (!CapturePipe || !SimPipe || !ApplyPipe || !JetsPipe ||
				!CaptureUbo || !SimUbo || !ApplyUbo || !JetsUbo || !texOk) {
				ReleaseResources();
				InitFailed = true;
				Logger::Log("[WARNING] UNOFFICIAL BloodFluid: Vulkan compute resources could not be allocated; disabled");
				return false;
			}
			CreatedDevice = d;
			Logger::Log("UNOFFICIAL BloodFluid: FP32 fluid sim + FP16 ground atlas + deferred G-buffer + post-lighting Brutal Doom jets/bursts/lens ready");
		}
		// P5-10: Allocate FluidTex (RGBA32F) + GroundTex (RGBA16F, -64 MiB) lazily & allow re-allocation after idle parking.
		if (!FluidTex[0] || !GroundTex[0]) {
			bool atlasOk = true;
			for (int i = 0; i < 2; i++) {
				if ((!FluidTex[i] && FAILED(d->CreateTexture(kAtlasDim, kAtlasDim, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A32B32G32R32F, D3DPOOL_DEFAULT, &FluidTex[i], nullptr))) ||
					(!GroundTex[i] && FAILED(d->CreateTexture(kAtlasDim, kAtlasDim, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &GroundTex[i], nullptr)))) {
					atlasOk = false;
					break;
				}
			}
			if (!atlasOk) {
				ParkAtlasTextures();
				return false;
			}
		}
		IdleSince = -1.0;
		return true;
	}

	inline float ReadSgtmMultiplier() {
		float sgtm = 1.0f;
		__try {
			const float rawSgtm = *(const float*)0x11AC3A0;
			if (_finite(rawSgtm) && rawSgtm >= 0.0f && rawSgtm <= 10.0f) sgtm = rawSgtm;
			else if (_finite(rawSgtm)) sgtm = rawSgtm < 0.0f ? 0.0f : 10.0f;
		} __except (EXCEPTION_EXECUTE_HANDLER) {}
		return sgtm;
	}

	inline void SyncHideVanillaDecals() {
		HideVanillaDecalsActive = TheSettingManager &&
			!TheSettingManager->GameLoading &&
			TheSettingManager->GetSettingI("Shaders.BloodFluid.Status", "Enabled") != 0 &&
			TheSettingManager->GetSettingI("Shaders.BloodFluid.Main", "HideVanillaDecals") != 0;
	}

	inline const NiSourceTexture* ReadPassDecalTexture(void* pass, bool inDecalGroup) {
		__try {
			NiGeometry* geo = *(NiGeometry**)pass;
			if (!geo) return nullptr;
			BSShaderProperty* prop = (BSShaderProperty*)geo->GetProperty(NiProperty::PropertyType::kType_Shade);
			if (!prop) return nullptr;
			const UInt32 flags = prop->ulFlags[0];
			if (flags & 0x2u) return nullptr; // preserve skinned character wound decals
			if (flags & BSShaderProperty::Landscape) return nullptr;
			if (!inDecalGroup && (flags & ((1u << BSSP_DECAL) | (1u << BSSP_DYNAMIC_DECAL))) == 0) return nullptr;
			const UInt32 vtable = *(UInt32*)prop;
			if (vtable != 0x10AE0D0u && vtable != 0x10B9910u) return nullptr;
			BSShaderPPLightingProperty* lighting = (BSShaderPPLightingProperty*)prop;
			const NiSourceTexture* diffuse = lighting->ppTextures[0] ? lighting->ppTextures[0][0] : nullptr;
			if (!diffuse || !diffuse->ddsPath1 || !diffuse->ddsPath1[0]) return nullptr;
			return diffuse;
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			return nullptr;
		}
	}

	inline bool IsBloodDecalPathSafe(const NiSourceTexture* diffuse) {
		__try {
			const char* raw = diffuse->ddsPath1;
			if (!raw || !raw[0]) return false;
			char path[260] = {};
			int i = 0;
			for (; i < (int)sizeof(path) - 1 && raw[i]; i++) path[i] = (char)tolower((unsigned char)raw[i]);
			path[i] = 0;
			const bool isBlood = (strstr(path, "blood") != nullptr || strstr(path, "impactdecalflesh") != nullptr) &&
				strstr(path, "spark") == nullptr && strstr(path, "oil") == nullptr && strstr(path, "scorch") == nullptr;
			return isBlood;
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			return false;
		}
	}

	// UNOFFICIAL 2026-12-09 (decal colour, DIAGNOSIS.md section 6): ONE line per session, for the first blood decal pass the game draws in
	// its decal groups: the blend states (alpha blend vs multiply settles BloodApply's blend form), read just before and just after the
	// draw (in case the pass puts its states back), the drawn geometry's first vertex colour and alpha-property flags, and the raw tint
	// (e+0x134) of the first live blood decal in the game's decal lists. Render.cpp puts a DecalDrawProbe around the pass; once the line is
	// logged (or with HideVanillaDecals on, when those passes are never drawn) it costs one bool test per pass.
	inline bool DecalDrawLogged = false;

	// ALPHABLENDENABLE, SRCBLEND, DESTBLEND, BLENDOP: the device's, or the game's cached value (+1000) where the device would not say
	inline void ReadBlendStates(UInt32 out[4]) {
		static const D3DRENDERSTATETYPE kStates[4] = { D3DRS_ALPHABLENDENABLE, D3DRS_SRCBLEND, D3DRS_DESTBLEND, D3DRS_BLENDOP };
		IDirect3DDevice9* dev = TheRenderManager ? TheRenderManager->device : nullptr;
		NiDX9RenderState* rs = TheRenderManager ? TheRenderManager->renderState : nullptr;
		for (int i = 0; i < 4; i++) {
			DWORD v = 0;
			if (dev && SUCCEEDED(dev->GetRenderState(kStates[i], &v))) out[i] = (UInt32)v;
			else out[i] = rs ? 1000u + rs->GetRenderState(kStates[i]) : 9999u;
		}
	}

	inline void ReadDecalDrawExtras(void* pass, float vtxCol[4], UInt32& alphaFlags, float tint[3], UInt32 tintRaw[3], char* decalPath, int pathLen, int& bloodDecals) {
		__try {
			NiGeometry* geo = *(NiGeometry**)pass;
			if (geo) {
				if (geo->geomData && geo->geomData->m_pkColor) memcpy(vtxCol, geo->geomData->m_pkColor, 16);
				if (NiAlphaProperty* ap = (NiAlphaProperty*)geo->GetProperty(NiProperty::PropertyType::kType_Alpha)) alphaFlags = ap->flags;
			}
		} __except (EXCEPTION_EXECUTE_HANDLER) {}
		struct DecalListNode { void* Item; DecalListNode* Next; };
		const UInt32 lists[2] = { 0x11E0E80u + 0x58u, 0x11D6A30u };	// as ReadBloodDecals
		for (int li = 0; li < 2; li++) {
			__try {
				DecalListNode* node = (DecalListNode*)lists[li];
				for (int guard = 0; node && guard < 16384; node = node->Next, guard++) {
					UInt8* e = (UInt8*)node->Item;
					if (!e || *(UInt32*)e != 0x1069DDCu) continue; // BSTempEffectSimpleDecal vtbl
					void* texSet = *(void**)(e + 0x30);
					const char* raw = texSet ? *(const char**)((UInt8*)texSet + 0x3C) : nullptr;
					if (!raw || !(ContainsLowerSubstr(raw, "blood") || ContainsLowerSubstr(raw, "impactdecalflesh"))) continue;
					if (bloodDecals++ == 0) {
						memcpy(tint, e + 0x134, 12);
						memcpy(tintRaw, e + 0x134, 12);
						strncpy_s(decalPath, pathLen, raw, _TRUNCATE);
					}
				}
			} __except (EXCEPTION_EXECUTE_HANDLER) {}
		}
	}

	inline void LogFirstBloodDecalDraw(void* pass, const NiSourceTexture* diffuse, const UInt32 before[4]) {
		DecalDrawLogged = true;
		UInt32 after[4] = {};
		ReadBlendStates(after);
		float vtxCol[4] = { -1.0f, -1.0f, -1.0f, -1.0f };
		UInt32 alphaFlags = 0xFFFFFFFFu;
		float tint[3] = { -1.0f, -1.0f, -1.0f };
		UInt32 tintRaw[3] = {};
		char decalPath[96] = "none";
		int bloodDecals = 0;
		ReadDecalDrawExtras(pass, vtxCol, alphaFlags, tint, tintRaw, decalPath, (int)sizeof(decalPath), bloodDecals);
		Logger::Log("UNOFFICIAL BloodFluid: first blood decal draw: after it ALPHABLENDENABLE %u SRCBLEND %u DESTBLEND %u BLENDOP %u, before it %u %u %u %u (SRC 5 DEST 6 = alpha blend; SRC 9 DESTCOLOR or DEST 3 SRCCOLOR = multiply; BLENDOP 1 = add; +1000 = game cache); tint e+0x134 of the first of %d live blood decals (%.4f %.4f %.4f) raw %08X %08X %08X; vertex colour 0 (%.3f %.3f %.3f %.3f) (-1 = none); NiAlphaProperty flags %04X; pass texture %s; decal texture %s",
			after[0], after[1], after[2], after[3], before[0], before[1], before[2], before[3],
			bloodDecals, tint[0], tint[1], tint[2], tintRaw[0], tintRaw[1], tintRaw[2],
			vtxCol[0], vtxCol[1], vtxCol[2], vtxCol[3], alphaFlags, diffuse->ddsPath1, decalPath);
	}

	// Put around the game's draw of one pass (Render.cpp): finds the first blood decal pass of the session, logs it after the draw.
	struct DecalDrawProbe {
		void* pass = nullptr;
		const NiSourceTexture* diffuse = nullptr;
		UInt32 before[4] = {};
		DecalDrawProbe(void* p, bool inDecalGroup) {
			if (DecalDrawLogged || !inDecalGroup || HideVanillaDecalsActive || !p || !TheRenderManager) return;
			const NiSourceTexture* d = ReadPassDecalTexture(p, true);
			if (!d || !IsBloodDecalPathSafe(d)) return;
			pass = p;
			diffuse = d;
			ReadBlendStates(before);
		}
		~DecalDrawProbe() { if (pass && !DecalDrawLogged) LogFirstBloodDecalDraw(pass, diffuse, before); }
		DecalDrawProbe(const DecalDrawProbe&) = delete;
		DecalDrawProbe& operator=(const DecalDrawProbe&) = delete;
	};

	inline bool ShouldHideVanillaDecal(void* pass, bool inDecalGroup) {
		if (!HideVanillaDecalsActive || !pass) return false;
		const NiSourceTexture* diffuse = ReadPassDecalTexture(pass, inDecalGroup);
		if (!diffuse) return false;
		static std::unordered_map<const NiSourceTexture*, std::pair<UInt32, bool>> cache;
		const UInt32 frame = TheFrameRateManager ? TheFrameRateManager->FrameNumber : 0u;
		auto it = cache.find(diffuse);
		if (it != cache.end() && it->second.first == frame) return it->second.second;
		const bool hide = IsBloodDecalPathSafe(diffuse);
		if (cache.size() >= 2048) cache.clear();
		cache[diffuse] = { frame, hide };
		return hide;
	}

	inline void Apply(IDirect3DDevice9* d) {
		PendingJets.valid = false;
		PendingJets.worldDone = false;
		if (PendingReset.exchange(false, std::memory_order_acq_rel)) {
			ResetSimulation();
			SimClock = 0.0;
			LastRealClock = -1.0;
			HasSpaceKey = false;
			HasLastCam = false;
		}
		if (!TheSettingManager || TheSettingManager->GameLoading) {
			ResetSimulation();
			HasSpaceKey = false;
			HasLastCam = false;
			return;
		}
		if (!d || !DeferredRenderer::Live || !CapturedNormals::V2Compiled || !CapturedNormals::Drawn) return;
		if (!CapturedNormals::AlbedoTexture || !CapturedNormals::AlbedoSurface ||
			!CapturedNormals::MaterialTexture || !CapturedNormals::MaterialSurface || !CapturedNormals::Texture) return;
		if (!TheShaderManager || !TheRenderManager) return;
		const bool bloodEnabled = TheSettingManager->GetSettingI("Shaders.BloodFluid.Status", "Enabled") != 0;
		const float strength = bloodEnabled ? (std::max)(0.0f, TheSettingManager->GetSettingF("Shaders.BloodFluid.Main", "Strength")) : 1.0f;
		const int debugView = bloodEnabled ? TheSettingManager->GetSettingI("Shaders.BloodFluid.Main", "DebugView") : 0;

		// Check whether Puddle footstep microsplashes / ripples / audio are active this frame
		PuddleStepContext puddleCtx = {};
		{
			const auto& gsCheck = TheShaderManager->GameState;
			if (gsCheck.isExterior && !gsCheck.isUnderwater &&
				TheSettingManager->GetSettingI("Shaders.Puddles.Status", "Enabled") != 0) {
				auto pDataIt = TheShaderManager->FindConstant("TESR_PuddleData");
				auto pLookIt = TheShaderManager->FindConstant("TESR_PuddleLook");
				if (pDataIt != TheShaderManager->ConstantsTable.end() && pDataIt->second &&
					pDataIt->second->x > 0.001f && pDataIt->second->w > 0.5f) {
					SettingManager::Configuration::ConfigNode nVis, nAud, nStr;
					const bool visOn = !TheSettingManager->Config.FillNode(&nVis, "Shaders.Puddles.Main", "FootSplashes") || nVis.BoolValue;
					const bool audOn = !TheSettingManager->Config.FillNode(&nAud, "Shaders.Puddles.Main", "FootSplashAudio") || nAud.BoolValue;
					const float strVal = TheSettingManager->Config.FillNode(&nStr, "Shaders.Puddles.Main", "FootSplashStrength")
						? std::clamp(nStr.FloatValue, 0.0f, 2.5f) : 1.0f;
					if (visOn || audOn) {
						puddleCtx.active = true;
						puddleCtx.visuals = visOn && strVal > 0.01f;
						puddleCtx.audio = audOn;
						puddleCtx.strength = strVal;
						puddleCtx.level = pDataIt->second->x;
						puddleCtx.coverage = pDataIt->second->y;
						puddleCtx.invSize = pDataIt->second->z;
						puddleCtx.quality = pDataIt->second->w;
						puddleCtx.edgeSoftness = (pLookIt != TheShaderManager->ConstantsTable.end() && pLookIt->second)
							? pLookIt->second->z : 0.1f;
					}
				}
			}
		}

		if (!bloodEnabled && !puddleCtx.active) return;
		if (bloodEnabled && strength <= 1.0e-4f && debugView == 0 && !puddleCtx.active) return;

		const double realNow = TheFrameRateManager ? TheFrameRateManager->Time : 0.0;
		double realDelta = 0.0;
		if (LastRealClock >= 0.0) {
			realDelta = realNow - LastRealClock;
			if (realDelta < -0.5) {
				ResetSimulation();
				SimClock = 0.0;
				realDelta = 0.0;
			}
		}
		LastRealClock = realNow;

		bool paused = TESMain::IsMenuBackgroundReady();
		if (!paused && InterfaceManager && InterfaceManager->currentMode == 2) {
			if (InterfaceManager->IsOpen(Menu::kMenuType_Console) || InterfaceManager->IsPipBoyOpen()) {
				paused = true;
			} else if (TheGameMenuManager && TheGameMenuManager->IsLiveMenu) {
				const UInt32 topMenu = InterfaceManager->menuStack[0];
				paused = (topMenu == 0) || (TheGameMenuManager->IsLiveMenu(topMenu, false, false) != GameMenuManager::MENU_LIVE);
			} else {
				paused = true;
			}
		}

		const float sgtm = ReadSgtmMultiplier();
		if (sgtm <= 1e-4f) paused = true;

		float gameHour = -1.0f, gameDays = -1.0f, timeScale = 30.0f;
		if (TimeGlobals* tg = TimeGlobals::Get()) {
			if (tg->GameHour) gameHour = tg->GameHour->data;
			if (tg->GameDaysPassed) gameDays = tg->GameDaysPassed->data;
			if (tg->TimeScale) timeScale = tg->TimeScale->data;
		}

		if (gameDays >= 0.0f && LastGameDays >= 0.0) {
			const double dDays = (double)gameDays - LastGameDays;
			if (dDays < -0.0005) {
				ResetSimulation();
				SimClock = 0.0;
			} else if (dDays > 0.01) {
				// Wait / Sleep / Fast-Travel time jump: clear airborne transients and settle pools cleanly
				ClearTransientFx();
				SimClock += std::clamp((dDays * 86400.0) / (std::max)((double)timeScale, 1.0), 0.0, 600.0);
			}
		}
		if (gameDays >= 0.0f) LastGameDays = (double)gameDays;

		if (gameHour >= 0.0f && timeScale > 0.1f) {
			if (ClockCheckGameHour < 0.0f) {
				ClockCheckGameHour = gameHour;
				ClockCheckGameDays = (double)gameDays;
				ClockCheckRealAccum = 0.0;
				GameClockFrozen = false;
			} else {
				const bool hourMoved = fabsf(gameHour - ClockCheckGameHour) > 1e-7f ||
					(gameDays >= 0.0f && fabs((double)gameDays - ClockCheckGameDays) > 1e-7);
				if (hourMoved) {
					ClockCheckGameHour = gameHour;
					ClockCheckGameDays = (double)gameDays;
					ClockCheckRealAccum = 0.0;
					GameClockFrozen = false;
				} else if (realDelta > 0.0 && realDelta <= 0.5) {
					ClockCheckRealAccum += realDelta;
					if (ClockCheckRealAccum >= 0.12) GameClockFrozen = true;
				}
			}
			if (GameClockFrozen) paused = true;
		} else {
			GameClockFrozen = false;
			ClockCheckRealAccum = 0.0;
		}

		float dt = 0.0f;
		if (!paused && realDelta > 0.0 && realDelta <= 0.5) {
			dt = (float)std::clamp(realDelta * (double)sgtm, 0.0, 0.25);
			SimClock += (double)dt;
		}
		const double now = SimClock;

		const D3DXVECTOR4& camPosVec = TheRenderManager->CameraPosition;
		const float camPos[3] = {
			_finite(camPosVec.x) ? camPosVec.x : 0.0f,
			_finite(camPosVec.y) ? camPosVec.y : 0.0f,
			_finite(camPosVec.z) ? camPosVec.z : 0.0f
		};
		const float* camFwd = (DeferredDepth::Ready() && _finite(DeferredDepth::Frame[2].x)) ? &DeferredDepth::Frame[2].x : nullptr;
		const auto& gs = TheShaderManager->GameState;
		const float maxDist = std::clamp(TheSettingManager->GetSettingF("Shaders.BloodFluid.Main", "Distance"), 300.0f, 6000.0f);

		// Keep PuddleMap's zero-stall 64x64 player-centered CPU puddle cache & ripple clock synchronized
		PuddleMap::RippleClock = now;
		if (puddleCtx.active) {
			float cacheX = camPos[0], cacheY = camPos[1];
			float pPosTmp[3] = {}, pYawTmp = 0.0f, pScaleTmp = 1.0f;
			int pStyleTmp = 0;
			if (ReadPlayerPos(pPosTmp, pYawTmp, pStyleTmp, pScaleTmp, now)) {
				cacheX = pPosTmp[0]; cacheY = pPosTmp[1];
			}
			PuddleMap::UpdateCpuCache(d, cacheX, cacheY);
		}

		std::vector<int> activeSlots;
		std::vector<GpuEmitter> emitters;
		std::vector<GpuWake> wakes;
		std::vector<GpuSplat> splats;
		std::vector<GpuFootprint> footprints;
		bool bMovie = false;
		float poolVol = 1.0f;
		UpdateSimulation(now, dt, camPos, camFwd, gs.isExterior, maxDist, bloodEnabled, puddleCtx,
			activeSlots, emitters, wakes,
			PendingJets.geysers, PendingJets.geyserColors, PendingJets.bursts, PendingJets.microSplashes,
			splats, footprints, PendingJets.lensDrops,
			PendingJets.gibChunks, bMovie, poolVol);

		// Zero GPU cost when nothing is active anywhere; P5-10: park idle atlases after 30s of inactivity.
		if (activeSlots.empty() && splats.empty() && footprints.empty() &&
			BloodBlobs.empty() &&
			PendingJets.geysers.empty() && PendingJets.bursts.empty() && PendingJets.microSplashes.empty() &&
			PendingJets.lensDrops.empty() && PendingJets.gibChunks.empty()) {
			if (FluidTex[0] || GroundTex[0]) {
				if (IdleSince < 0.0) IdleSince = now;
				else if (now - IdleSince > 30.0) {
					ParkAtlasTextures();
					IdleSince = -1.0;
				}
			}
			return;
		}
		IdleSince = -1.0;

		if (!EnsureResources(d)) return;

		IDirect3DBaseTexture9* noiseVol = TheTextureManager
			? TheTextureManager->GetFileTexture("Data\\Textures\\Effects\\NoiseVolume.dds", TextureRecord::TextureRecordType::VolumeBuffer)
			: nullptr;
		if (!noiseVol) return;

		IDirect3DSurface9* target = nullptr;
		if (FAILED(d->GetRenderTarget(0, &target)) || !target) return;
		D3DSURFACE_DESC t = {}, aDesc = {}, mDesc = {};
		if (FAILED(target->GetDesc(&t)) || FAILED(CapturedNormals::AlbedoSurface->GetDesc(&aDesc)) ||
			FAILED(CapturedNormals::MaterialSurface->GetDesc(&mDesc)) ||
			t.Format != D3DFMT_A16B16G16R16F || aDesc.Format != D3DFMT_A16B16G16R16F || mDesc.Format != D3DFMT_A16B16G16R16F) {
			target->Release();
			return;
		}

		const bool linearDepth = DeferredDepth::EnsureLinear(d);
		const bool rawDepth = !linearDepth && DeferredDepth::Ready() && DeferredDepth::Texture != nullptr;
		if (!DeferredDepth::Ready() && !linearDepth) DeferredDepth::FillFrame(d);

		IDirect3DTexture9* depthTex = nullptr;
		float depthMode = 0.0f;
		D3DXVECTOR4 camFrame[6] = {};
		memcpy(camFrame, DeferredDepth::Frame, sizeof(camFrame));
		if (linearDepth && DeferredDepth::LinearTexture) {
			depthTex = DeferredDepth::LinearTexture;
			depthMode = 1.0f;
		} else if (rawDepth) {
			depthTex = DeferredDepth::Texture;
			depthMode = 2.0f;
		}
		if (camFrame[5].z <= 0.0f || camFrame[5].w <= 0.0f) {
			camFrame[5].z = 1.0f / (float)t.Width;
			camFrame[5].w = 1.0f / (float)t.Height;
		}

		D3DVIEWPORT9 savedVp = {}; d->GetViewport(&savedVp);
		D3DVIEWPORT9 vp = {}; RenderRect::ResolveSceneViewport(d, false, false, vp);
		if (vp.Width > 0 && vp.Height > 0) {
			camFrame[3] = D3DXVECTOR4(1.0f / (float)vp.Width, 1.0f / (float)vp.Height, (float)vp.X, (float)vp.Y);
		}
		RECT box = {
			(std::max)(0L, (LONG)vp.X),
			(std::max)(0L, (LONG)vp.Y),
			(std::min)((LONG)t.Width, (LONG)(vp.X + vp.Width)),
			(std::min)((LONG)t.Height, (LONG)(vp.Y + vp.Height))
		};
		if (box.right <= box.left || box.bottom <= box.top) { target->Release(); return; }

		IDirect3DBaseTexture9* depthBind = depthTex ? static_cast<IDirect3DBaseTexture9*>(depthTex) : static_cast<IDirect3DBaseTexture9*>(CapturedNormals::Texture);

		// Cache lighting & frame info for pre/post-tonemap ApplyJets()
		PendingJets.isExterior = gs.isExterior;
		PendingJets.bMovie = bMovie;
		PendingJets.strength = strength;
		PendingJets.maxDist = maxDist;
		PendingJets.depthMode = depthMode;
		PendingJets.timeSec = (float)fmod(now, 10000.0);
		memcpy(PendingJets.camPos, camPos, sizeof(camPos));
		PendingJets.box = box;
		PendingJets.texW = t.Width;
		PendingJets.texH = t.Height;
		memcpy(PendingJets.camFrame, camFrame, sizeof(camFrame));
		PendingJets.depthBind = depthBind;
		memset(PendingJets.sunDir, 0, sizeof(PendingJets.sunDir));
		memset(PendingJets.sunColor, 0, sizeof(PendingJets.sunColor));
		memset(PendingJets.ambient, 0, sizeof(PendingJets.ambient));
		memset(PendingJets.skySH, 0, sizeof(PendingJets.skySH));
		memset(PendingJets.shadowNear, 0, sizeof(PendingJets.shadowNear));
		memset(PendingJets.shadowMiddle, 0, sizeof(PendingJets.shadowMiddle));
		memset(PendingJets.shadowNearCenter, 0, sizeof(PendingJets.shadowNearCenter));
		memset(PendingJets.shadowMiddleCenter, 0, sizeof(PendingJets.shadowMiddleCenter));
		memset(PendingJets.shadowInfo, 0, sizeof(PendingJets.shadowInfo));
		memset(PendingJets.exposureInfo, 0, sizeof(PendingJets.exposureInfo));
		PendingJets.lampCount = 0;
		memset(PendingJets.lampPosRad, 0, sizeof(PendingJets.lampPosRad));
		memset(PendingJets.lampCol, 0, sizeof(PendingJets.lampCol));
		PendingJets.shadowAtlasTex = nullptr;
		PendingJets.avgLumaTex = nullptr;
		auto copyConst = [](void* dst, const char* name, size_t bytes) {
			auto f = TheShaderManager->FindConstant(name);
			if (f != TheShaderManager->ConstantsTable.end() && f->second) memcpy(dst, f->second, bytes);
		};
		const float pbrGamma = LinearScene::Gamma > 1.0f ? LinearScene::Gamma : 2.2f;
		float pbrData[4] = {};
		copyConst(pbrData, "TESR_PBRData", sizeof(pbrData));
		const float pbrSunScale = (pbrData[2] > 0.01f)
			? std::clamp((LinearScene::Linear || pbrGamma > 1.0f) ? powf(pbrData[2], pbrGamma) : pbrData[2], 0.25f, 6.0f)
			: 1.0f;
		if (gs.isExterior) {
			const D3DXVECTOR4& sd = TheShaderManager->ShaderConst.SunDir;
			PendingJets.sunDir[0] = sd.x; PendingJets.sunDir[1] = sd.y; PendingJets.sunDir[2] = sd.z; PendingJets.sunDir[3] = 1.0f;
			const D3DXVECTOR4& sc = TheShaderManager->ShaderConst.sunColor;
			D3DXVECTOR3 sunLin = RtLightUnits::DecodeColor(sc.x, sc.y, sc.z, RtLightUnits::LightScale());
			if (pbrData[2] > 0.01f) {
				const float extScale = (std::max)(pbrSunScale, 0.5f);
				sunLin.x *= extScale;
				sunLin.y *= extScale;
				sunLin.z *= extScale;
			}
			PendingJets.sunColor[0] = sunLin.x; PendingJets.sunColor[1] = sunLin.y; PendingJets.sunColor[2] = sunLin.z;

			const D3DXVECTOR4& sa = TheShaderManager->ShaderConst.sunAmbient;
			const D3DXVECTOR3 flat = RtLightUnits::DecodeColor(sa.x, sa.y, sa.z, RtLightUnits::AmbientScale());
			PendingJets.ambient[0] = flat.x; PendingJets.ambient[1] = flat.y; PendingJets.ambient[2] = flat.z; PendingJets.ambient[3] = RtLightUnits::SkyScale();
			copyConst(PendingJets.skySH, "TESR_SkyIrradianceObjects", sizeof(PendingJets.skySH));

			copyConst(PendingJets.shadowNear, "TESR_ShadowCameraToLightTransformNear", sizeof(PendingJets.shadowNear));
			copyConst(PendingJets.shadowMiddle, "TESR_ShadowCameraToLightTransformMiddle", sizeof(PendingJets.shadowMiddle));
			copyConst(PendingJets.shadowNearCenter, "TESR_ShadowNearCenter", sizeof(PendingJets.shadowNearCenter));
			copyConst(PendingJets.shadowMiddleCenter, "TESR_ShadowMiddleCenter", sizeof(PendingJets.shadowMiddleCenter));
			float shadowFmt[4] = {}, shadowFade[4] = {}, shadowBlur[4] = {};
			copyConst(shadowFmt, "TESR_ShadowFormatData", sizeof(shadowFmt));
			copyConst(shadowFade, "TESR_ShadowFade", sizeof(shadowFade));
			copyConst(shadowBlur, "TESR_ShadowBlur", sizeof(shadowBlur));
			auto texIt = TheTextureManager->TextureNames.find("TESR_ShadowAtlas");
			PendingJets.shadowAtlasTex = (texIt != TheTextureManager->TextureNames.end() && texIt->second) ? *texIt->second : nullptr;
			PendingJets.shadowInfo[0] = shadowBlur[0] > 1.0e-6f ? shadowBlur[0] : (1.0f / 4096.0f);
			PendingJets.shadowInfo[1] = shadowFade[0];
			PendingJets.shadowInfo[2] = (shadowFmt[2] != 0.0f && shadowFade[1] > 0.0f && shadowFmt[0] == 3.0f) ? 1.0f : 0.0f;
			PendingJets.shadowInfo[3] = (PendingJets.shadowAtlasTex != nullptr && PendingJets.shadowInfo[2] > 0.5f) ? 1.0f : 0.0f;
		} else {
			const D3DXVECTOR4& sa = TheShaderManager->ShaderConst.sunAmbient;
			const D3DXVECTOR3 flat = RtLightUnits::DecodeColor(sa.x, sa.y, sa.z, RtLightUnits::AmbientScale());
			PendingJets.ambient[0] = flat.x; PendingJets.ambient[1] = flat.y; PendingJets.ambient[2] = flat.z; PendingJets.ambient[3] = 0.0f;

			const D3DXVECTOR4& sd = TheShaderManager->ShaderConst.SunDir;
			const float sdLenSq = sd.x * sd.x + sd.y * sd.y + sd.z * sd.z;
			if (sdLenSq > 1.0e-5f) {
				PendingJets.sunDir[0] = sd.x; PendingJets.sunDir[1] = sd.y; PendingJets.sunDir[2] = sd.z; PendingJets.sunDir[3] = 1.0f;
			} else {
				PendingJets.sunDir[2] = 1.0f; PendingJets.sunDir[3] = 0.0f;
			}
			const D3DXVECTOR4& sc = TheShaderManager->ShaderConst.sunColor;
			D3DXVECTOR3 dirLin = RtLightUnits::DecodeColor(sc.x, sc.y, sc.z, RtLightUnits::LightScale());
			if (pbrData[2] > 0.01f) {
				const float intScale = std::clamp(pbrSunScale, 0.25f, 1.5f);
				dirLin.x *= intScale; dirLin.y *= intScale; dirLin.z *= intScale;
			}
			PendingJets.sunColor[0] = dirLin.x; PendingJets.sunColor[1] = dirLin.y; PendingJets.sunColor[2] = dirLin.z;
		}
		{
			const auto& lampSrc = !ManyLamps::ActiveLamps.empty() ? ManyLamps::ActiveLamps : ManyLamps::AllLamps;
			if (!lampSrc.empty()) {
				float focusPos[3] = { camPos[0], camPos[1], camPos[2] };
				if (!PendingJets.geysers.empty()) {
					float sx = 0.0f, sy = 0.0f, sz = 0.0f;
					for (const GpuGeyser& gg : PendingJets.geysers) { sx += gg.originAge[0]; sy += gg.originAge[1]; sz += gg.originAge[2]; }
					const float invN = 1.0f / (float)PendingJets.geysers.size();
					focusPos[0] = sx * invN; focusPos[1] = sy * invN; focusPos[2] = sz * invN;
				} else if (!PendingJets.bursts.empty() || !PendingJets.gibChunks.empty()) {
					float sx = 0.0f, sy = 0.0f, sz = 0.0f;
					size_t cnt = 0;
					for (const GpuBurst& gb : PendingJets.bursts) { sx += gb.originAge[0]; sy += gb.originAge[1]; sz += gb.originAge[2]; cnt++; }
					for (const GpuGibChunk& gc : PendingJets.gibChunks) { sx += gc.posRad[0]; sy += gc.posRad[1]; sz += gc.posRad[2]; cnt++; }
					if (cnt > 0) {
						const float invN = 1.0f / (float)cnt;
						focusPos[0] = sx * invN; focusPos[1] = sy * invN; focusPos[2] = sz * invN;
					}
				}
				float linScales[4] = {};
				copyConst(linScales, "TESR_LinearScales", sizeof(linScales));
				const float linScaleLight = linScales[0] > 0.01f ? linScales[0] : 1.0f;
				struct ScoredLamp { float score; const ManyLamps::ActiveLamp* lamp; };
				std::vector<ScoredLamp> scored;
				scored.reserve(lampSrc.size());
				for (const ManyLamps::ActiveLamp& L : lampSrc) {
					if (L.reach <= 1.0f) continue;
					const float lum = 0.2126f * L.colour[0] + 0.7152f * L.colour[1] + 0.0722f * L.colour[2];
					if (lum <= 1.0e-5f) continue;
					const float dx = L.pos[0] - focusPos[0];
					const float dy = L.pos[1] - focusPos[1];
					const float dz = L.pos[2] - focusPos[2];
					const float dist = sqrtf(dx * dx + dy * dy + dz * dz);
					const float att = (std::max)(0.0f, 1.0f - dist / (L.reach * 1.35f));
					const float score = (att * att + 0.02f / (1.0f + dist * 0.004f)) * lum;
					scored.push_back({ score, &L });
				}
				const int keepN = (std::min)((int)scored.size(), kMaxJetLamps);
				if (keepN > 0) {
					std::partial_sort(scored.begin(), scored.begin() + keepN, scored.end(),
						[](const ScoredLamp& a, const ScoredLamp& b) { return a.score > b.score; });
					for (int k = 0; k < keepN; k++) {
						const ManyLamps::ActiveLamp* L = scored[k].lamp;
						PendingJets.lampPosRad[k][0] = L->pos[0];
						PendingJets.lampPosRad[k][1] = L->pos[1];
						PendingJets.lampPosRad[k][2] = L->pos[2];
						PendingJets.lampPosRad[k][3] = L->reach;
						PendingJets.lampCol[k][0] = L->colour[0] * linScaleLight;
						PendingJets.lampCol[k][1] = L->colour[1] * linScaleLight;
						PendingJets.lampCol[k][2] = L->colour[2] * linScaleLight;
						PendingJets.lampCol[k][3] = 0.0f;
					}
					PendingJets.lampCount = keepN;
				}
			}
		}
		AvgLumaEffect* avgLuma = TheShaderManager->Effects.AvgLuma;
		ExposureEffect* expFx = TheShaderManager->Effects.Exposure;
		PendingJets.avgLumaTex = (avgLuma && avgLuma->Textures.AvgLumaTexture) ? avgLuma->Textures.AvgLumaTexture : nullptr;
		const bool expOn = expFx && expFx->Enabled && expFx->ShouldRender() &&
			!(TheSettingManager->SettingsMain.Main.SkipIdentityExposure && expFx->IsIdentity());
		if (expFx && expFx->Settings.Mode == 1) {
			float hdrData[4] = { 0.0f, 1.0f, 1.0f, 2.2f };
			copyConst(hdrData, "TESR_HDRData", sizeof(hdrData));
			const float tonemapExp = hdrData[1] > 0.01f ? hdrData[1] : 1.0f;
			PendingJets.exposureInfo[0] = -1.68f - log2f(tonemapExp);
			PendingJets.exposureInfo[1] = std::clamp(expFx->Constants.GT7.x, 0.0f, 1.0f);
			PendingJets.exposureInfo[2] = 1.0f;
			PendingJets.exposureInfo[3] = (expOn && PendingJets.avgLumaTex) ? 1.0f : 0.0f;
		} else {
			PendingJets.exposureInfo[0] = expFx ? expFx->Constants.Data.x : 0.25f;
			PendingJets.exposureInfo[1] = expFx ? expFx->Constants.Data.y : 0.0f;
			PendingJets.exposureInfo[2] = 0.0f;
			PendingJets.exposureInfo[3] = (expOn && PendingJets.avgLumaTex) ? 1.0f : 0.0f;
		}
		// Correct lens aspect ratios cleanly against actual viewport dimensions
		const float vpAspect = (box.bottom > box.top) ? ((float)(box.right - box.left) / (float)(box.bottom - box.top)) : 1.7777f;
		for (GpuLensDrop& gl : PendingJets.lensDrops) gl.uvRad[3] = vpAspect;
		PendingJets.worldDone = false;
		PendingJets.valid = true;

		// Skip Stages 1-3 cleanly if only post-lighting jets/bursts/lens drops are active
		if (activeSlots.empty() && splats.empty() && footprints.empty()) {
			target->Release();
			return;
		}

		ID3D9NvrExt* ext = DxvkCompute::Extension();
		ID3D9NvrExtSampler* pointSamp = DxvkCompute::PointClamp();
		ID3D9NvrExtSampler* linearSamp = DxvkCompute::LinearClamp();
		ID3D9NvrExtSampler* noiseSamp = DxvkCompute::MipSampler(false, NVR_EXT_ADDRESS_WRAP);
		if (!noiseSamp) noiseSamp = DxvkCompute::LinearWrap();
		if (!ext || !pointSamp || !linearSamp || !noiseSamp) { target->Release(); return; }

		const int activeCount = (int)(std::min)((size_t)kMaxGpuPatches, activeSlots.size());

		CaptureConstants capCb = {};
		capCb.viewport[0] = (int)box.left; capCb.viewport[1] = (int)box.top;
		capCb.viewport[2] = (int)(box.right - box.left); capCb.viewport[3] = (int)(box.bottom - box.top);
		capCb.counts[0] = activeCount;
		capCb.counts[1] = (int)PendingJets.geysers.size();
		capCb.counts[2] = bMovie ? 1 : 0;
		memcpy(capCb.cam, camFrame, sizeof(capCb.cam));
		capCb.world[0] = camPos[0]; capCb.world[1] = camPos[1]; capCb.world[2] = camPos[2]; capCb.world[3] = depthMode;
		capCb.simDt[0] = dt;
		capCb.simDt[1] = poolVol;
		if (!PendingJets.geysers.empty()) {
			memcpy(capCb.geysers, PendingJets.geysers.data(), PendingJets.geysers.size() * sizeof(GpuGeyser));
			const size_t gcCount = (std::min)(PendingJets.geyserColors.size(), (size_t)kMaxGeysers);
			for (size_t i = 0; i < gcCount; i++) memcpy(capCb.geyserColor[i], PendingJets.geyserColors[i].data(), 16);
		}

		GpuPatchInfo simPatches[kMaxGpuPatches] = {};
		float activeColors[kMaxGpuPatches][4] = {};
		int simCount = 0;
		bool anyNeedsClear = false;
		const bool rewetPass = (RewetGpuFrames > 0);
		for (int i = 0; i < activeCount; i++) {
			const int slot = activeSlots[i];
			PatchSlot& p = Patches[slot];
			const float cx = p.ox + 0.5f * kTileSize * kTexelSize;
			const float cy = p.oy + 0.5f * kTileSize * kTexelSize;
			bool needsSim = rewetPass || p.needsClear || (now - p.lastEmitAt) < 22.0;
			if (p.needsClear) anyNeedsClear = true;
			if (!needsSim) {
				for (const GpuEmitter& ge : emitters) {
					if ((int)(ge.velRate[3] + 0.5f) == slot) { needsSim = true; break; }
				}
			}
			if (!needsSim) {
				for (const GpuWake& gw : wakes) {
					if ((int)(gw.velStr[3] + 0.5f) == slot) { needsSim = true; break; }
				}
			}
			if (!needsSim) {
				for (const GpuGeyser& gg : PendingJets.geysers) {
					const float dx = gg.originAge[0] - cx, dy = gg.originAge[1] - cy;
					if ((dx * dx + dy * dy) < 320.0f * 320.0f) { needsSim = true; break; }
				}
			}
			capCb.patches[i].origin[0] = p.ox;
			capCb.patches[i].origin[1] = p.oy;
			capCb.patches[i].origin[2] = p.originZ;
			capCb.patches[i].origin[3] = kTexelSize;
			capCb.patches[i].meta[0] = p.slopeX;
			capCb.patches[i].meta[1] = p.slopeY;
			capCb.patches[i].meta[2] = (p.needsClear ? 1.0f : 0.0f) + (needsSim ? 0.0f : 2.0f);
			capCb.patches[i].meta[3] = (float)slot;
			activeColors[i][0] = p.color[0]; activeColors[i][1] = p.color[1]; activeColors[i][2] = p.color[2]; activeColors[i][3] = p.color[3] * LevelScale;	// [3] = the decal level (BloodApply.comp)
			memcpy(capCb.patchColor[i], activeColors[i], 16);
			p.needsClear = false;
			if (needsSim) {
				simPatches[simCount] = capCb.patches[i];
				simCount++;
			}
		}

		static GpuTimer timer("Blood fluid");
		GpuProfileScope gpu(timer, d);

		d->SetRenderTarget(0, DummyRt0Surf);

		// Stage 1 & 2: Height capture + 2-substep equilibrium-clamped FP32 fluid simulation (active pools only when time advances, or one-shot Rewet / TestPool)
		const float simDt = (dt > 1e-4f) ? dt : (TestPoolPulseFrame ? 0.045f : 0.0f);
		if (activeCount > 0 && (simDt > 1e-4f || anyNeedsClear || rewetPass)) {
			if (SUCCEEDED(ext->UpdateBuffer(CaptureUbo, 0, sizeof(capCb), &capCb))) {
				NVR_EXT_RESOURCE_BINDING bindings[] = {
					{ 0, NVR_EXT_BIND_SAMPLED_IMAGE,  CapturedNormals::Texture,         0, 0, 0, FALSE },
					{ 1, NVR_EXT_BIND_SAMPLED_IMAGE,  depthBind,                        0, 0, 0, FALSE },
					{ 2, NVR_EXT_BIND_SAMPLED_IMAGE,  CapturedNormals::MaterialTexture, 0, 0, 0, FALSE },
					{ 3, NVR_EXT_BIND_SAMPLED_IMAGE,  CapturedNormals::AlbedoTexture,   0, 0, 0, FALSE },
					{ 4, NVR_EXT_BIND_STORAGE_IMAGE,  GroundTex[GroundIdx],             0, 0, 0, FALSE },
					{ 5, NVR_EXT_BIND_STORAGE_IMAGE,  GroundTex[1 - GroundIdx],         0, 0, 0, FALSE },
					{ 6, NVR_EXT_BIND_STORAGE_IMAGE,  FluidTex[FluidIdx],               0, 0, 0, FALSE },
					{ 0, NVR_EXT_BIND_UNIFORM_BUFFER, CaptureUbo,                       0, 0, sizeof(capCb), FALSE },
					{ 0, NVR_EXT_BIND_SAMPLER,        pointSamp,                        0, 0, 0, FALSE },
				};
				CapturePush push = {};
				NVR_EXT_DISPATCH_DESC disp = {};
				disp.pPipeline = CapturePipe;
				disp.BindingCount = _countof(bindings);
				disp.pBindings = bindings;
				disp.pPushData = &push;
				disp.PushDataSize = sizeof(push);
				disp.GroupsX = kTileSize / 8;
				disp.GroupsY = kTileSize / 8;
				disp.GroupsZ = (UINT)activeCount;
				DxvkCompute::PreLoad(bindings, _countof(bindings));
				if (SUCCEEDED(ext->Dispatch(&disp))) GroundIdx ^= 1;
			}

			if (simCount > 0 && (simDt > 1e-4f || rewetPass)) {
				SimConstants simCb = {};
				const float spreadSpeed = std::clamp(TheSettingManager->GetSettingF("Shaders.BloodFluid.Main", "SpreadSpeed"), 0.1f, 4.0f) * (bMovie ? 1.35f : 1.0f);
				const float viscosity = std::clamp(TheSettingManager->GetSettingF("Shaders.BloodFluid.Main", "Viscosity"), 0.2f, 4.0f);
				const float dryTime = std::clamp(TheSettingManager->GetSettingF("Shaders.BloodFluid.Main", "DryTime"), 0.0f, 1200.0f);

				simCb.simParams[0] = (std::min)(simDt, 0.05f) / 2.0f;
				simCb.simParams[1] = spreadSpeed * 38.0f;
				simCb.simParams[2] = viscosity;
				simCb.simParams[3] = dryTime;
				simCb.simParams2[0] = (bMovie ? 0.042f : 0.055f) * viscosity;
				simCb.simParams2[1] = bMovie ? 3.2f : 2.8f;
				simCb.simParams2[2] = (float)simCount;
				simCb.simParams2[3] = (float)emitters.size();
				simCb.simParams3[0] = (float)wakes.size();
				simCb.simParams3[1] = bMovie ? 1.0f : 0.0f;
				simCb.simParams3[2] = rewetPass ? 1.0f : 0.0f;
				memcpy(simCb.patches, simPatches, sizeof(simCb.patches));
				if (!emitters.empty()) memcpy(simCb.emitters, emitters.data(), emitters.size() * sizeof(GpuEmitter));
				if (!wakes.empty()) memcpy(simCb.wakes, wakes.data(), wakes.size() * sizeof(GpuWake));

				if (SUCCEEDED(ext->UpdateBuffer(SimUbo, 0, sizeof(simCb), &simCb))) {
					for (int step = 0; step < 2; step++) {
						NVR_EXT_RESOURCE_BINDING bindings[] = {
							{ 0, NVR_EXT_BIND_STORAGE_IMAGE,  FluidTex[FluidIdx],       0, 0, 0, FALSE },
							{ 1, NVR_EXT_BIND_STORAGE_IMAGE,  FluidTex[1 - FluidIdx],   0, 0, 0, FALSE },
							{ 2, NVR_EXT_BIND_STORAGE_IMAGE,  GroundTex[GroundIdx],     0, 0, 0, FALSE },
							{ 3, NVR_EXT_BIND_STORAGE_IMAGE,  GroundTex[1 - GroundIdx], 0, 0, 0, FALSE },
							{ 0, NVR_EXT_BIND_UNIFORM_BUFFER, SimUbo,                   0, 0, sizeof(simCb), FALSE },
						};
						NVR_EXT_DISPATCH_DESC disp = {};
						disp.pPipeline = SimPipe;
						disp.BindingCount = _countof(bindings);
						disp.pBindings = bindings;
						disp.GroupsX = kTileSize / 8;
						disp.GroupsY = kTileSize / 8;
						disp.GroupsZ = (UINT)simCount;
						DxvkCompute::PreLoad(bindings, _countof(bindings));
						if (FAILED(ext->Dispatch(&disp))) break;
						FluidIdx ^= 1;
						GroundIdx ^= 1;
					}
					if (rewetPass) RewetGpuFrames--;
				}
			}
		}

		// Stage 3: Pre-lighting G-buffer injection (pools, walls/drips, bootprints)
		{
			ApplyConstants appCb = {};
			appCb.viewport[0] = (int)box.left; appCb.viewport[1] = (int)box.top;
			appCb.viewport[2] = (int)(box.right - box.left); appCb.viewport[3] = (int)(box.bottom - box.top);
			appCb.texSize[0] = (int)t.Width; appCb.texSize[1] = (int)t.Height;
			appCb.texSize[2] = activeCount; appCb.texSize[3] = debugView;
			appCb.counts2[1] = (int)splats.size();
			appCb.counts2[2] = (int)footprints.size();
			appCb.counts2[3] = bMovie ? 1 : 0;
			memcpy(appCb.cam, camFrame, sizeof(appCb.cam));
			appCb.world[0] = camPos[0]; appCb.world[1] = camPos[1]; appCb.world[2] = camPos[2]; appCb.world[3] = gs.isExterior ? 1.0f : 0.0f;

			IDirect3DBaseTexture9* spatterAtlas = TheTextureManager
				? TheTextureManager->GetFileTexture("Data\\Textures\\Effects\\BloodSpatterAtlas.dds", TextureRecord::TextureRecordType::PlanarBuffer)
				: nullptr;
			const float meniscus = std::clamp(TheSettingManager->GetSettingF("Shaders.BloodFluid.Main", "Meniscus"), 0.0f, 3.0f);
			const float dryTime = std::clamp(TheSettingManager->GetSettingF("Shaders.BloodFluid.Main", "DryTime"), 0.0f, 1200.0f);
			const float spreadSpeedApply = std::clamp(TheSettingManager->GetSettingF("Shaders.BloodFluid.Main", "SpreadSpeed"), 0.1f, 4.0f) * (bMovie ? 1.35f : 1.0f);
			const float viscosityApply = std::clamp(TheSettingManager->GetSettingF("Shaders.BloodFluid.Main", "Viscosity"), 0.2f, 4.0f);
			appCb.params[0] = strength;
			appCb.params[1] = meniscus;
			appCb.params[2] = maxDist * 0.72f;
			appCb.params[3] = maxDist;
			appCb.params2[0] = dryTime;
			appCb.params2[1] = PendingJets.timeSec;
			appCb.params2[2] = spreadSpeedApply;
			appCb.params2[3] = spatterAtlas ? 1.0f : 0.0f;

			const float gamma = LinearScene::Gamma > 1.0f ? LinearScene::Gamma : 2.2f;
			appCb.gamma[0] = gamma; appCb.gamma[1] = 1.0f / gamma; appCb.gamma[2] = LinearScene::Linear ? 1.0f : 0.0f; appCb.gamma[3] = depthMode;
			memcpy(appCb.ambient, PendingJets.ambient, sizeof(appCb.ambient));
			memcpy(appCb.skySH, PendingJets.skySH, sizeof(appCb.skySH));
			memcpy(appCb.sunDir, PendingJets.sunDir, sizeof(appCb.sunDir));
			memcpy(appCb.sunColor, PendingJets.sunColor, sizeof(appCb.sunColor));
			const bool reflActive = TheSettingManager->SettingsMain.Main.RenderEffects &&
				TheShaderManager->Effects.Reflections &&
				TheShaderManager->Effects.Reflections->Enabled &&
				TheShaderManager->Effects.Reflections->ShouldRender();
			appCb.sheen[0] = SheenScale;
			appCb.sheen[1] = ReflectivityScale;
			appCb.sheen[2] = reflActive ? 1.0f : 0.0f;
			appCb.sheen[3] = viscosityApply;
			memcpy(appCb.shadowNear, PendingJets.shadowNear, sizeof(appCb.shadowNear));
			memcpy(appCb.shadowMiddle, PendingJets.shadowMiddle, sizeof(appCb.shadowMiddle));
			memcpy(appCb.shadowNearCenter, PendingJets.shadowNearCenter, sizeof(appCb.shadowNearCenter));
			memcpy(appCb.shadowMiddleCenter, PendingJets.shadowMiddleCenter, sizeof(appCb.shadowMiddleCenter));
			memcpy(appCb.shadowInfo, PendingJets.shadowInfo, sizeof(appCb.shadowInfo));
			appCb.footShape[0] = appCb.footShape[1] = appCb.footShape[2] = appCb.footShape[3] = 0.0f;
			memcpy(appCb.patches, capCb.patches, sizeof(appCb.patches));
			// Pass live CPU drying progress in patches[i].meta[2] so DryTime & Re-wet All update settled pools instantly
			for (int i = 0; i < activeCount; i++) {
				const PatchSlot& p = Patches[activeSlots[i]];
				appCb.patches[i].meta[2] = (dryTime <= 0.5f)
					? 0.0f
					: std::clamp((float)(now - p.wetSince) / (std::max)(dryTime, 5.0f), 0.0f, 1.0f);
			}
			memcpy(appCb.patchColor, activeColors, sizeof(appCb.patchColor));
			if (!splats.empty()) memcpy(appCb.splats, splats.data(), splats.size() * sizeof(GpuSplat));
			if (!footprints.empty()) memcpy(appCb.footprints, footprints.data(), footprints.size() * sizeof(GpuFootprint));

			if (SUCCEEDED(ext->UpdateBuffer(ApplyUbo, 0, sizeof(appCb), &appCb))) {
				const bool hasPayload = CapturedNormals::PayloadCompiled && CapturedNormals::MaterialPayloadSurface != nullptr && CapturedNormals::PayloadDrawn;
				if (!CapturedNormals::PayloadDummySurf && !hasPayload) {
					d->CreateRenderTarget(1, 1, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &CapturedNormals::PayloadDummySurf, NULL);
				}
				IDirect3DSurface9* payloadBind = hasPayload ? CapturedNormals::MaterialPayloadSurface : CapturedNormals::PayloadDummySurf;
				NVR_EXT_RESOURCE_BINDING bindings[] = {
					{ 0, NVR_EXT_BIND_SAMPLED_IMAGE,  CapturedNormals::Texture,         0, 0, 0, FALSE },
					{ 1, NVR_EXT_BIND_SAMPLED_IMAGE,  depthBind,                        0, 0, 0, FALSE },
					{ 2, NVR_EXT_BIND_SAMPLED_IMAGE,  FluidTex[FluidIdx],               0, 0, 0, FALSE },
					{ 3, NVR_EXT_BIND_SAMPLED_IMAGE,  GroundTex[GroundIdx],             0, 0, 0, FALSE },
					{ 4, NVR_EXT_BIND_SAMPLED_IMAGE,  noiseVol,                         0, 0, 0, FALSE },
					{ 5, NVR_EXT_BIND_STORAGE_IMAGE,  target,                           0, 0, 0, FALSE },
					{ 6, NVR_EXT_BIND_STORAGE_IMAGE,  CapturedNormals::AlbedoSurface,   0, 0, 0, FALSE },
					{ 7, NVR_EXT_BIND_STORAGE_IMAGE,  CapturedNormals::MaterialSurface, 0, 0, 0, FALSE },
					{ 8, NVR_EXT_BIND_SAMPLED_IMAGE,  spatterAtlas ? spatterAtlas : static_cast<IDirect3DBaseTexture9*>(DummyRt0Tex), 0, 0, 0, FALSE },
					{ 9, NVR_EXT_BIND_SAMPLED_IMAGE,  PendingJets.shadowAtlasTex ? PendingJets.shadowAtlasTex : static_cast<IDirect3DBaseTexture9*>(DummyRt0Tex), 0, 0, 0, FALSE },
					{ 10, NVR_EXT_BIND_STORAGE_IMAGE, payloadBind,                      0, 0, 0, FALSE },
					{ 0, NVR_EXT_BIND_UNIFORM_BUFFER, ApplyUbo,                         0, 0, sizeof(appCb), FALSE },
					{ 0, NVR_EXT_BIND_SAMPLER,        pointSamp,                        0, 0, 0, FALSE },
					{ 1, NVR_EXT_BIND_SAMPLER,        linearSamp,                       0, 0, 0, FALSE },
					{ 2, NVR_EXT_BIND_SAMPLER,        noiseSamp,                        0, 0, 0, FALSE },
				};
				ApplyPush push = {};
				push.pad0 = hasPayload ? 1u : 0u;
				NVR_EXT_DISPATCH_DESC disp = {};
				disp.pPipeline = ApplyPipe;
				disp.BindingCount = _countof(bindings);
				disp.pBindings = bindings;
				disp.pPushData = &push;
				disp.PushDataSize = sizeof(push);
				disp.GroupsX = ((UINT)(box.right - box.left) + 7u) / 8u;
				disp.GroupsY = ((UINT)(box.bottom - box.top) + 7u) / 8u;
				disp.GroupsZ = 1u;
				DxvkCompute::PreLoad(bindings, _countof(bindings));
				ext->Dispatch(&disp);
			}
		}

		d->SetRenderTarget(0, target);
		d->SetViewport(&savedVp);
		target->Release();
	}

	// Stage 4 (Pre-Tonemap Post-FSR HDR for world 3D jets/gibs/splashes + Post-DoF LDR for lens droplets)
	inline void ApplyJets(IDirect3DDevice9* d, IDirect3DSurface9* targetSurf, IDirect3DBaseTexture9* combinedDepthTex, bool isPostTonemap = true, bool allowLens = true) {
		if (!PendingJets.valid) return;
		const bool hasWorld3D = !PendingJets.geysers.empty() || !PendingJets.bursts.empty() || !PendingJets.gibChunks.empty() || !PendingJets.microSplashes.empty();
		const bool hasLens = allowLens && !PendingJets.lensDrops.empty();
		int stageMode = 0;
		if (!isPostTonemap) {
			if (!hasWorld3D) return;
			stageMode = 1;
			PendingJets.worldDone = true;
			if (!hasLens) PendingJets.valid = false;
		} else {
			if (PendingJets.worldDone) {
				PendingJets.valid = false;
				PendingJets.worldDone = false;
				if (!hasLens) return;
				stageMode = 2;
			} else {
				PendingJets.valid = false;
				PendingJets.worldDone = false;
				if (!hasWorld3D && !hasLens) return;
				stageMode = 0;
			}
		}
		if (!d || !targetSurf || !combinedDepthTex || !JetsPipe || !JetsUbo) return;

		D3DSURFACE_DESC t = {};
		if (FAILED(targetSurf->GetDesc(&t)) || t.Width == 0 || t.Height == 0 || t.MultiSampleType != D3DMULTISAMPLE_NONE) return;

		ID3D9NvrExt* ext = DxvkCompute::Extension();
		ID3D9NvrExtSampler* pointSamp = DxvkCompute::PointClamp();
		ID3D9NvrExtSampler* linearSamp = DxvkCompute::LinearClamp();
		ID3D9NvrExtSampler* noiseSamp = DxvkCompute::MipSampler(false, NVR_EXT_ADDRESS_WRAP);
		if (!noiseSamp) noiseSamp = DxvkCompute::LinearWrap();
		IDirect3DBaseTexture9* noiseVol = TheTextureManager
			? TheTextureManager->GetFileTexture("Data\\Textures\\Effects\\NoiseVolume.dds", TextureRecord::TextureRecordType::VolumeBuffer)
			: nullptr;
		if (!ext || !pointSamp || !linearSamp || !noiseSamp || !noiseVol) return;

		IDirect3DBaseTexture9* spatterAtlas = TheTextureManager
			? TheTextureManager->GetFileTexture("Data\\Textures\\Effects\\BloodSpatterAtlas.dds", TextureRecord::TextureRecordType::PlanarBuffer)
			: nullptr;

		const bool needStaging = (t.Format != D3DFMT_A16B16G16R16F);
		IDirect3DSurface9* computeSurf = targetSurf;
		if (needStaging) {
			if (!EnsureJetsWorkSurface(d, t.Width, t.Height)) return;
			if (FAILED(d->StretchRect(targetSurf, nullptr, JetsWorkSurf, nullptr, D3DTEXF_NONE))) return;
			computeSurf = JetsWorkSurf;
		}

		IDirect3DSurface9* prevRt = nullptr;
		if (FAILED(d->GetRenderTarget(0, &prevRt))) prevRt = nullptr;
		D3DVIEWPORT9 vp = {}; d->GetViewport(&vp);

		const bool useRect = !isPostTonemap && RenderRect::Active();
		const UINT activeW = (std::max)(1u, useRect ? RenderRect::Width(t.Width) : t.Width);
		const UINT activeH = (std::max)(1u, useRect ? RenderRect::Height(t.Height) : t.Height);

		JetsConstants jCb = {};
		jCb.viewport[0] = 0; jCb.viewport[1] = 0;
		jCb.viewport[2] = (int)activeW; jCb.viewport[3] = (int)activeH;
		jCb.counts[0] = (int)PendingJets.geysers.size();
		jCb.counts[1] = (int)PendingJets.bursts.size();
		jCb.counts[2] = (int)PendingJets.lensDrops.size();
		jCb.counts[3] = PendingJets.bMovie ? 1 : 0;
		jCb.counts2[0] = (int)PendingJets.gibChunks.size();
		jCb.counts2[1] = spatterAtlas ? 1 : 0;
		jCb.counts2[2] = isPostTonemap ? 1 : 0;
		jCb.counts2[3] = stageMode;
		memcpy(jCb.cam, PendingJets.camFrame, sizeof(jCb.cam));
		jCb.cam[3][0] = 1.0f / (float)activeW; jCb.cam[3][1] = 1.0f / (float)activeH; jCb.cam[3][2] = 0.0f; jCb.cam[3][3] = 0.0f;
		const float farZ = (TheRenderManager && TheRenderManager->CameraData.y > 100.0f) ? TheRenderManager->CameraData.y : 28000.0f;
		jCb.cam[4][3] = farZ;
		jCb.cam[5][0] = useRect ? PendingJets.camFrame[5].x : 0.0f;
		jCb.cam[5][1] = useRect ? PendingJets.camFrame[5].y : 0.0f;
		jCb.cam[5][2] = 1.0f / (float)t.Width; jCb.cam[5][3] = 1.0f / (float)t.Height;
		jCb.world[0] = PendingJets.camPos[0]; jCb.world[1] = PendingJets.camPos[1]; jCb.world[2] = PendingJets.camPos[2];
		jCb.world[3] = PendingJets.isExterior ? 1.0f : 0.0f;
		jCb.params[0] = PendingJets.strength;
		jCb.params[1] = PendingJets.maxDist * 0.72f;
		jCb.params[2] = PendingJets.maxDist;
		jCb.params[3] = PendingJets.timeSec;
		memcpy(jCb.sunDir, PendingJets.sunDir, sizeof(jCb.sunDir));
		memcpy(jCb.sunColor, PendingJets.sunColor, sizeof(jCb.sunColor));

		const float gamma = LinearScene::Gamma > 1.0f ? LinearScene::Gamma : 2.2f;
		jCb.gamma[0] = gamma; jCb.gamma[1] = 1.0f / gamma;
		jCb.gamma[2] = 0.0f; // pre-tonemap (post-Exposure) & post-tonemap targets are gamma-encoded
		jCb.gamma[3] = 3.0f; // CombinedDepthTexture (viewZ / farZ, world + 1st-person viewmodel)
		memcpy(jCb.ambient, PendingJets.ambient, sizeof(jCb.ambient));
		memcpy(jCb.skySH, PendingJets.skySH, sizeof(jCb.skySH));
		memcpy(jCb.shadowNear, PendingJets.shadowNear, sizeof(jCb.shadowNear));
		memcpy(jCb.shadowMiddle, PendingJets.shadowMiddle, sizeof(jCb.shadowMiddle));
		memcpy(jCb.shadowNearCenter, PendingJets.shadowNearCenter, sizeof(jCb.shadowNearCenter));
		memcpy(jCb.shadowMiddleCenter, PendingJets.shadowMiddleCenter, sizeof(jCb.shadowMiddleCenter));
		memcpy(jCb.shadowInfo, PendingJets.shadowInfo, sizeof(jCb.shadowInfo));
		memcpy(jCb.exposureInfo, PendingJets.exposureInfo, sizeof(jCb.exposureInfo));
		if (!isPostTonemap) jCb.exposureInfo[3] = 0.0f;
		jCb.lampCounts[0] = PendingJets.lampCount;
		jCb.lampCounts[1] = (int)(std::min)(PendingJets.microSplashes.size(), (size_t)kMaxMicroSplashes);
		memcpy(jCb.lampPosRad, PendingJets.lampPosRad, sizeof(jCb.lampPosRad));
		memcpy(jCb.lampCol, PendingJets.lampCol, sizeof(jCb.lampCol));

		if (TheShaderManager && TheShaderManager->Effects.VolumetricFog &&
			TheShaderManager->Effects.VolumetricFog->Enabled &&
			TheShaderManager->Effects.VolumetricFog->ShouldRender()) {
			const VolumetricFogEffect* vf = TheShaderManager->Effects.VolumetricFog;
			const auto& vc = vf->Constants;
			const bool isExt = PendingJets.isExterior;
			const bool isLegacy = vc.Legacy.x > 0.5f;
			const bool isClassic = vf->IsClassic();

			auto fogLinear = [](float c) -> float {
				return c <= 0.04045f ? c / 12.92f : powf(fabsf((c + 0.055f) / 1.055f), 2.4f);
			};
			auto hlslSmoothstep = [](float a, float b, float x) -> float {
				const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
				return t * t * (3.0f - 2.0f * t);
			};
			auto copyConst = [](void* dst, const char* name, size_t bytes) {
				auto f = TheShaderManager->ConstantsTable.find(name);
				if (f != TheShaderManager->ConstantsTable.end() && f->second) memcpy(dst, f->second, bytes);
			};

			float rawPureFog[4] = {}, rawSkyCol[4] = {}, rawSunAmb[4] = {}, rawSunCol[4] = {};
			float sunsetColor[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
			float sunAmount[4] = {}, pbrData[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
			float fogData[4] = { 0.0f, farZ, 1.0f, 1.0f }, gameTime[4] = {}, sunPosition[4] = {}, shadowFade[4] = {};
			float skyIrr[9][4] = {};

			copyConst(rawPureFog, "TESR_FogWeatherColor", sizeof(rawPureFog));
			copyConst(rawSkyCol, "TESR_FogSkyColor", sizeof(rawSkyCol));
			copyConst(rawSunAmb, "TESR_SunAmbient", sizeof(rawSunAmb));
			copyConst(rawSunCol, "TESR_SunColor", sizeof(rawSunCol));
			copyConst(sunsetColor, "TESR_SunsetColor", sizeof(sunsetColor));
			copyConst(sunAmount, "TESR_SunAmount", sizeof(sunAmount));
			copyConst(pbrData, "TESR_PBRData", sizeof(pbrData));
			copyConst(fogData, "TESR_FogData", sizeof(fogData));
			copyConst(gameTime, "TESR_GameTime", sizeof(gameTime));
			copyConst(sunPosition, "TESR_SunPosition", sizeof(sunPosition));
			copyConst(shadowFade, "TESR_ShadowFade", sizeof(shadowFade));
			copyConst(skyIrr, "TESR_SkyIrradiance", sizeof(skyIrr));

			const float pureFogLin[3] = { fogLinear(rawPureFog[0]), fogLinear(rawPureFog[1]), fogLinear(rawPureFog[2]) };
			const float skyColorLin[3] = { fogLinear(rawSkyCol[0]), fogLinear(rawSkyCol[1]), fogLinear(rawSkyCol[2]) };
			const float sunAmbientLin[3] = { fogLinear(rawSunAmb[0]), fogLinear(rawSunAmb[1]), fogLinear(rawSunAmb[2]) };
			const float sunColorLin[3] = { fogLinear(rawSunCol[0]), fogLinear(rawSunCol[1]), fogLinear(rawSunCol[2]) };

			const float sunsetW = (std::max)(sunsetColor[3], 0.0f);
			const float isDayTime = hlslSmoothstep(0.4f, 0.8f, sunAmount[0]);
			const float isDayTimeFog = hlslSmoothstep(0.1f, 0.6f, sunAmount[0]);
			const float nightFactor = isExt ? (1.0f - isDayTime) : 0.0f;

			const float moonVis = std::clamp(vc.Global.z, 0.0f, 1.0f);
			const float nightAmbStr = (std::max)(vc.NightTint.w, 0.0f);
			float ambientColor[3] = {};
			for (int c = 0; c < 3; c++) {
				const float sh = vc.Weather.z > 0.5f
					? (std::max)(skyIrr[0][c] + skyIrr[2][c] + 2.0f * skyIrr[6][c], 0.0f)
					: skyColorLin[c];
				const float nightAmb = sunAmbientLin[c] * moonVis * nightAmbStr * nightFactor;
				ambientColor[c] = (std::max)(sh * pbrData[3], nightAmb);
			}

			const float weatherBlend = isClassic ? 0.0f : std::clamp(vc.Sun.y, 0.0f, 1.0f);
			float weatherColor[3] = {};
			for (int c = 0; c < 3; c++) {
				weatherColor[c] = (skyColorLin[c] + (pureFogLin[c] - skyColorLin[c]) * weatherBlend) * sunsetW;
			}

			float baseNearCol[3] = {};
			for (int c = 0; c < 3; c++) {
				baseNearCol[c] = isLegacy
					? (skyColorLin[c] * sunsetW * 0.55f + pureFogLin[c] * sunsetW * 0.45f)
					: (ambientColor[c] * 0.55f + weatherColor[c] * 0.45f);
			}
			const float baseNearLuma = 0.2126f * baseNearCol[0] + 0.7152f * baseNearCol[1] + 0.0722f * baseNearCol[2];
			for (int c = 0; c < 3; c++) {
				const float desat = (std::max)(baseNearLuma + (baseNearCol[c] - baseNearLuma) * vc.Near2.z, 0.0f);
				const float nightTintC = 1.0f + ((std::max)(vc.NightTint[c], 0.0f) - 1.0f) * nightFactor;
				baseNearCol[c] = desat * nightTintC;
			}

			const float sunElev = hlslSmoothstep(0.02f, 0.25f, sunPosition[2]);
			const float nearSunScale = 0.14f * sunElev * isDayTimeFog * vc.Near2.x * sunsetW;

			const float nightNoiseStr = (std::max)(vc.Scatter.z, 0.0f) * (1.0f + ((std::max)(vc.NightScatter.x, 0.0f) - 1.0f) * nightFactor);
			const float nightWindSpeed = vc.Wind.z * (1.0f + ((std::max)(vc.NightScatter.y, 0.0f) - 1.0f) * nightFactor);
			const float windOffsetX = vc.Wind.x * nightWindSpeed * gameTime[0] * 0.002f;
			const float windOffsetY = vc.Wind.y * nightWindSpeed * gameTime[0] * 0.002f;
			const float invNoiseScaleQuarter = 0.25f / (1500.0f * (std::max)(vc.Wind.w, 0.0001f));
			const float shadowStr = (isExt && vc.Scatter.y > 0.0f && shadowFade[1] > 0.5f)
				? std::clamp(vc.Scatter.y, 0.0f, 1.0f) : 0.0f;

			jCb.fogNear[0] = vc.Near.x; jCb.fogNear[1] = vc.Near.y; jCb.fogNear[2] = vc.Near.z; jCb.fogNear[3] = vc.Near.w;
			jCb.fogNear2[0] = vc.Near2.x; jCb.fogNear2[1] = vc.Near2.y; jCb.fogNear2[2] = vc.Near2.z; jCb.fogNear2[3] = nightNoiseStr;
			jCb.fogBaseCol[0] = baseNearCol[0]; jCb.fogBaseCol[1] = baseNearCol[1]; jCb.fogBaseCol[2] = baseNearCol[2]; jCb.fogBaseCol[3] = nearSunScale;
			jCb.fogSunCol[0] = sunColorLin[0]; jCb.fogSunCol[1] = sunColorLin[1]; jCb.fogSunCol[2] = sunColorLin[2]; jCb.fogSunCol[3] = 1.0f;
			jCb.fogWind[0] = windOffsetX; jCb.fogWind[1] = windOffsetY; jCb.fogWind[2] = invNoiseScaleQuarter; jCb.fogWind[3] = shadowStr;

			if (!isLegacy) {
				const float nearFog = fogData[0];
				const float farFog = fogData[1];
				const float fogPower = fogData[3];
				const float weatherImpact = (std::max)(vc.Density.y, 0.0f);
				const float s = 0.5f * (std::clamp(1.0f - farFog / farZ, 0.0f, 1.0f) + std::clamp(1.0f - nearFog / farZ, 0.0f, 1.0f));
				const float vanillaStr = (s * s) / (fogPower + 1.0f);
				const float noonTrough = 1.0f - std::clamp(fabsf(gameTime[1] - 12.0f) / 6.0f, 0.0f, 1.0f);
				const float timeOfDayScale = isExt ? (1.0f - std::clamp(vc.Density.z, 0.0f, 1.0f) * noonTrough) : 1.0f;
				const float nightDensityScale = 1.0f + ((std::max)(vc.Night.x, 0.0f) - 1.0f) * nightFactor;
				const float sunsetBump = isExt ? sinf(std::clamp(sunAmount[0], 0.0f, 1.0f) * 3.14159265f) : 0.0f;
				const float nvrBase = (std::max)(vc.Density.x, 0.0f) * timeOfDayScale * nightDensityScale;
				const float nvrExtra = (std::max)(vc.Density.w, 0.0f) * sunsetBump + weatherImpact * vanillaStr;
				const float strengthBase = (std::max)(0.0f, nvrBase + nvrExtra);

				const float nightExt = (std::max)(vc.Shape.z, 0.0f) * 0.1f * (1.0f + ((std::max)(vc.NightScatter.z, 0.0f) - 1.0f) * nightFactor);
				const float nightIns = (std::max)(vc.Shape.w, 0.0f) * 0.1f * (1.0f + ((std::max)(vc.NightScatter.w, 0.0f) - 1.0f) * nightFactor);
				const float volNightAmount = (std::max)(vc.Global.x, 0.0f) * (1.0f + ((std::max)(vc.Night.y, 0.0f) - 1.0f) * nightFactor);

				float hazeColor[3] = {};
				if (!isExt) {
					hazeColor[0] = pureFogLin[0]; hazeColor[1] = pureFogLin[1]; hazeColor[2] = pureFogLin[2];
				} else {
					const float wiClamp = std::clamp(weatherImpact, 0.0f, 1.0f);
					const float fogT = std::clamp(powf(strengthBase, 6.0f), 0.0f, 1.0f);
					float c0[3] = {};
					for (int c = 0; c < 3; c++) {
						const float ambSky = ambientColor[c] + (weatherColor[c] - ambientColor[c]) * wiClamp;
						c0[c] = ambSky + (pureFogLin[c] - ambSky) * fogT;
					}
					const float c0Luma = 0.2126f * c0[0] + 0.7152f * c0[1] + 0.0722f * c0[2];
					const float satScale = (std::max)(vc.Weather.w, 0.0f) / (1.0f + strengthBase);
					for (int c = 0; c < 3; c++) {
						const float nightTintC = 1.0f + ((std::max)(vc.NightTint[c], 0.0f) - 1.0f) * nightFactor;
						hazeColor[c] = (std::max)(c0Luma + (c0[c] - c0Luma) * satScale, 0.0f) * nightTintC;
					}
				}

				const float gameNear = vc.Sun.w;
				const float invSpan = isExt ? (farFog > gameNear + 1.0f ? 1.0f / (farFog - gameNear) : 0.0f) : vc.Sun.x;
				const float gameFloorStr = isClassic ? 0.0f : (std::max)(vc.Sun.z, 0.0f);
				const bool useHeightLayer = !isClassic && vc.Shape.x < 0.0f;
				const float nightHeightFalloff = (std::max)(vc.Shape.x, 0.0001f) * (1.0f + ((std::max)(vc.Night.z, 0.0f) - 1.0f) * nightFactor);
				const float nightMaxHeight = vc.Shape.y + vc.Night.w * nightFactor;

				jCb.fogGame[0] = gameNear; jCb.fogGame[1] = invSpan; jCb.fogGame[2] = fogPower; jCb.fogGame[3] = gameFloorStr;
				jCb.fogGameCol[0] = hazeColor[0]; jCb.fogGameCol[1] = hazeColor[1]; jCb.fogGameCol[2] = hazeColor[2]; jCb.fogGameCol[3] = volNightAmount;
				jCb.fogVol[0] = nvrBase;
				jCb.fogVol[1] = nvrExtra;
				jCb.fogVol[2] = (std::max)(vc.AerialTintColor.w, 0.0f);
				jCb.fogVol[3] = 1.0f + (fogPower - 1.0f) * std::clamp(weatherImpact, 0.0f, 1.0f);
				jCb.fogVol2[0] = nightExt;
				jCb.fogVol2[1] = nightIns;
				jCb.fogVol2[2] = 0.0f;
				jCb.fogVol2[3] = 0.0f;
				jCb.fogShape[0] = useHeightLayer ? vc.Shape.x : nightHeightFalloff;
				jCb.fogShape[1] = useHeightLayer ? vc.Shape.y : nightMaxHeight;
				jCb.fogShape[2] = std::clamp(vc.Scatter.w, 0.0f, 1.0f);
				jCb.fogShape[3] = std::clamp(vc.Global.w, 0.0f, 1.0f);
			}
		}

		if (!PendingJets.geysers.empty()) {
			memcpy(jCb.geysers, PendingJets.geysers.data(), PendingJets.geysers.size() * sizeof(GpuGeyser));
			const size_t gcCount = (std::min)(PendingJets.geyserColors.size(), (size_t)kMaxGeysers);
			for (size_t i = 0; i < gcCount; i++) memcpy(jCb.geyserColor[i], PendingJets.geyserColors[i].data(), 16);
		}
		if (!PendingJets.bursts.empty()) memcpy(jCb.bursts, PendingJets.bursts.data(), (std::min)(PendingJets.bursts.size(), (size_t)kMaxBursts) * sizeof(GpuBurst));
		if (!PendingJets.microSplashes.empty()) memcpy(jCb.microSplashes, PendingJets.microSplashes.data(), (std::min)(PendingJets.microSplashes.size(), (size_t)kMaxMicroSplashes) * sizeof(GpuMicroSplash));
		if (!PendingJets.lensDrops.empty()) memcpy(jCb.lensDrops, PendingJets.lensDrops.data(), PendingJets.lensDrops.size() * sizeof(GpuLensDrop));
		if (!PendingJets.gibChunks.empty()) memcpy(jCb.gibChunks, PendingJets.gibChunks.data(), PendingJets.gibChunks.size() * sizeof(GpuGibChunk));

		if (SUCCEEDED(ext->UpdateBuffer(JetsUbo, 0, sizeof(jCb), &jCb))) {
			static GpuTimer jetsTimer("Blood jets & gore");
			GpuProfileScope gpu(jetsTimer, d);

			if (DummyRt0Surf) d->SetRenderTarget(0, DummyRt0Surf);
			IDirect3DBaseTexture9* normalsBind = CapturedNormals::Texture
				? static_cast<IDirect3DBaseTexture9*>(CapturedNormals::Texture)
				: combinedDepthTex;
			IDirect3DBaseTexture9* shadowBind = PendingJets.shadowAtlasTex
				? PendingJets.shadowAtlasTex
				: static_cast<IDirect3DBaseTexture9*>(DummyRt0Tex);
			IDirect3DBaseTexture9* lumaBind = PendingJets.avgLumaTex
				? PendingJets.avgLumaTex
				: static_cast<IDirect3DBaseTexture9*>(DummyRt0Tex);
			NVR_EXT_RESOURCE_BINDING bindings[] = {
				{ 0, NVR_EXT_BIND_SAMPLED_IMAGE,  normalsBind,      0, 0, 0, FALSE },
				{ 1, NVR_EXT_BIND_SAMPLED_IMAGE,  combinedDepthTex, 0, 0, 0, FALSE },
				{ 2, NVR_EXT_BIND_SAMPLED_IMAGE,  noiseVol,         0, 0, 0, FALSE },
				{ 3, NVR_EXT_BIND_STORAGE_IMAGE,  computeSurf,      0, 0, 0, FALSE },
				{ 4, NVR_EXT_BIND_SAMPLED_IMAGE,  spatterAtlas ? spatterAtlas : static_cast<IDirect3DBaseTexture9*>(DummyRt0Tex), 0, 0, 0, FALSE },
				{ 5, NVR_EXT_BIND_SAMPLED_IMAGE,  shadowBind,       0, 0, 0, FALSE },
				{ 6, NVR_EXT_BIND_SAMPLED_IMAGE,  lumaBind,         0, 0, 0, FALSE },
				{ 0, NVR_EXT_BIND_UNIFORM_BUFFER, JetsUbo,          0, 0, sizeof(jCb), FALSE },
				{ 0, NVR_EXT_BIND_SAMPLER,        pointSamp,        0, 0, 0, FALSE },
				{ 1, NVR_EXT_BIND_SAMPLER,        noiseSamp,        0, 0, 0, FALSE },
				{ 2, NVR_EXT_BIND_SAMPLER,        linearSamp,       0, 0, 0, FALSE },
			};
			JetsPush push = {};
			NVR_EXT_DISPATCH_DESC disp = {};
			disp.pPipeline = JetsPipe;
			disp.BindingCount = _countof(bindings);
			disp.pBindings = bindings;
			disp.pPushData = &push;
			disp.PushDataSize = sizeof(push);
			disp.GroupsX = (activeW + 7u) / 8u;
			disp.GroupsY = (activeH + 7u) / 8u;
			disp.GroupsZ = 1u;
			DxvkCompute::PreLoad(bindings, _countof(bindings));
			ext->Dispatch(&disp);

			if (needStaging) {
				d->StretchRect(JetsWorkSurf, nullptr, targetSurf, nullptr, D3DTEXF_NONE);
			}
			d->SetRenderTarget(0, prevRt);
			d->SetViewport(&vp);
		}
		if (prevRt) prevRt->Release();
	}

}
