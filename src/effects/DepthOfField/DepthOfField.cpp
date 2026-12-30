#include <algorithm>
#include <cmath>
#include <cstring>

#include "DepthOfField.h"
#include "../../core/DxvkCompute.h"		// UNOFFICIAL 2026-10-25 (NVR DXVK)
#include "../../core/ObjectMotion.h"	// UNOFFICIAL 2026-12-03 Per-object motion vectors for temporal DoF reprojection
#include "../../core/RenderRect.h"		// UNOFFICIAL 2026-12-03 RenderScale rect for raw depth textures

void DepthOfFieldEffect::UpdateConstants() {
	if (!ModernWanted()) TheShaderManager->avglumaRequired = true;

	// the settings group for the camera that is active: vanity, first person, otherwise third person
	const ValuesStruct* view = &Settings.FirstPerson;
	if (TheCameraManager->IsVanity())
		view = &Settings.VanityView;
	else if (!TheCameraManager->IsFirstPerson())
		view = &Settings.ThirdPerson;

	const auto& game = TheShaderManager->GameState;
	const bool dialog = game.isDialog;

	// the mode can switch the effect off for the current situation
	bool suppressed = false;
	switch (view->Mode) {
	case 1: suppressed = dialog; break;
	case 2: suppressed = !dialog; break;
	case 3: case 4: suppressed = true; break;	// (2026-11-05) Oblivion's persuasion tests: New Vegas has no persuasion menu, so always off
	}
	const int active = suppressed ? 0 : (int)view->Enabled;

	Constants.Enabled = active;

	const float distantStrength = (view->DistantBlur != 0.0f && view->DistantBlurStrength > 0.0f) ? view->DistantBlurStrength : 0.0f;
	Constants.Blur = D3DXVECTOR4(distantStrength, view->DistantBlurStartRange, view->DistantBlurEndRange, view->BaseBlurRadius);
	Constants.Data = D3DXVECTOR4(view->focusDistance * active, view->Radius, view->DiameterRange, view->NearBlurCutOff);
	// UNOFFICIAL 2026-11-01 JitterFix ([Shaders.DepthOfField.Status])
	const D3DXVECTOR2 jitter = JitterFix && TheShaderManager->Effects.TAA ? TheShaderManager->Effects.TAA->PostResolveDepthJitterUV() : D3DXVECTOR2(0.0f, 0.0f);
	Constants.Jitter = D3DXVECTOR4(jitter.x, jitter.y, 0.0f, 0.0f);
}

// One camera group of the settings file. The setting named BlurFallOff feeds focusDistance.
static void ReadDofView(const char* section, DepthOfFieldEffect::ValuesStruct& out) {
	SettingManager* cfg = TheSettingManager;
	out.DistantBlur = cfg->GetSettingF(section, "DistantBlur");
	SettingManager::Configuration::ConfigNode strengthNode;
	const float strength = cfg->Config.FillNode(&strengthNode, section, "DistantBlurStrength") ? strengthNode.FloatValue : 1.0f;
	out.DistantBlurStrength = max(0.0f, min(strength, 4.0f));
	out.DistantBlurStartRange = cfg->GetSettingF(section, "DistantBlurStartRange");
	out.DistantBlurEndRange = cfg->GetSettingF(section, "DistantBlurEndRange");
	out.BaseBlurRadius = cfg->GetSettingF(section, "BaseBlurRadius");
	out.focusDistance = cfg->GetSettingF(section, "BlurFallOff");
	out.Radius = cfg->GetSettingF(section, "Radius");
	out.DiameterRange = cfg->GetSettingF(section, "DiameterRange");
	out.NearBlurCutOff = cfg->GetSettingF(section, "NearBlurCutOff");
	out.Mode = cfg->GetSettingI(section, "Mode");
	out.Enabled = cfg->GetSettingI(section, "Enabled");
}

static float ReadOptFloat(const char* section, const char* key, float fallback, float lo, float hi) {
	SettingManager::Configuration::ConfigNode node;
	const float v = TheSettingManager->Config.FillNode(&node, section, key) ? node.FloatValue : fallback;
	return std::clamp(v, lo, hi);
}

static int ReadOptInt(const char* section, const char* key, int fallback, int lo, int hi) {
	SettingManager::Configuration::ConfigNode node;
	const int v = TheSettingManager->Config.FillNode(&node, section, key) ? node.IntValue : fallback;
	return std::clamp(v, lo, hi);
}

static bool ReadOptBool(const char* section, const char* key, bool fallback) {
	SettingManager::Configuration::ConfigNode node;
	return TheSettingManager->Config.FillNode(&node, section, key) ? node.BoolValue : fallback;
}

void DepthOfFieldEffect::UpdateSettings() {
	JitterFix = ReadOptBool("Shaders.DepthOfField.Status", "JitterFix", true);
	ReadDofView("Shaders.DepthOfField.FirstPersonView", Settings.FirstPerson);
	ReadDofView("Shaders.DepthOfField.ThirdPersonView", Settings.ThirdPerson);
	ReadDofView("Shaders.DepthOfField.VanityView", Settings.VanityView);

	// UNOFFICIAL 2026-12-03: AAA Physically Based DOF ([Shaders.DepthOfField.Modern]).
	const char* mod = "Shaders.DepthOfField.Modern";
	Modern.Enabled = ReadOptBool(mod, "Enabled", true);
	Modern.Quality = ReadOptInt(mod, "Quality", 1, 0, 2);
	Modern.DynamicScaling = ReadOptBool(mod, "DynamicScaling", true);
	Modern.DynamicTargetFps = ReadOptFloat(mod, "DynamicTargetFps", 60.0f, 30.0f, 144.0f);

	Modern.FocalLength = ReadOptFloat(mod, "FocalLength", 50.0f, 18.0f, 200.0f);
	Modern.Aperture = ReadOptFloat(mod, "Aperture", 2.8f, 1.0f, 16.0f);
	Modern.SensorSize = ReadOptFloat(mod, "SensorSize", 36.0f, 8.0f, 70.0f);
	Modern.CropFactor = ReadOptFloat(mod, "CropFactor", 1.0f, 0.5f, 3.0f);
	Modern.LensBreathing = ReadOptFloat(mod, "LensBreathing", 0.15f, 0.0f, 1.0f);
	Modern.MaxBlur = ReadOptFloat(mod, "MaxBlur", 16.0f, 4.0f, 40.0f);
	Modern.FocusSpeed = ReadOptFloat(mod, "FocusSpeed", 0.35f, 0.02f, 2.0f);
	Modern.FocusDeadband = ReadOptFloat(mod, "FocusDeadband", 0.015f, 0.0f, 0.15f);
	Modern.ManualFocus = ReadOptFloat(mod, "ManualFocus", 0.0f, 0.0f, 500.0f);
	Modern.NearBlur = ReadOptFloat(mod, "NearBlur", 0.65f, 0.0f, 2.0f);
	Modern.FarBlur = ReadOptFloat(mod, "FarBlur", 1.0f, 0.0f, 2.0f);

	const int blades = ReadOptInt(mod, "BokehBlades", 6, 0, 9);
	Modern.BokehBlades = (blades == 0) ? 0 : std::clamp(blades, 5, 9);
	Modern.BladeCurvature = ReadOptFloat(mod, "BladeCurvature", 0.25f, 0.0f, 1.0f);
	Modern.ApertureRotation = ReadOptFloat(mod, "ApertureRotation", 0.0f, -180.0f, 180.0f);
	Modern.AnamorphicSqueeze = ReadOptFloat(mod, "AnamorphicSqueeze", 1.0f, 1.0f, 2.0f);
	Modern.CatEye = ReadOptFloat(mod, "CatEye", 0.35f, 0.0f, 1.0f);
	Modern.PupilClipping = ReadOptFloat(mod, "PupilClipping", 0.35f, 0.0f, 1.0f);
	Modern.OpticalVignetting = ReadOptFloat(mod, "OpticalVignetting", 0.15f, 0.0f, 1.0f);
	Modern.SphericalAberration = ReadOptFloat(mod, "SphericalAberration", 0.20f, -1.0f, 1.0f);
	Modern.ChromaticAberration = ReadOptFloat(mod, "ChromaticAberration", 0.25f, 0.0f, 1.0f);
	Modern.OnionRing = ReadOptFloat(mod, "OnionRing", 0.20f, 0.0f, 1.0f);
	Modern.BokehDistortion = ReadOptFloat(mod, "BokehDistortion", 0.0f, -0.5f, 0.5f);

	Modern.BokehHighlight = ReadOptFloat(mod, "BokehHighlight", 0.85f, 0.0f, 2.0f);
	Modern.ScatterEnabled = ReadOptBool(mod, "ScatterEnabled", true);
	Modern.ScatterThreshold = ReadOptFloat(mod, "ScatterThreshold", 0.95f, 0.4f, 4.0f);
	Modern.ScatterIntensity = ReadOptFloat(mod, "ScatterIntensity", 1.0f, 0.0f, 3.0f);
	Modern.ScatterMaxSprites = ReadOptInt(mod, "ScatterMaxSprites", 8192, 256, 16384);
	Modern.Diffraction = ReadOptFloat(mod, "Diffraction", 0.20f, 0.0f, 1.0f);
	Modern.TemporalStability = ReadOptFloat(mod, "TemporalStability", 0.82f, 0.0f, 0.95f);

	Modern.WeaponBlur = ReadOptFloat(mod, "WeaponBlur", 0.0f, 0.0f, 1.0f);
	Modern.AdsWeaponBlur = ReadOptFloat(mod, "AdsWeaponBlur", 0.55f, 0.0f, 1.0f);
	Modern.AdsClearRadius = ReadOptFloat(mod, "AdsClearRadius", 0.14f, 0.05f, 0.35f);
	Modern.AdsApertureScale = ReadOptFloat(mod, "AdsApertureScale", 0.75f, 0.35f, 2.0f);
	Modern.PipBoyBlur = ReadOptFloat(mod, "PipBoyBlur", 1.0f, 0.0f, 2.0f);
	Modern.PipBoyFocus = ReadOptFloat(mod, "PipBoyFocus", 0.55f, 0.25f, 2.0f);
	Modern.DialogueAperture = ReadOptFloat(mod, "DialogueAperture", 2.0f, 1.0f, 16.0f);
	Modern.DebugView = ReadOptInt(mod, "DebugView", 0, 0, 12);

	// UNOFFICIAL 2026-10-26 (NVR DXVK, fork-only): see DepthOfField.h BokehStruct.
	Bokeh.Bokeh = TheSettingManager->GetSettingI("Shaders.DepthOfField.Bokeh", "Bokeh") != 0;
	Bokeh.BokehShape = TheSettingManager->GetSettingI("Shaders.DepthOfField.Bokeh", "BokehShape");
	if (Bokeh.BokehShape != 0) Bokeh.BokehShape = max(5, min(Bokeh.BokehShape, 8));
	Bokeh.BokehThreshold = max(0.0f, min(TheSettingManager->GetSettingF("Shaders.DepthOfField.Bokeh", "BokehThreshold"), 0.99f));
	Bokeh.BokehIntensity = max(0.0f, min(TheSettingManager->GetSettingF("Shaders.DepthOfField.Bokeh", "BokehIntensity"), 10.0f));
	Bokeh.BokehSize = max(1.0f, min(TheSettingManager->GetSettingF("Shaders.DepthOfField.Bokeh", "BokehSize"), 64.0f));
	Bokeh.BokehRotation = TheSettingManager->GetSettingF("Shaders.DepthOfField.Bokeh", "BokehRotation");
	Bokeh.BokehMaxSprites = max(256, min(TheSettingManager->GetSettingI("Shaders.DepthOfField.Bokeh", "BokehMaxSprites"), 16384));
}

