#include "Reflections.h"
#include "../../core/RainState.h"	// UNOFFICIAL 2026-11-21 the one rain clock
#include "../../core/RtPathTrace.h"	// UNOFFICIAL 2026-11-11 PTStandDownRT
#include "../../core/TemporalBackbone.h"	// UNOFFICIAL 2026-11-01 SharedNoise
#include "../../core/GpuProfiler.h"
#include "../../core/ReflMaterial.h"
#include "../../core/FlashlightLamp.h"	// UNOFFICIAL 2026-11-04
#include "../../core/DxvkCompute.h"	// UNOFFICIAL 2026-10-25 (NVR DXVK)
#include "../../core/MixCheck.h"
#include "../../core/RenderRect.h"	// UNOFFICIAL 2026-10-27 RenderScale v2
#include "../../core/ObjectMotion.h"	// UNOFFICIAL 2026-10-29 ObjectMotion (Temporal's motion input)
#include "../../core/ViewModelMotion.h"	// UNOFFICIAL 2026-11-21 ViewModelMotion (RtDenoiser weapon reprojection)
#include "../../core/RtCoreClient.h"	// UNOFFICIAL 2026-10-28 (RT reflections)
#include "../../core/CapturedNormals.h"	// UNOFFICIAL 2026-10-31 MaterialBufferRoughness (the D3D9 effect's material copy)
#include "../../core/RtCore.h"
#include "../WetnessEffects/WetnessEffects.h"	// UNOFFICIAL 2026-11-21 the wetness now (cb.film2.z)
#include "../../core/GlassMask.h"	// UNOFFICIAL 2026-10-29 glass reflections
#include "../../core/WeaponMask.h"	// UNOFFICIAL 2026-11-09 the weapon's own pixels of the first-person model (RT weapon reflections, not the hands)
#include "../../core/RtReflDenoise.h"	// UNOFFICIAL 2026-11-07 the RT reflection denoiser
#include "../../core/RtDenoise.h"	// UNOFFICIAL 2026-11-07 (perf-history) HistoryClock
#include "../../core/Upscaler.h"	// UNOFFICIAL 2026-10-30 DLSS RR (RayReconstructionWantsRaw: the RT resolve unblurred, no history)
#include "../PBR/PBR.h"	// UNOFFICIAL 2026-11-07 (perf-reflfix2) the game's light scale and LampFalloff's shape for the RT lamps
#include "RtReflLamps.h"	// UNOFFICIAL 2026-11-07 (perf-reflfix2)
#include "../../core/FlashlightDeferred.h"	// UNOFFICIAL 2026-11-07 (perf-reflfix2) the flashlight lights RT hits and keeps its highlight in the composite
#include "../../core/RtFlashlightCode.h"
#include "../../core/Paths.h"	// UNOFFICIAL 2026-11-08 (perf-reflfix4) the shader files' check (LogReflShaderFiles)
#include "../../core/FdIndirect.h"	// UNOFFICIAL 2026-11-15 DeferredReflections (full deferred renderer, phase 6: docs/next/FD-GI-RESULTS.md)
#include "../../core/DeferredRenderer.h"
#include "../../core/DeferredWetness.h"	// UNOFFICIAL 2026-11-20 deferred wetness step 3: the floors' water from the film
#include "../../core/VmCoat.h"
#include "../../core/PbrDfgLut.h"
#include <fstream>
#include <iterator>
#include <string>

namespace {
	// UNOFFICIAL 2026-11-15 DeferredReflections ([Main.Main.Quality], live, test only; core/FdIndirect.h): while the deferred renderer runs with
	// it on, every pass of this effect (D3D9 and Vulkan, the RT RayGen and the RT denoiser) reads the G-buffer's normal-mapped shading normal
	// where TESR_NormalsBuffer shows the captured surface. Off: normals itself. (2026-11-18: DeferredBumpedNormals gives the same normals;
	// 2026-11-20: so does UnifiedReflections, in the frames it is used: GBufferFrame, so "on but not used" changes nothing.)
	IDirect3DBaseTexture9* FdReflNormals(IDirect3DDevice9* d, IDirect3DBaseTexture9* normals) {
		ReflectionsEffect* refl = TheShaderManager->Effects.Reflections;
		if (!normals || !(FdIndirect::ReflectionsOn() || FdIndirect::BumpedNormalsOn() || (refl && refl->GBufferFrame()))) return normals;
		std::string depthName = "TESR_DepthBuffer";
		IDirect3DBaseTexture9** depth = TheTextureManager->GetTextureSlotByName(depthName);
		return FdIndirect::ShadingNormals(d, normals, depth ? *depth : nullptr);
	}
}

void ReflectionsEffect::UpdateSettings() {
	// UNOFFICIAL 2026-10-18: the frames drawn with the settings that are about to be replaced. 2026-10-19: only while the F10
	// profile runs (as the 240-frame report): every settings change reruns this, so dragging a menu slider wrote dozens of lines.
	if (GpuTimer::Enabled) ReportHistory("settings changed");
	const char* section = "Shaders.Reflections.Main";
	Settings.GroundSheen = std::clamp(TheSettingManager->GetSettingF(section, "GroundSheen"), 0.0f, 2.0f);
	Settings.RainWetness = std::clamp(TheSettingManager->GetSettingF(section, "RainWetness"), 0.0f, 2.0f);
	Settings.InteriorFloors = std::clamp(TheSettingManager->GetSettingF(section, "InteriorFloors"), 0.0f, 2.0f);
	Settings.Roughness = std::clamp(TheSettingManager->GetSettingF(section, "Roughness"), 0.02f, 1.0f);
	Settings.Mirror = std::clamp(TheSettingManager->GetSettingF(section, "Mirror"), 0.0f, 1.0f);	// UNOFFICIAL 2026-11-05
	Settings.MirrorSmoothOnly = TheSettingManager->GetSettingI(section, "MirrorSmoothOnly") != 0;	// UNOFFICIAL 2026-11-06	// UNOFFICIAL 2026-11-05
	Settings.KeepFlashlight = TheSettingManager->GetSettingI(section, "KeepFlashlight") != 0;	// UNOFFICIAL 2026-11-07 (perf-reflfix2)
	// UNOFFICIAL 2026-11-08 (perf-reflfix3) a missing key reads 0 = the lamp highlights gone on mirrors (the default); NaN: as before (1)
	Settings.MirrorLampHighlight = TheSettingManager->GetSettingF(section, "MirrorLampHighlight");
	Settings.MirrorLampHighlight = Settings.MirrorLampHighlight == Settings.MirrorLampHighlight ? std::clamp(Settings.MirrorLampHighlight, 0.0f, 1.0f) : 1.0f;
	Settings.WetRoughness = std::clamp(TheSettingManager->GetSettingF(section, "WetRoughness"), 0.02f, 1.0f);
	{	// UNOFFICIAL 2026-11-20 deferred wetness step 3: the film's gloss of open ground in full rain is MaxRainWetness (Reflections.glsl FilmWetness)
		const float maxRain = TheSettingManager->GetSettingF("Shaders.WetnessEffects.Main", "MaxRainWetness");
		Settings.FilmRainScale = 1.0f / (std::max)(maxRain == maxRain ? maxRain : 1.0f, 0.05f);
	}
	// UNOFFICIAL 2026-11-21/30 DampTrace retired (damp ground always uses the unified smooth-normal path)
	Settings.DampTrace = true;
	// UNOFFICIAL 2026-11-30 unified reflections step 2 (missing keys default to 1 / true)
	{
		SettingManager::Configuration::ConfigNode uNode;
		Settings.WetWalls = TheSettingManager->Config.FillNode(&uNode, section, "WetWalls") ? std::clamp(uNode.FloatValue, 0.0f, 1.0f) : 1.0f;
		Settings.BumpStrength = TheSettingManager->Config.FillNode(&uNode, section, "BumpStrength") ? std::clamp(uNode.FloatValue, 0.0f, 1.0f) : 1.0f;
		Settings.ProbeStrength = TheSettingManager->Config.FillNode(&uNode, section, "ProbeStrength") ? std::clamp(uNode.FloatValue, 0.0f, 2.0f) : 1.0f;
		Settings.TraceAllSurfaces = !TheSettingManager->Config.FillNode(&uNode, section, "TraceAllSurfaces") || uNode.BoolValue;
	}
	// UNOFFICIAL 2026-11-22 (upstream 1.1.3 merge) upstream 1.1.1's forward wet film, parked until the owner decides (review: with this fork's
	// MaxRainWetness 0.5 its damp roughness, 0.5-0.61, is past the trace's 0.35 hand-over, so wet open ground loses its mirror)
	Settings.ForwardWetFilm = TheSettingManager->GetSettingI(section, "ForwardWetFilm") != 0;
	Settings.MaxDistance = std::clamp(TheSettingManager->GetSettingF(section, "MaxDistance"), 200.0f, 20000.0f);
	Settings.Steps = std::clamp(TheSettingManager->GetSettingI(section, "Steps"), 0, 64);	// 0 = Probes-only preset (zero ray marching)
	Settings.Thickness = std::clamp(TheSettingManager->GetSettingF(section, "Thickness"), 0.1f, 10.0f);
	Settings.Temporal = std::clamp(TheSettingManager->GetSettingF(section, "Temporal"), 0.0f, 0.95f);
	// UNOFFICIAL 2026-11-09 TemporalJitterFix (core/TemporalBackbone.h ShiftReprojection; missing key: on)
	{ SettingManager::Configuration::ConfigNode node; Settings.JitterFix = !TheSettingManager->Config.FillNode(&node, section, "TemporalJitterFix") || node.BoolValue; }
	Settings.BlurRadius = std::clamp(TheSettingManager->GetSettingF(section, "BlurRadius"), 0.0f, 8.0f);
	Settings.DrawDistance = std::clamp(TheSettingManager->GetSettingF(section, "DrawDistance"), 500.0f, 50000.0f);
	Settings.SkyFallback = TheSettingManager->GetSettingI(section, "SkyFallback") != 0;
	Settings.CubeMap = TheSettingManager->GetSettingI(section, "CubeMap") != 0;
	{
		SettingManager::Configuration::ConfigNode cubeNode;
		Settings.CubeMode = TheSettingManager->Config.FillNode(&cubeNode, section, "CubeMode") ? std::clamp(cubeNode.IntValue, 0, 2) : 2;
		const int rawRes = TheSettingManager->Config.FillNode(&cubeNode, section, "CubeResolution") ? cubeNode.IntValue : 128;
		Settings.CubeResolution = rawRes < 96 ? 64 : (rawRes >= 192 ? 256 : 128);
		Settings.CubeDistance = TheSettingManager->Config.FillNode(&cubeNode, section, "CubeDistance") ? std::clamp(cubeNode.FloatValue, 1024.0f, 16384.0f) : 4096.0f;
		// UNOFFICIAL 2026-11-27 cheaper world cube (missing keys: as upstream draws it, a face every frame with everything in it)
		Settings.CubeFaceInterval = TheSettingManager->Config.FillNode(&cubeNode, section, "CubeFaceInterval") ? std::clamp(cubeNode.IntValue, 1, 8) : 1;
		Settings.CubeMoveThreshold = TheSettingManager->Config.FillNode(&cubeNode, section, "CubeMoveThreshold") ? std::clamp(cubeNode.FloatValue, 0.0f, 1000.0f) : 0.0f;
		Settings.CubeRefreshSeconds = TheSettingManager->Config.FillNode(&cubeNode, section, "CubeRefreshSeconds") ? std::clamp(cubeNode.FloatValue, 0.0f, 600.0f) : 0.0f;
		Settings.CubeLean = TheSettingManager->Config.FillNode(&cubeNode, section, "CubeLean") && cubeNode.BoolValue;
		// (review) what the faces hold changed: every face is redrawn in turn. Only on a real change of these two (a settings reload
		// happens for any key, and the bench reloads them at every shot).
		static bool lastLean = Settings.CubeLean;
		static float lastDistance = Settings.CubeDistance;
		if (lastLean != Settings.CubeLean || lastDistance != Settings.CubeDistance) worldCubeStale = 0x3Fu;
		lastLean = Settings.CubeLean;
		lastDistance = Settings.CubeDistance;
	}
	Settings.CubeCapture = std::clamp(TheSettingManager->GetSettingF(section, "CubeCapture"), 0.02f, 1.0f);
	Settings.CubeFade = std::clamp(TheSettingManager->GetSettingF(section, "CubeFade"), 0.0f, 0.2f);
	// UNOFFICIAL 2026-11-27 cube-visible (owner: the surroundings cube must show clearly): ONE strength for every reader of the cube
	// (Reflections.glsl / .fx EnvAlong, LiveCube.hlsl for metal and the env maps through PBR.cpp's TESR_EnvCube). Live. A missing key
	// is 1, the look before the key.
	{
		SettingManager::Configuration::ConfigNode strengthNode;
		Settings.CubeStrength = TheSettingManager->Config.FillNode(&strengthNode, section, "CubeStrength") ? std::clamp(strengthNode.FloatValue, 0.0f, 2.0f) : 1.0f;
	}
	Settings.DebugView = std::clamp(TheSettingManager->GetSettingI(section, "DebugView"), 0, 12);	// 12: UNOFFICIAL 2026-11-20 the bend and the roughness (ReflectionsComposite.frag)	// 11: UNOFFICIAL 2026-11-09 the weapon mask (ReflectionsComposite.frag)	// 9, 10: UNOFFICIAL 2026-10-26 the Hi-Z walk's end rule / skips (HiZ)	// 8: SpecularOcclusion (diagnostic)	// 4: UNOFFICIAL 2026-10-19 the rain's wet mask; 5, 6 the light grid; 7 the material buffer
	Settings.GridFallback = TheSettingManager->GetSettingI(section, "GridFallback") != 0;
	Settings.GridBrightness = std::clamp(TheSettingManager->GetSettingF(section, "GridBrightness"), 0.0f, 4.0f);
	// UNOFFICIAL 2026-10-20 MaterialAware (core/ReflMaterial.h): needs the shaders compiled with it (on at startup, with the _rmaos maps).
	Settings.MaterialAware = ReflMaterial::CompiledIn() ? std::clamp(TheSettingManager->GetSettingI(section, "MaterialAware"), 0, 2) : 0;
	Settings.MaterialReflect = std::clamp(TheSettingManager->GetSettingF(section, "MaterialReflect"), 0.0f, 2.0f);
	{
		SettingManager::Configuration::ConfigNode mNode;
		Settings.MaterialRoughnessScale = TheSettingManager->Config.FillNode(&mNode, section, "MaterialRoughnessScale") ? std::clamp(mNode.FloatValue, 0.1f, 2.0f) : 1.0f;
	}
	Settings.MaterialMaxRoughness = std::clamp(TheSettingManager->GetSettingF(section, "MaterialMaxRoughness"), 0.05f, 1.0f);
	// UNOFFICIAL 2026-11-30 ReflectAdd and SpecularOcclusion are live in Vulkan (cb.flags); no startup latch required.
	Settings.ReflectAdd = std::clamp(TheSettingManager->GetSettingF(section, "ReflectAdd"), 0.0f, 1.0f);
	Settings.SpecularOcclusion = std::clamp(TheSettingManager->GetSettingF(section, "SpecularOcclusion"), 0.0f, 1.0f);
	Settings.SpecularOcclusionLevel = std::clamp(TheSettingManager->GetSettingF(section, "SpecularOcclusionLevel"), 0.05f, 4.0f);
	Settings.GlassReflect = std::clamp(TheSettingManager->GetSettingF(section, "GlassReflect"), 0.0f, 2.0f);	// UNOFFICIAL 2026-10-29 (core/GlassMask.h)
	{
		SettingManager::Configuration::ConfigNode gNode;
		Settings.GlassRoughness = TheSettingManager->Config.FillNode(&gNode, section, "GlassRoughness") ? std::clamp(gNode.FloatValue, 0.01f, 0.5f) : 0.03f;
	}
	Settings.MaterialBufferRoughness = TheSettingManager->GetSettingI(section, "MaterialBufferRoughness") != 0;	// UNOFFICIAL 2026-10-30
	Settings.CloudSky = TheSettingManager->GetSettingI(section, "CloudSky") != 0;	// UNOFFICIAL 2026-10-30
	Settings.ReplaceForward = TheSettingManager->GetSettingI(section, "ReplaceForward") != 0;	// UNOFFICIAL 2026-11-12 (a missing key reads 0: the env-map pass as before)
	Settings.WaterReflect = TheSettingManager->GetSettingI(section, "WaterReflect") != 0;	// UNOFFICIAL 2026-12-01 unified SSR/cube water reflections
	Settings.WaterSkipPlanar = TheSettingManager->GetSettingI(section, "WaterSkipPlanar") != 0;	// UNOFFICIAL 2026-12-01 skip game's planar water reflection pass
	// UNOFFICIAL 2026-10-25 Reflectivity: the PBR section's one reflectivity control reaches the floor reflections too (a missing key: 1).
	SettingManager::Configuration::ConfigNode node;
	Settings.ReflectivityExterior = TheSettingManager->Config.FillNode(&node, "Shaders.PBR.Main", "ReflectivityExterior") ? std::clamp(node.FloatValue, 0.0f, 3.0f) : 1.0f;
	Settings.ReflectivityInterior = TheSettingManager->Config.FillNode(&node, "Shaders.PBR.Main", "ReflectivityInterior") ? std::clamp(node.FloatValue, 0.0f, 3.0f) : 1.0f;
	// UNOFFICIAL 2026-10-28 RT reflections (docs/next/FORK-RT-REFLECTIONS.md); a missing key reads 0 / false (off).
	const char* rt = "Shaders.Reflections.RT";
	Settings.RtEnabled = TheSettingManager->GetSettingI(rt, "Enabled") != 0;
	Settings.RtMaxRoughness = std::clamp(TheSettingManager->GetSettingF(rt, "MaxRoughness"), 0.02f, 1.0f);
	Settings.RtDistance = std::clamp(TheSettingManager->GetSettingF(rt, "Distance"), 200.0f, 30000.0f);
	Settings.RtDebugView = std::clamp(TheSettingManager->GetSettingI(rt, "DebugView"), 0, 7);	// 7 (2026-11-05) the reflected direction
	Settings.RtRaysOnly = TheSettingManager->GetSettingI(rt, "RaysOnly") != 0;	// 2026-11-07
	Settings.RtMetalBounce = std::clamp(TheSettingManager->GetSettingF(rt, "MetalBounce"), 0.0f, 1.0f);	// 2026-11-07 perf-reflfix (missing key: 0, off)
	if (!(Settings.RtMetalBounce == Settings.RtMetalBounce)) Settings.RtMetalBounce = 0.0f;
	Settings.RtScreenTolerance = std::clamp(TheSettingManager->GetSettingF(rt, "ScreenTolerance"), 0.002f, 0.2f);
	Settings.RtEstimate = std::clamp(TheSettingManager->GetSettingF(rt, "EstimateBrightness"), 0.0f, 4.0f);
	Settings.RtSunShadows = TheSettingManager->GetSettingI(rt, "SunShadows") != 0;
	Settings.RtAlphaSolid = TheSettingManager->GetSettingI(rt, "AlphaSolid") != 0;	// UNOFFICIAL 2026-11-06 diagnostic (missing key: off)
	Settings.RtSplitTest = TheSettingManager->GetSettingI(rt, "SplitTest") != 0;	// test only
	Settings.RtVndf = TheSettingManager->GetSettingI(rt, "VisibleNormals") != 0;	// UNOFFICIAL 2026-10-29 glossy rays
	Settings.RtHitLamps = TheSettingManager->GetSettingI(rt, "HitLamps") != 0;
	Settings.RtHitFlashlight = TheSettingManager->GetSettingI(rt, "HitFlashlight") != 0;	// UNOFFICIAL 2026-11-07 (perf-reflfix2)
	Settings.RtRoughReach = std::clamp(TheSettingManager->GetSettingF(rt, "RoughReach"), 0.0f, 0.99f);
	Settings.RtRoughShare = std::clamp(TheSettingManager->GetSettingF(rt, "RoughShare"), 0.0f, 1.0f);	// 0 off
	Settings.RtContactSharpness = std::clamp(TheSettingManager->GetSettingF(rt, "ContactSharpness"), 0.05f, 1.0f);
	Settings.RtContactSpread = std::clamp(TheSettingManager->GetSettingF(rt, "ContactSpread"), 0.01f, 4.0f);
	Settings.RtGlowBrightness = std::clamp(TheSettingManager->GetSettingF(rt, "GlowBrightness"), 0.0f, 16.0f);
	Settings.RtHitTextures = TheSettingManager->GetSettingI(rt, "HitTextures") != 0;	// UNOFFICIAL 2026-10-29
	Settings.RtHitAmbientGrid = TheSettingManager->GetSettingI(rt, "HitAmbientGrid") != 0;	// UNOFFICIAL 2026-10-30
	Settings.RtRayReuse = TheSettingManager->GetSettingI(rt, "RayReuse") != 0;	// UNOFFICIAL 2026-10-31
	Settings.RtReuseRoughness = std::clamp(TheSettingManager->GetSettingF(rt, "ReuseRoughness"), 0.0f, 1.0f);
	Settings.RtShadeOffscreen = TheSettingManager->GetSettingI(rt, "ShadeOffscreen") != 0;	// UNOFFICIAL 2026-11-05
	const float rawRtWeapon = TheSettingManager->GetSettingF(rt, "Weapon");
	Settings.RtWeapon = std::clamp(rawRtWeapon, 0.0f, Settings.RtEnabled ? 1.0f : 2.0f);	// clamp > 1.0 only in RT mode to avoid 1-spp chrome flashes
	if (Settings.RtEnabled && rawRtWeapon > 1.0f) {
		static bool warnedWeapon = false;
		if (!warnedWeapon) {
			warnedWeapon = true;
			Logger::Log("[WARNING] Reflections.RT.Weapon=%.2f > 1.0 amplifies 1-spp reflections into chrome flashes; clamped to 1.0.", rawRtWeapon);
		}
	}
	Settings.RtWater = TheSettingManager->GetSettingI(rt, "Water") != 0;	// UNOFFICIAL 2026-10-31
	Settings.RtSkyPanorama = TheSettingManager->GetSettingI(rt, "SkyPanorama") != 0;	// UNOFFICIAL 2026-10-31
	Settings.RtWaterSkipPlanar = TheSettingManager->GetSettingI(rt, "WaterSkipPlanar") != 0;
	Settings.RtWaterRoughness = std::clamp(TheSettingManager->GetSettingF(rt, "WaterRoughness"), 0.0f, 0.5f);
	Settings.RtWeaponRoughness = std::clamp(TheSettingManager->GetSettingF(rt, "WeaponRoughness"), 0.02f, 1.0f);
	if (Settings.RtEnabled && Settings.RtWeapon > 0.0f && !Settings.ReplaceForward) {
		static bool warnedReplace = false;
		if (!warnedReplace) {
			warnedReplace = true;
			Logger::Log("[WARNING] Reflections.Main.ReplaceForward=false with RT Weapon reflections on double-stacks vanilla forward env-maps over RT weapon reflections and can flicker.");
		}
	}
	Settings.RtWeaponMetal = std::clamp(TheSettingManager->GetSettingF(rt, "WeaponMetal"), 0.0f, 1.0f);
	// UNOFFICIAL 2026-11-09 WeaponHands (a key missing from an older settings file reads 0: the weapon's own pixels only)
	Settings.RtWeaponHands = TheSettingManager->GetSettingI(rt, "WeaponHands") != 0;
	WeaponMask::Wanted = WeaponReflectionsActive() && !Settings.RtWeaponHands;
	// UNOFFICIAL 2026-11-07 the RT reflection denoiser (docs/next/RT-REFLECTION-DENOISER.md; 2026-11-19: FFX core 1 pruned, mapped to ours = 2)
	Settings.RtDenoiser = TheSettingManager->GetSettingI(rt, "Denoiser") != 0;
	{
		const int rawCore = TheSettingManager->GetSettingI(rt, "DenoiserCore");
		Settings.RtDenoiserCore = rawCore == 1 ? 2 : std::clamp(rawCore, 0, 2);
	}
	Settings.RtDenoiserHistory = std::clamp(TheSettingManager->GetSettingF(rt, "DenoiserHistory"), 1.0f, 128.0f);
	Settings.RtDenoiserMirrorHistory = std::clamp(TheSettingManager->GetSettingF(rt, "DenoiserMirrorHistory"), 1.0f, 128.0f);
	Settings.RtDenoiserBlur = std::clamp(TheSettingManager->GetSettingF(rt, "DenoiserBlur"), 0.0f, 32.0f);
	Settings.RtDenoiserAntiLag = std::clamp(TheSettingManager->GetSettingF(rt, "DenoiserAntiLag"), 0.5f, 16.0f);
	Settings.RtDenoiserClip = std::clamp(TheSettingManager->GetSettingF(rt, "DenoiserClip"), 0.1f, 4.0f);
	Settings.RtDenoiserDebugView = std::clamp(TheSettingManager->GetSettingI(rt, "DenoiserDebugView"), 0, 6);
	Settings.RtMirrorJitter = std::clamp(TheSettingManager->GetSettingI(rt, "MirrorJitter"), 0, 2);	// UNOFFICIAL 2026-11-08 (perf-reflfix4)
	Settings.RtMirrorJitterHistory = std::clamp(TheSettingManager->GetSettingF(rt, "MirrorJitterHistory"), 2.0f, 32.0f);
	// UNOFFICIAL 2026-11-11 (cloud bench 029: a second helper round trip of 0.7-1.1 ms a frame; a missing key reads 0: as before)
	Settings.RtRideMain = TheSettingManager->GetSettingI(rt, "RideMainExchange") != 0;
	Settings.RtFollowRenderScale = TheSettingManager->GetSettingI(rt, "FollowRenderScale") != 0;
}

// --- UNOFFICIAL 2026-10-28 RT reflections (docs/next/FORK-RT-REFLECTIONS.md; Compute\ReflectionsRT.glsl has the whole frame) -----------
// The rays run in the RT core's helper (core/RtCore.h): this effect is one of its users. Its shared images (half resolution): the
// direction and the ray (both RG32F: RayGen's targets 1 and 2, copied in) and the hits (RGBA16F, copied out into Rt.Hit).
namespace {
	ReflectionsEffect* RtEffect = nullptr;
	int RtImageDir = -1, RtImageRay = -1, RtImageHit = -1, RtImageShade = -1, RtShader = -1;
	int RtImageBounce = -1;	// UNOFFICIAL 2026-11-07 (perf-reflfix) MetalBounce: the metal's tint + the bounce's distance (RGBA16F), the pass's last image
	int RtShaderAlpha = -1;	// UNOFFICIAL 2026-10-29: Compute\Rt\ReflectionsRTAlpha.spv (with the core's alpha-tested casters)
	int RtShaderTex = -1, RtShaderAlphaTex = -1;	// UNOFFICIAL 2026-10-29: the same with hit textures (ReflectionsRTTex / ReflectionsRTAlphaTex)
	int RtShaderTexGlow = -1, RtShaderAlphaTexGlow = -1;	// UNOFFICIAL 2026-10-30: and the glow maps (ReflectionsRTTexGlow / ReflectionsRTAlphaTexGlow)
	struct RtPassConstants { D3DXVECTOR4 size, forward, right, up, origin, sun, layout, lamps[24], frame; };	// Rt/ReflectionsRT.comp's Pass block (std140, 512 bytes: full; frame 2026-11-07 perf-reflfix2)
	static_assert(sizeof(RtPassConstants) <= 512, "the RT core's pass constants limit");

	// UNOFFICIAL 2026-10-29: the 12 scene lamps nearest the camera that reach within Distance of it ([2i] position relative to the
	// camera = scene space, reach; [2i + 1] colour x dimmer as the game gives it), for the hits' shading (helper + Resolve).
	const int RtMaxLamps = 12;
	D3DXVECTOR4 RtLampData[RtMaxLamps * 2] = {};
	int RtLampCount = 0;
	int RtFlashIndex = -1;		// UNOFFICIAL 2026-11-07 (perf-reflfix2) the flashlight's lamp (0) or -1
	float RtFlashCode = 0.0f;	// its cone (RtFlashlightCode.h)
	void RtGatherLamps(float distance) {
		RtLampCount = 0;
		RtFlashIndex = -1; RtFlashCode = 0.0f;
		if (!SceneNode) return;
		struct Candidate { float key; NiPointLight* light; float lod; };
		Candidate best[RtMaxLamps];
		int n = 0;
		const D3DXVECTOR4 eye = TheRenderManager->CameraPosition;
		for (auto* e = SceneNode->lights.start; e; e = e->next) {
			NiPointLight* light = e->data ? e->data->sourceLight : nullptr;
			const float lod = e->data ? e->data->fLODDimmer : 1.0f;	// (2026-11-07 perf-reflfix2: the game's colour has it)
			if (!light || light->Spec.r <= 0.0f || (light->Diff.r + light->Diff.g + light->Diff.b) * light->Dimmer <= 5.0f / 255.0f) continue;
			if (FlashlightLamp::Is(light)) continue;	// UNOFFICIAL 2026-11-04: the flashlight's game lamp (core/FlashlightLamp.h)
			const NiPoint3& p = light->m_worldTransform.pos;
			const float dx = p.x - eye.x, dy = p.y - eye.y, dz = p.z - eye.z;
			const float key = sqrtf(dx * dx + dy * dy + dz * dz) - light->Spec.r;	// how far its light starts from the camera
			if (key > distance) continue;
			int at = n < RtMaxLamps ? n++ : RtMaxLamps;
			if (at == RtMaxLamps) { if (key >= best[RtMaxLamps - 1].key) continue; at = RtMaxLamps - 1; }
			while (at > 0 && best[at - 1].key > key) { best[at] = best[at - 1]; at--; }
			best[at] = { key, light, lod };
		}
		// UNOFFICIAL 2026-11-07 (perf-reflfix2, RtReflLamps.h) the colour and falloff as the game's shaders light the lamp: the dimmer at most 1
		// without HDR, the LOD dimmer, LightingScale, decoded here (linear), the game's falloff or LampFalloff's shape (Rt/RtLampLight.glsl).
		// Before: diffuse x Dimmer unclamped, decoded in the shaders: the RT test room's lamps (dimmer 1.8-1.9) lit an out-of-view ceiling
		// 4.5x the game's light, the "orbs" in its mirror.
		RtReflLamps::Frame frame;
		frame.hdr = *(const bool*)0x011F941E;	// BSShaderManager::bHDR (as ManyLamps.h BuildTable)
		if (PBRShaders* pbr = TheShaderManager->Shaders.PBR) {
			frame.lightScale = pbr->Constants.Data.z;
			frame.gamma = (std::max)(pbr->Constants.Linear.x, 1.0f);
			frame.linearLightScale = pbr->Constants.LinearScales.x;
			frame.shaped = pbr->Constants.LampFalloff.x > 0.0f;
			frame.shapeY = pbr->Constants.LampFalloff.y;
			frame.shapeStrength = pbr->Constants.LampFalloff.z;
		}
		const float eyeF[3] = { eye.x, eye.y, eye.z };
		// UNOFFICIAL 2026-11-07 (perf-reflfix2; the flashlight team: the beam's spot faded on mirrors and metal, RT hits out of view were lit
		// without it) the flashlight as its own pass draws it (FlashlightDeferred::LightParams) is lamp 0, its cone in RtFlashCode (Resolve
		// rt5.z, the helper's frame.w); then the 11 nearest scene lamps
		RtFlashIndex = -1; RtFlashCode = 0.0f;
		int first = 0;
		{
			D3DXVECTOR4 fl[3];
			if (RtEffect && RtEffect->Settings.RtHitFlashlight && FlashlightDeferred::LightParams(fl) && (fl[2].x + fl[2].y + fl[2].z) > 0.0f) {
				const float rel[3] = { fl[0].x, fl[0].y, fl[0].z }, colour[3] = { fl[2].x, fl[2].y, fl[2].z };
				const float gamma = LinearScene::Gamma > 1.0f ? LinearScene::Gamma : 2.2f;	// (as FlashlightDeferred::Apply)
				float packed[8];
				RtReflLamps::PackFlashlight(rel, fl[0].w, colour, TheShaderManager->Effects.Flashlight->Deferred.Falloff, gamma, packed);
				RtLampData[0] = D3DXVECTOR4(packed[0], packed[1], packed[2], packed[3]);
				RtLampData[1] = D3DXVECTOR4(packed[4], packed[5], packed[6], packed[7]);
				RtFlashCode = RtFlashlightCode::Encode(fl[1].x, fl[1].y, fl[1].z, fl[1].w);
				RtFlashIndex = 0;
				first = 1;
			}
		}
		n = (std::min)(n, RtMaxLamps - first);
		for (int i = 0; i < n; i++) {
			NiPointLight* light = best[i].light;
			const NiPoint3& p = light->m_worldTransform.pos;
			RtReflLamps::Raw raw;
			raw.pos[0] = p.x; raw.pos[1] = p.y; raw.pos[2] = p.z; raw.reach = light->Spec.r;
			raw.diffuse[0] = light->Diff.r; raw.diffuse[1] = light->Diff.g; raw.diffuse[2] = light->Diff.b;
			raw.dimmer = light->Dimmer;
			raw.lodDimmer = best[i].lod;
			float packed[8];
			RtReflLamps::Pack(raw, frame, eyeF, packed);
			RtLampData[2 * (first + i)] = D3DXVECTOR4(packed[0], packed[1], packed[2], packed[3]);
			RtLampData[2 * (first + i) + 1] = D3DXVECTOR4(packed[4], packed[5], packed[6], packed[7]);
		}
		RtLampCount = first + n;
	}
	RtPassConstants RtPending = {};
	bool RtRecorded = false;

