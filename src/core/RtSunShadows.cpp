// UNOFFICIAL 2026-10-28 (NVR DXVK) RT sun shadows: RtSunShadows.h; the trace shader is Compute\Rt\RtSunShadow.comp (run by the helper),
// the combine pass Compute\RtSunCombine.frag (a fork pass in the game).

#include "RtSunShadows.h"
#include "RtCore.h"
#include "RtDenoise.h"
#include "DxvkCompute.h"
#include "RenderRect.h"	// UNOFFICIAL 2026-11-03 RenderScale < 1: the trace over the frame's top-left rect (docs/next/RT-RENDERSCALE.md)
#include "GpuProfiler.h"
#include "RtTessContact.h"	// UNOFFICIAL 2026-11-07 (rtgap-tess) the bumps' slack + ContactShadows (docs/next/RT-DETAIL-GAPS.md section 1)
#include "RtShadowDenoise.h"	// UNOFFICIAL 2026-11-07 ShadowDenoiser (docs/next/RT-DENOISER.md)
#include "RtPathTrace.h"		// UNOFFICIAL 2026-11-20 PTStandDownRT: stand down when path tracing replaces the scene
#include "SunFadeDeferred.h"	// UNOFFICIAL 2026-11-15 fd-smoothsun (ForwardCrossFade)
#include "DeferredDepth.h"		// world-only linear depth behind 1st-person viewmodel

namespace {
	const char* const kSection = "Shaders.ShadowsExteriors.RT";

	struct Settings {
		bool	enabled = false;
		int		mode = 0;				// 0 combine, 1 replace
		float	strength = 1.0f;
		float	range = 6000.0f;
		float	normalBias = 2.0f;
		float	normalBiasPerUnit = 0.0005f;
		float	startBias = 1.0f;
		float	rayLength = 30000.0f;
		float	sunAngle = 0.0f;		// degrees across the sun's disc: 0 = one hard ray, > 0 = rays jittered inside it + the denoiser
		bool	denoise = true;
		bool	halfResolution = false;
		int		denoiseKernel = 5;			// the shared denoiser's a-trous kernel: 5 (5 x 5) or 3 (3 x 3, cheaper)		// trace a quarter of the pixels (2 x 2 blocks), denoise and upsample
		bool	cloudShadows = false;	// 2026-10-30: the volumetric clouds' shadow map in the traced visibility
		bool	penumbra = false;		// 2026-10-31: contact-hardening soft shadows (RtSunPenumbra.frag; SunAngle 0 = the real sun, 0.53 deg)
		float	penumbraMaxRadius = 32.0f;	// the widest penumbra filter (full-size pixels)
		int		shadowDenoiser = 0;		// 2026-11-07: 1 = the helper's RT shadow denoiser (RtShadowDenoise.spv) instead of RtDenoise + Penumbra
		int		denoiserDebugView = 0;
		float	denoiserHistory = 32.0f, denoiserMaxRadius = 32.0f, denoiserStabilize = 4.0f;
		float	contact = 1.0f;			// 2026-11-07 (rtgap-tess) ContactShadows: the depth buffer's contact march (strength, 0 off; Mode 1 only)
		float	contactLength = 24.0f;	// ContactLength (pixels)
		// UNOFFICIAL 2026-11-12 LeafTransmission / LeafSoftEdges (Compute\Rt\RtSunFoliage.glsl): sunlight through plant cut-outs. Both 0 /
		// off: the trace shader takes its old queries (no extra work, the same visibility).
		float	leafTransmission = 0.0f;	// the share of the sunlight a covered leaf lets through (0: leaves are solid)
		bool	leafSoftEdges = false;		// plants' alpha test hashed at every mip, a new hash each frame (soft leaf edges after the denoiser)
		int		debugView = 0;			// 1 RT only, 2 traced not applied, 3 hit distance, 4 the raw visibility over the picture, 5 state codes, 6 primary rays (4-6: grey over the picture)
		// UNOFFICIAL 2026-11-13 ForwardLookup (RtSunShadows.h): Mode 1 through the shaders' own sun lookup; ForwardDepthTolerance: how close
		// (share of the view depth) a point must be to what last frame's trace saw at its place to take the traced visibility
		bool	forwardLookup = true;
		float	forwardTolerance = 0.02f;
		// UNOFFICIAL 2026-11-16 ports of mrfury97/VegasShaders fef7c30ba / d593ff599 (rt-shadows F2-F7), each OFF by default (a missing key: off)
		bool	traceFixes = false;		// TraceFixes: geometric normal, slope-scaled start offsets, independent disc samples (RtSunShadow.comp, contactGate.w)
		bool	nearestBlocker = false;	// NearestBlocker: the penumbra sized by the nearest blocker (a full traversal; alpha.w 2)
		bool	denoiserFixes = false;	// DenoiserFixes: hard edges keep 8 frames + 0.75 px blur, a reset when the sun jumps, history by screen motion
		bool	realSun = false;		// RealSun: while the traced lookup runs, every sun shadow follows the real sun (no SunSmoothing steps)
	} S;

	// The trace pass's uniform block (RtSunShadow.comp, std140)
	struct PassConstants {
		float size[4], forward[4], right[4], up[4], origin[4], sun[4], bias[4], range[4], alpha[4], full[4];
		float cloud[4], cloudCentre[4], cloudLight[4], camera[4];	// 2026-10-30 CloudShadows (cloud.x 0: none); camera: its world position
		float slack[4], contact[4], contactGate[4];	// 2026-11-07 (rtgap-tess) RtTessContact.h / RtContact.glsl
	};

	int			imageDepth = -1, imageNormals = -1, imageVisibility = -1, shader = -1, hitDebugShader = -1;
	// 2026-10-30 CloudShadows: the clouds' shadow map in the helper (registered at the helper's start, while CloudShadows is on), and
	// whether this frame's trace carried it / its result went into the sun shadow buffer (CloudsApplied)
	int			imageCloud = -1;
	UINT		imageCloudSize = 0;
	bool		cloudsInTrace = false;
	UInt32		cloudsAppliedFrame = 0;
	IDirect3DTexture9*	visibilityTexture = nullptr;
	IDirect3DTexture9*	denoisedTexture = nullptr;		// SunAngle > 0: the denoised visibility (R16F)
	IDirect3DSurface9*	denoisedSurface = nullptr;
	IDirect3DTexture9*	signalTexture = nullptr;		// what Apply / RenderDebug use this frame (the denoised one when it ran)
	RtDenoise::Denoiser* denoiser = nullptr;
	IDirect3DSurface9*	visibilitySurface = nullptr;
	UINT		textureWidth = 0, textureHeight = 0;
	bool		tracedThisFrame = false;
	UInt32		frames = 0;
	UInt32		lastTracedFrame = 0xFFFFFFFF;	// UNOFFICIAL 2026-11-01 (StatusText)
	D3DXVECTOR4	replaceConstant = { 0.0f, 0.0f, 0.0f, 0.0f };
	// 2026-10-31 Penumbra: the traced blocker distances (helper image + its copy here) and the contact-hardening filter's output
	int			imageHit = -1;
	// 2026-11-07 ShadowDenoiser: the helper's denoiser (one pass after the trace, in place on the visibility), ObjectMotion's copy, the
	// denoiser's last camera; denoisedInHelper: this frame's visibility is final (Apply skips RtDenoise + Penumbra)
	int			denoiseShader = -1, imageMotion = -1;
	RtShadowDenoise::View denoiseView;
	bool		denoisedInHelper = false;
	UInt32		denoisedFrames = 0;
	IDirect3DTexture9*	hitTexture = nullptr;
	IDirect3DSurface9*	hitSurface = nullptr;
	bool		hitThisFrame = false;
	IDirect3DTexture9*	penumbraTexture = nullptr;
	IDirect3DSurface9*	penumbraSurface = nullptr;
	ID3D9NvrExtPipeline* penumbraPipeline = nullptr;
	bool		penumbraTried = false;
	// UNOFFICIAL 2026-11-04 RenderScale < 1 (docs/next/RT-RENDERSCALE.md): the traced part of the traced-size textures this frame (the
	// RenderRect's top-left tw x th; the whole of them in a native frame), for Penumbra's footprint and its taps
	UINT		tracedRectW = 0, tracedRectH = 0;
	ID3D9NvrExtPipeline* combine[3] = {};	// [0] multiply, [1] write red (DebugView 1 / 3), [2] write all (DebugView 4, grey)
	bool		combineTried[3] = {};
	bool		tracedForDebug = false;		// this frame's visibility is there for RenderDebug

	// UNOFFICIAL 2026-11-13 ForwardLookup (RtSunShadows.h). forwardTexture: TESR_RtSunForward, G16R16F at the screen's size (red the
	// visibility, green the view depth in units), made once; the camera a frame was traced with (Record: pending; Apply's pack: traced);
	// the four constants the shaders read (UpdateForward).
	bool		forwardCompiled = false;
	char		forwardWhy[200] = "not checked yet";
	IDirect3DTexture9*	forwardTexture = nullptr;
	IDirect3DSurface9*	forwardSurface = nullptr;
	// Previous frame's world-only depth + camera so OverlapExchange=3 (RtCore::OutputsLate) packs
	// frame N-1's visibility with frame N-1's matching depth and camera instead of frame N's mismatched depth.
	IDirect3DTexture9*	prevDepthTexture = nullptr;
	IDirect3DSurface9*	prevDepthSurface = nullptr;
	UINT				prevDepthW = 0, prevDepthH = 0;
	D3DFORMAT			prevDepthFmt = D3DFMT_UNKNOWN;
	bool				prevDepthValid = false;
	struct ForwardCamera { D3DXMATRIX view; D3DXVECTOR3 location; float p11, p22, sx, sy, jx, jy; bool valid; UInt32 frame; };
	ForwardCamera forwardPending = {}, forwardPrev = {}, forwardTraced = {};
	bool		forwardThisFrame = false;		// this frame's Record traced for the lookup (Apply packs instead of multiplying)
	D3DXVECTOR4	forwardConstants[4] = {};		// TESR_RtSunRowX, RowY, RowW, TESR_RtSunData
	ID3D9NvrExtPipeline* forwardPipeline = nullptr;
	bool		forwardTried = false;
	UInt32		forwardPacks = 0, forwardReads = 0;	// frames packed / frames the constants were live (the log, StatusText)
	// World-only depth/normals behind 1st-person weapon for ForwardLookup (RtSunWorldPrep.frag)
	IDirect3DTexture9*	worldDepthTexture = nullptr;
	IDirect3DSurface9*	worldDepthSurface = nullptr;
	IDirect3DTexture9*	worldNormalsTexture = nullptr;
	IDirect3DSurface9*	worldNormalsSurface = nullptr;
	UINT				worldPrepW = 0, worldPrepH = 0;
	ID3D9NvrExtPipeline* worldPrepPipeline = nullptr;
	bool				worldPrepTried = false;
	bool				worldPrepValidThisFrame = false;

