#pragma once

// UNOFFICIAL 2026-10-28 RT lamp shadows ([Shaders.ShadowsInteriors.RT], docs/next/FORK-RT-LAMPS.md). Indoors, each lamp's forward
// shadow (PointShadowForward.hlsl) is read from a traced result instead of its cube map. The tracing is an RT core user (RtCore.h,
// FORK-RT-CORE.md): at the core's point of the frame (after the depth and normals) the helper runs Compute/Rt/RtLampTrace.spv over a
// table of every shadowed lamp of this frame (up to 63, by cube slot); each pixel traces its LampsPerPixel strongest (2026-10-29 v4)
// and the result lands in TESR_RtLampShadow (G32R32F: three cube-slot + visibility entries and a depth code). The object shaders draw
// earlier in the frame, so they use the PREVIOUS frame's result: they reproject into the frame it was traced for and use it where that
// frame saw the same surface; elsewhere the cube map, as before. The lamps are still picked, ranked and given cube slots as before.
//
// POINT_SHADOW_RT is defined at startup only with the setting and the per-object lamp shadows on and a d3d9.dll with the RT core's
// interface (NVR DXVK patch 0028). Without it every shader is exactly what it was. With it, but no ray tracing for the helper (the
// GTX 1070), the core stays off, Mode stays 0 and every lamp keeps its cube map (same picture, the RT shaders' extra branch only).
//
// Per draw (PointShadowForward::SetForPass): c206-c209 the reprojection, c215 mode / tolerance / depth unit / people-from-cube, c216-c217
// the draw's lights' cube slots (when in the table), the result on s15 (the sixth lamp's cube stage: see the shader).

#include <algorithm>
#include <cstddef>	// offsetof (the block layout checks)
#include <unordered_map>
#include "PointShadowSchedule.h"	// PointShadowSlotState (KeepCube)
#include "ShadowHold.h"	// UNOFFICIAL 2026-11-12 DenoiseLampsByCoverage: ShadowHold::VisiblePixels (LampVisibility's answers, null while not measured)
#include "LampFixtures.h"
#include "DxvkCompute.h"
#include "RtCore.h"
#include "RtPathTrace.h"	// UNOFFICIAL 2026-11-11 PTStandDownRT
#include "RenderRect.h"	// UNOFFICIAL 2026-11-03 RenderScale < 1 (docs/next/RT-RENDERSCALE.md)
#include "RtDenoise.h"
#include "RtShadowDenoise.h"	// UNOFFICIAL 2026-11-07 ShadowDenoiser (docs/next/RT-DENOISER.md)
#include "ObjectMotion.h"	// UNOFFICIAL 2026-11-09 (sweep) Ready(): the motion buffer is THIS frame's
#include "RtTessContact.h"	// UNOFFICIAL 2026-11-07 (rtgap-tess) the bumps' slack + ContactShadows (docs/next/RT-DETAIL-GAPS.md section 1)
#include "TemporalBackbone.h"	// UNOFFICIAL 2026-12-09 (audit): CameraContinuous (Traced dropped on a camera cut, Submit)

namespace RtLampShadows {

	inline constexpr int TableSlots = 63;		// RtLampTrace.comp v4: cube slots 0-62 in the lamp table (63 = "none" in the result)
	inline constexpr int TableWidth = 1024;		// 4 RG32F texels a lamp (2026-10-31: 256 lamps, ManyLights' ids 0-254)
	inline constexpr int ManyIds = 255;			// ManyLights: lamp ids 0-254 (0-62 the cube slots, 64+ the other lamps the draws used)
	inline constexpr const char* kSection = "Shaders.ShadowsInteriors.RT";

	// Instance mask bits the RT core gives the scene (FORK-RT-CORE.md: 0x01 land, 0x02 objects); ours for the lamps' own parts,
	// through the core's mask hook (InstanceMask below): 0x04 lamp glass and glow meshes, 0x08 the rest of a lamp model. The core puts
	// alpha-tested casters under 0x10, non-opaque (agreed scheme 2026-10-29). (2026-11-03 rtalpha) With the core's AlphaTested on the lamp
	// rays test them too (RtAlpha.glsl, the alpha atlas at binding 12 / 13: a tester, "RT exterior shadows don't have alpha textures");
	// without it they are not in the scene's tested set and let lamp light through, as before.
	inline constexpr UINT MaskGlass = 0x04, MaskLampModel = 0x08, MaskAlphaTested = 0x10;
	inline constexpr const char* kScreenSection = "Shaders.ShadowsInteriors.Capsules";

	// (2026-11-21) SettingsRevision cache: settings read once when SettingsRevision changes instead of 50+ hash lookups per frame.
	struct CachedSettings {
		bool valid = false;
		UInt32 revision = 0;
		bool actorsFromCubeMaps = false, enabled = false, live = false, sameFrame = false;
		bool exteriorForward = false, exteriorManyLights = false, manyLights = false;
		bool skipTracedCubes = false, exteriors = false, shadowDenoiser = false;
		bool denoise = false, flashlight = false, manyLightsOneRay = false, followRenderScale = false;
		bool alphaTest = false, skipLampModels = false, skipLampGlass = false, oneSided = false;
		bool denoiseLampsByCoverage = false, physicalLampSize = false, physicalLampSizeAll = false;
		bool manyLightsSampleFix = false;
		bool capsulesEnabled = false, capsules = false, capsulesContact = false;
		bool forwardEnabled = false;
		int manyLightsMax = 255, maxLamps = 63, debugView = 0, debugLamp = 0, denoiseLamps = 4;
		int filter = -1, rays = 1, rankBy = 0, jitter = -1, lampsPerPixel = 3, interleave = 1;
		int exteriorDebug = 0, movingCasterHistory = 8, manyLightsRays = 1, manyLightsHistory = 16;
		int manyLightsSpatial = 1, manyLightsRestStride = 1, denoiserDebugView = 0, denoiserCore = 0;
		int filterStep = 1;
		float depthTolerance = 0.004f, exteriorLampStop = 0.0f, startOffset = 0.0f, flashlightStop = 0.0f;
		float startOffsetPerUnit = 0.0f, lampStop = 0.0f, lampModelDistance = 0.0f;
		float mainContactShadows = 0.0f, contactShadows = 0.0f, contactLength = 0.0f;
		float lampRadius = 0.0f, invisibleLightRadius = 0.0f;
		float physicalLampScale = 1.0f, physicalLampMin = 0.0f, physicalLampMax = 16.0f;
		float physicalLampUnknown = 0.0f, physicalLampPerReach = 0.0f;
		float denoiserHistory = 8.0f, denoiserMaxRadius = 8.0f, denoiserStabilize = 1.0f;
		float filterDepthSigma = 0.01f, filterNormalPower = 0.0f, denoiseHistory = 8.0f;
	};
	inline CachedSettings gSettings;

	inline const CachedSettings& SyncSettings() {
		if (!TheSettingManager) return gSettings;
		const UInt32 rev = TheSettingManager->SettingsRevision;
		if (!gSettings.valid || gSettings.revision != rev) {
			gSettings.revision = rev;
			gSettings.valid = true;
			gSettings.actorsFromCubeMaps = TheSettingManager->GetSettingI(kSection, "ActorsFromCubeMaps") != 0;
			gSettings.enabled = TheSettingManager->GetSettingI(kSection, "Enabled") != 0;
			gSettings.live = TheSettingManager->GetSettingI(kSection, "Live") != 0;
			gSettings.sameFrame = TheSettingManager->GetSettingI(kSection, "SameFrame") != 0;
			gSettings.exteriorForward = TheSettingManager->GetSettingI(kSection, "ExteriorForward") != 0;
			gSettings.exteriorManyLights = TheSettingManager->GetSettingI(kSection, "ExteriorManyLights") != 0;
			gSettings.manyLights = TheSettingManager->GetSettingI(kSection, "ManyLights") != 0;
			gSettings.skipTracedCubes = TheSettingManager->GetSettingI(kSection, "SkipTracedCubes") != 0;
			gSettings.exteriors = TheSettingManager->GetSettingI(kSection, "Exteriors") != 0;
			gSettings.shadowDenoiser = TheSettingManager->GetSettingI(kSection, "ShadowDenoiser") != 0;
			gSettings.denoise = TheSettingManager->GetSettingI(kSection, "Denoise") != 0;
			gSettings.flashlight = TheSettingManager->GetSettingI(kSection, "Flashlight") != 0;
			gSettings.manyLightsOneRay = TheSettingManager->GetSettingI(kSection, "ManyLightsOneRay") != 0;
			gSettings.followRenderScale = TheSettingManager->GetSettingI(kSection, "FollowRenderScale") != 0;
			gSettings.alphaTest = TheSettingManager->GetSettingI(kSection, "AlphaTest") != 0;
			gSettings.skipLampModels = TheSettingManager->GetSettingI(kSection, "SkipLampModels") != 0;
			gSettings.skipLampGlass = TheSettingManager->GetSettingI(kSection, "SkipLampGlass") != 0;
			gSettings.oneSided = TheSettingManager->GetSettingI(kSection, "OneSided") != 0;
			gSettings.denoiseLampsByCoverage = TheSettingManager->GetSettingI(kSection, "DenoiseLampsByCoverage") != 0;
			gSettings.physicalLampSize = TheSettingManager->GetSettingI(kSection, "PhysicalLampSize") != 0;
			gSettings.physicalLampSizeAll = TheSettingManager->GetSettingI(kSection, "PhysicalLampSizeAll") != 0;
			gSettings.manyLightsSampleFix = TheSettingManager->GetSettingI(kSection, "ManyLightsSampleFix") != 0;
			gSettings.capsulesEnabled = TheSettingManager->GetSettingI(kScreenSection, "Enabled") != 0;
			gSettings.capsules = TheSettingManager->GetSettingI(kScreenSection, "Capsules") != 0;
			gSettings.capsulesContact = TheSettingManager->GetSettingI(kScreenSection, "Contact") != 0;
			gSettings.forwardEnabled = true;	// Shaders.ShadowsInteriors.Forward.Enabled locked on for DeferredRenderer = 2
			gSettings.manyLightsMax = TheSettingManager->GetSettingI(kSection, "ManyLightsMax");
			gSettings.maxLamps = TheSettingManager->GetSettingI(kSection, "MaxLamps");
			gSettings.debugView = TheSettingManager->GetSettingI(kSection, "DebugView");
			gSettings.debugLamp = TheSettingManager->GetSettingI(kSection, "DebugLamp");
			gSettings.denoiseLamps = TheSettingManager->GetSettingI(kSection, "DenoiseLamps");
			gSettings.filter = TheSettingManager->GetSettingI(kSection, "Filter");
			gSettings.rays = TheSettingManager->GetSettingI(kSection, "Rays");
			gSettings.rankBy = TheSettingManager->GetSettingI(kSection, "RankBy");
			gSettings.jitter = TheSettingManager->GetSettingI(kSection, "Jitter");
			gSettings.lampsPerPixel = TheSettingManager->GetSettingI(kSection, "LampsPerPixel");
			gSettings.interleave = TheSettingManager->GetSettingI(kSection, "Interleave");
			gSettings.exteriorDebug = TheSettingManager->GetSettingI(kSection, "ExteriorDebug");
			gSettings.movingCasterHistory = TheSettingManager->GetSettingI(kSection, "MovingCasterHistory");
			gSettings.manyLightsRays = TheSettingManager->GetSettingI(kSection, "ManyLightsRays");
			gSettings.manyLightsHistory = TheSettingManager->GetSettingI(kSection, "ManyLightsHistory");
			gSettings.manyLightsSpatial = TheSettingManager->GetSettingI(kSection, "ManyLightsSpatial");
			gSettings.manyLightsRestStride = TheSettingManager->GetSettingI(kSection, "ManyLightsRestStride");
			gSettings.denoiserDebugView = TheSettingManager->GetSettingI(kSection, "DenoiserDebugView");
			gSettings.denoiserCore = TheSettingManager->GetSettingI(kSection, "DenoiserCore");
			gSettings.filterStep = TheSettingManager->GetSettingI(kSection, "FilterStep");
			gSettings.depthTolerance = TheSettingManager->GetSettingF(kSection, "DepthTolerance");
			gSettings.exteriorLampStop = TheSettingManager->GetSettingF(kSection, "ExteriorLampStop");
			gSettings.startOffset = TheSettingManager->GetSettingF(kSection, "StartOffset");
			gSettings.flashlightStop = TheSettingManager->GetSettingF(kSection, "FlashlightStop");
			gSettings.startOffsetPerUnit = TheSettingManager->GetSettingF(kSection, "StartOffsetPerUnit");
			gSettings.lampStop = TheSettingManager->GetSettingF(kSection, "LampStop");
			gSettings.lampModelDistance = TheSettingManager->GetSettingF("Shaders.ShadowsInteriors.Forward", "LampModelDistance");
			gSettings.mainContactShadows = TheSettingManager->GetSettingF("Shaders.ShadowsInteriors.Main", "ContactShadows");
			gSettings.contactShadows = TheSettingManager->GetSettingF(kSection, "ContactShadows");
			gSettings.contactLength = TheSettingManager->GetSettingF(kSection, "ContactLength");
			gSettings.lampRadius = TheSettingManager->GetSettingF(kSection, "LampRadius");
			gSettings.invisibleLightRadius = TheSettingManager->GetSettingF(kSection, "InvisibleLightRadius");
			gSettings.physicalLampScale = TheSettingManager->GetSettingF(kSection, "PhysicalLampScale");
			gSettings.physicalLampMin = TheSettingManager->GetSettingF(kSection, "PhysicalLampMin");
			gSettings.physicalLampMax = TheSettingManager->GetSettingF(kSection, "PhysicalLampMax");
			gSettings.physicalLampUnknown = TheSettingManager->GetSettingF(kSection, "PhysicalLampUnknown");
			gSettings.physicalLampPerReach = TheSettingManager->GetSettingF(kSection, "PhysicalLampPerReach");
			gSettings.denoiserHistory = TheSettingManager->GetSettingF(kSection, "DenoiserHistory");
			gSettings.denoiserMaxRadius = TheSettingManager->GetSettingF(kSection, "DenoiserMaxRadius");
			gSettings.denoiserStabilize = TheSettingManager->GetSettingF(kSection, "DenoiserStabilize");
			gSettings.filterDepthSigma = TheSettingManager->GetSettingF(kSection, "FilterDepthSigma");
			gSettings.filterNormalPower = TheSettingManager->GetSettingF(kSection, "FilterNormalPower");
			gSettings.denoiseHistory = TheSettingManager->GetSettingF(kSection, "DenoiseHistory");
		}
		return gSettings;
	}

	// ActorsFromCubeMaps applies only while the traced scene has no people: with the RT core's posed actors in it (RtCore::Actors(),
	// mask 0x20, which the lamp rays' masks keep) people cast traced shadows and their cube-map layer is neither read nor redrawn.
	inline bool ActorsFromCubeMaps() {
		return !RtCore::Actors() && SyncSettings().actorsFromCubeMaps;
	}

	// UNOFFICIAL 2026-11-11 BUG FIX (RTX bench: Enabled switched to 0 while the game ran, the helper's lamp passes kept running every
	// frame). Enabled was read once, in Initialize (RtEnabled: the shaders' POINT_SHADOW_RT is a startup choice), and the per-frame switch
	// was Live alone. Now Enabled is also read every frame wherever Live is: off = nothing submitted, Wants false, no trace before the
	// world, the cube maps drawn and read again (exactly Live false, plus the capsule pass may take the buffer); on again = traced again
	// from the next frame. Coming on when it was off at startup still needs the restart (the shaders).
	// (2026-11-15 RT master switches) and not while RtCore::Gated (RTInteriors / RTExteriors off for this space): exactly Enabled switched off,
	// indoors and outdoors (Exteriors) alike, without touching the setting
	inline bool EnabledNow() { return SyncSettings().enabled && !RtCore::Gated(); }
	inline bool LiveNow() { return EnabledNow() && SyncSettings().live; }

	inline bool CompiledIn = false;			// POINT_SHADOW_RT in the object shaders (fixed at startup)
	// UNOFFICIAL 2026-11-15 (docs/next/FD-NATIVEFIX.md): some lit shader's Interior record loaded only without the read (ShaderManager::
	// LoadShader's last level, POINT_SHADOW_RT 0): its objects see people's lamp shadows only in the maps, so CapsuleShadows::DropActors is held off
	inline bool ReadDropped = false;
	// UNOFFICIAL 2026-10-31 CapsuleShadows (core/CapsuleShadows.h): a second writer of the same buffer, a D3D9 pass (people's capsules and
	// contact shadows), no RT needed. RtEnabled: the RT section on at startup with the RT core's interface (the RT path may trace);
	// ScreenCompiledIn: [Shaders.ShadowsInteriors.Capsules] Enabled at startup. ScreenSourceFrame: this frame's buffer is the pass's
	// (set in Submit: the pass is wanted and the RT path is not running).
	inline bool RtEnabled = false, ScreenCompiledIn = false, ScreenSourceFrame = false;
	inline bool ScreenWants() {
		const CachedSettings& s = SyncSettings();
		return ScreenCompiledIn && !TheShaderManager->GameState.isExterior && (s.capsules || s.capsulesContact);
	}
	inline char Status[200] = "not checked yet";

