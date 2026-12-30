#pragma once

#include <cstdarg>
#include <unordered_set>
#include <fstream>
#include <sstream>
#include <mutex>
#include "../../core/DdsTranscode.h"	// UNOFFICIAL 2026-11-18 BC7 / DX10-header _rmaos maps (RmaosDraw)
#include <condition_variable>
#include <deque>
#include <thread>
#include "../../core/FrameWorker.h"	// UNOFFICIAL 2026-11-03 SkyOnWorker
#include "../../core/GpuProfiler.h"
#include "../../core/GpuTimeline.h"
#include "../../core/PixelInspector.h"	// UNOFFICIAL 2026-10-26 (debugging tool)
#include "../../core/Diagnostics.h"	// UNOFFICIAL 2026-11-01 flash detector + report key
#include "../../core/PointShadowForward.h"
#include "../../core/GlassMask.h"	// UNOFFICIAL 2026-10-29 glass reflections (RenderBlendedHook)
#include "../../core/BlendedLayerFix.h"	// UNOFFICIAL 2026-11-23 BlendedLayerFix: draw surface-hugging AO/decal overlays before smoke/particles (RenderBlendedHook)
#include "../../core/WaterMask.h"	// UNOFFICIAL 2026-11-12 PTWaterMask: the game's water pixels for the path tracer (RenderPassStandardHook)
#include "../../core/ShaderWarmUp2.h"
#include "../../core/GrassTiming.h"	// UNOFFICIAL 2026-11-09 grass-cache study (test builds)
#include "../../core/IOWorker2.h"	// UNOFFICIAL 2026-10-20: second loading thread (its once-a-minute log line)
#include "../../core/CpuSplit.h"	// UNOFFICIAL 2026-10-21: game update split (F10 profiling only)
#include "../../core/FrameGen.h"	// UNOFFICIAL 2026-12-26: DLSS 4 Frame Generation / Multi-Frame Gen (PresentHook + mid-frame pacing)
#include "../../core/DeepProbe.h"	// UNOFFICIAL 2026-11-21: Help > Performance probe... (full DLL/script/draw census)
#include "../../core/HookTimer.h"	// Phase 0: zero-cost-when-off main-thread hook sub-timers
#include "../../core/LeanHooks.h"	// UNOFFICIAL 2026-11-30 engine-cpu-2x: the LeanHooks master switch
#include "../../core/ConstantFilter.h"
#include "../../core/BoneMatrixBatch.h"	// UNOFFICIAL 2026-11-24 batched bone-matrix uploads
#include "../../core/ConstantMapSort.h"	// UNOFFICIAL 2026-11-24 refcount-free constant-map partition
#include "../../core/HiddenObjectCulling.h"
#include "../../core/LampScissor.h"
#include "../../core/PassSums.h"
#include "../../core/LampsInOnePass.h"
#include "../../core/OnePassDepth.h"	// UNOFFICIAL 2026-10-26 LampsDepthFirst: the one many-lamp passes drawn depth first
#include "../../core/ClothWind.h"
#include "../../core/PlantWind.h"	// UNOFFICIAL 2026-10-20 plant wind ([Shaders.Plants.Wind])
#include "../../core/EffectSelfTest.h"
#include "../../core/MaterialRules.h"
#include "../../core/EyeMesh.h"	// UNOFFICIAL 2026-12-09: eyes without the eye flag (Character Kit Remake)
#include "../../core/MaterialResolver.h"
#include "../../core/MaterialEditor.h"
#include "../../core/PbrPop.h"	// UNOFFICIAL 2026-10-18 PBR pop-in: SpecularFade, SpecularLODPasses (+ test diagnostic)
#include "../../core/CasterView.h"	// UNOFFICIAL 2026-10-28, diagnostic: which objects cast into the sun cascade that covers them
#include "../../core/LinearScene.h"	// UNOFFICIAL 2026-10-28 LinearScene: the world's main list kept in linear light
#define MIXCHECK_IMPLEMENTATION	// UNOFFICIAL 2026-10-30 NvrDxvkMixCheck: the check's bodies are compiled here, once
#include "../../core/MixCheck.h"
#include "../../core/CapturedNormals.h"	// UNOFFICIAL 2026-10-28 CapturedNormals: the main list's surfaces write their smooth normals
#include "../../core/MaterialPayload.h"
#include "../../core/VmCoat.h"
#include "../../core/GBufferCensus.h"	// UNOFFICIAL 2026-11-14 GBufferCensus (test only): every draw of one frame by place, shader, blend and G-buffer write
#include "../../core/PassSort.h"	// UNOFFICIAL 2026-11-14 PassSort (test only): pass 0xFC sorted by mesh before the main list (FD-BATCH-DESIGN.md iv)
#include "../../core/MergeCopies.h"	// UNOFFICIAL 2026-11-14 MergeCopies (test only): pass 0xFC copies as one instanced draw (FD-MERGE-RESULTS.md)
#include "../../core/GpuDrivenWorld.h"	// UNOFFICIAL 2026-12-03 GpuDrivenWorld: hybrid Vulkan bindless + vkCmdDrawIndexedIndirectCount static world renderer
#include "../../core/GpuWorldEligibility.h"
#include "../../core/AssetBank.h"	// UNOFFICIAL 2026-12-06 1.10-assetbank: 64-bit Vulkan asset & memory server client
#include "../../core/OuterRingLod.h"	// UNOFFICIAL 2026-12-06 1.10-assetbank: static outer-ring LOD manager
#include "../../core/TextureOffload.h"	// UNOFFICIAL 2026-12-06 1.10-assetbank: opt-in 4K static world texture proxy offload
#include "../../core/DeferredLamps.h"	// UNOFFICIAL 2026-10-31 DeferredLamps: the lamps of the deferred pixels in one pass
#include "../../core/DeferredRenderer.h"	// UNOFFICIAL 2026-11-14 full deferred renderer phase 2 ([Main.Main.Quality] DeferredRenderer)
#include "../../core/DeferredSkin.h"	// UNOFFICIAL 2026-11-15 phase 4 skin (DeferredSkinBlur's fill after the light passes)
#include "../../core/DeferredFirstPerson.h"	// UNOFFICIAL 2026-11-15 the first-person view model through the deferred renderer (+ GearWeather)
#include "../../core/WorldSurface.h"	// UNOFFICIAL 2026-11-24 world-space detail & weathering over deferred world surfaces
#include "../../core/BloodFluid.h"	// UNOFFICIAL 2026-11-28 FP32 Vulkan compute viscous blood fluid sim + deferred G-buffer injection
#include "../../core/HudRainWorld.h"	// UNOFFICIAL 2026-12-08 deferred world-object raindrops (AllObjects) via Vulkan compute
#include "../../core/DeferredTransparents.h"	// UNOFFICIAL 2026-11-15 forward+ for the blended list ([Main.Main.Quality] DeferredTransparents)
#include "../../core/DeferredDepth.h"	// UNOFFICIAL 2026-11-14 DeferredDepth: the world depth for the deferred passes
#include "../../core/Occlusion.h"	// UNOFFICIAL 2026-11-29 Occlusion: the occluder grid after the depth copy
#include "../../core/ScreenSpaceShadows.h"	// UNOFFICIAL 2026-11-26 Screen-Space Shadows (Bottled Shaders port): the march at the deferred span's end
#include "../../core/LampScreenShadows.h"	// UNOFFICIAL 2026-11-27 the lamps' screen-space shadows (their march at the deferred span's end)
#include "../../core/DeferredSun.h"	// UNOFFICIAL 2026-11-14 DeferredSun: the lighting-free records' sun in one pass
#include "../../core/DeferredDistant.h"	// UNOFFICIAL 2026-11-14 DeferredDistant: the far world (geometry group 0) drawn in the G-buffer span
#include "../../core/FlashlightDeferred.h"	// UNOFFICIAL 2026-11-04 the flashlight as a real spot light on the G-buffer
#include "../../core/FlashlightLamp.h"	// UNOFFICIAL 2026-11-04 and as a real game lamp for what the G-buffer does not hold
#include "../../core/GameShaderPairs.h"	// UNOFFICIAL 2026-11-13 GameShaderPairCheck / GameShaderPairRepair: a pixel shader drawn with a vertex shader that does not feed it
#include "../../core/EnvLightFade.h"	// UNOFFICIAL 2026-11-04 the env-map light fade per pixel
#include "../../core/ObjectMotion.h"	// UNOFFICIAL 2026-10-29 ObjectMotion: what moved, noted as the main list draws it
#include "../../core/ViewModelMotion.h"	// UNOFFICIAL 2026-11-21 ViewModelMotion: 1st-person sub-pixel jitter & UV motion vectors
#include "../../core/FoldHighlights.h"	// UNOFFICIAL 2026-10-21 FoldHighlights: several-pass objects draw their highlights with their lamps' light
#include "../../core/FoldFog.h"	// UNOFFICIAL 2026-10-27 FoldFog: env-mapped objects fog in their lit pass, no fog pass
#include "../../core/NewGrass.h"	// UNOFFICIAL 2026-10-18 NewGrass: blade geometry in place of the early grass card draws (GrassFirst)
#include "../../core/GrassShadows.h"	// UNOFFICIAL 2026-10-27 grass sun shadows: the early grass drawn again into the near sun shadow map (GrassFirst)
#include "../../core/DisplaceShadows.h"	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x perframe): LeanImGuiHooksQuiet reads Capturing
#include "../../core/RtCore.h"	// UNOFFICIAL 2026-10-30 RT grass: each grass pass's tufts into the ray tracing scene (GrassFirst::NoteRtGrass)
#include "../../core/RtPathTrace.h"	// UNOFFICIAL 2026-11-10 PT early kick (SubmitBeforeWorld)
#include "../../effects/Grass/GpuGrass.h"	// UNOFFICIAL 2026-10-27 GPU grass (NVR DXVK 1.7-grass): strands placed and culled on the GPU from the early grass draws
#include "../../core/HdrOutput.h"	// UNOFFICIAL 2026-10-26 HDR output (needs NVR DXVK 1.5-hdr)
void HdrOutputNoteDesktop() { HdrOutput::NoteDesktop(); }	// UNOFFICIAL 2026-10-29: from NVSEPlugin_Load (see HdrOutput.h)
#include "../../core/ReflMaterial.h"	// UNOFFICIAL 2026-10-20 MaterialAware reflections
#include "../../core/RtHairTint.h"	// UNOFFICIAL 2026-11-07 perf-mirrorfix: the hair's tint for the RT scene
#include "../../core/AlphaHash.h"	// UNOFFICIAL 2026-11-03 SmoothCutouts
#include "../../core/NpcCharacterMaps.h"	// UNOFFICIAL 2026-11-08 CharacterShadowMapNpcs: an NPC's draws get its own character map
#include "../../core/CharacterObjectReach.h"	// UNOFFICIAL 2026-10-23 CharacterObjectReach: head/face/headgear object draws flagged (c204)
#include "../../core/DustDraw.h"	// 2026-11-04 dust on top surfaces: static world draws flagged (b14)
#include "../../core/DxvkCompute.h"	// UNOFFICIAL 2026-10-26: DXVK PROFILE lines (F10 profiling on NVR DXVK 1.5)
#include "../../core/DxvkLoader.h"
#include "../../core/ShadowAtlas.h"	// UNOFFICIAL 2026-10-30 ShadowAtlas (WorldStartConvert)
#include "../../core/LandLamps.h"	// UNOFFICIAL 2026-10-30 LandAllLamps: the land lit by all of its own lamps (plan C)
#include "../../core/ReactiveMask.h"	// UNOFFICIAL 2026-10-30 ReactiveMask: FSR's reactive mask from the world's alpha draws
#include "../../core/SkyCoverage.h"	// UNOFFICIAL 2026-11-04 SkyCoverage: the game's MSAA, exact sky shares
#include "../../core/WeaponMask.h"	// UNOFFICIAL 2026-11-09 WeaponMask: the weapon's own pixels of the first-person model (RT weapon reflections, not the hands)
#include "../../core/ScopeOverlay.h"	// UNOFFICIAL 2026-11-12 [Main.Main.Scope] KeepOverlayBlack / FullFrame: the game's own rifle scope overlay
#include <intrin.h>	// _ReturnAddress (ScopeScene below)
#include "../../core/ScopeCamera.h"	// UNOFFICIAL 2026-11-12 [Main.Main.Scope] Detect / OwnCamera / ...: the picture-in-picture scope's scene (ScopeScene below)
#include "../../core/ScopeFog.h"	// UNOFFICIAL 2026-11-12 [Main.Main.Scope] PostEffects 1: distance fog on that picture
#include "../../core/ForwardCloudShadows.h"	// UNOFFICIAL 2026-11-04 ForwardCloudShadows: the clouds' shadow in the surface shaders
#include "../../core/LateInteriors.h"	// UNOFFICIAL 2026-11-16 fast-restart: the Interior lamp-shadow records made after the start
#include "../../core/GunFX.h"

namespace RmaosDraw { static void Upload(); }	// UNOFFICIAL _rmaos maps (below)

// Everything from the start of the game's render call up to the world scene: NVR shadow maps,
// the game's own pre-scene work (water reflection/refraction/depth maps and anything else).
static GpuTimer PreSceneTimer("Pre-scene (to world scene)");
static bool PreSceneTimerActive = false;
static bool PreSceneLabelOpen = false;	// UNOFFICIAL 2026-10-26 GpuDebugLabels: the pre-scene group (GpuDebug.h)
static bool PreSceneMarker = false;	// UNOFFICIAL, test only: the frame recorder's marker for this manual timer
static void EndPreSceneTimer() {
	if (PreSceneMarker) { PreSceneMarker = false; if (GpuTimer::MarkerHook) GpuTimer::MarkerHook(PreSceneTimer.GetName(), false); }
	if (PreSceneLabelOpen) { PreSceneLabelOpen = false; GpuDebug::End(); }
	if (!PreSceneTimerActive) return;
	PreSceneTimer.End();
	PreSceneTimerActive = false;
}

// UNOFFICIAL 2026-11-21: per-draw 3D menu isolation around TESMain::DrawWorldMenu3D (0x008703BC -> 0x00872940).
static UInt32 gMenu3DTarget = 0;
static UInt32 gMenu3DReturn = 0;
static volatile LONG gMenu3DDepth = 0;
// UNOFFICIAL 2026-11-22: guard around ProcessImageSpaceShaders so Tonemapping (IS*) never gets treated as a 3D menu draw.
static volatile LONG gInImageSpaceDepth = 0;
struct ImageSpaceScope {
	ImageSpaceScope() { InterlockedIncrement(&gInImageSpaceDepth); }
	~ImageSpaceScope() { InterlockedDecrement(&gInImageSpaceDepth); }
};

static __declspec(naked) void DrawWorldMenu3DCallHook() {
	__asm {
		pop     dword ptr [gMenu3DReturn]
		inc     dword ptr [gMenu3DDepth]
		call    dword ptr [gMenu3DTarget]
		dec     dword ptr [gMenu3DDepth]
		jmp     dword ptr [gMenu3DReturn]
	}
}

void InstallMenu3DGuardHook() {
	constexpr UInt32 site = 0x008703BC;
	constexpr UInt32 expected = 0x00872940;
	const UInt8* code = (const UInt8*)site;
	if (code[0] != 0xE8) {
		Logger::Log("UNOFFICIAL Menu3DGuard: %08X is not a call instruction (byte %02X); fallback active", site, code[0]);
		return;
	}
	const UInt32 target = site + 5 + *(const SInt32*)(site + 1);
	if (target != expected) {
		if (CpuSplit::InExe(target)) {
			Logger::Log("UNOFFICIAL Menu3DGuard: %08X calls %08X inside the game (expected %08X); fallback active", site, target, expected);
			return;
		}
		MEMORY_BASIC_INFORMATION mbi = {};
		const DWORD exec = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
		if (!VirtualQuery((LPCVOID)target, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT || !(mbi.Protect & exec)) {
			Logger::Log("UNOFFICIAL Menu3DGuard: %08X target %08X is not executable; fallback active", site, target);
			return;
		}
		char mod[MAX_PATH];
		CpuSplit::ModuleName(target, mod, sizeof(mod));
		Logger::Log("UNOFFICIAL Menu3DGuard: chaining %08X via %s (%08X)", site, mod, target);
	}
	gMenu3DTarget = target;
	ReplaceCall(site, (SIZE_T)&DrawWorldMenu3DCallHook);
	FlushInstructionCache(GetCurrentProcess(), (LPCVOID)site, 5);
	Menu3DGuardInstalled = true;
	Logger::Log("UNOFFICIAL Menu3DGuard: hooked TESMain::DrawWorldMenu3D (%08X -> %08X)", site, target);
}

// UNOFFICIAL 2026-11-22/24: track vanilla DrawWorld_DoDepth (0x00870FBD -> 0x00875E40) / Add1stPersonToDepthBuffer (0x00870ED0)
// calls so any screen-shaped DoF depth buffer written inside a RenderScale sub-rect gets rescaled before ProcessImageSpaceShaders.
static volatile LONG gInDoFDepthDepth = 0;

bool IsInVanillaDoFDepthPass() {
	return gInDoFDepthDepth > 0;
}

#define DEFINE_DOF_DEPTH_STUB(N) \
	static UInt32 gDoFDepthTarget##N = 0; \
	static UInt32 gDoFDepthReturn##N = 0; \
	static __declspec(naked) void DoFDepthCallHook##N() { \
		__asm { pop dword ptr [gDoFDepthReturn##N] } \
		__asm { inc dword ptr [gInDoFDepthDepth] } \
		__asm { call dword ptr [gDoFDepthTarget##N] } \
		__asm { dec dword ptr [gInDoFDepthDepth] } \
		__asm { jmp dword ptr [gDoFDepthReturn##N] } \
	}

DEFINE_DOF_DEPTH_STUB(0)
DEFINE_DOF_DEPTH_STUB(1)
#undef DEFINE_DOF_DEPTH_STUB

// UNOFFICIAL 2026-12-08: isolate FOVATSEffectManager::DrawTargetToTexture (0x008741AF -> 0x00800F30) from World G-buffer / Deferred spans.
static UInt32 gVatsTargetTarget = 0;
static UInt32 gVatsTargetReturn = 0;
static volatile LONG gInVatsTargetDraw = 0;
static bool gVatsSavedSkinWorld = false;
static bool gVatsSavedReflWriting = false;
static void __cdecl VatsTargetEnter();
static void __cdecl VatsTargetLeave();

static __declspec(naked) void VatsTargetDrawCallHook() {
	__asm {
		pop     dword ptr [gVatsTargetReturn]
		pushfd
		push    eax
		push    ecx
		push    edx
		call    VatsTargetEnter
		pop     edx
		pop     ecx
		pop     eax
		popfd
		call    dword ptr [gVatsTargetTarget]
		pushfd
		push    eax
		push    ecx
		push    edx
		call    VatsTargetLeave
		pop     edx
		pop     ecx
		pop     eax
		popfd
		jmp     dword ptr [gVatsTargetReturn]
	}
}

void InstallVatsTargetGuardHook() {
	constexpr UInt32 site = 0x008741AF;
	constexpr UInt32 expected = 0x00800F30;
	const UInt8* code = (const UInt8*)site;
	if (code[0] != 0xE8) {
		Logger::Log("UNOFFICIAL VatsTargetGuard: %08X is not a call instruction (byte %02X); skipped", site, code[0]);
		return;
	}
	const UInt32 target = site + 5 + *(const SInt32*)(site + 1);
	if (target != expected) {
		if (CpuSplit::InExe(target)) {
			Logger::Log("UNOFFICIAL VatsTargetGuard: %08X calls %08X inside the game (expected %08X); skipped", site, target, expected);
			return;
		}
		MEMORY_BASIC_INFORMATION mbi = {};
		const DWORD exec = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
		if (!VirtualQuery((LPCVOID)target, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT || !(mbi.Protect & exec)) {
			Logger::Log("UNOFFICIAL VatsTargetGuard: %08X target %08X is not executable; skipped", site, target);
			return;
		}
		char mod[MAX_PATH];
		CpuSplit::ModuleName(target, mod, sizeof(mod));
		Logger::Log("UNOFFICIAL VatsTargetGuard: chaining %08X via %s (%08X)", site, mod, target);
	}
	gVatsTargetTarget = target;
	ReplaceCall(site, (SIZE_T)&VatsTargetDrawCallHook);
	FlushInstructionCache(GetCurrentProcess(), (LPCVOID)site, 5);
	Logger::Log("UNOFFICIAL VatsTargetGuard: hooked DrawScene/FOVATSEffectManager::DrawTargetToTexture (%08X -> %08X)", site, target);
}

void InstallDoFDepthGuardHooks() {
	struct SiteDesc { UInt32 site; UInt32 expected; UInt32* targetSlot; UInt32 stub; const char* label; };
	const SiteDesc kSites[2] = {
		{ 0x00870FBD, 0x00875E40, &gDoFDepthTarget0, (UInt32)&DoFDepthCallHook0, "DrawWorldStandard/DrawWorld_DoDepth" },
		{ 0x00870ED0, 0x008746D0, &gDoFDepthTarget1, (UInt32)&DoFDepthCallHook1, "DrawWorld/Add1stPersonToDepthBuffer" },
	};
	unsigned hooked = 0;
	for (int i = 0; i < 2; ++i) {
		const SiteDesc& s = kSites[i];
		const UInt8* code = (const UInt8*)s.site;
		if (code[0] != 0xE8) {
			Logger::Log("UNOFFICIAL DoFDepthGuard: %08X (%s) is not a call instruction (byte %02X); skipped", s.site, s.label, code[0]);
			continue;
		}
		const UInt32 target = s.site + 5 + *(const SInt32*)(s.site + 1);
		if (target != s.expected) {
			if (CpuSplit::InExe(target)) {
				Logger::Log("UNOFFICIAL DoFDepthGuard: %08X (%s) calls %08X inside the game (expected %08X); skipped", s.site, s.label, target, s.expected);
				continue;
			}
			MEMORY_BASIC_INFORMATION mbi = {};
			const DWORD exec = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
			if (!VirtualQuery((LPCVOID)target, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT || !(mbi.Protect & exec)) {
				Logger::Log("UNOFFICIAL DoFDepthGuard: %08X (%s) target %08X is not executable; skipped", s.site, s.label, target);
				continue;
			}
			char mod[MAX_PATH];
			CpuSplit::ModuleName(target, mod, sizeof(mod));
			Logger::Log("UNOFFICIAL DoFDepthGuard: chaining %08X (%s) via %s (%08X)", s.site, s.label, mod, target);
		}
		*s.targetSlot = target;
		ReplaceCall(s.site, s.stub);
		FlushInstructionCache(GetCurrentProcess(), (LPCVOID)s.site, 5);
		hooked++;
	}
	Logger::Log("UNOFFICIAL DoFDepthGuard: hooked %u of 2 vanilla DoF depth call sites", hooked);
}

// ---- F10: the game's own draws split by shader family; first shader uses; shader-bind cost ----
// The world scene, the water reflection map and the first-person model are drawn by the game's render
// loop, most families with NVR's replacement pixel shaders. SetShadersHook sees every geometry pass being
// set up. While F10 profiling is on it puts a GPU timestamp wherever the shader family changes inside one
// of those three passes, and the GpuTimeline adds up the GPU time per family ("GPU SPLIT" lines). It also
// counts binds per frame ("SHADER BINDS" lines) and remembers which D3D pixel shaders have already drawn in
// which pass, so a FRAME SPIKE line can name a shader used for the first time in that frame and the
// longest stall between two binds (the draws of a pass happen between its bind and the next one, so a
// driver compiling a shader at its first draw shows up there).
namespace ShaderSplit {
	// UNOFFICIAL 2026-11-12 ExtraCamera ([Main.Main.Scope] Detect, core/ScopeCamera.h): the world drawn once more by another camera, by a
	// plugin, outside the game's own passes (B42 Optics' picture-in-picture scope; ScopeScene below opens and closes it). Its value is
	// past Outside on purpose: every table sized by ContextCount and every `== World / Reflections / FirstPerson` test goes on treating
	// it as "other", exactly as before; OnBind counts it as Outside; the rules for draws outside the passes ask NotAPass().
	enum Context : unsigned char { World, Reflections, FirstPerson, ContextCount, Outside = ContextCount, ExtraCamera };
	static const char* const ContextNames[ContextCount + 1] = { "world scene", "reflections", "first person", "other" };
	static const unsigned MaxLabels = 42; // label 0: from the start of the pass to its first shader bind
	static_assert(ContextCount * MaxLabels * 2 <= GpuTimeline::KeyCount, "split keys do not fit the timeline");

	static char LabelNames[MaxLabels][16] = { "(pass setup)" };
	static unsigned LabelCount = 1;
	static std::unordered_map<const void*, unsigned char> LabelOfShader;
	static GpuTimeline Timeline("World scene split");

	static unsigned char CurrentContext = Outside;
	static unsigned char CurrentKey = GpuTimeline::NoKey;
	// Outside the world / reflection / first-person passes (an extra camera's scene included).
	static bool NotAPass() { return CurrentContext >= Outside; }
	// The world's pass, or an extra camera's scene of the world while the lamp-shadow lookups are right in it ([Main.Main.Scope]
	// OwnCamera; not outdoors while the traced lamp shadows are the only ones: their result is the main view's screen).
	static bool WorldOrScope() { return CurrentContext == World || (CurrentContext == ExtraCamera && ScopeCamera::Shadows && !PointShadowForward::ExteriorActive); }
	static unsigned char SavedContext[8], SavedKey[8];
	static unsigned Depth = 0;

	// First use of a D3D pixel shader in a pass. Tracked all session, F10 or not, so "first" means first.
	static std::unordered_set<UInt64> Seen;
	static const void* LastHandle = nullptr;
	static unsigned char LastHandleContext = Outside;
	static unsigned FirstUsesSession = 0;

	struct Counters {
		unsigned Binds[ContextCount + 1];			// SetShaders calls (one per geometry pass)
		unsigned PixelChanges[ContextCount + 1];	// ... that changed the pixel shader
		unsigned NvrUploads[ContextCount + 1];		// ... to an NVR shader, so ShaderRecord::SetCT ran
		unsigned FamilyChanges[ContextCount + 1];	// timeline marks
		unsigned FirstUses;
		double HookMs;								// CPU time inside SetShadersHook
	};
	static Counters Frame = {}, Window = {};
	static unsigned WindowFrames = 0;
	static double WindowMaxHookMs = 0.0;
	static bool FrameProfiled = false;
	static bool ExactMode = false;
	static std::unordered_map<UInt64, unsigned char> ExactKeyMap;
	static unsigned ExactKeyCount = 0;
	static char ExactNames[252][40] = {};
	static unsigned char ExactContexts[252] = {};
	static bool ExactNvr[252] = {};

	// This frame's first uses and its longest gap between two binds, for FRAME SPIKE lines.
	struct BindInfo { const char* Shader; unsigned char Context; bool Nvr; bool FirstUse; };
	static BindInfo FirstUseBinds[4];
	static BindInfo LastBind = {}, MaxGapBind = {};
	static double LastBindEnd = 0.0, MaxGapMs = 0.0, LastBindDurationMs = 0.0;

	static unsigned char KeyOf(unsigned context, unsigned label, bool nvr) { return (unsigned char)((context * MaxLabels + label) * 2 + (nvr ? 1 : 0)); }

	// UNOFFICIAL 2026-10-17, test only: the same family changes as marks in a recorded frame (FrameRecorder.h), named like the
	// GPU SPLIT lines ("world scene/GRASS/vanilla"), tracked on their own so they do not depend on the timeline having a slot.
	static unsigned char RecKey = GpuTimeline::NoKey;
	static unsigned char RecSaved[8];
	static void RecMark(unsigned char key) {
#if NVR_TEST_TOOLS
		if (key == RecKey) return;
		RecKey = key;
		if (!FrameRecorder::Active()) return;
		char name[64];
		if (key == GpuTimeline::NoKey) strcpy_s(name, "(none)");
		else sprintf_s(name, "%s/%s/%s", ContextNames[(key / 2) / MaxLabels], LabelNames[(key / 2) % MaxLabels], (key & 1) ? "NVR" : "vanilla");
		FrameRecorder::Mark(FrameFormat::kMarkSplit, name);
#else
		(void)key;
#endif
	}

	static void Append(char* buffer, size_t size, size_t& used, const char* format, ...);

	// The lit-object pixel shaders (ObjectTemplate.hlsl, src/effects/PBR.h) split by variant group (P47, roadmap 3J):
	// 2000-2028 sun + up to 3 lights, 2029-2036 up to 6 lights in one pass, 2037-2044 the additive light passes that
	// redraw an object for more lights, 2045-2046 diffuse point lights, 2047-2056 the specular passes.
	static const char* SlsGroup(const char* name) {
		const int number = atoi(name + 3);
		if (number >= 2000 && number <= 2028) return "SLS 1-3 lights";
		if (number >= 2029 && number <= 2036) return "SLS 4+ lights";
		if (number >= 2037 && number <= 2044) return "SLS light pass";
		if (number >= 2045 && number <= 2046) return "SLS diffuse pt";
		if (number >= 2047 && number <= 2056) return "SLS specular";
		return "SLS other";
	}

	// Lights in use by the 4+ light shaders (roadmap 3J). They compute every light slot and multiply the unused ones
	// by 0; how many slots a draw really uses decides whether skipping them pays (tests/game_shaders.cpp: -11 to -29%
	// of their cost with 2 lights, +2 to +4% with all slots used). The game sets the count (EmittanceColor.a = c2.w,
	// or PSLightColor[0].a = c3.w in the OPT variants) after binding the shader, so it is read back from the device at
	// the next bind in the same pass, when that draw is done. Only while F10 runs.
	struct MultiLightShader { int Number; unsigned Slots; bool Opt; };
	static const MultiLightShader MultiLights[] = { { 2029, 6, false }, { 2030, 6, false }, { 2031, 4, false }, { 2032, 4, true },
		{ 2033, 4, false }, { 2034, 3, false }, { 2035, 3, true }, { 2036, 3, false } };
	static const unsigned MultiLightCount = sizeof(MultiLights) / sizeof(MultiLights[0]);
	static unsigned LightsInUse[MultiLightCount][8] = {};	// [shader][lights in use; 7 = 7 or more]
	static unsigned LightsReadFailures = 0;
	static int PendingMultiLight = -1;
	static unsigned char PendingMultiLightContext = Outside;

	static int MultiLightIndex(const char* name) {
		if (!name || strncmp(name, "SLS", 3)) return -1;
		const int number = atoi(name + 3);
		for (unsigned i = 0; i < MultiLightCount; ++i) if (MultiLights[i].Number == number) return (int)i;
		return -1;
	}

	// UNOFFICIAL 2026-10-16 (night cost study): lamps in use by the land shaders with point lights (TerrainTemplate.hlsl,
	// SLS2092-2146: every second number, in fours per texture count: none, 6, 12, 24 lamp slots). The game sets
	// PointLightCount (c88) after binding the shader; read back at the next bind in the same pass, like the objects' above.
	static unsigned TerrainLampSlots(const char* name) {
		if (!name || strncmp(name, "SLS", 3)) return 0;
		const int number = atoi(name + 3);
		if (number < 2092 || number > 2146 || (number & 1)) return 0;
		static const unsigned slots[4] = { 0, 6, 12, 24 };
		return slots[((number - 2092) / 2) % 4];
	}
	static unsigned TerrainLamps[3][26] = {};	// [6 / 12 / 24 slots][lamps in use; 25 = more than 24]
	static unsigned TerrainLampsFailures = 0;
	static int PendingTerrainSlots = -1;
	static unsigned char PendingTerrainContext = Outside;

	static void SampleTerrainLamps(unsigned char context) {
		const int pending = PendingTerrainSlots;
		PendingTerrainSlots = -1;
		if (pending < 0 || context != PendingTerrainContext) return;
		float count[4];
		if (FAILED(TheRenderManager->device->GetPixelShaderConstantF(88, count, 1))) { TerrainLampsFailures++; return; }
		const unsigned used = count[0] < 0.5f ? 0 : count[0] > 24.5f ? 25 : (unsigned)(count[0] + 0.5f);
		TerrainLamps[pending][used]++;
	}

	static void ReportTerrainLamps() {
		static const char* const names[3] = { "6", "12", "24" };
		for (unsigned v = 0; v < 3; ++v) {
			char line[512] = {};
			size_t used = 0;
			unsigned draws = 0;
			for (unsigned n = 0; n < 26; ++n) {
				if (!TerrainLamps[v][n]) continue;
				draws += TerrainLamps[v][n];
				Append(line, sizeof(line), used, " %u%s x%u", n, n == 25 ? "+" : "", TerrainLamps[v][n]);
			}
			if (draws) Logger::Log("TERRAIN LAMPS in use per draw, %s-lamp land shaders, %u draws (lamps x draws):%s", names[v], draws, line);
		}
		if (TerrainLampsFailures) Logger::Log("TERRAIN LAMPS: the device did not return shader constants %u times", TerrainLampsFailures);
		memset(TerrainLamps, 0, sizeof(TerrainLamps));
		TerrainLampsFailures = 0;
	}

	static void SampleLightsInUse(unsigned char context) {
		SampleTerrainLamps(context);
		const int pending = PendingMultiLight;
		PendingMultiLight = -1;
		if (pending < 0 || context != PendingMultiLightContext) return;
		float constants[8];
		if (FAILED(TheRenderManager->device->GetPixelShaderConstantF(2, constants, 2))) { LightsReadFailures++; return; }
		const float used = MultiLights[pending].Opt ? constants[7] : constants[3];
		const unsigned bucket = used >= 0.5f && used < 6.5f ? (unsigned)(used + 0.5f) : used >= 6.5f ? 7 : 0;
		LightsInUse[pending][bucket]++;
	}

	// Light slots the old code computes for a draw with `used` lights, of which a skipping version would compute
	// only these: slot 1 always, slot 2 if used > 1, slot 3 if used >= 2 (sic, the shader's own condition), slot 4 if
	// used >= 3, slot 5 if used >= 4, slot 6 if used >= 5.
	static unsigned NeededSlots(unsigned slots, unsigned used) {
		unsigned needed = 1 + (used > 1) + (used >= 2);
		if (slots > 3) needed += used >= 3;
		if (slots > 4) needed += (used >= 4) + (used >= 5);
		return needed < slots ? needed : slots;
	}

	static void ReportLightsInUse() {
		char line[1024] = {};
		size_t used = 0;
		unsigned draws = 0;
		double computed = 0.0, needed = 0.0;
		for (unsigned i = 0; i < MultiLightCount; ++i) {
			unsigned total = 0;
			for (unsigned b = 0; b < 8; ++b) total += LightsInUse[i][b];
			if (!total) continue;
			draws += total;
			Append(line, sizeof(line), used, " | SLS%d (%u slots):", MultiLights[i].Number, MultiLights[i].Slots);
			for (unsigned b = 0; b < 8; ++b) {
				if (!LightsInUse[i][b]) continue;
				Append(line, sizeof(line), used, " %u%s x%u", b, b == 7 ? "+" : "", LightsInUse[i][b]);
				computed += (double)MultiLights[i].Slots * LightsInUse[i][b];
				needed += (double)NeededSlots(MultiLights[i].Slots, b) * LightsInUse[i][b];
			}
		}
		if (draws)
			Logger::Log("SLS 4+ LIGHTS in use per draw, %u draws: light slots computed for nothing %.0f%%%s", draws,
				100.0 * (computed - needed) / computed, line);
		if (LightsReadFailures) Logger::Log("SLS 4+ LIGHTS: the device did not return shader constants %u times", LightsReadFailures);
		memset(LightsInUse, 0, sizeof(LightsInUse));
		LightsReadFailures = 0;
	}

	static unsigned char FindOrAddLabel(const char* name) {
		for (unsigned i = 1; i < LabelCount; ++i)
			if (!strcmp(LabelNames[i], name)) return (unsigned char)i;
		if (LabelCount < MaxLabels - 1) { strcpy_s(LabelNames[LabelCount], name); return (unsigned char)LabelCount++; }
		strcpy_s(LabelNames[MaxLabels - 1], "(more)");
		return MaxLabels - 1;
	}

	// Family of a game pixel shader: the terrain templates by name, the lit-object variant groups (SlsGroup),
	// otherwise the leading letters of the shader name (PAR = parallax objects, SKIN, SM3 = hair and eyes, STLEAF =
	// tree leaves, GRASS, SKY, WATER, ...). Worked out once per shader.
	static unsigned char LabelFor(const NiD3DPixelShader* shader) {
		// Phase 5: 256-slot direct-mapped front cache avoids std::unordered_map lookup on every SetShaders bind.
		struct LabelSlot { const NiD3DPixelShader* shader; unsigned char label; unsigned char valid; };
		static LabelSlot sFront[256] = {};
		LabelSlot& slot = sFront[((UInt32)(((uintptr_t)shader >> 4) * 2654435761u)) >> 24];
		if (slot.valid && slot.shader == shader) return slot.label;
		auto found = LabelOfShader.find(shader);
		if (found != LabelOfShader.end()) {
			slot = { shader, found->second, 1 };
			return found->second;
		}
		char name[16] = {};
		const char* source = shader ? shader->Name : nullptr;
		const char* terrain = source && TheShaderManager->Shaders.Terrain ? TheShaderManager->Shaders.Terrain->GetTemplate(source).Name : nullptr;
		if (!source) strcpy_s(name, "(no shader)");
		else if (terrain && !strcmp(terrain, "TerrainTemplate")) {
			// UNOFFICIAL 2026-10-16: the land shaders by lamp slots (night cost study), "TERRAIN" = no point lights.
			const unsigned slots = TerrainLampSlots(source);
			if (slots) sprintf_s(name, "TERRAIN %uL", slots);
			else strcpy_s(name, "TERRAIN");
		}
		else if (terrain) strcpy_s(name, !strcmp(terrain, "TerrainLODTemplate") ? "TERRAIN LOD" : "TERRAIN FADE");
		else if (!strncmp(source, "SLS", 3) && source[3] >= '0' && source[3] <= '9') strcpy_s(name, SlsGroup(source));
		else if (!strncmp(source, "SM3", 3)) strcpy_s(name, "SM3");
		else if (!strncmp(source, "SKY", 3)) strcpy_s(name, "SKY");
		else if (!strncmp(source, "WATER", 5)) strcpy_s(name, "WATER");
		else if (!strncmp(source, "ISHDR", 5) || !strncmp(source, "HDR", 3)) strcpy_s(name, "HDR");
		else {
			size_t n = 0;
			while (n < sizeof(name) - 1 && source[n] >= 'A' && source[n] <= 'Z') { name[n] = source[n]; n++; }
			if (!n) strcpy_s(name, "(other)");
		}
		const unsigned char label = FindOrAddLabel(name);
		LabelOfShader[shader] = label;
		slot = { shader, label, 1 };
		return label;
	}

	static void Append(char* buffer, size_t size, size_t& used, const char* format, ...) {
		if (used >= size) return;
		va_list args;
		va_start(args, format);
		const int written = _vsnprintf_s(buffer + used, size - used, _TRUNCATE, format, args);
		va_end(args);
		used = written < 0 ? size : used + written;
	}

	static void SpikeDetail(char* buffer, size_t size) {
		if (!FrameProfiled) return;
		unsigned binds = 0;
		for (unsigned c = 0; c <= ContextCount; ++c) binds += Frame.Binds[c];
		size_t used = 0;
		Append(buffer, size, used, " | shader binds %u (%.2f ms CPU), first uses %u", binds, Frame.HookMs, Frame.FirstUses);
		for (unsigned i = 0; i < Frame.FirstUses && i < 4; ++i)
			Append(buffer, size, used, "%s%s (%s, %s)", i ? ", " : ": ", FirstUseBinds[i].Shader, FirstUseBinds[i].Nvr ? "NVR" : "vanilla", ContextNames[FirstUseBinds[i].Context]);
		if (MaxGapBind.Shader)
			Append(buffer, size, used, " | longest gap between binds %.1f ms, after %s (%s, %s%s)", MaxGapMs, MaxGapBind.Shader,
				MaxGapBind.Nvr ? "NVR" : "vanilla", ContextNames[MaxGapBind.Context], MaxGapBind.FirstUse ? ", first use" : "");
	}

	static void ReportSplit(const GpuTimeline& timeline) {
		struct Row { double Avg, Max; unsigned Label; bool Nvr; };
		for (unsigned c = 0; c < ContextCount; ++c) {
			Row rows[MaxLabels * 2];
			unsigned count = 0;
			double total = 0.0;
			for (unsigned label = 0; label < MaxLabels; ++label) {
				for (unsigned nvr = 0; nvr < 2; ++nvr) {
					const unsigned key = KeyOf(c, label, nvr != 0);
					const double avg = timeline.AverageMs(key);
					if (avg <= 0.0) continue;
					rows[count++] = { avg, timeline.MaxMs(key), label, nvr != 0 };
					total += avg;
				}
			}
			if (!count) continue;
			std::sort(rows, rows + count, [](const Row& a, const Row& b) { return a.Avg > b.Avg; });
			Logger::Log("GPU SPLIT %s, %u frames: %.4f ms per frame by shader family (NVR = Vegas Shaders' replacement shader, vanilla = the game's own)",
				ContextNames[c], timeline.WindowFrames(), total);
			for (unsigned i = 0; i < count; ++i)
				Logger::Log("GPU SPLIT   %-12s %-14s %-7s avg %.4f ms  max %.4f  (%4.1f%%)", ContextNames[c], LabelNames[rows[i].Label],
					rows[i].Nvr ? "NVR" : "vanilla", rows[i].Avg, rows[i].Max, 100.0 * rows[i].Avg / total);
		}
		Logger::Log("GPU SPLIT   most family changes in one frame %u; frames dropped (over %u changes) %u, rejected (clock) %u",
			timeline.MostMarks(), GpuTimeline::MaxMarks, timeline.DroppedFrames(), timeline.RejectedFrames());
	}

	static void ReportCounters() {
		const double n = WindowFrames;
		char line[768] = {};
		size_t used = 0;
		Append(line, sizeof(line), used, "SHADER BINDS per frame (%u frames): binds / pixel shader changes / of those to NVR shaders / family changes:", WindowFrames);
		for (unsigned c = 0; c <= ContextCount; ++c)
			Append(line, sizeof(line), used, "%s %s %.0f / %.0f / %.0f / %.0f", c ? " |" : "", ContextNames[c], Window.Binds[c] / n, Window.PixelChanges[c] / n,
				Window.NvrUploads[c] / n, Window.FamilyChanges[c] / n);
		Logger::Log("%s", line);
		Logger::Log("SHADER BINDS   CPU inside SetShaders avg %.3f ms max %.3f per frame | first shader uses %u in these frames, %u this session",
			Window.HookMs / n, WindowMaxHookMs, Window.FirstUses, FirstUsesSession);
		ReportLightsInUse();
		ReportTerrainLamps();
	}

	static void OnTimelineFrameComplete(const double* keyMs, unsigned keyCount, unsigned marksUsed, bool dropped) {
		if (!DeepProbe::Active()) return;
		DeepProbe::NoteShaderSplitFrame(marksUsed, dropped);
		if (dropped || !keyMs) return;
		for (unsigned k = 0; k < keyCount; ++k) {
			if (keyMs[k] <= 0.0) continue;
			if (ExactMode) {
				if (k < ContextCount) {
					DeepProbe::OnShaderSplitSample(ContextNames[k], "(clear / other)", false, keyMs[k]);
				} else if (k >= 4 && k < 4 + ExactKeyCount) {
					DeepProbe::OnShaderSplitSample(ContextNames[ExactContexts[k]], ExactNames[k], ExactNvr[k], keyMs[k]);
				} else if (k == 250) {
					DeepProbe::OnShaderSplitSample("all", "(other shaders >246)", false, keyMs[k]);
				}
			} else {
				const unsigned pair = k / 2;
				const unsigned c = pair / MaxLabels;
				const unsigned label = pair % MaxLabels;
				const bool isNvr = (k & 1u) != 0;
				if (c < ContextCount) {
					const char* lname = label == 0 ? "(clear / other)" : (label < LabelCount ? LabelNames[label] : "(more)");
					DeepProbe::OnShaderSplitSample(ContextNames[c], lname, isNvr, keyMs[k]);
				}
			}
		}
	}

	static unsigned char ExactKeyFor(const NiD3DPixelShader* shader, unsigned char context, bool nvr) {
		if (!shader) return context < ContextCount ? context : (unsigned char)Outside;
		const UInt64 mapKey = ((UInt64)(uintptr_t)shader << 3) | ((UInt64)(context & 3u) << 1) | (nvr ? 1ull : 0ull);
		auto it = ExactKeyMap.find(mapKey);
		if (it != ExactKeyMap.end()) return it->second;
		if (ExactKeyCount >= 246) {
			ExactKeyMap[mapKey] = 250;
			return 250;
		}
		const unsigned char k = (unsigned char)(4 + ExactKeyCount);
		ExactKeyCount++;
		strncpy_s(ExactNames[k], shader->Name ? shader->Name : "(unnamed)", _TRUNCATE);
		ExactContexts[k] = context < ContextCount ? context : (unsigned char)Outside;
		ExactNvr[k] = nvr;
		ExactKeyMap[mapKey] = k;
		return k;
	}

	static void BeginFrame(IDirect3DDevice9* device) {
		static bool connected = false;
		if (!connected) {
			FrameTimeMonitor::SpikeDetail = &SpikeDetail;
			DeepProbe::SetSpikeDetailProvider(&SpikeDetail);
			Timeline.OnReport = &ReportSplit;
			Timeline.OnFrameComplete = &OnTimelineFrameComplete;
			connected = true;
		}
		Depth = 0;
		CurrentContext = Outside;
		CurrentKey = GpuTimeline::NoKey;
		RecKey = GpuTimeline::NoKey;
		Frame = {};
		PendingMultiLight = -1;
		PendingTerrainSlots = -1;
		LastBind = { "(frame start)", Outside, false, false };
		MaxGapBind = {};
		MaxGapMs = 0.0;
		LastBindDurationMs = 0.0;
		const bool probe = DeepProbe::Active();
		const bool wantExact = probe && DeepProbe::ExactShaderGpuActive();
		if (wantExact != ExactMode) {
			ExactMode = wantExact;
			ExactKeyMap.clear();
			ExactKeyCount = 0;
			Timeline.MaxMarksPerFrame = ExactMode ? 4096u : GpuTimeline::MaxMarks;
		}
		FrameProfiled = (GpuTimer::Enabled || probe) && !InterfaceManager->IsActive(Menu::kMenuType_Loading);
		LastBindEnd = FrameProfiled ? CpuTimer::NowMs() : 0.0;
		if (FrameProfiled) Timeline.BeginFrame(device);
	}

	static void EndFrame() {
		Timeline.EndFrame();
		if (!FrameProfiled) return;
		if (DeepProbe::Active()) {
			unsigned totBinds = 0, totPx = 0, totNvr = 0, totFam = 0;
			for (unsigned c = 0; c <= ContextCount; ++c) {
				totBinds += Frame.Binds[c];
				totPx += Frame.PixelChanges[c];
				totNvr += Frame.NvrUploads[c];
				totFam += Frame.FamilyChanges[c];
			}
			DeepProbe::NoteShaderSplitCounters(totBinds, totPx, totNvr, totFam, Frame.FirstUses, Frame.HookMs);
		}
		if (!GpuTimer::Enabled) return;
		for (unsigned c = 0; c <= ContextCount; ++c) {
			Window.Binds[c] += Frame.Binds[c];
			Window.PixelChanges[c] += Frame.PixelChanges[c];
			Window.NvrUploads[c] += Frame.NvrUploads[c];
			Window.FamilyChanges[c] += Frame.FamilyChanges[c];
		}
		Window.FirstUses += Frame.FirstUses;
		Window.HookMs += Frame.HookMs;
		if (Frame.HookMs > WindowMaxHookMs) WindowMaxHookMs = Frame.HookMs;
		if (++WindowFrames >= 120) {
			ReportCounters();
			Window = {};
			WindowFrames = 0;
			WindowMaxHookMs = 0.0;
		}
	}

	// The game pass being drawn (nests: the stack restores the outer pass and its current family).
	static void BeginContext(Context context) {
		if (Depth < 8) { SavedContext[Depth] = CurrentContext; SavedKey[Depth] = CurrentKey; RecSaved[Depth] = RecKey; }
		Depth++;
		CurrentContext = context;
		// UNOFFICIAL 2026-11-12 HairAndEyes (core/FlashlightDeferred.h): the flashlight's beam for the hair and eye shaders belongs to one
		// world pass, from its main list's start: a new world pass starts without it, a pass nested in it never sees it
		if (context == World) FlashlightDeferred::BeamNewScene(); else FlashlightDeferred::BeamShow(false);
		// (ExtraCamera has no timeline keys: KeyOf would run past them. Its GPU time is the "Scope scene" timer's.)
		CurrentKey = Timeline.InFrame() && context < ContextCount ? (ExactMode ? (unsigned char)context : KeyOf(context, 0, false)) : GpuTimeline::NoKey;
		Timeline.Mark(CurrentKey);
		RecMark(context < ContextCount ? KeyOf(context, 0, false) : (unsigned char)GpuTimeline::NoKey);
	}

	static void EndContext() {
		if (!Depth) return;
		Depth--;
		CurrentContext = Depth < 8 ? SavedContext[Depth] : (unsigned char)Outside;
		FlashlightDeferred::BeamShow(CurrentContext == World);	// UNOFFICIAL 2026-11-12 HairAndEyes: back in the world's pass, or out of it
		CurrentKey = Depth < 8 ? SavedKey[Depth] : GpuTimeline::NoKey;
		Timeline.Mark(CurrentKey);
		RecMark(Depth < 8 ? RecSaved[Depth] : GpuTimeline::NoKey);
	}

	// Called from SetShadersHook once the pixel shader for the pass is chosen. Start: when the hook began.
	static void OnBind(const NiD3DPixelShader* shader, const IDirect3DPixelShader9* previous, double start) {
		const unsigned char context = CurrentContext > Outside ? (unsigned char)Outside : CurrentContext;	// (ExtraCamera: counted as "other", as before)
		const IDirect3DPixelShader9* handle = shader ? shader->ShaderHandle : nullptr;
		const bool nvr = handle && handle != (const IDirect3DPixelShader9*)shader->ShaderHandleBackup;
		bool firstUse = false;
		if (handle && (handle != LastHandle || context != LastHandleContext)) {
			LastHandle = handle;
			LastHandleContext = context;
			firstUse = Seen.insert(((UInt64)(uintptr_t)handle << 2) | (context & 3)).second;
			if (firstUse) FirstUsesSession++;
		}
#if NVR_TEST_TOOLS
		if (context != Outside && FrameRecorder::Active()) RecMark(KeyOf(context, LabelFor(shader), nvr));	// UNOFFICIAL, test only
#endif
		if (!FrameProfiled) return;

		// The previous pass drew between the end of its bind and the start of this one.
		if (LastBindEnd > 0.0 && start - LastBindEnd > MaxGapMs) { MaxGapMs = start - LastBindEnd; MaxGapBind = LastBind; }
		Frame.Binds[context]++;
		if (handle != previous) {
			Frame.PixelChanges[context]++;
			if (nvr) Frame.NvrUploads[context]++;
		}
		LastBind = { shader ? shader->Name : "(no pixel shader)", context, nvr, firstUse };
		if (firstUse && Frame.FirstUses++ < 4) FirstUseBinds[Frame.FirstUses - 1] = LastBind;

		// The previous pass's draw is done: read its lights in use if it was a 4+ light shader, then note this one (F10 only).
		if (GpuTimer::Enabled) {
			SampleLightsInUse(context);
			const int multiLight = context != Outside ? MultiLightIndex(shader ? shader->Name : nullptr) : -1;
			if (multiLight >= 0) { PendingMultiLight = multiLight; PendingMultiLightContext = context; }
			const unsigned terrainSlots = context != Outside && nvr ? TerrainLampSlots(shader ? shader->Name : nullptr) : 0;
			if (terrainSlots) { PendingTerrainSlots = terrainSlots == 6 ? 0 : terrainSlots == 12 ? 1 : 2; PendingTerrainContext = context; }
		}

		if (context == Outside || !Timeline.InFrame()) return;
		const unsigned char key = ExactMode ? ExactKeyFor(shader, context, nvr) : KeyOf(context, LabelFor(shader), nvr);
		if (key != CurrentKey) {
			Timeline.Mark(key);
			CurrentKey = key;
			Frame.FamilyChanges[context]++;
		}
	}

	static void EndBind(double start) {
		const double now = CpuTimer::NowMs();
		LastBindDurationMs = now - start;
		Frame.HookMs += LastBindDurationMs;
		LastBindEnd = now;
	}

	static void MarkStage(const char* name) {
		if (!FrameProfiled || ExactMode || CurrentContext >= ContextCount || !Timeline.InFrame()) return;
		const unsigned char label = FindOrAddLabel(name);
		const unsigned char key = KeyOf(CurrentContext, label, true);
		if (key != CurrentKey) {
			Timeline.Mark(key);
			CurrentKey = key;
		}
	}
}

// ---- Which of the game's render entry points ran this frame ----
// UNOFFICIAL 2026-10-17 terrain study, DIAGNOSTIC (only while the F10 GPU profile is on): how many land passes each piece of
// ground gets in the world scene (each pass re-runs the whole terrain shader: parallax, sun shadow, lighting) and which land
// passes they are. Land pass IDs 0x93-0x94 and 0x1EF-0x230 (research\grass-draw-order.md, from WallSoGB's map). Logged every
// 240 frames as TERRAIN PROBE.
namespace TerrainProbe {
	static std::unordered_map<const void*, unsigned> PassesThisFrame;
	static std::unordered_map<UInt16, unsigned long long> ByPass;
	static std::unordered_map<UInt16, std::string> ShadersOfPass;	// pass -> "pixel shader / vertex shader" first seen with it
	static const char* LastPixel = nullptr;	// set in SetShadersHook
	static const char* LastVertex = nullptr;
	static unsigned long long PerGeometry[9] = {}, Geometries = 0, Passes = 0;
	static unsigned Frames = 0;

	static void Note(const PointShadowForward::RenderPassView* pass) {
		if (!GpuTimer::Enabled || ShaderSplit::CurrentContext != ShaderSplit::World || !pass) return;
		const UInt16 e = pass->passEnum;
		if (!((e >= 0x93 && e <= 0x94) || (e >= 0x1EF && e <= 0x230))) return;
		PassesThisFrame[pass->geometry]++;
		ByPass[e]++;
		if (ShadersOfPass.find(e) == ShadersOfPass.end()) ShadersOfPass[e] = std::string(LastPixel ? LastPixel : "?") + "/" + (LastVertex ? LastVertex : "?");
		Passes++;
	}

	static void NewFrame() {
		if (!GpuTimer::Enabled) { PassesThisFrame.clear(); return; }
		for (auto& g : PassesThisFrame) { PerGeometry[g.second < 8 ? g.second : 8]++; Geometries++; }
		PassesThisFrame.clear();
		if (++Frames < 240) return;
		if (Geometries) {
			char line[512]; int n = 0;
			for (int k = 1; k <= 8; k++) n += sprintf_s(line + n, sizeof(line) - n, " %d%s:%.1f%%", k, k == 8 ? "+" : "", 100.0 * PerGeometry[k] / Geometries);
			Logger::Log("TERRAIN PROBE %u frames: %.1f land pieces and %.1f land passes a frame; pieces by pass count:%s",
				Frames, (double)Geometries / Frames, (double)Passes / Frames, line);
			std::vector<std::pair<unsigned long long, UInt16>> top;
			for (auto& b : ByPass) top.push_back({ b.second, b.first });
			std::sort(top.rbegin(), top.rend());
			n = 0;
			for (size_t i = 0; i < top.size() && i < 10; i++)
				n += sprintf_s(line + n, sizeof(line) - n, " %s:%.1f", Pointers::Functions::GetPassDescription(top[i].second), (double)top[i].first / Frames);
			Logger::Log("TERRAIN PROBE passes a frame by kind:%s", line);
			for (size_t i = 0; i < top.size() && i < 10; i++)
				Logger::Log("TERRAIN PROBE   %s drawn with %s", Pointers::Functions::GetPassDescription(top[i].second), ShadersOfPass[top[i].second].c_str());
		}
		Frames = 0; Geometries = Passes = 0; ByPass.clear();
		for (auto& c : PerGeometry) c = 0;
	}
}

// The depth buffers NVR's effects read are refreshed only inside RenderWorldSceneGraphHook. After a save is
// loaded straight into an interior the game has been seen to render frames without entering it at all
// (the F10 log then shows no 'World scene (game)' / 'Depth resolves' samples and 'Pre-scene' equal to the
// whole frame), and the effects run on a stale depth buffer: the scene comes out almost black. This
// records what happened on the first frames after each cell change, and lets ProcessImageSpaceShadersHook
// skip NVR's effects while the world scene keeps going missing (the WorldSceneGuard switch).
static bool WorldRenderedThisFrame = false;
static bool FramePreTonemapRan = false;
static bool FramePostTonemapRan = false;
static unsigned WorldMissStreak = 0;        // consecutive earlier frames without a world scene render
static unsigned FrameWorldCalls = 0, FrameFirstPersonCalls = 0, FrameImageSpaceCalls = 0;
static bool FrameWorldArgsKnown = false;
static int FrameWorldArgs[3] = {};          // IsFirstPerson, WireFrame, Arg4 of the first call this frame
static const unsigned WorldGuardFrames = 10;

// The world is not drawn behind the main menu or a loading screen, so those frames say nothing about it.
static bool WorldRenderExpected() {
	return Player && Player->parentCell && !InterfaceManager->IsActive(Menu::MenuType::kMenuType_Main) &&
		!InterfaceManager->IsActive(Menu::MenuType::kMenuType_Loading);
}

// UNOFFICIAL 2026-10-20 MenuSceneGuard (P82 tester's Pip-Boy screenshot: a blurred green and orange glow on the right of the screen
// glass, in daylight): with the Pip-Boy open the game draws only the Pip-Boy over a still, already finished picture of the world, and
// NVR's effects ran on that picture for the guard's first 10 frames. The surroundings cube (Reflections, CubeMap) took in the Pip-Boy's
// own green screen and orange buttons (the stale depth buffers let them through its weapon and distance tests), and the glass, an
// env-mapped surface ([Shaders.PBR.EnvMaps] CubeReflections), reflected them blurred for as long as the Pip-Boy stayed open. Such a
// frame (the menu's background ready, no world drawn) is now skipped at once; the cube keeps the last world frame's surroundings.
static bool WorldSceneGuardActive() {
	if (TheSettingManager->SettingsMain.Main.DisableWorldSceneGuard || WorldRenderedThisFrame || !WorldRenderExpected()) return false;
	return WorldMissStreak >= WorldGuardFrames || (TheSettingManager->SettingsMain.Main.MenuSceneGuard && TESMain::IsMenuBackgroundReady());
}

static void ReportWorldRender(BSRenderedTexture* RenderedTexture, int Arg2, int Arg3) {
	static TESObjectCELL* lastCell = nullptr;
	static unsigned frame = 0, logged = 0, tracePending = 0;
	static bool guardLogged = false;
	frame++;

	TESObjectCELL* cell = Player ? Player->parentCell : nullptr;
	if (!cell) { WorldMissStreak = 0; lastCell = nullptr; return; } // no cell: nothing to report
	if (!WorldRenderExpected()) { WorldMissStreak = 0; return; }     // main menu / loading screen
	if (cell != lastCell) { lastCell = cell; tracePending = 3; }

	const bool missed = !WorldRenderedThisFrame;
	const bool started = missed && WorldMissStreak == 0;
	const bool recovered = !missed && WorldMissStreak >= 3;
	const bool guarded = missed && WorldMissStreak >= WorldGuardFrames;

	if (logged < 80 && (tracePending || started || recovered || (guarded && !guardLogged))) {
		const char* name = cell->GetEditorName();
		Logger::Log("WORLD TRACE frame %u: cell %08X '%s' interior=%d behaveLikeExterior=%d | world scene calls %u%s | first person %u, image space %u | "
			"render args rt=%p %d %d | menuBackgroundReady=%d mainMenu=%d loading=%d | miss streak %u%s%s",
			frame, cell->refID, name ? name : "?", cell->IsInterior() ? 1 : 0, (cell->flags0 & TESObjectCELL::kFlags0_BehaveLikeExterior) ? 1 : 0,
			FrameWorldCalls, FrameWorldArgsKnown ? (FrameWorldArgs[0] ? " (first-person pass)" : " (world pass)") : " (none)",
			FrameFirstPersonCalls, FrameImageSpaceCalls, RenderedTexture, Arg2, Arg3,
			TESMain::IsMenuBackgroundReady() ? 1 : 0, InterfaceManager->IsActive(Menu::MenuType::kMenuType_Main) ? 1 : 0,
			InterfaceManager->IsActive(Menu::MenuType::kMenuType_Loading) ? 1 : 0, WorldMissStreak,
			started ? " [WORLD SCENE NOT RENDERED]" : "", recovered ? " [world scene rendering again]" : "");
		logged++;
		if (tracePending) tracePending--;
		if (guarded) guardLogged = true;
	}
	if (recovered) guardLogged = false;

	WorldMissStreak = missed ? WorldMissStreak + 1 : 0;
}

// Diagnostic (F10 profiling only): where a long frame goes outside NVR's other timers. "Game render (CPU)" is this whole
// hook (the game's render call, NVR's work included), "Present (CPU)" the time the driver keeps the game in Present (a
// wait for the graphics card to catch up shows there), and "Game update (CPU)" the rest between two renders: the game's
// own update (AI, physics, scripts, xNVSE plugins such as GunFX). FRAME SPIKE lines name them when over 0.75 ms.
// Present is hooked in the device's function table the first time profiling is switched on, so a normal run is untouched.
namespace FrameSplit {
	typedef HRESULT (__stdcall* PresentFn)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
	static PresentFn OriginalPresent = nullptr;
	static double RenderEnd = 0.0, PresentMs = 0.0;
	static HRESULT __stdcall PresentHook(IDirect3DDevice9* device, const RECT* source, const RECT* dest, HWND window, const RGNDATA* dirty) {
		if (FrameGen::IsSyntheticPresent()) {
			return OriginalPresent(device, source, dest, window, dirty);
		}
		CpuSplit::MarkNow(CpuSplit::kPresentBegin);	// UNOFFICIAL 2026-10-21 game update split
		const double start = CpuTimer::NowMs();
		const HRESULT result = FrameGen::OnPresent(device, source, dest, window, dirty, OriginalPresent);
		PresentMs += CpuTimer::NowMs() - start;
		CpuSplit::MarkNow(CpuSplit::kPresentEnd);
		return result;
	}
	static void Install(IDirect3DDevice9* device) {
		static bool tried = false;
		if (tried || !device) return;
		tried = true;
		void** table = *(void***)device;
		DWORD old = 0;
		if (!VirtualProtect(&table[17], sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) {
			Logger::Log("FRAME SPLIT: could not hook Present; Present and Game update times are not available");
			return;
		}
		OriginalPresent = (PresentFn)table[17];
		table[17] = (void*)&PresentHook;
		VirtualProtect(&table[17], sizeof(void*), old, &old);
		Logger::Log("FRAME SPLIT: Present hooked (diagnostic: Present, Game update and Game render CPU times while F10 profiling is on)");
	}
}

// Camera and shader constants for the frame, in the order the scene and image space need them.
static void PrepareSceneCameras() {
	auto* renderer = TheRenderManager;
	renderer->UpdateSceneCameraData();
	renderer->SetupSceneCamera();
	TheShaderManager->UpdateConstants();
}

using RenderMethod = void(__thiscall*)(Main*, BSRenderedTexture*, int, int);
RenderMethod Render = reinterpret_cast<RenderMethod>(Hooks::Render);
static bool MaterialWFor(const void* Pass, float& w, bool inSpan, int ruleHint = -1, int hangsHint = -1);	// UNOFFICIAL 2026-11-15 (below, MaterialForPass): c211.w for MergeCopies' key (2026-11-30 LeanHooks: ruleHint, MergeCopies' -1)
static bool GpuWorldSkipMaterial(NiGeometry* geometry, const NiSourceTexture* diffuse);
static void GpuWorldQueryMaterial(NiGeometry* geometry, const NiSourceTexture* diffuse, bool hangsOnSkeleton, GpuDrivenWorld::MaterialInfo& out);
static void GpuWorldTouchRmaos(const NiSourceTexture* diffuse);
static UInt64 GpuWorldDynamicStateKey();

// UNOFFICIAL 2026-11-28 (deepprobe-live): the test build's own stack samplers run until the game exits; the Performance probe must not
// start a second sampler beside them (DeepProbe.h, StartCapture).
static const char* OtherStackSampler() {
#if NVR_TEST_TOOLS
	if (CpuSampler::Started && CpuSampler::Hz > 0) return "the test build's CpuSampler (a shot list's 'sampler' line)";
	if (ArrivalSampler::Enabled) return "the test build's ArrivalSampler ([Main.Main.Performance] ArrivalSampler)";
#endif
	return nullptr;
}

// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x drawchain): the draw chain's self-check counts (LeanHooks.h), every 240 frames while F10
// and LeanHooks are on; a log line only.
static void LeanDrawchainLog() {
	static unsigned frames = 0;
	if (!LeanHooks::F10) { frames = 0; return; }
	if (++frames < 240) return;
	frames = 0;
	using namespace LeanHooks;
	Logger::Log("LEAN HOOKS drawchain: self-checks differed / checked: flashlight .spv %u/%u | material rule %u/%u | Bip01 name %u/%u | pass name %u/%u | texture path tag %u/%u (reuse events %u)%s%s%s%s%s | noted %u/%u | shader owner %u/%u",
		CheckMisses[CheckSpirv], Checks[CheckSpirv], CheckMisses[CheckRule], Checks[CheckRule], CheckMisses[CheckBip01], Checks[CheckBip01],
		CheckMisses[CheckAdt], Checks[CheckAdt], CheckMisses[CheckTex], Checks[CheckTex], TexReused,
		TexMissStored[0] ? ", first: '" : "", TexMissStored, TexMissStored[0] ? "' then '" : "", TexMissStored[0] ? TexMissNow : "", TexMissStored[0] ? "'" : "",
		CheckMisses[CheckNoted], Checks[CheckNoted], CheckMisses[CheckOwner], Checks[CheckOwner]);
	for (int k = 0; k < CheckKinds; k++) Checks[k] = CheckMisses[k] = 0;
	TexReused = 0;
}

// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x perframe): CapturedNormals' lean ZWRITEENABLE answer (StateNowLean), every 240 frames while
// F10 and LeanHooks are on; a log line only. (The settings menu's skipped round trips: a line of their own in test builds, ImGuiManager.cpp.)
static void LeanPerframeLog() {
	static unsigned frames = 0;
	if (!LeanHooks::F10) { frames = 0; return; }
	if (++frames < 240) return;
	frames = 0;
	using namespace CapturedNormals;
	Logger::Log("LEAN HOOKS perframe: ZWRITEENABLE from the tracked state %u times, asked the device %u times (a state block or reset since the span's read) | self-check differed / checked %u/%u",
		LeanZAnswers, LeanZAsked, LeanZMisses, LeanZChecks);
	LeanZAnswers = LeanZAsked = LeanZChecks = LeanZMisses = 0;
}

void __fastcall RenderHook(Main* This, UInt32 edx, BSRenderedTexture* RenderedTexture, int Arg2, int Arg3) {
	LeanHooks::RenderScope leanRender;	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x drawchain): the texture-path tags' epoch (LeanHooks.h TexSame)
	SessionLog::StageScope stage("game frame");	// 2026-11-04: the CRASH lines' stage (SessionLog.h)
	// UNOFFICIAL 2026-11-16 fast-restart (core/LateInteriors.h): the lamp-shadow records left out of the start, before anything of this frame
	// draws: as soon as their compiles are done, and at the latest when a game is loaded (waiting for them then)
	if (LateInteriors::Any()) { SessionLog::StageScope late("lamp-shadow records"); LateInteriors::Tick(Player && Player->parentCell && Player->parentCell->IsInterior()); }
	SessionLog::StallWatch::FrameScope stallFrame;	// UNOFFICIAL 2026-11-07 (perf-ptcost): the STALL watchdog's frame begin / end (SessionLog.h)
	static CpuTimer gameRenderCpuTimer("Game render (CPU)"), presentCpuTimer("Present (CPU)"), gameUpdateCpuTimer("Game update (CPU)");
	const double renderStart = CpuTimer::NowMs();
	DeepProbe::SetOtherSamplerCheck(&OtherStackSampler);
	const bool probeActive = DeepProbe::TickFrameBegin(TheRenderManager->device, renderStart, FrameSplit::RenderEnd, FrameSplit::PresentMs, FrameSplit::OriginalPresent != nullptr);
	if (GpuTimer::Enabled || probeActive || FrameGen::IsEnabled()) {
		FrameSplit::Install(TheRenderManager->device);
	}
	FrameGen::OnRenderBegin(TheRenderManager->device, FrameSplit::OriginalPresent);
	if (GpuTimer::Enabled || probeActive) {
		CpuSplit::Install();	// UNOFFICIAL 2026-10-21: the game update split ('Upd', 'Rnd', 'AI' lines), patched the first time F10 or Deep Probe is on
		if (GpuTimer::Enabled && FrameSplit::RenderEnd > 0.0 && FrameSplit::OriginalPresent) {
			const double between = renderStart - FrameSplit::RenderEnd;
			presentCpuTimer.Add(FrameSplit::PresentMs);
			gameUpdateCpuTimer.Add(between > FrameSplit::PresentMs ? between - FrameSplit::PresentMs : 0.0);
		}
	}
	FrameSplit::PresentMs = 0.0;
	CpuSplit::MarkNow(CpuSplit::kRenderBegin);
	DxvkCompute::ProfileTick(GpuTimer::Enabled);	// UNOFFICIAL 2026-10-26: game thread vs DXVK thread vs GPU (NVR DXVK 1.5)
#if NVR_TEST_TOOLS
	ShaderWarmUp2::FrameTick(SettingShots::Running ? (int)SettingShots::Index : -1);	// UNOFFICIAL ShaderWarmUp2: frame times + new setups (shot index: picture frames)
	GrassTiming::OnFrame(SettingShots::Running ? (int)SettingShots::Index : -1);	// UNOFFICIAL 2026-11-09: the game's grass CPU time (GrassTiming key)
#else
	ShaderWarmUp2::FrameTick(-1);	// UNOFFICIAL ShaderWarmUp2: frame times + new setups
#endif
	Occlusion::OnFrameEnd();	// UNOFFICIAL 2026-11-29 Occlusion: the OCCLUSION log block (F10 profiling)
	GpuDrivenWorld::OnFrameEnd();	// UNOFFICIAL 2026-12-03 GpuDrivenWorld: poll async stats & F10 log line
	IOWorker2::Tick();	// UNOFFICIAL IOWorker2 (off by default): what the second loading thread did, once a minute
	// UNOFFICIAL 2026-10-26 (GpuDebug.h): [Main.Develop.Main] RenderDocCaptureKey asks an already-loaded RenderDoc for a capture
	// of the next frame(s); Tick logs the file it wrote. 0 (the default) = no key, nothing runs.
	if (GpuDebug::CaptureKey > 0 && !InterfaceManager->IsActive(Menu::MenuType::kMenuType_Console) && Global->OnKeyDown((UInt16)GpuDebug::CaptureKey))
		GpuDebug::RequestCapture(GpuDebug::CaptureFrames, "hotkey");
	GpuDebug::Tick();



	TheFrameRateManager->UpdatePerformance();
	TheCameraManager->SetSceneGraph();
	PrepareSceneCameras();
	TerrainErosion::Update();   // [Shaders.Terrain.Erosion]

	if (!ImGuiManager::IsDeviceLost()) AssetBank::Tick(TheRenderManager->device);	// UNOFFICIAL 2026-12-06 1.10-assetbank: poll 64-bit helper completions & sync semaphores
	TextureOffload::BeginFrame(TheRenderManager->device, TheFrameRateManager ? (uint32_t)TheFrameRateManager->FrameNumber : 0u);
	RmaosDraw::Upload();	// UNOFFICIAL _rmaos maps: the files read since last frame, made into textures (a few a frame)

	//if (SettingsMain->Develop.TraceShaders && InterfaceManager->IsActive(Menu::MenuType::kMenuType_None) && Global->OnKeyDown(SettingsMain->Develop.TraceShaders) && DWNode::Get() == NULL) DWNode::Create();
	// Whole game frame on the GPU (scene, reflections, NVR effects, image space). Comparing it
	// with the individual buckets shows how much GPU time is not attributed to any of them.
	static GpuTimer frameTimer("Game frame total");
	GpuProfileScope gpu(frameTimer, TheRenderManager->device);
	PreSceneLabelOpen = GpuDebug::Labels && GpuDebug::Begin(PreSceneTimer.GetName());
	PreSceneTimerActive = PreSceneTimer.Begin(TheRenderManager->device);
	if (GpuTimer::MarkerHook) { GpuTimer::MarkerHook(PreSceneTimer.GetName(), true); PreSceneMarker = true; }	// UNOFFICIAL, test only
	WorldRenderedThisFrame = false;
	FramePreTonemapRan = false;
	FramePostTonemapRan = false;
	FrameWorldCalls = FrameFirstPersonCalls = FrameImageSpaceCalls = 0;
	TerrainProbe::NewFrame();	// UNOFFICIAL 2026-10-17 terrain study, diagnostic
	FrameWorldArgsKnown = false;
	LeanHooks::Latch(TheSettingManager->SettingsMain.Main.LeanHooks);	// UNOFFICIAL 2026-11-30 engine-cpu-2x: once a frame, before every reader
	LeanHooks::F10 = GpuTimer::Enabled;	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x drawchain): the self-checks' gate
	if (LeanHooks::On) LeanDrawchainLog();
	if (LeanHooks::On) LeanPerframeLog();	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x perframe)
	ConstantFilter::BeginFrame(TheRenderManager->device);	// UNOFFICIAL: SkipRedundantConstants
	BoneMatrixBatch::Enabled = TheSettingManager->SettingsMain.Main.BatchBoneUploads;
	ConstantMapSort::Enabled = TheSettingManager->SettingsMain.Main.FastConstantMapSort;
	HiddenObjectCulling::BeginFrame(TheRenderManager->device);	// UNOFFICIAL: HiddenObjectCulling
	LampScissor::BeginFrame();	// UNOFFICIAL: LampScissor
	OnePassDepth::BeginFrame(TheRenderManager->device);	// UNOFFICIAL 2026-10-26 LampsDepthFirst
	PassSums::BeginFrame(PassSums::ModeFromSettings());	// UNOFFICIAL ExactPassSums, and 2026-10-21 LampSums (the extra lamp passes summed in linear light)
	ClothWind::BeginFrame(Tes ? Tes->sky : nullptr, TheShaderManager->GameState.isExterior);	// UNOFFICIAL cloth wind
	PipboyFit::BeginFrame();	// UNOFFICIAL 2026-11-03 PipboyFit
	PlantWind::BeginFrame(Tes ? Tes->sky : nullptr, TheShaderManager->GameState.isExterior);	// UNOFFICIAL 2026-10-20 plant wind (after the cloth: it uses its bookkeeping)
	DeferredRenderer::BeginFrame();	// UNOFFICIAL 2026-11-14 full deferred renderer (before LampsInOnePass: its one-pass wish; before DeferredLamps: its live switch)
	InteriorRecordCensus::Frame(!TheShaderManager->GameState.isExterior && Player && Player->parentCell, DeferredRenderer::Live);	// UNOFFICIAL 2026-11-16 fast-restart (log only, F10)
	DeferredTransparents::BeginFrame();	// UNOFFICIAL 2026-11-15 forward+ for the blended list (off: nothing)
	BloodFluid::SyncHideVanillaDecals();
	// Staggered one-time compute pipeline pre-warm (1 subsystem/frame once DXVK compute is ready)
	// so the first flashlight toggle / combat shot after boot never hitches on SPIR-V compile.
	{
		static int sPrewarmStep = 0;
		if (sPrewarmStep < 3 && TheRenderManager && TheRenderManager->device && DxvkCompute::Available() &&
			TheSettingManager && !TheSettingManager->GameLoading) {
			IDirect3DDevice9* pwDev = TheRenderManager->device;
			if (sPrewarmStep == 0) {
				FlashlightDeferred::Prewarm(pwDev);
				sPrewarmStep = 1;
			} else if (sPrewarmStep == 1) {
				if (TheSettingManager->GetSettingI("Shaders.BloodFluid.Status", "Enabled") != 0 ||
					TheSettingManager->GetSettingI("Shaders.Puddles.Status", "Enabled") != 0) {
					BloodFluid::EnsureResources(pwDev);
				}
				sPrewarmStep = 2;
			} else if (sPrewarmStep == 2) {
				if (GunFX::IsEnabled()) {
					GunFX::EnsureResources(pwDev);
				}
				sPrewarmStep = 3;
			}
		}
	}
	LampsInOnePass::BeginFrame();	// UNOFFICIAL 2026-10-18 LampsInOnePass (before the scene walk builds the objects' passes)
	ManyLamps::BeginFrame(ConstantFilter::Hooked);	// UNOFFICIAL 2026-10-27 ManyLampsOnePass (F10 statistics)
	PointShadowForward::UpdateKeepLamps();	// UNOFFICIAL 2026-11-19: keep lamps whose radius reaches the view active indoors and outdoors even when RenderShadowMaps is skipped
	DeferredLamps::BeginFrame();	// UNOFFICIAL 2026-10-31 DeferredLamps
	DeferredSun::BeginFrame();	// UNOFFICIAL 2026-11-14 DeferredSun
	DeferredWetness::BeginFrame();	// UNOFFICIAL 2026-11-19 DeferredWetness
	DeferredFirstPerson::BeginFrame();	// UNOFFICIAL 2026-11-15 DeferredFirstPerson / GearWeather (off: nothing)
	DeferredDistant::BeginFrame();	// UNOFFICIAL 2026-11-14 DeferredDistant (its F10 line)
	LandLamps::BeginFrame();	// UNOFFICIAL 2026-10-30 LandAllLamps
	// UNOFFICIAL ManyLampsOnePass: the block back after the game's writes; 2026-10-30 LandAllLamps: the land's other lamps after VPT's
	struct AfterWrite { static void Both(UINT start, UINT count) { ManyLamps::AfterPixelWrite(start, count); LandLamps::AfterPixelWrite(start, count); } };
	ConstantFilter::PixelWriteAfter = ManyLamps::State == 1 && LandLamps::CompiledIn() ? &AfterWrite::Both : ManyLamps::State == 1 ? &ManyLamps::AfterPixelWrite :
		LandLamps::CompiledIn() ? &LandLamps::AfterPixelWrite : nullptr;
	if (LandLamps::CompiledIn() && !ConstantFilter::Hooked) { static bool warned = false; if (!warned) { warned = true; Logger::Log("[WARNING] LandAllLamps: the pixel-constant hook (ConstantFilter) is not in: nothing added"); } }	// UNOFFICIAL ManyLampsOnePass: the block back after the game's writes
	PbrPop::LodPasses::BeginFrame();	// UNOFFICIAL 2026-10-18 SpecularLODPasses (likewise before the scene walk)
	PbrPop::SpecFade::BeginFrame();	// UNOFFICIAL 2026-10-18 SpecularFade
	PbrPop::SpecDistance::BeginFrame();	// UNOFFICIAL 2026-10-27 SpecularDistance (before the scene walk builds the objects' passes)
	CharacterObjectReach::BeginFrame();	// UNOFFICIAL 2026-10-23 CharacterObjectReach
	DustDraw::BeginFrame();	// 2026-11-04 dust: which object draws may take it (core/DustDraw.h)
	FoldHighlights::BeginFrame();	// UNOFFICIAL 2026-10-21 FoldHighlights
	LinearScene::BeginFrame(TheRenderManager->device);	// UNOFFICIAL 2026-10-28 LinearScene
	ForwardCloudShadows::BeginFrame(TheRenderManager->device);	// UNOFFICIAL 2026-11-04 ForwardCloudShadows (the clouds' last map, its constants)
	{	// UNOFFICIAL 2026-10-28 CapturedNormals: captured while a reader will use them this frame (SnowAccumulation's CapturedNormals, or
		// [Main.Main.Quality] CapturedNormals: merged into the normals buffer every effect reads)
		SnowAccumulationEffect* snow = TheShaderManager->Effects.SnowAccumulation;
		// UNOFFICIAL 2026-10-31 AlbedoBuffer: its readers (DLSS RR's RRAlbedo 2, AmbientLight's AlbedoBuffer) ask for the capture too (AlbedoWanted)
		CapturedNormals::BeginFrame(TheRenderManager->device, (snow && snow->Enabled && snow->CapturedNormals && snow->ShouldRender()) || CapturedNormals::MergeWanted() || CapturedNormals::AlbedoWanted() || FlashlightDeferred::Wanted());
		DisplaceHeight::BeginFrame();	// UNOFFICIAL 2026-11-01 SameHeight: it needs the draw hook (pass-through outside the main list)
		FlashlightLamp::BeginFrame();	// UNOFFICIAL 2026-11-04: the objects the G-buffer holds, this frame and the last
		if (DisplaceHeight::On) CapturedNormals::Hook(TheRenderManager->device);
		// UNOFFICIAL 2026-11-14 GBufferCensus ([Main.Main.Misc] GBufferCensus, test only; core/GBufferCensus.h): its census frames see
		// every draw through CapturedNormals' draw hooks (pass-through outside the main list), so they go in while it is on
		if (!GBufferCensus::ContextOf) GBufferCensus::ContextOf = []() -> int { return ShaderSplit::CurrentContext; };
		if (!GBufferCensus::EnsureHooks) GBufferCensus::EnsureHooks = [](IDirect3DDevice9* d) { LinearScene::EnsureHooked(d); CapturedNormals::EnsureHooked(d); };
		if (GBufferCensus::BeginFrame(TheRenderManager->device)) CapturedNormals::Hook(TheRenderManager->device);
		// UNOFFICIAL 2026-11-14 MergeCopies ([Main.Main.Performance] MergeCopies, test only; core/MergeCopies.h): its merged draws and checks
		// are made in the innermost of NVR's draw hooks, so they go in while it is on
		if (!MergeCopies::SpecFadeOf) MergeCopies::SpecFadeOf = [](const void* geometry) -> float {
			return PbrPop::SpecFade::Compiled && PbrPop::SpecFade::On ? PbrPop::GameSpecularFade(PbrPop::LitProperty((const NiGeometry*)geometry)) : 1.0f; };
		if (!MergeCopies::DeferredMode) MergeCopies::DeferredMode = []() -> int { return DeferredRenderer::Live ? 2 : 0; };	// (v2: the passes past 0xFC)
		if (!MergeCopies::DeferredPS) MergeCopies::DeferredPS = [](IDirect3DPixelShader9* ps) -> bool { return ps && DeferredRenderer::Handles.count(ps) != 0; };
		if (!MergeCopies::MaterialWOf) MergeCopies::MaterialWOf = [](const void* pass, float& w) -> bool { return MaterialWFor(pass, w, true); };	// (batch 3: c211.w a key part)
		if (MergeCopies::BeginFrame(TheRenderManager->device)) CapturedNormals::Hook(TheRenderManager->device);
		if (!GpuDrivenWorld::SpecFadeOf) GpuDrivenWorld::SpecFadeOf = [](const void* geometry) -> float {
			return PbrPop::SpecFade::Compiled && PbrPop::SpecFade::On ? PbrPop::GameSpecularFade(PbrPop::LitProperty((const NiGeometry*)geometry)) : 1.0f; };
		if (!GpuDrivenWorld::SkipMaterialOf) GpuDrivenWorld::SkipMaterialOf = &GpuWorldSkipMaterial;
		if (!GpuDrivenWorld::QueryMaterialOf) GpuDrivenWorld::QueryMaterialOf = &GpuWorldQueryMaterial;
		if (!GpuDrivenWorld::TouchRmaosOf) GpuDrivenWorld::TouchRmaosOf = &GpuWorldTouchRmaos;
		if (!GpuDrivenWorld::QueryDynamicStateKeyOf) GpuDrivenWorld::QueryDynamicStateKeyOf = &GpuWorldDynamicStateKey;
		if (!GpuDrivenWorld::NoteRigidMotionOf) GpuDrivenWorld::NoteRigidMotionOf = [](NiGeometry* g) { ObjectMotion::NoteRigid(g); };
		if (!GpuDrivenWorld::NoteSkinnedMotionOf) GpuDrivenWorld::NoteSkinnedMotionOf = [](NiGeometry* g, const float* m, UInt32 n) { ObjectMotion::NoteSkinnedMatrices(g, m, n); };
		GpuDrivenWorld::OnFrameStart();
	}
	ObjectMotion::BeginFrame();	// UNOFFICIAL 2026-10-29 ObjectMotion
	ViewModelMotion::BeginFrame();	// UNOFFICIAL 2026-11-21 ViewModelMotion
	GrassShaders::CheckTstg(TheRenderManager->device);	// UNOFFICIAL 2026-11-21 TSTG c248-c249 guard
	// UNOFFICIAL 2026-10-30 [Main.Main.Performance] NvrDxvkMixCheck (core/MixCheck.h): the setup line at the first frame; with the check on
	// (read at launch) its device hooks go in after LinearScene's and CapturedNormals' (theirs run inside them).
	MixCheck::BeginFrame(TheRenderManager->device, TheShaderManager->Effects.ShadowsExteriors && TheShaderManager->Effects.ShadowsExteriors->Settings.ShadowMaps.MSAA);
	FoldFog::BeginFrame();	// UNOFFICIAL 2026-10-27 FoldFog
	PbrPop::ActorPasses::BeginFrame();	// UNOFFICIAL 2026-10-18 ActorsInOnePass (before the scene walk)
#if NVR_TEST_TOOLS
	LampsInOnePass::Census::NewFrame();	// UNOFFICIAL, diagnostic (F10 only)
	PbrPop::SpecLodTest::BeginFrame();	// UNOFFICIAL, test: PbrPopSpecLODEnd
	PbrPop::PopLog::NewFrame();	// UNOFFICIAL, diagnostic: PbrPopLog
	CasterView::BeginFrame();	// UNOFFICIAL 2026-10-28, diagnostic: CasterView
#endif
	// UNOFFICIAL the skin shader (Skin.h): the blur's targets are cleared on the frame's first skin draw; interior faces take
	// SkinShader's own passes while it is in use (Shaders.cpp UpdateFaceGenInteriorFlag: the game's own flag while Vanilla Plus
	// Skin's shaders are in use, so that patch is refreshed every frame whichever is in use).
	if (TheShaderManager->Effects.SkinScattering && TheShaderManager->Shaders.Skin && TheShaderManager->Shaders.Skin->Active())
		TheShaderManager->Effects.SkinScattering->BeginFrame();
	UpdateFaceGenInteriorFlag();
	ShaderSplit::BeginFrame(TheRenderManager->device);
	ScopeOverlay::BeginWorld();	// UNOFFICIAL 2026-11-12 [Main.Main.Scope] FullFrame (core/ScopeOverlay.h): nothing unless it is on and the scope is up
	Render(This, RenderedTexture, Arg2, Arg3);
	ScopeOverlay::EndWorld();
	SkyProjection::Join();	// UNOFFICIAL 2026-11-03 SkyOnWorker: never past the frame it was started in
	BoneMatrixBatch::OnFrameEnd(GpuTimer::Enabled);
	ConstantMapSort::OnFrameEnd(GpuTimer::Enabled);
	ShaderSplit::EndFrame();
	EndPreSceneTimer();
	ReportWorldRender(RenderedTexture, Arg2, Arg3);
	const double renderEnd = CpuTimer::NowMs();
	const double renderMs = renderEnd - renderStart;
	FrameSplit::RenderEnd = (GpuTimer::Enabled || probeActive) ? renderEnd : 0.0;
	if (GpuTimer::Enabled) gameRenderCpuTimer.Add(renderMs);
	if (probeActive) DeepProbe::TickFrameEnd(renderMs);
	CpuSplit::MarkNow(CpuSplit::kRenderEnd);
	RtLampShadows::PaceInteriorFrame(TheRenderManager->device, TheShaderManager->GameState.isExterior);
}

// Set when NVR changes, mid-frame, a TESR_ constant that game shaders read (CheapReflections). Constants
// reach a game shader only in ShaderRecord::SetCT, which runs when the pixel shader CHANGES, so the next
// bind is told that no pixel shader is bound: an NVR shader then uploads even if the game keeps the one
// already bound. Nothing else changes (the game still sets the device shader itself).
static bool ForcePixelConstants = false;
// UNOFFICIAL 2026-11-12 [Main.Main.Scope] OwnCamera: the same for the vertex shader (the camera's matrices live in both). Set with the
// flag above before and after an extra camera's scene (ScopeScene below), whose camera constants differ from the frame's.
static bool ForceVertexConstants = false;

// ReducedQuality CheapReflections: the water reflection map is drawn without the forward sun-shadow
// lookup (TESR_ShadowForwardData.x = 1, the forward path's own off switch) and without terrain parallax
// (TESR_TerrainParallaxData.x = 0), like the game's own reflections. Both are restored, and uploaded
// again on the next bind, when the pass ends.
// UNOFFICIAL: forward sun shadows are always OFF inside the water reflection pass. NVR's object and terrain shaders
// rebuild each pixel's world position from the MAIN camera's inverse matrices (Shadow.hlsl GetShadowWorldPos); the
// reflection is drawn with the mirrored camera, so that position is wrong there and the shadow lookup paints dark
// patches with ragged edges on the reflected carrier, shore and buildings that change with the view (2026-10-07,
// user's clip). Vanilla reflections carry no shadows either. Parallax stays unless CheapReflections is on.
class CheapReflectionScope {
public:
	CheapReflectionScope() {
		ShadowsExteriorEffect* shadows = TheShaderManager->Effects.ShadowsExteriors;
		TerrainShaders* terrain = TheShaderManager->Shaders.Terrain;
		if (!shadows || !terrain) return;
		Forward = &shadows->Constants.ForwardData.x;
		SavedForward = *Forward;
		*Forward = 1.0f;
		if (TheSettingManager->SettingsMain.Main.CheapReflections) {
			Parallax = &terrain->ParallaxConstants.Data.x;
			SavedParallax = *Parallax;
			*Parallax = 0.0f;
			static bool announced = false;
			if (!announced) {
				Logger::Log("UNOFFICIAL cheap reflections: water reflection map drawn without terrain parallax (forward sun shadows are always off there).");
				announced = true;
			}
		}
		ForcePixelConstants = true;
	}
	~CheapReflectionScope() {
		if (!Forward) return;
		*Forward = SavedForward;
		if (Parallax) *Parallax = SavedParallax;
		ForcePixelConstants = true;
	}

private:
	float* Forward = nullptr;
	float* Parallax = nullptr;
	float SavedForward = 0.0f;
	float SavedParallax = 0.0f;
};

// ReducedQuality CheapUnderwaterTerrain decides per pixel from the camera-relative world position, which the terrain
// shader reconstructs with the MAIN camera's matrices. In the water reflection pass (mirrored camera) that position
// is meaningless, so the water line test is switched off (TESR_TerrainParallaxExtraData.w = -FLT_MAX) for the pass.
class UnderwaterTerrainReflectionScope {
public:
	UnderwaterTerrainReflectionScope() {
		TerrainShaders* terrain = TheShaderManager->Shaders.Terrain;
		if (!TheSettingManager->SettingsMain.Main.CheapUnderwaterTerrain || !terrain) return;
		Waterline = &terrain->ParallaxConstants.ExtraData.w;
		Saved = *Waterline;
		*Waterline = -FLT_MAX;
		ForcePixelConstants = true;
	}
	~UnderwaterTerrainReflectionScope() {
		if (!Waterline) return;
		*Waterline = Saved;
		ForcePixelConstants = true;
	}

private:
	float* Waterline = nullptr;
	float Saved = 0.0f;
};

// Water reflection probe v5, the "reflection lab" (diagnostic, P54 -> v4 2026-10-06 -> v5 2026-10-07). The game draws the
// water reflection map with its own camera inside RenderReflections, and the water shaders look the map up as if that
// camera were an exact mirror of the main one. Looking level or up, the far LOD buildings drop out of the map and
// terrain that lies below the water (the LOD push-down walls) is drawn, so the water-height clip plane is not doing
// what it should for those draws. After an NVR screenshot (ScreenshotKey) the next three reflection passes are recorded,
// one per mode: m0 as the game draws it, m1 with the user clip plane forced OFF at every bind, m2 with the clip plane
// rebuilt by NVR at every bind from the device's own view/projection and the camera-translate global (the game's
// SetClipPlane formula). Each mode saves the final map ("<shot> reflection mK.png"), the map before every bind into it
// ("<shot> reflection mK stage NN <shader>.png") and, for m0, the water depth map. The log gets, per bind: shaders,
// object transform, render target, clip plane and enable, depth/stencil/blend state, c0-c19, the camera globals, the
// plane rebuilt by NVR against the game's, how far c0-c3 is from (object world * view' * projection), and the number of
// draw calls and primitives the run issued. Every SetClipPlane call and every change of D3DRS_CLIPPLANEENABLE in the
// recorded frames is logged with the camera globals and the device view translation at that moment.
//
// RESULT (2026-10-07 05:53, TTW shore, level view): m0 draws the LOD objects (8 calls, 30k triangles) and every pixel of
// them is clipped; m1 shows them all; m2 shows the correct reflection (buildings, far shore, no below-water walls) with a
// plane that differs from the game's by 3e-5. The game's plane value is right at every draw; it is SET once at the start
// of the pass (TESWaterSystem::SetClipPlane, before the pass binds any vertex shader) and the driver misapplies it to the
// later programmable draws. Re-issuing the same plane 0 once the pass's shaders are bound makes it take. That is the fix:
// [Main.Main.Water] ReflectionClipFix (default true) re-sets clip plane 0, unchanged, at every bind of the reflection
// context where it is enabled (before and after the game binds the pass's shaders). m2 now does the same.
extern char LastScreenshotBase[MAX_PATH];
extern char LastScreenshotName[80];
extern bool ScreenshotTakenThisFrame;

namespace ReflectionProbe {
	enum { ModeAsIs = 0, ModeNoClip = 1, ModeReplane = 2, ModeCount = 3 };
	static const int MaxDrawn = 96, MaxStages = 16, MaxPlaneEvents = 48;

	struct CameraShot {
		bool valid = false;
		NiPoint3 pos = {};
		float rot[3][3] = {};
		NiFrustum frustum;
	};
	struct PassShot {
		bool valid = false;
		D3DVIEWPORT9 viewport = {};
		D3DSURFACE_DESC target = {};
		D3DXMATRIX view, proj;
		HRESULT viewHr = E_FAIL, projHr = E_FAIL;
		CameraShot scene, hook;
		NiPoint3 worldTranslate = {}, location = {};  // the game's camera globals the pass renders relative to
		char geometry[64] = {};
		NiPoint3 geometryPos = {};
		DWORD clipEnable = 0, cullMode = 0, zFunc = 0, zEnable = 0;
		float clip[2][4] = {};
	};
	// Every bind in the recorded reflection context.
	struct DrawnObject {
		char name[48]; char shader[24]; char vshader[24];
		NiPoint3 pos; float rot[3][3]; float scale; float radius;
		bool intoMap;
		DWORD clipEnable; float clip0[4], clip1[4];
		DWORD stencil, zEnable, zFunc, zWrite, blend, cull, colorWrite;
		float vs[20][4];                 // vertex constants c0-c19 (c0-c3 ModelViewProj, c8-c11 ObjToCubeSpace, c12 HighDetailRange, c19 GeomorphParams)
		NiPoint3 worldTranslate, location;
		float viewRow4[3];               // the device view's translation row at the bind
		bool viewChanged, projChanged;   // against the pass's first bind
		unsigned long draws, prims;      // draw counters at the bind (the run's own count is the next bind's minus this)
		int stage;
		float rebuilt[4]; float rebuiltDiff; bool replaned, unclipped;
		float mvpDiff, mvpScale;         // c0-c3 against transpose(world * view' * proj): max abs difference, max abs entry
	};
	struct PlaneEvent {                  // a SetClipPlane call or a D3DRS_CLIPPLANEENABLE change in the recorded frames
		bool enableChange; DWORD index; DWORD value; float plane[4];
		NiPoint3 worldTranslate, location; float viewRow4[3]; float proj43; int bindsSoFar; unsigned char context;
	};
	static DrawnObject Drawn[MaxDrawn];
	static PlaneEvent Events[MaxPlaneEvents];
	static int DrawnCount = 0, DrawnTotal = 0, StageCount = 0, EventCount = 0, EventTotal = 0;
	// Every object drawn in the recorded reflection context (RenderPassStandard/Skinned hooks): count, skinned count,
	// and the first names tagged with the bind they were drawn under ("name@bind", "*" = skinned).
	static int ObjTotal = 0, ObjSkinnedTotal = 0, ObjListed = 0;
	static char ObjList[6144];
	static unsigned long EndDraws = 0, EndPrims = 0;
	static bool DrawnDone = false;  // one reflection pass only: set once the world pass follows a recorded one
	static PassShot Shots[2];  // 0: world scene, 1: reflections
	static IDirect3DSurface9* ReflectionTarget = nullptr;
	static NiCamera* HookCamera = nullptr;  // the camera the game passed to RenderReflections
	static int ArmedFrames = 0, Mode = 0;
	static char Base[MAX_PATH], Name[80], Suffix[16];
	static const UInt32 WorldReflectionMapPtr = 0x011C7AD4;  // PlaceableWaterGroup::spWorldReflectionMap
	static const UInt32 DepthMapPtr = 0x011C7B68;            // PlaceableWaterGroup::spDepthMap

	// ---- device vtable hooks: draw counters (always, cheap), SetClipPlane and clip-enable events (recorded frames) ----
	typedef HRESULT (STDMETHODCALLTYPE* DrawIndexedFn)(IDirect3DDevice9*, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
	typedef HRESULT (STDMETHODCALLTYPE* DrawPrimFn)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, UINT);
	typedef HRESULT (STDMETHODCALLTYPE* SetClipPlaneFn)(IDirect3DDevice9*, DWORD, CONST float*);
	typedef HRESULT (STDMETHODCALLTYPE* SetRenderStateFn)(IDirect3DDevice9*, D3DRENDERSTATETYPE, DWORD);
	static DrawIndexedFn OrigDrawIndexed = nullptr;
	static DrawPrimFn OrigDrawPrim = nullptr;
	static SetClipPlaneFn OrigSetClipPlane = nullptr;
	static SetRenderStateFn OrigSetRenderState = nullptr;
	static unsigned long DrawCalls = 0, DrawPrims = 0;
	static bool InsideOwnCall = false;

	static void NoteEvent(IDirect3DDevice9* device, bool enableChange, DWORD index, DWORD value, const float* plane) {
		EventTotal++;
		if (EventCount >= MaxPlaneEvents) return;
		PlaneEvent& e = Events[EventCount++];
		e.enableChange = enableChange; e.index = index; e.value = value;
		if (plane) memcpy(e.plane, plane, sizeof(e.plane)); else memset(e.plane, 0, sizeof(e.plane));
		e.worldTranslate = *Pointers::Generic::CameraWorldTranslate;
		e.location = *Pointers::Generic::CameraLocation;
		D3DXMATRIX view, proj;
		if (SUCCEEDED(device->GetTransform(D3DTS_VIEW, &view))) { e.viewRow4[0] = view._41; e.viewRow4[1] = view._42; e.viewRow4[2] = view._43; }
		else e.viewRow4[0] = e.viewRow4[1] = e.viewRow4[2] = 0.0f;
		e.proj43 = SUCCEEDED(device->GetTransform(D3DTS_PROJECTION, &proj)) ? proj._43 : 0.0f;
		e.bindsSoFar = DrawnTotal;
		e.context = ShaderSplit::CurrentContext;
	}
	static HRESULT STDMETHODCALLTYPE MyDrawIndexed(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, INT b, UINT mn, UINT nv, UINT si, UINT pc) {
		DrawCalls++; DrawPrims += pc;
		return OrigDrawIndexed(d, t, b, mn, nv, si, pc);
	}
	static HRESULT STDMETHODCALLTYPE MyDrawPrim(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT sv, UINT pc) {
		DrawCalls++; DrawPrims += pc;
		return OrigDrawPrim(d, t, sv, pc);
	}
	static HRESULT STDMETHODCALLTYPE MySetClipPlane(IDirect3DDevice9* d, DWORD index, CONST float* plane) {
		if (ArmedFrames && !InsideOwnCall) NoteEvent(d, false, index, 0, plane);
		return OrigSetClipPlane(d, index, plane);
	}
	static HRESULT STDMETHODCALLTYPE MySetRenderState(IDirect3DDevice9* d, D3DRENDERSTATETYPE state, DWORD value) {
		if (state == D3DRS_CLIPPLANEENABLE && ArmedFrames && !InsideOwnCall) NoteEvent(d, true, 0, value, nullptr);
		return OrigSetRenderState(d, state, value);
	}
	static void InstallDeviceHooks(IDirect3DDevice9* device) {
		if (OrigDrawIndexed || !device) return;
		void** vtable = *(void***)device;
		DWORD old;
		if (!VirtualProtect(&vtable[55], 28 * sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) {
			Logger::Log("UNOFFICIAL reflection probe: device vtable not writable, no draw counts or plane events");
			return;
		}
		OrigSetClipPlane = (SetClipPlaneFn)vtable[55];
		OrigSetRenderState = (SetRenderStateFn)vtable[57];
		OrigDrawPrim = (DrawPrimFn)vtable[81];
		OrigDrawIndexed = (DrawIndexedFn)vtable[82];
		vtable[55] = (void*)&MySetClipPlane;
		vtable[57] = (void*)&MySetRenderState;
		vtable[81] = (void*)&MyDrawPrim;
		vtable[82] = (void*)&MyDrawIndexed;
		VirtualProtect(&vtable[55], 28 * sizeof(void*), old, &old);
		Logger::Log("UNOFFICIAL reflection probe: device hooks installed (draw counters, clip plane events)");
	}

	// ---- the game's clip plane maths (TESWaterSystem::SetClipPlane 0x4ECEF0) ----
	// World -> clip as the game builds it: the device view (rotation only; the engine renders relative to the camera)
	// with its translation row rebuilt from the camera-translate global, times the device projection.
	static bool WorldToClip(IDirect3DDevice9* device, D3DXMATRIX& out, D3DXMATRIX* viewOut = nullptr, D3DXMATRIX* projOut = nullptr) {
		D3DXMATRIX view, proj;
		if (FAILED(device->GetTransform(D3DTS_VIEW, &view)) || FAILED(device->GetTransform(D3DTS_PROJECTION, &proj))) return false;
		const NiPoint3 t = *Pointers::Generic::CameraWorldTranslate;
		view._41 = -(view._11 * t.x + view._21 * t.y + view._31 * t.z);
		view._42 = -(view._12 * t.x + view._22 * t.y + view._32 * t.z);
		view._43 = -(view._13 * t.x + view._23 * t.y + view._33 * t.z);
		out = view * proj;
		if (viewOut) *viewOut = view;
		if (projOut) *projOut = proj;
		return true;
	}
	// plane_clip = normalize(plane_world) * transpose(inverse(worldToClip))   (D3DXPlaneTransform: out = p * M)
	static void PlaneToClip(const D3DXPLANE& world, const D3DXMATRIX& worldToClip, D3DXPLANE& clip) {
		D3DXMATRIX inv, m;
		D3DXMatrixInverse(&inv, NULL, &worldToClip);
		D3DXMatrixTranspose(&m, &inv);
		D3DXPLANE n;
		D3DXPlaneNormalize(&n, &world);
		D3DXPlaneTransform(&clip, &n, &m);
	}
	// the inverse: plane_world = plane_clip * transpose(worldToClip)
	static void PlaneToWorld(const D3DXPLANE& clip, const D3DXMATRIX& worldToClip, D3DXPLANE& world) {
		D3DXMATRIX tr;
		D3DXMatrixTranspose(&tr, &worldToClip);
		D3DXPlaneTransform(&world, &clip, &tr);
		D3DXPlaneNormalize(&world, &world);
	}
	static float PlaneDiff(const float* a, const float* b) {
		float d = 0.0f;
		for (int i = 0; i < 4; i++) d = max(d, fabsf(a[i] - b[i]));
		return d;
	}

	// The world plane behind the game's current clip plane 0, re-derived whenever the game sets a new plane
	// (world reflection, sky reflection and the depth pass each set their own).
	static float LastGamePlane[4] = {};
	static D3DXPLANE PassWorldPlane;
	static bool PassWorldPlaneValid = false;
	static int PassWorldPlaneDerivations = 0;

	// For the log only: the game's clip plane 0 as a world plane (derived when the game sets a new plane) and the same
	// plane rebuilt with the device's current transforms, against the game's. Only while plane 0 is enabled, so the
	// image-space binds (other transforms) never feed the derivation.
	static void Rebuild(IDirect3DDevice9* device, DWORD clipEnable, float* rebuilt, float* diff) {
		memset(rebuilt, 0, 4 * sizeof(float)); *diff = -1.0f;
		if (!(clipEnable & 1)) return;
		float gamePlane[4];
		if (FAILED(device->GetClipPlane(0, gamePlane))) return;
		D3DXMATRIX worldToClip;
		if (!WorldToClip(device, worldToClip)) return;
		if (!PassWorldPlaneValid || memcmp(gamePlane, LastGamePlane, sizeof(gamePlane)) != 0) {
			PlaneToWorld(*(const D3DXPLANE*)gamePlane, worldToClip, PassWorldPlane);
			memcpy(LastGamePlane, gamePlane, sizeof(gamePlane));
			PassWorldPlaneValid = true;
			PassWorldPlaneDerivations++;
		}
		D3DXPLANE clip;
		PlaneToClip(PassWorldPlane, worldToClip, clip);
		memcpy(rebuilt, &clip, sizeof(D3DXPLANE));
		*diff = PlaneDiff((const float*)&clip, gamePlane);
	}

	// THE FIX: re-issue clip plane 0, unchanged, while the pass's shaders are bound. Returns true when it was re-set.
	static bool TouchPlane(IDirect3DDevice9* device) {
		DWORD clipEnable = 0;
		if (FAILED(device->GetRenderState(D3DRS_CLIPPLANEENABLE, &clipEnable)) || !(clipEnable & 1)) return false;
		float plane[4];
		if (FAILED(device->GetClipPlane(0, plane))) return false;
		InsideOwnCall = true;
		const bool ok = SUCCEEDED(device->SetClipPlane(0, plane));
		InsideOwnCall = false;
		return ok;
	}

	static void Copy(CameraShot& shot, NiCamera* camera) {
		if (!camera) return;
		shot.pos = camera->m_worldTransform.pos;
		memcpy(shot.rot, camera->m_worldTransform.rot.data, sizeof(shot.rot));
		shot.frustum = camera->Frustum;
		shot.valid = true;
	}

	static void SafeName(char* out, size_t size, const char* in) {
		size_t i = 0;
		for (; in && in[i] && i + 1 < size; i++) out[i] = (isalnum((unsigned char)in[i]) || in[i] == '.' || in[i] == '_') ? in[i] : '_';
		out[i] = 0;
	}

	// c0-c3 against transpose(objectWorld * view' * proj), where view' carries the translation from the global.
	static void CheckModelViewProj(DrawnObject& d, IDirect3DDevice9* device, NiGeometry* geometry) {
		d.mvpDiff = d.mvpScale = -1.0f;
		if (!geometry) return;
		D3DXMATRIX worldToClip;
		if (!WorldToClip(device, worldToClip)) return;
		const NiTransform& w = geometry->m_worldTransform;
		D3DXMATRIX model;
		D3DXMatrixIdentity(&model);
		for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) model.m[i][j] = w.scale * w.rot.data[j][i];
		model._41 = w.pos.x; model._42 = w.pos.y; model._43 = w.pos.z;
		const D3DXMATRIX mvp = model * worldToClip;
		float diff = 0.0f, scale = 0.0f;
		for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) {
			const float expected = mvp.m[c][r];  // the game uploads the transpose (row_major float4x4, mul(M, v))
			diff = max(diff, fabsf(d.vs[r][c] - expected));
			scale = max(scale, fabsf(expected));
		}
		d.mvpDiff = diff; d.mvpScale = scale;
	}

	static bool FixOn() { return TheSettingManager->SettingsMain.Main.ReflectionClipFix; }

	// One object about to be drawn (BSBatchRenderer::RenderPassImmediately, through NVR's RenderPassStandard/Skinned hooks).
	static void OnObject(const void* pass, bool skinned) {
		if (!ArmedFrames || DrawnDone || !pass || ShaderSplit::CurrentContext != ShaderSplit::Reflections) return;
		ObjTotal++;
		if (skinned) ObjSkinnedTotal++;
		if (ObjListed >= 120) return;
		const NiGeometry* geometry = *(NiGeometry* const*)pass;
		const char* name = geometry && geometry->m_pcName ? geometry->m_pcName : "(none)";
		const size_t used = strlen(ObjList);
		if (used + strlen(name) + 16 >= sizeof(ObjList)) return;
		sprintf_s(ObjList + used, sizeof(ObjList) - used, "%s%s%s@%d", used ? ", " : "", skinned ? "*" : "", name, DrawnTotal - 1);
		ObjListed++;
	}

	// After the game bound the pass's shaders (SetShadersHook, after the original SetShaders): the fix's second touch.
	static void AfterBind() {
		if (ShaderSplit::CurrentContext != ShaderSplit::Reflections) return;
		if (!FixOn() && !(ArmedFrames && Mode == ModeReplane)) return;
		IDirect3DDevice9* device = TheRenderManager->device;
		if (device) TouchPlane(device);
	}

	static void OnBind(NiGeometry* geometry, const char* pixelShader, const char* vertexShader) {
		const unsigned char context = ShaderSplit::CurrentContext;
		IDirect3DDevice9* device = TheRenderManager->device;
		if (context != ShaderSplit::Reflections) PassWorldPlaneValid = false;
		if (!ArmedFrames) {
			if (context == ShaderSplit::Reflections && FixOn() && device) TouchPlane(device);
			return;
		}
		const int slot = context == ShaderSplit::World ? 0 : context == ShaderSplit::Reflections ? 1 : -1;
		if (slot == 0 && Shots[1].valid && !DrawnDone) { DrawnDone = true; EndDraws = DrawCalls; EndPrims = DrawPrims; }
		if (slot < 0) return;
		if (!Shots[slot].valid) {
			PassShot& s = Shots[slot];
			device->GetViewport(&s.viewport);
			IDirect3DSurface9* target = nullptr;
			if (SUCCEEDED(device->GetRenderTarget(0, &target)) && target) {
				target->GetDesc(&s.target);
				if (slot == 1) { if (ReflectionTarget) ReflectionTarget->Release(); ReflectionTarget = target; }
				else target->Release();
			}
			s.viewHr = device->GetTransform(D3DTS_VIEW, &s.view);
			s.projHr = device->GetTransform(D3DTS_PROJECTION, &s.proj);
			Copy(s.scene, WorldSceneGraph ? WorldSceneGraph->camera : nullptr);
			if (slot == 1) Copy(s.hook, HookCamera);
			device->GetRenderState(D3DRS_CLIPPLANEENABLE, &s.clipEnable);
			device->GetRenderState(D3DRS_CULLMODE, &s.cullMode);
			device->GetRenderState(D3DRS_ZFUNC, &s.zFunc);
			device->GetRenderState(D3DRS_ZENABLE, &s.zEnable);
			for (DWORD i = 0; i < 2; i++) if (FAILED(device->GetClipPlane(i, s.clip[i]))) memset(s.clip[i], 0, sizeof(s.clip[i]));
			s.worldTranslate = *Pointers::Generic::CameraWorldTranslate;
			s.location = *Pointers::Generic::CameraLocation;
			if (geometry) {
				strncpy_s(s.geometry, geometry->m_pcName ? geometry->m_pcName : "(no name)", _TRUNCATE);
				s.geometryPos = geometry->m_worldTransform.pos;
			}
			s.valid = true;
		}
		if (slot != 1 || DrawnDone) return;
		DrawnTotal++;
		if (DrawnCount >= MaxDrawn) return;
		DrawnObject& d = Drawn[DrawnCount++];
		memset(&d, 0, sizeof(d));
		strncpy_s(d.name, geometry && geometry->m_pcName ? geometry->m_pcName : "(none)", _TRUNCATE);
		strncpy_s(d.shader, pixelShader ? pixelShader : "(none)", _TRUNCATE);
		strncpy_s(d.vshader, vertexShader ? vertexShader : "(none)", _TRUNCATE);
		if (geometry) {
			d.pos = geometry->m_worldTransform.pos;
			memcpy(d.rot, geometry->m_worldTransform.rot.data, sizeof(d.rot));
			d.scale = geometry->m_worldTransform.scale;
			NiBound* bound = geometry->GetWorldBound();
			d.radius = bound ? bound->Radius : 0.0f;
		}
		device->GetRenderState(D3DRS_CLIPPLANEENABLE, &d.clipEnable);
		if (FAILED(device->GetClipPlane(0, d.clip0))) memset(d.clip0, 0, sizeof(d.clip0));
		if (FAILED(device->GetClipPlane(1, d.clip1))) memset(d.clip1, 0, sizeof(d.clip1));
		device->GetRenderState(D3DRS_STENCILENABLE, &d.stencil);
		device->GetRenderState(D3DRS_ZENABLE, &d.zEnable);
		device->GetRenderState(D3DRS_ZFUNC, &d.zFunc);
		device->GetRenderState(D3DRS_ZWRITEENABLE, &d.zWrite);
		device->GetRenderState(D3DRS_ALPHABLENDENABLE, &d.blend);
		device->GetRenderState(D3DRS_CULLMODE, &d.cull);
		device->GetRenderState(D3DRS_COLORWRITEENABLE, &d.colorWrite);
		if (FAILED(device->GetVertexShaderConstantF(0, &d.vs[0][0], 20))) memset(d.vs, 0, sizeof(d.vs));
		d.worldTranslate = *Pointers::Generic::CameraWorldTranslate;
		d.location = *Pointers::Generic::CameraLocation;
		D3DXMATRIX view, proj;
		if (SUCCEEDED(device->GetTransform(D3DTS_VIEW, &view))) {
			d.viewRow4[0] = view._41; d.viewRow4[1] = view._42; d.viewRow4[2] = view._43;
			d.viewChanged = memcmp(&view, &Shots[1].view, sizeof(view)) != 0;
		}
		if (SUCCEEDED(device->GetTransform(D3DTS_PROJECTION, &proj))) d.projChanged = memcmp(&proj, &Shots[1].proj, sizeof(proj)) != 0;
		d.draws = DrawCalls; d.prims = DrawPrims;
		d.stage = -1;
		IDirect3DSurface9* target = nullptr;
		if (SUCCEEDED(device->GetRenderTarget(0, &target)) && target) {
			d.intoMap = target == ReflectionTarget;
			target->Release();
		}
		CheckModelViewProj(d, device, geometry);
		Rebuild(device, d.clipEnable, d.rebuilt, &d.rebuiltDiff);  // for the log only
		if (Mode == ModeReplane || FixOn()) d.replaned = TouchPlane(device);
		if (Mode == ModeNoClip && (d.clipEnable & 1)) {
			InsideOwnCall = true;
			d.unclipped = SUCCEEDED(device->SetRenderState(D3DRS_CLIPPLANEENABLE, 0));
			InsideOwnCall = false;
		}
		// What the reflection map holds before this bind's draws (stage 0: just cleared).
		if (d.intoMap && StageCount < MaxStages && ReflectionTarget) {
			char shader[24], file[MAX_PATH];
			SafeName(shader, sizeof(shader), d.shader);
			sprintf_s(file, "%s reflection%s stage %02d %s.png", Base, Suffix, StageCount, shader);
			if (SUCCEEDED(D3DXSaveSurfaceToFileA(file, D3DXIFF_PNG, ReflectionTarget, NULL, NULL))) d.stage = StageCount;
			StageCount++;
		}
	}

	static void LogCamera(const char* label, const CameraShot& c) {
		if (!c.valid) { Logger::Log("UNOFFICIAL reflection probe   %s: none", label); return; }
		// NVR's convention (RenderManager::SetupSceneCamera): columns 0, 1, 2 are forward, up, right.
		const float fx = c.rot[0][0], fy = c.rot[1][0], fz = c.rot[2][0];
		Logger::Log("UNOFFICIAL reflection probe   %s: pos %.1f %.1f %.1f | forward %.4f %.4f %.4f (pitch %.2f deg) | up %.4f %.4f %.4f | right %.4f %.4f %.4f | frustum L %.4f R %.4f T %.4f B %.4f N %.2f F %.0f",
			label, c.pos.x, c.pos.y, c.pos.z, fx, fy, fz, D3DXToDegree(asinf(max(-1.0f, min(1.0f, fz)))),
			c.rot[0][1], c.rot[1][1], c.rot[2][1], c.rot[0][2], c.rot[1][2], c.rot[2][2],
			c.frustum.Left, c.frustum.Right, c.frustum.Top, c.frustum.Bottom, c.frustum.Near, c.frustum.Far);
	}

	static void LogPass(const char* label, const PassShot& s) {
		if (!s.valid) { Logger::Log("UNOFFICIAL reflection probe %s: not drawn in the recorded frames", label); return; }
		Logger::Log("UNOFFICIAL reflection probe %s: target %ux%u format %u, viewport %lu %lu %lux%lu depth %.2f-%.2f",
			label, s.target.Width, s.target.Height, (unsigned)s.target.Format, s.viewport.X, s.viewport.Y, s.viewport.Width, s.viewport.Height, s.viewport.MinZ, s.viewport.MaxZ);
		if (SUCCEEDED(s.viewHr)) {
			const D3DXMATRIX& v = s.view;
			Logger::Log("UNOFFICIAL reflection probe   D3D view: %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.1f %.1f %.1f %.4f",
				v._11, v._12, v._13, v._14, v._21, v._22, v._23, v._24, v._31, v._32, v._33, v._34, v._41, v._42, v._43, v._44);
		}
		else Logger::Log("UNOFFICIAL reflection probe   D3D view: not available (hr %08lX)", (unsigned long)s.viewHr);
		if (SUCCEEDED(s.projHr)) {
			const D3DXMATRIX& p = s.proj;
			Logger::Log("UNOFFICIAL reflection probe   D3D projection: %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.6f %.4f | %.4f %.4f %.4f %.4f",
				p._11, p._12, p._13, p._14, p._21, p._22, p._23, p._24, p._31, p._32, p._33, p._34, p._41, p._42, p._43, p._44);
		}
		else Logger::Log("UNOFFICIAL reflection probe   D3D projection: not available (hr %08lX)", (unsigned long)s.projHr);
		LogCamera("scene camera", s.scene);
		if (&s == &Shots[1]) LogCamera("camera passed to RenderReflections", s.hook);
		Logger::Log("UNOFFICIAL reflection probe   game camera globals: world translate %.1f %.1f %.1f, location %.1f %.1f %.1f | first geometry '%s' at %.1f %.1f %.1f",
			s.worldTranslate.x, s.worldTranslate.y, s.worldTranslate.z, s.location.x, s.location.y, s.location.z,
			s.geometry, s.geometryPos.x, s.geometryPos.y, s.geometryPos.z);
		Logger::Log("UNOFFICIAL reflection probe   states: clip planes enabled 0x%lX, plane 0 %.6f %.6f %.6f %.6f, plane 1 %.6f %.6f %.6f %.6f | cull %lu, zfunc %lu, zenable %lu, engine Z clear %.1f",
			s.clipEnable, s.clip[0][0], s.clip[0][1], s.clip[0][2], s.clip[0][3], s.clip[1][0], s.clip[1][1], s.clip[1][2], s.clip[1][3],
			s.cullMode, s.zFunc, s.zEnable, NiDX9Renderer::GetSingleton()->m_fZClear);
	}

	static void LogDrawn() {
		Logger::Log("UNOFFICIAL reflection probe: %d binds in the recorded reflection context (first %d listed; 'map' = draws into the reflection map; draws/prims = this run's; mvp diff = c0-c3 against transpose(object world * view' * projection), scale = largest entry)",
			DrawnTotal, DrawnCount);
		for (int i = 0; i < DrawnCount; i++) {
			const DrawnObject& d = Drawn[i];
			const unsigned long nextDraws = i + 1 < DrawnCount ? Drawn[i + 1].draws : EndDraws;
			const unsigned long nextPrims = i + 1 < DrawnCount ? Drawn[i + 1].prims : EndPrims;
			Logger::Log("UNOFFICIAL reflection probe   drawn %2d: '%s' (ps %s, vs %s) at %.1f %.1f %.1f scale %.3f r %.0f | %s | clip 0x%lX plane0 %.6f %.6f %.6f %.6f%s%s | rebuilt %.6f %.6f %.6f %.6f (diff %.6f)%s | z en %lu func %lu write %lu, stencil %lu, blend %lu, cull %lu, cw 0x%lX | draws %lu prims %lu | stage %d | mvp diff %.4g of %.4g",
				i, d.name, d.shader, d.vshader, d.pos.x, d.pos.y, d.pos.z, d.scale, d.radius, d.intoMap ? "map" : "other target",
				d.clipEnable, d.clip0[0], d.clip0[1], d.clip0[2], d.clip0[3], d.unclipped ? " [FORCED OFF]" : "", d.replaned ? " [RE-SET]" : "",
				d.rebuilt[0], d.rebuilt[1], d.rebuilt[2], d.rebuilt[3], d.rebuiltDiff, (d.clip1[0] != 0.0f || d.clip1[1] != 0.0f || d.clip1[2] != 0.0f) ? " (plane1 set)" : "",
				d.zEnable, d.zFunc, d.zWrite, d.stencil, d.blend, d.cull, d.colorWrite,
				nextDraws >= d.draws ? nextDraws - d.draws : 0UL, nextPrims >= d.prims ? nextPrims - d.prims : 0UL, d.stage, d.mvpDiff, d.mvpScale);
			Logger::Log("UNOFFICIAL reflection probe              globals wt %.1f %.1f %.1f loc %.1f %.1f %.1f | view row4 %.1f %.1f %.1f%s%s | c0-c3 %.5g %.5g %.5g %.5g | %.5g %.5g %.5g %.5g | %.5g %.5g %.5g %.5g | %.5g %.5g %.5g %.5g",
				d.worldTranslate.x, d.worldTranslate.y, d.worldTranslate.z, d.location.x, d.location.y, d.location.z,
				d.viewRow4[0], d.viewRow4[1], d.viewRow4[2], d.viewChanged ? " VIEW CHANGED" : "", d.projChanged ? " PROJ CHANGED" : "",
				d.vs[0][0], d.vs[0][1], d.vs[0][2], d.vs[0][3], d.vs[1][0], d.vs[1][1], d.vs[1][2], d.vs[1][3],
				d.vs[2][0], d.vs[2][1], d.vs[2][2], d.vs[2][3], d.vs[3][0], d.vs[3][1], d.vs[3][2], d.vs[3][3]);
			if (!strncmp(d.shader, "SLS", 3) || !strncmp(d.vshader, "SLS", 3))
				Logger::Log("UNOFFICIAL reflection probe              c8-c11 %.4g %.4g %.4g %.4g | %.4g %.4g %.4g %.4g | %.4g %.4g %.4g %.4g | %.4g %.4g %.4g %.4g | c12 %.4g %.4g %.4g %.4g | c14 %.4g %.4g %.4g %.4g | c16 %.4g %.4g %.4g %.4g | c19 %.4g %.4g %.4g %.4g",
					d.vs[8][0], d.vs[8][1], d.vs[8][2], d.vs[8][3], d.vs[9][0], d.vs[9][1], d.vs[9][2], d.vs[9][3], d.vs[10][0], d.vs[10][1], d.vs[10][2], d.vs[10][3], d.vs[11][0], d.vs[11][1], d.vs[11][2], d.vs[11][3],
					d.vs[12][0], d.vs[12][1], d.vs[12][2], d.vs[12][3], d.vs[14][0], d.vs[14][1], d.vs[14][2], d.vs[14][3], d.vs[16][0], d.vs[16][1], d.vs[16][2], d.vs[16][3], d.vs[19][0], d.vs[19][1], d.vs[19][2], d.vs[19][3]);
		}
		Logger::Log("UNOFFICIAL reflection probe: world plane derived from the game's clip plane: %.6f %.6f %.6f %.3f (height %.2f if horizontal; %d derivations in this capture)",
			PassWorldPlane.a, PassWorldPlane.b, PassWorldPlane.c, PassWorldPlane.d, PassWorldPlane.c != 0.0f ? -PassWorldPlane.d / PassWorldPlane.c : 0.0f, PassWorldPlaneDerivations);
	}

	static void LogEvents() {
		Logger::Log("UNOFFICIAL reflection probe: %d clip plane events in the recorded frames (first %d listed; 'after N binds' counts binds of the reflection context)", EventTotal, EventCount);
		for (int i = 0; i < EventCount; i++) {
			const PlaneEvent& e = Events[i];
			if (e.enableChange)
				Logger::Log("UNOFFICIAL reflection probe   event %2d: CLIPPLANEENABLE = 0x%lX | context %u after %d binds | globals wt %.1f %.1f %.1f loc %.1f %.1f %.1f | view row4 %.1f %.1f %.1f | proj _43 %.4f",
					i, e.value, (unsigned)e.context, e.bindsSoFar, e.worldTranslate.x, e.worldTranslate.y, e.worldTranslate.z, e.location.x, e.location.y, e.location.z, e.viewRow4[0], e.viewRow4[1], e.viewRow4[2], e.proj43);
			else
				Logger::Log("UNOFFICIAL reflection probe   event %2d: SetClipPlane(%lu) %.6f %.6f %.6f %.6f | context %u after %d binds | globals wt %.1f %.1f %.1f loc %.1f %.1f %.1f | view row4 %.1f %.1f %.1f | proj _43 %.4f",
					i, e.index, e.plane[0], e.plane[1], e.plane[2], e.plane[3], (unsigned)e.context, e.bindsSoFar, e.worldTranslate.x, e.worldTranslate.y, e.worldTranslate.z, e.location.x, e.location.y, e.location.z, e.viewRow4[0], e.viewRow4[1], e.viewRow4[2], e.proj43);
		}
	}

	// Which water planes the game knows, and their heights: the reflection must be mirrored about the one in view.
	static void LogWater() {
		if (!Player || !Player->parentCell) return;
		TESWaterForm* form = nullptr;
		const float chosen = (Tes && WorldSceneGraph) ? Tes->GetWaterHeight(Player, WorldSceneGraph, &form) : 0.0f;
		Logger::Log("UNOFFICIAL reflection probe water: player z %.1f, cell water height %.1f, Vegas Shaders' GetWaterHeight %.1f",
			Player->pos.z, Player->parentCell->GetWaterHeight(), chosen);
		WaterManager* water = Tes ? Tes->waterManager : nullptr;
		if (!water) return;
		Logger::Log("UNOFFICIAL reflection probe water manager: groups %u, unk24 %.3f, unk38 %.3f, unk98 %.3f, unk34 %u, unk9C %u",
			water->waterGroups.count, water->unk24, water->unk38, water->unk98, (unsigned)water->unk34, (unsigned)water->unk9C);
		DNode<WaterGroup>* node = water->waterGroups.first;
		for (UInt32 i = 0; node && i < water->waterGroups.count && i < 8; i++, node = node->next) {
			WaterGroup* group = node->data;
			if (!group) continue;
			char planes[256] = "";
			DNode<TESObjectREFR>* plane = group->waterPlanes.first;
			for (UInt32 j = 0; plane && j < group->waterPlanes.count && j < 4; j++, plane = plane->next) {
				NiNode* planeNode = plane->data ? plane->data->GetNode() : nullptr;
				NiBound* bound = planeNode ? planeNode->GetWorldBound() : nullptr;
				char entry[64];
				if (bound) sprintf_s(entry, " [z %.1f r %.0f]", bound->Center.z, bound->Radius);
				else strcpy_s(entry, " [no node]");
				strcat_s(planes, entry);
			}
			Logger::Log("UNOFFICIAL reflection probe water group %u: vector04 %.3f %.3f %.3f %.1f | vector14 %.3f %.3f %.3f %.1f | %u planes%s | bytes %u %u %u %u %u",
				i, group->vector04.x, group->vector04.y, group->vector04.z, group->vector04.w,
				group->vector14.x, group->vector14.y, group->vector14.z, group->vector14.w,
				group->waterPlanes.count, planes, group->byte5C, group->byte5D, group->byte5E, group->byte5F, group->byte60);
		}
	}

	// The game's own reflection map and water depth (refraction) map: their D3D surfaces, whether either is the target
	// the reflection pass drew into (aliasing would let the depth pass draw over the reflection), and the depth map.
	static IDirect3DSurface9* MapSurface(UInt32 pointerAddress, IDirect3DTexture9** textureOut) {
		*textureOut = nullptr;
		BSRenderedTexture* rendered = *(BSRenderedTexture**)pointerAddress;
		if (!rendered || !rendered->RenderedTextures[0] || !rendered->RenderedTextures[0]->rendererData) return nullptr;
		IDirect3DTexture9* texture = rendered->GetD3DTexture(0);
		*textureOut = texture;
		IDirect3DSurface9* surface = nullptr;
		if (!texture || FAILED(texture->GetSurfaceLevel(0, &surface))) return nullptr;
		return surface;
	}

	static void LogMaps() {
		IDirect3DTexture9 *reflTex, *depthTex;
		IDirect3DSurface9* refl = MapSurface(WorldReflectionMapPtr, &reflTex);
		IDirect3DSurface9* depth = MapSurface(DepthMapPtr, &depthTex);
		D3DSURFACE_DESC dd = {};
		if (depth) depth->GetDesc(&dd);
		Logger::Log("UNOFFICIAL reflection probe maps: drawn-into target %p | spWorldReflectionMap texture %p surface %p (%s) | spDepthMap texture %p surface %p %ux%u format %u (%s)",
			ReflectionTarget, reflTex, refl, refl && refl == ReflectionTarget ? "= target" : "not the target",
			depthTex, depth, dd.Width, dd.Height, (unsigned)dd.Format, depth && depth == ReflectionTarget ? "= TARGET: ALIASED" : (depth && depth == refl ? "= reflection map: ALIASED" : "separate"));
		if (depth) {
			if (Mode == ModeAsIs) {
				char file[MAX_PATH];
				sprintf_s(file, "%s water depth map.png", Base);
				const HRESULT hr = D3DXSaveSurfaceToFileA(file, D3DXIFF_PNG, depth, NULL, NULL);
				Logger::Log("UNOFFICIAL reflection probe: water depth map %s (hr %08lX)", SUCCEEDED(hr) ? "saved" : "NOT saved", (unsigned long)hr);
			}
			depth->Release();
		}
		if (refl) refl->Release();
	}

	static void Report() {
		static const char* const modeNames[ModeCount] = { "m0 as the game draws it", "m1 clip plane forced OFF at every bind", "m2 clip plane re-set by Vegas Shaders at every bind" };
		Logger::Log("UNOFFICIAL reflection probe for screenshot %s, %s%s:", Name, modeNames[Mode], FixOn() ? " (ReflectionClipFix on: m0 includes it)" : "");
		LogPass("world pass", Shots[0]);
		LogPass("reflection pass", Shots[1]);
		LogDrawn();
		Logger::Log("UNOFFICIAL reflection probe objects: %d drawn in the reflection context (%d skinned); first %d (name@bind, * = skinned): %s",
			ObjTotal, ObjSkinnedTotal, ObjListed, ObjList[0] ? ObjList : "(none: the per-object hooks are off, or nothing was drawn)");
		LogEvents();
		if (Mode == ModeAsIs) LogWater();
		LogMaps();
		if (ReflectionTarget) {
			char file[MAX_PATH];
			sprintf_s(file, "%s reflection%s.png", Base, Suffix);
			const HRESULT hr = D3DXSaveSurfaceToFileA(file, D3DXIFF_PNG, ReflectionTarget, NULL, NULL);
			Logger::Log("UNOFFICIAL reflection probe: reflection map %s as \"%s reflection%s.png\" (hr %08lX)", SUCCEEDED(hr) ? "saved" : "NOT saved", Name, Suffix, (unsigned long)hr);
			ReflectionTarget->Release();
			ReflectionTarget = nullptr;
		}
	}

	static void Arm(int mode) {
		Mode = mode;
		sprintf_s(Suffix, " m%d", mode);
		Shots[0] = PassShot();
		Shots[1] = PassShot();
		DrawnCount = DrawnTotal = StageCount = EventCount = EventTotal = 0;
		ObjTotal = ObjSkinnedTotal = ObjListed = 0;
		ObjList[0] = 0;
		EndDraws = EndPrims = 0;
		DrawnDone = false;
		PassWorldPlaneValid = false;
		PassWorldPlaneDerivations = 0;
		if (ReflectionTarget) { ReflectionTarget->Release(); ReflectionTarget = nullptr; }
		InstallDeviceHooks(TheRenderManager->device);
		ArmedFrames = 30;  // the reflection pass only runs while water is in view
	}

	// Once per frame, after the screenshot check.
	static void EndFrame() {
		if (ScreenshotTakenThisFrame) {
			ScreenshotTakenThisFrame = false;
			strcpy_s(Base, LastScreenshotBase);
			strcpy_s(Name, LastScreenshotName);
			Arm(ModeAsIs);
			return;
		}
		if (!ArmedFrames) return;
		if ((Shots[0].valid && Shots[1].valid && DrawnDone) || --ArmedFrames == 0) {
			Report();
			ArmedFrames = 0;
			if (Mode + 1 < ModeCount) Arm(Mode + 1);
		}
	}
}

// UNOFFICIAL 2026-11-12 lookup caps: the per-texture lookups below (MaterialRulesDraw, RmaosDraw) were only ever added to, one entry for
// every texture address the session met. At the cap the lookup is emptied (as PlantWind's is): a texture still in use is looked up again
// at its next draw. If it fills again within 600 frames the place really uses that many textures: the cap doubles, so that it is not
// emptied every frame. True: emptied (the caller's iterators into it are dead).
template <typename Lookup> static bool CapTextureLookup(Lookup& lookup, size_t& cap, unsigned& clearedFrame) {
	if (lookup.size() < cap) return false;
	const unsigned frame = TheFrameRateManager ? TheFrameRateManager->FrameNumber : 0;
	if (clearedFrame != ~0u && frame - clearedFrame < 600 && cap < 65536) cap *= 2;
	clearedFrame = frame;
	lookup.clear();
	return true;
}

// UNOFFICIAL material rules ([Shaders.PBR.MaterialRules], core/MaterialRules.h, Object.hlsl): before each object, the class of
// its diffuse texture (from VegasShaders.materials.txt next to the DLL, read once) goes to pixel c197-c199. Resolved
// once per texture and kept by the texture's address (with its path, as a freed texture's address can be reused). Only the
// object shaders (ObjectTemplate, MATERIAL_RULES) read these registers; everything else ignores them. Every object shader
// bind uploads the registered "no rule" values (PBR.cpp), so AfterBind sends this object's again.
namespace MaterialRulesDraw {
	static MaterialRules::Table Table;
	static bool Loaded = false;
	struct Entry { std::string Path; MaterialRules::MatchResult Match; unsigned Frame = ~0u; };	// Frame: UNOFFICIAL 2026-11-04, the frame its path was last compared in
	static std::unordered_map<const NiSourceTexture*, Entry> ByTexture;
	// Phase 3: 2048-slot per-frame direct-mapped front cache in front of ByTexture.
	struct TexMatchSlot { const NiSourceTexture* tex; unsigned frame; UInt32 gen; MaterialRules::MatchResult match; };
	static TexMatchSlot TexMatchCache[2048] = {};
	// Direct-mapped per-frame front cache for per-mesh rules (zero allocs per draw when mesh rules exist).
	// rule: -1 = no mesh rule matched, 0 = explicit "default", >0 = matched class index.
	struct MeshMatchSlot { const NiGeometry* geo; const NiSourceTexture* tex; unsigned frame; UInt32 gen; int rule; };
	static MeshMatchSlot MeshMatchCache[1024] = {};
	static UInt32 TexMatchGen = 1u;
	static size_t ByTextureCap = 4096;	// UNOFFICIAL 2026-11-12: ByTexture is bounded (CapTextureLookup above)
	static unsigned ByTextureCleared = ~0u;
	static std::unordered_map<std::string, int> ByMeshName;	// bounded mesh-name keyword cache for broad buckets
	static std::unordered_set<std::string> LoggedMatches;	// deduplicates LogMatches lines per (texture, resolved class)
	static float Current[12] = {};
	static bool Active = false;		// Current holds a rule's values (sent; resent after each bind)
	static std::unordered_map<std::string, MaterialRules::Rule> LiveOverrides;
	static std::unordered_map<std::string, MaterialRules::Rule> LiveMeshOverrides;

	static std::string NormalizedDiffuseOf(NiGeometry* geometry, const NiSourceTexture** outDiffuse = nullptr) {
		if (!geometry) return {};
		BSShaderProperty* property = (BSShaderProperty*)geometry->GetProperty(NiProperty::PropertyType::kType_Shade);
		if (!property) return {};
		const UInt32 vtable = *(UInt32*)property;
		if (vtable != 0x10AE0D0 && vtable != 0x10B9910) return {};
		if (property->ulFlags[0] & BSShaderProperty::Landscape) return {};
		BSShaderPPLightingProperty* lighting = (BSShaderPPLightingProperty*)property;
		const NiSourceTexture* diffuse = lighting->ppTextures[0] ? lighting->ppTextures[0][0] : nullptr;
		if (!diffuse || !diffuse->ddsPath1 || !diffuse->ddsPath1[0]) return {};
		if (outDiffuse) *outDiffuse = diffuse;
		return MaterialRules::Normalize(diffuse->ddsPath1);
	}

	static const MaterialRules::Rule* LiveOverrideOf(NiGeometry* geometry) {
		if ((LiveOverrides.empty() && LiveMeshOverrides.empty()) || !geometry) return nullptr;
		const std::string norm = NormalizedDiffuseOf(geometry);
		if (norm.empty()) return nullptr;
		if (!LiveMeshOverrides.empty() && geometry->m_pcName && geometry->m_pcName[0]) {
			const std::string normMesh = MaterialRules::NormalizeMeshName(geometry->m_pcName);
			if (!normMesh.empty()) {
				auto mit = LiveMeshOverrides.find(MaterialRules::MakeMeshKey(normMesh, norm));
				if (mit == LiveMeshOverrides.end())
					mit = LiveMeshOverrides.find(MaterialRules::MakeMeshKey(normMesh, "*"));
				if (mit != LiveMeshOverrides.end()) return &mit->second;
			}
		}
		if (!LiveOverrides.empty()) {
			auto it = LiveOverrides.find(norm);
			if (it != LiveOverrides.end()) return &it->second;
		}
		return nullptr;
	}

	static void InvalidateCaches() {
		ByTexture.clear();
		if (++TexMatchGen == 0u) {
			memset(TexMatchCache, 0, sizeof(TexMatchCache));
			memset(MeshMatchCache, 0, sizeof(MeshMatchCache));
			TexMatchGen = 1u;
		}
		ByMeshName.clear();
		LoggedMatches.clear();
		Active = false;
		MaterialRules::BumpMaterialRevision();
		GpuDrivenWorld::InvalidateMaterialCache();
	}

	static std::vector<MaterialEditorBridge::LoadedOverrideFile> LoadedOverrides;

	static int CountErrorLines(const std::string& errs) {
		int n = 0;
		for (char c : errs) if (c == '\n') ++n;
		return n;
	}

	static void LoadOverrideDirectory(const std::string& dirPath, const char* labelPrefix) {
		WIN32_FIND_DATAA fd = {};
		const HANDLE h = FindFirstFileA((dirPath + "*").c_str(), &fd);
		if (h == INVALID_HANDLE_VALUE) return;
		std::vector<std::string> names;
		do {
			if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
			const std::string fn = fd.cFileName;
			if (fn.size() < 5 || _stricmp(fn.c_str() + fn.size() - 4, ".txt") != 0) continue;
			// Never accidentally re-load base/user master filenames if someone copied them into Overrides.
			if (_stricmp(fn.c_str(), "VegasShaders.materials.txt") == 0 ||
			    _stricmp(fn.c_str(), "VegasShaders.materials.user.txt") == 0 ||
			    _stricmp(fn.c_str(), "NewVegasReloaded.dll.materials.txt") == 0 ||
			    _stricmp(fn.c_str(), "NewVegasReloaded.dll.materials.user.txt") == 0) {
				continue;
			}
			names.push_back(fn);
		} while (FindNextFileA(h, &fd));
		FindClose(h);
		if (names.empty()) return;

		// Deterministic A -> Z case-insensitive sort so Z... always overrides A... regardless of NTFS/USVFS order.
		std::sort(names.begin(), names.end(), [](const std::string& a, const std::string& b) {
			return _stricmp(a.c_str(), b.c_str()) < 0;
		});

		for (const std::string& fn : names) {
			const std::string full = dirPath + fn;
			std::ifstream in(full, std::ios::binary);
			if (!in) continue;
			std::stringstream ss;
			ss << in.rdbuf();
			std::string errs;
			int added = 0;
			const std::string label = std::string(labelPrefix) + fn;
			if (!Table.Append(ss.str(), errs, label, &added)) {
				Logger::Log("MaterialRules: lines skipped in %s:\n%s", full.c_str(), errs.c_str());
			}
			LoadedOverrides.push_back({ label, full, added, CountErrorLines(errs) });
		}
	}

	static void LoadOverlaysAndUser() {
		LoadedOverrides.clear();
		// Priority order (least -> most):
		//   1. VegasShaders.materials.txt (base, already loaded)
		//   2. Data\VegasShaders\Overrides\*.txt (A -> Z, MO2/Vortex virtualized mod overrides)
		//   3. <GameRoot>\VegasShaders\Overrides\*.txt (A -> Z, optional non-MO2 drop-ins)
		//   4. VegasShaders.materials.user.txt (player's in-game Material Editor / Paint Mode saves)
		LoadOverrideDirectory(Paths::OverridesDir(), "Overrides\\");
		const std::string gameOvr = Paths::GameOverridesDir();
		if (_stricmp(gameOvr.c_str(), Paths::OverridesDir().c_str()) != 0) {
			LoadOverrideDirectory(gameOvr, "GameOverrides\\");
		}
		if (!LoadedOverrides.empty()) {
			std::string summary;
			for (size_t i = 0; i < LoadedOverrides.size(); ++i) {
				if (i) summary += ", ";
				summary += LoadedOverrides[i].label + "(" + std::to_string(LoadedOverrides[i].ruleCount) + ")";
			}
			Logger::Log("MaterialRules: applied %zu override file(s) [A->Z]: %s", LoadedOverrides.size(), summary.c_str());
		}

		const std::string userPath = Paths::ReadPath(Paths::ModuleDir(), Paths::File::MaterialsUser);
		std::ifstream userFile(userPath, std::ios::binary);
		if (!userFile) return;
		std::stringstream userText;
		userText << userFile.rdbuf();
		std::string userErrors;
		int userAdded = 0;
		if (!Table.Append(userText.str(), userErrors, "VegasShaders.materials.user.txt", &userAdded))
			Logger::Log("MaterialRules: lines skipped in %s:\n%s", userPath.c_str(), userErrors.c_str());
		Logger::Log("MaterialRules: applied user overrides from %s (%d rules; %d total classes, %zu mesh rules).",
			userPath.c_str(), userAdded, Table.Count() - 1, Table.MeshRuleCount());
	}

	static void ReloadFromDisk() {
		Loaded = true;
		const std::string pathText = Paths::ReadPath(Paths::ModuleDir(), Paths::File::Materials);
		const char* path = pathText.c_str();
		std::ifstream file(path, std::ios::binary);
		if (!file) {
			Table = MaterialRules::Table();
			LoadOverlaysAndUser();
			InvalidateCaches();
			Logger::Log("MaterialRules: %s not found on reload, base rules cleared.", path);
			return;
		}
		std::stringstream text;
		text << file.rdbuf();
		std::string errors;
		if (!Table.Load(text.str(), errors, "VegasShaders.materials.txt")) Logger::Log("MaterialRules: lines skipped in %s:\n%s", path, errors.c_str());
		LoadOverlaysAndUser();
		InvalidateCaches();
		Logger::Log("MaterialRules: reloaded %d classes from %s (+ %zu override file(s)).", Table.Count() - 1, path, LoadedOverrides.size());
	}

	static void Load() {
		Loaded = true;
		ByMeshName.clear();
		LoggedMatches.clear();
		// VegasShaders.materials.txt next to the DLL, else an older install's NewVegasReloaded.dll.materials.txt (Paths.h)
		const std::string pathText = Paths::ReadPath(Paths::ModuleDir(), Paths::File::Materials);
		const char* path = pathText.c_str();
		std::ifstream file(path, std::ios::binary);
		if (!file) {
			Logger::Log("MaterialRules: %s not found, no base rules.", path);
			LoadOverlaysAndUser();
			return;
		}
		std::stringstream text;
		text << file.rdbuf();
		std::string errors;
		if (!Table.Load(text.str(), errors, "VegasShaders.materials.txt")) Logger::Log("MaterialRules: lines skipped in %s:\n%s", path, errors.c_str());
		Logger::Log("MaterialRules: %d classes read from %s.", Table.Count() - 1, path);
		LoadOverlaysAndUser();
	}

	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): lean = the key looked up through MeshNameProbe, a string kept for it (assign
	// reuses its buffer), instead of a temporary std::string made from the name: the same key text, the same map, so the same entry; no
	// allocation for names past 15 characters. The insert below is today's.
	static std::string MeshNameProbe;
	static int MeshKeywordRule(const char* name, bool lean = false) {
		if (!name || !name[0]) return 0;
		auto it = lean ? ByMeshName.find(MeshNameProbe.assign(name)) : ByMeshName.find(name);
		if (it != ByMeshName.end()) return it->second;
		if (ByMeshName.size() >= 2048) ByMeshName.clear();
		const int rule = Table.MatchKeywordText(name);
		ByMeshName[name] = rule;
		return rule;
	}

	static int RuleFor(NiGeometry* geometry, bool log) {
		// Phase 5: direct propertyState read avoids linked-list GetProperty(kType_Shade) walk on every draw.
		BSShaderProperty* property = (BSShaderProperty*)geometry->propertyState.m_spShadeProperty;
		if (!property) return 0;
		const UInt32 vtable = *(UInt32*)property;
		if (vtable != 0x10AE0D0 && vtable != 0x10B9910) return 0;	// BSShaderPPLightingProperty, Lighting30ShaderProperty (nvse/class_vtbls.h)
		if (property->ulFlags[0] & BSShaderProperty::Landscape) return 0;
		BSShaderPPLightingProperty* lighting = (BSShaderPPLightingProperty*)property;
		const NiSourceTexture* diffuse = lighting->ppTextures[0] ? lighting->ppTextures[0][0] : nullptr;
		if (!diffuse || !diffuse->ddsPath1 || !diffuse->ddsPath1[0]) return 0;
		const unsigned frame = TheFrameRateManager ? TheFrameRateManager->FrameNumber : 0;
		if (Table.HasMeshRules()) {
			const UInt32 mIdx = ((UInt32)((((uintptr_t)geometry >> 4) ^ ((uintptr_t)diffuse >> 3)) * 2654435761u)) >> 22;
			MeshMatchSlot& mslot = MeshMatchCache[mIdx];
			int cachedMesh = -2;
			if (mslot.geo == geometry && mslot.tex == diffuse && mslot.frame == frame && mslot.gen == TexMatchGen) {
				cachedMesh = mslot.rule;
			} else {
				int mr = 0;
				cachedMesh = (Table.MightMatchMesh(geometry->m_pcName) && Table.MatchMesh(MaterialRules::Normalize(diffuse->ddsPath1), geometry->m_pcName, mr)) ? mr : -1;
				mslot = { geometry, diffuse, frame, TexMatchGen, cachedMesh };
			}
			if (cachedMesh >= 0) {
				if (log && cachedMesh > 0) {
					const std::string& className = Table.Get(cachedMesh).Name;
					std::string logKey(geometry->m_pcName ? geometry->m_pcName : "");
					logKey += '|'; logKey += diffuse->ddsPath1; logKey += '|'; logKey += className;
					if (LoggedMatches.size() >= 2048) LoggedMatches.clear();
					if (LoggedMatches.insert(std::move(logKey)).second)
						Logger::Log("[MaterialRules] %s (mesh:%s, mesh-rule) -> %s", diffuse->ddsPath1, geometry->m_pcName ? geometry->m_pcName : "", className.c_str());
				}
				return cachedMesh;
			}
		}
		TexMatchSlot& tslot = TexMatchCache[((UInt32)(((uintptr_t)diffuse >> 4) * 2654435761u)) >> 21];
		MaterialRules::MatchResult pathMatch;
		if (tslot.tex == diffuse && tslot.frame == frame && tslot.gen == TexMatchGen) {
			pathMatch = tslot.match;
		}
		else {
			auto known = ByTexture.find(diffuse);
			// UNOFFICIAL 2026-11-04 (cpu-workers trims): the path is compared once per texture per frame, not at every pass of every object: the
			// compare guards against a freed texture's address being reused, and a texture an object is drawn with stays alive for the frame.
			if (known != ByTexture.end() && known->second.Frame == frame) {
				pathMatch = known->second.Match;
			}
			else if (known != ByTexture.end() && known->second.Path == diffuse->ddsPath1) {
				known->second.Frame = frame;
				pathMatch = known->second.Match;
			}
			else {
				pathMatch = Table.MatchDetailed(MaterialRules::Normalize(diffuse->ddsPath1));
				CapTextureLookup(ByTexture, ByTextureCap, ByTextureCleared);	// UNOFFICIAL 2026-11-12: was insert-only (known is not used past here)
				ByTexture[diffuse] = { std::string(diffuse->ddsPath1), pathMatch, frame };
			}
			tslot = { diffuse, frame, TexMatchGen, pathMatch };
		}

		const UInt32 flags = EyeMesh::Flags(property);	// (2026-12-09: + the eye bit for eyes without it)
		// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): the mesh-name probe string and the class-name flags (MeshKeywordRule,
		// MaterialRules::Table::RefineWithMesh), the same answers; frame thread only (MeshNameProbe is one string).
		const bool lean = LeanHooks::On && LeanHooks::OnFrameThread();
		MaterialRules::MeshSignals sig;
		sig.IsFaceGen = (flags & (1u << BSSP_FACEGEN)) != 0;
		sig.IsHair = (flags & (1u << BSSP_HAIR)) != 0;
		sig.IsEyeEnv = (flags & (1u << BSSP_EYE_ENVIRONMENT_MAPPING)) != 0;
		sig.IsWindowEnv = (flags & (1u << BSSP_WINDOW_ENVIRONMENT_MAPPING)) != 0;
		sig.IsRefraction = (flags & (1u << BSSP_REFRACTION)) != 0;
		sig.IsDecal = (flags & ((1u << BSSP_DECAL) | (1u << BSSP_DYNAMIC_DECAL))) != 0;
		sig.IsSkinned = (flags & 0x2u) != 0 || geometry->skinInstance != nullptr;
		sig.HasEnvMap = (flags & (1u << BSSP_ENVIRONMENT_MAPPING)) != 0 && !sig.IsFaceGen && !sig.IsHair && !sig.IsEyeEnv && !sig.IsWindowEnv;
		sig.HasEnvMask = sig.HasEnvMap && lighting->ppTextures[5] && lighting->ppTextures[5][0] != nullptr;
		sig.EnvMapScale = sig.HasEnvMap ? std::clamp(property->fEnvMapScale, 0.0f, 4.0f) : 0.0f;
		sig.HasSpecular = (flags & BSShaderProperty::Specular) != 0;

		int cachedMeshRule = 0;
		if (pathMatch.IsBroad()) {
			if (const NiMaterialProperty* mat = (const NiMaterialProperty*)geometry->GetProperty(NiProperty::PropertyType::kType_Material)) {
				sig.HasMaterial = true;
				sig.Glossiness = mat->fShine;
				sig.SpecularLuma = 0.2126f * mat->spec.r + 0.7152f * mat->spec.g + 0.0722f * mat->spec.b;
				const float emitLuma = (0.2126f * mat->emit.r + 0.7152f * mat->emit.g + 0.0722f * mat->emit.b) * mat->fEmitMult;
				sig.IsEmissive = emitLuma > 0.25f;
			}
			sig.MeshName = geometry->m_pcName;
			cachedMeshRule = MeshKeywordRule(sig.MeshName, lean);
		}

		const char* reason = nullptr;
		const int resolved = Table.RefineWithMesh(pathMatch, sig, &reason, cachedMeshRule, lean);
		if (log && resolved) {
			const std::string& className = Table.Get(resolved).Name;
			std::string logKey(diffuse->ddsPath1);
			logKey += '|';
			logKey += className;
			if (LoggedMatches.size() >= 2048) LoggedMatches.clear();
			if (LoggedMatches.insert(std::move(logKey)).second) {
				if (reason)
					Logger::Log("[MaterialRules] %s (mesh:%s, %s) -> %s", diffuse->ddsPath1, sig.MeshName ? sig.MeshName : "", reason, className.c_str());
				else
					Logger::Log("[MaterialRules] %s -> %s", diffuse->ddsPath1, className.c_str());
			}
		}
		return resolved;
	}

	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x, material-rule-once-per-pass): ruleHint = the rule ForObject's RuleFor gave for this
	// geometry in this pass (passed down the pass hook's own call chain, ForwardShadowsForPass -> MaterialForPass -> MaterialWFor; -1 when it
	// did not ask). Used while LeanHooks is on instead of asking again: no code between the two calls writes anything RuleFor reads (the shade
	// and material properties, their flags and textures, the name, Table), and a second RuleFor only finds what the first stored, so the
	// answer and the caches are the same. F10: 1 in 64 asked again and compared.
	static int SssModelFor(NiGeometry* geometry, int ruleHint = -1) {
		if (!geometry) return 0;
		if (!Loaded) Load();
		if (const MaterialRules::Rule* live = LiveOverrideOf(geometry))
			return live->Name == "default" ? 0 : MaterialRules::SssModelId(live->Sss);
		int rule;
		if (LeanHooks::On && ruleHint >= 0) {
			rule = ruleHint;
			if (LeanHooks::Sample(LeanHooks::CheckRule)) LeanHooks::Count(LeanHooks::CheckRule, rule == RuleFor(geometry, false));
		}
		else rule = RuleFor(geometry, false);
		return rule ? MaterialRules::SssModelId(Table.Get(rule).Sss) : 0;
	}

	// One object about to be drawn (RenderPassStandard/Skinned hooks). UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): returns the rule its
	// RuleFor gave for pass->geometry, -1 when it asked none (SssModelFor's ruleHint).
	static int ForObject(const PointShadowForward::RenderPassView* pass) {
		PBRShaders* pbr = TheShaderManager->Shaders.PBR;
		if (!pbr || !pbr->MaterialRulesSettings.Enabled) {
			if (Active && pbr) {	// switched off: the "no rule" values back for the object shader still bound
				TheRenderManager->device->SetPixelShaderConstantF(197, (const float*)&pbr->MaterialRule, 1);
				TheRenderManager->device->SetPixelShaderConstantF(198, (const float*)&pbr->MaterialRough, 1);
			}
			Active = false;
			return -1;
		}
		if (!Loaded) Load();
		const MaterialRules::Rule* live = pass && pass->geometry ? LiveOverrideOf(pass->geometry) : nullptr;
		const int index = (!live && pass && pass->geometry) ? RuleFor(pass->geometry, pbr->MaterialRulesSettings.LogMatches) : 0;
		const int hint = live ? -2 : ((pass && pass->geometry) ? index : -1);
		float values[12] = {
			0.0f, 0.0f, 0.0f, 1.0f,
			-1.0f, -1.0f, pbr->MaterialRough.z, 0.0f,
			0.0f, 0.0f, 0.0f, 0.0f };
		const MaterialRules::Rule* resolvedRule = live ? (live->Name == "default" ? nullptr : live) : (index ? &Table.Get(index) : nullptr);
		if (resolvedRule) {
			const MaterialRules::Rule& rule = *resolvedRule;
			const bool metal = pbr->MaterialRulesSettings.MetalOn && rule.Metal != MaterialRules::MetalOff;
			values[0] = 1.0f;
			values[1] = metal ? rule.Strength : 0.0f;
			values[2] = metal ? (rule.Metal == MaterialRules::MetalFull ? 2.0f : (rule.Metal == MaterialRules::MetalMask ? ((Active && Current[2] == 1.5f) ? 1.5f : 1.0f) : 0.0f)) : 0.0f;
			values[3] = rule.Reflections;
			values[4] = rule.RoughMin;
			values[5] = rule.RoughMax;
			values[7] = rule.ReplaceAuthored ? 1.0f : 0.0f;	// UNOFFICIAL 2026-11-05 authored=replace (Object.hlsl BridgeSetup: TESR_MaterialRough.w)
			values[8] = rule.Tint[0];
			values[9] = rule.Tint[1];
			values[10] = rule.Tint[2];
		}
		if (Active && !memcmp(values, Current, sizeof(values))) return hint;
		memcpy(Current, values, sizeof(values));
		Active = true;
		TheRenderManager->device->SetPixelShaderConstantF(197, Current, 3);
		return hint;
	}

	// After an object shader's bind uploaded the registered "no rule" values.
	static void AfterBind() {
		if (Active) TheRenderManager->device->SetPixelShaderConstantF(197, Current, 3);
	}
}

// UNOFFICIAL 2026-11-03 (core/RtCore.cpp: the RT scene's materials, the reference path tracer's off-screen hits): the material rule's
// roughness (the middle of its range; < 0 = the rule gives none) and metal (full = Strength, off = 0, guess / mask = -1: not known
// without the texture) for a mesh, from the same table the object shaders use. False: no rule.
bool RtMaterialRuleOf(NiGeometry* geometry, float* roughness, float* metal) {
	*roughness = -1.0f; *metal = -1.0f;
	if (!MaterialRulesDraw::Loaded) MaterialRulesDraw::Load();
	const MaterialRules::Rule* live = geometry ? MaterialRulesDraw::LiveOverrideOf(geometry) : nullptr;
	const int index = (!live && geometry) ? MaterialRulesDraw::RuleFor(geometry, false) : 0;
	if ((live && live->Name == "default") || (!live && !index)) return false;
	const MaterialRules::Rule& rule = live ? *live : MaterialRulesDraw::Table.Get(index);
	if (rule.RoughMin >= 0.0f && rule.RoughMax >= 0.0f) *roughness = 0.5f * (rule.RoughMin + rule.RoughMax);
	if (rule.Metal == MaterialRules::MetalFull) *metal = rule.Strength;
	else if (rule.Metal == MaterialRules::MetalOff) *metal = 0.0f;
	return true;
}

// UNOFFICIAL 2026-11-07 (ptaaa-materials) the material rule's class name for a geometry's diffuse texture ("" when no rule covers it):
// RtCore's glass panes ("glass") and foliage cards ("plant") for the path tracer
const char* RtMaterialClassOf(NiGeometry* geometry) {
	if (!MaterialRulesDraw::Loaded) MaterialRulesDraw::Load();
	if (const MaterialRules::Rule* live = geometry ? MaterialRulesDraw::LiveOverrideOf(geometry) : nullptr)
		return live->Name == "default" ? "" : live->Name.c_str();
	const int index = geometry ? MaterialRulesDraw::RuleFor(geometry, false) : 0;
	return index ? MaterialRulesDraw::Table.Get(index).Name.c_str() : "";
}

// UNOFFICIAL 2026-10-14 _rmaos maps ([Shaders.PBR.Rmaos], Object.hlsl RMAOS): before each object, its diffuse texture's
// <name>_rmaos.dds (beside it, or the same path under textures\pbr\; a diffuse named *_d.dds also tries the name without _d)
// is bound on texture stage 2, and pixel c220 tells the object shader whether it has one. Loose files only (not BSAs). Each
// diffuse path is looked up once; the files are read on a worker thread and made into textures a few per frame, so a new
// area's maps arrive over a few frames instead of stalling one (until then those objects draw as they did). The textures are
// D3DPOOL_DEFAULT (no system-memory copy).
// UNOFFICIAL 2026-11-12 BudgetMB / KeepSeconds (memory growth): the textures were kept for the rest of the session, on the idea that
// nothing of them sits in the game's 4 GB. They do take its address space (a log: 2983 -> 3209 MB in nine minutes outdoors, the D3D9
// texture memory left 470 -> 0 MB; an install can hold 5 GB of these maps), and the game freezes in its own out-of-memory routine
// above 3.2 GB. Now a working set: over BudgetMB, the maps not drawn for KeepSeconds are released, the longest unseen first (Trim).
// A released map loads again through the same queue when a draw needs it. BudgetMB 0 = no limit, as before.
namespace RmaosDraw {
	// (Queued: a read of its file is on its way, from the draw that asked to the frame its texture is made or fails. Bytes, LastDrawMs,
	// LastSeenMs: UNOFFICIAL 2026-11-12, the texture's size over all mip levels, when a draw last used it (BudgetClockMs) and when a
	// draw last asked for this path at all (FrameNowMs))
	struct Map { std::string File; IDirect3DTexture9* Texture = nullptr; bool Missing = false; bool Queued = false; double ArrivedMs = 0.0;
		bool InBsa = false; ID3D9NvrExtSharedImage* SharedImg = nullptr; uint64_t RemoteId = 0; UInt32 AssetWidth = 0, AssetHeight = 0;
		std::string CoatFile; IDirect3DTexture9* CoatTexture = nullptr; bool CoatMissing = false; bool CoatQueued = false; unsigned long long CoatBytes = 0;
		bool CoatInBsa = false; ID3D9NvrExtSharedImage* CoatSharedImg = nullptr; uint64_t CoatRemoteId = 0;
		uint32_t InFlightReads = 0;
		float ReflRough = -1.0f; unsigned ReflGeneration = 0;	// UNOFFICIAL 2026-10-21 RoughnessOverrides (core/ReflMaterial.h), cached per map
		unsigned long long Bytes = 0; double LastDrawMs = 0.0, LastSeenMs = 0.0; };
	struct PendingAsset { uint64_t ReqId = 0; Map* Target = nullptr; bool IsCoat = false; std::string File; bool InBsa = false; };
	static std::vector<PendingAsset> PendingAssets;
	static int LoadedAssetBank = 0;
	static bool ShutdownRegistered = false;
	static std::unordered_map<std::string, Map> ByPath;			// normalised diffuse path -> its map
	struct Entry { std::string Path; Map* Found; unsigned Tag = 0; };	// Tag: UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x), LeanHooks::TexSame
	static std::unordered_map<const NiSourceTexture*, Entry> ByTexture;
	static size_t ByTextureCap = 4096;	// UNOFFICIAL 2026-11-12: ByTexture is bounded (CapTextureLookup above; Forget)
	static unsigned ByTextureCleared = ~0u;
	struct Job { Map* Target; std::string File; std::vector<char> Bytes; std::string Note; bool IsCoat = false; };	// Note: DdsTranscode's line (UNOFFICIAL 2026-11-18)
	static std::mutex Lock;
	static std::condition_variable Wake;
	static std::deque<Job> ToRead, Read;
	// UNOFFICIAL 2026-11-12: the worker read whole files into the heap as fast as the disk gave them while the render thread makes two
	// textures a frame, so after arriving somewhere new Read held a few hundred MB of file bytes for seconds. Now it waits while Read
	// holds this many (Upload wakes it after each one it takes).
	static const size_t kReadAhead = 4;
	// UNOFFICIAL 2026-11-12 BudgetMB / KeepSeconds: the loaded maps, their bytes, and the state of the releasing (Trim)
	static std::vector<Map*> Held;				// every map with a texture (ByPath's nodes do not move)
	static unsigned long long HeldBytes = 0;
	static double BudgetClockMs = 0.0;			// runs only after frames in which a map was drawn: a pause, a menu or a loading screen ages nothing
	static unsigned BudgetDraws = 0;			// draws with a map since Upload
	static int BudgetMB = 512;					// [Shaders.PBR.Rmaos] BudgetMB (0 = no limit), read once a second
	static float KeepSeconds = 30.0f;			// [Shaders.PBR.Rmaos] KeepSeconds
	static int EffectiveBudgetMB = 512;			// UNOFFICIAL 2026-11-23: tightened dynamically when 32-bit VA is tight
	static float EffectiveKeepSeconds = 30.0f;
	static int VaPressureTier = 0;
	static int VramPressureTier = 0;
	static void* LastWorldSpace = nullptr;
	static bool LastCellInit = false;
	static bool LastIsInterior = false;
	static bool WsPurgePending = false;
	static double WsPurgeCutoffMs = 0.0;
	static double WsPurgeReadyAtMs = 0.0;
	static unsigned long long WsPurgeDropped = 0;
	static unsigned long long WsPurgeDroppedBytes = 0;
	struct DeferredDrop {
		IDirect3DTexture9*      Tex        = nullptr;
		ID3D9NvrExtSharedImage* SharedImg  = nullptr;
		uint64_t                RemoteId   = 0;
		UInt32                  ReadyFrame = 0;
	};
	static std::vector<DeferredDrop> DeferredDrops;
	static UInt32 DropFrameSeq = 0;
	static constexpr UInt32 kRmaosGpuReleaseDelay = 10u;

	static void DrainDeferredDrops(bool forceAll = false) {
		auto* asset = AssetBank::GetExtAsset();
		for (size_t i = 0; i < DeferredDrops.size(); ) {
			if (forceAll || (SInt32)(DropFrameSeq - DeferredDrops[i].ReadyFrame) >= 0) {
				DeferredDrop d = DeferredDrops[i];
				DeferredDrops[i] = DeferredDrops.back();
				DeferredDrops.pop_back();
				if (d.SharedImg) {
					if (asset && d.Tex) asset->SetTextureOverride(d.Tex, nullptr);
					d.SharedImg->Release();
				}
				if (d.RemoteId && AssetBank::IsReady()) AssetBank::ReleaseRemoteResource(d.RemoteId);
				if (d.Tex) d.Tex->Release();
			} else {
				i++;
			}
		}
	}
	static bool Trimming = false, ToldBudget = false, ToldAllInUse = false;
	static int Converted = 0;	// UNOFFICIAL 2026-11-18 DdsTranscode: maps converted so far (a line each for the first 40)
	static double SettingsAtMs = -1.0e30, ScanAtMs = 0.0, CountAtMs = 0.0;
	static unsigned long long Released = 0, ReleasedTold = 0, ReleasedBytes = 0;
	static bool WorkerStarted = false, Checked = false, Compiled = false;
	static float Current[4] = { -1.0f, 0.0f, 0.0f, 0.0f };	// c220 as last sent this frame
	static IDirect3DTexture9* LastTexture = nullptr;	// UNOFFICIAL 2026-11-19: stage 2 texture for the draw in progress (re-bound after shader binds)
	static bool ThisDraw = false;	// UNOFFICIAL 2026-10-20: the object being drawn has its map on (MaterialAware reflections, core/ReflMaterial.h)
	// UNOFFICIAL 2026-10-18 FadeIn (pbrpop, [Shaders.PBR.Rmaos] FadeIn, seconds, live): a map that has just arrived comes in over this time
	// (c220.x = its share, Object.hlsl blends its values in from the object's look without it) instead of at once. 0 = at once, as before.
	static float FadeSeconds = 0.0f;
	static double FrameNowMs = 0.0;
	static int Loaded = 0;
	struct EditorBackup {
		IDirect3DTexture9* Tex = nullptr;
		ID3D9NvrExtSharedImage* SharedImg = nullptr;
		uint64_t RemoteId = 0;
		UInt32 AssetWidth = 0;
		UInt32 AssetHeight = 0;
		unsigned long long Bytes = 0;
		std::string File;
		bool Missing = true;
		bool InBsa = false;
		IDirect3DTexture9* CoatTexture = nullptr;
		ID3D9NvrExtSharedImage* CoatSharedImg = nullptr;
		uint64_t CoatRemoteId = 0;
		unsigned long long CoatBytes = 0;
		std::string CoatFile;
		bool CoatMissing = true;
		bool CoatInBsa = false;
		IDirect3DTexture9* PreviewTex = nullptr;
	};
	static std::unordered_map<std::string, EditorBackup> EditorPreviews;

	static bool IsPreviewMap(const Map* map) {
		if (!map || EditorPreviews.empty()) return false;
		for (const auto& kv : EditorPreviews) {
			auto it = ByPath.find(kv.first);
			if (it != ByPath.end() && &it->second == map) return true;
		}
		return false;
	}
	// UNOFFICIAL 2026-11-09 FromGameData ([Shaders.PBR.EnvMaps] FromGameData, restart to compile it in, then live; Includes/Object.hlsl
	// NVR_EnvData): per object, pixel c94 = { 1 on, the env-map strength (0: no Environment_Mapping flag, or an eye / window), 1 = its "_m"
	// mask (texture slot 5) is bound on s2, the NoMask share }. Eyes have their own variant and windows are glass: neither is made metal.
	namespace EnvData {
		static bool Checked = false, Compiled = false, Live = false;
		static float NoMask = 1.0f;
		static float Amount = 0.5f;	// UNOFFICIAL 2026-11-09 FromGameDataAmount: the flag's strength x this (the game's env pass ADDS a reflection, it does not turn the surface into metal)
		static bool Dirty = false;	// c94 holds an object's value: AfterObject puts "no flag" back, so a draw that never comes through ForObject inherits nothing
		static float Cached[4] = {};
		static bool CacheValid = false;
		static unsigned long long Flagged = 0, Masked = 0, Bodies = 0;
		static std::unordered_set<std::string> Seen;	// (log) each flagged or left-out geometry once, at most 60 a session
	}

	static void Worker() {
		for (;;) {
			Job job;
			{
				std::unique_lock<std::mutex> hold(Lock);
				Wake.wait(hold, [] { return !ToRead.empty() && Read.size() < kReadAhead; });	// UNOFFICIAL 2026-11-12: no reading ahead of the uploads (kReadAhead)
				job = std::move(ToRead.front());
				ToRead.pop_front();
			}
			std::ifstream file(job.File, std::ios::binary);
			if (file) job.Bytes.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
			// UNOFFICIAL 2026-11-18 (core/DdsTranscode.h): a DX10-header DDS (BC7 above all, which D3D9 does not have) made readable by D3DX9
			// here, off the render thread; the line goes to the log when Upload makes the texture
			char why[256];
			if (const char* note = DdsTranscode::ToLegacy(job.Bytes, why, sizeof(why))) job.Note = note;
			std::lock_guard<std::mutex> hold(Lock);
			Read.push_back(std::move(job));
		}
	}

	static bool Exists(const std::string& file) {
		const DWORD attributes = GetFileAttributesA(file.c_str());
		return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
	}

	static void BuildCandidateRelPaths(const std::string& path, std::vector<std::string>& outCandidates, std::string& outDefaultRel) {
		outCandidates.clear();
		outDefaultRel.clear();
		if (path.size() < 13 || path.compare(path.size() - 4, 4, ".dds") != 0) return;
		const std::string base = path.substr(0, path.size() - 4);
		std::vector<std::string> stems = { base };
		if (base.size() > 2 && base.compare(base.size() - 2, 2, "_d") == 0) stems.push_back(base.substr(0, base.size() - 2));
		// Fallback for 1st-person viewmodel textures ("1stperson<gun>.dds" or "1stperson_<gun>.dds") whose _rmaos shares the world filename
		{
			const size_t slash = base.find_last_of("\\/");
			const size_t nameStart = (slash == std::string::npos) ? 0 : slash + 1;
			if (base.compare(nameStart, 9, "1stperson") == 0) {
				const size_t stripLen = (base.size() > nameStart + 9 && base[nameStart + 9] == '_') ? 10 : 9;
				if (base.size() > nameStart + stripLen) {
					const std::string stripped = base.substr(0, nameStart) + base.substr(nameStart + stripLen);
					stems.push_back(stripped);
					if (stripped.size() > 2 && stripped.compare(stripped.size() - 2, 2, "_d") == 0)
						stems.push_back(stripped.substr(0, stripped.size() - 2));
				}
			}
		}
		for (const std::string& stem : stems) outCandidates.push_back(stem + "_rmaos.dds");
		if (base.compare(0, 13, "textures\\pbr\\") != 0)
			for (const std::string& stem : stems) outCandidates.push_back("textures\\pbr\\" + stem.substr(9) + "_rmaos.dds");
		outDefaultRel = outCandidates.empty() ? std::string() : outCandidates[0];
	}

	// The map for a normalised diffuse path ("textures\...\x.dds"), looked up on disk the first time.
	static Map* Find(const std::string& path, bool log) {
		auto known = ByPath.find(path);
		if (known != ByPath.end()) return &known->second;
		Map& map = ByPath[path];
		map.Missing = true;
		if (path.size() < 13 || path.compare(path.size() - 4, 4, ".dds") != 0) return &map;
		const std::string base = path.substr(0, path.size() - 4);
		std::vector<std::string> stems = { base };
		if (base.size() > 2 && base.compare(base.size() - 2, 2, "_d") == 0) stems.push_back(base.substr(0, base.size() - 2));
		// Fallback for 1st-person viewmodel textures ("1stperson<gun>.dds" or "1stperson_<gun>.dds") whose _rmaos shares the world filename
		{
			const size_t slash = base.find_last_of("\\/");
			const size_t nameStart = (slash == std::string::npos) ? 0 : slash + 1;
			if (base.compare(nameStart, 9, "1stperson") == 0) {
				const size_t stripLen = (base.size() > nameStart + 9 && base[nameStart + 9] == '_') ? 10 : 9;
				if (base.size() > nameStart + stripLen) {
					const std::string stripped = base.substr(0, nameStart) + base.substr(nameStart + stripLen);
					stems.push_back(stripped);
					if (stripped.size() > 2 && stripped.compare(stripped.size() - 2, 2, "_d") == 0)
						stems.push_back(stripped.substr(0, stripped.size() - 2));
				}
			}
		}
		std::vector<std::string> candidates;
		std::string unusedDefaultRel;
		BuildCandidateRelPaths(path, candidates, unusedDefaultRel);
		for (const std::string& c : candidates) {
			const std::string file = "Data\\" + c;
			if (Exists(file)) {
				map.File = file;
				map.Missing = false;
				map.InBsa = false;
				break;
			}
			if (AssetBank::HasBsaSidecar(c)) {
				map.File = file;
				map.Missing = false;
				map.InBsa = true;
				break;
			}
		}
		map.CoatMissing = true;
		{
			std::vector<std::string> coatCandidates;
			for (const std::string& stem : stems) coatCandidates.push_back(stem + "_coat.dds");
			if (base.compare(0, 13, "textures\\pbr\\") != 0)
				for (const std::string& stem : stems) coatCandidates.push_back("textures\\pbr\\" + stem.substr(9) + "_coat.dds");
			for (const std::string& c : coatCandidates) {
				const std::string file = "Data\\" + c;
				if (Exists(file)) {
					map.CoatFile = file;
					map.CoatMissing = false;
					map.CoatInBsa = false;
					Logger::Log("[Rmaos] coat sidecar: %s -> %s", path.c_str(), file.c_str());
					break;
				}
				if (AssetBank::HasBsaSidecar(c)) {
					map.CoatFile = file;
					map.CoatMissing = false;
					map.CoatInBsa = true;
					Logger::Log("[Rmaos] coat sidecar (BSA): %s -> %s", path.c_str(), file.c_str());
					break;
				}
			}
		}
		if (log) Logger::Log("[Rmaos] %s -> %s", path.c_str(), map.Missing ? "none" : map.File.c_str());
		return &map;
	}

	// UNOFFICIAL 2026-11-12: ByTexture at its cap is emptied; then nothing points into ByPath but Held (maps with a texture) and a read
	// on its way (Queued), so the other paths that no draw asked for in ten minutes go too, once ByPath holds 16384. A path that comes
	// back is looked up on disk again. Called before Find, never with a Map* in hand.
	static void Forget() {
		if (!CapTextureLookup(ByTexture, ByTextureCap, ByTextureCleared) || ByPath.size() < 16384) return;
		for (auto entry = ByPath.begin(); entry != ByPath.end();) {
			const Map& map = entry->second;
			if (!map.Texture && !map.CoatTexture && !map.Queued && !map.CoatQueued && map.InFlightReads == 0 && FrameNowMs - map.LastSeenMs > 600000.0 && EditorPreviews.find(entry->first) == EditorPreviews.end()) entry = ByPath.erase(entry); else ++entry;
		}
	}

	// UNOFFICIAL 2026-11-12 BudgetMB: a texture's size in bytes over all its mip levels, from its level descriptions.
	static unsigned long long BytesOf(IDirect3DTexture9* texture) {
		unsigned long long bytes = 0;
		const DWORD levels = texture->GetLevelCount();
		for (DWORD level = 0; level < levels; level++) {
			D3DSURFACE_DESC d = {};
			if (FAILED(texture->GetLevelDesc(level, &d))) continue;
			const unsigned long long blocks = (unsigned long long)((d.Width + 3) / 4) * ((d.Height + 3) / 4);
			const unsigned long long pixels = (unsigned long long)d.Width * d.Height;
			switch ((DWORD)d.Format) {
			case D3DFMT_DXT1: case MAKEFOURCC('A', 'T', 'I', '1'): bytes += blocks * 8; break;
			case D3DFMT_DXT2: case D3DFMT_DXT3: case D3DFMT_DXT4: case D3DFMT_DXT5: case MAKEFOURCC('A', 'T', 'I', '2'): bytes += blocks * 16; break;
			case D3DFMT_A8: case D3DFMT_L8: case D3DFMT_P8: case D3DFMT_A4L4: case D3DFMT_R3G3B2: bytes += pixels; break;
			case D3DFMT_R5G6B5: case D3DFMT_X1R5G5B5: case D3DFMT_A1R5G5B5: case D3DFMT_A4R4G4B4: case D3DFMT_X4R4G4B4: case D3DFMT_A8L8:
			case D3DFMT_A8R3G3B2: case D3DFMT_A8P8: case D3DFMT_L16: case D3DFMT_V8U8: case D3DFMT_R16F: bytes += pixels * 2; break;
			case D3DFMT_R8G8B8: bytes += pixels * 3; break;
			case D3DFMT_A16B16G16R16: case D3DFMT_A16B16G16R16F: case D3DFMT_Q16W16V16U16: case D3DFMT_G32R32F: bytes += pixels * 8; break;
			case D3DFMT_A32B32G32R32F: bytes += pixels * 16; break;
			default: bytes += pixels * 4; break;	// the 32-bit formats
			}
		}
		return bytes;
	}

	// UNOFFICIAL 2026-11-12 BudgetMB: what the device has on its 16 pixel texture stages, read once before a frame's releases. Addresses
	// to compare only: the reference GetTexture takes is given back at once (a map's own reference keeps it alive until Drop).
	struct Stages {
		IDirect3DBaseTexture9* Bound[16] = {};
		bool Known[16] = {};
		Stages() {
			if (!TheRenderManager || !TheRenderManager->device) return;
			for (DWORD stage = 0; stage < 16; stage++) {
				Known[stage] = SUCCEEDED(TheRenderManager->device->GetTexture(stage, &Bound[stage]));
				if (Bound[stage]) Bound[stage]->Release();
				if (!Known[stage]) Bound[stage] = nullptr;
			}
		}
	};

	// UNOFFICIAL 2026-11-12 BudgetMB: the one place a map's texture is given up (Trim, ReloadTest); the caller takes the map out of Held.
	// Nothing may keep the texture's address past this (this code base has crashed that way: shaders kept a texture the plugin had
	// released, and SetTexture touched freed memory). Where the address lives, and what is done about each:
	// (1) Map::Texture: cleared here. No draw is in flight: this runs from Upload, before the frame's scene, on the render thread, and
	//     ForObject reads Map::Texture afresh at every draw. A read of the file on its way cannot exist: a map has one read at a time
	//     (Queued), and it ended when this texture was made.
	// (2) The device's stage 2, where Send binds it, or any stage a save / restore of the stages put it back on: taken off.
	// (3) The game's note of each stage's texture (NiDX9RenderState, NoteDeviceTexture): with a dead address in it the game would skip
	//     its own bind of a new texture that got the same address. Cleared, with the device's stage, so the two stay in step.
	// Not held anywhere else: the object shaders' sampler is NVR_RmaosMap, not a TESR_ one, so no ShaderRecord caches the pointer
	// (ShaderManager::ClearShaderSamplers has nothing to clear); ReflMaterial takes a yes / no and a roughness, not the texture; state
	// blocks and the effects' GetTexture saves hold their own reference. A stage that could not be read counts as holding it if it is 2.
	static void DetachTexture(IDirect3DTexture9* tex, Stages& stages) {
		if (!tex) return;
		GpuDrivenWorld::ForgetRawTexture(tex);
		NiDX9RenderState* state = TheRenderManager ? TheRenderManager->renderState : nullptr;
		IDirect3DDevice9* dev = TheRenderManager ? TheRenderManager->device : nullptr;
		if (!dev) return;
		for (DWORD stage = 0; stage < 16; stage++) {
			const bool onDevice = stages.Known[stage] ? stages.Bound[stage] == tex : stage == 2;
			if (!onDevice && (!state || state->unk10A0[stage] != (UInt32)tex)) continue;
			dev->SetTexture(stage, nullptr);
			if (state) state->NoteDeviceTexture(stage, nullptr);
			stages.Bound[stage] = nullptr;
			stages.Known[stage] = true;
		}
	}

	static void Drop(Map& map, Stages& stages) {
		bool dropped = false;
		auto dropTex = [&](IDirect3DTexture9*& tex, unsigned long long& bytes, ID3D9NvrExtSharedImage*& sharedImg, uint64_t& remoteId) {
			if (!tex) return;
			dropped = true;
			DetachTexture(tex, stages);
			// Keep the D3D9 texture and shared VkImage alive past GpuDrivenWorld's 6-frame bindless retirement
			// so in-flight GPU draws never sample a freed VkImageView / freed memory.
			DeferredDrops.push_back({ tex, sharedImg, remoteId, DropFrameSeq + kRmaosGpuReleaseDelay });
			tex = nullptr;
			sharedImg = nullptr;
			remoteId = 0;
			HeldBytes -= (std::min)(HeldBytes, bytes);
			ReleasedBytes += bytes;
			bytes = 0;
			Loaded--;
			Released++;
		};
		dropTex(map.Texture, map.Bytes, map.SharedImg, map.RemoteId);
		dropTex(map.CoatTexture, map.CoatBytes, map.CoatSharedImg, map.CoatRemoteId);
		if (dropped) MaterialRules::BumpMaterialRevision();
	}

	static void ShutdownAssetBank() {
		for (PendingAsset& p : PendingAssets) {
			if (!p.Target) continue;
			if (p.IsCoat) p.Target->CoatQueued = false;
			else p.Target->Queued = false;
			if (p.Target->InFlightReads > 0) p.Target->InFlightReads--;
		}
		PendingAssets.clear();
		auto* asset = AssetBank::GetExtAsset();
		Stages stages;
		auto cleanHeldTex = [&](IDirect3DTexture9*& tex, unsigned long long& bytes, ID3D9NvrExtSharedImage*& sharedImg, uint64_t& remoteId) {
			const bool wasAssetBank = (sharedImg != nullptr || remoteId != 0);
			if (tex) GpuDrivenWorld::ForgetRawTexture(tex);
			if (sharedImg) {
				if (asset && tex) asset->SetTextureOverride(tex, nullptr);
				sharedImg->Release();
				sharedImg = nullptr;
			}
			if (remoteId) {
				AssetBank::ReleaseRemoteResource(remoteId);
				remoteId = 0;
			}
			if (wasAssetBank && tex) {
				DetachTexture(tex, stages);
				tex->Release();
				tex = nullptr;
				HeldBytes -= (std::min)(HeldBytes, bytes);
				bytes = 0;
				if (Loaded > 0) Loaded--;
			}
		};
		for (Map* map : Held) {
			if (!map) continue;
			cleanHeldTex(map->Texture, map->Bytes, map->SharedImg, map->RemoteId);
			cleanHeldTex(map->CoatTexture, map->CoatBytes, map->CoatSharedImg, map->CoatRemoteId);
		}
		Held.erase(std::remove_if(Held.begin(), Held.end(), [](const Map* map) { return !map || (!map->Texture && !map->CoatTexture); }), Held.end());
		for (auto& kv : EditorPreviews) {
			EditorBackup& bk = kv.second;
			cleanHeldTex(bk.Tex, bk.Bytes, bk.SharedImg, bk.RemoteId);
			cleanHeldTex(bk.CoatTexture, bk.CoatBytes, bk.CoatSharedImg, bk.CoatRemoteId);
		}
		DrainDeferredDrops(true);
	}

	static void QueueFile(Map* map, bool isCoat) {
		if (!map) return;
		if (!ShutdownRegistered) {
			ShutdownRegistered = true;
			AssetBank::RegisterShutdownCallback(ShutdownAssetBank);
		}
		bool& queued = isCoat ? map->CoatQueued : map->Queued;
		const std::string& file = isCoat ? map->CoatFile : map->File;
		const bool inBsa = isCoat ? map->CoatInBsa : map->InBsa;

		if (AssetBank::IsReady()) {
			std::string relPath = (file.size() > 5 && _strnicmp(file.c_str(), "Data\\", 5) == 0) ? file.substr(5) : file;
			NvrAssetRequest req = {};
			req.op    = NVR_ASSET_OP_LOAD_TEXTURE;
			req.flags = NVR_ASSET_TEX_ALLOW_BSA | NVR_ASSET_TEX_PREFER_LOOSE | NVR_ASSET_TEX_HIGH_PRIORITY | NVR_ASSET_TEX_POOL_RMAOS;
			strncpy_s(req.relPath, sizeof(req.relPath), relPath.c_str(), _TRUNCATE);
			const uint64_t reqId = AssetBank::SubmitRequest(req);
			if (reqId) {
				queued = true;
				map->InFlightReads++;
				PendingAssets.push_back({ reqId, map, isCoat, file, inBsa });
			}
			return;
		}
		if (inBsa) return;
		queued = true;
		map->InFlightReads++;
		std::lock_guard<std::mutex> hold(Lock);
		if (!WorkerStarted) { WorkerStarted = true; std::thread(Worker).detach(); }
		ToRead.push_back({ map, file, {}, {}, isCoat });
		Wake.notify_one();
	}

	// UNOFFICIAL 2026-11-12 BudgetMB / KeepSeconds ([Shaders.PBR.Rmaos], live, read once a second; a build whose defaults lack the keys:
	// 512 and 30). Once a frame from Upload. Over the budget, the maps no draw used for KeepSeconds are released, the longest unseen
	// first, at most kPerFrame a frame, until 85 % of the budget is left in use (so it does not release one map for every map that
	// arrives). KeepSeconds are counted on BudgetClockMs, which stands still while no map is drawn: coming back from a pause or a
	// loading screen does not find the whole view released. When every loaded map was drawn within KeepSeconds the place really
	// needs more than the budget: nothing is released (it would only load again next frame) and the log says so once.
	static void Trim() {
		DropFrameSeq++;
		DrainDeferredDrops(false);
		static const size_t kPerFrame = 8;
		const double lastFrameMs = FrameNowMs;
		FrameNowMs = CpuTimer::NowMs();
		if (BudgetDraws && lastFrameMs > 0.0) BudgetClockMs += std::clamp(FrameNowMs - lastFrameMs, 0.0, 250.0);
		BudgetDraws = 0;
		if (FrameNowMs - SettingsAtMs >= 1000.0) {
			SettingsAtMs = FrameNowMs;
			SettingManager::Configuration::ConfigNode node;
			const int budget = TheSettingManager->Config.FillNode(&node, "Shaders.PBR.Rmaos", "BudgetMB") ? std::clamp(node.IntValue, 0, 4096) : 512;
			KeepSeconds = TheSettingManager->Config.FillNode(&node, "Shaders.PBR.Rmaos", "KeepSeconds") ? std::clamp(node.FloatValue, 1.0f, 3600.0f) : 30.0f;
			if (budget != BudgetMB) { BudgetMB = budget; Trimming = false; ToldBudget = false; ToldAllInUse = false; }	// a new budget: its lines again
			if (BudgetMB > 0) {
				if (AssetBank::IsReady()) {
					VaPressureTier = 0;
					const AssetBank::VramGovernorState gov = AssetBank::GetVramGovernor();
					const int nextVramTier = gov.valid ? (int)gov.pressure : 0;
					int effBudget = BudgetMB;
					float effKeep = KeepSeconds;
					if (nextVramTier >= (int)AssetBank::VramPressure::Critical) {
						effBudget = (std::max)(64, (std::min)(BudgetMB, BudgetMB / 4));
						effKeep   = (std::min)(KeepSeconds, 8.0f);
					} else if (nextVramTier >= (int)AssetBank::VramPressure::Elevated) {
						effBudget = (std::max)(128, (std::min)(BudgetMB, BudgetMB / 2));
						effKeep   = (std::min)(KeepSeconds, 20.0f);
					}
					if (nextVramTier != VramPressureTier) {
						Logger::Log("UNOFFICIAL Rmaos VRAM governor: pressure %s (%.1f%% of %.0f MB) -> working set %d MB / %.0f s",
							AssetBank::VramPressureName((AssetBank::VramPressure)nextVramTier),
							gov.usageFrac * 100.0, (double)gov.budgetBytes / 1048576.0, effBudget, effKeep);
						ToldAllInUse = false;
						if (effBudget < EffectiveBudgetMB) { Trimming = false; ScanAtMs = 0.0; }
						VramPressureTier = nextVramTier;
					}
					EffectiveBudgetMB = effBudget;
					EffectiveKeepSeconds = effKeep;
				} else {
					VramPressureTier = 0;
					MEMORYSTATUSEX ms = { sizeof(ms) };
					const double usedMB = GlobalMemoryStatusEx(&ms) ? (ms.ullTotalVirtual - ms.ullAvailVirtual) / 1048576.0 : 0.0;
					int nextTier = VaPressureTier;
					if (usedMB >= 3400.0) nextTier = 2;
					else if (VaPressureTier >= 2) {
						if (usedMB < 2900.0) nextTier = 0;
						else if (usedMB < 3300.0) nextTier = 1;
					}
					else if (usedMB >= 3000.0) nextTier = 1;
					else if (VaPressureTier == 1 && usedMB < 2900.0) nextTier = 0;

					const int effBudget = nextTier >= 2 ? (std::min)(BudgetMB, 192) : nextTier == 1 ? (std::min)(BudgetMB, 256) : BudgetMB;
					const float effKeep = nextTier >= 2 ? (std::min)(KeepSeconds, 8.0f) : nextTier == 1 ? (std::min)(KeepSeconds, 15.0f) : KeepSeconds;
					if (nextTier != VaPressureTier) {
						Logger::Log(nextTier > 0
							? "UNOFFICIAL Rmaos budget: 32-bit address space %.0f MB -> working set tightened to %d MB / %.0f s"
							: "UNOFFICIAL Rmaos budget: 32-bit address space %.0f MB -> working set restored to %d MB / %.0f s",
							usedMB, effBudget, effKeep);
						ToldAllInUse = false;
						if (effBudget < EffectiveBudgetMB) { Trimming = false; ScanAtMs = 0.0; }
						VaPressureTier = nextTier;
					}
					EffectiveBudgetMB = effBudget;
					EffectiveKeepSeconds = effKeep;
				}
			}
			else {
				VaPressureTier = 0;
				EffectiveBudgetMB = 0;
				EffectiveKeepSeconds = KeepSeconds;
			}
		}
		const double mb = 1.0 / (1024.0 * 1024.0);
		// Worldspace / interior-exterior transition flush: wait 2.5s so active player/1P/companion maps refresh LastDrawMs,
		// then evict all maps not drawn since the transition so dead worldspace _rmaos.dds cannot pin shared slabs.
		if (TESObjectCELL* cell = Player ? Player->parentCell : nullptr) {
			void* curWs = (void*)cell->worldSpace;
			const bool curInt = cell->IsInterior();
			if (LastCellInit && (curWs != LastWorldSpace || curInt != LastIsInterior)) {
				TextureOffload::OnWorldSpaceChanged();
				AssetBank::NotifyWorldSpaceChanged();
				if (!Held.empty()) {
					WsPurgePending = true;
					WsPurgeCutoffMs = BudgetClockMs;
					WsPurgeReadyAtMs = FrameNowMs + 2500.0;
					WsPurgeDropped = 0;
					WsPurgeDroppedBytes = 0;
				}
			}
			LastWorldSpace = curWs;
			LastIsInterior = curInt;
			LastCellInit = true;
		}
		if (WsPurgePending && FrameNowMs >= WsPurgeReadyAtMs) {
			static std::vector<Map*> wsStale;
			wsStale.clear();
			for (Map* map : Held) {
				if (map && (map->Texture || map->CoatTexture) && map->LastDrawMs <= WsPurgeCutoffMs && !IsPreviewMap(map))
					wsStale.push_back(map);
			}
			if (!wsStale.empty()) {
				const size_t nDrop = (std::min)(wsStale.size(), (size_t)16);
				const unsigned long long beforeBytes = HeldBytes;
				Stages stages;
				for (size_t i = 0; i < nDrop; i++) Drop(*wsStale[i], stages);
				WsPurgeDropped += nDrop;
				if (beforeBytes > HeldBytes) WsPurgeDroppedBytes += (beforeBytes - HeldBytes);
				Held.erase(std::remove_if(Held.begin(), Held.end(), [](const Map* map) { return !map || (!map->Texture && !map->CoatTexture); }), Held.end());
			}
			if (wsStale.size() <= 16) {
				WsPurgePending = false;
				if (WsPurgeDropped > 0) {
					Logger::Log("UNOFFICIAL Rmaos worldspace flush: released %llu stale maps (%.1f MB); now %u loaded, %.1f MB",
						WsPurgeDropped, WsPurgeDroppedBytes * mb, (unsigned)Held.size(), HeldBytes * mb);
				}
			}
		}
		if (Released != ReleasedTold && FrameNowMs >= CountAtMs) {	// a count now and then, not a line per release
			Logger::Log("UNOFFICIAL Rmaos budget: %llu maps released so far (%llu since the last line, %.0f MB in all); now %u loaded, %.0f of %d MB",
				Released, Released - ReleasedTold, ReleasedBytes * mb, (unsigned)Held.size(), HeldBytes * mb, EffectiveBudgetMB);
			ReleasedTold = Released;
			CountAtMs = FrameNowMs + 60000.0;
		}
		if (EffectiveBudgetMB <= 0) { Trimming = false; return; }
		const unsigned long long budget = (unsigned long long)EffectiveBudgetMB << 20, target = budget / 100 * 85;
		if (!Trimming) {
			if (HeldBytes <= budget) return;
			Trimming = true;
			ScanAtMs = 0.0;
			if (!ToldBudget) {
				ToldBudget = true;
				CountAtMs = FrameNowMs + 10000.0;
				Logger::Log("UNOFFICIAL Rmaos budget: %u maps loaded, %.0f MB, over the budget of %d MB: maps not drawn for %.0f s are released from now on, "
					"the longest unseen first (they load again when drawn; [Shaders.PBR.Rmaos] BudgetMB, KeepSeconds)", (unsigned)Held.size(), HeldBytes * mb, EffectiveBudgetMB, EffectiveKeepSeconds);
			}
		}
		if (HeldBytes <= target) { Trimming = false; return; }
		if (FrameNowMs < ScanAtMs) return;
		static std::vector<Map*> unseen;
		unseen.clear();
		const double before = BudgetClockMs - 1000.0 * EffectiveKeepSeconds;
		for (Map* map : Held) if (map->LastDrawMs <= before && !IsPreviewMap(map)) unseen.push_back(map);
		if (unseen.empty()) {
			ScanAtMs = FrameNowMs + 1000.0;	// nothing old enough: looked at again in a second, not every frame
			if (HeldBytes > budget && !ToldAllInUse) {
				ToldAllInUse = true;
				Logger::Log("UNOFFICIAL Rmaos budget: %u maps loaded, %.0f MB, over the budget of %d MB, but every one was drawn in the last %.0f s: "
					"this place needs more than the budget, nothing is released (said once)", (unsigned)Held.size(), HeldBytes * mb, EffectiveBudgetMB, EffectiveKeepSeconds);
			}
			return;
		}
		const size_t count = (std::min)(unseen.size(), (VaPressureTier >= 2 || VramPressureTier >= (int)AssetBank::VramPressure::Critical) ? (size_t)16 : kPerFrame);
		std::partial_sort(unseen.begin(), unseen.begin() + count, unseen.end(), [](const Map* a, const Map* b) { return a->LastDrawMs < b->LastDrawMs; });
		Stages stages;
		for (size_t i = 0; i < count && HeldBytes > target; i++) Drop(*unseen[i], stages);
		Held.erase(std::remove_if(Held.begin(), Held.end(), [](const Map* map) { return !map->Texture && !map->CoatTexture; }), Held.end());
		if (HeldBytes <= target) Trimming = false;
	}

	// Once a frame: the files the worker has read, made into textures (at most two a frame), and c220 resent with the first object
	// (the effects drawn between frames use the high constant registers too).
#if NVR_TEST_TOOLS
	static void ReloadTest();
#endif
	// UNOFFICIAL 2026-10-18 UploadBudget (pbrpop, [Shaders.PBR.Rmaos], live): with a value above 0, as many maps a frame as fit in that many
	// milliseconds (at least one) instead of two: a new place's maps (hundreds indoors) arrive in a fraction of the frames, so fewer
	// objects are seen changing their look when theirs comes in. 0 = two a frame, as before.
	static void Upload() {
		Current[0] = -1.0f;
		EnvData::CacheValid = false;
		if (EnvData::Compiled) {
			EnvData::Live = TheSettingManager->GetSettingI("Shaders.PBR.EnvMaps", "FromGameData") != 0;
			EnvData::NoMask = std::clamp(TheSettingManager->GetSettingF("Shaders.PBR.EnvMaps", "FromGameDataNoMask"), 0.0f, 1.0f);
			{	// (a missing key: 0.5)
				SettingManager::Configuration::ConfigNode node;
				EnvData::Amount = TheSettingManager->Config.FillNode(&node, "Shaders.PBR.EnvMaps", "FromGameDataAmount") ?
					std::clamp(TheSettingManager->GetSettingF("Shaders.PBR.EnvMaps", "FromGameDataAmount"), 0.0f, 1.0f) : 0.5f;
			}
		}
#if NVR_TEST_TOOLS
		ReloadTest();
#endif
		Trim();	// UNOFFICIAL 2026-11-12 BudgetMB: before this frame's uploads and draws
		const float budget = TheSettingManager->GetSettingF("Shaders.PBR.Rmaos", "UploadBudget");
		FadeSeconds = (std::max)(TheSettingManager->GetSettingF("Shaders.PBR.Rmaos", "FadeIn"), 0.0f);
		const double start = CpuTimer::NowMs();
		FrameNowMs = start;
		int uploaded = 0;
		for (size_t i = 0; i < PendingAssets.size(); ) {
			AssetBank::CompletionItem item = {};
			if (!AssetBank::TryTakeCompletion(PendingAssets[i].ReqId, item)) {
				i++;
				continue;
			}
			PendingAsset p = std::move(PendingAssets[i]);
			PendingAssets[i] = std::move(PendingAssets.back());
			PendingAssets.pop_back();

			Map& target = *p.Target;
			IDirect3DTexture9*& dstTex = p.IsCoat ? target.CoatTexture : target.Texture;
			unsigned long long& dstBytes = p.IsCoat ? target.CoatBytes : target.Bytes;
			ID3D9NvrExtSharedImage*& dstShared = p.IsCoat ? target.CoatSharedImg : target.SharedImg;
			uint64_t& dstRemote = p.IsCoat ? target.CoatRemoteId : target.RemoteId;
			bool& dstQueued = p.IsCoat ? target.CoatQueued : target.Queued;
			bool& dstMissing = p.IsCoat ? target.CoatMissing : target.Missing;

			if (item.comp.status == 0 && item.image) {
				if (dstTex || IsPreviewMap(&target)) {
					item.image->Release();
					if (item.comp.resourceId) AssetBank::ReleaseRemoteResource(item.comp.resourceId);
					dstQueued = false;
					if (target.InFlightReads > 0) target.InFlightReads--;
					continue;
				}
				IDirect3DTexture9* stub = nullptr;
				auto* asset = AssetBank::GetExtAsset();
				const HRESULT hrStub = TheRenderManager->device->CreateTexture(1, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &stub, nullptr);
				const HRESULT hrOvr = (SUCCEEDED(hrStub) && stub && asset) ? asset->SetTextureOverride(stub, item.image) : E_FAIL;
				if (SUCCEEDED(hrStub) && SUCCEEDED(hrOvr)) {
					dstQueued = false;
					if (target.InFlightReads > 0) target.InFlightReads--;
					const bool alreadyHeld = p.IsCoat ? (target.Texture != nullptr) : (target.CoatTexture != nullptr);
					dstTex = stub;
					dstShared = item.image;
					dstRemote = item.comp.resourceId;
					if (!p.IsCoat) { target.AssetWidth = item.comp.width; target.AssetHeight = item.comp.height; }
					dstBytes = item.comp.allocationSize;
					if (!p.IsCoat) target.ArrivedMs = CpuTimer::NowMs();
					target.LastDrawMs = BudgetClockMs;
					Loaded++;
					HeldBytes += dstBytes;
					if (!alreadyHeld) Held.push_back(&target);
					if (LoadedAssetBank < 40) {
						LoadedAssetBank++;
						Logger::Log("[Rmaos] 64-bit AssetBank: %s (%ux%u mips=%u vkFmt=%u, %.1f KB VRAM, 0B 32-bit VA, src=%s)%s",
							p.File.c_str(), item.comp.width, item.comp.height, item.comp.mipLevels, item.comp.vkFormat,
							(double)dstBytes / 1024.0, item.comp.detail,
							LoadedAssetBank == 40 ? " (the last such line this session)" : "");
					}
					uploaded++;
				} else {
					if (stub) stub->Release();
					item.image->Release();
					if (item.comp.resourceId) AssetBank::ReleaseRemoteResource(item.comp.resourceId);
					if (!p.InBsa) {
						std::lock_guard<std::mutex> hold(Lock);
						if (!WorkerStarted) { WorkerStarted = true; std::thread(Worker).detach(); }
						ToRead.push_back({ &target, p.File, {}, {}, p.IsCoat });
						Wake.notify_one();
					} else {
						dstQueued = false;
						if (target.InFlightReads > 0) target.InFlightReads--;
						dstMissing = true;
					}
				}
			} else if (item.comp.status == -3 && !p.InBsa) {
				std::lock_guard<std::mutex> hold(Lock);
				if (!WorkerStarted) { WorkerStarted = true; std::thread(Worker).detach(); }
				ToRead.push_back({ &target, p.File, {}, {}, p.IsCoat });
				Wake.notify_one();
			} else {
				dstQueued = false;
				if (target.InFlightReads > 0) target.InFlightReads--;
				dstMissing = true;
				Logger::Log("[Rmaos] AssetBank could not load %s (status=%d: %s)", p.File.c_str(), item.comp.status, item.comp.detail);
			}
		}
		for (int n = 0; budget > 0.0f ? (n == 0 || CpuTimer::NowMs() - start < budget) : n < 2; n++) {
			Job job;
			{
				std::lock_guard<std::mutex> hold(Lock);
				if (Read.empty()) break;
				job = std::move(Read.front());
				Read.pop_front();
			}
			Wake.notify_one();	// UNOFFICIAL 2026-11-12: room in Read again, the worker reads the next file (kReadAhead)
			IDirect3DTexture9* texture = nullptr;
			if (!job.Bytes.empty())
				D3DXCreateTextureFromFileInMemoryEx(TheRenderManager->device, job.Bytes.data(), (UINT)job.Bytes.size(), D3DX_DEFAULT_NONPOW2,
					D3DX_DEFAULT_NONPOW2, D3DX_DEFAULT, 0, D3DFMT_UNKNOWN, D3DPOOL_DEFAULT, D3DX_DEFAULT, D3DX_DEFAULT, 0, NULL, NULL, &texture);
			// UNOFFICIAL 2026-11-12 BudgetMB: the map's read is over (Queued off: a map released later may be asked for again), and a
			// texture is counted: its bytes, in Held, and as drawn now, so it has KeepSeconds to be seen before it can be released.
			// (A map that already has a texture cannot come here, one read at a time; if it ever did, the new one is not kept.)
			Map& target = *job.Target;
			if (target.InFlightReads > 0) target.InFlightReads--;
			if (IsPreviewMap(&target)) {
				if (texture) texture->Release();
				if (job.IsCoat) target.CoatQueued = false;
				else target.Queued = false;
				continue;
			}
			if (job.IsCoat) {
				target.CoatQueued = false;
				if (texture && target.CoatTexture) texture->Release();
				else if (texture) {
					const bool alreadyHeld = (target.Texture != nullptr);
					target.CoatTexture = texture;
					target.CoatBytes = BytesOf(texture);
					target.LastDrawMs = BudgetClockMs;
					Loaded++;
					HeldBytes += target.CoatBytes;
					if (!alreadyHeld) Held.push_back(&target);
				}
				else { target.CoatMissing = true; Logger::Log("[Rmaos] could not load coat %s%s%s", job.File.c_str(), job.Note.empty() ? "" : ": ", job.Note.c_str()); }
			} else {
				target.Queued = false;
				if (texture && target.Texture) texture->Release();
				else if (texture) {
					const bool alreadyHeld = (target.CoatTexture != nullptr);
					target.Texture = texture; target.ArrivedMs = CpuTimer::NowMs(); Loaded++;
					target.Bytes = BytesOf(texture); target.LastDrawMs = BudgetClockMs;
					HeldBytes += target.Bytes;
					if (!alreadyHeld) Held.push_back(&target);
				}
				else { target.Missing = true; Logger::Log("[Rmaos] could not load %s%s%s", job.File.c_str(), job.Note.empty() ? "" : ": ", job.Note.c_str()); }
			}
			if (texture && !job.Note.empty() && Converted++ < 40) Logger::Log("[Rmaos] %s: %s%s", job.File.c_str(), job.Note.c_str(),
				Converted == 40 ? " (the last such line this session)" : "");
			uploaded++;
		}
		if (uploaded > 0) MaterialRules::BumpMaterialRevision();
#if NVR_TEST_TOOLS
		// DIAGNOSTIC (pbrpop, with [Main.Main.Misc] PbrPopLog on): how fast a place's maps arrive.
		static unsigned lines = 0;
		if (TheSettingManager->GetSettingI("Main.Main.Misc", "PbrPopLog") && lines < 3000) {
			size_t toRead = 0, toUpload = 0;
			{ std::lock_guard<std::mutex> hold(Lock); toRead = ToRead.size(); toUpload = Read.size(); }
			if (uploaded || toRead || toUpload) {
				lines++;
				Logger::Log("RMAOS STREAM: uploaded %d in %.2f ms (loaded so far %d); waiting: %u to read, %u to upload", uploaded, CpuTimer::NowMs() - start, Loaded,
					(unsigned)toRead, (unsigned)toUpload);
			}
		}
#endif
	}

#if NVR_TEST_TOOLS
	// TEST (pbrpop, [Shaders.PBR.Rmaos] ReloadTest): a new nonzero value drops every loaded map, so they arrive again as in a new place
	// (the arrival seen with a still camera). Maps still on their way are left alone.
	static void ReloadTest() {
		static int last = 0;
		const int want = TheSettingManager->GetSettingI("Shaders.PBR.Rmaos", "ReloadTest");
		if (want == last) return;
		last = want;
		if (!want) return;
		TheRenderManager->device->SetTexture(2, nullptr);
		TheRenderManager->renderState->NoteDeviceTexture(2, nullptr);
		// UNOFFICIAL 2026-11-12 BudgetMB: through Drop, as the budget's releases (the bytes, Held and the stages kept right); its
		// counts are put back, these are not the budget's releases
		const unsigned long long released = Released, releasedBytes = ReleasedBytes;
		Stages stages;
		for (Map* map : Held) Drop(*map, stages);
		const int dropped = (int)Held.size();
		Held.clear();
		Released = released; ReleasedBytes = releasedBytes;
		Logger::Log("RMAOS STREAM: ReloadTest %d: %d maps dropped (they load again as they are drawn)", want, dropped);
	}
#endif

	// Every draw with a map binds it (stage 2 is the effects' too between the passes); without one, stage 2 is left as it is:
	// the shader does not read it then.
	static void BindStage2(IDirect3DTexture9* texture) {
		TheRenderManager->device->SetTexture(2, texture);
		TheRenderManager->renderState->NoteDeviceTexture(2, texture);
		const DWORD states[][2] = { {D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP}, {D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP},
			{D3DSAMP_MAGFILTER, D3DTEXF_LINEAR}, {D3DSAMP_MINFILTER, D3DTEXF_LINEAR}, {D3DSAMP_MIPFILTER, D3DTEXF_LINEAR},
			{D3DSAMP_SRGBTEXTURE, FALSE} };
		for (const auto& s : states) TheRenderManager->SetSamplerState(2, (D3DSAMPLERSTATETYPE)s[0], s[1]);
	}

	// PAR2013..PAR2028 do not define PAR_FULL, so ParallaxTemplate binds HeightMap to stage 2 instead of s3.
	static bool Stage2IsParallaxHeightMap() {
		const auto* cur = ShaderRecordPixel::Current;
		if (!cur || !cur->Name || memcmp(cur->Name, "PAR", 3) != 0) return false;
		const int num = atoi(cur->Name + 3);
		return num >= 2013 && num <= 2028;
	}

	static void Send(const float values[4], IDirect3DTexture9* texture) {
		LastTexture = texture;
		if (texture && !Stage2IsParallaxHeightMap()) BindStage2(texture);
		if (!memcmp(values, Current, sizeof(Current))) return;
		memcpy(Current, values, sizeof(Current));
		TheRenderManager->device->SetPixelShaderConstantF(220, Current, 1);
	}

	// UNOFFICIAL 2026-11-19: a shader bind or deferred->forward swap during the draw can overwrite stage 2 (the game's own texture bind
	// or SetCT); re-bind this object's _rmaos / _m texture so NVR_RmaosMap never reads a stale stage-2 binding.
	static void AfterBind() {
		if (Compiled && LastTexture && !Stage2IsParallaxHeightMap()) BindStage2(LastTexture);
	}

	static void EnsureChecked() {
		if (Checked) return;
		Checked = true;
		Compiled = TheSettingManager->GetSettingI("Shaders.PBR.Rmaos", "Enabled") != 0;	// as ShaderRecord compiled it
		EnvData::Compiled = Compiled && TheSettingManager->GetSettingI("Shaders.PBR.EnvMaps", "FromGameData") != 0;	// (ShaderRecord BuildDefines)
		EnvData::Live = EnvData::Compiled;
		if (EnvData::Compiled) Logger::Log("UNOFFICIAL FromGameData: metal from the game's env-map data (flag, strength, _m mask) compiled into the object shaders");
	}

	// One object about to be drawn (RenderPassStandard/Skinned hooks).
	static void ForObject(const PointShadowForward::RenderPassView* pass) {
		ThisDraw = false;
		EnsureChecked();
		if (!Compiled) return;
		PBRShaders* pbr = TheShaderManager->Shaders.PBR;
		// UNOFFICIAL 2026-11-18 MetalFromMap on by default (owner: "maps decide"; settings step 91). A modder's report: a gun with a hand-made
		// _rmaos map kept its matte rust and shiny steel in the world but came out with one uniform gloss in first person. With MetalFromMap
		// off the metal was the colour guess, and the first-person guess ([Shaders.PBR.Metal] FirstPerson 1.0, GreyMetal 0.5) made every grey
		// part at least half metal whatever the map said, so its sky reflection covered the map's roughness; the world's guess (GreyMetal 0)
		// made almost nothing metal, so the world looked right by chance, its authored metal ignored as well.
		const bool metalFromMap = pbr && pbr->RmaosSettings.MetalFromMap;
		float values[4] = { 0.0f, pbr ? pbr->RmaosSettings.OcclusionNow : 1.0f, pbr ? (float)pbr->RmaosSettings.DebugView : 0.0f,
			metalFromMap ? 1.0f : 0.0f };	// UNOFFICIAL 2026-10-28 w: MetalFromMap (Object.hlsl getDerivedMetallic)	// UNOFFICIAL 2026-10-18: Occlusion x the weather's AOScale
		Map* map = nullptr;
		NiGeometry* geometry = pass ? pass->geometry : nullptr;
		BSShaderProperty* property = geometry ? (BSShaderProperty*)geometry->GetProperty(NiProperty::PropertyType::kType_Shade) : nullptr;
		const UInt32 vtable = property ? *(UInt32*)property : 0;
		if ((vtable == 0x10AE0D0 || vtable == 0x10B9910) && !(property->ulFlags[0] & BSShaderProperty::Landscape)) {	// BSShaderPPLightingProperty, Lighting30ShaderProperty
			BSShaderPPLightingProperty* lighting = (BSShaderPPLightingProperty*)property;
			const NiSourceTexture* diffuse = lighting->ppTextures[0] ? lighting->ppTextures[0][0] : nullptr;
			if (diffuse && diffuse->ddsPath1 && diffuse->ddsPath1[0]) {
				auto known = ByTexture.find(diffuse);
				// (UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): on, the path compared once per texture per RenderHook call, LeanHooks.h TexSame)
				if (known != ByTexture.end() && (LeanHooks::On ? LeanHooks::TexSame(known->second.Tag, known->second.Path, diffuse->ddsPath1) : known->second.Path == diffuse->ddsPath1)) map = known->second.Found;
				else {
					Forget();	// UNOFFICIAL 2026-11-12: ByTexture was insert-only; bounded now (known is not used past here)
					map = Find(MaterialRules::Normalize(diffuse->ddsPath1), pbr && pbr->RmaosSettings.LogMatches);
					ByTexture[diffuse] = { std::string(diffuse->ddsPath1), map };
				}
			}
		}
		if (map) map->LastSeenMs = FrameNowMs;	// UNOFFICIAL 2026-11-12 (Forget)
		// UNOFFICIAL 2026-11-12: only with the live switch on. The maps used to start loading with On off too (only their use below
		// read it), filling memory for nothing. Switched on later, they load at the next draw, as at a first sight.
		if (map && !map->Missing && !map->Texture && !map->Queued && pbr && pbr->RmaosSettings.On)
			QueueFile(map, false);
		if (map && !map->CoatMissing && !map->CoatTexture && !map->CoatQueued && pbr && pbr->RmaosSettings.On)
			QueueFile(map, true);
		const bool on = map && map->Texture && pbr && pbr->RmaosSettings.On;
		const bool coatOn = map && map->CoatTexture && pbr && pbr->RmaosSettings.On;
		if (on || coatOn) { map->LastDrawMs = BudgetClockMs; BudgetDraws++; }	// UNOFFICIAL 2026-11-12 BudgetMB: in use (Trim releases the longest unseen)
		VmCoat::CurrentCoatTex = coatOn ? map->CoatTexture : nullptr;
		float share = 1.0f;	// UNOFFICIAL FadeIn: the map's share while it comes in
		if (on && FadeSeconds > 0.0f) share = std::clamp((float)((FrameNowMs - map->ArrivedMs) / (1000.0 * FadeSeconds)), 0.001f, 1.0f);
		values[0] = on ? share : 0.0f;
		ThisDraw = on;
		if (on && (ReflMaterial::Writing || ReflMaterial::FirstPersonLive) && map->ReflGeneration != ReflMaterial::OverrideGeneration) {
			map->ReflRough = ReflMaterial::RoughFor(map->File);
			map->ReflGeneration = ReflMaterial::OverrideGeneration;
		}
		ReflMaterial::DrawRough = on ? map->ReflRough : -1.0f;
		// UNOFFICIAL 2026-11-09 FromGameData & MaterialRules::MetalMask: bind _m mask on s2 when applicable, and update c94 only when changed
		IDirect3DBaseTexture9* envMask = nullptr;
		if (!on && MaterialRulesDraw::Active && MaterialRulesDraw::Current[0] > 0.5f &&
			MaterialRulesDraw::Current[2] > 0.5f && MaterialRulesDraw::Current[2] < 1.75f &&
			(vtable == 0x10AE0D0 || vtable == 0x10B9910) && !(property->ulFlags[0] & BSShaderProperty::Landscape)) {
			NiSourceTexture** mask = ((BSShaderPPLightingProperty*)property)->ppTextures[5];
			if (mask && *mask && (*mask)->rendererData) envMask = (*mask)->rendererData->dTexture;
		}
		const float wantMaskFlag = envMask ? 1.5f : 1.0f;
		if (MaterialRulesDraw::Active && MaterialRulesDraw::Current[0] > 0.5f &&
			MaterialRulesDraw::Current[2] > 0.5f && MaterialRulesDraw::Current[2] < 1.75f &&
			MaterialRulesDraw::Current[2] != wantMaskFlag) {
			MaterialRulesDraw::Current[2] = wantMaskFlag;
			TheRenderManager->device->SetPixelShaderConstantF(197, MaterialRulesDraw::Current, 1);
		}
		if (EnvData::Compiled) {
			float env[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
			if (EnvData::Live) {
				env[0] = 1.0f;
				env[3] = EnvData::NoMask;
				if ((vtable == 0x10AE0D0 || vtable == 0x10B9910) && !(property->ulFlags[0] & BSShaderProperty::Landscape)) {
					const UInt32 flags = EyeMesh::Flags(property);	// (2026-12-09: + the eye bit for eyes without it)
					// UNOFFICIAL 2026-11-09 (a tester's path-traced character: head and hair came out as polished gold with FromGameData on):
					// hair and FaceGen heads are never made metal by the flag (hair meshes carry it for a faint sheen; with no mask the
					// whole surface took the flag's full strength), and the flag's strength is scaled (FromGameDataAmount)
					const bool body = (flags & ((1u << BSSP_FACEGEN) | (1u << BSSP_HAIR))) != 0;
					const bool flagged = (flags & (1u << BSSP_ENVIRONMENT_MAPPING)) && !body &&
						!(flags & ((1u << BSSP_EYE_ENVIRONMENT_MAPPING) | (1u << BSSP_WINDOW_ENVIRONMENT_MAPPING)));
					if (body && (flags & (1u << BSSP_ENVIRONMENT_MAPPING))) {
						EnvData::Bodies++;
						const std::string name = geometry && geometry->m_pcName ? geometry->m_pcName : "?";
						if (EnvData::Seen.size() < 60 && EnvData::Seen.insert("b:" + name).second)
							Logger::Log("UNOFFICIAL FromGameData: '%s' carries the env-map flag but is %s: left out (flags %08X, strength %.2f)", name.c_str(),
								(flags & (1u << BSSP_HAIR)) ? "hair" : "a FaceGen head", flags, property->fEnvMapScale);
					}
					if (flagged) {
						env[1] = std::clamp(property->fEnvMapScale, 0.0f, 4.0f) * EnvData::Amount;
						NiSourceTexture** mask = ((BSShaderPPLightingProperty*)property)->ppTextures[5];
						if (!on && mask && *mask && (*mask)->rendererData) envMask = (*mask)->rendererData->dTexture;
						env[2] = envMask ? 1.0f : 0.0f;
						EnvData::Flagged++;
						if (envMask) EnvData::Masked++;
						if (EnvData::Seen.size() < 60 && EnvData::Seen.insert(std::string(geometry && geometry->m_pcName ? geometry->m_pcName : "?")).second)
							Logger::Log("UNOFFICIAL FromGameData: env-mapped object %llu '%s': strength %.2f, %s (%llu with a mask so far)", EnvData::Flagged,
								geometry && geometry->m_pcName ? geometry->m_pcName : "?", env[1], envMask ? "its _m mask" : on ? "its _rmaos map decides" : "no mask",
								EnvData::Masked);
					}
				}
			}
			// UNOFFICIAL 2026-12-09 (audit): not on land draws. On the land shaders c94 is TESR_TerrainParallaxIso, uploaded by the
			// record's SetCT only on a shader handle change, so a second land draw with the same shader read the env data instead
			// (parallax self-shadows off, SkipEmptyLayers off). A land bind after a non-land draw is a handle change and restores it.
			const bool land = property && (property->ulFlags[0] & BSShaderProperty::Landscape);
			if (!land) {
				if (!EnvData::CacheValid || memcmp(env, EnvData::Cached, sizeof(env)) != 0) {
					TheRenderManager->device->SetPixelShaderConstantF(94, env, 1);
					memcpy(EnvData::Cached, env, sizeof(env));
					EnvData::CacheValid = true;
				}
				EnvData::Dirty = env[1] > 0.0f;
			} else {
				EnvData::CacheValid = false;
			}
		}
		Send(values, on ? map->Texture : (IDirect3DTexture9*)envMask);
	}

	// Pre-BeginPass check for RenderPassImmediatelyHook (0x00B994F0) so skipping 0x244-0x24B (including 0x248)
	// never leaves non-volatile constants un-uploaded inside RenderPassStandardHook / RenderPassSkinnedHook.
	static bool ShouldSkipEnvPassEarly(const PointShadowForward::RenderPassView* pass) {
		if (!pass || pass->passEnum < 0x244 || pass->passEnum > 0x24B) return false;
		EnsureChecked();
		if (!Compiled) return false;
		PBRShaders* pbr = TheShaderManager ? TheShaderManager->Shaders.PBR : nullptr;
		if (!pbr || !pbr->RmaosSettings.On) return false;
		NiGeometry* geo = pass->geometry;
		BSShaderProperty* prop = geo ? (BSShaderProperty*)geo->GetProperty(NiProperty::PropertyType::kType_Shade) : nullptr;
		if (!prop) return false;
		const UInt32 flags = EyeMesh::Flags(prop);
		if ((flags & ((1u << BSSP_EYE_ENVIRONMENT_MAPPING) | (1u << BSSP_WINDOW_ENVIRONMENT_MAPPING))) != 0) return false;
		const UInt32 vtable = *(UInt32*)prop;
		if ((vtable != 0x10AE0D0 && vtable != 0x10B9910) || (prop->ulFlags[0] & BSShaderProperty::Landscape)) return false;
		BSShaderPPLightingProperty* lighting = (BSShaderPPLightingProperty*)prop;
		const NiSourceTexture* diffuse = lighting->ppTextures[0] ? lighting->ppTextures[0][0] : nullptr;
		if (!diffuse || !diffuse->ddsPath1 || !diffuse->ddsPath1[0]) return false;
		auto known = ByTexture.find(diffuse);
		if (known == ByTexture.end()) return false;
		Map* map = known->second.Found;
		return map && map->Texture != nullptr;
	}

	// UNOFFICIAL 2026-11-27: legacy additive env-map ("chrome") passes (0x244-0x24B) double-reflect and wash out authored _rmaos PBR surfaces
	// now that _rmaos dielectrics + metals evaluate unified roughness-filtered IBL on the base pass. Skip on _rmaos assets except eyes/windows.
	static bool ShouldSkipEnvPass(const PointShadowForward::RenderPassView* pass) {
		if (!ThisDraw || !pass || pass->passEnum < 0x244 || pass->passEnum > 0x24B) return false;
		NiGeometry* geo = pass->geometry;
		BSShaderProperty* prop = geo ? (BSShaderProperty*)geo->GetProperty(NiProperty::PropertyType::kType_Shade) : nullptr;
		if (!prop) return false;
		const UInt32 flags = EyeMesh::Flags(prop);
		return (flags & ((1u << BSSP_EYE_ENVIRONMENT_MAPPING) | (1u << BSSP_WINDOW_ENVIRONMENT_MAPPING))) == 0;
	}

	// UNOFFICIAL 2026-11-09 FromGameData: after the object's draw. A draw that does not come through ForObject (the game's sorted blended
	// list, another plugin's draws) read whatever the last object left in c94: one object's metal on the next. Put "on, no flag" back.
	static void AfterObject() {
		LastTexture = nullptr;
		VmCoat::CurrentCoatTex = nullptr;
		if (!EnvData::Compiled || !EnvData::Dirty) return;
		const float env[4] = { EnvData::Live ? 1.0f : 0.0f, 0.0f, 0.0f, EnvData::NoMask };
		if (!EnvData::CacheValid || memcmp(env, EnvData::Cached, sizeof(env)) != 0) {
			TheRenderManager->device->SetPixelShaderConstantF(94, env, 1);
			memcpy(EnvData::Cached, env, sizeof(env));
			EnvData::CacheValid = true;
		}
		EnvData::Dirty = false;
	}

	static bool HasSidecarMap(const NiSourceTexture* diffuse) {
		EnsureChecked();
		if (!Compiled || !diffuse || !diffuse->ddsPath1 || !diffuse->ddsPath1[0]) return false;
		PBRShaders* pbr = TheShaderManager ? TheShaderManager->Shaders.PBR : nullptr;
		if (!pbr || !pbr->RmaosSettings.On) return false;
		Map* map = nullptr;
		auto known = ByTexture.find(diffuse);
		if (known != ByTexture.end() && (LeanHooks::On ? LeanHooks::TexSame(known->second.Tag, known->second.Path, diffuse->ddsPath1) : known->second.Path == diffuse->ddsPath1)) {
			map = known->second.Found;
		} else {
			Forget();
			map = Find(MaterialRules::Normalize(diffuse->ddsPath1), pbr->RmaosSettings.LogMatches);
			ByTexture[diffuse] = { std::string(diffuse->ddsPath1), map };
		}
		if (!map) return false;
		map->LastSeenMs = FrameNowMs;
		return !map->Missing || !map->CoatMissing;
	}

	// Query _rmaos and optional _coat sidecar textures for GpuDrivenWorld bindless static batching.
	static bool QueryForGpuWorld(const NiSourceTexture* diffuse, IDirect3DTexture9*& outTex, IDirect3DTexture9*& outCoatTex, float& outAoStrength, bool& outMetalFromMap) {
		outTex = nullptr;
		outCoatTex = nullptr;
		outAoStrength = 0.0f;
		outMetalFromMap = false;
		EnsureChecked();
		if (!Compiled || !diffuse || !diffuse->ddsPath1 || !diffuse->ddsPath1[0]) return false;
		PBRShaders* pbr = TheShaderManager ? TheShaderManager->Shaders.PBR : nullptr;
		if (!pbr || !pbr->RmaosSettings.On) return false;
		if (pbr->RmaosSettings.DebugView != 0 || pbr->Constants.Data.x > 1.5f) return false;
		Map* map = nullptr;
		auto known = ByTexture.find(diffuse);
		if (known != ByTexture.end() && (LeanHooks::On ? LeanHooks::TexSame(known->second.Tag, known->second.Path, diffuse->ddsPath1) : known->second.Path == diffuse->ddsPath1)) {
			map = known->second.Found;
		} else {
			Forget();
			map = Find(MaterialRules::Normalize(diffuse->ddsPath1), pbr->RmaosSettings.LogMatches);
			ByTexture[diffuse] = { std::string(diffuse->ddsPath1), map };
		}
		if (!map) return false;
		map->LastSeenMs = FrameNowMs;
		if (!map->CoatMissing && !map->CoatTexture) {
			if (!map->CoatQueued)
				QueueFile(map, true);
			return false; // Coat textures wait until uploaded before entering GDW
		}
		if (!map->Missing && !map->Texture) {
			if (!map->Queued)
				QueueFile(map, false);
			return false; // Streaming in; wait until uploaded
		}
		if (FadeSeconds > 0.0f && (FrameNowMs - map->ArrivedMs) < 1000.0 * (double)FadeSeconds) return false;
		if (map->Missing && map->CoatMissing) return false;
		map->LastDrawMs = BudgetClockMs;
		BudgetDraws++;
		outTex = map->Texture;
		outCoatTex = map->CoatTexture;
		outAoStrength = pbr->RmaosSettings.OcclusionNow;
		outMetalFromMap = pbr->RmaosSettings.MetalFromMap;
		return (outTex != nullptr || outCoatTex != nullptr);
	}

	static void TouchForGpuWorld(const NiSourceTexture* diffuse) {
		if (!diffuse || !diffuse->ddsPath1 || !diffuse->ddsPath1[0]) return;
		auto known = ByTexture.find(diffuse);
		if (known == ByTexture.end()) return;
		if (!(LeanHooks::On ? LeanHooks::TexSame(known->second.Tag, known->second.Path, diffuse->ddsPath1) : known->second.Path == diffuse->ddsPath1)) return;
		Map* map = known->second.Found;
		if (!map) return;
		map->LastSeenMs = FrameNowMs;
		map->LastDrawMs = BudgetClockMs;
		BudgetDraws++;
	}

	int LoadedCount() { return Loaded; }

	static bool SetLivePreview(const std::string& normPath, IDirect3DTexture9* previewTex) {
		EnsureChecked();
		if (normPath.empty() || !previewTex) return false;
		Map* map = Find(normPath, false);
		if (!map) return false;
		Stages stages;
		auto it = EditorPreviews.find(normPath);
		if (it == EditorPreviews.end()) {
			EditorBackup bk;
			bk.Tex = map->Texture;
			bk.SharedImg = map->SharedImg;
			bk.RemoteId = map->RemoteId;
			bk.AssetWidth = map->AssetWidth;
			bk.AssetHeight = map->AssetHeight;
			bk.Bytes = map->Bytes;
			bk.File = map->File;
			bk.Missing = map->Missing;
			bk.InBsa = map->InBsa;
			bk.CoatTexture = map->CoatTexture;
			bk.CoatSharedImg = map->CoatSharedImg;
			bk.CoatRemoteId = map->CoatRemoteId;
			bk.CoatBytes = map->CoatBytes;
			bk.CoatFile = map->CoatFile;
			bk.CoatMissing = map->CoatMissing;
			bk.CoatInBsa = map->CoatInBsa;
			it = EditorPreviews.emplace(normPath, std::move(bk)).first;
		}
		EditorBackup& bk = it->second;
		if (bk.PreviewTex == previewTex) {
			// Same texture object updated in place: force bindless/device refresh without leaking refs.
			DetachTexture(previewTex, stages);
			ByTexture.clear();
			GpuDrivenWorld::InvalidateMaterialCache();
			return true;
		}
		if (bk.PreviewTex) {
			DetachTexture(bk.PreviewTex, stages);
			bk.PreviewTex->Release();
			bk.PreviewTex = nullptr;
		}
		if (map->Texture && map->Texture != bk.PreviewTex) DetachTexture(map->Texture, stages);
		if (map->CoatTexture) DetachTexture(map->CoatTexture, stages);
		previewTex->AddRef();
		bk.PreviewTex = previewTex;
		map->Texture = previewTex;
		map->SharedImg = nullptr;
		map->RemoteId = 0;
		map->Missing = false;
		map->InBsa = false;
		map->CoatTexture = nullptr;
		map->CoatSharedImg = nullptr;
		map->CoatRemoteId = 0;
		map->CoatMissing = true;
		map->ArrivedMs = -1.0e9;
		map->LastSeenMs = FrameNowMs;
		map->LastDrawMs = BudgetClockMs;
		map->ReflGeneration = 0;
		ByTexture.clear();
		MaterialRules::BumpMaterialRevision();
		GpuDrivenWorld::InvalidateMaterialCache();
		return true;
	}

	static void ClearLivePreview(const std::string& normPath) {
		auto it = EditorPreviews.find(normPath);
		if (it == EditorPreviews.end()) return;
		Stages stages;
		EditorBackup bk = std::move(it->second);
		EditorPreviews.erase(it);
		if (bk.PreviewTex) {
			DetachTexture(bk.PreviewTex, stages);
			bk.PreviewTex->Release();
		}
		auto mapIt = ByPath.find(normPath);
		if (mapIt != ByPath.end()) {
			Map& map = mapIt->second;
			map.Texture = bk.Tex;
			map.SharedImg = bk.SharedImg;
			map.RemoteId = bk.RemoteId;
			map.AssetWidth = bk.AssetWidth;
			map.AssetHeight = bk.AssetHeight;
			map.Bytes = bk.Bytes;
			map.File = bk.File;
			map.Missing = bk.Missing;
			map.InBsa = bk.InBsa;
			map.CoatTexture = bk.CoatTexture;
			map.CoatSharedImg = bk.CoatSharedImg;
			map.CoatRemoteId = bk.CoatRemoteId;
			map.CoatBytes = bk.CoatBytes;
			map.CoatFile = bk.CoatFile;
			map.CoatMissing = bk.CoatMissing;
			map.CoatInBsa = bk.CoatInBsa;
			map.ReflGeneration = 0;
			map.LastSeenMs = FrameNowMs;
		}
		ByTexture.clear();
		MaterialRules::BumpMaterialRevision();
		GpuDrivenWorld::InvalidateMaterialCache();
	}

	static void ClearAllLivePreviews() {
		if (EditorPreviews.empty()) return;
		std::vector<std::string> keys;
		keys.reserve(EditorPreviews.size());
		for (const auto& kv : EditorPreviews) keys.push_back(kv.first);
		for (const std::string& k : keys) ClearLivePreview(k);
	}

	static bool CommitSavedLooseMap(const std::string& normPath, const std::string& fullFilePath, const std::vector<char>& ddsBytes) {
		EnsureChecked();
		if (normPath.empty() || ddsBytes.empty() || !TheRenderManager || !TheRenderManager->device) return false;
		IDirect3DTexture9* fresh = nullptr;
		std::vector<char> loadBytes = ddsBytes;
		char why[256] = {};
		DdsTranscode::ToLegacy(loadBytes, why, sizeof(why));
		if (FAILED(D3DXCreateTextureFromFileInMemoryEx(TheRenderManager->device, loadBytes.data(), (UINT)loadBytes.size(),
			D3DX_DEFAULT_NONPOW2, D3DX_DEFAULT_NONPOW2, D3DX_DEFAULT, 0, D3DFMT_UNKNOWN, D3DPOOL_DEFAULT,
			D3DX_DEFAULT, D3DX_DEFAULT, 0, nullptr, nullptr, &fresh)) || !fresh) {
			return false;
		}

		Map* map = Find(normPath, false);
		if (!map) {
			fresh->Release();
			return false;
		}
		Stages stages;
		bool hadHeldEntry = std::find(Held.begin(), Held.end(), map) != Held.end();
		auto it = EditorPreviews.find(normPath);
		if (it != EditorPreviews.end()) {
			EditorBackup bk = std::move(it->second);
			EditorPreviews.erase(it);
			if (bk.PreviewTex) {
				DetachTexture(bk.PreviewTex, stages);
				bk.PreviewTex->Release();
			}
			map->Texture = bk.Tex;
			map->SharedImg = bk.SharedImg;
			map->RemoteId = bk.RemoteId;
			map->Bytes = bk.Bytes;
			map->CoatTexture = bk.CoatTexture;
			map->CoatSharedImg = bk.CoatSharedImg;
			map->CoatRemoteId = bk.CoatRemoteId;
			map->CoatBytes = bk.CoatBytes;
			map->CoatFile = bk.CoatFile;
			map->CoatMissing = bk.CoatMissing;
			map->CoatInBsa = bk.CoatInBsa;
		}

		if (map->Texture) {
			DetachTexture(map->Texture, stages);
			if (map->SharedImg) {
				if (auto* asset = AssetBank::GetExtAsset()) asset->SetTextureOverride(map->Texture, nullptr);
				map->SharedImg->Release();
				map->SharedImg = nullptr;
			}
			if (map->RemoteId) {
				AssetBank::ReleaseRemoteResource(map->RemoteId);
				map->RemoteId = 0;
			}
			map->Texture->Release();
			map->Texture = nullptr;
			HeldBytes -= (std::min)(HeldBytes, map->Bytes);
			map->Bytes = 0;
			if (Loaded > 0) Loaded--;
		}

		map->File = fullFilePath;
		map->Missing = false;
		map->InBsa = false;
		map->Texture = fresh;
		map->Bytes = BytesOf(fresh);
		map->ArrivedMs = -1.0e9;
		map->LastDrawMs = BudgetClockMs;
		map->LastSeenMs = FrameNowMs;
		map->ReflGeneration = 0;
		HeldBytes += map->Bytes;
		Loaded++;
		if (!hadHeldEntry) Held.push_back(map);

		ByTexture.clear();
		MaterialRules::BumpMaterialRevision();
		GpuDrivenWorld::InvalidateMaterialCache();
		Logger::Log("[MaterialEditor] Saved & hot-loaded _rmaos map: %s", fullFilePath.c_str());
		return true;
	}
}

static MaterialResolver::GlobalSettings CurrentMaterialGlobals() {
	MaterialResolver::GlobalSettings g = {};
	RmaosDraw::EnsureChecked();
	if (!MaterialRulesDraw::Loaded) MaterialRulesDraw::Load();
	PBRShaders* pbr = TheShaderManager ? TheShaderManager->Shaders.PBR : nullptr;
	if (pbr) {
		g.rulesEnabled      = pbr->MaterialRulesSettings.Enabled;
		g.metalOn           = pbr->MaterialRulesSettings.MetalOn;
		g.debugView         = pbr->MaterialRulesSettings.DebugView;
		g.rmaosEnabled      = pbr->RmaosSettings.On && RmaosDraw::Compiled;
		g.rmaosAoStrength   = pbr->RmaosSettings.OcclusionNow;
		g.rmaosMetalFromMap = pbr->RmaosSettings.MetalFromMap;
	}
	g.envLive           = RmaosDraw::EnvData::Compiled && RmaosDraw::EnvData::Live;
	g.envAmount         = RmaosDraw::EnvData::Amount;
	g.envNoMask         = RmaosDraw::EnvData::NoMask;
	g.noHighlightGlobal = CapturedNormals::NoHighlightFlag && CapturedNormals::PtCodesCompiled;
	return g;
}

namespace MaterialEditorBridge {
	bool QueryRuleDetailed(const std::string& normPath, const char* meshName, RuleMatchInfo& outInfo, const MaterialRules::MeshSignals* signals) {
		outInfo = RuleMatchInfo();
		if (!MaterialRulesDraw::Loaded) MaterialRulesDraw::Load();
		if (normPath.empty()) {
			outInfo.rule = MaterialRules::Rule();
			outInfo.rule.Name = "default";
			outInfo.matchDesc = "no texture";
			return false;
		}
		MaterialResolver::SurfaceInput in = {};
		in.table = &MaterialRulesDraw::Table;
		in.liveOverrides = &MaterialRulesDraw::LiveOverrides;
		in.liveMeshOverrides = &MaterialRulesDraw::LiveMeshOverrides;
		in.normDiffuse = normPath;
		in.signals = signals ? *signals : MaterialRules::MeshSignals{};
		in.signals.MeshName = meshName ? meshName : "";
		if (!signals) in.signals.HasSpecular = true;
		const MaterialResolver::ResolvedMaterial res = MaterialResolver::ResolveSurface(CurrentMaterialGlobals(), in);
		outInfo.isFileRule = res.isExactFileRule;
		outInfo.isMeshRule = res.isMeshRule;
		outInfo.hasLiveOverride = res.hasLiveOverride;
		outInfo.rule = res.rule;
		if (outInfo.rule.Name.empty()) outInfo.rule.Name = "default";
		if (res.hasLiveOverride) {
			outInfo.kind = res.isMeshRule ? MaterialRules::MatchKind::MeshExact : MaterialRules::MatchKind::Exact;
			outInfo.matchDesc = res.isMeshRule ? "live preview (mesh + texture)" : "live preview (texture)";
		} else {
			int tracedRule = 0;
			outInfo.matchDesc = MaterialRulesDraw::Table.DescribeMatch(normPath, in.signals, &tracedRule, &outInfo.kind);
		}
		return res.hasLiveOverride || res.ruleIndex > 0;
	}

	bool QueryRule(const std::string& normPath, const char* meshName, MaterialRules::Rule& outRule, bool& outIsFileRule, bool& outHasLiveOverride, const MaterialRules::MeshSignals* signals) {
		RuleMatchInfo info;
		const bool ok = QueryRuleDetailed(normPath, meshName, info, signals);
		outRule = info.rule;
		outIsFileRule = info.isFileRule;
		outHasLiveOverride = info.hasLiveOverride;
		return ok;
	}

	std::vector<MaterialRules::Rule> ListMaterialClasses() {
		if (!MaterialRulesDraw::Loaded) MaterialRulesDraw::Load();
		return MaterialRulesDraw::Table.AllRules();
	}

	bool FindClassRule(const std::string& className, MaterialRules::Rule& outRule) {
		if (!MaterialRulesDraw::Loaded) MaterialRulesDraw::Load();
		std::string low = className;
		for (char& c : low) c = (char)tolower((unsigned char)c);
		if (low == "default") {
			outRule = MaterialRulesDraw::Table.Get(0);
			return true;
		}
		const int idx = MaterialRulesDraw::Table.FindClass(low.c_str());
		if (idx <= 0) return false;
		outRule = MaterialRulesDraw::Table.Get(idx);
		return true;
	}

	void SetLiveRuleOverride(const std::string& normPath, const MaterialRules::Rule& rule) {
		if (normPath.empty()) return;
		MaterialRulesDraw::LiveOverrides[normPath] = rule;
		MaterialRulesDraw::InvalidateCaches();
	}

	void ClearLiveRuleOverride(const std::string& normPath) {
		if (MaterialRulesDraw::LiveOverrides.erase(normPath))
			MaterialRulesDraw::InvalidateCaches();
	}

	void SetLiveMeshRuleOverride(const std::string& normMesh, const std::string& normPath, const MaterialRules::Rule& rule) {
		if (normMesh.empty() || normPath.empty()) return;
		MaterialRulesDraw::LiveMeshOverrides[MaterialRules::MakeMeshKey(normMesh, normPath)] = rule;
		MaterialRulesDraw::InvalidateCaches();
	}

	void ClearLiveMeshRuleOverride(const std::string& normMesh, const std::string& normPath) {
		if (normMesh.empty() || normPath.empty()) return;
		if (MaterialRulesDraw::LiveMeshOverrides.erase(MaterialRules::MakeMeshKey(normMesh, normPath)))
			MaterialRulesDraw::InvalidateCaches();
	}

	void ClearAllLiveRuleOverrides() {
		if (MaterialRulesDraw::LiveOverrides.empty() && MaterialRulesDraw::LiveMeshOverrides.empty()) return;
		MaterialRulesDraw::LiveOverrides.clear();
		MaterialRulesDraw::LiveMeshOverrides.clear();
		MaterialRulesDraw::InvalidateCaches();
	}

	void ReloadMaterialRulesFromDisk() {
		MaterialRulesDraw::ReloadFromDisk();
	}

	RmaosStatus QueryRmaos(const std::string& normPath) {
		RmaosStatus st;
		if (normPath.empty()) return st;
		RmaosDraw::EnsureChecked();
		std::vector<std::string> candidates;
		std::string defaultRel;
		RmaosDraw::BuildCandidateRelPaths(normPath, candidates, defaultRel);
		const std::string& gameRoot = Paths::GameRoot();
		auto fullDataPath = [&gameRoot](const std::string& rel) {
			return gameRoot.empty() ? ("Data\\" + rel) : (gameRoot + "\\Data\\" + rel);
		};
		for (const std::string& c : candidates) {
			const std::string f = "Data\\" + c;
			if (!st.hasLoose && RmaosDraw::Exists(fullDataPath(c))) {
				st.hasLoose = true;
				st.activeFile = f;
				break;
			}
		}
		for (const std::string& c : candidates) {
			const std::string f = "Data\\" + c;
			if (AssetBank::HasBsaSidecar(c)) {
				st.hasBsa = true;
				if (st.activeFile.empty()) st.activeFile = f;
				break;
			}
		}
		st.canonicalSaveFile = !st.activeFile.empty() ? st.activeFile : (!defaultRel.empty() ? ("Data\\" + defaultRel) : std::string());
		auto bkIt = RmaosDraw::EditorPreviews.find(normPath);
		if (bkIt != RmaosDraw::EditorPreviews.end()) {
			st.liveTex = bkIt->second.Tex;
			st.isAssetBankStub = (bkIt->second.SharedImg != nullptr);
			st.assetWidth = bkIt->second.AssetWidth;
			st.assetHeight = bkIt->second.AssetHeight;
			return st;
		}
		if (const RmaosDraw::Map* map = RmaosDraw::Find(normPath, false)) {
			st.liveTex = map->Texture;
			st.isAssetBankStub = (map->SharedImg != nullptr);
			st.assetWidth = map->AssetWidth;
			st.assetHeight = map->AssetHeight;
		}
		return st;
	}

	bool SetLiveRmaosPreview(const std::string& normPath, IDirect3DTexture9* previewTex) {
		return RmaosDraw::SetLivePreview(normPath, previewTex);
	}

	void ClearLiveRmaosPreview(const std::string& normPath) {
		RmaosDraw::ClearLivePreview(normPath);
	}

	void ClearAllLiveRmaosPreviews() {
		RmaosDraw::ClearAllLivePreviews();
	}

	bool CommitSavedRmaos(const std::string& normPath, const std::string& fullFilePath, const std::vector<char>& ddsBytes) {
		return RmaosDraw::CommitSavedLooseMap(normPath, fullFilePath, ddsBytes);
	}

	std::string MaterialsFilePath() {
		const std::string readPath = Paths::ReadPath(Paths::ModuleDir(), Paths::File::Materials);
		const DWORD attrs = GetFileAttributesA(readPath.c_str());
		if (attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY))
			return readPath;
		return Paths::WritePath(Paths::ModuleDir(), Paths::File::Materials);
	}

	std::string UserMaterialsFilePath() {
		return Paths::WritePath(Paths::ModuleDir(), Paths::File::MaterialsUser);
	}

	std::string OverridesDirPath() {
		return Paths::OverridesDir();
	}

	std::vector<LoadedOverrideFile> ListLoadedOverrideFiles() {
		if (!MaterialRulesDraw::Loaded) MaterialRulesDraw::Load();
		return MaterialRulesDraw::LoadedOverrides;
	}

	bool IsRmaosCompiled() {
		RmaosDraw::EnsureChecked();
		return RmaosDraw::Compiled;
	}
}

using SetShadersMethod = void(__thiscall*)(BSShader*, UInt32);
SetShadersMethod SetShaders = reinterpret_cast<SetShadersMethod>(Hooks::SetShaders);
namespace ScopeSunShadows { static void ForDraw(const PointShadowForward::RenderPassView* pass); }

// UNOFFICIAL 2026-10-13: blood on the first-person weapon and gloves (Shaders/Includes/HandBlood.hlsl; the idea and its wiring
// are mrfury97's HUD raindrops in the Physically-Based-Reloaded testbed). Fresh blood splats appearing near the camera (an NPC
// hit up close) add blood, more the nearer; it dries over DryTime and fades over FadeTime, and goes underwater. The object
// shaders draw it only when compiled in ([Shaders.HandBlood.Status] Enabled at startup, ShaderRecord.cpp HAND_BLOOD) and only
// for draws whose c218.x is above 0: set here for every first-person pass, cleared for the first other one.
namespace HandBlood {
	static bool Checked = false, Compiled = false, Set = false;
	static float Amount = 0.0f, Wet = 0.0f, Seed = 0.0f, Spray = 0.0f;
	static float SinceHit = 1e6f;	// seconds since blood was last added (the drops run for a few seconds after)
	static float Draw[8] = {};
	static ULONGLONG LastTick = 0;
	static int Logged = 0;
	static float LastTint[3] = { 0.0f, 0.0f, 0.0f };
	static bool HaveTint = false;
	static std::unordered_map<void*, bool> BloodTextureSets;

	struct RawDecal { float Origin[3]; bool Local; void* TextureSet; void* Decal; float Tint[3]; };
	struct DecalListNode { void* Item; DecalListNode* Next; };

	static int ReadDecals(UInt32 list, RawDecal* out, int n, int max) {
		__try {
			DecalListNode* node = (DecalListNode*)list;
			for (int guard = 0; node && guard < 16384 && n < max; node = node->Next, guard++) {
				UInt8* e = (UInt8*)node->Item;
				if (!e || *(UInt32*)e != 0x1069DDCu) continue;	// BSTempEffectSimpleDecal vtbl
				if (!*(bool*)(e + 0x2D)) continue;
				RawDecal& s = out[n];
				memcpy(s.Origin, e + 0x34, 12);
				s.Local = *(bool*)(e + 0x140);
				s.TextureSet = *(void**)(e + 0x30);
				s.Decal = e;
				memcpy(s.Tint, e + 0x134, 12);
				n++;
			}
		}
		__except (EXCEPTION_EXECUTE_HANDLER) {}
		return n;
	}

	static void ReadTexturePath(void* textureSet, char* out, int size) {
		out[0] = 0;
		__try {
			const char* path = *(const char**)((UInt8*)textureSet + 0x3C);
			if (!path) return;
			int i = 0;
			for (; i < size - 1 && path[i]; i++) out[i] = (char)tolower((unsigned char)path[i]);
			out[i] = 0;
		}
		__except (EXCEPTION_EXECUTE_HANDLER) { out[0] = 0; }
	}

	static UInt32 HashOrigin(const float v[3]) {
		UInt32 h = 2166136261u;
		for (int i = 0; i < 3; i++) { UInt32 bits; memcpy(&bits, &v[i], 4); h = (h ^ bits) * 16777619u; }
		return h;
	}

	// Game blood splats that appeared since the last call within `reach` of `eye` (reach+ = none).
	static float NewBloodNear(const D3DXVECTOR3& eye, float reach) {
		static RawDecal raw[1024];
		static std::unordered_map<void*, UInt32> seen;
		static ULONGLONG lastCall = 0;
		const ULONGLONG now = GetTickCount64();
		const bool fresh = lastCall == 0 || now - lastCall > 1000;
		lastCall = now;
		const int fromTemp = ReadDecals(0x11E0E80u + 0x58u, raw, 0, 1024);
		const int total = ReadDecals(0x11D6A30u, raw, fromTemp, 1024);
		float nearest = reach;
		std::unordered_map<void*, UInt32> next;
		next.reserve(total);
		for (int i = 0; i < total; i++) {
			const RawDecal& s = raw[i];
			const UInt32 key = HashOrigin(s.Origin);
			next[s.Decal] = key;
			auto old = seen.find(s.Decal);
			if (fresh || (old != seen.end() && old->second == key) || !s.TextureSet || s.Local) continue;
			auto found = BloodTextureSets.find(s.TextureSet);
			if (found == BloodTextureSets.end()) {
				char path[260];
				ReadTexturePath(s.TextureSet, path, sizeof(path));
				found = BloodTextureSets.emplace(s.TextureSet, strstr(path, "blood") != nullptr).first;
			}
			if (!found->second) continue;
			if (s.Tint[0] + s.Tint[1] + s.Tint[2] > 0.0f) { for (int c = 0; c < 3; c++) LastTint[c] = s.Tint[c]; HaveTint = true; }
			const float dx = s.Origin[0] - eye.x, dy = s.Origin[1] - eye.y, dz = s.Origin[2] - eye.z;
			const float distance = sqrtf(dx * dx + dy * dy + dz * dz);
			if (distance < nearest) nearest = distance;
		}
		seen.swap(next);
		return nearest;
	}

	// Once a frame, before the scene.
	static void Update() {
		if (!Checked) {
			Checked = true;
			Compiled = TheSettingManager->GetSettingI("Shaders.HandBlood.Status", "Enabled") != 0;
			Logger::Log("UNOFFICIAL HandBlood: %s", Compiled ? "on (blood on the first-person weapon and gloves)" : "off (not compiled into the shaders)");
		}
		if (!Compiled) return;
		const char* section = "Shaders.HandBlood.Main";
		const ULONGLONG now = GetTickCount64();
		const float dt = LastTick ? std::clamp((now - LastTick) / 1000.0f, 0.0f, 0.25f) : 0.0f;
		LastTick = now;
		const float reach = std::clamp(TheSettingManager->GetSettingF(section, "Reach"), 10.0f, 1000.0f);
		const D3DXVECTOR3 eye(TheRenderManager->CameraPosition.x, TheRenderManager->CameraPosition.y, TheRenderManager->CameraPosition.z);
		const float nearest = NewBloodNear(eye, reach);
		if (nearest < reach) {
			if (Amount < 0.02f) { Seed = (float)(rand() % 997); Spray = (rand() % 6283) / 1000.0f; }	// clean: a new spatter
			const float closeness = 1.0f - nearest / reach;
			Amount = std::clamp(Amount + std::clamp(TheSettingManager->GetSettingF(section, "PerHit"), 0.0f, 1.0f) * (0.35f + 0.65f * closeness), 0.0f, 1.0f);
			Wet = 1.0f;
			SinceHit = 0.0f;
			if (Logged < 20) { Logged++; Logger::Log("UNOFFICIAL HandBlood: fresh blood %.0f units away: amount %.2f", nearest, Amount); }
		}
		const float dryTime = std::clamp(TheSettingManager->GetSettingF(section, "DryTime"), 1.0f, 3600.0f);
		const float fadeTime = std::clamp(TheSettingManager->GetSettingF(section, "FadeTime"), 0.0f, 36000.0f);
		Wet = std::clamp(Wet - dt / dryTime, 0.0f, 1.0f);
		if (fadeTime > 0.0f) Amount *= expf(-dt / fadeTime);
		if (TheShaderManager->GameState.isUnderwater) Amount = 0.0f;	// washed off
		if (Amount < 0.003f) Amount = 0.0f;
		if (TheSettingManager->GetSettingI(section, "DebugView")) { Amount = 1.0f; Wet = 1.0f; }
		// The colour: the game's own blood decals' (their colour times the splatter texture's grey shade 0.12),
		// falling back to ColorR/G/B until one has been seen.
		constexpr float kMatchShade = 0.12f;
		if (HaveTint) for (int c = 0; c < 3; c++) Draw[4 + c] = std::clamp(LastTint[c] * kMatchShade, 0.0f, 1.0f);
		else {
			Draw[4] = TheSettingManager->GetSettingF(section, "ColorR");
			Draw[5] = TheSettingManager->GetSettingF(section, "ColorG");
			Draw[6] = TheSettingManager->GetSettingF(section, "ColorB");
		}
		// Darker than the decals' own colour by Brightness (the blood is thick on the gun); the drops run over RunTime seconds
		// after each hit, as far as Run says.
		const float brightness = std::clamp(TheSettingManager->GetSettingF(section, "Brightness"), 0.05f, 2.0f);
		for (int c = 4; c < 7; c++) Draw[c] = std::clamp(Draw[c] * brightness, 0.0f, 1.0f);
		SinceHit = std::clamp(SinceHit + dt, 0.0f, 1e6f);
		const float runTime = std::clamp(TheSettingManager->GetSettingF(section, "RunTime"), 0.1f, 60.0f);
		Draw[7] = std::clamp(TheSettingManager->GetSettingF(section, "Run"), 0.0f, 2.0f) * (1.0f - expf(-SinceHit / runTime));
		if (TheSettingManager->GetSettingI(section, "DebugView")) Draw[7] = std::clamp(TheSettingManager->GetSettingF(section, "Run"), 0.0f, 2.0f);
		Draw[0] = Amount;
		Draw[1] = Wet;
		Draw[2] = std::clamp(TheSettingManager->GetSettingF(section, "CellSize"), 0.2f, 20.0f);
		Draw[3] = Seed;
	}

	// Every geometry pass, after its shaders are bound.
	static void SetForDraw() {
		if (!Compiled) return;
		if (Draw[0] > 0.0f && ShaderSplit::CurrentContext == ShaderSplit::FirstPerson) {
			TheRenderManager->device->SetPixelShaderConstantF(218, Draw, 2);
			Set = true;
		}
		else if (Set) {
			const float off[8] = {};
			TheRenderManager->device->SetPixelShaderConstantF(218, off, 2);
			Set = false;
		}
	}
}

// UNOFFICIAL 2026-10-17 GrassFirst ([Shaders.Grass.Main] DrawFirst, live, ON by default since grassfirst3): the grass drawn BEFORE
// the land, so the land's pixel shader (parallax, 4-7 layers: the heaviest pass of an outdoor frame) is skipped by the depth test
// under the grass.
// Measured first in the frame replay (bench\deep-roadmap\evidence\grassfirst-LOG.md): noon, moving the grass before the land
// cut the land 4.03 -> 3.04 ms. Engine facts (WallSoGB's map of FalloutNV.exe + the Ghidra dump; credit WallSoGB):
//  - BSShaderAccumulator::FinishAccumulating_Standard_PreResolveDepth 0x00B65AE0 draws the main opaque list with
//    RenderBatches(1, 0x25B) at 0x00B65BED (objects and land, by pass ID) and the HDR grass later with RenderBatches(0x25C, 0x287)
//    at 0x00B65C2B.
//  - RenderBatches 0x00B63770 -> BSBatchRenderer::PrepareNextRenderPass_SetNextPass 0x00B99900 walks each renderer's sorted list
//    of pass IDs (BSSimpleList<UInt16> at renderer +0x2C; renderers at accumulator +0x174, count +0x18C) to the first ID in range
//    but then removes the list's HEAD: it assumes the ranges come in ascending order. A plain early grass call (the 'DrawFirst'
//    test of the morning, run 20261017-071126) therefore threw away one land/object ID per grass pass, and those never came back
//    (BSBatchRenderer::RegisterPass 0x00B99C90 re-inserts an ID only while its group is empty) = land and buildings gone.
//    Here the ID values inside the list are rewritten so the grass IDs come first (no node is added or freed), the grass range
//    is drawn, and the values are sorted back into ascending order; any grass ID not drawn goes back to its place and the game's
//    own later call draws it.
//  - Grass blends (no transparency multisampling, the INI default) and every pixel past its alpha test (ref 10/255) writes depth.
//    Drawn first, the tufts in the distance fade blended over the empty background and hid the land behind them: halos along
//    the far edge of each field (replay 'move'). So the grass is drawn in two parts, each tuft exactly once: NVR's grass vertex
//    shaders keep, by c19.w (GrassShaders::DrawPart), only the tufts before the fade start (fully opaque) in the early part and
//    only the fading tufts in the late part, at the game's place after the land. The late part re-issues the same RenderPass
//    objects through the engine's own BSBatchRenderer::RenderPassImmediately 0x00B994F0 (cdecl, recorded during the early call)
//    with the cull / alpha-test state of their bucket. A grass pass whose vertex shader is the game's (it cannot split) is not
//    drawn early at all: it is drawn whole at the late place, as before.
//  - Only in the world scene (not the water reflection or water depth: accumulator +0x164 / +0x165, mode +0x19C = 0), and not with
//    terrain blending on (its depth copy at the first land draw would then contain the grass).
//  - Picture check (grassfirst3, bench\deep-roadmap\evidence\grassfirst3-LOG.md): the 'far power line' and blade-edge 'speckle'
//    left after the c19 and sampler restores were the TEST, not this code: two shots next to each other in a shot list differ at
//    alpha-tested edges (the far wire 12-20/255, grass blades ~0.1% of the frame) whatever the settings (two states alternating
//    with the shot's place), and the old lists put every on shot next to its off shot. With on and off two places apart (list
//    grassfirst-p) on/off = off/off: wire max 4-8 vs 4-8, speckle +0.001 pt (d30 noon x2, night, dusk), frame -1.07 ms at d30.
static bool ShouldSkipWaterDepthPass(const void* pass);

namespace GrassFirst {
	static const UInt32 kMainListCallSite = 0x00B65BED, kGrassCallSite = 0x00B65C2B, kRenderBatches = 0x00B63770;
	static const UInt32 kRenderPassImmediately = 0x00B994F0, kEndPass = 0x00B988E0;
	static const UInt16 kGrassFirstId = 0x25C, kGrassLastId = 0x287;	// GRASS_DIRONLY 0x25C-0x26F, GRASS_1POINT 0x270-0x283, GRASS_SHADOW 0x284-0x287
	static const UInt16 kSplitLastId = 0x283;	// GRASS_SHADOW passes are never drawn early

	struct PassIdNode { UInt16 id; UInt16 pad; PassIdNode* next; };	// BSSimpleList<unsigned short>
	struct Record { void* pass; UInt32 passId, a3, a4, a5, cull, alphaTest; bool drawnEarly; };

	static bool Installed = false;
	static bool Recording = false;
	static void* ActiveAccumulator = nullptr;	// set by the early part, consumed by the late part of the same accumulator call
	static std::vector<Record> Records;
	// UNOFFICIAL 2026-11-16 grass-cull (docs/next/GRASS-CULL.md): the passes whose cards GPU grass caught and skipped this call (KeepCards off),
	// with the part they were drawn for (0 every tuft, 1 the near ones). If no strands could be drawn for them (GpuGrass::StrandsFailed) their
	// cards are drawn after all (DrawCaughtCards): a piece never ends up with neither.
	struct Caught { void* pass; UInt32 passId, a3, a4, a5, cull, alphaTest; int part; };
	static std::vector<Caught> GpuCaught;
	static unsigned StatCardsBack = 0;
	static bool GameVertexShader[kGrassLastId - kGrassFirstId + 1] = {};	// learned: this grass pass binds the game's VS (no split)
	// UNOFFICIAL 2026-10-28 (tester: "i think grass shadows go away after fast traveling"): frames in a row a learned pass bound NVR's VS
	// again in the late part; at UnlearnFrames it is split (and so drawn early, with its sun shadows) again. See GrassListHook.
	static unsigned short NvrAgainFrames[kGrassLastId - kGrassFirstId + 1] = {};
	static unsigned NvrAgainLastFrame[kGrassLastId - kGrassFirstId + 1] = {};
	static const unsigned short UnlearnFrames = 30;
	static unsigned StatLearned = 0, StatUnlearned = 0;	// whole session (the first few are logged)
	static unsigned Frames = 0, StatEarly = 0, StatLate = 0, StatWhole = 0, StatUnsplit = 0;
	static unsigned RecordedFrame = ~0u;	// TheFrameRateManager->FrameNumber when Records was filled
	// UNOFFICIAL 2026-10-28 grass shadows with terrain blending on (ShadowOnlyEarly): the early call records the grass passes without
	// drawing them; GrassShadows draws them into the near sun cascade, and the late part draws them whole at the game's place.
	static bool ShadowOnly = false;
	static bool ShadowOnlyRecords = false;	// UNOFFICIAL 2026-11-04: Records came from ShadowOnlyEarly (terrain blending): GPU grass takes them in the late replay
	static unsigned ShadowOnlyFrames = 0;
	// UNOFFICIAL 2026-10-28 (tester: "i think grass shadows go away after fast traveling"; his log: after a trip every grass pass
	// went "whole after the land", none early, for the rest of the session, and grass shadows with them, since only the passes drawn
	// early go into the sun's shadow maps). A pass was learned as the game's VS from GrassShaders::LastBindNVR after its draw, which is
	// the LAST grass bind seen anywhere: a pass that bound nothing (skipped, or met mid-load) took a stale value, e.g. from last frame's
	// lamp-lit grass (GRASS23x004-007, the game's own VS), and what was learned stayed for the session. Now a pass is learned only
	// from a grass bind of this early run (EarlySerial), and everything learned is forgotten whenever the world was not drawn for a
	// while (a loading screen: fast travel, doors; a menu) or NVR's shaders were switched (RenderEffects, the grass set).
	static unsigned EarlySerial = 0;		// GrassShaders::BindSerial as this frame's early run began
	static unsigned LastEarlyFrame = 0;		// TheFrameRateManager->FrameNumber of the last early run
	static bool LastShadersOn = true;
	static unsigned StatUnknown = 0, LearnLogs = 0, ForgetLogs = 0;
	static void ForgetIfStale(GrassShaders* grass) {
		const unsigned frame = TheFrameRateManager->FrameNumber;
		const bool shadersOn = TheSettingManager->SettingsMain.Main.RenderEffects && grass->Enabled;
		const bool gap = LastEarlyFrame && frame - LastEarlyFrame > 30;	// half a second or more without the world's early grass
		if (gap || shadersOn != LastShadersOn) {
			unsigned learned = 0;
			for (bool& g : GameVertexShader) { if (g) learned++; g = false; }
			if (learned && ForgetLogs < 20) {
				ForgetLogs++;
				Logger::Log("UNOFFICIAL GrassFirst: %u grass passes learned as the game's VS are tried again (%s)", learned,
					gap ? "the world was not drawn for a while: a loading screen or a menu" : "Vegas Shaders' own shaders were switched");
			}
		}
		LastEarlyFrame = frame;
		LastShadersOn = shadersOn;
	}

	static void(__cdecl* RenderPassImmediately)(void*, UInt32, UInt32, UInt32, UInt32) = (void(__cdecl*)(void*, UInt32, UInt32, UInt32, UInt32))kRenderPassImmediately;

	static inline bool IsGrass(UInt32 id) { return id >= kGrassFirstId && id <= kGrassLastId; }

	// UNOFFICIAL 2026-11-12 PTGrassOwnPixel (core/CapturedNormals.h GrassPass): round one world grass pass's draw (not the game's grass shadow
	// passes, 0x284-0x287): its draws that write no record go once more into the path tracer's mask of the game's own pixels. One flag
	// test otherwise.
	struct OwnPixelScope {
		bool on;
		explicit OwnPixelScope(UInt32 passId) : on(CapturedNormals::GrassOwnOk && IsGrass(passId) && passId <= 0x283 && ShaderSplit::CurrentContext == ShaderSplit::World) {
			if (on) { CapturedNormals::GrassPassFrame = TheFrameRateManager->FrameNumber; CapturedNormals::GrassPass = true; }
		}
		~OwnPixelScope() { if (on) CapturedNormals::GrassPass = false; }
	};

	// UNOFFICIAL 2026-10-30 RT grass ([Main.Main.RayTracing] Grass; RtCore::NoteGrass): a world grass pass just drawn: TallGrassShader's
	// instance table still holds its tufts, ScaleMask (c2), the card texture (stage 0) and the alpha reference are its own. Nothing is
	// read unless the RT core runs with Grass on. The game's grass shadow passes (GRASS_SHADOW) are left out.
	static void NoteRtGrass(void* pass, UInt32 passId) {
		if (passId > kSplitLastId || ShaderSplit::CurrentContext != ShaderSplit::World || !RtCore::GrassWanted()) return;
		NiGeometry* geometry = pass ? *(NiGeometry**)pass : nullptr;
		if (!geometry || !geometry->geomData) return;
		const NiPoint4* instData = nullptr;
		UInt32 instCount = 0u;
		if (!TryReadTallGrassGroup(geometry, instData, instCount)) {
			TallGrassShader* shader = TallGrassShader::GetShader();
			if (!shader || !shader->pInstanceData || !shader->ucInstanceCount) return;
			instData = shader->pInstanceData;
			instCount = (UInt32)shader->ucInstanceCount;
		}
		if (!instData || instCount == 0u) return;
		float scale[4] = {};
		if (FAILED(TheRenderManager->device->GetVertexShaderConstantF(2, scale, 1))) return;
		NiDX9RenderState* state = TheRenderManager->renderState;
		const UINT vpm = NewGrass::GetModel(geometry).VertsPerModel;
		UINT rtTufts = (std::min)((UINT)instCount, (UINT)NewGrass::kTufts);
		if (vpm > 0u) {
			const UINT byVerts = (UINT)geometry->geomData->m_usVertices / vpm;
			if (byVerts == 0u) return;
			if (rtTufts > byVerts) rtTufts = byVerts;
		}
		RtCore::NoteGrass(geometry, state->GetTexture(0), (const float*)instData, rtTufts,
			vpm, scale, state->GetRenderState(D3DRS_ALPHAREF));
	}

	static void NoteGpuGrass(void* pass, UInt32 passId) {
		if (!GpuDrivenWorld::AllowGrassCache || ShaderSplit::CurrentContext != ShaderSplit::World || !GrassShaders::LastBindNVR) return;
		NiGeometry* g = pass ? *(NiGeometry**)pass : nullptr;
		if (!g || !GpuDrivenWorld::WantCacheGrass(g)) return;
		NiShadeProperty* shade = (NiShadeProperty*)g->GetProperty(NiProperty::kType_Shade);
		if (!shade || shade->m_eShaderType != NiShadeProperty::kProp_TallGrass) return;
		const NiSourceTexture* diffuse = *(const NiSourceTexture* const*)((const UInt8*)shade + 0x84);
		IDirect3DTexture9* normalMap = GrassShaders::FindNormalMap(diffuse);
		GpuDrivenWorld::NotifyGrassSetup(TheRenderManager->device, g, diffuse, normalMap, GrassShaders::IsStaticGeometry(g));
	}

	// Each renderer's pass-ID list, or false if anything is not as expected (then nothing is touched).
	static bool Lists(void* accumulator, PassIdNode** lists, unsigned& count) {
		const UInt8* a = (const UInt8*)accumulator;
		count = *(const UInt32*)(a + 0x18C);
		if (count > 2) return false;	// the inline array at +0x174 holds 2
		for (unsigned i = 0; i < count; i++) {
			UInt8* renderer = *(UInt8* const*)(a + 0x174 + 4 * i);
			lists[i] = renderer ? (PassIdNode*)(renderer + 0x2C) : nullptr;
		}
		return true;
	}

	// fixes-b #29: true if any renderer's pass-ID list holds a grass ID (a grass pass is queued in this accumulator).
	static bool AnyGrass(PassIdNode* const* lists, unsigned count) {
		for (unsigned i = 0; i < count; i++)
			for (const PassIdNode* p = lists[i]; p; p = p->next)
				if (IsGrass(p->id)) return true;
		return false;
	}

	// Rewrites the values of one list in place: grass IDs first (keeping their order), or everything ascending again.
	static bool Rewrite(PassIdNode* head, bool grassFirst) {
		if (!head || (!head->next && !head->id)) return true;	// empty
		UInt16 values[1024];
		unsigned n = 0;
		for (PassIdNode* p = head; p; p = p->next) {
			if (n == 1024) return false;	// cannot happen (IDs are unique, < 0x300); then leave the list alone
			values[n++] = p->id;
		}
		if (grassFirst) std::stable_partition(values, values + n, [](UInt16 id) { return IsGrass(id); });
		else std::sort(values, values + n);
		unsigned i = 0;
		for (PassIdNode* p = head; p; p = p->next) p->id = values[i++];
		return true;
	}

	// The device state the draws after the early part must see as before it (round 2, 2026-10-17 evening): in game a far power
	// line drawn in the main list changed at its edges (up to 25/255) with DrawFirst on; the shader constants alone did not
	// explain it. Everything the grass passes set is put back: float constants (device), render states, sampler states, texture
	// stage states and textures (through the game's state cache, so its idea of the device stays right). Streams, shaders and
	// declarations are set by every pass itself. [Shaders.Grass.Main] DrawFirstRestore picks the parts (diagnostic bit mask:
	// 1 constants, 2 render states, 4 sampler states, 8 texture stage states, 16 textures; default 5). The single-shot mask tests
	// of 21:00-21:14 flipped between 4 and 15/255 at the power line for the same mask; most of that was the shot-parity effect of
	// the test (see above), but the cache-only restores did leave a real wobble (ON shots differing among themselves by 7-10/255 in
	// runs 20261017-203716 / -211133). With samplers also written to the device (mask 5) every same-parity pair is at the floor.
	static const unsigned char kRenderStates[] = { 7, 8, 9, 14, 15, 16, 19, 20, 22, 23, 24, 25, 26, 27, 28, 29, 34, 35, 36, 37, 38, 48,
		52, 53, 54, 55, 56, 57, 58, 59, 60, 128, 129, 130, 131, 132, 133, 134, 135, 136, 137, 139, 140, 141, 142, 143, 145, 146, 147, 148,
		151, 152, 154, 155, 156, 157, 158, 159, 160, 161, 162, 163, 165, 166, 167, 168, 170, 171, 172, 173, 174, 175, 176, 178, 179, 180,
		181, 182, 183, 184, 185, 186, 187, 188, 189, 190, 191, 192, 193, 194, 195, 198, 199, 200, 201, 202, 203, 204, 205, 206, 207,
		208, 209 };	// the render states D3D9 defines (d3d9types.h), as the frame recorder's list
	static const unsigned char kStageStates[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 22, 23, 24, 26, 27, 28, 32 };
	struct Snapshot {
		bool constants = false;
		bool clothNonZero = false, clothGrass = false;
		float vs[256][4], ps[224][4];
		DWORD rs[sizeof(kRenderStates)];
		DWORD ss[16][14];
		DWORD tss[8][sizeof(kStageStates)];
		IDirect3DBaseTexture9* tex[16];
	};
	static Snapshot Saved;
	static unsigned RestoreMask = 5;
	static unsigned StatRestored = 0;

	static void Save() {
		IDirect3DDevice9* device = TheRenderManager->device;
		NiDX9RenderState* state = TheRenderManager->renderState;
		Saved.constants = (RestoreMask & 1) && SUCCEEDED(device->GetVertexShaderConstantF(0, &Saved.vs[0][0], 256)) &&
			SUCCEEDED(device->GetPixelShaderConstantF(0, &Saved.ps[0][0], 224));
		Saved.clothNonZero = ClothWind::NonZeroSent;
		Saved.clothGrass = ClothWind::GrassInC248;
		if (RestoreMask & 2) for (unsigned i = 0; i < sizeof(kRenderStates); i++) Saved.rs[i] = state->GetRenderState((D3DRENDERSTATETYPE)kRenderStates[i]);
		static constexpr DWORD kSavedSamplerStates[] = {
			D3DSAMP_ADDRESSU, D3DSAMP_ADDRESSV, D3DSAMP_ADDRESSW,
			D3DSAMP_MAGFILTER, D3DSAMP_MINFILTER, D3DSAMP_MIPFILTER,
			D3DSAMP_MAXANISOTROPY, D3DSAMP_SRGBTEXTURE
		};
		static constexpr DWORD kSavedSamplerStages = 8u;
		if (RestoreMask & 4) for (DWORD s = 0; s < kSavedSamplerStages; s++) for (unsigned ti = 0; ti < _countof(kSavedSamplerStates); ti++) {
			DWORD v = 0;
			device->GetSamplerState(s, (D3DSAMPLERSTATETYPE)kSavedSamplerStates[ti], &v);	// the device: some sampler states bypass the cache (SetSamplerStateHook)
			Saved.ss[s][kSavedSamplerStates[ti]] = v;
		}
		if (RestoreMask & 8) for (UInt32 s = 0; s < 8; s++) for (unsigned i = 0; i < sizeof(kStageStates); i++)
			Saved.tss[s][i] = state->GetTextureStageState(s, (D3DTEXTURESTAGESTATETYPE)kStageStates[i]);
		if (RestoreMask & 16) for (UInt32 s = 0; s < 16; s++) Saved.tex[s] = state->GetTexture(s);
	}

	static void Restore() {
		IDirect3DDevice9* device = TheRenderManager->device;
		NiDX9RenderState* state = TheRenderManager->renderState;
		if (Saved.constants) {
			device->SetVertexShaderConstantF(0, &Saved.vs[0][0], 256);
			ClothWind::OnVSConstantsRestored(Saved.vs[248], Saved.clothNonZero, Saved.clothGrass);
			device->SetPixelShaderConstantF(0, &Saved.ps[0][0], 224);
		}
		if (RestoreMask & 2) for (unsigned i = 0; i < sizeof(kRenderStates); i++) {
			const D3DRENDERSTATETYPE rs = (D3DRENDERSTATETYPE)kRenderStates[i];
			if (state->GetRenderState(rs) != Saved.rs[i]) { state->SetRenderState(rs, Saved.rs[i], RenderStateArgs); StatRestored++; }
		}
		static constexpr DWORD kSavedSamplerStates[] = {
			D3DSAMP_ADDRESSU, D3DSAMP_ADDRESSV, D3DSAMP_ADDRESSW,
			D3DSAMP_MAGFILTER, D3DSAMP_MINFILTER, D3DSAMP_MIPFILTER,
			D3DSAMP_MAXANISOTROPY, D3DSAMP_SRGBTEXTURE
		};
		static constexpr DWORD kSavedSamplerStages = 8u;
		if (RestoreMask & 4) for (DWORD s = 0; s < kSavedSamplerStages; s++) for (unsigned ti = 0; ti < _countof(kSavedSamplerStates); ti++) {
			const DWORD t = kSavedSamplerStates[ti];
			DWORD v = 0;
			device->GetSamplerState(s, (D3DSAMPLERSTATETYPE)t, &v);
			if (v != Saved.ss[s][t]) {
				// Through the game's cache (so it knows) AND straight to the device: some sampler states reach the device past the
				// cache (SetSamplerStateHook), so the cache can already hold the old value and skip the write. Seen in game 21:11:
				// sampler 0's filter left by the grass (linear, not anisotropic) reached the far power line's alpha-tested draws
				// (replay: MINFILTER LINEAR or MAXANISOTROPY 1 on actions 755-818 of the noon capture = the same 14/255 edge change).
				state->SetSamplerState(s, (D3DSAMPLERSTATETYPE)t, Saved.ss[s][t], 0);
				device->SetSamplerState(s, (D3DSAMPLERSTATETYPE)t, Saved.ss[s][t]);
				StatRestored++;
			}
		}
		if (RestoreMask & 8) for (UInt32 s = 0; s < 8; s++) for (unsigned i = 0; i < sizeof(kStageStates); i++) {
			const D3DTEXTURESTAGESTATETYPE t = (D3DTEXTURESTAGESTATETYPE)kStageStates[i];
			if (state->GetTextureStageState(s, t) != Saved.tss[s][i]) { state->SetTextureStageState(s, t, Saved.tss[s][i], 0); StatRestored++; }
		}
		if (RestoreMask & 16) for (UInt32 s = 0; s < 16; s++)
			if (state->GetTexture(s) != Saved.tex[s]) { state->SetTexture(s, Saved.tex[s]); StatRestored++; }
	}

	// Round 2: whole grass draws that are all before the fade start or all in it need only one part. From the draw's world bound
	// (centre C, radius r; NiAVObject world bound of the pass's geometry) and the camera: the VS fade distance of a tuft is
	// length(clip.x, clip.y, clip.w) (REVERSED_DEPTH), which is at least its view depth w >= dot(C - cam, forward) - r, and at most
	// K x its distance <= K (|C - cam| + r), K = max(1, 1 / tan(smaller FOV / 2)). The fade start (AlphaParam.z, c5) is read from
	// the device after an early grass draw. A margin of 64 units and 3% keeps it on the safe side; misjudged 'all fading' only
	// draws that draw whole after the land (the game's own way); 'all near' is the side that must be right.
	enum { kMixed = 0, kAllNear = 1, kAllFading = 2 };
	static bool CullDraws = true;
	static float FadeStart = 0.0f, FadeSeenMin = 0.0f, FadeSeenMax = 0.0f;
	static unsigned StatAllNear = 0, StatAllFading = 0;
	static int Classify(void* pass) {
		if (!CullDraws || FadeStart <= 0.0f) return kMixed;
		NiAVObject* geometry = *(NiAVObject**)pass;
		if (!geometry) return kMixed;
		const NiBound* bound = geometry->GetWorldBound();
		if (!bound || bound == NiBound::GetGlobalWorldBound() || !(bound->Radius > 0.0f)) return kMixed;
		const D3DXVECTOR4& cam = TheRenderManager->CameraPosition;
		const D3DXVECTOR4& fwd = TheRenderManager->CameraForward;
		const float dx = bound->Center.x - cam.x, dy = bound->Center.y - cam.y, dz = bound->Center.z - cam.z;
		const float r = bound->Radius + 64.0f;
		const float depth = dx * fwd.x + dy * fwd.y + dz * fwd.z;
		if (depth - r > FadeStart * 1.03f) return kAllFading;
		// UNOFFICIAL 2026-10-18: the VS fade metric length(clip.x, clip.y, clip.w) is <= max(1, P11, P22) x distance with P11 = 2 / (R - L),
		// P22 = 2 / (T - B) of the camera frustum. FOVData assumed a vertical FOV, but the engine's FOV is the width of a 4:3 picture:
		// at FOV 90 / 16:9 that gave K = 1.03 where the top/bottom edge needs 1.13 (fading tufts drawn whole before the land = halos).
		NiCamera* camera = WorldSceneGraph ? WorldSceneGraph->camera : nullptr;
		if (!camera || camera->Frustum.Ortho) return kMixed;
		const float fw = camera->Frustum.Right - camera->Frustum.Left, fh = camera->Frustum.Top - camera->Frustum.Bottom;
		if (!(fw > 1e-4f && fh > 1e-4f)) return kMixed;
		const float k = (std::max)(1.0f, (std::max)(2.0f / fw, 2.0f / fh)) * 1.03f;
		if (k * (sqrtf(dx * dx + dy * dy + dz * dz) + r) <= FadeStart) return kAllNear;
		return kMixed;
	}

	// UNOFFICIAL 2026-10-18 NewGrass: how far the nearest point of a draw's world bound is from the camera (0 if unknown).
	static float NearestDistance(void* pass) {
		NiAVObject* geometry = *(NiAVObject**)pass;
		if (!geometry) return 0.0f;
		const NiBound* bound = geometry->GetWorldBound();
		if (!bound || bound == NiBound::GetGlobalWorldBound() || !(bound->Radius > 0.0f)) return 0.0f;
		const D3DXVECTOR4& cam = TheRenderManager->CameraPosition;
		const float dx = bound->Center.x - cam.x, dy = bound->Center.y - cam.y, dz = bound->Center.z - cam.z;
		const float d = sqrtf(dx * dx + dy * dy + dz * dz) - bound->Radius;
		return d > 0.0f ? d : 0.0f;
	}

	// UNOFFICIAL 2026-11-16 grass-cull: the cards GPU grass skipped this call, drawn after all because no strands were drawn for them (the
	// device state the replay needs: each pass's cull and alpha test, and c19.w by the part; GpuGrass is unhooked by now, so they draw).
	static void DrawCaughtCards() {
		if (GpuCaught.empty()) return;
		NiDX9RenderState* state = TheRenderManager->renderState;
		const int before = GrassShaders::DrawPart;
		int part = -1;
		for (const Caught& c : GpuCaught) {
			if (c.part != part) { ((void(__cdecl*)())kEndPass)(); part = c.part; GrassShaders::DrawPart = part; }	// re-bind: c19.w
			state->SetRenderState(D3DRS_CULLMODE, c.cull, RenderStateArgs);
			state->SetRenderState(D3DRS_ALPHATESTENABLE, c.alphaTest, RenderStateArgs);
			RenderPassImmediately(c.pass, c.passId, c.a3, c.a4, c.a5);
			StatCardsBack++;
		}
		((void(__cdecl*)(char, int))0x00B98540)(0, 0);	// BSRenderState::SetAlphaToCoverageEnable(0, 0), as after a bucket
		((void(__cdecl*)())kEndPass)();
		GrassShaders::DrawPart = before;
		static unsigned told = 0;
		if (told < 10) { told++; Logger::Log("UNOFFICIAL GPU grass: no strands could be drawn this frame: the %u grass passes whose cards they replace were drawn as cards (%u so far)", (unsigned)GpuCaught.size(), StatCardsBack); }
	}

	static bool Allowed(void* accumulator) {
		GrassShaders* grass = TheShaderManager->Shaders.Grass;
		if (!Installed || !grass || !grass->Enabled || !grass->DrawFirst) return false;
		if (ShaderSplit::CurrentContext != ShaderSplit::World) return false;
		const UInt8* a = (const UInt8*)accumulator;
		if (*(const UInt32*)(a + 0x19C) != 0 || a[0x164] || a[0x165]) return false;
		TerrainShaders* terrain = TheShaderManager->Shaders.Terrain;
		if (terrain && terrain->BlendingSettings.Enabled) {
			static bool told = false;
			if (!told) { told = true; Logger::Log("UNOFFICIAL GrassFirst: off while terrain blending is on (its depth copy would contain the grass); the grass still casts its sun shadows (drawn into the shadow map only, before the land)"); }
			return false;
		}
		return true;
	}

	// UNOFFICIAL 2026-10-28 (user: a tester "not getting grass shadows", with terrain blending on): where GrassFirst stands aside for
	// terrain blending, the grass is still put into the near sun cascade before the land (ShadowOnlyEarly). Nothing reaches the
	// screen or its depth there, so the blend's depth copy at the first land draw is as it was.
	static bool ShadowOnlyAllowed(void* accumulator) {
		GrassShaders* grass = TheShaderManager->Shaders.Grass;
		if (!Installed || !grass || !grass->Enabled || !grass->DrawFirst || !GrassShadows::Enabled) return false;
		if (ShaderSplit::CurrentContext != ShaderSplit::World || !TheShaderManager->GameState.isExterior) return false;
		const UInt8* a = (const UInt8*)accumulator;
		if (*(const UInt32*)(a + 0x19C) != 0 || a[0x164] || a[0x165]) return false;
		TerrainShaders* terrain = TheShaderManager->Shaders.Terrain;
		return terrain && terrain->BlendingSettings.Enabled;
	}

	// UNOFFICIAL 2026-10-26 LampsDepthFirst (core/OnePassDepth.h): the main list's one many-lamp (OPT) passes first, depth only, then
	// shaded once per visible pixel; then the rest of the list as the game does it.
	static bool RewriteOptFirst(PassIdNode* head) {
		if (!head || (!head->next && !head->id)) return true;	// empty
		UInt16 values[1024];
		unsigned n = 0;
		for (PassIdNode* p = head; p; p = p->next) {
			if (n == 1024) return false;
			values[n++] = p->id;
		}
		std::stable_partition(values, values + n, [](UInt16 id) { return OnePassDepth::IsOpt(id); });
		unsigned i = 0;
		for (PassIdNode* p = head; p; p = p->next) p->id = values[i++];
		return true;
	}

	// UNOFFICIAL 2026-11-17 grass-cull diagnostic ([Shaders.Grass.GPUGrass] Log 2, test only): the grass pass groups of an accumulator's
	// renderers (layout as OptQueued below): how many grass IDs are in the pass-ID lists, how many grass groups hold passes, and how many hold
	// passes while their ID is NOT in the list (the game re-inserts an ID only while its group is empty: such passes would never be drawn).
	struct GrassGroups { unsigned listed = 0, groups = 0, passes = 0, stuckGroups = 0, stuckPasses = 0; };
	static GrassGroups CountGrassGroups(void* accumulator) {
		GrassGroups g;
		const UInt8* a = (const UInt8*)accumulator;
		const UInt32 count = *(const UInt32*)(a + 0x18C);
		for (UInt32 r = 0; r < count && r < 2; r++) {
			UInt8* renderer = *(UInt8* const*)(a + 0x174 + 4 * r);
			if (!renderer) continue;
			bool listed[kGrassLastId - kGrassFirstId + 1] = {};
			const PassIdNode* list = (const PassIdNode*)(renderer + 0x2C);
			if (list->next || list->id) for (const PassIdNode* p = list; p; p = p->next) if (IsGrass(p->id)) { listed[p->id - kGrassFirstId] = true; g.listed++; }
			for (UInt32 id = kGrassFirstId; id <= kGrassLastId; id++) {
				UInt32 index = 0;
				if (!(UInt8)ThisCall(0x00853130, renderer + 0x0C, id, &index)) continue;	// NiTMapBase<UInt32, UInt32>::GetAt
				const UInt8* passGroup = *(UInt8**)(renderer + 8) + index * 0x68;
				unsigned n = 0;
				for (unsigned b = 0; b < 5; b++)
					for (const UInt32* node = *(const UInt32* const*)(passGroup + b * 0x14 + 4); node && n < 100000; node = (const UInt32*)node[0]) if (node[2]) n++;
				if (!n) continue;
				g.groups++; g.passes += n;
				if (!listed[id - kGrassFirstId]) { g.stuckGroups++; g.stuckPasses += n; }
			}
		}
		return g;
	}
	static GrassGroups DiagBefore;

	// Is an OPT ID queued, and is every queued OPT pass an object's first pass? (BSBatchRenderer: pass groups at +8, 0x68 each, found
	// through the NiTMap at +0x0C; 5 buckets of 0x14 with the head at +4; a node holds the RenderPass at [2]; RenderPass +7 = first pass.)
	static int OptQueued(void* accumulator) {
		const UInt8* a = (const UInt8*)accumulator;
		const UInt32 count = *(const UInt32*)(a + 0x18C);
		bool any = false;
		for (UInt32 r = 0; r < count && r < 2; r++) {
			UInt8* renderer = *(UInt8* const*)(a + 0x174 + 4 * r);
			if (!renderer) continue;
			PassIdNode* list = (PassIdNode*)(renderer + 0x2C);
			if (!list->next && !list->id) continue;
			for (PassIdNode* p = list; p; p = p->next) {
				if (!OnePassDepth::IsOpt(p->id)) continue;
				UInt32 index = 0;
				if (!(UInt8)ThisCall(0x00853130, renderer + 0x0C, (UInt32)p->id, &index)) continue;	// NiTMapBase<UInt32, UInt32>::GetAt
				const UInt8* passGroup = *(UInt8**)(renderer + 8) + index * 0x68;
				for (unsigned b = 0; b < 5; b++)
					for (const UInt32* node = *(const UInt32* const*)(passGroup + b * 0x14 + 4); node; node = (const UInt32*)node[0]) {
						const UInt8* pass = (const UInt8*)node[2];
						if (!pass) continue;
						if (!pass[7]) return -1;	// an add-on OPT pass: its object's first pass may come later in the list
						any = true;
					}
			}
		}
		return any ? 1 : 0;
	}

	static void DepthFirst(void* accumulator, UInt32 arg3, SInt32 group) {
		if (!OnePassDepth::Mode || !OnePassDepth::HookSeen || ShaderSplit::CurrentContext != ShaderSplit::World) return;
		const UInt8* a = (const UInt8*)accumulator;
		if (*(const UInt32*)(a + 0x19C) != 0 || a[0x164] || a[0x165]) return;	// standard render mode, not the water passes
		if (!OnePassDepth::MakeShader(TheRenderManager->device)) return;
		const int queued = OptQueued(accumulator);
		if (queued < 0 && GpuTimer::Enabled) OnePassDepth::StatBailNotFirst += 1;
		if (queued <= 0) return;
		PassIdNode* lists[2] = {};
		unsigned count = 0;
		if (!Lists(accumulator, lists, count)) return;
		const double start = GpuTimer::Enabled ? CpuTimer::NowMs() : 0.0;
		bool ok = true;
		for (unsigned i = 0; ok && i < count; i++) ok = RewriteOptFirst(lists[i]);
		if (ok) {
			const unsigned mask = RestoreMask;
			RestoreMask = 31;	// everything the passes set is put back for the rest of the list
			Save();
			OnePassDepth::Records.clear();
			// Step 1: every OPT pass recorded; the eligible ones drawn depth-only (RenderPassImmediatelyHook -> DepthFirstPass).
			OnePassDepth::Recording = true;
			ThisCall(kRenderBatches, accumulator, 0xC3u, 0xD6u, arg3, group);
			OnePassDepth::Recording = false;
			((void(__cdecl*)(char, int))0x00B98540)(0, 0);	// BSRenderState::SetAlphaToCoverageEnable(0, 0), as after a bucket
			((void(__cdecl*)())kEndPass)();
			// Step 2: the same passes with the game's shaders, in the recorded order.
			NiDX9RenderState* state = TheRenderManager->renderState;
			for (const OnePassDepth::Record& r : OnePassDepth::Records) {
				state->SetRenderState(D3DRS_CULLMODE, r.cull, RenderStateArgs);
				state->SetRenderState(D3DRS_ALPHATESTENABLE, r.alphaTest, RenderStateArgs);
				ReflMaterial::NeutralScope neutral(r.pass, r.pass ? ((const PointShadowForward::RenderPassView*)r.pass)->geometry : nullptr, ShaderSplit::CurrentContext == ShaderSplit::World, ShaderSplit::CurrentContext == ShaderSplit::FirstPerson, TheRenderManager->device);	// (perf-mirrorfix)
				RenderPassImmediately(r.pass, r.passId, r.a3, r.a4, r.a5);
			}
			((void(__cdecl*)(char, int))0x00B98540)(0, 0);
			((void(__cdecl*)())kEndPass)();
			Restore();
			RestoreMask = mask;
			if (GpuTimer::Enabled) {
				OnePassDepth::StatLists += 1;
				for (const OnePassDepth::Record& r : OnePassDepth::Records) if (r.depth) OnePassDepth::StatDepth += 1;
			}
			OnePassDepth::Records.clear();
		}
		for (unsigned i = 0; i < count; i++) Rewrite(lists[i], false);	// ascending again, whatever happened
		if (GpuTimer::Enabled) OnePassDepth::StatCpuMs += CpuTimer::NowMs() - start;
	}

	// Step 1 of LampsDepthFirst: one OPT pass met by the early call: recorded, and drawn depth-only if it may be.
	static void DepthFirstPass(void* pass, UInt32 passId, UInt32 a3, UInt32 a4, UInt32 a5) {
		NiDX9RenderState* state = TheRenderManager->renderState;
		OnePassDepth::Record r = { pass, passId, a3, a4, a5, state->GetRenderState(D3DRS_CULLMODE), state->GetRenderState(D3DRS_ALPHATESTENABLE), false };
		if (OnePassDepth::Eligible(pass, r.alphaTest, state->GetRenderState(D3DRS_ALPHABLENDENABLE))) {
			OnePassDepth::InDepth = true;
			OnePassDepth::DepthDrawn = false;
			RenderPassImmediately(pass, passId, a3, a4, a5);
			OnePassDepth::InDepth = false;
			r.depth = OnePassDepth::DepthDrawn;
		}
		OnePassDepth::Records.push_back(r);
	}

	// GrassShadows::Records (the passes noted for this frame) into the near sun cascade, every tuft (c19.w = 0); 2026-10-28 also into
	// the middle and far cascades for the tufts within CastShadowsReach (GrassShadows::Begin decides which cascades need them).
	static void DrawGrassShadows() {
		static GpuTimer grassShadowTimer("Grass shadows");
		ShadowsExteriorEffect* const shadows = TheShaderManager->Effects.ShadowsExteriors;
		const bool drawOldAtlas = shadows && shadows->DeferredCaptureReady && shadows->ShadowAtlasOldSurface;
		for (int passIdx = 0; passIdx < (drawOldAtlas ? 2 : 1); passIdx++) {
			const bool oldAtlas = (passIdx == 1);
			for (int cascade = ShadowsExteriorEffect::MapNear; cascade <= ShadowsExteriorEffect::MapFar; cascade++) {
				if (!GrassShadows::Begin(TheRenderManager->device, cascade, oldAtlas)) {
					if (cascade == ShadowsExteriorEffect::MapNear) break;	// off, indoors, no sun maps, not PCF: none of them
					continue;
				}
				GpuProfileScope gpu(grassShadowTimer, TheRenderManager->device);
				GrassShaders::DrawPart = 0;
				((void(__cdecl*)())kEndPass)();	// the first pass binds again (SetShadersHook: c19 with w = 0)
				for (const GrassShadows::Record& r : GrassShadows::Records) {
					if (!GrassShadows::InNear(r.pass)) { GrassShadows::StatOutside++; continue; }
					RenderPassImmediately(r.pass, r.passId, r.a3, r.a4, r.a5);
					GrassShadows::StatPasses++;
				}
				((void(__cdecl*)(char, int))0x00B98540)(0, 0);	// BSRenderState::SetAlphaToCoverageEnable(0, 0), as after a bucket
				((void(__cdecl*)())kEndPass)();
				GrassShadows::End(TheRenderManager->device);
			}
		}
		// UNOFFICIAL 2026-11-04 the same passes into the flashlight's shadow map (drawn this frame, before the world), for the light pass
		// at the main list's end and the grass drawn after this
		if (IDirect3DTexture9* map = FlashlightDeferred::ShadowMap()) {
			D3DXVECTOR4 light[3];
			if (FlashlightDeferred::LightParams(light) && GrassShadows::BeginSpot(TheRenderManager->device, map, TheShaderManager->SpotLightWorldToLightMatrix[0], light[0])) {
				GpuProfileScope gpu(grassShadowTimer, TheRenderManager->device);
				GrassShaders::DrawPart = 0;
				((void(__cdecl*)())kEndPass)();
				// (the cards the GPU grass strands stand in for stay out: the strands cast the flashlight's shadow themselves, GpuGrass.cpp)
				const float strandReach = GpuGrass::FlashlightCasterReach();
				for (const GrassShadows::Record& r : GrassShadows::Records) {
					if (!GrassShadows::InNear(r.pass)) { GrassShadows::StatOutside++; continue; }
					if (strandReach > 0.0f && NearestDistance(r.pass) <= strandReach) { GrassShadows::StatSkipped++; continue; }
					RenderPassImmediately(r.pass, r.passId, r.a3, r.a4, r.a5);
					GrassShadows::StatPasses++;
				}
				((void(__cdecl*)(char, int))0x00B98540)(0, 0);
				((void(__cdecl*)())kEndPass)();
				GrassShadows::End(TheRenderManager->device);
			}
			GpuGrass::DrawFlashlightCasters(TheRenderManager->device);	// and the GPU grass strands, before the light pass reads the map
		}
		GrassShadows::Records.clear();
	}

	// UNOFFICIAL 2026-10-28 terrain blending on: the grass range is taken out of the lists before the land as GrassFirst does it, but
	// every pass is only recorded (RenderPassImmediatelyHook, ShadowOnly), drawn into the near sun cascade, and then drawn whole by
	// the late part at the game's place after the land (GrassListHook: drawnEarly false = part 0, every tuft, with the cull and alpha
	// test state of its bucket), as the passes GrassFirst does not split always were. The game's grass call then finds nothing left.
	static void ShadowOnlyEarly(void* accumulator, UInt32 arg3, SInt32 group) {
		PassIdNode* lists[2] = {};
		unsigned count = 0;
		bool ok = Lists(accumulator, lists, count);
		if (!ok || !AnyGrass(lists, count)) return;
		for (unsigned i = 0; ok && i < count; i++) ok = Rewrite(lists[i], true);
		if (ok) {
			Records.clear();
			GrassShadows::Records.clear();
			RestoreMask = (unsigned)TheShaderManager->Shaders.Grass->DrawFirstRestore;
			Save();
			GrassShaders::DrawPart = 0;
			Recording = ShadowOnly = true;
			ThisCall(kRenderBatches, accumulator, (UInt32)kGrassFirstId, (UInt32)kGrassLastId, arg3, group);
			Recording = ShadowOnly = false;
			for (const Record& r : Records) GrassShadows::Note(r.pass, r.passId, r.a3, r.a4, r.a5);	// the caster draw skips any not on NVR's VS
			const size_t recorded = Records.size();
			DrawGrassShadows();
			GrassShaders::DrawPart = 0;
			((void(__cdecl*)())kEndPass)();
			Restore();
			ActiveAccumulator = accumulator;
			RecordedFrame = TheFrameRateManager->FrameNumber;
			ShadowOnlyRecords = true;
			if (++ShadowOnlyFrames <= 3 || ShadowOnlyFrames % 3600 == 0)
				Logger::Log("UNOFFICIAL grass shadows (terrain blending on): frame %u: %u grass passes taken before the land into the sun shadow map only, drawn on screen after the land as the game does",
					ShadowOnlyFrames, (unsigned)recorded);
		}
		for (unsigned i = 0; i < count; i++) Rewrite(lists[i], false);	// ascending again, whatever happened
	}

	struct MainListProf {
		static inline bool   Active = false;
		static inline bool   InBatches = false;
		static inline double QpcInvMs = 0.0;
		static inline double TotalSum = 0.0;
		static inline double PreSum = 0.0;
		static inline double GpuRndSum = 0.0;
		static inline double BatchesSum = 0.0;
		static inline double DistantSum = 0.0;
		static inline double CapEndSum = 0.0;
		static inline double DefDepthSum = 0.0;
		static inline double DefLightSum = 0.0;
		static inline double DefOtherSum = 0.0;
		static inline double LinReactSum = 0.0;
		static inline UInt64 SkippedSum = 0;
		static inline UInt64 DrawnSum = 0;
		static inline UInt32 Frames = 0;
		static inline LARGE_INTEGER tHookStart = {};
		static inline LARGE_INTEGER tAfterDeferred = {};

		static LARGE_INTEGER Now() {
			LARGE_INTEGER t;
			QueryPerformanceCounter(&t);
			return t;
		}
		static double DiffMs(const LARGE_INTEGER& a, const LARGE_INTEGER& b) {
			if (QpcInvMs == 0.0) {
				LARGE_INTEGER f;
				QueryPerformanceFrequency(&f);
				QpcInvMs = f.QuadPart > 0 ? (1000.0 / (double)f.QuadPart) : 0.0;
			}
			return (double)(b.QuadPart - a.QuadPart) * QpcInvMs;
		}

		struct InBatchesScope {
			bool prev;
			InBatchesScope() : prev(InBatches) { InBatches = Active; }
			~InBatchesScope() { InBatches = prev; }
		};
		struct LinReactEndScope {
			bool on;
			LinReactEndScope(bool en) : on(en) {}
			~LinReactEndScope() { if (on) LinReactSum += DiffMs(tAfterDeferred, Now()); }
		};
		struct OuterScope {
			bool on;
			OuterScope(bool mainWorld) : on(mainWorld && GpuTimer::Enabled) {
				Active = on;
				InBatches = false;
				if (on) tHookStart = Now();
			}
			~OuterScope() {
				Active = false;
				InBatches = false;
				if (!on) return;
				TotalSum += DiffMs(tHookStart, Now());
				if (++Frames >= 240u) {
					const double inv = 1.0 / (double)Frames;
					Logger::Log("MAIN LIST BREAKDOWN: total=%.2fms [pre=%.2f gpuRnd=%.2f batches=%.2f(skip=%u draw=%u) distant=%.2f capEnd=%.2f defDepth=%.2f defLight=%.2f defOther=%.2f linReact=%.2f]",
						TotalSum * inv, PreSum * inv, GpuRndSum * inv, BatchesSum * inv,
						(unsigned)((SkippedSum + Frames / 2u) / Frames),
						(unsigned)((DrawnSum + Frames / 2u) / Frames),
						DistantSum * inv, CapEndSum * inv, DefDepthSum * inv, DefLightSum * inv, DefOtherSum * inv, LinReactSum * inv);
					TotalSum = PreSum = GpuRndSum = BatchesSum = DistantSum = CapEndSum = DefDepthSum = DefLightSum = DefOtherSum = LinReactSum = 0.0;
					SkippedSum = DrawnSum = 0;
					Frames = 0;
				}
			}
		};
	};

	// The game's RenderBatches(1, 0x25B) call: the near grass first, then the main list as the game does it.
	static void __fastcall MainListHook(void* accumulator, void* edx, UInt32 first, UInt32 last, UInt32 arg3, SInt32 group) {
		if (gInVatsTargetDraw > 0) {
			ThisCall(kRenderBatches, accumulator, first, last, arg3, group);
			return;
		}
		MainListProf::OuterScope profOuter(first == 1 && last == 0x25B && group < 0 && ShaderSplit::CurrentContext == ShaderSplit::World);
		// UNOFFICIAL 2026-11-14 PassSort ([Main.Main.Performance] PassSort, test only; core/PassSort.h): declared first, so it sorts before
		// anything below reads the lists and its F10 timer spans the whole hook.
		PassSort::ListScope passSort(accumulator, first, last, group, ShaderSplit::CurrentContext == ShaderSplit::World);
		// UNOFFICIAL 2026-11-14 MergeCopies ([Main.Main.Performance] MergeCopies, test only; core/MergeCopies.h): the groups planned on the
		// sorted lists, before anything draws; not with LampsDepthFirst (it draws the OPT passes twice, the second time with z EQUAL) or
		// HiddenObjectCulling (it queries first passes) on.
		GpuDrivenWorld::ListScope gpuWorld(TheRenderManager->device, accumulator, first, last, group, ShaderSplit::CurrentContext == ShaderSplit::World);
		MergeCopies::ListScope mergeCopies(accumulator, first, last, group, ShaderSplit::CurrentContext == ShaderSplit::World,
			OnePassDepth::Mode != 0 || HiddenObjectCulling::Enabled);
		MainListProf::LinReactEndScope profLinReact(MainListProf::Active);
		// UNOFFICIAL 2026-10-30 ReactiveMask (core/ReactiveMask.h): the colour as the main opaque list leaves it. Declared first so it runs
		// last, after LinearScene has encoded the target back (its span ends at this function's end too).
		struct ReactiveSpan { bool on; ReactiveSpan(bool main) : on(main && ShaderSplit::CurrentContext == ShaderSplit::World) {}
			~ReactiveSpan() { if (on) { ShaderSplit::MarkStage("REACTIVE OPQ"); ReactiveMask::NoteOpaque(TheRenderManager->device); ShaderSplit::MarkStage("(post-main)"); } } } reactiveSpan(first == 1 && last == 0x25B && group < 0);
		// UNOFFICIAL 2026-10-28 LinearScene: the world's main list in linear light, left encoded at its end (core/LinearScene.h).
		struct LinearSpan { bool on; LinearSpan() : on(ShaderSplit::CurrentContext == ShaderSplit::World) {
				if (on) {
					LinearScene::SkipOpaqueConversion =
						(!TheShaderManager || !TheShaderManager->GameState.isExterior || DeferredSun::ComputeEligible(false))
						&& DeferredLamps::ComputePossible()
						&& (!FlashlightDeferred::Wanted() || FlashlightDeferred::ComputeCanRun());
					LinearScene::BeginSpan(TheRenderManager->device);
				}
			}
			~LinearSpan() { if (on) { ShaderSplit::MarkStage("LINEAR END"); LinearScene::EndSpan(TheRenderManager->device); LinearScene::SkipOpaqueConversion = false; } } } linearSpan;
		// (UNOFFICIAL 2026-11-14 DeferredDepth, core/DeferredDepth.h: the world depth copied for the deferred passes first, off by default)
		// UNOFFICIAL 2026-10-31 DeferredLamps (core/DeferredLamps.h): declared between LinearSpan and the CaptureSpans, so its end runs after
		// CapturedNormals::EndSpan (the G-buffer resolved) and before LinearScene::EndSpan (the encode): the lamps of the deferred pixels.
		struct DeferredSpan { bool on; DeferredSpan() : on(ShaderSplit::CurrentContext == ShaderSplit::World) {}
			~DeferredSpan() {
				if (!on) return;
				IDirect3DDevice9* dev = TheRenderManager->device;
				const bool prof = MainListProf::Active;
				LARGE_INTEGER t0 = prof ? MainListProf::Now() : LARGE_INTEGER{};
				ShaderSplit::MarkStage("DISTANT LAND"); DistantLandTerrain::Render(dev);
				ShaderSplit::MarkStage("DFR DEPTH"); DeferredDepth::AtSpanEnd(dev); Occlusion::AtDepth(dev); ShaderSplit::MarkStage("DFR SSS"); ScreenSpaceShadows::Produce(dev); LampScreenShadows::Produce(dev); DeferredRenderer::AtSpanEnd(dev);
				LARGE_INTEGER t1 = prof ? MainListProf::Now() : LARGE_INTEGER{};
				if (prof) MainListProf::DefDepthSum += MainListProf::DiffMs(t0, t1);
				ShaderSplit::MarkStage("DFR SKIN PRE"); DeferredSkin::BeforePasses(dev);
				MaterialPayload::FillRemaining(dev, nullptr, !ReflMaterial::Writing);
				ShaderSplit::MarkStage("WORLD SURF"); WorldSurface::Apply(dev);
				ShaderSplit::MarkStage("BLOOD FLUID"); BloodFluid::Apply(dev);
				ShaderSplit::MarkStage("HUD RAIN"); HudRainWorld::Apply(dev);
				LARGE_INTEGER t2 = prof ? MainListProf::Now() : LARGE_INTEGER{};
				if (prof) MainListProf::DefOtherSum += MainListProf::DiffMs(t1, t2);
				ShaderSplit::MarkStage("DFR SUN"); DeferredSun::Apply(dev);
				ShaderSplit::MarkStage("DFR LAMPS"); DeferredLamps::Apply(dev);
				ShaderSplit::MarkStage("DFR FLASH"); FlashlightDeferred::Apply(dev);
				LARGE_INTEGER t3 = prof ? MainListProf::Now() : LARGE_INTEGER{};
				if (prof) MainListProf::DefLightSum += MainListProf::DiffMs(t2, t3);
				ShaderSplit::MarkStage("DFR SKIN SSS"); DeferredSkin::AfterPasses(dev);
				ShaderSplit::MarkStage("GUN FX"); GunFX::ApplyWorldSurface(dev);
				if (DeferredDepth::SharedWithWorld && DeferredDepth::Ready() && CapturedNormals::Hooked) { SharedDrawState::DepthWrittenSinceCopy = false; SharedDrawState::WatchingDepth = true; }
				if (prof) {
					LARGE_INTEGER t4 = MainListProf::Now();
					MainListProf::DefOtherSum += MainListProf::DiffMs(t3, t4);
					MainListProf::tAfterDeferred = t4;
				}
			}
		} deferredSpan;	// UNOFFICIAL 2026-11-04 + the deferred flashlight
		ActiveAccumulator = nullptr;
		// UNOFFICIAL 2026-10-28 CapturedNormals (core/CapturedNormals.h): the normal target bound around the game's own call only (the early
		// grass part above it draws grass and the grass shadows, which write none).
		// (UNOFFICIAL 2026-11-12 HairAndEyes: the flashlight's beam for the hair and eye shaders starts with this span, and its marks
		// end with it; the beam stays for the rest of the world's pass: core/FlashlightDeferred.h BeamBegin)
		struct CaptureSpan { bool on; CaptureSpan() : on(ShaderSplit::CurrentContext == ShaderSplit::World) { if (on) { CapturedNormals::BeginSpan(TheRenderManager->device); FlashlightDeferred::BeamBegin(); } }
			~CaptureSpan() { if (on) {
				LARGE_INTEGER t0 = MainListProf::Active ? MainListProf::Now() : LARGE_INTEGER{};
				ShaderSplit::MarkStage("GBUF END"); FlashlightDeferred::BeamSpanEnd(); CapturedNormals::EndSpan(TheRenderManager->device);
				if (MainListProf::Active) MainListProf::CapEndSum += MainListProf::DiffMs(t0, MainListProf::Now());
			} } };
		auto runMainWorldPass = [&]() {
			const bool prof = MainListProf::Active;
			if (prof) MainListProf::PreSum += MainListProf::DiffMs(MainListProf::tHookStart, MainListProf::Now());
			if (gpuWorld.on && GpuDrivenWorld::ShouldRenderWorld()) {
				LARGE_INTEGER t0 = prof ? MainListProf::Now() : LARGE_INTEGER{};
				ShaderSplit::MarkStage("GPU WORLD");
				GpuDrivenWorld::RenderWorld(TheRenderManager->device);
				if (ShaderSplit::CurrentContext == ShaderSplit::World) TAAEffect::NoteGpuWorldDraw();
				if (prof) MainListProf::GpuRndSum += MainListProf::DiffMs(t0, MainListProf::Now());
			}
			{
				MainListProf::InBatchesScope inB;
				LARGE_INTEGER t0 = prof ? MainListProf::Now() : LARGE_INTEGER{};
				ThisCall(kRenderBatches, accumulator, first, last, arg3, group);
				if (prof) MainListProf::BatchesSum += MainListProf::DiffMs(t0, MainListProf::Now());
			}
			if (first == 1 && last == 0x25B && group < 0 && ShaderSplit::CurrentContext == ShaderSplit::World) {
				LARGE_INTEGER t0 = prof ? MainListProf::Now() : LARGE_INTEGER{};
				DeferredDistant::DrawEarly(accumulator, TheRenderManager->device);	// UNOFFICIAL 2026-11-14 (as below)
				if (prof) MainListProf::DistantSum += MainListProf::DiffMs(t0, MainListProf::Now());
			}
			if (first == 1 && last == 0x25B && group < 0 && ShaderSplit::CurrentContext == ShaderSplit::World && GpuDrivenWorld::HasGrass()) {
				ShaderSplit::MarkStage("GPU GRASS");
				GpuDrivenWorld::RenderGrassCards(TheRenderManager->device);
			}
			if (gpuWorld.on && GpuDrivenWorld::HasDeferredPayload()) {
				ShaderSplit::MarkStage("GPU PAYLOAD");
				GpuDrivenWorld::RenderDeferredPayload(TheRenderManager->device);
			}
		};
		if (first == 1 && last == 0x25B && group < 0) { GBufferCensus::SpanScope census(GBufferCensus::SpanDepthFirst); DepthFirst(accumulator, arg3, group); }	// UNOFFICIAL 2026-10-26 LampsDepthFirst
		if (first == 1 && last == 0x25B && group < 0 && ShaderSplit::CurrentContext == ShaderSplit::World && GpuDrivenWorld::HasGrass()) {
			GpuDrivenWorld::RenderGrassShadows(TheRenderManager->device);
		}
		struct GrassCacheScope {
			bool prev;
			GrassCacheScope(bool on) : prev(GpuDrivenWorld::AllowGrassCache) { GpuDrivenWorld::AllowGrassCache = on; }
			~GrassCacheScope() { GpuDrivenWorld::AllowGrassCache = prev; }
		};
		if (first == 1 && last == 0x25B && group < 0 && !GpuDrivenWorld::AllGrassClaimed() && Allowed(accumulator)) {
			GrassCacheScope grassCache(ShaderSplit::CurrentContext == ShaderSplit::World);
			if (GpuGrass::DiagEveryFrame()) DiagBefore = CountGrassGroups(accumulator);	// UNOFFICIAL 2026-11-17 grass-cull diagnostic
			PassIdNode* lists[2] = {};
			unsigned count = 0;
			bool ok = Lists(accumulator, lists, count);
			// fixes-b #29: no grass pass queued in this accumulator (interiors, bare land): nothing to draw first, so no device
			// work at all (the state save / restore reads back ~500 constants and ~250 states) -- the game's own calls run as is.
			if (ok && !AnyGrass(lists, count)) {
				GBufferCensus::SpanScope census(GBufferCensus::SpanMain); CaptureSpan capture;
				runMainWorldPass();
				return;
			}
			for (unsigned i = 0; ok && i < count; i++) ok = Rewrite(lists[i], true);
			if (ok) {
				ForgetIfStale(TheShaderManager->Shaders.Grass);	// UNOFFICIAL 2026-10-28
				Records.clear();
				GrassShadows::Records.clear();
				// The draws after this early part see the device state they saw before it (Save / Restore above).
				RestoreMask = (unsigned)TheShaderManager->Shaders.Grass->DrawFirstRestore;
				CullDraws = TheShaderManager->Shaders.Grass->DrawFirstCull;
				Save();
				// UNOFFICIAL 2026-11-19 (tester log: BackDepth / ShadowManager left device ZFUNC = 4 LESSEQUAL on reversed depth before early grass,
				// so every early grass card / 3D mesh draw was depth-rejected against the 0.0 clear while strands & shadows kept drawing):
				// explicitly enforce the scene's depth test on both the game's state cache and the device for the early grass pass.
				IDirect3DDevice9* grassDev = TheRenderManager->device;
				NiDX9RenderState* grassRs = TheRenderManager->renderState;
				DWORD savedEarlyZEnable = D3DZB_TRUE, savedEarlyZWrite = TRUE, savedEarlyZFunc = D3DCMP_LESSEQUAL;
				grassDev->GetRenderState(D3DRS_ZENABLE, &savedEarlyZEnable);
				grassDev->GetRenderState(D3DRS_ZWRITEENABLE, &savedEarlyZWrite);
				grassDev->GetRenderState(D3DRS_ZFUNC, &savedEarlyZFunc);
				const DWORD wantEarlyZFunc = TheRenderManager->IsReversedDepth() ? D3DCMP_GREATEREQUAL : D3DCMP_LESSEQUAL;
				grassRs->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE, RenderStateArgs);
				grassRs->SetRenderState(D3DRS_ZWRITEENABLE, TRUE, RenderStateArgs);
				grassRs->SetRenderState(D3DRS_ZFUNC, wantEarlyZFunc, RenderStateArgs);
				grassDev->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
				grassDev->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
				grassDev->SetRenderState(D3DRS_ZFUNC, wantEarlyZFunc);
				GrassShaders::DrawPart = 1;
				Recording = true;
				// UNOFFICIAL 2026-10-27 GPU grass (effects/GpuGrass.h): when it takes this call, NewGrass stays out of it (both hook the same draw call)
				GpuCaught.clear();	// UNOFFICIAL 2026-11-16 grass-cull
				const bool gpuGrass = GpuGrass::BeginEarly(TheRenderManager->device, TheShaderManager->Shaders.Grass->Enabled);
				if (!gpuGrass) NewGrass::BeginEarly(TheRenderManager->device, TheShaderManager->Shaders.Grass->Enabled);	// UNOFFICIAL 2026-10-18 NewGrass (core/NewGrass.h)
				EarlySerial = GrassShaders::BindSerial;	// UNOFFICIAL 2026-10-28: only this run's grass binds teach RenderPassImmediatelyHook
				{ GBufferCensus::SpanScope census(GBufferCensus::SpanGrassEarly); ThisCall(kRenderBatches, accumulator, (UInt32)kGrassFirstId, (UInt32)kGrassLastId, arg3, group); }
				if (!gpuGrass) NewGrass::EndEarly(TheRenderManager->device, StatEarly);
				GpuGrass::EndEarly(TheRenderManager->device);	// the strands: one cull pass + two indirect draws, before the land
				if (GpuGrass::StrandsFailed()) DrawCaughtCards();	// UNOFFICIAL 2026-11-16 grass-cull: the skipped cards after all
				GpuCaught.clear();
				Recording = false;
				// UNOFFICIAL 2026-10-27 grass sun shadows (core/GrassShadows.h): the early grass passes drawn with NVR's grass VS, drawn again
				// into the near sun cascade (every tuft, c19.w = 0), before the land and everything after it read the shadow atlas.
				DrawGrassShadows();
				GrassShaders::DrawPart = 0;
				((void(__cdecl*)())kEndPass)();
				grassRs->SetRenderState(D3DRS_ZENABLE, savedEarlyZEnable, RenderStateArgs);
				grassRs->SetRenderState(D3DRS_ZWRITEENABLE, savedEarlyZWrite, RenderStateArgs);
				grassRs->SetRenderState(D3DRS_ZFUNC, savedEarlyZFunc, RenderStateArgs);
				grassDev->SetRenderState(D3DRS_ZENABLE, savedEarlyZEnable);
				grassDev->SetRenderState(D3DRS_ZWRITEENABLE, savedEarlyZWrite);
				grassDev->SetRenderState(D3DRS_ZFUNC, savedEarlyZFunc);
				Restore();
				ActiveAccumulator = accumulator;
				RecordedFrame = TheFrameRateManager->FrameNumber;	// fixes-b #29: the late part replays these pass pointers in this frame only
				ShadowOnlyRecords = false;
			}
			for (unsigned i = 0; i < count; i++) Rewrite(lists[i], false);	// ascending again, whatever happened
		}
		else if (first == 1 && last == 0x25B && group < 0 && !GpuDrivenWorld::AllGrassClaimed() && ShadowOnlyAllowed(accumulator)) {
			ShadowOnlyEarly(accumulator, arg3, group);	// UNOFFICIAL 2026-10-28
		}
		GBufferCensus::SpanScope census(GBufferCensus::SpanMain);	// UNOFFICIAL 2026-11-14 (ends before DeferredSpan's passes: declared after it)
		CaptureSpan capture;
		runMainWorldPass();
	}

	// The game's RenderBatches(0x25C, 0x287) call: the fading tufts of the grass drawn early, and whole the grass passes that were
	// not drawn early, in their recorded order; then the game's call (which normally finds nothing left).
	static void __fastcall GrassListHook(void* accumulator, void* edx, UInt32 first, UInt32 last, UInt32 arg3, SInt32 group) {
		if (gInVatsTargetDraw > 0) {
			ThisCall(kRenderBatches, accumulator, first, last, arg3, group);
			return;
		}
		if (ShaderSplit::CurrentContext == ShaderSplit::World && first == kGrassFirstId && last == kGrassLastId && !ActiveAccumulator && GpuDrivenWorld::AllGrassClaimed()) {
			ThisCall(kRenderBatches, accumulator, first, last, arg3, group);
			CapturedNormals::GrassLateEnd(TheRenderManager->device);
			return;
		}
		struct GrassCacheScope {
			bool prev;
			GrassCacheScope(bool on) : prev(GpuDrivenWorld::AllowGrassCache) { GpuDrivenWorld::AllowGrassCache = on; }
			~GrassCacheScope() { GpuDrivenWorld::AllowGrassCache = prev; }
		} grassCache(ShaderSplit::CurrentContext == ShaderSplit::World);
		GBufferCensus::SpanScope census(GBufferCensus::SpanGrassLate);	// UNOFFICIAL 2026-11-14 GBufferCensus
		if (ActiveAccumulator && ActiveAccumulator == accumulator && first == kGrassFirstId && last == kGrassLastId &&
			RecordedFrame != TheFrameRateManager->FrameNumber) {
			// fixes-b #29: records from an earlier frame (the pass objects may be gone): never replayed
			ActiveAccumulator = nullptr;
			Records.clear();
		}
		if (ActiveAccumulator && ActiveAccumulator == accumulator && first == kGrassFirstId && last == kGrassLastId) {
			ActiveAccumulator = nullptr;
			NiDX9RenderState* state = TheRenderManager->renderState;
			((void(__cdecl*)())kEndPass)();
			// UNOFFICIAL 2026-11-04 GPU grass with terrain blending on (user: "make gpu grass work with terrain blending"): no grass is
			// drawn before the land then (Allowed), so the card draws are caught here, in this replay after the land, as the early part
			// catches them otherwise. A caught pass is drawn whole (c19.w = 0) and its cards skipped; one with fading tufts too (not all
			// near, Classify) is drawn again with only those (c19.w = 2), as the early part leaves them to this replay. The strands are drawn
			// right after the grass (EndEarly), the device state put back around them as around the early part.
			const bool gpuGrass = ShadowOnlyRecords && !Records.empty() &&
				GpuGrass::BeginEarly(TheRenderManager->device, TheShaderManager->Shaders.Grass->Enabled);
			ShadowOnlyRecords = false;
			GpuCaught.clear();	// UNOFFICIAL 2026-11-16 grass-cull
			int part = -1;
			for (const Record& r : Records) {
				const int want = r.drawnEarly ? 2 : 0;
				if (want != part) { ((void(__cdecl*)())kEndPass)(); part = want; GrassShaders::DrawPart = want; }	// re-bind: c19.w
				state->SetRenderState(D3DRS_CULLMODE, r.cull, RenderStateArgs);
				state->SetRenderState(D3DRS_ALPHATESTENABLE, r.alphaTest, RenderStateArgs);
				int kind = kMixed;
				const bool arm = gpuGrass && !r.drawnEarly && r.passId <= kSplitLastId && !GameVertexShader[r.passId - kGrassFirstId] &&
					(kind = Classify(r.pass)) != kAllFading;
				if (arm) GpuGrass::Arm(r.pass, kind == kAllNear ? 0 : 1, NearestDistance(r.pass));
				// fixes-b #28: alpha-to-coverage (transparency multisampling) needs no restore here: BSBatchRenderer::RenderPassImmediately
				// 0x00B994F0 itself calls BSRenderState::SetAlphaToCoverageEnable(pass wants it, 0) for every pass when the game's
				// TMS flag (0x011F9421) is set (Ghidra dump of the exe, psycho-master graphics_fnv_atmosphere_alpha_coverage_state_followup).
				ReflMaterial::NeutralScope neutral(r.pass, r.pass ? ((const PointShadowForward::RenderPassView*)r.pass)->geometry : nullptr, ShaderSplit::CurrentContext == ShaderSplit::World, ShaderSplit::CurrentContext == ShaderSplit::FirstPerson, TheRenderManager->device);	// (perf-mirrorfix: the grass replay's own alpha)
				{ OwnPixelScope ownPixel(r.passId); RenderPassImmediately(r.pass, r.passId, r.a3, r.a4, r.a5); }	// (2026-11-12 PTGrassOwnPixel)
				NoteRtGrass(r.pass, r.passId);	// UNOFFICIAL 2026-10-30 RT grass (a pass drawn early is noted once: RtCore skips the repeat)
				NoteGpuGrass(r.pass, r.passId);
				if (gpuGrass) {
					const bool took = arm && GpuGrass::Took();
					if (took && !GpuGrass::KeepsCards()) GpuCaught.push_back({ r.pass, r.passId, r.a3, r.a4, r.a5, r.cull, r.alphaTest, kind == kAllNear ? 0 : 1 });	// UNOFFICIAL 2026-11-16 grass-cull
					GpuGrass::Disarm();
					float alpha[4] = {};	// AlphaParam (c5) of NVR's grass VS: z = the fade start, for Classify (learned early otherwise)
					if (GrassShaders::LastBindNVR && SUCCEEDED(TheRenderManager->device->GetVertexShaderConstantF(5, alpha, 1)) && alpha[2] > 0.0f)
						FadeStart = alpha[2];
					if (took && kind != kAllNear && !GpuGrass::KeepsCards() && GrassShaders::LastBindNVR) {
						((void(__cdecl*)())kEndPass)();
						GrassShaders::DrawPart = 2;
						RenderPassImmediately(r.pass, r.passId, r.a3, r.a4, r.a5);
						((void(__cdecl*)())kEndPass)();
						GrassShaders::DrawPart = part;
					}
				}
				if (r.drawnEarly) StatLate++; else StatWhole++;
				// UNOFFICIAL 2026-10-28 (tester: grass shadows gone after a fast travel; log: from then on every grass draw "whole after
				// it", none early): right after the load a grass pass was drawn with the game's vertex shader, which was learned for the
				// session, so the grass was never split again and never cast its shadows. A learned pass that binds NVR's VS here for
				// UnlearnFrames frames running (SetForDraw sets LastBindNVR as it binds) is split again from the next frame.
				if (!r.drawnEarly && r.passId <= kSplitLastId && GameVertexShader[r.passId - kGrassFirstId]) {
					const unsigned i = r.passId - kGrassFirstId;
					const unsigned frame = TheFrameRateManager->FrameNumber;
					if (!GrassShaders::LastBindNVR) NvrAgainFrames[i] = 0;
					else if (NvrAgainLastFrame[i] != frame) {
						NvrAgainLastFrame[i] = frame;
						if (++NvrAgainFrames[i] >= UnlearnFrames) {
							GameVertexShader[i] = false;
							NvrAgainFrames[i] = 0;
							if (++StatUnlearned <= 10)
								Logger::Log("UNOFFICIAL GrassFirst: grass pass %03X binds Vegas Shaders' vertex shader again (%u frames running): split and drawn before the land again (with its sun shadows)",
									r.passId, (unsigned)UnlearnFrames);
						}
					}
				}
			}
			((void(__cdecl*)(char, int))0x00B98540)(0, 0);	// BSRenderState::SetAlphaToCoverageEnable(0, 0), as RenderNextRenderPass after a bucket
			((void(__cdecl*)())kEndPass)();
			GrassShaders::DrawPart = 0;
			if (gpuGrass) {	// UNOFFICIAL 2026-11-04 the strands of the passes caught above (terrain blending on)
				RestoreMask = (unsigned)TheShaderManager->Shaders.Grass->DrawFirstRestore;
				Save();
				GpuGrass::EndEarly(TheRenderManager->device);
				if (GpuGrass::StrandsFailed()) DrawCaughtCards();	// UNOFFICIAL 2026-11-16 grass-cull: the skipped cards after all
				GpuCaught.clear();
				Restore();
			}
			// What the game's grass call leaves in c19 without GrassFirst: the last grass bind's value, w = 0.
			if (!Records.empty()) {
				const float leave[4] = { GrassShaders::LastPairing[0], GrassShaders::LastPairing[1], GrassShaders::LastPairing[2], 0.0f };
				TheRenderManager->device->SetVertexShaderConstantF(19, leave, 1);
			}
			Records.clear();
			if (++Frames <= 3 || (Frames % 3600 == 0 && Frames <= 3600 * 17) || GpuGrass::DiagEveryFrame())	// UNOFFICIAL fixes-b #53: at most 20 lines per session (2026-11-16 grass-cull: every frame with [Shaders.Grass.GPUGrass] Log 2, test only)
				Logger::Log("UNOFFICIAL GrassFirst: frame %u: %u grass draws before the land (%u of them all near: not again), %u after it (fading tufts), %u whole after it (%u all fading, the rest no split), %u drawn whole early (game VS, learned), %u met before any grass bind of the run; fade start %.1f (seen %.1f-%.1f); %u states put back (mask %u); grass groups at the main list (Log 2): %u IDs listed, %u groups / %u passes, %u groups / %u passes NOT listed",
					Frames, StatEarly, StatAllNear, StatLate, StatWhole, StatAllFading, StatUnsplit, StatUnknown, FadeStart, FadeSeenMin, FadeSeenMax, StatRestored, RestoreMask,
					DiagBefore.listed, DiagBefore.groups, DiagBefore.passes, DiagBefore.stuckGroups, DiagBefore.stuckPasses);
			StatEarly = StatLate = StatWhole = StatUnsplit = StatAllNear = StatAllFading = StatRestored = StatUnknown = 0;
			FadeSeenMin = FadeSeenMax = 0.0f;
		}
		ThisCall(kRenderBatches, accumulator, first, last, arg3, group);
		// Unbind late-grass G-buffer MRTs before blended/refraction/clear passes run (prevents GlassMask::BeforeStage
		// saving & restoring RT1..3 across ClearHook and leaving the G-buffer exposed to the refraction target clear).
		if (ShaderSplit::CurrentContext == ShaderSplit::World && first == kGrassFirstId && last == kGrassLastId)
			CapturedNormals::GrassLateEnd(TheRenderManager->device);
	}

	// BSBatchRenderer::RenderPassImmediately: while the early grass call runs, each grass pass is recorded, and drawn now (near
	// tufts) only if its vertex shader is NVR's.
	static void __cdecl RenderPassImmediatelyHook(void* pass, UInt32 passId, UInt32 a3, UInt32 a4, UInt32 a5) {
		if (ShaderSplit::CurrentContext == ShaderSplit::World && BloodFluid::ShouldHideVanillaDecal(pass, DeferredDistant::InDecalGroup)) return;
		if (ShaderSplit::CurrentContext == ShaderSplit::World && GpuDrivenWorld::ShouldSkipPass(pass)) {
			if (MainListProf::InBatches) MainListProf::SkippedSum++;
			return;
		}
		// Must cull BEFORE BSBatchRenderer::RenderPassImmediately (0x00B994F0) calls BeginPass + SetShadersHook
		// and ShadowLightShader::DisableNonVolatileConstantsForPass; skipping inside RenderPassStandardHook (0x00B98E80)
		// or RenderPassSkinnedHook (0x00B99110) leaves non-volatile constants never-uploaded and then disabled for the entire rest of the 0x248/0x95 batch.
		const bool isWorld = (ShaderSplit::CurrentContext == ShaderSplit::World);
		if (ShaderSplit::CurrentContext == ShaderSplit::Reflections && ShouldSkipWaterDepthPass(pass)) return;
#if NVR_TEST_TOOLS
		if (CasterView::Skip(pass, isWorld)) { if (MainListProf::InBatches) MainListProf::SkippedSum++; return; }
#endif
		if (DeferredRenderer::Skip(pass, isWorld || DeferredRenderer::ViewModelRoot != nullptr)) { if (MainListProf::InBatches) MainListProf::SkippedSum++; return; }
		if (DeferredTransparents::Skip(pass, isWorld)) { if (MainListProf::InBatches) MainListProf::SkippedSum++; return; }
		if (FoldFog::Skip(pass, isWorld)) { if (MainListProf::InBatches) MainListProf::SkippedSum++; return; }
		if (FoldHighlights::Skip(pass, isWorld)) {
#if NVR_TEST_TOOLS
			LampsInOnePass::Census::NoteSkipped(pass);
#endif
			if (MainListProf::InBatches) MainListProf::SkippedSum++;
			return;
		}
		if (RmaosDraw::ShouldSkipEnvPassEarly((const PointShadowForward::RenderPassView*)pass)) {
			if (MainListProf::InBatches) MainListProf::SkippedSum++;
			return;
		}
		if (HiddenObjectCulling::ShouldSkipEarly(pass, passId, isWorld)) {
			if (MainListProf::InBatches) MainListProf::SkippedSum++;
			return;
		}
		if (LampScissor::ShouldSkipEarly((const PointShadowForward::RenderPassView*)pass, passId, isWorld)) {
			if (MainListProf::InBatches) MainListProf::SkippedSum++;
			return;
		}
		if (isWorld) {
			const PointShadowForward::RenderPassView* rpv = (const PointShadowForward::RenderPassView*)pass;
			if (rpv && rpv->geometry && rpv->geometry->m_pcName && TheRenderManager) {
				const uint8_t* hud = *reinterpret_cast<const uint8_t* const*>(0x011D96C0u);
				const bool scoped = (hud != nullptr) && (hud[0x1FCu] != 0u);
				const bool inVats = (*reinterpret_cast<const uint32_t*>(0x011F2250u + 0x08u) != 0u);
				const bool allowCull = (InterfaceManager != nullptr) && (InterfaceManager->currentMode == 1) && !scoped && !inVats;
				if (allowCull) {
					const D3DXVECTOR4& cam = TheRenderManager->CameraPosition;
					const NiPoint3& gp = rpv->geometry->m_worldTransform.pos;
					const float dx = gp.x - cam.x;
					const float dy = gp.y - cam.y;
					const float dz = gp.z - cam.z;
					const float distSq = dx * dx + dy * dy + dz * dz;
					if (GpuWorldEligibility::IsDistantFacialSubPartCullable(rpv->geometry->m_pcName, distSq, true)) {
						if (MainListProf::InBatches) MainListProf::SkippedSum++;
						return;
					}
				}
			}
		}
		if (MainListProf::InBatches) MainListProf::DrawnSum++;
		// UNOFFICIAL 2026-10-28 (native D3D9): the runtime puts its own device-table entries back; the main list's draw hooks are put in
		// again at every pass (in the order they were first put in: LinearScene, then CapturedNormals).
		// (UNOFFICIAL 2026-11-14 GBufferCensus: in a census frame at every pass, in the list or not, so that no draw of the frame is lost)
		GBufferCensus::PassScope census(passId, pass);	// (the RenderPass too: the merge census reads its first-pass flag and lamps)
		if (LinearScene::InSpan || GBufferCensus::Active || MergeCopies::InList) LinearScene::EnsureHooked(TheRenderManager->device);
		if (CapturedNormals::InSpan || GBufferCensus::Active || MergeCopies::InList) CapturedNormals::EnsureHooked(TheRenderManager->device);	// (2026-11-14 MergeCopies: its merged draw is made in these hooks)
		if (OnePassDepth::Recording && OnePassDepth::IsOpt(passId)) { DepthFirstPass(pass, passId, a3, a4, a5); return; }	// UNOFFICIAL LampsDepthFirst
		// UNOFFICIAL 2026-11-07 perf-mirrorfix: every world / first-person pass writes its own alpha (core/ReflMaterial.h; grass comes only through here)
		ReflMaterial::NeutralScope neutral(pass, pass ? ((const PointShadowForward::RenderPassView*)pass)->geometry : nullptr, ShaderSplit::CurrentContext == ShaderSplit::World, ShaderSplit::CurrentContext == ShaderSplit::FirstPerson, TheRenderManager->device);
		if (!Recording || !IsGrass(passId)) {
			{ OwnPixelScope ownPixel(passId); RenderPassImmediately(pass, passId, a3, a4, a5); }	// (2026-11-12 PTGrassOwnPixel: the game's own grass call, GrassFirst off)
			if (IsGrass(passId)) { NoteRtGrass(pass, passId); NoteGpuGrass(pass, passId); }	// UNOFFICIAL 2026-10-30 RT grass (GrassFirst off: the game's own grass call)
			return;
		}
		NiDX9RenderState* state = TheRenderManager->renderState;
		Record r = { pass, passId, a3, a4, a5, state->GetRenderState(D3DRS_CULLMODE), state->GetRenderState(D3DRS_ALPHATESTENABLE), false };
		if (ShadowOnly) { Records.push_back(r); return; }	// UNOFFICIAL 2026-10-28 terrain blending on: not drawn now (ShadowOnlyEarly)
		bool& gameVS = GameVertexShader[passId - kGrassFirstId];
		if (passId <= kSplitLastId && !gameVS) {
			const int kind = Classify(pass);
			if (kind == kAllFading) { StatAllFading++; Records.push_back(r); return; }	// drawn whole after the land (as the game)
			if (kind == kAllNear) {	// every tuft, now (c19.w = 0): if the bound test were ever wrong, a tuft is drawn early, never lost
				// UNOFFICIAL 2026-11-16 grass-cull (tester: the card grass "somewhat better lit" with DrawFirstCull on than off): the capture's
				// span (the G-buffer the near grass writes; with the deferred renderer its DEFERRED record, lit by DeferredSun) opens at the early
				// run's first grass bind of part 1 only (CapturedNormals::GrassBind). An all-near pass binds as part 0, so all-near passes met
				// before the first mixed one were drawn forward, the rest deferred: the same grass lit two ways, depending on DrawFirstCull and
				// on the order of the passes. Opened here as a part-1 bind would (nothing when it is open, or the records are not wanted).
				CapturedNormals::GrassBind(TheRenderManager->device, 1);
				GrassShaders::DrawPart = 0;
				const float all[4] = { GrassShaders::LastPairing[0], GrassShaders::LastPairing[1], GrassShaders::LastPairing[2], 0.0f };
				TheRenderManager->device->SetVertexShaderConstantF(19, all, 1);
			}
			// UNOFFICIAL 2026-10-18 NewGrass: this pass's card draw may be replaced by blades (its first DrawIndexedPrimitive, core/NewGrass.h).
			NewGrass::Arm(pass, kind == kAllNear ? 0 : 1, NearestDistance(pass));
			GpuGrass::Arm(pass, kind == kAllNear ? 0 : 1, NearestDistance(pass));	// UNOFFICIAL 2026-10-27 GPU grass (does nothing unless it took this call)
			RenderPassImmediately(pass, passId, a3, a4, a5);
			NoteRtGrass(pass, passId);	// UNOFFICIAL 2026-10-30 RT grass
			NoteGpuGrass(pass, passId);
			if (GpuGrass::Took() && !GpuGrass::KeepsCards()) GpuCaught.push_back({ pass, passId, a3, a4, a5, r.cull, r.alphaTest, kind == kAllNear ? 0 : 1 });	// UNOFFICIAL 2026-11-16 grass-cull
			NewGrass::Disarm();
			GpuGrass::Disarm();
			if (kind == kAllNear) {
				GrassShaders::DrawPart = 1;
				const float nearOnly[4] = { GrassShaders::LastPairing[0], GrassShaders::LastPairing[1], GrassShaders::LastPairing[2], 1.0f };
				TheRenderManager->device->SetVertexShaderConstantF(19, nearOnly, 1);
			}
			if (GrassShaders::BindSerial == EarlySerial) {
				// UNOFFICIAL 2026-10-28: no grass bind in this run yet (nothing drawn: a pass skipped, or met mid-load): nothing is
				// learned or noted from a stale bind; the pass is drawn whole after the land, as the game draws it.
				StatUnknown++;
				r.drawnEarly = false;
			}
			else if (GrassShaders::LastBindNVR) {
				GrassShadows::Note(pass, passId, a3, a4, a5);	// UNOFFICIAL 2026-10-27 grass sun shadows: drawn again into the near cascade (MainListHook)
				float alpha[4] = {};	// AlphaParam (c5) of NVR's grass VS: z = fade start, for the next draws' Classify
				if (SUCCEEDED(TheRenderManager->device->GetVertexShaderConstantF(5, alpha, 1)) && alpha[2] > 0.0f) {
					FadeStart = alpha[2];
					FadeSeenMin = FadeSeenMin > 0.0f ? (std::min)(FadeSeenMin, alpha[2]) : alpha[2];
					FadeSeenMax = (std::max)(FadeSeenMax, alpha[2]);
				}
				StatEarly++;
				if (kind == kAllNear) { StatAllNear++; return; }	// every tuft drawn now: no late part
				r.drawnEarly = true;
			}
			else {	// drawn whole with the game's VS (first time only): not again (until ForgetIfStale)
				gameVS = true;
				StatUnsplit++;
				NvrAgainFrames[passId - kGrassFirstId] = 0;	// UNOFFICIAL 2026-10-28: until it binds NVR's VS again (GrassListHook)
				if (LearnLogs < 40) {
					LearnLogs++;
					Logger::Log("UNOFFICIAL GrassFirst: grass pass %03X draws with the game's vertex shader %s: drawn whole after the land from now on (no grass shadows from it) until the next loading screen",
						passId, GrassShaders::LastBindName ? GrassShaders::LastBindName : "?");
				}
				return;
			}
		}
		Records.push_back(r);
	}
}

void InstallGrassFirstHooks() {
	auto isCall = [](UInt32 site) { return *(UInt8*)site == 0xE8 && site + 5 + *(SInt32*)(site + 1) == GrassFirst::kRenderBatches; };
	if (!GrassFirst::Installed) {
		Logger::Log("UNOFFICIAL GrassFirst: the render pass hook is not in (another plugin?); [Shaders.Grass.Main] DrawFirst does nothing");
		return;
	}
	if (isCall(GrassFirst::kMainListCallSite) && isCall(GrassFirst::kGrassCallSite)) {
		WriteRelCall(GrassFirst::kMainListCallSite, (UInt32)&GrassFirst::MainListHook);
		WriteRelCall(GrassFirst::kGrassCallSite, (UInt32)&GrassFirst::GrassListHook);
		Logger::Log("UNOFFICIAL GrassFirst: hooked (inactive unless [Shaders.Grass.Main] DrawFirst = true)");
	}
	else {
		GrassFirst::Installed = false;
		Logger::Log("UNOFFICIAL GrassFirst: the calls at %08X / %08X are not the game's (another plugin?); not hooked", GrassFirst::kMainListCallSite, GrassFirst::kGrassCallSite);
	}
}

// Inside AttachHooks' Detours transaction.
void AttachGrassFirstRenderPassHook() {
	NoteHookSite(GrassFirst::kRenderPassImmediately, 8, "GrassFirst");
	const UInt8* code = (const UInt8*)GrassFirst::kRenderPassImmediately;
	if (code[0] == 0x56 && code[1] == 0x8B && code[2] == 0x74 && code[3] == 0x24 && code[4] == 0x08)	// PUSH ESI; MOV ESI,[ESP+8]
		GrassFirst::Installed = DetourAttach(&(PVOID&)GrassFirst::RenderPassImmediately, &GrassFirst::RenderPassImmediatelyHook) == NO_ERROR;
}

void ClearGrassFirstInstalled() {
	GrassFirst::Installed = false;
}

// UNOFFICIAL 2026-10-27 / 2026-10-28 [Shaders.PBR.Main] GameShaderEyes: an eyeball's draw uses the game's own shaders (see SetShadersHook).
// Per draw on the device only: Before (draw hooks) notes an eye draw and puts the bound pass's game shaders on the device; OnBind does it
// again when the game binds inside that draw; After puts NVR's back. Off, or not an eye: nothing changes.
namespace GameEyes {
	static bool Active = false;
	static NiD3DPixelShaderEx* PS = nullptr;
	static NiD3DVertexShaderEx* VS = nullptr;

	static void Apply(NiD3DPixelShaderEx* ps, NiD3DVertexShaderEx* vs) {
		IDirect3DDevice9* device = TheRenderManager->device;
		const bool nvrPixel = ps && ps->ShaderHandleBackup && ps->ShaderHandle != ps->ShaderHandleBackup;
		const bool nvrVertex = vs && vs->ShaderHandleBackup && vs->ShaderHandle != vs->ShaderHandleBackup;
		PS = nvrPixel ? ps : nullptr;
		VS = nvrVertex ? vs : nullptr;
		if (PS) device->SetPixelShader((IDirect3DPixelShader9*)PS->ShaderHandleBackup);
		if (VS) device->SetVertexShader((IDirect3DVertexShader9*)VS->ShaderHandleBackup);
		static bool announced = false;
		if ((PS || VS) && !announced) {
			announced = true;
			Logger::Log("UNOFFICIAL GameShaderEyes: eyeballs drawn with the game's own shaders, per draw (first: %s + %s)",
				vs && vs->Name ? vs->Name : "?", ps && ps->Name ? ps->Name : "?");
		}
	}

	static bool Eye = false;		// this draw: an eye record is on the device
	static bool EyeAtBind = false;	// (EYE PROBE) the record went on at a bind inside the draw
	static bool EyeWanted = false;	// this draw is an eye's, with the variant on (OnBind tries again when the game binds inside it)
	// UNOFFICIAL 2026-11-09 EyeProbe (open report "eyes of default races black"): every eye-flagged draw, whatever the switches, logged once
	// per distinct pass + shader pair (at most 40 lines a session) AFTER it drew, so the line shows what the draw really used: the pass,
	// the bound pair and whether NVR's or the game's handles were on the device, the blend state, LinearScene's state, the texture set.
	static const PointShadowForward::RenderPassView* ProbePass = nullptr;
	static void ProbeLog() {
		const PointShadowForward::RenderPassView* pass = ProbePass;
		ProbePass = nullptr;
		static std::unordered_set<std::string> seen;
		if (!pass || !pass->geometry || seen.size() >= 40) return;
		IDirect3DDevice9* device = TheRenderManager->device;
		NiD3DPass* bound = *(NiD3DPass**)0x0126F74C;
		NiD3DPixelShaderEx* ps = bound ? (NiD3DPixelShaderEx*)bound->PixelShader : nullptr;
		NiD3DVertexShaderEx* vs = bound ? (NiD3DVertexShaderEx*)bound->VertexShader : nullptr;
		char key[160];
		sprintf_s(key, "%X %s %s %d %.40s %u", (unsigned)pass->passEnum, vs && vs->Name ? vs->Name : "?", ps && ps->Name ? ps->Name : "?", (int)ShaderSplit::CurrentContext,
			pass->geometry->m_pcName ? pass->geometry->m_pcName : "?", (unsigned)pass->numLights);
		if (!seen.insert(key).second) return;
		IDirect3DPixelShader9* onPS = nullptr; IDirect3DVertexShader9* onVS = nullptr;
		device->GetPixelShader(&onPS); device->GetVertexShader(&onVS);
		auto who = [](const void* on, const void* nvr, const void* game) { return !on ? "none" : on == nvr && on != game ? "NVR" : on == game ? "game" : "other"; };
		const char* psWho = ps ? who(onPS, ps->ShaderHandle, ps->ShaderHandleBackup) : "?";
		const char* vsWho = vs ? who(onVS, vs->ShaderHandle, vs->ShaderHandleBackup) : "?";
		if (onPS) onPS->Release();
		if (onVS) onVS->Release();
		DWORD blend = 0, src = 0, dst = 0, test = 0, zwrite = 0, mask = 0;
		device->GetRenderState(D3DRS_ALPHABLENDENABLE, &blend); device->GetRenderState(D3DRS_SRCBLEND, &src); device->GetRenderState(D3DRS_DESTBLEND, &dst);
		device->GetRenderState(D3DRS_ALPHATESTENABLE, &test); device->GetRenderState(D3DRS_ZWRITEENABLE, &zwrite); device->GetRenderState(D3DRS_COLORWRITEENABLE, &mask);
		NiGeometry* geometry = (NiGeometry*)pass->geometry;
		BSShaderProperty* prop = (BSShaderProperty*)geometry->GetProperty(NiProperty::kType_Shade);
		std::string textures;
		if (prop && prop->IsLightingProperty()) {
			BSShaderPPLightingProperty* lighting = (BSShaderPPLightingProperty*)prop;
			for (int i = 0; i < 6; i++) {
				const NiSourceTexture* t = lighting->ppTextures[i] ? lighting->ppTextures[i][0] : nullptr;
				textures += " [" + std::to_string(i) + "] " + (t && t->ddsPath1 ? t->ddsPath1 : "-");
			}
		}
		const char* passName = Pointers::Functions::GetPassDescription(pass->passEnum);
		Logger::Log("EYE PROBE: pass 0x%X (%s) context %d '%s'%s: eye variant %s; %s %s + %s %s; blend %lu src %lu dst %lu, alpha test %lu, z write %lu, write mask %lX; lamps %u; "
			"LinearScene live %d linear-now %d; flags %08X %08X; shader index 0x%X; textures%s", (unsigned)pass->passEnum, passName ? passName : "?",
			(int)ShaderSplit::CurrentContext, geometry->m_pcName ? geometry->m_pcName : "?", geometry->skinInstance ? " (skinned)" : "",
			Eye ? (EyeAtBind ? "on (at the bind inside the draw)" : "on (before the draw)") : EyeWanted ? "WANTED, not applied" : "off",
			vs && vs->Name ? vs->Name : "?", vsWho, ps && ps->Name ? ps->Name : "?", psWho, blend, src, dst, test, zwrite, mask, (unsigned)pass->numLights,
			LinearScene::Live ? 1 : 0, LinearScene::Linear ? 1 : 0, prop ? prop->ulFlags[0] : 0, prop ? prop->ulFlags[1] : 0, prop ? prop->uiShaderIndex : 0,
			textures.c_str());
	}

	// UNOFFICIAL 2026-11-09 the eye variant (ObjectTemplate.hlsl NVR_EYE): a record of the bound pixel shader made from the same source with
	// NVR_EYE and no shadow code, made the first time an eye draws with that shader (cached on disk under Shaders\...\Eyes\ like any record;
	// in practice one or two shaders, SLS2031 above all). Only ObjectTemplate shaders have one; nullptr = none (another template, or it did
	// not compile: those eyes keep the old way, logged once).
	static std::unordered_map<const void*, ShaderRecordPixel*> EyeRecords;
	// UNOFFICIAL 2026-11-25 fd-complete batch 4 ([Main.Main.Quality] DeferredEyes, live, test only, default false: at noon the lids and brow shadow the whole eyeball, bench 2026-11-25): the eye's LIGHTING-FREE record (the same
	// source + LAMPS_DEFERRED 2, ObjectTemplate.hlsl NVR_LIGHT_DEFERRED: no sun, lamp or beam term; the ambient and the G-buffer stay, class 9),
	// chosen when the eye's bind chose its base shader's deferred record (DeferredRenderer::BoundDeferred: the main list's span, not blended):
	// DeferredSun / DeferredLamps / FlashlightDeferred light the eyeball from the G-buffer like any non-specular object, and the eye counts as
	// drawn deferred (its added lamp passes skipped). The game's eye env pass (the shine) stays. Otherwise, or if it does not load: as before.
	static std::unordered_map<const void*, ShaderRecordPixel*> EyeDeferredRecords;
	static unsigned long long EyeDeferredDraws = 0;
	static NiD3DPixelShaderEx* EyePS = nullptr;
	static unsigned long long EyeDrawCount = 0;

	static ShaderRecordPixel* RecordFor(NiD3DPixelShaderEx* ps, bool deferred = false) {
		std::unordered_map<const void*, ShaderRecordPixel*>& records = deferred ? EyeDeferredRecords : EyeRecords;
		auto known = records.find(ps);
		if (known != records.end()) return known->second;
		ShaderRecordPixel* record = nullptr;
		ShaderCollection* family = ps->Name ? TheShaderManager->GetShaderCollection(ps->Name) : nullptr;
		if (family) {
			ShaderTemplate tmpl = family->GetTemplate(ps->Name);
			if (tmpl.Name && !strcmp(tmpl.Name, "ObjectTemplate")) {
				static D3DXMACRO eye[] = { { "NVR_EYE", "1" }, { "INTERIOR_SHADOWS", "0" }, { "SUN_CROSSFADE", "0" },
					{ "CONTACT_HARDENING", "0" }, { NULL, NULL } };
				static D3DXMACRO eyeDeferred[] = { { "LAMPS_DEFERRED", "2" }, { "NVR_EYE", "1" }, { "INTERIOR_SHADOWS", "0" }, { "SUN_CROSSFADE", "0" },
					{ "CONTACT_HARDENING", "0" }, { NULL, NULL } };
				const double start = CpuTimer::NowMs();
				record = (ShaderRecordPixel*)ShaderRecord::LoadShader(ps->Name, NULL, tmpl, deferred ? "EyesDeferred\\" : "Eyes\\", deferred ? eyeDeferred : eye);
				// its SetCT runs inside the draw, after the game bound the pass's textures: it must not empty the stages (a pixel record's
				// SetCT clears all 16 at a normal bind). The second eye drawn had no colour texture, so came out black (warm slot, 11-09).
				if (record) record->ClearSamplers = false;
				Logger::Log("UNOFFICIAL eye variant: %s %s (%.0f ms)", ps->Name, deferred ? (record ? "has its lighting-free eye record (DeferredEyes: the deferred passes light the eye)" :
					"did not load a lighting-free eye record: its eyes keep the forward eye record") : record ? "has its eye record (eyes: ambient + wrapped diffuse, offset sun shadow, no metal)" :
					"did not load an eye record: its eyes keep the old way", CpuTimer::NowMs() - start);
			}
		}
		records[ps] = record;
		return record;
	}

	// The eye record of the bound pixel shader on the device, its constants set (its own table; pinned registers are the same as the
	// shader's own record's). false: not an NVR-replaced shader, or no record.
	static bool ApplyEye(NiD3DPixelShaderEx* ps) {
		if (!ps || !ps->ShaderHandleBackup || ps->ShaderHandle == ps->ShaderHandleBackup) return false;
		// (2026-11-25 fd-complete batch 4) the lighting-free eye record when the bind chose the deferred record (DeferredEyes, see EyeDeferredRecords)
		ShaderRecordPixel* record = nullptr;
		bool deferred = false;
		if (DeferredRenderer::BoundDeferred && CapturedNormals::InSpan && DeferredRenderer::Mode() >= 2 && CapturedNormals::V2CompiledIn()) {
			static UInt32 sDefEyesRev = 0xFFFFFFFFu;
			static bool sDefEyesOn = false;
			const UInt32 rev = TheSettingManager->SettingsRevision;
			if (sDefEyesRev != rev) { sDefEyesRev = rev; sDefEyesOn = TheSettingManager->GetSettingI("Main.Main.Quality", "DeferredEyes") != 0; }
			if (sDefEyesOn) {
				record = RecordFor(ps, true);
				deferred = record && record->ShaderHandle;
			}
		}
		if (!deferred) record = RecordFor(ps);
		if (!record || !record->ShaderHandle) return false;
		record->SetCT();
		TheRenderManager->device->SetPixelShader(record->ShaderHandle);
		EyePS = ps;
		Eye = true;
		if (deferred) {	// drawn deferred: BoundDeferred stays (AfterDraw marks it, its lamp passes are skipped); no beam of its own (the pass lights it)
			if (++EyeDeferredDraws == 1) Logger::Log("UNOFFICIAL eye variant: the first eye drawn with its lighting-free record (%s)", ps->Name ? ps->Name : "?");
			CapturedNormals::EyeDrawNow = true;
			return true;
		}
		// UNOFFICIAL 2026-11-15 (full deferred renderer phase 4, docs/next/FD-SKIN-RESULTS.md "Eyes") the eye draws FORWARD with its own record (model 9,
		// a forward code: no light pass lights it), so it is not "an object drawn deferred": its added lamp passes stay (DeferredRenderer::AfterDraw
		// marks only while BoundDeferred; the bind chose the base shader's deferred record). Put back in After. Nothing while the renderer is off.
		DeferredRenderer::BoundDeferred = DeferredRenderer::BoundPlain = false;
		CapturedNormals::EyeDrawNow = true;	// UNOFFICIAL 2026-11-12 HairAndEyes (the log's counts; After clears it)
		{	// ... and what the first eye draws with the flashlight's beam on really got (4 lines a session)
			static int told = 0;
			if (told < 4 && CapturedNormals::BeamHeld) {
				UInt32 reg = 0; float sent[4] = {};
				for (UInt32 i = 0; i < record->FloatShaderValuesCount; i++)
					if (!record->FloatShaderValues[i].Name.empty() && record->FloatShaderValues[i].Name == "TESR_FlashBeam") reg = record->FloatShaderValues[i].RegisterIndex;
				if (reg) {	// (the eye's added lamp passes have no beam: only the pass with the ambient takes it)
					told++;
					TheRenderManager->device->GetPixelShaderConstantF(reg, sent, 1);
					Logger::Log("UNOFFICIAL eye variant: HairAndEyes: an eye draw with %s: the beam's reach as the shader has it %.0f (register c%u; 0 = off), main list %s, marks %s",
						ps->Name ? ps->Name : "?", sent[3], (unsigned)reg, CapturedNormals::InSpan ? "open" : "NOT open", CapturedNormals::BeamNow ? "on" : "off");
				}
			}
		}
		return true;
	}

	static void Before(const PointShadowForward::RenderPassView* pass) {
		Active = false;
		Eye = false;
		EyeWanted = false;
		EyeAtBind = false;
		ProbePass = nullptr;
		if (!pass || !pass->geometry) return;
		const BSShaderProperty* prop = static_cast<const BSShaderProperty*>(((NiGeometry*)pass->geometry)->GetProperty(NiProperty::kType_Shade));
		const bool eye = EyeMesh::Is(prop);	// (2026-12-09: the flag, or a texture under characters\eyes\)
		if (eye) ProbePass = pass;
		// UNOFFICIAL 2026-11-09 EnvProbe: env-mapped objects (BSS1 Environment_Mapping 0x80), each texture set once (at most 60 a session):
		// the flag words, the cube and mask slots, the property's floats past the textures (to find the env-map scale)
		if (prop && (prop->ulFlags[0] & 0x80) && const_cast<BSShaderProperty*>(prop)->IsLightingProperty()) {
			static std::unordered_set<const void*> seenSets;
			const BSShaderPPLightingProperty* lighting = (const BSShaderPPLightingProperty*)prop;
			const NiSourceTexture* d = lighting->ppTextures[0] ? lighting->ppTextures[0][0] : nullptr;
			if (d && seenSets.size() < 60 && seenSets.insert(d).second) {
				const NiSourceTexture* cube = lighting->ppTextures[4] ? lighting->ppTextures[4][0] : nullptr;
				const NiSourceTexture* m = lighting->ppTextures[5] ? lighting->ppTextures[5][0] : nullptr;
				const float* f = (const float*)((const char*)prop + 0xC4);
				Logger::Log("ENV PROBE: pass 0x%X '%s' flags %08X %08X (eye %d, window %d) [0] %s [4] %s [5] %s; +C4..: %g %g %g %g %g %g %g %g %g %g %g %g %g %g %g %g",
					(unsigned)pass->passEnum, pass->geometry->m_pcName ? pass->geometry->m_pcName : "?", prop->ulFlags[0], prop->ulFlags[1], eye ? 1 : 0,
					(prop->ulFlags[0] & 0x200000) ? 1 : 0, d->ddsPath1 ? d->ddsPath1 : "-", cube && cube->ddsPath1 ? cube->ddsPath1 : "-", m && m->ddsPath1 ? m->ddsPath1 : "-",
					f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[10], f[11], f[12], f[13], f[14], f[15]);
			}
		}
		if (!GameShaderEyes || !eye) return;
		NiD3DPass* bound = *(NiD3DPass**)0x0126F74C;
		// UNOFFICIAL 2026-11-09: the eye variant (EyeShaderOld false, the default). Where it has no record: the old way below.
		if (!EyeShaderOld) {
			EyeWanted = true;
			if (bound && ApplyEye((NiD3DPixelShaderEx*)bound->PixelShader)) {
				if (++EyeDrawCount == 1) Logger::Log("UNOFFICIAL eye variant: the first eye drawn with it ('%s', %s)",
					pass->geometry->m_pcName ? pass->geometry->m_pcName : "?", EyePS->Name ? EyePS->Name : "?");
				return;
			}
		}
		// UNOFFICIAL 2026-10-28: with LinearScene on, the eyes keep NVR's shader (a game shader there would turn the whole frame back to the
		// stored curve and forth again for every eye).
		if (LinearScene::Live) return;
		Active = true;
		if (bound) Apply((NiD3DPixelShaderEx*)bound->PixelShader, (NiD3DVertexShaderEx*)bound->VertexShader);
	}

	static void OnBind(NiD3DPixelShaderEx* ps, NiD3DVertexShaderEx* vs) {
		if (EyeWanted && ApplyEye(ps)) { EyeAtBind = true; return; }
		if (Active) Apply(ps, vs);
	}

	static void After() {
		if (ProbePass) ProbeLog();
		CapturedNormals::EyeDrawNow = false;
		IDirect3DDevice9* device = TheRenderManager->device;
		if (Eye) {
			// NVR's own handle back, and its record's constants (the eye record's table set them last)
			if (EyePS) {
				device->SetPixelShader(EyePS->ShaderHandle);
				DeferredRenderer::OnBind(EyePS->ShaderHandle, EyePS->Name);	// (2026-11-15) the run's own record again (see ApplyEye)
				for (int v = ShaderRecordType::Default; v <= ShaderRecordType::Interior; v++) {
					ShaderRecordPixel* own = (ShaderRecordPixel*)EyePS->ShaderProg[v];
					if (own && own->ShaderHandle == EyePS->ShaderHandle) {	// (constants only: the stages hold the game's textures for the next draws)
						const bool clear = own->ClearSamplers;
						own->ClearSamplers = false;
						own->SetCT();
						own->ClearSamplers = clear;
						break;
					}
				}
			}
			Eye = false; EyePS = nullptr;
		}
		EyeWanted = false;
		if (!Active) return;
		Active = false;
		if (PS) device->SetPixelShader(PS->ShaderHandle);
		if (VS) device->SetVertexShader(VS->ShaderHandle);
		PS = nullptr; VS = nullptr;
	}
}

// (ShaderManager::ReloadShaders, the warm slot's reloadshaders) the eye records are made again from the .hlsl on their next use
void GameEyesForgetRecords() {
	for (auto& kv : GameEyes::EyeRecords) delete kv.second;
	for (auto& kv : GameEyes::EyeDeferredRecords) delete kv.second;
	GameEyes::EyeRecords.clear();
	GameEyes::EyeDeferredRecords.clear();
}
void GameEyesForgetShader(NiD3DPixelShaderEx* pixel) {
	if (!pixel) return;
	if (auto it = GameEyes::EyeRecords.find(pixel); it != GameEyes::EyeRecords.end()) {
		delete it->second;
		GameEyes::EyeRecords.erase(it);
	}
	if (auto it = GameEyes::EyeDeferredRecords.find(pixel); it != GameEyes::EyeDeferredRecords.end()) {
		delete it->second;
		GameEyes::EyeDeferredRecords.erase(it);
	}
	if (GameEyes::EyePS == pixel) { GameEyes::EyePS = nullptr; GameEyes::Eye = false; }
	if (GameEyes::PS == pixel) { GameEyes::PS = nullptr; GameEyes::Active = false; }
}

// UNOFFICIAL 2026-11-12 HairAndEyes (core/FlashlightDeferred.h BeamBegin), for the log's counts only: a hair shader bound in the world's
// pass while the flashlight's beam is in it: in the main list (before the light pass: its draws mark their pixels) or after it (the
// game's sorted blended list, where its own blended hair, brows and beards are drawn: after the light pass).
static void HairBeamBind(NiD3DPixelShaderEx* ps) {
	if (!CapturedNormals::BeamHeld || ShaderSplit::CurrentContext != ShaderSplit::World) return;
	if (!ps || !ps->ShaderHandle || !CapturedNormals::BeamMarkers.count((IDirect3DPixelShader9*)ps->ShaderHandle)) return;
	if (CapturedNormals::InSpan) CapturedNormals::BeamHairInList++; else CapturedNormals::BeamHairAfter++;
}

void __fastcall SetShadersHook(BSShader* This, UInt32 edx, UInt32 PassIndex) {
	RestoreSkinHighlightMuteIfLeaked();
	const bool profiling = ShaderSplit::FrameProfiled;
	const double bindStart = profiling ? CpuTimer::NowMs() : 0.0;
	void* geometrySlot = *(void**)0x011F91E0;
	NiGeometry* Geometry = geometrySlot ? *(NiGeometry**)geometrySlot : nullptr;
	NiD3DPass* Pass = *reinterpret_cast<NiD3DPass**>(0x0126F74C);
	if (!Pass) { SetShaders(This, PassIndex); return; }
	NiD3DVertexShaderEx* VertexShader = static_cast<NiD3DVertexShaderEx*>(Pass->VertexShader);
	NiD3DPixelShaderEx* PixelShader = static_cast<NiD3DPixelShaderEx*>(Pass->PixelShader);
	NiDX9RenderState* renderState = TheRenderManager->renderState;
	IDirect3DVertexShader9* VertexShader2 = renderState->GetVertexShader();
	IDirect3DPixelShader9* PixelShader2 = renderState->GetPixelShader();

	// UNOFFICIAL volumetric clouds: the game's cloud layers (SKYTEX.pso) stay hidden while they draw; in the water's reflection
	// too when the clouds are drawn into it (WaterReflections), else they stay there. Set before the shader's constants are
	// uploaded below. In the reflection pass, the clouds note its target, depth buffer and camera (DrawIntoReflection).
	if (VolumetricCloudsEffect* clouds = TheShaderManager->Effects.VolumetricClouds) {
		const bool reflections = ShaderSplit::CurrentContext == ShaderSplit::Reflections;
		// UNOFFICIAL 2026-11-12 [Main.Main.Scope] Clouds: in an extra camera's picture (a picture-in-picture scope) the game's layers
		// stay: the volumetric clouds are a post effect of the main view and are never drawn there (the lens had a cloudless sky).
		const bool scopeClouds = ShaderSplit::CurrentContext == ShaderSplit::ExtraCamera && ScopeCamera::Clouds;
		clouds->Constants.Hide.x = reflections ? clouds->HideGameCloudsInReflection : scopeClouds ? 0.0f : clouds->HideGameClouds;
		if (reflections && clouds->HideGameCloudsInReflection > 0.0f) clouds->CaptureReflection(TheRenderManager->device);
	}
	if (ShaderSplit::CurrentContext == ShaderSplit::Reflections) {
		if (AuroraEffect* aurora = TheShaderManager->Effects.Aurora)
			aurora->CaptureReflection(TheRenderManager->device);
	}

	// 2026-11-03: only shaders NVR made are set up (ShaderRecord.h ShaderOwnership: Real Time Reflections' own env shaders stay its own)
	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): the two answers kept for GameShaderPairs::BeforeBind below, which asked them again
	// (MaySetUp's answer is Ours'; ShaderOwnership changes only when a shader object is made or freed, never for a pass's own bound pair
	// between here and there).
	bool vertexOurs = false, pixelOurs = false;
	if (VertexShader) {
		// (UNOFFICIAL 2026-11-12 ForceVertexConstants: as ForcePixelConstants below, round an extra camera's scene)
		vertexOurs = ShaderOwnership::MaySetUp(VertexShader, "vertex");
		if (vertexOurs) VertexShader->SetupShader(ForceVertexConstants ? nullptr : VertexShader2);
		ForceVertexConstants = false;
	}
	else
		Logger::Log("Error getting vertex shader for pass %s", Pointers::Functions::GetPassDescription(PassIndex));
	// UNOFFICIAL cloth wind: which objects drew with a vanilla vertex shader (they must not get cloth: see ClothWind.h SAFETY)
	ClothWind::NoteVertexShader(VertexShader ? VertexShader->Name : nullptr);
	GrassShaders::BoundGrassVS = VertexShader && VertexShader->Name && !memcmp(VertexShader->Name, "GRASS", 5);
	if (!GrassShaders::BoundGrassVS) GrassShaders::PendingTstgRestore = false;
	ClothWind::NoteShaders(ClothWind::PassGeometry ? ClothWind::PassGeometry : Geometry, VertexShader && VertexShader->ShaderHandleBackup && VertexShader->ShaderHandle != VertexShader->ShaderHandleBackup &&
		ClothWind::CapableName(VertexShader->Name), VertexShader ? VertexShader->Name : nullptr);
	// UNOFFICIAL 2026-11-14 phase 3 foliage (core/DeferredFoliage.h): GrassFirst's early grass opens the G-buffer span at its bind
	// (GrassShaders::SetForDraw, below); while the foliage is deferred that happens here, before the pixel shader is set up, so the first
	// early grass pass of the frame already takes its deferred record (CapturedNormals::GrassBind is idempotent: the later call finds it open).
	if (DeferredFoliage::Live && VertexShader && VertexShader->Name && !memcmp(VertexShader->Name, "GRASS", 5) && TheShaderManager->Shaders.Grass && TheShaderManager->Shaders.Grass->Enabled)
		CapturedNormals::GrassBind(TheRenderManager->device, GrassShaders::DrawPart);
	ShaderRecordPixel::Current = nullptr;
	if (PixelShader) {
		pixelOurs = ShaderOwnership::MaySetUp(PixelShader, "pixel");
		if (pixelOurs) PixelShader->SetupShader(ForcePixelConstants ? nullptr : PixelShader2);
		ForcePixelConstants = false;
		NpcCharacterMaps::ForDraw(TheRenderManager->device, (const NiAVObject*)(ClothWind::PassGeometry ? ClothWind::PassGeometry : Geometry), ShaderSplit::CurrentContext == ShaderSplit::World, true);	// UNOFFICIAL 2026-11-08 CharacterShadowMapNpcs
	} else
		Logger::Log("Error getting pixel shader for pass %s", Pointers::Functions::GetPassDescription(PassIndex));
	// UNOFFICIAL 2026-10-22 MarkShaders (test only, [Shaders.PBR.Main] MarkShadersTo > 0): the vertex + pixel shader pairs the game draws with,
	// each pair once (first 120), with whether NVR replaced each.
	if (MarkShadersTo > 0 && VertexShader && PixelShader) {
		static std::unordered_set<std::string> pairs;
		if (pairs.size() < 120) {
			std::string key = std::string(VertexShader->Name ? VertexShader->Name : "?") + " + " + (PixelShader->Name ? PixelShader->Name : "?");
			if (pairs.insert(key).second)
				Logger::Log("MarkShaders: pair %s (pass %s) vs %s ps %s", key.c_str(), Pointers::Functions::GetPassDescription(PassIndex),
					VertexShader->ShaderHandle != VertexShader->ShaderHandleBackup ? "NVR" : "game", PixelShader->ShaderHandle != PixelShader->ShaderHandleBackup ? "NVR" : "game");
		}
	}
	ReflMaterial::OnShadersBound(TheRenderManager->device);	// UNOFFICIAL 2026-10-21 MaterialAware reflections: alpha writes for a flagged pass
	RtHairTint::NoteBind(PixelShader ? PixelShader->Name : nullptr);	// UNOFFICIAL 2026-11-07 perf-mirrorfix: a hair shader bound (its tint for the RT scene)
	if (TheShaderManager->Shaders.Grass) TheShaderManager->Shaders.Grass->SetForDraw(VertexShader, PixelShader);	// UNOFFICIAL 2026-10-17 grass lighting fix
	TerrainProbe::LastPixel = PixelShader ? PixelShader->Name : nullptr;	// UNOFFICIAL 2026-10-17 terrain study, diagnostic
	TerrainProbe::LastVertex = VertexShader ? VertexShader->Name : nullptr;
#if NVR_TEST_TOOLS
	LampsInOnePass::Census::OnBind(PassIndex, PixelShader ? PixelShader->Name : nullptr, VertexShader ? VertexShader->Name : nullptr);	// UNOFFICIAL, diagnostic
#endif
	// Diagnostic (P57): the water reflection with the game's own shaders. NVR's replacements take constants made for
	// the main camera; the reflection camera sits mirrored below the water. SetupShader picks the handle the game
	// binds next, so switching it here keeps the game's state tracking right; the next bind picks NVR's again.
	if (TheSettingManager->SettingsMain.Main.GameShadersInReflections && ShaderSplit::CurrentContext == ShaderSplit::Reflections) {
		if (VertexShader && VertexShader->ShaderHandleBackup) VertexShader->ShaderHandle = (IDirect3DVertexShader9*)VertexShader->ShaderHandleBackup;
		if (PixelShader && PixelShader->ShaderHandleBackup) PixelShader->ShaderHandle = (IDirect3DPixelShader9*)PixelShader->ShaderHandleBackup;
	}
	// UNOFFICIAL 2026-11-12 [Main.Main.Scope] Shaders 2 / Water 1 (core/ScopeCamera.h): in an extra camera's picture (a picture-in-picture
	// scope) every draw (Shaders 2: the cheapest picture), or the water's alone (Water 1: this mod's water shaders read the main view's
	// depth and reflection by screen position, which is not the picture's), takes the game's own pair, by the same switch as the
	// reflection's above (the next bind picks this mod's again). The water shader binds are counted for the Scope WATER log line.
	if (ShaderSplit::CurrentContext == ShaderSplit::ExtraCamera) {
		const bool water = PixelShader && PixelShader->Name && !strncmp(PixelShader->Name, "WATER", 5);
		if (water && !ScopeCamera::NonScope) {
			ScopeCamera::WaterBinds++;
			if (PixelShader->ShaderHandleBackup && PixelShader->ShaderHandle != PixelShader->ShaderHandleBackup && !ScopeCamera::GameShaders && !ScopeCamera::GameWater) ScopeCamera::WaterBindsOurs++;
		}
		if (ScopeCamera::GameShaders || (ScopeCamera::GameWater && water)) {
			if (VertexShader && VertexShader->ShaderHandleBackup) VertexShader->ShaderHandle = (IDirect3DVertexShader9*)VertexShader->ShaderHandleBackup;
			if (PixelShader && PixelShader->ShaderHandleBackup) PixelShader->ShaderHandle = (IDirect3DPixelShader9*)PixelShader->ShaderHandleBackup;
		}
	}
	// UNOFFICIAL 2026-10-27 race menu face (tester report): skin drawn outside the world scene, first person and reflections --
	// the character creation menu's head (its own camera, lights and picture; no world scene is drawn while it is open) and
	// other 3D menu views -- gets the game's own skin shaders. NVR's skin shaders take the world camera's shadow, sky and lamp
	// data, which do not belong to that picture: the face came out invisible outdoors (Novac) and yellow indoors (Doc Mitchell's).
	// UNOFFICIAL 2026-11-12 [Main.Main.Scope] Skin (core/ScopeCamera.h): not in an extra camera's picture of the world while its constants
	// are that camera's (OwnCamera): the world's shadow, sky and lamp data do belong to that picture, so its skin takes this mod's skin
	// shaders like the world's (no screen-space blur there: its targets are bound in the world scene only, as for the first-person arms).
	if (ShaderSplit::NotAPass() && !(ShaderSplit::CurrentContext == ShaderSplit::ExtraCamera && ScopeCamera::OurSkin) && PixelShader && PixelShader->Name && !strncmp(PixelShader->Name, "SKIN", 4)) {
		static bool announced = false;
		const bool nvrPixel = PixelShader->ShaderHandleBackup && PixelShader->ShaderHandle != PixelShader->ShaderHandleBackup;
		const bool nvrVertex = VertexShader && VertexShader->Name && !strncmp(VertexShader->Name, "SKIN", 4) &&
			VertexShader->ShaderHandleBackup && VertexShader->ShaderHandle != VertexShader->ShaderHandleBackup;
		if (nvrPixel) PixelShader->ShaderHandle = (IDirect3DPixelShader9*)PixelShader->ShaderHandleBackup;
		if (nvrVertex) VertexShader->ShaderHandle = (IDirect3DVertexShader9*)VertexShader->ShaderHandleBackup;
		if ((nvrPixel || nvrVertex) && !announced) {
			announced = true;
			Logger::Log("UNOFFICIAL skin outside the world scene (%s + %s, e.g. the character creation menu): drawn with the game's own skin shaders",
				VertexShader && VertexShader->Name ? VertexShader->Name : "?", PixelShader->Name);
		}
	}
	// UNOFFICIAL 2026-11-09 [Shaders.PBR.Main] GameShadersInMenus (generalized 2026-11-21 across all 3D menus & minigames):
	// 3D menus (Blackjack, Roulette, SlotMachine, Caravan, Lockpick, Surgery, RaceSex, CharGen, Terminals, etc.) draw with their
	// own camera and menu-local lights outside the world scene (Menu3DGuard::Depth > 0 or Outside while in a 3D menu, Pip-Boy excluded).
	// NVR's shaders use the world's lamp table, sun shadow and linear lighting, turning 3D menu meshes dark or black. Everything
	// drawn in a 3D menu takes the game's own shaders as a pair, while the world behind live/transparent menus keeps full PBR/Deferred,
	// and ImageSpace (tonemapper IS*) / Sky / Water / Grass draws are never swapped.
	auto isNonMenuShader = [](const char* name) {
		return name && (!strncmp(name, "IS", 2) || !strncmp(name, "SKY", 3) ||
			!strncmp(name, "WATER", 5) || !strncmp(name, "GRASS", 5));
	};
	bool menuSwap;
	if (!LeanHooks::On) {
	const bool menu3DOpen = (TheShaderManager && (TheShaderManager->GameState.FaceMenuIsOn || TheShaderManager->GameState.OverlayIsOn)) ||
		(InterfaceManager && (InterfaceManager->IsOpen(Menu::kMenuType_LockPick) ||
		 InterfaceManager->IsOpen(Menu::kMenuType_Computers) ||
		 InterfaceManager->IsOpen(Menu::kMenuType_Hacking)));
	const bool inMenu3D = gInImageSpaceDepth == 0 && (gMenu3DDepth > 0 ||
		(ShaderSplit::CurrentContext == ShaderSplit::Outside && menu3DOpen &&
		 (!InterfaceManager || !InterfaceManager->IsPipBoyOpen())));
	const bool nonMenuShader = isNonMenuShader(PixelShader ? PixelShader->Name : nullptr) ||
		isNonMenuShader(VertexShader ? VertexShader->Name : nullptr);
	menuSwap = GameShadersInMenus && inMenu3D && !nonMenuShader;
	}
	else {
		// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x, bind-name-flags-and-handle-sets (a)): the same test, each part asked only when the
		// ones before leave it open (every part is a plain read: the menu stack, the game state, the shaders' names), so a world bind no
		// longer scans the menu stack three times and the names eight times.
		auto menu3DOpen = [&]() {
			return (TheShaderManager && (TheShaderManager->GameState.FaceMenuIsOn || TheShaderManager->GameState.OverlayIsOn)) ||
				(InterfaceManager && (InterfaceManager->IsOpen(Menu::kMenuType_LockPick) ||
				 InterfaceManager->IsOpen(Menu::kMenuType_Computers) ||
				 InterfaceManager->IsOpen(Menu::kMenuType_Hacking)));
		};
		menuSwap = GameShadersInMenus && gInImageSpaceDepth == 0 && (gMenu3DDepth > 0 ||
			(ShaderSplit::CurrentContext == ShaderSplit::Outside && menu3DOpen() && (!InterfaceManager || !InterfaceManager->IsPipBoyOpen()))) &&
			!(isNonMenuShader(PixelShader ? PixelShader->Name : nullptr) || isNonMenuShader(VertexShader ? VertexShader->Name : nullptr));
	}
	if (menuSwap) {
		const bool nvrPixel = PixelShader && PixelShader->ShaderHandleBackup && PixelShader->ShaderHandle != PixelShader->ShaderHandleBackup;
		const bool nvrVertex = VertexShader && VertexShader->ShaderHandleBackup && VertexShader->ShaderHandle != VertexShader->ShaderHandleBackup;
		if (nvrPixel) PixelShader->ShaderHandle = (IDirect3DPixelShader9*)PixelShader->ShaderHandleBackup;
		if (nvrVertex) VertexShader->ShaderHandle = (IDirect3DVertexShader9*)VertexShader->ShaderHandleBackup;
		static bool announcedMenu = false;
		if ((nvrPixel || nvrVertex) && !announcedMenu) {
			announcedMenu = true;
			Logger::Log("UNOFFICIAL GameShadersInMenus: 3D menu view drawn with the game's own shaders (first: %s + %s, context %u, menu3D %ld, top menu 0x%X)",
				VertexShader && VertexShader->Name ? VertexShader->Name : "?", PixelShader && PixelShader->Name ? PixelShader->Name : "?",
				(unsigned)ShaderSplit::CurrentContext, (long)gMenu3DDepth, InterfaceManager ? (unsigned)InterfaceManager->menuStack[0] : 0u);
		}
	}
	// UNOFFICIAL 2026-11-12 [Main.Main.Scope] KeepOverlayBlack (core/ScopeOverlay.h; user: "the game's base scope texture seems to get lightened by
	// our effects on the edges ... It's supposed to be black but it looks almost grey"): the game draws its scope overlay (a 3D model under
	// HUDMainMenu::spScopeModel) after the whole effect chain, so no post effect touches it. The grey was the mod's OBJECT shaders on the
	// overlay's one lit quad (New Vegas' reticle scopes: the black mask round the lens, with the reticle): they add highlights and the sky's
	// reflection by the normal map's gloss channel (highest at the quad's edges), made for the world camera, where the game's own shader
	// leaves a black texture black. Every draw of that model takes the game's own pair, as the menu's 3D view above (the next bind picks the
	// mod's again). Asked only outside the world / first-person / reflection passes, and the model is walked only while the game says the
	// scope is up. B42 Optics' lens is drawn in the first-person pass: untouched. false = the mod's shaders there, as before.
	if (ScopeOverlay::KeepBlack && ShaderSplit::CurrentContext == ShaderSplit::Outside && ScopeOverlay::InDraw(Geometry)) {
		const bool nvrPixel = PixelShader && PixelShader->ShaderHandleBackup && PixelShader->ShaderHandle != PixelShader->ShaderHandleBackup;
		const bool nvrVertex = VertexShader && VertexShader->ShaderHandleBackup && VertexShader->ShaderHandle != VertexShader->ShaderHandleBackup;
		if (nvrPixel) PixelShader->ShaderHandle = (IDirect3DPixelShader9*)PixelShader->ShaderHandleBackup;
		if (nvrVertex) VertexShader->ShaderHandle = (IDirect3DVertexShader9*)VertexShader->ShaderHandleBackup;
		ScopeOverlay::Note(nvrPixel || nvrVertex, VertexShader ? VertexShader->Name : nullptr, PixelShader ? PixelShader->Name : nullptr);
	}
	// UNOFFICIAL 2026-10-27 [Shaders.PBR.Main] GameShaderEyes (user: "pbr seems to apply to eyeballs and can darken them in some areas. it
	// looks a bit odd. can we skip eyeballs?"): an eyeball is a small sphere, and NVR's object shaders light it as one -- the sun's and the
	// lamps' falloff across it, its own sun shadow and the eyelids' -- so half of each eye went dark, where the game's own shader keeps it
	// evenly bright with its environment map. The game marks its eye meshes (Eye_Environment_Mapping, BSSP flag 17): those draw with the
	// game's own shaders, as the race menu's face above (the next bind picks NVR's again). Off: NVR's shaders, as before.
	// 2026-10-28 (user: "pbr will pop in and out on a couple objects when im turning while standing still"; PbrPopLog + LinearSceneCensus,
	// Freeside: road pieces and walls switching 0 <-> 1 lamp were drawn with the GAME's SLS2011 / SLS2000 ~30 times a frame): the swap above
	// changed the shared shader object, and the game binds once for a whole run of one pass kind, so every object after an eye in that run
	// (roads, walls, windows) was drawn with the game's flat shader too, depending on what was on screen. Now only the eye's own draw gets the
	// game's shaders on the device (GameEyes::Before / OnBind / After, the draw hooks below); the shader objects keep NVR's.
	// UNOFFICIAL lit particles (Shaders.Particles): the NOLIGHT replacements are shader model 3, and D3D9 cannot pair a
	// 3.0 shader with the game's 2.x one. Where only one side of a NOLIGHT draw has a replacement -- NOLIGHTTEXVC.pso
	// behind the game's glow/muzzle-flash vertex shaders, or NOLIGHT016/017.vso in front of the flame/spark pixel
	// shader -- the draw gets the game's own pair. Skipped entirely while the collection is off.
	// (2026-11-05 soft particles: every NOLIGHT shader has a replacement but the skinned NOLIGHT008-015.vso, so those are the draws left here.)
	if (VertexShader && PixelShader && TheShaderManager->Shaders.Particles && TheShaderManager->Shaders.Particles->Enabled) {
		const bool nvrVertex = VertexShader->ShaderHandleBackup && VertexShader->ShaderHandle != VertexShader->ShaderHandleBackup;
		const bool nvrPixel = PixelShader->ShaderHandleBackup && PixelShader->ShaderHandle != PixelShader->ShaderHandleBackup;
		auto particleFamily = [](const char* name) { return name && (!strncmp(name, "NOLIGHT", 7) || !strncmp(name, "GDECAL", 6)); };
		const bool family = particleFamily(VertexShader->Name) || particleFamily(PixelShader->Name);
		// The first-person pass (the player's own muzzle flash, Pip-Boy glow) always gets the game's pair.
		if (family && ShaderSplit::CurrentContext == ShaderSplit::FirstPerson) {
			if (nvrVertex) VertexShader->ShaderHandle = (IDirect3DVertexShader9*)VertexShader->ShaderHandleBackup;
			if (nvrPixel) PixelShader->ShaderHandle = (IDirect3DPixelShader9*)PixelShader->ShaderHandleBackup;
		}
		else if (nvrVertex != nvrPixel && family) {
			if (nvrVertex) VertexShader->ShaderHandle = (IDirect3DVertexShader9*)VertexShader->ShaderHandleBackup;
			else PixelShader->ShaderHandle = (IDirect3DPixelShader9*)PixelShader->ShaderHandleBackup;
		}
	}
#if NVR_TEST_TOOLS
	if (FrameRecorder::Active()) {	// UNOFFICIAL, test only: the recorded frame's shader names (FrameRecorder.h)
		char name[160];
		if (VertexShader && VertexShader->ShaderHandle) {
			sprintf_s(name, "%s %s", VertexShader->Name ? VertexShader->Name : "?", (void*)VertexShader->ShaderHandle != (void*)VertexShader->ShaderHandleBackup ? "(NVR)" : "(vanilla)");
			FrameRecorder::NameShader(VertexShader->ShaderHandle, name);
		}
		if (PixelShader && PixelShader->ShaderHandle) {
			sprintf_s(name, "%s %s", PixelShader->Name ? PixelShader->Name : "?", (void*)PixelShader->ShaderHandle != (void*)PixelShader->ShaderHandleBackup ? "(NVR)" : "(vanilla)");
			FrameRecorder::NameShader(PixelShader->ShaderHandle, name);
		}
	}
#endif
	ShaderSplit::OnBind(PixelShader, PixelShader2, bindStart);
	if (ShaderSplit::CurrentContext == ShaderSplit::World) TerrainShaders::NoteWorldBind();	// UNOFFICIAL terrain blending diagnostic
	ReflectionProbe::OnBind(Geometry, PixelShader ? PixelShader->Name : nullptr, VertexShader ? VertexShader->Name : nullptr);

	// trace pipeline active shaders
	const auto& develop = TheSettingManager->SettingsMain.Develop;
	if (develop.DebugMode && !InterfaceManager->IsActive(Menu::MenuType::kMenuType_Console) && Global->OnKeyDown(develop.TraceShaders)
		&& Geometry && VertexShader && PixelShader) {
		// (2026-11-17: no fixed buffer: the object's name comes from a mesh file and has no length limit)
		Logger::Log("Pass %i %s, %s (%s %s)%s%s", PassIndex, Pointers::Functions::GetPassDescription(PassIndex), Geometry->m_pcName ? Geometry->m_pcName : "",
			VertexShader->Name, PixelShader->Name, VertexShader->ShaderHandle == VertexShader->ShaderHandleBackup ? " - Vertex: vanilla" : "",
			PixelShader->ShaderHandle == PixelShader->ShaderHandleBackup ? " - Pixel: vanilla" : "");
		InterfaceManager->ShowMessage("Shaders Traced");
		//DWNode::AddNode(Name, Geometry->m_parent, Geometry);
	}
	FlashlightLamp::OnBind(PixelShader ? PixelShader->ShaderHandle : nullptr);	// UNOFFICIAL 2026-11-04 its c28-c30 only for a shader that reads them
	EnvLightFade::OnBind(PixelShader ? PixelShader->Name : nullptr);	// UNOFFICIAL: prevent stale c28 from leaking into SLS2057/SLS2058 when EnvLightFade is inactive
	// UNOFFICIAL 2026-11-13 [Main.Main.Misc] GameShaderPairCheck / GameShaderPairRepair (core/GameShaderPairs.h): a pair with a half that is
	// not this mod's, whose pixel shader reads coordinates its vertex shader does not write (loose shader files of two other mods), is named
	// once in the log; with the repair on it is bound as a pair that fits, for the length of the game's bind.
	GameShaderPairs::BeforeBind(VertexShader, PixelShader, LeanHooks::On ? (vertexOurs && pixelOurs ? 1 : 0) : -1);	// (2026-11-30 LeanHooks: the answers above)
	DeferredTransparents::BeforeBind(ShaderSplit::CurrentContext == ShaderSplit::World);	// UNOFFICIAL 2026-11-15 DeferredTransparents: the bind's context, for SetupShader
	SetShaders(This, PassIndex);
	GameShaderPairs::AfterBind(VertexShader, PixelShader);
	IDirect3DVertexShader9* const boundVS = GameShaderPairs::BoundVertex ? GameShaderPairs::BoundVertex : (VertexShader ? VertexShader->ShaderHandle : nullptr);
	IDirect3DPixelShader9* const boundPS = GameShaderPairs::BoundPixel ? GameShaderPairs::BoundPixel : (PixelShader ? PixelShader->ShaderHandle : nullptr);
	FlashlightLamp::NoteBind(PixelShader ? PixelShader->Name : "", PixelShader && boundPS == (IDirect3DPixelShader9*)PixelShader->ShaderHandleBackup,
		VertexShader ? VertexShader->Name : "", VertexShader && boundVS == (IDirect3DVertexShader9*)VertexShader->ShaderHandleBackup, GameShaderPairs::BoundNote);	// UNOFFICIAL 2026-11-13 (the FLASHLAMP look: the pair this pass draws with)
	HairBeamBind(PixelShader);	// UNOFFICIAL 2026-11-12 HairAndEyes: the log's counts
	GameEyes::OnBind(PixelShader, VertexShader);	// UNOFFICIAL GameShaderEyes: inside an eye's draw, the game's shaders on the device (see above)
	MaterialRulesDraw::AfterBind();	// UNOFFICIAL material rules: this object's class again over the bind's "no rule"
	RmaosDraw::AfterBind();	// UNOFFICIAL 2026-11-19: re-bind stage 2 _rmaos / _m texture if the shader bind touched it
	if (ShaderRecordPixel::Current && ShaderRecordPixel::Current->IsLand) RmaosDraw::EnvData::CacheValid = false;
	ReflectionProbe::AfterBind();  // UNOFFICIAL ReflectionClipFix: the clip plane re-issued once the pass's shaders are bound
	HandBlood::SetForDraw();	// UNOFFICIAL: blood on the first-person weapon and gloves
	// HUD_RAIN_ON = 0 in SM 3.0 templates: per-pixel raindrops are handled in deferred passes (HudRainWorld + GearWeather).
	if (TheShaderManager->Shaders.Puddles) TheShaderManager->Shaders.Puddles->SetDrawConstants(ShaderSplit::CurrentContext == ShaderSplit::FirstPerson || (Geometry && Geometry->skinInstance));	// UNOFFICIAL 2026-11-12: no standing water on the first-person model or skinned meshes (actors)
	LampScissor::OnBind(PixelShader, ShaderSplit::CurrentContext == ShaderSplit::World);	// UNOFFICIAL LampScissor
	HiddenObjectCulling::OnBind(PixelShader);	// UNOFFICIAL HiddenObjectCulling: only lamp-only passes may be skipped
	// UNOFFICIAL interior forward point-light shadows: the draw's lamps and their cube maps (PointShadowForward.h).
	PointShadowForward::LastVertexShaderName = VertexShader ? VertexShader->Name : nullptr;	// AimProbe (LogLamps)
	PointShadowForward::LastVertexShaderNvr = VertexShader && VertexShader->ShaderHandleBackup && boundVS != VertexShader->ShaderHandleBackup;
	PointShadowForward::LastPixelShaderNvr = PixelShader && PixelShader->ShaderHandleBackup && boundPS != PixelShader->ShaderHandleBackup;
	FoldHighlights::OnBind(PixelShader ? PixelShader->Name : nullptr, PointShadowForward::LastPixelShaderNvr, PassIndex);	// UNOFFICIAL FoldHighlights
	if (GBufferCensus::Mode) GBufferCensus::OnBind(boundPS, PixelShader ? PixelShader->Name : nullptr, PointShadowForward::LastPixelShaderNvr);	// UNOFFICIAL 2026-11-14 GBufferCensus (test only)
#if NVR_TEST_TOOLS
	CasterView::OnBind(TheRenderManager->device);	// UNOFFICIAL 2026-10-28, diagnostic
#endif
	PointShadowForward::SetForDraw(PixelShader, ShaderSplit::WorldOrScope(),	// (UNOFFICIAL 2026-11-12 [Main.Main.Scope] OwnCamera: lamp shadows in a scope's picture too)
		ShaderSplit::CurrentContext == ShaderSplit::FirstPerson,
		PixelShader && PointShadowForward::LastPixelShaderNvr && ManyLamps::IsOurs(PixelShader->Name) && ManyLamps::Active() ?
			ManyLamps::Steady(*(const PointShadowForward::RenderPassView**)0x011F91E0) : nullptr);	// UNOFFICIAL 2026-10-31 SteadyLampShadows
	LandLamps::OnBind(PixelShader ? PixelShader->Name : nullptr, PointShadowForward::LastPixelShaderNvr);	// UNOFFICIAL 2026-10-30 LandAllLamps
	ManyLamps::OnBind(PixelShader ? PixelShader->Name : nullptr, PointShadowForward::LastPixelShaderNvr, ShaderSplit::CurrentContext == ShaderSplit::FirstPerson, ShaderSplit::CurrentContext == ShaderSplit::World);	// UNOFFICIAL 2026-10-27 ManyLampsOnePass: the run's first object
	DeferredSun::OnBind(boundPS);	// UNOFFICIAL 2026-11-14 DeferredSun: counts the lighting-free binds of the span
	DeferredLamps::OnBind(boundPS);	// UNOFFICIAL 2026-10-31 DeferredLamps: counts the deferred binds, reads the frame globals once
	DeferredRenderer::OnBind(boundPS, PixelShader ? PixelShader->Name : nullptr);	// UNOFFICIAL 2026-11-14 full deferred renderer: is a deferred record bound
	if (GameEyes::Eye) DeferredRenderer::BoundDeferred = DeferredRenderer::BoundPlain = false;	// UNOFFICIAL 2026-11-15: an eye's bind inside its draw: the eye record is forward (GameEyes::ApplyEye)
	DeferredTransparents::OnBind(boundPS);	// UNOFFICIAL 2026-11-15 a forward+ record: the table, the atlas, c180 / c181 (after the others' binds)
	ScopeSunShadows::ForDraw(*(const PointShadowForward::RenderPassView**)0x011F91E0);	// UNOFFICIAL ScopeFix outdoors
	OnePassDepth::Reapply(TheRenderManager->device);	// UNOFFICIAL LampsDepthFirst: a bind inside a depth-only draw keeps the depth-only shader
#if NVR_TEST_TOOLS
	SettingShots::Land::OnBind(TheRenderManager->device, PixelShader ? PixelShader->Name : nullptr, ShaderSplit::CurrentContext == ShaderSplit::World);	// UNOFFICIAL 2026-10-30, test only: 'landflicker' mask
#endif
	if (profiling) ShaderSplit::EndBind(bindStart);
	if (DeepProbe::Active()) {
		DeepProbe::NoteShaderBind(
			PixelShader ? (const void*)PixelShader : (const void*)boundPS,
			PixelShader && PixelShader->Name ? PixelShader->Name : "(none)",
			VertexShader && VertexShader->Name ? VertexShader->Name : "(none)",
			boundPS && PixelShader && boundPS != (IDirect3DPixelShader9*)PixelShader->ShaderHandleBackup,
			boundVS && VertexShader && boundVS != (IDirect3DVertexShader9*)VertexShader->ShaderHandleBackup,
			(int)ShaderSplit::CurrentContext, Geometry, ShaderSplit::LastBindDurationMs);
	}

}

// UNOFFICIAL interior forward shadows: called once per object, only from BSBatchRenderer::RenderPassImmediately, after it
// bound the shaders (when the pass type or shader changed). Each object gets its own lamps (PointShadowForward.h).
// Hooked only while [Shaders.ShadowsInteriors.Forward] Enabled was on at startup (Hooks.cpp).
void(__cdecl* RenderPassStandard)(void*, UInt32, UInt32, UInt32) = (void(__cdecl*)(void*, UInt32, UInt32, UInt32))Hooks::RenderPassStandard;
void(__cdecl* RenderPassSkinned)(void*, UInt32, UInt32, UInt32) = (void(__cdecl*)(void*, UInt32, UInt32, UInt32))Hooks::RenderPassSkinned;

// UNOFFICIAL ScopeFix outdoors ([Shaders.ShadowsInteriors.Forward] ScopeFix): the object and terrain shaders' sun shadows
// (GetSunShadow) rebuild positions with the main camera's matrices, so B42 Optics' lens and its scope picture (the world
// drawn by another camera into a small square texture, JIP's ProjectExtraCamera, outside the game's passes) got the main
// view's shadow pattern laid over them. For those draws the forward path's own off switch, TESR_ShadowForwardData.x (c133,
// pinned in Shadow.hlsl, which only NVR's shaders read: the game's use nothing above c97), is written straight to the
// device; the next other draw gets the real value back. The picture is recognised by its size (not the screen's, not the
// water reflection), and only while a B42 lens was drawn in the last two frames: without B42 Optics nothing changes.
namespace ScopeSunShadows {
	static bool Overridden = false;
	static unsigned LensFrame = 0;		// PointShadowForward::Frame when a B42 lens was last drawn
	static bool Announced = false;
	static unsigned LensLogs = 0;

	// ScopeScene::Draw, when an extra camera's scene ends: its last draw may have left the off switch on the device.
	static void Reset() {
		ShadowsExteriorEffect* shadows = TheShaderManager->Effects.ShadowsExteriors;
		if (!Overridden || !shadows) return;
		TheRenderManager->device->SetPixelShaderConstantF(133, (const float*)&shadows->Constants.ForwardData, 1);
		Overridden = false;
	}

	static void ForDraw(const PointShadowForward::RenderPassView* pass) {
		ShadowsExteriorEffect* shadows = TheShaderManager->Effects.ShadowsExteriors;
		if (!shadows) return;
		bool suppress = false;
		if (PointShadowForward::ScopeFix && TheShaderManager->GameState.isExterior) {
			const unsigned char context = ShaderSplit::CurrentContext;
			if (context == ShaderSplit::FirstPerson) {
				suppress = PointShadowForward::IsLens(pass);
				if (suppress) LensFrame = PointShadowForward::Frame;
				// UNOFFICIAL 2026-11-12 (the open question of a reactive mask for the lens, core/ScopeCamera.h report): how the lens shapes are
				// drawn, said for the first four draws. A shape that writes depth is inside the first-person depth mask, which FSR / DLSS
				// already take as rendered ([Shaders.TAA.FSR] WeaponReactive, [Shaders.TAA.DLSS] WeaponMask).
				if (suppress && LensLogs < 4 && pass && pass->geometry) {
					LensLogs++;
					DWORD zwrite = 0, blend = 0, ztest = 0;
					TheRenderManager->device->GetRenderState(D3DRS_ZWRITEENABLE, &zwrite);
					TheRenderManager->device->GetRenderState(D3DRS_ALPHABLENDENABLE, &blend);
					TheRenderManager->device->GetRenderState(D3DRS_ZENABLE, &ztest);
					Logger::Log("UNOFFICIAL Scope lens: the B42 lens shape '%s' (pass %03X) is drawn in the first-person pass with depth test %s, depth write %s, alpha blending %s.",
						pass->geometry->m_pcName ? pass->geometry->m_pcName : "?", (unsigned)pass->passEnum, ztest ? "on" : "off", zwrite ? "on" : "off", blend ? "on" : "off");
				}
			}
			else if (context == ShaderSplit::ExtraCamera) {
				// UNOFFICIAL 2026-11-12 [Main.Main.Scope] Detect / OwnCamera (core/ScopeCamera.h): the picture is known exactly (ScopeScene
				// below), from its first frame on and without waiting for a lens draw. With its own camera's constants the shaders rebuild
				// the right positions and the cascades are moved to its camera: the sun shadows stay ON. Without (OwnCamera false, or the
				// game's shaders): off there, as before.
				suppress = !ScopeCamera::Shadows;
				if (suppress && !Announced) {
					Announced = true;
					Logger::Log("UNOFFICIAL ScopeFix: the scope picture (an extra camera's scene) is drawn without sun shadows ([Main.Main.Scope] OwnCamera is off or not in effect).");
				}
			}
			// (while the hooks see the scope's scene, the size guess below is not used: the scene's own context answers above. Detect off, or
			// no such scene seen in the last frames: the guess, as before)
			else if (!ScopeCamera::Exact() && context != ShaderSplit::Reflections && LensFrame && PointShadowForward::Frame - LensFrame <= 2) {
				const D3DVIEWPORT9& port = TheRenderManager->m_kD3DPort;
				if (!TAAEffect::IsWorldViewport(port)) {	// UNOFFICIAL 2026-10-27: RenderScale's world viewport is the world's too
					suppress = true;
					if (!Announced) {
						Announced = true;
						Logger::Log("UNOFFICIAL ScopeFix: the B42 Optics scope picture (%ux%u) is drawn without sun shadows.",
							(unsigned)port.Width, (unsigned)port.Height);
					}
				}
			}
		}
		if (suppress) {
			D3DXVECTOR4 value = shadows->Constants.ForwardData;
			value.x = 1.0f;
			TheRenderManager->device->SetPixelShaderConstantF(133, (const float*)&value, 1);
			Overridden = true;
		}
		else if (Overridden) {
			TheRenderManager->device->SetPixelShaderConstantF(133, (const float*)&shadows->Constants.ForwardData, 1);
			Overridden = false;
		}
	}
}

// UNOFFICIAL 2026-11-12 [Main.Main.Scope] (core/ScopeCamera.h has the whole story): the picture-in-picture scope's scene, recognised at
// the two game functions a plugin draws it with (JIP LN's ProjectExtraCamera for B42 Optics), both __cdecl, checked in the machine code
// of FalloutNV 1.4.0.525:
//  - BSShaderUtil::AccumulateScene 0x00B6BEE0 (camera, scene, culling process): walks the scene for the camera;
//  - BSShaderUtil::RenderScene 0x00B6C0D0 (camera, accumulator, unused): makes the camera current (NiRenderer::SetCurrentCamera
//    0x004E9BB0) and draws what was accumulated.
// The game calls both itself (the world's own scene, the screen splatter, menus' 3D views, cube maps): those calls come from inside
// FalloutNV.exe and end here at one compare each. A call from a plugin (return address outside the exe) with a camera that is not the
// world's, over the world's own scene graph, is an extra camera's picture of the world: AccumulateSceneHook notes its camera, and the
// RenderScene call that follows with the same camera is drawn inside ShaderSplit::ExtraCamera, with that camera's constants
// (OwnCamera), the cheap switches (Shaders), the "Scope scene" timers and, after its last draw, the fog (PostEffects).
// Installed inside AttachHooks' Detours transaction while Detect is on at startup; Detect off later = both pass straight through.
namespace ScopeScene {
	typedef void (__cdecl* AccumulateSceneFn)(NiCamera*, NiAVObject*, void*, UInt32);
	typedef void (__cdecl* RenderSceneFn)(NiCamera*, void*, UInt32);
	static AccumulateSceneFn AccumulateSceneNext = (AccumulateSceneFn)Hooks::AccumulateScene;
	static RenderSceneFn RenderSceneNext = (RenderSceneFn)Hooks::RenderScene;
	static unsigned DetectLogs = 0, OtherSceneLogs = 0;
	static UInt32 LoggedSignature = 0;

	// The scene a plugin walks is the world's: the world's ShadowSceneNode itself, a node above it or one below it.
	static bool WorldRooted(const NiAVObject* scene) {
		const NiAVObject* world = (const NiAVObject*)BSShaderManager::GetShadowSceneNode(BSShaderManager::BSSM_SSN_WORLD);
		if (!scene || !world) return false;
		const NiAVObject* node = world;
		for (int depth = 0; node && depth < 8; depth++, node = node->m_parent) if (node == scene) return true;
		node = scene->m_parent;
		for (int depth = 0; node && depth < 16; depth++, node = node->m_parent) if (node == world) return true;
		return false;
	}

	static void NotePlugin(NiCamera* camera, NiAVObject* scene, UInt32 caller) {
		if (!WorldRooted(scene)) {
			if (OtherSceneLogs < 3) {
				OtherSceneLogs++;
				char module[MAX_PATH];
				CpuSplit::ModuleName(caller, module, sizeof(module));
				Logger::Log("UNOFFICIAL Scope Detect: %s draws a scene that is not the world's (root '%s') with its own camera '%s': left alone.",
					module, scene && scene->m_pcName ? scene->m_pcName : "?", camera->m_pcName ? camera->m_pcName : "?");
			}
			return;
		}
		ScopeCamera::Pending = camera;
		ScopeCamera::PendingCaller = caller;
	}

	static void __cdecl AccumulateSceneHook(NiCamera* camera, NiAVObject* scene, void* culler, UInt32 flag) {
		// The game's own walk of the world ends at the camera compare, its other walks at the address test.
		if (ScopeCamera::Detect && camera && WorldSceneGraph && camera != WorldSceneGraph->camera) {
			const UInt32 caller = (UInt32)_ReturnAddress();
			if (!CpuSplit::InExe(caller)) NotePlugin(camera, scene, caller);
		}
		AccumulateSceneNext(camera, scene, culler, flag);
	}

	// Shaders 1: the picture's cheap switches, each the documented "off" of a setting, put back when the scene ends. Terrain parallax
	// (TESR_TerrainParallaxData.x 0, as CheapReflections does for the water's reflection) and the contact-hardening search of the sun
	// shadows (TESR_ContactHardeningData.x 0 = plain filtering). The per-object extras (wind, material rules, _rmaos maps, the
	// specular fade) are left running: each sets a constant the next draw would otherwise inherit from the main view's last draw.
	struct CheapScope {
		float* Parallax = nullptr;
		float* Hardening = nullptr;
		float SavedParallax = 0.0f, SavedHardening = 0.0f;
		explicit CheapScope(bool on) {
			if (!on) return;
			if (TerrainShaders* terrain = TheShaderManager->Shaders.Terrain) {
				Parallax = &terrain->ParallaxConstants.Data.x;
				SavedParallax = *Parallax;
				*Parallax = 0.0f;
			}
			if (TheShadowManager) {
				Hardening = &TheShadowManager->ContactHardeningData.x;
				SavedHardening = *Hardening;
				*Hardening = 0.0f;
			}
		}
		~CheapScope() {
			if (Parallax) *Parallax = SavedParallax;
			if (Hardening) *Hardening = SavedHardening;
		}
	};

	// The log's proof, when the picture, its camera or what is done with it changes (at most 8 times a session).
	static void LogScene(NiCamera* camera, UINT width, UINT height, D3DFORMAT format, bool own, const D3DXVECTOR4& mainPosition) {
		const UInt32 signature = (width << 16) ^ height ^ ((UInt32)format << 8) ^ (own ? 0x80000000u : 0u) ^ ((UInt32)ScopeCamera::Shaders << 28) ^
			((UInt32)ScopeCamera::PostEffects << 26) ^ ((UInt32)ScopeCamera::Water << 25) ^ (ScopeCamera::Clouds ? 0x01000000u : 0u) ^ (ScopeCamera::OurSkin ? 0x02000000u : 0u);
		if (signature == LoggedSignature || DetectLogs >= 8) return;
		LoggedSignature = signature;
		DetectLogs++;
		char module[MAX_PATH];
		CpuSplit::ModuleName(ScopeCamera::PendingCaller, module, sizeof(module));
		const NiFrustum& frustum = camera->Frustum;
		Logger::Log("UNOFFICIAL Scope Detect: an extra camera's scene of the world: camera '%s', drawn by %s into a %ux%u target (format %d), field of view %.2f x %.2f degrees, near %.1f, far %.0f. Shaders %d, Clouds %s, Water %d, PostEffects %d.",
			camera->m_pcName ? camera->m_pcName : "?", module, width, height, (int)format,
			D3DXToDegree(2.0f * atanf(0.5f * (frustum.Right - frustum.Left))), D3DXToDegree(2.0f * atanf(0.5f * (frustum.Top - frustum.Bottom))), frustum.Near, frustum.Far,
			ScopeCamera::Shaders, ScopeCamera::Clouds ? "on" : "off", ScopeCamera::Water, ScopeCamera::PostEffects);
		if (own) {
			const NiPoint3& at = camera->m_worldTransform.pos;
			const float dx = at.x - mainPosition.x, dy = at.y - mainPosition.y, dz = at.z - mainPosition.z;
			Logger::Log("UNOFFICIAL Scope OwnCamera: the picture is drawn with its own camera's constants (camera at %.0f %.0f %.0f, %.1f units from the main camera of the last frame; reciprocal resolution 1/%u x 1/%u): sun shadows and interior lamp shadows are ON in it, skin takes %s shaders.",
				at.x, at.y, at.z, sqrtf(dx * dx + dy * dy + dz * dz), width, height, ScopeCamera::OurSkin ? "this mod's" : "the game's");
		}
		else
			Logger::Log("UNOFFICIAL Scope OwnCamera: NOT in effect (%s): the picture is drawn with the main camera's constants, without sun and lamp shadows, as before.",
				ScopeCamera::GameShaders ? "Shaders 2: the game's own shaders" : !ScopeCamera::OwnCamera ? "OwnCamera is off" : "the camera's frustum cannot be used");
	}

	// The Scope WATER line ([Main.Main.Scope] Water): what the last 300 pictures showed about water, then the counts start again.
	static void WaterReport() {
		if (++ScopeCamera::WaterScenes < 300) return;
		static unsigned lines = 0;
		if (lines < 6) {
			lines++;
			Logger::Log("UNOFFICIAL Scope WATER: in the last %u scope pictures: %u water shader binds inside the picture (%u with this mod's water shaders), %u water reflection renders by the game in those frames (%u of them for the picture's camera).",
				ScopeCamera::WaterScenes, ScopeCamera::WaterBinds, ScopeCamera::WaterBindsOurs, ScopeCamera::ReflectionCalls, ScopeCamera::ReflectionCallsExtra);
		}
		ScopeCamera::WaterScenes = ScopeCamera::WaterBinds = ScopeCamera::WaterBindsOurs = ScopeCamera::ReflectionCalls = ScopeCamera::ReflectionCallsExtra = 0;
	}

	// UNOFFICIAL 2026-11-19: recognise non-scope extra cameras (DynamicReflections cubemaps, reflection / env-map cameras) so they
	// take the cheap game-shader path (Shaders 2) instead of running full scope constants/shadows/fog or flipping ScopeCamera::Exact().
	static bool ContainsNoCase(const char* hay, const char* needle) {
		if (!hay || !needle || !*needle) return false;
		const size_t nlen = strlen(needle);
		for (; *hay; hay++) {
			size_t i = 0;
			while (i < nlen && hay[i] && tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i])) i++;
			if (i == nlen) return true;
		}
		return false;
	}
	static bool IsReflectionModule(UInt32 caller) {
		static UInt32 cachedCaller = 0;
		static bool cachedResult = false;
		if (caller == cachedCaller && caller != 0) return cachedResult;
		char module[MAX_PATH];
		CpuSplit::ModuleName(caller, module, sizeof(module));
		cachedCaller = caller;
		cachedResult = ContainsNoCase(module, "dynamicreflection");
		return cachedResult;
	}
	static bool IsNonScopeCamera(NiCamera* camera, UINT width, UINT height, UInt32 caller) {
		if (IsReflectionModule(caller)) return true;
		const char* cname = camera ? camera->m_pcName : nullptr;
		if (ContainsNoCase(cname, "reflect") || ContainsNoCase(cname, "cubemap") || ContainsNoCase(cname, "envmap")) return true;
		if (camera && width > 0 && width == height) {
			const NiFrustum& fr = camera->Frustum;
			const float fovX = D3DXToDegree(2.0f * atanf(0.5f * (fr.Right - fr.Left)));
			const float fovY = D3DXToDegree(2.0f * atanf(0.5f * (fr.Top - fr.Bottom)));
			if (fovX >= 85.0f && fovY >= 85.0f) return true;	// 90x90 cubemap face, not a zoomed rifle scope
		}
		return false;
	}

	static void Draw(NiCamera* camera, void* accumulator, UInt32 flag) {
		IDirect3DDevice9* device = TheRenderManager->device;
		// The picture's target: the plugin made it current before the walk.
		UINT width = 0, height = 0;
		D3DFORMAT format = D3DFMT_UNKNOWN;
		IDirect3DSurface9* target = nullptr;
		if (SUCCEEDED(device->GetRenderTarget(0, &target)) && target) {
			D3DSURFACE_DESC desc = {};
			if (SUCCEEDED(target->GetDesc(&desc))) { width = desc.Width; height = desc.Height; format = desc.Format; }
			target->Release();
		}

		// Non-scope extra camera (e.g. DynamicReflections cubemap face): cheap game-shader path, no scope constants/fog/tracking.
		if (IsNonScopeCamera(camera, width, height, ScopeCamera::PendingCaller)) {
			static UInt32 nonScopeSig = 0;
			static unsigned nonScopeLogs = 0;
			const UInt32 sig = (width << 16) ^ height ^ ((UInt32)format << 8) ^ ScopeCamera::PendingCaller;
			if (sig != nonScopeSig && nonScopeLogs < 4) {
				nonScopeSig = sig;
				nonScopeLogs++;
				char module[MAX_PATH];
				CpuSplit::ModuleName(ScopeCamera::PendingCaller, module, sizeof(module));
				const NiFrustum& fr = camera->Frustum;
				Logger::Log("UNOFFICIAL Scope Detect: non-scope extra camera '%s' drawn by %s (%ux%u, fov %.1f x %.1f deg): using the game's own shaders (cheap path, not treated as a scope).",
					camera->m_pcName ? camera->m_pcName : "?", module, width, height,
					D3DXToDegree(2.0f * atanf(0.5f * (fr.Right - fr.Left))), D3DXToDegree(2.0f * atanf(0.5f * (fr.Top - fr.Bottom))));
			}
			ScopeCamera::InScene = true;
			ScopeCamera::NonScope = true;
			ScopeCamera::Camera = camera;
			ScopeCamera::GameShaders = true;
			ScopeCamera::GameWater = true;
			ScopeCamera::Own = false;
			ScopeCamera::Shadows = false;
			ScopeCamera::OurSkin = false;
			ShaderSplit::BeginContext(ShaderSplit::ExtraCamera);
			LeanHooks::TexEpochBump();	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): no texture-path tag crosses an extra camera's scene (LeanHooks.h TexSame)
			RenderSceneNext(camera, accumulator, flag);
			LeanHooks::TexEpochBump();
			ShaderSplit::EndContext();
			ScopeSunShadows::Reset();
			ScopeCamera::InScene = ScopeCamera::NonScope = ScopeCamera::GameShaders = ScopeCamera::GameWater = false;
			ScopeCamera::Camera = nullptr;
			return;
		}

		SessionLog::StageScope stage("the scope picture");
		static GpuTimer gpuTimer("Scope scene");
		static CpuTimer cpuTimer("Scope scene (CPU)");
		CpuProfileScope cpu(cpuTimer);
		GpuProfileScope gpu(gpuTimer, device);

		const D3DXVECTOR4 mainPosition = TheRenderManager->CameraPosition;
		ScopeCamera::InScene = true;
		ScopeCamera::NonScope = false;
		ScopeCamera::Camera = camera;
		ScopeCamera::GameShaders = ScopeCamera::Shaders == 2;
		ScopeCamera::GameWater = ScopeCamera::Water == 1;
		D3DXMATRIX projection;
		D3DXMatrixIdentity(&projection);
		// Its own camera's constants (not for a picture drawn with the game's shaders: they read none of them).
		const bool own = ScopeCamera::OwnCamera && !ScopeCamera::GameShaders && TheShaderManager->BeginExtraCamera(camera, width, height, &projection);
		ScopeCamera::Own = own;
		ScopeCamera::Shadows = own;
		ScopeCamera::OurSkin = own && ScopeCamera::Skin;
		{
			CheapScope cheap(ScopeCamera::Shaders == 1);
			// The constants reach a shader only when its handle changes: the scene's first bind uploads whatever was bound before.
			ForcePixelConstants = ForceVertexConstants = true;
			ShaderSplit::BeginContext(ShaderSplit::ExtraCamera);
			LeanHooks::TexEpochBump();	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): as the non-scope camera's above
			RenderSceneNext(camera, accumulator, flag);
			LeanHooks::TexEpochBump();
			ShaderSplit::EndContext();
			ScopeSunShadows::Reset();
			// The picture's fog, while its target, depth buffer and camera are still current.
			if (own && ScopeCamera::PostEffects >= 1) ScopeFog::Draw(device, projection, width, height, ScopeCamera::FogStrength);
		}
		if (own) TheShaderManager->EndExtraCamera();
		// ... and the frame's first bind uploads the main camera's again (ConstantFilter compares with what the device holds: none is skipped).
		ForcePixelConstants = ForceVertexConstants = true;
		LogScene(camera, width, height, format, own, mainPosition);
		ScopeCamera::InScene = ScopeCamera::NonScope = ScopeCamera::Own = ScopeCamera::Shadows = ScopeCamera::GameShaders = ScopeCamera::OurSkin = ScopeCamera::GameWater = false;
		ScopeCamera::Camera = nullptr;
		ScopeCamera::LastCamera = camera;
		ScopeCamera::LastSceneFrame = ScopeCamera::FrameNumber();
		ScopeCamera::ScenesDrawn++;
		WaterReport();
	}

	static void __cdecl RenderSceneHook(NiCamera* camera, void* accumulator, UInt32 flag) {
		// The game's own calls end here: no plugin walked the world for this camera just before.
		if (camera != ScopeCamera::Pending || !camera) { RenderSceneNext(camera, accumulator, flag); return; }
		ScopeCamera::Pending = nullptr;
		if (!ScopeCamera::Detect || ScopeCamera::InScene || CpuSplit::InExe((UInt32)_ReturnAddress())) { RenderSceneNext(camera, accumulator, flag); return; }
		Draw(camera, accumulator, flag);
	}
}

// Inside AttachHooks' Detours transaction (Hooks.cpp). Each function is hooked only where its first bytes are the game's, or a jump
// another plugin put there (Detours then chains through that plugin's hook).
void AttachScopeCameraHooks() {
	ScopeCamera::ReadSettings(true);
	if (!ScopeCamera::Detect) {
		Logger::Log("UNOFFICIAL Scope Detect: off at startup: the extra-camera hooks are not installed; a scope's picture is recognised by its viewport, as before (restart to change).");
		return;
	}
	NoteHookSite(Hooks::AccumulateScene, 8, "ScopeAccumulate");
	NoteHookSite(Hooks::RenderScene, 8, "ScopeRender");
	const UInt8* accumulate = (const UInt8*)Hooks::AccumulateScene;
	const UInt8* render = (const UInt8*)Hooks::RenderScene;
	const bool accumulateKnown = (accumulate[0] == 0x6A && accumulate[1] == 0xFF && accumulate[2] == 0x68) || accumulate[0] == 0xE9;	// PUSH -1; PUSH handler
	const bool renderKnown = (render[0] == 0x8B && render[1] == 0x0D && render[6] == 0x56) || render[0] == 0xE9;	// MOV ECX,[renderer]; PUSH ESI
	if (!accumulateKnown || !renderKnown) {
		Logger::Log("UNOFFICIAL Scope Detect: the code at %08X / %08X is not the game's (first bytes %02X %02X / %02X %02X; another plugin?): not hooked; a scope's picture is recognised by its viewport, as before.",
			Hooks::AccumulateScene, Hooks::RenderScene, accumulate[0], accumulate[1], render[0], render[1]);
		return;
	}
	const LONG first = DetourAttach(&(PVOID&)ScopeScene::AccumulateSceneNext, &ScopeScene::AccumulateSceneHook);
	const LONG second = first == NO_ERROR ? DetourAttach(&(PVOID&)ScopeScene::RenderSceneNext, &ScopeScene::RenderSceneHook) : first;
	ScopeCamera::HooksIn = first == NO_ERROR && second == NO_ERROR;
	Logger::Log("UNOFFICIAL Scope Detect: BSShaderUtil::AccumulateScene / RenderScene %s (%ld, %ld)%s: a plugin's extra camera drawing the world (B42 Optics' picture-in-picture scope) %s.",
		ScopeCamera::HooksIn ? "hooked" : "NOT hooked", first, second, accumulate[0] == 0xE9 || render[0] == 0xE9 ? ", through another plugin's hook" : "",
		ScopeCamera::HooksIn ? "is recognised exactly ([Main.Main.Scope])" : "is recognised by its viewport, as before");
}

void ClearScopeCameraHooks() {
	ScopeCamera::HooksIn = false;
}

// UNOFFICIAL, diagnostic (2026-10-13, with [Shaders.ShadowsInteriors.Forward] LogLamps): how many lamps the game gives each
// object's draw, per pass type, and the largest per-pass cap it set (RenderPass +0x0A), logged every 3 seconds. Asked for by
// "increase the per object point light limit": a wall piece next to a lamp stayed unlit by it while its neighbour was lit.
namespace LampCountStats {
	static unsigned Draws[256][16] = {};
	static unsigned MaxCap[256] = {};
	static DWORD Last = 0;
	// Every lamp that reached a draw in the interval: its position and reach (its NiLight: +0xF8; world position +0x8C, radius
	// +0xE0, as ShadowLightShader::SetupGeometryOpt_LightsSpecular reads them) and in how many draws.
	struct Seen { const void* light; float x, y, z, radius; unsigned draws; };
	static Seen Lamps[128] = {};
	static int LampCount = 0;
	// UNOFFICIAL 2026-10-30 LAMP CAPS (F10 profile, world scene; ROOT-ASSUMPTIONS-PLAN C: which shader family loses lamps): per pass type
	// (named by the first pixel shader seen drawing it), its objects a frame, and against each object's own active lamps (its lighting
	// property's list +0x60, filtered as GetNumberOfActiveNonShadowLights, as ManyLamps reads it) the lamps none of its passes this frame
	// carried: objects short of lamps and the lamps left out.
	struct Obj { UInt8 type; std::vector<const void*> own, seen; bool templateBase = false; unsigned skippable = 0, skippableLamps = 0; };	// (own: listed when first drawn; the geometry is not read again)
	struct Cap { unsigned long long objects = 0, draws = 0, own = 0, short_ = 0, leftOut = 0; char shader[16] = ""; };
	static Cap Caps[256];
	// UNOFFICIAL 2026-10-31 LAMP CAPS, stage 0b of docs/next/DEFERRED-RENDERING-PLAN.md: the game's extra lamp and highlight passes (PassSums::KindOf
	// Lamps / Highlights) a frame whose object's base pass is one of NVR's templates (a deferred record could skip them), and the objects they belong to.
	static unsigned long long SkipPasses = 0, SkipLamps = 0, SkipObjects = 0, ExtraObjects = 0, ExtraPasses = 0;
	static std::unordered_map<NiGeometry*, Obj> Objects;
	static unsigned CapFrames = 0;
	static UInt32 CapFrame = 0;
	static int OwnLamps(NiGeometry* geometry, std::vector<const void*>* list) {
		// only a lighting property has the light list at +0x60 (run 20261030-193412-slotA crashed reading it from another kind)
		BSShaderProperty* shade = (BSShaderProperty*)geometry->GetProperty(NiProperty::PropertyType::kType_Shade);
		const UInt8* property = shade && shade->IsLightingProperty() ? (const UInt8*)shade : nullptr;
		int n = 0;
		for (const UInt32* node = property ? *(const UInt32* const*)(property + 0x60) : nullptr; node; node = (const UInt32*)node[0]) {
			const UInt8* light = (const UInt8*)node[2];
			if (!light || *(const UInt16*)(light + 0x110) == 0xFF) continue;
			const UInt8* niLight = *(const UInt8* const*)(light + 0xF8);
			if (!niLight || (niLight[0x30] & 1) || light[0xEC]) continue;
			n++;
			if (list) list->push_back(light);
		}
		return n;
	}
	static void EndCapFrame() {
		for (auto& e : Objects) {
			Cap& cap = Caps[e.second.type];
			cap.objects++;
			cap.own += e.second.own.size();
			int missing = 0;
			for (const void* l : e.second.own) if (std::find(e.second.seen.begin(), e.second.seen.end(), l) == e.second.seen.end()) missing++;
			if (missing) { cap.short_++; cap.leftOut += missing; }
			if (e.second.skippable) {	// UNOFFICIAL 2026-10-31 (stage 0b)
				ExtraObjects++; ExtraPasses += e.second.skippable;
				if (e.second.templateBase) { SkipObjects++; SkipPasses += e.second.skippable; SkipLamps += e.second.skippableLamps; }
			}
		}
		Objects.clear();
		if (++CapFrames < 240) return;
		const double f = 1.0 / CapFrames;
		Logger::Log("LAMP CAPS skippable: %.1f extra lamp + highlight passes a frame (%.1f lamps in them) on %.1f objects whose base pass is a Vegas Shaders template; %.1f such passes on %.1f objects in all",
			SkipPasses * f, SkipLamps * f, SkipObjects * f, ExtraPasses * f, ExtraObjects * f);
		SkipPasses = SkipLamps = SkipObjects = ExtraObjects = ExtraPasses = 0;
		for (unsigned t = 0; t < 256; t++) {
			Cap& k = Caps[t];
			if (k.objects) Logger::Log("LAMP CAPS pass 0x%02X (%s): %.1f objects a frame (%.1f draws), %.2f own lamps each; %.1f objects a frame short of lamps, %.1f lamps left out",
				t, k.shader[0] ? k.shader : "?", k.objects * f, k.draws * f, (double)k.own / k.objects, k.short_ * f, k.leftOut * f);
			k = Cap();
		}
		CapFrames = 0;
	}
	// UNOFFICIAL 2026-11-04 (cpu-workers trims): with the F10 profile AND [Main.Main.Misc] LampCapsStats on (a diagnostic, off by default):
	// with F10 alone it ran on every world pass (a map lookup, a vector per object, ~0.7 % of the Ultra-Luxe's main thread), so every F10 log
	// read slower than the game runs.
	static bool CapsWanted = false;
	static UInt32 CapsWantedFrame = ~0u;
	static void CountCaps(const PointShadowForward::RenderPassView* pass) {
		if (!GpuTimer::Enabled || !pass || !pass->geometry || ShaderSplit::CurrentContext != ShaderSplit::World) return;
		const UInt32 frame = TheFrameRateManager ? TheFrameRateManager->FrameNumber : 0;
		if (frame != CapsWantedFrame) { CapsWantedFrame = frame; CapsWanted = TheSettingManager->GetSettingI("Main.Main.Misc", "LampCapsStats") != 0; }
		if (!CapsWanted) return;
		if (frame != CapFrame) { if (CapFrame) EndCapFrame(); CapFrame = frame; }
		const UInt8 type = pass->passEnum & 0xFF;
		Cap& cap = Caps[type];
		cap.draws++;
		if (!cap.shader[0] && PointShadowForward::LastPixelShaderName) strncpy_s(cap.shader, PointShadowForward::LastPixelShaderName, _TRUNCATE);
		auto found = Objects.find(pass->geometry);
		if (found == Objects.end()) { found = Objects.emplace(pass->geometry, Obj{ type, {}, {} }).first; OwnLamps(pass->geometry, &found->second.own); }
		for (int k = 0; pass->lights && k < pass->numLights; k++) if (pass->lights[k]) found->second.seen.push_back(pass->lights[k]);
		{	// UNOFFICIAL 2026-10-31 (stage 0b): an extra lamp / highlight pass, or a base pass drawn with one of NVR's pixel shaders
			const PassSums::Kind kind = PassSums::KindOf(pass->passEnum);
			if (kind == PassSums::Lamps || kind == PassSums::Highlights) { found->second.skippable++; found->second.skippableLamps += pass->numLights > 1 ? pass->numLights - 1 : 0; }
			else if (PointShadowForward::LastPixelShaderNvr) found->second.templateBase = true;
		}
	}
	static void Count(const PointShadowForward::RenderPassView* pass) {
		CountCaps(pass);
		if (!PointShadowForward::LogObjectLamps || !pass) return;
		const unsigned type = pass->passEnum & 0xFF;
		Draws[type][(std::min)((unsigned)pass->numLights, 15u)]++;
		MaxCap[type] = (std::max)(MaxCap[type], (unsigned)pass->maxLights);
		for (int k = 0; pass->lights && k < pass->numLights; k++) {
			const ShadowSceneLight* light = pass->lights[k];
			if (!light) continue;
			int i = 0;
			while (i < LampCount && Lamps[i].light != light) i++;
			if (i == LampCount) {
				if (LampCount == 128) continue;
				const char* source = *(const char* const*)((const char*)light + 0xF8);
				if (!source) continue;
				const float* p = (const float*)(source + 0x8C);
				Lamps[LampCount++] = { light, p[0], p[1], p[2], *(const float*)(source + 0xE0), 0 };
			}
			Lamps[i].draws++;
		}
		const DWORD now = GetTickCount();
		if (now - Last < 3000) return;
		Last = now;
		for (int i = 0; i < LampCount; i++)
			Logger::Log("LAMP SEEN %p at %.0f %.0f %.0f, reach %.0f, in %u draws", Lamps[i].light, Lamps[i].x, Lamps[i].y, Lamps[i].z, Lamps[i].radius, Lamps[i].draws);
		LampCount = 0;
		for (unsigned t = 0; t < 256; t++) {
			unsigned total = 0;
			for (unsigned n = 0; n < 16; n++) total += Draws[t][n];
			if (!total) continue;
			char text[256] = ""; size_t used = 0;
			for (unsigned n = 0; n < 16 && used < sizeof(text) - 16; n++)
				if (Draws[t][n]) used += snprintf(text + used, sizeof(text) - used, " %u:%u", n, Draws[t][n]);
			Logger::Log("LAMP COUNTS pass 0x%02X: %u draws, lamps per draw (count:draws)%s, largest cap %u", t, total, text, MaxCap[t]);
		}
		memset(Draws, 0, sizeof(Draws)); memset(MaxCap, 0, sizeof(MaxCap));
	}
}

// UNOFFICIAL 2026-10-29 MaterialBuffer (core/CapturedNormals.h, Includes/CapturedNormals.hlsl; c211.w since 2026-10-31): the drawn object's
// material class and world bound radius for the templates' COLOR2. Class: 2 skinned (worn gear), 3 cloth / 5 plant by ClothWind's / PlantWind's
// own per-texture verdicts (cached; nothing new decided), else 1. The land's shader writes 4 itself.
// UNOFFICIAL 2026-11-04: whether the draw is a plant (the plant wind's Keywords, by its diffuse texture). With the plant wind off nothing
// decides the plants (PlantWind::ForGeometry returns first): decided here, by the same lists, into the same cache (MaterialBuffer's plant
// class, SunFar's and ForwardCloudShadows' PlantShadows).
static bool PlantPass(NiGeometry* geometry) {
	if (!geometry || geometry->skinInstance) return false;
	BSShaderProperty* property = (BSShaderProperty*)geometry->GetProperty(NiProperty::PropertyType::kType_Shade);
	if (!property || !property->IsLightingProperty()) return false;
	NiSourceTexture** textures = ((BSShaderPPLightingProperty*)property)->ppTextures[0];
	const NiSourceTexture* diffuse = textures ? *textures : nullptr;
	if (!diffuse) return false;
	auto plant = PlantWind::ByTexture.find(diffuse);
	// UNOFFICIAL 2026-11-09 (sweep): the verdict is kept by the texture's address; a texture freed on a cell change and another made at the
	// same address took the old one's (a wall written as a plant). The stored path is compared, as PlantWind's own readers do.
	// (2026-11-30 LeanHooks (engine-cpu-2x): on, the path compared once per texture per RenderHook call, LeanHooks.h TexSame)
	if (plant != PlantWind::ByTexture.end() && diffuse->ddsPath1 && (LeanHooks::On ? !LeanHooks::TexSame(plant->second.Tag, plant->second.first, diffuse->ddsPath1) :
		plant->second.first != diffuse->ddsPath1)) { PlantWind::ByTexture.erase(plant); plant = PlantWind::ByTexture.end(); }
	if (plant == PlantWind::ByTexture.end()) {
		if (!diffuse->ddsPath1) return false;
		if (PlantWind::ByTexture.size() >= 4096) PlantWind::ByTexture.clear();
		plant = PlantWind::ByTexture.emplace(diffuse, std::make_pair(std::string(diffuse->ddsPath1), PlantWind::IsPlantTexture(diffuse->ddsPath1))).first;
	}
	return plant->second.second;
}

// UNOFFICIAL 2026-11-24: static tree/bush foliage meshes (pine needles, branches, fronds) get plant class 5 for SnowAccumulation exclusion.
// (2026-11-30 LeanHooks (engine-cpu-2x): today's verdict from the path, moved as it was out of TreeFoliagePassToday into its own function)
static bool TreeFoliageOfPath(const char* ddsPath1);
static bool TreeFoliagePassToday(const NiSourceTexture* diffuse) {
	if (!diffuse || !diffuse->ddsPath1) return false;
	static std::unordered_map<const void*, std::pair<std::string, bool>> byTexture;
	auto it = byTexture.find(diffuse);
	if (it != byTexture.end() && it->second.first != diffuse->ddsPath1) { byTexture.erase(it); it = byTexture.end(); }
	if (it != byTexture.end()) return it->second.second;
	if (byTexture.size() >= 4096) byTexture.clear();
	const bool isFoliage = TreeFoliageOfPath(diffuse->ddsPath1);
	byTexture.emplace(diffuse, std::make_pair(std::string(diffuse->ddsPath1), isFoliage));
	return isFoliage;
}
// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x, pointer-map-front-caches and texture-path-compare-once-per-frame): the same memo of the
// same pure verdict of the path (fixed word lists), at namespace scope (no thread-safe-static guard at each call, half of this function's
// sampled time) and with the path compared once per texture per RenderHook call (LeanHooks.h TexSame). Its own map: the verdicts agree.
static std::unordered_map<const void*, ClothWind::TexVerdict> TreeFoliageByTexture;
static bool TreeFoliagePass(const NiSourceTexture* diffuse) {
	if (!LeanHooks::On) return TreeFoliagePassToday(diffuse);
	if (!diffuse || !diffuse->ddsPath1) return false;
	auto it = TreeFoliageByTexture.find(diffuse);
	if (it != TreeFoliageByTexture.end() && !LeanHooks::TexSame(it->second.Tag, it->second.first, diffuse->ddsPath1)) { TreeFoliageByTexture.erase(it); it = TreeFoliageByTexture.end(); }
	if (it != TreeFoliageByTexture.end()) return it->second.second;
	if (TreeFoliageByTexture.size() >= 4096) TreeFoliageByTexture.clear();
	const bool isFoliage = TreeFoliageOfPath(diffuse->ddsPath1);
	TreeFoliageByTexture.emplace(diffuse, std::make_pair(std::string(diffuse->ddsPath1), isFoliage));
	return isFoliage;
}
static bool TreeFoliageOfPath(const char* ddsPath1) {
	const std::string p = ClothWind::Norm(ddsPath1);
	bool isFoliage = false;
	static const char* const kExcludes[] = {
		"stump", "log", "fallen", "deadwood", "bark", "trunk", "plank", "board", "crate", "sign",
		"bench", "fence", "bridge", "roof", "wall", "door", "floor", "cabin", "house", "lodge",
		"clutter", "furniture", "billboard", "ground", "dirt", "mud", "rock", "stone", "snow",
		"road", "rubble", "debris"
	};
	bool excluded = false;
	for (const char* ex : kExcludes) if (p.find(ex) != std::string::npos) { excluded = true; break; }
	if (!excluded) {
		static const char* const kIncludes[] = {
			"\\trees\\", "\\flora\\", "\\foliage\\", "\\plants\\", "\\vegetation\\",
			"treeevergreen", "treepine", "treeleaf", "treebranch", "treefrond", "treecanopy",
			"pinetree", "pinebranch", "pineneedle", "evergreen", "foliage", "spruce", "cedar",
			"fern", "shrub", "bush"
		};
		for (const char* inc : kIncludes) if (p.find(inc) != std::string::npos) { isFoliage = true; break; }
	}
	return isFoliage;
}

// UNOFFICIAL 2026-11-15 (MergeCopies batch 3: c211.w differed between merged copies) the value MaterialForPass sends, in one place: false when
// it sends nothing for this pass (then c211.w keeps what the last pass left).
// MergeCopies plans before the G-buffer span opens (its world draws are all inside it): it asks with inSpan = true.
static void MaterialForPass(void* Pass, int ruleHint, int hangsHint = -1) {	// (2026-11-30 LeanHooks: ruleHint, MaterialRulesDraw::SssModelFor)
	float w = 0.0f;
	if (MaterialWFor(Pass, w, CapturedNormals::InSpan, ruleHint, hangsHint)) PbrPop::SpecFade::SendMaterial(TheRenderManager->device, w);	// c211.w (c217 is the RT lamp shadows')
}
// UNOFFICIAL 2026-11-27 equip-weather: an unskinned mesh under a skeleton bone (the same name test as IsSeeThroughPass's
// CharactersKeepDepth walk). No cache: the answer must follow a weapon that is dropped or picked up, and MergeCopies asks at plan
// time and again per draw (the same answer both times); every unskinned world pass walks its chain to the root (cost not measured; expected small, NpcCharacterMaps::TileOf walks the same chain).
static bool HangsOnSkeletonToday(const NiGeometry* geometry) {
	const NiNode* node = geometry->m_parent;
	for (int depth = 0; node && depth < 32; ++depth, node = node->m_parent)
		if (node->m_pcName && !_strnicmp(node->m_pcName, "Bip01", 5)) return true;
	return false;
}
// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x, hangs-on-skeleton-walk part 1): _strnicmp(name, "Bip01", 5) == 0 tested inline: a byte
// at a time, ASCII letters folded, stopping at the first mismatch (a NUL never matches), so no CRT call per node and no read past the name.
// A byte of 0x80 or more among the five asks the CRT itself. Exact in the CRT's C locale (Vegas Shaders never sets one) and in every
// locale whose case map folds ASCII as ASCII (all Windows code pages tested by the review); F10: 1 walk in 64 compared with today's.
static __forceinline bool IsBip01Lean(const char* name) {
	const unsigned char c0 = (unsigned char)name[0];	// (each byte read only once the one before it matched: never past the NUL)
	if (c0 >= 0x80) return !_strnicmp(name, "Bip01", 5);
	if ((c0 | 0x20) != 'b') return false;	// 'B' or 'b' only
	const unsigned char c1 = (unsigned char)name[1];
	if (c1 >= 0x80) return !_strnicmp(name, "Bip01", 5);
	if ((c1 | 0x20) != 'i') return false;
	const unsigned char c2 = (unsigned char)name[2];
	if (c2 >= 0x80) return !_strnicmp(name, "Bip01", 5);
	if ((c2 | 0x20) != 'p') return false;
	const unsigned char c3 = (unsigned char)name[3];
	if (c3 >= 0x80) return !_strnicmp(name, "Bip01", 5);
	if (c3 != '0') return false;
	const unsigned char c4 = (unsigned char)name[4];
	if (c4 >= 0x80) return !_strnicmp(name, "Bip01", 5);
	return c4 == '1';
}
static bool HangsOnSkeleton(const NiGeometry* geometry) {
	if (!LeanHooks::On) return HangsOnSkeletonToday(geometry);
	// Phase 5: per-frame direct-mapped cache avoids repeated 32-deep Bip01 parent walks across passes of the same NPC/prop geometry.
	struct HangsSlot { const NiGeometry* geo; const NiNode* parent; UInt32 frame; UInt8 hangs; };
	static HangsSlot sCache[4096] = {};
	const UInt32 frame = TheFrameRateManager ? TheFrameRateManager->FrameNumber : 0u;
	const NiNode* parent = geometry->m_parent;
	HangsSlot& slot = sCache[((UInt32)(((uintptr_t)geometry >> 4) * 2654435761u)) >> 20];
	bool hangs = false;
	if (slot.geo == geometry && slot.parent == parent && slot.frame == frame) {
		hangs = (slot.hangs != 0u);
	} else {
		const NiNode* node = parent;
		for (int depth = 0; node && depth < 32; ++depth, node = node->m_parent)
			if (node->m_pcName && IsBip01Lean(node->m_pcName)) { hangs = true; break; }
		slot = { geometry, parent, frame, (UInt8)(hangs ? 1u : 0u) };
	}
	if (LeanHooks::Sample(LeanHooks::CheckBip01)) LeanHooks::Count(LeanHooks::CheckBip01, hangs == HangsOnSkeletonToday(geometry));
	return hangs;
}
// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): MaterialWForToday below, with (1) ruleHint for SssModelFor (material-rule-once-per-pass),
// (2) the skeleton walk only where the class it decides is the answer (cloth 3, plant 5 and an SSS model replace it whatever it says; the
// walk is pure, the side-effecting cloth / plant / rule lookups run in the same cases and order), (3) floorf(radius) as (float)(int)radius
// for radius >= 0 (it is clamped to [0, 1e6]: below 2^24, so exact; NaN still goes to floorf; -0 gives +0, and class + 16 * (+-0) is the
// same float, the class being > 0). The same w for every pass.
static bool IsFlagOrBannerName(const char* name) {
	if (!name) return false;
	for (const char* p = name; *p; ++p)
		if (!_strnicmp(p, "flag", 4) || !_strnicmp(p, "banner", 6)) return true;
	return false;
}
static bool MaterialWForLean(const void* Pass, float& w, bool inSpan, int ruleHint, int hangsHint = -1) {
	if (!inSpan || !CapturedNormals::MaterialCompiled || !CapturedNormals::MaterialTexture) return false;
	NiGeometry* geometry = ((const PointShadowForward::RenderPassView*)Pass)->geometry;
	if (!geometry) return false;
	float materialClass = 0.0f;	// 0: neither cloth nor plant yet (today's 1 or 2, decided below)
	BSShaderProperty* property = (BSShaderProperty*)geometry->propertyState.m_spShadeProperty;
	if (property && property->IsLightingProperty()) {
		NiSourceTexture** textures = ((BSShaderPPLightingProperty*)property)->ppTextures[0];
		const NiSourceTexture* diffuse = textures ? *textures : nullptr;
		if (diffuse) {
			if (ClothWind::IsKnownClothTextureFast(diffuse)) materialClass = 3.0f;
			else if (!geometry->skinInstance && (PlantPass(geometry) || TreeFoliagePass(diffuse))) materialClass = 5.0f;
		}
	}
	if (materialClass == 0.0f && geometry->skinInstance && IsFlagOrBannerName(geometry->m_pcName) && !(hangsHint >= 0 ? hangsHint != 0 : HangsOnSkeleton(geometry)))
		materialClass = 3.0f;
	if (materialClass == 0.0f) {
		const int sssModel = MaterialRulesDraw::SssModelFor(geometry, ruleHint);
		if (sssModel > 0) materialClass = (float)sssModel;
		else if (geometry->skinInstance) materialClass = 2.0f;
		else materialClass = ((hangsHint >= 0 ? hangsHint != 0 : HangsOnSkeleton(geometry))) ? 2.0f : 1.0f;
	}
	const float radius = geometry->m_kWorldBound ? std::clamp(geometry->m_kWorldBound->Radius, 0.0f, 1.0e6f) : 0.0f;
	constexpr UInt32 kEnvMapped = (1u << BSSP_ENVIRONMENT_MAPPING) | (1u << BSSP_EYE_ENVIRONMENT_MAPPING) | (1u << BSSP_WINDOW_ENVIRONMENT_MAPPING);
	const bool noHighlight = CapturedNormals::NoHighlightFlag && CapturedNormals::PtCodesCompiled && property && property->IsLightingProperty() &&
		!(property->ulFlags[0] & (BSShaderProperty::Specular | kEnvMapped));
	w = (noHighlight ? -1.0f : 1.0f) * (materialClass + 16.0f * (radius >= 0.0f ? (float)(int)radius : floorf(radius)));
	return true;
}
static bool MaterialWForToday(const void* Pass, float& w, bool inSpan);
static bool MaterialWFor(const void* Pass, float& w, bool inSpan, int ruleHint, int hangsHint) {
	if (LeanHooks::On) return MaterialWForLean(Pass, w, inSpan, ruleHint, hangsHint);	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x)
	return MaterialWForToday(Pass, w, inSpan);
}
static bool GpuWorldSkipMaterial(NiGeometry* geometry, const NiSourceTexture* diffuse) {
	const bool plantBlock = PlantWind::StaticsOn || (ForwardCloudShadows::Active && !ForwardCloudShadows::PlantShadows);
	if (diffuse) {
		if (RmaosDraw::HasSidecarMap(diffuse)) return true;
		if (ClothWind::S.On && ClothWind::S.CompiledIn) {
			auto cloth = ClothWind::ByTexture.find(diffuse);
			if (cloth != ClothWind::ByTexture.end() && cloth->second.second) return true;
		}
		if (plantBlock && TreeFoliagePass(diffuse)) return true;
	}
	if (plantBlock && PlantPass(geometry)) return true;
	return MaterialRulesDraw::SssModelFor(geometry, -1) > 0;
}
static void GpuWorldQueryMaterial(NiGeometry* geometry, const NiSourceTexture* diffuse, bool hangsOnSkeleton, GpuDrivenWorld::MaterialInfo& out) {
	out = {};
	out.matClass = (hangsOnSkeleton || (geometry && geometry->skinInstance)) ? 2u : 1u;
	bool lockedClass = false;
	if (!hangsOnSkeleton && geometry && geometry->skinInstance && IsFlagOrBannerName(geometry->m_pcName)) {
		out.matClass = 3u;
		lockedClass = true;
	}
	const bool plantBlock = ForwardCloudShadows::Active && !ForwardCloudShadows::PlantShadows;
	if (diffuse) {
		if (RmaosDraw::HasSidecarMap(diffuse)) {
			if (!RmaosDraw::QueryForGpuWorld(diffuse, out.rmaosTex, out.coatTex, out.rmaosAoStrength, out.rmaosMetalFromMap)) {
				out.skip = true; out.skipSub = 1u; return;
			}
		}
		if (ClothWind::ClassifyTexture(diffuse)) {
			if (ClothWind::S.On && ClothWind::S.CompiledIn) { out.skip = true; out.skipSub = 2u; return; }
			out.matClass = 3u;
			lockedClass = true;
		}
		if (TreeFoliagePass(diffuse)) {
			if (plantBlock) { out.skip = true; out.skipSub = 3u; return; }
			if (!lockedClass && (!geometry || !geometry->skinInstance)) { out.matClass = 5u; lockedClass = true; }
		}
	}
	if (PlantPass(geometry)) {
		if (plantBlock) { out.skip = true; out.skipSub = 4u; return; }
		if (!lockedClass && (!geometry || !geometry->skinInstance)) { out.matClass = 5u; lockedClass = true; }
	}
	if (PlantWind::StaticsOn && (!geometry || !geometry->skinInstance) && diffuse && PlantWind::ClassifyTexture(diffuse))
		out.plantWind = true;
	if (geometry && geometry->skinInstance && PipboyFit::S.On && PipboyFit::S.ThirdPerson && !PipboyFit::InPowerArmor && PipboyFit::OnPlayer(geometry)) { out.skip = true; out.skipSub = 5u; return; }

	out.globals = CurrentMaterialGlobals();
	if (out.globals.debugView) { out.skip = true; out.skipSub = 6u; return; }

	MaterialResolver::SurfaceInput in = {};
	in.table = &MaterialRulesDraw::Table;
	in.liveOverrides = &MaterialRulesDraw::LiveOverrides;
	in.liveMeshOverrides = &MaterialRulesDraw::LiveMeshOverrides;
	in.normDiffuse = (diffuse && diffuse->ddsPath1 && diffuse->ddsPath1[0]) ? MaterialRules::Normalize(diffuse->ddsPath1) : std::string();
	in.rmaosReady = (out.rmaosTex != nullptr);
	in.hasCoatTex = (out.coatTex != nullptr);
	in.lockedClass = lockedClass;
	in.baseClass = out.matClass;
	if (geometry) {
		BSShaderProperty* property = (BSShaderProperty*)geometry->GetProperty(NiProperty::PropertyType::kType_Shade);
		if (property && property->IsLightingProperty()) {
			const BSShaderPPLightingProperty* lighting = (const BSShaderPPLightingProperty*)property;
			const UInt32 flags = EyeMesh::Flags(property);	// (2026-12-09: + the eye bit for eyes without it, matching MaterialRulesDraw)
			in.signals.IsFaceGen = (flags & (1u << BSSP_FACEGEN)) != 0;
			in.signals.IsHair = (flags & (1u << BSSP_HAIR)) != 0;
			in.signals.IsEyeEnv = (flags & (1u << BSSP_EYE_ENVIRONMENT_MAPPING)) != 0;
			in.signals.IsWindowEnv = (flags & (1u << BSSP_WINDOW_ENVIRONMENT_MAPPING)) != 0;
			in.signals.IsRefraction = (flags & (1u << BSSP_REFRACTION)) != 0;
			in.signals.IsDecal = (flags & ((1u << BSSP_DECAL) | (1u << BSSP_DYNAMIC_DECAL))) != 0;
			in.signals.IsSkinned = (flags & 0x2u) != 0 || geometry->skinInstance != nullptr;
			in.signals.HasEnvMap = (flags & (1u << BSSP_ENVIRONMENT_MAPPING)) != 0 && !in.signals.IsFaceGen && !in.signals.IsHair && !in.signals.IsEyeEnv && !in.signals.IsWindowEnv;
			in.signals.HasEnvMask = in.signals.HasEnvMap && lighting->ppTextures[5] && lighting->ppTextures[5][0] != nullptr;
			in.signals.EnvMapScale = in.signals.HasEnvMap ? std::clamp(property->fEnvMapScale, 0.0f, 4.0f) : 0.0f;
			in.signals.HasSpecular = (flags & BSShaderProperty::Specular) != 0;
		}
		if (const NiMaterialProperty* mat = (const NiMaterialProperty*)geometry->GetProperty(NiProperty::PropertyType::kType_Material)) {
			in.signals.HasMaterial = true;
			in.signals.Glossiness = mat->fShine;
			in.signals.SpecularLuma = 0.2126f * mat->spec.r + 0.7152f * mat->spec.g + 0.0722f * mat->spec.b;
			const float emitLuma = (0.2126f * mat->emit.r + 0.7152f * mat->emit.g + 0.0722f * mat->emit.b) * mat->fEmitMult;
			in.signals.IsEmissive = emitLuma > 0.25f;
		}
		in.signals.MeshName = geometry->m_pcName;
	}

	out.resolved = MaterialResolver::ResolveSurface(out.globals, in);
	out.matClass        = out.resolved.matClass;
	out.envLive         = out.globals.envLive;
	out.envAmount       = out.globals.envAmount;
	out.envNoMask       = out.globals.envNoMask;
	out.hasRule         = out.resolved.hasRule;
	out.metal           = out.resolved.metalStrength;
	out.metalMode       = static_cast<UInt8>(out.resolved.metalMode);
	out.roughMin        = out.resolved.roughMin;
	out.roughMax        = out.resolved.roughMax;
	out.replaceAuthored = out.resolved.replaceAuthored;
	out.ruleReflective  = out.resolved.ruleReflective;
}
static void GpuWorldTouchRmaos(const NiSourceTexture* diffuse) {
	RmaosDraw::TouchForGpuWorld(diffuse);
}
static UInt64 GpuWorldDynamicStateKey() {
	UInt64 k = 0ull;
	if (ForwardCloudShadows::Active)       k |= 1ull << 0;
	if (ForwardCloudShadows::PlantShadows) k |= 1ull << 1;
	if (PipboyFit::InPowerArmor)           k |= 1ull << 2;
	if (TheShaderManager && TheShaderManager->Shaders.PBR) {
		const PBRShaders* pbr = TheShaderManager->Shaders.PBR;
		if (pbr->MaterialRulesSettings.DebugView) k |= 1ull << 3;
		k |= (UInt64)(pbr->RmaosSettings.DebugView & 0xFu) << 4;
		UInt32 occBits = 0u;
		std::memcpy(&occBits, &pbr->RmaosSettings.OcclusionNow, sizeof(occBits));
		k |= (UInt64)occBits << 16;
	}
	return k;
}
static bool MaterialWForToday(const void* Pass, float& w, bool inSpan) {
	if (!inSpan || !CapturedNormals::MaterialCompiled || !CapturedNormals::MaterialTexture) return false;
	NiGeometry* geometry = ((const PointShadowForward::RenderPassView*)Pass)->geometry;
	if (!geometry) return false;
	// UNOFFICIAL 2026-11-27 equip-weather (a 1.1.5 tester: a holstered rifle and its holster changed colour as he walked): a rigid mesh
	// hung on a skeleton's bones (a holstered or held weapon, a hat, rigid armour parts; the player's and NPCs') is worn gear (2) like
	// the skinned meshes, not a world object (1). As class 1 it took WorldSurface's dust, rust and moss, whose pattern is fixed in the
	// world, so it slid over the mesh as the actor moved; WetWorld's puddle class and SnowAccumulation now treat it as worn gear too (no wet look or puddles, no snow), as the skinned parts beside it.
	float materialClass = (geometry->skinInstance || HangsOnSkeletonToday(geometry)) ? 2.0f : 1.0f;
	BSShaderProperty* property = (BSShaderProperty*)geometry->GetProperty(NiProperty::PropertyType::kType_Shade);
	if (property && property->IsLightingProperty()) {
		NiSourceTexture** textures = ((BSShaderPPLightingProperty*)property)->ppTextures[0];
		const NiSourceTexture* diffuse = textures ? *textures : nullptr;
		if (diffuse) {
			if (ClothWind::IsKnownClothTextureFast(diffuse)) materialClass = 3.0f;
			else if (!geometry->skinInstance && (PlantPass(geometry) || TreeFoliagePass(diffuse))) materialClass = 5.0f;
		}
	}
	if (materialClass < 2.5f && geometry->skinInstance && IsFlagOrBannerName(geometry->m_pcName) && !HangsOnSkeletonToday(geometry))
		materialClass = 3.0f;
	if (materialClass < 2.5f) {
		const int sssModel = MaterialRulesDraw::SssModelFor(geometry);
		if (sssModel > 0) materialClass = (float)sssModel;
	}
	const float radius = geometry->m_kWorldBound ? std::clamp(geometry->m_kWorldBound->Radius, 0.0f, 1.0e6f) : 0.0f;
	// UNOFFICIAL 2026-11-12 (ptbump; core/CapturedNormals.h NoHighlightFlag, Includes/CapturedNormals.hlsl CapturedNoHighlight): while the
	// path tracer runs with PTMatteNoHighlight, and the shaders were compiled to read it (CAPTURED_PT: the DXVK fork), a mesh WITHOUT the
	// specular shader flag (the game draws no highlight on it, near or far, in one pass or several) sends the same value negative: its
	// record's roughness is then coded "no highlight". Otherwise positive, as always. Not a mesh with an environment map (the plain,
	// the eye's or a window's: its shine is the game's env pass, which writes no record; it keeps its recorded gloss).
	constexpr UInt32 kEnvMapped = (1u << BSSP_ENVIRONMENT_MAPPING) | (1u << BSSP_EYE_ENVIRONMENT_MAPPING) | (1u << BSSP_WINDOW_ENVIRONMENT_MAPPING);
	const bool noHighlight = CapturedNormals::NoHighlightFlag && CapturedNormals::PtCodesCompiled && property && property->IsLightingProperty() &&
		!(property->ulFlags[0] & (BSShaderProperty::Specular | kEnvMapped));
	// UNOFFICIAL 2026-11-25 MaterialSSS Phase 2: stride widened 8 -> 16 so c211.w carries models 1..15 (11..14 SSS).
	w = (noHighlight ? -1.0f : 1.0f) * (materialClass + 16.0f * floorf(radius));
	return true;
}

static void ForwardShadowsForPass(void* Pass, int ruleHint, int hangsHint = -1, bool materialStaged = false) {	// (2026-11-30 LeanHooks: ruleHint, MaterialRulesDraw::ForObject's for this pass)
	// UNOFFICIAL 2026-11-04 the flashlight's game lamp for this draw (core/FlashlightLamp.h), first: everything below reads the lamps' dimmers
	FlashlightLamp::ForPass(Pass, ShaderSplit::CurrentContext == ShaderSplit::World && CapturedNormals::InSpan);
	EnvLightFade::ForPass(Pass, ShaderSplit::CurrentContext == ShaderSplit::FirstPerson, ShaderSplit::CurrentContext == ShaderSplit::World);	// UNOFFICIAL 2026-11-04/20 (1st-person kLightingOffset + multi-lamp crossblend)
	if (ShaderSplit::CurrentContext == ShaderSplit::FirstPerson) ShadowManager::ViewModelLogDraw(((const PointShadowForward::RenderPassView*)Pass)->geometry);	// UNOFFICIAL 2026-11-04 CharacterShadowMapLog
	if (!materialStaged) {
		if (ShaderSplit::CurrentContext == ShaderSplit::World) MaterialForPass(Pass, ruleHint, hangsHint);	// UNOFFICIAL 2026-10-29 MaterialBuffer
		// UNOFFICIAL 2026-11-12/20: always send the 1st-person viewmodel's own material class whenever VmSpan is open so G-buffer v2 records
		// never inherit the last world draw's class (e.g. land or plant) and Reflections / ShadingNormals read accurate weapon materials.
		else if (ShaderSplit::CurrentContext == ShaderSplit::FirstPerson && CapturedNormals::VmSpan) MaterialForPass(Pass, ruleHint, hangsHint);
	}
	// UNOFFICIAL 2026-11-04 ForwardCloudShadows: this draw's strength (0 for plants with PlantShadows off; 2026-11-16 fast-restart: always sent,
	// 0 while off, since every outdoor record has the lookup; the plant test only while on)
	ForwardCloudShadows::ForPass(TheRenderManager->device, ForwardCloudShadows::Active && !ForwardCloudShadows::PlantShadows && PlantPass(((const PointShadowForward::RenderPassView*)Pass)->geometry),
		ShaderRecordPixel::Current && ShaderRecordPixel::Current->CloudSunFoliage);	// (2026-11-16: a grass / leaf record's strength follows PlantShadows)
	LampCountStats::Count((const PointShadowForward::RenderPassView*)Pass);
	LandLamps::ForPass((const PointShadowForward::RenderPassView*)Pass);	// UNOFFICIAL 2026-10-30 LandAllLamps: the piece's own lamps, for after VPT's write
	// UNOFFICIAL 2026-10-31 SteadyLampShadows: while a many-lamp shader is bound, its lamps (and the six with cube-map shadows) in a steady order
	const PointShadowForward::RenderPassView* lamps = ManyLamps::Bound ? ManyLamps::Steady((const PointShadowForward::RenderPassView*)Pass) : (const PointShadowForward::RenderPassView*)Pass;
	ManyLamps::ForPass(lamps, ShaderSplit::CurrentContext == ShaderSplit::FirstPerson, ShaderSplit::CurrentContext == ShaderSplit::World);	// UNOFFICIAL 2026-10-27 ManyLampsOnePass: the object's lamps in c37-c63
	LampsInOnePass::GlowForPass((const PointShadowForward::RenderPassView*)Pass);	// UNOFFICIAL ManyLampsGlow: the glow map on s4
	PointShadowForward::OnRenderPass(lamps, ShaderSplit::WorldOrScope(),	// (UNOFFICIAL 2026-11-12 [Main.Main.Scope] OwnCamera, as SetForDraw)
		ShaderSplit::CurrentContext == ShaderSplit::FirstPerson);
	ManyLamps::ParityCheck((const PointShadowForward::RenderPassView*)Pass, ShaderSplit::CurrentContext == ShaderSplit::World);	// UNOFFICIAL 2026-10-31 TableLampsParity (a test)
	ScopeSunShadows::ForDraw((const PointShadowForward::RenderPassView*)Pass);
}

// UNOFFICIAL 2026-10-26 LampsDepthFirst, step 1 (core/OnePassDepth.h): the pass drawn with depth only. Only what moves vertices is
// set up as for the real draw (cloth and plant wind: same constants as step 2's draw); the game's own setup runs as always.
static void DepthOnlyStandard(void* Pass, UInt32 Arg2, UInt32 Arg3, UInt32 Arg4) {
	IDirect3DDevice9* device = TheRenderManager->device;
	NiGeometry* geometry = ((const PointShadowForward::RenderPassView*)Pass)->geometry;
	ClothWind::ForGeometry(device, geometry, false, false);
	PlantWind::ForGeometry(device, geometry, false, false);
	ClothWind::PassGeometry = geometry;
	OnePassDepth::BeginDepth(device);
	RenderPassStandard(Pass, Arg2, Arg3, Arg4);
	OnePassDepth::EndDepth(device);
	OnePassDepth::DepthDrawn = true;
	ClothWind::PassGeometry = nullptr;
	ClothWind::AfterDraw(device);
}

// UNOFFICIAL 2026-11-05 soft particles: BSShaderNoLighting::SetupGeometryConstants 0xBC9A50 (vtable slot 0x10BB2AC), run for every
// NoLighting geometry between its shader bind and its draw. The blended ones (particles, glows, the dust storm walls) are drawn past
// RenderPassStandard/SkinnedHook, so this is where each gets its soft size.
static VirtFuncDetour NoLightingConstantsDetour;
static void __fastcall NoLightingConstantsHook(void* shader, void*, void* properties) {
	ThisStdCall(NoLightingConstantsDetour.GetOverwrittenAddr(), shader, properties);
	if (ShaderSplit::CurrentContext == ShaderSplit::World) TAAEffect::NoteWorldDraw();
	const PointShadowForward::RenderPassView* pass = *(const PointShadowForward::RenderPassView* const*)0x011F91E0;	// BSShaderManager::pCurrentRenderPass
	if (pass) ParticleShaders::ForDraw(pass->geometry, pass->passEnum, ShaderSplit::CurrentContext == ShaderSplit::World);
}

void InstallSoftParticleHook() {
	if (*(UInt32*)0x010BB2AC != 0x00BC9A50) {
		Logger::Log("Soft particles: BSShaderNoLighting::SetupGeometryConstants is already replaced (another plugin?); no fade");
		return;
	}
	NoLightingConstantsDetour.ReplaceVirtualFunc(0x010BB2AC, &NoLightingConstantsHook);
}

// UNOFFICIAL 2026-11-12 PTWaterMask ([Main.Main.RayTracing] PTWaterMask; core/WaterMask.h, docs/next/PT-COMPAT-AUDIT-2026-11-12.md item 4):
// the game's water draws of the frame's world scene, each drawn once more into the path tracer's water mask. The game draws its water
// pass groups (0x28A and up; 0x288 / 0x289 are the water's stencil-only passes) after the opaque groups and before the blended stage
// (0x00B65C60), each pass through RenderPassStandardHook below. For a pass whose geometry carries a water shade property, in the first
// world scene of the frame, on the world's own depth surface (noted as the scene starts: never the water reflection render, a cube map
// or another off-screen scene drawn in between) and writing colour, DrawIndexedPrimitive (device table slot 82) is hooked for the length
// of that one pass, as RenderBlendedHook does for its stage, and put back after it. Nothing is noted, compared or hooked unless a path
// traced frame asked for the mask in the last two frames (WaterMask::Wanted) and the camera is above water: one null check a pass.
namespace WaterMaskDraw {
	typedef HRESULT (STDMETHODCALLTYPE* DrawIndexedPrimitiveFn)(IDirect3DDevice9*, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
	static DrawIndexedPrimitiveFn Next = nullptr;
	static IDirect3DSurface9* WorldDepth = nullptr;	// the depth surface bound as the frame's first world scene starts, while the mask is wanted (compared only)
	static bool InPass = false, Stuck = false;

	static HRESULT STDMETHODCALLTYPE DrawHook(IDirect3DDevice9* Device, D3DPRIMITIVETYPE Type, INT Base, UINT MinIndex, UINT Vertices, UINT Start, UINT Count) {
		const HRESULT result = Next(Device, Type, Base, MinIndex, Vertices, Start, Count);
		if (InPass && SUCCEEDED(result)) {
			// a draw that shows water: colour written, depth tested (the mask takes the draw's own z test: nothing behind a wall)
			DWORD colour = 0, ztest = D3DZB_FALSE;
			Device->GetRenderState(D3DRS_COLORWRITEENABLE, &colour);
			Device->GetRenderState(D3DRS_ZENABLE, &ztest);
			if (colour != 0 && ztest != D3DZB_FALSE)
				WaterMask::Redraw(Device, TheFrameRateManager->FrameNumber, [&]() { return Next(Device, Type, Base, MinIndex, Vertices, Start, Count); });
		}
		return result;
	}

	static void BeginWorld(bool firstWorldOfFrame) {
		WorldDepth = nullptr;
		// (the camera under water: left as it was, the surface seen from below is not masked)
		if (Stuck || !firstWorldOfFrame || !TheFrameRateManager || !WaterMask::WaterWanted(TheFrameRateManager->FrameNumber) || TheShaderManager->GameState.isUnderwater) return;
		IDirect3DSurface9* depth = nullptr;
		TheRenderManager->device->GetDepthStencilSurface(&depth);
		WorldDepth = depth;
		if (depth) {
			depth->Release();
			WaterMask::WaterTrackedFrame = TheFrameRateManager->FrameNumber;
		}
	}

	static void EndWorld() { WorldDepth = nullptr; }

	static bool IsWaterPass(const PointShadowForward::RenderPassView* pass) {
		if (!WorldDepth || ShaderSplit::CurrentContext != ShaderSplit::World || !pass || !pass->geometry) return false;
		if (pass->passEnum == 0x288 || pass->passEnum == 0x289) return false;	// the water's stencil passes: no water colour of their own
		NiShadeProperty* shade = (NiShadeProperty*)pass->geometry->GetProperty(NiProperty::kType_Shade);
		if (!shade || shade->m_eShaderType != NiShadeProperty::kProp_Water) return false;
		IDirect3DDevice9* device = TheRenderManager->device;
		IDirect3DSurface9* depth = nullptr;
		device->GetDepthStencilSurface(&depth);
		if (depth) depth->Release();
		return depth == WorldDepth;
	}

	// Round one water pass's RenderPassStandard: its draws go out through DrawHook.
	struct PassScope {
		bool hooked = false;
		explicit PassScope(const PointShadowForward::RenderPassView* pass) {
			if (!IsWaterPass(pass)) return;
			void** table = *(void***)TheRenderManager->device;
			if (table[82] == (void*)&DrawHook) return;	// (never nested: left to the outer scope)
			DWORD old = 0;
			if (!VirtualProtect(&table[82], sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) return;
			Next = (DrawIndexedPrimitiveFn)table[82];
			table[82] = (void*)&DrawHook;
			VirtualProtect(&table[82], sizeof(void*), old, &old);
			hooked = InPass = true;
		}
		~PassScope() {
			if (!hooked) return;
			InPass = false;
			void** table = *(void***)TheRenderManager->device;
			DWORD old = 0;
			if (table[82] == (void*)&DrawHook && VirtualProtect(&table[82], sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) {
				table[82] = (void*)Next;
				VirtualProtect(&table[82], sizeof(void*), old, &old);
			}
			else {
				// something else put its own entry there during the pass (or the page could not be written): ours may stay under it, passing
				// every draw on (InPass false). Hooking again on top would call round in a ring: no mask for the rest of the session.
				Stuck = true;
				Logger::Log("[WARNING] UNOFFICIAL RT path trace: PTWaterMask: the draw hook could not be taken out after a water pass: the water mask is off for the session.");
			}
		}
	};
}

// UNOFFICIAL: scope first-person weapon metal parameters to geometry under the player's WeaponNode
// so 1st-person hands, gloves, sleeves, and the Pip-Boy keep 3rd-person world defaults.
static bool IsFirstPersonWeaponGeometry(const NiAVObject* geo) {
	if (!geo || !Player || !Player->firstPersonSkinInfo) return false;
	const NiAVObject* weapon = (const NiAVObject*)Player->firstPersonSkinInfo->WeaponNode;
	if (!weapon) return false;
	const NiAVObject* prev = nullptr;
	for (int depth = 0; geo && geo != prev && depth < 32; ++depth) {
		if (geo == weapon) return true;
		prev = geo;
		geo = geo->m_parent;
	}
	return false;
}

static float OuterLodDitherOffset() {
	TAAEffect* taa = TheShaderManager ? TheShaderManager->Effects.TAA : nullptr;
	if (!taa || !taa->IsJitterActive()) return 0.0f;
	const UInt32 fn = TheFrameRateManager ? TheFrameRateManager->FrameNumber : AlphaHash::Frame;
	return 5.588238f * (float)(fn % 64u);
}

static void OuterRingResolveMaterial(const char* diffPath, uint32_t flags, float envMapScale, bool hasEnvMask, float specPower, bool isEmissive, OuterRingLod::OuterMatResolved& out) {
	out = {};
	out.globals = CurrentMaterialGlobals();
	out.noHighlightGlobal = out.globals.noHighlightGlobal;
	out.envLive           = out.globals.envLive;
	out.envAmount         = out.globals.envAmount;
	out.envNoMask         = out.globals.envNoMask;
	out.rmaosOn           = out.globals.rmaosEnabled;
	out.rmaosAoStrength   = out.globals.rmaosAoStrength;
	out.rmaosMetalFromMap = out.globals.rmaosMetalFromMap;

	MaterialResolver::SurfaceInput in = {};
	in.table = &MaterialRulesDraw::Table;
	in.liveOverrides = &MaterialRulesDraw::LiveOverrides;
	in.normDiffuse = (diffPath && diffPath[0]) ? MaterialRules::Normalize(diffPath) : std::string();
	in.signals.HasEnvMap    = (flags & 0x4000u) != 0u;
	in.signals.HasEnvMask   = hasEnvMask;
	in.signals.EnvMapScale  = in.signals.HasEnvMap ? std::clamp(envMapScale, 0.0f, 4.0f) : 0.0f;
	in.signals.HasSpecular  = (flags & 0x0004u) != 0u;
	in.signals.HasMaterial  = true;
	in.signals.Glossiness   = specPower;
	in.signals.SpecularLuma = in.signals.HasSpecular ? 0.5f : 0.0f;
	in.signals.IsEmissive   = isEmissive;

	out.resolved = MaterialResolver::ResolveSurface(out.globals, in);
	out.matClass        = out.resolved.matClass;
	out.hasRule         = out.resolved.hasRule;
	out.metal           = out.resolved.metalStrength;
	out.metalMode       = static_cast<uint8_t>(out.resolved.metalMode);
	out.roughMin        = out.resolved.roughMin;
	out.roughMax        = out.resolved.roughMax;
	out.replaceAuthored = out.resolved.replaceAuthored;
}

static bool sOuterLodClipSet = false;
static bool gSkipWaterPlanarThisFrame = false;

struct WaterDepthCullState {
	bool valid = false;
	NiPoint3 camPos = {};
	NiPoint3 fwd = {}, up = {}, side = {};
	float l = 0.0f, r = 0.0f, b = 0.0f, t = 0.0f, zNear = 0.0f, zFar = 0.0f;
	float invL = 1.0f, invR = 1.0f, invB = 1.0f, invT = 1.0f;
};
static WaterDepthCullState gWaterDepthCull = {};

static void SetupWaterDepthCull(NiCamera* cam) {
	gWaterDepthCull.valid = false;
	if (!cam || cam->Frustum.Ortho) return;
	const NiFrustum& f = cam->Frustum;
	if (f.Right <= f.Left || f.Top <= f.Bottom || f.Far <= f.Near || f.Near < 0.0f) return;
	const NiMatrix33& axes = cam->m_worldTransform.rot;
	gWaterDepthCull.camPos = cam->m_worldTransform.pos;
	gWaterDepthCull.fwd    = { axes.data[0][0], axes.data[1][0], axes.data[2][0] };
	gWaterDepthCull.up     = { axes.data[0][1], axes.data[1][1], axes.data[2][1] };
	gWaterDepthCull.side   = { axes.data[0][2], axes.data[1][2], axes.data[2][2] };
	gWaterDepthCull.l = f.Left; gWaterDepthCull.r = f.Right;
	gWaterDepthCull.b = f.Bottom; gWaterDepthCull.t = f.Top;
	gWaterDepthCull.zNear = f.Near; gWaterDepthCull.zFar = f.Far;
	gWaterDepthCull.invL = sqrtf(1.0f + f.Left * f.Left);
	gWaterDepthCull.invR = sqrtf(1.0f + f.Right * f.Right);
	gWaterDepthCull.invB = sqrtf(1.0f + f.Bottom * f.Bottom);
	gWaterDepthCull.invT = sqrtf(1.0f + f.Top * f.Top);
	gWaterDepthCull.valid = true;
}

static bool IsWaterDepthPassOutsideFrustum(NiGeometry* geo) {
	if (!geo || !gWaterDepthCull.valid) return false;
	const NiShadeProperty* sp = (const NiShadeProperty*)geo->GetProperty(NiProperty::kType_Shade);
	if (!sp || (sp->m_eShaderType != NiShadeProperty::kProp_Lighting && sp->m_eShaderType != NiShadeProperty::kProp_Water))
		return false;
	const NiBound* bound = geo->GetWorldBound();
	if (!bound || bound->Radius <= 0.0f) return false;
	const float dx = bound->Center.x - gWaterDepthCull.camPos.x;
	const float dy = bound->Center.y - gWaterDepthCull.camPos.y;
	const float dz = bound->Center.z - gWaterDepthCull.camPos.z;
	const float vz = dx * gWaterDepthCull.fwd.x + dy * gWaterDepthCull.fwd.y + dz * gWaterDepthCull.fwd.z;
	const float rad = bound->Radius + 64.0f;
	if (vz + rad < gWaterDepthCull.zNear || vz - rad > gWaterDepthCull.zFar) return true;
	const float vx = dx * gWaterDepthCull.side.x + dy * gWaterDepthCull.side.y + dz * gWaterDepthCull.side.z;
	if (vx - gWaterDepthCull.l * vz < -rad * gWaterDepthCull.invL) return true;
	if (gWaterDepthCull.r * vz - vx < -rad * gWaterDepthCull.invR) return true;
	const float vy = dx * gWaterDepthCull.up.x + dy * gWaterDepthCull.up.y + dz * gWaterDepthCull.up.z;
	if (vy - gWaterDepthCull.b * vz < -rad * gWaterDepthCull.invB) return true;
	if (gWaterDepthCull.t * vz - vy < -rad * gWaterDepthCull.invT) return true;
	return false;
}

static bool ShouldSkipWaterDepthPass(const void* pass) {
	if (!gSkipWaterPlanarThisFrame || !gWaterDepthCull.valid || !pass) return false;
	const PointShadowForward::RenderPassView* rpv = (const PointShadowForward::RenderPassView*)pass;
	return rpv->geometry && IsWaterDepthPassOutsideFrustum(rpv->geometry);
}

// Preserve masked EnvMap / LiveCube detail on first-person weapons authored with SF_SPECULAR=0 and SF_ENVIRONMENT_MAPPING=1
// (no _rmaos map): their base pass has no METAL/SPECULAR bit in GBufferV2 and holds all steel wear/scratches in the _s env mask.
// Suppress ReplaceForward (c36.x) and WithMetal dimming (c34.x) during their 0x244-0x24B env-map pass so EnvTemplate renders intact.
struct Spec0EnvWeaponScope {
	IDirect3DDevice9* device = nullptr;
	PBRShaders* pbr = nullptr;
	bool active = false;
	float savedReplaceX = 0.0f;
	float savedMetalX = 0.0f;

	static bool EnvPsBound() {
		const char* name = ShaderRecordPixel::Current ? ShaderRecordPixel::Current->Name : nullptr;
		return name && (!strcmp(name, "SLS2057.pso") || !strcmp(name, "SLS2058.pso"));
	}

	Spec0EnvWeaponScope(const PointShadowForward::RenderPassView* pass, IDirect3DDevice9* dev) : device(dev) {
		if (!dev || ShaderSplit::CurrentContext != ShaderSplit::FirstPerson || !pass || !pass->geometry) return;
		if (pass->passEnum < 0x244 || pass->passEnum > 0x24B) return;
		if (RmaosDraw::ThisDraw) return;
		if (!IsFirstPersonWeaponGeometry(pass->geometry)) return;
		BSShaderProperty* prop = (BSShaderProperty*)pass->geometry->GetProperty(NiProperty::PropertyType::kType_Shade);
		if (!prop) return;
		const UInt32 flags = EyeMesh::Flags(prop);
		if ((flags & BSShaderProperty::Specular) != 0u) return;
		if ((flags & (1u << BSSP_ENVIRONMENT_MAPPING)) == 0u) return;
		if ((flags & ((1u << BSSP_EYE_ENVIRONMENT_MAPPING) | (1u << BSSP_WINDOW_ENVIRONMENT_MAPPING))) != 0u) return;
		active = true;
		savedReplaceX = ReflMaterial::ForwardReplace[0];
		ReflMaterial::ForwardReplace[0] = 0.0f;
		if (EnvPsBound()) dev->SetPixelShaderConstantF(36, ReflMaterial::ForwardReplace, 1);
		pbr = TheShaderManager ? TheShaderManager->Shaders.PBR : nullptr;
		if (pbr) {
			savedMetalX = pbr->Constants.Metal.x;
			pbr->Constants.Metal.x = 0.0f;
			dev->SetPixelShaderConstantF(34, (const float*)&pbr->Constants.Metal, 1);
		}
	}

	~Spec0EnvWeaponScope() {
		if (!active || !device) return;
		ReflMaterial::ForwardReplace[0] = savedReplaceX;
		if (EnvPsBound()) device->SetPixelShaderConstantF(36, ReflMaterial::ForwardReplace, 1);
		if (pbr) {
			pbr->Constants.Metal.x = savedMetalX;
			device->SetPixelShaderConstantF(34, (const float*)&pbr->Constants.Metal, 1);
		}
	}
};

void __cdecl RenderPassStandardHook(void* Pass, UInt32 Arg2, UInt32 Arg3, UInt32 Arg4) {
	HookTimer::Scope _htStd(HookTimer::kRenderPassStandardHook);
	OnePassDepth::HookSeen = true;
	if (OnePassDepth::InDepth) { DepthOnlyStandard(Pass, Arg2, Arg3, Arg4); return; }	// UNOFFICIAL LampsDepthFirst, step 1
	TerrainProbe::Note((const PointShadowForward::RenderPassView*)Pass);	// UNOFFICIAL 2026-10-17 terrain study, diagnostic
#if NVR_TEST_TOOLS
	LampsInOnePass::Census::Note(Pass, ShaderSplit::CurrentContext == ShaderSplit::World);	// UNOFFICIAL, diagnostic (F10 only)
	if (ShaderSplit::CurrentContext == ShaderSplit::World || ShaderSplit::CurrentContext == ShaderSplit::FirstPerson)	// UNOFFICIAL, diagnostic: PbrPopLog
		PbrPop::PopLog::Note((const PointShadowForward::RenderPassView*)Pass, ShaderSplit::CurrentContext == ShaderSplit::FirstPerson ? 1 : 0);
#endif
	// All geometry/pass skips (WaterDepthCull, CasterView, DeferredRenderer, DeferredTransparents, FoldFog, FoldHighlights,
	// RmaosDraw::ShouldSkipEnvPassEarly, HiddenObjectCulling::ShouldSkipEarly, LampScissor::ShouldSkipEarly) run in
	// RenderPassImmediatelyHook (0x00B994F0) before BeginPass/DisableNonVolatileConstantsForPass.
	PassSums::BeforePass(Pass, ShaderSplit::CurrentContext == ShaderSplit::World, TheRenderManager->device);	// UNOFFICIAL ExactPassSums
	ClothWind::ForGeometry(TheRenderManager->device, ((const PointShadowForward::RenderPassView*)Pass)->geometry, false, ShaderSplit::CurrentContext == ShaderSplit::FirstPerson);	// UNOFFICIAL cloth wind
	PlantWind::ForGeometry(TheRenderManager->device, ((const PointShadowForward::RenderPassView*)Pass)->geometry, false, ShaderSplit::CurrentContext == ShaderSplit::FirstPerson);	// UNOFFICIAL 2026-10-20 plant wind (cleaned by ClothWind::AfterDraw)
	(void)HiddenObjectCulling::Before(Pass, ShaderSplit::CurrentContext == ShaderSplit::World);	// occlusion query setup only; lamp-pass skips handled in 0x00B994F0
	if (ShaderSplit::CurrentContext == ShaderSplit::World) { BeatSeries::Add(BeatSeries::WorldPasses); if (HiddenObjectCulling::BoundLamp) BeatSeries::Add(BeatSeries::LampPasses); }	// UNOFFICIAL 2026-11-11 BeatSeries (the pass is drawn)
	ReflectionProbe::OnObject(Pass, false);
	const int ruleHint = MaterialRulesDraw::ForObject((const PointShadowForward::RenderPassView*)Pass);	// UNOFFICIAL material rules (2026-11-30 LeanHooks: its rule, for ForwardShadowsForPass)
	if (ShaderSplit::CurrentContext == ShaderSplit::FirstPerson) {
		if (PBRShaders* pbr = TheShaderManager->Shaders.PBR)
			pbr->SetFirstPersonWeapon(TheRenderManager->device, IsFirstPersonWeaponGeometry(((const PointShadowForward::RenderPassView*)Pass)->geometry));
	}
	RmaosDraw::ForObject((const PointShadowForward::RenderPassView*)Pass);	// UNOFFICIAL _rmaos maps
	NiGeometry* passGeo = ((const PointShadowForward::RenderPassView*)Pass)->geometry;
	int hangsSkeleton = (passGeo && passGeo->skinInstance) ? 1 : -1;
	auto getHangsOnSkeleton = [&]() -> bool {
		if (hangsSkeleton < 0) hangsSkeleton = (passGeo && HangsOnSkeleton(passGeo)) ? 1 : 0;
		return hangsSkeleton != 0;
	};
	bool materialStaged = false;
	if (ShaderSplit::CurrentContext == ShaderSplit::World || (ShaderSplit::CurrentContext == ShaderSplit::FirstPerson && CapturedNormals::VmSpan)) {
		float matW = 0.0f;
		if (MaterialWFor(Pass, matW, CapturedNormals::InSpan, ruleHint, hangsSkeleton)) PbrPop::SpecFade::SetMaterialPending(matW);
		materialStaged = true;
	}
	{	// UNOFFICIAL SpecularFade, and FoldHighlights' switches for this draw (same constant)
		float fold = 0.0f, foldVertexColor = 0.0f;
		FoldHighlights::ForDraw(TheRenderManager->device, Pass, ShaderSplit::CurrentContext == ShaderSplit::World, fold, foldVertexColor);
		PbrPop::SpecFade::ForDraw(TheRenderManager->device, passGeo, fold, foldVertexColor);
	}
	CharacterObjectReach::ForDraw(TheRenderManager->device, passGeo, ShaderSplit::CurrentContext == ShaderSplit::World);	// UNOFFICIAL 2026-10-23
	NpcCharacterMaps::ForDraw(TheRenderManager->device, (const NiAVObject*)passGeo, ShaderSplit::CurrentContext == ShaderSplit::World, false);	// UNOFFICIAL 2026-11-08
	// (2026-11-27 equip-weather: not a rigid mesh on a skeleton's bones: the dust's patches are fixed in the world too and slid over a carried weapon)
	DustDraw::ForDraw(TheRenderManager->device, DustDraw::Compiled && ShaderSplit::CurrentContext == ShaderSplit::World && !getHangsOnSkeleton());	// 2026-11-04: a static mesh in the world scene takes dust
	ForwardShadowsForPass(Pass, ruleHint, hangsSkeleton, materialStaged);
	(void)LampScissor::Before((const PointShadowForward::RenderPassView*)Pass, ShaderSplit::CurrentContext == ShaderSplit::World, false);	// scissor clip only; offscreen lamp skips handled in 0x00B994F0
	ClothWind::PassGeometry = ((const PointShadowForward::RenderPassView*)Pass)->geometry;	// UNOFFICIAL 2026-10-19 cloth: SetShadersHook notes this object
#if NVR_TEST_TOOLS
	CasterView::BeforeDraw(TheRenderManager->device, Pass, ShaderSplit::CurrentContext == ShaderSplit::World);	// UNOFFICIAL 2026-10-28, diagnostic
#endif
	const bool hasReflMat = RmaosDraw::ThisDraw || (ruleHint > 0) || (ruleHint == -2);
	ReflMaterial::NeutralBegin(Pass, ((const PointShadowForward::RenderPassView*)Pass)->geometry, ShaderSplit::CurrentContext == ShaderSplit::World,
		ShaderSplit::CurrentContext == ShaderSplit::FirstPerson, hasReflMat, TheRenderManager->device);	// UNOFFICIAL 2026-11-07 perf-mirrorfix: every pass's own alpha
	ReflMaterial::ForPass(Pass, ((const PointShadowForward::RenderPassView*)Pass)->geometry, ShaderSplit::CurrentContext == ShaderSplit::World,
		ShaderSplit::CurrentContext == ShaderSplit::FirstPerson, hasReflMat, TheRenderManager->device);	// UNOFFICIAL MaterialAware reflections
	const bool countOpt = OnePassDepth::Count && GpuTimer::Enabled && ShaderSplit::CurrentContext == ShaderSplit::World &&
		OnePassDepth::IsOpt(((const PointShadowForward::RenderPassView*)Pass)->passEnum);	// UNOFFICIAL LampsDepthFirstCount (test aid)
	if (countOpt) OnePassDepth::Counts::Before(TheRenderManager->device);
	if (ShaderSplit::CurrentContext == ShaderSplit::World) TAAEffect::NoteWorldDraw();	// UNOFFICIAL 2026-10-27 RenderScale: a check of the viewport
	else if (ShaderSplit::CurrentContext == ShaderSplit::FirstPerson) TAAEffect::NoteWorldDraw(true);	// v2: the weapon into the world's rect
	else if (IsInVanillaDoFDepthPass()) TAAEffect::NoteDoFDepthDraw();	// UNOFFICIAL 2026-11-22: track vanilla DoF depth drawn after World/FirstPerson contexts
	// UNOFFICIAL 2026-10-28 far land: a land piece wholly past the tessellation's FadeEnd is drawn untessellated (before its bind)
	DxvkCompute::DisplaceLandPass(((const PointShadowForward::RenderPassView*)Pass)->geometry, ((const PointShadowForward::RenderPassView*)Pass)->passEnum,
		ShaderSplit::CurrentContext == ShaderSplit::World ? DxvkCompute::kDisplaceWorld :
		ShaderSplit::CurrentContext == ShaderSplit::Reflections ? DxvkCompute::kDisplaceReflection : DxvkCompute::kDisplaceOther);
	GameEyes::Before((const PointShadowForward::RenderPassView*)Pass);	// UNOFFICIAL GameShaderEyes, per draw
	DisplaceHeight::Geometry = ((const PointShadowForward::RenderPassView*)Pass)->geometry;	// UNOFFICIAL 2026-11-01 SameHeight
	AlphaHash::ForPass(((const PointShadowForward::RenderPassView*)Pass)->geometry, ShaderSplit::CurrentContext == ShaderSplit::World, TheRenderManager->device);	// UNOFFICIAL 2026-11-03 SmoothCutouts
	{
		WaterMaskDraw::PassScope waterMask((const PointShadowForward::RenderPassView*)Pass);	// UNOFFICIAL 2026-11-12 PTWaterMask: a water pass's draws once more into the path tracer's water mask (nothing otherwise)
		// UNOFFICIAL 2026-11-14 MergeCopies (test only, core/MergeCopies.h): a planned pass-0xFC entry of the world's main list: the first of
		// its group drawn with its copies as one instanced draw, a merged copy's engine setup skipped (every NVR step above and below still
		// runs for it), or the self-check
		auto isBSShaderProp = [](const NiProperty* sp) -> bool {
			if (!sp) return false;
			const UInt32 vt = *(const UInt32*)sp;
			if (vt == 0x10AE0D0u || vt == 0x10B9910u) return true;	// BSShaderPPLightingProperty, Lighting30ShaderProperty
			thread_local static const NiRTTI* sBsRtti = nullptr;
			const NiRTTI* r = sp->GetRTTI();
			if (sBsRtti) {
				for (; r; r = r->parent) if (r == sBsRtti) return true;
				return false;
			}
			for (; r; r = r->parent) {
				if (r->name && std::strcmp(r->name, "BSShaderProperty") == 0) {
					sBsRtti = r;
					return true;
				}
			}
			return false;
		};
		const bool worldCtx = (ShaderSplit::CurrentContext == ShaderSplit::World);
		const PointShadowForward::RenderPassView* rpv = (const PointShadowForward::RenderPassView*)Pass;
		const bool outerActive = worldCtx && GpuDrivenWorld::IsOuterActive();
		// Phase 5: direct propertyState read avoids GetProperty(kType_Shade) linked-list walk.
		const NiProperty* spCached = (worldCtx && (outerActive || TextureOffload::detail::Enabled) && rpv && rpv->geometry)
			? (const NiProperty*)rpv->geometry->propertyState.m_spShadeProperty : nullptr;
		BSShaderProperty* bssCached = isBSShaderProp(spCached) ? static_cast<BSShaderProperty*>(const_cast<NiProperty*>(spCached)) : nullptr;
		bool hasRefFid = false;
		UInt32 cachedRefFid = 0u;
		auto getRefFid = [&]() -> UInt32 {
			if (!hasRefFid) {
				cachedRefFid = (rpv && rpv->geometry) ? GpuDrivenWorld::ResolveGeometryRefFid(rpv->geometry) : 0u;
				hasRefFid = true;
			}
			return cachedRefFid;
		};
		if (worldCtx && outerActive && rpv && rpv->geometry && !rpv->geometry->skinInstance) {
			const bool isLodOrBillboard = bssCached && (((bssCached->ulFlags[1] & 0x4u) != 0u) || ((bssCached->ulFlags[0] & BSShaderProperty::Tree_Billboard) != 0u));
			// Phase 5: skip SEH SafeResolveGeometryRefFid parent-walk on actor head/hair/gear parts (never OuterRingLod statics).
			const bool isActorPart = (bssCached && (bssCached->ulFlags[0] & (BSShaderProperty::FaceGen | BSShaderProperty::Hair)) != 0u) || getHangsOnSkeleton();
			if (!isLodOrBillboard && !isActorPart) {
				const UInt32 refFid = getRefFid();
				const bool outerCov = (refFid != 0u) && GpuDrivenWorld::IsOuterRefCovered(refFid);
				if (outerCov && bssCached && bssCached->fFadeAlpha > 0.001f && bssCached->fFadeAlpha < 1.0f)
					bssCached->fFadeAlpha = 1.0f;
				if (outerCov)
					GpuDrivenWorld::NotifyNearRefDrawn(refFid);
			}
		}
		DeferredRenderer::BeforeDraw(Pass, (worldCtx || DeferredRenderer::ViewModelRoot), TheRenderManager->device);	// UNOFFICIAL 2026-11-14 fd-fixes: a blended draw takes the forward record
		if (DeferredRenderer::SwappedFrom) RmaosDraw::AfterBind();
		if (DeepProbe::CensusActive()) DeepProbe::NoteDraw(rpv->geometry, false, (int)ShaderSplit::CurrentContext);
		bool appliedOuterClip = false;
		{
			const BSShaderProperty* bss = bssCached;
			float clipBox[4] = {};
			const bool isObjLodFlag = bss && (bss->ulFlags[1] & 0x4u) != 0u;
			// Imposter REFRs (XSRF extra data, e.g. Strip animated neon) get ulFlags[1] |= 0x4 from TESObjectREFR,
			// but hang under a BSFadeNode with a linked TESObjectREFR* (real BGSDistantObjectBlock Object LOD has refFid == 0).
			const bool clipObjLod = outerActive && isObjLodFlag &&
			    getRefFid() == 0u &&
			    OuterRingLod::GetActiveLodClipParams(OuterLodDitherOffset(), clipBox);
			const bool clipTreeLod = !clipObjLod && outerActive && bss &&
			    (bss->ulFlags[0] & BSShaderProperty::Tree_Billboard) != 0u &&
			    OuterRingLod::GetActiveTreeBillboardClipParams(OuterLodDitherOffset(), clipBox);
			if (clipObjLod || clipTreeLod) {
				TheRenderManager->device->SetPixelShaderConstantF(95, clipBox, 1);
				sOuterLodClipSet = true;
				appliedOuterClip = true;
				static bool sLoggedClip = false;
				if (!sLoggedClip && clipObjLod) {
					sLoggedClip = true;
					Logger::Log("UNOFFICIAL OuterRingLod: first Object LOD draw feathered via c95 (pass=0x%03X r=%.0f invF=%.6f)",
						(unsigned)rpv->passEnum, clipBox[0], clipBox[1]);
				}
				static bool sLoggedTreeClip = false;
				if (!sLoggedTreeClip && clipTreeLod) {
					sLoggedTreeClip = true;
					Logger::Log("UNOFFICIAL OuterRingLod: first Tree_Billboard LOD draw feathered via c95 (pass=0x%03X r=%.0f invF=%.6f)",
						(unsigned)rpv->passEnum, clipBox[0], clipBox[1]);
				}
			} else if (sOuterLodClipSet) {
				static constexpr float kZeroClip[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
				TheRenderManager->device->SetPixelShaderConstantF(95, kZeroClip, 1);
				sOuterLodClipSet = false;
			}
			if (TextureOffload::detail::Enabled && bss && !rpv->geometry->skinInstance && !getHangsOnSkeleton()) {
				const UInt32 propVtbl = *(const UInt32*)bss;
				if ((propVtbl == 0x10AE0D0u || propVtbl == 0x10B9910u) &&
					!(bss->ulFlags[0] & (BSShaderProperty::Landscape | BSShaderProperty::FaceGen | BSShaderProperty::Hair | BSShaderProperty::Model_Space_Normals | BSShaderProperty::Tree_Billboard))) {
					const BSShaderPPLightingProperty* lighting = (const BSShaderPPLightingProperty*)bss;
					if (lighting->ppTextures[0] && lighting->ppTextures[0][0])
						TextureOffload::ObserveWorldTexture(TheRenderManager->device, lighting->ppTextures[0][0]);
					if (lighting->ppTextures[1] && lighting->ppTextures[1][0])
						TextureOffload::ObserveWorldTexture(TheRenderManager->device, lighting->ppTextures[1][0]);
					if (lighting->ppTextures[2] && lighting->ppTextures[2][0])
						TextureOffload::ObserveWorldTexture(TheRenderManager->device, lighting->ppTextures[2][0]);
				}
			}
		}
		{
			Spec0EnvWeaponScope spec0EnvWeapon((const PointShadowForward::RenderPassView*)Pass, TheRenderManager->device);
			HookTimer::ExcludeScope _htVanilla(_htStd);
			if (MergeCopies::InList) MergeCopies::Entry(Pass, Arg2, Arg3, Arg4, RenderPassStandard);
			else RenderPassStandard(Pass, Arg2, Arg3, Arg4);
		}
		if (appliedOuterClip) {
			static constexpr float kZeroClip[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
			TheRenderManager->device->SetPixelShaderConstantF(95, kZeroClip, 1);
			sOuterLodClipSet = false;
		}
	}
	DeferredRenderer::AfterDraw(Pass, (ShaderSplit::CurrentContext == ShaderSplit::World || DeferredRenderer::ViewModelRoot));	// UNOFFICIAL 2026-11-14 full deferred renderer: mark / count
	DeferredTransparents::AfterDraw(Pass, ShaderSplit::CurrentContext == ShaderSplit::World);	// UNOFFICIAL 2026-11-15 forward+: mark / count
	RmaosDraw::AfterObject();	// UNOFFICIAL 2026-11-09 FromGameData: nothing inherited by the next draw
	AlphaHash::AfterPass(TheRenderManager->device);
	FlashlightLamp::AfterPass();	// UNOFFICIAL 2026-11-04 the flashlight's game lamp back to its own dimmer
	EnvLightFade::AfterPass();
	DisplaceHeight::Geometry = nullptr;
	GameEyes::After();
	if (ShaderSplit::CurrentContext == ShaderSplit::World) ObjectMotion::NoteRigid(((const PointShadowForward::RenderPassView*)Pass)->geometry);	// UNOFFICIAL 2026-10-29 ObjectMotion
	if (countOpt) OnePassDepth::Counts::After();
	ManyLamps::AfterDraw((const PointShadowForward::RenderPassView*)Pass);	// UNOFFICIAL ManyLampsOnePass: the first person's lighting offset
	LampsInOnePass::GlowAfterDraw(Pass);	// UNOFFICIAL ManyLampsGlow (statistics)
	ReflMaterial::AfterPass(TheRenderManager->device);
	ReflMaterial::NeutralEnd(TheRenderManager->device);	// (perf-mirrorfix)
#if NVR_TEST_TOOLS
	FoldHighlights::AfterDraw(TheRenderManager->device);	// UNOFFICIAL, diagnostic
	CasterView::After(TheRenderManager->device);	// UNOFFICIAL 2026-10-28, diagnostic
#endif
	ClothWind::PassGeometry = nullptr;
	ClothWind::AfterDraw(TheRenderManager->device);	// UNOFFICIAL 2026-10-19: no cloth values left behind for other draws
	LampScissor::After();
	HiddenObjectCulling::After();
	PointShadowForward::NoteDraw((const PointShadowForward::RenderPassView*)Pass, ShaderSplit::CurrentContext == ShaderSplit::World);	// LogLamps diagnostic
}

void __cdecl RenderPassSkinnedHook(void* Pass, UInt32 Arg2, UInt32 Arg3, UInt32 Arg4) {
	HookTimer::Scope _htSkin(HookTimer::kRenderPassSkinnedHook);
	if (OnePassDepth::InDepth) { if (GpuTimer::Enabled) OnePassDepth::StatSkinned += 1; return; }	// UNOFFICIAL LampsDepthFirst: no depth step (step 2 draws it)
#if NVR_TEST_TOOLS
	LampsInOnePass::Census::Note(Pass, ShaderSplit::CurrentContext == ShaderSplit::World);	// UNOFFICIAL, diagnostic (F10 only)
	if (ShaderSplit::CurrentContext == ShaderSplit::World || ShaderSplit::CurrentContext == ShaderSplit::FirstPerson)	// UNOFFICIAL, diagnostic: PbrPopLog
		PbrPop::PopLog::Note((const PointShadowForward::RenderPassView*)Pass, ShaderSplit::CurrentContext == ShaderSplit::FirstPerson ? 1 : 0);
#endif
	// All geometry/pass skips run in RenderPassImmediatelyHook (0x00B994F0) before BeginPass/DisableNonVolatileConstantsForPass.
	PassSums::BeforePass(Pass, ShaderSplit::CurrentContext == ShaderSplit::World, TheRenderManager->device);	// UNOFFICIAL ExactPassSums
	ClothWind::ForGeometry(TheRenderManager->device, ((const PointShadowForward::RenderPassView*)Pass)->geometry, false, ShaderSplit::CurrentContext == ShaderSplit::FirstPerson);	// UNOFFICIAL cloth wind
	PipboyFit::ForGeometry(((const PointShadowForward::RenderPassView*)Pass)->geometry, ShaderSplit::CurrentContext == ShaderSplit::FirstPerson);	// UNOFFICIAL 2026-11-03 PipboyFit
	(void)HiddenObjectCulling::Before(Pass, ShaderSplit::CurrentContext == ShaderSplit::World);	// occlusion query setup only; skips handled in 0x00B994F0
	if (ShaderSplit::CurrentContext == ShaderSplit::World) { BeatSeries::Add(BeatSeries::WorldPasses); if (HiddenObjectCulling::BoundLamp) BeatSeries::Add(BeatSeries::LampPasses); }	// UNOFFICIAL 2026-11-11 BeatSeries (the pass is drawn)
	ReflectionProbe::OnObject(Pass, true);
	const int ruleHint = MaterialRulesDraw::ForObject((const PointShadowForward::RenderPassView*)Pass);	// UNOFFICIAL material rules (2026-11-30 LeanHooks: its rule, for ForwardShadowsForPass)
	if (ShaderSplit::CurrentContext == ShaderSplit::FirstPerson) {
		if (PBRShaders* pbr = TheShaderManager->Shaders.PBR)
			pbr->SetFirstPersonWeapon(TheRenderManager->device, IsFirstPersonWeaponGeometry(((const PointShadowForward::RenderPassView*)Pass)->geometry));
	}
	RmaosDraw::ForObject((const PointShadowForward::RenderPassView*)Pass);	// UNOFFICIAL _rmaos maps
	bool materialStaged = false;
	if (ShaderSplit::CurrentContext == ShaderSplit::World || (ShaderSplit::CurrentContext == ShaderSplit::FirstPerson && CapturedNormals::VmSpan)) {
		float matW = 0.0f;
		if (MaterialWFor(Pass, matW, CapturedNormals::InSpan, ruleHint, -1)) PbrPop::SpecFade::SetMaterialPending(matW);
		materialStaged = true;
	}
	{	// UNOFFICIAL SpecularFade, and FoldHighlights' switches for this draw (same constant)
		float fold = 0.0f, foldVertexColor = 0.0f;
		FoldHighlights::ForDraw(TheRenderManager->device, Pass, ShaderSplit::CurrentContext == ShaderSplit::World, fold, foldVertexColor);
		PbrPop::SpecFade::ForDraw(TheRenderManager->device, ((const PointShadowForward::RenderPassView*)Pass)->geometry, fold, foldVertexColor);
	}
	CharacterObjectReach::ForDraw(TheRenderManager->device, ((const PointShadowForward::RenderPassView*)Pass)->geometry, ShaderSplit::CurrentContext == ShaderSplit::World);	// UNOFFICIAL 2026-10-23
	NpcCharacterMaps::ForDraw(TheRenderManager->device, (const NiAVObject*)((const PointShadowForward::RenderPassView*)Pass)->geometry, ShaderSplit::CurrentContext == ShaderSplit::World, false);	// UNOFFICIAL 2026-11-08
	DustDraw::ForDraw(TheRenderManager->device, false);	// 2026-11-04: skinned (people, creatures, armour, arms): no dust
	ForwardShadowsForPass(Pass, ruleHint, -1, materialStaged);
	ClothWind::PassGeometry = ((const PointShadowForward::RenderPassView*)Pass)->geometry;	// UNOFFICIAL 2026-10-19 cloth: SetShadersHook notes this object
#if NVR_TEST_TOOLS
	CasterView::BeforeDraw(TheRenderManager->device, Pass, ShaderSplit::CurrentContext == ShaderSplit::World);	// UNOFFICIAL 2026-10-28, diagnostic
#endif
	const bool hasReflMat = RmaosDraw::ThisDraw || (ruleHint > 0) || (ruleHint == -2);
	ReflMaterial::NeutralBegin(Pass, ((const PointShadowForward::RenderPassView*)Pass)->geometry, ShaderSplit::CurrentContext == ShaderSplit::World,
		ShaderSplit::CurrentContext == ShaderSplit::FirstPerson, hasReflMat, TheRenderManager->device);	// UNOFFICIAL 2026-11-07 perf-mirrorfix: every pass's own alpha
	ReflMaterial::ForPass(Pass, ((const PointShadowForward::RenderPassView*)Pass)->geometry, ShaderSplit::CurrentContext == ShaderSplit::World,
		ShaderSplit::CurrentContext == ShaderSplit::FirstPerson, hasReflMat, TheRenderManager->device);	// UNOFFICIAL MaterialAware reflections
	const bool countOpt = OnePassDepth::Count && GpuTimer::Enabled && ShaderSplit::CurrentContext == ShaderSplit::World &&
		OnePassDepth::IsOpt(((const PointShadowForward::RenderPassView*)Pass)->passEnum);	// UNOFFICIAL LampsDepthFirstCount (test aid)
	if (countOpt) OnePassDepth::Counts::Before(TheRenderManager->device);
	if (ShaderSplit::CurrentContext == ShaderSplit::World) TAAEffect::NoteWorldDraw();	// UNOFFICIAL 2026-10-27 RenderScale: a check of the viewport
	else if (ShaderSplit::CurrentContext == ShaderSplit::FirstPerson) TAAEffect::NoteWorldDraw(true);	// v2: the weapon into the world's rect
	else if (IsInVanillaDoFDepthPass()) TAAEffect::NoteDoFDepthDraw();	// UNOFFICIAL 2026-11-22: track vanilla DoF depth drawn after World/FirstPerson contexts
	GameEyes::Before((const PointShadowForward::RenderPassView*)Pass);	// UNOFFICIAL GameShaderEyes, per draw
	AlphaHash::ForPass(((const PointShadowForward::RenderPassView*)Pass)->geometry, ShaderSplit::CurrentContext == ShaderSplit::World, TheRenderManager->device);	// UNOFFICIAL 2026-11-03 SmoothCutouts
	DeferredRenderer::BeforeDraw(Pass, (ShaderSplit::CurrentContext == ShaderSplit::World || DeferredRenderer::ViewModelRoot), TheRenderManager->device);	// UNOFFICIAL 2026-11-14 fd-fixes: a blended draw takes the forward record
	if (DeferredRenderer::SwappedFrom) RmaosDraw::AfterBind();
	if (DeepProbe::CensusActive()) DeepProbe::NoteDraw(((const PointShadowForward::RenderPassView*)Pass)->geometry, true, (int)ShaderSplit::CurrentContext);
	{
		Spec0EnvWeaponScope spec0EnvWeapon((const PointShadowForward::RenderPassView*)Pass, TheRenderManager->device);
		HookTimer::ExcludeScope _htVanilla(_htSkin);
		RenderPassSkinned(Pass, Arg2, Arg3, Arg4);
	}
	RestoreSkinHighlightMuteIfLeaked();	// UNOFFICIAL: guard against early return on null continuation partition buffer skipping PostGeometry
	DeferredRenderer::AfterDraw(Pass, (ShaderSplit::CurrentContext == ShaderSplit::World || DeferredRenderer::ViewModelRoot));	// UNOFFICIAL 2026-11-14 full deferred renderer: mark / count
	DeferredTransparents::AfterDraw(Pass, ShaderSplit::CurrentContext == ShaderSplit::World);	// UNOFFICIAL 2026-11-15 forward+: mark / count
	RmaosDraw::AfterObject();	// UNOFFICIAL 2026-11-09 FromGameData: nothing inherited by the next draw
	if (ShaderSplit::CurrentContext == ShaderSplit::World)	// UNOFFICIAL 2026-11-07 perf-mirrorfix: the hair's tint for the RT scene (core/RtHairTint.h)
		RtHairTint::NoteDraw(((const PointShadowForward::RenderPassView*)Pass)->geometry, TheRenderManager->device);
	AlphaHash::AfterPass(TheRenderManager->device);
	FlashlightLamp::AfterPass();	// UNOFFICIAL 2026-11-04 the flashlight's game lamp back to its own dimmer
	EnvLightFade::AfterPass();
	if (ShaderSplit::CurrentContext == ShaderSplit::World) ObjectMotion::NoteSkinned(((const PointShadowForward::RenderPassView*)Pass)->geometry);	// UNOFFICIAL 2026-10-29 ObjectMotion: the bones the game just made
	GameEyes::After();
	if (countOpt) OnePassDepth::Counts::After();
	ManyLamps::AfterDraw((const PointShadowForward::RenderPassView*)Pass);	// UNOFFICIAL ManyLampsOnePass: the first person's lighting offset
	LampsInOnePass::GlowAfterDraw(Pass);	// UNOFFICIAL ManyLampsGlow (statistics)
	ReflMaterial::AfterPass(TheRenderManager->device);
	ReflMaterial::NeutralEnd(TheRenderManager->device);	// (perf-mirrorfix)
#if NVR_TEST_TOOLS
	FoldHighlights::AfterDraw(TheRenderManager->device);	// UNOFFICIAL, diagnostic
	CasterView::After(TheRenderManager->device);	// UNOFFICIAL 2026-10-28, diagnostic
#endif
	ClothWind::PassGeometry = nullptr;
	PipboyFit::AfterDraw();
	ClothWind::AfterDraw(TheRenderManager->device);	// UNOFFICIAL 2026-10-19: no cloth values left behind for other draws
	HiddenObjectCulling::After();
	PointShadowForward::NoteDraw((const PointShadowForward::RenderPassView*)Pass, ShaderSplit::CurrentContext == ShaderSplit::World);	// LogLamps diagnostic
}

using SetSamplerStateMethod = HRESULT(__thiscall*)(NiDX9RenderState*, UInt32, D3DSAMPLERSTATETYPE, UInt32, UInt8);
SetSamplerStateMethod SetSamplerState = reinterpret_cast<SetSamplerStateMethod>(Hooks::SetSamplerState);

// UNOFFICIAL LampReachMargin (2026-10-13, [Main.Main.Misc]): the game attaches a lamp to an object when the lamp's reach
// overlaps the object's bound sphere (distance - Scale x bound radius < reach). Fire lights flicker: their position jitters
// by a few units every frame, so a lamp whose reach ended right at an object's bound attached and detached frame after
// frame, and its light and shadow flicked on and off over the whole object (a Gomorrah wall: gap -1 to +2 units, every
// frame, LogLamps). The bound is taken this much larger: a lamp just past the edge stays attached. Its light has faded to
// nothing at its reach, so nothing changes but the flicker (and an object may keep one more lamp, at no visible cost).
bool(__thiscall* BoundWithinLightRadius)(void*, const float*, void*, float) = (bool(__thiscall*)(void*, const float*, void*, float))0x00B9DAE0;
float LampReachMargin = 0.0f;
bool __fastcall BoundWithinLightRadiusHook(void* This, UInt32 edx, const float* Bound, void* Light, float Scale) {
	if (LampReachMargin > 0.0f && Bound && Bound[3] > 1.0f) Scale += LampReachMargin / Bound[3];
	return BoundWithinLightRadius(This, Bound, Light, Scale);
}
HRESULT __fastcall SetSamplerStateHook(NiDX9RenderState* This, UInt32 edx, UInt32 Sampler, D3DSAMPLERSTATETYPE Type, UInt32 Value, UInt8 Save) {

	auto* typeMap = reinterpret_cast<UInt16*>(0x126F92C);
	if (typeMap[Type] < 5)
		return SetSamplerState(This, Sampler, Type, Value, Save);
	// Cache the remaining untracked D3D9 sampler states per main-thread StateEpoch to drop ~2k-3.5k redundant DXVK calls/frame.
	if (LeanHooks::On && !ConstantFilter::Recording && SharedDrawState::StateEpochHooked &&
		ConstantFilter::Thread != 0 && (DWORD)__readfsdword(0x24) == ConstantFilter::Thread &&
		Sampler < 16u && (UInt32)Type < 16u) {
		static LONG sCacheEpoch = -1;
		static UInt16 sValidMask[16] = {};
		static UInt32 sValues[16][16] = {};
		const LONG epoch = SharedDrawState::StateEpoch;
		if (sCacheEpoch != epoch) {
			memset(sValidMask, 0, sizeof(sValidMask));
			sCacheEpoch = epoch;
		}
		const UInt16 bit = (UInt16)(1u << (UInt32)Type);
		if ((sValidMask[Sampler] & bit) && sValues[Sampler][(UInt32)Type] == Value)
			return D3D_OK;
		const HRESULT hr = TheRenderManager->device->SetSamplerState(Sampler, Type, Value);
		if (SUCCEEDED(hr)) {
			sValidMask[Sampler] |= bit;
			sValues[Sampler][(UInt32)Type] = Value;
		}
		return hr;
	}
	return TheRenderManager->device->SetSamplerState(Sampler, Type, Value);

}

// UNOFFICIAL: in third person RenderWorldSceneGraphHook clears the depth buffer and resolves it into the view-model depth
// texture, the same empty picture every frame. It is resolved on the first such frame and once every 64 after (in case
// the texture's contents were lost); RenderFirstPersonHook, which writes real data into that texture, resets the count.
static unsigned ViewModelDepthClearedFrames = 0;

// UNOFFICIAL 2026-10-18 sandport: glass in a sandstorm ([Shaders.Sandstorm.Main] ThroughBlended). Ported from
// Physically-Based-Reloaded (Balebandro, Alejandro Martinez), GPL-3.0: their RenderBlendedHook (commit ebcf3c03). The sandstorm
// measures each pixel's dust to the depth there; glass wrote its own, so the world seen through a window (blended in before the
// storm is drawn) kept only the dust between the camera and the glass, and stayed clear. While the storm blows, in the world
// scene's blended stage (0xB650C0, BSShaderAccumulator's back-to-front lists after every opaque group), see-through surfaces draw
// without writing depth: alpha blended, and not cut out by an alpha test of any strength (fences, wire and torn sheets keep their
// depth). Water keeps its own (the water effects read its surface), except seen from underwater.
// Changed here: the world's depth surface is noted by this code itself (theirs used terrain blending's), and DrawIndexedPrimitive
// (device table slot 82) is hooked only for the length of the stage and put back after it: the native runtime has been seen to
// put its own entries back into the table (VolumetricClouds), and nothing stays in the table while no storm blows.
namespace SandstormGlass {
	static bool InWorldScene = false;
	static IDirect3DSurface9* WorldDepth = nullptr;	// the depth surface bound as the world scene starts, while the storm hides glass depth (compared only)
	static IDirect3DSurface9* GlassDepth = nullptr;	// UNOFFICIAL 2026-10-29 GlassMask: the same, while glass reflections are on (compared only)
	static bool InBlendedStage = false;
	static bool HideDepth = false, GlassOn = false;	// this stage: the storm hides glass depth / GlassMask redraws glass into its mask
	typedef HRESULT (STDMETHODCALLTYPE* DrawIndexedPrimitiveFn)(IDirect3DDevice9*, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
	static DrawIndexedPrimitiveFn Next = nullptr;
	static unsigned HiddenDraws = 0;	// see-through draws that wrote no depth (logged)

	static bool IsSeeThroughPass(IDirect3DDevice9* Device, bool glassMask = false) {
		DWORD blend = FALSE, zwrite = FALSE, test = FALSE, reference = 0;
		Device->GetRenderState(D3DRS_ALPHABLENDENABLE, &blend);
		Device->GetRenderState(D3DRS_ZWRITEENABLE, &zwrite);
		if (!blend || !zwrite) return false;
		void* pass = *(void**)0x011F91E0;   // BSShaderManager::pCurrentRenderPass; its first member is the geometry
		NiGeometry* geometry = pass ? *(NiGeometry**)pass : nullptr;
		NiShadeProperty* shade = geometry ? (NiShadeProperty*)geometry->GetProperty(NiProperty::kType_Shade) : nullptr;
		BSShaderProperty* preBss = (BSShaderProperty*)shade;
		const bool glassNamed = glassMask && geometry && BlendedLayerFix::IsGlassNamedGeometry(geometry, preBss);
		Device->GetRenderState(D3DRS_ALPHATESTENABLE, &test);
		Device->GetRenderState(D3DRS_ALPHAREF, &reference);
		if (test && reference >= 32) {
			bool allowAlphaCutGlass = false;
			if (glassMask && geometry) {
				const bool envOrGlassFlag = preBss && (preBss->ulFlags[0] & ((1u << BSSP_WINDOW_ENVIRONMENT_MAPPING) | (1u << BSSP_REFRACTION) | (1u << BSSP_ENVIRONMENT_MAPPING))) != 0;
				bool isGlassRule = glassNamed;
				if (!isGlassRule && !envOrGlassFlag) {
					if (!MaterialRulesDraw::Loaded) MaterialRulesDraw::Load();
					const int ruleIdx = MaterialRulesDraw::RuleFor(geometry, false);
					if (ruleIdx) {
						const MaterialRules::Rule& rule = MaterialRulesDraw::Table.Get(ruleIdx);
						isGlassRule = _stricmp(rule.Name.c_str(), "glass") == 0 ||
							BlendedLayerFix::ContainsInsensitive(rule.Name.c_str(), "glass") ||
							BlendedLayerFix::ContainsInsensitive(rule.Name.c_str(), "window");
					}
				}
				allowAlphaCutGlass = envOrGlassFlag || isGlassRule;
			}
			if (!allowAlphaCutGlass) return false;   // a cut-out (allow alpha-tested broken glass panes in GlassMask)
		}
		DWORD srcBlend = D3DBLEND_ONE, dstBlend = D3DBLEND_ZERO;
		Device->GetRenderState(D3DRS_SRCBLEND, &srcBlend);
		Device->GetRenderState(D3DRS_DESTBLEND, &dstBlend);
		if (srcBlend != D3DBLEND_SRCALPHA || dstBlend != D3DBLEND_INVSRCALPHA) return false;
		SandstormEffect* sandstorm = TheShaderManager->Effects.Sandstorm;
		// UNOFFICIAL 2026-10-25 (CharactersKeepDepth): ported from Physically-Based-Reloaded (Balebandro, Alejandro Martinez),
		// GPL-3.0, commit 432ed1e6. Characters and creatures keep their depth, or they get the dust behind them and look
		// see-through: skinned meshes (hair, blended clothing and armour), and unskinned ones hung on a skeleton's bones (hats,
		// helmets, goggles). Changed here: behind its own switch, for A/B.
		// UNOFFICIAL 2026-10-29 GlassMask: characters are never glass, whatever the storm's switch.
		if (geometry && (glassMask || (sandstorm && sandstorm->Settings.CharactersKeepDepth))) {
			if (geometry->skinInstance) return false;
			NiNode* node = geometry->m_parent;
			for (int depth = 0; node && depth < 32; ++depth, node = node->m_parent)
				if (node->m_pcName && !_strnicmp(node->m_pcName, "Bip01", 5)) return false;
		}
		// Water keeps its depth, the water effects read its surface; except from underwater, where the world above is seen
		// through it as through glass and must get the dust of its own distance.
		if (shade && shade->m_eShaderType == NiShadeProperty::kProp_Water)
			return !glassMask && sandstorm && sandstorm->Underwater;
		if (geometry) {
			NiAlphaProperty* alphaProp = geometry->propertyState.m_spAlphaProperty;
			if (!alphaProp || !(alphaProp->flags & NiAlphaProperty::ALPHA_BLEND_MASK)) return false;
			NiMaterialProperty* mat = geometry->propertyState.m_spMaterialProperty;
			bool hasAlpha = (mat && mat->fAlpha < 0.99f);
			BSShaderProperty* bss = (BSShaderProperty*)shade;
			if (bss && bss->fAlpha < 0.99f) hasAlpha = true;
			const bool meshTranslucent = hasAlpha;
			if (glassMask && bss && (bss->ulFlags[0] & ((1u << BSSP_DECAL) | (1u << BSSP_DYNAMIC_DECAL)))) return false;
			if (glassMask && !meshTranslucent && !glassNamed) {
				const bool glassFlag = bss && (bss->ulFlags[0] & ((1u << BSSP_WINDOW_ENVIRONMENT_MAPPING) | (1u << BSSP_REFRACTION))) != 0;
				if (!glassFlag) {
					if (!MaterialRulesDraw::Loaded) MaterialRulesDraw::Load();
					const int ruleIdx = MaterialRulesDraw::RuleFor(geometry, false);
					if (!ruleIdx) return false;
					const MaterialRules::Rule& rule = MaterialRulesDraw::Table.Get(ruleIdx);
					const bool isGlassRule = _stricmp(rule.Name.c_str(), "glass") == 0 ||
						BlendedLayerFix::ContainsInsensitive(rule.Name.c_str(), "glass") ||
						BlendedLayerFix::ContainsInsensitive(rule.Name.c_str(), "window");
					if (!isGlassRule && rule.RoughMin >= 0.35f) return false;
				}
			}
			if (!hasAlpha && bss && (bss->ulFlags[1] & BSShaderProperty::Vertex_Colors) &&
				geometry->geomData && geometry->geomData->m_pkColor && geometry->geomData->m_usVertices > 0) {
				const UInt16 n = geometry->geomData->m_usVertices;
				const UInt16 step = n <= 8 ? 1 : (UInt16)(n / 8);
				for (UInt16 i = 0; i < n; i += step) {
					if (geometry->geomData->m_pkColor[i].a < 0.99f) { hasAlpha = true; break; }
				}
			}
			if (!hasAlpha) {
				IDirect3DBaseTexture9* d3dTex = nullptr;
				IDirect3DBaseTexture9* boundTex = nullptr;
				if (bss && bss->IsLightingProperty()) {
					NiSourceTexture** slots = ((BSShaderPPLightingProperty*)bss)->ppTextures[0];
					NiTexture* niTex = slots ? *slots : nullptr;
					if (niTex && niTex->rendererData) d3dTex = niTex->rendererData->dTexture;
				}
				if (!d3dTex && SUCCEEDED(Device->GetTexture(0, &boundTex))) d3dTex = boundTex;
				bool opaqueFmt = false;
				if (d3dTex && d3dTex->GetType() == D3DRTYPE_TEXTURE) {
					D3DSURFACE_DESC desc = {};
					if (SUCCEEDED(static_cast<IDirect3DTexture9*>(d3dTex)->GetLevelDesc(0, &desc))) {
						switch (desc.Format) {
						case D3DFMT_DXT1:
						case D3DFMT_X8R8G8B8:
						case D3DFMT_R8G8B8:
						case D3DFMT_R5G6B5:
						case D3DFMT_X1R5G5B5:
						case D3DFMT_X4R4G4B4:
						case D3DFMT_X8B8G8R8:
						case D3DFMT_L8:
						case D3DFMT_L16:
							opaqueFmt = true;
							break;
						default:
							break;
						}
					}
				}
				if (boundTex) boundTex->Release();
				if (opaqueFmt) return false;
			}
		}
		return true;
	}

	// UNOFFICIAL 2026-12-28: Classify see-through glass draws into GlassMask RGBA channels:
	//   r = strength weight (0..1), g = min roughness floor, b = curved clutter flag, a = polish/Fresnel boost.
	// Distinguishes dusty/boarded interior windows (subtle dielectric sheen) from crisp display/poster/Vigor Tester
	// glass and small curved clutter glass (bottles/cups/jars that need stable motion denoising without chrome F0).
	static void ClassifyGlassDraw(float outRgba[4]) {
		outRgba[0] = 0.90f; outRgba[1] = 0.00f; outRgba[2] = 0.0f; outRgba[3] = 0.75f;
		void* pass = *(void**)0x011F91E0;
		const NiGeometry* geometry = pass ? *(const NiGeometry**)pass : nullptr;
		if (!geometry) return;
		const NiShadeProperty* shade = (const NiShadeProperty*)const_cast<NiGeometry*>(geometry)->GetProperty(NiProperty::kType_Shade);
		const BSShaderProperty* bss = (const BSShaderProperty*)shade;
		const NiSourceTexture* diffuse = nullptr;
		const char* dPath = nullptr;
		if (bss && const_cast<BSShaderProperty*>(bss)->IsLightingProperty()) {
			const auto* lighting = reinterpret_cast<const BSShaderPPLightingProperty*>(bss);
			diffuse = lighting->ppTextures[0] ? lighting->ppTextures[0][0] : nullptr;
			dPath = diffuse ? diffuse->ddsPath1 : nullptr;
		}
		const bool isInterior = !TheShaderManager->GameState.isExterior;
		const char* gName = geometry->m_pcName;

		struct GlassClassSlot {
			const NiGeometry* geo;
			const NiNode* parent;
			const char* gName;
			const NiSourceTexture* diff;
			const char* dPath;
			UInt32 bssFlags;
			UInt8 isInterior;
			UInt8 valid;
			float rgba[4];
		};
		static GlassClassSlot sCache[1024] = {};
		const UInt32 bssFlags = bss ? bss->ulFlags[0] : 0u;
		const UInt32 h = (UInt32)((((uintptr_t)geometry >> 4) ^ ((uintptr_t)diffuse >> 3) ^ (isInterior ? 0x5Au : 0u)) * 2654435761u) >> 22;
		GlassClassSlot& slot = sCache[h];
		if (slot.valid && slot.geo == geometry && slot.parent == geometry->m_parent && slot.gName == gName && slot.diff == diffuse && slot.dPath == dPath && slot.bssFlags == bssFlags && slot.isInterior == (UInt8)isInterior) {
			memcpy(outRgba, slot.rgba, sizeof(slot.rgba));
			return;
		}

		// Collect up to 3 ancestor node names (many FNV NIFs name the shape "Glass:0" under a descriptive parent node)
		const char* names[5] = { gName, dPath, nullptr, nullptr, nullptr };
		int nNames = 2;
		const NiNode* parent = geometry->m_parent;
		for (int depth = 0; parent && depth < 3 && nNames < 5; ++depth, parent = parent->m_parent) {
			if (parent->m_pcName && parent->m_pcName[0]) names[nNames++] = parent->m_pcName;
		}
		auto hasAny = [&](std::initializer_list<const char*> tokens) -> bool {
			for (int i = 0; i < nNames; ++i) {
				if (!names[i] || !names[i][0]) continue;
				for (const char* tok : tokens) {
					if (BlendedLayerFix::ContainsInsensitive(names[i], tok)) return true;
				}
			}
			return false;
		};

		// 1. Small curved clutter glass (bottles, cups, jars, lanterns, bulbs): natural translucent glass, motion-stable
		if (hasAny({
			"bottle", "nuka", "sunset", "whiskey", "vodka", "scotch", "wine", "beer", "liquor", "tequila", "absinthe", "rum",
			"cup", "mug", "jar", "pitcher", "beaker", "flask", "vial", "testtube", "decanter", "drinkingglass", "shotglass",
			"glassware", "milk", "soda", "chem", "stim", "radaway", "radx", "lantern", "lightbulb", "bulb", "lampglobe",
			"clutter\\drink", "clutter\\bottles", "clutter\\kitchen", "clutter\\science"
		})) {
			outRgba[0] = 0.55f; outRgba[1] = 0.04f; outRgba[2] = 1.0f; outRgba[3] = 0.22f;
		}
		// 2. Clean display / framed poster / Vigor Tester / terminal / machine / mirror glass: always crisp & glossy
		else if (hasAny({
			"poster", "painting", "picture", "frame", "vigor", "tester", "vitomatic", "display", "case", "cabinet",
			"jukebox", "terminal", "monitor", "screen", "television", "clock", "gauge", "dial", "meter", "mirror",
			"vending", "machine", "slot", "arcade", "aquarium", "trophy", "neon", "sign", "showcase", "storefront", "shop"
		})) {
			outRgba[0] = 1.00f; outRgba[1] = 0.00f; outRgba[2] = 0.0f; outRgba[3] = 1.00f;
		}
		// 3. Interior building windows (grimy, cracked, boarded panes like Doc Mitchell's house): subtle dusty dielectric sheen
		else if (isInterior && (
			(bss && (bss->ulFlags[0] & (1u << BSSP_WINDOW_ENVIRONMENT_MAPPING)) != 0) ||
			hasAny({
				"window", "win_", "_win", "win0", "win1", "win2", "win3", "pane", "shatter", "cracked", "board",
				"grime", "dirty", "frosted", "skylight", "architecture\\", "interiors\\", "goodsprings", "shack",
				"house", "home", "saloon", "hotel", "motel", "bldg", "building", "ranch", "farm", "barn", "siding"
			})
		)) {
			outRgba[0] = 0.28f; outRgba[1] = 0.12f; outRgba[2] = 0.0f; outRgba[3] = 0.00f;
		}

		slot.geo = geometry; slot.parent = geometry->m_parent; slot.gName = gName; slot.diff = diffuse; slot.dPath = dPath;
		slot.bssFlags = bssFlags; slot.isInterior = (UInt8)isInterior; slot.valid = 1u;
		memcpy(slot.rgba, outRgba, sizeof(slot.rgba));
	}

	static HRESULT STDMETHODCALLTYPE DrawHook(IDirect3DDevice9* Device, D3DPRIMITIVETYPE Type, INT Base, UINT MinIndex, UINT Vertices, UINT Start, UINT Count) {
		// UNOFFICIAL 2026-10-29 GlassMask (core/GlassMask.h): no storm hiding glass depth, glass reflections on: the see-through draw as
		// the game does it, then once more into the glass mask with per-object glass rules encoded in RGBA.
		if (InBlendedStage && !HideDepth && GlassOn && IsSeeThroughPass(Device, true)) {
			const HRESULT result = Next(Device, Type, Base, MinIndex, Vertices, Start, Count);
			if (SUCCEEDED(result)) {
				float glassRgba[4];
				ClassifyGlassDraw(glassRgba);
				GlassMask::Redraw(Device, glassRgba, [&]() { return Next(Device, Type, Base, MinIndex, Vertices, Start, Count); });
			}
			return result;
		}
		if (InBlendedStage && HideDepth && IsSeeThroughPass(Device)) {
			HiddenDraws++;
			Device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);   // set back at once: the render state cache never sees it
			const HRESULT result = Next(Device, Type, Base, MinIndex, Vertices, Start, Count);
			Device->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
			return result;
		}
		return Next(Device, Type, Base, MinIndex, Vertices, Start, Count);
	}

	static void BeginWorld() {
		InWorldScene = true;
		WorldDepth = nullptr;
		GlassDepth = nullptr;
		GlassMask::BeginWorld();	// UNOFFICIAL 2026-10-29
		SandstormEffect* sandstorm = TheShaderManager->Effects.Sandstorm;
		const bool storm = sandstorm && sandstorm->HidesBlendedDepth(), glass = GlassMask::Wanted();
		if (!storm && !glass) return;
		IDirect3DSurface9* depth = nullptr;
		TheRenderManager->device->GetDepthStencilSurface(&depth);
		if (storm) WorldDepth = depth;
		if (glass) GlassDepth = depth;
		if (depth) depth->Release();
	}

	static void EndWorld() {
		InWorldScene = false;
		WorldDepth = nullptr;
		GlassDepth = nullptr;
	}
}

void (__thiscall* RenderBlended)(void*, UInt32) = (void (__thiscall*)(void*, UInt32))Hooks::RenderBlended;
// UNOFFICIAL 2026-11-07 perf-mirrorfix2 (test 10: her head, hair and shoulder in front of the mirror still took its material; the RT
// hair stayed white): round every game draw of an object, whatever list draws it, from the device's own state as the draw goes out:
// the material alpha (core/ReflMaterial.h DrawBegin / DrawEnd, ReflMaterialRule::DecideDraw) and the hair's tint for the RT scene
// (core/RtHairTint.h NoteHairDraw). The sorted blended list (actors with a blend property, hair) never comes through the pass hooks,
// and those are only redirected with some settings on. Hooked: the skinned partitions' two draw calls in
// BSBatchRenderer::RenderPassImmediately_Skinned (00B992E3 / 00B99339) and the renderer's still-object draws (vtable 010EE670 /
// 010EE674), each calling on whatever was there (the cloth / Pip-Boy fit hooks keep working).
namespace MaterialDraw {
	typedef void(__fastcall* PartitionFn)(void*, void*, NiGeometryBufferData*, NiSkinPartition::Partition*, void*);
	typedef void(__fastcall* StillFn)(void*, void*, NiGeometry*);
	static PartitionFn PartitionNext[2] = { nullptr, nullptr };
	static StillFn StillNext[2] = { nullptr, nullptr };

	struct Current { bool world, firstPerson; const PointShadowForward::RenderPassView* pass; const char* pixelShader; };
	static inline Current Now() {
		Current c = { ShaderSplit::CurrentContext == ShaderSplit::World, ShaderSplit::CurrentContext == ShaderSplit::FirstPerson, nullptr, nullptr };
		if (!c.world && !c.firstPerson) return c;
		c.pass = *(const PointShadowForward::RenderPassView* const*)0x011F91E0;	// BSShaderManager::pCurrentRenderPass
		const NiD3DPass* d3dPass = *(NiD3DPass* const*)0x0126F74C;					// NiD3DShader::m_pCurrentPass
		const NiD3DPixelShaderEx* ps = d3dPass ? static_cast<const NiD3DPixelShaderEx*>(d3dPass->PixelShader) : nullptr;
		c.pixelShader = ps ? ps->Name : nullptr;
		return c;
	}

	template <int Site> static void __fastcall PartitionHook(void* renderer, void* edx, NiGeometryBufferData* buffer, NiSkinPartition::Partition* partition, void* unused) {
		IDirect3DDevice9* device = TheRenderManager ? TheRenderManager->device : nullptr;
		const Current c = Now();
		ReflMaterial::DrawState s;
		ReflMaterial::DrawBegin(device, true, c.world, c.firstPerson, c.pass ? c.pass->passEnum : 0, c.pixelShader, s);
		WeaponMask::DrawState weaponTag;	// UNOFFICIAL 2026-11-09 (core/WeaponMask.h): a first-person draw tags the stencil (a skinned one: the arms, never the gun)
		if (c.firstPerson) WeaponMask::DrawBegin(device, c.pass ? c.pass->geometry : nullptr, weaponTag);
		GearWeather::DrawState gearTag;	// UNOFFICIAL 2026-11-15 GearWeather (core/GearWeather.h): the part's id into the stencil's low bits
		if (c.firstPerson) GearWeather::DrawBegin(device, c.pass ? c.pass->geometry : nullptr, weaponTag.tagged, gearTag);
		if (c.firstPerson && ViewModelMotion::InFirstPerson) ViewModelMotion::NoteDraw(device, c.pass ? c.pass->geometry : nullptr, true);
		PartitionNext[Site](renderer, edx, buffer, partition, unused);
		GearWeather::DrawEnd(device, gearTag);
		WeaponMask::DrawEnd(device, weaponTag);
		ReflMaterial::DrawEnd(device, s);
		if (c.world && c.pass) RtHairTint::NoteHairDraw(c.pass->geometry, c.pixelShader, device);
	}

	template <int Slot> static void __fastcall StillHook(void* renderer, void* edx, NiGeometry* geometry) {
		IDirect3DDevice9* device = TheRenderManager ? TheRenderManager->device : nullptr;
		const Current c = Now();
		ReflMaterial::DrawState s;
		ReflMaterial::DrawBegin(device, false, c.world, c.firstPerson, c.pass ? c.pass->passEnum : 0, c.pixelShader, s);
		WeaponMask::DrawState weaponTag;	// UNOFFICIAL 2026-11-09 (core/WeaponMask.h): a first-person draw tags the stencil (the gun's: 1, the rest: 0)
		if (c.firstPerson) WeaponMask::DrawBegin(device, geometry, weaponTag);
		GearWeather::DrawState gearTag;	// UNOFFICIAL 2026-11-15 GearWeather (core/GearWeather.h): the part's id into the stencil's low bits
		if (c.firstPerson) GearWeather::DrawBegin(device, geometry, weaponTag.tagged, gearTag);
		if (c.firstPerson && ViewModelMotion::InFirstPerson) ViewModelMotion::NoteDraw(device, geometry, false);
		StillNext[Slot](renderer, edx, geometry);
		GearWeather::DrawEnd(device, gearTag);
		WeaponMask::DrawEnd(device, weaponTag);
		ReflMaterial::DrawEnd(device, s);
		// (2026-11-08 perf-reflfix4) the rigid hair, beards and brows draw HERE (the vanilla hair NIFs hold no skin instance): its c2, noted as
		// a fallback and a cross-check of the property's tint (RtHairTint.h; RtCore reads the property itself)
		if (c.world) RtHairTint::NoteHairDraw(geometry, c.pixelShader, device, false);
	}
}

// After the cloth / Pip-Boy fit hooks (Hooks.cpp): ours on top, calling on theirs
void InstallMaterialDrawHooks() {
	ViewModelMotion::InstallCameraHook();	// UNOFFICIAL 2026-11-21: 1st-person jitter & exact camera snapshot inside RenderFirstPerson
	const bool rtActors = TheSettingManager->GetSettingI("Main.Main.RayTracing", "Actors") != 0;
	// UNOFFICIAL 2026-11-09 WeaponMask: the RT weapon reflections tag the weapon's draws through these hooks too
	const bool rtWeapon = TheSettingManager->GetSettingI("Shaders.Reflections.RT", "Enabled") != 0 && TheSettingManager->GetSettingF("Shaders.Reflections.RT", "Weapon") > 0.0f;
	if (!ReflMaterial::CompiledIn() && !rtActors && !rtWeapon && !GearWeather::WantedAtStartup() && !ViewModelMotion::WantedAtStartup()) return;	// (2026-11-15 + GearWeather + ViewModelMotion)
	static const UInt32 kSites[2] = { 0x00B992E3, 0x00B99339 };
	const bool callsThere = *(const UInt8*)kSites[0] == 0xE8 && *(const UInt8*)kSites[1] == 0xE8;
	if (callsThere) {
		for (int i = 0; i < 2; i++) MaterialDraw::PartitionNext[i] = (MaterialDraw::PartitionFn)(kSites[i] + 5 + *(const SInt32*)(kSites[i] + 1));
		WriteRelCall(kSites[0], (UInt32)&MaterialDraw::PartitionHook<0>);
		WriteRelCall(kSites[1], (UInt32)&MaterialDraw::PartitionHook<1>);
	}
	const UInt32 shape = *(const UInt32*)0x010EE670, strips = *(const UInt32*)0x010EE674;
	const bool stillThere = shape && strips;
	if (stillThere) {
		MaterialDraw::StillNext[0] = (MaterialDraw::StillFn)shape;
		MaterialDraw::StillNext[1] = (MaterialDraw::StillFn)strips;
		SafeWrite32(0x010EE670, (UInt32)&MaterialDraw::StillHook<0>);
		SafeWrite32(0x010EE674, (UInt32)&MaterialDraw::StillHook<1>);
	}
	WeaponMask::HooksOn = callsThere && stillThere;	// UNOFFICIAL 2026-11-09: both draw paths reach the first-person tags (else no mask: the old whole-model weapon)
	Logger::Log("UNOFFICIAL MaterialAware / RT hair tint draw hooks (perf-mirrorfix2): skinned partition draws %s (calling %08X %08X), still-object draws %s (calling %08X %08X)",
		callsThere ? "hooked" : "NOT hooked (not the game's calls)", callsThere ? (UInt32)MaterialDraw::PartitionNext[0] : 0u, callsThere ? (UInt32)MaterialDraw::PartitionNext[1] : 0u,
		stillThere ? "hooked" : "NOT hooked", shape, strips);
}

void __fastcall RenderBlendedHook(void* This, UInt32 edx, UInt32 Arg) {
	// UNOFFICIAL 2026-11-07 perf-mirrorfix2: the sorted blended list's draws, named in MaterialAware's session list
	struct BlendedListScope { BlendedListScope() { ReflMaterial::InBlendedList = true; } ~BlendedListScope() { ReflMaterial::InBlendedList = false; } } blendedList;
	GBufferCensus::SpanScope census(GBufferCensus::SpanBlended);	// UNOFFICIAL 2026-11-14 GBufferCensus
	DeferredTransparents::ListScope forwardPlus;	// UNOFFICIAL 2026-11-15 DeferredTransparents: the table finished and checked for this list (off: nothing)
	if (SandstormGlass::InWorldScene) ParticleShaders::CaptureWorldDepthBeforeBlended();	// UNOFFICIAL 2026-11-23: capture opaque depth before blended overlays/glass run
	BlendedLayerFix::Scope layerFix(This, Arg, SandstormGlass::InWorldScene);	// UNOFFICIAL 2026-11-23: draw surface-hugging AO/decals before smoke/particles and keep their z-write off across RenderBlended
	if (SandstormGlass::InWorldScene && ShaderSplit::CurrentContext == ShaderSplit::World && Arg == 0 &&
		TheSettingManager->SettingsMain.Main.RenderEffects) {
		if (AuroraEffect* aurora = TheShaderManager->Effects.Aurora)
			aurora->CompositeIntoWorldSky(TheRenderManager->device);
		if (VolumetricCloudsEffect* clouds = TheShaderManager->Effects.VolumetricClouds)
			clouds->CompositeIntoWorldSky(TheRenderManager->device);
	}
	if (SandstormGlass::InWorldScene && ShaderSplit::CurrentContext == ShaderSplit::World && Arg == 0) {
		GpuDrivenWorld::RenderBlendedOverlays(TheRenderManager->device, This, Arg);
	}
	using namespace SandstormGlass;
	bool hide = false, glass = false;
	if (InWorldScene && (WorldDepth || GlassDepth)) {
		// The world's own depth surface, not a reflection's or cube map's.
		IDirect3DSurface9* depth = nullptr;
		TheRenderManager->device->GetDepthStencilSurface(&depth);
		hide = WorldDepth && depth == WorldDepth;
		// UNOFFICIAL 2026-10-29 GlassMask: glass reflections need the glass depth, so not while the storm hides it.
		glass = !hide && GlassDepth && depth == GlassDepth && GlassMask::BeforeStage(TheRenderManager->device);
		if (depth) depth->Release();
	}
	if (!hide && !glass) { RenderBlended(This, Arg); return; }
	HideDepth = hide;
	GlassOn = glass;
	void** table = *(void***)TheRenderManager->device;
	bool hooked = false;
	if (table[82] != (void*)&DrawHook) {
		DWORD old = 0;
		if (VirtualProtect(&table[82], sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) {
			Next = (DrawIndexedPrimitiveFn)table[82];
			table[82] = (void*)&DrawHook;
			VirtualProtect(&table[82], sizeof(void*), old, &old);
			hooked = true;
		}
	}
	const unsigned before = HiddenDraws;
	InBlendedStage = table[82] == (void*)&DrawHook;
	RenderBlended(This, Arg);
	InBlendedStage = false;
	if (GlassOn) GlassMask::AfterStage(TheRenderManager->device);	// UNOFFICIAL 2026-10-29
	HideDepth = GlassOn = false;
	if (hooked && table[82] == (void*)&DrawHook) {
		DWORD old = 0;
		if (VirtualProtect(&table[82], sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) {
			table[82] = (void*)Next;
			VirtualProtect(&table[82], sizeof(void*), old, &old);
		}
	}
	static unsigned logged = 0;
	if (logged < 3 && HiddenDraws > before) {
		logged++;
		Logger::Log("UNOFFICIAL Sandstorm ThroughBlended: %u see-through blended draws wrote no depth in this world scene's blended stage", HiddenDraws - before);
	}
}

using RenderWorldSceneGraphMethod = void(__thiscall*)(Main*, Sun*, UInt8, UInt8, UInt8);
RenderWorldSceneGraphMethod RenderWorldSceneGraph = reinterpret_cast<RenderWorldSceneGraphMethod>(Hooks::RenderWorldSceneGraph);

// Resolves the viewmodel depth buffer into its own texture (third person, and the end of the first-person pass).
// UNOFFICIAL 2026-11-13 [Main.Main.Quality] FirstPersonNativeScale (off by default; experimental). With RenderScale below 1 and FSR / DLSS
// waiting for their upscale (TAAEffect::UpscalePending: the world, and so the arms and weapon, drawn into the small frame), the
// first-person pass is drawn where the game draws it (its camera, field of view and shader constants are only right there: replaying the
// call later drew garbage) but into a layer of its own at the screen's full size (Begin / End, from RenderFirstPersonHook), and the layer
// is laid over the picture right after the upscale (Flush, from FlushRenderScale). The layer's alpha is its coverage: 1 where the pass
// wrote depth, 0 elsewhere (End). Edges: FirstPersonNativeSamples (the layer multisampled). KNOWN GAPS: alpha-blended first-person glass comes out a little too bright; effects that run in
// the small frame (AO, the sun shadows' screen pass, fog) do not see the arms (2026-11-15: bloom is made again from the picture with the
// arms in it, and the arms get the small frame's exposure, in Flush; the GT7 exposure, Mode 1, not yet); the
// viewmodel depth texture is empty this frame; no device-reset handling of the layer. Off, path tracing replacing the picture, or a frame
// not waiting for an upscale: as before.
bool NvrFirstPersonNativeNow = false;	// TAAUpscale.cpp NoteWorldDraw: this first-person pass keeps the full viewport
namespace FirstPersonNative {
	struct FpVertex { float x, y, z, rhw, u, v; };
	IDirect3DTexture9* layer = nullptr;
	IDirect3DSurface9* layerSurface = nullptr;
	UINT layerW = 0, layerH = 0;
	D3DFORMAT layerFormat = D3DFMT_UNKNOWN;
	IDirect3DSurface9* savedTarget = nullptr;	// the scene target the game was drawing into (a reference, Begin .. End)
	IDirect3DSurface9* passDepth = nullptr;		// the depth buffer bound when the pass began (a reference, Begin .. End)
	IDirect3DSurface9* heldExtra[3] = {};		// the scene's render targets 1-3 (references, Begin .. End): not written by this pass
	// FirstPersonNativeSamples: the pass is drawn multisampled (its own colour and depth surfaces) and resolved into the layer, so the
	// resolved alpha is each pixel's covered share and the overlay's edges are smooth. 0 / 1: no multisampling (hard edges).
	IDirect3DSurface9* msSurface = nullptr;
	IDirect3DSurface9* msDepth = nullptr;
	int msMade = 0, msTried = 0;
	D3DVIEWPORT9 savedPort = {};
	bool ready = false;		// the layer holds this frame's first-person pass
	int state = -1;			// -1 unknown, 0 inactive, 1 active: the one log line per change

	bool Wanted() { return TheSettingManager->GetSettingI("Main.Main.Quality", "FirstPersonNativeScale") != 0; }
	void Note(int now, const char* why) {
		if (state == now) return;
		state = now;
		Logger::Log("UNOFFICIAL FirstPersonNativeScale: %s: %s", now ? "ACTIVE" : "inactive", why);
	}
	void ReleaseLayer() {
		if (layerSurface) { layerSurface->Release(); layerSurface = nullptr; }
		if (msSurface) { msSurface->Release(); msSurface = nullptr; }
		if (msDepth) { msDepth->Release(); msDepth = nullptr; }
		msMade = msTried = 0;
		if (layer) { layer->Release(); layer = nullptr; }
		layerW = layerH = 0;
	}
	void Drop() { ready = false; }
	void Quad(IDirect3DDevice9* device, float w, float h, float z) {
		const FpVertex v[4] = {
			{ -0.5f, -0.5f, z, 1.0f, 0.0f, 0.0f }, { w - 0.5f, -0.5f, z, 1.0f, 1.0f, 0.0f },
			{ -0.5f, h - 0.5f, z, 1.0f, 0.0f, 1.0f }, { w - 0.5f, h - 0.5f, z, 1.0f, 1.0f, 1.0f } };
		device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, v, sizeof(FpVertex));
	}
	// The states both of our full-screen draws share (fixed function, no depth write, nothing the game left on).
	void QuadStates(IDirect3DDevice9* device) {
		device->SetVertexShader(nullptr);
		device->SetPixelShader(nullptr);
		device->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1);
		device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
		device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
		device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
		device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
		device->SetRenderState(D3DRS_FOGENABLE, FALSE);
		device->SetRenderState(D3DRS_LIGHTING, FALSE);
		device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
		device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
		device->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
		device->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
		device->SetRenderState(D3DRS_DEPTHBIAS, 0);	// (the game leaves a bias on some passes: our depth compare must be exact)
		device->SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, 0);
		device->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
		device->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
	}
	// From RenderFirstPersonHook, before its depth clear: true = this pass goes into the layer.
	bool Begin() {
		NvrFirstPersonNativeNow = false;
		if (!Wanted()) return false;
		TAAEffect* taa = TheShaderManager->Effects.TAA;
		if (RtPathTrace::Replacing()) { Note(0, "path tracing replaces the picture; the first-person pass is drawn where it was"); return false; }
		if (ReflectionsEffect* refl = TheShaderManager->Effects.Reflections; refl && refl->WeaponReflectionsActive()) {
			Note(0, "Weapon reflections are on; the first-person pass stays in the main depth/G-buffer so weapon reflections run");
			return false;
		}
		if (!taa || !taa->UpscalePending()) {
			Note(0, "no upscale waits for this frame (RenderScale 1, FSR / DLSS off, or the frame is not drawn small)");
			return false;
		}
		IDirect3DDevice9* device = TheRenderManager->device;
		IDirect3DSurface9* target = nullptr;
		D3DSURFACE_DESC desc = {};
		if (FAILED(device->GetRenderTarget(0, &target)) || !target) return false;
		if (FAILED(target->GetDesc(&desc)) || desc.MultiSampleType != D3DMULTISAMPLE_NONE) {
			target->Release();
			Note(0, "the scene target is multisampled or unreadable");
			return false;
		}
		const D3DFORMAT format = (desc.Format == D3DFMT_A16B16G16R16F || desc.Format == D3DFMT_A8R8G8B8 || desc.Format == D3DFMT_A32B32G32R32F)
			? desc.Format : D3DFMT_A16B16G16R16F;
		if (!layer || layerW != desc.Width || layerH != desc.Height || layerFormat != format) {
			ReleaseLayer();
			if (FAILED(device->CreateTexture(desc.Width, desc.Height, 1, D3DUSAGE_RENDERTARGET, format, D3DPOOL_DEFAULT, &layer, nullptr)) || !layer ||
				FAILED(layer->GetSurfaceLevel(0, &layerSurface)) || !layerSurface) {
				ReleaseLayer();
				target->Release();
				Note(0, "the full-size layer could not be made");
				return false;
			}
			layerW = desc.Width; layerH = desc.Height; layerFormat = format;
		}
		int samples = TheSettingManager->GetSettingI("Main.Main.Quality", "FirstPersonNativeSamples");
		samples = samples >= 8 ? 8 : samples >= 4 ? 4 : samples >= 2 ? 2 : 0;
		if (samples != msTried) {
			if (msSurface) { msSurface->Release(); msSurface = nullptr; }
			if (msDepth) { msDepth->Release(); msDepth = nullptr; }
			msTried = samples; msMade = 0;
			if (samples) {
				if (SUCCEEDED(device->CreateRenderTarget(layerW, layerH, layerFormat, (D3DMULTISAMPLE_TYPE)samples, 0, FALSE, &msSurface, nullptr)) && msSurface &&
					SUCCEEDED(device->CreateDepthStencilSurface(layerW, layerH, D3DFMT_D24S8, (D3DMULTISAMPLE_TYPE)samples, 0, FALSE, &msDepth, nullptr)) && msDepth) msMade = samples;
				else {
					if (msSurface) { msSurface->Release(); msSurface = nullptr; }
					if (msDepth) { msDepth->Release(); msDepth = nullptr; }
				}
				Logger::Log("UNOFFICIAL FirstPersonNativeScale: %d x multisampling of the layer %s", samples, msMade ? "in use" : "is not available here: hard edges");
			}
		}
		device->GetViewport(&savedPort);
		savedTarget = target;
		if (passDepth) { passDepth->Release(); passDepth = nullptr; }
		device->GetDepthStencilSurface(&passDepth);
		// The scene's other render targets (the material and normal records) are in the small frame's layout: not written by this pass.
		for (int i = 0; i < 3; i++) { heldExtra[i] = nullptr; device->GetRenderTarget(i + 1, &heldExtra[i]); device->SetRenderTarget(i + 1, nullptr); }
		device->SetRenderTarget(0, msSurface ? msSurface : layerSurface);	// (also sets the viewport to the whole layer)
		if (msSurface) device->SetDepthStencilSurface(msDepth);
		device->Clear(0, nullptr, D3DCLEAR_TARGET | (msSurface ? D3DCLEAR_STENCIL : 0), 0x00000000, 1.0f, 0);	// (the hook's own depth clear follows, with the whole layer as its viewport)
		NvrFirstPersonNativeNow = true;
		ready = false;
		Note(1, "the upscale waits for this frame: the first-person pass is drawn into a full-size layer and laid over the picture after the upscale");
		return true;
	}
	// From RenderFirstPersonHook, after the game's pass: coverage into the layer's alpha, the scene target back.
	void End() {
		if (!NvrFirstPersonNativeNow) return;
		NvrFirstPersonNativeNow = false;
		IDirect3DDevice9* device = TheRenderManager->device;
		IDirect3DSurface9* drawSurface = msSurface ? msSurface : layerSurface;
		IDirect3DSurface9* drawDepth = msSurface ? msDepth : passDepth;
		for (int i = 0; i < 3; i++) device->SetRenderTarget(i + 1, nullptr);	// (a hook inside the pass may have bound one again)
		IDirect3DStateBlock9* block = nullptr;
		if (SUCCEEDED(device->CreateStateBlock(D3DSBT_ALL, &block)) && block) {
			device->SetRenderTarget(0, drawSurface);
			if (drawDepth) device->SetDepthStencilSurface(drawDepth);
			const D3DVIEWPORT9 whole = { 0, 0, layerW, layerH, 0.0f, 1.0f };
			device->SetViewport(&whole);
			QuadStates(device);
			device->SetTexture(0, nullptr);
			device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
			device->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_ALPHA);
			device->SetRenderState(D3DRS_MULTISAMPLEANTIALIAS, TRUE);
			device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
			device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TFACTOR);
			device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
			device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TFACTOR);
			// alpha 1 everywhere ...
			device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
			device->SetRenderState(D3DRS_TEXTUREFACTOR, 0xFFFFFFFF);
			Quad(device, (float)layerW, (float)layerH, 0.0f);
			// ... and 0 where the depth buffer still holds its clear value (nothing of the pass was drawn there; per sample when
			// multisampled). The game's depth is REVERSED here (cleared to 0, nearer is greater: found by test 2026-11-13); the other
			// direction is tested too, so either works.
			device->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
			device->SetRenderState(D3DRS_TEXTUREFACTOR, 0x00000000);
			device->SetRenderState(D3DRS_ZFUNC, D3DCMP_GREATEREQUAL);	// 0 >= stored: only where the buffer holds 0
			Quad(device, (float)layerW, (float)layerH, 0.0f);
			device->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);		// 1 <= stored: only where the buffer holds 1
			Quad(device, (float)layerW, (float)layerH, 1.0f);
			block->Apply();
			block->Release();
			ready = true;
		}
		// Multisampled: the samples' mean into the layer (colour: uncovered samples are black, so it comes out multiplied by the covered
		// share, which is what the overlay's blend expects; alpha: the covered share).
		if (msSurface && ready && FAILED(device->StretchRect(msSurface, nullptr, layerSurface, nullptr, D3DTEXF_NONE))) ready = false;
		// The scene target and its depth buffer back. The small frame's effects must not find the arms' depth at the wrong size: the
		// depth buffer is cleared (the renderer's own clear: it knows the depth's direction), so the viewmodel depth texture resolved
		// after this is empty.
		device->SetRenderTarget(0, savedTarget);	// (the viewport becomes the whole target)
		device->SetDepthStencilSurface(passDepth);
		TheRenderManager->Clear(nullptr, NiRenderer::kClear_ZBUFFER);
		for (int i = 0; i < 3; i++) { device->SetRenderTarget(i + 1, heldExtra[i]); if (heldExtra[i]) { heldExtra[i]->Release(); heldExtra[i] = nullptr; } }
		device->SetViewport(&savedPort);
		if (passDepth) { passDepth->Release(); passDepth = nullptr; }
		if (savedTarget) { savedTarget->Release(); savedTarget = nullptr; }
	}
	// UNOFFICIAL 2026-11-15 fpnative-fix (docs/next/FPNATIVE-SEETHROUGH.md): the small frame's Exposure pass darkens or lifts the picture
	// before the layer is laid over it, so the arms missed it (a brighter gun than with the switch off). The composite gives the layer's
	// colour the same exposure (Exposure.fx.hlsl ExposurePS, the classic mode; the layer's colour is un-multiplied by its coverage first and
	// multiplied again after, so smooth edges get the same curve). Pixels with no coverage (an additive muzzle flash) take it as they are.
	IDirect3DPixelShader9* exposurePS = nullptr;
	bool exposureTried = false;
	IDirect3DPixelShader9* ExposureShader(IDirect3DDevice9* device) {
		if (exposureTried) return exposurePS;
		exposureTried = true;
		static const char* kPS =
			"sampler2D Layer : register(s0);\n"
			"sampler2D AvgLuma : register(s1);\n"
			"float4 Data : register(c0);\n"	// x: TESR_ExposureData.x (pivot), y: .y (strength)
			"float3 Lin(float3 c) { return (c <= 0.04045) ? c / 12.92 : pow(abs((c + 0.055) / 1.055), 2.4); }\n"
			"float3 Delin(float3 c) { return (c <= 0.0031308) ? c * 12.92 : pow(abs(c), 1.0 / 2.4) * 1.055 - 0.055; }\n"
			"float4 main(float2 uv : TEXCOORD0) : COLOR0 {\n"
			"	float4 c = tex2D(Layer, uv);\n"
			"	float average = max(tex2D(AvgLuma, float2(0.5, 0.5)).g, 1.0e-6);\n"
			"	float pivot = max(Data.x, 1.0e-6);\n"
			"	float factor = (max(log(average / pivot), 0.0) + 1.0) / (max(log(pivot / average), 0.0) + 1.0);\n"
			"	float cover = c.a > 0.001 ? c.a : 1.0;\n"
			"	float3 l = Lin(max(c.rgb / cover, 0.0));\n"
			"	c.rgb = Delin(lerp(l, l / factor, Data.y)) * cover;\n"
			"	return c;\n"
			"}\n";
		ID3DXBuffer* code = nullptr;
		ID3DXBuffer* errors = nullptr;
		const bool ok = SUCCEEDED(D3DXCompileShader(kPS, (UINT)strlen(kPS), NULL, NULL, "main", "ps_2_0", 0, &code, &errors, NULL)) && code &&
			SUCCEEDED(device->CreatePixelShader((const DWORD*)code->GetBufferPointer(), &exposurePS));
		if (!ok) {
			Logger::Log("UNOFFICIAL FirstPersonNativeScale: the layer's exposure shader did not compile (%s): the arms keep the picture's exposure out",
				errors ? (const char*)errors->GetBufferPointer() : "no message");
			exposurePS = nullptr;
		}
		if (code) code->Release();
		if (errors) errors->Release();
		return exposurePS;
	}
	// UNOFFICIAL 2026-11-15 fpnative-fix: the game's tonemap blends NVR's bloom buffer into every pixel (ISHDRBLENDINSHADERCIN: lerp(image,
	// bloom, Blending), 0.04 by default), and that buffer was made in the small frame, which has no arms: over the gun it blended in the
	// blurred world behind it (the sky), the "very slightly see-through" gun. It is made again here from the picture with the arms laid
	// in, as a frame drawn at full size makes it (only in a frame whose chain made it; the small frame's copy is overwritten).
	void BloomFromPicture(IDirect3DDevice9* device, IDirect3DSurface9* picture) {
		BloomEffect* bloom = TheShaderManager->Effects.Bloom;
		if (!bloom || !bloom->Enabled || bloom->BufferFrame != TheFrameRateManager->FrameNumber || bloom->Constants.ExtraData.x == 0.0f) return;
		IDirect3DTexture9* pictureTexture = nullptr;
		if (FAILED(picture->GetContainer(IID_IDirect3DTexture9, (void**)&pictureTexture)) || !pictureTexture) return;
		IDirect3DStateBlock9* block = nullptr;
		if (SUCCEEDED(device->CreateStateBlock(D3DSBT_ALL, &block)) && block) {
			// The states the effect chain draws with (PreStep_FrameQuad and the image-space hook's preTonemapStates).
			device->SetFVF(FrameFVF);
			device->SetStreamSource(0, TheShaderManager->FrameVertex, 0, sizeof(FrameVS));
			device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
			device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
			device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
			device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
			device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
			device->SetRenderState(D3DRS_COLORWRITEENABLE, 15);
			device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
			device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
			// The first downsample reads TESR_RenderedBuffer, which follows TheTextureManager->RenderedTexture (as the frame chain swaps it).
			IDirect3DTexture9* savedRendered = TheTextureManager->RenderedTexture;
			TheTextureManager->RenderedTexture = pictureTexture;
			bloom->RenderBloomBuffer(picture);
			TheTextureManager->RenderedTexture = savedRendered;
			block->Apply();
			block->Release();
			// The renderer's record of the bound textures follows the device again (the effect noted its own).
			for (DWORD stage = 0; stage < 16; stage++) {
				IDirect3DBaseTexture9* bound = nullptr;
				device->GetTexture(stage, &bound);
				TheRenderManager->renderState->NoteDeviceTexture(stage, bound);
				if (bound) bound->Release();
			}
		}
		pictureTexture->Release();
	}
	// From FlushRenderScale, right after UpscaleAfterEffects: picture is the surface the upscaled frame is in.
	void Flush(IDirect3DSurface9* picture) {
		if (!ready) return;
		ready = false;
		D3DSURFACE_DESC desc = {};
		if (!picture || !layer || FAILED(picture->GetDesc(&desc)) || desc.Width != layerW || desc.Height != layerH) return;
		// test only: 1 no overlay, 2 the layer's alpha as grey, 3 the layer alone, 4 the overlay without the 2026-11-15 exposure and bloom fixes
		const int debug = TheSettingManager->GetSettingI("Main.Main.Quality", "FirstPersonNativeDebug");
		if (debug == 1) return;
		IDirect3DDevice9* device = TheRenderManager->device;
		// The layer gets the small frame's exposure when its pass drew this frame (the classic mode; GT7 adaptation, Mode 1: not yet).
		ExposureEffect* exposure = TheShaderManager->Effects.Exposure;
		AvgLumaEffect* avgLuma = TheShaderManager->Effects.AvgLuma;
		IDirect3DPixelShader9* exposed = (debug == 0 && exposure && exposure->DrawnFrame == TheFrameRateManager->FrameNumber && !exposure->GT7Mode() &&
			avgLuma && avgLuma->Textures.AvgLumaTexture) ? ExposureShader(device) : nullptr;
		IDirect3DSurface9* targets[4] = {};
		D3DVIEWPORT9 port = {};
		device->GetViewport(&port);
		for (int i = 0; i < 4; i++) device->GetRenderTarget(i, &targets[i]);
		IDirect3DStateBlock9* block = nullptr;
		if (SUCCEEDED(device->CreateStateBlock(D3DSBT_ALL, &block)) && block) {
			device->SetRenderTarget(0, picture);
			for (int i = 1; i < 4; i++) device->SetRenderTarget(i, nullptr);
			QuadStates(device);
			device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
			device->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE);
			device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
			device->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
			// layer colour + (1 - coverage) x picture: the layer's colour is already multiplied by its coverage (black where nothing was
			// drawn), so smooth edges come out right and additive first-person draws that write no depth (a muzzle flash) still add.
			device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
			device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
			device->SetTexture(0, layer);
			device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
			device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
			device->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
			device->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
			device->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
			device->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE);
			device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
			device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
			device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
			device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
			device->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
			device->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
			if (debug == 2) { device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE); device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE | D3DTA_ALPHAREPLICATE); }
			if (debug == 3) device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
			if (exposed) {
				const float data[4] = { exposure->Constants.Data.x, exposure->Constants.Data.y, 0.0f, 0.0f };
				device->SetPixelShader(exposed);
				device->SetPixelShaderConstantF(0, data, 1);
				device->SetTexture(1, avgLuma->Textures.AvgLumaTexture);
				device->SetSamplerState(1, D3DSAMP_MINFILTER, D3DTEXF_POINT);
				device->SetSamplerState(1, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
				device->SetSamplerState(1, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
				device->SetSamplerState(1, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
				device->SetSamplerState(1, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
				device->SetSamplerState(1, D3DSAMP_SRGBTEXTURE, FALSE);
			}
			Quad(device, (float)layerW, (float)layerH, 0.0f);
			block->Apply();
			block->Release();
			if (debug == 0) BloomFromPicture(device, picture);
		}
		for (int i = 0; i < 4; i++) { device->SetRenderTarget(i, targets[i]); if (targets[i]) targets[i]->Release(); }
		device->SetViewport(&port);
	}
}

static void ResolveViewModelDepth() {
	TheRenderManager->ResolveDepthBuffer(TheTextureManager->DepthTextureViewModel);
}
void __fastcall RenderWorldSceneGraphHook(Main* This, UInt32 edx, Sun* SkySun, UInt8 IsFirstPerson, UInt8 WireFrame, UInt8 Arg4) {
	if (gMenu3DDepth > 0) {
		RenderWorldSceneGraph(This, SkySun, IsFirstPerson, WireFrame, Arg4);
		return;
	}
	SessionLog::StageScope stage("the world");
	EndPreSceneTimer();
	WorldRenderedThisFrame = true;
	if (!FrameWorldArgsKnown) { FrameWorldArgsKnown = true; FrameWorldArgs[0] = IsFirstPerson; FrameWorldArgs[1] = WireFrame; FrameWorldArgs[2] = Arg4; }
	FrameWorldCalls++;
	if (FrameWorldCalls == 1) FirstPersonNative::Drop();	// UNOFFICIAL 2026-11-13 FirstPersonNativeScale: a held pass nothing flushed
	// UNOFFICIAL TAA (off by default): the sub-pixel jitter covers the world scene and nothing else -- see
	// TAAEffect::BeginJitter. A no-op unless TAA resolves this frame.
	TAAEffect* TAA = TheShaderManager->Effects.TAA;
	// UNOFFICIAL 2026-10-27 RenderScale ([Shaders.TAA.FSR], TAAUpscale.cpp): also sets the world camera's viewport to the lower internal
	// resolution when that is on (the frame's first world scene only). A no-op otherwise.
	if (FrameWorldCalls == 1 && TheSettingManager->SettingsMain.Main.RenderEffects) {
		if (AuroraEffect* aurora = TheShaderManager->Effects.Aurora)
			aurora->RenderBuffersForWorld(TheRenderManager->device);
		if (VolumetricCloudsEffect* clouds = TheShaderManager->Effects.VolumetricClouds)
			clouds->RenderBuffersForWorld(TheRenderManager->device);
	}
	if (TAA) TAA->BeginJitter(FrameWorldCalls == 1);
	// UNOFFICIAL terrain blending (off by default): the world's depth is copied as the first land shader of this scene binds.
	TerrainShaders::BeginWorldScene();
	ParticleShaders::BeginWorldScene();	// UNOFFICIAL 2026-11-04 soft particles: the same, at the first alpha-blended NoLighting draw
	if (FrameWorldCalls == 1) ShadowAtlas::WorldStart(TheRenderManager->device);	// UNOFFICIAL 2026-10-30 ShadowAtlas WorldStartConvert (test)
	// UNOFFICIAL 2026-11-07 SameFrame RT lamp shadows: this frame's trace before the world's first draw (after the jitter: the rays use it)
	if (FrameWorldCalls == 1) RtLampShadows::TraceBeforeWorld(TheRenderManager->device);
	// UNOFFICIAL 2026-11-10 (PT early kick, env NVR_RT_EARLY_PT; a no-op without it) the path tracer's frame signalled now, collected before
	// its show pass: the helper traces while the world draws. AFTER the lamps' ExchangeEarly: that one waits and collects anything open, so
	// before it the submit would be collected at once; after it the submit reuses the scene it gathered.
	if (FrameWorldCalls == 1) RtPathTrace::SubmitBeforeWorld(TheRenderManager->device);
	{
		// Game geometry drawn with NVR's replacement shaders, including per-object sun shadows.
		static GpuTimer worldTimer("World scene (game)");
		GpuProfileScope gpu(worldTimer, TheRenderManager->device);
		ShaderSplit::BeginContext(ShaderSplit::World);
		RmaosDraw::EnvData::CacheValid = false;
		HiddenObjectCulling::BeginWorld();
		Diagnostics::WorldTargetNote(TheRenderManager->device);	// UNOFFICIAL 2026-11-11: SESSION world target line (once, and when it changes)
		HandBlood::Update();	// UNOFFICIAL: blood on the first-person weapon and gloves (once a frame)
		// UNOFFICIAL the skin blur: its targets are bound only for skin drawn inside the world scene.
		if (TheShaderManager->Effects.SkinScattering) TheShaderManager->Effects.SkinScattering->InWorldScene = true;
		SandstormGlass::BeginWorld();	// UNOFFICIAL sandport: ThroughBlended (RenderBlendedHook)
		WaterMaskDraw::BeginWorld(FrameWorldCalls == 1);	// UNOFFICIAL 2026-11-12 PTWaterMask: this scene's water draws into the path tracer's mask (nothing unless it asked)
		// UNOFFICIAL 2026-10-20 MaterialAware reflections (core/ReflMaterial.h): blended passes keep off the scene's alpha.
		{
			ReflectionsEffect* refl = TheShaderManager->Effects.Reflections;
			const bool reflLive = ReflMaterial::CompiledIn() && TheSettingManager->GetSettingI("Shaders.Reflections.Main", "MaterialAware") > 0 && !(refl && refl->MaterialCopyLikelySkipped());
			ReflMaterial::BeginWorld(TheRenderManager->renderState, TheRenderManager->device, reflLive);
		}
		// UNOFFICIAL 2026-11-03 SmoothCutouts (core/AlphaHash.h): alpha-tested objects hashed while TAA / FSR / DLSS jitter this scene.
		UINT ahW = 0, ahH = 0; D3DXVECTOR2 ahJitter(0.0f, 0.0f);	// (2026-11-16 HashStyle auto: an upscaler resolves this scene)
		const bool ahUpscaler = TAA && (TAAEffect::WorldDrawnSmall(ahW, ahH, ahJitter) || TAA->UsesUpscaler());
		AlphaHash::BeginWorld(TheRenderManager->device, FrameWorldCalls == 1, TAA && TAA->IsJitterActive(), TAA ? TAA->WorldMipBias() : 0.0f, ahUpscaler);	// (2026-11-16 FarCoverage: + the mip bias)
		{
			static bool sOuterMatInit = false;
			if (!sOuterMatInit) {
				sOuterMatInit = true;
				OuterRingLod::SetMaterialResolver(&OuterRingResolveMaterial);
			}
			static constexpr float kZeroClip[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
			TheRenderManager->device->SetPixelShaderConstantF(95, kZeroClip, 1);
			sOuterLodClipSet = false;
			float tClip[4] = {};
			TerrainErosion::SetOuterTerrainClip(
				(GpuDrivenWorld::IsOuterActive() && OuterRingLod::GetActiveTerrainClipParams(OuterLodDitherOffset(), tClip)) ? tClip : nullptr);
		}
		float fallbackSavedLodAdj = 0.0f;
		const bool fallbackLodLock = !Occlusion::Installed && GpuDrivenWorld::IsOuterActive() && WorldSceneGraph && WorldSceneGraph->camera;
		if (fallbackLodLock) {
			fallbackSavedLodAdj = WorldSceneGraph->camera->LODAdjust;
			WorldSceneGraph->camera->LODAdjust = 0.05f;
		}
		RenderWorldSceneGraph(This, SkySun, IsFirstPerson, WireFrame, Arg4);
		CapturedNormals::GrassLateEnd(TheRenderManager->device);
		if (fallbackLodLock && WorldSceneGraph && WorldSceneGraph->camera) {
			WorldSceneGraph->camera->LODAdjust = fallbackSavedLodAdj;
		}
		TerrainErosion::SetOuterTerrainClip(nullptr);
		if (sOuterLodClipSet) {
			static constexpr float kZeroClip[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
			TheRenderManager->device->SetPixelShaderConstantF(95, kZeroClip, 1);
			sOuterLodClipSet = false;
		}
		AlphaHash::EndWorld(TheRenderManager->device);
		ReflMaterial::EndWorld(TheRenderManager->renderState, TheRenderManager->device);
		SandstormGlass::EndWorld();
		WaterMaskDraw::EndWorld();	// UNOFFICIAL 2026-11-12 PTWaterMask
		PassSums::EndWorld(TheRenderManager->device);	// UNOFFICIAL ExactPassSums: a run still open at the world's end is folded in here
		// UNOFFICIAL the skin blur: the SkinShader hooks unbind the targets after every skin draw; this only guarantees
		// nothing after the world scene ever draws into it.
		if (TheShaderManager->Effects.SkinScattering) {
			TheShaderManager->Effects.SkinScattering->InWorldScene = false;
			TheShaderManager->Effects.SkinScattering->Unbind();
		}
		HiddenObjectCulling::EndWorld();
		// Phase 7: pure-Vulkan GDW ObjectMotion while the world hardware depth buffer is still bound and complete.
		if (FrameWorldCalls == 1) GpuDrivenWorld::RenderObjectMotion(TheRenderManager->device);
		ShaderSplit::EndContext();
	}

	TerrainShaders::EndWorldScene();
	ParticleShaders::EndWorldScene();
	// After the material pass, not before: it redraws world geometry over the scene, and must land on exactly the same
	// jittered pixels the world did.
	if (TAA) TAA->EndJitter();
	// UNOFFICIAL 2026-10-27 RenderScale: a world drawn at the lower internal resolution is upscaled by FSR 2 into its own targets
	// (colour + depth buffer) here, before the game's refraction pass, the first-person weapon and the depth resolve below, so
	// everything after sees a full-resolution frame. A no-op unless RenderScale drew this world scene small.
	if (TAA) TAA->UpscaleWorld();

	const bool pipboyOpen = InterfaceManager->IsPipBoyOpen();
	const bool pipboyLive = TheGameMenuManager->IsLiveMenu && (TheGameMenuManager->IsLiveMenu(Menu::kMenuType_BigFour, false, false) == GameMenuManager::MenuPauseState::MENU_LIVE);

	static GpuTimer depthResolveTimer("Depth resolves");
	GpuProfileScope gpuResolve(depthResolveTimer, TheRenderManager->device);
	const bool depthFresh = FrameWorldCalls == 1 && DeferredDepth::SharedWithWorld && DeferredDepth::Ready() &&
		CapturedNormals::Hooked && !SharedDrawState::DepthWrittenSinceCopy && !TAAEffect::UpscaledBeforeEffects();
	SharedDrawState::WatchingDepth = false;
	// On frame 0 of a paused Pip-Boy (Main_RenderMenuBackground), RenderWorldSceneGraph renders the frozen world at native
	// resolution with IsFirstPerson == 0; resolving DepthTexture there ensures it matches the frozen background 1:1 even when
	// RenderScale < 1.0 was active during the raising animation.
	if (!pipboyOpen || pipboyLive || (IsFirstPerson == 0 && FrameWorldCalls == 1)) {
		// UNOFFICIAL 2026-11-04 SkyCoverage (core/SkyCoverage.h): with the game's MSAA, each pixel's sky share from the world's depth samples,
		// after every world draw (the distant land and objects come after the main list) and before the resolve below.
		if (FrameWorldCalls == 1) SkyCoverage::Draw(TheRenderManager->device);
		if (!depthFresh) TheRenderManager->ResolveDepthBuffer(TheTextureManager->DepthTexture);	// the world buffer is left alone while the Pip-Boy is out
		// UNOFFICIAL 2026-10-30 ReactiveMask (core/ReactiveMask.h): what was drawn over the main list, now that this frame's world depth is
		// readable (before the first-person weapon and the RenderScale v2 upscale; a v1 upscale has read FSR's inputs already)
		if (FrameWorldCalls == 1) ReactiveMask::Build(TheRenderManager->device, GlassMask::ThisFrame());
	}

	if (IsFirstPerson == 0) {
		// clear the viewmodel depth buffer
		TheRenderManager->Clear(nullptr, NiRenderer::kClear_ZBUFFER);
		if (ViewModelDepthClearedFrames == 0 || (ViewModelDepthClearedFrames & 63) == 0)	// UNOFFICIAL, see above
				ResolveViewModelDepth();
			ViewModelDepthClearedFrames++;
	}
}

static bool IsEnvTemplatePixelShaderBound() {
	const char* name = ShaderRecordPixel::Current ? ShaderRecordPixel::Current->Name : nullptr;
	return name && (!strcmp(name, "SLS2057.pso") || !strcmp(name, "SLS2058.pso"));
}

using RenderFirstPersonMethod = void(__thiscall*)(Main*, NiDX9Renderer*, NiGeometry*, Sun*, BSRenderedTexture*);
RenderFirstPersonMethod RenderFirstPerson = reinterpret_cast<RenderFirstPersonMethod>(Hooks::RenderFirstPerson);
void __fastcall RenderFirstPersonHook(Main* This, UInt32 edx, NiDX9Renderer* Renderer, NiGeometry* Geo, Sun* SkySun, BSRenderedTexture* RenderedTexture) {
	if (gMenu3DDepth > 0) {
		RenderFirstPerson(This, Renderer, Geo, SkySun, RenderedTexture);
		return;
	}
	SessionLog::StageScope stage("first person");
	// Clear the depth buffer before rendering first person model to prevent clipping with world objects & other artefacts
	static GpuTimer firstPersonTimer("First person (game)");
	GpuProfileScope gpu(firstPersonTimer, TheRenderManager->device);
	FrameFirstPersonCalls++;
	// UNOFFICIAL 2026-11-13 FirstPersonNativeScale: into its own full-size layer, laid over the picture after the upscale (FirstPersonNative)
	const bool nativeLayer = FirstPersonNative::Begin();
	TheRenderManager->Clear(nullptr, NiRenderer::kClear_ZBUFFER);
	//ThisCall(0x00874C10, Global);
	ShaderSplit::BeginContext(ShaderSplit::FirstPerson);
	RmaosDraw::EnvData::CacheValid = false;
	// UNOFFICIAL: the first-person model's metal strength ([Shaders.PBR.Metal] FirstPerson) for this pass only.
	PBRShaders* pbr = TheShaderManager->Shaders.PBR;
	if (pbr) pbr->BeginFirstPerson(TheRenderManager->device);
	// UNOFFICIAL 2026-11-04 ViewModelShadows (ShadowManager::RenderViewModelShadowMap): the arms and weapon alone into the character map,
	// between draws, before the game's first-person render. They are posed for the frame by now (moved to the origin and updated in
	// 0x874C10, which also queued their cull task); the game clears the root's APP_CULLED only inside that render, so it is cleared here
	// for the map's walk and put back. The map's constants go to the device at once (a shader the game keeps bound from the world render
	// would not upload them; c206-c209 and c213-c214, CharacterMapShadow's, outdoors only) and are put back after the render.
	ShadowsExteriorEffect* shadows = TheShaderManager->Effects.ShadowsExteriors;
	bool viewModelShadows = false;
	D3DXMATRIX savedCharacterCameraToLight;
	D3DXVECTOR4 savedCharacterCenter, savedCharacterData;
	if (shadows && Player && Player->firstPersonNiNode && Player->IsDrawnFirstPerson()) {
		savedCharacterCameraToLight = shadows->Constants.CharacterCameraToLight;
		savedCharacterCenter = shadows->Constants.CharacterCenter;
		savedCharacterData = shadows->Constants.CharacterData;
		NiNode* viewModel = Player->firstPersonNiNode;
		const UInt32 culled = viewModel->m_flags & NiAVObject::NiFlags::APP_CULLED;
		viewModel->m_flags &= ~NiAVObject::NiFlags::APP_CULLED;
		viewModelShadows = TheShadowManager->RenderViewModelShadowMap(This->camera);
		viewModel->m_flags |= culled;
		if (viewModelShadows) {
			IDirect3DDevice9* device = TheRenderManager->device;
			device->SetPixelShaderConstantF(206, (const float*)&shadows->Constants.CharacterCameraToLight, 4);
			device->SetPixelShaderConstantF(213, (const float*)&shadows->Constants.CharacterCenter, 1);
			device->SetPixelShaderConstantF(214, (const float*)&shadows->Constants.CharacterData, 1);
		}
	}
	PbrPop::ActorPasses::FirstPersonNow = 1;	// UNOFFICIAL ActorsInOnePass: the first-person model's passes are built in here
	// UNOFFICIAL 2026-11-09 WeaponMask (core/WeaponMask.h): the weapon's draws tag the stencil from here to the end of the pass (MaterialDraw hooks),
	// for the RT weapon reflections to leave the hands and arms out. Nothing unless [Shaders.Reflections.RT] Weapon is on and WeaponHands off.
	WeaponMask::ExtraWanted = GunFX::NeedsWeaponMask();
	WeaponMask::Begin(TheRenderManager->device);
	// UNOFFICIAL 2026-11-07 (ptaaa-firstperson) PTViewModel: the model's colour, normals and material into the G-buffer, for the path
	// tracer to light it (core/CapturedNormals.h BeginViewModelSpan; nothing unless the path tracer asked for it this frame)
	// UNOFFICIAL 2026-11-15 DeferredFirstPerson (core/DeferredFirstPerson.h; off: nothing): the same span for the deferred renderer's view model
	DeferredFirstPerson::Begin(TheRenderManager->device, This->camera, viewModelShadows, nativeLayer);	// (fd-batch8: forward while FirstPersonNativeScale's layer takes the pass)
	// UNOFFICIAL 2026-11-20: keep forward 1st-person multi-pass light/specular sums in linear light (same as the world main list),
	// eliminating gamma-space additive ONLY_SPECULAR desaturation and 1-pass vs multi-pass brightness snaps when crossing light boundaries.
	const bool fpLinear = !DeferredFirstPerson::Decided;
	if (fpLinear) { LinearScene::SkipOpaqueConversion = false; LinearScene::BeginSpan(TheRenderManager->device); }
	CapturedNormals::BeginViewModelSpan(TheRenderManager->device);
	DeferredFirstPerson::SpanOpened(TheRenderManager->device);
	// UNOFFICIAL 2026-11-07/20 perf-mirrorfix: the arms and gun write their own alpha over the world's materials (core/ReflMaterial.h);
	// only subtract last frame's reflection coverage from the gun's env map when RT weapon reflections are actually active.
	ReflectionsEffect* reflEff = TheShaderManager->Effects.Reflections;
	ReflMaterial::BeginFirstPerson(TheRenderManager->renderState, TheRenderManager->device,
		ReflMaterial::CompiledIn() && TheSettingManager->GetSettingI("Shaders.Reflections.Main", "MaterialAware") > 0,
		reflEff && reflEff->WeaponReflectionsActive(), IsEnvTemplatePixelShaderBound());
	{
		bool vmCapture = false, vmJitter = false;
		float vmJx = 0.0f, vmJy = 0.0f;
		UINT vmW = 0, vmH = 0;
		if (TAAEffect* taa = TheShaderManager->Effects.TAA) taa->GetViewModelAAState(vmCapture, vmJitter, vmJx, vmJy, vmW, vmH);
		ViewModelMotion::BeginPass(TheRenderManager->device, nativeLayer, vmCapture, vmJitter, vmJx, vmJy, vmW, vmH);
	}
	bool swappedFpInvProj = false;
	D3DXMATRIX savedInvProj;
	bool swappedFpInvView = false;
	D3DXMATRIX savedInvView;
	if (This && This->camera && TheRenderManager && TheRenderManager->device) {
		const NiFrustum& f = This->camera->Frustum;
		const float width = f.Right - f.Left, height = f.Top - f.Bottom;
		if (!f.Ortho && width > 1.0e-6f && height > 1.0e-6f && f.Near > 0.0f && f.Far > f.Near) {
			const bool reversed = NiDX9Renderer::GetSingleton()->m_fZClear < 1.0f;
			const float step = 1.0f / (f.Far - f.Near);
			const float zTerm = reversed ? -(f.Near * step) : f.Far * step;
			const float wTerm = reversed ? f.Near * f.Far * step : -(f.Near * f.Far * step);
			D3DXMATRIX fpProj(
				2.0f / width, 0.0f, 0.0f, 0.0f,
				0.0f, 2.0f / height, 0.0f, 0.0f,
				-(f.Right + f.Left) / width, -(f.Top + f.Bottom) / height, zTerm, 1.0f,
				0.0f, 0.0f, wTerm, 0.0f);
			D3DXMATRIX fpInvProj;
			if (D3DXMatrixInverse(&fpInvProj, nullptr, &fpProj)) {
				savedInvProj = TheRenderManager->InvProjMatrix;
				TheRenderManager->InvProjMatrix = fpInvProj;
				// Upload directly to VS SHADOW_INVPROJ_REG slots (c100 default, c240 ObjectTemplate/SkinTemplate/SM3003-4)
				// so an already-bound vertex shader whose SetCT() is skipped (BoundHandle == ShaderHandle) gets fpInvProj immediately.
				TheRenderManager->device->SetVertexShaderConstantF(100, (const float*)&fpInvProj, 4);
				TheRenderManager->device->SetVertexShaderConstantF(240, (const float*)&fpInvProj, 4);
				swappedFpInvProj = true;
			}
		}
		const NiMatrix33& axes = This->camera->m_worldTransform.rot;
		// UNOFFICIAL 2026-12-19: _14 = 1.0f flags first-person camera space to VS (ObjectVertex / SkinTemplate) so viewDir is
		// reconstructed from MVP + fpInvProj instead of FNV's world-camera c16 EyePosition (fixes B42 True Leaning B42TLTrn ADS chrome snap).
		D3DXMATRIX fpInvView(
			axes.data[0][2], axes.data[1][2], axes.data[2][2], 1.0f,
			axes.data[0][1], axes.data[1][1], axes.data[2][1], 0.0f,
			axes.data[0][0], axes.data[1][0], axes.data[2][0], 0.0f,
			0.0f, 0.0f, 0.0f, 1.0f);
		savedInvView = TheRenderManager->InvViewMatrix;
		TheRenderManager->InvViewMatrix = fpInvView;
		TheRenderManager->device->SetVertexShaderConstantF(104, (const float*)&fpInvView, 4);
		TheRenderManager->device->SetVertexShaderConstantF(244, (const float*)&fpInvView, 4);
		swappedFpInvView = true;
	}
	GrassShaders::PendingTstgRestore = false;
	GrassShaders::BoundGrassVS = false;
	PipboyFit::AfterDraw();
	if (TheRenderManager) {
		ClothWind::ForceZero(TheRenderManager->device);
		if (PipboyFit::S.CompiledIn) PipboyFit::Off(TheRenderManager->device);
	}
	RenderFirstPerson(This, Renderer, Geo, SkySun, RenderedTexture);
	if (!ViewModelMotion::VmTanCapturedThisPass && This && This->camera && TheFrameRateManager) {
		const NiFrustum& f = This->camera->Frustum;
		const float width = f.Right - f.Left;
		if (!f.Ortho && width > 1.0e-6f && f.Near > 0.0f && f.Far > f.Near) {
			CapturedNormals::SetViewModelTanX(width * 0.5f, TheFrameRateManager->FrameNumber);
			ViewModelMotion::VmTanCapturedThisPass = true;
		}
	}
	PipboyFit::AfterDraw();
	if (swappedFpInvProj) {
		TheRenderManager->InvProjMatrix = savedInvProj;
		TheRenderManager->device->SetVertexShaderConstantF(100, (const float*)&savedInvProj, 4);
		TheRenderManager->device->SetVertexShaderConstantF(240, (const float*)&savedInvProj, 4);
	}
	if (swappedFpInvView) {
		TheRenderManager->InvViewMatrix = savedInvView;
		TheRenderManager->device->SetVertexShaderConstantF(104, (const float*)&savedInvView, 4);
		TheRenderManager->device->SetVertexShaderConstantF(244, (const float*)&savedInvView, 4);
	}
	ViewModelMotion::EndCapture();
	ReflMaterial::EndFirstPerson(TheRenderManager->renderState, TheRenderManager->device, IsEnvTemplatePixelShaderBound());
	CapturedNormals::EndViewModelSpan(TheRenderManager->device, TheFrameRateManager->FrameNumber, NiDX9Renderer::GetSingleton()->m_fZClear < 1.0f);
	if (fpLinear) LinearScene::EndSpan(TheRenderManager->device);
	DeferredFirstPerson::End(TheRenderManager->device);	// UNOFFICIAL 2026-11-15: the gear's weather and the light passes on the view model (before its sun map's constants go back)
	PbrPop::ActorPasses::FirstPersonNow = 0;
	WeaponMask::End(TheRenderManager->device, TheFrameRateManager->FrameNumber);	// UNOFFICIAL 2026-11-09: the stencil's tags into TESR_WeaponMask (core/WeaponMask.h)
	if (!nativeLayer) SkyCoverage::DrawViewModel(TheRenderManager->device);	// UNOFFICIAL 2026-11-04: the weapon out of the sky share (core/SkyCoverage.h)	// (2026-11-13: not in the small frame with FirstPersonNativeScale)
	if (!nativeLayer) GunFX::ApplyFirstPersonSurface(TheRenderManager->device, This->camera, DeferredFirstPerson::Decided);
	if (viewModelShadows) {
		// The map holds the viewmodel now, not what the world's draws read: nothing later this frame reads it (w 0).
		shadows->Constants.CharacterCameraToLight = savedCharacterCameraToLight;
		shadows->Constants.CharacterCenter = savedCharacterCenter;
		shadows->Constants.CharacterData = savedCharacterData;
		shadows->Constants.CharacterData.w = 0.0f;
	}
	if (TheShaderManager->Effects.SkinScattering) TheShaderManager->Effects.SkinScattering->Unbind();	// UNOFFICIAL the skin blur
	if (pbr) pbr->EndFirstPerson(TheRenderManager->device);
	ShaderSplit::EndContext();
	FirstPersonNative::End();	// UNOFFICIAL 2026-11-13 FirstPersonNativeScale: coverage into the layer's alpha, the scene target back, depth cleared
	ResolveViewModelDepth();
	// Refresh MaterialPayload on 1st-person pixels when DeferredFirstPerson fell back to forward (e.g. ADS/camera mod),
	// so Reflections never reads stale world GDW MaterialPayload behind the hands/weapon.
	if (!nativeLayer && (!TheFrameRateManager || DeferredFirstPerson::FrameValidFrame != TheFrameRateManager->FrameNumber) &&
		CapturedNormals::PayloadDrawn && TheTextureManager && TheTextureManager->DepthTextureViewModel) {
		MaterialPayload::RefreshViewModel(TheRenderManager->device, nullptr, TheTextureManager->DepthTextureViewModel,
			TheRenderManager->IsReversedDepth(), !ReflMaterial::FirstPersonLive);
	}
	if (ViewModelMotion::CaptureWanted) {
		static GpuTimer vmMotionTimer("Viewmodel motion");
		GpuProfileScope gpuVm(vmMotionTimer, TheRenderManager->device);
		ViewModelMotion::Render(TheRenderManager->device, TheTextureManager->DepthTextureViewModel);
	}
	ViewModelDepthClearedFrames = 0;	// UNOFFICIAL: the next third-person frame resolves the cleared buffer again
}

using RenderReflectionsMethod = void(__thiscall*)(WaterManager*, NiCamera*, ShadowSceneNode*);
RenderReflectionsMethod RenderReflections = reinterpret_cast<RenderReflectionsMethod>(Hooks::RenderReflections);

bool gWaterPlanarSkipHooksOk = false;

WaterMTSetupWorldReflFn WaterMTSetupWorldRefl = reinterpret_cast<WaterMTSetupWorldReflFn>(Hooks::WaterMTSetupWorldRefl);
WaterMTRenderWorldReflFn WaterMTRenderWorldRefl = reinterpret_cast<WaterMTRenderWorldReflFn>(Hooks::WaterMTRenderWorldRefl);
WaterMTSetupSkyReflFn WaterMTSetupSkyRefl = reinterpret_cast<WaterMTSetupSkyReflFn>(Hooks::WaterMTSetupSkyRefl);
WaterMTRenderSkyReflFn WaterMTRenderSkyRefl = reinterpret_cast<WaterMTRenderSkyReflFn>(Hooks::WaterMTRenderSkyRefl);
WaterMTSetupSelectiveReflFn WaterMTSetupSelectiveRefl = reinterpret_cast<WaterMTSetupSelectiveReflFn>(Hooks::WaterMTSetupSelectiveRefl);
WaterMTRenderSelectiveReflFn WaterMTRenderSelectiveRefl = reinterpret_cast<WaterMTRenderSelectiveReflFn>(Hooks::WaterMTRenderSelectiveRefl);

static void SkipWaterAccumSlot(WaterManager* This) {
	// UpdatePlaceableWater increments TESWaterSystem::iAccumulationCount (+0x00) just before calling each MTSetup*ReflectionTexture,
	// and WaitOnThreadStage spins until every stage up to that count completes. Decrementing keeps MT stage numbers contiguous.
	if (This && *reinterpret_cast<int*>(This) > 0) --(*reinterpret_cast<int*>(This));
	static bool logged = false;
	if (!logged) {
		logged = true;
		Logger::Log("UNOFFICIAL Reflections: unified/RT water: skipping planar water reflection camera sub-passes (DepthMap & wading stay live every frame).");
	}
}

void __fastcall WaterMTSetupWorldReflHook(WaterManager* This, UInt32 edx, NiCamera* apCamera) {
	if (gSkipWaterPlanarThisFrame) { SkipWaterAccumSlot(This); return; }
	WaterMTSetupWorldRefl(This, apCamera);
}
void __fastcall WaterMTRenderWorldReflHook(WaterManager* This, UInt32 edx) {
	if (gSkipWaterPlanarThisFrame) return;
	WaterMTRenderWorldRefl(This);
}
void __fastcall WaterMTSetupSkyReflHook(WaterManager* This, UInt32 edx, NiCamera* apCamera) {
	if (gSkipWaterPlanarThisFrame) { SkipWaterAccumSlot(This); return; }
	WaterMTSetupSkyRefl(This, apCamera);
}
void __fastcall WaterMTRenderSkyReflHook(WaterManager* This, UInt32 edx) {
	if (gSkipWaterPlanarThisFrame) return;
	WaterMTRenderSkyRefl(This);
}
void __fastcall WaterMTSetupSelectiveReflHook(WaterManager* This, UInt32 edx, NiCamera* apCamera, void* apWaterGroup, bool abLOD) {
	if (gSkipWaterPlanarThisFrame) { SkipWaterAccumSlot(This); return; }
	WaterMTSetupSelectiveRefl(This, apCamera, apWaterGroup, abLOD);
}
void __fastcall WaterMTRenderSelectiveReflHook(WaterManager* This, UInt32 edx, void* apWaterGroup) {
	if (gSkipWaterPlanarThisFrame) return;
	WaterMTRenderSelectiveRefl(This, apWaterGroup);
}

void __fastcall RenderReflectionsHook(WaterManager* This, UInt32 edx, NiCamera* Camera, ShadowSceneNode* SceneNode) {
	SessionLog::StageScope stage("the water reflection");
	// UNOFFICIAL 2026-11-12 [Main.Main.Scope] Water: the game's reflection renders in a frame a scope's picture was drawn for, and
	// whether any is for the picture's camera (the Scope WATER log line). The picture is drawn just before the frame number advances.
	if (ScopeCamera::ScenesDrawn && ScopeCamera::FrameNumber() - ScopeCamera::LastSceneFrame == 1) {
		ScopeCamera::ReflectionCalls++;
		if ((const void*)Camera == ScopeCamera::LastCamera) ScopeCamera::ReflectionCallsExtra++;
	}
	ReflectionProbe::HookCamera = Camera;
	// UNOFFICIAL 2026-12-01 surgical planar skip: TESWaterSystem::UpdateWaterSystem (0x004E1BC0) updates EyePos, wading ripples,
	// and the screen-space DepthMap every frame. Skipping 0x004E1BC0 froze DepthMap and made the shoreline slide with the camera.
	// When WaterSkipsPlanar() is true and our 6 planar sub-pass hooks attached, let 0x004E1BC0 run every frame and skip only the
	// planar reflection camera setup/render sub-passes inside UpdatePlaceableWater.
	ReflectionsEffect* reflections = TheShaderManager->Effects.Reflections;
	const bool skipPlanar = gWaterPlanarSkipHooksOk && reflections && reflections->WaterSkipsPlanar();
	struct PlanarSkipGuard {
		PlanarSkipGuard(bool on, NiCamera* cam) {
			gSkipWaterPlanarThisFrame = on;
			if (on) SetupWaterDepthCull(cam);
		}
		~PlanarSkipGuard() {
			gWaterDepthCull.valid = false;
			gSkipWaterPlanarThisFrame = false;
		}
	} planarSkipGuard(skipPlanar, Camera);

	if (!TheSettingManager->SettingsMain.Main.ForceReflections) {
		// Hooked for profiling in this mode: the game's water update pass, unchanged unless CheapReflections is on.
		static GpuTimer reflectionsTimer("Water reflections (game)");
		static GpuTimer waterDepthTimer("Water depth/update (game)");
		static CpuTimer reflectionsCpuTimer("Water reflections (CPU)");
		static CpuTimer waterDepthCpuTimer("Water depth/update (CPU)");
		CpuProfileScope cpu(skipPlanar ? waterDepthCpuTimer : reflectionsCpuTimer);
		GpuProfileScope gpu(skipPlanar ? waterDepthTimer : reflectionsTimer, TheRenderManager->device);
		CheapReflectionScope cheap;
		UnderwaterTerrainReflectionScope underwaterTerrain;
		ShaderSplit::BeginContext(ShaderSplit::Reflections);
		RenderReflections(This, Camera, SceneNode);
		ShaderSplit::EndContext();
		if (!skipPlanar) {
			if (AuroraEffect* aurora = TheShaderManager->Effects.Aurora) aurora->EndReflectionPass(TheRenderManager->device);
			if (VolumetricCloudsEffect* clouds = TheShaderManager->Effects.VolumetricClouds) clouds->EndReflectionPass(TheRenderManager->device);	// UNOFFICIAL
		}
		return;
	}
	
	D3DXVECTOR4* shadowParams = &TheShaderManager->Effects.ShadowsExteriors->Constants.Data;
	const float savedShadow = shadowParams->x;

	D3DXVECTOR4* parallaxParams = &TheShaderManager->Shaders.Terrain->ParallaxConstants.Data;
	const float savedParallax = parallaxParams->x;

	if (DWNode::Get()) DWNode::AddNode("BEGIN REFLECTIONS RENDERING", NULL, NULL);
	shadowParams->x = -1.0f;	// no sun shadows in the water reflection: its geometry is drawn with the scene's own shaders
	parallaxParams->x = 0;
	{
		// ForceReflections renders the full world again into the water reflection map.
		static GpuTimer reflectionsTimer("Water reflections (game)");
		static GpuTimer waterDepthTimer("Water depth/update (game)");
		static CpuTimer reflectionsCpuTimer("Water reflections (CPU)");
		static CpuTimer waterDepthCpuTimer("Water depth/update (CPU)");
		CpuProfileScope cpu(skipPlanar ? waterDepthCpuTimer : reflectionsCpuTimer);
		GpuProfileScope gpu(skipPlanar ? waterDepthTimer : reflectionsTimer, TheRenderManager->device);
		CheapReflectionScope cheap;
		UnderwaterTerrainReflectionScope underwaterTerrain;
		ShaderSplit::BeginContext(ShaderSplit::Reflections);
		RenderReflections(This, Camera, SceneNode);
		ShaderSplit::EndContext();
		if (!skipPlanar) {
			if (AuroraEffect* aurora = TheShaderManager->Effects.Aurora) aurora->EndReflectionPass(TheRenderManager->device);
			if (VolumetricCloudsEffect* clouds = TheShaderManager->Effects.VolumetricClouds) clouds->EndReflectionPass(TheRenderManager->device);	// UNOFFICIAL
		}
	}
	shadowParams->x = savedShadow;
	parallaxParams->x = savedParallax;
	if (DWNode::Get()) DWNode::AddNode("END REFLECTIONS RENDERING", NULL, NULL);
}

static void __cdecl VatsTargetEnter() {
	if (InterlockedIncrement(&gInVatsTargetDraw) == 1) {
		ShaderSplit::BeginContext(ShaderSplit::Outside);
		if (TheShaderManager && TheShaderManager->Effects.SkinScattering) {
			gVatsSavedSkinWorld = TheShaderManager->Effects.SkinScattering->InWorldScene;
			TheShaderManager->Effects.SkinScattering->InWorldScene = false;
		} else {
			gVatsSavedSkinWorld = false;
		}
		gVatsSavedReflWriting = ReflMaterial::Writing;
		ReflMaterial::Writing = false;
	}
}

static void __cdecl VatsTargetLeave() {
	if (InterlockedDecrement(&gInVatsTargetDraw) == 0) {
		ReflMaterial::Writing = gVatsSavedReflWriting;
		if (TheShaderManager && TheShaderManager->Effects.SkinScattering)
			TheShaderManager->Effects.SkinScattering->InWorldScene = gVatsSavedSkinWorld;
		ShaderSplit::EndContext();
	}
}

using RenderPipboyMethod = void(__thiscall*)(Main*, NiGeometry*, NiDX9Renderer*);
RenderPipboyMethod RenderPipboy = reinterpret_cast<RenderPipboyMethod>(Hooks::RenderPipboy);
void __fastcall RenderPipboyHook(Main* This, UInt32 edx, NiGeometry* Geo, NiDX9Renderer* Renderer) {
	const float fov = Player->firstPersonFoV;
	WorldSceneGraph->UpdateParticleShaderFoV(fov);
//	Player->SetFoV(Player->firstPersonFoV);
	RenderPipboy(This, Geo, Renderer);
}

using GetWaterHeightLODMethod = float(__thiscall*)(TESWorldSpace*);
GetWaterHeightLODMethod GetWaterHeightLOD = reinterpret_cast<GetWaterHeightLODMethod>(Hooks::GetWaterHeightLOD);
float __fastcall GetWaterHeightLODHook(TESWorldSpace* This, UInt32 edx) {
	
	if (*(void**)This == reinterpret_cast<void*>(0x0103195C))
		return TheShaderManager->Shaders.Water->Constants.Default.waterSettings.x;
	return This->waterHeight;

}

// UNOFFICIAL 2026-10-30, ported from Balebandro/Physically-Based-Reloaded 1ce5d62 (Alejandro Martinez):
// TESWaterSystem::IsWaterNodeVisible takes the first child of a water reference's 3D (NiNode::GetAt(0)) without
// checking it has any. A LOD water reference whose 3D is a node with no children array yet (NiNode +0xA0 null)
// crashed the game there, from UpdateLODWater in the water reflection pass.
// Such water is not visible: false, as for one with no 3D at all.
bool (__thiscall* IsWaterNodeVisible)(void*, void*, void*) = (bool (__thiscall*)(void*, void*, void*))Hooks::IsWaterNodeVisible;
bool __fastcall IsWaterNodeVisibleHook(void* This, UInt32 edx, void* Ref, void* Camera) {

	if (Ref) {
		void* Node = ((void* (__thiscall*)(void*))(*(void***)Ref)[0x1D0 / 4])(Ref);   // TESObjectREFR::Get3D
		if (Node) {
			const bool IsNode = ((void* (__thiscall*)(void*))(*(void***)Node)[3])(Node) != NULL;   // NiObject::IsNode
			if (!IsNode || !*(void**)((UInt8*)Node + 0xA0)) return false;
		}
	}
	return (*IsWaterNodeVisible)(This, Ref, Camera);

}

bool lockpickSkipToggle = false;

// UNOFFICIAL 2026-11-23 RenderScaleGuard: external post-process plugins (such as DoF-Fix.dll) can invoke ImageSpaceManager::RenderEffect
// between RenderWorldSceneGraph and ProcessImageSpaceShaders while RenderScale v2 is still pending in the top-left sub-rect. Flush the
// upscale before the effect reads/writes MainTarget so it never double-squeezes or corrupts the world corner.
RenderImageSpaceEffectFn RenderImageSpaceEffect = reinterpret_cast<RenderImageSpaceEffectFn>(Hooks::RenderImageSpaceEffect);
UInt32 __fastcall RenderImageSpaceEffectHook(void* This, UInt32 edx, UInt32 aeEffectID, NiDX9Renderer* apRenderer,
	BSRenderedTexture* apSourceTarget, BSRenderedTexture* apDestTarget, void* apParam, bool abEndFrame) {
	if (gInImageSpaceDepth == 0 && TheShaderManager && TheShaderManager->Effects.TAA && TheShaderManager->Effects.TAA->UpscalePending()) {
		TAAEffect* taa = TheShaderManager->Effects.TAA;
		IDirect3DSurface9* worldTarget = taa->UpscaleTarget();
		IDirect3DSurface9* srcSurf = nullptr;
		IDirect3DSurface9* dstSurf = nullptr;
		if (apSourceTarget && apSourceTarget->GetD3DTexture(0)) apSourceTarget->GetD3DTexture(0)->GetSurfaceLevel(0, &srcSurf);
		if (apDestTarget && apDestTarget->GetD3DTexture(0)) apDestTarget->GetD3DTexture(0)->GetSurfaceLevel(0, &dstSurf);
		const bool touchesWorld = worldTarget && (srcSurf == worldTarget || dstSurf == worldTarget);
		if (touchesWorld) {
			const UInt32 caller = (UInt32)_ReturnAddress();
			char mod[MAX_PATH] = {};
			CpuSplit::ModuleName(caller, mod, sizeof(mod));
			const bool hasViewModel = FrameFirstPersonCalls > 0;
			taa->UpscaleDeferredEarly(worldTarget, hasViewModel, aeEffectID, mod[0] ? mod : "unknown", false);
			if (hasViewModel) FirstPersonNative::Flush(worldTarget);
		}
		if (srcSurf) srcSurf->Release();
		if (dstSurf) dstSurf->Release();
	}
	return RenderImageSpaceEffect(This, aeEffectID, apRenderer, apSourceTarget, apDestTarget, apParam, abEndFrame);
}

// UNOFFICIAL 2026-10-27 RenderScale v2: a frame drawn small (world + weapon) is upscaled before the game's image space, also on the
// paths below that skip NVR's effects. Surface: the scene target when the caller has it, else the game's source target's.
static void FlushRenderScale(BSRenderedTexture* SourceTarget, IDirect3DSurface9* Surface = nullptr, bool runBloodJets = false) {
	TAAEffect* taa = TheShaderManager->Effects.TAA;
	if (!taa || !taa->UpscalePending()) return;
	IDirect3DSurface9* own = nullptr;
	if (!Surface && SourceTarget && SourceTarget->GetD3DTexture(0)) SourceTarget->GetD3DTexture(0)->GetSurfaceLevel(0, &own);
	IDirect3DSurface9* picture = Surface ? Surface : own;
	taa->UpscaleAfterEffects(picture);
	if (runBloodJets && picture && TheShaderManager && TheShaderManager->Effects.CombineDepth && TheShaderManager->Effects.CombineDepth->Textures.CombinedDepthTexture) {
		BloodFluid::ApplyJets(TheRenderManager->device, picture, TheShaderManager->Effects.CombineDepth->Textures.CombinedDepthTexture, false);
	}
	FirstPersonNative::Flush(picture);	// UNOFFICIAL 2026-11-13 FirstPersonNativeScale: the held pass, at the screen's size over the upscaled picture
	if (own) own->Release();
}

using ProcessImageSpaceShadersMethod = void(__cdecl*)(NiDX9Renderer*, BSRenderedTexture*, BSRenderedTexture*);
ProcessImageSpaceShadersMethod ProcessImageSpaceShaders = reinterpret_cast<ProcessImageSpaceShadersMethod>(Hooks::ProcessImageSpaceShaders);
void __cdecl ProcessImageSpaceShadersHook(NiDX9Renderer* Renderer, BSRenderedTexture* SourceTarget, BSRenderedTexture* DestinationTarget) {
	SessionLog::StageScope stage("effects");
	if (TheShaderManager->Effects.SkinScattering) TheShaderManager->Effects.SkinScattering->Unbind();	// UNOFFICIAL the skin blur

	// UNOFFICIAL 2026-12-27: an offscreen render target whose dimensions do not match the screen (e.g. a rendered-menu /
	// Pip-Boy UI texture pass) is never the world HDR scene; run vanilla image space directly without touching RenderScale
	// or this frame's Pre/Post-tonemap tracking.
	if (SourceTarget && TheRenderManager) {
		IDirect3DTexture9* stex = SourceTarget->GetD3DTexture(0);
		D3DSURFACE_DESC sdesc = {};
		if (stex && SUCCEEDED(stex->GetLevelDesc(0, &sdesc)) &&
			(sdesc.Width != TheRenderManager->width || sdesc.Height != TheRenderManager->height)) {
			ImageSpaceScope isScope;
			ProcessImageSpaceShaders(Renderer, SourceTarget, DestinationTarget);
			return;
		}
	}

	bool live3D = false;	// normal menus, but 3D (lockpick etc)
	if (TESMain::IsMenuBackgroundReady() && TheGameMenuManager->IsLiveMenu && InterfaceManager->currentMode != 1) {
		const bool lockpickLive = LockPickMenu::GetSingleton() && TheGameMenuManager->IsLiveMenu(Menu::kMenuType_LockPick, false, false) == GameMenuManager::MENU_LIVE;
		live3D = lockpickLive;
	}

	// UNOFFICIAL 2026-11-01 LockpickEffects (tester report: strange visuals in the lockpick view): while the lockpick screen is open, live
	// (a real-time-menus mod: the world keeps drawing behind the lock) or paused, the frame gets the game's own image space only.
	// true = as before (NVR's effects on the world pass behind a live lock).
	// The game's image space alone, after the RenderScale upscale (UNOFFICIAL 2026-10-27 RenderScale v2)
	auto gameImageSpaceOnly = [&]() {
		FlushRenderScale(SourceTarget);
		ImageSpaceScope isScope;
		ProcessImageSpaceShaders(Renderer, SourceTarget, DestinationTarget);
	};
	if (LockPickMenu::GetSingleton() && InterfaceManager->IsOpen(Menu::kMenuType_LockPick) && !TheSettingManager->GetSettingI("Main.Main.Misc", "LockpickEffects")) {
		lockpickSkipToggle = false;
		gameImageSpaceOnly();
		return;
	}
	// RaceSex / CharGen / Surgery 3D menus (RobCo Reflectron) draw their 3D UI frame with vanilla shaders
	// before ProcessImageSpaceShaders; route through vanilla image space with NVR bloom zeroed so it isn't blown out.
	if (TheShaderManager && TheShaderManager->GameState.FaceMenuIsOn) {
		BloomEffect* bloom = TheShaderManager->Effects.Bloom;
		const float bloomFlag = bloom ? bloom->Constants.ExtraData.x : 0.0f;
		if (bloom) bloom->Constants.ExtraData.x = 0.0f;
		gameImageSpaceOnly();
		if (bloom) bloom->Constants.ExtraData.x = bloomFlag;
		return;
	}

	// A live 3D menu draws every other frame: the frame between gets the game's image space alone.
	if (live3D) {
		if (lockpickSkipToggle) {
			lockpickSkipToggle = false;
			gameImageSpaceOnly();
			return;
		}
		lockpickSkipToggle = true;
	}
	else
		lockpickSkipToggle = false;

	FrameImageSpaceCalls++;
	if (WorldSceneGuardActive()) {
		// No world scene has been rendered for several frames (or MenuSceneGuard caught a paused menu background such as
		// the Pip-Boy): skip pre-tonemap effects (already baked into the frozen background) and run menu-safe post-tonemap
		// passes (Coloring, post-LUT, PipBoyBlur DoF, Sharpening, Cinema, ImageAdjust, SkyDither) so visuals don't snap.
		static bool announced = false;
		if (!announced) { Logger::Log("UNOFFICIAL world scene guard: no world scene render for %u frames, Vegas Shaders pre-tonemap effects skipped until it returns.", WorldMissStreak); announced = true; }
#if NVR_TEST_TOOLS
		SettingShots::BeginFrame();	// UNOFFICIAL 2026-10-20, test only: the shots go on over a menu's still background (Pip-Boy pictures)
#endif
		PrepareSceneCameras();
		// UNOFFICIAL 2026-10-20 MenuSceneGuard: NVR's bloom is not drawn in these frames, so the HDR blend (ISHDRBLENDINSHADERCIN) took
		// the last one it made, frozen (in the Pip-Boy: of the world before it opened, or of the Pip-Boy part way through opening). It
		// takes the game's own bloom of this frame instead, as with NVR's bloom off; NVR's flag comes back with its next frame.
		BloomEffect* bloom = TheShaderManager->Effects.Bloom;
		const float bloomFlag = bloom ? bloom->Constants.ExtraData.x : 0.0f;
		if (bloom && TheSettingManager->SettingsMain.Main.MenuSceneGuard) bloom->Constants.ExtraData.x = 0.0f;
		FlushRenderScale(SourceTarget);	// UNOFFICIAL 2026-10-27 RenderScale v2
		{
			ImageSpaceScope isScope;
			ProcessImageSpaceShaders(Renderer, SourceTarget, DestinationTarget);
		}
		if (bloom) bloom->Constants.ExtraData.x = bloomFlag;
		if (DestinationTarget == nullptr && TheRenderManager->currentRTGroup &&
			TheRenderManager->currentRTGroup->RenderTargets[0] && TheRenderManager->currentRTGroup->RenderTargets[0]->data) {
			IDirect3DSurface9* outputSurface = TheRenderManager->currentRTGroup->RenderTargets[0]->data->Surface;
			if (outputSurface) {
				TheShaderManager->RenderMenuSafePostEffects(outputSurface);
				FramePostTonemapRan = true;
				PixelInspector::CaptureIf("Final (before the HUD)", outputSurface);
				PixelInspector::EndFrame();
#if NVR_TEST_TOOLS
				SettingShots::Capture(outputSurface);
				LiveStudioBridge::TickPreHud(TheRenderManager->device, outputSurface);
#endif
				TheRenderManager->CheckAndTakeScreenShot(outputSurface, TheSettingManager->SettingsMain.Main.HDRScreenshot);
			}
		}
		return;
	}

	// UNOFFICIAL 2026-12-27: deterministic live-menu / two-pass handling (replaces cross-frame renderedSkipToggle).
	// When PreTonemap already ran on this frame's world HDR pass (e.g. Call 1 captured world -> DestinationTarget != nullptr,
	// Call 2 presents background + 3D Pip-Boy -> DestinationTarget == nullptr), skip PreTonemap on Call 2 and run PostTonemap once.
	if (FramePreTonemapRan) {
		if (DestinationTarget != nullptr || FramePostTonemapRan) {
			gameImageSpaceOnly();
			return;
		}
		PrepareSceneCameras();
		BloomEffect* bloom = TheShaderManager->Effects.Bloom;
		const float bloomFlag = bloom ? bloom->Constants.ExtraData.x : 0.0f;
		if (bloom) bloom->Constants.ExtraData.x = 0.0f;
		FlushRenderScale(SourceTarget);
		{
			ImageSpaceScope isScope;
			ProcessImageSpaceShaders(Renderer, SourceTarget, DestinationTarget);
		}
		if (bloom) bloom->Constants.ExtraData.x = bloomFlag;
		if (TheRenderManager->currentRTGroup &&
			TheRenderManager->currentRTGroup->RenderTargets[0] && TheRenderManager->currentRTGroup->RenderTargets[0]->data) {
			IDirect3DSurface9* outputSurface = TheRenderManager->currentRTGroup->RenderTargets[0]->data->Surface;
			if (outputSurface) {
				IDirect3DDevice9* device = TheRenderManager->device;
				const bool pausedMenuCall2 = !TheShaderManager->GameState.PipBoyLive &&
					(TheShaderManager->GameState.PipBoyIsOn || (TESMain::IsMenuBackgroundReady() && InterfaceManager && InterfaceManager->currentMode != 1));
				if (pausedMenuCall2) {
					TheShaderManager->RenderMenuSafePostEffects(outputSurface);
					FramePostTonemapRan = true;
					PixelInspector::CaptureIf("Final (before the HUD)", outputSurface);
					PixelInspector::EndFrame();
#if NVR_TEST_TOOLS
					SettingShots::Capture(outputSurface);
					LiveStudioBridge::TickPreHud(device, outputSurface);
#endif
					TheRenderManager->CheckAndTakeScreenShot(outputSurface, TheSettingManager->SettingsMain.Main.HDRScreenshot);
				}
				else {
					if (FrameFirstPersonCalls > 0 && TheShaderManager->Effects.CombineDepth &&
						TheShaderManager->Effects.CombineDepth->Enabled && TheShaderManager->Effects.CombineDepth->Effect &&
						TheShaderManager->Effects.CombineDepth->Textures.CombinedDepthSurface &&
						TheTextureManager && TheTextureManager->DepthTexture && TheTextureManager->DepthTextureViewModel) {
						TheShaderManager->RenderDepthAndNormals(outputSurface, false);
					}
					TheShaderManager->RenderEffects(outputSurface);
					FramePostTonemapRan = true;
					PixelInspector::CaptureIf("Final (before the HUD)", outputSurface);
					PixelInspector::EndFrame();
#if NVR_TEST_TOOLS
					EffectSelfTest::Capture(EffectSelfTest::Final, outputSurface);
					SettingShots::Capture(outputSurface);
					LiveStudioBridge::TickPreHud(device, outputSurface);
#endif
					ReShadeIntegration::RenderEffects(outputSurface);
					TheRenderManager->CheckAndTakeScreenShot(outputSurface, TheSettingManager->SettingsMain.Main.HDRScreenshot);
					Diagnostics::OnFinalPicture(device, outputSurface);
					ReflectionProbe::EndFrame();
				}
			}
		}
		return;
	}

	IDirect3DDevice9* device = TheRenderManager->device;
	NiDX9RenderState* renderState = TheRenderManager->renderState;
	IDirect3DSurface9* gameSurface = nullptr;
	IDirect3DSurface9* outputSurface = nullptr;
	const auto& mainSettings = TheSettingManager->SettingsMain.Main;

	PrepareSceneCameras();
	IDirect3DTexture9* srcTex = SourceTarget ? SourceTarget->GetD3DTexture(0) : nullptr;
#if NVR_TEST_TOOLS
	EffectSelfTest::BeginFrame();	// UNOFFICIAL, diagnostic: NeonSpillSelfTest (sets its configuration after the settings are read)
	SettingShots::BeginFrame();		// UNOFFICIAL, test only: the auto-test's A/B shots (SettingShots.h)
	ParityTest::BeginFrame();		// UNOFFICIAL 2026-11-14, test only: the parity self-test (ParityTest.h; after the shots, which may start it)
	if (ParityTest::CaptureNow && srcTex) {	// its 'world' point: the scene target before any effect (as the 'world' shots below)
		IDirect3DSurface9* scene = nullptr;
		if (SUCCEEDED(srcTex->GetSurfaceLevel(0, &scene)) && scene) { ParityTest::Capture(ParityTest::World, scene); scene->Release(); }
	}
	if (SettingShots::WorldCapture && srcTex) {	// UNOFFICIAL, test only: 'world' shots, the game's scene buffer before NVR's effects
		IDirect3DSurface9* scene = nullptr;
		if (SUCCEEDED(srcTex->GetSurfaceLevel(0, &scene)) && scene) { SettingShots::CaptureWorld(device, scene); scene->Release(); }
	}
#endif

	if (srcTex && mainSettings.RenderPreTonemapping && SUCCEEDED(srcTex->GetSurfaceLevel(0, &gameSurface)) && gameSurface) {	// the game's render target, as a surface

		// Disable render state settings that create artefacts
		// Render states that create artefacts, set in this order (POINTSIZE last: it is the flicker fix)
		static const struct { D3DRENDERSTATETYPE state; UInt32 value; } preTonemapStates[] = {
			{ D3DRS_ZENABLE, D3DZB_FALSE }, { D3DRS_ZWRITEENABLE, D3DZB_FALSE }, { D3DRS_STENCILENABLE, D3DZB_FALSE },
			{ D3DRS_STENCILMASK, D3DZB_FALSE }, { D3DRS_STENCILWRITEMASK, 255 }, { D3DRS_STENCILREF, D3DZB_FALSE },
			{ D3DRS_STENCILPASS, D3DSTENCILOP_KEEP }, { D3DRS_STENCILFUNC, D3DCMP_ALWAYS }, { D3DRS_COLORWRITEENABLE, 15 },
			{ D3DRS_ALPHATESTENABLE, D3DZB_FALSE }, { D3DRS_ALPHABLENDENABLE, D3DZB_FALSE }, { D3DRS_ALPHAREF, 0 },
			{ D3DRS_SRCBLEND, D3DBLEND_ONE }, { D3DRS_DESTBLEND, D3DBLEND_ONE }, { D3DRS_NORMALIZENORMALS, D3DZB_FALSE },
			{ D3DRS_POINTSIZE, 810365505 },	// fix flickering linked to alpha somehow
		};
		for (const auto& entry : preTonemapStates) renderState->SetRenderState(entry.state, entry.value, RenderStateArgs);

		// UNOFFICIAL 2026-10-27 RenderScale v2 (TAAUpscale.cpp): in a frame drawn small, NVR's effects run in its rect.
		if (TheShaderManager->Effects.TAA) TheShaderManager->Effects.TAA->UpscaleBeginEffects();
		TheShaderManager->RenderEffectsPreTonemapping(gameSurface);
		if (mainSettings.RenderEffects && Player && Player->parentCell && !(TheShaderManager->GameState.OverlayIsOn && TESMain::IsMenuBackgroundReady()))
			FramePreTonemapRan = true;

	}
	// UNOFFICIAL 2026-10-27 RenderScale v2: the upscale after them (also when the chain did not run); a no-op unless the frame waits for it.
	FlushRenderScale(SourceTarget, gameSurface, true);
	if (!BloodFluid::PendingJets.worldDone && gameSurface && TheShaderManager && TheShaderManager->Effects.CombineDepth && TheShaderManager->Effects.CombineDepth->Textures.CombinedDepthTexture) {
		TAAEffect* taa = TheShaderManager->Effects.TAA;
		const bool taaWillRunPost = taa && taa->Enabled && taa->ShouldRender() && !taa->ResolvedPreTonemap();
		if (!taaWillRunPost) {
			BloodFluid::ApplyJets(device, gameSurface, TheShaderManager->Effects.CombineDepth->Textures.CombinedDepthTexture, false);
		}
	}
#if NVR_TEST_TOOLS
	if (SettingShots::WorldCapture && srcTex) {	// UNOFFICIAL 2026-11-02, test only: the scene buffer as the game's image space gets it
		IDirect3DSurface9* scene = nullptr;
		if (SUCCEEDED(srcTex->GetSurfaceLevel(0, &scene)) && scene) { SettingShots::CapturePreImageSpace(TheRenderManager->device, scene); scene->Release(); }
	}
#endif

	{
		static GpuTimer imageSpaceTimer("Game image space");
		GpuProfileScope gpu(imageSpaceTimer, device);
		ImageSpaceScope isScope;
		ProcessImageSpaceShaders(Renderer, SourceTarget, DestinationTarget);
	}

	if (DestinationTarget == nullptr && TheRenderManager->currentRTGroup &&
		TheRenderManager->currentRTGroup->RenderTargets[0] && TheRenderManager->currentRTGroup->RenderTargets[0]->data) {
		outputSurface = TheRenderManager->currentRTGroup->RenderTargets[0]->data->Surface;
		if (!mainSettings.RenderPreTonemapping) {
			TheShaderManager->RenderEffectsPreTonemapping(outputSurface);
			if (mainSettings.RenderEffects && Player && Player->parentCell && !(TheShaderManager->GameState.OverlayIsOn && TESMain::IsMenuBackgroundReady()))
				FramePreTonemapRan = true;
		}
		// UNOFFICIAL 2026-10-26 HDR output (core\HdrOutput.h; off by default, needs NVR DXVK): settings, then the highlight gain from
		// the scene before tonemapping and the tonemapper's SDR result (outputSurface still holds it here).
		HdrOutput::BeginFrame(device, SourceTarget ? SourceTarget->GetD3DTexture(0) : nullptr);
		if (HdrOutput::S.Active) {
			static GpuTimer hdrGainTimer("HDR gain pass");
			GpuProfileScope gpu(hdrGainTimer, device);
			HdrOutput::RenderGain(device, outputSurface);
		}
		TheShaderManager->RenderEffects(outputSurface);
		FramePostTonemapRan = true;
		// UNOFFICIAL 2026-10-26 pixel inspector ([Main.Develop.PixelInspector], off by default, needs NVR DXVK 1.5-debug): the final
		// picture before the HUD, then this frame's records go to the non-waiting readback and the settings are read for the next one.
		PixelInspector::CaptureIf("Final (before the HUD)", outputSurface);
		PixelInspector::EndFrame();
#if NVR_TEST_TOOLS
		EffectSelfTest::Capture(EffectSelfTest::Final, outputSurface);	// UNOFFICIAL, diagnostic
		SettingShots::Land::OnPicture(device, outputSurface);	// UNOFFICIAL 2026-10-30, test only: 'landflicker' (before Capture, which may end the shot)
		ParityTest::Capture(ParityTest::Final, outputSurface);	// UNOFFICIAL 2026-11-14, test only: the parity self-test's 'final' point
		SettingShots::Capture(outputSurface);	// UNOFFICIAL, test only
		LiveStudioBridge::TickPreHud(device, outputSurface);	// UNOFFICIAL 2026-12-26: Live Engine Studio pre-HUD/G-buffer capture & anomaly watch
#endif
		ReShadeIntegration::RenderEffects(outputSurface);	// UNOFFICIAL: with ReShade loaded, its effects here (before the HUD) on NVR's depth
		// UNOFFICIAL 2026-12-26 DLSS 4 Frame Generation: capture finished pre-HUD scene color so HUDLess matches Backbuffer 1:1 on non-HUD pixels.
		FrameGen::OnPostTonemap(device, outputSurface);
		if (HdrOutput::S.Active) {
			static GpuTimer hdrMarkTimer("HDR scene copy (mark)");
			GpuProfileScope gpu(hdrMarkTimer, device);
			HdrOutput::MarkScene(outputSurface);	// UNOFFICIAL 2026-10-26: the finished picture before the HUD (HUD pixels stay at paper white)
		}
		HdrOutput::Capture();					// UNOFFICIAL 2026-10-26 test tool ([Shaders.HDR.Main] CaptureFrame)
		TheRenderManager->CheckAndTakeScreenShot(outputSurface, mainSettings.HDRScreenshot);
		Diagnostics::OnFinalPicture(device, outputSurface);	// UNOFFICIAL 2026-11-01: the flash detector and the report key (core/Diagnostics.h)
		ReflectionProbe::EndFrame();
	}

#if NVR_TEST_TOOLS
	EffectSelfTest::EndFrame(outputSurface != NULL);	// UNOFFICIAL, diagnostic: the settings back, the run moves on
#endif
	if (gameSurface) gameSurface->Release();
}

static void RenderMainMenuMovie() {
	auto* bink = TheBinkManager;
	if (TheSettingManager->SettingsMain.Main.ReplaceIntro && InterfaceManager->IsActive(Menu::MenuType::kMenuType_Main))
		bink->Render(MainMenuMovie);
	else
		bink->Close();

}

// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x perframe, imgui-empty-drawdata-skip): ImGuiManager::Render skips the settings menu backend's
// empty round trip only while no Vegas Shaders hook on its calls would act: nothing armed on the draw hooks its 0-primitive
// DrawIndexedPrimitive passes through (CapturedNormals' span, late and own grass, coverage and blended-alpha restores; LinearScene's span
// and one-draw watch; MergeCopies; DisplaceHeight; GrassShadows; DisplaceShadows; the census), and nothing that the Apply's per-register
// restore (DXVK: through ConstantFilter's hooks) would add: ManyLamps' / LandLamps' block put back after a pixel-constant write, a
// LinearPreDecode refresh at the pixel shader's restore. Then today's call ends with the device as it was, and so does the skip.
bool LeanImGuiHooksQuiet() {
	return !CapturedNormals::InSpan && !CapturedNormals::GrassArmed && !CapturedNormals::GrassLateBound && !CapturedNormals::GrassPass &&
		!CapturedNormals::CoverageActive && !CapturedNormals::BlendedAlphaActive && !LinearScene::InSpan && LinearScene::DrawWatch == nullptr &&
		!MergeCopies::DrawAction && !(DisplaceHeight::On && DisplaceHeight::Geometry) && !GrassShadows::Active && !DisplaceShadows::Capturing &&
		!GBufferCensus::Active && !ManyLamps::Bound && !LandLamps::Bound && !LinearPreDecode::Active &&
		!(ShaderWarmUp2::Installed && ShaderWarmUp2::Mode > 0);	// (cross-review: ShaderWarmUp2's draw hook records the 0-primitive draw's setup)
}
// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x perframe review): at the skip, where the round trip would have applied its block, what
// ConstantFilter's Apply hook does there (ConstantFilter::LeanApplySkipped), so no tracked copy is carried past the menu unlike today.
void LeanImGuiApplySkipped() { ConstantFilter::LeanApplySkipped(); }

CallDetour kRenderInterfaceDetour;
static bool gSuppressHudTiles = false;
void __fastcall RenderInterfaceHook(void* apThis, void*, void* apCuller, bool abPipboyVisible) {
	if (!TheRenderManager || !TheShaderManager) {
		ThisCall(kRenderInterfaceDetour.GetOverwrittenAddr(), apThis, apCuller, abPipboyVisible);
		return;
	}
	SessionLog::StageScope stage("the interface");
	// UNOFFICIAL 2026-11-16 fast-restart (core/LateInteriors.h): at the main menu the lamp-shadow records are made once the workers finish them;
	// the warm-ups (native D3D9) wait for that, so they draw those records too, as before
	if (LateInteriors::Any()) { SessionLog::StageScope late("lamp-shadow records"); LateInteriors::Tick(Player && Player->parentCell && Player->parentCell->IsInterior()); }
	if (!LateInteriors::Any()) {
		{ SessionLog::StageScope warm("shader warm-up 2"); ShaderWarmUp2::OnInterfaceFrame(); }	// UNOFFICIAL: at the main menu, draw the recorded drawing setups once (ShaderWarmUp2.h)
	}
	{ SessionLog::StageScope movie("the main menu movie"); RenderMainMenuMovie(); }
	ImGuiManager::NewFrame();
	const auto original = kRenderInterfaceDetour.GetOverwrittenAddr();
	const bool hideHud = BodycamEffect::ShouldHideDefaultHud(abPipboyVisible);
	IDirect3DDevice9* dev = TheRenderManager->device;
	DWORD savedColorWrite = 0x0Fu, savedZWrite = TRUE, savedStencil = FALSE;
	if (hideHud && dev) {
		dev->GetRenderState(D3DRS_COLORWRITEENABLE, &savedColorWrite);
		dev->GetRenderState(D3DRS_ZWRITEENABLE, &savedZWrite);
		dev->GetRenderState(D3DRS_STENCILENABLE, &savedStencil);
		dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
		dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
		dev->SetRenderState(D3DRS_STENCILENABLE, FALSE);
	}
	gSuppressHudTiles = hideHud;
	ThisCall(original, apThis, apCuller, abPipboyVisible);
	gSuppressHudTiles = false;
	if (hideHud && dev) {
		dev->SetRenderState(D3DRS_COLORWRITEENABLE, savedColorWrite);
		dev->SetRenderState(D3DRS_ZWRITEENABLE, savedZWrite);
		dev->SetRenderState(D3DRS_STENCILENABLE, savedStencil);
	}
	ReShadeIntegration::BeforeNVRMenu();	// UNOFFICIAL 2026-10-25: ReShade's effects under NVR's menu, never on it
	ImGuiManager::Render();
#if NVR_TEST_TOOLS
	SettingShots::CaptureMenu();	// UNOFFICIAL 2026-10-19, test only: 'menu' shots (the menu drawn on the picture)
	LiveStudioBridge::TickPostImGui(dev);	// UNOFFICIAL 2026-12-26: Live Engine Studio post-ImGui final capture
#endif
}

static void SetTileShaderConstants() {
	IDirect3DDevice9* dev = TheRenderManager ? TheRenderManager->device : nullptr;
	if (gSuppressHudTiles && dev) {
		static const NiVector4 zero = { 0.0f, 0.0f, 0.0f, 0.0f };
		dev->SetPixelShaderConstantF(0, (const float*)&zero, 1);
		dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
		return;
	}
	if (!TheSettingManager || !TheSettingManager->SettingsMain.Main.ReplaceIntro) return;
	if (!InterfaceManager->IsActive(Menu::MenuType::kMenuType_Main)) return;
	float matrix[16];
	const NiVector4 tint = { 1.0f, 1.0f, 1.0f, 0.0f };
	dev->GetVertexShaderConstantF(0, matrix, 4);
	if ((int)matrix[3] == -1 && (int)matrix[7] == 1 && (int)matrix[15] == 1) dev->SetPixelShaderConstantF(0, (const float*)&tint, 1);
}

__declspec(naked) void SetTileShaderConstantsHook() {

	__asm {
		pushad
		call	SetTileShaderConstants
		popad
		cmp		byte ptr [esi + 0xAC], 0
		jmp		Jumpers::SetTileShaderConstants::Return
	}

}

using ShowDetectorWindowMethod = void*(__thiscall*)(DetectorWindow*, HWND, HINSTANCE, NiNode*, char*, int, int, int, int);
ShowDetectorWindowMethod ShowDetectorWindow = reinterpret_cast<ShowDetectorWindowMethod>(::Hooks::ShowDetectorWindow);
void* __fastcall ShowDetectorWindowHook(DetectorWindow* This, UInt32 edx, HWND Handle, HINSTANCE Instance, NiNode* RootNode, char* FormCaption, int X, int Y, int Width, int Height) {
	
	void* result = ShowDetectorWindow(This, Handle, Instance, RootNode, (char*)"Pipeline detector by Alenet", X, Y, 1280, 1024);
	auto& top = RootNode->m_children;
	for (int i = 0; i < top.end; i++) {
		NiNode* node = (NiNode*)top.data[i];
		auto& kids = node->m_children;
		kids.data[0] = NULL;
		kids.data[1] = NULL;
		kids.end = 0;
		kids.numObjs = 0;
	}
	return result;

}

void DetectorWindowSetNodeName(char* Buffer, int Size, char* Format, char* ClassName, char* Name, float LPosX, float LPosY, float LPosZ) {

	if (Buffer && Size > 0) strncpy_s(Buffer, (size_t)Size, Name ? Name : "", _TRUNCATE);	// (2026-11-17: was strcpy, ignoring Size)

}

static void DetectorWindowCreateTreeView(HWND TreeView) {
	HFONT font = CreateFontA(14, 0, 0, 0, FW_DONTCARE, NULL, NULL, NULL, ANSI_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
		DEFAULT_PITCH | FF_DONTCARE, "Consolas");
	const LPARAM background = 0x001E1E1E, foreground = 0x00DCDCDC;
	SendMessageA(TreeView, WM_SETFONT, (WPARAM)font, TRUE);
	SendMessageA(TreeView, TVM_SETBKCOLOR, NULL, background);
	SendMessageA(TreeView, TVM_SETTEXTCOLOR, NULL, foreground);
}

__declspec(naked) void DetectorWindowCreateTreeViewHook() {

	__asm {
		pushad
		push	eax
		call	DetectorWindowCreateTreeView
		pop		eax
		popad
		mov     ecx, [ebp - 0x48]
		mov		[ecx + 0x0C], eax
		mov     esp, ebp
		pop     ebp
		jmp		Jumpers::DetectorWindow::CreateTreeViewReturn
	}

}

void DetectorWindowDumpAttributes(HWND TreeView, UInt32 Msg, WPARAM wParam, LPTVINSERTSTRUCTA lParam) {

	TVITEMEXA info = { NULL };
	char text[260] = { '\0' };
	info.pszText = text;
	info.mask = TVIF_TEXT;
	info.hItem = (HTREEITEM)SendMessageA(TreeView, TVM_GETNEXTITEM, TVGN_PARENT, (LPARAM)lParam->hParent);
	info.cchTextMax = 260;
	SendMessageA(TreeView, TVM_GETITEMA, 0, (LPARAM)&info);
	if (!memcmp(info.pszText, "Pass", 4))
		SendMessageA(TreeView, TVM_DELETEITEM, 0, (LPARAM)lParam->hParent);
	else if (strlen(info.pszText))
		SendMessageA(TreeView, Msg, wParam, (LPARAM)lParam);
}

__declspec(naked) void DetectorWindowDumpAttributesHook() {

	__asm {
		call	DetectorWindowDumpAttributes
		add		esp, 16
		jmp		Jumpers::DetectorWindow::DumpAttributesReturn
	}

}

__declspec(naked) void DetectorWindowConsoleCommandHook() {

	__asm {
		call	DWNode::Create
		jmp		Jumpers::DetectorWindow::ConsoleCommandReturn
	}

}

// Enables culling of muzzle flashes so they don't stay after firing
CallDetour kMuzzleFlashDetour;
void __fastcall MuzzleLightCullingFix(MuzzleFlash* This) {
	if (auto* light = This->light) {
		if (This->bEnabled) light->m_flags &= ~1;
		else light->m_flags |= 1;
	}
	ThisCall(kMuzzleFlashDetour.GetOverwrittenAddr(), This);	// the game's 0x9BB8A0, or another plugin's hook on that call
}

BSFogProperty* __cdecl ShadowSceneNode__GetFogPropertyEx(UInt32 aeType) {
	// The master switch counts too: with RenderEffects off NVR's fog is not drawn, so the game's must stay (2026-10-16 vanilla
	// check: "NVR all off" showed no distance fog at all).
	if (TheSettingManager && TheShaderManager && TheShaderManager->Effects.VolumetricFog &&
		TheSettingManager->SettingsMain.Main.RenderEffects && TheShaderManager->Effects.VolumetricFog->Enabled && !TheShaderManager->GameState.isUnderwater) {
		aeType = 1;  // Use UI scene node and thus render no fog.
	}

	auto* sceneNode = BSShaderManager::GetShadowSceneNode(static_cast<BSShaderManager::SceneGraphType>(aeType));
	return sceneNode->fogProperty;
}

NiPoint2* __fastcall WaterFogRemover(NiPoint2* point, void*, float x, float y)
{
	point->x = point->y = 0.f;
	return point;
}

// Compatibility patch for DXVK 16bits buffer upgrade.
using FormatUpgradeSwitch = bool(__cdecl*)();

BSRenderedTexture* (__cdecl* CreateBSRenderedTexture)(BSString*, const UInt32, const UInt32, NiTexture::FormatPrefs*, UInt32, bool, NiDepthStencilBuffer*, UInt32, UInt32) = (BSRenderedTexture * (__cdecl*)(BSString*, const UInt32, const UInt32, NiTexture::FormatPrefs*, UInt32, bool, NiDepthStencilBuffer*, UInt32, UInt32))Hooks::CreateRenderedTexture;
CallDetour kSaveTextureDetour;	// 2026-11-25 hook cleanup: the call at 0x879061 and what it called before (BSRenderedTexture::Create or a plugin's hook)
BSRenderedTexture* __cdecl CreateSaveTextureHook(BSString* apName, const UInt32 uiWidth, const UInt32 uiHeight, NiTexture::FormatPrefs* kPrefs,
	UInt32 eMSAAPref, bool bUseDepthStencil, NiDepthStencilBuffer* pkDSBuffer, UInt32 a7, UInt32 uiBackgroundColor) {
		HMODULE d3d9 = DxvkLoader::Runtime();
	FormatUpgradeSwitch disable = reinterpret_cast<FormatUpgradeSwitch>(GetProcAddress(d3d9, "DXVK_D3D9_HDR_DisableRenderTargetUpgrade"));
	FormatUpgradeSwitch enable = reinterpret_cast<FormatUpgradeSwitch>(GetProcAddress(d3d9, "DXVK_D3D9_HDR_EnableRenderTargetUpgrade"));

	if (disable)
		disable();	// the texture is made without the format upgrade
	const CreateBSRenderedTextureFn create = kSaveTextureDetour.GetOverwrittenAddr() ? (CreateBSRenderedTextureFn)kSaveTextureDetour.GetOverwrittenAddr() : CreateBSRenderedTexture;
	BSRenderedTexture* texture = create(apName, uiWidth, uiHeight, kPrefs, eMSAAPref, bUseDepthStencil, pkDSBuffer, a7, uiBackgroundColor);
	if (enable)
		enable();	// the format upgrade is back on

	return texture;
}

// NiDX9Renderer::Do_EndFrame (0xE69660), through the vtable slot's previous entry (another plugin's hook stays in the chain)
VirtFuncDetour kEndFrameDetour;
bool __fastcall NiDX9Renderer__Do_EndFrame(NiDX9Renderer* apThis, void*) {
	const bool result = ThisStdCall<bool>(kEndFrameDetour.GetOverwrittenAddr(), apThis);

	// Reload effects if queued.
	ShaderManager* shaders = TheShaderManager;
	if (shaders && shaders->ShaderReloadQueued) {	// UNOFFICIAL 2026-10-25 'reloadshaders' (SettingShots.h)
		shaders->ShaderReloadQueued = false;
		shaders->ReloadShaders();
	}
	if (shaders && shaders->EffectReloadQueued) {
		shaders->ReloadEffects();
		shaders->EffectReloadQueued = false;
	}
	if (shaders && shaders->LazyEffectLoadQueued) {
		shaders->LazyEffectLoadQueued = false;
		shaders->ProcessLazyEffectLoads();
	}

	return result;
}


// Code to increase all lights strength
//__forceinline NiVector4* GetConstant(int index) {
//	return &((NiVector4*)0x11FA0C0)[index];
//}
//
//__forceinline NiColorAlpha* GetLightConstant(int index) {
//	return reinterpret_cast<NiColorAlpha*>(GetConstant(index));
//}
//
//__forceinline void ScaleColor(NiColorAlpha* Color, float scale) {
//	Color->r *= scale;
//	Color->g *= scale;
//	Color->b *= scale;
//}
//
//void __fastcall ShadowLightShader__UpdateLights(void* apThis, void*, void* apShaderProp, void* apRenderPass, D3DXMATRIX aMatrix, void* apTransform, UInt32 aeRenderPassType, void* apSkinInstance) {
//	ThisCall(0xB78A90, apThis, apShaderProp, apRenderPass, aMatrix, apTransform, aeRenderPassType, apSkinInstance);
	//Logger::Log("scaling light by %f", TheShaderManager->ShaderConst.HDR.PointLightMult);
	//NiColorAlpha* pColor;

	// ambient light is constant 0
	//ScaleColor(GetLightConstant(0), TheShaderManager->ShaderConst.HDR.PointLightMult);

	// pointlight registers go from 0 to 10
	//for (UInt32 i = 0; i < 12; i++) {
	//	ScaleColor(GetLightConstant(i), TheShaderManager->ShaderConst.HDR.PointLightMult);
	//}

	// emittance color is index 27
	//ScaleColor(GetLightConstant(27), TheShaderManager->ShaderConst.HDR.PointLightMult);
//}