	bool ForwardShadowsSetting() {
		ShadowsExteriorEffect* shadows = TheShaderManager->Effects.ShadowsExteriors;
		return shadows && shadows->Settings.Exteriors.ForwardShadows;
	}
	bool SunShadowsOn() {
		ShadowsExteriorEffect* shadows = TheShaderManager->Effects.ShadowsExteriors;
		return shadows && shadows->Enabled && shadows->Settings.Exteriors.Enabled;
	}
	// Mode 1 the old way (the forward lookups off, the deferred apply): the key off, or no forward lookups to carry the traced shadow
	bool OldReplace() { return !S.forwardLookup || !ForwardShadowsSetting(); }

	void ReadSettings() {
		S.enabled = TheSettingManager->GetSettingI(kSection, "Enabled") != 0;
		S.mode = TheSettingManager->GetSettingI(kSection, "Mode");
		S.strength = TheSettingManager->GetSettingF(kSection, "Strength");
		S.range = (std::min)(1.0e6f, (std::max)(500.0f, TheSettingManager->GetSettingF(kSection, "Range")));	// (2026-11-17: a ceiling too)
		S.normalBias = TheSettingManager->GetSettingF(kSection, "NormalBias");
		S.normalBiasPerUnit = TheSettingManager->GetSettingF(kSection, "NormalBiasPerUnit");
		S.startBias = TheSettingManager->GetSettingF(kSection, "StartBias");
		S.rayLength = (std::max)(100.0f, TheSettingManager->GetSettingF(kSection, "RayLength"));
		S.debugView = TheSettingManager->GetSettingI(kSection, "DebugView");
		S.contact = (std::min)((std::max)(TheSettingManager->GetSettingF(kSection, "ContactShadows"), 0.0f), 1.0f);	// 2026-11-07 (a missing key: 0, off)
		S.contactLength = (std::min)((std::max)(TheSettingManager->GetSettingF(kSection, "ContactLength"), 0.0f), 128.0f);
		S.sunAngle = (std::min)((std::max)(TheSettingManager->GetSettingF(kSection, "SunAngle"), 0.0f), 10.0f);
		S.denoise = TheSettingManager->GetSettingI(kSection, "Denoise") != 0;
		S.halfResolution = TheSettingManager->GetSettingI(kSection, "HalfResolution") != 0;
		S.denoiseKernel = TheSettingManager->GetSettingI(kSection, "DenoiseKernel") == 3 ? 3 : 5;
		S.cloudShadows = TheSettingManager->GetSettingI(kSection, "CloudShadows") != 0;
		S.penumbra = TheSettingManager->GetSettingI(kSection, "Penumbra") != 0;
		S.penumbraMaxRadius = (std::min)((std::max)(TheSettingManager->GetSettingF(kSection, "PenumbraMaxRadius"), 2.0f), 64.0f);
		S.shadowDenoiser = TheSettingManager->GetSettingI(kSection, "ShadowDenoiser");
		S.denoiserDebugView = TheSettingManager->GetSettingI(kSection, "DenoiserDebugView");
		S.denoiserHistory = (std::min)((std::max)(TheSettingManager->GetSettingF(kSection, "DenoiserHistory"), 1.0f), 64.0f);
		S.denoiserMaxRadius = (std::min)((std::max)(TheSettingManager->GetSettingF(kSection, "DenoiserMaxRadius"), 1.0f), 64.0f);
		S.denoiserStabilize = (std::min)((std::max)(TheSettingManager->GetSettingF(kSection, "DenoiserStabilize"), 0.0f), 16.0f);
		if ((S.penumbra || S.shadowDenoiser) && S.sunAngle <= 0.0f) S.sunAngle = 0.53f;	// the sun's real angular diameter
		// UNOFFICIAL 2026-11-12 LeafTransmission / LeafSoftEdges (a missing key reads 0: off)
		S.leafTransmission = (std::min)((std::max)(TheSettingManager->GetSettingF(kSection, "LeafTransmission"), 0.0f), 1.0f);
		S.leafSoftEdges = TheSettingManager->GetSettingI(kSection, "LeafSoftEdges") != 0;
		// UNOFFICIAL 2026-11-13 ForwardLookup
		S.forwardLookup = TheSettingManager->GetSettingI(kSection, "ForwardLookup") != 0;
		S.forwardTolerance = (std::min)((std::max)(TheSettingManager->GetSettingF(kSection, "ForwardDepthTolerance"), 0.002f), 0.2f);
		// UNOFFICIAL 2026-11-16 (ports of mrfury97's fef7c30ba / d593ff599)
		S.traceFixes = TheSettingManager->GetSettingI(kSection, "TraceFixes") != 0;
		S.nearestBlocker = TheSettingManager->GetSettingI(kSection, "NearestBlocker") != 0;
		S.denoiserFixes = TheSettingManager->GetSettingI(kSection, "DenoiserFixes") != 0;
		S.realSun = TheSettingManager->GetSettingI(kSection, "RealSun") != 0;
	}

	const D3DXVECTOR4* Constant(const char* name) {
		auto found = TheShaderManager->FindConstant(name);
		return found == TheShaderManager->ConstantsTable.end() ? nullptr : found->second;
	}
	IDirect3DBaseTexture9* Texture(const char* name) {
		auto found = TheTextureManager->TextureNames.find(name);
		return found == TheTextureManager->TextureNames.end() || !found->second ? nullptr : *found->second;
	}

	bool HitView() { return S.debugView == 7 || S.debugView == 8; }	// RtHitDebug.comp: camera rays, no sun

	bool Wants() {
		ReadSettings();
		if (S.enabled && HitView()) return true;	// 2026-10-30: the hit texture / glow checks run indoors too (the neon is in casinos)
		if (RtPathTrace::StandDownRT()) return false;	// UNOFFICIAL 2026-11-20: path tracing replaces the scene and owns sun shadows (+ frees RtShadowDenoise mode 0)
		return S.enabled && TheShaderManager->GameState.isExterior && SunShadowsOn();
	}

	void Setup() {
		const UINT w = TheRenderManager->width, h = TheRenderManager->height;
		imageDepth = RtCore::AddImage("NVR RT sun depth", w, h, NVR_EXT_SHARED_R32F);
		imageNormals = RtCore::AddImage("NVR RT sun normals", w, h, NVR_EXT_SHARED_RGBA16F);
		imageVisibility = RtCore::AddImage("NVR RT sun visibility", w, h, NVR_EXT_SHARED_R16F);
		imageHit = RtCore::AddImage("NVR RT sun hit distance", w, h, NVR_EXT_SHARED_R16F);	// 2026-10-31 Penumbra (always: the switch is live)
		// 2026-11-07 ShadowDenoiser: ObjectMotion's buffer for the denoiser's history (with the denoiser on at the helper's start; without
		// it the history follows the camera alone)
		imageMotion = TheSettingManager->GetSettingI(kSection, "ShadowDenoiser") != 0 ? RtCore::AddImage("NVR RT sun motion", w, h, NVR_EXT_SHARED_RGBA16F) : -1;
		denoiseView.valid = false;
		// 2026-10-30 CloudShadows: the clouds' shadow map (A16B16G16R16F, ShadowResolution x ShadowResolution), if it exists by now
		imageCloud = -1;
		imageCloudSize = 0;
		VolumetricCloudsEffect* clouds = TheShaderManager->Effects.VolumetricClouds;
		D3DSURFACE_DESC desc = {};
		if (S.cloudShadows && clouds && clouds->Textures.ShadowTexture && SUCCEEDED(clouds->Textures.ShadowTexture->GetLevelDesc(0, &desc)) &&
			desc.Format == D3DFMT_A16B16G16R16F && desc.Width == desc.Height) {
			imageCloud = RtCore::AddImage("NVR RT sun cloud shadow", desc.Width, desc.Height, NVR_EXT_SHARED_RGBA16F);
			imageCloudSize = desc.Width;
		}
		else if (S.cloudShadows) Logger::Log("UNOFFICIAL Vegas Shaders DXVK: RT sun CloudShadows: no volumetric cloud shadow map at the helper's start (Volumetric Clouds and their Shadows on?); off until the next start.");
	}