bool DepthOfFieldEffect::PipBoyDofActive() const {
	if (!Modern.Enabled || pbrFailed || Modern.PipBoyBlur <= 0.001f ||
		!DxvkCompute::Available() || DxvkCompute::KeptOnD3D9(Name)) return false;
	const bool pipOpen = TheShaderManager->GameState.PipBoyIsOn || (InterfaceManager && InterfaceManager->IsPipBoyOpen());
	return pipOpen || pbrPipBoyBlend > 0.005f;
}

bool DepthOfFieldEffect::ModernWanted() const {
	return Modern.Enabled && !pbrFailed && DxvkCompute::Available() && !DxvkCompute::KeptOnD3D9(Name) &&
		(Constants.Enabled || PipBoyDofActive());
}

void DepthOfFieldEffect::ModernRelease() {
	DxvkCompute::Drop(pbrFocusPipe);
	DxvkCompute::Drop(pbrPrefilterPipe);
	DxvkCompute::Drop(pbrTilePipe);
	DxvkCompute::Drop(pbrScatterPipe);
	DxvkCompute::Drop(pbrGatherPipe);
	DxvkCompute::Drop(pbrTemporalPipe);
	DxvkCompute::Drop(pbrCombinePipe);
	DxvkCompute::Drop(pbrGeomExt);
	DxvkCompute::Drop(pbrSceneExt);

	DxvkCompute::Drop(pbrUbo);
	DxvkCompute::Drop(pbrFocusBuf);
	DxvkCompute::Drop(pbrIndirectBuf);
	DxvkCompute::Drop(pbrSpriteBuf);

	DxvkCompute::Drop(pbrPrefilterSurf); DxvkCompute::Drop(pbrPrefilterTex);
	DxvkCompute::Drop(pbrCoCDepthSurf);  DxvkCompute::Drop(pbrCoCDepthTex);
	DxvkCompute::Drop(pbrHlMaskSurf);    DxvkCompute::Drop(pbrHlMaskTex);
	DxvkCompute::Drop(pbrScatterSurf);   DxvkCompute::Drop(pbrScatterTex);
	DxvkCompute::Drop(pbrGatherFarSurf); DxvkCompute::Drop(pbrGatherFarTex);
	DxvkCompute::Drop(pbrGatherNearSurf);DxvkCompute::Drop(pbrGatherNearTex);
	for (int i = 0; i < 2; i++) {
		DxvkCompute::Drop(pbrTileSurf[i]);     DxvkCompute::Drop(pbrTileTex[i]);
		DxvkCompute::Drop(pbrHistFarSurf[i]);  DxvkCompute::Drop(pbrHistFarTex[i]);
		DxvkCompute::Drop(pbrHistNearSurf[i]); DxvkCompute::Drop(pbrHistNearTex[i]);
		DxvkCompute::Drop(pbrHistMetaSurf[i]); DxvkCompute::Drop(pbrHistMetaTex[i]);
	}
	pbrHalfW = pbrHalfH = pbrTileW = pbrTileH = pbrSpriteCap = 0;
	pbrPrevCamValid = false;
}

void DepthOfFieldEffect::OnDeviceLost() {
	ModernRelease();
	pbrTried = false;
	pbrLastFrame = 0;
	pbrLastTime = -1.0;
	BokehRelease();
	bokehTried = false;
}

namespace {
	// Matches DepthOfFieldPbr.glsl PbrDofUniforms (set = 2, binding = 0, std140) byte-for-byte.
	struct PbrDofUniforms {
		D3DXMATRIX  viewTransform;       // 0
		D3DXMATRIX  projTransform;       // 64
		D3DXMATRIX  prevViewTransform;   // 128
		D3DXVECTOR4 prevProjection;      // 192
		D3DXVECTOR4 cameraDelta;         // 208
		D3DXVECTOR4 res;                 // 224
		D3DXVECTOR4 halfRes;             // 240
		D3DXVECTOR4 tileRes;             // 256
		D3DXVECTOR4 lens;                // 272
		D3DXVECTOR4 focus;               // 288
		D3DXVECTOR4 depthCfg;            // 304
		D3DXVECTOR4 jitter;              // 320
		D3DXVECTOR4 weapon;              // 336
		D3DXVECTOR4 pipboy;              // 352
		D3DXVECTOR4 aperture;            // 368
		D3DXVECTOR4 optics;              // 384
		D3DXVECTOR4 aberrations;         // 400
		D3DXVECTOR4 hdr;                 // 416
		D3DXVECTOR4 quality;             // 432
		D3DXVECTOR4 distant;             // 448
		D3DXVECTOR4 worldRect;           // 464
	};
	static_assert(sizeof(PbrDofUniforms) == 480, "PbrDofUniforms must match DepthOfFieldPbr.glsl (480 bytes)");

	// Compact 32-byte push block matching DepthOfFieldPbr.glsl PbrDofPush.
	struct PbrDofPush {
		UInt32 linearIdx;   // 0
		UInt32 pointIdx;    // 4
		UInt32 passMode;    // 8
		UInt32 flags;       // 12
		UInt32 dimX;        // 16
		UInt32 dimY;        // 20
		float  aux0;        // 24
		float  aux1;        // 28
	};
	static_assert(sizeof(PbrDofPush) == 32, "PbrDofPush must match DepthOfFieldPbr.glsl (32 bytes)");

	constexpr UINT kPbrFocusBufBytes  = 32; // PbrFocusData (8 floats)
	constexpr UINT kPbrSpriteBytes    = 48; // PbrBokehSprite (12 floats)
	constexpr UINT kPbrIndirectBytes  = 16; // VkDrawIndirectCommand (4 uints)

	// Buffer slot family (shared across UBO + SSBO)
	constexpr UINT kBufUbo      = 0;
	constexpr UINT kBufFocus    = 1;
	constexpr UINT kBufIndirect = 2;
	constexpr UINT kBufSprites  = 3;

	static bool MakeRT(UINT w, UINT h, D3DFORMAT fmt, IDirect3DTexture9*& tex, IDirect3DSurface9*& surf) {
		if (FAILED(TheRenderManager->device->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, fmt, D3DPOOL_DEFAULT, &tex, NULL))) {
			tex = nullptr; surf = nullptr; return false;
		}
		if (FAILED(tex->GetSurfaceLevel(0, &surf))) {
			tex->Release(); tex = nullptr; surf = nullptr; return false;
		}
		return true;
	}
}