	UINT RtWidth() { return MaxQuality::Reduced(TheRenderManager->width, 2); }
	UINT RtHeight() { return MaxQuality::Reduced(TheRenderManager->height, 2); }
	// UNOFFICIAL 2026-11-03 RT reflections at RenderScale < 1 (docs/next/RT-RENDERSCALE.md "RT reflections plan"): the grid the helper
	// traces this frame: the whole half-size images in a native frame, their top-left RenderScale rect in a rect frame (RtTrace sets it).
	UINT RtTraceWidth = 0, RtTraceHeight = 0;
	// The RT passes' rule instead of DxvkCompute::PassesOn: the NVR DXVK passes on and there. PassesOn is false inside a rect frame by
	// design (the other Vulkan passes draw whole targets); RT reflections' own passes (RayGen, Resolve, the sky panorama) keep to the rect,
	// and Temporal, the blurs and the composite run as their rect-aware D3D9 techniques there. In a native frame the same as PassesOn.
	bool RtPassesWanted() { return TheSettingManager->SettingsMain.Main.NvrDxvkPasses && DxvkCompute::Available(); }
	bool RtUserWants() { return RtEffect && RtEffect->Enabled && RtEffect->Settings.RtEnabled && RtPassesWanted() && !RtPathTrace::StandDownRT(); }	// (2026-11-11 PTStandDownRT)
	void RtUserSetup() {
		RtImageDir = RtCore::AddImage("NVR RT reflections direction", RtWidth(), RtHeight(), NVR_EXT_SHARED_RG32F);
		RtImageRay = RtCore::AddImage("NVR RT reflections ray", RtWidth(), RtHeight(), NVR_EXT_SHARED_RG32F);
		RtImageHit = RtCore::AddImage("NVR RT reflections hit", RtWidth(), RtHeight(), NVR_EXT_SHARED_RGBA16F);
		RtImageShade = RtCore::AddImage("NVR RT reflections shade", RtWidth(), RtHeight(), NVR_EXT_SHARED_RGBA16F);
		RtImageBounce = RtCore::AddImage("NVR RT reflections bounce", RtWidth(), RtHeight(), NVR_EXT_SHARED_RGBA16F);	// (2026-11-07 perf-reflfix)
	}
	// Recorded at the late exchange (RtCoreClient::Exchange from RtTrace), after RayGen drew Rt.Dir and Rt.Ray.
	void RtUserRecord(IDirect3DDevice9* Device) {
		RtRecorded = false;
		if (!RtEffect || RtImageDir < 0 || RtImageRay < 0 || RtImageHit < 0 || RtImageShade < 0 || RtImageBounce < 0 || RtShader < 0) return;
		const ReflectionsEffect::RtImagesStruct& rt = RtEffect->Rt;
		if (!rt.Dir || !rt.Ray || !rt.HitSurface || !rt.ShadeSurface || !rt.BounceSurface) return;
		// UNOFFICIAL 2026-11-11 [Shaders.Reflections.RT] FollowRenderScale: in a RenderScale rect frame the helper reads and writes only the
		// rect's texels (ReflectionsRTBody.glsl returns past Pass.size.xy; RayGen wrote "no ray" past it and Resolve skips those), so the two
		// copies in and the three out take the rect alone instead of the whole half-size images. Off, or a native frame: whole images.
		const UINT gridW = RtTraceWidth ? RtTraceWidth : RtWidth(), gridH = RtTraceHeight ? RtTraceHeight : RtHeight();	// (2026-11-03: the rect in rect frames)
		const bool rectCopies = RtEffect->Settings.RtFollowRenderScale && (gridW < RtWidth() || gridH < RtHeight());
		const RECT rectIn = { 0, 0, (LONG)gridW, (LONG)gridH };
		if (!RtCore::CopyIn(RtImageDir, rt.Dir, rectCopies ? &rectIn : nullptr) || !RtCore::CopyIn(RtImageRay, rt.Ray, rectCopies ? &rectIn : nullptr)) return;
		// With the core's alpha-tested casters in the scene, the pass that tests them (their alpha atlas as a fifth image).
		const int atlas = RtCore::AlphaTested() ? RtCore::AlphaAtlasImage() : -1;
		const bool alpha = atlas > 0 && RtShaderAlpha >= 0;
		// With the core's hit textures ([Main.Main.RayTracing] HitTextures) and [Shaders.Reflections.RT] HitTextures: the pass that
		// shades hits with the texture's colour (the albedo atlas as the next image).
		const int albedo = RtEffect->Settings.RtHitTextures ? RtCore::AlbedoAtlasImage() : -1;
		const bool tex = albedo >= 0 && (alpha ? RtShaderAlphaTex : RtShaderTex) >= 0;
		// With the core's glow maps too ([Main.Main.RayTracing] GlowTextures): glowing draws glow only where their glow map is lit.
		const int glowAtlas = tex ? RtCore::GlowAtlasImage() : -1;
		const bool glow = glowAtlas >= 0 && (alpha ? RtShaderAlphaTexGlow : RtShaderTexGlow) >= 0;
		int images[8] = { RtImageDir, RtImageRay, RtImageHit, RtImageShade, atlas, albedo, glowAtlas, RtImageBounce };
		int count = 4;
		if (alpha) images[count++] = atlas;
		if (tex) images[count++] = albedo;
		if (glow) images[count++] = glowAtlas;
		images[count++] = RtImageBounce;	// (2026-11-07 perf-reflfix) always last: ReflectionsRTBody.glsl RT_BOUNCE_BINDING
		const int shader = alpha ? (glow ? RtShaderAlphaTexGlow : tex ? RtShaderAlphaTex : RtShaderAlpha) : (glow ? RtShaderTexGlow : tex ? RtShaderTex : RtShader);
		{	// (2026-11-08 perf-reflfix4) which trace variant runs, once a change (the lead's in-game check)
			static int toldShader = -2;
			if (toldShader != shader) {
				toldShader = shader;
				Logger::Log("UNOFFICIAL RT reflections (perf-reflfix4): trace variant %s (alpha-tested casters %d, hit textures %d, glow maps %d)",
					alpha ? (glow ? "ReflectionsRTAlphaTexGlow" : tex ? "ReflectionsRTAlphaTex" : "ReflectionsRTAlpha") : (glow ? "ReflectionsRTTexGlow" : tex ? "ReflectionsRTTex" : "ReflectionsRT"),
					alpha ? 1 : 0, tex ? 1 : 0, glow ? 1 : 0);
			}
		}
		if (!RtCore::AddPass(shader, images, count, 0xC, &RtPending, sizeof(RtPending), (gridW + 7) / 8, (gridH + 7) / 8)) return;
		if (rectCopies) {	// UNOFFICIAL 2026-11-11 FollowRenderScale (above)
			RtRecorded = RtCore::CopyOut(RtImageHit, rt.HitSurface, gridW, gridH) && RtCore::CopyOut(RtImageShade, rt.ShadeSurface, gridW, gridH) &&
				RtCore::CopyOut(RtImageBounce, rt.BounceSurface, gridW, gridH);
			static bool logged = false;
			if (RtRecorded && !logged) {
				logged = true;
				Logger::Log("UNOFFICIAL Reflections: FollowRenderScale: the RT images are copied to and from the helper in the RenderScale rect only: %ux%u of %ux%u "
					"(the trace itself already kept to the rect).", gridW, gridH, RtWidth(), RtHeight());
			}
		}
		else
		RtRecorded = RtCore::CopyOut(RtImageHit, rt.HitSurface) && RtCore::CopyOut(RtImageShade, rt.ShadeSurface) && RtCore::CopyOut(RtImageBounce, rt.BounceSurface);
	}
	const RtCore::User RtUser = { "RT reflections", RtUserWants, RtUserSetup, RtUserRecord, 1 };	// Point 1: only through RtCore::Exchange (RtTrace)
	// UNOFFICIAL 2026-11-11 [Shaders.Reflections.RT] RideMainExchange: the same record as a Point-0 user of the frame's main exchange
	// (RtCore::Frame), wanted only in a frame whose RayGen is already drawn (ReflectionsEffect::RtRideBeforeFrame). No Setup: the images
	// are RtUser's. Added to the core the first time a frame is armed, so it records after every other user: with the frame's 8 passes
	// taken, its AddPass fails and RtTrace makes its own exchange as before (nobody else loses a pass to it).
	UINT RtRideArmedFrame = 0xFFFFFFFF;	// the FrameNumber whose main exchange should carry the rays
	UINT RtRideRecordedFrame = 0xFFFFFFFF;	// the FrameNumber whose main exchange did (pass + copies recorded)
	bool RtRideUserWants() { return RtRideArmedFrame == TheFrameRateManager->FrameNumber && RtUserWants(); }
	void RtRideUserRecord(IDirect3DDevice9* Device) {
		if (!RtCore::PassesLeft()) return;	// the frame's passes are taken: no copies recorded for nothing; RtTrace exchanges itself
		RtUserRecord(Device);
		if (RtRecorded) RtRideRecordedFrame = TheFrameRateManager->FrameNumber;
	}
	const RtCore::User RtRideUser = { "RT reflections (main exchange)", RtRideUserWants, nullptr, RtRideUserRecord, 0 };
	bool RtRideUserAdded = false;
}

// UNOFFICIAL 2026-10-30 RT weapon reflections: tan(world FOV / 2) / tan(1st-person FOV / 2): the game draws the first-person weapon from
// the same eye with its own (narrower) FOV, so a weapon pixel's sideways view offset is the world projection's divided by this. 1 if
// either is unknown.
float ReflectionsEffect::WeaponFovScale() const {
	return CapturedNormals::ViewModelFovScale();
}

// UNOFFICIAL 2026-11-08 (perf-reflfix4) one log line that says whether the installed shader files are this build's: the fixes of test 12's
// mirror (ReflectionsComposite.spv: a mirror-smooth metal's F0 neutral silver; ReflectionsRTResolve.spv: the rough metal's 5 x 5 tent, no
// blocks; Rt\ReflectionsRT*.spv: MetalBounce's silver F0) live in shader files the user copies by hand, and a stale one keeps the old look.
// FNV-1a of each file's bytes vs the build's (kept in step with the committed .spv); Effects\Reflections.fx.hlsl (the D3D9 composite,
// compiled at run time; line endings may differ) by its marker.
static UInt32 ReflFileHash(const char* path, bool& found) {
	found = false;
	FILE* f = nullptr;
	if (fopen_s(&f, path, "rb") || !f) return 0;
	found = true;
	UInt32 h = 2166136261u;
	unsigned char buffer[4096];
	size_t n;
	while ((n = fread(buffer, 1, sizeof(buffer), f)) > 0) for (size_t i = 0; i < n; i++) { h ^= buffer[i]; h *= 16777619u; }
	fclose(f);
	return h;
}
static void LogReflShaderFiles() {
	struct Want { const char* name; UInt32 hash; };
	// (2026-11-24) written by tools\nvr-dxvk\refl-hashes.py, which compile-compute.sh runs after every build: by hand it went stale (1.1.3 and
	// 1.1.4 shipped 10 of these 11 old, so every log called the build's own files OLD and Install check showed 1 to fix). Edit the names only.
	static const Want wants[] = {
		{ "ReflectionsComposite", 0x073CA700u }, { "ReflectionsRTResolve", 0xCFAC3665u }, { "ReflectionsRayGen", 0x76199846u }, { "ReflectionsTemporal", 0x2EC65A3Du },
		{ "ReflectionsCapture", 0x3DE108C4u }, { "ReflectionsFilter", 0x04815CEEu },
		{ "RtReflDenoiseOursReproject", 0x1819F43Bu }, { "Rt\\ReflectionsRT", 0xB6E52AFEu },
		{ "Rt\\ReflectionsRTAlpha", 0x4A741ADAu }, { "Rt\\ReflectionsRTTex", 0x71F08972u }, { "Rt\\ReflectionsRTTexGlow", 0x496CF938u },
		{ "Rt\\ReflectionsRTAlphaTex", 0xEA21A3D5u }, { "Rt\\ReflectionsRTAlphaTexGlow", 0xC99885C1u },
	};
	char line[1024];
	int n = sprintf_s(line, "UNOFFICIAL Reflections shader files (perf-reflfix4: silver mirror F0, rough metal's 5 x 5 tent, MirrorJitter; 2026-11-09: weapon mask):");
	int stale = 0;
	for (const Want& w : wants) {
		char path[MAX_PATH];
		_snprintf_s(path, sizeof(path), _TRUNCATE, "%s%s.spv", Paths::ComputeDir(), w.name);
		bool found;
		const UInt32 h = ReflFileHash(path, found);
		const bool ok = found && h == w.hash;
		if (!ok) stale++;
		if (n > 0 && n < (int)sizeof(line) - 96) n += sprintf_s(line + n, sizeof(line) - n, " %s %s;", w.name, !found ? "MISSING" : ok ? "this build's" : "OLD (copy the new one)");
	}
	{
		char path[MAX_PATH];
		_snprintf_s(path, sizeof(path), _TRUNCATE, "%sReflections.fx.hlsl", Paths::EffectsDir());
		std::ifstream file(path, std::ios::binary);
		std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
		const bool has = text.find("perf-reflfix4") != std::string::npos;
		if (!has) stale++;
		if (n > 0 && n < (int)sizeof(line) - 96) n += sprintf_s(line + n, sizeof(line) - n, " Effects\\Reflections.fx.hlsl %s", !file ? "MISSING" : has ? "this build's" : "OLD (copy the new one)");
	}
	Logger::Log("%s%s", line, stale ? " -> some are not this build's: the old look stays where they are used" : " -> all this build's");
}

// Once, before the RT core's first frame (ShaderManager, with the other RT users).
void ReflectionsEffect::RtRegister() {
	LogReflShaderFiles();	// UNOFFICIAL 2026-11-08 (perf-reflfix4)
	RtEffect = this;
	RtShader = RtCore::AddShader("ReflectionsRT");
	RtShaderAlpha = RtCore::AddShader("ReflectionsRTAlpha");	// UNOFFICIAL 2026-10-29
	RtShaderTex = RtCore::AddShader("ReflectionsRTTex");	// UNOFFICIAL 2026-10-29 hit textures
	RtShaderAlphaTex = RtCore::AddShader("ReflectionsRTAlphaTex");
	RtShaderTexGlow = RtCore::AddShader("ReflectionsRTTexGlow");	// UNOFFICIAL 2026-10-30 glow maps
	RtShaderAlphaTexGlow = RtCore::AddShader("ReflectionsRTAlphaTexGlow");
	RtCore::AddUser(RtUser);
}

// Only on the Vulkan trace (ExtRender) with the RT core's helper up. Everything else (the setting off, D3D9 passes, a GPU without
// RT, a pipeline refused) leaves the trace as it was. SplitTest runs the two in-game passes without rays and without the helper.
bool ReflectionsEffect::RtWanted() const {
	return Settings.RtEnabled && !ExtFailed && !rtTraceFailed && RtPassesWanted() && (RtCoreClient::Ready() || Settings.RtSplitTest);	// (2026-11-03: rect frames too)
}

float ReflectionsEffect::RtSunAmount() const {
	const ShaderConstants& sc = TheShaderManager->ShaderConst;
	return TheShaderManager->GameState.isExterior && sc.SunDir.z > 0.0f ? std::clamp(sc.SunAmount.x, 0.0f, 1.0f) : 0.0f;
}

// The four half-resolution RT images, made the first time RT runs (no memory spent when it never does). Any failure: RT off for the session.
bool ReflectionsEffect::RtImages() {
	if (Rt.Bounce) return true;	// (the last one made)
	IDirect3DDevice9* device = TheRenderManager->device;
	struct { IDirect3DTexture9** texture; IDirect3DSurface9** surface; D3DFORMAT format; } images[8] = {
		{ &Rt.March, &Rt.MarchSurface, D3DFMT_A16B16G16R16F }, { &Rt.Dir, &Rt.DirSurface, D3DFMT_G32R32F },
		{ &Rt.Ray, &Rt.RaySurface, D3DFMT_G32R32F }, { &Rt.Hit, &Rt.HitSurface, D3DFMT_A16B16G16R16F },
		{ &Rt.Shade, &Rt.ShadeSurface, D3DFMT_A16B16G16R16F }, { &Rt.Spread, &Rt.SpreadSurface, D3DFMT_G16R16F },	// (2026-11-07: + y the hit distance)
		{ &Rt.MarchHit, &Rt.MarchHitSurface, D3DFMT_R16F },	// UNOFFICIAL 2026-11-07 the RT reflection denoiser
		{ &Rt.Bounce, &Rt.BounceSurface, D3DFMT_A16B16G16R16F } };	// UNOFFICIAL 2026-11-07 (perf-reflfix) MetalBounce
	for (auto& i : images)
		if (FAILED(device->CreateTexture(RtWidth(), RtHeight(), 1, D3DUSAGE_RENDERTARGET, i.format, D3DPOOL_DEFAULT, i.texture, NULL)) ||
			FAILED((*i.texture)->GetSurfaceLevel(0, i.surface))) {
			Logger::Log("UNOFFICIAL Reflections: the RT images could not be created; RT reflections are off.");
			rtTraceFailed = true;
			for (auto& j : images) {
				if (*j.surface) { (*j.surface)->Release(); *j.surface = nullptr; }
				if (*j.texture) { (*j.texture)->Release(); *j.texture = nullptr; }
			}
			return false;
		}
	return true;
}

// RayGen (the march + the rays) into the RT images, the helper traces them at the RT core's late exchange, Resolve shades into the
// trace's target. False before anything is drawn into target: the caller draws the normal trace. (A helper that has nothing this
// frame costs the RayGen pass, then the normal trace.)
// UNOFFICIAL 2026-11-11 (RideMainExchange) RtTrace's first half moved here unchanged, so RtRideBeforeFrame can draw it before the
// frame's main exchange: the frame's weapon / water / lamps, RayGen into Rt.March / Dir / Ray / MarchHit, the helper pass's constants.
bool ReflectionsEffect::RtRayGen(IDirect3DDevice9* Device) {
	if (!RtWanted() || !RtImages()) return false;
	// SplitTest (no helper): RayGen casts no ray, so Resolve must give the normal trace's picture exactly (the split checked on any GPU).
	rtRays = RtCoreClient::Ready();
	weaponFrame = rtRays && Settings.RtWeapon > 0.0f;	// UNOFFICIAL 2026-10-30 (2026-11-19: supported in RenderRect sub-rect frames too)
	waterFrame = rtRays && (Settings.WaterReflect || Settings.RtWater) && !TheShaderManager->GameState.isUnderwater;	// UNOFFICIAL 2026-10-31 / 2026-12-01 unified water upgrades to RT automatically
	if (rtRays && Settings.RtHitLamps) RtGatherLamps(Settings.RtDistance); else { RtLampCount = 0; RtFlashIndex = -1; RtFlashCode = 0.0f; }	// UNOFFICIAL 2026-10-29 (before RayGen: both passes read them)
	if (!ExtRender(Device, Rt.MarchSurface, Rt.MarchSurface, 8, false, Rt.MarchSurface)) return false;
	if (rtRays) {
		// The pass constants: the camera as RtSunShadows gives it (scene space = world minus CameraPosition, eye RtCore::Eye()), the sun, RayGen's pixel rule.
		const D3DXMATRIX& view = TheRenderManager->viewMatrix;
		const D3DXMATRIX& proj = TheRenderManager->projMatrix;
		const D3DXVECTOR4& sun = TheShaderManager->ShaderConst.SunDir;
		// (2026-10-31: with the core's FarObjectLOD the rays reach the far ring's edge: the skyline past SceneRadius)
		// (2026-11-07, RT-DETAIL-GAPS.md 7: PTRealtime turns the core's FarLandLOD on by itself, RtCore.cpp Gather)
		const float reach = TheSettingManager->GetSettingI("Main.Main.RayTracing", "FarObjectLOD") != 0 ||
			TheSettingManager->GetSettingI("Main.Main.RayTracing", "FarLandLOD") != 0 ||
			TheSettingManager->GetSettingI("Main.Main.RayTracing", "PTRealtime") != 0 ?
			(std::max)(Settings.RtDistance, TheSettingManager->GetSettingF("Main.Main.RayTracing", "FarRadius")) : Settings.RtDistance;
		// UNOFFICIAL 2026-11-03 RenderScale < 1: in a rect frame the helper traces the top-left rect of the half-size images (RenderRect::
		// Width / Height of them, the part the D3D9 passes' ApplyViewport draws); RayGen wrote "no ray" past it.
		RtTraceWidth = RenderRect::Width(RtWidth());
		RtTraceHeight = RenderRect::Height(RtHeight());
		RtPending.size = D3DXVECTOR4((float)RtTraceWidth, (float)RtTraceHeight, reach, (Settings.RtSunShadows ? 1.0f : 0.0f) + (Settings.RtAlphaSolid ? 2.0f : 0.0f));	// w: + 2 AlphaSolid
		RtPending.forward = D3DXVECTOR4(view._13, view._23, view._33, 0.0f);
		RtPending.right = D3DXVECTOR4(view._11 / proj._11, view._21 / proj._11, view._31 / proj._11, 1.0f / WeaponFovScale());	// w: the weapon's
		RtPending.up = D3DXVECTOR4(view._12 / proj._22, view._22 / proj._22, view._32 / proj._22, Settings.RtMetalBounce);	// w (2026-11-07 perf-reflfix): MetalBounce
		const D3DXVECTOR3 eye = RtCore::Eye();	// the eye in scene space (2026-10-29 rt-sun-core 4ba2abfd: CameraLocation reads ~0 in game)
		RtPending.origin = D3DXVECTOR4(eye.x, eye.y, eye.z, Settings.RtDebugView == 5 ? 1.0f : 0.0f);	// w: the alignment check
		D3DXVECTOR3 toSun(sun.x, sun.y, sun.z);
		D3DXVec3Normalize(&toSun, &toSun);
		RtPending.sun = D3DXVECTOR4(toSun.x, toSun.y, toSun.z, RtSunAmount() > 0.0f ? 1.0f : 0.0f);
		RtPending.layout = D3DXVECTOR4(Constants.Layout.x, Constants.Layout.y, 1.0f / TheRenderManager->width, 1.0f / TheRenderManager->height);
		if (RenderRect::Active()) {
			// UNOFFICIAL 2026-11-03 RenderScale < 1: the helper rebuilds each surface at uv = (pixel + 0.5) x layout.xy - 0.5 x (layout.xy -
			// layout.zw), RayGen's pixel centre as a texture coordinate; divided by the rect's scale, that is the screen point it shows
			// (rectToScreen), what its camera rays want. Plus the depth's jitter (TAAEffect::DepthJitterUV, screen uv: a depth texel lies on
			// the ray through uv + jitter; 1 / scale bigger on screen than at RenderScale 1). The constants are full (then 496 of 512 bytes, up.w
			// alone free), so it rides in forward as a shear: the helper's point is forward + right (2u - 1) - up (2v - 1), and u + jx, v + jy
			// add 2 jx right - 2 jy up. Rect frames only (RenderScale 1 untouched, as RT AO's).
			RtPending.layout.x /= RenderRect::ScaleX;
			RtPending.layout.z /= RenderRect::ScaleX;
			RtPending.layout.y /= RenderRect::ScaleY;
			RtPending.layout.w /= RenderRect::ScaleY;
			if (TAAEffect* taa = TheShaderManager->Effects.TAA) {
				const D3DXVECTOR2 j = taa->DepthJitterUV();
				RtPending.forward.x += 2.0f * j.x * RtPending.right.x - 2.0f * j.y * RtPending.up.x;
				RtPending.forward.y += 2.0f * j.x * RtPending.right.y - 2.0f * j.y * RtPending.up.y;
				RtPending.forward.z += 2.0f * j.x * RtPending.right.z - 2.0f * j.y * RtPending.up.z;
			}
			static bool logged = false;
			if (!logged) {
				logged = true;
				Logger::Log("UNOFFICIAL Reflections: RT traced in the RenderScale rect: %ux%u of %ux%u (RayGen, the helper, Resolve, the denoiser, the sky panorama and the composite as Vulkan passes).",
					RtTraceWidth, RtTraceHeight, RtWidth(), RtHeight());
			}
		}
		// forward.w: the lamp count (integer part; RtGatherLamps ran before RayGen, ExtRender 8 uploads the same lamps for Resolve) +
		// RoughReach (fraction part, below 1: a rough ray's reach share at roughness 1).
		RtPending.forward.w = (float)RtLampCount + std::clamp(Settings.RtRoughReach, 0.0f, 0.99f);
		memcpy(RtPending.lamps, RtLampData, sizeof(RtLampData));
		// UNOFFICIAL 2026-11-07 (perf-reflfix2) frame: x a frame number, y 1 = MetalBounce samples its metal's GGX lobe (a new direction every
		// frame) because something averages the frames: the RT reflection denoiser, or DLSS RR (the raw resolve); without either the bounce
		// stays the exact mirror direction (a mirror pixel keeps no Temporal history: the samples' noise would show as it is)
		RtPending.frame = D3DXVECTOR4((float)(TheFrameRateManager->FrameNumber & 0xFFFFu),
			-mirrorJitterCode, (float)(RtFlashIndex + 1), RtFlashCode);	// (2026-11-08 perf-reflfix4) y: -MirrorJitter's code (0 off)	// zw: the flashlight (perf-reflfix2); y 0 (2026-11-08 perf-reflfix3: the bounce's lobe sample is fixed per pixel, ReflectionsRTBody.glsl; 2 = test 11's per-frame sample, the host's test only)
	}
	return true;
}

bool ReflectionsEffect::RtTrace(IDirect3DDevice9* Device, IDirect3DSurface9* target) {
	rtResolved = false;
	// UNOFFICIAL 2026-11-11 [Shaders.Reflections.RT] RideMainExchange: this frame's RayGen was drawn before RtCore::Frame and the helper
	// traced its rays in the frame's main exchange (Rt.Hit / Shade / Bounce are copied out already): straight to Resolve, no exchange
	// here. Only when that RayGen was drawn with what this trace would use now (the same noise frame, denoiser mode and MirrorJitter
	// point; RenderBuffers set them again just before this call). Anything else: the whole old path below, with its own exchange.
	const UINT now = TheFrameRateManager->FrameNumber;
	bool rode = false;
	if (rtRideFrame == now) {
		rode = RtRideRecordedFrame == now && rtRays && RtWanted() && rtRideNoise == Constants.Data2.w && rtRideDenoise == rtDenoiseFrame &&
			rtRideJitter == mirrorJitterCode;
		if (rode) rtRideFrames++; else rtRideMissed++;
		if (GpuTimer::Enabled && ((rtRideFrames + rtRideMissed) % 600) == 0)
			Logger::Log("UNOFFICIAL Reflections: RideMainExchange: %u frames' rays rode the main exchange, %u were armed but made their own exchange "
				"(the main exchange was full, did not run, or the frame's mode changed).", rtRideFrames, rtRideMissed);
	}
	bool traced = rode;
	if (!rode) {
		weaponFrame = false;
		waterFrame = false;
		if (!RtRayGen(Device)) return false;
		traced = !rtRays;	// SplitTest: nothing to trace
		if (rtRays) {
			static GpuTimer exchangeTimer("  Reflections RT (exchange)");
			GpuProfileScope gpu(exchangeTimer, Device);
			traced = RtCoreClient::Exchange(Device, RtUser) && RtRecorded;
		}
	}
	if (!traced) {
		weaponFrame = false;
		waterFrame = false;
		if (++rtFallbackFrames == 1) Logger::Log("UNOFFICIAL Reflections: RT is on but the RT helper traced nothing this frame; the normal trace is drawn (logged once).");
		return false;
	}
	Device->SetRenderTarget(0, target);
	if (!ExtRender(Device, target, target, 9, false, target)) { weaponFrame = false; waterFrame = false; return false; }
	rtResolved = true;	// UNOFFICIAL 2026-10-29: the blur passes read Rt.Spread this frame
	if (++rtTraceFrames == 1) Logger::Log("UNOFFICIAL Reflections: the trace runs with RT ([Shaders.Reflections.RT]%s).", rtRays ? "" : ", SplitTest: no rays");
	return true;
}

// UNOFFICIAL 2026-11-11 [Shaders.Reflections.RT] RideMainExchange (default off; cloud bench 029: "Reflections RT (exchange)" 0.7-1.1 ms
// a frame beside the main exchange's 1.1-2.6 ms, the helper's reflection pass itself 0.01-0.08 ms: the cost is the second round trip).
// Why there was a second one: the helper's inputs are RayGen's two images (Rt.Dir, Rt.Ray), and RayGen ran inside the Reflections step
// of the chain, long after RtCore::Frame, because it was the screen trace's first half: its march reads the lit picture. With RaysOnly
// (default since 2026-11-07) the march is skipped, and what is left of RayGen reads only things that exist before RtCore::Frame: the
// depth, the normals, the first-person depth and weapon mask, the glass mask, TESR_MaterialBuffer, the ortho map, and MaterialAware's
// material buffer, which CaptureMaterial fills from the scene's alpha (drawn here first, from the game target's own texture: the
// chain's ChainBegin, which normally hands that texture to the effects, comes later). So: capture, RayGen, arm the Point-0 rider;
// RtCore::Frame's exchange traces the rays with the other effects' passes; RtTrace goes straight to Resolve. Same frame's data
// throughout: no latency, no reprojection. Not armed (RtTrace then runs as before, with its own exchange): RaysOnly off or an RT
// DebugView (the march runs), SplitTest, the path tracer replacing the scene (it writes the scene between here and the chain), the
// game target not a single-level texture while MaterialAware needs it, nothing reflecting, the helper not up.
void ReflectionsEffect::RtRideBeforeFrame(IDirect3DDevice9* Device, IDirect3DSurface9* GameTarget) {
	if (!Settings.RtRideMain) return;
	const UINT now = TheFrameRateManager->FrameNumber;
	const int rtView = (Settings.RtDebugView == 0 && Settings.RtRaysOnly) ? 3 : Settings.RtDebugView;	// (as ExtRender's RtConstants)
	const char* why = nullptr;
	if (!Enabled || !Effect || !GameTarget || !RtEffect) why = "Reflections is off or not loaded";
	else if (!RtUserWants()) why = "RT reflections do not trace (off, the Vegas Shaders DXVK passes off, or the path tracer has them stand down)";
	else if (Settings.RtSplitTest) why = "SplitTest";
	else if (!RtWanted() || !RtCoreClient::Ready()) why = "the RT helper is not up yet (or an RT pass failed)";
	else if (rtView != 3) why = "RaysOnly is off or an RT DebugView is set: RayGen's screen march reads the lit picture, which does not exist yet";
	else if (RtPathTrace::Replacing()) why = "the path tracer replaces the scene this frame";
	else if (TheShaderManager->GameState.isUnderwater) why = "under water";
	if (!why && Textures.MaterialSurface && Settings.MaterialAware > 0 && !MaterialCopySkipped()) {	// (2026-11-20 UnifiedReflections: no copy to make)
		// CaptureMaterial reads the scene through TESR_RenderedBuffer; before ChainBegin that slot is not the scene yet, so it points at
		// the game target's own texture for this one pass (what the frame chain publishes there later), then back.
		IDirect3DTexture9* gameTexture = nullptr;
		if (FAILED(GameTarget->GetContainer(IID_IDirect3DTexture9, (void**)&gameTexture)) || !gameTexture || gameTexture->GetLevelCount() != 1)
			why = "the scene's target is not a plain texture (MaterialAware's capture cannot read it this early)";
		else {
			IDirect3DTexture9* const savedTexture = TheTextureManager->RenderedTexture;
			IDirect3DSurface9* const savedSurface = TheTextureManager->RenderedSurface;
			TheTextureManager->RenderedTexture = gameTexture;
			TheTextureManager->RenderedSurface = GameTarget;
			CaptureMaterial(Device);
			TheTextureManager->RenderedTexture = savedTexture;
			TheTextureManager->RenderedSurface = savedSurface;
			materialEarlyFrame = now;	// the chain's MaterialCapture step returns at once this frame
			Device->SetRenderTarget(0, GameTarget);
		}
		if (gameTexture) gameTexture->Release();
	}
	if (!why && !ShouldRender()) why = "nothing on screen reflects (the Reflections step does not run)";
	if (!why) {
		bool rrRaw, temporal;
		RtFrameMode(rrRaw, temporal);
		Constants.Data2.w = RtNoiseFrame(temporal, rrRaw);	// RayGen's noise frame (RenderBuffers sets the same again)
		weaponFrame = false;
		waterFrame = false;
		const bool drawn = RtRayGen(Device);
		Device->SetRenderTarget(0, GameTarget);
		if (!drawn || !rtRays) { weaponFrame = false; waterFrame = false; why = "the RayGen pass could not be drawn"; }
		else {
			if (!RtRideUserAdded) { RtRideUserAdded = true; RtCore::AddUser(RtRideUser); }	// last in the core's list (see RtRideUser)
			rtRideFrame = now;
			rtRideNoise = Constants.Data2.w;
			rtRideDenoise = rtDenoiseFrame;
			rtRideJitter = mirrorJitterCode;
			RtRideArmedFrame = now;
		}
	}
	// one line per change of state (the first 12), so a log shows whether the second round trip is gone and why not
	static const char* told = (const char*)1;
	static int toldCount = 0;
	if (why != told && toldCount < 12) {
		toldCount++;
		told = why;
		if (why) Logger::Log("UNOFFICIAL Reflections: RideMainExchange is on but not used now: %s. The reflection rays make their own exchange, as before.", why);
		else Logger::Log("UNOFFICIAL Reflections: RideMainExchange: RayGen is drawn before the frame's main RT exchange and the reflection rays ride it "
			"(no \"Reflections RT (exchange)\" round trip; RT lamps for the hits %d, weapon %d, water %d).", RtLampCount, weaponFrame ? 1 : 0, waterFrame ? 1 : 0);
	}
}