	// The trace passes' uniform block (RtLampTrace / Many / Restir .comp, std140, 272 bytes); the lamps are in the lamp table image.
	// Every variant reads jitter at vec4 15: the shaders without ManyLights declare the 6 vec4s before it as manyUnused[6] (2026-11-06:
	// RtLampTrace.comp had [7] from 120cb59d to e66e766b, so its AlphaTest read 0). The static_asserts below pin those offsets.
	struct PassConstants {
		float size[4], forward[4], right[4], up[4], origin[4], params[4], params2[4];
		float flags[4];							// x: OneSided (diagnostic), y: lamps a pixel traces (LampsPerPixel 1-3), z: Interleave, w: its phase
		float mask[4];							// Exteriors: x EdgeFade, y LampReachMask (TESR_PointShadowNear.y, .z)
		// UNOFFICIAL 2026-10-31 ManyLights' fields (RtLampTraceMany / Restir); the other variants skip them as manyUnused[6] but read jitter
		float many[4];							// x reservoirs, y history frames, z spatial radius, w 1 = history valid
		float reproject[4][4];					// scene-space point -> the previous trace's clip space (Reproject)
		float many2[4];							// x frame number, y history depth tolerance
		float jitter[4];						// (2026-11-03) xy the depth's jitter (TAAEffect::DepthJitterUV, screen uv), every variant
		// UNOFFICIAL 2026-11-04 RenderScale < 1 (docs/next/RT-RENDERSCALE.md), ManyLights' two variants: xy the result / history images'
		// full size. Reproject's uv is pre-scaled into the previous trace's rect of the full-size images (Submit), so the history texel
		// is uv x this (not x size, the rect's); the history is only used at the same scale, so that rect is this frame's (size.xy).
		// (2026-11-07) z MovingCasterHistory (frames of history where people's shadow is or was), w the people's mask (0x60)
		float rect[4];
		// UNOFFICIAL 2026-11-07 (rtgap-tess; RtTessContact.h, RtContact.glsl) every variant: slack (the bumps' Strength, FadeStart, FadeEnd: the
		// rays start that much further off the surface); RtLampTrace's variants only: ContactShadows' march and its gate
		float slack[4], contact[4], contactGate[4];
	};
	static_assert(sizeof(PassConstants) <= 512, "RtCore: 512 bytes of constants a pass");
	static_assert(offsetof(PassConstants, many) == 9 * 16 && offsetof(PassConstants, jitter) == 15 * 16 && offsetof(PassConstants, rect) == 16 * 16,
		"RtLampShadows: the shaders' blocks (RtLampTrace.comp manyUnused[6], RtLampTraceMany / Restir) expect many at vec4 9, jitter 15, rect 16");

	// UNOFFICIAL 2026-11-07 SameFrame ([Shaders.ShadowsInteriors.RT] SameFrame, on; docs/next/FORK-RT-LAMPS.md "Same-frame lamp shadows"):
	// RtLampPrimary.comp's block (std140; rt_layout_check.py checks it). Before the world draw there is no depth buffer of this frame: the
	// helper's own camera rays through this frame's scene write the lamp trace's depth and normals, then the trace runs as usual, all in
	// the frame's first exchange (RtCore::ExchangeEarly), and this frame's draws read this frame's result.
	struct PrimaryConstants {
		float size[4], forward[4], right[4], up[4], origin[4];	// as PassConstants
		float jitter[4];						// xy the depth's jitter (screen uv), z 1 = alpha-tested surfaces tested (the atlas)
		float masks[4];							// x every instance but people, y people (0x20 actors, 0x40 the player's parts)
	};
	static_assert(sizeof(PrimaryConstants) == 7 * 16, "RtLampPrimary.comp's block: 7 vec4s");

	// This frame's lamps (Submit, from PointShadowForward::Publish) for Record
	// stop: past the lamp's own glowing part (0 none); intensity: luminance x dimmer (the per-pixel ranking); radius: the game's (Spec.r)
	// light: the ShadowSceneLight (ManyLights' id map; never dereferenced from here)
	// size (2026-11-07 ShadowDenoiser's PhysicalLampSize): the radius of the lamp's own glowing part (its bulb, globe, sconce glass: the
	// LampFixtures glow mesh at its light), 0 = none known (an invisible light, an outdoor lamp)
	struct SlotLamp { int slot; D3DXVECTOR3 position; float reach; float fade; float stop; float intensity; float radius; const void* light = nullptr; float size = 0.0f; };
	inline SlotLamp Lamps[ManyIds] = {};
	inline int LampCount = 0;
	inline bool LampsThisFrame = false;

	// Which lamps are in the trace (v4, 2026-10-29): every published shadow lamp in cube slots 0-62 (MaxLamps caps it); each pixel then
	// traces the ones that light it most. (v3 traced 9 lamps everywhere, picked by how many draws used them: Vault 21's 64 shadow lamps
	// needed more.) TracedMap: which cube slots the newest result's table held, so the draws only look up lamps it can have.
	inline constexpr int MapSlots = 64;
	inline int PendingMap[MapSlots];		// this frame's table: cube slot -> the slot (in the table) or -1
	inline int TracedMap[MapSlots];		// the newest result's

	// The camera of the frame the newest result was traced for (Record) and whether it exists
	struct TracedCamera { D3DXMATRIX view; D3DXVECTOR3 location;	// location: the traced frame's eye in world space
		 float p11, p22, farZ; bool valid; float sx = 1.0f, sy = 1.0f, jx = 0.0f, jy = 0.0f; };	// sx, sy (2026-11-03): the RenderRect scale it was
		// traced at; jx, jy: the depth's jitter then (screen uv)
	inline TracedCamera Traced = {};
	inline TracedCamera Pending = {};

	// Per draw
	inline float Mode = 0.0f;				// c215.x: 0 cube maps, 1 traced, 2 compare view, 3 coverage view, 4 one lamp (DebugView 3)
	inline float DebugLamp = 0.0f;			// c217.z: DebugView 3's lamp (cube slot)
	inline int MaxLamps = TableSlots;		// lamps in the table
	inline float Reproject[4][4] = {};		// c206-c209
	inline float RtConstant[4] = {};		// c215
	inline float Uploaded[7][4] = {};
	inline bool UploadedValid = false;

	inline int imageDepth = -1, imageNormals = -1, imageResult = -1, imageTable = -1, shader = -1;
	// UNOFFICIAL 2026-11-07 SameFrame: RtLampPrimary.spv; SameFrameTraced: this frame's result was traced before the world draw (TraceBeforeWorld),
	// so RtCore::Frame does not trace the lamps again; InPrimary: Record runs for TraceBeforeWorld (the camera rays stand in for the depth)
	inline int primaryShader = -1;
	inline UInt32 SameFrameTracedAt = 0xFFFFFFFF;	// TheFrameRateManager->FrameNumber of the last trace before the world
	inline bool InPrimary = false;
	inline bool SameFrameTraced() { return SameFrameTracedAt == TheFrameRateManager->FrameNumber; }
	inline UInt32 SameFrames = 0, LateFrames = 0;	// traces before the world / after it (a frame late), for the log
	inline bool SameFrameOn() { return primaryShader >= 0 && SyncSettings().sameFrame; }
	inline int imageAlphaStandIn = -1;	// (2026-11-03 rtalpha) 1 x 1 R16F: the alpha atlas binding when the core has no atlas (jitter.z 0)
	// the alpha atlas when the core tests alpha (RtCore::AlphaTested), else the stand-in; Record sets jitter.z to match
	inline int AlphaImage() {
		const int atlas = RtCore::AlphaAtlasImage();
		if (RtCore::AlphaTested() && atlas >= 0) return atlas;
		return imageAlphaStandIn >= 0 ? imageAlphaStandIn : imageDepth;	// (no stand-in: any image; jitter.z 0, never read)
	}
	inline bool AlphaOn() { const int atlas = RtCore::AlphaAtlasImage(); return RtCore::AlphaTested() && atlas >= 0; }
	inline int imageRaw = -1, filterShader = -1;
	// UNOFFICIAL 2026-11-07 ShadowDenoiser ([Shaders.ShadowsInteriors.RT] ShadowDenoiser, needs a restart; docs/next/RT-DENOISER.md): the
	// DenoiseLamps lamps that matter most on screen are traced with ONE ray each at every pixel they light, aimed at their physical size
	// (RtLampTraceSigma.spv: visibility + the penumbra width per lamp into imageSigma, stacked), then the helper's RT shadow denoiser
	// (a pass of RtShadowDenoise.spv: temporal + penumbra-sized blur + stabilization) writes their visibility into the result's entries.
	// The other lamps are traced as before. Filter, Denoise and Interleave stand aside meanwhile.
	inline int imageSigma = -1, sigmaShader = -1, denoiseShader = -1, DenoiserLayers = 0;
	inline RtShadowDenoise::Layers DenoiseLayers;
	inline RtShadowDenoise::View DenoiseView;		// the camera of the last denoised frame (its history's)
	inline UInt32 DenoisedFrames = 0;
	inline bool DenoiserReady() { return imageSigma >= 0 && sigmaShader >= 0 && denoiseShader >= 0 && DenoiserLayers > 0; }	// Filter: the trace writes imageRaw, RtLampFilter.comp imageResult
	// UNOFFICIAL 2026-10-29 Denoise: RtLampTraceSplit.spv also writes ranks 0 and 1 apart (visibility, cube slot) for the shared
	// RtDenoise (run per rank with the slot as its id); RtLampRepack.frag writes the result again with them (RepackTexture -> s15)
	inline int imageSplit[4] = { -1, -1, -1, -1 }, splitShader = -1;	// vis0, vis1, id0, id1 (R32F)
	inline IDirect3DTexture9* SplitTexture[4] = {};
	inline IDirect3DSurface9* SplitSurface[4] = {};
	inline IDirect3DTexture9* DenoisedTexture[2] = {};
	inline IDirect3DSurface9* DenoisedSurface[2] = {};
	inline IDirect3DTexture9* RepackTexture = nullptr;
	inline IDirect3DSurface9* RepackSurface = nullptr;
	inline bool SplitThisFrame = false, UseRepacked = false;
	// UNOFFICIAL 2026-10-29 Exteriors ([Shaders.ShadowsInteriors.RT] Exteriors, off): outdoors at night the lamps of the screen-space
	// lamp mask (ShadowManager's shadow lamps + tracked lamps) go into the table and RtLampTraceExterior.spv writes the mask itself
	// (traced visibility instead of cube maps); ApplyExteriorMask puts it in the shadow buffer's green (PointShadows.fx's output).
	inline int imageMask = -1, exteriorShader = -1;
	inline IDirect3DTexture9* MaskTexture = nullptr;
	inline IDirect3DSurface9* MaskSurface = nullptr;
	inline bool ExteriorFrame = false, MaskThisFrame = false, ExteriorLive = false;
	// UNOFFICIAL 2026-10-30 ExteriorForward ([Shaders.ShadowsInteriors.RT] ExteriorForward, off, needs a restart): outdoors the lamps'
	// shadows inside each object's own lighting, as indoors: the lit pixel shaders get an outdoor record with INTERIOR_SHADOWS +
	// POINT_SHADOW_RT_ONLY (ShaderManager::LoadShader, PointShadowForward::ExteriorRecords), the table holds ShadowManager's shadow
	// lamps by their index (PointShadowForward::PublishExterior gives the draws the same ids) and the per-pixel trace runs as indoors.
	inline bool ExteriorForwardFrame = false;
	// UNOFFICIAL 2026-10-30 the land (TerrainTemplate TERRAIN_LAMP_RT): each slot's world position in the traced frame (w 1 = traced),
	// matched there by position (outdoor slots are ShadowLights indices, which may change order from frame to frame)
	inline D3DXVECTOR4 TracedLampWorld[TableSlots] = {};
	inline bool ExteriorForwardOn() { return SyncSettings().exteriorForward; }
	// UNOFFICIAL 2026-10-30 Flashlight ([Shaders.ShadowsInteriors.RT] Flashlight, off): the flashlight's (Pip-Boy light's) shadow traced
	// (RtFlashTrace.comp, 1 lit / 0 blocked, screen space); Flashlight's shadow pass reads it instead of its shadow map
	// (FlashlightShadowsRT.frag), and the shadow map is not drawn meanwhile.
	inline int imageFlash = -1, flashShader = -1;
	// UNOFFICIAL 2026-11-07 the first-person model's lamps (a tester's red patches on the gun outdoors, ExteriorForward): the arms, the gun and
	// the Pip-Boy are never in the traced scene, so their lookup never matches and a lamp with no map to fall back to (outdoors, ManyLights'
	// lamps without one) lit them fully however blocked (a red neon lamp inside its sign). RtLampEye.comp traces the table's lamps from the
	// eye (a few rays over each lamp's disc, the trace's own masks without people); NVR reads the 256 values back two frames later (a ring of
	// three system-memory copies: no stall) and keys them by lamp, and the first-person draws take that visibility for those lamps
	// (PointShadowForward::SetForPass: slot -2 - v).
	static constexpr int EyeSlots = 6;
	inline int imageEye = -1, eyeShader = -1;
	inline IDirect3DTexture9* EyeTexture = nullptr;
	inline IDirect3DSurface9* EyeSurface = nullptr;
	inline IDirect3DSurface9* EyeSys[EyeSlots] = {};
	struct EyeSnapshot { UInt32 frame = 0; UInt32 issued = 0; bool pending = false; int count = 0; int slot[ManyIds] = {}; const void* light[ManyIds] = {}; };
	inline EyeSnapshot EyeRing[EyeSlots];
	// UNOFFICIAL 2026-11-09 (rt-review; docs/next/RT-PT-REVIEW-2026-11-09.md R2) the lamp slots of the eye pass whose answer EyeSurface holds NOW.
	// RtCore::CopyOut only queues its copy (the core carries it out after the helper's frame), so a readback issued while recording
	// fetches the PREVIOUS eye pass's answer. It was stamped with this frame's slots: a lamp that changed slot got another lamp's
	// visibility, and the first readback read a surface nothing had written. The readback now takes the slots (and frame) of the pass
	// it really holds; frame: that pass's (the answer's age), issued: when the readback was asked for.
	inline EyeSnapshot EyeHeld;
	inline bool EyeHeldValid = false;
	inline UInt32 EyeRecorded = 0, EyeVisFrame = 0, EyeReads = 0;
	inline std::unordered_map<const void*, float> EyeVis;
	inline bool EyeWanted() { return Player && Player->IsDrawnFirstPerson(); }
	// Non-blocking readback (D3DLOCK_DONOTWAIT + 6-slot ring): never stalls DXVK waiting for the GPU inside RenderWorldSceneGraphHook.
	inline void ReadEye() {
		const UInt32 now = TheFrameRateManager->FrameNumber;
		for (int i = 0; i < EyeSlots; i++) {
			EyeSnapshot& s = EyeRing[i];
			if (!s.pending || now - s.issued < 3 || !EyeSys[i]) continue;
			D3DLOCKED_RECT lock;
			const HRESULT hr = EyeSys[i]->LockRect(&lock, nullptr, D3DLOCK_READONLY | D3DLOCK_DONOTWAIT);
			if (hr == D3DERR_WASSTILLDRAWING) continue;	// still in flight on the GPU: check again next frame without stalling
			s.pending = false;
			if (FAILED(hr)) continue;
			const float* v = (const float*)lock.pBits;
			if (s.frame >= EyeVisFrame) {
				EyeVis.clear();
				for (int k = 0; k < s.count; k++) {
					const float x = v[s.slot[k]];
					EyeVis[s.light[k]] = x >= 0.0f && x <= 1.0f ? x : 1.0f;
				}
				EyeVisFrame = s.frame;
				if (EyeReads++ % 1800 == 0) Logger::Log("UNOFFICIAL RT lamp shadows: first-person lamps from the eye: %d lamp(s) read back (frame %u)", s.count, s.frame);
			}
			EyeSys[i]->UnlockRect();
		}
	}
	// How much of this lamp the eye sees (the first-person model's shadow for it); false: no recent answer (then as before)
	inline bool EyeVisibility(const void* light, float& v) {
		if (!light || EyeVis.empty() || TheFrameRateManager->FrameNumber - EyeVisFrame > 8) return false;
		auto found = EyeVis.find(light);
		if (found == EyeVis.end()) return false;
		v = found->second;
		return true;
	}
	inline IDirect3DTexture9* FlashTexture = nullptr;
	inline IDirect3DSurface9* FlashSurface = nullptr;
	inline bool FlashThisFrame = false, FlashLive = false;
	// 2026-11-04: never wanted any more. Its only reader was the old screen-space flashlight's shadow pass, gone with it (the deferred light
	// reads the flashlight's shadow map, always drawn while it is on); the trace is left in place, idle.
	inline bool FlashWanted() { return false; }
	// UNOFFICIAL 2026-10-31 ManyLights ([Shaders.ShadowsInteriors.RT] ManyLights, off, needs a restart; docs/next/RT-MANY-LIGHTS.md):
	// indoors every lamp a draw used goes into the table (the cube-slot lamps at their slot, the others at ids 64+, noted by
	// PointShadowForward::SetForPass), and RtLampTraceMany.spv traces each pixel's two strongest exactly and all its other lamps as one
	// reservoir-sampled ratio R (reused over neighbours and frames); a draw's lamp that is not one of the two takes R. The result's
	// packing differs (unit 4096: ids 0-254): the draws get the unit in c217.w.
	inline int imageHistory[2] = { -1, -1 }, manyShader = -1;
	// UNOFFICIAL 2026-10-31 ManyLightsOneRay (RtLampTraceRestir.comp): one shadow ray a pixel; its lamp ids + counts history pair and
	// ObjectMotion's buffer (made at the helper's start with ManyLights and ManyLightsOneRay on)
	inline int imageHistoryIds[2] = { -1, -1 }, imageMotion = -1, restirShader = -1;
	inline bool TracedOneRay = false;		// the history pair holds the one-ray variant's (V0 V1 R) rather than RtLampTraceMany's R
	inline bool OneRayReady() { return restirShader >= 0 && imageHistoryIds[0] >= 0 && imageHistoryIds[1] >= 0 && imageMotion >= 0; }
	inline UInt32 MotionFrames = 0;			// one-ray traces that had ObjectMotion's buffer (the log)
	inline int HistoryParity = 0;
	inline bool TracedMany = false;			// the newest result is in the ManyLights packing (and the history pair holds its R)
	struct ManyId { int id; float reach; };
	inline std::unordered_map<const void*, ManyId> PendingIds, TracedIds;	// light -> id: this frame's table / the newest result's
	inline int ExtraCount = 0;				// lamps noted at ids 64+ this frame
	inline int RefusedCount = 0;			// lamps the draws used past ManyLightsMax this frame (no id: cube map or unshadowed)
	inline UInt32 ManyTraces = 0, ManyLogCell = 0, ManyCellTraces = 0;	// the collected-lamps log (Record)
	inline bool ManyNoting = false;			// this frame's draws note their lamps (Submit: ManyLights on, indoors)
	inline bool ManyReady() { return CompiledIn && manyShader >= 0 && imageHistory[0] >= 0 && imageHistory[1] >= 0; }
	// UNOFFICIAL 2026-11-03 (rtext) ExteriorManyLights: outdoors with ExteriorForward the same packing (2 exact lamps a pixel + R, the traced
	// share of all the others): a lamp that is not one of a pixel's 2 strongest takes R instead of staying lit (Novac: the walkway lamps were
	// never a pixel's 2 strongest, rtlamp-31..35). ExteriorSubmit: SubmitExterior's Submit is running.
	inline bool ExteriorSubmit = false;
	inline bool ExteriorManyOn() { return SyncSettings().exteriorManyLights; }
	inline bool ManyOn() {
		if (!ManyReady()) return false;
		if (TheShaderManager->GameState.isExterior) return ExteriorSubmit && ExteriorManyOn();
		return SyncSettings().manyLights;
	}
	// c217.w: 1 / the packing unit of the result the draws read
	inline float PackingInverse() { return TracedMany ? 1.0f / 4096.0f : 1.0f / 1024.0f; }
	// SetForPass, ManyLights: the newest result's id for this light (-1 none) and its reach
	inline int ManyIdOf(const void* light, float* reach = nullptr) {
		if (!TracedMany || Mode <= 0.0f) return -1;
		auto found = TracedIds.find(light);
		if (found == TracedIds.end()) return -1;
		if (reach) *reach = found->second.reach;
		return found->second.id;
	}
	// SetForPass, ManyLights: a draw's point light into the next trace's table (once a frame each; its data copied now)
	// (2026-11-07) SameFrame: the trace runs before this frame's draws note their lamps, so the lamps LAST frame's draws noted are carried
	// into this frame's table (Submit, same ids: ManyLightsOneRay's id history stays valid); a lamp drawn for the first time is noted for
	// the next frame's table and takes R / its cube map this frame (TracedIds has no id for it). NotedLights: noted this frame.
	inline std::unordered_map<const void*, int> NotedLights;
	inline SlotLamp Carried[ManyIds] = {};
	inline int CarriedCount = 0;
	inline UInt32 CarriedFrame = 0xFFFFFFFF;
	inline bool Noting(const void* light) {
		if (!ManyNoting || NotedLights.count(light)) return false;
		auto found = PendingIds.find(light);
		return found == PendingIds.end() || found->second.id >= 64;	// a cube-slot lamp is in the table anyway; -1: refused once already
	}
	inline void NoteLamp(const void* light, const SlotLamp& data) {
		if (!Noting(light)) return;
		NotedLights.emplace(light, 1);
		if (PendingIds.count(light)) {	// carried from last frame (SameFrame): its data refreshed for the next carry, its id kept
			for (int i = 0; i < LampCount; i++)
				if (Lamps[i].light == light) { const int id = Lamps[i].slot; Lamps[i] = data; Lamps[i].slot = id; Lamps[i].light = light; break; }
			return;
		}
		const int limit = (std::min)((std::max)(SyncSettings().manyLightsMax, 64), ManyIds);
		if (64 + ExtraCount >= limit || LampCount >= ManyIds) {
			PendingIds.emplace(light, ManyId{ -1, data.reach });	// counted once (ManyIdOf: -1, no id)
			RefusedCount++;
			return;
		}
		const int id = 64 + ExtraCount++;
		Lamps[LampCount] = data;
		Lamps[LampCount].slot = id;
		Lamps[LampCount].light = light;
		LampCount++;
		PendingIds.emplace(light, ManyId{ id, data.reach });
	}
	inline IDirect3DTexture9* TableTexture = nullptr;		// the lamp table as the GPU sees it (copied into imageTable each frame)
	inline IDirect3DSurface9* TableSurface = nullptr;
	inline IDirect3DTexture9* TableStaging = nullptr;		// written by the CPU (system memory), UpdateSurface into TableTexture
	inline IDirect3DTexture9* ResultTexture = nullptr;
	inline IDirect3DSurface9* ResultSurface = nullptr;
	inline IDirect3DTexture9* NeutralStage15 = nullptr;
	inline ID3D9NvrExtPipeline* RepackPipeline = nullptr;
	inline bool RepackTried = false;
	inline ID3D9NvrExtPipeline* CombinePipeline = nullptr;
	inline bool CombineTried = false;
	inline RtDenoise::Denoiser* LampDenoiser[2] = {};
	inline UINT TextureWidth = 0, TextureHeight = 0;
	inline UInt32 FramesTraced = 0;