bool DepthOfFieldEffect::ModernReady() {
	const UINT halfW = (TheRenderManager->width + 1) / 2;
	const UINT halfH = (TheRenderManager->height + 1) / 2;
	const UINT tileW = (halfW + 7) / 8;
	const UINT tileH = (halfH + 7) / 8;
	if (!halfW || !halfH || !tileW || !tileH) return false;

	// Cinematic preset raises effective sprite capacity up to at least 12288 (bounded to 16384).
	const UINT wantSprites = (UINT)std::clamp(
		(Modern.Quality >= 2) ? (std::max)(Modern.ScatterMaxSprites, 12288) : Modern.ScatterMaxSprites,
		256, 16384);

	auto makeTargets = [&]() -> bool {
		bool ok = true;
		ok = ok && MakeRT(halfW, halfH, D3DFMT_A16B16G16R16F, pbrPrefilterTex,  pbrPrefilterSurf);
		ok = ok && MakeRT(halfW, halfH, D3DFMT_A16B16G16R16F, pbrCoCDepthTex,   pbrCoCDepthSurf);
		ok = ok && MakeRT(halfW, halfH, D3DFMT_R16F,          pbrHlMaskTex,     pbrHlMaskSurf);
		ok = ok && MakeRT(halfW, halfH, D3DFMT_A16B16G16R16F, pbrScatterTex,    pbrScatterSurf);
		ok = ok && MakeRT(halfW, halfH, D3DFMT_A16B16G16R16F, pbrGatherFarTex,  pbrGatherFarSurf);
		ok = ok && MakeRT(halfW, halfH, D3DFMT_A16B16G16R16F, pbrGatherNearTex, pbrGatherNearSurf);
		for (int i = 0; i < 2; i++) {
			ok = ok && MakeRT(tileW, tileH, D3DFMT_A16B16G16R16F, pbrTileTex[i],     pbrTileSurf[i]);
			ok = ok && MakeRT(halfW, halfH, D3DFMT_A16B16G16R16F, pbrHistFarTex[i],  pbrHistFarSurf[i]);
			ok = ok && MakeRT(halfW, halfH, D3DFMT_A16B16G16R16F, pbrHistNearTex[i], pbrHistNearSurf[i]);
			ok = ok && MakeRT(halfW, halfH, D3DFMT_A16B16G16R16F, pbrHistMetaTex[i], pbrHistMetaSurf[i]);
		}
		pbrHalfW = halfW; pbrHalfH = halfH; pbrTileW = tileW; pbrTileH = tileH;
		return ok;
	};

	auto makeSpriteBuf = [&]() -> bool {
		DxvkCompute::Drop(pbrSpriteBuf);
		pbrSpriteBuf = DxvkCompute::CreateBufferNoFail(wantSprites * kPbrSpriteBytes,
			NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "DoF PBR HDR bokeh sprites");
		pbrSpriteCap = pbrSpriteBuf ? wantSprites : 0;
		return pbrSpriteBuf != nullptr;
	};

	if (pbrFocusPipe && pbrPrefilterPipe && pbrTilePipe && pbrGatherPipe && pbrTemporalPipe && pbrCombinePipe && pbrUbo && pbrPrefilterSurf) {
		if (wantSprites != pbrSpriteCap) {
			if (!makeSpriteBuf()) {
				ModernRelease();
				pbrFailed = true;
				return false;
			}
		}
		if (halfW == pbrHalfW && halfH == pbrHalfH) return true;
		DxvkCompute::Drop(pbrPrefilterSurf); DxvkCompute::Drop(pbrPrefilterTex);
		DxvkCompute::Drop(pbrCoCDepthSurf);  DxvkCompute::Drop(pbrCoCDepthTex);
		DxvkCompute::Drop(pbrHlMaskSurf);    DxvkCompute::Drop(pbrHlMaskTex);
		DxvkCompute::Drop(pbrScatterSurf);   DxvkCompute::Drop(pbrScatterTex);
		DxvkCompute::Drop(pbrGatherFarSurf); DxvkCompute::Drop(pbrGatherFarTex);
		DxvkCompute::Drop(pbrGatherNearSurf);DxvkCompute::Drop(pbrGatherNearTex);
		for (int i = 0; i < 2; i++) {
			DxvkCompute::Drop(pbrTileSurf[i]);     DxvkCompute::Drop(pbrTileTex[i]);
			DxvkCompute::Drop(pbrHistFarSurf[i]);  DxvkCompute::Drop(pbrHistFarTex[i]);
			DxvkCompute::Drop(pbrHistNearSurf[i]); DxvkCompute::Drop(pbrHistNearTex[i]);
			DxvkCompute::Drop(pbrHistMetaSurf[i]); DxvkCompute::Drop(pbrHistMetaTex[i]);
		}
		if (makeTargets()) { pbrLastFrame = 0; pbrPrevCamValid = false; return true; }
		ModernRelease();
		pbrFailed = true;
		Logger::Log("UNOFFICIAL DepthOfField: AAA PBR targets could not be resized (%ux%u); falling back to legacy DoF", halfW, halfH);
		return false;
	}

	if (pbrTried) return false;
	pbrTried = true;

	ID3D9NvrExt* ext = DxvkCompute::Extension();
	if (!ext) { pbrFailed = true; return false; }

	// Query optional geometry-scene interfaces for GPU-driven indirect HDR bokeh scatter.
	if (FAILED(ext->QueryInterface(__uuidof(ID3D9NvrExtGeometry), (void**)&pbrGeomExt))) pbrGeomExt = nullptr;
	if (FAILED(ext->QueryInterface(__uuidof(ID3D9NvrExtGeometryScene), (void**)&pbrSceneExt))) pbrSceneExt = nullptr;

	// Create UBO & SSBOs
	pbrUbo         = DxvkCompute::CreateBufferNoFail(sizeof(PbrDofUniforms), NVR_EXT_BUFFER_UNIFORM | NVR_EXT_BUFFER_TRANSFER_DST, "DoF PBR UBO");
	pbrFocusBuf    = DxvkCompute::CreateBufferNoFail(kPbrFocusBufBytes, NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "DoF PBR focus state");
	pbrIndirectBuf = DxvkCompute::CreateBufferNoFail(kPbrIndirectBytes, NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_INDIRECT | NVR_EXT_BUFFER_TRANSFER_DST, "DoF PBR scatter indirect");
	if (pbrFocusBuf) ext->ClearBuffer(pbrFocusBuf, 0, kPbrFocusBufBytes, 0);
	if (pbrIndirectBuf) ext->ClearBuffer(pbrIndirectBuf, 0, kPbrIndirectBytes, 0);

	// Helper macros for clean binding declarations (Image slots = binding; Buffer slots = kBuf*)
	auto makeComp = [&](const char* name, const NVR_EXT_BINDING_DESC* b, UINT count) -> ID3D9NvrExtPipeline* {
		std::vector<char> words;
		if (!DxvkCompute::LoadSpirv(name, words)) return nullptr;
		NVR_EXT_COMPUTE_PIPELINE_DESC desc = {};
		desc.pSpirv = words.data();
		desc.SpirvSize = (UINT)words.size();
		desc.BindingCount = count;
		desc.pBindings = b;
		desc.PushConstantSize = sizeof(PbrDofPush);
		desc.UsesSamplerHeap = TRUE;
		desc.SamplerHeapSet = 0;
		desc.SamplerHeapBinding = 0;
		desc.pDebugName = name;
		ID3D9NvrExtPipeline* pipe = nullptr;
		if (FAILED(ext->CreateComputePipeline(&desc, &pipe))) return nullptr;
		return pipe;
	};

	// Pass 0: Focus compute
	const NVR_EXT_BINDING_DESC focusB[] = {
		{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE,  0,            NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 1, 1, NVR_EXT_BIND_STORAGE_BUFFER, kBufFocus,    NVR_EXT_VIEW_2D, TRUE,  0 },
		{ 1, 2, NVR_EXT_BIND_STORAGE_BUFFER, kBufIndirect, NVR_EXT_VIEW_2D, TRUE,  0 },
		{ 2, 0, NVR_EXT_BIND_UNIFORM_BUFFER, kBufUbo,      NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 0, 0, NVR_EXT_BIND_SAMPLER,        0,            NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 0, 0, NVR_EXT_BIND_SAMPLER,        1,            NVR_EXT_VIEW_2D, FALSE, 4 },
	};
	pbrFocusPipe = makeComp("DepthOfFieldPbrFocus", focusB, _countof(focusB));

	// Pass 1: Prefilter + CoC + Highlight Extraction compute
	const NVR_EXT_BINDING_DESC preB[] = {
		{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE,  0,            NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 1, 1, NVR_EXT_BIND_SAMPLED_IMAGE,  1,            NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 1, 2, NVR_EXT_BIND_SAMPLED_IMAGE,  2,            NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 1, 3, NVR_EXT_BIND_STORAGE_BUFFER, kBufFocus,    NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 1, 4, NVR_EXT_BIND_STORAGE_IMAGE,  4,            NVR_EXT_VIEW_2D, TRUE,  0 },
		{ 1, 5, NVR_EXT_BIND_STORAGE_IMAGE,  5,            NVR_EXT_VIEW_2D, TRUE,  0 },
		{ 1, 6, NVR_EXT_BIND_STORAGE_IMAGE,  6,            NVR_EXT_VIEW_2D, TRUE,  0 },
		{ 1, 7, NVR_EXT_BIND_STORAGE_BUFFER, kBufIndirect, NVR_EXT_VIEW_2D, TRUE,  0 },
		{ 1, 8, NVR_EXT_BIND_STORAGE_BUFFER, kBufSprites,  NVR_EXT_VIEW_2D, TRUE,  0 },
		{ 2, 0, NVR_EXT_BIND_UNIFORM_BUFFER, kBufUbo,      NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 0, 0, NVR_EXT_BIND_SAMPLER,        0,            NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 0, 0, NVR_EXT_BIND_SAMPLER,        1,            NVR_EXT_VIEW_2D, FALSE, 4 },
	};
	pbrPrefilterPipe = makeComp("DepthOfFieldPbrPrefilter", preB, _countof(preB));

	// Pass 2: Tile classification & dilation compute
	const NVR_EXT_BINDING_DESC tileB[] = {
		{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE,  0,       NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 1, 1, NVR_EXT_BIND_STORAGE_IMAGE,  1,       NVR_EXT_VIEW_2D, TRUE,  0 },
		{ 2, 0, NVR_EXT_BIND_UNIFORM_BUFFER, kBufUbo, NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 0, 0, NVR_EXT_BIND_SAMPLER,        0,       NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 0, 0, NVR_EXT_BIND_SAMPLER,        1,       NVR_EXT_VIEW_2D, FALSE, 4 },
	};
	pbrTilePipe = makeComp("DepthOfFieldPbrTile", tileB, _countof(tileB));

	// Pass 3 (optional if GeometryScene present): GPU-driven indirect HDR scatter geometry pipeline
	if (pbrGeomExt && pbrSceneExt) {
		std::vector<char> vs, fs;
		if (DxvkCompute::LoadSpirv("DepthOfFieldPbrScatterVS", vs) && DxvkCompute::LoadSpirv("DepthOfFieldPbrScatterFS", fs)) {
			const NVR_EXT_BINDING_DESC vsB[] = {
				{ 0, 1, NVR_EXT_BIND_STORAGE_BUFFER, kBufSprites, NVR_EXT_VIEW_2D, FALSE, 0 },
				{ 0, 2, NVR_EXT_BIND_UNIFORM_BUFFER, kBufUbo,     NVR_EXT_VIEW_2D, FALSE, 0 },
			};
			const NVR_EXT_BINDING_DESC fsB[] = {
				{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE,  0,       NVR_EXT_VIEW_2D, FALSE, 0 },
				{ 2, 0, NVR_EXT_BIND_UNIFORM_BUFFER, kBufUbo, NVR_EXT_VIEW_2D, FALSE, 0 },
				{ 0, 0, NVR_EXT_BIND_SAMPLER,        0,       NVR_EXT_VIEW_2D, FALSE, 0 },
				{ 0, 0, NVR_EXT_BIND_SAMPLER,        1,       NVR_EXT_VIEW_2D, FALSE, 4 },
			};
			NVR_EXT_GEOMETRY_PIPELINE_DESC gd = {};
			gd.Graphics.pVertexSpirv = vs.data();
			gd.Graphics.VertexSpirvSize = (UINT)vs.size();
			gd.Graphics.pFragmentSpirv = fs.data();
			gd.Graphics.FragmentSpirvSize = (UINT)fs.size();
			gd.Graphics.BindingCount = _countof(fsB);
			gd.Graphics.pBindings = fsB;
			gd.Graphics.PushConstantSize = sizeof(PbrDofPush);
			gd.Graphics.UsesSamplerHeap = TRUE;
			gd.Graphics.SamplerHeapSet = 0;
			gd.Graphics.SamplerHeapBinding = 0;
			gd.Graphics.ColorTargetCount = 1;
			gd.Graphics.Blend = NVR_EXT_BLEND_ADD;
			gd.Graphics.pDebugName = "DepthOfFieldPbrScatter";
			gd.VertexBindingCount = _countof(vsB);
			gd.pVertexBindings = vsB;
			if (FAILED(pbrGeomExt->CreateGeometryPipeline(&gd, &pbrScatterPipe))) pbrScatterPipe = nullptr;
		}
	}

	// Pass 4: Adaptive separated near/far aperture gather compute
	const NVR_EXT_BINDING_DESC gatherB[] = {
		{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE,  0,       NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 1, 1, NVR_EXT_BIND_SAMPLED_IMAGE,  1,       NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 1, 2, NVR_EXT_BIND_SAMPLED_IMAGE,  2,       NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 1, 3, NVR_EXT_BIND_STORAGE_IMAGE,  3,       NVR_EXT_VIEW_2D, TRUE,  0 },
		{ 1, 4, NVR_EXT_BIND_STORAGE_IMAGE,  4,       NVR_EXT_VIEW_2D, TRUE,  0 },
		{ 2, 0, NVR_EXT_BIND_UNIFORM_BUFFER, kBufUbo, NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 0, 0, NVR_EXT_BIND_SAMPLER,        0,       NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 0, 0, NVR_EXT_BIND_SAMPLER,        1,       NVR_EXT_VIEW_2D, FALSE, 4 },
	};
	pbrGatherPipe = makeComp("DepthOfFieldPbrGather", gatherB, _countof(gatherB));

	// Pass 5: Tent flood-fill + motion-reprojected temporal accumulation compute
	const NVR_EXT_BINDING_DESC tempB[] = {
		{ 1, 0,  NVR_EXT_BIND_SAMPLED_IMAGE,  0,         NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 1, 1,  NVR_EXT_BIND_SAMPLED_IMAGE,  1,         NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 1, 2,  NVR_EXT_BIND_SAMPLED_IMAGE,  2,         NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 1, 3,  NVR_EXT_BIND_SAMPLED_IMAGE,  3,         NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 1, 4,  NVR_EXT_BIND_SAMPLED_IMAGE,  4,         NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 1, 5,  NVR_EXT_BIND_SAMPLED_IMAGE,  5,         NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 1, 6,  NVR_EXT_BIND_SAMPLED_IMAGE,  6,         NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 1, 7,  NVR_EXT_BIND_SAMPLED_IMAGE,  7,         NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 1, 8,  NVR_EXT_BIND_STORAGE_BUFFER, kBufFocus, NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 1, 9,  NVR_EXT_BIND_STORAGE_IMAGE,  9,         NVR_EXT_VIEW_2D, TRUE,  0 },
		{ 1, 10, NVR_EXT_BIND_STORAGE_IMAGE,  10,        NVR_EXT_VIEW_2D, TRUE,  0 },
		{ 1, 11, NVR_EXT_BIND_STORAGE_IMAGE,  11,        NVR_EXT_VIEW_2D, TRUE,  0 },
		{ 2, 0,  NVR_EXT_BIND_UNIFORM_BUFFER, kBufUbo,   NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 0, 0,  NVR_EXT_BIND_SAMPLER,        0,         NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 0, 0,  NVR_EXT_BIND_SAMPLER,        1,         NVR_EXT_VIEW_2D, FALSE, 4 },
	};
	pbrTemporalPipe = makeComp("DepthOfFieldPbrTemporal", tempB, _countof(tempB));

	// Pass 6: Full-resolution hybrid composite + 12 debug visualization modes graphics pass
	const NVR_EXT_BINDING_DESC combB[] = {
		{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE,  0,         NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 1, 1, NVR_EXT_BIND_SAMPLED_IMAGE,  1,         NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 1, 2, NVR_EXT_BIND_SAMPLED_IMAGE,  2,         NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 1, 3, NVR_EXT_BIND_SAMPLED_IMAGE,  3,         NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 1, 4, NVR_EXT_BIND_SAMPLED_IMAGE,  4,         NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 1, 5, NVR_EXT_BIND_SAMPLED_IMAGE,  5,         NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 1, 6, NVR_EXT_BIND_SAMPLED_IMAGE,  6,         NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 1, 7, NVR_EXT_BIND_SAMPLED_IMAGE,  7,         NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 1, 8, NVR_EXT_BIND_SAMPLED_IMAGE,  8,         NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 1, 9, NVR_EXT_BIND_STORAGE_BUFFER, kBufFocus, NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 2, 0, NVR_EXT_BIND_UNIFORM_BUFFER, kBufUbo,   NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 0, 0, NVR_EXT_BIND_SAMPLER,        0,         NVR_EXT_VIEW_2D, FALSE, 0 },
		{ 0, 0, NVR_EXT_BIND_SAMPLER,        1,         NVR_EXT_VIEW_2D, FALSE, 4 },
	};
	pbrCombinePipe = DxvkCompute::CreateGraphicsPipeline("DepthOfFieldPbrCombine", combB, _countof(combB), sizeof(PbrDofPush), true, 1, NVR_EXT_BLEND_NONE, false);

	if (!pbrFocusPipe || !pbrPrefilterPipe || !pbrTilePipe || !pbrGatherPipe || !pbrTemporalPipe || !pbrCombinePipe ||
		!pbrUbo || !pbrFocusBuf || !pbrIndirectBuf || !makeSpriteBuf() || !makeTargets()) {
		ModernRelease();
		pbrFailed = true;
		Logger::Log("UNOFFICIAL DepthOfField: AAA PBR Vulkan pipeline unavailable (missing Compute\\DepthOfFieldPbr*.spv or DXVK fork); using legacy DoF");
		return false;
	}
	return true;
}