void ReflectionsEffect::RegisterConstants() {
	TheShaderManager->RegisterConstant("TESR_ReflectionsData", &Constants.Data);
	TheShaderManager->RegisterConstant("TESR_ReflectionsData2", &Constants.Data2);
	TheShaderManager->RegisterConstant("TESR_ReflectionsData3", &Constants.Data3);
	TheShaderManager->RegisterConstant("TESR_ReflectionsData4", &Constants.Data4);
	TheShaderManager->RegisterConstant("TESR_ReflectionsLayout", &Constants.Layout);
	TheShaderManager->RegisterConstant("TESR_ReflectionsReproject", (D3DXVECTOR4*)&Constants.Reproject);
	TheShaderManager->RegisterConstant("TESR_ReflectionsCube", &Constants.Cube);
	TheShaderManager->RegisterConstant("TESR_ReflectionsCube2", &Constants.Cube2);
	TheShaderManager->RegisterConstant("TESR_ReflectionsGrid", &Constants.Grid);
	TheShaderManager->RegisterConstant("TESR_ReflectionsGrid2", &Constants.Grid2);
	TheShaderManager->RegisterConstant("TESR_ReflectionsGrid3", &Constants.Grid3);
	TheShaderManager->RegisterConstant("TESR_ReflectionsMaterial", &Constants.Material);
	TheShaderManager->RegisterConstant("TESR_ReflectionsGBuffer", &Constants.GBuffer);	// UNOFFICIAL 2026-11-20 UnifiedReflections (REFL_GBUFFER_ON)
	TheShaderManager->RegisterConstant("TESR_ReflectionsFilm", &Constants.Film);	// UNOFFICIAL 2026-11-20 unified reflections step 2 (REFL_GBUFFER_ON)
	TheShaderManager->RegisterConstant("TESR_ReflectionsWetFx", &Constants.WetFx);
	TheShaderManager->RegisterConstant("TESR_ReflectionsWetFx2", &Constants.WetFx2);
	TheShaderManager->RegisterConstant("TESR_RTWaterData", &Constants.WaterData);	// UNOFFICIAL 2026-10-31 RT water (the water shaders)
	TheShaderManager->RegisterConstant("TESR_RTWaterReproject", (D3DXVECTOR4*)&Constants.WaterReproject);
	TheShaderManager->RegisterConstant("TESR_ReflReplaceReproject", (D3DXVECTOR4*)&Constants.ReplaceReproject);	// (2026-11-24 ReplaceForward, EnvTemplate.hlsl)
	TheShaderManager->RegisterConstant("TESR_ReflReplace", (D3DXVECTOR4*)ReflMaterial::ForwardReplace);	// UNOFFICIAL 2026-11-12 ReplaceForward (EnvTemplate.hlsl; core/ReflMaterial.h keeps it 0 outside the world scene)
	TheShaderManager->RegisterConstant("TESR_ReflReplaceTexel", (D3DXVECTOR4*)ReflMaterial::ForwardReplaceTexel);	// P3 fix: half-res texel step & min UV clamp
}

void ReflectionsEffect::RegisterTextures() {
	const UINT w = MaxQuality::Reduced(TheRenderManager->width, 2), h = MaxQuality::Reduced(TheRenderManager->height, 2);
	TheTextureManager->InitTexture("TESR_ReflectionsTrace", &Textures.TraceTexture, &Textures.TraceSurface, w, h, D3DFMT_A16B16G16R16F);
	TheTextureManager->InitTexture("TESR_ReflectionsBuffer", &Textures.BufferTexture, &Textures.BufferSurface, w, h, D3DFMT_A16B16G16R16F);
	TheTextureManager->InitTexture("TESR_ReflectionsTemp", &Textures.TempTexture, &Textures.TempSurface, w, h, D3DFMT_A16B16G16R16F);
	TheTextureManager->InitTexture("TESR_ReflectionsHistory", &Textures.HistoryTexture, &Textures.HistorySurface, w, h, D3DFMT_A16B16G16R16F);
	TheTextureManager->InitTexture("NVR_ReflectionsMeta", &Textures.MetaTexture, &Textures.MetaSurface, w, h, D3DFMT_A16B16G16R16F);
	Constants.Layout = D3DXVECTOR4(1.0f / w, 1.0f / h, 0.0f, 0.0f);
	EnsureDeviceResources(TheRenderManager->device);
	TheTextureManager->RegisterTexture("TESR_ReflectionsCapture", &Cubes.CaptureLastSlot);
	TheTextureManager->RegisterTexture("TESR_ReflectionsCaptureNew", &Cubes.CaptureNewSlot);
	TheTextureManager->RegisterTexture("TESR_ReflectionsEnv", &Cubes.EnvSlot);
	TheTextureManager->RegisterTexture("TESR_ReflectionsGridLight", &GridLightSlot);	// UNOFFICIAL 2026-10-19 (GridStep)
	TheTextureManager->RegisterTexture("TESR_ReflectionsGridColor", &GridColorSlot);
}

bool ReflectionsEffect::EnsureDeviceResources(IDirect3DDevice9* device) {
	if (!device) return false;
	const UINT w = MaxQuality::Reduced(TheRenderManager->width, 2), h = MaxQuality::Reduced(TheRenderManager->height, 2);
	if (!Textures.TraceDistTexture && w > 0 && h > 0) {
		if (FAILED(device->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_R16F, D3DPOOL_DEFAULT, &Textures.TraceDistTexture, NULL)) &&
			FAILED(device->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &Textures.TraceDistTexture, NULL))) {
			Logger::Log("UNOFFICIAL Reflections: half-res trace hit-distance texture could not be created; running without raster hit-distance reprojection.");
		} else if (FAILED(Textures.TraceDistTexture->GetSurfaceLevel(0, &Textures.TraceDistSurface))) {
			Textures.TraceDistTexture->Release();
			Textures.TraceDistTexture = nullptr;
			Textures.TraceDistSurface = nullptr;
		}
	}
	// UNOFFICIAL 2026-10-20 MaterialAware: the material buffer (full resolution, 8 bits a channel: r roughness, g metal, b known), only
	// when the shaders were compiled with it.
	if (ReflMaterial::CompiledIn() && !Textures.MaterialTexture &&
		(FAILED(device->CreateTexture(TheRenderManager->width, TheRenderManager->height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8,
			D3DPOOL_DEFAULT, &Textures.MaterialTexture, NULL)) || FAILED(Textures.MaterialTexture->GetSurfaceLevel(0, &Textures.MaterialSurface)))) {
		Logger::Log("UNOFFICIAL Reflections: the material buffer could not be created; MaterialAware is off.");
		if (Textures.MaterialTexture) { Textures.MaterialTexture->Release(); Textures.MaterialTexture = nullptr; }
		Textures.MaterialSurface = nullptr;
	}

	if (Cubes.Env || cubeInitFailed) return Cubes.Env != nullptr;
	// The surroundings cube (FP16). If any part fails, the cube stays off (CubeMap is ignored).
	cubeSize = Settings.CubeResolution >= 256 ? 256u : (Settings.CubeResolution <= 64 ? 64u : 128u);
	worldCubeSize = cubeSize >= 256u ? 128u : 64u;
	cubeLevels = cubeSize >= 256 ? 9u : (cubeSize <= 64 ? 7u : 8u);
	bool ok = true;
	for (int c = 0; c < 2 && ok; c++) {
		ok = SUCCEEDED(device->CreateCubeTexture(cubeSize, cubeLevels, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &Cubes.Capture[c], NULL));
		for (UINT m = 0; m < cubeLevels && ok; m++)
			for (int f = 0; f < 6 && ok; f++)
				ok = SUCCEEDED(Cubes.Capture[c]->GetCubeMapSurface((D3DCUBEMAP_FACES)f, m, &Cubes.CaptureMipFace[c][m][f]));
		for (int f = 0; f < 6 && ok; f++) Cubes.CaptureFace[c][f] = Cubes.CaptureMipFace[c][0][f];
	}
	if (ok) {
		bool depthOk = true;
		for (int c = 0; c < 2 && depthOk; c++) {
			depthOk = SUCCEEDED(device->CreateCubeTexture(cubeSize, 1, D3DUSAGE_RENDERTARGET, D3DFMT_R16F, D3DPOOL_DEFAULT, &Cubes.CaptureDepth[c], NULL)) ||
				SUCCEEDED(device->CreateCubeTexture(cubeSize, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &Cubes.CaptureDepth[c], NULL));
			for (int f = 0; f < 6 && depthOk; f++)
				depthOk = SUCCEEDED(Cubes.CaptureDepth[c]->GetCubeMapSurface((D3DCUBEMAP_FACES)f, 0, &Cubes.CaptureDepthFace[c][f]));
		}
		if (!depthOk) {
			for (int c = 0; c < 2; c++) {
				for (int f = 0; f < 6; f++) if (Cubes.CaptureDepthFace[c][f]) { Cubes.CaptureDepthFace[c][f]->Release(); Cubes.CaptureDepthFace[c][f] = nullptr; }
				if (Cubes.CaptureDepth[c]) { Cubes.CaptureDepth[c]->Release(); Cubes.CaptureDepth[c] = nullptr; }
			}
			Logger::Log("UNOFFICIAL Reflections: capture depth cubemap could not be created; rolling capture runs without parallax reprojection.");
		}
	}
	if (ok) ok = SUCCEEDED(device->CreateCubeTexture(cubeSize, cubeLevels, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &Cubes.Env, NULL));
	for (UINT m = 0; m < cubeLevels && ok; m++)
		for (int f = 0; f < 6 && ok; f++) ok = SUCCEEDED(Cubes.Env->GetCubeMapSurface((D3DCUBEMAP_FACES)f, m, &Cubes.EnvFace[m][f]));
	if (!ok) {
		Logger::Log("UNOFFICIAL Reflections: the surroundings cube could not be created; reflections use the sky only.");
		cubeInitFailed = true;
		for (int c = 0; c < 2; c++) {
			for (UINT m = 0; m < MaxCubeLevels; m++)
				for (int f = 0; f < 6; f++)
					if (Cubes.CaptureMipFace[c][m][f]) { Cubes.CaptureMipFace[c][m][f]->Release(); Cubes.CaptureMipFace[c][m][f] = nullptr; }
			for (int f = 0; f < 6; f++) {
				Cubes.CaptureFace[c][f] = nullptr;
				if (Cubes.CaptureDepthFace[c][f]) { Cubes.CaptureDepthFace[c][f]->Release(); Cubes.CaptureDepthFace[c][f] = nullptr; }
			}
			if (Cubes.CaptureDepth[c]) { Cubes.CaptureDepth[c]->Release(); Cubes.CaptureDepth[c] = nullptr; }
			if (Cubes.Capture[c]) { Cubes.Capture[c]->Release(); Cubes.Capture[c] = nullptr; }
		}
		for (UINT m = 0; m < MaxCubeLevels; m++)
			for (int f = 0; f < 6; f++)
				if (Cubes.EnvFace[m][f]) { Cubes.EnvFace[m][f]->Release(); Cubes.EnvFace[m][f] = nullptr; }
		if (Cubes.Env) { Cubes.Env->Release(); Cubes.Env = nullptr; }
	}
	if (ok && !Cubes.World) {
		bool worldOk = SUCCEEDED(device->CreateCubeTexture(worldCubeSize, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &Cubes.World, NULL));
		for (int f = 0; f < 6 && worldOk; f++)
			worldOk = SUCCEEDED(Cubes.World->GetCubeMapSurface((D3DCUBEMAP_FACES)f, 0, &Cubes.WorldFace[f]));
		if (worldOk) {
			if (FAILED(device->CreateDepthStencilSurface(worldCubeSize, worldCubeSize, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0, TRUE, &Cubes.WorldDepth, NULL)) &&
				FAILED(device->CreateDepthStencilSurface(worldCubeSize, worldCubeSize, D3DFMT_D16, D3DMULTISAMPLE_NONE, 0, TRUE, &Cubes.WorldDepth, NULL))) {
				worldOk = false;
			}
		}
		if (!worldOk) {
			for (int f = 0; f < 6; f++) if (Cubes.WorldFace[f]) { Cubes.WorldFace[f]->Release(); Cubes.WorldFace[f] = nullptr; }
			if (Cubes.World) { Cubes.World->Release(); Cubes.World = nullptr; }
			if (Cubes.WorldDepth) { Cubes.WorldDepth->Release(); Cubes.WorldDepth = nullptr; }
			Logger::Log("UNOFFICIAL Reflections: native 3D world cubemap could not be created; falling back to analytical sky/grid cube.");
		}
	}
	return ok;
}

// UNOFFICIAL 2026-10-18: one line on what the trace's history and the surroundings cube did since the last report (only when it drew).
void ReflectionsEffect::ReportHistory(const char* when) {
	if (!stats.drawn && !cubeSteps) return;
	char text[256];
	stats.Describe(text, sizeof(text));
	Logger::Log("UNOFFICIAL Reflections temporal history (%s, Temporal %.2f): %s; cube: %u updates, %u emptied first; light grid: read on %u of %u frames with GridFallback on",
		when, Settings.Temporal, text, cubeSteps, cubeEmptied, gridUsedFrames, gridFrames);
	stats.Reset();
	cubeSteps = cubeEmptied = 0;
	gridFrames = gridUsedFrames = 0;
}

// UNOFFICIAL 2026-10-19 GridFallback: AmbientLight's light grid as the far / off-screen fallback of the trace. Read only while
// AmbientLight keeps a grid up (on, GridBounce above 0) and it was finished a moment ago (it is redrawn every few frames, and
// at once when it moves); its corner goes with the finished grid. AmbientLight draws before this effect in the frame, so
// the grid read here is this frame's (or the last one it made). Nothing extra is drawn: the trace reads what is there.
void ReflectionsEffect::GridStep() {
	const AmbientLightEffect* ambient = TheShaderManager->Effects.AmbientLight;
	const UINT now = TheFrameRateManager->FrameNumber;
	// Indoors only (user 2026-10-19: outdoors it measured ~nothing, rays there go to the sky and the cube).
	bool use = Settings.GridFallback && !TheShaderManager->GameState.isExterior && ambient && ambient->Enabled && ambient->IsLoaded() && ambient->gridBounce > 0.0f &&
		ambient->gridValid && now - ambient->gridRenderedFrame <= 120 && !TheShaderManager->GameState.isCameraCut;
	IDirect3DTexture9* light = use ? ambient->gridAccum[ambient->gridAccumIndex] : nullptr;
	IDirect3DTexture9* colour = use && ambient->gridColorValid ? ambient->gridAccumColor[ambient->gridAccumIndex] : nullptr;
	use = use && light;
	if (Settings.GridFallback) {
		gridFrames++;
		if (use) gridUsedFrames++;
	}
	GridLightSlot = light;
	GridColorSlot = colour;
	Constants.Grid2 = D3DXVECTOR4(use ? 1.0f : 0.0f, Settings.GridBrightness, colour ? 1.0f : 0.0f, Settings.CubeStrength);	// w: CubeStrength (EnvAlong; a lane nothing else reads)
	if (!use) return;
	const NiPoint3 camera = WorldSceneGraph->camera->m_worldTransform.pos;
	Constants.Grid = D3DXVECTOR4((float)(ambient->gridOrigin[0] - camera.x), (float)(ambient->gridOrigin[1] - camera.y),
		(float)(ambient->gridOrigin[2] - camera.z), ambient->gridCell);
	Constants.Grid3 = D3DXVECTOR4(ambient->sceneLight.x, ambient->sceneLight.y, ambient->sceneLight.z, 0.0f);
}

void ReflectionsEffect::UpdateConstants() {
	const bool exterior = TheShaderManager->GameState.isExterior;

	// Wetness: the rain falling now. UNOFFICIAL 2026-10-19 (P81 tester report: "wet ground / reflections stay after rain in
	// shadowed areas"): it used to follow Wet World's puddle level too, which dries over minutes, so ALL flat ground kept
	// mirroring long after the rain (seen most in shade, where the bright surroundings stand out against the dark ground)
	// while Wet World itself had dried everything but the puddles in hollows. The puddles keep their own wet look (Wet World).
	const float wet = RainState::Rain();	// (2026-11-21 the one rain clock, core/RainState.h: Wetness Effects' Raining)

	const float reflectivity = exterior ? Settings.ReflectivityExterior : Settings.ReflectivityInterior;	// UNOFFICIAL 2026-10-25
	Constants.Data.x = (exterior ? Settings.GroundSheen : Settings.InteriorFloors) * reflectivity;
	Constants.Data.y = exterior ? wet * Settings.RainWetness : 0.0f;
	PuddlesShaders* puddles = TheShaderManager->Shaders.Puddles;
	PuddlesActive = exterior && puddles && puddles->ReflectionsWanted();
	WetnessEffectsShaders* wetFx = TheShaderManager->Shaders.Wetness;
	const bool wetFxActive = Settings.ForwardWetFilm && exterior && wetFx && wetFx->Enabled && wetFx->Constants.Flags.x > 0.5f;
	const int skyMode = TheSettingManager->GetSettingI("Shaders.PBR.Main", "SkylightingMode");
	if (wetFxActive) {
		Constants.WetFx = D3DXVECTOR4(1.0f + (skyMode == 1 ? 2.0f : 0.0f),
			wetFx->Constants.Data.x * wetFx->Constants.Params.x, wetFx->Constants.Data.y, wetFx->Constants.Params.z);
		Constants.WetFx2 = D3DXVECTOR4(wetFx->Constants.Params.y, puddles ? puddles->Constants.Look.x : Settings.WetRoughness,
			Constants.WetFx2.z, PuddlesActive ? 1.0f : 0.0f);
	}
	else {
		Constants.WetFx = D3DXVECTOR4(0.0f, 0.0f, 0.0f, 0.0f);
		Constants.WetFx2 = D3DXVECTOR4(0.0f, puddles ? puddles->Constants.Look.x : Settings.WetRoughness, Constants.WetFx2.z, PuddlesActive ? 1.0f : 0.0f);
	}
	Constants.Data4.y = Constants.Data.y > 0.0f || PuddlesActive || wetFxActive ? 1.0f : 0.0f;
	if (Constants.Data4.y > 0.0f) TheShaderManager->orthoRequired = true;
	Constants.Data.z = Settings.Roughness;
	Constants.Data.w = Settings.WetRoughness;
	Constants.Data2.x = Settings.MaxDistance;
	Constants.Data2.y = (float)Settings.Steps;
	Constants.Data2.z = Settings.Thickness;
	Constants.Data3.y = Settings.BlurRadius;
	Constants.Data3.z = (float)Settings.DebugView;
	// UNOFFICIAL 2026-10-28: RT DebugView 1, 2, 4 are trace colours, shown as the composite shows DebugView 6's (as they are).
	if (Settings.RtDebugView > 0 && Settings.RtDebugView != 3 && RtWanted()) Constants.Data3.z = 6.0f;
	Constants.Data3.w = exterior ? (Settings.SkyFallback ? 1.0f : -1.0f) : 0.0f;	// (2026-12-03) 1 outdoors on, -1 outdoors off, 0 indoors
	Constants.Data4.x = Settings.DrawDistance;
	Constants.Data4.z = Settings.ReflectAdd;
	Constants.Data4.w = Settings.SpecularOcclusion;
	Constants.Layout.z = Settings.SpecularOcclusionLevel;
	Constants.Layout.w = Settings.MaterialRoughnessScale;
	// UNOFFICIAL 2026-10-20 MaterialAware: x is set again by CaptureMaterial (1 only when the buffer was filled this frame).
	Constants.Material = D3DXVECTOR4(Settings.MaterialAware == 1 && materialFilled ? 1.0f : 0.0f, Settings.MaterialMaxRoughness, Settings.MaterialReflect * reflectivity, 0.0f);
	WeaponMask::Wanted = WeaponReflectionsActive() && !Settings.RtWeaponHands;
}

bool ReflectionsEffect::NonRtWeaponActive() const {
	return !ExtFailed && DxvkCompute::PassesOnRect() && !DxvkCompute::KeptOnD3D9(Name);
}

bool ReflectionsEffect::WeaponReflectionsActive() const {
	if (!Enabled || Settings.RtWeapon <= 0.0f || TheShaderManager->GameState.isUnderwater) return false;
	if (RtWanted() && RtCoreClient::Ready()) return true;
	return NonRtWeaponActive();
}

// UNOFFICIAL 2026-10-20 MaterialAware (core/ReflMaterial.h): the world scene left each known material in the scene's alpha; it is
// copied out into the material buffer (technique 7) at the start of the chain, before any effect writes the scene.
void ReflectionsEffect::CaptureMaterial(IDirect3DDevice9* Device) {
	// UNOFFICIAL 2026-11-11 (RideMainExchange) this frame's capture ran already, before the main RT exchange (RtRideBeforeFrame, from the
	// same scene: nothing draws into it in between); its answer stands. Never true with the key off.
	if (materialEarlyFrame == TheFrameRateManager->FrameNumber) return;
	materialFilled = false;
	Constants.Material.x = 0.0f;
	if (!Enabled || !Effect || Settings.MaterialAware <= 0 || TheShaderManager->GameState.isUnderwater) return;
	EnsureDeviceResources(Device);
	if (!Textures.MaterialSurface) return;
	if (MaterialCopySkipped()) return;	// UNOFFICIAL 2026-11-20 UnifiedReflections: the passes read the G-buffer's material themselves (no copy)
	static GpuTimer timer("Reflections material copy");
	GpuProfileScope gpu(timer, Device);
	materialOnly = true;
	Device->SetRenderTarget(0, Textures.MaterialSurface);
	Render(Device, Textures.MaterialSurface, Textures.MaterialSurface, 7, false, Textures.MaterialSurface);
	// UNOFFICIAL 2026-10-31 MaterialBufferRoughness for this (D3D9) effect too: where no _rmaos map is seen, the roughness and metal the
	// game's shader lit with (core/CapturedNormals.h, b 0.5: the floor guess takes them, Reflections.fx.hlsl Reflectivity)
	// (2026-11-15 DeferredReflections, core/FdIndirect.h: G-buffer v2's specular bit, model, roughness and metal in its place while it is on)
	if (!FdIndirect::ReflMaterial(Device, Textures.MaterialSurface) && Settings.MaterialBufferRoughness) CapturedNormals::MergeIntoReflMaterial(Device, Textures.MaterialSurface);
	materialOnly = false;
	materialFilled = true;
	Constants.Material.x = Settings.MaterialAware == 1 ? 1.0f : 0.0f;
}

void ReflectionsEffect::BindMaterial() {
	{	// UNOFFICIAL 2026-11-15 DeferredReflections: the shading normals on TESR_NormalsBuffer's stage (2) for the D3D9 passes (RenderBuffers' and
		// the composite's: both call this before their passes; made once a frame); off: nothing set
		std::string normalsName = "TESR_NormalsBuffer";
		IDirect3DBaseTexture9** slot = TheTextureManager->GetTextureSlotByName(normalsName);
		IDirect3DBaseTexture9* normals = slot ? *slot : nullptr;
		IDirect3DBaseTexture9* shading = FdReflNormals(TheRenderManager->device, normals);
		if (shading != normals) SetPassTexture(2, shading);	// set after each pass begins (EffectRecord::PassTextures)
	}
	// 2026-11-19: stage 14 (NVR_ReflectionsSkyVis, unused by CompositePS) carries TESR_AlbedoBuffer for the D3D9 composite's true metal F0;
	// RenderBuffers overwrites stage 14 with skyVis right after BindMaterial when skyVis is bound.
	Constants.WetFx2.z = 0.0f;
	if (CapturedNormals::AlbedoTexture && CapturedNormals::AlbedoData.x > 0.5f) {
		SetPassTexture(14, CapturedNormals::AlbedoTexture);
		const DWORD point14[][2] = { {D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP}, {D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP},
			{D3DSAMP_MAGFILTER, D3DTEXF_POINT}, {D3DSAMP_MINFILTER, D3DTEXF_POINT}, {D3DSAMP_MIPFILTER, D3DTEXF_NONE} };
		for (const auto& s : point14) TheRenderManager->SetSamplerState(14, (D3DSAMPLERSTATETYPE)s[0], s[1]);
		Constants.WetFx2.z = 1.0f;
	}
	// UNOFFICIAL 2026-11-20 UnifiedReflections, the D3D9 technique (REFL_GBUFFER_ON): COLOR2 on the material buffer's stage (15: no copy this
	// frame), COLOR3 on 8 and COLOR1 on 9. Those two are the capture cubes', which only the Capture and Filter techniques read, drawn before
	// this (CubeStep) or never in this frame (RenderCubeOnly runs without RenderBuffers); every pass after it here declares them as 2D.
	Constants.GBuffer = D3DXVECTOR4(GBufferFrame() && FdIndirect::UnifiedCompiledIn() ? 1.0f : 0.0f, CapturedNormals::Data.y, CapturedNormals::Data.z, 0.0f);
	Constants.Film = D3DXVECTOR4(0.0f, 0.0f, 0.0f, Settings.FilmRainScale);
	if (Constants.GBuffer.x > 0.0f) {
		SetPassTexture(15, CapturedNormals::MaterialTexture);
		SetPassTexture(8, CapturedNormals::Texture);
		SetPassTexture(9, CapturedNormals::AlbedoTexture);
		// (2026-11-20 step 2) the film on the history's stage 7, as the Vulkan passes read it (RenderBuffers takes it off for the Temporal pass)
		if (DeferredWetness::FilmWhole()) {
			SetPassTexture(7, DeferredWetness::FilmTexture);
			Constants.Film = D3DXVECTOR4(1.0f, TheShaderManager->GameState.isExterior ? Settings.RainWetness : 0.0f, 1.0f, Settings.FilmRainScale);
			Constants.WetFx.x = 0.0f;	// (2026-11-22 upstream 1.1.3 merge) the G-buffer film is the wetness: not upstream's forward film too
		}
		const DWORD point[][2] = { {D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP}, {D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP},
			{D3DSAMP_MAGFILTER, D3DTEXF_POINT}, {D3DSAMP_MINFILTER, D3DTEXF_POINT}, {D3DSAMP_MIPFILTER, D3DTEXF_NONE} };
		for (const auto& s : point) TheRenderManager->SetSamplerState(15, (D3DSAMPLERSTATETYPE)s[0], s[1]);
		// (8, 9: each pass's SetCT gives them the cubes' states again, so nothing set here would last; the pass's own sampler_state for
		// NVR_ReflectionsGNormals / GAlbedo, POINT, is applied by D3DX at BeginPass, after SetCT: believed, as for every NVR_ sampler)
		return;
	}
	if (!materialFilled || !Textures.MaterialTexture) return;
	SetPassTexture(15, Textures.MaterialTexture);	// set after each pass begins (EffectRecord::PassTextures)
	const DWORD point[][2] = { {D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP}, {D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP},
		{D3DSAMP_MAGFILTER, D3DTEXF_POINT}, {D3DSAMP_MINFILTER, D3DTEXF_POINT}, {D3DSAMP_MIPFILTER, D3DTEXF_NONE} };
	for (const auto& s : point) TheRenderManager->SetSamplerState(15, (D3DSAMPLERSTATETYPE)s[0], s[1]);
}

// UNOFFICIAL 2026-11-20 UnifiedReflections ([Main.Main.Quality], live, test only, off; docs/DESIGN.md "Unified reflections design" step 1): in mode 2
// the passes read the surfaces' material from the G-buffer (Reflections.glsl GBufferMaterial, Reflections.fx.hlsl the same) and MaterialAware's
// copy is not made. On when the switch is (FdIndirect::UnifiedReflectionsOn: mode 2, this frame's COLOR1-3) and the back end that will draw
// reads them: the Vulkan passes always, the D3D9 technique only when compiled with it (on at startup). Decided once a frame, so every pass of
// the frame and the copy step agree; a line in the log whenever the answer changes.
bool ReflectionsEffect::GBufferFrame() {
	const UINT now = TheFrameRateManager->FrameNumber;
	if (gbufferAsked == now) return gbufferOn;
	gbufferAsked = now;
	const bool key = FdIndirect::Key("UnifiedReflections");
	const bool vulkan = !ExtFailed && DxvkCompute::PassesOnRect() && !DxvkCompute::KeptOnD3D9(Name);
	const char* why = nullptr;
	if (key) {
		if (!FdIndirect::UnifiedReflectionsOn()) why = "the G-buffer does not hold this frame's records (COLOR1-3)";
		// (review 2026-11-20) the chain clears CapturedNormals::Data.x later in such a frame (EffectChain.cpp PreStep_SnowAccumulation): COLOR1-3 are
		// at the drawn size while the effects see the upscaled frame
		else if (TAAEffect::UpscaledBeforeEffects()) why = "the frame was upscaled before the effects (RenderScale with LowResEffects off): the G-buffer is at the drawn size";
		else if (!vulkan && !FdIndirect::UnifiedCompiledIn()) why = "the D3D9 technique draws and was not compiled with it (turn it on before starting the game)";
	}
	gbufferOn = key && !why;
	const int state = !key ? 0 : gbufferOn ? 1 : 2;
	if (state != gbufferLogged) {
		gbufferLogged = state;
		if (state == 1) Logger::Log("UNOFFICIAL Reflections UnifiedReflections: on (%s): the material from the G-buffer (COLOR2 roughness, metal, model and specular bit; "
			"COLOR1 the metal's colour; COLOR3 whether the record is the surface on screen), the shading normals; MaterialAware's copy not made", vulkan ? "the Vulkan passes" : "the D3D9 technique");
		else if (state == 2) Logger::Log("UNOFFICIAL Reflections UnifiedReflections: on but not used now: %s", why);
		else Logger::Log("UNOFFICIAL Reflections UnifiedReflections: off (the material from MaterialAware's copy as before)");
	}
	return gbufferOn;
}

bool ReflectionsEffect::MaterialCopySkipped() {
	if (!GBufferFrame()) return false;
	if (!(Settings.RtWeapon > 0.0f && RtWanted())) return true;
	return CapturedNormals::VmCapturedThisFrame(TheFrameRateManager->FrameNumber);
}