	// Our part of the instance mask (MaskHook below): lamp glass and glow meshes (LampFixtures::LampPart), the rest of a
	// lamp model listed in the cell (fixtures, shades, chandeliers, fans); 0 = the core's own (land / object).
	inline UInt32 InstanceMask(NiGeometry* geometry, bool actor) {
		if (actor || !geometry || TheShaderManager->GameState.isExterior) return 0;
		if (LampFixtures::LampPart(geometry)) return MaskGlass;
		if (LampFixtures::ModelIndexOf(geometry) >= 0 || LampFixtures::FixtureIndexOf(geometry) >= 0) return MaskLampModel;
		return 0;
	}

	// RenderManager, right after DxvkCompute::Initialize and before any shader is loaded: decides POINT_SHADOW_RT for the session.
	inline void Initialize() {
		CompiledIn = false;
		RtEnabled = false;
		for (int i = 0; i < MapSlots; i++) PendingMap[i] = TracedMap[i] = -1;
		ID3D9NvrExtRt* rt = nullptr;
		ID3D9NvrExt* ext = DxvkCompute::Extension();
		const CachedSettings& cfg = SyncSettings();
		if (!cfg.enabled)
			strcpy_s(Status, "off ([Shaders.ShadowsInteriors.RT] Enabled false at startup)");
		else if (!cfg.forwardEnabled)
			strcpy_s(Status, "off: needs the per-object lamp shadows ([Shaders.ShadowsInteriors.Forward] Enabled)");
		else if (!ext || FAILED(ext->QueryInterface(__uuidof(ID3D9NvrExtRt), (void**)&rt)) || !rt)
			strcpy_s(Status, "off: needs Vegas Shaders DXVK with the RT core (patch 0028)");
		else {
			rt->Release();
			CompiledIn = true;
			RtEnabled = true;
			strcpy_s(Status, "lamp shaders compiled to read traced lamp shadows (used once the RT helper runs)");
		}
		if (cfg.enabled) Logger::Log("UNOFFICIAL RT lamp shadows: %s", Status);
		// UNOFFICIAL 2026-10-31 CapsuleShadows: the same shader reader (POINT_SHADOW_RT), its buffer from a D3D9 pass (any GPU)
		ScreenCompiledIn = cfg.capsulesEnabled && cfg.forwardEnabled;
		if (ScreenCompiledIn) CompiledIn = true;
		if (cfg.capsulesEnabled)
			Logger::Log("UNOFFICIAL CapsuleShadows: %s", ScreenCompiledIn ? "lamp shaders compiled to read the capsule and contact shadows (POINT_SHADOW_RT)" :
				"off: needs the per-object lamp shadows ([Shaders.ShadowsInteriors.Forward] Enabled)");
	}

	inline const D3DXVECTOR4* Constant(const char* name) {
		auto found = TheShaderManager->FindConstant(name);
		return found == TheShaderManager->ConstantsTable.end() ? nullptr : found->second;
	}
	inline IDirect3DBaseTexture9* Texture(const char* name) {
		auto found = TheTextureManager->TextureNames.find(name);
		return found == TheTextureManager->TextureNames.end() || !found->second ? nullptr : *found->second;
	}

	// PointShadowForward::Publish, once a frame indoors after the slots are known (before the world draws): this frame's lamps for
	// the trace, and the reprojection into the newest result for this frame's draws.
	inline void Aim(bool rtSource);
	inline void Submit(const SlotLamp* lamps, int count) {
		// (2026-11-07) SameFrame + ManyLights: at the frame's first Submit, the lamps last frame's draws noted (ids 64+) are kept for this
		// frame's table (the trace runs before this frame's draws note theirs)
		if (CarriedFrame != TheFrameRateManager->FrameNumber) {
			CarriedFrame = TheFrameRateManager->FrameNumber;
			CarriedCount = 0;
			if (SameFrameOn())
				for (int i = 0; i < LampCount; i++)
					if (Lamps[i].slot >= 64 && Lamps[i].light && NotedLights.count(Lamps[i].light)) Carried[CarriedCount++] = Lamps[i];
			NotedLights.clear();
			// UNOFFICIAL 2026-12-09 (audit): on a camera cut (load, teleport, door) the last result is dropped, as for the gate below: the
			// first frame's draws reprojected into the old scene's result (capsules, and RT with SameFrame off). Here, at the frame's first
			// Submit only, so a later Submit of the same frame never drops this frame's own (SameFrame) result.
			if (TheShaderManager->GameState.isCameraCut || (TemporalBackbone::Shared() && !TemporalBackbone::CameraContinuous()))
				Traced.valid = false;
		}
		Mode = 0.0f;
		LampCount = 0;
		LampsThisFrame = false;
		PendingIds.clear();
		RefusedCount = 0;
		ExtraCount = 0;
		ManyNoting = false;
		ScreenSourceFrame = false;
		// UNOFFICIAL 2026-11-15 RT master switches: a result traced before the gate shut is never reprojected after it opens again (another
		// place, minutes ago): the first frames after use the cube maps until this frame's (SameFrame) or the next trace
		if (RtCore::Gated()) Traced.valid = false;
		if (!CompiledIn) return;
		const CachedSettings& cfg = SyncSettings();
		MaxLamps = (std::min)((std::max)(cfg.maxLamps, 0), TableSlots);
		const bool live = LiveNow();	// (2026-11-11) Enabled and Live, both read now
		const bool many = ManyOn() && live;
		// The table: every published lamp in cube slots 0-62, in NVR's order (its ranking), up to MaxLamps
		for (int i = 0; i < MapSlots; i++) PendingMap[i] = -1;
		for (int i = 0; i < count && LampCount < MaxLamps; i++)
			if (lamps[i].slot >= 0 && lamps[i].slot < TableSlots) {
				PendingMap[lamps[i].slot] = lamps[i].slot;
				Lamps[LampCount++] = lamps[i];
				if (many && lamps[i].light) PendingIds.emplace(lamps[i].light, ManyId{ lamps[i].slot, lamps[i].reach });
			}
		ManyNoting = many;
		if (many && CarriedCount > 0 && SameFrameOn()) {	// (2026-11-07) last frame's noted lamps, their ids kept; new notes after them
			const int limit = (std::min)((std::max)(SyncSettings().manyLightsMax, 64), ManyIds);
			int top = 63, kept = 0;
			for (int i = 0; i < CarriedCount; i++) {
				const SlotLamp& l = Carried[i];
				if (LampCount >= ManyIds || l.slot >= limit || PendingIds.count(l.light)) continue;	// (now in a cube slot: there already)
				Lamps[LampCount++] = l;
				PendingIds.emplace(l.light, ManyId{ l.slot, l.reach });
				top = (std::max)(top, l.slot);
				kept++;
			}
			// lamps come and go: the ids climb; near the limit they are given again from 64 (the one-ray id history restarts there once)
			if (top + 8 >= limit && 64 + kept + 8 < limit) {
				int next = 64;
				for (int i = 0; i < LampCount; i++)
					if (Lamps[i].slot >= 64) { Lamps[i].slot = next; PendingIds[Lamps[i].light] = ManyId{ next, Lamps[i].reach }; next++; }
				top = next - 1;
			}
			ExtraCount = top - 63;
		}
		LampsThisFrame = RtEnabled && live;
		// UNOFFICIAL 2026-10-31 CapsuleShadows: the pass writes the buffer when the RT path is not running (no RT GPU, or RT off)
		// (2026-11-11: "RT off" also when Enabled was switched off while the game runs)
		const bool rtSource = RtEnabled && EnabledNow() && RtCore::Running();
		if (!rtSource && ScreenWants() && count > 0) { ScreenSourceFrame = true; LampsThisFrame = true; }
		Aim(rtSource);
	}

	// The draws' lookup into the newest result: Submit (the result traced last frame, which ManyLights' history also reprojects into)
	// and, with SameFrame, TraceBeforeWorld again once this frame's result is recorded (this frame's camera: only the jitter moves it)
	inline void Aim(bool rtSource) {
		// The newest result: traced last frame (Record moves Pending to Traced once its copy-out is recorded)
		if (!Traced.valid || !ResultTexture || !LampsThisFrame || !(rtSource || ScreenSourceFrame)) return;
		const D3DXMATRIX& v = Traced.view;
		const D3DXVECTOR3 right(v._11, v._21, v._31), up(v._12, v._22, v._32), forward(v._13, v._23, v._33);
		const D3DXVECTOR4& camera = TheRenderManager->CameraPosition;
		// A camera-relative point of this frame, seen from the traced frame's eye (that frame's CameraPosition: the eye is the scene's
		// origin, RtCore::Eye; 2026-10-29: Pointers::Generic::CameraLocation reads ~0 in game, which put the eye at the world origin)
		const D3DXVECTOR3 d(camera.x - Traced.location.x, camera.y - Traced.location.y, camera.z - Traced.location.z);
		const float rows[3][3] = { { right.x, up.x, forward.x }, { right.y, up.y, forward.y }, { right.z, up.z, forward.z } };
		for (int i = 0; i < 3; i++) {
			Reproject[i][0] = rows[i][0] * Traced.p11;
			Reproject[i][1] = rows[i][1] * Traced.p22;
			Reproject[i][2] = 0.0f;
			Reproject[i][3] = rows[i][2];
		}
		Reproject[3][0] = D3DXVec3Dot(&d, &right) * Traced.p11;
		Reproject[3][1] = D3DXVec3Dot(&d, &up) * Traced.p22;
		Reproject[3][2] = 0.0f;
		Reproject[3][3] = D3DXVec3Dot(&d, &forward);
		// (2026-11-03) RenderScale < 1: the traced result is in the top-left sx x sy part of its texture: the forward shaders' uv
		// (clip.xy / w x (0.5, -0.5) + 0.5) is scaled into it by the matrix itself (x' = sx x + (sx - 1) w, y' = sy y - (sy - 1) w gives
		// uv' = s uv), no shader change; points past the part read stale texels whose depth code does not match: the cube map.
		// (2026-11-03) and the traced frame's jitter off (its texel at uv shows the ray through uv + j): uv' = s (uv - j), i.e.
		// x' = s x + (s - 1 - 2 s jx) w, y' = s y - (s - 1 - 2 s jy) w. Without it the depth codes missed across whole floors with TAA /
		// FSR / DLSS on (rtpt-rs5 coverage: ~75 % red at RenderScale 1 and 0.67) and the cube maps were used there.
		if (Traced.sx != 1.0f || Traced.sy != 1.0f || Traced.jx != 0.0f || Traced.jy != 0.0f)
			for (int i = 0; i < 4; i++) {
				Reproject[i][0] = Traced.sx * Reproject[i][0] + (Traced.sx - 1.0f - 2.0f * Traced.sx * Traced.jx) * Reproject[i][3];
				Reproject[i][1] = Traced.sy * Reproject[i][1] - (Traced.sy - 1.0f - 2.0f * Traced.sy * Traced.jy) * Reproject[i][3];
			}
		const CachedSettings& cfg = SyncSettings();
		RtConstant[1] = (std::max)(cfg.depthTolerance, 0.004f);	// at least the depth code's step
		RtConstant[2] = log2f((std::max)(Traced.farZ, 2.0f)) / 4095.0f;
		RtConstant[3] = ScreenSourceFrame || ActorsFromCubeMaps() ? 1.0f : 0.0f;	// the capsule / contact buffer: always the darker of it and the lamp's map
		// (2026-11-07) + 1 / the result's width: PointShadowTraced's edge search reads the four neighbours one texel away where a silhouette
		// pixel's own texel holds the other side of the edge (the shaders test w < 0.5 for the flag: the texel stays below 0.5)
		if (TextureWidth > 2) RtConstant[3] += 1.0f / (float)TextureWidth;
		const int debugView = cfg.debugView;
		// DebugView 4 (2026-10-31 ManyLights): R, the other lamps' traced share (x 5)
		Mode = debugView == 1 ? 2.0f : debugView == 2 ? 3.0f : debugView == 3 ? 4.0f : debugView == 4 ? 5.0f : 1.0f;
		DebugLamp = (float)(std::min)((std::max)(cfg.debugLamp, 0), TableSlots - 1);
		RtConstant[0] = Mode;
	}

