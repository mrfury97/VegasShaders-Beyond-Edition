#include "VolumetricLight.h"
#include "../../core/RainState.h"	// UNOFFICIAL 2026-11-21 the one rain clock
#include "../../core/TemporalBackbone.h"	// UNOFFICIAL 2026-11-01 SharedNoise
#include "../../core/GpuProfiler.h"
#include "../../core/DxvkCompute.h"	// UNOFFICIAL 2026-10-25 (NVR DXVK)
#include "../../core/Diagnostics.h"	// UNOFFICIAL 2026-11-01 the report burst's VL stages (only while Diagnostics::VLCapturing)
#include "../../core/RtFogVisibility.h"	// UNOFFICIAL 2026-11-07 (ptaaa-fog) RT fog visibility

static void ReadLook(const char* section, VolumetricLightEffect::LookStruct& look) {
	look.Strength = std::clamp(TheSettingManager->GetSettingF(section, "Strength"), 0.0f, 10.0f);
	look.Darken = std::clamp(TheSettingManager->GetSettingF(section, "Darken"), 0.0f, 1.0f);
	look.Density = std::clamp(TheSettingManager->GetSettingF(section, "Density"), 0.0f, 10.0f);
	look.MaxDistance = std::clamp(TheSettingManager->GetSettingF(section, "MaxDistance"), 100.0f, 30000.0f);
	look.Anisotropy = std::clamp(TheSettingManager->GetSettingF(section, "Anisotropy"), 0.0f, 0.9f);
}

void VolumetricLightEffect::UpdateSettings() {
	// UNOFFICIAL 2026-10-18: the frames drawn with the settings that are about to be replaced. 2026-10-19: only while the F10
	// profile runs (as the 240-frame report): every settings change reruns this, so dragging a menu slider wrote dozens of lines.
	if (GpuTimer::Enabled) ReportHistory("settings changed");
	const char* section = "Shaders.VolumetricLight.Main";
	ReadLook(section, Settings.Day);
	ReadLook("Shaders.VolumetricLight.Night", Settings.Night);
	Settings.Steps = std::clamp(TheSettingManager->GetSettingI(section, "Steps"), 4, 48);
	Settings.Temporal = std::clamp(TheSettingManager->GetSettingF(section, "Temporal"), 0.0f, 0.97f);
	// UNOFFICIAL 2026-11-09 TemporalJitterFix (core/TemporalBackbone.h ShiftReprojection; missing key: on)
	{ SettingManager::Configuration::ConfigNode node; Settings.JitterFix = !TheSettingManager->Config.FillNode(&node, section, "TemporalJitterFix") || node.BoolValue; }
	Settings.BlurRadius = std::clamp(TheSettingManager->GetSettingF(section, "BlurRadius"), 0.0f, 8.0f);
	Settings.RainStrength = std::clamp(TheSettingManager->GetSettingF(section, "RainStrength"), 0.0f, 1.0f);
	Settings.Froxels = TheSettingManager->GetSettingI(section, "Froxels") != 0;
	Settings.FogVolume = TheSettingManager->GetSettingI("Shaders.VolumetricFog.Main", "FogVolume") != 0;
}

void VolumetricLightEffect::RegisterConstants() {
	TheShaderManager->RegisterConstant("TESR_VolumetricLightData", &Constants.Data);
	TheShaderManager->RegisterConstant("TESR_VolumetricLightData2", &Constants.Data2);
	TheShaderManager->RegisterConstant("TESR_VolumetricLightData3", &Constants.Data3);
	TheShaderManager->RegisterConstant("TESR_VolumetricLightLayout", &Constants.Layout);
	TheShaderManager->RegisterConstant("TESR_VolumetricLightReproject", (D3DXVECTOR4*)&Constants.Reproject);
	TheShaderManager->RegisterConstant("TESR_VolumetricLightGridLayout", &Constants.GridLayout);
	TheShaderManager->RegisterConstant("TESR_VolumetricLightGridData", &Constants.GridData);
	TheShaderManager->RegisterConstant("TESR_VolumetricLightRt", &Constants.Rt);	// UNOFFICIAL 2026-11-07 (ptaaa-fog)
}

static float VolLightDayBlend() {
	// Once SunDir switches to the moon (dayLight <= 0.50, where ShadowFade.x == 1 hides the swap),
	// immediately use the full Night look instead of blending Day settings into early moonlight until 21:00.
	const float t = std::clamp((TheShaderManager->GameState.dayLight - 0.50f) / 0.15f, 0.0f, 1.0f);
	return t * t * (3.0f - 2.0f * t);
}