bool DepthOfFieldEffect::RenderModernPbr(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget, IDirect3DSurface9* RenderedSurface) {
	if (!ModernReady()) return false;
	ID3D9NvrExt* ext = DxvkCompute::Extension();
	ID3D9NvrExtSampler* linearS = DxvkCompute::LinearClamp();
	ID3D9NvrExtSampler* pointS  = DxvkCompute::PointClamp();
	IDirect3DBaseTexture9* sourceTex     = TheTextureManager->RenderedTexture;
	IDirect3DBaseTexture9* combinedDepth = TheShaderManager->Effects.CombineDepth ? TheShaderManager->Effects.CombineDepth->Textures.CombinedDepthTexture : nullptr;
	IDirect3DBaseTexture9* worldDepth    = TheTextureManager->DepthTexture;
	IDirect3DBaseTexture9* vmDepth       = TheTextureManager->DepthTextureViewModel;
	if (!ext || !linearS || !pointS || !sourceTex || !combinedDepth || !worldDepth || !vmDepth) return false;

	const UINT nowFrame = TheFrameRateManager->FrameNumber;
	const double nowTime = TheFrameRateManager->Time;
	const float dt = (pbrLastTime >= 0.0) ? std::clamp((float)(nowTime - pbrLastTime), 0.001f, 0.25f) : 0.016f;
	const bool resetFocus = (pbrLastFrame == 0) || (nowFrame - pbrLastFrame > 4) || TheShaderManager->GameState.isCameraCut;
	pbrLastFrame = nowFrame;
	pbrLastTime = nowTime;

	// Dynamic quality scaling driven smoothly by measured frame time vs DynamicTargetFps.
	const float frameMs = std::clamp((float)(TheFrameRateManager->ElapsedTime * 1000.0), 1.0f, 100.0f);
	pbrSmoothedFrameMs += (frameMs - pbrSmoothedFrameMs) * 0.10f;
	if (Modern.DynamicScaling) {
		const float budgetMs = 1000.0f / (std::max)(Modern.DynamicTargetFps, 30.0f);
		const float targetScale = (pbrSmoothedFrameMs > budgetMs * 1.10f)
			? std::clamp(budgetMs / pbrSmoothedFrameMs, 0.50f, 1.0f)
			: 1.0f;
		pbrDynamicScale += (targetScale - pbrDynamicScale) * 0.06f;
		pbrDynamicScale = std::clamp(pbrDynamicScale, 0.50f, 1.0f);
	} else {
		pbrDynamicScale = 1.0f;
	}

	// Track ADS blend with recoil hold (so firing while aiming doesn't pop weapon DOF off).
	const bool firstPerson = TheCameraManager->IsFirstPerson() && !TheCameraManager->IsVanity();
	const bool rawAiming = firstPerson && Player && Player->process && Player->IsAiming();
	if (rawAiming) pbrAimHoldUntil = nowTime + 0.18;
	const bool aiming = rawAiming || (firstPerson && nowTime < pbrAimHoldUntil);
	const float adsTarget = aiming ? 1.0f : 0.0f;
	pbrAdsBlend += (adsTarget - pbrAdsBlend) * (1.0f - expf(-dt * 12.0f));
	if (pbrAdsBlend < 0.001f && !aiming) pbrAdsBlend = 0.0f;
	if (pbrAdsBlend > 0.999f && aiming)  pbrAdsBlend = 1.0f;

	// Track Pip-Boy blend: snap to 1.0 immediately on open so vanilla paused Pip-Boy background snapshot
	// captures full background bokeh on frame 0; ease smoothly back to 0 when closing.
	const float prevPipBlend = pbrPipBoyBlend;
	const bool pipOpen = (TheShaderManager->GameState.PipBoyIsOn || (InterfaceManager && InterfaceManager->IsPipBoyOpen())) && Modern.PipBoyBlur > 0.001f;
	if (pipOpen) pbrPipBoyBlend = 1.0f;
	else {
		pbrPipBoyBlend *= expf(-dt * 10.0f);
		if (pbrPipBoyBlend < 0.002f) pbrPipBoyBlend = 0.0f;
	}
	const bool pipTransition = fabsf(pbrPipBoyBlend - prevPipBlend) > 0.25f;

	const bool inDialog = TheShaderManager->GameState.isDialog;
	float effAperture = inDialog ? Modern.DialogueAperture : Modern.Aperture;
	if (!inDialog && pbrAdsBlend > 0.001f) effAperture *= (1.0f + (Modern.AdsApertureScale - 1.0f) * pbrAdsBlend);
	effAperture = std::clamp(effAperture, 0.7f, 22.0f);

	const float fullW = (float)TheRenderManager->width;
	const float fullH = (float)TheRenderManager->height;
	const float maxCoCScaled = Modern.MaxBlur * (fullH / 1080.0f);
	const float focusAlpha = 1.0f - expf(-dt / (std::max)(Modern.FocusSpeed, 0.01f));
	const float vmNearZ = TheShaderManager->Effects.CombineDepth ? TheShaderManager->Effects.CombineDepth->Constants.viewNearZ : 1.0f;

	// Raw DepthTextureViewModel and ObjectMotion::Texture occupy the top-left sub-rect when RenderScale < 1.0 ran before upscale.
	// Note: TAAEffect::WorldDrawnSmall() checks Up.Active which is false post-tonemap; fall back to LastDrawnRenderSize().
	float rawScaleX = 1.0f, rawScaleY = 1.0f;
	UINT rw = 0, rh = 0; D3DXVECTOR2 dummyJitter(0.0f, 0.0f);
	if ((TAAEffect::WorldDrawnSmall(rw, rh, dummyJitter) || TAAEffect::LastDrawnRenderSize(nowFrame, rw, rh)) &&
		rw > 0 && rh > 0 && (rw < TheRenderManager->width || rh < TheRenderManager->height)) {
		rawScaleX = (float)rw / fullW;
		rawScaleY = (float)rh / fullH;
	}

	// Preset scaling: Performance disables scatter & caps temporal; High & Cinematic enable full hybrid pipeline.
	const bool scatterActive = Modern.ScatterEnabled && Modern.Quality >= 1 && pbrScatterPipe && pbrSceneExt && Modern.ScatterIntensity > 0.005f;
	const float presetTempCap = (Modern.Quality == 0) ? 0.55f : ((Modern.Quality == 1) ? 0.85f : 0.92f);
	const float effTemporal = (std::min)(Modern.TemporalStability, presetTempCap);
	const bool resetTemporal = resetFocus || !pbrPrevCamValid || pipTransition;

	const D3DXVECTOR3 curCamPos(TheRenderManager->CameraPosition.x, TheRenderManager->CameraPosition.y, TheRenderManager->CameraPosition.z);
	const D3DXVECTOR3 camDelta = pbrPrevCamValid ? (curCamPos - pbrPrevCamPos) : D3DXVECTOR3(0.0f, 0.0f, 0.0f);
	const bool objMotionOn = ObjectMotion::Ready() && !(pipOpen && !TheShaderManager->GameState.PipBoyLive);
	IDirect3DBaseTexture9* objMotionTex = objMotionOn ? static_cast<IDirect3DBaseTexture9*>(ObjectMotion::Texture) : combinedDepth;

	const bool distantOn = Constants.Blur.x > 0.001f;
	const UINT flagBits = (firstPerson ? 1u : 0u) | (distantOn ? 2u : 0u) | (resetFocus ? 4u : 0u) |
		(resetTemporal ? 8u : 0u) | (scatterActive ? 16u : 0u);

	const float effSensorMeters = (Modern.SensorSize / (std::max)(Modern.CropFactor, 0.25f)) * 0.001f;
	const float rotRad = Modern.ApertureRotation * (float)D3DX_PI / 180.0f;

	// Upload shared std140 UBO
	PbrDofUniforms ubo = {};
	ubo.viewTransform     = TheRenderManager->viewMatrix;
	ubo.projTransform     = TheRenderManager->projMatrix;
	ubo.prevViewTransform = pbrPrevCamValid ? pbrPrevView : TheRenderManager->viewMatrix;
	ubo.prevProjection    = D3DXVECTOR4(
		pbrPrevCamValid ? pbrPrevProj.x : TheRenderManager->projMatrix._11,
		pbrPrevCamValid ? pbrPrevProj.y : TheRenderManager->projMatrix._22,
		objMotionOn ? 1.0f : 0.0f,
		effTemporal);
	ubo.cameraDelta       = D3DXVECTOR4(camDelta.x, camDelta.y, camDelta.z, pbrDynamicScale);
	ubo.res               = D3DXVECTOR4(fullW, fullH, 1.0f / fullW, 1.0f / fullH);
	ubo.halfRes           = D3DXVECTOR4((float)pbrHalfW, (float)pbrHalfH, 1.0f / (float)pbrHalfW, 1.0f / (float)pbrHalfH);
	ubo.tileRes           = D3DXVECTOR4((float)pbrTileW, (float)pbrTileH, 1.0f / (float)pbrTileW, 1.0f / (float)pbrTileH);
	ubo.lens              = D3DXVECTOR4(Modern.FocalLength * 0.001f, effAperture, effSensorMeters, maxCoCScaled);
	ubo.focus             = D3DXVECTOR4(focusAlpha, 0.25f, 250.0f, Modern.ManualFocus);
	ubo.depthCfg          = D3DXVECTOR4(TheRenderManager->CameraData.x, TheRenderManager->CameraData.y, vmNearZ, TheRenderManager->IsReversedDepth() ? 1.0f : 0.0f);
	ubo.jitter            = D3DXVECTOR4(Constants.Jitter.x, Constants.Jitter.y, Modern.NearBlur, Modern.FarBlur);
	ubo.weapon            = D3DXVECTOR4(Modern.WeaponBlur, pbrAdsBlend, Modern.AdsWeaponBlur, Modern.AdsClearRadius);
	ubo.pipboy            = D3DXVECTOR4(pbrPipBoyBlend, Modern.PipBoyBlur, Modern.PipBoyFocus, (float)flagBits);
	ubo.aperture          = D3DXVECTOR4((float)Modern.BokehBlades, Modern.BladeCurvature, rotRad, Modern.AnamorphicSqueeze);
	ubo.optics            = D3DXVECTOR4(Modern.CatEye, Modern.PupilClipping, Modern.OpticalVignetting, Modern.LensBreathing);
	ubo.aberrations       = D3DXVECTOR4(Modern.SphericalAberration, Modern.ChromaticAberration, Modern.OnionRing, Modern.BokehDistortion);
	ubo.hdr               = D3DXVECTOR4(Modern.BokehHighlight, Modern.ScatterThreshold, Modern.ScatterIntensity, Modern.Diffraction);
	ubo.quality           = D3DXVECTOR4((float)Modern.Quality, (float)pbrSpriteCap, Modern.FocusDeadband, (float)(nowFrame & 63u));
	ubo.distant           = D3DXVECTOR4(Constants.Blur.y, Constants.Blur.z, Constants.Blur.x, fullW / (std::max)(fullH, 1.0f));
	ubo.worldRect         = D3DXVECTOR4(rawScaleX, rawScaleY, rawScaleX, rawScaleY);

	if (FAILED(ext->UpdateBuffer(pbrUbo, 0, sizeof(ubo), &ubo))) return false;

	auto dispatchComp = [&](ID3D9NvrExtPipeline* pipe, const NVR_EXT_RESOURCE_BINDING* bindings, UINT count,
							UINT gx, UINT gy, const PbrDofPush& push) -> bool {
		DxvkCompute::PreLoad(bindings, count);
		NVR_EXT_DISPATCH_DESC d = {};
		d.pPipeline = pipe;
		d.BindingCount = count;
		d.pBindings = bindings;
		d.pPushData = &push;
		d.PushDataSize = sizeof(push);
		d.GroupsX = gx; d.GroupsY = gy; d.GroupsZ = 1;
		return SUCCEEDED(ext->Dispatch(&d));
	};

	static GpuTimer pbrTotalTimer("  DoF AAA PBR (Vulkan total)");
	static GpuTimer pbrFocusTimer("    DoF Focus (compute)");
	static GpuTimer pbrPreTimer("    DoF Prefilter + HL Extract");
	static GpuTimer pbrTileTimer("    DoF Tile Classify + Dilate");
	static GpuTimer pbrScatTimer("    DoF HDR Scatter (indirect)");
	static GpuTimer pbrGathTimer("    DoF Gather (compute)");
	static GpuTimer pbrTempTimer("    DoF Temporal + FloodFill");
	static GpuTimer pbrCombTimer("    DoF Combine");

	GpuProfileScope gpuTotal(pbrTotalTimer, Device);

	// Pass 0: Compute Smooth Diopter Autofocus + Subgroup Reduction + Indirect Reset
	{
		GpuProfileScope gpu(pbrFocusTimer, Device);
		PbrDofPush push = { 0, 0, 0, 0, 1, 1, 0.0f, 0.0f };
		NVR_EXT_RESOURCE_BINDING res[] = {
			{ 0,            NVR_EXT_BIND_SAMPLED_IMAGE,  worldDepth,     0, 0, 0, FALSE },
			{ kBufFocus,    NVR_EXT_BIND_STORAGE_BUFFER, pbrFocusBuf,    0, 0, 0, FALSE },
			{ kBufIndirect, NVR_EXT_BIND_STORAGE_BUFFER, pbrIndirectBuf, 0, 0, 0, FALSE },
			{ kBufUbo,      NVR_EXT_BIND_UNIFORM_BUFFER, pbrUbo,         0, 0, sizeof(ubo), FALSE },
			{ 0,            NVR_EXT_BIND_SAMPLER,        linearS,        0, 0, 0, FALSE },
			{ 1,            NVR_EXT_BIND_SAMPLER,        pointS,         0, 0, 0, FALSE },
		};
		if (!dispatchComp(pbrFocusPipe, res, _countof(res), 1, 1, push)) return false;
	}

	// Pass 1: Compute Signed CoC + Karis HDR Prefilter + Energy-Preserving Highlight Extraction
	{
		GpuProfileScope gpu(pbrPreTimer, Device);
		PbrDofPush push = { 0, 0, 0, 0, pbrHalfW, pbrHalfH, 0.0f, 0.0f };
		NVR_EXT_RESOURCE_BINDING res[] = {
			{ 0,            NVR_EXT_BIND_SAMPLED_IMAGE,  sourceTex,       0, 0, 0, FALSE },
			{ 1,            NVR_EXT_BIND_SAMPLED_IMAGE,  combinedDepth,   0, 0, 0, FALSE },
			{ 2,            NVR_EXT_BIND_SAMPLED_IMAGE,  vmDepth,         0, 0, 0, FALSE },
			{ kBufFocus,    NVR_EXT_BIND_STORAGE_BUFFER, pbrFocusBuf,     0, 0, 0, FALSE },
			{ 4,            NVR_EXT_BIND_STORAGE_IMAGE,  pbrPrefilterTex, 0, 0, 0, FALSE },
			{ 5,            NVR_EXT_BIND_STORAGE_IMAGE,  pbrCoCDepthTex,  0, 0, 0, FALSE },
			{ 6,            NVR_EXT_BIND_STORAGE_IMAGE,  pbrHlMaskTex,    0, 0, 0, FALSE },
			{ kBufIndirect, NVR_EXT_BIND_STORAGE_BUFFER, pbrIndirectBuf,  0, 0, 0, FALSE },
			{ kBufSprites,  NVR_EXT_BIND_STORAGE_BUFFER, pbrSpriteBuf,    0, 0, 0, FALSE },
			{ kBufUbo,      NVR_EXT_BIND_UNIFORM_BUFFER, pbrUbo,          0, 0, sizeof(ubo), FALSE },
			{ 0,            NVR_EXT_BIND_SAMPLER,        linearS,         0, 0, 0, FALSE },
			{ 1,            NVR_EXT_BIND_SAMPLER,        pointS,          0, 0, 0, FALSE },
		};
		if (!dispatchComp(pbrPrefilterPipe, res, _countof(res), (pbrHalfW + 7) / 8, (pbrHalfH + 7) / 8, push)) return false;
	}

	// Pass 2: Compute Tile Classification (subgroup + shared memory) + Separable H/V Dilation
	{
		GpuProfileScope gpu(pbrTileTimer, Device);
		// Phase 0: 8x8 half-res tile reduce & classify
		PbrDofPush push0 = { 0, 0, 0, 0, pbrTileW, pbrTileH, 0.0f, 0.0f };
		NVR_EXT_RESOURCE_BINDING res0[] = {
			{ 0,       NVR_EXT_BIND_SAMPLED_IMAGE,  pbrCoCDepthTex, 0, 0, 0, FALSE },
			{ 1,       NVR_EXT_BIND_STORAGE_IMAGE,  pbrTileTex[0],  0, 0, 0, FALSE },
			{ kBufUbo, NVR_EXT_BIND_UNIFORM_BUFFER, pbrUbo,         0, 0, sizeof(ubo), FALSE },
			{ 0,       NVR_EXT_BIND_SAMPLER,        linearS,        0, 0, 0, FALSE },
			{ 1,       NVR_EXT_BIND_SAMPLER,        pointS,         0, 0, 0, FALSE },
		};
		if (!dispatchComp(pbrTilePipe, res0, _countof(res0), pbrTileW, pbrTileH, push0)) return false;

		// Phase 1: Dilate horizontal
		PbrDofPush push1 = { 0, 0, 1, 0, pbrTileW, pbrTileH, 0.0f, 0.0f };
		NVR_EXT_RESOURCE_BINDING res1[] = {
			{ 0,       NVR_EXT_BIND_SAMPLED_IMAGE,  pbrTileTex[0],  0, 0, 0, FALSE },
			{ 1,       NVR_EXT_BIND_STORAGE_IMAGE,  pbrTileTex[1],  0, 0, 0, FALSE },
			{ kBufUbo, NVR_EXT_BIND_UNIFORM_BUFFER, pbrUbo,         0, 0, sizeof(ubo), FALSE },
			{ 0,       NVR_EXT_BIND_SAMPLER,        linearS,        0, 0, 0, FALSE },
			{ 1,       NVR_EXT_BIND_SAMPLER,        pointS,         0, 0, 0, FALSE },
		};
		if (!dispatchComp(pbrTilePipe, res1, _countof(res1), (pbrTileW + 7) / 8, (pbrTileH + 7) / 8, push1)) return false;

		// Phase 2: Dilate vertical
		PbrDofPush push2 = { 0, 0, 2, 0, pbrTileW, pbrTileH, 0.0f, 0.0f };
		NVR_EXT_RESOURCE_BINDING res2[] = {
			{ 0,       NVR_EXT_BIND_SAMPLED_IMAGE,  pbrTileTex[1],  0, 0, 0, FALSE },
			{ 1,       NVR_EXT_BIND_STORAGE_IMAGE,  pbrTileTex[0],  0, 0, 0, FALSE },
			{ kBufUbo, NVR_EXT_BIND_UNIFORM_BUFFER, pbrUbo,         0, 0, sizeof(ubo), FALSE },
			{ 0,       NVR_EXT_BIND_SAMPLER,        linearS,        0, 0, 0, FALSE },
			{ 1,       NVR_EXT_BIND_SAMPLER,        pointS,         0, 0, 0, FALSE },
		};
		if (!dispatchComp(pbrTilePipe, res2, _countof(res2), (pbrTileW + 7) / 8, (pbrTileH + 7) / 8, push2)) return false;
	}

	// Pass 3: GPU-Driven Indirect Hardware-Rasterized HDR Bokeh Scatter (High & Cinematic)
	if (scatterActive) {
		GpuProfileScope gpu(pbrScatTimer, Device);
		Device->ColorFill(pbrScatterSurf, NULL, D3DCOLOR_ARGB(0, 0, 0, 0));
		PbrDofPush push = { 0, 0, 0, 0, pbrHalfW, pbrHalfH, 0.0f, 0.0f };
		NVR_EXT_RESOURCE_BINDING res[] = {
			{ 0,           NVR_EXT_BIND_SAMPLED_IMAGE,  pbrCoCDepthTex, 0, 0, 0, FALSE },
			{ kBufSprites, NVR_EXT_BIND_STORAGE_BUFFER, pbrSpriteBuf,   0, 0, 0, FALSE },
			{ kBufUbo,     NVR_EXT_BIND_UNIFORM_BUFFER, pbrUbo,         0, 0, sizeof(ubo), FALSE },
			{ 0,           NVR_EXT_BIND_SAMPLER,        linearS,        0, 0, 0, FALSE },
			{ 1,           NVR_EXT_BIND_SAMPLER,        pointS,         0, 0, 0, FALSE },
		};
		DxvkCompute::PreLoad(res, _countof(res));
		NVR_EXT_GEOMETRY_SCENE_DESC gd = {};
		gd.Geometry.Draw.pPipeline = pbrScatterPipe;
		gd.Geometry.Draw.TargetCount = 1;
		gd.Geometry.Draw.Targets[0].pResource = pbrScatterSurf;
		gd.Geometry.Draw.BindingCount = _countof(res);
		gd.Geometry.Draw.pBindings = res;
		gd.Geometry.Draw.pPushData = &push;
		gd.Geometry.Draw.PushDataSize = sizeof(push);
		gd.CullMode = NVR_EXT_CULL_NONE;
		gd.Multisample = FALSE;
		gd.pIndirectArgs = pbrIndirectBuf;
		gd.IndirectOffset = 0;
		pbrSceneExt->DrawGeometryScene(&gd);
	}

	// Pass 4: Compute Adaptive Separated Near & Far Aperture Bokeh Gather
	{
		GpuProfileScope gpu(pbrGathTimer, Device);
		PbrDofPush push = { 0, 0, 0, 0, pbrHalfW, pbrHalfH, 0.0f, 0.0f };
		NVR_EXT_RESOURCE_BINDING res[] = {
			{ 0,       NVR_EXT_BIND_SAMPLED_IMAGE,  pbrPrefilterTex,  0, 0, 0, FALSE },
			{ 1,       NVR_EXT_BIND_SAMPLED_IMAGE,  pbrTileTex[0],    0, 0, 0, FALSE },
			{ 2,       NVR_EXT_BIND_SAMPLED_IMAGE,  pbrCoCDepthTex,   0, 0, 0, FALSE },
			{ 3,       NVR_EXT_BIND_STORAGE_IMAGE,  pbrGatherFarTex,  0, 0, 0, FALSE },
			{ 4,       NVR_EXT_BIND_STORAGE_IMAGE,  pbrGatherNearTex, 0, 0, 0, FALSE },
			{ kBufUbo, NVR_EXT_BIND_UNIFORM_BUFFER, pbrUbo,           0, 0, sizeof(ubo), FALSE },
			{ 0,       NVR_EXT_BIND_SAMPLER,        linearS,          0, 0, 0, FALSE },
			{ 1,       NVR_EXT_BIND_SAMPLER,        pointS,           0, 0, 0, FALSE },
		};
		if (!dispatchComp(pbrGatherPipe, res, _countof(res), (pbrHalfW + 7) / 8, (pbrHalfH + 7) / 8, push)) return false;
	}

	// Pass 5: Compute Post-Gather 3x3 Tent Flood-Fill + Motion-Reprojected Temporal Stabilization
	const int prevHist = pbrHistIdx;
	const int curHist  = 1 - pbrHistIdx;
	{
		GpuProfileScope gpu(pbrTempTimer, Device);
		PbrDofPush push = { 0, 0, 0, 0, pbrHalfW, pbrHalfH, 0.0f, 0.0f };
		NVR_EXT_RESOURCE_BINDING res[] = {
			{ 0,         NVR_EXT_BIND_SAMPLED_IMAGE,  pbrGatherFarTex,          0, 0, 0, FALSE },
			{ 1,         NVR_EXT_BIND_SAMPLED_IMAGE,  pbrGatherNearTex,         0, 0, 0, FALSE },
			{ 2,         NVR_EXT_BIND_SAMPLED_IMAGE,  pbrHistFarTex[prevHist],  0, 0, 0, FALSE },
			{ 3,         NVR_EXT_BIND_SAMPLED_IMAGE,  pbrHistNearTex[prevHist], 0, 0, 0, FALSE },
			{ 4,         NVR_EXT_BIND_SAMPLED_IMAGE,  pbrHistMetaTex[prevHist], 0, 0, 0, FALSE },
			{ 5,         NVR_EXT_BIND_SAMPLED_IMAGE,  combinedDepth,            0, 0, 0, FALSE },
			{ 6,         NVR_EXT_BIND_SAMPLED_IMAGE,  vmDepth,                  0, 0, 0, FALSE },
			{ 7,         NVR_EXT_BIND_SAMPLED_IMAGE,  objMotionTex,             0, 0, 0, FALSE },
			{ kBufFocus, NVR_EXT_BIND_STORAGE_BUFFER, pbrFocusBuf,              0, 0, 0, FALSE },
			{ 9,         NVR_EXT_BIND_STORAGE_IMAGE,  pbrHistFarTex[curHist],   0, 0, 0, FALSE },
			{ 10,        NVR_EXT_BIND_STORAGE_IMAGE,  pbrHistNearTex[curHist],  0, 0, 0, FALSE },
			{ 11,        NVR_EXT_BIND_STORAGE_IMAGE,  pbrHistMetaTex[curHist],  0, 0, 0, FALSE },
			{ kBufUbo,   NVR_EXT_BIND_UNIFORM_BUFFER, pbrUbo,                   0, 0, sizeof(ubo), FALSE },
			{ 0,         NVR_EXT_BIND_SAMPLER,        linearS,                  0, 0, 0, FALSE },
			{ 1,         NVR_EXT_BIND_SAMPLER,        pointS,                   0, 0, 0, FALSE },
		};
		if (!dispatchComp(pbrTemporalPipe, res, _countof(res), (pbrHalfW + 7) / 8, (pbrHalfH + 7) / 8, push)) return false;
		pbrHistIdx = curHist;
	}

	// Pass 6: Full-Resolution Physically Based Hybrid Composite + 12 Debug Modes into FrameChain
	{
		GpuProfileScope gpu(pbrCombTimer, Device);
		PbrDofPush push = { 0, 0, (UInt32)Modern.DebugView, 0, TheRenderManager->width, TheRenderManager->height, 0.0f, 0.0f };
		NVR_EXT_RESOURCE_BINDING combRes[] = {
			{ 0,         NVR_EXT_BIND_SAMPLED_IMAGE,  sourceTex,                0, 0, 0, FALSE },
			{ 1,         NVR_EXT_BIND_SAMPLED_IMAGE,  pbrHistFarTex[curHist],   0, 0, 0, FALSE },
			{ 2,         NVR_EXT_BIND_SAMPLED_IMAGE,  pbrHistNearTex[curHist],  0, 0, 0, FALSE },
			{ 3,         NVR_EXT_BIND_SAMPLED_IMAGE,  pbrScatterTex,            0, 0, 0, FALSE },
			{ 4,         NVR_EXT_BIND_SAMPLED_IMAGE,  pbrTileTex[0],            0, 0, 0, FALSE },
			{ 5,         NVR_EXT_BIND_SAMPLED_IMAGE,  pbrHistMetaTex[curHist],  0, 0, 0, FALSE },
			{ 6,         NVR_EXT_BIND_SAMPLED_IMAGE,  pbrHlMaskTex,             0, 0, 0, FALSE },
			{ 7,         NVR_EXT_BIND_SAMPLED_IMAGE,  combinedDepth,            0, 0, 0, FALSE },
			{ 8,         NVR_EXT_BIND_SAMPLED_IMAGE,  vmDepth,                  0, 0, 0, FALSE },
			{ kBufFocus, NVR_EXT_BIND_STORAGE_BUFFER, pbrFocusBuf,              0, 0, 0, FALSE },
			{ kBufUbo,   NVR_EXT_BIND_UNIFORM_BUFFER, pbrUbo,                   0, 0, sizeof(ubo), FALSE },
			{ 0,         NVR_EXT_BIND_SAMPLER,        linearS,                  0, 0, 0, FALSE },
			{ 1,         NVR_EXT_BIND_SAMPLER,        pointS,                   0, 0, 0, FALSE },
		};
		if (!ExtFullScreen(Device, RenderTarget, RenderedSurface, nullptr, pbrCombinePipe, combRes, _countof(combRes), &push, sizeof(push), true))
			return false;
	}

	// Save camera state for next frame's temporal reprojection
	pbrPrevView = TheRenderManager->viewMatrix;
	pbrPrevProj = D3DXVECTOR4(TheRenderManager->projMatrix._11, TheRenderManager->projMatrix._22, 0.0f, 0.0f);
	pbrPrevCamPos = curCamPos;
	pbrPrevCamValid = true;

	if (!pbrLogged) {
		pbrLogged = true;
		const char* presetName = (Modern.Quality == 0) ? "Performance" : ((Modern.Quality == 1) ? "High" : "Cinematic");
		Logger::Log("UNOFFICIAL DepthOfField: AAA Vulkan PBR DOF active (%ux%u half, %ux%u tiles, %.0fmm f/%.1f, %.1fmm/%.2fx, preset=%s, scatter=%s, temporal=%.2f, blades=%d)",
			pbrHalfW, pbrHalfH, pbrTileW, pbrTileH, Modern.FocalLength, Modern.Aperture,
			Modern.SensorSize, Modern.CropFactor, presetName, scatterActive ? "indirect-GPU" : "off", effTemporal, Modern.BokehBlades);
	}
	return true;
}