	// What a draw's light looks up in the traced result (its cube slot, when the newest result's table had it), -1 for its cube map.
	inline float TracedSlot(int cubeSlot) {
		return Mode > 0.0f && cubeSlot >= 0 && cubeSlot < MapSlots && TracedMap[cubeSlot] >= 0 ? (float)cubeSlot : -1.0f;
	}

	// UNOFFICIAL 2026-10-29 SkipTracedCubes ([Shaders.ShadowsInteriors.RT], on): the cost win. A lamp the trace covered last frame
	// keeps the cube map it has (the fallback where the traced frame did not see a point) instead of redrawing it: no redraw for the
	// schedule, moved casters or a moved light. Drawn as before when it has no cube map of its own yet (new lamp, new cell, another
	// light in the slot, another radius, a partial one), and, with ActorsFromCubeMaps on, while people move near it (their shadows
	// come from the cube map). ShadowManager's cube loop asks before drawing slot i.
	inline UInt32 SkippedCubes = 0, SkippedCubesFrames = 0;
	inline bool KeepCube(int slot, const PointShadowSlotState& last, const PointShadowSlotState& now) {
		if (!CompiledIn || ScreenSourceFrame || Mode <= 0.0f || slot < 0 || slot >= MapSlots || TracedMap[slot] < 0) return false;	// (the capsule buffer replaces no map)
		if (!SyncSettings().skipTracedCubes) return false;
		if (!last.valid || last.light != now.light || last.cell != now.cell || last.texture != now.texture ||
			last.radius != now.radius) return false;
		// A partial cube map (CubeFaceViewCull left the out-of-view faces of a people refresh as they were) is only the fallback here;
		// redrawing it for that made a loop: each people refresh is partial again (rtlamp-10: Vault 21 7 refreshes a frame, 8.1 ms)
		if (last.partial && ActorsFromCubeMaps()) return false;
		if (!now.staticCasters && ActorsFromCubeMaps()) return false;
		SkippedCubes++;
		return true;
	}

	// PointShadowForward::SetForPass: slots = the draw's lights' TracedSlot (-1 none).
	inline void SetForPass(const float slots[6], bool force) {
		if (!CompiledIn) return;
		float c[7][4] = {};
		memcpy(c, Reproject, sizeof(Reproject));
		memcpy(c[4], RtConstant, sizeof(RtConstant));
		c[4][0] = Mode;
		memcpy(c[5], slots, 4 * sizeof(float));
		c[6][0] = slots[4]; c[6][1] = slots[5]; c[6][2] = DebugLamp; c[6][3] = PackingInverse();	// z: DebugView 3's lamp; w: the result's packing
		if (force || !UploadedValid || memcmp(c, Uploaded, sizeof(c))) {
			// (outdoors the forward records read it at c200: POINT_SHADOW_RT_ONLY; c206-c209 are the character shadow map's there)
			TheRenderManager->device->SetPixelShaderConstantF(TheShaderManager->GameState.isExterior ? 200 : 206, &c[0][0], 4);
			TheRenderManager->device->SetPixelShaderConstantF(215, &c[4][0], 3);
			memcpy(Uploaded, c, sizeof(c));
			UploadedValid = true;
		}
	}

	// s15 in POINT_SHADOW_RT shaders: the result, or a 1x1 "nothing traced" (depth code 0 never matches) before there is one
	inline IDirect3DBaseTexture9* Stage15Texture() {
		if (Mode > 0.0f && UseRepacked && RepackTexture) return RepackTexture;
		if (Mode > 0.0f && ResultTexture) return ResultTexture;
		if (!NeutralStage15 && SUCCEEDED(TheRenderManager->device->CreateTexture(1, 1, 1, 0, D3DFMT_G32R32F, D3DPOOL_MANAGED, &NeutralStage15, NULL))) {
			D3DLOCKED_RECT lock;
			if (SUCCEEDED(NeutralStage15->LockRect(0, &lock, NULL, 0))) {
				float* texel = (float*)lock.pBits;
				texel[0] = 1023.0f + 1024.0f * 1023.0f; texel[1] = 1023.0f;	// no entries, depth code 0 (never matches)
				NeutralStage15->UnlockRect(0);
			}
		}
		return NeutralStage15;
	}

	// --- The RT core user -----------------------------------------------------------------------------------------------------------
	inline bool Wants() {
		if (RtPathTrace::StandDownRT()) return false;	// UNOFFICIAL 2026-11-11 PTStandDownRT: the path traced picture has its own lamp shadows
		// (2026-11-11) EnabledNow: the live switch (LampsThisFrame already holds it from Submit; asked again here for a frame without a Submit)
		return (RtEnabled && EnabledNow() && !ScreenSourceFrame && !SameFrameTraced() && LampsThisFrame && LampCount > 0 && (!TheShaderManager->GameState.isExterior || ExteriorFrame)) ||
			FlashWanted();
	}

	// Exteriors: ShadowManager, every frame outdoors right after GetNearbyLights: the mask's lamps (the shadow lamps, then the tracked
	// ones) into the table, with the mask's own radius (Spec.r x LightRadiusMult) and weight (luma x dimmer)
	inline void SubmitExterior(ShadowSceneLight* const* shadowLights, int shadowCount, NiPointLight* const* lights, int lightCount) {
		ExteriorFrame = false;
		ExteriorForwardFrame = false;
		const CachedSettings& cfg = SyncSettings();
		const bool forward = CompiledIn && ExteriorForwardOn();
		const bool maskMode = !forward && imageMask >= 0 && exteriorShader >= 0 && cfg.exteriors;
		if (!CompiledIn || (!forward && !maskMode)) { ExteriorLive = false; return; }
		const float mult = TheShaderManager->Effects.ShadowsExteriors->Settings.Interiors.LightRadiusMult;
		// outdoors the lamps' own heads are not told apart from other objects (LampFixtures is the interior cell's list): the rays stop
		// this far short of each light, past a street lamp's or a lantern's own housing
		const float stop = (std::max)(cfg.exteriorLampStop, 0.0f);
		SlotLamp list[TableSlots];
		int n = 0;
		auto add = [&](NiPointLight* light) {
			if (!light || n >= TableSlots) return;
			const D3DXVECTOR3 at(light->m_worldTransform.pos.x, light->m_worldTransform.pos.y, light->m_worldTransform.pos.z);
			for (int i = 0; i < n; i++) if (list[i].position == at) return;
			const float reach = light->Spec.r * mult;
			const float weight = (0.2126f * light->Diff.r + 0.7152f * light->Diff.g + 0.0722f * light->Diff.b) * light->Dimmer;
			if (!(reach > 1.0f) || !(weight > 0.0f)) return;
			list[n] = { n, at, reach, 1.0f, stop, weight, reach };
			n++;
		};
		if (forward) {
			// ExteriorForward: the shadow lamps only (the draws match them by pointer), each by its index in ShadowLights = its slot
			for (int i = 0; i < shadowCount && i < TableSlots; i++) {
				const NiPointLight* light = shadowLights[i] ? shadowLights[i]->sourceLight : nullptr;
				if (!light) continue;
				const float reach = light->Spec.r * mult;
				const float intensity = (0.2126f * light->Diff.r + 0.7152f * light->Diff.g + 0.0722f * light->Diff.b) * light->Dimmer;
				if (!(reach > 1.0f)) continue;
				list[n++] = { i, D3DXVECTOR3(light->m_worldTransform.pos.x, light->m_worldTransform.pos.y, light->m_worldTransform.pos.z),
					reach, 1.0f, stop, (std::max)(intensity, 0.001f), light->Spec.r, shadowLights[i] };	// (rtext: the light, ManyLights' id map)
			}
			ExteriorSubmit = true;
			Submit(list, n);	// keeps the reprojection and Mode: the lamp shaders read the trace as indoors
			ExteriorSubmit = false;
			ExteriorForwardFrame = ExteriorFrame = LampsThisFrame && LampCount > 0;
			ExteriorLive = false;
			return;
		}
		for (int i = 0; i < shadowCount; i++) if (shadowLights[i]) add(shadowLights[i]->sourceLight);
		for (int i = 0; i < lightCount; i++) add(lights[i]);
		Submit(list, n);
		Mode = 0.0f;	// outdoors nothing reads the reprojected result
		ExteriorFrame = LampsThisFrame && LampCount > 0;
		if (!LampsThisFrame) ExteriorLive = false;
	}
	// ShadowManager: skip the outdoor cube maps while the traced mask stands in for them
	inline bool ExteriorReplacing() { return (ExteriorLive || ExteriorForwardFrame) && TheShaderManager->GameState.isExterior && RtCore::Running(); }

	inline void Setup() {
		const UINT w = TheRenderManager->width, h = TheRenderManager->height;
		imageDepth = RtCore::AddImage("NVR RT lamps depth", w, h, NVR_EXT_SHARED_R32F);
		imageEye = RtCore::AddImage("NVR RT lamps from the eye", 256, 1, NVR_EXT_SHARED_R32F);	// (2026-11-07) RtLampEye.comp
		imageNormals = RtCore::AddImage("NVR RT lamps normals", w, h, NVR_EXT_SHARED_RGBA16F);
		imageResult = RtCore::AddImage("NVR RT lamps", w, h, NVR_EXT_SHARED_RG32F);
		imageTable = RtCore::AddImage("NVR RT lamp table", TableWidth, 1, NVR_EXT_SHARED_RG32F);
		imageAlphaStandIn = RtCore::AddImage("NVR RT lamps alpha stand-in", 1, 1, NVR_EXT_SHARED_R16F);	// (2026-11-03 rtalpha)
		// UNOFFICIAL 2026-11-07 ShadowDenoiser: the denoised lamps' signals, DenoiseLamps of them stacked (images stay within 16384 texels)
		// Only allocate the multi-layer SIGMA buffer when a non-ManyLights path can actually use it.
		const CachedSettings& cfg = SyncSettings();
		imageSigma = -1; DenoiserLayers = 0;
		const bool sigmaNeeded = cfg.shadowDenoiser && (!cfg.manyLights || (cfg.exteriorForward && !cfg.exteriorManyLights));
		if (sigmaNeeded) {
			int layers = (std::min)((std::max)(cfg.denoiseLamps, 1), RtShadowDenoise::MaxLayers);
			while (layers > 1 && h * (UINT)layers > 16384) layers--;
			imageSigma = RtCore::AddImage("NVR RT lamps denoiser signal", w, h * layers, NVR_EXT_SHARED_RG16F);
			if (imageSigma >= 0) DenoiserLayers = layers;
		}
		const bool shadowDenoiser = imageSigma >= 0;
		DenoiseView.valid = false;
		DenoiseLayers.Clear();
		// optional images only when asked for at the helper's start (the core holds 32 shared images for every RT effect)
		// (2026-11-07: Denoise not with ShadowDenoiser, which replaces it; Filter's image stays, so ShadowDenoiser false is a live A/B)
		imageRaw = cfg.filter ? RtCore::AddImage("NVR RT lamps unfiltered", w, h, NVR_EXT_SHARED_RG32F) : -1;
		static const char* splitNames[4] = { "NVR RT lamps vis 0", "NVR RT lamps vis 1", "NVR RT lamps id 0", "NVR RT lamps id 1" };
		const bool denoise = !shadowDenoiser && cfg.denoise;
		for (int i = 0; i < 4; i++) imageSplit[i] = denoise ? RtCore::AddImage(splitNames[i], w, h, NVR_EXT_SHARED_R32F) : -1;
		imageMask = cfg.exteriors ? RtCore::AddImage("NVR RT lamps mask", w, h, NVR_EXT_SHARED_R32F) : -1;
		imageFlash = cfg.flashlight ? RtCore::AddImage("NVR RT flashlight", w, h, NVR_EXT_SHARED_R32F) : -1;
		// (2026-11-03 rtext) also for ExteriorManyLights (outdoors with ExteriorForward)
		const bool many = cfg.manyLights || (cfg.exteriorForward && cfg.exteriorManyLights);
		imageHistory[0] = many ? RtCore::AddImage("NVR RT lamps rest history 0", w, h, NVR_EXT_SHARED_RGBA16F) : -1;
		imageHistory[1] = many ? RtCore::AddImage("NVR RT lamps rest history 1", w, h, NVR_EXT_SHARED_RGBA16F) : -1;
		const bool oneRay = many && cfg.manyLightsOneRay;
		imageHistoryIds[0] = oneRay ? RtCore::AddImage("NVR RT lamps ids history 0", w, h, NVR_EXT_SHARED_RGBA16F) : -1;
		imageHistoryIds[1] = oneRay ? RtCore::AddImage("NVR RT lamps ids history 1", w, h, NVR_EXT_SHARED_RGBA16F) : -1;
		// (2026-11-07) also ShadowDenoiser's (the denoiser's history follows each surface's own move)
		imageMotion = oneRay || shadowDenoiser ? RtCore::AddImage("NVR RT lamps motion", w, h, NVR_EXT_SHARED_RGBA16F) : -1;
		TracedMany = false;
	}

	// The lamp table into its GPU texture (scene space = world minus CameraPosition), for the copy into imageTable
	// (2026-11-07) physical: the denoised lamps (ShadowDenoiser) get their glowing part's size x physicalScale as the disc (PhysicalLampSize)
	// UNOFFICIAL 2026-11-12 PhysicalLampSizeAll / PhysicalLampUnknown / PhysicalLampPerReach (all off: exactly the table of before).
	// layers: the denoised lamps (null: none this frame); all: every lamp of the table takes its size, not only the denoised ones;
	// unknown + perReach x the game's radius: the size of a lamp with NO glowing part known (size 0). Why: Forward's InvisibleLightSize
	// is 0 by default, so no lamp's fade is ever negative and InvisibleLightRadius never applied: the game's invisible fill lights (most
	// of a room's lights) were traced as LampRadius (1 unit, a point) and cast hard shadows at every distance, denoised or not.
	struct PhysicalSizes {
		const RtShadowDenoise::Layers* layers = nullptr;
		bool all = false;
		float scale = 1.0f, smallest = 1.0f, largest = 48.0f, unknown = 0.0f, perReach = 0.0f;
	};
	// written (UNOFFICIAL 2026-11-12, Record's "disc radius traced" log line only; null: nothing): ManyIds floats the caller preset; [slot]
	// gets the disc radius put into that lamp's entry (texel 4 slot + 3, .y: the only radius the trace shaders aim a lamp's rays at).
	inline bool WriteTable(const D3DXVECTOR4& camera, float discRadius, float invisibleRadius, const PhysicalSizes* physical = nullptr, float* written = nullptr) {
		IDirect3DDevice9* device = TheRenderManager->device;
		if (!TableTexture) {
			TheTextureManager->InitTexture("TESR_RtLampTable", &TableTexture, &TableSurface, TableWidth, 1, D3DFMT_G32R32F);
			if (!TableTexture) return false;
		}
		if (!TableStaging && FAILED(device->CreateTexture(TableWidth, 1, 1, 0, D3DFMT_G32R32F, D3DPOOL_SYSTEMMEM, &TableStaging, NULL))) {
			TableStaging = nullptr;
			return false;
		}
		D3DLOCKED_RECT lock;
		if (FAILED(TableStaging->LockRect(0, &lock, NULL, 0))) return false;
		float* t = (float*)lock.pBits;
		memset(t, 0, TableWidth * 2 * sizeof(float));		// reach 0 = no lamp
		for (int i = 0; i < LampCount; i++) {
			const SlotLamp& l = Lamps[i];
			if (l.slot < 0 || l.slot >= ManyIds) continue;
			float* e = t + 8 * l.slot;
			e[0] = l.position.x - camera.x; e[1] = l.position.y - camera.y;
			e[2] = l.position.z - camera.z; e[3] = l.reach;
			e[4] = (std::max)(l.intensity, 0.001f); e[5] = (std::max)(l.radius, 1.0f);
			e[6] = l.stop; e[7] = l.fade < 0.0f && invisibleRadius >= 0.0f ? invisibleRadius : discRadius;	// negative fade: an invisible light
			if (physical && l.fade >= 0.0f) {
				// (2026-11-12) its glowing part's size, else (keys above 0 only) the size given to a lamp with none known
				const float size = l.size > 0.0f ? l.size : physical->unknown + l.radius * physical->perReach;
				bool takes = physical->all && size > 0.0f;
				for (int k = 0; !takes && size > 0.0f && physical->layers && k < RtShadowDenoise::MaxLayers; k++) takes = physical->layers->slot[k] == l.slot;
				if (takes) e[7] = (std::min)((std::max)(size * physical->scale, physical->smallest), physical->largest);
			}
			if (written) written[l.slot] = e[7];	// (2026-11-12, the log)
		}
		TableStaging->UnlockRect(0);
		IDirect3DSurface9* staging = nullptr;
		if (FAILED(TableStaging->GetSurfaceLevel(0, &staging))) return false;
		const HRESULT hr = device->UpdateSurface(staging, NULL, TableSurface, NULL);
		staging->Release();
		return SUCCEEDED(hr);
	}