	void Record(IDirect3DDevice9* Device) {
		tracedThisFrame = false;
		forwardThisFrame = false;
		const bool forward = RtSunShadows::ForwardActive();	// UNOFFICIAL 2026-11-13 ForwardLookup
		if (imageDepth < 0 || imageNormals < 0 || imageVisibility < 0 || shader < 0) return;
		const UINT fw = TheRenderManager->width, fh = TheRenderManager->height;
		const UINT scale = S.halfResolution ? 2u : 1u;
		const UINT w = (std::max)(1u, fw / scale), h = (std::max)(1u, fh / scale);	// as RtDenoise's Downscale	// the traced size (the images stay full size: the top-left part)
		if (!visibilityTexture || textureWidth != w || textureHeight != h) {
			if (visibilitySurface) { visibilitySurface->Release(); visibilitySurface = nullptr; }
			if (visibilityTexture) { visibilityTexture->Release(); visibilityTexture = nullptr; }
			TheTextureManager->InitTexture("TESR_RtSunShadow", &visibilityTexture, &visibilitySurface, w, h, D3DFMT_R16F);
			textureWidth = w;
			textureHeight = h;
			if (!visibilityTexture) return;
			if (hitSurface) { hitSurface->Release(); hitSurface = nullptr; }
			if (hitTexture) { hitTexture->Release(); hitTexture = nullptr; }
		}
		hitThisFrame = false;
		denoisedInHelper = false;
		// 2026-11-07 ShadowDenoiser: needs the blocker distances in the helper (not copied out: the denoiser reads them there)
		const bool helperDenoise = S.shadowDenoiser != 0 && denoiseShader >= 0 && imageHit >= 0 && S.sunAngle > 0.0f && S.debugView != 7 && S.debugView != 8 &&
			S.debugView != 3 && S.debugView != 5 && S.debugView != 6 && S.debugView != 9 && S.debugView != 10;
		const bool wantHit = !helperDenoise && S.penumbra && imageHit >= 0 && S.debugView != 7 && S.debugView != 8;
		if (wantHit && !hitTexture) TheTextureManager->InitTexture("TESR_RtSunBlocker", &hitTexture, &hitSurface, w, h, D3DFMT_R16F);
		IDirect3DBaseTexture9* depth = Texture("TESR_DepthBuffer");
		IDirect3DBaseTexture9* normals = Texture("TESR_NormalsBuffer");
		const D3DXVECTOR4* cameraData = Constant("TESR_CameraData");
		ShadowsExteriorEffect* shadows = TheShaderManager->Effects.ShadowsExteriors;
		if (!depth || !normals || !cameraData || !shadows) return;
		worldPrepValidThisFrame = false;

		const D3DXMATRIX& view = TheRenderManager->viewMatrix;
		const D3DXMATRIX& proj = TheRenderManager->projMatrix;
		// (2026-11-03) RenderScale < 1 (FSR / DLSS with LowResEffects): the frame is the top-left RenderRect part of the screen-size
		// depth, normals and shadow buffer. The trace covers only that part: the shader's size / full are the rect's (its uv = pixel /
		// rect size is then the screen's, the depth is read in the rect), the result goes to the same top-left part of the full-size
		// visibility texture, which the combine copies texel for texel into the rect-layout shadow buffer. (Before: the full grid's
		// uv read rect pixels as screen points: wrong positions, round 20's "RT barely changes the picture at RenderScale 0.67".)
		// Off: the rect is the whole screen, exactly as before. (SunAngle's denoiser: RtDenoise, rect-aware 2026-11-03; Penumbra:
		// RunPenumbra, 2026-11-04.)
		const UINT rw = RenderRect::Width(fw), rh = RenderRect::Height(fh);
		static int stateLogs = 0;
		if (stateLogs < 3 && (frames % 120) == 5) {
			stateLogs++;
			Logger::Log("UNOFFICIAL Vegas Shaders DXVK: RT sun shadows Record: RenderRect %s (scale %.2f x %.2f, in use %d), traced grid %ux%u of %ux%u.", RenderRect::On ? "ON" : "off",
				RenderRect::ScaleX, RenderRect::ScaleY, RenderRect::InUse(TheFrameRateManager->FrameNumber) ? 1 : 0, (std::max)(1u, rw / scale), (std::max)(1u, rh / scale), w, h);
		}
		const UINT tw = (std::max)(1u, rw / scale), th = (std::max)(1u, rh / scale);
		tracedRectW = tw; tracedRectH = th;	// (2026-11-04) Penumbra's
		PassConstants c = {};
		c.size[0] = (float)tw; c.size[1] = (float)th; c.size[2] = 1.0f / tw; c.size[3] = 1.0f / th;
		c.full[0] = (float)rw; c.full[1] = (float)rh;	// depth / normals are read at full size (in the rect)
		if (TAAEffect* taa = TheShaderManager->Effects.TAA) { const D3DXVECTOR2 j = taa->DepthJitterUV(); c.full[2] = j.x; c.full[3] = j.y; }	// (2026-11-03)
		// SunShadows.glsl toWorld(): the view matrix's columns are right (0), up (1) and forward (2)
		c.forward[0] = view._13; c.forward[1] = view._23; c.forward[2] = view._33; c.forward[3] = cameraData->y;
		c.right[0] = view._11 / proj._11; c.right[1] = view._21 / proj._11; c.right[2] = view._31 / proj._11;
		c.up[0] = view._12 / proj._22; c.up[1] = view._22 / proj._22; c.up[2] = view._32 / proj._22;
		const D3DXVECTOR3 eye = RtCore::Eye();	// the scene is relative to the eye (not Pointers::Generic::CameraLocation)
		c.origin[0] = eye.x; c.origin[1] = eye.y; c.origin[2] = eye.z;
		const D3DXVECTOR4& sun = shadows->Constants.SmoothedSunDir;	// toward the sun, as the cascades use it
		c.sun[0] = sun.x; c.sun[1] = sun.y; c.sun[2] = sun.z;
		// (2026-11-13 ForwardLookup: 2 = faces turned from the sun are traced too; the shaders light with the normal-mapped normal)
		c.sun[3] = shadows->Constants.ShadowFade.x < 1.0f ? (forward ? 2.0f : 1.0f) : 0.0f;
		c.bias[0] = S.normalBias; c.bias[1] = S.normalBiasPerUnit; c.bias[2] = S.startBias; c.bias[3] = S.rayLength;
		c.alpha[0] = RtCore::AlphaTested() ? 1.0f : 0.0f;
		c.alpha[1] = (float)(frames & 1023);								// the jitter's frame
		c.alpha[2] = tanf(0.5f * S.sunAngle * 0.0174532925f);				// the sun cone's half-angle tangent (0: hard)
		c.alpha[3] = (wantHit && hitSurface) || helperDenoise ? (S.nearestBlocker ? 2.0f : 1.0f) : 0.0f;	// 2026-10-31 Penumbra / 2026-11-07 ShadowDenoiser: the blocker distances (binding 7); 2 (2026-11-16 NearestBlocker, port of mrfury97's F7): the nearest one
		// 2026-11-07 (rtgap-tess; docs/next/RT-DETAIL-GAPS.md section 1) (1a) the bumps' slack: rays start the Strength further off the surface
		// while the tessellated bumps are drawn. (1b) ContactShadows: in Mode 1 only (Mode 0 keeps the cascades, which hold the bumps' own
		// shadows with CastShadows, and the raster contact shadows: a march here would darken twice); where the raster contact shadows run
		// ([Shaders.ShadowsExteriors.ScreenSpace]: in the shadow buffer in both modes) the march fades out as they fade in
		// (TESR_ShadowScreenSpaceFade: NearFade, pushed out to the bumps' FadeEnd by DisplaceContactFade), so the two never darken the same
		// pixel twice and no ring shows where one hands over to the other; raster ones with no fade at all: no march.
		{
			float v[3]; DxvkCompute::DisplaceRtSlack(v);
			RtTessContact::Slack slack; slack.strength = v[0]; slack.fadeStart = v[1]; slack.fadeEnd = v[2];
			RtTessContact::SlackVec(slack, c.slack);
			// (2026-11-13: not while Mode 1 runs as Mode 0 because the lookup is not in the shaders: the cascades and raster contact shadows stay)
			const bool asCombine = S.mode == 1 && !OldReplace() && !forwardCompiled;
			RtTessContact::Contact contact = RtTessContact::Make(S.mode == 1 && !asCombine ? S.contact : 0.0f, S.contactLength);
			if (contact.strength > 0.0f && shadows->Constants.ScreenSpaceData.x > 0.0f) {
				const D3DXVECTOR4* fade = Constant("TESR_ShadowScreenSpaceFade");
				if (fade && fade->y > 0.0f) RtTessContact::GateBy(contact, fade->x, fade->y);
				else contact.strength = 0.0f;
			}
			RtTessContact::ContactVecs(contact, c.contact, c.contactGate);
			c.contactGate[3] = S.traceFixes ? 1.0f : 0.0f;	// UNOFFICIAL 2026-11-16 TraceFixes (port of mrfury97's fef7c30ba F4-F6; the slot was always 0)
		}
		c.range[0] = S.range; c.range[1] = 0.15f * S.range; c.range[2] = 255.0f; c.range[3] = S.debugView == 3 ? 1.0f : S.debugView == 5 ? 2.0f : S.debugView == 6 ? 3.0f :
			S.debugView == 9 ? 5.0f : S.debugView == 10 ? 6.0f : 0.0f;	// 9, 10 (2026-10-30): CloudShadows checks

		// For ForwardLookup, replace 1st-person viewmodel pixels in depth/normals with the true world surface
		// behind the weapon (TESR_DeferredDepthLinear + geometric view normal) so TESR_RtSunForward never has
		// a moving gun-shaped disocclusion cutout over shadowed ground.
		IDirect3DBaseTexture9* traceDepth = depth;
		IDirect3DBaseTexture9* traceNormals = normals;
		const bool fpNativeMismatch = RenderRect::On && TheSettingManager &&
			TheSettingManager->GetSettingI("Main.Main.Quality", "FirstPersonNativeScale") != 0;
		if (forward && !TAAEffect::UpscaledBeforeEffects() && !fpNativeMismatch &&
			DeferredDepth::LinearReady() && DeferredDepth::LinearTexture &&
			TheTextureManager && TheTextureManager->DepthTextureViewModel && DxvkCompute::Extension()) {
			if (!worldPrepPipeline && !worldPrepTried) {
				worldPrepTried = true;
				static const NVR_EXT_BINDING_DESC wpBindings[4] = {
					{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE, 0, NVR_EXT_VIEW_2D, FALSE, 0 },
					{ 1, 1, NVR_EXT_BIND_SAMPLED_IMAGE, 1, NVR_EXT_VIEW_2D, FALSE, 0 },
					{ 1, 2, NVR_EXT_BIND_SAMPLED_IMAGE, 2, NVR_EXT_VIEW_2D, FALSE, 0 },
					{ 1, 3, NVR_EXT_BIND_SAMPLED_IMAGE, 3, NVR_EXT_VIEW_2D, FALSE, 0 },
				};
				worldPrepPipeline = DxvkCompute::CreateGraphicsPipeline("RtSunWorldPrep", wpBindings, 4, 32, false, 2);
				if (!worldPrepPipeline)
					Logger::Log("[WARNING] UNOFFICIAL Vegas Shaders DXVK: RtSunWorldPrep.spv unavailable; falling back to combined depth");
			}
			if (worldPrepPipeline) {
				if (!worldDepthTexture || !worldNormalsTexture || worldPrepW != fw || worldPrepH != fh) {
					DxvkCompute::Drop(worldDepthSurface); DxvkCompute::Drop(worldDepthTexture);
					DxvkCompute::Drop(worldNormalsSurface); DxvkCompute::Drop(worldNormalsTexture);
					worldPrepW = fw; worldPrepH = fh;
					if (SUCCEEDED(Device->CreateTexture(fw, fh, 1, D3DUSAGE_RENDERTARGET, D3DFMT_R32F, D3DPOOL_DEFAULT, &worldDepthTexture, nullptr)) && worldDepthTexture)
						worldDepthTexture->GetSurfaceLevel(0, &worldDepthSurface);
					if (SUCCEEDED(Device->CreateTexture(fw, fh, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &worldNormalsTexture, nullptr)) && worldNormalsTexture)
						worldNormalsTexture->GetSurfaceLevel(0, &worldNormalsSurface);
				}
				if (worldDepthSurface && worldNormalsSurface) {
					static GpuTimer wpTimer("  RT sun world depth prep");
					GpuProfileScope gpu(wpTimer, Device);
					const bool reversedZ = NiDX9Renderer::GetSingleton() && NiDX9Renderer::GetSingleton()->m_fZClear < 1.0f;
					struct { float params[4], rect[4]; } wpPush = {
						{ cameraData->y, proj._11 != 0.0f ? 1.0f / proj._11 : 1.0f, proj._22 != 0.0f ? 1.0f / proj._22 : 1.0f, reversedZ ? 1.0f : 0.0f },
						{ (float)rw, (float)rh, 1.0f / (float)(std::max)(rw, 1u), 1.0f / (float)(std::max)(rh, 1u) }
					};
					NVR_EXT_RESOURCE_BINDING wpB[4] = {};
					IUnknown* wpSrc[4] = { depth, normals, DeferredDepth::LinearTexture, TheTextureManager->DepthTextureViewModel };
					for (UINT i = 0; i < 4; i++) { wpB[i].Slot = i; wpB[i].Type = NVR_EXT_BIND_SAMPLED_IMAGE; wpB[i].pResource = wpSrc[i]; }
					NVR_EXT_DRAW_DESC wpDraw = {};
					wpDraw.pPipeline = worldPrepPipeline;
					wpDraw.TargetCount = 2;
					wpDraw.Targets[0].pResource = worldDepthSurface;
					wpDraw.Targets[1].pResource = worldNormalsSurface;
					wpDraw.BindingCount = 4;
					wpDraw.pBindings = wpB;
					wpDraw.pPushData = &wpPush;
					wpDraw.PushDataSize = sizeof(wpPush);
					if (rw < fw || rh < fh) {
						wpDraw.ViewportX = 0; wpDraw.ViewportY = 0; wpDraw.ViewportWidth = rw; wpDraw.ViewportHeight = rh;
					}
					DxvkCompute::PreLoad(wpB, 4);
					if (SUCCEEDED(DxvkCompute::Extension()->Draw(&wpDraw))) {
						traceDepth = worldDepthTexture;
						traceNormals = worldNormalsTexture;
						worldPrepValidThisFrame = true;
					}
				}
			}
		}

		if (!RtCore::CopyIn(imageDepth, traceDepth) || !RtCore::CopyIn(imageNormals, traceNormals)) return;
		// 2026-10-30 CloudShadows: the clouds' shadow map as last drawn (it is drawn later in the frame: last frame's, with its own centre)
		cloudsInTrace = false;
		VolumetricCloudsEffect* clouds = TheShaderManager->Effects.VolumetricClouds;
		static int cloudLogs = 0;
		if (S.cloudShadows && cloudLogs < 3 && (frames % 300) == 30) {
			cloudLogs++;
			Logger::Log("UNOFFICIAL Vegas Shaders DXVK: RT sun CloudShadows: image %d (%u texels), map valid %d size %u range %.0f m base %.0f m centre %.0f %.0f m light %.3f %.3f %.3f, "
				"strength %.3f, camera %.0f %.0f %.0f m", imageCloud, imageCloudSize, clouds && clouds->rtMapValid ? 1 : 0, clouds ? clouds->shadowMapSize : 0u,
				clouds ? clouds->rtMapRange : 0.0f, clouds ? clouds->rtMapBase : 0.0f, clouds ? clouds->rtMapCentre[0] : 0.0f, clouds ? clouds->rtMapCentre[1] : 0.0f,
				clouds ? clouds->rtMapLight[0] : 0.0f, clouds ? clouds->rtMapLight[1] : 0.0f, clouds ? clouds->rtMapLight[2] : 0.0f,
				clouds ? clouds->ShadowStrengthForSunFar() : 0.0f, TheRenderManager->CameraPosition.x / 70.0f, TheRenderManager->CameraPosition.y / 70.0f,
				TheRenderManager->CameraPosition.z / 70.0f);
		}
		// (2026-11-13 ForwardLookup: not in the visibility the shaders' lookup reads; the clouds' shadow reaches those pixels through its own
		// passes, forward or SunFar, as without RT, and CloudsApplied stays false)
		if (S.cloudShadows && !forward && imageCloud >= 0 && clouds && clouds->rtMapValid && clouds->Textures.ShadowTexture && TheShaderManager->GameState.isExterior &&
			clouds->shadowMapSize == imageCloudSize && S.debugView != 7 && S.debugView != 8) {
			const float strength = clouds->ShadowStrengthForSunFar();
			if (strength > 0.0f && RtCore::CopyIn(imageCloud, clouds->Textures.ShadowTexture)) {
				c.cloud[0] = strength; c.cloud[1] = clouds->rtMapRange; c.cloud[2] = (float)clouds->shadowMapSize; c.cloud[3] = clouds->rtMapBase;
				c.cloudCentre[0] = clouds->rtMapCentre[0]; c.cloudCentre[1] = clouds->rtMapCentre[1]; c.cloudCentre[2] = 1.0f / 70.0f;
				c.cloudLight[0] = clouds->rtMapLight[0]; c.cloudLight[1] = clouds->rtMapLight[1]; c.cloudLight[2] = clouds->rtMapLight[2];
				cloudsInTrace = true;
			}
		}
		// the camera's world position (the scene is camera relative): the clouds' map is in world metres
		c.camera[0] = TheRenderManager->CameraPosition.x; c.camera[1] = TheRenderManager->CameraPosition.y; c.camera[2] = TheRenderManager->CameraPosition.z;
		const int atlas = RtCore::AlphaAtlasImage();
		const int albedoAtlas = RtCore::AlbedoAtlasImage();
		const int glowAtlas = RtCore::GlowAtlasImage();
		// UNOFFICIAL 2026-11-12 LeafTransmission / LeafSoftEdges (RtSunFoliage.glsl; the constants ride in three w slots that were unused,
		// so the block's size and the offline host's copy of it stay as they are: a 0 there is the old path). Plants are the records of
		// the kind "foliage" (RtCore: leaf cards, grass tufts, cut-outs under a "plant" material rule); they are alpha-tested, so both keys
		// need [Main.Main.RayTracing] AlphaTested and the alpha atlas (binding 5; without it the shader's binding is a stand-in).
		// The coin toss: the FidelityFX denoiser cores (DenoiserCore 1 / 2) pack each pixel as lit / blocked (visibility >= 0.5), so a
		// leaf's 0.3 would read as solid there; for them a leaf passes its share of the rays instead and the visibility stays 0 or 1.
		{
			const bool wanted = S.leafTransmission > 0.0f || S.leafSoftEdges;
			const bool can = c.alpha[0] > 0.0f && atlas >= 0;
			if (wanted && can) {
				c.origin[3] = S.leafTransmission;
				c.cloudCentre[3] = S.leafSoftEdges ? 1.0f : 0.0f;
				c.cloudLight[3] = S.leafTransmission > 0.0f && helperDenoise && TheSettingManager->GetSettingI(kSection, "DenoiserCore") != 0 ? 1.0f : 0.0f;
			}
			static int foliageState = 0;	// 0 off, 1 running, 2 wanted but cannot: one log line a change
			const int state = !wanted ? 0 : can ? 1 : 2;
			if (state != foliageState) {
				foliageState = state;
				if (state == 1)
					Logger::Log("UNOFFICIAL Vegas Shaders DXVK: RT sun shadows through plants ON: LeafTransmission %.2f%s, LeafSoftEdges %s (plants = leaf cards, grass tufts, "
						"cut-outs under a \"plant\" material rule; the sun rays test every hit themselves now).", S.leafTransmission,
						c.cloudLight[3] > 0.0f ? " (as a coin toss a ray: DenoiserCore 1 / 2 reads lit / blocked)" : "", S.leafSoftEdges ? "on" : "off");
				else if (state == 2)
					Logger::Log("UNOFFICIAL Vegas Shaders DXVK: RT sun shadows through plants NOT running (LeafTransmission %.2f, LeafSoftEdges %s): %s. Leaves stay solid cut-outs.",
						S.leafTransmission, S.leafSoftEdges ? "on" : "off", c.alpha[0] > 0.0f ? "no alpha atlas in the RT core" :
						"[Main.Main.RayTracing] AlphaTested is off (or the fork stages no texcoords): no cut-outs in the traced scene");
				else Logger::Log("UNOFFICIAL Vegas Shaders DXVK: RT sun shadows through plants off (LeafTransmission 0, LeafSoftEdges off): leaves are solid cut-outs again.");
			}
		}
		if ((S.debugView == 7 || (S.debugView == 8 && glowAtlas >= 0)) && albedoAtlas >= 0 && atlas >= 0 && hitDebugShader >= 0) {	// the hit textures check (RtHitDebug.comp)
			if (S.debugView == 8) c.range[3] = 4.0f;	// 2026-10-30: the glow atlas (GlowTextures)
			const int images[4] = { imageVisibility, atlas, albedoAtlas, glowAtlas >= 0 ? glowAtlas : albedoAtlas };
			if (!RtCore::AddPass(hitDebugShader, images, 4, 0x1, &c, sizeof(c), (tw + 7) / 8, (th + 7) / 8)) return;
		}
		else {
			const int images[6] = { imageDepth, imageNormals, imageVisibility, c.alpha[0] > 0.0f && atlas >= 0 ? atlas : imageVisibility,	// [3]: binding 5
				cloudsInTrace ? imageCloud : imageNormals,	// [4]: binding 6, the clouds' shadow map (a stand-in with cloud.x 0)
				c.alpha[3] > 0.0f ? imageHit : imageVisibility };	// [5]: binding 7, the blocker distances (a stand-in, not written, with alpha.w 0)
			const bool roomForDenoiser = RtCore::PassesLeft() >= 2;	// 2026-11-07: the trace + the denoiser (else the old path this frame)
			if (!RtCore::AddPass(shader, images, 6, c.alpha[3] > 0.0f ? 0x24u : 0x4u, &c, sizeof(c), (tw + 7) / 8, (th + 7) / 8)) { cloudsInTrace = false; return; }
			// 2026-11-07 ShadowDenoiser: the helper's RT shadow denoiser over the visibility, in place (docs/next/RT-DENOISER.md)
			if (helperDenoise && roomForDenoiser) {
				RtShadowDenoise::View now;
				for (int i = 0; i < 3; i++) { now.forward[i] = c.forward[i]; now.right[i] = c.right[i]; now.up[i] = c.up[i]; }
				const D3DXVECTOR4& cam = TheRenderManager->CameraPosition;
				now.eye[0] = (double)cam.x + eye.x; now.eye[1] = (double)cam.y + eye.y; now.eye[2] = (double)cam.z + eye.z;
				now.jitter[0] = c.full[2]; now.jitter[1] = c.full[3]; now.farZ = cameraData->y; now.valid = true;
				static UINT lastW = 0, lastH = 0;
				static UInt32 lastFrame = 0;
				const UInt32 frameNow = TheFrameRateManager ? TheFrameRateManager->FrameNumber : 0;
				RtShadowDenoise::View before = denoiseView;
				before.valid = denoiseView.valid && lastW == tw && lastH == th && frameNow - lastFrame <= 2;
				// UNOFFICIAL 2026-11-16 DenoiserFixes (port of mrfury97's fef7c30ba): the sun moved more than a degree since the last frame
				// (waiting, sleeping, a time jump): every shadow moved, the history restarts
				static D3DXVECTOR3 lastDenoiseSun(0.0f, 0.0f, 0.0f);
				const D3DXVECTOR3 sunNow(c.sun[0], c.sun[1], c.sun[2]);
				if (S.denoiserFixes && D3DXVec3Dot(&sunNow, &lastDenoiseSun) < 0.99985f) before.valid = false;
				lastDenoiseSun = sunNow;
				lastW = tw; lastH = th; lastFrame = frameNow;
				IDirect3DBaseTexture9* motion = Texture("TESR_ObjectMotionBuffer");
				const D3DXVECTOR4* motionData = Constant("TESR_ObjectMotionData");
				// RtShadowDenoiseTemporal/Stabilize/Ffx sample motionImage at full-res sourceOf(pixel) and imageMotion
				// is allocated at full screen size, so ObjectMotion works at HalfResolution=true as well.
				const bool moved = imageMotion >= 0 && motion && motionData && motionData->x > 0.0f && RtCore::CopyIn(imageMotion, motion);
				RtShadowDenoise::Settings ds;
				ds.maxHistory = S.denoiserHistory; ds.maxRadius = S.denoiserMaxRadius / (float)scale; ds.stabilize = S.denoiserStabilize;
				ds.debugView = S.denoiserDebugView;
				ds.core = (std::min)((std::max)(TheSettingManager->GetSettingI(kSection, "DenoiserCore"), 0), 2);	// (A/B: 1, 2 = AMD FidelityFX Shadows)
				RtShadowDenoise::TimeScale(ds, RtDenoise::HistoryClock());	// UNOFFICIAL 2026-11-07 (perf-history) frames at 60 fps -> the same seconds
				if (S.denoiserFixes) {
					// UNOFFICIAL 2026-11-16 DenoiserFixes (port of mrfury97's fef7c30ba F3): hard edges keep a real history too (8 frames at 60 fps;
					// was 1: the one-ray binary sample went straight out where the penumbra was under ~2 pixels: salt noise on lit ground,
					// crawling edges), and at least a 0.75-pixel blur on an edge (a binary edge's stair-steps)
					ds.minHistory = (std::min)(ds.maxHistory, RtHistoryTime::Frames(8.0f, RtDenoise::HistoryClock()));
					ds.minRadius = 0.75f / (float)scale;
				}
				RtShadowDenoise::DenoiseConstants d;
				RtShadowDenoise::Fill(d, now, before, tw, th, rw, rh, 0, 1, frames, ds, moved, c.alpha[2]);
				d.history[3] = S.denoiserFixes ? 1.0f : 0.0f;	// (2026-11-16, port of mrfury97's d593ff599) the sun history by screen motion
				d.layerReset[0][0] = before.valid ? 0.0f : 1.0f;
				const int denoiseImages[5] = { imageDepth, imageNormals, moved ? imageMotion : imageNormals, imageVisibility, imageHit };
				denoisedInHelper = RtCore::AddPass(denoiseShader, denoiseImages, 5, 0x8, &d, sizeof(d), 1, 1);
				denoiseView = now;
				denoiseView.valid = denoisedInHelper;
				if (denoisedInHelper && denoisedFrames++ % 1200 == 0)
					Logger::Log("UNOFFICIAL Vegas Shaders DXVK: RT sun shadows: ShadowDenoiser frame %u (%ux%u, sun disc %.2f deg, ObjectMotion %s, history %s)",
						denoisedFrames, tw, th, S.sunAngle, moved ? "yes" : "no", before.valid ? "kept" : "restarted");
			}
			else denoiseView.valid = false;
		}
		tracedThisFrame = RtCore::CopyOut(imageVisibility, visibilitySurface, tw, th);
		// UNOFFICIAL 2026-11-13 ForwardLookup: the camera this frame is traced with, for the next frame's lookups (Apply's pack keeps it)
		if (tracedThisFrame && forward) {
			forwardThisFrame = true;
			forwardPending.view = view;
			forwardPending.location = D3DXVECTOR3(TheRenderManager->CameraPosition.x, TheRenderManager->CameraPosition.y, TheRenderManager->CameraPosition.z);
			forwardPending.p11 = proj._11; forwardPending.p22 = proj._22;
			forwardPending.sx = (float)rw / (float)fw; forwardPending.sy = (float)rh / (float)fh;	// the frame's part of the screen-size textures
			forwardPending.jx = c.full[2]; forwardPending.jy = c.full[3];						// the depth's jitter (screen uv)
			forwardPending.valid = true;
		}
		static int rectLogs = 0;
		if (tracedThisFrame && RenderRect::On && rectLogs < 2) {
			rectLogs++;
			Logger::Log("UNOFFICIAL Vegas Shaders DXVK: RT sun shadows traced in the RenderScale rect: %ux%u of %ux%u (scale %.2f x %.2f).", tw, th, w, h, RenderRect::ScaleX, RenderRect::ScaleY);
		}
		if (tracedThisFrame) lastTracedFrame = TheFrameRateManager ? TheFrameRateManager->FrameNumber : 0;	// UNOFFICIAL 2026-11-01
		if (tracedThisFrame && c.alpha[3] > 0.0f) hitThisFrame = RtCore::CopyOut(imageHit, hitSurface, tw, th);
		if (tracedThisFrame && frames++ == 0)
			Logger::Log("UNOFFICIAL Vegas Shaders DXVK: RT sun shadows traced (%ux%u, Mode %d: %s, range %.0f, DebugView %d).", w, h, S.mode,
				S.mode == 1 ? "replace the cascades inside the range" : "combine with the cascades", S.range, S.debugView);
		if (tracedThisFrame && frames == 31)
			Logger::Log("UNOFFICIAL Vegas Shaders DXVK: RT sun constants: forward %.3f %.3f %.3f (farZ %.0f), right %.3f %.3f %.3f, up %.3f %.3f %.3f, origin %.2f %.2f %.2f, "
				"sun %.3f %.3f %.3f (up %.0f), camera position %.0f %.0f %.0f", c.forward[0], c.forward[1], c.forward[2], c.forward[3], c.right[0], c.right[1],
				c.right[2], c.up[0], c.up[1], c.up[2], c.origin[0], c.origin[1], c.origin[2], c.sun[0], c.sun[1], c.sun[2], c.sun[3],
				TheRenderManager->CameraPosition.x, TheRenderManager->CameraPosition.y, TheRenderManager->CameraPosition.z);
	}