// UNOFFICIAL 2026-10-26 (NVR DXVK, fork-only) & 2026-12-03 AAA PBR DOF:
// Route technique 0 to AAA PBR DOF when enabled (or legacy Bokeh Vulkan path), falling back cleanly on failure.
void DepthOfFieldEffect::Render(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget, IDirect3DSurface9* RenderedSurface, UINT techniqueIndex, bool ClearRenderTarget, IDirect3DSurface9* SourceBuffer) {
	if (techniqueIndex == 0 && !ClearRenderTarget && Enabled && Effect && ShouldRender() && ModernWanted()) {
		if (RenderModernPbr(Device, RenderTarget, RenderedSurface)) {
			EffectStatus::Note(StatusSlot, Name, EffectStatus::Drawn, "Modern PBR (Vulkan)");
			Device->SetRenderTarget(0, RenderTarget);
			return;
		}
		if (!Constants.Enabled && !Constants.Blur.x) return;	// PipBoyBlur-only frame: never fall back to legacy 6-pass DoF
	}
	if (techniqueIndex == 0 && BokehWanted() && !ExtFailed && !DxvkCompute::PassesOn() && DxvkCompute::Available() &&
		Enabled && Effect && ShouldRender() && ExtRender(Device, RenderTarget, RenderedSurface, techniqueIndex, ClearRenderTarget, SourceBuffer)) {
		EffectStatus::Note(StatusSlot, Name, EffectStatus::Drawn, "Bokeh (Vulkan)");
		Device->SetRenderTarget(0, RenderTarget);
		return;
	}
	EffectRecord::Render(Device, RenderTarget, RenderedSurface, techniqueIndex, ClearRenderTarget, SourceBuffer);
}