bool ReflectionsEffect::MaterialCopyLikelySkipped() const {
	if (!FdIndirect::Base() || !FdIndirect::Key("UnifiedReflections")) return false;
	if (TAAEffect::UpscaledBeforeEffects()) return false;
	const bool vulkan = !ExtFailed && DxvkCompute::PassesOnRect() && !DxvkCompute::KeptOnD3D9(Name);
	if (!vulkan && !FdIndirect::UnifiedCompiledIn()) return false;
	if (Settings.RtWeapon > 0.0f && RtWanted()) {
		if (!TheSettingManager || TheSettingManager->GetSettingI("Main.Main.Quality", "DeferredFirstPerson") == 0)
			return false;
	}
	return true;
}

// UNOFFICIAL 2026-11-20/30 unified reflections: with UnifiedReflections active outdoors in a wet frame, this effect owns wet reflections
// out to DrawDistance (floors + WetWalls): DeferredWetness strips its sky reflection there by the same mask (DWSkyKeep) and WetnessReflections
// skips its trace. Checked against FallbackMayDraw() directly so wet frame 1 is never triple-reflected.
float ReflectionsEffect::WetReach() {
	const UINT now = TheFrameRateManager->FrameNumber;
	if (wetReachAsked == now) return wetReach;
	wetReachAsked = now;
	const bool vulkan = !ExtFailed && DxvkCompute::PassesOnRect() && !DxvkCompute::KeptOnD3D9(Name);
	const NormalsEffect* normals = TheShaderManager->Effects.Normals;
	const bool on = Enabled && Effect && normals && normals->Enabled && FdIndirect::UnifiedReflectionsOn() && (vulkan || FdIndirect::UnifiedCompiledIn()) &&
		!TAAEffect::UpscaledBeforeEffects() &&
		TheShaderManager->GameState.isExterior && !TheShaderManager->GameState.isUnderwater && Settings.RainWetness > 0.0f &&
		DeferredWetness::FallbackMayDraw() &&
		Textures.TraceSurface && Textures.BufferSurface && Textures.TempSurface && Textures.HistorySurface &&
		!(RtPathTrace::Replacing() && TheSettingManager->GetSettingI("Main.Main.RayTracing", "PTReflectionsOff") != 0);
	const float reach = on ? Settings.DrawDistance : 0.0f;
	if ((reach > 0.0f) != (wetReach > 0.0f))
		Logger::Log(reach > 0.0f ? "UNOFFICIAL Reflections UnifiedReflections: wet reflections owned out to %.0f units (WetWalls %.2f; DeferredWetness sky and WetnessEffects SSR suppressed)" :
			"UNOFFICIAL Reflections UnifiedReflections: wet reflections handoff inactive (%.0f)", reach, Settings.WetWalls);
	wetReach = reach;
	return wetReach;
}

float ReflectionsEffect::UnifiedIblReach() const {
	if (!Enabled || !Effect || TheShaderManager->GameState.isUnderwater) return 0.0f;
	if (!FdIndirect::Key("UnifiedReflections") || !CapturedNormals::V2CompiledIn() || !DeferredRenderer::Live || DeferredRenderer::Mode() < 2) return 0.0f;
	if (ExtFailed || !DxvkCompute::PassesOnRect() || DxvkCompute::KeptOnD3D9(Name)) return 0.0f;
	if (TAAEffect::UpscaledBeforeEffects() || Settings.ProbeStrength <= 0.0f) return 0.0f;
	if (Settings.DebugView != 0 || Settings.RtDebugView != 0 || Settings.RtDenoiserDebugView != 0) return 0.0f;
	if (!CubeReady() && !Settings.SkyFallback && !Settings.GridFallback) return 0.0f;
	if (RtPathTrace::Replacing() && TheSettingManager->GetSettingI("Main.Main.RayTracing", "PTReflectionsOff") != 0) return 0.0f;
	return Settings.DrawDistance;
}

// core/DeferredWetness.h (it cannot include this effect's header: this file includes it)
float DeferredWetness::ReflectionsWetReach() {
	ReflectionsEffect* refl = TheShaderManager->Effects.Reflections;
	return refl ? refl->WetReach() : 0.0f;
}
float DeferredWetness::ReflectionsWetWalls() {
	ReflectionsEffect* refl = TheShaderManager->Effects.Reflections;
	return refl && refl->WetReach() > 0.0f ? refl->Settings.WetWalls : 0.0f;
}

bool ReflectionsEffect::ShouldRender() {
	if (cubeOnly || materialOnly) return true;	// RenderCubeOnly's / CaptureMaterial's own passes
	// UNOFFICIAL 2026-11-12 [Main.Main.RayTracing] PTReflectionsOff (docs/next/PT-COMPAT-AUDIT-2026-11-12.md item 11; off, to test on an RTX
	// card): the path traced picture has its own reflections, and this effect's composite still drew its screen-space / cube / RT ones
	// over it (wet roads, polished floors and metal reflecting twice). On: no Reflections pass while the traced picture replaces the scene.
	if (RtPathTrace::Replacing() && TheSettingManager->GetSettingI("Main.Main.RayTracing", "PTReflectionsOff") != 0) return false;
	const NormalsEffect* normals = TheShaderManager->Effects.Normals;
	const bool surfaces = Constants.Data.x > 0.0f || Constants.Data.y > 0.0f || PuddlesActive || Constants.WetFx.x > 0.5f ||
		GlassMask::ThisFrame() != nullptr ||
		(Constants.Material.x > 0.0f && Constants.Material.z > 0.0f) ||
		((Constants.Material.z > 0.0f || Settings.ProbeStrength > 0.0f) && GBufferFrame()) ||	// (2026-11-20/30 UnifiedReflections: smooth trace + probe-only G-buffer surfaces)
		(DeferredWetness::FilmWhole() && TheShaderManager->GameState.isExterior && Settings.RainWetness > 0.0f);	// (2026-11-20 the film's water: Reflections.glsl FilmWetness)
	// UNOFFICIAL 2026-11-04 (tester: no RT gun reflection): the first-person weapon's RT reflection is traced inside this pass, so on
	// dry ground with GroundSheen 0 (nothing else on screen reflects) it was skipped with it. RT Weapon above 0 keeps the pass on while
	// the weapon rays can run (2026-11-19: supported in RenderRect sub-rect frames too).
	const bool weapon = WeaponReflectionsActive();
	const bool water = (Settings.WaterReflect || Settings.RtWater) && !TheShaderManager->GameState.isUnderwater && (RtWanted() || NonRtWeaponActive());
	nothingReflects = !surfaces;
	if (!surfaces && Settings.RtEnabled) {
		static bool told = false;
		if (!told) {
			told = true;
			Logger::Log("UNOFFICIAL Reflections: RT reflections are on but nothing on screen reflects here (GroundSheen / InteriorFloors 0, "
				"dry, no material reflections)%s", (weapon || water) ? "; the pass runs for weapon/water reflections" : ": the pass is skipped");
		}
	}
	return !TheShaderManager->GameState.isUnderwater && normals && normals->Enabled && (surfaces || weapon || water) &&
		Textures.TraceSurface && Textures.BufferSurface && Textures.TempSurface && Textures.HistorySurface;
}

// The half-resolution passes (techniques: 1 Trace, 3 Temporal, 2 Blur X, 4 Blur Y), as VolumetricLight's:
// Temporal on: Trace -> Trace buffer, Temporal -> Temp (copied to History), Blur X -> Trace, Blur Y -> Buffer.
// Off: Trace -> Temp, then the same blurs. The composite (technique 0) then reads Buffer.
// UNOFFICIAL 2026-11-11 (RideMainExchange) RenderBuffers' first lines moved here unchanged (RtRideBeforeFrame needs the same answers
// before the frame's main exchange; nothing in them changes within a frame).
void ReflectionsEffect::RtFrameMode(bool& rrRaw, bool& temporal) {
	// UNOFFICIAL 2026-10-30 DLSS Ray Reconstruction (docs\next\FORK2-DLSS-RR.md): with the RT rays on while RR denoises the frame
	// (Upscaler::RayReconstructionWantsRaw), the RT resolve reaches the composite as it is: no Temporal pass and no history (the
	// Temporal 0 path, but the noise frame keeps turning, so RoughShare's 2 x 2 casters still rotate for RR to average), and no blurs
	// (below). A frame the helper traced nothing draws the normal trace, which still gets the blurs.
	rrRaw = Upscaler::RayReconstructionWantsRaw() && RtWanted();
	temporal = Settings.Temporal > 0.0f && !rrRaw;
	// UNOFFICIAL 2026-11-07 the RT reflection denoiser (core/RtReflDenoise.h): on frames the RT trace runs (native and RenderScale sub-rect
	// frames alike), not under DLSS RR (it wants the raw signal). Decided before RayGen (it changes RayGen's noise).
	rtDenoiseFrame = Settings.RtDenoiser && RtWanted() && RtCoreClient::Ready() && !rrRaw && !Settings.RtSplitTest;
	// UNOFFICIAL 2026-11-08 (perf-reflfix4, "fix blocky mirrors") MirrorJitter: this frame's point of the texel for mirror pixels' rays
	// (Compute/RtMirrorJitter.glsl): 8 Halton (2, 3) points, while the denoiser keeps a history for them (1; native and sub-rect frames),
	// or also under DLSS RR (2, RR averages the raw rays itself). Elsewhere (no denoiser, RR with 1) the old fixed centre ray.
	{
		const bool on = Settings.RtMirrorJitter > 0 && RtWanted() && RtCoreClient::Ready() && (rtDenoiseFrame || (Settings.RtMirrorJitter > 1 && rrRaw));
		mirrorJitterCode = 0.0f;
		if (on) {
			auto halton = [](UInt32 i, UInt32 b) { float f = 1.0f, r = 0.0f; for (i += 1; i > 0; i /= b) { f /= (float)b; r += f * (float)(i % b); } return r; };
			const UInt32 k = TheFrameRateManager->FrameNumber & 7u;
			const int qx = std::clamp((int)(halton(k, 2) * 64.0f), 0, 63), qy = std::clamp((int)(halton(k, 3) * 64.0f), 0, 63);
			mirrorJitterCode = (float)(1 + qx + 64 * qy);
		}
		const int state = !Settings.RtMirrorJitter ? 0 : on ? (rrRaw ? 2 : 1) : rrRaw ? 3 : !Settings.RtDenoiser ? 5 : 6;
		static int toldState = -1, toldCount = 0;
		if (RtWanted() && RtCoreClient::Ready() && state != toldState && toldCount < 16) {
			toldCount++;
			toldState = state;
			static const char* const why[7] = { "off (the setting)", "on: mirror rays jittered over 8 points of their texel, the reflection denoiser keeps a short history on mirrors",
				"on under DLSS RR (RR averages the jittered rays)", "off this frame: DLSS RR (MirrorJitter 2 jitters under RR)", "",
				"off: the reflection denoiser is off ([Shaders.Reflections.RT] Denoiser)", "off this frame (the denoiser does not run)" };
			Logger::Log("UNOFFICIAL RT reflections MirrorJitter (perf-reflfix4): %s (history %.0f frames)", why[state], Settings.RtMirrorJitterHistory);
		}
	}
}

// UNOFFICIAL 2026-11-01 SharedNoise: with Temporal the shared index (own offset); without (and under DLSS RR, a temporal resolve) the
// trace's noise moves only while TAA / FSR / DLSS averages frames, else frame 0. Off: FrameNumber % 64 with Temporal or RR, else 0.
// (2026-11-11: RenderBuffers' expression as a function, for RtRideBeforeFrame; call it after RtFrameMode, which sets rtDenoiseFrame.)
float ReflectionsEffect::RtNoiseFrame(bool temporal, bool rrRaw) const {
	return TemporalBackbone::Shared() ? (float)(temporal ? TemporalBackbone::EffectIndex(TemporalBackbone::OffsetReflections, 64) : TemporalBackbone::NoiseIndex() % 64) :
		temporal || rrRaw || rtDenoiseFrame ? (float)(TheFrameRateManager->FrameNumber % 64) : 0.0f;	// (2026-11-07: the denoiser needs moving noise)
}

void ReflectionsEffect::RenderBuffers(IDirect3DDevice9* Device) {
	EnsureDeviceResources(Device);
	bool rrRaw, temporal;
	RtFrameMode(rrRaw, temporal);
	const D3DXMATRIX& view = TheRenderManager->viewMatrix;
	const D3DXMATRIX& invView = TheRenderManager->InvViewMatrix;

	// Last frame's result is usable if this effect drew it, and the camera did not jump (load, fast travel, a cut).
	// UNOFFICIAL 2026-10-18: counted in rendered frames (FrameNumber), not UpdateConstants calls (two a frame, which made this never pass).
	const UINT now = TheFrameRateManager->FrameNumber;
	const bool drewLastFrame = lastRenderedFrame + 1 == now;
	bool usable = temporal && haveHistory && drewLastFrame;
	// UNOFFICIAL 2026-11-01 SharedNoise: and the shared history rule (core/TemporalBackbone.h), the checks below stay
	const bool sharedNoise = TemporalBackbone::Shared();
	if (sharedNoise && !TemporalBackbone::HistoryValid()) usable = false;
	// UNOFFICIAL 2026-10-27 RenderScale v2: the history holds last frame's drawn part; another scale, or a switch between rect and
	// full frames, puts it somewhere else in the texture.
	static bool lastRect = false;
	if (RenderRect::ScaleChanged() || RenderRect::Active() != lastRect) usable = false;
	lastRect = RenderRect::Active();
	const D3DXVECTOR4 camPos = TheRenderManager->CameraPosition;
	const double move[3] = { (double)camPos.x - lastCameraPos.x, (double)camPos.y - lastCameraPos.y,
		(double)camPos.z - lastCameraPos.z };
	const bool cameraKept = move[0] * move[0] + move[1] * move[1] + move[2] * move[2] < 500.0 * 500.0;
	if (usable) usable = cameraKept;
	// (2026-11-07) the RT reflection denoiser keeps its own history: it needs last frame's camera whatever Temporal says
	const bool denoiseHistory = rtDenoiseFrame && drewLastFrame && cameraKept && !RenderRect::ScaleChanged() && !TheShaderManager->GameState.isCameraCut &&
		!(sharedNoise && !TemporalBackbone::HistoryValid());
	stats.Note(temporal, haveHistory, drewLastFrame, usable);
	EffectStatus::History(StatusSlot, Name, EffectStatus::HistoryWhy(temporal, haveHistory, drewLastFrame, usable));	// UNOFFICIAL 2026-11-01
	if (GpuTimer::Enabled && stats.drawn >= 240) ReportHistory("240 frames");
	D3DXMATRIX reprojectNow, reprojectDenoise;
	if (usable || denoiseHistory) {
		// Camera-relative world -> last frame's view, in double round the two camera positions (see VolumetricLight.cpp).
		D3DXMATRIX toLastView;
		for (int i = 0; i < 3; i++) {
			for (int j = 0; j < 3; j++) toLastView.m[i][j] = lastView.m[i][j];
			toLastView.m[i][3] = 0.0f;
		}
		for (int j = 0; j < 3; j++)
			toLastView.m[3][j] = (float)(move[0] * lastView.m[0][j] + move[1] * lastView.m[1][j] + move[2] * lastView.m[2][j]);
		toLastView.m[3][3] = 1.0f;
		D3DXMatrixMultiply(&reprojectNow, &toLastView, &lastProj);
		reprojectDenoise = reprojectNow;
		if (Settings.JitterFix) TemporalBackbone::ShiftReprojection(reprojectDenoise, D3DXVECTOR2(-lastJitter.x, -lastJitter.y));
		if (usable) {
			Constants.Reproject = reprojectNow;
			// UNOFFICIAL 2026-11-09 TemporalJitterFix: the Temporal pass (D3D9 and Compute/ReflectionsTemporal.frag) reads the history where
			// the TAA jitter's change since last frame puts it
			if (Settings.JitterFix) TemporalBackbone::ShiftReprojection(Constants.Reproject, TemporalBackbone::DepthJitter() - lastJitter);
		}
	}
	Constants.Data3.x = usable ? Settings.Temporal : 0.0f;
	// UNOFFICIAL 2026-11-01 SharedNoise: with Temporal the shared index (own offset); without (and under DLSS RR, a temporal resolve) the
	// trace's noise moves only while TAA / FSR / DLSS averages frames, else frame 0. Off: FrameNumber % 64 with Temporal or RR, else 0.
	Constants.Data2.w = RtNoiseFrame(temporal, rrRaw);	// (2026-11-11: the same expression, now a function)

	// SkyPanorama before CubeStep (2026-12-01): Capture reads the fresh panorama on the very same frame (no 1-frame stale sky on
	// load or weather cut), and any sudden sky/weather jump triggers panoSkyJumped so CubeStep flushes stale off-screen sky immediately.
	RenderSkyPano(Device);
	CubeStep(Device);

	auto pass = [&](IDirect3DSurface9* target, UINT technique) {
		Device->SetRenderTarget(0, target);
		Render(Device, target, target, technique, false, target);
	};
	// UNOFFICIAL 2026-10-19 Skylighting v3 phase 1 ([Shaders.AmbientOcclusion.Skylighting] Reflections; after Community Shaders' Skylighting
	// MixSpecular): the sky visibility on stage 14 for the trace (11 is TESR_OrthoMapBuffer, 12-13 the GridFallback grid), whose sky fallback fades where the sky is hidden.
	AmbientLightEffect* al = TheShaderManager->Effects.AmbientLight;
	IDirect3DTexture9* skyVis = al ? al->SkyReflectionTexture() : nullptr;
	static CachedHandle skyHandle;
	if (D3DXHANDLE handle = ParameterHandle(skyHandle, "NVR_ReflectionsSky")) {
		D3DXVECTOR4 sky(skyVis ? 1.0f : 0.0f, al ? al->SkyMinReflection : 0.1f, 0.0f, 0.0f);
		Effect->SetVector(handle, &sky);
		extSky = sky;	// UNOFFICIAL 2026-10-25 (NVR DXVK): the Vulkan trace reads the same
	}
	else { skyVis = nullptr; extSky = D3DXVECTOR4(0.0f, 0.0f, 0.0f, 0.0f); }
	extSkyTexture = skyVis;
	BindMaterial();	// UNOFFICIAL 2026-10-20 MaterialAware (stage 15)
	if (skyVis) {
		SetPassTexture(14, skyVis);	// set after each pass begins (EffectRecord::PassTextures)
		const DWORD linear[][2] = { {D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP}, {D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP},
			{D3DSAMP_MAGFILTER, D3DTEXF_LINEAR}, {D3DSAMP_MINFILTER, D3DTEXF_LINEAR}, {D3DSAMP_MIPFILTER, D3DTEXF_NONE} };
		for (const auto& s : linear) TheRenderManager->SetSamplerState(14, (D3DSAMPLERSTATETYPE)s[0], s[1]);
	}
	{
		// UNOFFICIAL 2026-10-26 (deep/fork-hiz): the trace on its own F10 line (inside "Reflections (SSR)"), for the HiZ A/B.
		static GpuTimer traceTimer("  Reflections trace (half)");
		GpuProfileScope gpu(traceTimer, Device);
		metaValidThisFrame = false;
		IDirect3DSurface9* traceTarget = temporal ? Textures.TraceSurface : Textures.TempSurface;
		if (!RtTrace(Device, traceTarget)) {
			weaponFrame = Enabled && Settings.RtWeapon > 0.0f && !TheShaderManager->GameState.isUnderwater && NonRtWeaponActive();
			waterFrame = Enabled && Settings.WaterReflect && !TheShaderManager->GameState.isUnderwater && NonRtWeaponActive();
			pass(traceTarget, 1);	// UNOFFICIAL 2026-10-28: RT reflections, or the trace as before
		}
	}
	// UNOFFICIAL 2026-11-07 the RT reflection denoiser in place of Temporal + Blur X / Y (its result into Buffer); not run: the old chain
	const bool denoised = rtDenoiseFrame && rtResolved &&
		RunRtDenoiser(Device, temporal ? Textures.TraceTexture : Textures.TempTexture, denoiseHistory ? &reprojectDenoise : nullptr);
	if (!denoised) RtDenoiseIdle();
	const RECT halfRect = { 0, 0, (LONG)RenderRect::Width(RtWidth()), (LONG)RenderRect::Height(RtHeight()) };
	const RECT* halfClip = RenderRect::Active() ? &halfRect : nullptr;
	if (!denoised && temporal) {
		// UNOFFICIAL 2026-10-29 ObjectMotion: its buffer on stage 11 for Temporal only (the ortho map's stage; the trace above has read it,
		// and the composite's SetCT binds the ortho map again). TemporalPS reads it while TESR_ObjectMotionData.x is 1.
		if (ObjectMotion::Data.x > 0.0f && ObjectMotion::Texture) SetPassTexture(11, ObjectMotion::Texture);
		if (Constants.Film.x > 0.0f) {
			SetPassTexture(7, nullptr);	// (2026-11-20 step 2: the history's own stage for Temporal; the film back after)
			SetPassTexture(10, DeferredWetness::FilmTexture);
		}
		pass(Textures.TempSurface, 3);
		if (Constants.Film.x > 0.0f) {
			SetPassTexture(10, nullptr);
			SetPassTexture(7, DeferredWetness::FilmTexture);
		}
		Device->StretchRect(Textures.TempSurface, halfClip, Textures.HistorySurface, halfClip, D3DTEXF_NONE);
	}
	if (denoised) {}
	else if (rrRaw && rtResolved) {
		// UNOFFICIAL 2026-10-30 DLSS RR (above): the resolve (in Temp, as with Temporal 0) copied into Buffer, what the composite reads.
		// (Resolve cannot draw into Buffer itself: every pass binds Buffer as an input.)
		Device->StretchRect(Textures.TempSurface, halfClip, Textures.BufferSurface, halfClip, D3DTEXF_NONE);
		static bool logged = false;
		if (!logged) { logged = true; Logger::Log("UNOFFICIAL DLSS RR: Reflections: its own denoiser is skipped (RR denoises the raw signal)"); }
	}
	else {
		bool blurComputeRan = false;
		std::string nrmName("TESR_NormalsBuffer");
		IDirect3DBaseTexture9** nrmSlot = TheTextureManager->GetTextureSlotByName(nrmName);
		IDirect3DBaseTexture9* blurNormals = nrmSlot ? *nrmSlot : nullptr;
		if (metaValidThisFrame && !rtResolved && !extBlurCompFailed && DxvkCompute::Available() && DxvkCompute::PassesOnRect() &&
			Textures.TraceTexture && Textures.TraceSurface && Textures.TempTexture && Textures.BufferSurface && Textures.MetaTexture && blurNormals) {
			D3DSURFACE_DESC td = {};
			if (SUCCEEDED(Textures.TraceSurface->GetDesc(&td)) && td.Format == D3DFMT_A16B16G16R16F && td.MultiSampleType == D3DMULTISAMPLE_NONE) {
				if (!extBlurCompTried) {
					extBlurCompTried = true;
					static const NVR_EXT_BINDING_DESC kBlurBindings[] = {
						{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE, 0, NVR_EXT_VIEW_2D, FALSE, 0 },
						{ 1, 1, NVR_EXT_BIND_SAMPLED_IMAGE, 1, NVR_EXT_VIEW_2D, FALSE, 0 },
						{ 1, 2, NVR_EXT_BIND_STORAGE_IMAGE, 2, NVR_EXT_VIEW_2D, TRUE,  0 },
						{ 1, 3, NVR_EXT_BIND_SAMPLED_IMAGE, 3, NVR_EXT_VIEW_2D, FALSE, 0 },
						{ 1, 4, NVR_EXT_BIND_SAMPLED_IMAGE, 4, NVR_EXT_VIEW_2D, FALSE, 0 },
					};
					extBlurXPipe = DxvkCompute::CreatePipeline("ReflectionsBlurX", kBlurBindings, _countof(kBlurBindings), 32, false);
					extBlurYPipe = DxvkCompute::CreatePipeline("ReflectionsBlurY", kBlurBindings, _countof(kBlurBindings), 32, false);
					if (!extBlurXPipe || !extBlurYPipe) {
						DxvkCompute::Drop(extBlurXPipe);
						DxvkCompute::Drop(extBlurYPipe);
						extBlurCompFailed = true;
					}
				}
				if (!EnsureExtDummy(Device)) {
					extBlurCompFailed = true;
				}
				if (!extBlurCompFailed && extBlurXPipe && extBlurYPipe && extDummySurf) {
					const UINT aw = RenderRect::Active() ? RenderRect::Width(td.Width) : td.Width;
					const UINT ah = RenderRect::Active() ? RenderRect::Height(td.Height) : td.Height;
					const UINT fullW = TheRenderManager->width;
					const UINT fullH = TheRenderManager->height;
					const UINT fullAw = RenderRect::Active() ? RenderRect::Width(fullW) : fullW;
					const UINT fullAh = RenderRect::Active() ? RenderRect::Height(fullH) : fullH;
					struct BlurPush { int dims[4]; float params[4]; };
					BlurPush bp = { { (int)aw, (int)ah, (int)fullAw, (int)fullAh }, { Settings.BlurRadius, Textures.TraceDistTexture ? -0.25f : 0.0f, 0.0f, 0.0f } };
					IDirect3DSurface9* savedRt = nullptr;
					Device->GetRenderTarget(0, &savedRt);
					ID3D9NvrExt* ext = DxvkCompute::Extension();

					NVR_EXT_RESOURCE_BINDING bx[] = {
						{ 0, NVR_EXT_BIND_SAMPLED_IMAGE, Textures.TempTexture,  0, 0, 0, FALSE },
						{ 1, NVR_EXT_BIND_SAMPLED_IMAGE, Textures.MetaTexture,  0, 0, 0, FALSE },
						{ 2, NVR_EXT_BIND_STORAGE_IMAGE, Textures.TraceSurface, 0, 0, 0, FALSE },
						{ 3, NVR_EXT_BIND_SAMPLED_IMAGE, Textures.TraceDistTexture ? (IUnknown*)Textures.TraceDistTexture : (IUnknown*)Textures.TraceTexture, 0, 0, 0, FALSE },
						{ 4, NVR_EXT_BIND_SAMPLED_IMAGE, blurNormals,           0, 0, 0, FALSE },
					};
					NVR_EXT_DISPATCH_DESC dx = {};
					dx.pPipeline = extBlurXPipe;
					dx.BindingCount = _countof(bx);
					dx.pBindings = bx;
					dx.pPushData = &bp;
					dx.PushDataSize = sizeof(bp);
					dx.GroupsX = (aw + 63u) / 64u;
					dx.GroupsY = ah;
					dx.GroupsZ = 1u;

					HRESULT hr = S_OK;
					{
						static GpuTimer blurXCompTimer("  Reflections blur X");
						GpuProfileScope subGpu(blurXCompTimer, Device);
						DxvkCompute::PreLoad(bx, _countof(bx));
						Device->SetRenderTarget(0, extDummySurf);
						hr = ext->Dispatch(&dx);
					}
					if (SUCCEEDED(hr)) {
						static GpuTimer blurYCompTimer("  Reflections blur Y");
						GpuProfileScope subGpu(blurYCompTimer, Device);
						bx[0].pResource = Textures.TraceTexture;
						bx[2].pResource = Textures.BufferSurface;
						dx.pPipeline = extBlurYPipe;
						dx.GroupsX = (aw + 7u) / 8u;
						dx.GroupsY = (ah + 31u) / 32u;
						DxvkCompute::PreLoad(bx, _countof(bx));
						hr = ext->Dispatch(&dx);
					}
					Device->SetRenderTarget(0, savedRt ? savedRt : Textures.BufferSurface);
					if (savedRt) savedRt->Release();
					if (SUCCEEDED(hr)) {
						blurComputeRan = true;
						static bool sLoggedBlurComp = false;
						if (!sLoggedBlurComp) {
							sLoggedBlurComp = true;
							Logger::Log("UNOFFICIAL Reflections: blur X/Y runs as LDS Vulkan compute.");
						}
					} else {
						extBlurCompFailed = true;
					}
				}
			}
		}
		if (!blurComputeRan) {
			pass(Textures.TraceSurface, 2);
			pass(Textures.BufferSurface, 4);
		}
	}
	ClearPassTextures();
	RenderPuddleBounce(Device);

	// UNOFFICIAL 2026-10-31 / 2026-12-01 unified & RT water: Buffer now holds the water's reflection; next frame's water shaders read it (UpdateWaterConstants).
	if (waterFrame && (rtResolved || NonRtWeaponActive())) {
		rtWaterFrame = now;
		rtWaterView = view;
		rtWaterInvView = invView;
		rtWaterCameraPos = TheRenderManager->CameraPosition;
		rtWaterProj = TheRenderManager->projMatrix;
		rtWaterScaleX = RenderRect::Active() ? RenderRect::ScaleX : 1.0f;	// UNOFFICIAL 2026-11-03 (Buffer's drawn part this frame)
		rtWaterScaleY = RenderRect::Active() ? RenderRect::ScaleY : 1.0f;
		rtWaterJitter = TemporalBackbone::DepthJitter();
	}

	haveHistory = temporal && !denoised;	// (2026-11-07: the old history was not kept on a denoised frame)
	lastRenderedFrame = now;
	lastView = view;
	lastInvView = invView;
	lastCameraPos = TheRenderManager->CameraPosition;
	lastProj = TheRenderManager->projMatrix;
	lastJitter = TemporalBackbone::DepthJitter();	// UNOFFICIAL 2026-11-09 TemporalJitterFix
	lastDenoiseScaleX = RenderRect::Active() ? RenderRect::ScaleX : 1.0f;
	lastDenoiseScaleY = RenderRect::Active() ? RenderRect::ScaleY : 1.0f;
}

// UNOFFICIAL 2026-10-31 RT water reflections ([Shaders.Reflections.RT] Water, docs/next/FORK-RT-REFLECTIONS.md "Water"): the water
// shaders (WATER000 / 017 / 033) draw in the world pass, before this frame's trace; they read LAST frame's Buffer, where the water's
// pixels hold its RT reflection (the composite leaves them alone), reprojected to this frame's camera. Valid only right after a frame
// that traced the water, with no camera jump; else 0 and the planar map as before. WaterSkipPlanar then skips the planar pass.
// Every frame, before the world pass (ShaderManager::UpdateConstants), the effect on or off.
// ReprojectToFrame: camera-relative world now -> the clip space of an earlier frame whose camera had the view 'view' (its rotation round a
// camera that has since moved by 'move' = now - then) and the projection 'proj', as RenderBuffers' Reproject. With that frame's RenderScale
// (sx, sy) below 1 (it drew into the top-left of its targets) pre-scaled so that the shaders' uv = clip.xy / w x (0.5, -0.5) + 0.5 comes out
// as s x uv (as RT lamp shadows' lookup): column x' = s x + (s - 1) w, y' = s y - (s - 1) w. Native: unchanged. (2026-11-24: shared by the
// RT water's and ReplaceForward's lookups; the water's maths as it was.)
static void ReprojectToFrame(D3DXMATRIX& out, const D3DXMATRIX& view, const D3DXMATRIX& proj, const double (&move)[3], float sx, float sy, float jitterU = 0.0f, float jitterV = 0.0f) {
	D3DXMATRIX toView;
	for (int i = 0; i < 3; i++) {
		for (int j = 0; j < 3; j++) toView.m[i][j] = view.m[i][j];
		toView.m[i][3] = 0.0f;
	}
	for (int j = 0; j < 3; j++)
		toView.m[3][j] = (float)(move[0] * view.m[0][j] + move[1] * view.m[1][j] + move[2] * view.m[2][j]);
	toView.m[3][3] = 1.0f;
	D3DXMatrixMultiply(&out, &toView, &proj);
	if (jitterU != 0.0f || jitterV != 0.0f) {
		for (int r = 0; r < 4; r++) {
			out.m[r][0] -= 2.0f * jitterU * out.m[r][3];
			out.m[r][1] += 2.0f * jitterV * out.m[r][3];
		}
	}
	if (sx < 1.0f || sy < 1.0f) {
		for (int r = 0; r < 4; r++) {
			out.m[r][0] = sx * out.m[r][0] + (sx - 1.0f) * out.m[r][3];
			out.m[r][1] = sy * out.m[r][1] - (sy - 1.0f) * out.m[r][3];
		}
	}
}

