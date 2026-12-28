#include "Rain.h"
#include "../../core/DxvkCompute.h"	// UNOFFICIAL 2026-10-23 (NVR DXVK)
#include "../../core/RainState.h"	// UNOFFICIAL 2026-11-21 the one rain clock
#include "../../core/FlashlightDeferred.h"	// UNOFFICIAL 2026-12-20 flashlight illumination of world-space rain
#include <cmath>

namespace {
	constexpr double kTier1CellXY = 32.0;
	constexpr double kTier1CellZ  = 96.0;
	constexpr double kTier2CellXY = 115.0;
	constexpr double kTier2CellZ  = 220.0;
	constexpr double kGridRepeat  = 256.0;

	inline double PositiveFmod(double v, double period) {
		double m = fmod(v, period);
		return m < 0.0 ? m + period : m;
	}
}

void RainEffect::UpdateConstants() {
	// UNOFFICIAL 2026-11-21 the one rain clock (core/RainState.h): the drops follow Wetness Effects' Raining, as the wet ground does.
	// RainState::Tick fills Data.x every frame whether this effect is on or off.
	Constants.Data.x = RainState::Rain();

	// UNOFFICIAL 2026-12-20: world-space rain simulation clock, smooth wind tilt, and wrapped origins.
	const UInt32 frame = TheFrameRateManager->FrameNumber;
	const double now = TheFrameRateManager->Time;
	if (frame != tickFrame) {
		tickFrame = frame;
		double dt = 0.0;
		if (lastClock >= 0.0 && now >= lastClock) {
			dt = now - lastClock;
			if (dt > 0.1) dt = 0.1;
		}
		lastClock = now;

		const float worldSpeed = Constants.WorldData.y;
		const float worldWind = Constants.WorldWind.w;
		const double fallRate = 720.0 * (double)worldSpeed;	// ~10.3 m/s terminal velocity at Speed = 1.0
		fallScroll1 = PositiveFmod(fallScroll1 + fallRate * dt, kGridRepeat * kTier1CellZ);
		fallScroll2 = PositiveFmod(fallScroll2 + fallRate * 0.92 * dt, kGridRepeat * kTier2CellZ);

		Sky* sky = Tes ? Tes->sky : nullptr;
		const float rawWindSpeed = sky ? std::clamp(sky->windSpeed, 0.0f, 1.0f) : 0.25f;
		const float windAngle = sky ? sky->windDirection : 0.65f;
		// Subtle gust breath so rain sheets feel alive without popping cell columns
		const float gust = 1.0f + 0.12f * sinf((float)fmod(now * 0.55, 6283.1853));
		const float slantMag = std::clamp((0.08f + 0.22f * rawWindSpeed) * worldWind * gust, 0.0f, 0.52f);
		const float targetKx = cosf(windAngle) * slantMag;
		const float targetKy = sinf(windAngle) * slantMag;
		if (dt > 0.0) {
			const float alpha = 1.0f - expf((float)(-dt * 2.0));
			smoothWindKx += (targetKx - smoothWindKx) * alpha;
			smoothWindKy += (targetKy - smoothWindKy) * alpha;
		}
		else {
			smoothWindKx = targetKx;
			smoothWindKy = targetKy;
		}
	}

	const double cx = (double)TheRenderManager->CameraPosition.x;
	const double cy = (double)TheRenderManager->CameraPosition.y;
	const double cz = (double)TheRenderManager->CameraPosition.z;
	const double sx = cx + (double)smoothWindKx * cz;
	const double sy = cy + (double)smoothWindKy * cz;

	float waterHeight = -1e6f;
	auto waterIt = TheShaderManager->FindConstant("TESR_WaterSettings");
	if (waterIt != TheShaderManager->ConstantsTable.end() && waterIt->second) {
		waterHeight = waterIt->second->x;
	}

	Constants.WorldWind.x = smoothWindKx;
	Constants.WorldWind.y = smoothWindKy;
	Constants.WorldWind.z = (float)PositiveFmod(now, 10000.0);

	Constants.WorldOrigin1 = D3DXVECTOR4(
		(float)PositiveFmod(sx, kGridRepeat * kTier1CellXY),
		(float)PositiveFmod(sy, kGridRepeat * kTier1CellXY),
		(float)PositiveFmod(cz + fallScroll1, kGridRepeat * kTier1CellZ),
		waterHeight);
	Constants.WorldOrigin2 = D3DXVECTOR4(
		(float)PositiveFmod(sx, kGridRepeat * kTier2CellXY),
		(float)PositiveFmod(sy, kGridRepeat * kTier2CellXY),
		(float)PositiveFmod(cz + fallScroll2, kGridRepeat * kTier2CellZ),
		std::clamp(TheShaderManager->ShaderConst.SunAmount.x, 0.0f, 1.0f));

	// Live flashlight beam for illuminating falling raindrops in the dark
	FlashlightDeferred::FrameState fs;
	if (FlashlightDeferred::BuildFrameState(fs) && fs.reach > 1.0f && fs.reach <= 12000.0f) {
		float scale = 1.0f;
		if (const PBRShaders* pbr = TheShaderManager->Shaders.PBR)
			if (pbr->Constants.LinearScales.x > 0.0f) scale = pbr->Constants.LinearScales.x;
		Constants.FlashPosReach = D3DXVECTOR4(fs.pos.x, fs.pos.y, fs.pos.z, fs.reach);
		Constants.FlashDirCos = D3DXVECTOR4(fs.axis.x, fs.axis.y, fs.axis.z, fs.cosOuter);
		Constants.FlashColorInner = D3DXVECTOR4(fs.linearColor.x * scale, fs.linearColor.y * scale, fs.linearColor.z * scale, fs.cosInner);
	}
	else {
		Constants.FlashPosReach = D3DXVECTOR4(0.0f, 0.0f, 0.0f, 0.0f);
		Constants.FlashDirCos = D3DXVECTOR4(0.0f, 0.0f, 1.0f, 0.0f);
		Constants.FlashColorInner = D3DXVECTOR4(0.0f, 0.0f, 0.0f, 0.0f);
	}
}