namespace {
	struct BokehPush {	// DepthOfFieldBokehScatter.comp's push block, 48 bytes
		UInt32 halfW, halfH, fullW, fullH, phase, maxSprites, shape, samplerIndex;
		float threshold, intensity, maxRadius, rotation;
	};
	const UINT BokehSpriteHeader = 16;	// uint count + 3 pad
}

void DepthOfFieldEffect::BokehRelease() {
	DxvkCompute::Drop(bokehScatter);
	DxvkCompute::Drop(bokehCombine);
	DxvkCompute::Drop(bokehResolve);
	DxvkCompute::Drop(bokehSprites);
	DxvkCompute::Drop(bokehAccum);
	DxvkCompute::Drop(bokehSurface);
	DxvkCompute::Drop(bokehTexture);
}

// The buffers and the resolve texture for the current size (half resolution) and sprite budget; false: not all made.
static bool MakeBokehTargets(UINT w, UINT h, UINT budget, ID3D9NvrExtBuffer*& sprites, ID3D9NvrExtBuffer*& accum, IDirect3DTexture9*& texture, IDirect3DSurface9*& surface) {
	sprites = DxvkCompute::CreateBuffer(16 + budget * 32, NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "DoF bokeh sprites");	// count + 3 pad, 32-byte sprites
	accum = DxvkCompute::CreateBuffer(w * h * 12, NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "DoF bokeh accumulation");
	if (FAILED(TheRenderManager->device->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &texture, NULL))) texture = nullptr;
	if (texture && FAILED(texture->GetSurfaceLevel(0, &surface))) surface = nullptr;
	return sprites && accum && texture && surface;
}