	// UNOFFICIAL 2026-11-11 (log only) one line when a recorded trace starts to cover the RenderScale rect instead of the whole screen grid,
	// by which path, and one when it goes back (8 lines a session at most; a session that starts at the full size says nothing)
	inline void LogTracedSize(UINT tw, UINT th, UINT w, UINT h, bool followed) {
		static int state = -1, logs = 0;
		const int now = tw < w || th < h ? (followed ? 2 : 1) : 0;
		if (now == state) return;
		const bool first = state < 0;
		state = now;
		if ((first && !now) || logs >= 8) return;
		logs++;
		if (now) Logger::Log("UNOFFICIAL Vegas Shaders DXVK: RT lamp shadows traced in the RenderScale rect: %ux%u of %ux%u (scale %.2f x %.2f; %s).", tw, th, w, h,
			(float)tw / (float)w, (float)th / (float)h, followed ? "before the world, FollowRenderScale" : "after the world, on the frame's depth");
		else Logger::Log("UNOFFICIAL Vegas Shaders DXVK: RT lamp shadows traced at the full size again: %ux%u (%s).", w, h,
			InPrimary ? "before the world: FollowRenderScale off or the world not drawn small" : "after the world: a native frame");
	}

	inline void Record(IDirect3DDevice9* Device) {
		if (imageDepth < 0 || imageNormals < 0 || imageResult < 0 || imageTable < 0 || shader < 0) return;
		const UINT w = TheRenderManager->width, h = TheRenderManager->height;
		// (2026-11-03) RenderScale < 1: trace only the frame's top-left RenderRect part (uv = pixel / rect size is the screen's; the
		// depth is read in the rect); the forward shaders read it through Reproject's scaled uv. Off: the whole screen, as before.
		UINT tw = RenderRect::Width(w), th = RenderRect::Height(h);
		// UNOFFICIAL 2026-11-11 FollowRenderScale ([Shaders.ShadowsInteriors.RT], off; RTX bench: "RT lamp shadows traced (1280x720" at
		// RenderScale 0.67). With SameFrame the trace runs BEFORE the world, where RenderRect is not on yet (it begins with the effects), so
		// the camera rays, the trace and the denoiser covered the whole screen grid while the world was drawn at 856x480. On: that trace
		// takes the size the world is about to be drawn at (TAAEffect::WorldDrawnSmall) and its jitter, so a traced texel is a drawn pixel;
		// the result is in the top-left tw x th of its texture and every reader (the forward draws, the deferred lamps, the land) finds it
		// through Reproject, which Aim scales by Traced.sx / sy as it always did for the after-the-world trace of a rect frame. Off, a
		// native frame, or the after-the-world path: nothing here runs.
		const CachedSettings& cfg = SyncSettings();
		bool followed = false;
		D3DXVECTOR2 followedJitter(0.0f, 0.0f);
		if (InPrimary && tw == w && th == h && cfg.followRenderScale) {
			UINT rw = 0, rh = 0;
			if (TAAEffect::WorldDrawnSmall(rw, rh, followedJitter) && rw <= w && rh <= h && (rw < w || rh < h)) { tw = rw; th = rh; followed = true; }
		}
		if (!ResultTexture || TextureWidth != w || TextureHeight != h) {
			if (ResultSurface) { ResultSurface->Release(); ResultSurface = nullptr; }
			if (ResultTexture) { ResultTexture->Release(); ResultTexture = nullptr; }
			Traced.valid = false;
			for (int i = 0; i < MapSlots; i++) TracedMap[i] = -1;
			TheTextureManager->InitTexture("TESR_RtLampShadow", &ResultTexture, &ResultSurface, w, h, D3DFMT_G32R32F);
			TextureWidth = w;
			TextureHeight = h;
			if (!ResultTexture) return;
		}
		IDirect3DBaseTexture9* depth = Texture("TESR_DepthBuffer");
		IDirect3DBaseTexture9* normals = Texture("TESR_NormalsBuffer");
		const D3DXVECTOR4* cameraData = Constant("TESR_CameraData");
		FlashThisFrame = false;
		if ((!InPrimary && (!depth || !normals)) || !cameraData) { FlashLive = false; return; }	// (SameFrame: the camera rays make them)
		// Flashlight: its own pass, before (and without) the lamps
		bool inputsIn = false;
		if (FlashWanted()) {
			static UINT flashWidth = 0, flashHeight = 0;
			if (!FlashTexture || flashWidth != w || flashHeight != h) {
				flashWidth = w; flashHeight = h;
				if (FlashSurface) { FlashSurface->Release(); FlashSurface = nullptr; }
				if (FlashTexture) { FlashTexture->Release(); FlashTexture = nullptr; }
				Device->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_R32F, D3DPOOL_DEFAULT, &FlashTexture, nullptr);
				if (FlashTexture) FlashTexture->GetSurfaceLevel(0, &FlashSurface);
			}
			if (FlashSurface && RtCore::CopyIn(imageDepth, depth) && RtCore::CopyIn(imageNormals, normals)) {
				inputsIn = true;
				const D3DXMATRIX& fv = TheRenderManager->viewMatrix;
				const D3DXMATRIX& fp = TheRenderManager->projMatrix;
				const D3DXVECTOR3 feye = RtCore::Eye();
				const D3DXVECTOR4& fcam = TheRenderManager->CameraPosition;
				const D3DXVECTOR4& spot = TheShaderManager->SpotLightPosition[0];
				struct { float size[4], forward[4], right[4], up[4], origin[4], light[4], params[4]; } f = {};
				f.size[0] = (float)tw; f.size[1] = (float)th;
				// UNOFFICIAL 2026-11-04 the depth's jitter on the ray uv (as the lamp traces, PassConstants.jitter); the result is in the rect
				// layout in rect frames, which Flashlight's D3D9 shadow pass reads there (TESR_RtFlashShadow, FlashlightEffect::TechniqueThisFrame)
				if (TAAEffect* taa = TheShaderManager->Effects.TAA) { const D3DXVECTOR2 fj = taa->DepthJitterUV(); f.size[2] = fj.x; f.size[3] = fj.y; }
				f.forward[0] = fv._13; f.forward[1] = fv._23; f.forward[2] = fv._33; f.forward[3] = cameraData->y;
				f.right[0] = fv._11 / fp._11; f.right[1] = fv._21 / fp._11; f.right[2] = fv._31 / fp._11;
				f.up[0] = fv._12 / fp._22; f.up[1] = fv._22 / fp._22; f.up[2] = fv._32 / fp._22;
				f.origin[0] = feye.x; f.origin[1] = feye.y; f.origin[2] = feye.z;
				f.light[0] = spot.x - fcam.x; f.light[1] = spot.y - fcam.y; f.light[2] = spot.z - fcam.z; f.light[3] = spot.w;
				f.params[0] = (std::max)(cfg.startOffset, 0.0f);
				f.params[1] = (std::max)(cfg.flashlightStop, 0.0f);
				f.params[2] = (float)(0xFF & ~MaskAlphaTested & ~MaskGlass);	// people (0x20) block it; lamp glass never does
				f.params[3] = (std::max)(cfg.startOffsetPerUnit, 0.0f);	// (2026-11-04) as the lamp rays
				const int flashImages[3] = { imageDepth, imageNormals, imageFlash };
				if (RtCore::AddPass(flashShader, flashImages, 3, 0x4, &f, sizeof(f), (tw + 7) / 8, (th + 7) / 8))
					FlashThisFrame = RtCore::CopyOut(imageFlash, FlashSurface);
			}
		}
		FlashLive = FlashThisFrame;
		if (!(CompiledIn && LampsThisFrame && LampCount > 0)) return;
		if (InPrimary) SameFrames++; else LateFrames++;
		if (((SameFrames + LateFrames) % 1200) == 1)
			Logger::Log("UNOFFICIAL RT lamp shadows: SameFrame %s: %u traces before the world (this frame's), %u after it (a frame late) so far",
				SameFrameOn() ? "on" : "off", SameFrames, LateFrames);

		const D3DXMATRIX& view = TheRenderManager->viewMatrix;
		const D3DXMATRIX& proj = TheRenderManager->projMatrix;
		PassConstants c = {};
		c.size[0] = (float)tw; c.size[1] = (float)th; c.size[2] = 1.0f / tw; c.size[3] = 1.0f / th;
		D3DXVECTOR2 jitter(0.0f, 0.0f);	// (2026-11-03) the depth's jitter, for the trace and (Traced) the lookup
		if (TAAEffect* taa = TheShaderManager->Effects.TAA) jitter = taa->DepthJitterUV();
		if (followed) jitter = followedJitter;	// (2026-11-11 FollowRenderScale) the small world's jitter (DepthJitterUV has it only once the frame waits for its upscale)
		c.jitter[0] = jitter.x; c.jitter[1] = jitter.y;
		c.jitter[2] = AlphaOn() && cfg.alphaTest ? 1.0f : 0.0f;	// (2026-11-03 rtalpha) test alpha-tested casters (the shaders add 0x10 to the masks)
		c.forward[0] = view._13; c.forward[1] = view._23; c.forward[2] = view._33; c.forward[3] = cameraData->y;
		c.right[0] = view._11 / proj._11; c.right[1] = view._21 / proj._11; c.right[2] = view._31 / proj._11;
		c.up[0] = view._12 / proj._22; c.up[1] = view._22 / proj._22; c.up[2] = view._32 / proj._22;
		const D3DXVECTOR3 eye = RtCore::Eye();	// the eye in scene space (0, 0, 0: the scene is camera-relative)
		const D3DXVECTOR4& camera = TheRenderManager->CameraPosition;
		c.origin[0] = eye.x; c.origin[1] = eye.y; c.origin[2] = eye.z;
		c.origin[3] = 4095.0f / log2f((std::max)(cameraData->y, 2.0f));
		static UInt32 frame = 0;
		frame++;
		c.params[0] = (float)(std::min)((std::max)(cfg.rays, 1), 8);
		c.params[1] = (std::max)(cfg.startOffset, 0.0f);
		c.mask[3] = (std::max)(cfg.startOffsetPerUnit, 0.0f);	// 2026-10-30: x the view depth
		c.mask[2] = (float)cfg.rankBy;	// 2026-10-30 (the mask variant sets its ExteriorDebug there)
		c.params[2] = (std::max)(cfg.lampStop, 0.0f);
		// (2026-11-06) Jitter -1 (the default) = automatic: the pattern turns every frame only while TAA / FSR / DLSS average frames.
		// With TAA off (the default) a turning pattern is new noise every frame: the soft edges and the fence's hashed alpha shimmered in
		// motion and at rest. A fixed pattern holds still (the Filter, also automatic, smooths it spatially).
		const int jitterSetting = cfg.jitter;
		TAAEffect* taaJitter = TheShaderManager->Effects.TAA;
		const bool turnPattern = jitterSetting > 0 || (jitterSetting < 0 && taaJitter && taaJitter->IsJitterActive());
		c.params[3] = turnPattern ? fmodf((float)frame * 0.61803399f, 1.0f) : 0.0f;
		// Lamp models skip their own light over the last LampModelDistance of each ray, as LampModelShadows false does for the cube maps
		const bool skipModels = cfg.skipLampModels;
		c.params2[0] = skipModels ? (std::max)(cfg.lampModelDistance, 0.0f) : 0.0f;
		UINT farMask = 0xFF & ~MaskAlphaTested;	// 0xEF: the alpha-tested casters (0x10) only with jitter.z (the shaders add it), else skipped
		if (cfg.skipLampGlass) farMask &= ~MaskGlass;
		c.params2[1] = (float)farMask;
		c.params2[2] = (float)(skipModels ? (farMask & ~MaskLampModel) : farMask);
		c.params2[3] = (float)TableSlots;
		c.flags[0] = cfg.oneSided ? 1.0f : 0.0f;
		c.flags[1] = (float)(std::min)((std::max)(cfg.lampsPerPixel, 1), 3);
		// UNOFFICIAL 2026-10-29 Interleave: 1/2 (checkerboard) or 1/4 (2 x 2 cells) of the pixels traced a frame, in turn
		const int interleaveSetting = cfg.interleave;
		const int interleave = interleaveSetting >= 4 ? 4 : interleaveSetting >= 2 ? 2 : 1;
		c.flags[2] = (float)interleave;
		c.flags[3] = (float)(frame % (UInt32)interleave);
		// UNOFFICIAL 2026-11-07 (rtgap-tess; docs/next/RT-DETAIL-GAPS.md section 1) (1a) the bumps' slack; (1b) ContactShadows (RtLampTrace's
		// variants): the depth buffer's march toward each traced lamp, multiplied into its visibility. Off while the raster lamp contact
		// shadows ([Shaders.ShadowsInteriors.Main] ContactShadows) draw: one contact shadow, not two
		{
			float v[3]; DxvkCompute::DisplaceRtSlack(v);
			RtTessContact::Slack slack; slack.strength = v[0]; slack.fadeStart = v[1]; slack.fadeEnd = v[2];
			RtTessContact::SlackVec(slack, c.slack);
			const bool rasterContact = cfg.mainContactShadows > 0.0f;
			const RtTessContact::Contact contact = RtTessContact::Make(rasterContact ? 0.0f : (std::min)((std::max)(cfg.contactShadows, 0.0f), 1.0f),
				cfg.contactLength);
			RtTessContact::ContactVecs(contact, c.contact, c.contactGate);
		}
		const float radius = (std::max)(cfg.lampRadius, 0.0f);
		const float invisible = cfg.invisibleLightRadius;
		// UNOFFICIAL 2026-11-07 ShadowDenoiser: this frame's denoised lamps (the plain path only: not the outdoor mask, not ManyLights)
		const bool shadowDenoiser = DenoiserReady() && cfg.shadowDenoiser && !ManyNoting &&
			!(TheShaderManager->GameState.isExterior && !ExteriorForwardFrame) && RtCore::PassesLeft() >= 2;	// (the trace + the denoiser)
		if (shadowDenoiser) {
			// the lamps worth it: intensity x reach over the distance from the camera (near, bright, far-reaching lamps first)
			RtShadowDenoise::Candidate candidates[TableSlots];
			int n = 0;
			const D3DXVECTOR3 eyeWorld(camera.x + eye.x, camera.y + eye.y, camera.z + eye.z);
			const bool coverageScore = ShadowHold::VisiblePixels != nullptr && cfg.denoiseLampsByCoverage;	// (2026-11-12)
			const float coveragePixels = 160.0f * 90.0f;	// LampVisibility's measuring pass (W x H there): its answers are pixels of that, weighted by the lamp's falloff
			{
				static int coverageLogged = -1;
				if ((int)coverageScore != coverageLogged) {
					const bool asked = cfg.denoiseLampsByCoverage;
					if (coverageScore || (asked && coverageLogged != 0) || coverageLogged == 1)
						Logger::Log("UNOFFICIAL RT lamp shadows: DenoiseLampsByCoverage %s", coverageScore ? "on: the denoised lamps are picked by the visible picture they light" :
							asked ? "cannot run: no visible-pixel measurement here ([Shaders.ShadowsInteriors.Forward] VisibleRanking 0, or outdoors); picked by brightness x reach / distance" : "off");
					coverageLogged = (int)coverageScore;
				}
			}
			for (int i = 0; i < LampCount && n < TableSlots; i++) {
				const SlotLamp& l = Lamps[i];
				if (l.slot < 0 || l.slot >= TableSlots || !(l.reach > 0.0f)) continue;
				const D3DXVECTOR3 d = l.position - eyeWorld;
				const float distance = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
				candidates[n++] = { l.slot, (std::max)(l.intensity, 0.001f) * l.reach / (std::max)(distance, 0.25f * l.reach), { l.position.x, l.position.y, l.position.z } };
				// UNOFFICIAL 2026-11-12 DenoiseLampsByCoverage (off: the score above, unchanged). The score above knows nothing of walls: a
				// bright lamp in the next room took one of the few denoiser layers while a lamp lighting half the picture got a hard shadow.
				// On: brightness x the share of the visible picture the lamp lights, as VisibleRanking measures it for the shadow slots
				// (LampVisibility::Pixels through ShadowHold::VisiblePixels; null while VisibleRanking is 0 or outdoors: the old score).
				// Not measured yet (-1): the old score scaled into the same 0..1 range. Lights nothing visible (0): last. A lamp that
				// holds a layer counts 25 % more, so two lamps of about the same score do not swap (a swap restarts both histories).
				if (coverageScore) {
					RtShadowDenoise::Candidate& c = candidates[n - 1];
					const float pixels = l.light ? ShadowHold::VisiblePixels(l.light) : -1.0f;
					const float intensity = (std::max)(l.intensity, 0.001f);
					if (pixels < 0.0f) c.score *= 0.25f;	// (the old score is intensity x 0..4)
					else c.score = intensity * (std::max)(pixels / coveragePixels, 1.0e-6f);
					for (int k = 0; k < RtShadowDenoise::MaxLayers; k++) if (DenoiseLayers.slot[k] == l.slot) { c.score *= 1.25f; break; }
				}
			}
			const int wanted = (std::min)((std::max)(cfg.denoiseLamps, 1), DenoiserLayers);
			DenoiseLayers.Update(candidates, n, wanted);
			c.flags[2] = 1.0f; c.flags[3] = 0.0f;	// every pixel every frame (the denoiser's history is per pixel)
		}
		// UNOFFICIAL 2026-11-12 PhysicalLampSizeAll (off): with PhysicalLampSize, EVERY lamp of the table is as big as its glowing part, not
		// only the DenoiseLamps denoised ones (the others were LampRadius: a point, hard at every distance); with or without the denoiser.
		// Their soft edge is the per-pixel trace's 1-ray noise: TAA / FSR / DLSS, Filter, ManyLights' history or Rays 4+ resolve it.
		// PhysicalLampUnknown / PhysicalLampPerReach (0): the size of a lamp with no glowing part known (WriteTable's PhysicalSizes).
		const bool physicalKey = cfg.physicalLampSize;
		const bool physicalAll = physicalKey && cfg.physicalLampSizeAll;
		const bool physicalSize = physicalKey && (shadowDenoiser || physicalAll);
		PhysicalSizes sizes;
		int sizeKeys = 0;	// (2026-11-12) 1 PhysicalLampSizeAll on, 2 PhysicalLampUnknown / PhysicalLampPerReach above 0 (the block's sizesNow)
		if (physicalSize) {
			sizes.layers = shadowDenoiser ? &DenoiseLayers : nullptr;
			sizes.all = physicalAll;
			sizes.scale = cfg.physicalLampScale;
			sizes.smallest = (std::max)(cfg.physicalLampMin, 0.0f);
			sizes.largest = (std::max)(cfg.physicalLampMax, 1.0f);
			sizes.unknown = (std::min)((std::max)(cfg.physicalLampUnknown, 0.0f), 64.0f);
			sizes.perReach = (std::min)((std::max)(cfg.physicalLampPerReach, 0.0f), 0.25f);
			static int sizesLogged = -1;
			const int sizesNow = (physicalAll ? 1 : 0) | (sizes.unknown > 0.0f || sizes.perReach > 0.0f ? 2 : 0);
			if (sizesNow != sizesLogged && (sizesNow || sizesLogged > 0)) {
				int unknownLamps = 0;
				for (int i = 0; i < LampCount; i++) if (!(Lamps[i].size > 0.0f) && Lamps[i].fade >= 0.0f) unknownLamps++;
				Logger::Log("UNOFFICIAL RT lamp shadows: lamp sizes: %s; a lamp with no glowing part known: %s (%.1f units + %.3f x its radius; %d of this frame's %d lamps)",
					physicalAll ? "PhysicalLampSizeAll on, every traced lamp takes its size" : "the denoised lamps only (PhysicalLampSizeAll off)",
					sizesNow & 2 ? "PhysicalLampUnknown / PhysicalLampPerReach" : "LampRadius, as before", sizes.unknown, sizes.perReach, unknownLamps, LampCount);
			}
			sizesLogged = sizesNow;
			sizeKeys = sizesNow;
		}
		// UNOFFICIAL 2026-11-12 (log only) "RT lamp shadows: disc radius traced". With ShadowDenoiser and one of PhysicalLampSizeAll /
		// PhysicalLampUnknown / PhysicalLampPerReach in use (all off: discsAsked is false and nothing here runs), the radius WriteTable
		// really put into the lamp table for each denoised lamp (texel 4 slot + 3, .y: the disc RtLampTraceSigma aims that lamp's one ray
		// at and sizes its penumbra from; no other field carries a lamp's size), so one launch proves from the log that a size reached
		// the trace. Why: on the RTX bench PhysicalLampUnknown 24 changed no pixel and no DenoiserDebugView 3 value, and the size was
		// thought lost on the way. By the code (and this block's text run outside the game on that room's lamps) it was in the table: the
		// four denoised lamps were the four nearest the camera, a denoised lamp's result is read only where that lamp is one of the
		// pixel's LampsPerPixel strongest (the trace's entries), and by a model of that room next to no shadow of those four fell there
		// (0.03 % of the picture); the table's shadows in view came from the lamps above it, not denoised, so still LampRadius. Not yet
		// seen in game: this line is the proof to look for.
		// A line when a size setting changes (at most one every 30 traces; the line after the keys go off shows LampRadius again), and
		// up to 30 times a session when only the denoised lamps changed.
		static float discLogged[7 + 2 * RtShadowDenoise::MaxLayers];	// what the last line said: 7 settings, then each layer's cube slot and disc
		static float discs[ManyIds];
		static UInt32 discLoggedAt = 0;
		static int discLayerLogs = 0;
		const bool discsAsked = shadowDenoiser && physicalSize && (sizeKeys != 0 || discLogged[0] > 0.0f);
		if (discsAsked) for (int i = 0; i < ManyIds; i++) discs[i] = -1.0f;
		if (!WriteTable(camera, radius, invisible, physicalSize ? &sizes : nullptr, discsAsked ? discs : nullptr)) {
			static bool logged = false;
			if (!logged) { logged = true; Logger::Log("UNOFFICIAL RT lamp shadows: the lamp table could not be written; not traced"); }
			return;
		}
		if (discsAsked) {
			float state[7 + 2 * RtShadowDenoise::MaxLayers] = { (float)sizeKeys, sizes.unknown, sizes.perReach, sizes.scale, sizes.smallest, sizes.largest, radius };
			for (int k = 0; k < RtShadowDenoise::MaxLayers; k++) {
				const int slot = DenoiseLayers.slot[k];
				state[7 + 2 * k] = (float)slot;
				state[8 + 2 * k] = slot >= 0 && slot < ManyIds ? discs[slot] : -1.0f;
			}
			const bool keysChanged = memcmp(state, discLogged, 7 * sizeof(float)) != 0;
			const bool layersChanged = memcmp(state + 7, discLogged + 7, 2 * RtShadowDenoise::MaxLayers * sizeof(float)) != 0;
			if ((keysChanged || (layersChanged && discLayerLogs < 30)) && (discLoggedAt == 0 || frame - discLoggedAt >= 30)) {
				if (!keysChanged) discLayerLogs++;
				memcpy(discLogged, state, sizeof(discLogged));
				discLoggedAt = frame;
				char text[512] = "";
				for (int k = 0; k < RtShadowDenoise::MaxLayers; k++) {
					const int slot = DenoiseLayers.slot[k];
					if (slot < 0 || slot >= ManyIds) continue;
					const char* kind = "not in the table";
					for (int i = 0; i < LampCount; i++)
						if (Lamps[i].slot == slot) { kind = Lamps[i].fade < 0.0f ? "invisible light" : Lamps[i].size > 0.0f ? "its glowing part" : "no glowing part"; break; }
					char one[64];
					snprintf(one, sizeof(one), "%s %d: %.1f (%s)", text[0] ? "," : "", slot, discs[slot], kind);
					strncat_s(text, one, _TRUNCATE);
				}
				int others = 0; float least = 0.0f, most = 0.0f;	// the lamps the denoiser does not take: the per-pixel trace's discs
				for (int i = 0; i < LampCount; i++) {
					const int slot = Lamps[i].slot;
					if (slot < 0 || slot >= ManyIds || !(discs[slot] >= 0.0f)) continue;
					bool layer = false;
					for (int k = 0; k < RtShadowDenoise::MaxLayers && !layer; k++) layer = DenoiseLayers.slot[k] == slot;
					if (layer) continue;
					least = others ? (std::min)(least, discs[slot]) : discs[slot];
					most = others ? (std::max)(most, discs[slot]) : discs[slot];
					others++;
				}
				Logger::Log("UNOFFICIAL RT lamp shadows: disc radius traced for the denoised lamps (world units, lamp table texel 3.y; cube slot: radius):%s; the other %d lamp(s): %.1f to %.1f (LampRadius %.1f). A denoised lamp's soft shadow shows only where it is one of a pixel's %d strongest lamps (LampsPerPixel).",
					text[0] ? text : " none", others, least, most, radius, (int)c.flags[1]);
			}
		}