float VolumetricLightEffect::GridDistance() const {	// UNOFFICIAL 2026-11-07 (ptaaa-fog): as UpdateConstants' Data.w
	const float expanded = RtFogVisibility::ExpandedGridDistance();	// UNOFFICIAL 2026-11-13 (rtvol2) Expanded: its own reach
	if (expanded > 0.0f) return expanded;
	const float day = VolLightDayBlend();
	return std::lerp(Settings.Night.MaxDistance, Settings.Day.MaxDistance, day);
}

// UNOFFICIAL 2026-11-13 (rtvol2) [Shaders.VolumetricLight.RT] Expanded (core/RtFogVisibility.h ExpandedLook): while the last trace was the
// expanded one, the grid reaches its distance at its density (scaled by night as the Night section scales the day's), and GridData z / w
// carry the height falloff and the sun glow to the grid and every composite that reads it (this .fx, the Vulkan VolumetricLight passes,
// the fog's FogGridAir / FogGridLight, D3D9 and Vulkan). z, w 0: exactly the old formulas.
void VolumetricLightEffect::ApplyExpandedLook() {
	Constants.GridData.z = 0.0f;
	Constants.GridData.w = 0.0f;
	expandedComposite = false;
	RtFogVisibility::Look look;
	if (!RtFogVisibility::ExpandedLook(look)) return;
	const float day = VolLightDayBlend();
	const float nightScale = Settings.Day.Density > 1.0e-6f ? std::lerp(Settings.Night.Density, Settings.Day.Density, day) / Settings.Day.Density : 1.0f;
	Constants.Data.w = look.distance;
	Constants.Data.z = look.density * nightScale * 0.001f;
	expandedComposite = true;	// this effect's own composite draws the light this frame (the fog's has no room for these terms)
	// the height falloff: the grid (GridLight, GridAirAt) and the march (MarchPS: its lit and all-air shares both), so FSR / DLSS frames
	// (a RenderScale rect: the march runs) get it too
	Constants.GridData.z = look.heightInv;
	// the tight lobe: its g in hundredths as the whole part, its share (at most 0.9) as the fraction
	if (look.glow > 0.0f) Constants.GridData.w = floorf(std::clamp(look.sharpness, 0.6f, 0.95f) * 100.0f + 0.5f) + std::clamp(look.glow, 0.0f, 0.9f);
}

void VolumetricLightEffect::RegisterTextures() {
	const int vlDiv = TheSettingManager->SettingsMain.Main.GodRaysLowRes ? 4 : 2;
	const UINT w = MaxQuality::Reduced(TheRenderManager->width, vlDiv), h = MaxQuality::Reduced(TheRenderManager->height, vlDiv);
	TheTextureManager->InitTexture("TESR_VolumetricLightMarch", &Textures.MarchTexture, &Textures.MarchSurface, w, h, D3DFMT_A16B16G16R16F);
	TheTextureManager->InitTexture("TESR_VolumetricLightBuffer", &Textures.BlurTexture, &Textures.BlurSurface, w, h, D3DFMT_A16B16G16R16F);
	TheTextureManager->InitTexture("TESR_VolumetricLightTemp", &Textures.TempTexture, &Textures.TempSurface, w, h, D3DFMT_A16B16G16R16F);
	TheTextureManager->InitTexture("TESR_VolumetricLightHistory", &Textures.HistoryTexture, &Textures.HistorySurface, w, h, D3DFMT_A16B16G16R16F);
	Constants.Layout = D3DXVECTOR4(1.0f / w, 1.0f / h, 0.0f, 0.0f);

	// UNOFFICIAL 2026-10-14 froxel grid: one column per 16 x 16 pixels, its 64 slices in 8 x 8 tiles (1280 x 720 at 1440p,
	// 7.4 MB each). Made whatever the setting, so it can be switched on in game.
	const UINT gw = (TheRenderManager->width + 15) / 16, gh = (TheRenderManager->height + 15) / 16;
	TheTextureManager->InitTexture("TESR_VolumetricLightGrid", &Textures.GridTexture, &Textures.GridSurface, gw * 8, gh * 8, D3DFMT_A16B16G16R16F);
	TheTextureManager->InitTexture("TESR_VolumetricLightGridTemp", &Textures.GridTempTexture, &Textures.GridTempSurface, gw * 8, gh * 8, D3DFMT_A16B16G16R16F);
	Constants.GridLayout = D3DXVECTOR4((float)gw, (float)gh, 1.0f / (gw * 8), 1.0f / (gh * 8));
	// UNOFFICIAL 2026-11-07 (ptaaa-fog) the traced sun visibility per cell, the same layout (core/RtFogVisibility.h; 1.8 MB at 1440p). Made
	// whatever the settings (the RT core copies into it only while it traces; TESR_VolumetricLightRt.x 0 = never read)
	// G16R16F: .r = visibility [0,1], .g = 1 traced / 0 occluded-skipped (VolumetricLightTileDepth.frag)
	TheTextureManager->InitTexture("TESR_RtFogVisibility", &Textures.RtVisibilityTexture, &Textures.RtVisibilitySurface, gw * 8, gh * 8, D3DFMT_G16R16F);
}