bool DepthOfFieldEffect::BokehReady() {
	const UINT w = (TheRenderManager->width + 1) / 2, h = (TheRenderManager->height + 1) / 2, budget = (UINT)Bokeh.BokehMaxSprites;
	if (bokehScatter && bokehCombine && bokehResolve && bokehSprites && bokehAccum && bokehSurface) {
		if (w == bokehW && h == bokehH && budget == bokehMax) return true;
		DxvkCompute::Drop(bokehSprites);	// resolution or sprite budget changed: new buffers and texture, same pipelines
		DxvkCompute::Drop(bokehAccum);
		DxvkCompute::Drop(bokehSurface);
		DxvkCompute::Drop(bokehTexture);
		bokehW = w; bokehH = h; bokehMax = budget;
		if (MakeBokehTargets(w, h, budget, bokehSprites, bokehAccum, bokehTexture, bokehSurface)) return true;
		BokehRelease();
		bokehFailed = true;
		Logger::Log("UNOFFICIAL DepthOfField: bokeh buffers could not be made (%ux%u); bokeh off for this session", w, h);
		return false;
	}
	if (bokehTried) return false;
	bokehTried = true;
	const NVR_EXT_BINDING_DESC scatterBindings[] = {
		{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE,  0, NVR_EXT_VIEW_2D, FALSE, 0 },	// t_source
		{ 1, 1, NVR_EXT_BIND_SAMPLED_IMAGE,  1, NVR_EXT_VIEW_2D, FALSE, 0 },	// t_blur
		{ 1, 2, NVR_EXT_BIND_SAMPLED_IMAGE,  2, NVR_EXT_VIEW_2D, FALSE, 0 },	// t_depth
		{ 1, 3, NVR_EXT_BIND_STORAGE_BUFFER, 0, NVR_EXT_VIEW_2D, TRUE,  0 },	// Sprites
		{ 1, 4, NVR_EXT_BIND_STORAGE_BUFFER, 1, NVR_EXT_VIEW_2D, TRUE,  0 },	// Accum
		{ 0, 0, NVR_EXT_BIND_SAMPLER,        0, NVR_EXT_VIEW_2D, FALSE, 28 },	// samplerIndex at 28
	};
	const NVR_EXT_BINDING_DESC combineBindings[] = {
		{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE,  0, NVR_EXT_VIEW_2D, FALSE, 0 },	// t_rendered
		{ 1, 1, NVR_EXT_BIND_SAMPLED_IMAGE,  1, NVR_EXT_VIEW_2D, FALSE, 0 },	// t_source
		{ 1, 2, NVR_EXT_BIND_SAMPLED_IMAGE,  2, NVR_EXT_VIEW_2D, FALSE, 0 },	// t_bokeh (the resolved sprites)
		{ 0, 0, NVR_EXT_BIND_SAMPLER,        0, NVR_EXT_VIEW_2D, FALSE, 208 },	// DofPush.samplerIndex
	};
	const NVR_EXT_BINDING_DESC resolveBindings[] = {
		{ 1, 0, NVR_EXT_BIND_STORAGE_BUFFER, 0, NVR_EXT_VIEW_2D, FALSE, 0 },	// Accum (read)
	};
	bokehScatter = DxvkCompute::CreatePipeline("DepthOfFieldBokehScatter", scatterBindings, _countof(scatterBindings), sizeof(BokehPush), true);
	bokehCombine = DxvkCompute::CreateGraphicsPipeline("DepthOfFieldCombineBokeh", combineBindings, _countof(combineBindings), 224, true);
	bokehResolve = DxvkCompute::CreateGraphicsPipeline("DepthOfFieldBokehResolve", resolveBindings, _countof(resolveBindings), 16, false);
	bokehW = w; bokehH = h; bokehMax = budget;
	const bool targets = MakeBokehTargets(w, h, budget, bokehSprites, bokehAccum, bokehTexture, bokehSurface);
	if (!bokehScatter || !bokehCombine || !bokehResolve || !targets) {
		BokehRelease();
		bokehFailed = true;
		Logger::Log("UNOFFICIAL DepthOfField: bokeh could not be set up (needs the Vegas Shaders DXVK fork and Compute\\DepthOfFieldBokehScatter.spv, DepthOfFieldBokehResolve.spv, DepthOfFieldCombineBokeh.spv); bokeh off for this session");
		return false;
	}
	Logger::Log("UNOFFICIAL DepthOfField: bokeh ready (%ux%u half resolution, up to %u sprites)", w, h, budget);
	return true;
}