	// 2026-10-31 Penumbra: RtSunPenumbra.frag (4 sampled images + the sampler; push 64 bytes, the sampler index in the last 16)
	ID3D9NvrExtPipeline* PenumbraPipeline() {
		if (penumbraTried) return penumbraPipeline;
		penumbraTried = true;
		std::vector<char> spirv;
		ID3D9NvrExt* ext = DxvkCompute::Extension();
		if (!ext || !DxvkCompute::LoadSpirv("RtSunPenumbra", spirv)) return nullptr;
		NVR_EXT_BINDING_DESC bindings[5] = {};
		for (UINT i = 0; i < 4; i++) bindings[i] = { 1, i, NVR_EXT_BIND_SAMPLED_IMAGE, i, NVR_EXT_VIEW_2D, FALSE, 0 };
		bindings[4] = { 0, 0, NVR_EXT_BIND_SAMPLER, 0, NVR_EXT_VIEW_2D, FALSE, 48 };
		NVR_EXT_GRAPHICS_PIPELINE_DESC desc = {};
		desc.pFragmentSpirv = spirv.data();
		desc.FragmentSpirvSize = (UINT)spirv.size();
		desc.BindingCount = 5;
		desc.pBindings = bindings;
		desc.PushConstantSize = 64;
		desc.UsesSamplerHeap = TRUE;
		desc.SamplerHeapSet = 0;
		desc.SamplerHeapBinding = 0;
		desc.ColorTargetCount = 1;
		desc.Blend = NVR_EXT_BLEND_NONE;
		desc.ColorWriteMask = 0xFu;
		desc.pDebugName = "RtSunPenumbra";
		if (FAILED(ext->CreateGraphicsPipeline(&desc, &penumbraPipeline))) {
			penumbraPipeline = nullptr;
			Logger::Log("UNOFFICIAL Vegas Shaders DXVK: RT sun Penumbra: the pass could not be made (Compute\\RtSunPenumbra.spv; the DXVK log says why)");
		}
		return penumbraPipeline;
	}