// UNOFFICIAL 2026-10-18: one line on what the march's history did since the last report (only when it drew; the froxel grid has none).
void VolumetricLightEffect::ReportHistory(const char* when) {
	if (!stats.drawn) return;
	char text[256];
	stats.Describe(text, sizeof(text));
	Logger::Log("UNOFFICIAL VolumetricLight temporal history (%s, Temporal %.2f): %s", when, Settings.Temporal, text);
	stats.Reset();
}

void VolumetricLightEffect::UpdateConstants() {
	// Day and night looks, blended right above the sun<->moon swap (dayLight 0.50 -> 0.65) so early moonlight gets full Night look.
	const float day = VolLightDayBlend();
	const LookStruct& d = Settings.Day;
	const LookStruct& n = Settings.Night;

	// Fade: the sun shadows' own fade (ShadowFade.x, 1 = no shadows: sunrise, sunset, a dim moon), less in rain, as set.
	const ShadowsExteriorEffect* shadows = TheShaderManager->Effects.ShadowsExteriors;
	float fade = 1.0f - std::clamp(shadows->Constants.ShadowFade.x, 0.0f, 1.0f);
	fade *= std::lerp(1.0f, Settings.RainStrength, RainState::Rain());	// (2026-11-21 the one rain clock, core/RainState.h)

	Constants.Data.x = std::lerp(n.Strength, d.Strength, day);
	Constants.Data.y = std::lerp(n.Darken, d.Darken, day);
	Constants.Data.z = std::lerp(n.Density, d.Density, day) * 0.001f;
	Constants.Data.w = std::lerp(n.MaxDistance, d.MaxDistance, day);
	Constants.Data2.x = (float)Settings.Steps;
	Constants.Data2.y = std::lerp(n.Anisotropy, d.Anisotropy, day);
	Constants.Data2.z = fade;
	Constants.Data3.y = Settings.BlurRadius;
	ApplyExpandedLook();	// UNOFFICIAL 2026-11-13 (rtvol2): Data.z / w and GridData.z / w; nothing (z, w 0) while it is off

	// The grid's lit share is scaled to about 1 for a view through the whole grid (the half-float grid would round the
	// small per-cell values of thin air away), and divided back out where it is read.
	const float depth = Constants.Data.z * Constants.Data.w;
	Constants.GridData.y = depth > 1.0e-4f ? 1.0f / (1.0f - expf(-depth)) : 1.0f;
	VolumetricFogEffect* fog = TheShaderManager->Effects.VolumetricFog;
	// (UNOFFICIAL 2026-10-18: not with ClassicLook or the FogReference diagnostic either: that fog reads none of the fog volume.)
	Constants.GridData.x = Settings.FogVolume && fog && fog->Enabled && !fog->IsLegacy() && !fog->IsClassic() && !fog->referenceTest ? 1.0f : 0.0f;
}

bool VolumetricLightEffect::ShouldRender() {
	const ShadowsExteriorEffect* shadows = TheShaderManager->Effects.ShadowsExteriors;
	return TheShaderManager->GameState.isExterior && !TheShaderManager->GameState.isUnderwater &&
		shadows && shadows->Constants.ShadowFade.y > 0.0f &&	// the sun's shadow maps are drawn this frame
		Constants.Data2.z > 0.001f && (Constants.Data.x > 0.0f || Constants.Data.y > 0.0f) &&
		Textures.MarchSurface && Textures.BlurSurface && Textures.TempSurface && Textures.HistorySurface;
}