void ReflectionsEffect::UpdateWaterConstants() {
	const UINT now = TheFrameRateManager->FrameNumber;
	const bool waterShaderOn = TheShaderManager->Shaders.Water && TheShaderManager->Shaders.Water->Enabled;
	const bool waterOn = waterShaderOn && (Settings.WaterReflect || Settings.RtWater);
	const bool rtWater = waterOn && RtWanted();
	const bool ssrWater = waterShaderOn && Settings.WaterReflect && NonRtWeaponActive();
	bool valid = Enabled && (rtWater || ssrWater) && rtWaterFrame != 0 && rtWaterFrame + 1 == now &&
		!TheShaderManager->GameState.isUnderwater && !TheShaderManager->GameState.isCameraCut;
	const D3DXVECTOR4 camPos = TheRenderManager->CameraPosition;
	const double move[3] = { (double)camPos.x - rtWaterCameraPos.x, (double)camPos.y - rtWaterCameraPos.y,
		(double)camPos.z - rtWaterCameraPos.z };
	if (valid) valid = move[0] * move[0] + move[1] * move[1] + move[2] * move[2] < 500.0 * 500.0;
	// The water shaders' TEXCOORD0 is camera-relative world (WorldMat; + TESR_CameraPosition = world). UNOFFICIAL 2026-11-03 RenderScale
	// < 1: a rect frame traced the water into the top-left of Buffer; the water's inside test reads TESR_RTWaterData.w (the scale) as the edge.
	if (valid) ReprojectToFrame(Constants.WaterReproject, rtWaterView, rtWaterProj, move, rtWaterScaleX, rtWaterScaleY, rtWaterJitter.x, rtWaterJitter.y);
	const bool skipPlanar = Settings.WaterSkipPlanar || (rtWater && Settings.RtWaterSkipPlanar);
	const bool cubeReady = CubeReady() && Cubes.EnvSlot != nullptr;
	Constants.WaterData = D3DXVECTOR4(valid ? 1.0f : 0.0f, valid && skipPlanar ? (cubeReady ? (2.0f + Settings.RtWaterRoughness) : 1.0f) : 0.0f, 1.0f, valid ? (std::min)(rtWaterScaleX, rtWaterScaleY) : 1.0f);

	// UNOFFICIAL 2026-11-12 [Shaders.Reflections.Main] ReplaceForward (docs/EFFECTS.md "Reflections", "Replace, not add"). The composite lays the reflection over the
	// lit picture by its Fresnel share only (4 % on stone or glass looking straight on), so the game's env-map pass, an additive cube map at
	// the artist's strength drawn before it, stayed almost whole under it: two reflections on one surface. That pass is drawn in the world
	// scene, before this frame's trace, so (as the water above) it reads LAST frame's Buffer: its alpha is how much of each pixel's
	// reflection the trace answered (the screen, the rays, the cube / grid / sky fallbacks; 0 where nothing reflects or nothing was found),
	// and the pass takes that share out of its cube map (EnvTemplate.hlsl). So the traced reflection is THE reflection where there is one
	// and the game's cube map stays as the probe where there is none. Usable only right after a frame whose composite drew from that Buffer.
	// Off: not entered, the constant stays 0.
	// (2026-11-24) Read where the surface WAS in that frame (TESR_ReflReplaceReproject, as the water's), not at the same screen place. The
	// same place was not "a pixel-wide fringe while turning" as first thought: turning, a pixel of road read the pixel where last frame
	// something else stood (a robot, a barrier, a sign: no reflection there, alpha 0), so the road there got its whole cube map back on top
	// of this frame's reflection: a bright copy of every object's outline trailed behind it across the road (player handoff 2026-11-23,
	// PBR + Reflections: gone with ReplaceForward off). Reprojected, a turn reads the road's own last value; what remains is where a thing
	// moved itself or the camera's move uncovered something (a few pixels), and the picture's edge (the nearest texel of that frame's).
	if (Settings.ReplaceForward || ReflMaterial::ForwardReplaceFrame[0] != 0.0f) {
		static UINT replaceFrame = 0xFFFFFFFF;
		if (replaceFrame != now) { replaceFrame = now; ReflMaterial::ForwardReplaceWorldUsed = false; }	// (this runs twice a frame)
		const char* why = nullptr;
		if (!Settings.ReplaceForward) why = "the key is off";
		else if (!Enabled || !Effect) why = "the Reflections effect is off";
		else if (!Textures.BufferTexture || !TheRenderManager->width || !TheRenderManager->height) why = "no reflection buffer";
		else if (Settings.DebugView != 0 || Settings.RtDebugView != 0 || Settings.RtDenoiserDebugView != 0) why = "a Reflections DebugView is on (the buffer holds diagnostic colours)";
		else if (RtPathTrace::Replacing()) why = "the path tracer replaces the scene";
		else if (TheShaderManager->GameState.isUnderwater) why = "under water";
		else if (lastRenderedFrame == 0 || lastRenderedFrame + 1 != now) why = "the reflections were not drawn last frame";
		else {
			const double jump[3] = { (double)camPos.x - lastCameraPos.x, (double)camPos.y - lastCameraPos.y, (double)camPos.z - lastCameraPos.z };
			if (TheShaderManager->GameState.isCameraCut || jump[0] * jump[0] + jump[1] * jump[1] + jump[2] * jump[2] >= 500.0 * 500.0) why = "the camera jumped";
			else ReprojectToFrame(Constants.ReplaceReproject, lastView, lastProj, jump, lastDenoiseScaleX, lastDenoiseScaleY);	// (the frame Buffer holds)
		}
		const bool on = why == nullptr;
		ReflMaterial::ForwardReplaceFrame[0] = on ? 1.0f : 0.0f;
		ReflMaterial::ForwardReplaceFrame[1] = 0.0f;
		// zw: the largest uv the lookup may take, the centre of the last texel of that frame's drawn part of Buffer (Buffer is half
		// resolution, so 0.5 / (width/2) == 1.0f / width): a point off that frame's picture is rejected by the inside test.
		ReflMaterial::ForwardReplaceFrame[2] = on ? lastDenoiseScaleX - 1.0f / (float)TheRenderManager->width : 0.0f;
		ReflMaterial::ForwardReplaceFrame[3] = on ? lastDenoiseScaleY - 1.0f / (float)TheRenderManager->height : 0.0f;
		// The first-person scene's (core/ReflMaterial.h BeginFirstPerson): the arms and gun move with the camera, so last frame's pixel of
		// them is at the same screen place (y 1), zw one pixel of the scene target (VPOS -> Buffer's UV), as before 2026-11-24.
		ReflMaterial::ForwardReplaceScreen[0] = on ? 1.0f : 0.0f;
		ReflMaterial::ForwardReplaceScreen[1] = on ? 1.0f : 0.0f;
		ReflMaterial::ForwardReplaceScreen[2] = on ? 1.0f / (float)TheRenderManager->width : 0.0f;
		ReflMaterial::ForwardReplaceScreen[3] = on ? 1.0f / (float)TheRenderManager->height : 0.0f;
		ReflMaterial::ForwardReplaceTexel[0] = on ? 2.0f / (float)TheRenderManager->width : 0.0f;
		ReflMaterial::ForwardReplaceTexel[1] = on ? 2.0f / (float)TheRenderManager->height : 0.0f;
		ReflMaterial::ForwardReplaceTexel[2] = on ? 1.0f / (float)TheRenderManager->width : 0.0f;
		ReflMaterial::ForwardReplaceTexel[3] = on ? 1.0f / (float)TheRenderManager->height : 0.0f;
		static const char* told = nullptr;	// one line per change (the literals above: compared by address)
		static int toldCount = 0;
		const char* state = on ? "on" : why;
		if (state != told && toldCount < 32) {
			told = state;
			toldCount++;
			if (on) Logger::Log("UNOFFICIAL Reflections ReplaceForward: on (the game's env-map pass leaves out the share of its cube map that last frame's reflection covered)");
			else Logger::Log("UNOFFICIAL Reflections ReplaceForward: not used now: %s (the env-map pass is drawn in full)", why);
		}
	}
}

// UNOFFICIAL 2026-10-31 SkyPanorama ([Shaders.Reflections.RT], docs/next/FORK-RT-REFLECTIONS.md "Sky at a miss"): the sky as seen,
// gathered from this frame's sky pixels into a kSkyPanoSize x kSkyPanoSize hemi-octahedral map (ReflectionsSkyPano.frag), kept for the directions off
// screen. (2026-11-26 mirror puddles: 512, was 128 = 1.4 degrees a texel, which a mirror puddle seen from above showed as hard blocks of
// cloud, bench run 20261126-201458-slotA; 2 x 4 MB.) Outdoors, Vulkan passes only. Started over after a frame without it (indoors, a load, a menu) or a camera cut. The passes
// after it this frame read it on t_cloudSky (material2.y 2).
static const UINT kSkyPanoSize = 512;
void ReflectionsEffect::RenderSkyPano(IDirect3DDevice9* Device) {
	panoReady = false;
	if (!Settings.RtSkyPanorama || !Settings.SkyFallback || panoFailed || !TheShaderManager->GameState.isExterior || ExtFailed || !RtPassesWanted()) return;
	if (!pano[0]) {
		for (int i = 0; i < 2; i++)
			if (FAILED(Device->CreateTexture(kSkyPanoSize, kSkyPanoSize, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &pano[i], NULL)) ||
				FAILED(pano[i]->GetSurfaceLevel(0, &panoSurface[i]))) {
				Logger::Log("UNOFFICIAL Reflections: the sky panorama could not be created; SkyPanorama is off.");
				for (int j = 0; j < 2; j++) {
					if (panoSurface[j]) { panoSurface[j]->Release(); panoSurface[j] = nullptr; }
					if (pano[j]) { pano[j]->Release(); pano[j] = nullptr; }
				}
				panoFailed = true;
				return;
			}
	}
	const UINT now = TheFrameRateManager->FrameNumber;
	const ShaderConstants& sc = TheShaderManager->ShaderConst;
	bool skyJump = false;
	if (panoLastSky.x >= 0.0f) {
		const float dSky = (std::max)({ fabsf(sc.skyColor.x - panoLastSky.x), fabsf(sc.skyColor.y - panoLastSky.y), fabsf(sc.skyColor.z - panoLastSky.z) });
		const float dHor = (std::max)({ fabsf(sc.horizonColor.x - panoLastHorizon.x), fabsf(sc.horizonColor.y - panoLastHorizon.y), fabsf(sc.horizonColor.z - panoLastHorizon.z) });
		skyJump = (dSky > 0.06f || dHor > 0.06f);
	}
	panoLastSky = sc.skyColor;
	panoLastHorizon = sc.horizonColor;
	panoSkyJumped = skyJump;
	const bool reset = panoStepFrame == 0 || panoStepFrame + 1 != now || TheShaderManager->GameState.isCameraCut || skyJump;
	panoStepFrame = now;
	if (!reset && panoFrame != 0 && (now - panoFrame) < 6u) {
		panoReady = true;
		return;
	}
	const int write = panoIndex ^ 1;
	const D3DXVECTOR4 cube = Constants.Cube;
	Constants.Cube = D3DXVECTOR4(0.0f, (float)kSkyPanoSize, 0.0f, reset ? 1.0f : 0.0f);
	panoDrawing = true;
	Device->SetRenderTarget(0, panoSurface[write]);
	const bool drawn = ExtRender(Device, panoSurface[write], panoSurface[write], 10, false, panoSurface[write]);
	panoDrawing = false;
	Constants.Cube = cube;
	if (!drawn) return;
	panoIndex = write;
	panoFrame = now;
	panoReady = true;
	static bool logged = false;
	if (!logged) { logged = true; Logger::Log("UNOFFICIAL Reflections: the sky panorama runs (SkyPanorama): RT misses take the sky as seen."); }
}

// UNOFFICIAL 2026-12-19 Puddles Traced Wet Bounce Light (half-res multi-ray depth-occluded GI + 3D cubemap fill,
// followed by a 2-pass separable depth/normal bilateral blur). Runs only outdoors when wet/puddled and TracedBounce > 0.
void ReflectionsEffect::RenderPuddleBounce(IDirect3DDevice9* Device) {
	PuddleBounce.ReadyThisFrame = false;
	const PuddlesShaders* pud = TheShaderManager->Shaders.Puddles;
	const bool wetActive = DeferredWetness::FilmWhole() || Constants.Data.y > 0.001f || PuddlesActive || Constants.WetFx.x > 0.5f;
	if (!TheShaderManager->GameState.isExterior || TheShaderManager->GameState.isUnderwater ||
		!pud || !pud->Enabled || pud->Settings.Quality <= 0 || pud->Settings.TracedBounce <= 0.001f ||
		!wetActive || PuddleBounce.Failed || !DxvkCompute::PassesOnRect()) {
		return;
	}
	const UINT w = RtWidth(), h = RtHeight();
	if (w == 0 || h == 0) return;
	if (!PuddleBounce.RawTex || PuddleBounce.Width != w || PuddleBounce.Height != h) {
		auto drop = [](IDirect3DTexture9*& tex, IDirect3DSurface9*& surf) {
			if (surf) { surf->Release(); surf = nullptr; }
			if (tex) { tex->Release(); tex = nullptr; }
		};
		drop(PuddleBounce.RawTex, PuddleBounce.RawSurf);
		drop(PuddleBounce.TempTex, PuddleBounce.TempSurf);
		drop(PuddleBounce.BlurTex, PuddleBounce.BlurSurf);
		auto make = [&](IDirect3DTexture9*& tex, IDirect3DSurface9*& surf) {
			return SUCCEEDED(Device->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &tex, NULL)) &&
				SUCCEEDED(tex->GetSurfaceLevel(0, &surf));
		};
		if (!make(PuddleBounce.RawTex, PuddleBounce.RawSurf) ||
			!make(PuddleBounce.TempTex, PuddleBounce.TempSurf) ||
			!make(PuddleBounce.BlurTex, PuddleBounce.BlurSurf)) {
			drop(PuddleBounce.RawTex, PuddleBounce.RawSurf);
			drop(PuddleBounce.TempTex, PuddleBounce.TempSurf);
			drop(PuddleBounce.BlurTex, PuddleBounce.BlurSurf);
			PuddleBounce.Failed = true;
			Logger::Log("UNOFFICIAL Reflections: PuddleBounce targets could not be created; TracedBounce disabled.");
			return;
		}
		PuddleBounce.Width = w;
		PuddleBounce.Height = h;
	}
	IDirect3DSurface9* savedRt = nullptr;
	Device->GetRenderTarget(0, &savedRt);
	PuddleBounce.Drawing = true;
	Device->SetRenderTarget(0, PuddleBounce.RawSurf);
	bool ok = ExtRender(Device, PuddleBounce.RawSurf, PuddleBounce.RawSurf, 11, false, PuddleBounce.RawSurf);
	if (ok) {
		PuddleBounce.BlurAxis = 0;
		PuddleBounce.BlurInput = PuddleBounce.RawTex;
		Device->SetRenderTarget(0, PuddleBounce.TempSurf);
		ok = ExtRender(Device, PuddleBounce.TempSurf, PuddleBounce.TempSurf, 12, false, PuddleBounce.TempSurf);
	}
	if (ok) {
		PuddleBounce.BlurAxis = 1;
		PuddleBounce.BlurInput = PuddleBounce.TempTex;
		Device->SetRenderTarget(0, PuddleBounce.BlurSurf);
		ok = ExtRender(Device, PuddleBounce.BlurSurf, PuddleBounce.BlurSurf, 12, false, PuddleBounce.BlurSurf);
	}
	PuddleBounce.Drawing = false;
	PuddleBounce.BlurInput = nullptr;
	if (savedRt) {
		Device->SetRenderTarget(0, savedRt);
		savedRt->Release();
	}
	PuddleBounce.ReadyThisFrame = ok;
	if (ok) {
		static bool logged = false;
		if (!logged) {
			logged = true;
			Logger::Log("UNOFFICIAL Puddles: TracedBounce & TracedReflections active (half-res multi-ray wet GI + full-res hybrid puddle reflections).");
		}
	}
}

// The cube is kept up whenever CubeMap is on (and it exists), floors reflecting or not: metal and the env maps read it too
// ([Shaders.PBR.Metal] / [Shaders.PBR.EnvMaps] CubeReflections). Not under water (what is on screen there is not the
// surroundings).
bool ReflectionsEffect::PbrWantsCube() const {
	const PBRShaders* pbr = TheShaderManager->Shaders.PBR;
	const bool pbrV2 = TheSettingManager && (TheSettingManager->GetSettingI("Shaders.PBR.Main", "PbrV3") != 0 ||
		TheSettingManager->GetSettingI("Shaders.PBR.Main", "PbrV2") != 0);
	return pbr && pbr->Enabled && (pbr->MetalSettings.CubeReflections > 0.0f || pbr->MetalSettings.EnvCubeReflections > 0.0f || pbrV2);
}

// (2026-11-24 review) With the Reflections effect off the cube runs for PBR only from CubeMode 1 up: CubeMode 0 (the default) is the
// cube exactly as before the decoupling (kept up while Reflections is on). Otherwise every player with the default PBR settings paid
// for it, and with CubeMode 2 for the world cubemap's scene walk, every frame with Reflections off; not measured yet.
bool ReflectionsEffect::CubeWanted() {
	return Settings.CubeMap && Cubes.Env && !TheShaderManager->GameState.isUnderwater && (Enabled || (Settings.CubeMode >= 1 && PbrWantsCube()));
}

bool ReflectionsEffect::CubeStandaloneRunnable() {
	return Effect != nullptr && CubeWanted();
}

bool ReflectionsEffect::WorldCubeWanted() {
	return CubeWanted() && Settings.CubeMode >= 2 && Cubes.World && Cubes.WorldDepth;
}

bool ReflectionsEffect::WorldCubeReady() const {
	return Cubes.World && Settings.CubeMode >= 2 && (worldCubeMask == 0x3Fu);
}

// UNOFFICIAL 2026-11-27 cheaper world cube: a face shows the world around the camera point it was drawn at, axis-aligned (turning
// never changes it), lit by that moment's sun, sky and lamps. It is stale when the camera has moved CubeMoveThreshold units since, when
// that light changed (sun direction over ~2 degrees, a colour's brightness over 8 %, another set of lamps or their total over 15 %),
// when it is older than CubeRefreshSeconds, or after a cell change. Standing still in a steady scene, no face is stale: nothing draws.
bool ReflectionsEffect::WorldCubeFaceStale(int face, const D3DXVECTOR3& pos, const WorldCubeLight& now, DWORD tick) const {
	if (worldCubeStale & (1u << face)) return true;
	const WorldCubeFace& f = worldCubeFace[face];
	const float move = Settings.CubeMoveThreshold;
	if (move <= 0.0f) return true;	// as upstream: every face is redrawn in turn
	const float faceMove = (face == 4 || face == 5) ? move * 2.0f : move;
	const float faceRefresh = (face == 4 || face == 5) ? Settings.CubeRefreshSeconds * 2.0f : Settings.CubeRefreshSeconds;
	const float dx = pos.x - f.pos.x, dy = pos.y - f.pos.y, dz = pos.z - f.pos.z;
	if (dx * dx + dy * dy + dz * dz > faceMove * faceMove) return true;
	if (faceRefresh > 0.0f && tick - f.tick > (DWORD)(faceRefresh * 1000.0f)) return true;
	if (D3DXVec3Dot(&now.sunDir, &f.light.sunDir) < 0.99939f) return true;	// cos 2 degrees
	auto changed = [](float a, float b, float share) { return fabsf(a - b) > share * (std::max)(a, b) + 0.008f; };
	for (int i = 0; i < 4; i++) if (changed(now.lum[i], f.light.lum[i], 0.10f)) return true;
	if (changed(now.lampLum, f.light.lampLum, 0.15f) || (now.lampSet != f.light.lampSet && (now.lampLum > 0.15f || f.light.lampLum > 0.15f) && (face < 4 || changed(now.lampLum, f.light.lampLum, 0.05f)))) return true;
	return false;
}

int ReflectionsEffect::BeginWorldCubeFaces(int outFaces[2], const WorldCubeLight& now) {
	if (!WorldCubeWanted()) return 0;
	worldCubeLightNow = now;
	// (2026-11-24 review) Started over in another interior or worldspace, or after a jump: NOT at every exterior cell border (every 4096
	// units outdoors), where the faces are still right and starting over dropped the world cube from the capture for 3+ frames.
	TESObjectCELL* cell = Player ? Player->parentCell : nullptr;
	void* space = !cell ? nullptr : cell->IsInterior() ? (void*)cell : (void*)Player->GetWorldSpace();
	const D3DXVECTOR3 pos(TheRenderManager->CameraPosition.x, TheRenderManager->CameraPosition.y, TheRenderManager->CameraPosition.z);
	const float dx = pos.x - worldCubePos.x, dy = pos.y - worldCubePos.y, dz = pos.z - worldCubePos.z;
	if (space != worldCubeSpace || dx * dx + dy * dy + dz * dz > 1000.0f * 1000.0f) {
		worldCubeMask = 0;
		worldCubeNextFace = 0;
		worldCubeSpace = space;
		worldCubeStale = 0;
	}
	worldCubePos = pos;
	// (2026-11-27) interior cell change marks all faces stale; exteriors rely on distance check rather than resetting every 4096u seam
	if (TheShaderManager->GameState.isCellChanged && (!cell || cell->IsInterior())) worldCubeStale = 0x3Fu;
	const UINT frame = TheFrameRateManager->FrameNumber;
	if (++worldCubeLogFrames >= 600) {
		Logger::Log("UNOFFICIAL Reflections world cube: %u faces drawn in the last 600 frames, %u frames with the cube complete and nothing stale (interval %d, move %.0f, refresh %.0f s, lean %d)",
			worldCubeLogFaces, worldCubeLogIdle, Settings.CubeFaceInterval, Settings.CubeMoveThreshold, Settings.CubeRefreshSeconds, Settings.CubeLean ? 1 : 0);
		worldCubeLogFrames = worldCubeLogFaces = worldCubeLogIdle = 0;
	}
	if (worldCubeMask != 0x3Fu) {	// filling (a new place): two faces a frame, as upstream, until all six are there
		int count = 0;
		for (int tries = 0; tries < 6 && count < 2; tries++) {
			const int f = worldCubeNextFace;
			worldCubeNextFace = (worldCubeNextFace + 1) % 6;
			if (!(worldCubeMask & (1u << f))) outFaces[count++] = f;
		}
		worldCubeLastDraw = frame;
		worldCubeLogFaces += count;
		return count;
	}
	if (frame - worldCubeLastDraw < (UINT)Settings.CubeFaceInterval) return 0;
	const DWORD tick = GetTickCount();
	for (int tries = 0; tries < 6; tries++) {
		const int f = worldCubeNextFace;
		worldCubeNextFace = (worldCubeNextFace + 1) % 6;
		if (!WorldCubeFaceStale(f, pos, now, tick)) continue;
		outFaces[0] = f;
		worldCubeLastDraw = frame;
		worldCubeLogFaces++;
		return 1;
	}
	worldCubeLogIdle++;
	return 0;
}

void ReflectionsEffect::MarkWorldCubeFaceRendered(int face) {
	if (face < 0 || face >= 6) return;
	worldCubeMask |= (1u << face);
	worldCubeStale &= ~(1u << face);
	worldCubeFace[face] = { worldCubePos, worldCubeLightNow, GetTickCount() };	// (2026-11-27) what it was drawn with
}

bool ReflectionsEffect::CubeReady() const {
	return cubeValid && TheFrameRateManager->FrameNumber - cubeStepFrame <= 1;
}

void ReflectionsEffect::RenderCubeOnly(IDirect3DDevice9* Device) {
	EnsureDeviceResources(Device);
	const bool prevEnabled = Enabled;
	if (!prevEnabled) Constants.Data4.y = 0.0f;
	Enabled = true;
	cubeOnly = true;
	CubeStep(Device);
	cubeOnly = false;
	Enabled = prevEnabled;
}

// One cube update. Emptied first when it was not kept up last frame, in another cell, or after a jump (load, fast travel):
// what it held belongs somewhere else.
void ReflectionsEffect::CubeStep(IDirect3DDevice9* Device) {
	EnsureDeviceResources(Device);
	GridStep();
	Constants.Data3.w = TheShaderManager->GameState.isExterior ? (Settings.SkyFallback ? 1.0f : -1.0f) : 0.0f;
	const bool cubeOn = CubeWanted();
	const float cubeModeFlag = !cubeOn ? 0.0f : Settings.CubeMode == 0 ? 1.0f : (Settings.CubeMode >= 2 && WorldCubeReady()) ? 3.0f : 2.0f;
	Constants.Cube2 = D3DXVECTOR4(Settings.CubeCapture, Settings.CubeFade, (float)(cubeLevels - 1), cubeModeFlag);
	if (!cubeOn) { cubeValid = false; return; }
	// (2026-11-28 cube-keep-capture) the camera's world position: InvViewMatrix's translation is always 0 here (the view is camera
	// relative; logged on the bench), so the jump test never fired and the distance moved was always 0.
	const D3DXVECTOR4& camPos = TheRenderManager->CameraPosition;
	const double dx = (double)camPos.x - cubeCamPos.x, dy = (double)camPos.y - cubeCamPos.y, dz = (double)camPos.z - cubeCamPos.z;
	// (2026-12-09 audit, question 3) outdoors the worldspace, as the world cube: walking over a cell edge no longer restarts the cube
	// (a teleport inside the worldspace is caught by 'jumped').
	TESObjectCELL* parentCell = Player ? Player->parentCell : nullptr;
	void* cell = !parentCell ? nullptr : parentCell->IsInterior() ? (void*)parentCell : (void*)Player->GetWorldSpace();
	const bool jumped = dx * dx + dy * dy + dz * dz > 1000.0 * 1000.0;
	// UNOFFICIAL 2026-12-27 (Option C): freeze screen-space cubemap capture while the Pip-Boy is raising, open, or lowering
	// (as long as we didn't change cell or teleport) so the glowing Pip-Boy screen/arm is never baked into Cubes.Env.
	if (cubeValid && cell == cubeCell && !jumped && TheShaderManager->GameState.PipBoyActive) {
		cubeStepFrame = TheFrameRateManager->FrameNumber;
		return;
	}
	// UNOFFICIAL 2026-10-18: FrameNumber, not UpdateConstants calls: with those (two a frame) 'cubeFrame + 1 != frame' was true every
	// frame, so the cube was emptied every frame and never built up what was seen around.
	const UINT now = TheFrameRateManager->FrameNumber;
	const bool empty = !cubeValid || cubeStepFrame + 1 != now || cell != cubeCell || jumped;
	cubeStepFrame = now;
	cubeSteps++;
	if (empty) cubeEmptied++;
	if (empty && cubeValid) {	// UNOFFICIAL 2026-11-01 (SessionLog / frame journal): the cube started again from nothing
		SessionLog::Count.cubeRestarts++;
		FRAME_JOURNAL("reflection cube restarted (%s)", cell != cubeCell ? "cell change" : jumped ? "camera jump" : "not stepped last frame");
	}
	// (2026-11-27 cube-keep-capture, owner: "its gone as soon as i look away from the angle") CubeMode 2: what the screen showed stays in
	// the cube out of view, fading at CubeFade as in CubeMode 1, until the camera MOVES: then it gives way to the world cube by the distance
	// moved (about two thirds gone after 2 x CubeMoveThreshold units). Turning on the spot keeps it; the world cube fills what was never seen.
	const float moved = empty ? 0.0f : (float)sqrt(dx * dx + dy * dy + dz * dz);
	const float moveScale = 2.0f * (std::max)(Settings.CubeMoveThreshold, 16.0f);
	float movedDecay = (std::min)(moved / moveScale, 1.0f);
	const int skyFallbackNow = Settings.SkyFallback ? 1 : 0;
	const bool skyFallbackChanged = cubeLastSkyFallback >= 0 && cubeLastSkyFallback != skyFallbackNow;
	cubeLastSkyFallback = skyFallbackNow;
	const bool skyFlush = panoSkyJumped || skyFallbackChanged;
	panoSkyJumped = false;
	// (2026-11-28, interiors on the bench) a restart (entering a cell, a load, a jump) also starts the world cube over at the new place, and
	// it takes a few frames (two faces a frame) to draw its six faces: the capture restarted from the backdrop alone, and with the camera standing the world
	// cube then seeped in at CubeFade (0.1 % a frame): the Saloon showed a blue haze, the ARK room nothing of the room behind. The first
	// frame the world cube is complete after a restart, what is out of view takes it whole (on screen keeps the screen's picture). Given up
	// after 120 frames (review: a world cube completed much later, say after a settings change, must not wipe what the capture holds).
	const bool worldReady = Settings.CubeMode >= 2 && WorldCubeReady();
	if (empty) {
		cubeWorldPending = Settings.CubeMode >= 2 && !worldReady;
		cubeWorldPendingFrame = now;
		static UINT lastRestartLog = 0;	// (a log line per restart, at most one a second: menus restart it too)
		if (Settings.CubeMode >= 2 && now - lastRestartLog > 60) { lastRestartLog = now; Logger::Log("UNOFFICIAL Reflections cube restarted (%s), world cube %s", cell != cubeCell ? "cell change" : jumped ? "camera jump" : "not stepped last frame", worldReady ? "complete" : "not complete yet: fills what is out of view once it is"); }
	}
	else if (cubeWorldPending && worldReady) {
		movedDecay = 1.0f;
		cubeWorldPending = false;
		Logger::Log("UNOFFICIAL Reflections cube: the world cube filled what is out of view, %u frames after the restart", now - cubeWorldPendingFrame);
	}
	if (Settings.CubeMode < 2 || now - cubeWorldPendingFrame > 120) cubeWorldPending = false;
	const D3DXVECTOR3 camDelta(camPos.x - cubeCamPos.x, camPos.y - cubeCamPos.y, camPos.z - cubeCamPos.z);
	const D3DXVECTOR3 fwdNow(TheRenderManager->InvViewMatrix._31, TheRenderManager->InvViewMatrix._32, TheRenderManager->InvViewMatrix._33);
	const bool forceFull = empty || skyFlush || cubeWorldPending;
	if (!forceFull && cubeValid && cell == cubeCell) {
		if (cubeOnly) {
			const UINT age = now - cubeFrame;
			if (age < 8u || (age < 32u && D3DXVec3LengthSq(&camDelta) < 256.0f && D3DXVec3Dot(&fwdNow, &cubeCamFwd) > 0.995f)) {
				return;
			}
		} else {
			const UINT age = now - cubeFrame;
			const bool still = D3DXVec3LengthSq(&camDelta) < 64.0f && D3DXVec3Dot(&fwdNow, &cubeCamFwd) > 0.998f;
			if (age < (still ? 2u : 1u)) {
				return;
			}
			RenderCubeCaptureAndFilterFace(Device, cubeFilterFace, movedDecay);
			cubeFilterFace = (cubeFilterFace + 1) % 6;
			cubeFilterPending = false;
			cubeCell = cell;
			cubeValid = true;
			cubeFrame = now;
			cubeCamPos = D3DXVECTOR3(camPos.x, camPos.y, camPos.z);
			cubeCamFwd = fwdNow;
			return;
		}
	}
	RenderCube(Device, empty || skyFlush, movedDecay, true);
	cubeFilterFace = 0;
	cubeFilterPending = false;
	cubeCell = cell;
	cubeValid = true;
	cubeFrame = now;
	cubeCamPos = D3DXVECTOR3(camPos.x, camPos.y, camPos.z);
	cubeCamFwd = fwdNow;
}

void ReflectionsEffect::DownsampleCaptureFace(IDirect3DDevice9* Device, int c, int face) {
	if (!Device || c < 0 || c > 1 || face < 0 || face > 5) return;
	for (UINT m = 1; m < cubeLevels; m++) {
		IDirect3DSurface9* src = Cubes.CaptureMipFace[c][m - 1][face];
		IDirect3DSurface9* dst = Cubes.CaptureMipFace[c][m][face];
		if (src && dst) Device->StretchRect(src, nullptr, dst, nullptr, D3DTEXF_LINEAR);
	}
}

void ReflectionsEffect::RenderCubeFilterFace(IDirect3DDevice9* Device, int face) {
	DownsampleCaptureFace(Device, captureIndex, face);
	Cubes.CaptureLastSlot = Cubes.Capture[captureIndex];
	Cubes.CaptureNewSlot = Cubes.Capture[captureIndex];
	Cubes.EnvSlot = Cubes.Env;
	if (Cubes.CaptureFace[captureIndex][face] && Cubes.EnvFace[0][face])
		Device->StretchRect(Cubes.CaptureFace[captureIndex][face], nullptr, Cubes.EnvFace[0][face], nullptr, D3DTEXF_NONE);
	for (UINT m = 1; m < cubeLevels; m++) {
		IDirect3DSurface9* envFace = Cubes.EnvFace[m][face];
		Constants.Cube = D3DXVECTOR4((float)face, (float)(cubeSize >> m), (float)m, 0.0f);
		Device->SetRenderTarget(0, envFace);
		Render(Device, envFace, envFace, 6, false, nullptr);
	}
}