bool DepthOfFieldEffect::BokehScatter(IDirect3DDevice9* Device, IDirect3DBaseTexture9* depth) {
	static GpuTimer bokehTimer("  DoF bokeh scatter (compute)");
	GpuProfileScope gpu(bokehTimer, Device);
	ID3D9NvrExt* ext = DxvkCompute::Extension();
	ID3D9NvrExtSampler* sampler = DxvkCompute::LinearClamp();
	IDirect3DBaseTexture9* source = TheTextureManager->SourceTexture;	// the image before the effect
	IDirect3DBaseTexture9* blur = TheTextureManager->RenderedTexture;	// the DoF pass's blur amounts, just drawn
	if (!ext || !sampler || !source || !blur || !depth) return false;

	BokehPush push = {};
	push.halfW = bokehW; push.halfH = bokehH;
	push.fullW = TheRenderManager->width; push.fullH = TheRenderManager->height;
	push.maxSprites = bokehMax;
	push.shape = (UInt32)Bokeh.BokehShape;
	push.threshold = Bokeh.BokehThreshold;
	push.intensity = Bokeh.BokehIntensity;
	push.maxRadius = Bokeh.BokehSize * (float)TheRenderManager->height / 1080.0f * 0.5f;
	push.rotation = Bokeh.BokehRotation * (float)D3DX_PI / 180.0f;

	NVR_EXT_RESOURCE_BINDING bindings[] = {
		{ 0, NVR_EXT_BIND_SAMPLED_IMAGE,  source,       0, 0, 0, FALSE },
		{ 1, NVR_EXT_BIND_SAMPLED_IMAGE,  blur,         0, 0, 0, FALSE },
		{ 2, NVR_EXT_BIND_SAMPLED_IMAGE,  depth,        0, 0, 0, FALSE },
		{ 0, NVR_EXT_BIND_STORAGE_BUFFER, bokehSprites, 0, 0, 0, FALSE },
		{ 1, NVR_EXT_BIND_STORAGE_BUFFER, bokehAccum,   0, 0, 0, FALSE },
		{ 0, NVR_EXT_BIND_SAMPLER,        sampler,      0, 0, 0, FALSE },
	};
	NVR_EXT_DISPATCH_DESC dispatch = {};
	dispatch.pPipeline = bokehScatter;
	dispatch.BindingCount = _countof(bindings);
	dispatch.pBindings = bindings;
	dispatch.pPushData = &push;
	dispatch.PushDataSize = sizeof(push);

	DxvkCompute::PreLoad(bindings, _countof(bindings));	// UNOFFICIAL 2026-10-27 (merge with the alflicker fix): managed textures on the GPU
	HRESULT result = ext->ClearBuffer(bokehSprites, 0, BokehSpriteHeader, 0);
	if (SUCCEEDED(result)) result = ext->ClearBuffer(bokehAccum, 0, 0, 0);
	push.phase = 0;		// detect: one thread per half-resolution pixel
	dispatch.GroupsX = (bokehW + 15) / 16; dispatch.GroupsY = (bokehH + 15) / 16; dispatch.GroupsZ = 1;
	if (SUCCEEDED(result)) result = ext->Dispatch(&dispatch);
	push.phase = 1;		// splat: one group per sprite slot
	dispatch.GroupsX = bokehMax; dispatch.GroupsY = 1;
	if (SUCCEEDED(result)) result = ext->Dispatch(&dispatch);
	if (SUCCEEDED(result)) {
		// the sprite buffer into the half-resolution texture the bokeh Combine samples
		struct { UInt32 width, height, pad0, pad1; } resolvePush = { bokehW, bokehH, 0, 0 };
		NVR_EXT_RESOURCE_BINDING resolveResources[] = { { 0, NVR_EXT_BIND_STORAGE_BUFFER, bokehAccum, 0, 0, 0, FALSE } };
		NVR_EXT_DRAW_DESC draw = {};
		draw.pPipeline = bokehResolve;
		draw.TargetCount = 1;
		draw.Targets[0].pResource = bokehSurface;
		draw.BindingCount = _countof(resolveResources);
		draw.pBindings = resolveResources;
		draw.pPushData = &resolvePush;
		draw.PushDataSize = sizeof(resolvePush);
		result = ext->Draw(&draw);
	}
	if (FAILED(result)) {
		Logger::Log("UNOFFICIAL DepthOfField: bokeh dispatch failed (%08lX); bokeh off for this session", result);
		BokehRelease();
		bokehFailed = true;
		return false;
	}
	if (++bokehFrames == 1) Logger::Log("UNOFFICIAL DepthOfField: bokeh running (shape %d, threshold %.2f, size %.1f px at 1080p)", Bokeh.BokehShape, Bokeh.BokehThreshold, Bokeh.BokehSize);
	return true;
}

void DepthOfFieldEffect::RegisterConstants() {
	ShaderManager* sm = TheShaderManager;
	sm->RegisterConstant("TESR_DepthOfFieldBlur", &Constants.Blur);
	sm->RegisterConstant("TESR_DepthOfFieldData", &Constants.Data);
	sm->RegisterConstant("TESR_DepthOfFieldJitter", &Constants.Jitter);	// UNOFFICIAL 2026-11-01 JitterFix
}

bool DepthOfFieldEffect::ShouldRender() {
	if (Constants.Enabled || PipBoyDofActive()) return true;
	if (!Constants.Blur.x) return false;
	// UNOFFICIAL: distant blur only. Its pass (DistantOnly) leaves every pixel nearer than DistantBlurStartRange unchanged,
	// and nothing is drawn beyond the camera's far plane, so when the far plane is nearer than the blur start (interiors,
	// 30000 by default) the pass would only copy the image: skip it (~0.16 ms at 1440p).
	const float farZ = TheRenderManager->CameraData.y;
	const bool skip = farZ > 0.0f && farZ <= Constants.Blur.y;
	static int logged = -1;
	if (GpuTimer::Enabled && logged != (int)skip) {
		logged = skip;
		Logger::Log("UNOFFICIAL distant blur %s: camera far plane %.0f, blur starts at %.0f", skip ? "skipped (nothing that far)" : "runs", farZ, Constants.Blur.y);
	}
	return !skip;
};

// The push block of every legacy DepthOfField pass (DepthOfField.frag / DepthOfField.glsl).
struct DofPush {
	D3DXMATRIX viewTransform, projectionTransform;
	D3DXVECTOR4 reciprocalResolution, blur, data, cameraPosition, cameraData;
	UInt32 samplerIndex;
	float useBokeh;	// BokehBlur's useBokeh (1 or 0); the other passes ignore it
	UInt32 pad[2];
};
static_assert(sizeof(DofPush) == 224, "DofPush: DepthOfField.glsl's push block (BokehReady makes the bokeh Combine with 224)");

bool DepthOfFieldEffect::ExtRender(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget, IDirect3DSurface9* RenderedSurface, UINT techniqueIndex, bool ClearRenderTarget, IDirect3DSurface9* SourceBuffer) {
	if (ClearRenderTarget) return false;
	DofPush push = {};
	push.viewTransform = TheRenderManager->viewMatrix;
	push.projectionTransform = TheRenderManager->projMatrix;
	push.reciprocalResolution = TheShaderManager->ShaderConst.ReciprocalResolution;
	push.blur = Constants.Blur;
	push.data = Constants.Data;
	push.cameraPosition = TheRenderManager->CameraPosition;
	push.cameraData = TheRenderManager->CameraData;
	memcpy(push.pad, &Constants.Jitter.x, sizeof(push.pad));	// UNOFFICIAL 2026-11-01 JitterFix (CombineBokeh overwrites it below)

	IDirect3DBaseTexture9* depth = TheShaderManager->Effects.CombineDepth ? TheShaderManager->Effects.CombineDepth->Textures.CombinedDepthTexture : nullptr;
	if (techniqueIndex == 1) {
		IDirect3DBaseTexture9* textures[] = { TheTextureManager->RenderedTexture, depth };
		return ExtTexturePass(Device, RenderTarget, RenderedSurface, SourceBuffer, extPass, "DepthOfField", textures, _countof(textures), &push, sizeof(push), 208);
	}
	if (techniqueIndex != 0) return false;

	// Technique 0: the chain must be the one this effect renders into, and TESR_SourceBuffer the image before it (as Render sets it up).
	if (!SourceBuffer || SourceBuffer == RenderTarget || SourceBuffer != TheTextureManager->SourceSurface || !TheTextureManager->SourceTexture) return false;
	FrameChain& chain = TheShaderManager->Chain;
	if (!chain.Owns(RenderTarget, RenderedSurface)) return false;
	IDirect3DBaseTexture9* avgLuma = TheShaderManager->Effects.AvgLuma ? TheShaderManager->Effects.AvgLuma->Textures.AvgLumaTexture : nullptr;
	if (!depth || !avgLuma) return false;

	auto make = [](ExtPass& pass, const char* spvName, UINT textureCount) {
		if (pass.Tried) return;
		pass.Tried = true;
		NVR_EXT_BINDING_DESC bindings[3] = {};
		for (UINT i = 0; i < textureCount; i++) {
			bindings[i].Set = 1; bindings[i].Binding = i; bindings[i].Type = NVR_EXT_BIND_SAMPLED_IMAGE; bindings[i].Slot = i; bindings[i].ViewType = NVR_EXT_VIEW_2D;
		}
		bindings[textureCount].Type = NVR_EXT_BIND_SAMPLER; bindings[textureCount].Slot = 0; bindings[textureCount].PushOffset = 208;
		pass.Pipeline = DxvkCompute::CreateGraphicsPipeline(spvName, bindings, textureCount + 1, sizeof(DofPush), true);
	};
	make(extFocus, "DepthOfFieldFocus", 2);
	make(extMosaic, "DepthOfFieldMosaic", 2);
	make(extBokeh, "DepthOfFieldBokeh", 1);
	make(extCombine, "DepthOfFieldCombine", 2);
	ID3D9NvrExtSampler* sampler = DxvkCompute::LinearClamp();
	if (!extFocus.Pipeline || !extMosaic.Pipeline || !extBokeh.Pipeline || !extCombine.Pipeline || !sampler) return false;

	auto draw = [&](ExtPass& pass, IDirect3DBaseTexture9* const* textures, UINT textureCount, IDirect3DSurface9* source, bool lastPass, float useBokeh) {
		push.useBokeh = useBokeh;
		NVR_EXT_RESOURCE_BINDING resources[3] = {};
		for (UINT i = 0; i < textureCount; i++) { resources[i].Slot = i; resources[i].Type = NVR_EXT_BIND_SAMPLED_IMAGE; resources[i].pResource = textures[i]; }
		resources[textureCount].Slot = 0; resources[textureCount].Type = NVR_EXT_BIND_SAMPLER; resources[textureCount].pResource = sampler;
		return ExtFullScreen(Device, RenderTarget, TheTextureManager->RenderedSurface, source, pass.Pipeline, resources, textureCount + 1, &push, sizeof(push), lastPass);
	};

	IDirect3DBaseTexture9* focusTextures[] = { depth, avgLuma };
	if (!draw(extFocus, focusTextures, 2, SourceBuffer, false, 0.0f)) return false;

	const bool bokeh = BokehWanted() && BokehReady() && BokehScatter(Device, depth);

	IDirect3DBaseTexture9* mosaicTextures[] = { TheTextureManager->RenderedTexture, TheTextureManager->SourceTexture };
	if (!draw(extMosaic, mosaicTextures, 2, nullptr, false, 0.0f)) return true;
	const float bokehPasses[] = { 1.0f, 1.0f, 0.0f };
	for (float useBokeh : bokehPasses) {
		IDirect3DBaseTexture9* bokehTextures[] = { TheTextureManager->RenderedTexture };
		if (!draw(extBokeh, bokehTextures, 1, nullptr, false, useBokeh)) return true;
	}
	IDirect3DBaseTexture9* combineTextures[] = { TheTextureManager->RenderedTexture, TheTextureManager->SourceTexture };
	if (bokeh) {
		push.useBokeh = 0.0f;
		push.pad[0] = bokehW; push.pad[1] = bokehH;
		NVR_EXT_RESOURCE_BINDING resources[] = {
			{ 0, NVR_EXT_BIND_SAMPLED_IMAGE,  combineTextures[0], 0, 0, 0, FALSE },
			{ 1, NVR_EXT_BIND_SAMPLED_IMAGE,  combineTextures[1], 0, 0, 0, FALSE },
			{ 2, NVR_EXT_BIND_SAMPLED_IMAGE,  bokehTexture,       0, 0, 0, FALSE },
			{ 0, NVR_EXT_BIND_SAMPLER,        sampler,            0, 0, 0, FALSE },
		};
		ExtFullScreen(Device, RenderTarget, TheTextureManager->RenderedSurface, nullptr, bokehCombine, resources, _countof(resources), &push, sizeof(push), true);
		return true;
	}
	draw(extCombine, combineTextures, 2, nullptr, true, 0.0f);
	return true;
}