	// The contact-hardening filter over the temporally accumulated visibility (Source) into penumbraTexture; false: not run
	bool RunPenumbra(IDirect3DDevice9* Device, IDirect3DTexture9* Source) {
		IDirect3DBaseTexture9* depth = Texture("TESR_DepthBuffer");
		IDirect3DBaseTexture9* normals = Texture("TESR_NormalsBuffer");
		const D3DXVECTOR4* cameraData = Constant("TESR_CameraData");
		ID3D9NvrExtPipeline* pipeline = PenumbraPipeline();
		static int told = 0;
		if (!pipeline || !depth || !normals || !cameraData || !hitThisFrame || !hitTexture || !DxvkCompute::PointClamp()) {
			if (told < 3) {
				told++;
				Logger::Log("UNOFFICIAL Vegas Shaders DXVK: RT sun Penumbra not run: pipeline %d depth %d normals %d camera %d blockers this frame %d blocker texture %d sampler %d",
					pipeline ? 1 : 0, depth ? 1 : 0, normals ? 1 : 0, cameraData ? 1 : 0, hitThisFrame ? 1 : 0, hitTexture ? 1 : 0, DxvkCompute::PointClamp() ? 1 : 0);
			}
			return false;
		}
		const UINT w = textureWidth, h = textureHeight;
		static UINT pw = 0, ph = 0;
		if (!penumbraTexture || pw != w || ph != h) {
			pw = w; ph = h;
			if (penumbraSurface) { penumbraSurface->Release(); penumbraSurface = nullptr; }
			if (penumbraTexture) { penumbraTexture->Release(); penumbraTexture = nullptr; }
			Device->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_R16F, D3DPOOL_DEFAULT, &penumbraTexture, nullptr);
			if (penumbraTexture) penumbraTexture->GetSurfaceLevel(0, &penumbraSurface);
		}
		if (!penumbraSurface) return false;
		static GpuTimer timer("  RT sun penumbra");
		GpuProfileScope gpu(timer, Device);
		// UNOFFICIAL 2026-11-04 RenderScale < 1 (docs/next/RT-RENDERSCALE.md): in a rect frame the trace fills the top-left tw x th part of
		// the w x h textures. The footprint: a traced pixel's world size is the view height over th pixels (not h: the radius came out
		// 1 / scale too wide), and the largest radius (full-size pixels of the output) is that many x the scale in traced pixels, so the
		// penumbra covers the same part of the upscaled screen as at RenderScale 1. The taps stay inside the rect (extra.yz the last
		// texel centre; past it hold older frames' values) and texels past it write 0 (extra.w 1). Native: th = h, scale 1, no clamp.
		const UINT tw = (std::min)((std::max)(tracedRectW, 1u), w), th = (std::min)((std::max)(tracedRectH, 1u), h);
		const bool rect = tw < w || th < h;
		const float rectScale = rect ? (float)th / (float)h : 1.0f;
		struct { float params[4], size[4], extra[4]; UInt32 samplerIndex, pad[3]; } push = {};
		push.params[0] = tanf(0.5f * S.sunAngle * 0.0174532925f);
		push.params[1] = cameraData->y;
		push.params[2] = S.penumbraMaxRadius / (S.halfResolution ? 2.0f : 1.0f);	// the setting is in full-size pixels
		if (rect) push.params[2] *= rectScale;
		push.params[3] = S.debugView == 11 ? 1.0f : S.debugView == 12 ? 2.0f : 0.0f;	// 12: a flat 0.25 (the pass' output reaches the screen)
		push.size[0] = 1.0f / w; push.size[1] = 1.0f / h; push.size[2] = (float)th; push.size[3] = TheRenderManager->projMatrix._22;
		push.extra[0] = 0.75f;
		if (rect) { push.extra[1] = ((float)tw - 0.5f) / (float)w; push.extra[2] = ((float)th - 0.5f) / (float)h; push.extra[3] = 1.0f; }
		static int rectLogs = 0;
		if (rect && rectLogs < 2) {
			rectLogs++;
			Logger::Log("UNOFFICIAL NVR DXVK: RT sun Penumbra in the RenderScale rect: %ux%u of %ux%u, max radius %.1f traced px (scale %.3f).", tw, th, w, h, push.params[2], rectScale);
		}
		NVR_EXT_RESOURCE_BINDING bindings[5] = {};
		IUnknown* images[4] = { Source, hitTexture, depth, normals };
		for (UINT i = 0; i < 4; i++) { bindings[i].Slot = i; bindings[i].Type = NVR_EXT_BIND_SAMPLED_IMAGE; bindings[i].pResource = images[i]; }
		bindings[4].Slot = 0; bindings[4].Type = NVR_EXT_BIND_SAMPLER; bindings[4].pResource = DxvkCompute::PointClamp();
		NVR_EXT_DRAW_DESC draw = {};
		draw.pPipeline = pipeline;
		draw.TargetCount = 1;
		draw.Targets[0].pResource = penumbraSurface;
		draw.BindingCount = 5;
		draw.pBindings = bindings;
		draw.pPushData = &push;
		draw.PushDataSize = sizeof(push);
		const HRESULT hr = DxvkCompute::Extension()->Draw(&draw);
		if (told < 6) {
			told++;
			Logger::Log("UNOFFICIAL Vegas Shaders DXVK: RT sun Penumbra: pass %ux%u, tan %.5f, farZ %.0f, max radius %.1f px, debug %.0f: %s (0x%08X)", w, h, push.params[0],
				push.params[1], push.params[2], push.params[3], SUCCEEDED(hr) ? "drawn" : "Draw FAILED", (UInt32)hr);
		}
		return SUCCEEDED(hr);
	}

	ID3D9NvrExtPipeline* CombinePipeline(int which) {
		if (combineTried[which]) return combine[which];
		combineTried[which] = true;
		std::vector<char> spirv;
		ID3D9NvrExt* ext = DxvkCompute::Extension();
		if (!ext || !DxvkCompute::LoadSpirv("RtSunCombine", spirv)) return nullptr;
		NVR_EXT_BINDING_DESC bindings[2] = {
			{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE, 0, NVR_EXT_VIEW_2D, FALSE, 0 },
			{ 0, 0, NVR_EXT_BIND_SAMPLER, 0, NVR_EXT_VIEW_2D, FALSE, 4 },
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
		desc.Blend = which == 0 ? NVR_EXT_BLEND_MULTIPLY : NVR_EXT_BLEND_NONE;
		desc.ColorWriteMask = which == 2 ? 0u : 0x1u;	// red only: the sun's shadow; green (the lamps) untouched. DebugView 4: all
		desc.pDebugName = which == 0 ? "RtSunCombine (multiply)" : which == 1 ? "RtSunCombine (write)" : "RtSunCombine (debug grey)";
		if (FAILED(ext->CreateGraphicsPipeline(&desc, &combine[which]))) {
			combine[which] = nullptr;
			Logger::Log("UNOFFICIAL Vegas Shaders DXVK: RT sun shadows: the combine pass could not be made (the DXVK log says why)");
		}
		return combine[which];
	}

	// UNOFFICIAL 2026-11-13 ForwardLookup: RtSunForward.frag (two sampled images, two samplers; push 16 bytes, the samplers' heap indices
	// at 4 and 8), no blending, red and green written
	ID3D9NvrExtPipeline* ForwardPipeline() {
		if (forwardTried) return forwardPipeline;
		forwardTried = true;
		std::vector<char> spirv;
		ID3D9NvrExt* ext = DxvkCompute::Extension();
		if (!ext || !DxvkCompute::LoadSpirv("RtSunForward", spirv)) return nullptr;
		NVR_EXT_BINDING_DESC bindings[4] = {
			{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE, 0, NVR_EXT_VIEW_2D, FALSE, 0 },
			{ 1, 1, NVR_EXT_BIND_SAMPLED_IMAGE, 1, NVR_EXT_VIEW_2D, FALSE, 0 },
			{ 0, 0, NVR_EXT_BIND_SAMPLER, 0, NVR_EXT_VIEW_2D, FALSE, 4 },
			{ 0, 0, NVR_EXT_BIND_SAMPLER, 1, NVR_EXT_VIEW_2D, FALSE, 8 },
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
		desc.pDebugName = "RtSunForward (pack)";
		if (FAILED(ext->CreateGraphicsPipeline(&desc, &forwardPipeline))) {
			forwardPipeline = nullptr;
			Logger::Log("[WARNING] UNOFFICIAL Vegas Shaders DXVK: RT sun shadows ForwardLookup: the pack pass could not be made (Compute\\RtSunForward.spv; the DXVK log says why): the shadow maps alone");
		}
		return forwardPipeline;
	}

	// The traced visibility (Source: what Apply would have multiplied in) and the matching view depth into TESR_RtSunForward. False: not drawn.
	bool PackForward(IDirect3DDevice9* Device, IDirect3DTexture9* Source, IDirect3DBaseTexture9* DepthOverride = nullptr) {
		IDirect3DBaseTexture9* depth = DepthOverride ? DepthOverride : Texture("TESR_DepthBuffer");
		const D3DXVECTOR4* cameraData = Constant("TESR_CameraData");
		ID3D9NvrExtPipeline* pipeline = ForwardPipeline();
		ID3D9NvrExtSampler* point = DxvkCompute::PointClamp();
		ID3D9NvrExtSampler* linear = DxvkCompute::LinearClamp();
		if (!forwardSurface || !forwardTexture || !Source || !depth || !cameraData || !pipeline || !point || !linear) return false;
		static GpuTimer timer("  RT sun shadows pack (ForwardLookup)");
		GpuProfileScope gpu(timer, Device);
		// The world's draws left the texture on a sampler stage (s15, the land s13): off the device before it is drawn into
		for (DWORD stage = 0; stage < 16; stage++) {
			IDirect3DBaseTexture9* bound = nullptr;
			if (SUCCEEDED(Device->GetTexture(stage, &bound)) && bound) {
				const bool ours = bound == forwardTexture;
				bound->Release();
				if (ours) { Device->SetTexture(stage, nullptr); TheRenderManager->renderState->NoteDeviceTexture(stage, nullptr); }
			}
		}
		struct { float farZ; UInt32 visibilitySampler, depthSampler, pad; } push = { cameraData->y, 0, 0, 0 };
		NVR_EXT_RESOURCE_BINDING bindings[4] = {};
		bindings[0].Slot = 0; bindings[0].Type = NVR_EXT_BIND_SAMPLED_IMAGE; bindings[0].pResource = Source;
		bindings[1].Slot = 1; bindings[1].Type = NVR_EXT_BIND_SAMPLED_IMAGE; bindings[1].pResource = depth;
		bindings[2].Slot = 0; bindings[2].Type = NVR_EXT_BIND_SAMPLER; bindings[2].pResource = S.halfResolution ? linear : point;	// half: bilinear up
		bindings[3].Slot = 1; bindings[3].Type = NVR_EXT_BIND_SAMPLER; bindings[3].pResource = point;
		NVR_EXT_DRAW_DESC draw = {};
		draw.pPipeline = pipeline;
		draw.TargetCount = 1;
		draw.Targets[0].pResource = forwardSurface;
		draw.BindingCount = 4;
		draw.pBindings = bindings;
		draw.pPushData = &push;
		draw.PushDataSize = sizeof(push);
		return SUCCEEDED(DxvkCompute::Extension()->Draw(&draw));
	}
}

namespace RtSunShadows {
	void Register() {
		shader = RtCore::AddShader("RtSunShadow");
		hitDebugShader = RtCore::AddShader("RtHitDebug");
		denoiseShader = RtCore::AddShader("RtShadowDenoise");	// UNOFFICIAL 2026-11-07 ShadowDenoiser
		RtCore::AddUser({ "RT sun shadows", Wants, Setup, Record });
	}

	void Apply(IDirect3DDevice9* Device) {
		const bool traced = tracedThisFrame;
		tracedThisFrame = false;
		tracedForDebug = traced;
		if (S.enabled) {	// UNOFFICIAL 2026-11-01 (core/EffectStatus.h)
			static int statusSlot = -1;
			EffectStatus::Note(statusSlot, "RT sun shadows", traced ? EffectStatus::Drawn : EffectStatus::Skipped, traced ? "traced" : "not traced this frame (helper not ready / no images)");
		}
		signalTexture = visibilityTexture;
		// Soft shadows: the jittered one-ray visibility through the shared denoiser (RtDenoise.h)
		const bool helperDenoised = denoisedInHelper;	// 2026-11-07 ShadowDenoiser: the helper denoised it already
		denoisedInHelper = false;
		if (traced && visibilityTexture && S.sunAngle > 0.0f && S.denoise && !helperDenoised) {
			const UINT w = textureWidth, h = textureHeight;	// the traced size (half with HalfResolution)
			static UINT denoisedWidth = 0, denoisedHeight = 0;
			if (!denoisedTexture || denoisedWidth != w || denoisedHeight != h) {
				denoisedWidth = w; denoisedHeight = h;
				if (denoisedSurface) { denoisedSurface->Release(); denoisedSurface = nullptr; }
				if (denoisedTexture) { denoisedTexture->Release(); denoisedTexture = nullptr; }
				Device->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_R16F, D3DPOOL_DEFAULT, &denoisedTexture, nullptr);
				if (denoisedTexture) denoisedTexture->GetSurfaceLevel(0, &denoisedSurface);
			}
			if (!denoiser) denoiser = RtDenoise::Create("RT sun shadows");
			RtDenoise::Settings settings;
			settings.Downscale = S.halfResolution ? 2 : 1;
			settings.Kernel = S.denoiseKernel;
			const bool penumbra = S.penumbra && hitThisFrame;
			if (penumbra) settings.Iterations = 0;	// 2026-10-31 Penumbra: temporal only, the spatial part is RtSunPenumbra's (sized per pixel)
			if (denoisedSurface && RtDenoise::Run(denoiser, Device, visibilityTexture, denoisedSurface, settings)) {
				signalTexture = denoisedTexture;
				if (penumbra && RunPenumbra(Device, denoisedTexture)) signalTexture = penumbraTexture;
			}
		}
		// UNOFFICIAL 2026-11-13 ForwardLookup: the visibility goes to the next frame's sun lookups (packed with this frame's depth), not into
		// the sun shadow buffer: the deferred apply would darken those pixels a second time, and their ambient and lamp light with it
		const bool forward = forwardThisFrame;
		forwardThisFrame = false;
		if (forward) {
			const UInt32 frameNow = TheFrameRateManager ? TheFrameRateManager->FrameNumber : 0;
			const bool outputsLate = RtCore::OutputsLate();
			const bool usePrev = outputsLate && prevDepthValid && prevDepthTexture && forwardPrev.valid && (frameNow - forwardPrev.frame <= 2u);
			IDirect3DBaseTexture9* curWorldDepth = (worldPrepValidThisFrame && worldDepthTexture)
				? static_cast<IDirect3DBaseTexture9*>(worldDepthTexture)
				: Texture("TESR_DepthBuffer");
			if (traced && signalTexture && PackForward(Device, signalTexture, usePrev ? static_cast<IDirect3DBaseTexture9*>(prevDepthTexture) : curWorldDepth)) {
				if (usePrev) {
					forwardTraced = forwardPrev;
				} else {
					forwardTraced = forwardPending;
					forwardTraced.frame = frameNow;
				}
				if (forwardPacks++ == 0)
					Logger::Log("UNOFFICIAL Vegas Shaders DXVK: RT sun shadows Mode 1 through the shaders' own sun lookup (ForwardLookup): the traced visibility + depth packed "
						"for the next frame's draws (%.0f%% x %.0f%% of %ux%u, depth tolerance %.3f); the deferred apply keeps the contact shadows only.",
						100.0f * forwardTraced.sx, 100.0f * forwardTraced.sy, TheRenderManager->width, TheRenderManager->height, S.forwardTolerance);
			}
			// Snapshot this frame's world-only depth + camera for next frame in case OverlapExchange leaves next frame's exchange open.
			IDirect3DBaseTexture9* curDepthBase = curWorldDepth;
			if (curDepthBase && curDepthBase->GetType() == D3DRTYPE_TEXTURE) {
				IDirect3DTexture9* curDepth = static_cast<IDirect3DTexture9*>(curDepthBase);
				D3DSURFACE_DESC dd = {};
				if (SUCCEEDED(curDepth->GetLevelDesc(0, &dd)) && dd.Width > 0 && dd.Height > 0) {
					if (!prevDepthTexture || prevDepthW != dd.Width || prevDepthH != dd.Height || prevDepthFmt != dd.Format) {
						if (prevDepthSurface) { prevDepthSurface->Release(); prevDepthSurface = nullptr; }
						if (prevDepthTexture) { prevDepthTexture->Release(); prevDepthTexture = nullptr; }
						prevDepthW = dd.Width; prevDepthH = dd.Height; prevDepthFmt = dd.Format;
						if (SUCCEEDED(Device->CreateTexture(dd.Width, dd.Height, 1, D3DUSAGE_RENDERTARGET, dd.Format, D3DPOOL_DEFAULT, &prevDepthTexture, nullptr)) && prevDepthTexture)
							prevDepthTexture->GetSurfaceLevel(0, &prevDepthSurface);
					}
					IDirect3DSurface9* srcSurf = nullptr;
					if (prevDepthSurface && SUCCEEDED(curDepth->GetSurfaceLevel(0, &srcSurf)) && srcSurf) {
						prevDepthValid = SUCCEEDED(Device->StretchRect(srcSurf, nullptr, prevDepthSurface, nullptr, D3DTEXF_POINT));
						srcSurf->Release();
					}
				}
			}
			forwardPrev = forwardPending;
			forwardPrev.frame = frameNow;
			return;
		}
		if (!traced || S.debugView == 2 || S.debugView >= 4 || !signalTexture) return;
		ShadowsExteriorEffect* shadows = TheShaderManager->Effects.ShadowsExteriors;
		IDirect3DSurface9* target = shadows->Textures.ShadowPassSurface;
		ID3D9NvrExtPipeline* pipeline = CombinePipeline(S.debugView == 1 || S.debugView == 3 ? 1 : 0);
		ID3D9NvrExtSampler* point = S.halfResolution ? DxvkCompute::LinearClamp() : DxvkCompute::PointClamp();	// half: bilinear up
		if (!pipeline || !point || !target) return;

		static GpuTimer timer("  RT sun shadows combine");
		GpuProfileScope gpu(timer, Device);
		// A pass may not draw into the device's current render target: park the device on another surface meanwhile
		IDirect3DSurface9* current = nullptr;
		Device->GetRenderTarget(0, &current);
		SunShadowsEffect* sunShadows = TheShaderManager->Effects.SunShadows;
		const bool park = current == target && sunShadows && sunShadows->scratchSurface[0];
		if (park) Device->SetRenderTarget(0, sunShadows->scratchSurface[0]);

		struct { float strength; UInt32 samplerIndex, grey, pad; } push = { S.debugView ? 1.0f : (std::min)((std::max)(S.strength, 0.0f), 1.0f), 0, 0, 0 };
		NVR_EXT_RESOURCE_BINDING bindings[2] = {};
		bindings[0].Slot = 0; bindings[0].Type = NVR_EXT_BIND_SAMPLED_IMAGE; bindings[0].pResource = signalTexture;
		bindings[1].Slot = 0; bindings[1].Type = NVR_EXT_BIND_SAMPLER; bindings[1].pResource = point;
		NVR_EXT_DRAW_DESC draw = {};
		draw.pPipeline = pipeline;
		draw.TargetCount = 1;
		draw.Targets[0].pResource = target;
		draw.BindingCount = 2;
		draw.pBindings = bindings;
		draw.pPushData = &push;
		draw.PushDataSize = sizeof(push);
		const bool drawn = SUCCEEDED(DxvkCompute::Extension()->Draw(&draw));
		if (drawn && cloudsInTrace && S.debugView == 0) cloudsAppliedFrame = TheFrameRateManager->FrameNumber + 1;	// 2026-10-30 CloudShadows

		if (park) Device->SetRenderTarget(0, current);
		if (current) current->Release();
	}

	void RenderDebug(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget) {
		const bool hitIndoors = HitView() && tracedThisFrame && !TheShaderManager->GameState.isExterior;	// no Apply indoors
		if (hitIndoors) tracedThisFrame = false;
		const bool traced = tracedForDebug || hitIndoors;
		tracedForDebug = false;
		if (!traced || S.debugView < 4 || S.debugView == 15 || (!signalTexture && !hitIndoors) || !RenderTarget) return;	// (15: the lookup's coverage view, drawn by the shaders)
		IDirect3DTexture9* backbone = S.debugView == 13 || S.debugView == 14 ? RtDenoise::Backbone() : nullptr;	// 2026-10-31 DenoiseBackbone
		if ((S.debugView == 13 || S.debugView == 14) && !backbone) return;
		ID3D9NvrExtPipeline* pipeline = CombinePipeline(2);
		ID3D9NvrExtSampler* point = S.halfResolution ? DxvkCompute::LinearClamp() : DxvkCompute::PointClamp();	// half: bilinear up
		SunShadowsEffect* sunShadows = TheShaderManager->Effects.SunShadows;
		if (!pipeline || !point || !sunShadows || !sunShadows->scratchSurface[0]) return;
		IDirect3DSurface9* current = nullptr;
		Device->GetRenderTarget(0, &current);
		Device->SetRenderTarget(0, sunShadows->scratchSurface[0]);	// a pass may not draw into the device's current target
		struct { float strength; UInt32 samplerIndex, grey, channel; } push = { 1.0f, 0, 1, S.debugView == 13 ? 1u : S.debugView == 14 ? 2u : 0u };
		NVR_EXT_RESOURCE_BINDING bindings[2] = {};
		bindings[0].Slot = 0; bindings[0].Type = NVR_EXT_BIND_SAMPLED_IMAGE;
		bindings[0].pResource = backbone ? (IUnknown*)backbone : S.debugView == 4 || S.debugView >= 11 ? (IUnknown*)signalTexture : (IUnknown*)visibilityTexture;
		bindings[1].Slot = 0; bindings[1].Type = NVR_EXT_BIND_SAMPLER; bindings[1].pResource = point;
		NVR_EXT_DRAW_DESC draw = {};
		draw.pPipeline = pipeline;
		draw.TargetCount = 1;
		draw.Targets[0].pResource = RenderTarget;
		draw.BindingCount = 2;
		draw.pBindings = bindings;
		draw.pPushData = &push;
		draw.PushDataSize = sizeof(push);
		DxvkCompute::Extension()->Draw(&draw);
		Device->SetRenderTarget(0, current);
		if (current) current->Release();
	}

	bool CloudsApplied() { return cloudsAppliedFrame == TheFrameRateManager->FrameNumber + 1; }

	// (2026-11-13: the old Mode 1 only with ForwardLookup off or without forward lookups; see ForwardActive)
	bool Replacing() { return S.enabled && S.mode == 1 && S.debugView != 2 && S.debugView < 4 && RtCore::Running() && TheShaderManager->GameState.isExterior && SunShadowsOn() && OldReplace(); }

	// UNOFFICIAL 2026-11-13 ForwardLookup (RtSunShadows.h)
	void Initialize() {
		forwardCompiled = false;
		const bool enabled = TheSettingManager->GetSettingI(kSection, "Enabled") != 0;
		ID3D9NvrExtRt* rt = nullptr;
		ID3D9NvrExt* ext = DxvkCompute::Extension();
		if (!enabled) strcpy_s(forwardWhy, "off: RT sun shadows were off at startup (the lookup is compiled into the shaders at startup)");
		else if (!TheSettingManager->GetSettingI(kSection, "ForwardLookup")) strcpy_s(forwardWhy, "off (ForwardLookup false): Mode 1 the old way, through the deferred apply");
		else if (!TheSettingManager->GetSettingI("Shaders.ShadowsExteriors.Main", "ForwardShadows"))
			strcpy_s(forwardWhy, "off: [Shaders.ShadowsExteriors.Main] ForwardShadows is off (no sun lookup in the shaders): Mode 1 the old way");
		else if (SunFadeDeferred::ForwardCrossFade())	// (2026-11-15 fd-smoothsun: not while the deferred sun pass carries the fade)
			strcpy_s(forwardWhy, "off: [Shaders.ShadowsExteriors.SunSmoothing] CrossFade is on (its constants sit where the lookup's do): Mode 1 runs as Mode 0");
		else if (!ext || FAILED(ext->QueryInterface(__uuidof(ID3D9NvrExtRt), (void**)&rt)) || !rt)
			strcpy_s(forwardWhy, "off: needs Vegas Shaders DXVK with the RT core");
		else {
			rt->Release();
			forwardCompiled = true;
			strcpy_s(forwardWhy, "the object, skin and land shaders are compiled to read the traced sun shadow (used in Mode 1 once the RT helper runs)");
		}
		if (enabled) Logger::Log("UNOFFICIAL RT sun shadows ForwardLookup: %s", forwardWhy);
	}

	bool ForwardCompiled() { return forwardCompiled; }

	// UNOFFICIAL 2026-11-16 RealSun (port of mrfury97/VegasShaders fef7c30ba F2): the traced lookup carries the sun shadow this frame
	// (Mode 1 through the shaders) and RealSun is on: ShadowsExterior's SmoothedSunDir follows the real sun. Not while the deferred renderer's
	// sun fade holds the sun in steps (SunFadeDeferred::Live: its steps and fades are built on the held sun).
	bool RealSun() { return S.realSun && S.enabled && S.mode == 1 && forwardCompiled && RtCore::Running() && TheShaderManager->GameState.isExterior && SunShadowsOn() && !SunFadeDeferred::Live(); }

	bool ForwardActive() {
		const bool mode1 = S.enabled && S.mode == 1 && RtCore::Running() && TheShaderManager->GameState.isExterior && SunShadowsOn() && !OldReplace();
		if (mode1 && !forwardCompiled) {
			static bool told = false;
			if (!told) {
				told = true;
				Logger::Log("[WARNING] UNOFFICIAL Vegas Shaders DXVK: RT sun shadows Mode 1 (replace) runs as Mode 0 (combine) this session: the shaders do not hold the "
					"traced lookup (%s). With RT sun shadows on, restart the game once.", forwardWhy);
			}
		}
		return mode1 && forwardCompiled && forwardTexture && (S.debugView == 0 || S.debugView == 15);
	}

	bool WantsShadowBuffer() {
		return S.enabled && RtCore::Running() && TheShaderManager->GameState.isExterior && SunShadowsOn() && !ForwardActive();
	}

	void RegisterForwardTexture() {
		if (!forwardCompiled || forwardTexture) return;
		TheTextureManager->InitTexture("TESR_RtSunForward", &forwardTexture, &forwardSurface, TheRenderManager->width, TheRenderManager->height, D3DFMT_G16R16F);
		if (forwardSurface) TheRenderManager->device->ColorFill(forwardSurface, NULL, 0);
		else {
			forwardCompiled = false;	// (shaders already built with the lookup keep its constants at 0: the cascades)
			strcpy_s(forwardWhy, "off: the lookup's texture could not be made");
			Logger::Log("[WARNING] UNOFFICIAL RT sun shadows ForwardLookup: %s", forwardWhy);
		}
	}

	D3DXVECTOR4* ForwardConstant(int Index) { return &forwardConstants[Index & 3]; }

	// This frame's constants: a camera-relative point of this frame -> the last traced frame's texture uv x w, and its view depth there.
	// As RtLampShadows::Aim: the traced frame's eye is that frame's CameraPosition; its texel at uv shows the ray through uv + jitter,
	// and with RenderScale < 1 the frame is the top-left sx x sy part of the texture: texture uv = s (screen uv - jitter).
	void UpdateForward(bool Exterior, bool LookupsRun) {
		for (D3DXVECTOR4& v : forwardConstants) v = D3DXVECTOR4(0.0f, 0.0f, 0.0f, 0.0f);
		if (!forwardCompiled) return;
		if (!forwardTexture) RegisterForwardTexture();
		ReadSettings();
		const UInt32 now = TheFrameRateManager ? TheFrameRateManager->FrameNumber : 0;
		if (!Exterior || !LookupsRun || !ForwardActive() || !forwardTraced.valid || now - forwardTraced.frame > 2u) return;
		const ForwardCamera& t = forwardTraced;
		const D3DXMATRIX& v = t.view;
		const D3DXVECTOR3 right(v._11, v._21, v._31), up(v._12, v._22, v._32), forward(v._13, v._23, v._33);
		const D3DXVECTOR4& camera = TheRenderManager->CameraPosition;
		const D3DXVECTOR3 d(camera.x - t.location.x, camera.y - t.location.y, camera.z - t.location.z);
		const float dr = D3DXVec3Dot(&d, &right), du = D3DXVec3Dot(&d, &up), df = D3DXVec3Dot(&d, &forward);
		const float ax = 0.5f * t.p11, bx = 0.5f - t.jx, ay = -0.5f * t.p22, by = 0.5f - t.jy;
		forwardConstants[0] = D3DXVECTOR4(t.sx * (ax * right.x + bx * forward.x), t.sx * (ax * right.y + bx * forward.y), t.sx * (ax * right.z + bx * forward.z), t.sx * (ax * dr + bx * df));
		forwardConstants[1] = D3DXVECTOR4(t.sy * (ay * up.x + by * forward.x), t.sy * (ay * up.y + by * forward.y), t.sy * (ay * up.z + by * forward.z), t.sy * (ay * du + by * df));
		forwardConstants[2] = D3DXVECTOR4(forward.x, forward.y, forward.z, df);
		forwardConstants[3] = D3DXVECTOR4(S.range, S.debugView == 15 ? -S.forwardTolerance : S.forwardTolerance, t.sx, t.sy);
		forwardReads++;
	}

	// UNOFFICIAL 2026-11-01 (the REPORT block's ray tracing line)
	std::string StatusText() {
		if (!S.enabled) return "RT sun shadows off ([Shaders.ShadowsExteriors.RT] Enabled false): the cascades alone";
		const unsigned frame = TheFrameRateManager ? TheFrameRateManager->FrameNumber : 0;
		char t[640];	// 2026-11-17: was 400 with sprintf_s; the text reaches 400 once the frame counters have six digits, and sprintf_s ends the game
		_snprintf_s(t, sizeof(t), _TRUNCATE, "RT sun shadows on, Mode %d (%s)%s | %s | traced %ux%u, frames traced %u, last traced frame f%u%s | Range %.0f, SunAngle %.2f, Denoise %s, HalfResolution %s, "
			"DebugView %d (1 traced alone, 2 traced not applied, 4 traced visibility as grey: white = the sun reaches the pixel, black = blocked)",
			S.mode, S.mode == 1 ? "replace: the cascades off inside Range, the traced visibility alone" : "combine: the traced visibility multiplied into the cascades",
			Replacing() ? ", replacing now" : "", !RtCore::Running() ? "the RT core is not running: the cascades alone" : !TheShaderManager->GameState.isExterior ? "indoors: not traced" : "the core runs",
			textureWidth, textureHeight, frames, lastTracedFrame == 0xFFFFFFFF ? 0u : lastTracedFrame, lastTracedFrame == frame ? " (this frame)" : "", S.range, S.sunAngle,
			S.denoise ? "on" : "off", S.halfResolution ? "on" : "off", S.debugView);
		std::string text = t;
		// UNOFFICIAL 2026-11-13 ForwardLookup
		if (S.mode == 1) {
			char f[360];
			sprintf_s(f, " | ForwardLookup %s: %s; frames packed %u, frames read by the shaders %u", S.forwardLookup ? "on" : "off",
				ForwardActive() ? "Mode 1 runs through the shaders' own sun lookup (traced where last frame's trace saw the point, else the shadow maps)" :
				Replacing() ? "Mode 1 the old way (the deferred apply)" : forwardWhy, forwardPacks, forwardReads);
			text += f;
		}
		return text;
	}
	IDirect3DSurface9* VisibilitySurface() { return lastTracedFrame != 0xFFFFFFFF ? visibilitySurface : nullptr; }

	float ReplaceRange() {
		replaceConstant.x = Replacing() ? S.range : 0.0f;
		return replaceConstant.x;
	}

	D3DXVECTOR4* ReplaceConstant() { return &replaceConstant; }

	bool HelperDenoisedThisFrame() {
		const UInt32 frameNow = TheFrameRateManager ? TheFrameRateManager->FrameNumber : 0;
		return denoisedInHelper && lastTracedFrame == frameNow;
	}

	void ReleaseResources() {
		if (TheTextureManager) {
			if (visibilityTexture || visibilitySurface) TheTextureManager->ForgetTarget("TESR_RtSunShadow", visibilityTexture, visibilitySurface);
			if (hitTexture || hitSurface) TheTextureManager->ForgetTarget("TESR_RtSunBlocker", hitTexture, hitSurface);
			if (forwardTexture || forwardSurface) TheTextureManager->ForgetTarget("TESR_RtSunForward", forwardTexture, forwardSurface);
		}
		DxvkCompute::Drop(visibilitySurface); DxvkCompute::Drop(visibilityTexture);
		DxvkCompute::Drop(hitSurface); DxvkCompute::Drop(hitTexture);
		DxvkCompute::Drop(forwardSurface); DxvkCompute::Drop(forwardTexture);
		textureWidth = textureHeight = 0;
		DxvkCompute::Drop(denoisedSurface);
		DxvkCompute::Drop(denoisedTexture);
		signalTexture = nullptr;	// borrowed alias to visibilityTexture or denoisedTexture
		DxvkCompute::Drop(penumbraSurface);
		DxvkCompute::Drop(penumbraTexture);
		DxvkCompute::Drop(penumbraPipeline);
		penumbraTried = false;
		DxvkCompute::Drop(prevDepthSurface);
		DxvkCompute::Drop(prevDepthTexture);
		prevDepthW = prevDepthH = 0;
		prevDepthFmt = D3DFMT_UNKNOWN;
		prevDepthValid = false;
		DxvkCompute::Drop(worldDepthSurface);
		DxvkCompute::Drop(worldDepthTexture);
		DxvkCompute::Drop(worldNormalsSurface);
		DxvkCompute::Drop(worldNormalsTexture);
		DxvkCompute::Drop(worldPrepPipeline);
		worldPrepW = worldPrepH = 0;
		worldPrepTried = false;
		worldPrepValidThisFrame = false;
		RtDenoise::Release(denoiser);
	}

	UInt32 ForwardAge() {
		if (!forwardTraced.valid) return 1u;
		const UInt32 now = TheFrameRateManager ? TheFrameRateManager->FrameNumber : 0;
		const UInt32 age = now > forwardTraced.frame ? (now - forwardTraced.frame) : 1u;
		return age > 2u ? 2u : age;
	}
}