void RainEffect::UpdateSettings() {
	const char* section = "Shaders.Precipitations.Main";
	SettingManager* cfg = TheSettingManager;
	Constants.Data.y = cfg->GetSettingF(section, "VerticalScale");
	Constants.Data.z = cfg->GetSettingF(section, "Speed");
	Constants.Data.w = cfg->GetSettingF(section, "Opacity");

	Constants.Aspect.x = cfg->GetSettingF(section, "Refraction");
	Constants.Aspect.y = cfg->GetSettingF(section, "Coloring");
	Constants.Aspect.z = cfg->GetSettingF(section, "Bloom");
	// UNOFFICIAL 2026-10-17 (Precipitations.fx.hlsl): skip the rain layers behind each pixel (they add exactly 0). A key missing
	// from the user's settings file reads the shipped default (on); only a key missing from the DEFAULTS toml reads 0 = off.
	// Note (fixes-b #37): GetOrtho samples with tex2Dlod level 0 whether this option is on or off (identical unless a driver
	// anisotropic override acts in minification).
	Constants.Aspect.w = cfg->GetSettingI(section, "SkipHiddenLayers") != 0 ? 1.0f : 0.0f;

	// UNOFFICIAL 2026-12-20 World-space volumetric rain settings (all live)
	WorldSpace = cfg->GetSettingI(section, "WorldSpace") != 0;
	Constants.WorldData.x = std::clamp(cfg->GetSettingF(section, "WorldDensity"), 0.0f, 1.5f);
	Constants.WorldData.y = std::clamp(cfg->GetSettingF(section, "WorldSpeed"), 0.2f, 3.0f);
	Constants.WorldData.z = std::clamp(cfg->GetSettingF(section, "WorldOpacity"), 0.0f, 2.0f);
	Constants.WorldData.w = std::clamp(cfg->GetSettingF(section, "WorldDropSize"), 0.3f, 3.0f);
	Constants.WorldAspect.x = std::clamp(cfg->GetSettingF(section, "WorldStreakLength"), 0.3f, 3.0f);
	Constants.WorldAspect.y = std::clamp(cfg->GetSettingF(section, "WorldDistance"), 400.0f, 3200.0f);
	Constants.WorldAspect.z = std::clamp(cfg->GetSettingF(section, "WorldRefraction"), 0.0f, 2.5f);
	Constants.WorldAspect.w = std::clamp(cfg->GetSettingF(section, "WorldSplashes"), 0.0f, 2.0f);
	Constants.WorldWind.w = std::clamp(cfg->GetSettingF(section, "WorldWind"), 0.0f, 3.0f);
}