// The half-resolution passes, into the effect's own buffers (techniques: 1 March, 3 Temporal, 2 Blur X, 4 Blur Y).
// With Temporal on: March -> March buffer, Temporal -> Temp (copied to History for next frame), Blur X -> March,
// Blur Y -> Buffer. Off: March -> Temp, then the same blurs. The composite (technique 0) then reads Buffer.
void VolumetricLightEffect::RenderBuffers(IDirect3DDevice9* Device) {
	// UNOFFICIAL 2026-11-07 (ptaaa-fog) the traced sun visibility in the air (core/RtFogVisibility.h), when the RT core traced it this frame
	// (x 0: the cascades, as before). Both paths read it: the grid's cells and the march's samples.
	Constants.Rt = RtFogVisibility::Constant(Constants.Data.w);
	if (CompositeTechnique() == 8) {
		const UINT now = TheFrameRateManager->FrameNumber;
		if (TheSettingManager->SettingsMain.Main.GodRaysLowRes && Constants.Rt.x <= 0.0f) {
			static UINT lastGridFrame = 0;
			static D3DXVECTOR3 lastGridPos(0.0f, 0.0f, 0.0f);
			static D3DXVECTOR3 lastGridFwd(0.0f, 0.0f, 0.0f);
			static bool lastGridRect = false;
			const D3DXVECTOR4& cp = TheRenderManager->CameraPosition;
			const D3DXMATRIX& iv = TheRenderManager->InvViewMatrix;
			const D3DXVECTOR3 pos(cp.x, cp.y, cp.z);
			const D3DXVECTOR3 fwd(iv._31, iv._32, iv._33);
			const float dx = pos.x - lastGridPos.x, dy = pos.y - lastGridPos.y, dz = pos.z - lastGridPos.z;
			const float dotFwd = fwd.x * lastGridFwd.x + fwd.y * lastGridFwd.y + fwd.z * lastGridFwd.z;
			if (lastGridFrame + 1 == now && !RenderRect::ScaleChanged() && RenderRect::Active() == lastGridRect &&
				(dx * dx + dy * dy + dz * dz) < 16.0f * 16.0f && dotFwd > 0.998f) {
				haveHistory = false;
				lastRenderedFrame = now;
				return;
			}
			lastGridFrame = now;
			lastGridPos = pos;
			lastGridFwd = fwd;
			lastGridRect = RenderRect::Active();
		}
		// UNOFFICIAL 2026-10-14 froxel grid: light the cells, then the two summing passes (techniques 5, 6, 7).
		static GpuTimer gridTimers[3] = { GpuTimer("  VL grid light"), GpuTimer("  VL grid sum rows"), GpuTimer("  VL grid sum carry") };
		auto gridPass = [&](IDirect3DSurface9* target, UINT technique) {
			GpuProfileScope gpuPass(gridTimers[technique - 5], Device);
			Device->SetRenderTarget(0, target);
			Render(Device, target, target, technique, false, target);
		};
		// The fog's 3D noise on stage 9 (NVR_FogNoise) while the cells are lit, for the fog volume.
		if (!fogNoiseLoaded) {
			fogNoiseLoaded = true;
			fogNoise = TheTextureManager->GetFileTexture("Data\\Textures\\Effects\\NoiseVolume.dds", TextureRecord::TextureRecordType::VolumeBuffer);
		}
		IDirect3DBaseTexture9* noise = fogNoise;
		const bool bindNoise = Constants.GridData.x > 0.5f && noise;
		if (bindNoise) {
			Device->SetTexture(9, noise);
			TheRenderManager->renderState->NoteDeviceTexture(9, noise);
			const DWORD states[][2] = { {D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP}, {D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP}, {D3DSAMP_ADDRESSW, D3DTADDRESS_WRAP},
				{D3DSAMP_MAGFILTER, D3DTEXF_LINEAR}, {D3DSAMP_MINFILTER, D3DTEXF_LINEAR}, {D3DSAMP_MIPFILTER, D3DTEXF_LINEAR} };
			for (const auto& s : states) TheRenderManager->SetSamplerState(9, (D3DSAMPLERSTATETYPE)s[0], s[1]);
		}
		{
			// Suspend RenderRect for the 8x8 froxel atlas passes so D3D9 fallback never clips the atlas viewport under RenderScale < 1.0.
			RenderRect::Suspend suspendRect;
			const D3DXVECTOR4 savedScale = TAAEffect::RenderScaleConstant;
			TAAEffect::RenderScaleConstant = D3DXVECTOR4(1.0f, 1.0f, 1.0f, 1.0f);
			gridPass(Textures.GridSurface, 5);
			if (bindNoise) {
				Device->SetTexture(9, nullptr);
				TheRenderManager->renderState->NoteDeviceTexture(9, nullptr);
			}
			gridPass(Textures.GridTempSurface, 6);
			gridPass(Textures.GridSurface, 7);
			TAAEffect::RenderScaleConstant = savedScale;
		}
		haveHistory = false;	// the march's history is stale when it is switched back
		lastRenderedFrame = TheFrameRateManager->FrameNumber;
		return;
	}
	const bool temporal = Settings.Temporal > 0.0f;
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
	// UNOFFICIAL 2026-10-27 RenderScale v2: a history drawn at another scale (or native vs rect) holds other texels
	if (RenderRect::ScaleChanged() || RenderRect::Active() != lastRect) usable = false;
	lastRect = RenderRect::Active();
	const D3DXVECTOR4 camPos = TheRenderManager->CameraPosition;
	if (usable) {
		const double dx = (double)camPos.x - lastCameraPos.x, dy = (double)camPos.y - lastCameraPos.y,
			dz = (double)camPos.z - lastCameraPos.z;
		usable = dx * dx + dy * dy + dz * dz < 500.0 * 500.0;
	}
	stats.Note(temporal, haveHistory, drewLastFrame, usable);
	EffectStatus::History(StatusSlot, Name, EffectStatus::HistoryWhy(temporal, haveHistory, drewLastFrame, usable));	// UNOFFICIAL 2026-11-01
	if (GpuTimer::Enabled && stats.drawn >= 240) ReportHistory("240 frames");
	if (usable) {
		// Camera-relative world position p -> last frame's view: (p + cameraNow - cameraLast) * Rlast, then last frame's
		// projection. Worked out round the two camera positions in double precision (the Mojave's coordinates run past
		// 100 000 units, where float rounding would lose the few units the camera moves between frames).
		const double move[3] = { (double)camPos.x - lastCameraPos.x, (double)camPos.y - lastCameraPos.y,
			(double)camPos.z - lastCameraPos.z };
		D3DXMATRIX toLastView;
		for (int i = 0; i < 3; i++) {
			for (int j = 0; j < 3; j++) toLastView.m[i][j] = lastView.m[i][j];
			toLastView.m[i][3] = 0.0f;
		}
		for (int j = 0; j < 3; j++)
			toLastView.m[3][j] = (float)(move[0] * lastView.m[0][j] + move[1] * lastView.m[1][j] + move[2] * lastView.m[2][j]);
		toLastView.m[3][3] = 1.0f;
		D3DXMatrixMultiply(&Constants.Reproject, &toLastView, &lastProj);
		// UNOFFICIAL 2026-11-09 TemporalJitterFix: the march was drawn from this frame's jittered depth, the history from last frame's
		// (the temporal pass, D3D9 and Compute/VolumetricLightTemporal.frag, reads the history where the jitter's change puts it)
		if (Settings.JitterFix) TemporalBackbone::ShiftReprojection(Constants.Reproject, TemporalBackbone::DepthJitter() - lastJitter);
	}
	Constants.Data3.x = usable ? Settings.Temporal : 0.0f;
	// UNOFFICIAL 2026-11-01 SharedNoise: with Temporal the shared index (own offset); without, the march's noise moves only while TAA /
	// FSR / DLSS averages frames (else frame 0, as before). Off: FrameNumber % 64 with Temporal, 0 without.
	Constants.Data2.w = sharedNoise ? (float)(temporal ? TemporalBackbone::EffectIndex(TemporalBackbone::OffsetVolumetricLight, 64) : TemporalBackbone::NoiseIndex() % 64) :
		temporal ? (float)(now % 64) : 0.0f;

	// UNOFFICIAL 2026-10-13: F10 timers per pass (technique 1 march, 3 temporal, 2 / 4 blur).
	static GpuTimer passTimers[5] = { GpuTimer("  VL composite"), GpuTimer("  VL march (half)"), GpuTimer("  VL blur X (half)"),
		GpuTimer("  VL temporal (half)"), GpuTimer("  VL blur Y (half)") };
	auto pass = [&](IDirect3DSurface9* target, UINT technique) {
		GpuProfileScope gpuPass(passTimers[technique], Device);
		Device->SetRenderTarget(0, target);
		Render(Device, target, target, technique, false, target);
	};
	// The stage probes (EFFECT_PROBE: no-ops unless they run, FlashStages) see the same buffers, so an automatic FLASH lists them too.
	if (temporal) {
		pass(Textures.MarchSurface, 1);
		EFFECT_PROBE("VolumetricLight march", Textures.MarchSurface);
		EFFECT_PROBE("VolumetricLight history", Textures.HistorySurface);
		pass(Textures.TempSurface, 3);
		EFFECT_PROBE("VolumetricLight temporal", Textures.TempSurface);
		RECT copyRect = {};
		const RECT* pCopyRect = nullptr;
		D3DSURFACE_DESC tempDesc = {};
		if (RenderRect::Active() && SUCCEEDED(Textures.TempSurface->GetDesc(&tempDesc))) {
			copyRect = { 0, 0, (LONG)RenderRect::Width(tempDesc.Width), (LONG)RenderRect::Height(tempDesc.Height) };
			pCopyRect = &copyRect;
		}
		Device->StretchRect(Textures.TempSurface, pCopyRect, Textures.HistorySurface, pCopyRect, D3DTEXF_NONE);
	}
	else {
		pass(Textures.TempSurface, 1);
		EFFECT_PROBE("VolumetricLight march", Textures.TempSurface);
	}
	pass(Textures.MarchSurface, 2);
	pass(Textures.BlurSurface, 4);
	EFFECT_PROBE("VolumetricLight blur", Textures.BlurSurface);

	haveHistory = temporal;
	lastRenderedFrame = now;
	lastView = view;
	lastInvView = invView;
	lastCameraPos = camPos;
	lastProj = TheRenderManager->projMatrix;
	lastJitter = TemporalBackbone::DepthJitter();	// UNOFFICIAL 2026-11-09 TemporalJitterFix
}

