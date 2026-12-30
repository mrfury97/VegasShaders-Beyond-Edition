#pragma once
// UNOFFICIAL 2026-11-04 deferred flashlight ([Shaders.Flashlight.Deferred]; user: "what I really want is an actual working real spotlight for
// the flashlight"). The Flashlight effect's spot light (FlashlightEffect: its position on the weapon or the camera, cone, reach, colour,
// shadow map) lights the world's surfaces in ONE full-screen pass (Shaders/FlashlightDeferred.hlsl) after the main list's G-buffer is
// resolved and before LinearScene encodes the frame (Render.cpp DeferredSpan, after DeferredLamps::Apply): each pixel's own base colour,
// roughness, metal and normal through the object shaders' lamp maths, the cone, the light's shadow map and its cookie, added in linear
// light. Needs the G-buffer ([Main.Main.Quality] CapturedNormals, MaterialBuffer, AlbedoBuffer). 2026-11-04: the flashlight's only light
// on the world's surfaces (the old screen-space one is gone, effects/Flashlight/Flashlight.h); without the G-buffer, or if the pass did not
// load, nothing but the grass's beam and the game lamp (core/FlashlightLamp.h) light with it.
#include "PbrDfgLut.h"
#include "CapturedNormals.h"
#include "LinearScene.h"
#include "ShaderRecord.h"
#include "LightFreeRecords.h"
#include "DeferredDepth.h"
#include "DxvkCompute.h"
namespace FlashlightDeferred {
	inline ID3D9NvrExtPipeline* ComputePipeline = nullptr;
	inline ID3D9NvrExtBuffer*   ComputeUbo = nullptr;
	inline IDirect3DTexture9*   ComputeRt0DummyTex = nullptr;
	inline IDirect3DSurface9*   ComputeRt0DummySurf = nullptr;
	inline bool ComputeTried = false, ComputeFailed = false;
	inline unsigned DrewFrame = ~0u;	// TheFrameRateManager->FrameNumber of the last frame the pass drew
	inline unsigned long long StatPasses = 0, StatSkipped = 0;

	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): Compute\FlashlightDeferred.spv's existence (a file-system call, GetFileAttributesA)
	// asked once per game-loop frame (FrameNumber, advanced at RenderHook's UpdatePerformance) instead of at each of the 6-12 calls a frame:
	// the same answer unless another program adds or deletes that file between two of them; every other term of ComputeCanRun stays live.
	// Off, no frame manager or another thread: asked at every call, as before. Per frame only (a per-second memo would not be exact).
	inline unsigned SpirvFrame = 0;
	inline bool SpirvValid = false, SpirvHas = false;
	inline bool SpirvPresent() {
		if (!LeanHooks::On || !TheFrameRateManager || !LeanHooks::OnFrameThread()) return DxvkCompute::HasSpirv("FlashlightDeferred");
		const unsigned frame = (unsigned)TheFrameRateManager->FrameNumber;
		if (!SpirvValid || frame != SpirvFrame) {
			SpirvHas = DxvkCompute::HasSpirv("FlashlightDeferred");	// (the answer before the frame it belongs to)
			SpirvFrame = frame;
			SpirvValid = true;
		}
		else if (LeanHooks::Sample(LeanHooks::CheckSpirv)) LeanHooks::Count(LeanHooks::CheckSpirv, SpirvHas == DxvkCompute::HasSpirv("FlashlightDeferred"));
		return SpirvHas;
	}
	inline unsigned CanRunFrame = 0;
	inline bool CanRunValid = false, CanRunCached = false;
	inline void ReleaseResources() {
		if (ComputeRt0DummySurf) { ComputeRt0DummySurf->Release(); ComputeRt0DummySurf = nullptr; }
		if (ComputeRt0DummyTex) { ComputeRt0DummyTex->Release(); ComputeRt0DummyTex = nullptr; }
		DxvkCompute::Drop(ComputePipeline);
		DxvkCompute::Drop(ComputeUbo);
		ComputeTried = false;
		ComputeFailed = false;
	}

	inline bool ComputeCanRun() {
		if (ComputeFailed) return false;
		if (LeanHooks::On && TheFrameRateManager && LeanHooks::OnFrameThread()) {
			const unsigned frame = (unsigned)TheFrameRateManager->FrameNumber;
			if (CanRunValid && frame == CanRunFrame) return CanRunCached;
			CanRunCached = DxvkCompute::PassesOnRect() && !DxvkCompute::KeptOnD3D9("FlashlightDeferred") && SpirvPresent();
			CanRunFrame = frame;
			CanRunValid = true;
			return CanRunCached;
		}
		return DxvkCompute::PassesOnRect() && !DxvkCompute::KeptOnD3D9("FlashlightDeferred") &&
			SpirvPresent();	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): was DxvkCompute::HasSpirv("FlashlightDeferred"), which SpirvPresent calls while off
	}
	// Set up to draw: the effect and its deferred mode on, the G-buffer compiled in, and the compute pass ready.
	inline bool Usable() {
		const FlashlightEffect* f = TheShaderManager->Effects.Flashlight;
		return f && f->Enabled && CapturedNormals::AlbedoCompiledIn() && ComputeCanRun();
	}
	// The G-buffer capture's reader (Render.cpp CapturedNormals::BeginFrame): while the light is on.
	// Phase 3: check cheap flashlight active flags before ComputeCanRun()/SpirvPresent().
	inline bool Wanted() {
		const FlashlightEffect* f = TheShaderManager->Effects.Flashlight;
		return f && f->Enabled && f->spotLightActive && CapturedNormals::AlbedoCompiledIn() && ComputeCanRun();
	}
	inline bool DrewThisFrame() { return DrewFrame == (unsigned)TheFrameRateManager->FrameNumber; }

	// Legacy D3D9 FlashlightDeferred.hlsl fallback retired; TryApplyCompute is the sole deferred flashlight renderer.
	inline bool EnsurePass() { return false; }

	// The flashlight's shadow map when it was drawn this frame for its shadows (ShadowManager, FlashlightEffect::WantsShadowMap); nullptr
	// otherwise. The light pass and the grass (2026-11-04) read it with SpotLightWorldToLightMatrix[0].
	inline IDirect3DTexture9* ShadowMap() {
		const FlashlightEffect* f = TheShaderManager->Effects.Flashlight;
		ShadowsExteriorEffect* shadows = TheShaderManager->Effects.ShadowsExteriors;
		IDirect3DTexture9* map = shadows ? shadows->Textures.ShadowSpotlightTexture[0] : nullptr;
		// (UNOFFICIAL 2026-11-11 BUG FIX: + drawn THIS frame, as the comment above always said. The map stayed "there" in frames
		// ShadowManager did not draw it, and the pass and the grass read the last drawn one through the last matrix.)
		return f && f->SpotLight && f->Deferred.Shadows && f->SpotLight->CastShadows && map && f->ShadowMapFrame == (unsigned)TheFrameRateManager->FrameNumber ? map : nullptr;
	}

	inline IDirect3DBaseTexture9* CookieSlot = nullptr;	// UNOFFICIAL 2026-11-12 the same texture by name, TESR_FlashBeamCookie (the hair shaders' beam, Includes/FlashBeam.hlsl; FlashlightEffect::RegisterTextures)
	inline IDirect3DBaseTexture9* CookieTexture() {
		static bool tried = false;
		static IDirect3DBaseTexture9* texture = nullptr;	// (TextureManager's cache owns it; never freed while the game runs)
		if (!tried) {
			tried = true;
			texture = TheTextureManager->GetFileTexture("Data\\Textures\\Effects\\Flashlight.png",TextureRecord::TextureRecordType::PlanarBuffer);
			CookieSlot = texture;
			if (texture) Logger::Log("UNOFFICIAL FlashlightDeferred: the lens pattern (Data\\Textures\\Effects\\Flashlight.png) loaded for [Shaders.Flashlight.Deferred] Cookie");
			else Logger::Log("[WARNING] UNOFFICIAL FlashlightDeferred: the lens pattern Data\\Textures\\Effects\\Flashlight.png was not found: [Shaders.Flashlight.Deferred] Cookie does nothing (the beam stays clean) until the file is there and the game is restarted");
		}
		return texture;
	}

	// The PCF disc's radius in texels of a map Width wide: ShadowSoftness is in texels of a 512 map (2026-11-04), so the blur is as wide on
	// the beam whatever ShadowMapSize is.
	inline float SoftnessTexels(UINT Width) { return TheShaderManager->Effects.Flashlight->Deferred.ShadowSoftness * (float)Width / 512.0f; }

	// Canonical per-frame flashlight state: single source of truth for LightParams, BeamBegin, and TryApplyCompute.
	struct FrameState {
		// Pose
		D3DXVECTOR3 pos = D3DXVECTOR3(0.0f, 0.0f, 0.0f);
		D3DXVECTOR3 axis = D3DXVECTOR3(0.0f, 0.0f, 1.0f);
		float reach = 0.0f;
		float cosOuter = 0.0f;
		float cosInner = 0.0f;

		// Photometry
		D3DXVECTOR3 linearColor = D3DXVECTOR3(0.0f, 0.0f, 0.0f);
		float falloff = 0.0f;
		float nearFade = 0.0f;
		float hotspotLimit = 0.0f;
		bool softEdges = false;
		float cookieStrength = 0.0f;
		IDirect3DBaseTexture9* cookieTex = nullptr;

		// Shadow
		bool shadowed = false;
		IDirect3DTexture9* shadowMap = nullptr;
		UINT mapSize = 0;
		float shadowBias = 0.0f;
		float softnessTexels = 0.0f;
		float lightViewProj[4][4] = {};

		// Scene state
		bool sceneIsLinear = false;
		bool valid = false;
	};

	inline bool BuildFrameState(FrameState& out) {
		const FlashlightEffect* f = TheShaderManager ? TheShaderManager->Effects.Flashlight : nullptr;
		// Check cheapest gate first before Usable() / ComputeCanRun() / D3D9 queries.
		if (!f || !f->Enabled || !f->spotLightActive || !f->SpotLight) {
			out = FrameState{};
			return false;
		}
		// Do not cache FrameState across the whole frame: callers run before/inside/after LinearScene::BeginSpan
		// (sceneIsLinear flips mid-frame; caching sceneIsLinear=false caused double gamma-encode -> chalky white cone).
		out = FrameState{};
		if (!Usable()) return false;
		const NiSpotLight& light = *f->SpotLight;
		const float reach = light.Spec.r;
		if (!(reach > 1.0f)) return false;

		const D3DXVECTOR4& cam = TheRenderManager->CameraPosition;
		const NiPoint3& lp = light.m_worldTransform.pos;
		D3DXVECTOR3 axis(light.m_worldTransform.rot.data[0][0], light.m_worldTransform.rot.data[1][0], light.m_worldTransform.rot.data[2][0]);
		D3DXVec3Normalize(&axis, &axis);
		const float outer = D3DXToRadian((std::min)((std::max)(light.OuterSpotAngle, 1.0f), 89.0f));
		out.pos = D3DXVECTOR3(lp.x - cam.x, lp.y - cam.y, lp.z - cam.z);
		out.axis = axis;
		out.reach = reach;
		out.cosOuter = cosf(outer);
		out.cosInner = cosf(outer * 0.5f);

		const NiColor& c = f->Settings.Color;
		const float peak = (std::max)((std::max)(c.r, c.g), (std::max)(c.b, 1.0e-4f));
		float gammaLight = 1.0f;
		if (const PBRShaders* pbr = TheShaderManager->Shaders.PBR) if (pbr->Constants.Linear.x > 1.0f) gammaLight = pbr->Constants.Linear.x;
		const float intensity = (std::max)(f->Settings.Dimmer, 0.0f);	// ([Shaders.Flashlight.Main] Dimmer, 2026-11-04: was Deferred Intensity)
		out.linearColor = D3DXVECTOR3(
			powf(c.r / peak, gammaLight) * intensity,
			powf(c.g / peak, gammaLight) * intensity,
			powf(c.b / peak, gammaLight) * intensity);
		out.falloff = f->Deferred.Falloff;
		out.nearFade = f->Settings.NearFade;
		out.hotspotLimit = f->Settings.HotspotLimit;
		out.softEdges = f->Settings.softEdges;
		out.cookieTex = f->Deferred.Cookie > 0.0f ? CookieTexture() : nullptr;
		out.cookieStrength = out.cookieTex ? f->Deferred.Cookie : 0.0f;

		out.shadowMap = ShadowMap();
		out.shadowed = out.shadowMap != nullptr;
		if (out.shadowed) {
			static IDirect3DTexture9* sLastShadowMap = nullptr;
			static UINT sLastMapSize = 0;
			if (out.shadowMap != sLastShadowMap || sLastMapSize == 0) {
				D3DSURFACE_DESC mapDesc = {};
				out.shadowMap->GetLevelDesc(0, &mapDesc);
				sLastShadowMap = out.shadowMap;
				sLastMapSize = mapDesc.Width;
			}
			out.mapSize = sLastMapSize;
			out.shadowBias = f->Deferred.ShadowBias;
			out.softnessTexels = SoftnessTexels(out.mapSize);
		}
		memcpy(out.lightViewProj, &TheShaderManager->SpotLightWorldToLightMatrix[0], sizeof(out.lightViewProj));

		out.sceneIsLinear = LinearScene::Linear;
		out.valid = true;
		return true;
	}

	// The light as the pass and the grass take it (camera-relative to TheRenderManager->CameraPosition): [0] xyz the light, w its reach;
	// [1] xyz the beam's axis, w cos of the cone's outer edge; [2] rgb the colour (linear, its hue at Intensity), w cos of the full-strength
	// edge (half the angle). False while the light is off or cannot draw.
	inline bool LightParams(D3DXVECTOR4 out[3]) {
		FrameState fs;
		if (!BuildFrameState(fs)) return false;
		out[0] = D3DXVECTOR4(fs.pos.x, fs.pos.y, fs.pos.z, fs.reach);
		out[1] = D3DXVECTOR4(fs.axis.x, fs.axis.y, fs.axis.z, fs.cosOuter);
		out[2] = D3DXVECTOR4(fs.linearColor.x, fs.linearColor.y, fs.linearColor.z, fs.cosInner);
		return true;
	}

	// UNOFFICIAL 2026-11-12 HairAndEyes ([Shaders.Flashlight.Deferred] HairAndEyes, default on, live; BUG FIX, report: in the beam "hair
	// transparent / invisible on the forehead", the rest of the hair dark, "eyes discolored"). What the bench showed (Prospector Saloon, a
	// woman's head in the beam, this key off / on, the pass's debug views; log line "CapturedNormals: HairAndEyes: ..."):
	//  - HAIR. The game's own hair, brows and beards (SM3002 / SM3003.pso) are blended with no alpha test, so the game draws them in its
	//    sorted blended list: AFTER the main list, so after this pass, through none of the per-object hooks. The pass never touched them
	//    (the 2026-11-04 depth test had nothing to reject there). Their only flashlight light was the game lamp (core/FlashlightLamp.h),
	//    which those hooks never shaped for them: full strength, no cone, no shadow, on every head in the lamp's reach; and none at all
	//    with GameLight off, with the lamp not among the hair's three lamps, or under path tracing (GameLightUnderPT off): dark hair
	//    blended over a brightly lit scalp.
	//  - EYES. An eyeball writes its records (the eye variant, ObjectTemplate.hlsl NVR_EYE), and the pass lit them like any object's: the
	//    full lamp term with the highlight of a smooth surface, a flat veil in the light's colour over iris and pupil. Its own shader
	//    never does that (a wrapped diffuse; the game's own env pass gives the shine).
	// With the key on, the hair and eye shaders take the beam themselves (Includes/FlashBeam.hlsl; TESR_FlashBeam below, as the grass
	// takes TESR_GrassSpot): the pass's reach, Falloff, cone, NearFade, HotspotLimit and shadow map, on their own colour and normal.
	// The hair leaves the flashlight's game lamp out of its lamps while it does (in its shader: no hook sees those draws). The eye
	// marks its record "far away" in the distance, which the pass skips by its reach test; hair drawn in the main list (a hair mod's
	// alpha-tested hair) writes the same mark over the record under it (core/CapturedNormals.h BeamMarkers), so the pass does not
	// light the scalp through it.
	// The pass's depth margin (FL_Depth below: 1 % of the distance + 2 units) is NOT made smaller. The recorded distance is a half
	// float: 1 part in 1024 (0.5 unit at 1000, 0.03 at 50), so the number itself would allow a twentieth of it. But the margin also
	// covers what the number does not: the per-sample depth of a sloped surface under the game's MSAA against a record taken at the
	// pixel's centre (a few units a pixel at a grazing angle far out), and surfaces the game draws with a depth offset (decals). A
	// tighter test would also still light a scalp through hair lying closer than it; the mark has no such distance.
	// The beam is there from the main list's start (BeamBegin) to the end of that world pass (Render.cpp ShaderSplit: BeamShow), in a
	// frame the pass lights. Any other view (reflections, the first person, a scope's camera), the light or the key off, no records
	// (native Direct3D 9 with the game's MSAA), path tracing replacing the picture: [0].w = 0 and the shaders do what they did before.
	// [0] xyz the light (camera-relative), w its reach; [1] the beam's axis, w cos of the cone's outer edge; [2] rgb linear light x the
	// lamps' light scale, w cos of the full-strength edge; [3] the shadow map (x there, y texel size, z bias, w PCF radius);
	// [4] x Falloff, y NearFade, z HotspotLimit, w Cookie (0 without its file).
	inline D3DXVECTOR4 Beam[5] = {};	// TESR_FlashBeam (FlashlightEffect::RegisterConstants): what a shader bound NOW gets
	inline D3DXVECTOR4 BeamScene[5] = {};	// this world scene's beam, from its main list's start ([0].w 0: none)
	inline unsigned long long StatBeamSpans = 0;
	// UNOFFICIAL 2026-11-13 HairUnderPT ([Shaders.Flashlight.Deferred] HairUnderPT, default on, live; docs/next/FLASHLIGHT-AUDIT-2026-11-13.md).
	// Under path tracing the whole beam above was off ("the path tracer lights the picture"), but the game's blended hair, brows and
	// beards are not always the tracer's: where the traced scene has no hair at the pixel, and everywhere with PTBlendedLayer 1, the
	// GAME's hair is on screen, and it had no flashlight light at all (no beam; the game lamp steps aside under path tracing): dark hair
	// on a head the tracer's flashlight lights. With the key the beam is there under path tracing too, but only AFTER the main list
	// (BeamAfterSpan): for the sorted blended list, where that hair is drawn. Inside the main list nothing changes (no beam, no marks:
	// eyes and alpha-tested hair keep their records as the tracer reads them, and are lit by its lamp 0).
	inline bool BeamAfterSpan = false, BeamSpanOpen = false;
	// Render.cpp ShaderSplit: the shaders get the beam only inside the world's own pass (true), never in a pass nested in it or after it.
	inline void BeamShow(bool world) {
		if (world && BeamScene[0].w > 0.0f && !(BeamAfterSpan && BeamSpanOpen)) memcpy(Beam, BeamScene, sizeof(Beam));
		else Beam[0].w = 0.0f;
	}
	// A new world pass (or a new frame): no beam until its main list starts.
	inline void BeamNewScene() { BeamScene[0].w = 0.0f; Beam[0].w = 0.0f; CapturedNormals::BeamNow = false; CapturedNormals::BeamHeld = false; BeamAfterSpan = false; BeamSpanOpen = false; }
	// The main list's end: no more marks (the light pass draws next); the beam itself stays for the hair the game draws after it.
	inline void BeamSpanEnd() { CapturedNormals::BeamNow = false; BeamSpanOpen = false; if (BeamAfterSpan) BeamShow(true); }	// (2026-11-13 HairUnderPT: the beam from here on)
	inline void BeamBegin() {
		BeamNewScene();
		const FlashlightEffect* f = TheShaderManager->Effects.Flashlight;
		// what Apply needs to light this frame (its own tests, as far as they are known before the list is drawn)
		if (!f || !f->Deferred.HairAndEyes || !Usable() || !f->spotLightActive || !f->SpotLight) return;
		if (!CapturedNormals::InSpan || CapturedNormals::VmSpan || !CapturedNormals::AlbedoTexture || !CapturedNormals::MaterialTexture || !CapturedNormals::Texture) return;
		// the path tracer lights the picture with the flashlight as its own lamp: nothing of this in the main list then; with
		// HairUnderPT (2026-11-13) the beam alone after it, for the game's blended hair
		const bool traced = RtPathTrace::Replacing();
		if (traced && !f->Deferred.HairUnderPT) return;
		FrameState fs;
		if (!BuildFrameState(fs) || fs.reach > 12000.0f) return;
		float scale = 1.0f;	// the lamps' light scale, as the pass's lamp term takes it (Object.hlsl LIN_SCALE_LIGHT; as the grass's beam)
		if (const PBRShaders* pbr = TheShaderManager->Shaders.PBR) if (pbr->Constants.LinearScales.x > 0.0f) scale = pbr->Constants.LinearScales.x;
		BeamScene[0] = D3DXVECTOR4(fs.pos.x, fs.pos.y, fs.pos.z, fs.reach);
		BeamScene[1] = D3DXVECTOR4(fs.axis.x, fs.axis.y, fs.axis.z, fs.cosOuter);
		BeamScene[2] = D3DXVECTOR4(fs.linearColor.x * scale, fs.linearColor.y * scale, fs.linearColor.z * scale, fs.cosInner);
		BeamScene[3] = fs.shadowed
			? D3DXVECTOR4(1.0f, fs.mapSize ? 1.0f / (float)fs.mapSize : 0.0f, fs.shadowBias, fs.softnessTexels)
			: D3DXVECTOR4(0.0f, 0.0f, 0.0f, 0.0f);
		BeamScene[4] = D3DXVECTOR4(fs.falloff, fs.nearFade, fs.hotspotLimit, fs.cookieStrength);
		BeamAfterSpan = traced; BeamSpanOpen = true;
		BeamShow(true);	// (under path tracing: nothing yet, BeamSpanEnd shows it)
		CapturedNormals::BeamNow = !traced; CapturedNormals::BeamHeld = true;
		CapturedNormals::BeamFrames++;
		if (StatBeamSpans == 40) CapturedNormals::BeamLog();	// (once early: what the first frames with the beam drew)
		if (StatBeamSpans++ == 0) Logger::Log("UNOFFICIAL FlashlightDeferred: HairAndEyes on: hair and eyes take the flashlight's beam in their own shaders; where they are drawn before the light pass they mark their pixels, so the pass does not light them a second time (reach %.0f, shadow map %s)",
			BeamScene[0].w, BeamScene[3].x > 0.5f ? "read" : "not drawn");
		{	// (2026-11-13 HairUnderPT) once per change: which of the two ways the beam is in
			static int told = -1;
			if (told != (traced ? 1 : 0)) { told = traced ? 1 : 0; if (traced) Logger::Log("UNOFFICIAL FlashlightDeferred: HairUnderPT on: under path tracing the game's blended hair (drawn after the main list) takes the flashlight's beam in its own shader; eyes and everything in the main list are the path tracer's"); }
		}
	}

	// UNOFFICIAL 2026-11-24 fd-complete batch 2 (docs/next/FD-COMPLETE.md): the view model's run. DeferredFirstPerson::End draws the light
	// passes a second time for the view model (its own G-buffer span, the first-person camera, a linear light target, the stencil mark bound
	// with STENCILFUNC EQUAL); with this set, Apply draws the beam there too, so first person no longer has to go forward while the flashlight
	// is on. rows: the first-person camera's right / up / forward with tan(half fov x / y) in w (DeferredFirstPerson::Frame[0..2]); shift: the
	// first-person eye minus kLightingOffset minus the world camera (a world-camera-relative point - shift = the same point relative to the
	// first-person eye, where the view model's G-buffer distances start). No depth test (the mark selects the view model's pixels) and no shadow
	// map (the player's own body and weapon never cast in it; the map is the world camera's).
	struct ViewModelRun { bool on = false; bool nativeLayer = false; float rows[3][4] = {}; D3DXVECTOR3 shift = D3DXVECTOR3(0.0f, 0.0f, 0.0f); IDirect3DTexture9* depthTex = nullptr; };
	inline ViewModelRun Vm;
	inline unsigned long long StatViewModel = 0;

	// The pass: after CapturedNormals::EndSpan (G-buffer unbound and resolved), before LinearScene::EndSpan (Render.cpp DeferredSpan).
	struct ComputeConstants {
		int   viewport[4];
		float flDepth[4], flView[4], flRight[4], flUp[4], flFwd[4];
		float flPos[4], flDir[4], flColor[4], flGamma[4], flShadow[4], flLook[4];
		float flLightViewProj[4][4];
		float flModel[4];
		float pbrData[4], pbrExtraData[4], linearScales[4], linearLighting[4], lampFalloff[4], pbrMath[4];
		float pbrDfg[1024][4];	// PBR v2 table (PbrDfgLut.h; Compute/PbrCore.glsl)
	};
	static_assert(sizeof(ComputeConstants) == (23 + 1024) * 16, "FlashlightDeferred ComputeConstants layout mismatch");
	struct ComputePush { UInt32 linearSampler, pointSampler, flags, pad; };

	inline bool EnsureComputeResources(IDirect3DDevice9* d) {
		if (ComputeFailed || !DxvkCompute::PassesOnRect() || !DxvkCompute::Available() ||
			DxvkCompute::KeptOnD3D9("FlashlightDeferred")) return false;
		if (!ComputePipeline || !ComputeUbo) {
			if (ComputeTried) return false;
			ComputeTried = true;
			static const NVR_EXT_BINDING_DESC kBindings[] = {
				{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE,  0, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_albedo
				{ 1, 1, NVR_EXT_BIND_SAMPLED_IMAGE,  1, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_material
				{ 1, 2, NVR_EXT_BIND_SAMPLED_IMAGE,  2, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_normals (or t_vmDepth in beam-only pass)
				{ 1, 3, NVR_EXT_BIND_SAMPLED_IMAGE,  3, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_depth
				{ 1, 4, NVR_EXT_BIND_SAMPLED_IMAGE,  4, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_shadowMap
				{ 1, 5, NVR_EXT_BIND_SAMPLED_IMAGE,  5, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_cookie
				{ 1, 6, NVR_EXT_BIND_STORAGE_IMAGE,  6, NVR_EXT_VIEW_2D, TRUE,  0 }, // i_scene
				{ 1, 7, NVR_EXT_BIND_SAMPLED_IMAGE,  7, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_matPayload
				{ 2, 0, NVR_EXT_BIND_UNIFORM_BUFFER, 0, NVR_EXT_VIEW_2D, FALSE, 0 }, // Constants
				{ 0, 0, NVR_EXT_BIND_SAMPLER,        0, NVR_EXT_VIEW_2D, FALSE, 0 }, // linearSampler
				{ 0, 0, NVR_EXT_BIND_SAMPLER,        1, NVR_EXT_VIEW_2D, FALSE, 4 }, // pointSampler
			};
			ComputePipeline = DxvkCompute::CreatePipeline("FlashlightDeferred", kBindings, _countof(kBindings), sizeof(ComputePush), true);
			if (ComputePipeline) ComputeUbo = DxvkCompute::CreateBuffer(sizeof(ComputeConstants), NVR_EXT_BUFFER_UNIFORM | NVR_EXT_BUFFER_TRANSFER_DST, "FlashlightDeferred UBO");
			if (!ComputePipeline || !ComputeUbo) {
				DxvkCompute::Drop(ComputePipeline);
				DxvkCompute::Drop(ComputeUbo);
				ComputeFailed = true;
				Logger::Log("[WARNING] UNOFFICIAL FlashlightDeferred: Compute\\FlashlightDeferred.spv could not be set up");
				return false;
			}
			if (FAILED(DxvkCompute::Extension()->UpdateBuffer(ComputeUbo, (UINT)offsetof(ComputeConstants, pbrDfg), (UINT)sizeof(kPbrDfgLut), kPbrDfgLut))) {
				DxvkCompute::Drop(ComputePipeline);
				DxvkCompute::Drop(ComputeUbo);
				ComputeFailed = true;
				return false;
			}
			Logger::Log("UNOFFICIAL FlashlightDeferred: Vulkan compute path ready (Compute\\FlashlightDeferred.spv)");
		}
		if (!ComputeRt0DummySurf) {
			if (FAILED(d->CreateTexture(1, 1, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &ComputeRt0DummyTex, NULL)) || !ComputeRt0DummyTex ||
				FAILED(ComputeRt0DummyTex->GetSurfaceLevel(0, &ComputeRt0DummySurf)) || !ComputeRt0DummySurf) {
				if (ComputeRt0DummySurf) { ComputeRt0DummySurf->Release(); ComputeRt0DummySurf = nullptr; }
				if (ComputeRt0DummyTex) { ComputeRt0DummyTex->Release(); ComputeRt0DummyTex = nullptr; }
				ComputeFailed = true;
				return false;
			}
		}
		return true;
	}

	// Pre-warm the Vulkan compute pipeline, DFG LUT UBO, and lens cookie texture at startup
	// so the very first flashlight toggle after boot never micro-freezes on SPIR-V pipeline creation or PNG decode.
	inline void Prewarm(IDirect3DDevice9* d) {
		if (!d || !TheShaderManager) return;
		const FlashlightEffect* f = TheShaderManager->Effects.Flashlight;
		if (!f || !f->Enabled) return;
		EnsureComputeResources(d);
		if (f->Deferred.Cookie > 0.0f) CookieTexture();
	}

	inline bool TryApplyCompute(IDirect3DDevice9* d, IDirect3DSurface9* target, const D3DSURFACE_DESC& t, const FrameState& fs) {
		if (t.Format != D3DFMT_A16B16G16R16F || t.MultiSampleType != D3DMULTISAMPLE_NONE || !EnsureComputeResources(d)) return false;
		const bool depthIsLinear = !Vm.on && DeferredDepth::LinearReady();
		IDirect3DTexture9* depthTex = Vm.on ? Vm.depthTex :
			(depthIsLinear ? DeferredDepth::LinearTexture : (DeferredDepth::Ready() ? DeferredDepth::Texture : nullptr));
		if (!depthTex) return false;

		D3DVIEWPORT9 savedVp = {}; d->GetViewport(&savedVp);
		D3DVIEWPORT9 vp = {};
		RenderRect::ResolveSceneViewport(d, Vm.on, Vm.nativeLayer, vp);
		if (vp.Width == 0 || vp.Height == 0) return false;

		const FlashlightEffect* f = TheShaderManager->Effects.Flashlight;
		const bool shadowed = !Vm.on && fs.shadowed;
		IDirect3DBaseTexture9* cookieTexture = Vm.on ? nullptr : fs.cookieTex;
		const float cookieStrength = cookieTexture ? fs.cookieStrength : 0.0f;
		const bool sceneIsLinear = Vm.on || LinearScene::Linear;

		const float gamma = LinearScene::Gamma > 1.0f ? LinearScene::Gamma : 2.2f;
		const D3DXMATRIX& iv = TheRenderManager->InvViewMatrix;
		const float tanX = fabsf(TheRenderManager->InvProjMatrix._11), tanY = fabsf(TheRenderManager->InvProjMatrix._22);
		const D3DXMATRIX& proj = NiDX9Renderer::GetSingleton()->projMatrix;
		const bool jitterExact = TheSettingManager->GetSettingI("Shaders.Flashlight.Deferred", "JitterExact") != 0;
		const float jx = jitterExact ? proj._31 * tanX : 0.0f, jy = jitterExact ? proj._32 * tanY : 0.0f;
		float dispSlack[3] = {};
		DxvkCompute::DisplaceRtSlack(dispSlack);
		const float depthPull = 2.0f + (dispSlack[0] > 0.0f ? dispSlack[0] : 0.0f);

		ComputeConstants cb = {};
		cb.viewport[0] = (int)vp.X; cb.viewport[1] = (int)vp.Y; cb.viewport[2] = (int)vp.Width; cb.viewport[3] = (int)vp.Height;
		cb.flDepth[0] = proj._33; cb.flDepth[1] = proj._43; cb.flDepth[2] = 0.01f; cb.flDepth[3] = depthPull;
		cb.flView[0] = 1.0f / (float)vp.Width; cb.flView[1] = 1.0f / (float)vp.Height; cb.flView[2] = (float)vp.X; cb.flView[3] = (float)vp.Y;
		if (Vm.on) {
			memcpy(cb.flRight, Vm.rows[0], 16);
			memcpy(cb.flUp, Vm.rows[1], 16);
			memcpy(cb.flFwd, Vm.rows[2], 16);
			cb.flFwd[3] = sceneIsLinear ? 1.0f : 0.0f;
			const bool muzzleAttached = f && f->Settings.attachToWeapon && f->Settings.attachToMuzzle;
			const bool fromEye = !muzzleAttached && (TheSettingManager->GetSettingI("Shaders.Flashlight.Deferred", "ViewModelFromEye") != 0);
			D3DXVECTOR3 vmPosRel = fs.pos;
			if (muzzleAttached && f->hasVmLightPos) {
				const D3DXVECTOR4& cam = TheRenderManager->CameraPosition;
				vmPosRel = D3DXVECTOR3(f->vmLightPos.x - cam.x, f->vmLightPos.y - cam.y, f->vmLightPos.z - cam.z);
			}
			cb.flPos[0] = fromEye ? -16.0f * Vm.rows[2][0] : vmPosRel.x - Vm.shift.x;
			cb.flPos[1] = fromEye ? -16.0f * Vm.rows[2][1] : vmPosRel.y - Vm.shift.y;
			cb.flPos[2] = fromEye ? -16.0f * Vm.rows[2][2] : vmPosRel.z - Vm.shift.z;
			cb.flPos[3] = fs.reach;
			cb.flDir[0] = fs.axis.x; cb.flDir[1] = fs.axis.y; cb.flDir[2] = fs.axis.z; cb.flDir[3] = fs.cosOuter;
			cb.flColor[0] = fs.linearColor.x; cb.flColor[1] = fs.linearColor.y; cb.flColor[2] = fs.linearColor.z; cb.flColor[3] = fs.cosInner;
		} else {
			cb.flRight[0] = iv._11; cb.flRight[1] = iv._12; cb.flRight[2] = iv._13; cb.flRight[3] = tanX;
			cb.flUp[0] = iv._21; cb.flUp[1] = iv._22; cb.flUp[2] = iv._23; cb.flUp[3] = tanY;
			cb.flFwd[0] = iv._31 - iv._11 * jx - iv._21 * jy; cb.flFwd[1] = iv._32 - iv._12 * jx - iv._22 * jy; cb.flFwd[2] = iv._33 - iv._13 * jx - iv._23 * jy; cb.flFwd[3] = sceneIsLinear ? 1.0f : 0.0f;
			cb.flPos[0] = fs.pos.x; cb.flPos[1] = fs.pos.y; cb.flPos[2] = fs.pos.z; cb.flPos[3] = fs.reach;
			cb.flDir[0] = fs.axis.x; cb.flDir[1] = fs.axis.y; cb.flDir[2] = fs.axis.z; cb.flDir[3] = fs.cosOuter;
			cb.flColor[0] = fs.linearColor.x; cb.flColor[1] = fs.linearColor.y; cb.flColor[2] = fs.linearColor.z; cb.flColor[3] = fs.cosInner;
		}
		cb.flGamma[0] = fs.hotspotLimit; cb.flGamma[1] = fs.softEdges ? 1.0f : 0.0f; cb.flGamma[2] = gamma; cb.flGamma[3] = 1.0f / gamma;
		cb.flShadow[0] = shadowed ? 1.0f : 0.0f; cb.flShadow[1] = (shadowed && fs.mapSize) ? 1.0f / (float)fs.mapSize : 0.0f; cb.flShadow[2] = fs.shadowBias; cb.flShadow[3] = shadowed ? fs.softnessTexels : 0.0f;
		cb.flLook[0] = cookieStrength;
		cb.flLook[1] = Vm.on ? 0.0f : (float)f->Deferred.DebugView;
		cb.flLook[2] = fs.falloff;
		cb.flLook[3] = Vm.on ? 0.0f : fs.nearFade;
		memcpy(cb.flLightViewProj, fs.lightViewProj, sizeof(cb.flLightViewProj));
		cb.flModel[0] = TheSettingManager->GetSettingI("Shaders.Flashlight.Deferred", "SpecularBit") != 0 ? 1.0f : 0.0f;
		if (TheShaderManager && TheShaderManager->Shaders.PBR) {
			cb.flModel[1] = TheShaderManager->Shaders.PBR->MetalSettings.Clearcoat;
			cb.flModel[2] = TheShaderManager->Shaders.PBR->MetalSettings.Pearlescence;
		}
		cb.flModel[3] = 0.0f;	// Volumetric air beam now renders post-blended via ApplyBeam in EffectChain
		auto copyBytes = [](void* dst, const char* name, size_t bytes) {
			auto found = TheShaderManager->FindConstant(name);
			if (found != TheShaderManager->ConstantsTable.end() && found->second) memcpy(dst, found->second, bytes);
		};
		copyBytes(cb.pbrData, "TESR_PBRData", 16);
		copyBytes(cb.pbrExtraData, "TESR_PBRExtraData", 16);
		copyBytes(cb.linearScales, "TESR_LinearScales", 16);
		copyBytes(cb.linearLighting, "TESR_LinearLighting", 16);
		copyBytes(cb.lampFalloff, "TESR_LampFalloff", 16);
		copyBytes(cb.pbrMath, "TESR_PBRMath", 16);

		UINT flags = 0;
		if (CapturedNormals::V2CompiledIn()) flags |= 1u << 0u;
		flags |= 1u << 1u;	// Shaders.PBR.Linear.Enabled locked on for DeferredRenderer = 2
		if (depthIsLinear) flags |= 1u << 2u;
		if ((1.0 - NiDX9Renderer::GetSingleton()->m_fZClear) != 0.0) flags |= 1u << 3u;
		if (TheSettingManager->GetSettingI("Shaders.PBR.LampFalloff", "Exterior") != 0 ||
			TheSettingManager->GetSettingI("Shaders.PBR.LampFalloff", "Interior") != 0) flags |= 1u << 4u;
		if (TheSettingManager->GetSettingI("Shaders.PBR.LampFalloff", "MatchEverywhere") != 0) flags |= 1u << 5u;
		const int smith = TheSettingManager->GetSettingI("Shaders.PBR.Main", "SmithCorrelated");
		if (smith == 1) flags |= 1u << 6u;
		else if (smith == 2) flags |= 1u << 7u;
		else flags |= 1u << 8u;
		if (Vm.on) flags |= 1u << 9u;
		if (sceneIsLinear) flags |= 1u << 10u;
		// UNOFFICIAL 2026-12-01 PBR v2 / 2026-12-24 PBR v3 ([Shaders.PBR.Main] PbrV2 / PbrV3, live): kFlagPbrV2 and the table PbrCore.glsl reads.
		if (TheSettingManager->GetSettingI("Shaders.PBR.Main", "PbrV3") != 0 ||
			TheSettingManager->GetSettingI("Shaders.PBR.Main", "PbrV2") != 0) flags |= 1u << 11u;
		const bool matPayloadLive = CapturedNormals::PayloadDrawn && CapturedNormals::MaterialPayloadTexture != nullptr;
		if (matPayloadLive) flags |= 1u << 14u;
		ID3D9NvrExt* ext = DxvkCompute::Extension();
		if (FAILED(ext->UpdateBuffer(ComputeUbo, 0, (UINT)offsetof(ComputeConstants, pbrDfg), &cb))) return false;

		IDirect3DBaseTexture9* shadowOrDummy = shadowed ? static_cast<IDirect3DBaseTexture9*>(fs.shadowMap) : depthTex;
		IDirect3DBaseTexture9* cookieOrDummy = cookieTexture ? cookieTexture : depthTex;
		NVR_EXT_RESOURCE_BINDING bindings[] = {
			{ 0, NVR_EXT_BIND_SAMPLED_IMAGE,  CapturedNormals::AlbedoTexture,   0, 0, 0, FALSE },
			{ 1, NVR_EXT_BIND_SAMPLED_IMAGE,  CapturedNormals::MaterialTexture, 0, 0, 0, FALSE },
			{ 2, NVR_EXT_BIND_SAMPLED_IMAGE,  CapturedNormals::Texture,         0, 0, 0, FALSE },
			{ 3, NVR_EXT_BIND_SAMPLED_IMAGE,  depthTex,                         0, 0, 0, FALSE },
			{ 4, NVR_EXT_BIND_SAMPLED_IMAGE,  shadowOrDummy,                    0, 0, 0, FALSE },
			{ 5, NVR_EXT_BIND_SAMPLED_IMAGE,  cookieOrDummy,                    0, 0, 0, FALSE },
			{ 6, NVR_EXT_BIND_STORAGE_IMAGE,  target,                           0, 0, 0, FALSE },
			{ 7, NVR_EXT_BIND_SAMPLED_IMAGE,  matPayloadLive ? static_cast<IDirect3DBaseTexture9*>(CapturedNormals::MaterialPayloadTexture) : depthTex, 0, 0, 0, FALSE },
			{ 0, NVR_EXT_BIND_UNIFORM_BUFFER, ComputeUbo,                       0, 0, sizeof(cb), FALSE },
			{ 0, NVR_EXT_BIND_SAMPLER,        DxvkCompute::LinearClamp(),       0, 0, 0, FALSE },
			{ 1, NVR_EXT_BIND_SAMPLER,        DxvkCompute::PointClamp(),        0, 0, 0, FALSE },
		};
		const UInt32 beamFrame = TheFrameRateManager ? ((UInt32)TheFrameRateManager->FrameNumber & 63u) : 0u;
		const UInt32 beamAniso = (UInt32)(std::clamp(f->Deferred.BeamAnisotropy, 0.0f, 0.92f) * 255.0f + 0.5f);
		ComputePush push = { 0, 0, flags, beamFrame | (beamAniso << 8u) };
		NVR_EXT_DISPATCH_DESC dispatch = {};
		dispatch.pPipeline = ComputePipeline;
		dispatch.BindingCount = _countof(bindings);
		dispatch.pBindings = bindings;
		dispatch.pPushData = &push;
		dispatch.PushDataSize = sizeof(push);
		dispatch.GroupsX = (vp.Width + 7u) / 8u;
		dispatch.GroupsY = (vp.Height + 7u) / 8u;
		dispatch.GroupsZ = 1u;

		static GpuTimer computeTimer("Deferred flashlight (compute)"), vmComputeTimer("Deferred flashlight (first person, compute)");
		GpuProfileScope gpu(Vm.on ? vmComputeTimer : computeTimer, d);
		DxvkCompute::PreLoad(bindings, _countof(bindings));
		d->SetRenderTarget(0, ComputeRt0DummySurf);
		const HRESULT hr = ext->Dispatch(&dispatch);
		d->SetRenderTarget(0, target);
		d->SetViewport(&savedVp);
		if (FAILED(hr)) {
			ComputeFailed = true;
			Logger::Log("[WARNING] UNOFFICIAL FlashlightDeferred: compute dispatch failed (%08lX)", hr);
			return false;
		}
		if (Vm.on) StatViewModel++;
		else {
			StatPasses++;
			DrewFrame = (unsigned)TheFrameRateManager->FrameNumber;
		}
		return true;
	}

	inline void Apply(IDirect3DDevice9* d) {
		FrameState fs;
		if (!BuildFrameState(fs)) { StatSkipped++; return; }
		if (!CapturedNormals::Drawn || !CapturedNormals::AlbedoTexture || !CapturedNormals::MaterialTexture || !CapturedNormals::Texture) {
			static bool loggedGbuf = false;
			if (!loggedGbuf) { loggedGbuf = true; Logger::Log("[WARNING] UNOFFICIAL FlashlightDeferred: skipped because G-buffer is missing (check AlbedoBuffer/MaterialBuffer/CapturedNormals)"); }
			StatSkipped++; return;
		}
		IDirect3DSurface9* target = nullptr;
		d->GetRenderTarget(0, &target);
		if (!target) { StatSkipped++; return; }
		D3DSURFACE_DESC t = {};
		target->GetDesc(&t);
		if (!TryApplyCompute(d, target, t, fs)) {
			static bool loggedSkip = false;
			if (!loggedSkip) {
				loggedSkip = true;
				Logger::Log("[WARNING] UNOFFICIAL FlashlightDeferred: skipped compute dispatch (fmt=%d msaa=%d dxvk=%d linDepth=%d)",
					(int)t.Format, (int)t.MultiSampleType, DxvkCompute::PassesOnRect() ? 1 : 0, DeferredDepth::LinearReady() ? 1 : 0);
			}
			StatSkipped++;
		}
		target->Release();
	}

	// Post-world pre-tonemap volumetric air beam: runs in EffectChain after RenderBlended, AmbientOcclusion,
	// AmbientLight, Reflections, VolumetricFog, VolumetricLight, and Sandstorm so decals, foliage, railings, and
	// smoke properly composite behind/within depth rather than punching black cutouts over the beam.
	inline void ApplyBeam(IDirect3DDevice9* d, IDirect3DSurface9* hdrTarget, IDirect3DBaseTexture9* combinedDepthTex) {
		if (!d || !hdrTarget || !combinedDepthTex || !TheRenderManager || !TheShaderManager) return;
		const FlashlightEffect* f = TheShaderManager->Effects.Flashlight;
		if (!f || !f->Enabled || f->Deferred.BeamStrength <= 0.0f || f->Deferred.DebugView != 0) return;
		FrameState fs;
		if (!BuildFrameState(fs)) return;
		D3DSURFACE_DESC t = {};
		if (FAILED(hdrTarget->GetDesc(&t)) || t.Format != D3DFMT_A16B16G16R16F || t.MultiSampleType != D3DMULTISAMPLE_NONE) return;
		if (!EnsureComputeResources(d)) return;

		const UINT rw = RenderRect::Width(t.Width);
		const UINT rh = RenderRect::Height(t.Height);
		if (rw == 0 || rh == 0) return;

		const float gamma = LinearScene::Gamma > 1.0f ? LinearScene::Gamma : 2.2f;
		const D3DXMATRIX& iv = TheRenderManager->InvViewMatrix;
		const float tanX = fabsf(TheRenderManager->InvProjMatrix._11), tanY = fabsf(TheRenderManager->InvProjMatrix._22);
		const D3DXMATRIX& proj = NiDX9Renderer::GetSingleton()->projMatrix;
		const bool jitterExact = TheSettingManager->GetSettingI("Shaders.Flashlight.Deferred", "JitterExact") != 0;
		const float jx = jitterExact ? proj._31 * tanX : 0.0f, jy = jitterExact ? proj._32 * tanY : 0.0f;
		const float farZ = TheRenderManager->CameraData.y > 100.0f ? TheRenderManager->CameraData.y : 28000.0f;

		ComputeConstants cb = {};
		cb.viewport[0] = 0; cb.viewport[1] = 0; cb.viewport[2] = (int)rw; cb.viewport[3] = (int)rh;
		cb.flDepth[0] = proj._33; cb.flDepth[1] = proj._43; cb.flDepth[2] = farZ; cb.flDepth[3] = 0.0f;
		cb.flView[0] = 1.0f / (float)rw; cb.flView[1] = 1.0f / (float)rh; cb.flView[2] = 0.0f; cb.flView[3] = 0.0f;
		cb.flRight[0] = iv._11; cb.flRight[1] = iv._12; cb.flRight[2] = iv._13; cb.flRight[3] = tanX;
		cb.flUp[0] = iv._21; cb.flUp[1] = iv._22; cb.flUp[2] = iv._23; cb.flUp[3] = tanY;
		cb.flFwd[0] = iv._31 - iv._11 * jx - iv._21 * jy;
		cb.flFwd[1] = iv._32 - iv._12 * jx - iv._22 * jy;
		cb.flFwd[2] = iv._33 - iv._13 * jx - iv._23 * jy;
		cb.flFwd[3] = 0.0f;
		cb.flPos[0] = fs.pos.x; cb.flPos[1] = fs.pos.y; cb.flPos[2] = fs.pos.z; cb.flPos[3] = fs.reach;
		cb.flDir[0] = fs.axis.x; cb.flDir[1] = fs.axis.y; cb.flDir[2] = fs.axis.z; cb.flDir[3] = fs.cosOuter;
		cb.flColor[0] = fs.linearColor.x; cb.flColor[1] = fs.linearColor.y; cb.flColor[2] = fs.linearColor.z; cb.flColor[3] = fs.cosInner;
		cb.flGamma[0] = fs.hotspotLimit; cb.flGamma[1] = fs.softEdges ? 1.0f : 0.0f; cb.flGamma[2] = gamma; cb.flGamma[3] = 1.0f / gamma;
		cb.flShadow[0] = fs.shadowed ? 1.0f : 0.0f;
		cb.flShadow[1] = (fs.shadowed && fs.mapSize) ? 1.0f / (float)fs.mapSize : 0.0f;
		cb.flShadow[2] = fs.shadowBias;
		cb.flShadow[3] = fs.shadowed ? fs.softnessTexels : 0.0f;
		cb.flLook[0] = fs.cookieStrength; cb.flLook[1] = 0.0f; cb.flLook[2] = fs.falloff; cb.flLook[3] = fs.nearFade;
		memcpy(cb.flLightViewProj, fs.lightViewProj, sizeof(cb.flLightViewProj));
		cb.flModel[3] = f->Deferred.BeamStrength;
		auto copyBytes = [](void* dst, const char* name, size_t bytes) {
			auto found = TheShaderManager->FindConstant(name);
			if (found != TheShaderManager->ConstantsTable.end() && found->second) memcpy(dst, found->second, bytes);
		};
		copyBytes(cb.pbrData, "TESR_PBRData", 16);
		copyBytes(cb.linearScales, "TESR_LinearScales", 16);

		ID3D9NvrExt* ext = DxvkCompute::Extension();
		if (FAILED(ext->UpdateBuffer(ComputeUbo, 0, (UINT)offsetof(ComputeConstants, pbrDfg), &cb))) return;

		bool hasVmDepth = false;
		IDirect3DBaseTexture9* vmDepthOrDummy = combinedDepthTex;
		if (Player && Player->IsDrawnFirstPerson() && TheTextureManager && TheTextureManager->DepthTextureViewModel) {
			D3DSURFACE_DESC zDesc = {};
			if (SUCCEEDED(TheTextureManager->DepthTextureViewModel->GetLevelDesc(0, &zDesc)) &&
				zDesc.Width == t.Width && zDesc.Height == t.Height) {
				vmDepthOrDummy = TheTextureManager->DepthTextureViewModel;
				hasVmDepth = true;
			}
		}

		UINT flags = (1u << 1u) | (1u << 12u);	// kFlagLinearLighting | kFlagBeamOnly
		if ((1.0 - NiDX9Renderer::GetSingleton()->m_fZClear) != 0.0) flags |= 1u << 3u;	// kFlagReversedZ
		if (hasVmDepth) flags |= 1u << 13u;	// kFlagBeamHasVmDepth

		IDirect3DBaseTexture9* shadowOrDummy = fs.shadowed ? static_cast<IDirect3DBaseTexture9*>(fs.shadowMap) : combinedDepthTex;
		IDirect3DBaseTexture9* cookieOrDummy = fs.cookieTex ? fs.cookieTex : combinedDepthTex;
		NVR_EXT_RESOURCE_BINDING bindings[] = {
			{ 0, NVR_EXT_BIND_SAMPLED_IMAGE,  combinedDepthTex,                0, 0, 0, FALSE },
			{ 1, NVR_EXT_BIND_SAMPLED_IMAGE,  combinedDepthTex,                0, 0, 0, FALSE },
			{ 2, NVR_EXT_BIND_SAMPLED_IMAGE,  vmDepthOrDummy,                  0, 0, 0, FALSE },
			{ 3, NVR_EXT_BIND_SAMPLED_IMAGE,  combinedDepthTex,                0, 0, 0, FALSE },
			{ 4, NVR_EXT_BIND_SAMPLED_IMAGE,  shadowOrDummy,                   0, 0, 0, FALSE },
			{ 5, NVR_EXT_BIND_SAMPLED_IMAGE,  cookieOrDummy,                   0, 0, 0, FALSE },
			{ 6, NVR_EXT_BIND_STORAGE_IMAGE,  hdrTarget,                       0, 0, 0, FALSE },
			{ 7, NVR_EXT_BIND_SAMPLED_IMAGE,  combinedDepthTex,                0, 0, 0, FALSE },
			{ 0, NVR_EXT_BIND_UNIFORM_BUFFER, ComputeUbo,                      0, 0, sizeof(cb), FALSE },
			{ 0, NVR_EXT_BIND_SAMPLER,        DxvkCompute::LinearClamp(),      0, 0, 0, FALSE },
			{ 1, NVR_EXT_BIND_SAMPLER,        DxvkCompute::PointClamp(),       0, 0, 0, FALSE },
		};
		const UInt32 beamFrame = TheFrameRateManager ? ((UInt32)TheFrameRateManager->FrameNumber & 63u) : 0u;
		const UInt32 beamAniso = (UInt32)(std::clamp(f->Deferred.BeamAnisotropy, 0.0f, 0.92f) * 255.0f + 0.5f);
		ComputePush push = { 0, 0, flags, beamFrame | (beamAniso << 8u) };
		NVR_EXT_DISPATCH_DESC dispatch = {};
		dispatch.pPipeline = ComputePipeline;
		dispatch.BindingCount = _countof(bindings);
		dispatch.pBindings = bindings;
		dispatch.pPushData = &push;
		dispatch.PushDataSize = sizeof(push);
		dispatch.GroupsX = (rw + 7u) / 8u;
		dispatch.GroupsY = (rh + 7u) / 8u;
		dispatch.GroupsZ = 1u;

		static GpuTimer beamTimer("Flashlight beam (compute)");
		GpuProfileScope gpu(beamTimer, d);
		D3DVIEWPORT9 savedVp = {}; d->GetViewport(&savedVp);
		IDirect3DSurface9* savedRt0 = nullptr; d->GetRenderTarget(0, &savedRt0);
		DxvkCompute::PreLoad(bindings, _countof(bindings));
		d->SetRenderTarget(0, ComputeRt0DummySurf);
		const HRESULT hr = ext->Dispatch(&dispatch);
		d->SetRenderTarget(0, savedRt0);
		if (savedRt0) savedRt0->Release();
		d->SetViewport(&savedVp);
		if (FAILED(hr)) {
			ComputeFailed = true;
			Logger::Log("[WARNING] UNOFFICIAL FlashlightDeferred: beam compute dispatch failed (%08lX)", hr);
		}
	}
}