UINT RainEffect::Technique() {
	if (!WorldSpace || !Effect) return 0;
	// Prefer technique 1 whenever either the Vulkan world-space shader or D3D9 technique 1 is present
	if (Effect->GetTechnique(1)) return 1;
	if (DxvkCompute::PassesOn() && DxvkCompute::HasSpirv("PrecipitationsWorld")) return 1;
	return 0;
}

void RainEffect::RegisterConstants() {
	ShaderManager* sm = TheShaderManager;
	sm->RegisterConstant("TESR_RainData", &Constants.Data);
	sm->RegisterConstant("TESR_RainAspect", &Constants.Aspect);
	sm->RegisterConstant("TESR_RainWorldData", &Constants.WorldData);
	sm->RegisterConstant("TESR_RainWorldAspect", &Constants.WorldAspect);
	sm->RegisterConstant("TESR_RainWorldWind", &Constants.WorldWind);
	sm->RegisterConstant("TESR_RainWorldOrigin1", &Constants.WorldOrigin1);
	sm->RegisterConstant("TESR_RainWorldOrigin2", &Constants.WorldOrigin2);
	sm->RegisterConstant("TESR_RainFlashPos", &Constants.FlashPosReach);
	sm->RegisterConstant("TESR_RainFlashDir", &Constants.FlashDirCos);
	sm->RegisterConstant("TESR_RainFlashColor", &Constants.FlashColorInner);
}

bool RainEffect::ShouldRender() {
	const auto& game = TheShaderManager->GameState;
	if (game.isUnderwater || !game.isExterior) return false;
	return Constants.Data.x > 0.0f;
};

void RainEffect::OnDeviceLost() {
	DxvkCompute::Drop(extPass.Pipeline);
	extPass.Tried = false;
	DxvkCompute::Drop(extWorldPass.Pipeline);
	extWorldPass.Tried = false;
	DxvkCompute::Drop(extWorldUniforms.Buffer);
}

