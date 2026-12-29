#pragma once

// UNOFFICIAL 2026-11-02 the post-process chain as two ordered tables of steps (EffectChain.cpp: the order of the whole frame,
// in one place). ShaderManager::RenderEffectsPreTonemapping and ShaderManager::RenderEffects keep their early returns, fill a
// ChainContext and run their stage's table. Each step is a ShaderManager member (ShaderManager::PreStep_* / PostStep_*) holding
// one block of what those two functions did, unchanged; adding or moving an effect is a line in a table.
//
// ChainContext holds what the steps share: what were the two functions' locals (the device and surfaces, the flags one step
// computes and later ones read) and their scope guards, which run when the context goes out of scope at the end of the call,
// in the order the locals' destructors ran (members are destroyed in reverse order: bounceGuard, aoGuard, then chainGuard).

class ShaderManager;
class EffectRecord;
class GpuTimer;
class VolumetricFogEffect;

struct ChainContext {
	struct ChainGuard { bool armed = false; ~ChainGuard(); };
	struct EnabledGuard { EffectRecord* effect = nullptr; bool was = false; ~EnabledGuard(); };
	ChainGuard				chainGuard;

	ShaderManager*			Manager = nullptr;			// the manager running the chain (this in the two functions)
	bool					stop = false;				// a step sets it to end the whole chain (as a return from the old function did); none does today

	// both stages: the locals every block used
	IDirect3DDevice9*		Device = nullptr;			// TheRenderManager->device
	IDirect3DSurface9*		RenderTarget = nullptr;		// the functions' argument
	IDirect3DSurface9*		SourceSurface = nullptr;	// TheTextureManager->SourceSurface at the start of the call
	IDirect3DSurface9*		RenderedSurface = nullptr;	// TheTextureManager->RenderedSurface at the start of the call (ChainBegin's legacy copy)

	// pre-tonemap: flags one step computes and later steps read
	bool					forwardInterior = false;
	bool					keepDarkening = false;
	bool					ambientLight = false;
	VolumetricFogEffect*	Fog = nullptr;
	bool					shadowApplies = false;
	bool					foldCheckFrame = false;
	bool					interiorApplies = false;
	bool					composite = false;
	bool					shadowIntoAmbientLight = false;
	bool					specularRenders = false;
	bool					lightGrid = false;

	// post-tonemap
	bool					menuSafe = false;			// UNOFFICIAL 2026-12-27: paused menu / MenuSceneGuard — run only color/UI-safe post passes (plus PipBoyBlur DoF when Pip-Boy is open)
	bool					colorLUT = false;			// FusedPassPlan -> FinalEffect, ColoringLUT
	bool					cinemaDither = false;		// FusedPassPlan -> FinalEffect, Cinema, SkyDither
	GpuTimer*				imageAdjustTimer = nullptr;	// "Image adjust + debug": one timer, two steps (ImageAdjust, Debug)
};

namespace EffectChain {
	enum Stage { PreTonemap, PostTonemap };
	typedef void (ShaderManager::*StepFunction)(ChainContext& ctx);
	struct Step {
		const char*		name;
		Stage			stage;
		StepFunction	function;
	};
	// Runs the stage's table in order (stops early only if a step sets ctx.stop).
	void Run(ShaderManager* manager, Stage stage, ChainContext& ctx);
	// Optional callback invoked for each step executed (DeepProbe per-step VS CPU breakdown).
	inline void (*OnStepCpu)(const char* name, double ms) = nullptr;
}