// UNOFFICIAL 2026-10-25 (NVR DXVK): see VolumetricLight.h. The constants are read from the same registered memory the D3D9 path
// uploads (ConstantsTable; SetCT sets the matrices with SetMatrix, the logical matrix), in the order of the GLSL's uniform block
// (Compute/VolumetricLight.glsl): the seven matrices, then the float4s.
namespace {
	const char* const ExtMatrixNames[] = { "TESR_ShadowCameraToLightTransformNear", "TESR_ShadowCameraToLightTransformMiddle",
		"TESR_ShadowCameraToLightTransformFar", "TESR_ShadowCameraToLightTransformLod", "TESR_VolumetricLightReproject",
		"TESR_ViewTransform", "TESR_ProjectionTransform" };
	const char* const ExtVectorNames[] = { "TESR_ShadowNearCenter", "TESR_ShadowMiddleCenter", "TESR_ShadowFarCenter", "TESR_ShadowLodCenter",
		"TESR_ShadowFormatData", "TESR_ShadowBlur", "TESR_SmoothedSunDir", "TESR_SunColor", "TESR_ReciprocalResolution", "TESR_CameraData",
		"TESR_VolumetricLightData", "TESR_VolumetricLightData2", "TESR_VolumetricLightData3", "TESR_VolumetricLightLayout",
		"TESR_VolumetricLightGridLayout", "TESR_VolumetricLightGridData", "TESR_FogData", "TESR_SunAmount", "TESR_GameTime",
		"TESR_VolumetricFogDensity", "TESR_VolumetricFogShape", "TESR_VolumetricFogWind", "TESR_VolumetricFogScatter",
		"TESR_VolumetricFogWeather", "TESR_VolumetricFogNight", "TESR_VolumetricFogNightScatter", "TESR_CameraPosition",
		"TESR_GameMultisample",	// (UNOFFICIAL 2026-11-05: the game's MSAA and the composites' sky shares, Compute/MsaaSkyEdge.glsl)
		"TESR_VolumetricLightRt" };	// (UNOFFICIAL 2026-11-07 ptaaa-fog: RT fog visibility, VL_RT)
	struct ExtConstants {
		D3DXMATRIX	Matrices[_countof(ExtMatrixNames)];
		D3DXVECTOR4	Vectors[_countof(ExtVectorNames)];
		D3DXVECTOR4	renderScale;
	};
	static_assert(sizeof(ExtConstants) == _countof(ExtMatrixNames) * 64 + (_countof(ExtVectorNames) + 1) * 16, "VolumetricLight ExtConstants size mismatch");
	// Push block: the samplers' heap indices (POINT/CLAMP, LINEAR/CLAMP, LINEAR/WRAP; filled in by DXVK), then the blur's axis.
	struct ExtPush { UInt32 pointIndex, linearIndex, wrapIndex, pad; D3DXVECTOR2 axis; UInt32 pad2[2]; };