// UNOFFICIAL 2026-10-25 (NVR DXVK): technique 0 = Precipitations.frag (legacy layers),
// technique 1 = PrecipitationsWorld.frag (UNOFFICIAL 2026-12-20 true 3D world-space volumetric rain).
bool RainEffect::ExtRender(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget, IDirect3DSurface9* RenderedSurface, UINT techniqueIndex, bool ClearRenderTarget, IDirect3DSurface9* SourceBuffer) {
	ShadowsExteriorEffect* shadows = TheShaderManager->Effects.ShadowsExteriors;
	if (!shadows) return false;

	if (techniqueIndex == 0) {
		struct Push { D3DXMATRIX shadowCameraToLight, viewTransform; D3DXVECTOR4 viewScale, rainData, rainAspect, sunDirection, sunColor; UInt32 samplerIndex; UInt32 pad[3]; } push = {};
		push.shadowCameraToLight = shadows->ShadowMaps[ShadowsExteriorEffect::MapOrtho].ShadowCameraToLight;
		push.viewTransform = TheRenderManager->viewMatrix;
		push.viewScale = D3DXVECTOR4(TheRenderManager->projMatrix._11, TheRenderManager->projMatrix._22, TheRenderManager->CameraData.y, TheShaderManager->ShaderConst.GameTime.z);
		push.rainData = Constants.Data;
		push.rainAspect = Constants.Aspect;
		push.sunDirection = TheShaderManager->ShaderConst.SunDir;
		push.sunColor = TheShaderManager->ShaderConst.sunColor;
		IDirect3DBaseTexture9* textures[] = { TheTextureManager->SourceTexture,
			TheShaderManager->Effects.CombineDepth ? TheShaderManager->Effects.CombineDepth->Textures.CombinedDepthTexture : nullptr,
			shadows->ShadowMapOrthoTexture,
			TheShaderManager->Effects.Bloom ? TheShaderManager->Effects.Bloom->Textures.BloomTexture[0] : nullptr };
		return ExtTexturePass(Device, RenderTarget, RenderedSurface, SourceBuffer, extPass, "Precipitations", textures, _countof(textures), &push, sizeof(push), 208);
	}

	if (techniqueIndex != 1) return false;

	IDirect3DBaseTexture9* sceneTex = TheTextureManager->RenderedTexture;
	IDirect3DBaseTexture9* depthTex = TheShaderManager->Effects.CombineDepth ? TheShaderManager->Effects.CombineDepth->Textures.CombinedDepthTexture : nullptr;
	IDirect3DBaseTexture9* orthoTex = shadows->ShadowMapOrthoTexture;
	IDirect3DBaseTexture9* bloomTex = (TheShaderManager->Effects.Bloom && TheShaderManager->Effects.Bloom->Enabled)
		? TheShaderManager->Effects.Bloom->Textures.BloomTexture[0] : nullptr;
	if (!sceneTex || !depthTex || !orthoTex) return false;

	ID3D9NvrExtSampler* linClamp = DxvkCompute::LinearClamp();
	if (!linClamp) return false;

	struct RainWorldUniforms {
		D3DXMATRIX  shadowCameraToLight; // 0
		D3DXMATRIX  viewTransform;       // 64
		D3DXVECTOR4 viewScale;           // 128: x proj._11, y proj._22, z farZ, w timeWrapped
		D3DXVECTOR4 camPos;              // 144: xyz camera world pos, w waterHeight
		D3DXVECTOR4 rainData;            // 160: x amount, y WorldDensity, z WorldSpeed, w WorldOpacity
		D3DXVECTOR4 worldParamsA;        // 176: x WorldDropSize, y WorldStreakLength, z WorldDistance, w WorldRefraction
		D3DXVECTOR4 worldParamsB;        // 192: x WorldSplashes, y bloomAvail, z rcpW, w rcpH
		D3DXVECTOR4 windData;            // 208: x windKx, y windKy, z sunAmount, w WorldWind
		D3DXVECTOR4 origin1;             // 224: xyz Tier-1 sheared wrapped origin, w 0
		D3DXVECTOR4 origin2;             // 240: xyz Tier-2 sheared wrapped origin, w 0
		D3DXVECTOR4 sunDirection;        // 256: xyz sunDir, w 0
		D3DXVECTOR4 sunColor;            // 272: rgb sunColor (display), w 0
		D3DXVECTOR4 sunAmbient;          // 288: rgb sunAmbient (display), w 0
		D3DXVECTOR4 fogColor;            // 304: rgb fogColor (display), w 0
		D3DXVECTOR4 flashPosReach;       // 320: xyz camera-relative pos, w reach (0 = off)
		D3DXVECTOR4 flashDirCos;         // 336: xyz axis, w cosOuter
		D3DXVECTOR4 flashColorInner;     // 352: rgb linear color, w cosInner
	} u = {};
	static_assert(sizeof(RainWorldUniforms) == 368, "RainWorldUniforms std140 layout");

	u.shadowCameraToLight = shadows->ShadowMaps[ShadowsExteriorEffect::MapOrtho].ShadowCameraToLight;
	u.viewTransform = TheRenderManager->viewMatrix;
	u.viewScale = D3DXVECTOR4(TheRenderManager->projMatrix._11, TheRenderManager->projMatrix._22, TheRenderManager->CameraData.y, Constants.WorldWind.z);
	u.camPos = D3DXVECTOR4(TheRenderManager->CameraPosition.x, TheRenderManager->CameraPosition.y, TheRenderManager->CameraPosition.z, Constants.WorldOrigin1.w);
	u.rainData = D3DXVECTOR4(Constants.Data.x, Constants.WorldData.x, Constants.WorldData.y, Constants.WorldData.z);
	u.worldParamsA = D3DXVECTOR4(Constants.WorldData.w, Constants.WorldAspect.x, Constants.WorldAspect.y, Constants.WorldAspect.z);
	u.worldParamsB = D3DXVECTOR4(
		Constants.WorldAspect.w,
		bloomTex ? 1.0f : 0.0f,
		TheRenderManager->width > 0 ? 1.0f / (float)TheRenderManager->width : 0.0f,
		TheRenderManager->height > 0 ? 1.0f / (float)TheRenderManager->height : 0.0f);
	u.windData = D3DXVECTOR4(Constants.WorldWind.x, Constants.WorldWind.y, Constants.WorldOrigin2.w, Constants.WorldWind.w);
	u.origin1 = D3DXVECTOR4(Constants.WorldOrigin1.x, Constants.WorldOrigin1.y, Constants.WorldOrigin1.z, 0.0f);
	u.origin2 = D3DXVECTOR4(Constants.WorldOrigin2.x, Constants.WorldOrigin2.y, Constants.WorldOrigin2.z, 0.0f);
	u.sunDirection = TheShaderManager->ShaderConst.SunDir;
	u.sunColor = TheShaderManager->ShaderConst.sunColor;
	u.sunAmbient = TheShaderManager->ShaderConst.sunAmbient;
	u.fogColor = TheShaderManager->ShaderConst.fogColor;
	u.flashPosReach = Constants.FlashPosReach;
	u.flashDirCos = Constants.FlashDirCos;
	u.flashColorInner = Constants.FlashColorInner;

	if (!ExtUniforms(extWorldUniforms, &u, sizeof(u)) || !extWorldUniforms.Buffer) return false;

	struct Push { UInt32 linearClamp; UInt32 pad[3]; } push = {};
	if (!extWorldPass.Tried) {
		extWorldPass.Tried = true;
		NVR_EXT_BINDING_DESC bindings[6] = {};
		for (UINT i = 0; i < 4; i++) {
			bindings[i].Set = 1; bindings[i].Binding = i; bindings[i].Type = NVR_EXT_BIND_SAMPLED_IMAGE; bindings[i].Slot = i; bindings[i].ViewType = NVR_EXT_VIEW_2D;
		}
		bindings[4].Set = 2; bindings[4].Binding = 0; bindings[4].Type = NVR_EXT_BIND_UNIFORM_BUFFER; bindings[4].Slot = 0; bindings[4].ViewType = NVR_EXT_VIEW_2D;
		bindings[5].Type = NVR_EXT_BIND_SAMPLER; bindings[5].Slot = 0; bindings[5].PushOffset = 0;
		extWorldPass.Pipeline = DxvkCompute::CreateGraphicsPipeline("PrecipitationsWorld", bindings, _countof(bindings), sizeof(push), true);
	}
	if (!extWorldPass.Pipeline) return false;

	NVR_EXT_RESOURCE_BINDING res[6] = {};
	res[0].Slot = 0; res[0].Type = NVR_EXT_BIND_SAMPLED_IMAGE; res[0].pResource = sceneTex;
	res[1].Slot = 1; res[1].Type = NVR_EXT_BIND_SAMPLED_IMAGE; res[1].pResource = depthTex;
	res[2].Slot = 2; res[2].Type = NVR_EXT_BIND_SAMPLED_IMAGE; res[2].pResource = orthoTex;
	res[3].Slot = 3; res[3].Type = NVR_EXT_BIND_SAMPLED_IMAGE; res[3].pResource = bloomTex ? bloomTex : sceneTex;
	res[4].Slot = 0; res[4].Type = NVR_EXT_BIND_UNIFORM_BUFFER; res[4].pResource = extWorldUniforms.Buffer;
	res[5].Slot = 0; res[5].Type = NVR_EXT_BIND_SAMPLER; res[5].pResource = linClamp;
	return ExtFullScreen(Device, RenderTarget, RenderedSurface, SourceBuffer, extWorldPass.Pipeline, res, _countof(res), &push, sizeof(push), true);
}