void ReflectionsEffect::RenderCubeCaptureAndFilterFace(IDirect3DDevice9* Device, int face, float movedDecay) {
	const int write = captureIndex ^ 1;
	Cubes.CaptureLastSlot = Cubes.Capture[captureIndex];
	Cubes.CaptureNewSlot = Cubes.Capture[write];
	Cubes.EnvSlot = Cubes.Env;
	SetPassTexture(10, Cubes.World ? (IDirect3DBaseTexture9*)Cubes.World : (IDirect3DBaseTexture9*)Cubes.Capture[captureIndex]);
	Constants.Cube = D3DXVECTOR4((float)face, (float)cubeSize, 0.0f, -movedDecay);
	Device->SetRenderTarget(0, Cubes.CaptureFace[write][face]);
	Render(Device, Cubes.CaptureFace[write][face], Cubes.CaptureFace[write][face], 5, false, nullptr);
	ClearPassTextures();
	Device->StretchRect(Cubes.CaptureFace[write][face], nullptr, Cubes.CaptureFace[captureIndex][face], nullptr, D3DTEXF_NONE);
	if (Cubes.CaptureDepthFace[write][face] && Cubes.CaptureDepthFace[captureIndex][face])
		Device->StretchRect(Cubes.CaptureDepthFace[write][face], nullptr, Cubes.CaptureDepthFace[captureIndex][face], nullptr, D3DTEXF_NONE);
	cubeCaptureFacePos[face] = D3DXVECTOR3(TheRenderManager->CameraPosition.x, TheRenderManager->CameraPosition.y, TheRenderManager->CameraPosition.z);
	cubeCaptureFaceValid[face] = true;
	RenderCubeFilterFace(Device, face);
}

// The surroundings cube (techniques 5 Capture, 6 Filter): each face of the new capture cube from last frame's and the
// image; then every face of every mip of the reflection cube from the new capture. The techniques
// unbind the cube they write (Texture[n] = NoTexture), so a cube is never read and written in the same pass.
void ReflectionsEffect::RenderCube(IDirect3DDevice9* Device, bool reset, float movedDecay, bool filterAll) {
	if (reset) {
		for (int f = 0; f < 6; f++) cubeCaptureFaceValid[f] = false;
	}
	const int write = captureIndex ^ 1;
	Cubes.CaptureLastSlot = Cubes.Capture[captureIndex];
	Cubes.CaptureNewSlot = Cubes.Capture[write];
	Cubes.EnvSlot = Cubes.Env;
	// The world cubemap for Capture (CubeMode 2): the Vulkan pass binds it itself (ExtRender, ReflWorldCubeSlot); the D3D9 technique
	// reads it through stage 10, TESR_ReflectionsEnv's sampler, which Capture does not otherwise read (Filter, next, gets Env back
	// there after ClearPassTextures). (2026-11-24 review: no separate TESR_ReflectionsWorldCube slot: nothing sampled it by name.)
	SetPassTexture(10, Cubes.World ? (IDirect3DBaseTexture9*)Cubes.World : (IDirect3DBaseTexture9*)Cubes.Capture[captureIndex]);
	for (int f = 0; f < 6; f++) {
		IDirect3DSurface9* face = Cubes.CaptureFace[write][f];
		// w: 1 = reset; otherwise minus the out-of-view decay toward the world cube for the distance moved this frame (0 standing still;
		// Capture reads only w > 0 as a reset).
		Constants.Cube = D3DXVECTOR4((float)f, (float)cubeSize, 0.0f, reset ? 1.0f : -movedDecay);
		Device->SetRenderTarget(0, face);
		Render(Device, face, face, 5, false, nullptr);
	}
	ClearPassTextures();
	captureIndex = write;
	for (int f = 0; f < 6; f++) DownsampleCaptureFace(Device, captureIndex, f);
	const D3DXVECTOR3 capPos(TheRenderManager->CameraPosition.x, TheRenderManager->CameraPosition.y, TheRenderManager->CameraPosition.z);
	for (int f = 0; f < 6; f++) {
		cubeCaptureFacePos[f] = capPos;
		cubeCaptureFaceValid[f] = true;
	}
	if (filterAll) {
		for (int f = 0; f < 6; f++)
			RenderCubeFilterFace(Device, f);
	} else {
		RenderCubeFilterFace(Device, 0);
	}
}

// --- The Vulkan passes (NVR DXVK) -----------------------------------------------------------------------------------
// UNOFFICIAL 2026-10-25 (NVR DXVK): all eight techniques as Compute\Reflections<Technique>.frag (Reflections.glsl holds what they
// share), line for line. Render calls this per technique as it calls the D3D9 technique: the half-resolution passes, the cube
// faces and the material copy draw into the target the caller set (ExtDrawTo), the composite through the frame chain
// (ExtFullScreen). Every pass declares the same bindings: what a technique does not read, and its own target, get a placeholder
// (the depth buffer, or the other capture cube), as the techniques unbind their target (Texture[n] = NoTexture). The constants
// (four matrices: 560 bytes) go to a uniform buffer, uploaded only when they change (the 48 cube draws differ only in
// TESR_ReflectionsCube, which is in the push block). Sampler states as the .fx declares them; TESR_ReflectionsEnv's LINEAR mip
// filter needs extension 1.3 (MipSampler), otherwise, or without the three cubes, the effect keeps its D3D9 techniques.
namespace {
	// The Constants block of Reflections.glsl (std140; the matrices as the effect's SetMatrix uploads them).
	struct ReflUniforms {
		D3DXMATRIX	projection, view, shadowOrtho, reproject;
		D3DXVECTOR4	reciprocalResolution, skyColor, horizonColor, waterSettings;
		D3DXVECTOR4	data, data2, data3, data4, layout, cube2, grid, grid2, grid3, material;
		D3DXVECTOR4	depthConstants, cameraData, cameraPosition, sky, flags;
		D3DXVECTOR4	material2;	// UNOFFICIAL 2026-10-30 x 1: TESR_MaterialBuffer's roughness for the floor guess
		D3DXVECTOR4	weapon;		// UNOFFICIAL 2026-10-30 x on, y WeaponFovScale, z strength, w roughness without material data
		D3DXVECTOR4	renderScale;	// UNOFFICIAL 2026-11-03 TESR_RenderScale: xy the rect frame's scale, zw 1 / xy; 1 in a native frame
		D3DXVECTOR4	flashPos, flashDir, flashColor, flashLook;	// UNOFFICIAL 2026-11-07 (perf-reflfix2) KeepFlashlight (ReflectionsComposite.frag)
		D3DXVECTOR4	mirrorLamp, sunDirection;	// UNOFFICIAL 2026-11-08 (perf-reflfix3) MirrorLampHighlight (ReflLampHighlight.glsl)
		D3DXVECTOR4	puddle, puddle2;	// 2026-11-08 Puddles (PuddlesShaders::ReflectionData): the standing water's field (Reflections.glsl PuddleStanding)
		D3DXVECTOR4	film;	// UNOFFICIAL 2026-11-20 deferred wetness step 3: x 1 = t_film holds this frame's film, y its strength, z 1 = bumped normals (Reflections.glsl FilmWetness, NormalVarianceRoughness)
		D3DXVECTOR4	gbuffer;	// UNOFFICIAL 2026-11-20 UnifiedReflections: x 1 = the material is the G-buffer's, y z COLOR3's distance match (Reflections.glsl GBufferMaterial)
		D3DXVECTOR4	film2;	// UNOFFICIAL 2026-11-21 x 1 = damp ground to the cube (not DampTrace), y the film's standing-water roughness (Reflections.glsl FilmWetness)
		D3DXVECTOR4	wetFx, wetFx2;		// 2026-11-19 WetnessEffects consolidation + AlbedoBuffer/GBufferV2 flags
		D3DXVECTOR4	skySh[9];			// TESR_SkyIrradianceObjects[0..8]
		D3DXVECTOR4	skyLowColor, sunPosition, skyData, sunAmount, sunDiskColor, sunsetColor;	// SkylightingMode 1 WetSkyReflection
		D3DXVECTOR4	refl2;				// UNOFFICIAL 2026-11-30 unified reflections step 2: x BumpStrength, y WetWalls, z ProbeStrength * reflectivity, w TraceAllSurfaces
		D3DXVECTOR4	worldCubeDelta;		// xyz = camNow - worldCubeFace[face].pos, w = WorldCubeReady()
		D3DXVECTOR4	captureDelta;		// xyz = camNow - cubeCaptureFacePos[face], w = CaptureDepth ready
		D3DXVECTOR4	depthJitter;		// UNOFFICIAL 2026-12-08 TemporalBackbone::DepthJitter() for RenderScale < 1 world-Z & reprojection alignment
		D3DXVECTOR4	puddleTrace;		// UNOFFICIAL 2026-12-19 Puddles traced reflections & bounce: x TracedReflections, y TracedBounce, z BounceRadius, w Ripples
	};
	ReflUniforms ReflUploaded;	// what the uniform buffer holds (one effect instance)
	struct ReflPush { D3DXVECTOR4 cube; UInt32 linearIndex, pointIndex, mipIndex, pass; };

	// Set 1: the textures in the .fx's sampler order (binding = slot); set 2: the constants; the samplers' heap indices at 16, 20, 24.
	const NVR_EXT_BINDING_DESC ReflBindings[] = {
		{ 1, 0,  NVR_EXT_BIND_SAMPLED_IMAGE, 0,  NVR_EXT_VIEW_2D,   FALSE, 0 },	// TESR_RenderedBuffer
		{ 1, 1,  NVR_EXT_BIND_SAMPLED_IMAGE, 1,  NVR_EXT_VIEW_2D,   FALSE, 0 },	// TESR_DepthBuffer
		{ 1, 2,  NVR_EXT_BIND_SAMPLED_IMAGE, 2,  NVR_EXT_VIEW_2D,   FALSE, 0 },	// TESR_NormalsBuffer
		{ 1, 3,  NVR_EXT_BIND_SAMPLED_IMAGE, 3,  NVR_EXT_VIEW_2D,   FALSE, 0 },	// TESR_DepthBufferViewModel
		{ 1, 4,  NVR_EXT_BIND_SAMPLED_IMAGE, 4,  NVR_EXT_VIEW_2D,   FALSE, 0 },	// TESR_ReflectionsTrace
		{ 1, 5,  NVR_EXT_BIND_SAMPLED_IMAGE, 5,  NVR_EXT_VIEW_2D,   FALSE, 0 },	// TESR_ReflectionsBuffer
		{ 1, 6,  NVR_EXT_BIND_SAMPLED_IMAGE, 6,  NVR_EXT_VIEW_2D,   FALSE, 0 },	// TESR_ReflectionsTemp
		{ 1, 7,  NVR_EXT_BIND_SAMPLED_IMAGE, 7,  NVR_EXT_VIEW_2D,   FALSE, 0 },	// TESR_ReflectionsHistory
		{ 1, 8,  NVR_EXT_BIND_SAMPLED_IMAGE, 8,  NVR_EXT_VIEW_CUBE, FALSE, 0 },	// TESR_ReflectionsCapture
		{ 1, 9,  NVR_EXT_BIND_SAMPLED_IMAGE, 9,  NVR_EXT_VIEW_CUBE, FALSE, 0 },	// TESR_ReflectionsCaptureNew
		{ 1, 10, NVR_EXT_BIND_SAMPLED_IMAGE, 10, NVR_EXT_VIEW_CUBE, FALSE, 0 },	// TESR_ReflectionsEnv
		{ 1, 11, NVR_EXT_BIND_SAMPLED_IMAGE, 11, NVR_EXT_VIEW_2D,   FALSE, 0 },	// TESR_OrthoMapBuffer
		{ 1, 12, NVR_EXT_BIND_SAMPLED_IMAGE, 12, NVR_EXT_VIEW_2D,   FALSE, 0 },	// TESR_ReflectionsGridLight
		{ 1, 13, NVR_EXT_BIND_SAMPLED_IMAGE, 13, NVR_EXT_VIEW_2D,   FALSE, 0 },	// TESR_ReflectionsGridColor
		{ 1, 14, NVR_EXT_BIND_SAMPLED_IMAGE, 14, NVR_EXT_VIEW_2D,   FALSE, 0 },	// NVR_ReflectionsSkyVis
		{ 1, 15, NVR_EXT_BIND_SAMPLED_IMAGE, 15, NVR_EXT_VIEW_2D,   FALSE, 0 },	// NVR_ReflectionsMaterial
		{ 2, 0,  NVR_EXT_BIND_UNIFORM_BUFFER, 0, NVR_EXT_VIEW_2D,   FALSE, 0 },	// Constants
		{ 0, 0,  NVR_EXT_BIND_SAMPLER,        0, NVR_EXT_VIEW_2D,   FALSE, 16 },	// LINEAR, CLAMP
		{ 0, 0,  NVR_EXT_BIND_SAMPLER,        1, NVR_EXT_VIEW_2D,   FALSE, 20 },	// POINT, CLAMP
		{ 0, 0,  NVR_EXT_BIND_SAMPLER,        2, NVR_EXT_VIEW_2D,   FALSE, 24 },	// LINEAR, CLAMP, MIPFILTER LINEAR
		{ 1, 23, NVR_EXT_BIND_SAMPLED_IMAGE, 22, NVR_EXT_VIEW_2D,   FALSE, 0 },	// UNOFFICIAL 2026-10-29 TESR_GlassMask (index 20: after the samplers)
		{ 1, 24, NVR_EXT_BIND_SAMPLED_IMAGE, 23, NVR_EXT_VIEW_2D,   FALSE, 0 },	// UNOFFICIAL 2026-10-30 TESR_MaterialBuffer (index 21)
		{ 1, 25, NVR_EXT_BIND_SAMPLED_IMAGE, 24, NVR_EXT_VIEW_2D,   FALSE, 0 },	// UNOFFICIAL 2026-10-30 TESR_CloudSkyProbe (index 22)
		{ 1, 27, NVR_EXT_BIND_SAMPLED_IMAGE, 26, NVR_EXT_VIEW_2D,   FALSE, 0 },	// UNOFFICIAL 2026-11-09 TESR_WeaponMask (index 23; binding 26 / slot 25 are the RT passes' Rt.Bounce)
		{ 1, 28, NVR_EXT_BIND_SAMPLED_IMAGE, 27, NVR_EXT_VIEW_2D,   FALSE, 0 },	// UNOFFICIAL 2026-11-20 DeferredWetness's film (index 24; core/DeferredWetness.h FilmTexture)
		{ 1, 29, NVR_EXT_BIND_SAMPLED_IMAGE, 28, NVR_EXT_VIEW_2D,   FALSE, 0 },	// UNOFFICIAL 2026-11-20 the smooth normals under the bumped ones (index 25; Reflections.glsl ViewNormal)
		{ 1, 30, NVR_EXT_BIND_SAMPLED_IMAGE, 29, NVR_EXT_VIEW_2D,   FALSE, 0 },	// UNOFFICIAL 2026-11-20 UnifiedReflections: G-buffer COLOR1 (index 26)
		{ 1, 31, NVR_EXT_BIND_SAMPLED_IMAGE, 30, NVR_EXT_VIEW_2D,   FALSE, 0 },	// UNOFFICIAL 2026-11-20 UnifiedReflections: G-buffer COLOR3 (index 27)
	};
	const UINT ReflTextureCount = 16;
	const UINT RtUniformSlot = 2;
	const UINT RtBounceSlot = 25;	// UNOFFICIAL 2026-11-07 (perf-reflfix) Rt.Bounce (set 1, binding 26; slots 22-24 are taken)
	// (2026-11-22 upstream 1.1.3 merge: upstream's composite-only TESR_AlbedoBuffer / COLOR3 bindings 28 / 29 collided with ours above; the
	// composite reads ours, bindings 30 / 31, the same textures: ReflectionsComposite.frag)
	// (2026-11-27 upstream 1.1.5 merge: upstream's world cube took set 1 binding 30 / slot 29, which Reflections.glsl's t_gbAlbedo already
	// holds (Capture includes it); moved to the first free pair, binding 32 / slot 31, also in ReflectionsCapture.frag. Upstream's
	// technique-0 albedo / COLOR3 pushes stay dropped: bindings 30 / 31 above carry them.)
	const UINT ReflWorldCubeSlot = 31;	// 2026-11-24 TESR_ReflectionsWorldCube (set 1, binding 32, ReflectionsCapture.frag)
	const UINT ReflCaptureDepthSlot = 32;	// t_captureDepth (set 1, binding 33, ReflectionsCapture.frag)
	const NVR_EXT_BINDING_DESC ReflRtUniformBinding = { 2, 1, NVR_EXT_BIND_UNIFORM_BUFFER, RtUniformSlot, NVR_EXT_VIEW_2D, FALSE, 0 };
	struct ReflRtUniforms { D3DXVECTOR4 rt, rt2, sunDir, sunColor, rt3, rt4, lamps[24], rt5, sunAmbient; };	// ReflectionsRT.glsl RtConstants (std140)
	ReflRtUniforms RtUploaded;

	IDirect3DBaseTexture9* SlotTexture(const char* name) {
		std::string slotName = name;
		IDirect3DBaseTexture9** slot = TheTextureManager->GetTextureSlotByName(slotName);
		return slot ? *slot : nullptr;
	}
	// The constants from the same registered memory the effect's SetCT uploads.
	const D3DXVECTOR4* Registered(const char* name) {
		auto found = TheShaderManager->FindConstant(name);
		return found == TheShaderManager->ConstantsTable.end() ? nullptr : found->second;
	}
}