	const D3DXVECTOR4* ExtRegistered(const char* name) {
		auto found = TheShaderManager->FindConstant(name);
		return found == TheShaderManager->ConstantsTable.end() ? nullptr : found->second;
	}
}

bool VolumetricLightEffect::ExtRender(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget, IDirect3DSurface9* RenderedSurface, UINT techniqueIndex, bool ClearRenderTarget, IDirect3DSurface9* SourceBuffer) {
	if (ClearRenderTarget || techniqueIndex > 8) return false;
	// Per technique (0 Composite, 1 March, 2 BlurX, 3 Temporal, 4 BlurY, 5 GridLight, 6 GridRow, 7 GridCarry, 8 CompositeGrid):
	// its shader, and its textures in binding order (set 1, binding i, slot i). All buffers are read POINT/CLAMP except the
	// shadow atlas and the grid (LINEAR/CLAMP) and the fog noise (LINEAR/WRAP), as the .fx declares them.
	static const char* const SpvNames[9] = { "VolumetricLightComposite", "VolumetricLightMarch", "VolumetricLightBlur", "VolumetricLightTemporal",
		"VolumetricLightBlur", "VolumetricLightGridLight", "VolumetricLightGridRow", "VolumetricLightGridCarry", "VolumetricLightCompositeGrid" };
	const bool frame = techniqueIndex == 0 || techniqueIndex == 8;	// the composites write the frame; the rest the effect's own buffers
	if (!frame && RenderTarget != RenderedSurface) return false;
	IDirect3DTexture9* depth = TheShaderManager->Effects.CombineDepth ? TheShaderManager->Effects.CombineDepth->Textures.CombinedDepthTexture : nullptr;
	IDirect3DTexture9* atlas = TheShaderManager->Effects.ShadowsExteriors ? TheShaderManager->Effects.ShadowsExteriors->ShadowAtlasTexture : nullptr;
	// UNOFFICIAL 2026-11-05 (alpha cutouts under the game's MSAA): the composites also read TESR_SkyCoverage (core/SkyCoverage.h), as their
	// D3D9 shaders do (Includes/MsaaSkyEdge.hlsl). Without the game's MSAA it is never made nor read: the depth stands in for the binding.
	IDirect3DBaseTexture9* skyCoverage = depth;
	{
		std::string name = "TESR_SkyCoverage";
		IDirect3DBaseTexture9** slot = TheTextureManager->GetTextureSlotByName(name);
		if (slot && *slot) skyCoverage = *slot;
	}
	IDirect3DBaseTexture9* textures[4] = {};
	UINT count = 0;
	switch (techniqueIndex) {
	case 0: textures[0] = TheTextureManager->RenderedTexture; textures[1] = depth; textures[2] = Textures.BlurTexture; textures[3] = skyCoverage; count = 4; break;
	// (UNOFFICIAL 2026-11-07 ptaaa-fog) March and GridLight also read the traced visibility (binding 2; only while TESR_VolumetricLightRt.x > 0)
	case 1: textures[0] = depth; textures[1] = atlas; textures[2] = Textures.RtVisibilityTexture; count = 3; break;
	case 2: textures[0] = Textures.TempTexture; count = 1; break;
	case 3: textures[0] = Textures.MarchTexture; textures[1] = Textures.HistoryTexture; count = 2; break;
	case 4: textures[0] = Textures.MarchTexture; count = 1; break;
	case 5: textures[0] = atlas; textures[1] = fogNoise; textures[2] = Textures.RtVisibilityTexture; count = 3; break;	// the noise is bound whether or not the fog volume reads it
	case 6: textures[0] = Textures.GridTexture; count = 1; break;
	case 7: textures[0] = Textures.GridTempTexture; count = 1; break;
	case 8: textures[0] = TheTextureManager->RenderedTexture; textures[1] = depth; textures[2] = Textures.GridTexture; textures[3] = skyCoverage; count = 4; break;
	}
	for (UINT i = 0; i < count; i++) if (!textures[i]) return false;

	ExtPass& pass = extPasses[techniqueIndex == 4 ? 2 : techniqueIndex];
	if (!pass.Tried) {
		pass.Tried = true;
		NVR_EXT_BINDING_DESC bindings[8] = {};
		for (UINT i = 0; i < count; i++) {
			bindings[i].Set = 1; bindings[i].Binding = i; bindings[i].Type = NVR_EXT_BIND_SAMPLED_IMAGE; bindings[i].Slot = i;
			bindings[i].ViewType = techniqueIndex == 5 && i == 1 ? NVR_EXT_VIEW_3D : NVR_EXT_VIEW_2D;
		}
		bindings[count] = { 2, 0, NVR_EXT_BIND_UNIFORM_BUFFER, 0, NVR_EXT_VIEW_2D, FALSE, 0 };
		for (UINT s = 0; s < 3; s++) {
			bindings[count + 1 + s].Type = NVR_EXT_BIND_SAMPLER; bindings[count + 1 + s].Slot = s; bindings[count + 1 + s].PushOffset = s * 4;
		}
		pass.Pipeline = DxvkCompute::CreateGraphicsPipeline(SpvNames[techniqueIndex], bindings, count + 4, sizeof(ExtPush), true);
	}
	ID3D9NvrExtSampler* samplers[3] = { DxvkCompute::PointClamp(), DxvkCompute::LinearClamp(), DxvkCompute::LinearWrap() };
	if (!pass.Pipeline || !samplers[0] || !samplers[1] || !samplers[2]) return false;

	ExtConstants constants;
	for (UINT i = 0; i < _countof(ExtMatrixNames); i++) {
		const D3DXVECTOR4* value = ExtRegistered(ExtMatrixNames[i]);
		if (!value) return false;
		memcpy(&constants.Matrices[i], value, sizeof(D3DXMATRIX));
	}
	for (UINT i = 0; i < _countof(ExtVectorNames); i++) {
		const D3DXVECTOR4* value = ExtRegistered(ExtVectorNames[i]);
		if (!value) return false;
		constants.Vectors[i] = *value;
	}
	constants.renderScale = RenderRect::Active()
		? D3DXVECTOR4(RenderRect::ScaleX, RenderRect::ScaleY, 1.0f / RenderRect::ScaleX, 1.0f / RenderRect::ScaleY)
		: D3DXVECTOR4(1.0f, 1.0f, 1.0f, 1.0f);
	ID3D9NvrExtBuffer* uniforms = ExtUniforms(extUniforms, &constants, sizeof(constants));
	if (!uniforms) return false;

	NVR_EXT_RESOURCE_BINDING resources[8] = {};
	for (UINT i = 0; i < count; i++) {
		resources[i].Slot = i; resources[i].Type = NVR_EXT_BIND_SAMPLED_IMAGE; resources[i].pResource = textures[i];
	}
	resources[count].Slot = 0; resources[count].Type = NVR_EXT_BIND_UNIFORM_BUFFER; resources[count].pResource = uniforms;
	for (UINT s = 0; s < 3; s++) {
		resources[count + 1 + s].Slot = s; resources[count + 1 + s].Type = NVR_EXT_BIND_SAMPLER; resources[count + 1 + s].pResource = samplers[s];
	}
	ExtPush push = {};
	push.axis = techniqueIndex == 2 ? D3DXVECTOR2(1.0f, 0.0f) : D3DXVECTOR2(0.0f, 1.0f);	// BlurXPS, BlurYPS (only the blur reads it)

	if (frame)
		return ExtFullScreen(Device, RenderTarget, RenderedSurface, SourceBuffer, pass.Pipeline, resources, count + 4, &push, sizeof(push), true);
	RECT vp = {};
	const RECT* pVp = nullptr;
	if (RenderRect::Active() && techniqueIndex >= 1 && techniqueIndex <= 4) {
		D3DSURFACE_DESC d = {};
		if (FAILED(RenderTarget->GetDesc(&d))) return false;
		vp = { 0, 0, (LONG)RenderRect::Width(d.Width), (LONG)RenderRect::Height(d.Height) };
		pVp = &vp;
	}
	return ExtDrawTo(pass.Pipeline, &RenderTarget, 1, resources, count + 4, &push, sizeof(push), pVp, ExtUv::TexelCentre);
}