		if (InPrimary) {
			// (2026-11-07) SameFrame: this frame's camera rays through this frame's scene write the depth and normals the trace reads
			// (RtLampPrimary.comp: the game's encodings, the same rays through the pixel centres + the depth's jitter)
			PrimaryConstants pc = {};
			memcpy(pc.size, c.size, sizeof(pc.size)); memcpy(pc.forward, c.forward, sizeof(pc.forward));
			memcpy(pc.right, c.right, sizeof(pc.right)); memcpy(pc.up, c.up, sizeof(pc.up));
			pc.origin[0] = eye.x; pc.origin[1] = eye.y; pc.origin[2] = eye.z;
			pc.jitter[0] = jitter.x; pc.jitter[1] = jitter.y; pc.jitter[2] = AlphaOn() ? 1.0f : 0.0f;	// cut-outs as drawn (the raster's test)
			pc.masks[0] = (float)(0xFFu & ~0x61u);	// everything drawn but hidden first-person body (0x01) and people (0x20 actors, 0x40 player parts)
			pc.masks[1] = (float)0x60u;
			const int primaryImages[9] = { imageDepth, imageNormals, imageDepth, imageDepth, imageDepth, imageDepth, imageDepth, imageDepth, AlphaImage() };
			if (!RtCore::AddPass(primaryShader, primaryImages, 9, 0x3, &pc, sizeof(pc), (tw + 7) / 8, (th + 7) / 8)) return;
		}
		else if (!inputsIn && (!RtCore::CopyIn(imageDepth, depth) || !RtCore::CopyIn(imageNormals, normals))) return;
		if (!RtCore::CopyIn(imageTable, TableTexture)) return;
		// (2026-11-07) the first-person model's lamps: last frames' answers in, this frame's eye rays out (one small pass, 256 lamps)
		ReadEye();
		if (imageEye >= 0 && eyeShader >= 0 && EyeWanted() && RtCore::PassesLeft() >= 3) {
			if (!EyeTexture && SUCCEEDED(Device->CreateTexture(256, 1, 1, D3DUSAGE_RENDERTARGET, D3DFMT_R32F, D3DPOOL_DEFAULT, &EyeTexture, nullptr))) {
				EyeTexture->GetSurfaceLevel(0, &EyeSurface);
				for (int i = 0; i < EyeSlots; i++) if (FAILED(Device->CreateOffscreenPlainSurface(256, 1, D3DFMT_R32F, D3DPOOL_SYSTEMMEM, &EyeSys[i], nullptr))) EyeSys[i] = nullptr;
			}
			const int ring = EyeRecorded % EyeSlots;
			EyeSnapshot& snap = EyeRing[ring];
			if (EyeSurface && EyeSys[ring] && !snap.pending) {
				PassConstants e = c;	// the trace's own masks, stop, LampModelDistance, alpha test and eye (origin)
				e.size[0] = 256.0f; e.size[1] = 1.0f;
				const int eyeImages[9] = { imageDepth, imageNormals, imageResult, imageTable, imageEye, imageDepth, imageDepth, imageDepth, AlphaImage() };
				if (RtCore::AddPass(eyeShader, eyeImages, 9, 0x10, &e, sizeof(e), 4, 1) && RtCore::CopyOut(imageEye, EyeSurface, 256, 1)) {
					// (2026-11-09 rt-review R2) what EyeSurface holds now is the last eye pass's answer (this frame's copy is only queued)
					if (EyeHeldValid && SUCCEEDED(Device->GetRenderTargetData(EyeSurface, EyeSys[ring]))) {
						snap = EyeHeld;
						snap.issued = TheFrameRateManager->FrameNumber; snap.pending = true;
						EyeRecorded++;
					}
					EyeHeld.frame = TheFrameRateManager->FrameNumber; EyeHeld.pending = false; EyeHeld.count = 0;
					for (int i = 0; i < LampCount && EyeHeld.count < ManyIds; i++)
						if (Lamps[i].light && Lamps[i].slot >= 0 && Lamps[i].slot < 256) { EyeHeld.slot[EyeHeld.count] = Lamps[i].slot; EyeHeld.light[EyeHeld.count] = Lamps[i].light; EyeHeld.count++; }
					EyeHeldValid = true;
				}
			}
		}
		// Exteriors: the mask variant, its result copied out for ApplyExteriorMask this frame; nothing is reprojected
		if (TheShaderManager->GameState.isExterior && !ExteriorForwardFrame) {
			static UINT maskWidth = 0, maskHeight = 0;
			if (!MaskTexture || maskWidth != w || maskHeight != h) {
				maskWidth = w; maskHeight = h;
				if (MaskSurface) { MaskSurface->Release(); MaskSurface = nullptr; }
				if (MaskTexture) { MaskTexture->Release(); MaskTexture = nullptr; }
				Device->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_R32F, D3DPOOL_DEFAULT, &MaskTexture, nullptr);
				if (MaskTexture) MaskTexture->GetSurfaceLevel(0, &MaskSurface);
			}
			if (!MaskSurface || imageMask < 0 || exteriorShader < 0) return;
			const D3DXVECTOR4& pointNear = TheShaderManager->Effects.ShadowsExteriors->Constants.PointShadowNear;
			c.mask[0] = pointNear.y; c.mask[1] = pointNear.z;
			c.mask[2] = (float)cfg.exteriorDebug;	// diagnostic: 1 = mask 0, 2 = mask 1
			// [8]: binding 12, the alpha atlas (rtalpha); [5]-[7] unused by this variant
			const int exteriorImages[9] = { imageDepth, imageNormals, imageResult, imageTable, imageMask, imageDepth, imageDepth, imageDepth, AlphaImage() };
			if (!RtCore::AddPass(exteriorShader, exteriorImages, 9, 0x14, &c, sizeof(c), (tw + 7) / 8, (th + 7) / 8)) return;
			MaskThisFrame = RtCore::CopyOut(imageMask, MaskSurface);
			return;
		}
		// UNOFFICIAL 2026-10-31 ManyLights: the many-light variant (its own packing, its R history pair); Filter and Denoise do not apply
		if (ManyNoting) {
			c.params2[3] = (float)(64 + ExtraCount);	// ids 0 .. 63 + the other lamps (empty slots have reach 0)
			// ManyLightsOneRay: one ray a pixel (RtLampTraceRestir.spv), else RtLampTraceMany.spv; the history only from the same variant
			const bool oneRay = OneRayReady() && cfg.manyLightsOneRay;
			// (2026-11-04) and only at the scale it was traced at: a RenderScale change or a rect <-> native frame restarts the history
			// (its texels are another layout); RenderScale 1: always 1 = 1, as before
			const bool sameScale = Traced.sx == (float)tw / (float)w && Traced.sy == (float)th / (float)h;
			const bool history = TracedMany && TracedOneRay == oneRay && Traced.valid && Mode > 0.0f && sameScale;	// Reproject (Submit) maps into the previous (ManyLights) trace
			static int restartLogs = 0;
			if (TracedMany && Traced.valid && !sameScale && restartLogs < 4) {
				restartLogs++;
				Logger::Log("UNOFFICIAL RT lamp shadows: ManyLights history restarted: traced scale %.3f x %.3f -> %.3f x %.3f (RenderScale change or rect <-> native)",
					Traced.sx, Traced.sy, (float)tw / (float)w, (float)th / (float)h);
			}
			c.rect[0] = (float)w; c.rect[1] = (float)h;
			// (2026-11-07) MovingCasterHistory: where people's shadow is or just was, the history keeps at most this many frames (rays
			// blocked by a person, mask 0x60, mark the pixel and its neighbours for 8 frames); 0 = no limit (their shadows smear)
			c.rect[2] = (float)(std::min)((std::max)(cfg.movingCasterHistory, 0), 64);
			c.rect[3] = (float)0x60u;
			static int rectLogs = 0;
			if (tw < w && rectLogs < 2) {
				rectLogs++;
				Logger::Log("UNOFFICIAL RT lamp shadows: ManyLights (%s) traced in the RenderScale rect: %ux%u of %ux%u, history %d.", oneRay ? "one ray" : "many", tw, th, w, h, history ? 1 : 0);
			}
			c.many[0] = (float)(std::min)((std::max)(cfg.manyLightsRays, 1), 4);
			c.many[1] = (float)(std::min)((std::max)(cfg.manyLightsHistory, 1), 64);
			c.many[2] = (float)(std::min)((std::max)(cfg.manyLightsSpatial, 0), 2);
			c.many[3] = history ? 1.0f : 0.0f;
			memcpy(c.reproject, Reproject, sizeof(Reproject));
			c.many2[0] = (float)(frame & 0xFFFFFF);
			c.many2[1] = 0.05f;
			c.many2[2] = (float)(std::min)((std::max)(cfg.manyLightsRestStride, 1), 2);
			if (oneRay) {
				// ObjectMotion's world move a pixel (B1), when it was made this frame; else the camera's reprojection alone
				IDirect3DBaseTexture9* motion = Texture("TESR_ObjectMotionBuffer");
				const D3DXVECTOR4* motionData = Constant("TESR_ObjectMotionData");
				// (2026-11-09 sweep: Ready(), not Data.x alone: with SameFrame the trace runs before the world draws and the buffer still holds LAST frame's moves)
				const bool moved = motion && motionData && ObjectMotion::Ready() && RtCore::CopyIn(imageMotion, motion);
				c.many2[3] = moved ? 1.0f : 0.0f;
				if (moved) MotionFrames++;
				// UNOFFICIAL 2026-11-09 (rt-review R1) ManyLightsSampleFix: the one-ray variant's disc point, its two numbers stepped apart
				// (RtLampTraceRestir.comp; many.x was unused there, ManyLightsRays is the other variant's)
				c.many[0] = cfg.manyLightsSampleFix ? 1.0f : 0.0f;
				const int images[10] = { imageDepth, imageNormals, imageResult, imageTable, imageHistory[HistoryParity], imageHistory[1 - HistoryParity],
					imageHistoryIds[HistoryParity], imageHistoryIds[1 - HistoryParity], moved ? imageMotion : imageNormals, AlphaImage() };	// [9]: binding 13 (rtalpha)
				if (!RtCore::AddPass(restirShader, images, 10, 0xA4, &c, sizeof(c), (tw + 7) / 8, (th + 7) / 8)) return;
			} else {
				// [8]: binding 12, the alpha atlas (rtalpha); [6], [7] unused
				const int manyImages[9] = { imageDepth, imageNormals, imageResult, imageTable, imageHistory[HistoryParity], imageHistory[1 - HistoryParity], imageDepth, imageDepth, AlphaImage() };
				if (!RtCore::AddPass(manyShader, manyImages, 9, 0x24, &c, sizeof(c), (tw + 7) / 8, (th + 7) / 8)) return;
			}
			TracedOneRay = oneRay;
			HistoryParity = 1 - HistoryParity;
			SplitThisFrame = false;
			if (!RtCore::CopyOut(imageResult, ResultSurface)) { TracedMany = false; return; }
			Traced = { view, D3DXVECTOR3(camera.x + eye.x, camera.y + eye.y, camera.z + eye.z), proj._11, proj._22, cameraData->y, true, (float)tw / (float)w, (float)th / (float)h, jitter.x, jitter.y };
			memcpy(TracedMap, PendingMap, sizeof(TracedMap));
			memset(TracedLampWorld, 0, sizeof(TracedLampWorld));
			for (int i = 0; i < LampCount; i++)	// (2026-11-03 rtext) the land's slots 0-19 by position (BindTerrain), as the other variants
				if (Lamps[i].slot >= 0 && Lamps[i].slot < TableSlots)
					TracedLampWorld[Lamps[i].slot] = D3DXVECTOR4(Lamps[i].position.x, Lamps[i].position.y, Lamps[i].position.z, 1.0f);
			if (InPrimary) TracedIds = PendingIds;	// (SameFrame) this frame's draws look up this table; their notes go on into PendingIds
			else TracedIds.swap(PendingIds);
			TracedMany = true;
			// The collected lamps: on the 3rd ManyLights trace in each cell (the draws have noted their lamps by then) and every
			// 1200th; the others listed (up to 16) with where they are, so a run's log says which lamps the trace took
			const UInt32 cell = Player && Player->parentCell ? Player->parentCell->refID : 0;
			if (cell != ManyLogCell) { ManyLogCell = cell; ManyCellTraces = 0; }
			ManyCellTraces++;
			if ((ManyCellTraces == 3 || (++ManyTraces % 1200) == 0) && ManyTraces <= 24000) {
				char list[1024] = "";
				int listed = 0;
				for (int i = 0; i < LampCount && listed < 16; i++) {
					const SlotLamp& l = Lamps[i];
					if (l.slot < 64) continue;
					char one[96];
					snprintf(one, sizeof(one), "%s %d (%.0f %.0f %.0f) reach %.0f int %.2f fade %.2f", listed ? ";" : "", l.slot, l.position.x, l.position.y, l.position.z, l.reach, l.intensity, l.fade);
					strncat_s(list, one, _TRUNCATE);
					listed++;
				}
				Logger::Log("UNOFFICIAL RT lamp shadows: ManyLights trace %u (cell %08X, %s, ObjectMotion on %u traces): %d lamps in the table (%d with a cube slot, %d others, %d more refused past ManyLightsMax), cube redraws skipped %u since the last line; others:%s%s",
					FramesTraced, cell, oneRay ? "one ray a pixel" : "2 exact + rest rays", MotionFrames, LampCount, LampCount - ExtraCount, ExtraCount, RefusedCount, SkippedCubes, listed ? list : " none", ExtraCount > listed ? " ..." : "");
				SkippedCubes = 0;
			}
			LogTracedSize(tw, th, w, h, followed);	// (2026-11-11)
			if (FramesTraced++ == 0)
				Logger::Log("UNOFFICIAL Vegas Shaders DXVK: RT lamp shadows traced, ManyLights (%ux%u, %d lamps, %s).", w, h, LampCount, oneRay ? "one ray a pixel" : "2 exact + rest rays");
			return;
		}
		// UNOFFICIAL 2026-10-29 Filter: the soft edges' noise (LampRadius, 1 ray) smoothed per lamp (RtLampFilter.comp) before the copy out
		// (2026-11-06) Filter -1 (the default) = automatic: on while nothing averages frames (TAA / FSR / DLSS off: TAA is off by default,
		// so the 1-ray soft edges and the hashed alpha test's stipple showed raw; the fence's traced shadow was speckled), off while it does
		const int filterSetting = cfg.filter;
		TAAEffect* taaNow = TheShaderManager->Effects.TAA;
		const bool temporal = taaNow && taaNow->IsJitterActive();
		const bool filter = !shadowDenoiser && imageRaw >= 0 && filterShader >= 0 && (filterSetting > 0 || (filterSetting < 0 && !temporal));
		// Denoise: the split variant also writes ranks 0 and 1 apart (images 6-9), copied out for RtDenoise (Denoise() below)
		bool split = !filter && !shadowDenoiser && splitShader >= 0 && imageSplit[3] >= 0 && cfg.denoise;
		// (2026-11-07) SameFrame: no Denoise (its D3D9 passes need this frame's depth, drawn after the lookups, and their output was
		// read a frame later): the raw (or Filtered) trace instead
		if (split && InPrimary) {
			static bool told = false;
			if (!told) { told = true; Logger::Log("UNOFFICIAL RT lamp shadows: Denoise is not used with SameFrame (it needs the frame's depth, drawn after the lookups); Filter 1 smooths instead"); }
			split = false;
		}
		static UINT splitWidth = 0, splitHeight = 0;
		const bool resized = split && (splitWidth != w || splitHeight != h);
		if (split) { splitWidth = w; splitHeight = h; }
		for (int i = 0; split && i < 4; i++) {
			if (!SplitTexture[i] || resized) {
				if (SplitSurface[i]) { SplitSurface[i]->Release(); SplitSurface[i] = nullptr; }
				if (SplitTexture[i]) { SplitTexture[i]->Release(); SplitTexture[i] = nullptr; }
				TheRenderManager->device->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_R32F, D3DPOOL_DEFAULT, &SplitTexture[i], nullptr);
				if (SplitTexture[i]) SplitTexture[i]->GetSurfaceLevel(0, &SplitSurface[i]);
			}
			split = SplitSurface[i] != nullptr;
		}
		// [8]: binding 12, the alpha atlas (rtalpha); [4]-[7] the split targets (unused without Denoise)
		const int images[9] = { imageDepth, imageNormals, filter ? imageRaw : imageResult, imageTable, split ? imageSplit[0] : imageDepth, split ? imageSplit[1] : imageDepth,
			split ? imageSplit[2] : imageDepth, split ? imageSplit[3] : imageDepth, AlphaImage() };
		if (shadowDenoiser) {
			// the trace: the result's entries + each denoised lamp's one-ray signal (images [4] = imageSigma; c.many / reproject[0..1] =
			// RtLampTraceSigma's sigma / sigmaSlots)
			c.many[0] = (float)DenoiseLayers.count; c.many[1] = (float)(frame & 0xFFFF); c.many[2] = c.many[3] = 0.0f;
			for (int k = 0; k < RtShadowDenoise::MaxLayers; k++) c.reproject[k / 4][k % 4] = (float)DenoiseLayers.slot[k];
			const int sigmaImages[9] = { imageDepth, imageNormals, imageResult, imageTable, imageSigma, imageDepth, imageDepth, imageDepth, AlphaImage() };
			if (!RtCore::AddPass(sigmaShader, sigmaImages, 9, 0x14, &c, sizeof(c), (tw + 7) / 8, (th + 7) / 8)) return;
			// the denoiser: its camera now and at its last run (a RenderScale change or a skipped frame restarts the history)
			RtShadowDenoise::View now;
			for (int i = 0; i < 3; i++) { now.forward[i] = c.forward[i]; now.right[i] = c.right[i]; now.up[i] = c.up[i]; }
			now.eye[0] = (double)camera.x + eye.x; now.eye[1] = (double)camera.y + eye.y; now.eye[2] = (double)camera.z + eye.z;
			now.jitter[0] = jitter.x; now.jitter[1] = jitter.y; now.farZ = cameraData->y; now.valid = true;
			static UINT lastW = 0, lastH = 0;
			static UInt32 lastFrame = 0;
			const UInt32 frameNow = TheFrameRateManager ? TheFrameRateManager->FrameNumber : 0;
			const bool continuous = DenoiseView.valid && lastW == tw && lastH == th && frameNow - lastFrame <= 2;
			RtShadowDenoise::View before = DenoiseView;
			before.valid = continuous;
			lastW = tw; lastH = th; lastFrame = frameNow;
			IDirect3DBaseTexture9* motion = Texture("TESR_ObjectMotionBuffer");
			const D3DXVECTOR4* motionData = Constant("TESR_ObjectMotionData");
			const bool moved = imageMotion >= 0 && motion && motionData && ObjectMotion::Ready() && RtCore::CopyIn(imageMotion, motion);	// (2026-11-09 sweep: this frame's only)
			RtShadowDenoise::Settings ds;
			ds.maxHistory = (std::min)((std::max)(cfg.denoiserHistory, 1.0f), 64.0f);
			ds.maxRadius = (std::min)((std::max)(cfg.denoiserMaxRadius, 1.0f), 64.0f);
			ds.stabilize = (std::min)((std::max)(cfg.denoiserStabilize, 0.0f), 16.0f);
			ds.debugView = cfg.denoiserDebugView;
			ds.core = (std::min)((std::max)(cfg.denoiserCore, 0), 2);	// (A/B: 1, 2 = AMD FidelityFX Shadows)
			RtShadowDenoise::TimeScale(ds, RtDenoise::HistoryClock());	// UNOFFICIAL 2026-11-07 (perf-history) frames at 60 fps -> the same seconds
			RtShadowDenoise::DenoiseConstants d;
			RtShadowDenoise::Fill(d, now, before, tw, th, tw, th, 1, DenoiseLayers.count, frame, ds, moved, 0.0f);
			DenoiseLayers.Write(d);
			const int denoiseImages[5] = { imageDepth, imageNormals, moved ? imageMotion : imageNormals, imageSigma, imageResult };
			if (!RtCore::AddPass(denoiseShader, denoiseImages, 5, 0x10, &d, sizeof(d), 1, 1)) { DenoiseView.valid = false; return; }
			DenoiseView = now;
			if (DenoisedFrames++ % 1200 == 0) {
				char list[200] = ""; int used = 0;
				for (int k = 0; k < DenoiseLayers.count; k++) used += sprintf_s(list + used, sizeof(list) - used, " %d", DenoiseLayers.slot[k]);
				Logger::Log("UNOFFICIAL RT lamp shadows: ShadowDenoiser frame %u: %d lamp(s) denoised (cube slots%s), %s, ObjectMotion %s, history %s",
					DenoisedFrames, DenoiseLayers.count, list, physicalSize ? "physical lamp sizes" : "LampRadius", moved ? "yes" : "no", continuous ? "kept" : "restarted");
			}
		}
		else {
			DenoiseView.valid = false;
			if (!RtCore::AddPass(split ? splitShader : shader, images, 9, split ? 0xF4 : 0x4, &c, sizeof(c), (tw + 7) / 8, (th + 7) / 8)) return;
		}
		for (int i = 0; split && i < 4; i++) split = RtCore::CopyOut(imageSplit[i], SplitSurface[i]);
		SplitThisFrame = split;
		if (filter) {
			struct { float size[4], params[4]; } f = {};
			f.size[0] = (float)tw; f.size[1] = (float)th;
			f.size[2] = (float)(std::min)((std::max)(cfg.filterStep, 1), 4);
			f.size[3] = (std::max)(cfg.filterDepthSigma, 0.01f);
			f.params[0] = (std::max)(cfg.filterNormalPower, 0.0f);
			const int filterImages[4] = { imageDepth, imageNormals, imageRaw, imageResult };
			if (!RtCore::AddPass(filterShader, filterImages, 4, 0x8, &f, sizeof(f), (tw + 7) / 8, (th + 7) / 8)) return;
		}
		if (!RtCore::CopyOut(imageResult, ResultSurface)) return;
		TracedMany = false;
		// The next frame's draws reproject into this frame
		Traced = { view, D3DXVECTOR3(camera.x + eye.x, camera.y + eye.y, camera.z + eye.z), proj._11, proj._22, cameraData->y, true, (float)tw / (float)w, (float)th / (float)h, jitter.x, jitter.y };
		memcpy(TracedMap, PendingMap, sizeof(TracedMap));
		memset(TracedLampWorld, 0, sizeof(TracedLampWorld));
		for (int i = 0; i < LampCount; i++)
			if (Lamps[i].slot >= 0 && Lamps[i].slot < TableSlots)
				TracedLampWorld[Lamps[i].slot] = D3DXVECTOR4(Lamps[i].position.x, Lamps[i].position.y, Lamps[i].position.z, 1.0f);
		// Which lamps were traced (index -> cube slot -> where): matches the LAMPSLOT lines of LogLamps; now and then
		if ((FramesTraced % 600) == 1 && FramesTraced <= 6001) {
			char text[900]; int used = 0;
			for (int i = 0; i < LampCount && used < 800; i++)
				used += sprintf_s(text + used, sizeof(text) - used, " | slot %d at %.0f %.0f %.0f reach %.0f I %.2f", Lamps[i].slot,
					Lamps[i].position.x, Lamps[i].position.y, Lamps[i].position.z, Lamps[i].reach, Lamps[i].intensity);
			Logger::Log("UNOFFICIAL RT lamp shadows: trace %u, %d lamps, cube redraws skipped %u since the last line (SkipTracedCubes)%s",
				FramesTraced, LampCount, SkippedCubes, LampCount ? text : "");
			SkippedCubes = 0;
		}
		LogTracedSize(tw, th, w, h, followed);	// (2026-11-11)
		if (FramesTraced++ == 0)
			Logger::Log("UNOFFICIAL Vegas Shaders DXVK: RT lamp shadows traced (%ux%u, %d lamps, %d rays).", w, h, LampCount, (int)c.params[0]);
	}

	// RtCore's mask hook (the FULL mask, replacing the core's land 0x01 / objects 0x02): a lamp's glass or model gets ONLY its own bit,
	// so the lamp rays' cull masks (no 0x04, near the lamp no 0x08) skip it while every other ray (the sun's 0xFF) still hits it.
	inline UInt32 MaskCounts[4] = {};		// land, objects, glass, lamp models (logged now and then: is the hook used, does it find lamps?)
	inline UInt32 MaskHook(NiGeometry* geometry, bool land) {
		static UInt32 calls = 0;
		if ((++calls % 20000) == 0 && calls <= 200000)
			Logger::Log("UNOFFICIAL RT lamp shadows: mask hook %u calls: land %u, objects %u, lamp glass %u, lamp models %u (cell glow list %u)",
				calls, MaskCounts[0], MaskCounts[1], MaskCounts[2], MaskCounts[3], (UInt32)LampFixtures::Glows.size());
		if (land) { MaskCounts[0]++; return 0x02; }
		const UInt32 own = InstanceMask(geometry, false);
		MaskCounts[own == MaskGlass ? 2 : own == MaskLampModel ? 3 : 1]++;
		return own ? own : 0x02;
	}

	// UNOFFICIAL 2026-10-29 Denoise: ShaderManager, right after RtCore::Frame (the traced images are copied out by then): ranks 0 and 1
	// through the shared denoiser with the cube slot as the id (taps of another lamp are not mixed), then RtLampRepack.frag writes the
	// result again with the denoised visibility; the lamp shaders of the next frame read that (Stage15Texture).
	inline void Denoise(IDirect3DDevice9* Device) {
		const bool split = SplitThisFrame;
		SplitThisFrame = false;
		if (!split) { UseRepacked = false; return; }
		const UINT w = TextureWidth, h = TextureHeight;
		static UINT denoisedWidth = 0, denoisedHeight = 0;
		if (!RepackTexture || denoisedWidth != w || denoisedHeight != h) {
			denoisedWidth = w; denoisedHeight = h;
			for (int k = 0; k < 2; k++) {
				if (DenoisedSurface[k]) { DenoisedSurface[k]->Release(); DenoisedSurface[k] = nullptr; }
				if (DenoisedTexture[k]) { DenoisedTexture[k]->Release(); DenoisedTexture[k] = nullptr; }
				Device->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_R16F, D3DPOOL_DEFAULT, &DenoisedTexture[k], nullptr);
				if (DenoisedTexture[k]) DenoisedTexture[k]->GetSurfaceLevel(0, &DenoisedSurface[k]);
			}
			if (RepackSurface) { RepackSurface->Release(); RepackSurface = nullptr; }
			if (RepackTexture) { RepackTexture->Release(); RepackTexture = nullptr; }
			Device->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_G32R32F, D3DPOOL_DEFAULT, &RepackTexture, nullptr);
			if (RepackTexture) RepackTexture->GetSurfaceLevel(0, &RepackSurface);
		}
		if (!RepackTried) {
			RepackTried = true;
			std::vector<char> spirv;
			ID3D9NvrExt* ext = DxvkCompute::Extension();
			if (ext && DxvkCompute::LoadSpirv("RtLampRepack", spirv)) {
				NVR_EXT_BINDING_DESC bindings[4] = {
					{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE, 0, NVR_EXT_VIEW_2D, FALSE, 0 },
					{ 1, 1, NVR_EXT_BIND_SAMPLED_IMAGE, 1, NVR_EXT_VIEW_2D, FALSE, 0 },
					{ 1, 2, NVR_EXT_BIND_SAMPLED_IMAGE, 2, NVR_EXT_VIEW_2D, FALSE, 0 },
					{ 0, 0, NVR_EXT_BIND_SAMPLER, 0, NVR_EXT_VIEW_2D, FALSE, 0 },
				};
				NVR_EXT_GRAPHICS_PIPELINE_DESC desc = {};
				desc.pFragmentSpirv = spirv.data();
				desc.FragmentSpirvSize = (UINT)spirv.size();
				desc.BindingCount = 4;
				desc.pBindings = bindings;
				desc.PushConstantSize = 16;
				desc.UsesSamplerHeap = TRUE;
				desc.SamplerHeapSet = 0;
				desc.SamplerHeapBinding = 0;
				desc.ColorTargetCount = 1;
				desc.Blend = NVR_EXT_BLEND_NONE;
				desc.ColorWriteMask = 0x3u;
				desc.pDebugName = "RtLampRepack";
				if (FAILED(ext->CreateGraphicsPipeline(&desc, &RepackPipeline))) RepackPipeline = nullptr;
			}
			if (!RepackPipeline) Logger::Log("UNOFFICIAL RT lamp shadows: Denoise off: the repack pass could not be made (RtLampRepack.spv / Vegas Shaders DXVK)");
		}
		ID3D9NvrExtSampler* point = DxvkCompute::PointClamp();
		UseRepacked = false;
		if (!RepackPipeline || !point || !RepackSurface || !DenoisedSurface[0] || !DenoisedSurface[1]) return;
		RtDenoise::Settings settings;
		settings.MaxHistory = (std::max)(SyncSettings().denoiseHistory, 1.0f);
		settings.IgnoreRr = true;	// UNOFFICIAL 2026-10-30 (DLSS RR review): next frame's object shaders read it; it stays denoised under RR
		for (int k = 0; k < 2; k++) {
			if (!LampDenoiser[k]) LampDenoiser[k] = RtDenoise::Create(k ? "RT lamp shadows rank 1" : "RT lamp shadows rank 0");
			settings.Ids = SplitTexture[2 + k];
			if (!RtDenoise::Run(LampDenoiser[k], Device, SplitTexture[k], DenoisedSurface[k], settings)) return;
		}
		IDirect3DSurface9* current = nullptr;
		Device->GetRenderTarget(0, &current);	// a pass may not draw into the device's current target (RepackSurface never is)
		struct { UInt32 samplerIndex, pad[3]; } push = {};
		NVR_EXT_RESOURCE_BINDING bindings[4] = {};
		IUnknown* inputs[3] = { ResultTexture, DenoisedTexture[0], DenoisedTexture[1] };
		for (int i = 0; i < 3; i++) { bindings[i].Slot = i; bindings[i].Type = NVR_EXT_BIND_SAMPLED_IMAGE; bindings[i].pResource = inputs[i]; }
		bindings[3].Slot = 0; bindings[3].Type = NVR_EXT_BIND_SAMPLER; bindings[3].pResource = point;
		NVR_EXT_DRAW_DESC draw = {};
		draw.pPipeline = RepackPipeline;
		draw.TargetCount = 1;
		draw.Targets[0].pResource = RepackSurface;
		draw.BindingCount = 4;
		draw.pBindings = bindings;
		draw.pPushData = &push;
		draw.PushDataSize = sizeof(push);
		UseRepacked = SUCCEEDED(DxvkCompute::Extension()->Draw(&draw));
		if (current) current->Release();
	}

	// Exteriors: ShaderManager, after the screen-space lamp mask passes outdoors (with point shadows on: TESR_ShadowFade.z): the traced
	// mask into the shadow buffer's green (the lamps' channel; the sun's red untouched), over what PointShadows.fx wrote there
	inline void ApplyExteriorMask(IDirect3DDevice9* Device, IDirect3DSurface9* target) {
		const bool mask = MaskThisFrame;
		MaskThisFrame = false;
		ExteriorLive = mask && SyncSettings().live;
		if (!mask || !target || !MaskTexture) return;
		if (!CombineTried) {
			CombineTried = true;
			std::vector<char> spirv;
			ID3D9NvrExt* ext = DxvkCompute::Extension();
			if (ext && DxvkCompute::LoadSpirv("RtLampMaskCombine", spirv)) {
				NVR_EXT_BINDING_DESC bindings[2] = {
					{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE, 0, NVR_EXT_VIEW_2D, FALSE, 0 },
					{ 0, 0, NVR_EXT_BIND_SAMPLER, 0, NVR_EXT_VIEW_2D, FALSE, 0 },
				};
				NVR_EXT_GRAPHICS_PIPELINE_DESC desc = {};
				desc.pFragmentSpirv = spirv.data();
				desc.FragmentSpirvSize = (UINT)spirv.size();
				desc.BindingCount = 2;
				desc.pBindings = bindings;
				desc.PushConstantSize = 16;
				desc.UsesSamplerHeap = TRUE;
				desc.SamplerHeapSet = 0;
				desc.SamplerHeapBinding = 0;
				desc.ColorTargetCount = 1;
				desc.Blend = NVR_EXT_BLEND_NONE;
				desc.ColorWriteMask = 0x2u;	// green only: the lamps
				desc.pDebugName = "RtLampMaskCombine";
				if (FAILED(ext->CreateGraphicsPipeline(&desc, &CombinePipeline))) CombinePipeline = nullptr;
			}
			if (!CombinePipeline) Logger::Log("UNOFFICIAL RT lamp shadows: Exteriors off: the mask pass could not be made (RtLampMaskCombine.spv / Vegas Shaders DXVK)");
		}
		ID3D9NvrExtSampler* point = DxvkCompute::PointClamp();
		if (!CombinePipeline || !point) { ExteriorLive = false; return; }
		IDirect3DSurface9* current = nullptr;
		Device->GetRenderTarget(0, &current);	// a pass may not draw into the device's current target: park it meanwhile
		IDirect3DSurface9* parking = TheShaderManager->Effects.SunShadows ? TheShaderManager->Effects.SunShadows->scratchSurface[0] : nullptr;
		const bool park = current == target && parking;
		if (park) Device->SetRenderTarget(0, parking);
		struct { UInt32 samplerIndex, pad[3]; } push = {};
		NVR_EXT_RESOURCE_BINDING bindings[2] = {};
		bindings[0].Slot = 0; bindings[0].Type = NVR_EXT_BIND_SAMPLED_IMAGE; bindings[0].pResource = MaskTexture;
		bindings[1].Slot = 0; bindings[1].Type = NVR_EXT_BIND_SAMPLER; bindings[1].pResource = point;
		NVR_EXT_DRAW_DESC draw = {};
		draw.pPipeline = CombinePipeline;
		draw.TargetCount = 1;
		draw.Targets[0].pResource = target;
		draw.BindingCount = 2;
		draw.pBindings = bindings;
		draw.pPushData = &push;
		draw.PushDataSize = sizeof(push);
		if (FAILED(DxvkCompute::Extension()->Draw(&draw))) ExteriorLive = false;
		if (park) Device->SetRenderTarget(0, current);
		if (current) current->Release();
		static UInt32 applied = 0;
		if (applied++ == 0) Logger::Log("UNOFFICIAL RT lamp shadows: Exteriors: the traced lamp mask is applied outdoors (%d lamps in the table)", LampCount);
	}

	inline const RtCore::User TheUser = { "RT lamp shadows", Wants, Setup, Record };
	// ShaderManager, once before the first RtCore::Frame (next to RtSunShadows::Register)
	inline void Register() {
		if (!CompiledIn) return;
		RtCore::SetMaskHook(MaskHook);
		shader = RtCore::AddShader("RtLampTrace");
		splitShader = RtCore::AddShader("RtLampTraceSplit");
		sigmaShader = RtCore::AddShader("RtLampTraceSigma");		// UNOFFICIAL 2026-11-07 ShadowDenoiser
		denoiseShader = RtCore::AddShader("RtShadowDenoise");
		exteriorShader = RtCore::AddShader("RtLampTraceExterior");
		flashShader = RtCore::AddShader("RtFlashTrace");
		filterShader = RtCore::AddShader("RtLampFilter");
		manyShader = RtCore::AddShader("RtLampTraceMany");
		restirShader = RtCore::AddShader("RtLampTraceRestir");
		primaryShader = RtCore::AddShader("RtLampPrimary");	// (2026-11-07) SameFrame
		eyeShader = RtCore::AddShader("RtLampEye");	// (2026-11-07) the first-person model's lamps
		RtCore::AddUser(TheUser);
	}

	// UNOFFICIAL 2026-11-07 SameFrame: RenderWorldSceneGraphHook, the frame's first world scene right after TAA's jitter (the camera, the
	// jitter and the RenderScale rect of this frame are set; nothing of the world is drawn yet). The frame's first RT exchange: the scene
	// gathered now (this frame's actors' poses), the camera rays, the lamp trace, its copy out; the GPU waits for it before the world's draws,
	// which then look this frame's result up (Aim: this frame's camera). When the helper is not running or refuses (outdoors with Grass),
	// nothing happens and RtCore::Frame traces after the world as before (the next frame's draws reproject into it).
	inline void TraceBeforeWorld(IDirect3DDevice9* Device) {
		if (!CompiledIn || !RtEnabled || !EnabledNow() || SameFrameTraced() || !SameFrameOn()) return;	// (2026-11-11: Enabled read now)
		if (ScreenSourceFrame || !LampsThisFrame || LampCount <= 0) return;
		if (TheShaderManager->GameState.isExterior && !ExteriorForwardFrame) return;	// the outdoor mask: a screen pass after the world
		const UInt32 before = FramesTraced;
		InPrimary = true;
		const bool exchanged = RtCore::ExchangeEarly(Device, TheUser);
		InPrimary = false;
		if (!exchanged || FramesTraced == before) return;	// (Record counts a trace once its result is copied out)
		SameFrameTracedAt = TheFrameRateManager->FrameNumber;
		Aim(true);
	}

	// Interior-only 1-frame GPU pacer under DXVK: keeps interiors from queuing 4+ frames into 22-28 ms
	// swapchain drain stalls while leaving exterior CPU/GPU overlap unthrottled.
	inline IDirect3DQuery9* PaceQuery[2] = { nullptr, nullptr };
	inline bool PacePending[2] = { false, false };
	inline int PaceSlot = 0;
	inline int PaceExMode = -1;		// -1 = unknown, 0 = unavailable (EVENT query), 1 = SetMaximumFrameLatency active
	inline int PaceLastZone = -1;	// -1 = unset, 0 = interior, 1 = exterior
	inline bool PaceLogged = false;

	inline void PaceInteriorFrame(IDirect3DDevice9* Device, bool isExterior) {
		if (!Device || !TheRenderManager || !TheRenderManager->DXVK) return;
		const int zone = isExterior ? 1 : 0;

		if (PaceExMode != 0) {
			if (PaceExMode < 0 || PaceLastZone != zone) {
				IDirect3DDevice9Ex* devEx = nullptr;
				if (SUCCEEDED(Device->QueryInterface(__uuidof(IDirect3DDevice9Ex), (void**)&devEx)) && devEx) {
					const UINT targetLatency = isExterior ? 3u : 1u;
					const HRESULT hr = devEx->SetMaximumFrameLatency(targetLatency);
					devEx->Release();
					if (SUCCEEDED(hr)) {
						PaceExMode = 1;
						PaceLastZone = zone;
						if (!PaceLogged) {
							PaceLogged = true;
							Logger::Log("InteriorFramePacer: using IDirect3DDevice9Ex::SetMaximumFrameLatency (interior=1, exterior=3)");
						}
						return;
					}
				}
				PaceExMode = 0;
			} else {
				return;
			}
		}

		if (isExterior) {
			PacePending[0] = false;
			PacePending[1] = false;
			PaceLastZone = 1;
			return;
		}
		PaceLastZone = 0;

		for (int i = 0; i < 2; i++) {
			if (!PaceQuery[i]) {
				if (FAILED(Device->CreateQuery(D3DQUERYTYPE_EVENT, &PaceQuery[i])) || !PaceQuery[i]) {
					PaceQuery[i] = nullptr;
					return;
				}
			}
		}
		if (!PaceLogged) {
			PaceLogged = true;
			Logger::Log("InteriorFramePacer: using 2-slot D3DQUERYTYPE_EVENT interior-only pacer (exterior unthrottled)");
		}

		const int cur = PaceSlot;
		const int prev = PaceSlot ^ 1;
		PaceQuery[cur]->Issue(D3DISSUE_END);
		PacePending[cur] = true;
		PaceSlot = prev;

		if (PacePending[prev]) {
			HRESULT hr = PaceQuery[prev]->GetData(nullptr, 0, D3DGETDATA_FLUSH);
			if (hr == S_FALSE) {
				LARGE_INTEGER freq = {}, t0 = {}, now = {};
				QueryPerformanceFrequency(&freq);
				QueryPerformanceCounter(&t0);
				const LONGLONG maxTicks = (freq.QuadPart > 0) ? (freq.QuadPart / 40) : 0; // 25 ms safety cap
				while (hr == S_FALSE) {
					YieldProcessor();
					SwitchToThread();
					hr = PaceQuery[prev]->GetData(nullptr, 0, 0);
					if (hr == S_FALSE && maxTicks > 0) {
						QueryPerformanceCounter(&now);
						if ((now.QuadPart - t0.QuadPart) >= maxTicks) break;
					}
				}
			}
			PacePending[prev] = false;
		}
	}

	inline void ReleaseResources() {
		for (int i = 0; i < 2; i++) {
			if (PaceQuery[i]) { PaceQuery[i]->Release(); PaceQuery[i] = nullptr; }
			PacePending[i] = false;
		}
		PaceSlot = 0;
		PaceExMode = -1;
		PaceLastZone = -1;
		PaceLogged = false;
		if (TableSurface) { TableSurface->Release(); TableSurface = nullptr; }
		if (TableTexture) { TableTexture->Release(); TableTexture = nullptr; }
		if (TableStaging) { TableStaging->Release(); TableStaging = nullptr; }
		if (ResultSurface) { ResultSurface->Release(); ResultSurface = nullptr; }
		if (ResultTexture) { ResultTexture->Release(); ResultTexture = nullptr; }
		if (FlashSurface) { FlashSurface->Release(); FlashSurface = nullptr; }
		if (FlashTexture) { FlashTexture->Release(); FlashTexture = nullptr; }
		if (EyeSurface) { EyeSurface->Release(); EyeSurface = nullptr; }
		if (EyeTexture) { EyeTexture->Release(); EyeTexture = nullptr; }
		for (int i = 0; i < EyeSlots; i++) {
			if (EyeSys[i]) { EyeSys[i]->Release(); EyeSys[i] = nullptr; }
			EyeRing[i].pending = false;
		}
		EyeHeldValid = false;
		if (MaskSurface) { MaskSurface->Release(); MaskSurface = nullptr; }
		if (MaskTexture) { MaskTexture->Release(); MaskTexture = nullptr; }
		for (int i = 0; i < 4; i++) {
			if (SplitSurface[i]) { SplitSurface[i]->Release(); SplitSurface[i] = nullptr; }
			if (SplitTexture[i]) { SplitTexture[i]->Release(); SplitTexture[i] = nullptr; }
		}
		for (int k = 0; k < 2; k++) {
			if (DenoisedSurface[k]) { DenoisedSurface[k]->Release(); DenoisedSurface[k] = nullptr; }
			if (DenoisedTexture[k]) { DenoisedTexture[k]->Release(); DenoisedTexture[k] = nullptr; }
			RtDenoise::Release(LampDenoiser[k]);
		}
		if (RepackSurface) { RepackSurface->Release(); RepackSurface = nullptr; }
		if (RepackTexture) { RepackTexture->Release(); RepackTexture = nullptr; }
		if (NeutralStage15) { NeutralStage15->Release(); NeutralStage15 = nullptr; }
		TextureWidth = TextureHeight = 0;
		UseRepacked = false;
		DxvkCompute::Drop(RepackPipeline);
		DxvkCompute::Drop(CombinePipeline);
		RepackTried = CombineTried = false;
	}

}