bool ReflectionsEffect::ExtRender(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget, IDirect3DSurface9* RenderedSurface, UINT techniqueIndex, bool ClearRenderTarget, IDirect3DSurface9* SourceBuffer) {
	// (8, 9: UNOFFICIAL 2026-10-28 RT reflections, RayGen and Resolve, drawn only from RtTrace: no D3D9 technique behind them.)
	// (10: UNOFFICIAL 2026-10-31 the sky panorama, drawn only from RenderSkyPano.)
	// (11, 12: UNOFFICIAL 2026-12-19 Puddles Traced Wet Bounce Light, drawn only from RenderPuddleBounce.)
	if (techniqueIndex > 12 || (techniqueIndex == 10 && !panoDrawing) || ((techniqueIndex == 11 || techniqueIndex == 12) && !PuddleBounce.Drawing) ||
		ClearRenderTarget || (techniqueIndex == 7 && !ReflMaterial::CompiledIn())) return false;
	const bool rtPass = techniqueIndex == 8 || techniqueIndex == 9;
	const bool puddlePass = techniqueIndex == 11 || techniqueIndex == 12;
	static const char* const spvNames[8] = { "ReflectionsComposite", "ReflectionsTrace", "ReflectionsBlur", "ReflectionsTemporal", "ReflectionsBlur",
		"ReflectionsCapture", "ReflectionsFilter", "ReflectionsMaterial" };
	ExtPass& pass = puddlePass ? extPuddlePasses[techniqueIndex - 11] : techniqueIndex == 10 ? extPanoPass : rtPass ? extRtPasses[techniqueIndex - 8] :
		extPasses[techniqueIndex == 4 ? 2 : techniqueIndex];
	if (!pass.Tried) {
		pass.Tried = true;
		if (puddlePass) {
			static const char* const pNames[2] = { "PuddleBounceTrace", "PuddleBounceBlur" };
			if (DxvkCompute::HasSpirv(pNames[techniqueIndex - 11])) {
				if (techniqueIndex == 11) {
					pass.Pipeline = DxvkCompute::CreateGraphicsPipeline(pNames[0], ReflBindings, _countof(ReflBindings), sizeof(ReflPush), true, 1, NVR_EXT_BLEND_NONE, false);
				} else {
					NVR_EXT_BINDING_DESC bindings[_countof(ReflBindings) + 1];
					memcpy(bindings, ReflBindings, sizeof(ReflBindings));
					bindings[_countof(ReflBindings)] = { 1, 35, NVR_EXT_BIND_SAMPLED_IMAGE, 34, NVR_EXT_VIEW_2D, FALSE, 0 };
					pass.Pipeline = DxvkCompute::CreateGraphicsPipeline(pNames[1], bindings, _countof(bindings), sizeof(ReflPush), true, 1, NVR_EXT_BLEND_NONE, false);
				}
			}
			if (!pass.Pipeline) {
				PuddleBounce.Failed = true;
				Logger::Log("UNOFFICIAL Puddles: %s could not be loaded; TracedBounce disabled.", pNames[techniqueIndex - 11]);
			}
		}
		else if (techniqueIndex == 10) {	// UNOFFICIAL 2026-10-31 SkyPanorama (a refusal must not turn the other Vulkan passes off)
			if (DxvkCompute::HasSpirv("ReflectionsSkyPano"))
				pass.Pipeline = DxvkCompute::CreateGraphicsPipeline("ReflectionsSkyPano", ReflBindings, _countof(ReflBindings), sizeof(ReflPush), true, 1, NVR_EXT_BLEND_NONE, false);
			if (!pass.Pipeline) {
				panoFailed = true;
				Logger::Log("UNOFFICIAL Reflections: the sky panorama pass could not be set up; SkyPanorama is off.");
			}
		}
		else if (rtPass) {
			// UNOFFICIAL 2026-10-28: the same bindings + RtConstants + RayGen's outputs and the helper's hits (both passes declare all).
			static const char* const rtNames[2] = { "ReflectionsRayGen", "ReflectionsRTResolve" };
			NVR_EXT_BINDING_DESC bindings[_countof(ReflBindings) + 8];
			memcpy(bindings, ReflBindings, sizeof(ReflBindings));
			bindings[_countof(ReflBindings)] = ReflRtUniformBinding;
			for (UINT i = 0; i < 6; i++) bindings[_countof(ReflBindings) + 1 + i] = { 1, 17 + i, NVR_EXT_BIND_SAMPLED_IMAGE, ReflTextureCount + i, NVR_EXT_VIEW_2D, FALSE, 0 };
			bindings[_countof(ReflBindings) + 7] = { 1, 26, NVR_EXT_BIND_SAMPLED_IMAGE, RtBounceSlot, NVR_EXT_VIEW_2D, FALSE, 0 };
			if (DxvkCompute::HasSpirv(rtNames[techniqueIndex - 8]))
				pass.Pipeline = DxvkCompute::CreateGraphicsPipeline(rtNames[techniqueIndex - 8], bindings, _countof(bindings), sizeof(ReflPush), true,
					techniqueIndex == 8 ? 4 : 2, NVR_EXT_BLEND_NONE, false);
			if (!pass.Pipeline) {
				rtTraceFailed = true;
				Logger::Log("UNOFFICIAL Reflections: the RT pass %s could not be set up; the normal trace is used.", rtNames[techniqueIndex - 8]);
			}
		}
		else if (techniqueIndex == 1) {
			NVR_EXT_BINDING_DESC bindings[_countof(ReflBindings) + 1];
			memcpy(bindings, ReflBindings, sizeof(ReflBindings));
			bindings[_countof(ReflBindings)] = { 1, 33, NVR_EXT_BIND_SAMPLED_IMAGE, ReflCaptureDepthSlot, NVR_EXT_VIEW_CUBE, FALSE, 0 };
			const UINT traceTargets = (Textures.MetaSurface && Textures.TraceDistSurface) ? 3u : (Textures.MetaSurface ? 2u : 1u);
			pass.Pipeline = DxvkCompute::CreateGraphicsPipeline(spvNames[techniqueIndex], bindings, _countof(bindings), sizeof(ReflPush), true, traceTargets, NVR_EXT_BLEND_NONE, false);
		}
		else if (techniqueIndex == 3) {
			NVR_EXT_BINDING_DESC bindings[_countof(ReflBindings) + 2];
			memcpy(bindings, ReflBindings, sizeof(ReflBindings));
			bindings[_countof(ReflBindings)] = { 1, 22, NVR_EXT_BIND_SAMPLED_IMAGE, ReflTextureCount + 5, NVR_EXT_VIEW_2D, FALSE, 0 };
			bindings[_countof(ReflBindings) + 1] = { 1, 35, NVR_EXT_BIND_SAMPLED_IMAGE, 34, NVR_EXT_VIEW_2D, FALSE, 0 };
			pass.Pipeline = DxvkCompute::CreateGraphicsPipeline(spvNames[techniqueIndex], bindings, _countof(bindings), sizeof(ReflPush), true);
		}
		else if (techniqueIndex == 2 || techniqueIndex == 4) {
			// UNOFFICIAL 2026-10-29: the blur passes also declare RT reflections' hit-distance share (set 1, binding 22, image slot 21;
			// a placeholder and push cube.w 0 on frames without RT: the blur exactly as before).
			NVR_EXT_BINDING_DESC bindings[_countof(ReflBindings) + 1];
			memcpy(bindings, ReflBindings, sizeof(ReflBindings));
			bindings[_countof(ReflBindings)] = { 1, 22, NVR_EXT_BIND_SAMPLED_IMAGE, ReflTextureCount + 5, NVR_EXT_VIEW_2D, FALSE, 0 };
			pass.Pipeline = DxvkCompute::CreateGraphicsPipeline(spvNames[techniqueIndex], bindings, _countof(bindings), sizeof(ReflPush), true);
		}
		else if (techniqueIndex == 5) {
			NVR_EXT_BINDING_DESC bindings[_countof(ReflBindings) + 2];
			memcpy(bindings, ReflBindings, sizeof(ReflBindings));
			bindings[_countof(ReflBindings)] = { 1, 32, NVR_EXT_BIND_SAMPLED_IMAGE, ReflWorldCubeSlot, NVR_EXT_VIEW_CUBE, FALSE, 0 };
			bindings[_countof(ReflBindings) + 1] = { 1, 33, NVR_EXT_BIND_SAMPLED_IMAGE, ReflCaptureDepthSlot, NVR_EXT_VIEW_CUBE, FALSE, 0 };
			const UINT captureTargets = (Cubes.CaptureDepth[0] && Cubes.CaptureDepth[1]) ? 2u : 1u;
			pass.Pipeline = DxvkCompute::CreateGraphicsPipeline(spvNames[techniqueIndex], bindings, _countof(bindings), sizeof(ReflPush), true, captureTargets);
		}
		else if (techniqueIndex == 0) {
			NVR_EXT_BINDING_DESC bindings[_countof(ReflBindings) + 3];
			memcpy(bindings, ReflBindings, sizeof(ReflBindings));
			bindings[_countof(ReflBindings)] = { 1, 33, NVR_EXT_BIND_SAMPLED_IMAGE, 32, NVR_EXT_VIEW_2D, FALSE, 0 };
			bindings[_countof(ReflBindings) + 1] = { 1, 34, NVR_EXT_BIND_SAMPLED_IMAGE, 33, NVR_EXT_VIEW_2D, FALSE, 0 };
			bindings[_countof(ReflBindings) + 2] = { 1, 35, NVR_EXT_BIND_SAMPLED_IMAGE, 34, NVR_EXT_VIEW_2D, FALSE, 0 };	// UNOFFICIAL 2026-12-19 t_puddleBounce
			pass.Pipeline = DxvkCompute::CreateGraphicsPipeline(spvNames[techniqueIndex], bindings, _countof(bindings), sizeof(ReflPush), true);
		}
		else pass.Pipeline = DxvkCompute::CreateGraphicsPipeline(spvNames[techniqueIndex], ReflBindings, _countof(ReflBindings), sizeof(ReflPush), true);
	}
	ID3D9NvrExtSampler* linear = DxvkCompute::LinearClamp();
	ID3D9NvrExtSampler* point = DxvkCompute::PointClamp();
	ID3D9NvrExtSampler* mip = DxvkCompute::MipSampler(false, NVR_EXT_ADDRESS_CLAMP);
	if (!pass.Pipeline || !linear || !point || !mip) return false;

	const D3DXVECTOR4* projection = Registered("TESR_ProjectionTransform");
	const D3DXVECTOR4* view = Registered("TESR_ViewTransform");
	const D3DXVECTOR4* shadowOrtho = Registered("TESR_ShadowCameraToLightTransformOrtho");
	const D3DXVECTOR4* reciprocal = Registered("TESR_ReciprocalResolution");
	const D3DXVECTOR4* skyColor = Registered("TESR_SkyColor");
	const D3DXVECTOR4* horizonColor = Registered("TESR_HorizonColor");
	const D3DXVECTOR4* waterSettings = Registered("TESR_WaterSettings");
	const D3DXVECTOR4* depthConstants = Registered("TESR_DepthConstants");
	const D3DXVECTOR4* cameraData = Registered("TESR_CameraData");
	const D3DXVECTOR4* cameraPosition = Registered("TESR_CameraPosition");
	if (!projection || !view || !shadowOrtho || !reciprocal || !skyColor || !horizonColor || !waterSettings || !depthConstants || !cameraData || !cameraPosition)
		return false;

	// The textures as SetCT binds them. Those read without a guard must exist; the guarded ones (the light grid, the sky
	// visibility, the material buffer, the ortho map without the roof test) take the placeholder when absent, which is never read.
	const bool cubePass = (techniqueIndex == 5 || techniqueIndex == 6);
	IDirect3DBaseTexture9* depth = SlotTexture("TESR_DepthBuffer");
	IDirect3DBaseTexture9* normals = cubePass ? nullptr : FdReflNormals(Device, SlotTexture("TESR_NormalsBuffer"));	// (2026-11-15 DeferredReflections: the shading normals while on; cube passes only fill unseen sky/world directions)
	IDirect3DBaseTexture9* viewModel = SlotTexture("TESR_DepthBufferViewModel");
	IDirect3DBaseTexture9* ortho = SlotTexture("TESR_OrthoMapBuffer");
	if (!depth || (!cubePass && !normals) || !viewModel || !TheTextureManager->RenderedTexture ||
		(!cubePass && !ortho && Constants.Data4.y > 0.5f) ||
		!Cubes.Capture[0] || !Cubes.Capture[1] || !Cubes.Env)
		return false;
	const bool materialBound = materialFilled && Textures.MaterialTexture != nullptr;	// BindMaterial's test
	IDirect3DBaseTexture9* textures[ReflTextureCount] = {
		TheTextureManager->RenderedTexture, depth, normals ? normals : depth, viewModel,
		Textures.TraceTexture, Textures.BufferTexture, Textures.TempTexture, Textures.HistoryTexture,
		Cubes.CaptureLastSlot ? Cubes.CaptureLastSlot : Cubes.Capture[0], Cubes.CaptureNewSlot ? Cubes.CaptureNewSlot : Cubes.Capture[1], Cubes.Env,
		ortho ? ortho : depth, GridLightSlot ? GridLightSlot : depth, GridColorSlot ? GridColorSlot : depth,
		extSkyTexture ? extSkyTexture : depth, materialBound ? Textures.MaterialTexture : depth };
	// A pass never reads its own target.
	switch (techniqueIndex) {
		case 1: case 8: case 9: textures[4] = textures[6] = depth; break;	// Trace (RT: RayGen, Resolve) -> Trace (Temporal on) or Temp
		case 2: textures[4] = depth; break;					// Blur X -> Trace
		case 3: textures[6] = depth;						// Temporal -> Temp
			if (ObjectMotion::Ready()) textures[11] = ObjectMotion::Texture;	// UNOFFICIAL 2026-10-29 ObjectMotion (push.pass 2 below)
			break;
		case 4: textures[5] = depth; break;					// Blur Y -> Buffer
		case 5:												// Capture -> a face of the new capture cube (SSR buffers may be parked when Enabled == false)
			textures[4] = textures[5] = textures[6] = textures[7] = depth;
			textures[9] = textures[8];
			textures[14] = textures[15] = depth;
			break;
		case 6:												// Filter -> a face of the reflection cube
			textures[4] = textures[5] = textures[6] = textures[7] = depth;
			textures[10] = textures[9];
			textures[14] = textures[15] = depth;
			break;
		case 7: textures[15] = depth; break;				// MaterialCapture -> the material buffer
		case 10: textures[4] = pano[panoIndex]; break;		// UNOFFICIAL 2026-10-31 SkyPanorama: t_trace = last frame's panorama (-> the other one)
	}
	for (UINT i = 0; i < ReflTextureCount; i++) if (!textures[i]) return false;

	ReflUniforms uniforms = {};
	memcpy(&uniforms.projection, projection, sizeof(D3DXMATRIX));
	memcpy(&uniforms.view, view, sizeof(D3DXMATRIX));
	memcpy(&uniforms.shadowOrtho, shadowOrtho, sizeof(D3DXMATRIX));
	uniforms.reproject = Constants.Reproject;
	uniforms.reciprocalResolution = *reciprocal;
	// (2026-11-26 mirror puddles; 2026-12-15 zenith sky fix) TESR_FogSkyColor bakes SkyTint * SkyTintHorizon for horizon fog;
	// if a preset sets TintHorizonDay near zero, TESR_FogSkyColor collapses to black even though the overhead zenith sky is only
	// tinted by SkyTint (never SkyTintHorizon). Compute zenith skyColor with SkyTint + saturation alone (matching SKY.pso at up = 1),
	// and guard horizonColor if TESR_FogHorizonColor was crushed near black by a zeroed horizon tint.
	const D3DXVECTOR4* lookSky = Registered("TESR_FogSkyColor");
	const D3DXVECTOR4* lookHorizon = Registered("TESR_FogHorizonColor");
	const D3DXVECTOR4* skyTint = Registered("TESR_SkyTint");
	const D3DXVECTOR4* skyLook = Registered("TESR_SkyLook");
	auto applyZenithSkyLook = [](const D3DXVECTOR4& srgb, const D3DXVECTOR4* tint, const D3DXVECTOR4* look) -> D3DXVECTOR4 {
		if (!tint || !look) return srgb;
		const float sat = look->x;
		if (tint->x == 1.0f && tint->y == 1.0f && tint->z == 1.0f && sat == 1.0f) return srgb;
		auto toLin = [](float c) -> float {
			c = (std::max)(c, 0.0f);
			return (c <= 0.04045f) ? (c / 12.92f) : powf((c + 0.055f) / 1.055f, 2.4f);
		};
		auto toSrgb = [](float c) -> float {
			c = (std::max)(c, 0.0f);
			return (c <= 0.0031308f) ? (c * 12.92f) : (1.055f * powf(c, 1.0f / 2.4f) - 0.055f);
		};
		float r = toLin(srgb.x), g = toLin(srgb.y), b = toLin(srgb.z);
		if (sat != 1.0f) {
			const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
			r = (std::max)(lum + (r - lum) * sat, 0.0f);
			g = (std::max)(lum + (g - lum) * sat, 0.0f);
			b = (std::max)(lum + (b - lum) * sat, 0.0f);
		}
		return D3DXVECTOR4(toSrgb(r * tint->x), toSrgb(g * tint->y), toSrgb(b * tint->z), srgb.w);
	};
	if (TheShaderManager->GameState.isExterior && skyTint && skyLook) {
		uniforms.skyColor = applyZenithSkyLook(*skyColor, skyTint, skyLook);
		D3DXVECTOR4 hCol = lookHorizon ? *lookHorizon : *horizonColor;
		const float hLum = 0.2126f * hCol.x + 0.7152f * hCol.y + 0.0722f * hCol.z;
		const float rawHLum = 0.2126f * horizonColor->x + 0.7152f * horizonColor->y + 0.0722f * horizonColor->z;
		if (hLum < 0.01f && rawHLum > 0.05f) hCol = applyZenithSkyLook(*horizonColor, skyTint, skyLook);
		uniforms.horizonColor = hCol;
	} else if (!TheShaderManager->GameState.isExterior) {
		const TESObjectCELL* cell = Player ? Player->parentCell : nullptr;
		const bool skyIndoors = cell && (cell->flags0 & TESObjectCELL::kFlags0_BehaveLikeExterior);
		if (!skyIndoors) {
			const D3DXVECTOR4& fog = TheShaderManager->ShaderConst.fogColor;
			uniforms.skyColor = fog;
			uniforms.horizonColor = fog;
		} else {
			uniforms.skyColor = lookSky && lookHorizon ? *lookSky : *skyColor;
			uniforms.horizonColor = lookSky && lookHorizon ? *lookHorizon : *horizonColor;
		}
	} else {
		uniforms.skyColor = lookSky && lookHorizon ? *lookSky : *skyColor;
		uniforms.horizonColor = lookSky && lookHorizon ? *lookHorizon : *horizonColor;
	}
	uniforms.waterSettings = *waterSettings;
	uniforms.data = Constants.Data;
	uniforms.data2 = Constants.Data2;
	uniforms.data3 = Constants.Data3;
	uniforms.data4 = Constants.Data4;
	uniforms.layout = Constants.Layout;
	uniforms.cube2 = Constants.Cube2;
	uniforms.grid = Constants.Grid;
	uniforms.grid2 = Constants.Grid2;
	uniforms.grid3 = Constants.Grid3;
	// (2026-11-06) MirrorSmoothOnly: the sign tells the shaders (Reflections.glsl Reflectivity): negative = only surfaces under roughness 0.05
	uniforms.grid3.w = Settings.MirrorSmoothOnly ? -Settings.Mirror : Settings.Mirror;	// UNOFFICIAL 2026-11-05 Mirror: the reflecting surfaces' F0 floor, 0.04 .. 1 (ReflectionsComposite.frag)
	uniforms.material = Constants.Material;
	uniforms.material.w = GlassMask::ThisFrame() ? Settings.GlassReflect * (TheShaderManager->GameState.isExterior ? Settings.ReflectivityExterior : Settings.ReflectivityInterior) : 0.0f;	// UNOFFICIAL 2026-10-29
	uniforms.depthConstants = *depthConstants;
	uniforms.cameraData = *cameraData;
	uniforms.cameraPosition = *cameraPosition;
	uniforms.sky = extSky;
	// UNOFFICIAL 2026-10-31 / 2026-12-01 unified & RT water: z 1 = water pixels reflect via SSR/cube/RT this frame (the composite leaves them to
	// the water shaders), z 2 = planar pass skipped, w their roughness (Reflections.glsl Reflectivity).
	const bool rtWaterNow = (Settings.WaterReflect || Settings.RtWater) && RtWanted();
	const bool waterActive = waterFrame && (rtWaterNow || NonRtWeaponActive());
	const bool skipPlanarNow = Settings.WaterSkipPlanar || (rtWaterNow && Settings.RtWaterSkipPlanar);
	uniforms.sky.z = waterActive ? (skipPlanarNow ? 2.0f : 1.0f) : 0.0f;
	uniforms.sky.w = Settings.RtWaterRoughness;
	uniforms.flags = D3DXVECTOR4(ReflMaterial::CompiledIn() ? 1.0f : 0.0f, Settings.ReflectAdd > 0.0f ? 1.0f : 0.0f,
		Settings.SpecularOcclusion > 0.0f ? 1.0f : 0.0f, materialBound ? 1.0f : 0.0f);
	// UNOFFICIAL 2026-10-30 MaterialBufferRoughness: the material buffer (core/CapturedNormals.h, [Main.Main.Quality] MaterialBuffer) when
	// this build registers it and it is made; looked up once, by name, so a build without it simply leaves this off.
	static IDirect3DBaseTexture9** materialBuffer = nullptr;
	static bool materialLooked = false;
	// 2026-11-12 Puddles & 2026-11-19 WetnessEffects / GBufferV2: look up TESR_MaterialBuffer when needed
	PuddlesShaders* puddlesMask = TheShaderManager->Shaders.Puddles;
	const bool puddleMask = puddlesMask && puddlesMask->ReflectionsWanted() && !CapturedNormals::AlbedoCompiledIn();
	const bool wantMatBuf = Settings.MaterialBufferRoughness || puddleMask || Constants.WetFx.x > 0.5f || CapturedNormals::V2Compiled;
	if (wantMatBuf && !materialLooked) {
		materialLooked = true;
		std::string name = "TESR_MaterialBuffer";
		materialBuffer = TheTextureManager->GetTextureSlotByName(name);
		Logger::Log("UNOFFICIAL Reflections MaterialBufferRoughness: %s", materialBuffer ? "TESR_MaterialBuffer found" : "no TESR_MaterialBuffer in this build: off");
	}
	IDirect3DBaseTexture9* matbuf = (wantMatBuf && materialBuffer && CapturedNormals::MaterialData.x > 0.5f) ? *materialBuffer : nullptr;
	// UNOFFICIAL 2026-11-20 UnifiedReflections: COLOR2 on t_matbuf (the same texture: TESR_MaterialBuffer), COLOR1 and COLOR3 beside it
	const bool gbuffer = GBufferFrame();
	// UNOFFICIAL 2026-10-30 CloudSky: the cloud sky probe (VolumetricClouds RenderSkyProbe), outdoors, while it is fresh.
	VolumetricCloudsEffect* clouds = TheShaderManager->Effects.VolumetricClouds;
	IDirect3DTexture9* cloudSky = Settings.CloudSky && clouds && clouds->Enabled && clouds->SkyProbeReady() && TheShaderManager->GameState.isExterior ?
		clouds->Textures.SkyProbeTexture : nullptr;
	float cloudBrightness = 1.0f;
	{
		auto found = TheShaderManager->FindConstant("TESR_CloudsLayout");
		if (found != TheShaderManager->ConstantsTable.end() && found->second) cloudBrightness = found->second->w;
	}
	// x: bit 1 the roughness the shaders lit with (MaterialBufferRoughness / WetFx / GBufferV2), bit 2 the puddle mask (2026-11-12),
	// bit 4 (2026-11-20) the 1st-person viewmodel was captured into the G-buffer this frame (so weapon pixels hold own material/albedo, not stale background)
	// PbrMetalnessScale is already baked into partMetal inside GBufferV2 by Object.hlsl; pass RtWeaponMetal unscaled here.
	const bool vmCaptured = CapturedNormals::VmCapturedThisFrame(TheFrameRateManager->FrameNumber);
	uniforms.material2 = D3DXVECTOR4((matbuf && (Settings.MaterialBufferRoughness || Constants.WetFx.x > 0.5f || CapturedNormals::V2Compiled) ? 1.0f : 0.0f) +
		(matbuf && puddleMask ? 2.0f : 0.0f) + (vmCaptured ? 4.0f : 0.0f), cloudSky ? 1.0f : 0.0f, cloudBrightness, Settings.RtWeaponMetal);	// w: RtWeaponMetal (unscaled; PBR.MetalnessScale already in GBufferV2)
	// UNOFFICIAL 2026-10-31 SkyPanorama: the passes after it this frame read the panorama on t_cloudSky (y 2); its own pass reads the probe.
	IDirect3DBaseTexture9* skySlot = cloudSky;
	if (panoReady && techniqueIndex != 10) { skySlot = pano[panoIndex]; uniforms.material2.y = 2.0f; }
	// UNOFFICIAL 2026-10-30/2026-11-24 weapon reflections: in a frame either the RT trace or non-RT Vulkan trace handles weapons.
	const bool weaponOn = weaponFrame;
	// UNOFFICIAL 2026-11-09 WeaponMask (core/WeaponMask.h): x 2 = this frame's first-person pass left the weapon's own pixels in TESR_WeaponMask, so the
	// hands and arms do not reflect (Reflections.glsl WeaponAt); 1 = the whole first-person model (WeaponHands on, or no mask this frame)
	IDirect3DTexture9* weaponMask = weaponOn && WeaponMask::Wanted && WeaponMask::ReadyThisFrame() ? WeaponMask::Texture : nullptr;
	uniforms.weapon = D3DXVECTOR4(weaponOn ? (weaponMask ? 2.0f : 1.0f) : 0.0f, WeaponFovScale(), Settings.RtWeapon * (TheShaderManager->GameState.isExterior ? Settings.ReflectivityExterior : Settings.ReflectivityInterior),
		Settings.RtWeaponRoughness);
	// UNOFFICIAL 2026-11-03 RT reflections at RenderScale < 1: in a rect frame the passes drawn here (RayGen, Resolve, the panorama)
	// keep to its top-left part, as the .fx's techniques do with TESR_RenderScale.
	uniforms.renderScale = RenderRect::Active() ? D3DXVECTOR4(RenderRect::ScaleX, RenderRect::ScaleY, 1.0f / RenderRect::ScaleX, 1.0f / RenderRect::ScaleY) :
		D3DXVECTOR4(1.0f, 1.0f, 1.0f, 1.0f);
	// UNOFFICIAL 2026-11-07 (perf-reflfix2, the flashlight team: the beam's spot faded on mirrors and metal) KeepFlashlight: the composite
	// mixes the reflection over a share of the surface's lit colour, the flashlight's highlight on it included, while no ray ever sees the
	// flashlight itself; the composite adds that share of its highlight back (ReflectionsComposite.frag FlashlightHighlight)
	uniforms.flashPos = uniforms.flashDir = uniforms.flashColor = uniforms.flashLook = D3DXVECTOR4(0.0f, 0.0f, 0.0f, 0.0f);
	{	// (2026-11-08 perf-reflfix3: filled whenever the flashlight is on: MirrorLampHighlight keeps its glint; KeepFlashlight = flashLook.z)
		D3DXVECTOR4 fl[3];
		if (FlashlightDeferred::LightParams(fl)) {
			const float gamma = LinearScene::Gamma > 1.0f ? LinearScene::Gamma : 2.2f, e = 2.2f / gamma;	// (to the composite's linear space)
			uniforms.flashPos = fl[0];
			uniforms.flashDir = fl[1];
			uniforms.flashColor = D3DXVECTOR4(powf((std::max)(fl[2].x, 0.0f), e), powf((std::max)(fl[2].y, 0.0f), e), powf((std::max)(fl[2].z, 0.0f), e), fl[2].w);
			uniforms.flashLook = D3DXVECTOR4(TheShaderManager->Effects.Flashlight->Deferred.Falloff, 2.0f, Settings.KeepFlashlight ? 1.0f : 0.0f, 0.0f);	// (y the cap: 2026-11-08 perf-reflfix3 8 -> 2, the glint of the light in a mirror bloomed into an orb; z KeepFlashlight)
		}
	}
	// UNOFFICIAL 2026-11-08 (perf-reflfix3) MirrorLampHighlight (ReflLampHighlight.glsl): the point lamps' highlight on mirror-smooth / chrome
	// pixels the reflection covers, scaled to this (0 = gone, 1 = as before); the sun's glint kept (its direction), the flashlight's too
	{
		const D3DXVECTOR4& sun = TheShaderManager->ShaderConst.SunDir;
		D3DXVECTOR3 toSun(sun.x, sun.y, sun.z);
		if (D3DXVec3Length(&toSun) > 1.0e-4f) D3DXVec3Normalize(&toSun, &toSun);
		const float clearcoat = (TheShaderManager && TheShaderManager->Shaders.PBR) ? TheShaderManager->Shaders.PBR->MetalSettings.Clearcoat : 0.0f;
		const float pearlescence = (TheShaderManager && TheShaderManager->Shaders.PBR) ? TheShaderManager->Shaders.PBR->MetalSettings.Pearlescence : 0.0f;
		uniforms.mirrorLamp = D3DXVECTOR4(rtResolved ? (1.0f - Settings.MirrorLampHighlight) : 0.0f, 12.0f, RtSunAmount() > 0.0f ? 1.0f : 0.0f, clearcoat);
		uniforms.sunDirection = D3DXVECTOR4(toSun.x, toSun.y, toSun.z, pearlescence);
	}
	// 2026-11-08 Puddles: the puddles' field, so the SSR and RT reflections mirror them (zero: off).
	if (PuddlesShaders* puddles = TheShaderManager->Shaders.Puddles) puddles->ReflectionData(uniforms.puddle, uniforms.puddle2);
	// UNOFFICIAL 2026-11-20 deferred wetness step 3 (docs/DESIGN.md "Deferred wetness design"): in a frame DeferredWetness's film covers the whole screen
	// (FilmWhole: its fallback drew after its pass; review: with the fallback off the film holds only the pass's pixels, and the rest would turn
	// dry), the floors' water and its roughness come from the film (Reflections.glsl FilmWetness), not from the rain guess (Data.y) and the puddle
	// field; z: the normals are the normal-mapped ones (FdReflNormals put them in), so the passes widen the roughness by their variance
	// (NormalVarianceRoughness: the grain of a mirror on bumpy ground)
	IDirect3DTexture9* film = DeferredWetness::FilmWhole() ? DeferredWetness::FilmTexture : nullptr;
	// w (2026-11-20, owner's first look): 1 / MaxRainWetness, so open ground in full rain counts as fully wet, as the rain guess did
	uniforms.film = D3DXVECTOR4(film ? 1.0f : 0.0f, TheShaderManager->GameState.isExterior ? Settings.RainWetness : 0.0f,
		normals != SlotTexture("TESR_NormalsBuffer") ? 1.0f : 0.0f, Settings.FilmRainScale);
	uniforms.gbuffer = D3DXVECTOR4(gbuffer ? 1.0f : 0.0f, CapturedNormals::Data.y, CapturedNormals::Data.z, Settings.GlassRoughness);
	// (2026-11-21) film2: x damp ground to the cube, not with DampTrace and not without the cube (CubeMap off, underwater: damp ground would have
	// only the sky then; review); y the film's roughness under standing water, from the running Puddles (TESR_PuddleData.w on, TESR_PuddleLook.x:
	// what the surfaces were drawn with), else Wetness Effects' floor for its own puddles (0.05)
	{
		const PuddlesShaders* pud = TheShaderManager->Shaders.Puddles;
		const float standing = pud && pud->Constants.Data.w > 0.5f ? std::clamp(pud->Constants.Look.x, 0.01f, 0.5f) : 0.05f;
		// z (2026-11-21, slot A/B: the puddles' soft edges went to the cube and lost their mirror) open flat ground's damp roughness now, as
		// Includes/Wetness.hlsl GetWetness's Puddles branch makes it: lerp(1, 0.22, saturate(wetness x MaxRainWetness)); the film's roughness
		// lies between it and the standing water's by the standing share, so the shader can read that share back. 0: not known (no Puddles).
		const WetnessEffectsShaders* wet = TheShaderManager->Shaders.Wetness;
		const float rain = wet ? std::clamp(wet->Constants.Data.x * wet->Constants.Params.x, 0.0f, 1.0f) : 0.0f;
		const float dampRough = pud && pud->Constants.Data.w > 0.5f ? 1.0f + (0.22f - 1.0f) * rain : 0.0f;
		// w (2026-11-26) mirror puddles: [Shaders.Puddles.Main] Mirror while the Puddles run (Reflections.glsl PuddleMirror)
		const float mirror = pud && pud->Constants.Data.w > 0.5f ? pud->Settings.Mirror : 0.0f;
		uniforms.film2 = D3DXVECTOR4(CubeReady() ? 1.0f : 0.0f, standing, dampRough, mirror);	// (2026-11-30: bumpy damp ground always routes to pre-blurred cube when cube is ready; smooth wet asphalt & puddles keep trace)
	}
	{
		const float reflScale = TheShaderManager->GameState.isExterior ? Settings.ReflectivityExterior : Settings.ReflectivityInterior;
		uniforms.refl2 = D3DXVECTOR4(Settings.BumpStrength, Settings.WetWalls, Settings.ProbeStrength * reflScale, Settings.TraceAllSurfaces ? 1.0f : 0.0f);
		const D3DXVECTOR2 dj = !cubePass ? TemporalBackbone::DepthJitter() : D3DXVECTOR2(0.0f, 0.0f);
		const WetnessEffectsShaders* wetClk = TheShaderManager->Shaders.Wetness;
		const float rippleTime = (wetClk && wetClk->Constants.Data.w > 0.0f)
			? wetClk->Constants.Data.w
			: (TheFrameRateManager ? (float)fmod(TheFrameRateManager->Time, 3600.0) : 0.0f);
		uniforms.depthJitter = D3DXVECTOR4(dj.x, dj.y, rippleTime, RainState::Rain());
		const PuddlesShaders* pud = TheShaderManager->Shaders.Puddles;
		const bool wetActive = TheShaderManager->GameState.isExterior && !TheShaderManager->GameState.isUnderwater &&
			pud && pud->Enabled && pud->Settings.Quality > 0 &&
			(film != nullptr || Constants.Data.y > 0.001f || PuddlesActive || Constants.WetFx.x > 0.5f);
		uniforms.puddleTrace = wetActive
			? D3DXVECTOR4(pud->EffectiveTracedReflections(), pud->Settings.TracedBounce, pud->Settings.BounceRadius, pud->Settings.Ripples)
			: D3DXVECTOR4(0.0f, 0.0f, 1400.0f, 0.0f);
	}
	// 2026-11-19 WetnessEffects consolidation + AlbedoBuffer/GBufferV2 F0 parity
	IDirect3DBaseTexture9* albedoTex = CapturedNormals::AlbedoTexture && CapturedNormals::AlbedoData.x > 0.5f ?
		(IDirect3DBaseTexture9*)CapturedNormals::AlbedoTexture : nullptr;
	IDirect3DBaseTexture9* capNormTex = CapturedNormals::V2Compiled && CapturedNormals::Texture && CapturedNormals::Data.x > 0.5f ?
		(IDirect3DBaseTexture9*)CapturedNormals::Texture : nullptr;
	uniforms.wetFx = Constants.WetFx;
	if (film) uniforms.wetFx.x = 0.0f;	// (2026-11-22 upstream 1.1.3 merge) the G-buffer film is the wetness (FilmWetness): not upstream's forward film too
	uniforms.wetFx2 = D3DXVECTOR4(Constants.WetFx2.x, Constants.WetFx2.y, albedoTex ? 1.0f : 0.0f, capNormTex ? 1.0f : 0.0f);
	if (SkyShaders* skySh = TheShaderManager->Shaders.Sky) {
		memcpy(uniforms.skySh, skySh->Constants.IrradianceObjects, sizeof(uniforms.skySh));
	}
	if (const D3DXVECTOR4* p = Registered("TESR_SkyLowColor")) uniforms.skyLowColor = *p; else uniforms.skyLowColor = *horizonColor;
	if (const D3DXVECTOR4* p = Registered("TESR_SunPosition")) uniforms.sunPosition = *p;
	if (const D3DXVECTOR4* p = Registered("TESR_SkyData")) uniforms.skyData = *p; else uniforms.skyData = D3DXVECTOR4(1.0f, 1.0f, 0.0f, 0.0f);
	if (const D3DXVECTOR4* p = Registered("TESR_SunAmount")) uniforms.sunAmount = *p;
	if (const D3DXVECTOR4* p = Registered("TESR_SunDiskColor")) uniforms.sunDiskColor = *p;
	if (const D3DXVECTOR4* p = Registered("TESR_SunsetColor")) uniforms.sunsetColor = *p;
	if (techniqueIndex == 1) {
		const bool cdReady = Cubes.CaptureDepth[0] && Cubes.CaptureDepth[1] && CubeReady();
		uniforms.captureDelta = D3DXVECTOR4(0.0f, 0.0f, 0.0f, cdReady ? 1.0f : 0.0f);
	}
	if (techniqueIndex == 5) {
		const int faceIdx = std::clamp((int)(Constants.Cube.x + 0.5f), 0, 5);
		const bool wcReady = WorldCubeReady();
		const D3DXVECTOR3 wcPos = worldCubeFace[faceIdx].pos;
		uniforms.worldCubeDelta = D3DXVECTOR4(cameraPosition->x - wcPos.x, cameraPosition->y - wcPos.y, cameraPosition->z - wcPos.z, wcReady ? 1.0f : 0.0f);
		const bool cdReady = cubeCaptureFaceValid[faceIdx] && Cubes.CaptureDepth[0] && Cubes.CaptureDepth[1];
		const D3DXVECTOR3 ccPos = cubeCaptureFacePos[faceIdx];
		uniforms.captureDelta = D3DXVECTOR4(cameraPosition->x - ccPos.x, cameraPosition->y - ccPos.y, cameraPosition->z - ccPos.z, cdReady ? 1.0f : 0.0f);
	}
	ID3D9NvrExtBuffer* buffer = extUniforms.Buffer;
	if (!buffer || memcmp(&uniforms, &ReflUploaded, sizeof(uniforms))) {
		buffer = ExtUniforms(extUniforms, &uniforms, sizeof(uniforms));
		if (!buffer) return false;
		ReflUploaded = uniforms;
	}

	NVR_EXT_RESOURCE_BINDING resources[_countof(ReflBindings) + 8] = {};	// (2026-11-07 perf-reflfix: + Rt.Bounce / Composite Albedo + CapNorm)
	for (UINT i = 0; i < ReflTextureCount; i++) {
		resources[i].Slot = i; resources[i].Type = NVR_EXT_BIND_SAMPLED_IMAGE; resources[i].pResource = textures[i];
	}
	resources[16].Slot = 0; resources[16].Type = NVR_EXT_BIND_UNIFORM_BUFFER; resources[16].pResource = buffer;
	resources[17].Slot = 0; resources[17].Type = NVR_EXT_BIND_SAMPLER; resources[17].pResource = linear;
	resources[18].Slot = 1; resources[18].Type = NVR_EXT_BIND_SAMPLER; resources[18].pResource = point;
	resources[19].Slot = 2; resources[19].Type = NVR_EXT_BIND_SAMPLER; resources[19].pResource = mip;
	// UNOFFICIAL 2026-10-29 glass reflections: the glass mask (core/GlassMask.h), or the depth as a placeholder (never read: material.w 0).
	IDirect3DTexture9* glass = GlassMask::ThisFrame();
	resources[20].Slot = 22; resources[20].Type = NVR_EXT_BIND_SAMPLED_IMAGE; resources[20].pResource = glass ? (IUnknown*)glass : (IUnknown*)depth;
	resources[21].Slot = 23; resources[21].Type = NVR_EXT_BIND_SAMPLED_IMAGE; resources[21].pResource = matbuf ? (IUnknown*)matbuf :
		gbuffer ? (IUnknown*)CapturedNormals::MaterialTexture : (IUnknown*)depth;	// UNOFFICIAL 2026-10-30 (2026-11-20: or COLOR2 for UnifiedReflections)
	resources[22].Slot = 24; resources[22].Type = NVR_EXT_BIND_SAMPLED_IMAGE; resources[22].pResource = skySlot ? (IUnknown*)skySlot : (IUnknown*)depth;	// UNOFFICIAL 2026-10-30 (2026-10-31: or the panorama)
	resources[23].Slot = 26; resources[23].Type = NVR_EXT_BIND_SAMPLED_IMAGE; resources[23].pResource = weaponMask ? (IUnknown*)weaponMask : (IUnknown*)depth;	// UNOFFICIAL 2026-11-09 TESR_WeaponMask (or the depth: never read while weapon.x is not 2)
	resources[24].Slot = 27; resources[24].Type = NVR_EXT_BIND_SAMPLED_IMAGE; resources[24].pResource = film ? (IUnknown*)film : (IUnknown*)depth;	// UNOFFICIAL 2026-11-20 the film (or the depth: never read while film.x is 0)
	// UNOFFICIAL 2026-11-20 the smooth normals (TESR_NormalsBuffer) while t_normals holds the bumped ones (Reflections.glsl SmoothViewNormal: the
	// bump's fade, the specular AA; with or without the film)
	IDirect3DBaseTexture9* smoothNormals = SlotTexture("TESR_NormalsBuffer");
	resources[25].Slot = 28; resources[25].Type = NVR_EXT_BIND_SAMPLED_IMAGE; resources[25].pResource = smoothNormals && uniforms.film.z > 0.5f ? (IUnknown*)smoothNormals : (IUnknown*)depth;
	// UNOFFICIAL 2026-11-20 UnifiedReflections: COLOR1 and COLOR3 (or the depth: never read while gbuffer.x is 0). (2026-11-22 upstream 1.1.3 merge)
	// the same two textures are upstream's composite t_albedo (wetFx2.z) and t_capNormals (wetFx2.w), aliased to these bindings in
	// ReflectionsComposite.frag: bound whenever either reader wants them
	resources[26].Slot = 29; resources[26].Type = NVR_EXT_BIND_SAMPLED_IMAGE; resources[26].pResource = gbuffer || albedoTex ? (IUnknown*)CapturedNormals::AlbedoTexture : (IUnknown*)depth;
	resources[27].Slot = 30; resources[27].Type = NVR_EXT_BIND_SAMPLED_IMAGE; resources[27].pResource = gbuffer || capNormTex ? (IUnknown*)CapturedNormals::Texture : (IUnknown*)depth;
	UINT resourceCount = _countof(ReflBindings);
	bool vmCoatComposite = false;
	bool vmCoatVmLive = false;
	if (techniqueIndex == 0) {
		D3DSURFACE_DESC rtDesc = {};
		const bool useVmCoat = RenderedSurface && SUCCEEDED(RenderedSurface->GetDesc(&rtDesc)) && VmCoat::HasAnyData(rtDesc.Width, rtDesc.Height);
		resources[resourceCount].Slot = 32; resources[resourceCount].Type = NVR_EXT_BIND_SAMPLED_IMAGE;
		resources[resourceCount].pResource = useVmCoat ? (IUnknown*)VmCoat::CoatTex : (IUnknown*)depth;
		resourceCount++;
		resources[resourceCount].Slot = 33; resources[resourceCount].Type = NVR_EXT_BIND_SAMPLED_IMAGE;
		resources[resourceCount].pResource = useVmCoat ? (IUnknown*)VmCoat::FlakeTex : (IUnknown*)depth;
		resourceCount++;
		resources[resourceCount].Slot = 34; resources[resourceCount].Type = NVR_EXT_BIND_SAMPLED_IMAGE;
		resources[resourceCount].pResource = (PuddleBounce.ReadyThisFrame && PuddleBounce.BlurTex) ? (IUnknown*)PuddleBounce.BlurTex : (IUnknown*)depth;
		resourceCount++;
		vmCoatComposite = useVmCoat;
		vmCoatVmLive = useVmCoat && VmCoat::HasVmData(rtDesc.Width, rtDesc.Height);
	}
	if (techniqueIndex == 1) {
		resources[resourceCount].Slot = ReflCaptureDepthSlot; resources[resourceCount].Type = NVR_EXT_BIND_SAMPLED_IMAGE;
		resources[resourceCount].pResource = (Cubes.CaptureDepth[0] && Cubes.CaptureDepth[1]) ? (IUnknown*)Cubes.CaptureDepth[captureIndex] : (IUnknown*)Cubes.Capture[captureIndex];
		resourceCount++;
	}
	if (techniqueIndex == 3) {
		resources[resourceCount].Slot = ReflTextureCount + 5; resources[resourceCount].Type = NVR_EXT_BIND_SAMPLED_IMAGE;
		resources[resourceCount].pResource = (!rtResolved && Textures.TraceDistTexture) ? (IUnknown*)Textures.TraceDistTexture : (IUnknown*)depth;
		resourceCount++;
	}
	if (techniqueIndex == 12) {
		resources[resourceCount].Slot = 34; resources[resourceCount].Type = NVR_EXT_BIND_SAMPLED_IMAGE;
		resources[resourceCount].pResource = PuddleBounce.BlurInput ? (IUnknown*)PuddleBounce.BlurInput : (IUnknown*)depth;
		resourceCount++;
	}
	if (techniqueIndex == 5) {
		resources[resourceCount].Slot = ReflWorldCubeSlot; resources[resourceCount].Type = NVR_EXT_BIND_SAMPLED_IMAGE;
		resources[resourceCount].pResource = Cubes.World ? (IUnknown*)Cubes.World : (IUnknown*)Cubes.Capture[captureIndex];
		resourceCount++;
		resources[resourceCount].Slot = ReflCaptureDepthSlot; resources[resourceCount].Type = NVR_EXT_BIND_SAMPLED_IMAGE;
		resources[resourceCount].pResource = (Cubes.CaptureDepth[0] && Cubes.CaptureDepth[1]) ? (IUnknown*)Cubes.CaptureDepth[captureIndex] : (IUnknown*)Cubes.Capture[captureIndex];
		resourceCount++;
	}
	if (rtPass) {
		// UNOFFICIAL 2026-10-28 RT reflections: the RtConstants block (ReflectionsRT.glsl) and the RT images (RayGen: placeholders).
		const ShaderConstants& sc = TheShaderManager->ShaderConst;
		PBRShaders* pbr = TheShaderManager->Shaders.PBR;
		const float G = pbr ? (std::max)(pbr->Constants.Linear.x, 1.0f) : 2.2f;
		const float linLight = pbr ? pbr->Constants.LinearScales.x : 1.0f;
		const float linAmb = pbr ? pbr->Constants.LinearScales.y : 1.0f;
		const float linSky = TheShaderManager->GameState.isExterior ? (pbr ? pbr->Constants.LinearScales.z : 1.0f) : 0.0f;
		ReflRtUniforms rtu = {};
		const int rtView = (Settings.RtDebugView == 0 && Settings.RtRaysOnly) ? 3 : Settings.RtDebugView;
		rtu.rt = D3DXVECTOR4(rtRays ? 1.0f : 0.0f, Settings.RtMaxRoughness, Settings.RtDistance, (float)rtView);
		rtu.rt2 = D3DXVECTOR4(Settings.RtScreenTolerance, Settings.RtEstimate, RtSunAmount(), 0.0f);
		rtu.sunDir = sc.SunDir;
		rtu.sunColor = D3DXVECTOR4(powf((std::max)(sc.sunColor.x, 0.0f), G) * linLight,
			powf((std::max)(sc.sunColor.y, 0.0f), G) * linLight,
			powf((std::max)(sc.sunColor.z, 0.0f), G) * linLight, sc.sunColor.w);
		rtu.rt2.w = (float)RtLampCount;	// UNOFFICIAL 2026-10-29: the lamps at the hits
		rtu.rt3 = D3DXVECTOR4(Settings.RtVndf ? 1.0f : 0.0f, Settings.RtRoughShare, Settings.RtContactSpread, Settings.RtGlowBrightness);
		rtu.rt4 = D3DXVECTOR4(Settings.RtHitAmbientGrid ? 1.0f : 0.0f, Settings.RtRayReuse ? 1.0f : 0.0f, Settings.RtReuseRoughness, Settings.RtShadeOffscreen ? 1.0f : 0.0f);
		memcpy(rtu.lamps, RtLampData, sizeof(RtLampData));
		rtu.rt5 = D3DXVECTOR4(rtDenoiseFrame ? 1.0f : 0.0f, (float)(RtFlashIndex + 1), RtFlashCode, mirrorJitterCode);
		D3DXVECTOR4 cellAmb = sc.sunAmbient;
		if (!TheShaderManager->GameState.isExterior && Player && Player->parentCell && Player->parentCell->IsInterior() && Player->parentCell->lighting) {
			TESObjectCELL* cell = Player->parentCell;
			cellAmb = cell->lighting->ambient.toD3DXVECTOR4();
			if (cell->lightingTemplate && (cell->unk0DC & 1)) {
				TESObjectCELL::LightingData* tmpl = (TESObjectCELL::LightingData*)((char*)cell->lightingTemplate + sizeof(TESForm));
				cellAmb = tmpl->ambient.toD3DXVECTOR4();
			}
		}
		rtu.sunAmbient = D3DXVECTOR4(powf((std::max)(cellAmb.x, 0.0f), G) * linAmb,
			powf((std::max)(cellAmb.y, 0.0f), G) * linAmb,
			powf((std::max)(cellAmb.z, 0.0f), G) * linAmb, linSky);
		ID3D9NvrExtBuffer* rtBuffer = extRtUniforms.Buffer;
		if (!rtBuffer || memcmp(&rtu, &RtUploaded, sizeof(rtu))) {
			rtBuffer = ExtUniforms(extRtUniforms, &rtu, sizeof(rtu));
			if (!rtBuffer) return false;
			RtUploaded = rtu;
		}
		resources[resourceCount].Slot = RtUniformSlot; resources[resourceCount].Type = NVR_EXT_BIND_UNIFORM_BUFFER; resources[resourceCount].pResource = rtBuffer;
		resourceCount++;
		IDirect3DBaseTexture9* rtImages[7] = { Rt.March, Rt.Dir, Rt.Ray, Rt.Hit, Rt.Shade, Rt.MarchHit, Rt.Bounce };	// (2026-11-07 perf-reflfix: + Bounce)
		for (UINT i = 0; i < 7; i++) {
			if (!rtImages[i]) return false;
			resources[resourceCount].Slot = i == 6 ? RtBounceSlot : ReflTextureCount + i; resources[resourceCount].Type = NVR_EXT_BIND_SAMPLED_IMAGE;
			resources[resourceCount].pResource = techniqueIndex == 8 ? depth : rtImages[i];
			resourceCount++;
		}
	}
	ReflPush push = {};
	push.cube = Constants.Cube;
	push.pass = techniqueIndex == 4 ? 1u : (techniqueIndex == 0) ? ((Cubes.EnvSlot ? 1u : 0u) | (!rtResolved ? 2u : 0u) | (vmCoatComposite ? 4u : 0u) | (vmCoatVmLive ? 16u : 0u) | (PuddleBounce.ReadyThisFrame ? 32u : 0u)) : 0u;	// Blur Y; Composite: bit 0 = cube bound, bit 1 = non-RT full-res weapon reflections, bit 2 = VmCoat, bit 3 = matPayload (compute), bit 4 = VmCoat VM drawn, bit 5 = PuddleBounce
	if (techniqueIndex == 2 || techniqueIndex == 4) {
		// UNOFFICIAL 2026-10-29 RT reflections: the hit-distance share (Resolve drew it this frame) and the narrowest radius share;
		// raster SSR binds half-res TraceDist (R16F) with negative push.cube.w signaling contact-hardening scale.
		const bool spread = rtResolved && Rt.Spread && Settings.RtContactSharpness < 1.0f;
		const bool rasterDist = !rtResolved && Textures.TraceDistTexture != nullptr;
		resources[resourceCount].Slot = ReflTextureCount + 5; resources[resourceCount].Type = NVR_EXT_BIND_SAMPLED_IMAGE;
		resources[resourceCount].pResource = spread ? (IUnknown*)Rt.Spread : (rasterDist ? (IUnknown*)Textures.TraceDistTexture : (IUnknown*)depth);
		resourceCount++;
		push.cube.w = spread ? Settings.RtContactSharpness : (rasterDist ? -0.25f : 0.0f);
	}
	if (techniqueIndex == 3) {
		resources[resourceCount].Slot = 34; resources[resourceCount].Type = NVR_EXT_BIND_SAMPLED_IMAGE;
		resources[resourceCount].pResource = (metaValidThisFrame && Textures.MetaTexture) ? (IUnknown*)Textures.MetaTexture : (IUnknown*)depth;
		resourceCount++;
		push.pass = (ObjectMotion::Ready() ? 2u : 0u) | (!rtResolved ? 4u : 0u) | ((metaValidThisFrame && Textures.MetaTexture) ? 8u : 0u) | ((!rtResolved && Textures.TraceDistTexture) ? 16u : 0u);
	}
	if (techniqueIndex == 10) push.pass = cloudSky ? 1 : 0;	// UNOFFICIAL 2026-10-31 SkyPanorama: the cloud probe is bound for the estimate
	if (techniqueIndex == 12) push.pass = PuddleBounce.BlurAxis;	// UNOFFICIAL 2026-12-19 PuddleBounceBlur: 0 = H, 1 = V

	static GpuTimer compositeTimer("  Reflections composite");
	static GpuTimer blurXTimer("  Reflections blur X");
	static GpuTimer temporalTimer("  Reflections temporal");
	static GpuTimer blurYTimer("  Reflections blur Y");
	static GpuTimer captureTimer("  Reflections capture");
	static GpuTimer filterTimer("  Reflections filter");
	static GpuTimer materialTimer("  Reflections material pass");
	static GpuTimer rayGenTimer("  Reflections RT raygen");
	static GpuTimer resolveTimer("  Reflections RT resolve");
	static GpuTimer panoTimer("  Reflections sky pano");
	static GpuTimer puddleTraceTimer("  Puddles traced bounce");
	static GpuTimer puddleBlurTimer("  Puddles bounce blur");
	GpuTimer* subTimers[13] = {
		&compositeTimer, nullptr, &blurXTimer, &temporalTimer, &blurYTimer,
		&captureTimer, &filterTimer, &materialTimer, &rayGenTimer, &resolveTimer, &panoTimer,
		&puddleTraceTimer, &puddleBlurTimer
	};
	GpuTimer* subTimer = subTimers[techniqueIndex];

	// Full-res Puddle SSR reads unmodified full-res scene color at arbitrary hitUVs (cannot alias in-place i_scene in compute);
	// PuddleBounce-only (TracedReflections == 0) and RT Reflections (rtResolved: puddles already ray-traced) run in compute composite.
	const bool puddleSsrActive = !rtResolved && uniforms.puddleTrace.x > 0.001f;
	if (techniqueIndex == 0 && Settings.DebugView == 0 && !puddleSsrActive && !extCompCompositeFailed && uniforms.mirrorLamp.x <= 0.0f && DxvkCompute::PassesOnRect()) {
		FrameChain& chain = TheShaderManager->Chain;
		const bool inChain = chain.Owns(RenderTarget, RenderedSurface);
		IDirect3DSurface9* curSurface = inChain ? TheTextureManager->RenderedSurface : RenderTarget;
		D3DSURFACE_DESC curDesc = {};
		if ((!inChain || !chain.IsDirectFinal(this)) && curSurface && SUCCEEDED(curSurface->GetDesc(&curDesc)) &&
			curDesc.Format == D3DFMT_A16B16G16R16F && curDesc.MultiSampleType == D3DMULTISAMPLE_NONE) {
			if (!extCompCompositeTried) {
				extCompCompositeTried = true;
				NVR_EXT_BINDING_DESC cb[_countof(ReflBindings) + 6];
				memcpy(cb, ReflBindings, sizeof(ReflBindings));
				cb[_countof(ReflBindings) + 0] = { 1, 33, NVR_EXT_BIND_SAMPLED_IMAGE,  32, NVR_EXT_VIEW_2D, FALSE, 0 };
				cb[_countof(ReflBindings) + 1] = { 1, 34, NVR_EXT_BIND_SAMPLED_IMAGE,  33, NVR_EXT_VIEW_2D, FALSE, 0 };
				cb[_countof(ReflBindings) + 2] = { 1, 35, NVR_EXT_BIND_STORAGE_IMAGE,  34, NVR_EXT_VIEW_2D, TRUE,  0 };	// the composite writes i_scene (imageStore)
				cb[_countof(ReflBindings) + 3] = { 1, 36, NVR_EXT_BIND_STORAGE_BUFFER, 35, NVR_EXT_VIEW_2D, FALSE, 0 };	// PbrDfg LUT
				cb[_countof(ReflBindings) + 4] = { 1, 37, NVR_EXT_BIND_SAMPLED_IMAGE,  36, NVR_EXT_VIEW_2D, FALSE, 0 };	// t_matPayload
				cb[_countof(ReflBindings) + 5] = { 1, 38, NVR_EXT_BIND_SAMPLED_IMAGE,  37, NVR_EXT_VIEW_2D, FALSE, 0 };	// t_puddleBounce
				extCompCompositePipe = DxvkCompute::CreatePipeline("ReflectionsCompositeCompute", cb, _countof(cb), sizeof(ReflPush), true);
				if (extCompCompositePipe) {
					extPbrDfgBuf = DxvkCompute::CreateBuffer((UINT)sizeof(kPbrDfgLut), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "Reflections PbrDfg LUT");
					if (!extPbrDfgBuf || FAILED(DxvkCompute::Extension()->UpdateBuffer(extPbrDfgBuf, 0, (UINT)sizeof(kPbrDfgLut), kPbrDfgLut))) {
						DxvkCompute::Drop(extPbrDfgBuf);
						DxvkCompute::Drop(extCompCompositePipe);
					}
				}
				if (!extCompCompositePipe || !extPbrDfgBuf) extCompCompositeFailed = true;
			}
			if (!EnsureExtDummy(Device)) {
				extCompCompositeFailed = true;
			}
			if (!extCompCompositeFailed && extCompCompositePipe && extPbrDfgBuf && extDummySurf) {
				const UINT aw = RenderRect::Active() ? RenderRect::Width(curDesc.Width) : curDesc.Width;
				const UINT ah = RenderRect::Active() ? RenderRect::Height(curDesc.Height) : curDesc.Height;
				NVR_EXT_RESOURCE_BINDING compRes[_countof(ReflBindings) + 9] = {};
				// Copy base bindings + t_vmCoat/t_vmFlake (exclude t_puddleBounce at slot 34 which ReflectionsCompositeCompute uses for i_scene).
				const UINT baseCompRes = resourceCount - 1;
				memcpy(compRes, resources, baseCompRes * sizeof(NVR_EXT_RESOURCE_BINDING));
				compRes[0].pResource = depth; // never alias t_rendered with i_scene
				compRes[baseCompRes].Slot = 34;
				compRes[baseCompRes].Type = NVR_EXT_BIND_STORAGE_IMAGE;
				compRes[baseCompRes].pResource = curSurface;
				compRes[baseCompRes + 1].Slot = 35;
				compRes[baseCompRes + 1].Type = NVR_EXT_BIND_STORAGE_BUFFER;
				compRes[baseCompRes + 1].pResource = extPbrDfgBuf;
				const bool matPayloadLive = CapturedNormals::PayloadDrawn && CapturedNormals::MaterialPayloadTexture != nullptr;
				compRes[baseCompRes + 2].Slot = 36;
				compRes[baseCompRes + 2].Type = NVR_EXT_BIND_SAMPLED_IMAGE;
				compRes[baseCompRes + 2].pResource = matPayloadLive ? (IUnknown*)CapturedNormals::MaterialPayloadTexture : (IUnknown*)depth;
				compRes[baseCompRes + 3].Slot = 37;
				compRes[baseCompRes + 3].Type = NVR_EXT_BIND_SAMPLED_IMAGE;
				compRes[baseCompRes + 3].pResource = (PuddleBounce.ReadyThisFrame && PuddleBounce.BlurTex) ? (IUnknown*)PuddleBounce.BlurTex : (IUnknown*)depth;
				const UINT compResCount = baseCompRes + 4;

				ReflPush compPush = push;
				if (matPayloadLive) compPush.pass |= 8u;
				compPush.cube = D3DXVECTOR4((float)aw, (float)ah, (float)curDesc.Width, (float)curDesc.Height);
				NVR_EXT_DISPATCH_DESC d = {};
				d.pPipeline = extCompCompositePipe;
				d.BindingCount = compResCount;
				d.pBindings = compRes;
				d.pPushData = &compPush;
				d.PushDataSize = sizeof(compPush);
				d.GroupsX = (aw + 7u) / 8u;
				d.GroupsY = (ah + 7u) / 8u;
				d.GroupsZ = 1u;

				MixCheck::SetPass(Name);
				HRESULT hr = S_OK;
				{
					GpuProfileScope subGpu(compositeTimer, Device);
					DxvkCompute::PreLoad(compRes, compResCount);
					Device->SetRenderTarget(0, extDummySurf);
					hr = DxvkCompute::Extension()->Dispatch(&d);
				}
				Device->SetRenderTarget(0, RenderTarget);
				if (SUCCEEDED(hr)) {
					if (!inChain && RenderedSurface && RenderedSurface != RenderTarget) {
						const RECT copyRect = { 0, 0, (LONG)aw, (LONG)ah };
						Device->StretchRect(curSurface, &copyRect, RenderedSurface, &copyRect, D3DTEXF_POINT);
					}
					MixCheck::NoteWrite(curSurface, MixCheck::kVulkan);
					static bool sLoggedComp = false;
					if (!sLoggedComp) {
						sLoggedComp = true;
						Logger::Log("UNOFFICIAL Reflections: composite runs as in-place Vulkan compute.");
					}
					return true;
				}
				extCompCompositeFailed = true;
			}
		}
	}

	auto runPass = [&]() -> bool {
		if (techniqueIndex == 0)
			return ExtFullScreen(Device, RenderTarget, RenderedSurface, SourceBuffer, pass.Pipeline, resources, resourceCount, &push, sizeof(push));
		if (techniqueIndex == 1 && Textures.MetaSurface) {
			const RECT halfRect = { 0, 0, (LONG)RenderRect::Width(RtWidth()), (LONG)RenderRect::Height(RtHeight()) };
			const RECT* viewport = RenderRect::Active() ? &halfRect : nullptr;
			IDirect3DSurface9* traceTargets[3] = { RenderTarget, Textures.MetaSurface, Textures.TraceDistSurface };
			const UINT traceCount = Textures.TraceDistSurface ? 3u : 2u;
			const bool drawn = ExtDrawTo(pass.Pipeline, traceTargets, traceCount, resources, resourceCount, &push, sizeof(push), viewport, ExtUv::TexelCentre);
			if (drawn) metaValidThisFrame = true;
			return drawn;
		}
		const RECT halfRect = { 0, 0, (LONG)RenderRect::Width(RtWidth()), (LONG)RenderRect::Height(RtHeight()) };
		const RECT fullRect = { 0, 0, (LONG)RenderRect::Width(TheRenderManager->width), (LONG)RenderRect::Height(TheRenderManager->height) };
		const RECT* viewport = !RenderRect::Active() ? nullptr :
			(techniqueIndex == 7) ? &fullRect :
			(techniqueIndex == 5 || techniqueIndex == 6 || techniqueIndex == 10) ? nullptr :
			&halfRect;
		const ExtUv uvMode = techniqueIndex == 10 ? ExtUv::ScreenQuad : ExtUv::TexelCentre;
		// (RayGen: its three targets, RtTrace's own; RenderTarget is the first.)
		IDirect3DSurface9* rayGenTargets[4] = { Rt.MarchSurface, Rt.DirSurface, Rt.RaySurface, Rt.MarchHitSurface };
		IDirect3DSurface9* resolveTargets[2] = { RenderTarget, Rt.SpreadSurface };
		IDirect3DSurface9* traceTargets[2] = { RenderTarget, Textures.TraceDistSurface };
		const int captureFace = std::clamp((int)(Constants.Cube.x + 0.5f), 0, 5);
		IDirect3DSurface9* captureDepthTarget = Cubes.CaptureDepthFace[captureIndex ^ 1][captureFace];
		IDirect3DSurface9* captureTargets[2] = { RenderTarget, captureDepthTarget };
		const bool drawn = techniqueIndex == 8 ? ExtDrawTo(pass.Pipeline, rayGenTargets, 4, resources, resourceCount, &push, sizeof(push), viewport, uvMode) :
			techniqueIndex == 9 ? ExtDrawTo(pass.Pipeline, resolveTargets, 2, resources, resourceCount, &push, sizeof(push), viewport, uvMode) :
			(techniqueIndex == 1 && Textures.TraceDistSurface) ?
				ExtDrawTo(pass.Pipeline, traceTargets, 2, resources, resourceCount, &push, sizeof(push), viewport, uvMode) :
			(techniqueIndex == 5 && Cubes.CaptureDepth[0] && Cubes.CaptureDepth[1] && captureDepthTarget) ?
				ExtDrawTo(pass.Pipeline, captureTargets, 2, resources, resourceCount, &push, sizeof(push), viewport, uvMode) :
			ExtDrawTo(pass.Pipeline, &RenderTarget, 1, resources, resourceCount, &push, sizeof(push), viewport, uvMode);
		return drawn;
	};
	if (techniqueIndex == 0) {
		if (subTimer) { GpuProfileScope subGpu(*subTimer, Device); return runPass(); }
		return runPass();
	}
	bool drawn = false;
	if (subTimer) { GpuProfileScope subGpu(*subTimer, Device); drawn = runPass(); }
	else drawn = runPass();
	return drawn;
}

// UNOFFICIAL 2026-11-01 (core/Diagnostics.cpp, the REPORT block: a tester saw "nothing" from RT reflections): what the RT trace did last frame
std::string ReflectionsEffect::RtStatusText() const {
	if (!Enabled) return "Reflections off";
	if (!Settings.RtEnabled) return "Reflections on, RT off ([Shaders.Reflections.RT] Enabled false): the screen-space trace alone";
	const char* why = ExtFailed ? "its Vulkan passes failed (D3D9 fallback, no RT)" : rtTraceFailed ? "an RT pass or image could not be made (logged): the normal trace" :
		!RtPassesWanted() ? "the Vegas Shaders DXVK passes are off (NvrDxvkPasses off, or no Vegas Shaders DXVK fork): the normal trace" :
		!RtCoreClient::Ready() && !Settings.RtSplitTest ? "the RT core is not running (no helper, or it is still starting): the normal trace" : nullptr;
	char t[500];
	sprintf_s(t, "Reflections on, RT on: %s | last frame: %s | frames traced with RT %u, frames the helper traced nothing %u | MaxRoughness %.2f, Distance %.0f, "
		"ScreenTolerance %.2f, Weapon %.2f, Water %s, SplitTest %s, DebugView %d (1 shares, 2 ray hits, 3 RT alone without the screen march, 4 hit flags)",
		why ? why : "running", rtResolved ? "the RT trace was drawn" : "the normal trace was drawn", rtTraceFrames, rtFallbackFrames, Settings.RtMaxRoughness, Settings.RtDistance,
		Settings.RtScreenTolerance, Settings.RtWeapon, Settings.RtWater ? "on" : "off", Settings.RtSplitTest ? "on" : "off", Settings.RtDebugView);
	return t;
}

// --- UNOFFICIAL 2026-11-07 the RT reflection denoiser (core/RtReflDenoise.h, docs/next/RT-REFLECTION-DENOISER.md) ---------------------
// Four NVR DXVK passes on the half-size grid after Resolve: the signal (Resolve's output), RayGen's Ray image (view z, roughness),
// Resolve's hit distance (Spread .y), the normals and ObjectMotion. Its histories live in the denoiser; the result goes into Buffer.
namespace {
	RtReflDenoise::Denoiser RtDenoiser;
	bool RtDenoiserFailed = false;
	UINT RtDenoiserFrames = 0;
}
void ReflectionsEffect::RtDenoiseIdle() { RtDenoiser.Restart(); }	// a frame without it: the next one starts over
bool ReflectionsEffect::RunRtDenoiser(IDirect3DDevice9* Device, IDirect3DTexture9* signal, const D3DXMATRIX* reproject) {
	if (RtDenoiserFailed) return false;
	ID3D9NvrExt* ext = DxvkCompute::Extension();
	IDirect3DBaseTexture9* normals = FdReflNormals(Device, SlotTexture("TESR_NormalsBuffer"));	// (2026-11-15 DeferredReflections)
	ID3D9NvrExtSampler* linear = DxvkCompute::LinearClamp();
	ID3D9NvrExtSampler* point = DxvkCompute::PointClamp();
	if (!ext || !normals || !signal || !Rt.Ray || !Rt.Spread || !Textures.BufferSurface || !linear || !point) return false;
	const UINT w = RtWidth(), h = RtHeight();
	const UINT activeW = RenderRect::Active() ? (RtTraceWidth ? RtTraceWidth : RenderRect::Width(w)) : w;
	const UINT activeH = RenderRect::Active() ? (RtTraceHeight ? RtTraceHeight : RenderRect::Height(h)) : h;
	auto loader = [](const char* name, std::vector<char>& words) { return DxvkCompute::LoadSpirv(name, words); };
	if (!RtDenoiser.Init(Device, ext, w, h, linear, point, loader)) {
		RtDenoiserFailed = true;
		Logger::Log("UNOFFICIAL Reflections: the RT reflection denoiser's images could not be made; Temporal + Blur are used.");
		return false;
	}
	const D3DXMATRIX& view = TheRenderManager->viewMatrix;
	const D3DXMATRIX& proj = TheRenderManager->projMatrix;
	RtReflDenoise::Frame f = {};
	if (reproject) memcpy(f.reproject, reproject, sizeof(f.reproject));	// (D3DX rows read as GLSL columns: clip = M * p, as Reflections.glsl)
	const float fw[3] = { view._13, view._23, view._33 }, rt[3] = { view._11 / proj._11, view._21 / proj._11, view._31 / proj._11 },
		up[3] = { view._12 / proj._22, view._22 / proj._22, view._32 / proj._22 };
	memcpy(f.forward, fw, sizeof(fw)); memcpy(f.right, rt, sizeof(rt)); memcpy(f.up, up, sizeof(up));
	f.farZ = 0.0f;
	// RayGen's pixel: the grid pixel's uv - 0.5 x (one grid texel - one full-size pixel)
	f.fullUvX = -0.5f * (Constants.Layout.x - 1.0f / TheRenderManager->width);
	f.fullUvY = -0.5f * (Constants.Layout.y - 1.0f / TheRenderManager->height);
	f.historyUsable = reproject != nullptr;
	f.activeW = activeW;
	f.activeH = activeH;
	f.curScaleX = RenderRect::Active() ? RenderRect::ScaleX : 1.0f;
	f.curScaleY = RenderRect::Active() ? RenderRect::ScaleY : 1.0f;
	f.lastScaleX = lastDenoiseScaleX;
	f.lastScaleY = lastDenoiseScaleY;
	if (Settings.JitterFix) {
		if (TAAEffect* taa = TheShaderManager->Effects.TAA) {
			const D3DXVECTOR2 j = taa->DepthJitterUV();
			f.jitterX = j.x;
			f.jitterY = j.y;
		}
	}
	f.mirrorJitterCode = mirrorJitterCode;
	f.mirrorJitterRoughness = 0.025f;
	f.weaponFovScale = WeaponFovScale();
	RtReflDenoise::Settings s;
	s.Core = Settings.RtDenoiserCore;
	// (2026-11-07 perf-history) DenoiserHistory / DenoiserMirrorHistory are frames at 60 fps: the same seconds at this frame rate
	const RtHistoryTime::Clock historyClock = RtDenoise::HistoryClock();
	s.MaxSamples = RtHistoryTime::Frames(Settings.RtDenoiserHistory, historyClock);
	s.MirrorHistory = RtHistoryTime::Frames(Settings.RtDenoiserMirrorHistory, historyClock);
	// (2026-11-08 perf-reflfix4) MirrorJitter: mirror pixels are jittered this frame: they keep a history too (MirrorJitterHistory frames,
	// virtual reprojection + anti-lag as glossy pixels); without it they pass through as before
	if (mirrorJitterCode > 0.0f) { s.MirrorRoughness = 0.0f; s.MirrorHistory = RtHistoryTime::Frames(Settings.RtMirrorJitterHistory, historyClock); }
	s.BlurRadius = Settings.RtDenoiserBlur;
	s.AntiLag = Settings.RtDenoiserAntiLag;
	s.ClipWeight = Settings.RtDenoiserClip;
	s.DebugView = Settings.RtDenoiserDebugView;
	IDirect3DBaseTexture9* motion = ObjectMotion::Ready() && ObjectMotion::Data.x > 0.0f && ObjectMotion::Texture ? (IDirect3DBaseTexture9*)ObjectMotion::Texture : nullptr;
	IDirect3DBaseTexture9* vmMotion = ViewModelMotion::Ready() && ViewModelMotion::Texture ? (IDirect3DBaseTexture9*)ViewModelMotion::Texture : nullptr;
	{
		static GpuTimer timer("  Reflections RT denoiser");
		GpuProfileScope gpu(timer, Device);
		if (!RtDenoiser.Run(signal, Rt.Ray, Rt.Spread, normals, motion, f, s, vmMotion)) {
			RtDenoiserFailed = true;
			Logger::Log("UNOFFICIAL Reflections: the RT reflection denoiser's passes could not run (a shader file RtReflDenoise*.spv missing or refused); Temporal + Blur are used.");
			return false;
		}
		const bool rectCopy = Settings.RtFollowRenderScale && (activeW < w || activeH < h);
		const RECT copyRect = { 0, 0, (LONG)activeW, (LONG)activeH };
		Device->StretchRect(RtDenoiser.ResultSurface(), rectCopy ? &copyRect : NULL, Textures.BufferSurface, rectCopy ? &copyRect : NULL, D3DTEXF_NONE);
	}
	if (++RtDenoiserFrames == 1)
		Logger::Log("UNOFFICIAL Reflections: the RT reflection denoiser runs (ours, %ux%u active of %ux%u, history %.0f / %.0f near mirrors, blur %.1f, ObjectMotion %s).",
			activeW, activeH, w, h, s.MaxSamples, s.MirrorHistory, s.BlurRadius, motion ? "yes" : "no");
	return true;
}

bool ReflectionsEffect::EnsureExtDummy(IDirect3DDevice9* Device) {
	if (extDummySurf) return true;
	if (!Device) return false;
	if (FAILED(Device->CreateTexture(1, 1, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &extDummyTex, NULL)) ||
		!extDummyTex || FAILED(extDummyTex->GetSurfaceLevel(0, &extDummySurf)) || !extDummySurf) {
		if (extDummySurf) { extDummySurf->Release(); extDummySurf = nullptr; }
		if (extDummyTex) { extDummyTex->Release(); extDummyTex = nullptr; }
		return false;
	}
	return true;
}

void ReflectionsEffect::OnDeviceLost(bool /*shutdown*/) {
	if (extDummySurf) { extDummySurf->Release(); extDummySurf = nullptr; }
	if (extDummyTex) { extDummyTex->Release(); extDummyTex = nullptr; }
	for (int i = 0; i < 2; i++) {
		if (panoSurface[i]) { panoSurface[i]->Release(); panoSurface[i] = nullptr; }
		if (pano[i]) { pano[i]->Release(); pano[i] = nullptr; }
	}
	panoReady = false;
	panoFrame = 0;
	panoStepFrame = 0;
	panoFailed = false;

	auto dropPair = [](IDirect3DTexture9*& tex, IDirect3DSurface9*& surf) {
		if (surf) { surf->Release(); surf = nullptr; }
		if (tex) { tex->Release(); tex = nullptr; }
	};
	dropPair(Rt.March, Rt.MarchSurface);
	dropPair(Rt.Dir, Rt.DirSurface);
	dropPair(Rt.Ray, Rt.RaySurface);
	dropPair(Rt.Hit, Rt.HitSurface);
	dropPair(Rt.Shade, Rt.ShadeSurface);
	dropPair(Rt.Spread, Rt.SpreadSurface);
	dropPair(Rt.MarchHit, Rt.MarchHitSurface);
	dropPair(Rt.Bounce, Rt.BounceSurface);
	rtTraceFailed = false;
	RtDenoiser.Release();
	RtDenoiserFailed = false;

	dropPair(Textures.TraceDistTexture, Textures.TraceDistSurface);
	dropPair(Textures.MaterialTexture, Textures.MaterialSurface);

	for (int c = 0; c < 2; c++) {
		for (UINT m = 0; m < MaxCubeLevels; m++)
			for (int f = 0; f < 6; f++)
				if (Cubes.CaptureMipFace[c][m][f]) { Cubes.CaptureMipFace[c][m][f]->Release(); Cubes.CaptureMipFace[c][m][f] = nullptr; }
		for (int f = 0; f < 6; f++) {
			Cubes.CaptureFace[c][f] = nullptr;
			if (Cubes.CaptureDepthFace[c][f]) { Cubes.CaptureDepthFace[c][f]->Release(); Cubes.CaptureDepthFace[c][f] = nullptr; }
		}
		if (Cubes.CaptureDepth[c]) { Cubes.CaptureDepth[c]->Release(); Cubes.CaptureDepth[c] = nullptr; }
		if (Cubes.Capture[c]) { Cubes.Capture[c]->Release(); Cubes.Capture[c] = nullptr; }
	}
	for (UINT m = 0; m < MaxCubeLevels; m++)
		for (int f = 0; f < 6; f++)
			if (Cubes.EnvFace[m][f]) { Cubes.EnvFace[m][f]->Release(); Cubes.EnvFace[m][f] = nullptr; }
	if (Cubes.Env) { Cubes.Env->Release(); Cubes.Env = nullptr; }
	for (int f = 0; f < 6; f++) if (Cubes.WorldFace[f]) { Cubes.WorldFace[f]->Release(); Cubes.WorldFace[f] = nullptr; }
	if (Cubes.World) { Cubes.World->Release(); Cubes.World = nullptr; }
	if (Cubes.WorldDepth) { Cubes.WorldDepth->Release(); Cubes.WorldDepth = nullptr; }
	Cubes.CaptureLastSlot = nullptr;
	Cubes.CaptureNewSlot = nullptr;
	Cubes.EnvSlot = nullptr;
	cubeValid = false;
	cubeInitFailed = false;
	cubeFilterPending = false;
	worldCubeMask = 0;
	worldCubeStale = 0x3Fu;

	DxvkCompute::Drop(extBlurXPipe);
	DxvkCompute::Drop(extBlurYPipe);
	DxvkCompute::Drop(extCompCompositePipe);
	DxvkCompute::Drop(extPbrDfgBuf);
	extBlurCompTried = extBlurCompFailed = false;
	extCompCompositeTried = extCompCompositeFailed = false;
	for (auto& p : extPasses) { DxvkCompute::Drop(p.Pipeline); p.Tried = false; }
	for (auto& p : extRtPasses) { DxvkCompute::Drop(p.Pipeline); p.Tried = false; }
	DxvkCompute::Drop(extPanoPass.Pipeline); extPanoPass.Tried = false;
	for (auto& p : extPuddlePasses) { DxvkCompute::Drop(p.Pipeline); p.Tried = false; }
	auto dropPb = [](IDirect3DTexture9*& tex, IDirect3DSurface9*& surf) {
		if (surf) { surf->Release(); surf = nullptr; }
		if (tex) { tex->Release(); tex = nullptr; }
	};
	dropPb(PuddleBounce.RawTex, PuddleBounce.RawSurf);
	dropPb(PuddleBounce.TempTex, PuddleBounce.TempSurf);
	dropPb(PuddleBounce.BlurTex, PuddleBounce.BlurSurf);
	PuddleBounce.Width = PuddleBounce.Height = 0;
	PuddleBounce.ReadyThisFrame = PuddleBounce.Drawing = PuddleBounce.Failed = false;
	PuddleBounce.BlurInput = nullptr;
}
