// Skylighting v2 (HeightMap / RT Sky) and RT AO / GI / Sky unified directly into AmbientLightEffect.
// Pure-Vulkan direct-UBO passes (AmbientOcclusionSky.spv, AmbientOcclusionSkyRT.spv, RtAOInput.spv, RtAOTrace/RtGITrace/RtRadianceCache).
#include "AmbientLight.h"
#include "../../core/RtPathTrace.h"
#include "../../core/TemporalBackbone.h"
#include "../../core/GpuProfiler.h"
#include "../../core/FailOnce.h"
#include "../../core/DxvkCompute.h"
#include "../../core/RenderRect.h"
#include "../../core/RtAmbient.h"
#include "../../core/GrassMaskedAlbedo.h"
#include "../../core/ManyLamps.h"
#include "../PBR/PBR.h"
#include "../../core/RtCore.h"
#include "../../core/CapturedNormals.h"
#include "../../core/RtDenoise.h"
#include "../../core/Upscaler.h"
#include "../../core/PixelInspector.h"
#include "../../core/ReprojectionMath.h"

namespace {
	// Skylighting v2 constants (bound to ShaderManager::ConstantsTable for AmbientOcclusionSky.frag, AmbientLightApply.frag, VolumetricFog).
	D3DXVECTOR4 SkyData(0.0f, 0.65f, 4000.0f, 0.0001f);
	D3DXVECTOR4 SkyData2(0.0f, 0.65f, 0.0f, 0.0f);
	D3DXVECTOR4 SkyData3(0.0f, 1.25f, 1.0f, 0.0f);
	D3DXVECTOR4 SkyData4(4000.0f, 40.0f, 0.0f, 0.0f);
	D3DXVECTOR4 SkyData5(0.0f, 0.35f, 1.0f, 1.0e6f);
	D3DXVECTOR4 CompatAOData(0.0f, 0.0f, 0.0f, 0.0f);
	D3DXVECTOR4 CompatData(0.0f, 0.0f, 10.0f, 1.0f);
	D3DXVECTOR4 CompatGTAO(0.0f, 0.0f, 0.0f, 64.0f);

	constexpr float SkyAmbientScale = 1.0f;
	constexpr float SkyLightCap = 0.65f;
	constexpr float SkyOpenSides = 0.35f;

	float RtRectScaleX() { return RenderRect::On ? RenderRect::ScaleX : 1.0f; }
	float RtRectScaleY() { return RenderRect::On ? RenderRect::ScaleY : 1.0f; }

	float LinearLuma(const D3DXVECTOR4& c) {
		return 0.2126f * powf((std::max)(c.x, 0.0f), 2.2f) + 0.7152f * powf((std::max)(c.y, 0.0f), 2.2f) + 0.0722f * powf((std::max)(c.z, 0.0f), 2.2f);
	}

	bool RtPlaceRestart() {
		static UInt32 frame = 0xFFFFFFFF;
		static bool result = false, known = false, lastExterior = false, haveSun = false;
		static const void* lastWorld = nullptr;
		static D3DXVECTOR3 lastSun(0.0f, 0.0f, 1.0f);
		const UInt32 now = TheFrameRateManager->FrameNumber;
		if (frame == now) return result;
		frame = now;
		const bool exterior = TheShaderManager->GameState.isExterior;
		const void* world = Player ? (const void*)Player->GetWorldSpace() : nullptr;
		bool restart = known && (exterior != lastExterior || world != lastWorld);
		known = true; lastExterior = exterior; lastWorld = world;
		ShadowsExteriorEffect* shadows = TheShaderManager->Effects.ShadowsExteriors;
		if (shadows && exterior) {
			D3DXVECTOR3 sun(shadows->Constants.SmoothedSunDir.x, shadows->Constants.SmoothedSunDir.y, shadows->Constants.SmoothedSunDir.z);
			const float len = D3DXVec3Length(&sun);
			if (len > 0.0f) {
				sun /= len;
				if (haveSun && D3DXVec3Dot(&sun, &lastSun) < cosf(D3DXToRadian(2.0f))) restart = true;
				lastSun = sun; haveSun = true;
			}
		} else haveSun = false;
		if (restart) Logger::Log("UNOFFICIAL RT AO: GI reservoirs and RT denoisers start over (place or sun direction changed).");
		return result = restart;
	}

	struct SkyPush {
		D3DXVECTOR2 axis;
		UInt32 gtaoEstimate;
		UInt32 linearSampler;
		UInt32 pointSampler;
		UInt32 pointWrapSampler;
	};
	struct SkyUniforms {
		D3DXMATRIX projection, invProjection, invView, shadowOrtho;
		D3DXVECTOR4 aoData, data, gtao, sky, sky2, sky3, sky4, sky5, smoothedSunDir, shadowFade, reciprocalResolution, fogData, fogColor,
			depthConstants, cameraData, layout, skyLayout;
		D3DXMATRIX rtReproject;
		D3DXVECTOR4 rtTemporal;
		D3DXVECTOR4 rtRect;
	};

	const D3DXVECTOR4* RegConst(const char* name) {
		auto found = TheShaderManager->FindConstant(name);
		return found == TheShaderManager->ConstantsTable.end() ? nullptr : found->second;
	}

	IDirect3DBaseTexture9* SlotTex(const char* name) {
		std::string slotName = name;
		IDirect3DBaseTexture9** slot = TheTextureManager->GetTextureSlotByName(slotName);
		return slot ? *slot : nullptr;
	}

	void MakeSkyPipeline(EffectRecord::ExtPass& pass, const char* spvName, UINT textureCount, bool failAll = true) {
		if (pass.Tried) return;
		pass.Tried = true;
		if (!failAll && !DxvkCompute::HasSpirv(spvName)) {
			Logger::Log("UNOFFICIAL AmbientLight Sky/RT: Compute\\%s.spv is missing.", spvName);
			return;
		}
		NVR_EXT_BINDING_DESC bindings[10] = {};
		UINT count = 0;
		for (UINT i = 0; i < textureCount; i++, count++) {
			bindings[count].Set = 1; bindings[count].Binding = i; bindings[count].Type = NVR_EXT_BIND_SAMPLED_IMAGE; bindings[count].Slot = i; bindings[count].ViewType = NVR_EXT_VIEW_2D;
		}
		bindings[count].Set = 2; bindings[count].Binding = 0; bindings[count].Type = NVR_EXT_BIND_UNIFORM_BUFFER; bindings[count].Slot = 0; count++;
		for (UINT s = 0; s < 3; s++, count++) { bindings[count].Type = NVR_EXT_BIND_SAMPLER; bindings[count].Slot = s; bindings[count].PushOffset = 12 + 4 * s; }
		pass.Pipeline = DxvkCompute::CreateGraphicsPipeline(spvName, bindings, count, sizeof(SkyPush), true, 1, NVR_EXT_BLEND_NONE, failAll);
	}

	bool SkyResources(NVR_EXT_RESOURCE_BINDING* resources, UINT& count, IDirect3DBaseTexture9* const* textures, UINT textureCount, ID3D9NvrExtBuffer* uniforms) {
		ID3D9NvrExtSampler* samplers[3] = { DxvkCompute::LinearClamp(), DxvkCompute::PointClamp(), DxvkCompute::PointWrap() };
		if (!uniforms || !samplers[0] || !samplers[1] || !samplers[2]) return false;
		count = 0;
		for (UINT i = 0; i < textureCount; i++, count++) {
			if (!textures[i]) return false;
			resources[count].Slot = i; resources[count].Type = NVR_EXT_BIND_SAMPLED_IMAGE; resources[count].pResource = textures[i];
		}
		resources[count].Slot = 0; resources[count].Type = NVR_EXT_BIND_UNIFORM_BUFFER; resources[count].pResource = uniforms; count++;
		for (UINT s = 0; s < 3; s++, count++) { resources[count].Slot = s; resources[count].Type = NVR_EXT_BIND_SAMPLER; resources[count].pResource = samplers[s]; }
		return true;
	}

	// Shared RT AO/Sky/GI helper state
	int RtImageIn = -1, RtImageOut = -1, RtImageGI = -1, RtImageAlphaStandIn = -1, RtImageLight = -1, RtImageAlbedoStandIn = -1, RtShader = -1;
	int RtGIShader = -1, RtImageReservoir[2][2] = { { -1, -1 }, { -1, -1 } };
	bool RtGIHistory = false;
	int RtCacheShader = -1, RtImageCache = -1;
	bool RtCacheValid = false;
	float RtCacheCellSize = 0.0f, RtCacheCap = 0.0f;
	int RtImageGIOut = -1, RtImageGlowList = -1;
	IDirect3DTexture9* RtGlowTexture = nullptr;
	constexpr UINT GlowLightsMax = 32;
	constexpr int GILampImageMax = 256;
	int RtImageLamps = -1, RtLampCount = 0;
	IDirect3DTexture9* RtLampTexture = nullptr;
	float RtLampData[GILampImageMax][8] = {};
	float RtSkyData[16][2] = {};
	bool RtSkyDataOn = false;
	int RtCacheFlags = 0;
	bool RtAOTraced = false, RtSkyTraced = false, RtGITraced = false;
	UInt32 RtTracedFrame = 0xFFFFFFFF;
	UInt32 RtReduced(UInt32 size) { return MaxQuality::Reduced(size, 2); }
	constexpr int GILightKeys = 5;

	bool RtWants() {
		if (RtPathTrace::Replacing()) return false;
		AmbientLightEffect* al = TheShaderManager->Effects.AmbientLight;
		if (!al || !al->ShouldRender()) return false;
		const bool wantAO = RtAmbient::Current.Enabled;
		const bool wantSky = RtAmbient::Current.Sky && AmbientLightEffect::SkyV2Active();
		const bool wantGI = RtAmbient::Current.GI;
		return (wantAO || wantSky || wantGI) && RtAmbient::PassesWanted();
	}

	void RtSetup() {
		const UINT w = RtReduced(TheRenderManager->width), h = RtReduced(TheRenderManager->height);
		RtImageIn = RtCore::AddImage("NVR RT ao input", w, h, NVR_EXT_SHARED_RG32F);
		RtImageOut = RtCore::AddImage("NVR RT ao", w, h, NVR_EXT_SHARED_RGBA16F);
		RtImageGI = RtCore::AddImage("NVR RT gi", w, h, NVR_EXT_SHARED_RGBA16F);
		RtImageLight = RtCore::AddImage("NVR RT gi frame light", w, h, NVR_EXT_SHARED_RGBA16F);
		if (RtCore::AlphaAtlasImage() < 0) RtImageAlphaStandIn = RtCore::AddImage("NVR RT ao alpha stand-in", 256, 256, NVR_EXT_SHARED_R16F);
		if (RtCore::AlbedoAtlasImage() < 0) RtImageAlbedoStandIn = RtCore::AddImage("NVR RT ao albedo stand-in", 256, 256, NVR_EXT_SHARED_RGBA8);
		for (int set = 0; set < 2; set++) {
			RtImageReservoir[set][0] = RtCore::AddImage(set ? "NVR RT gi reservoir A1" : "NVR RT gi reservoir A0", w, h, NVR_EXT_SHARED_RGBA16F);
			RtImageReservoir[set][1] = RtCore::AddImage(set ? "NVR RT gi reservoir B1" : "NVR RT gi reservoir B0", w, 2 * h, NVR_EXT_SHARED_RGBA16F);
		}
		RtGIHistory = false;
		RtImageGIOut = RtCore::AddImage("NVR RT gi out", w, h, NVR_EXT_SHARED_RGBA16F);
		RtImageGlowList = RtCore::AddImage("NVR RT glow lights", GlowLightsMax, 3, NVR_EXT_SHARED_RGBA16F);
		RtImageCache = RtCore::AddImage("NVR RT radiance cache", 512, 512, NVR_EXT_SHARED_RGBA16F);
		RtImageLamps = RtCore::AddImage("NVR RT gi lamps", 4 * GILampImageMax, 2, NVR_EXT_SHARED_RG32F);
		RtCacheValid = false;
	}

	bool RtFillGlowLights(IDirect3DDevice9* Device, float Strength) {
		if (!RtGlowTexture && FAILED(Device->CreateTexture(GlowLightsMax, 3, 1, D3DUSAGE_DYNAMIC, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &RtGlowTexture, nullptr)))
			return false;
		struct Pick { const RtCore::GlowLight* light; float weight; };
		std::vector<Pick> picks;
		auto emit = [](const RtCore::GlowLight& g, float* rgb, float& radius) {
			const float peak = (std::max)(g.rgb[0], (std::max)(g.rgb[1], g.rgb[2]));
			float t = (std::min)((std::max)((peak - 0.35f) / 0.45f, 0.0f), 1.0f);
			t = t * t * (3.0f - 2.0f * t);
			for (int k = 0; k < 3; k++) rgb[k] = g.rgb[k] * t;
			radius = (std::min)(g.radius, 32.0f);
			return g.radius <= 256.0f && t > 0.0f;
		};
		if (Strength > 0.0f) {
			for (const RtCore::GlowLight& g : RtCore::GlowLights()) {
				float rgb[3], radius;
				if (!emit(g, rgb, radius)) continue;
				const float d2 = (std::max)(g.center[0] * g.center[0] + g.center[1] * g.center[1] + g.center[2] * g.center[2], radius * radius);
				const float w = (0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2]) * radius * radius / (std::max)(d2, 1.0f);
				if (w > 0.0f && radius > 0.0f) picks.push_back({ &g, w });
			}
			const size_t keep = (std::min)(picks.size(), (size_t)GlowLightsMax);
			std::partial_sort(picks.begin(), picks.begin() + keep, picks.end(), [](const Pick& a, const Pick& b) { return a.weight > b.weight; });
			picks.resize(keep);
		}
		float row[3][GlowLightsMax * 4] = {};
		for (size_t i = 0; i < picks.size(); i++) {
			const RtCore::GlowLight& g = *picks[i].light;
			float rgb[3], radius;
			emit(g, rgb, radius);
			memcpy(&row[0][i * 4], g.center, sizeof(g.center));
			row[0][i * 4 + 3] = radius;
			memcpy(&row[1][i * 4], rgb, sizeof(rgb));
		}
		row[2][0] = (float)picks.size();
		row[2][1] = Strength;
		static IDirect3DTexture9* lastGlowTex = nullptr;
		static float lastGlowRow[3][GlowLightsMax * 4] = {};
		if (lastGlowTex != RtGlowTexture || memcmp(lastGlowRow, row, sizeof(row)) != 0) {
			D3DLOCKED_RECT r;
			if (FAILED(RtGlowTexture->LockRect(0, &r, nullptr, D3DLOCK_DISCARD))) return false;
			for (int y = 0; y < 3; y++) D3DXFloat32To16Array((D3DXFLOAT16*)((BYTE*)r.pBits + y * r.Pitch), row[y], GlowLightsMax * 4);
			RtGlowTexture->UnlockRect(0);
			memcpy(lastGlowRow, row, sizeof(row));
			lastGlowTex = RtGlowTexture;
		}
		return true;
	}

	int RtGILamps(RtAmbient::TraceConstants& c) {
		struct Lamp { D3DXVECTOR4 pos, colour; float distance; };
		Lamp lamps[ShadowCubeMapsMax + TrackedLightsMax];
		int found = 0;
		const D3DXVECTOR4& eye = TheRenderManager->CameraPosition;
		PBRShaders* pbr = TheShaderManager->Shaders.PBR;
		const float G = pbr ? (std::max)(pbr->Constants.Linear.x, 1.0f) : 2.2f;
		const float ls = pbr ? pbr->Constants.LinearScales.x : 1.0f;
		auto add = [&](const D3DXVECTOR4& p, const D3DXVECTOR4& col) {
			if (p.w <= 10.0f || col.w <= 0.0f || found >= ShadowCubeMapsMax + TrackedLightsMax) return;
			const D3DXVECTOR3 rel(p.x - eye.x, p.y - eye.y, p.z - eye.z);
			for (int i = 0; i < found; i++)
				if (fabsf(lamps[i].pos.x - rel.x) < 1.0f && fabsf(lamps[i].pos.y - rel.y) < 1.0f && fabsf(lamps[i].pos.z - rel.z) < 1.0f) return;
			lamps[found++] = { D3DXVECTOR4(rel.x, rel.y, rel.z, p.w),
				D3DXVECTOR4(powf((std::max)(col.x * col.w, 0.0f), G) * ls, powf((std::max)(col.y * col.w, 0.0f), G) * ls, powf((std::max)(col.z * col.w, 0.0f), G) * ls, 0.0f),
				(std::max)(D3DXVec3Length(&rel) - p.w, 0.0f) };
		};
		ShaderManager* sm = TheShaderManager;
		const auto& lampSrc = !ManyLamps::AllLamps.empty() ? ManyLamps::AllLamps : ManyLamps::ActiveLamps;
		if (RtAmbient::Current.GIGameLamps && ManyLamps::TableFrame + 1 >= ManyLamps::FrameId && !lampSrc.empty()) {
			static std::vector<Lamp> table;
			table.clear();
			for (const ManyLamps::ActiveLamp& a : lampSrc) {
				if (a.reach <= 0.0f) continue;
				const D3DXVECTOR3 rel(a.pos[0] - eye.x, a.pos[1] - eye.y, a.pos[2] - eye.z);
				table.push_back({ D3DXVECTOR4(rel.x, rel.y, rel.z, -a.reach), D3DXVECTOR4(a.colour[0] * ls, a.colour[1] * ls, a.colour[2] * ls, 0.0f),
					(std::max)(D3DXVec3Length(&rel) - a.reach, 0.0f) });
			}
			std::sort(table.begin(), table.end(), [](const Lamp& a, const Lamp& b) { return a.distance < b.distance; });
			RtLampCount = (std::min)((int)table.size(), GILampImageMax);
			for (int i = 0; i < RtLampCount; i++) {
				const float v[8] = { table[i].pos.x, table[i].pos.y, table[i].pos.z, table[i].pos.w, table[i].colour.x, table[i].colour.y, table[i].colour.z, 0.0f };
				memcpy(RtLampData[i], v, sizeof(v));
			}
			const int first = (std::min)((int)table.size(), RtAmbient::GILampsMax);
			for (int i = 0; i < first; i++) { c.lampPos[i] = table[i].pos; c.lampColor[i] = table[i].colour; }
			return first;
		}
		for (int s = 0; s < ShadowCubeMapsMax; s++) add(sm->BatchLightPosition[s], sm->BatchLightColor[s]);
		for (int t = 0; t < TrackedLightsMax; t++) add(sm->LightPosition[t], sm->LightColor[ShadowCubeMapsScreen + t]);
		std::sort(lamps, lamps + found, [](const Lamp& a, const Lamp& b) { return a.distance < b.distance; });
		RtLampCount = (std::min)(found, GILampImageMax);
		for (int i = 0; i < RtLampCount; i++) {
			const float v[8] = { lamps[i].pos.x, lamps[i].pos.y, lamps[i].pos.z, lamps[i].pos.w, lamps[i].colour.x, lamps[i].colour.y, lamps[i].colour.z, 0.0f };
			memcpy(RtLampData[i], v, sizeof(v));
		}
		found = (std::min)(found, RtAmbient::GILampsMax);
		for (int i = 0; i < found; i++) { c.lampPos[i] = lamps[i].pos; c.lampColor[i] = lamps[i].colour; }
		return found;
	}

	bool RtFillLamps(IDirect3DDevice9* Device) {
		if (RtImageLamps < 0 || (RtLampCount <= 0 && !RtSkyDataOn)) return false;
		if (!RtLampTexture && FAILED(Device->CreateTexture(4 * GILampImageMax, 2, 1, D3DUSAGE_DYNAMIC, D3DFMT_G32R32F, D3DPOOL_DEFAULT, &RtLampTexture, nullptr)))
			return false;
		static IDirect3DTexture9* lastLampTex = nullptr;
		static int lastLampCount = -1;
		static bool lastSkyOn = false;
		static float lastLampData[GILampImageMax][8] = {};
		static float lastSkyData[16][2] = {};
		const int curLamps = (std::max)(RtLampCount, 0);
		const bool lampChanged = (lastLampTex != RtLampTexture) || (lastLampCount != curLamps) || (lastSkyOn != RtSkyDataOn) ||
			(curLamps > 0 && memcmp(lastLampData, RtLampData, sizeof(float) * 8 * curLamps) != 0) ||
			(RtSkyDataOn && memcmp(lastSkyData, RtSkyData, sizeof(RtSkyData)) != 0);
		if (lampChanged) {
			D3DLOCKED_RECT r = {};
			if (FAILED(RtLampTexture->LockRect(0, &r, nullptr, D3DLOCK_DISCARD))) return false;
			memset(r.pBits, 0, sizeof(RtLampData));
			memcpy(r.pBits, RtLampData, sizeof(float) * 8 * curLamps);
			if (RtSkyDataOn) memcpy((char*)r.pBits + r.Pitch, RtSkyData, sizeof(RtSkyData));
			RtLampTexture->UnlockRect(0);
			lastLampTex = RtLampTexture;
			lastLampCount = curLamps;
			lastSkyOn = RtSkyDataOn;
			if (curLamps > 0) memcpy(lastLampData, RtLampData, sizeof(float) * 8 * curLamps);
			if (RtSkyDataOn) memcpy(lastSkyData, RtSkyData, sizeof(RtSkyData));
		}
		return RtCore::CopyIn(RtImageLamps, RtLampTexture);
	}

	void RtRecordUser(IDirect3DDevice9* Device) {
		if (AmbientLightEffect* al = TheShaderManager->Effects.AmbientLight) al->RtRecord(Device);
	}
}

void AmbientLightEffect::ReleaseRtDynamicTextures() {
	if (RtGlowTexture) { RtGlowTexture->Release(); RtGlowTexture = nullptr; }
	if (RtLampTexture) { RtLampTexture->Release(); RtLampTexture = nullptr; }
}

void AmbientLightEffect::RegisterSkyConstants() {
	TheShaderManager->ConstantsTable["TESR_AmbientOcclusionAOData"] = &CompatAOData;
	TheShaderManager->ConstantsTable["TESR_AmbientOcclusionData"] = &CompatData;
	TheShaderManager->ConstantsTable["TESR_AmbientOcclusionGTAO"] = &CompatGTAO;
	TheShaderManager->ConstantsTable["TESR_AmbientOcclusionSky"] = &SkyData;
	TheShaderManager->ConstantsTable["TESR_AmbientOcclusionSky2"] = &SkyData2;
	TheShaderManager->ConstantsTable["TESR_AmbientOcclusionSky3"] = &SkyData3;
	TheShaderManager->ConstantsTable["TESR_AmbientOcclusionSky4"] = &SkyData4;
	TheShaderManager->ConstantsTable["TESR_AmbientOcclusionSky5"] = &SkyData5;
}

bool AmbientLightEffect::SkyV2Active() { return SkyData2.x > 0.0f; }

D3DXVECTOR2 AmbientLightEffect::SkyTakeComposite() {
	const bool limit = SkyLightCap > 0.0f && SkyData3.w < 0.5f;
	return limit ? D3DXVECTOR2(SkyLightCap * SkyData2.y * SkyData2.z, 0.0f) : D3DXVECTOR2(0.0f, 1.0e6f);
}

void AmbientLightEffect::UpdateSkySettings() {
	SkyData.y = skyStrength;
	SkyData.z = skyDistance;
	SkyData2.y = skyStrength;
	SkyData3.x = 0.0f;
	SkyData3.y = 1.0f / 0.8f;
	SkyData3.z = 1.0f;
	SkyData3.w = 0.0f;
	SkyData4.x = skyDistance;
	SkyData4.y = 40.0f;
	SkyReflections = skyDarkenReflections;
	SkyMinReflection = 0.1f;
	RtAmbient::UpdateSettings();
}

void AmbientLightEffect::UpdateSkyConstants() {
	const bool sky = skyMode > 0 && TheShaderManager->GameState.isExterior && ShouldRender();
	SkyData.x = 0.0f;
	SkyData2.x = sky ? 1.0f : 0.0f;
	SkyData2.z = LinearLuma(TheShaderManager->ShaderConst.sunAmbient) * SkyAmbientScale;
	SkyData2.w = LinearLuma(TheShaderManager->ShaderConst.sunColor);
	const D3DXVECTOR2 take = SkyTakeComposite();
	SkyData5 = D3DXVECTOR4(take.x, SkyOpenSides, RtAmbient::Current.SkySoftEdges ? 1.0f : 0.0f, take.y);
	if (SkyData2.x > 0.0f && !RtAmbient::SkyReady()) TheShaderManager->orthoSkyRequired = true;
	static bool skyWasActive = false;
	TheShaderManager->orthoSkyFresh = SkyData2.x > 0.0f && !skyWasActive;
	skyWasActive = SkyData2.x > 0.0f;
}

bool AmbientLightEffect::ExtSkyConstants(ExtUniformBuffer& Uniforms, const D3DXVECTOR4& Layout, const D3DXVECTOR4& SkyLayout) {
	const D3DXVECTOR4* projection = RegConst("TESR_ProjectionTransform");
	const D3DXVECTOR4* invProjection = RegConst("TESR_InvProjectionTransform");
	const D3DXVECTOR4* invView = RegConst("TESR_InvViewTransform");
	const D3DXVECTOR4* reciprocalResolution = RegConst("TESR_ReciprocalResolution");
	const D3DXVECTOR4* fogData = RegConst("TESR_FogData");
	const D3DXVECTOR4* fogColor = RegConst("TESR_FogColor");
	const D3DXVECTOR4* depthConstants = RegConst("TESR_DepthConstants");
	const D3DXVECTOR4* cameraData = RegConst("TESR_CameraData");
	if (!projection || !invProjection || !invView || !reciprocalResolution || !fogData || !fogColor || !depthConstants || !cameraData) return false;
	const D3DXVECTOR4* shadowOrtho = RegConst("TESR_ShadowCameraToLightTransformOrtho");
	const D3DXVECTOR4* smoothedSunDir = RegConst("TESR_SmoothedSunDir");
	const D3DXVECTOR4* shadowFade = RegConst("TESR_ShadowFade");
	SkyUniforms uniforms = {};
	memcpy(&uniforms.projection, projection, sizeof(D3DXMATRIX));
	memcpy(&uniforms.invProjection, invProjection, sizeof(D3DXMATRIX));
	memcpy(&uniforms.invView, invView, sizeof(D3DXMATRIX));
	if (shadowOrtho) memcpy(&uniforms.shadowOrtho, shadowOrtho, sizeof(D3DXMATRIX));
	uniforms.aoData = CompatAOData;
	uniforms.data = CompatData;
	uniforms.gtao = CompatGTAO;
	uniforms.sky = SkyData;
	uniforms.sky2 = SkyData2;
	uniforms.sky3 = SkyData3;
	uniforms.sky4 = SkyData4;
	uniforms.sky5 = SkyData5;
	if (smoothedSunDir) uniforms.smoothedSunDir = *smoothedSunDir;
	if (shadowFade) uniforms.shadowFade = *shadowFade;
	uniforms.reciprocalResolution = *reciprocalResolution;
	uniforms.fogData = *fogData;
	uniforms.fogColor = *fogColor;
	uniforms.depthConstants = *depthConstants;
	uniforms.cameraData = *cameraData;
	uniforms.layout = Layout;
	uniforms.skyLayout = SkyLayout;
	D3DXMatrixIdentity(&uniforms.rtReproject);
	uniforms.rtTemporal = D3DXVECTOR4(0.0f, 4.0f, 0.0f, (float)RtAmbient::Current.DebugView);
	uniforms.rtRect = D3DXVECTOR4(RtRectScaleX(), RtRectScaleY(), RtRectScaleX(), RtRectScaleY());
	return ExtUniforms(Uniforms, &uniforms, sizeof(uniforms)) != nullptr;
}

bool AmbientLightEffect::ExtSkyVisibility(IDirect3DSurface9* Target, const D3DSURFACE_DESC& Desc, IDirect3DTexture9* OrthoMap, IDirect3DTexture9* SunMask, IDirect3DTexture9* SmoothedNormals) {
	IDirect3DBaseTexture9* depth = SlotTex("TESR_DepthBuffer");
	IDirect3DBaseTexture9* normals = SlotTex("TESR_NormalsBuffer");
	if (!depth || !normals || !OrthoMap || !Desc.Width || !Desc.Height) return false;
	MakeSkyPipeline(extSky, "AmbientOcclusionSky", 5, true);
	const D3DXVECTOR4 skyLayout(1.0f / Desc.Width, 1.0f / Desc.Height, SmoothedNormals ? 1.0f : 0.0f, 0.0f);
	if (!extSky.Pipeline || !ExtSkyConstants(extSkyUniforms, D3DXVECTOR4(0.0f, 0.0f, 0.0f, 0.0f), skyLayout)) return false;
	IDirect3DBaseTexture9* inputs[5] = { depth, normals, OrthoMap, SunMask ? (IDirect3DBaseTexture9*)SunMask : depth,
		SmoothedNormals ? (IDirect3DBaseTexture9*)SmoothedNormals : depth };
	NVR_EXT_RESOURCE_BINDING resources[9] = {};
	UINT count = 0;
	SkyPush push = {};
	RECT skyVp = {};
	const RECT* pSkyVp = nullptr;
	if (RenderRect::Active()) {
		skyVp.right = (LONG)RenderRect::Width(Desc.Width);
		skyVp.bottom = (LONG)RenderRect::Height(Desc.Height);
		pSkyVp = &skyVp;
	}
	return SkyResources(resources, count, inputs, 5, extSkyUniforms.Buffer) && ExtDrawTo(extSky.Pipeline, &Target, 1, resources, count, &push, sizeof(push), pSkyVp);
}

bool AmbientLightEffect::ExtSkyVisibilityRT(IDirect3DSurface9* Target, IDirect3DTexture9* SunMask, IDirect3DTexture9* SmoothedNormals) {
	static FailOnce::Latch rtFailed{ "Skylighting RT sky pass" };
	D3DSURFACE_DESC desc = {};
	IDirect3DBaseTexture9* depth = SlotTex("TESR_DepthBuffer");
	IDirect3DBaseTexture9* normals = SlotTex("TESR_NormalsBuffer");
	if (rtFailed.Blocked() || !depth || !normals || !Target || FAILED(Target->GetDesc(&desc)) || !desc.Width || !desc.Height) return false;
	IDirect3DTexture9* raw = RtSkyRaw();
	if (!raw || !rtInputTexture) return false;
	MakeSkyPipeline(extSkyRT, "AmbientOcclusionSkyRT", 6, false);
	const D3DXVECTOR4 skyLayout(1.0f / desc.Width, 1.0f / desc.Height, SmoothedNormals ? 1.0f : 0.0f, 0.0f);
	if (!extSkyRT.Pipeline || !ExtSkyConstants(extSkyUniforms, D3DXVECTOR4(0.0f, 0.0f, 0.0f, 0.0f), skyLayout)) return false;
	IDirect3DBaseTexture9* inputs[6] = { depth, normals, SunMask ? (IDirect3DBaseTexture9*)SunMask : depth,
		SmoothedNormals ? (IDirect3DBaseTexture9*)SmoothedNormals : depth, raw, rtInputTexture };
	NVR_EXT_RESOURCE_BINDING resources[10] = {};
	UINT count = 0;
	SkyPush push = {};
	RECT skyVp = {};
	const RECT* pSkyVp = nullptr;
	if (RenderRect::Active()) {
		skyVp.right = (LONG)RenderRect::Width(desc.Width);
		skyVp.bottom = (LONG)RenderRect::Height(desc.Height);
		pSkyVp = &skyVp;
	}
	const bool wasFailed = ExtFailed;
	if (SkyResources(resources, count, inputs, 6, extSkyUniforms.Buffer) && ExtDrawTo(extSkyRT.Pipeline, &Target, 1, resources, count, &push, sizeof(push), pSkyVp)) return true;
	ExtFailed = wasFailed;
	rtFailed.Set("the RT sky pass failed to draw: Skylighting's heightmap pass runs");
	return false;
}

void AmbientLightEffect::RenderSkyVisibility(IDirect3DDevice9* Device, IDirect3DTexture9* smoothedNormals) {
	skyReady = false;
	if (!ExtOn()) return;
	IDirect3DTexture9* orthoMap = TheShaderManager->Effects.ShadowsExteriors ? TheShaderManager->Effects.ShadowsExteriors->ShadowMapOrthoTexture : nullptr;
	IDirect3DTexture9* sunMask = TheShaderManager->Effects.ShadowsExteriors && TheShaderManager->Effects.ShadowsExteriors->Enabled ?
		TheShaderManager->Effects.ShadowsExteriors->Textures.ShadowPassTexture : nullptr;
	const bool rtSky = RtAmbient::SkyReady();
	if (!orthoMap && !rtSky) return;
	EnsureBuffers();
	D3DSURFACE_DESC halfDesc = {};
	if (!bufferSurface[0] || FAILED(bufferSurface[0]->GetDesc(&halfDesc))) return;
	if (!skyTexture || skyWidth != halfDesc.Width || skyHeight != halfDesc.Height) {
		DxvkCompute::Drop(skySurface); DxvkCompute::Drop(skyTexture);
		TheTextureManager->InitTexture("NVR_SkyVisBuffer", &skyTexture, &skySurface, halfDesc.Width, halfDesc.Height, D3DFMT_A16B16G16R16F);
		skyWidth = halfDesc.Width;
		skyHeight = halfDesc.Height;
	}
	if (!skySurface) return;
	D3DSURFACE_DESC desc = {};
	if (FAILED(skySurface->GetDesc(&desc))) return;
	static GpuTimer skyTimer("  Sky visibility v2");
	GpuProfileScope gpu(skyTimer, Device);
	SkyData4.z = sunMask ? 1.0f : 0.0f;
	if (rtSky && ExtSkyVisibilityRT(skySurface, sunMask, smoothedNormals)) skyReady = true;
	else if (orthoMap && ExtSkyVisibility(skySurface, desc, orthoMap, sunMask, smoothedNormals)) skyReady = true;
	static bool reported = false;
	if (skyReady && !reported) {
		reported = true;
		Logger::Log("UNOFFICIAL AmbientLight: Skylighting active (%ux%u A16B16G16R16F, %s, sun mask %s).",
			desc.Width, desc.Height, rtSky ? "RT Sky" : "HeightMap", sunMask ? "yes" : "no");
	}
}

void AmbientLightEffect::RtRegister() {
	RtShader = RtCore::AddShader("RtAOTrace");
	RtGIShader = RtCore::AddShader("RtGITrace");
	RtCacheShader = RtCore::AddShader("RtRadianceCache");
	RtCore::AddUser({ "RT ambient occlusion", RtWants, RtSetup, RtRecordUser });
}

IDirect3DSurface9* AmbientLightEffect::RtRawSurface() {
	AmbientLightEffect* al = TheShaderManager ? TheShaderManager->Effects.AmbientLight : nullptr;
	return al && RtTracedFrame != 0xFFFFFFFF ? al->rtRawSurface : nullptr;
}

void AmbientLightEffect::RtInspect() {
	if (!PixelInspector::Active) return;
	PixelInspector::CaptureIf("RT AO input (NVR_RTAOInput: distance, normal)", rtInputTexture, PixelInspector::RtInput);
	PixelInspector::CaptureIf("RT AO raw (r AO, g sky, b covered)", rtRawTexture, PixelInspector::Buffer);
	PixelInspector::CaptureIf("RT AO denoised (NVR_RTAODenoised)", rtDenoisedTexture, PixelInspector::Buffer);
	PixelInspector::CaptureIf("RT GI frame light (on-screen hits' light)", rtLightTexture, PixelInspector::Buffer);
	PixelInspector::CaptureIf("RT GI raw (rgb bounce, a hit distance)", rtGITexture, PixelInspector::Buffer);
	PixelInspector::CaptureIf("RT GI denoised (NVR_RTGIDenoised)", rtDenoisedGITexture, PixelInspector::Buffer);
}

IDirect3DTexture9* AmbientLightEffect::RtRaw() {
	return RtTracedFrame == TheFrameRateManager->FrameNumber && RtAOTraced && RtAmbient::AOReady() ? rtRawTexture : nullptr;
}

IDirect3DTexture9* AmbientLightEffect::RtSkyRaw() {
	return RtTracedFrame == TheFrameRateManager->FrameNumber && RtSkyTraced && RtAmbient::SkyReady() ? rtRawTexture : nullptr;
}

IDirect3DTexture9* AmbientLightEffect::RtGI() {
	return RtGITraced && RtAmbient::GIReady() ? rtGITexture : nullptr;
}

IDirect3DTexture9* AmbientLightEffect::RtDenoised(IDirect3DDevice9* Device) {
	static UInt32 frame = 0xFFFFFFFF;
	static bool result = false;
	if (frame == TheFrameRateManager->FrameNumber) return result ? rtDenoisedTexture : nullptr;
	frame = TheFrameRateManager->FrameNumber;
	result = false;
	const RtAmbient::Settings& rt = RtAmbient::Current;
	IDirect3DTexture9* raw = RtRaw();
	if (!raw || !rt.Denoise || (rt.DebugView != 0 && rt.DebugView != 1)) return nullptr;
	if (!rtDenoisedTexture) TheTextureManager->InitTexture("NVR_RTAODenoised", &rtDenoisedTexture, &rtDenoisedSurface, rtWidth, rtHeight, D3DFMT_R16F);
	if (!rtDenoisedTexture || !rtDenoisedSurface) return nullptr;
	static RtDenoise::Denoiser* denoiser = RtDenoise::Create("RT ambient occlusion");
	static GpuTimer timer("  AO RT denoise");
	GpuProfileScope gpu(timer, Device);
	RtDenoise::Settings s;
	s.Reset = RtPlaceRestart();
	s.Downscale = 2;
	s.RectScaleX = RtRectScaleX();
	s.RectScaleY = RtRectScaleY();
	s.Kernel = RtAmbient::Current.DenoiseKernel;
	result = RtDenoise::Run(denoiser, Device, raw, rtDenoisedSurface, s);
	return result ? rtDenoisedTexture : nullptr;
}

IDirect3DTexture9* AmbientLightEffect::RtDenoisedGI(IDirect3DDevice9* Device) {
	static UInt32 frame = 0xFFFFFFFF;
	static bool result = false;
	if (frame == TheFrameRateManager->FrameNumber) return result ? rtDenoisedGITexture : nullptr;
	frame = TheFrameRateManager->FrameNumber;
	result = false;
	IDirect3DTexture9* gi = RtGI();
	if (!gi || !RtAmbient::Current.Denoise) return nullptr;
	if (!rtDenoisedGITexture) TheTextureManager->InitTexture("NVR_RTGIDenoised", &rtDenoisedGITexture, &rtDenoisedGISurface, rtWidth, rtHeight, D3DFMT_A16B16G16R16F);
	if (!rtDenoisedGITexture || !rtDenoisedGISurface) return nullptr;
	static RtDenoise::Denoiser* denoiser = RtDenoise::Create("RT GI");
	static GpuTimer timer("  GI RT denoise (half, rgb)");
	GpuProfileScope gpu(timer, Device);
	RtDenoise::Settings s;
	s.Reset = RtPlaceRestart();
	s.Channels = 3;
	s.Downscale = 2;
	s.RectScaleX = RtRectScaleX();
	s.RectScaleY = RtRectScaleY();
	s.MovingHistory = RtAmbient::Current.GIMovingHistory;
	s.Kernel = RtAmbient::Current.DenoiseKernel <= 3 ? 3 : 5;
	s.Iterations = 3;
	s.AntiLag = RtAmbient::Current.GIDenoiseAntiLag;
	s.Interleave = RtAmbient::Current.GIInterleave;
	s.AntiFirefly = RtAmbient::Current.GIDenoiseAntiFirefly && RtAmbient::Current.GIDenoiseFireflyK > 0.0f
		? RtAmbient::Current.GIDenoiseFireflyK + 128.0f * (float)RtAmbient::Current.GIDenoiseFireflySpread
		: 0.0f;
	s.Confidence = (std::max)(0.0f, (std::min)(16.0f, TheSettingManager->GetSettingF("Main.Main.RayTracing", "GIDenoiseConfidence")));
	s.ObjectMotion = TheSettingManager->GetSettingI("Main.Main.Quality", "ObjectMotion") != 0;
	IDirect3DTexture9* lit = TheTextureManager->RenderedTexture;
	if (lit && CapturedNormals::AlbedoData.x > 0.5f && CapturedNormals::AlbedoTexture) {
		s.Guide = lit;
		s.GuideAlbedo = CapturedNormals::AlbedoTexture;
		s.GuideSigma = 0.5f;
		s.GuideOnce = true;
		s.Soft = RtAmbient::Current.GIGrassDenoise;
		if (s.Soft) s.GuideAlbedo = GrassMaskedAlbedo::Get(Device);
	}
	s.MeanVariance = 4.0f;
	s.HistoryFix = 3.0f;
	s.HistoryClamp = 0.0f;
	result = RtDenoise::Run(denoiser, Device, gi, rtDenoisedGISurface, s);
	return result ? rtDenoisedGITexture : nullptr;
}

void AmbientLightEffect::RtRecord(IDirect3DDevice9* Device) {
	static bool failed = false;
	static UInt32 traced = 0;
	RtAOTraced = false;
	RtSkyTraced = false;
	RtGITraced = false;
	if (RtAmbient::InteriorNow != !TheShaderManager->GameState.isExterior) {
		RtAmbient::InteriorNow = !TheShaderManager->GameState.isExterior;
		RtAmbient::UpdateSettings();
	}
	const RtAmbient::Settings& rt = RtAmbient::Current;
	const bool aoOn = rt.Enabled;
	const bool skyOn = rt.Sky && SkyData2.x > 0.0f;
	const bool gi = rt.GI && ShouldRender();
	if ((!aoOn && !skyOn && !gi) || failed || RtImageIn < 0 || RtImageOut < 0 || RtImageGI < 0 || RtShader < 0) return;
	const UINT width = RtReduced(TheRenderManager->width), height = RtReduced(TheRenderManager->height);
	if (!rtInputTexture || rtWidth != width || rtHeight != height) {
		DxvkCompute::Drop(rtInputSurface); DxvkCompute::Drop(rtInputTexture); DxvkCompute::Drop(rtRawSurface); DxvkCompute::Drop(rtRawTexture);
		DxvkCompute::Drop(rtGISurface); DxvkCompute::Drop(rtGITexture); DxvkCompute::Drop(rtLightSurface); DxvkCompute::Drop(rtLightTexture);
		TheTextureManager->InitTexture("NVR_RTGIFrameLight", &rtLightTexture, &rtLightSurface, width, height, D3DFMT_A16B16G16R16F);
		TheTextureManager->InitTexture("NVR_RTGIRaw", &rtGITexture, &rtGISurface, width, height, D3DFMT_A16B16G16R16F);
		TheTextureManager->InitTexture("NVR_RTAOInput", &rtInputTexture, &rtInputSurface, width, height, D3DFMT_G32R32F);
		TheTextureManager->InitTexture("NVR_RTAORaw", &rtRawTexture, &rtRawSurface, width, height, D3DFMT_A16B16G16R16F);
		rtWidth = width;
		rtHeight = height;
	}
	IDirect3DBaseTexture9* depth = SlotTex("TESR_DepthBuffer");
	IDirect3DBaseTexture9* normals = SlotTex("TESR_NormalsBuffer");
	MakeSkyPipeline(extInputRT, "RtAOInput", 2, false);
	if (!rtInputTexture || !rtRawTexture || !rtGITexture || !rtLightTexture || !depth || !normals || !extInputRT.Pipeline) return;
	const D3DXVECTOR4 layout(1.0f, 1.0f, 1.0f / width, 1.0f / height);
	static GpuTimer inputTimer("  AO RT input (half)");
	{
		GpuProfileScope gpu(inputTimer, Device);
		IDirect3DBaseTexture9* inputs[2] = { depth, normals };
		NVR_EXT_RESOURCE_BINDING resources[6] = {};
		UINT count = 0;
		SkyPush push = {};
		const bool wasFailed = ExtFailed;
		const bool normalGuard = RtAmbient::Current.NormalGuard;
		if (!ExtSkyConstants(extRtUniforms, layout, D3DXVECTOR4(RtAmbient::Current.LegacyTilt, normalGuard ? 1.0f : 0.0f, 0.0f, normalGuard ? 1.0f : 0.0f)) ||
			!SkyResources(resources, count, inputs, 2, extRtUniforms.Buffer) ||
			!ExtDrawTo(extInputRT.Pipeline, &rtInputSurface, 1, resources, count, &push, sizeof(push))) {
			ExtFailed = wasFailed;
			failed = true;
			Logger::Log("UNOFFICIAL RT AO: the RT input pass failed to draw; raster AmbientLight runs from now on.");
			return;
		}
	}
	const D3DXMATRIX& view = TheRenderManager->viewMatrix;
	const D3DXMATRIX& proj = TheRenderManager->projMatrix;
	RtAmbient::TraceConstants c;
	memset(&c, 0, sizeof(c));
	c.viewToWorld._11 = view._11; c.viewToWorld._12 = view._21; c.viewToWorld._13 = view._31;
	c.viewToWorld._21 = view._12; c.viewToWorld._22 = view._22; c.viewToWorld._23 = view._32;
	c.viewToWorld._31 = view._13; c.viewToWorld._32 = view._23; c.viewToWorld._33 = view._33;
	c.viewToWorld._44 = 1.0f;
	const UINT traceW = RenderRect::Width(width), traceH = RenderRect::Height(height);
	c.projection = D3DXVECTOR4(1.0f / proj._11, 1.0f / proj._22, (float)traceW, (float)traceH);
	const D3DXVECTOR3 eye = RtCore::Eye();
	c.origin = D3DXVECTOR4(eye.x, eye.y, eye.z, (float)(TheFrameRateManager->FrameNumber % 1024));
	c.ao = D3DXVECTOR4(rt.Distance, aoOn ? (float)rt.RayCount : 0.0f, rt.SampleLockFix ? 2.0f : 1.0f, rt.DebugView == 4 || rt.DebugView == 5 || rt.DebugView == 8 ? (float)rt.DebugView : 0.0f);
	c.sky = D3DXVECTOR4(rt.SkyDistance, skyOn ? (float)rt.SkyRays : 0.0f, 0.0f, 0.0f);
	if (c.sky.y > 0.0f) {
		const int skyFlags = (rt.SkyInsideFix ? 1 : 0) | (rt.SkySoftEdges ? 2 : 0);
		c.sky.y += 1000.0f * (float)skyFlags;
	}
	const bool giSamplePoints = rt.GISamplePoints && rt.DebugView != 9;
	if (gi && RtGIHistory && RtPlaceRestart()) RtGIHistory = false;
	{
		static float giHistoryScale[2] = { 1.0f, 1.0f };
		if (giHistoryScale[0] != RtRectScaleX() || giHistoryScale[1] != RtRectScaleY() || RenderRect::ScaleChanged()) RtGIHistory = false;
		giHistoryScale[0] = RtRectScaleX();
		giHistoryScale[1] = RtRectScaleY();
	}
	const float giDay = TheShaderManager->GameState.isExterior ? std::clamp(TheShaderManager->GameState.transitionCurve, 0.0f, 1.0f) : 1.0f;
	if (gi) {
		ShadowsExteriorEffect* shadows = TheShaderManager->Effects.ShadowsExteriors;
		const bool sunUp = TheShaderManager->GameState.isExterior && shadows && shadows->Constants.ShadowFade.x < 1.0f;
		const D3DXVECTOR4 sunDir = shadows ? shadows->Constants.SmoothedSunDir : D3DXVECTOR4(0.0f, 0.0f, 1.0f, 0.0f);
		const D3DXVECTOR4& sunColor = TheShaderManager->ShaderConst.sunColor;
		D3DXVECTOR4 ambient = TheShaderManager->ShaderConst.sunAmbient;
		if (!TheShaderManager->GameState.isExterior && Player && Player->parentCell && Player->parentCell->IsInterior() && Player->parentCell->lighting) {
			TESObjectCELL* cell = Player->parentCell;
			ambient = cell->lighting->ambient.toD3DXVECTOR4();
			if (cell->lightingTemplate && (cell->unk0DC & 1)) {
				TESObjectCELL::LightingData* tmpl = (TESObjectCELL::LightingData*)((char*)cell->lightingTemplate + sizeof(TESForm));
				ambient = tmpl->ambient.toD3DXVECTOR4();
			}
		}
		PBRShaders* pbr = TheShaderManager->Shaders.PBR;
		const float G = pbr ? (std::max)(pbr->Constants.Linear.x, 1.0f) : 2.2f;
		auto lin = [G](float v) { return powf((std::max)(v, 0.0f), G); };
		c.sunDir = D3DXVECTOR4(sunDir.x, sunDir.y, sunDir.z, sunUp ? 1.0f : 0.0f);
		if (sunUp && rt.GILeafTransmission > 0.0f) c.sunDir.w = 1.0f + rt.GILeafTransmission;
		c.sunDir.w += 4.0f;
		const float lightScale = rt.GIGameLamps && pbr ? pbr->Constants.LinearScales.x : 1.0f;
		c.sunColor = D3DXVECTOR4(lin(sunColor.x) * lightScale, lin(sunColor.y) * lightScale, lin(sunColor.z) * lightScale, 0.0f);
		if (sunUp && RtAmbient::GISunDuskFadeOn()) {
			const float t = std::clamp((fabsf(TheShaderManager->GameState.dayLight - 0.5f) - 0.1f) / 0.4f, 0.0f, 1.0f);
			const float fade = t * t * (3.0f - 2.0f * t);
			c.sunColor.x *= fade; c.sunColor.y *= fade; c.sunColor.z *= fade;
		}
		const float glowNow = RtAmbient::GlowGINow(giDay), clampNow = RtAmbient::GIClampNow(giDay);
		const float ambientScale = rt.GIGameLamps && rt.GIAmbientUnits && pbr ? pbr->Constants.LinearScales.y : 1.0f;
		c.ambient = D3DXVECTOR4(lin(ambient.x) * ambientScale, lin(ambient.y) * ambientScale, lin(ambient.z) * ambientScale, glowNow);
		c.sunColor.w = RtCore::GlowAtlasImage() >= 0 && glowNow > 0.0f ? 1.0f : 0.0f;
		const bool replaceSky = AmbientReplaceActive();
		const float giStrengthNow = TheShaderManager->GameState.isExterior && rt.GIStrengthNight >= 0.0f ? std::lerp(rt.GIStrengthNight, rt.GIStrength, TheShaderManager->GameState.transitionCurve) : rt.GIStrength;
		const float invGiStrength = std::clamp(1.0f / (std::max)(giStrengthNow, 0.05f), 0.0f, 3.5f);
		const float giSky = replaceSky ? invGiStrength : !TheShaderManager->GameState.isExterior ? 0.0f : rt.GISkyNight < 0.0f ? rt.GISky : std::lerp(rt.GISkyNight, rt.GISky, TheShaderManager->GameState.transitionCurve);
		const float giAmbient = replaceSky ? (rt.GIAmbient * invGiStrength) : rt.GIAmbient;
		c.gi = D3DXVECTOR4(rt.GIDistance, 1.0f + giSky, (float)RtGILamps(c), giAmbient);
		c.gi2 = D3DXVECTOR4(rt.GIOffscreen, 0.05f, clampNow, (float)rt.Interleave);
		IDirect3DSurface9* frame = nullptr;
		if (SUCCEEDED(Device->GetRenderTarget(0, &frame)) && frame) {
			if (RenderRect::Active()) {
				const RECT srcRect = { 0, 0, (LONG)RenderRect::Width(TheRenderManager->width), (LONG)RenderRect::Height(TheRenderManager->height) };
				const RECT dstRect = { 0, 0, (LONG)traceW, (LONG)traceH };
				Device->StretchRect(frame, &srcRect, rtLightSurface, &dstRect, D3DTEXF_LINEAR);
			} else {
				Device->StretchRect(frame, nullptr, rtLightSurface, nullptr, D3DTEXF_LINEAR);
			}
			frame->Release();
			if (rt.GIReuse > 0 && TheSettingManager->GetSettingI("Main.Main.RayTracing", "DenoiseBackbone") != 0 &&
				RtDenoise::GIMotion(Device, rtLightSurface, traceW, traceH, RtRectScaleX(), RtRectScaleY())) c.gi2.y = -c.gi2.y;
		}
	}
	const float giYBase = c.gi.y;
	const bool skySh = TheShaderManager->GameState.isExterior && gi && rt.SkyMissSH && c.gi.y > 1.0f && RtImageLamps >= 0 && TheShaderManager->Shaders.Sky;
	if (skySh) {
		PBRShaders* pbrSky = TheShaderManager->Shaders.PBR;
		const float scale = rt.GIGameLamps && rt.GIAmbientUnits && pbrSky ? pbrSky->Constants.LinearScales.y : 1.0f;
		const D3DXVECTOR4* sh = TheShaderManager->Shaders.Sky->Constants.IrradianceObjects;
		float flat[28] = {};
		for (int k = 0; k < 9; k++) {
			const float band = k == 0 ? 1.0f : k < 4 ? 1.5f : 4.0f;
			flat[3 * k] = sh[k].x * band * scale;
			flat[3 * k + 1] = sh[k].y * band * scale;
			flat[3 * k + 2] = sh[k].z * band * scale;
		}
		const float nightFill = RtAmbient::SkyMissNightAmbientNow(giDay);
		if (nightFill > 0.0f) {
			for (int k = 0; k < 27; k++) flat[k] *= 1.0f - nightFill;
			flat[0] += c.ambient.x * nightFill; flat[1] += c.ambient.y * nightFill; flat[2] += c.ambient.z * nightFill;
		}
		memcpy(RtSkyData, flat, sizeof(flat));
	}
	RtSkyDataOn = skySh;
	const int alphaAtlas = RtCore::AlphaAtlasImage() >= 0 ? RtCore::AlphaAtlasImage() : RtImageAlphaStandIn;
	if (alphaAtlas < 0) return;
	const int albedoAtlas = RtCore::AlbedoAtlasImage() >= 0 ? RtCore::AlbedoAtlasImage() : RtImageAlbedoStandIn;
	if (RtImageLight < 0 || albedoAtlas < 0) return;
	const bool aoOrSky = aoOn || skyOn;
	const int aoInterleave = aoOrSky ? rt.Interleave : 1;
	c.gi2.w = (float)aoInterleave;
	const D3DXMATRIX viewToWorldPlain = c.viewToWorld;
	if (RenderRect::On && TheShaderManager->Effects.TAA) {
		const D3DXVECTOR2 j = TheShaderManager->Effects.TAA->DepthJitterUV();
		const float a = 2.0f * j.x / proj._11, b = -2.0f * j.y / proj._22;
		c.viewToWorld._31 += a * c.viewToWorld._11 + b * c.viewToWorld._21;
		c.viewToWorld._32 += a * c.viewToWorld._12 + b * c.viewToWorld._22;
		c.viewToWorld._33 += a * c.viewToWorld._13 + b * c.viewToWorld._23;
	}
	{
		float slack[3]; DxvkCompute::DisplaceRtSlack(slack);
		c.viewToWorld._41 = slack[0]; c.viewToWorld._42 = slack[1]; c.viewToWorld._43 = (std::max)(slack[2], slack[1] + 1.0f);
	}
	const int aoAlpha = rt.AOAlpha == 1 && RtCore::DecalsTraced() ? 3 : rt.AOAlpha;
	c.gi3 = D3DXVECTOR4((float)rt.GIInterleave, (float)aoAlpha, 0.0f, 0.0f);
	static D3DXMATRIX prevViewToWorld;
	static D3DXVECTOR4 prevCamera;
	static UInt32 giParity = 0;
	static float prevLight[GILightKeys] = {};
	static float giCap = 0.0f;
	static float RtGIChange = 0.0f;
	const bool reuse = gi && rt.GIReuse > 0 && RtImageReservoir[0][0] >= 0 && RtImageReservoir[1][1] >= 0;
	const bool merged = aoOrSky && reuse && aoInterleave == 1 && rt.GIInterleave == 1 && rt.GlowDirect <= 0.0f;
	const bool giPass = reuse && !merged && RtGIShader >= 0;
	const bool runAoPass = aoOrSky || (gi && !giPass);
	const bool exterior = TheShaderManager->GameState.isExterior;
	const bool cacheOn = rt.RadianceCache && rt.CacheStrength > 0.0f && (giPass || merged) && RtImageCache >= 0 && RtCacheShader >= 0 &&
		(rt.CacheExteriors || !exterior);
	const float giTestFlag = gi && rt.DebugView == 9 ? 32.0f : 0.0f;
	const bool offscreenView = (rt.DebugView == 7 && (giPass || merged)) || (gi && !rt.GIScreenLight) || giTestFlag > 0.0f;
	const int cacheRays = exterior ? rt.CacheRaysExterior : rt.CacheRays, cacheSpread = exterior ? rt.CacheSpreadExterior : rt.CacheSpread;
	RtAmbient::CacheConstants cc, cc2;
	memset(&cc, 0, sizeof(cc)); memset(&cc2, 0, sizeof(cc2));
	const bool cascade2 = cacheOn && rt.CacheCascades >= 2;
	const bool coarseUpdate = cascade2 && RtCore::PassesLeft() >= 4;
	const int cacheFlags = cacheOn ? (rt.CacheVisibility ? 1 : 0) | (cascade2 ? 2 : 0) : 0;
	const bool screenAmbientOut = gi && rt.GIScreenAmbientOut && rt.GIScreenLight && rt.DebugView != 7 && rt.DebugView != 9 && AmbientReplaceActive() && exterior;
	if (gi && !(cacheOn || offscreenView || screenAmbientOut)) {
		c.gi.z = (std::min)(c.gi.z, (float)(RtAmbient::GILampsMax - 1));
		c.lampPos[RtAmbient::GILampsMax - 1] = D3DXVECTOR4(0.0f, 0.0f, 0.0f, 0.0f);
		c.lampColor[RtAmbient::GILampsMax - 1] = D3DXVECTOR4(0.0f, 0.0f, 0.0f, 0.0f);
	}
	if (cacheOn || offscreenView || screenAmbientOut) {
		const D3DXVECTOR4& camera = TheRenderManager->CameraPosition;
		const double size = rt.CacheCellSize;
		const double cell[3] = { floor(camera.x / size), floor(camera.y / size), floor(camera.z / size) };
		cc.cacheA = D3DXVECTOR4((float)(camera.x - cell[0] * size), (float)(camera.y - cell[1] * size), (float)(camera.z - cell[2] * size), (float)size + 1024.0f * (float)cacheFlags);
		cc.cacheB = D3DXVECTOR4((float)cell[0], (float)cell[1], (float)cell[2], cacheOn ? rt.CacheStrength : 0.0f);
		c.gi.z = (std::min)(c.gi.z, (float)(RtAmbient::GILampsMax - 1));
		c.lampPos[RtAmbient::GILampsMax - 1] = cc.cacheA;
		c.lampColor[RtAmbient::GILampsMax - 1] = cc.cacheB;
		if (offscreenView) c.lampColor[RtAmbient::GILampsMax - 1].w += 16.0f + giTestFlag;
		if (screenAmbientOut) c.lampColor[RtAmbient::GILampsMax - 1].w += 64.0f;
	}
	RtAmbient::GIConstants g;
	memset(&g, 0, sizeof(g));
	if (reuse && (giPass || merged)) {
		const D3DXVECTOR4& camera = TheRenderManager->CameraPosition;
		float light[GILightKeys] = {};
		auto luma = [](const D3DXVECTOR4& v) { return 0.2126f * v.x + 0.7152f * v.y + 0.0722f * v.z; };
		for (int k = 0; k < RtAmbient::GILampsMax && k < (int)c.gi.z; k++) {
			light[0] += luma(c.lampColor[k]);
			light[1] = (std::max)(light[1], luma(c.lampColor[k]));
		}
		light[2] = c.gi.z;
		light[3] = fmodf(c.sunDir.w, 4.0f) > 0.5f ? luma(c.sunColor) : 0.0f;
		light[4] = fmodf(c.sunDir.w, 4.0f) > 0.5f ? c.sunDir.z * 10.0f : 0.0f;
		float giLightLast[GILightKeys];
		memcpy(giLightLast, prevLight, sizeof(giLightLast));
		memcpy(prevLight, light, sizeof(light));
		auto rel = [&](int k) { return fabsf(light[k] - giLightLast[k]) / (std::max)((std::max)(fabsf(light[k]), fabsf(giLightLast[k])), 0.01f); };
		const float lampShare = fmodf(c.sunDir.w, 4.0f) > 0.5f && light[3] > 0.02f ? 0.1f : 1.0f;
		RtGIChange = (std::max)((std::max)(rel(3), rel(4)), lampShare * (std::max)((std::max)(rel(0), rel(1)), rel(2)));
		if (RtGIChange < 0.03f) RtGIChange = 0.0f;
		giCap = RtGIChange > 0.0f ? (std::min)(giCap, std::clamp(0.5f / RtGIChange, 1.0f, (float)rt.GIReuse)) : (std::min)(giCap + 1.0f, (float)rt.GIReuse);
		const int reuseFlags = (rt.GIReuseSpread ? 1 : 0) | (rt.GIReuseShuffle ? 2 : 0) | (rt.SampleLockFix ? 4 : 0) | (giSamplePoints ? 16 : 0) | (giSamplePoints && rt.GIValidate ? 32 : 0);
		const D3DXVECTOR4 reuseNow = RtGIHistory ? D3DXVECTOR4(camera.x - prevCamera.x, camera.y - prevCamera.y, camera.z - prevCamera.z, (std::max)(giCap, 1.0f) + 64.0f * rt.GISpatial + 4096.0f * reuseFlags)
												 : D3DXVECTOR4(0.0f, 0.0f, 0.0f, 0.0f);
		const D3DXMATRIX& last = RtGIHistory ? prevViewToWorld : viewToWorldPlain;
		if (giPass) {
			g.viewToWorld = c.viewToWorld;
			g.prevViewToWorld = last;
			g.projection = c.projection;
			g.origin = c.origin;
			g.gi = c.gi;
			g.sunDir = c.sunDir;
			g.sunColor = c.sunColor;
			g.ambient = c.ambient;
			memcpy(g.lampPos, c.lampPos, sizeof(g.lampPos));
			memcpy(g.lampColor, c.lampColor, sizeof(g.lampColor));
			g.gi2 = D3DXVECTOR4(c.gi2.x, c.gi2.y, c.gi2.z, (float)rt.GIInterleave);
			g.reuse = reuseNow;
			c.gi.y = 0.0f;
		} else {
			const D3DXMATRIX& m = last;
			const D3DXVECTOR3 r0(m._11, m._12, m._13), r1(m._21, m._22, m._23), r2(m._31, m._32, m._33);
			D3DXVECTOR3 x;
			D3DXVec3Cross(&x, &r0, &r1);
			const float sign = D3DXVec3Dot(&x, &r2) < 0.0f ? -1.0f : 1.0f;
			c.prevRot = D3DXVECTOR4(r0.x, r0.y, r0.z, r1.x);
			c.reuse = D3DXVECTOR4(r1.y, r1.z, reuseNow.x, reuseNow.y);
			c.gi3.z = 1.0f;
			c.gi3.w = reuseNow.z;
			c.sky.z = reuseNow.w;
			c.sky.w = sign;
		}
		prevViewToWorld = viewToWorldPlain;
		prevCamera = camera;
	}
	const bool mergedNow = merged && c.gi3.z > 0.5f;
	const bool cacheNow = cacheOn && (giPass || mergedNow);
	bool cacheReset = false;
	if (cacheOn && !cacheNow) {
		c.lampColor[RtAmbient::GILampsMax - 1] = D3DXVECTOR4(0.0f, 0.0f, 0.0f, (offscreenView ? 16.0f + giTestFlag : 0.0f) + (screenAmbientOut ? 64.0f : 0.0f));
		g.lampColor[RtAmbient::GILampsMax - 1] = c.lampColor[RtAmbient::GILampsMax - 1];
	}
	if (cacheNow) {
		cc.origin = c.origin;
		cc.gi = c.gi;
		cc.sunDir = c.sunDir;
		cc.sunColor = c.sunColor;
		cc.ambient = c.ambient;
		memcpy(cc.lampPos, c.lampPos, sizeof(cc.lampPos));
		memcpy(cc.lampColor, c.lampColor, sizeof(cc.lampColor));
		cc.gi2 = c.gi2;
		cacheReset = !RtCacheValid || RtCacheCellSize != rt.CacheCellSize || RtCacheFlags != cacheFlags;
		const UINT div = cacheReset ? 1u : (UINT)cacheSpread;
		const float cacheFrames = RtHistoryTime::Frames((float)rt.CacheFrames, RtDenoise::HistoryClock());
		if (cacheReset) RtCacheCap = 2.0f;
		else RtCacheCap = RtGIChange > 0.0f ? (std::max)(2.0f, (std::min)(RtCacheCap, 0.5f / RtGIChange)) : (std::min)(RtCacheCap + 1.0f / (float)div, cacheFrames);
		cc.cacheC = D3DXVECTOR4((float)cacheRays, cacheReset ? -RtCacheCap : (std::min)(RtCacheCap, cacheFrames),
			(float)(TheFrameRateManager->FrameNumber % div), (float)div);
		cc.cacheD = D3DXVECTOR4((float)((TheFrameRateManager->FrameNumber / div) % 4096u), (float)RtAmbient::CacheLazyPeriod, 2.5f, 0.0f);
		cc2 = cc;
		const UINT div2 = cacheReset ? 1u : (std::min)(div * 2u, 64u);
		cc2.cacheC.z = (float)(TheFrameRateManager->FrameNumber % div2);
		cc2.cacheC.w = (float)div2;
		cc2.cacheD.x = (float)((TheFrameRateManager->FrameNumber / div2) % 4096u);
		cc2.cacheD.w = 1.0f;
	}
	bool lampImage = false;
	if (gi && RtLampCount > (int)(c.gi.z + 0.5) && RtImageGIOut >= 0 && RtImageReservoir[1][1] >= 0 && RtImageCache >= 0 && RtFillLamps(Device)) {
		lampImage = true;
		c.gi.z = g.gi.z = cc.gi.z = cc2.gi.z = -(float)RtLampCount;
	}
	bool lampsBound = lampImage;
	if (skySh && !lampImage) lampsBound = RtFillLamps(Device);
	const bool skyShNow = skySh && lampsBound;
	if (skyShNow) {
		if (c.gi.y > 0.5f) c.gi.y += 10.0f;
		if (g.gi.y > 0.5f) g.gi.y += 10.0f;
		cc.gi.y = cc2.gi.y = giYBase + 10.0f;
	}
	const int cur = giParity & 1, prev = cur ^ 1;
	const bool glowAtlas = gi && c.sunColor.w > 0.5f;
	const bool aoLamps = lampsBound;
	const int images[13] = { RtImageIn, RtImageOut, cacheNow && mergedNow ? RtImageCache : RtImageGI, alphaAtlas, RtImageLight, albedoAtlas,
		RtImageReservoir[prev][0], RtImageReservoir[prev][1], RtImageReservoir[cur][0], RtImageReservoir[cur][1],
		RtImageGIOut, glowAtlas ? RtCore::GlowAtlasImage() : aoLamps ? albedoAtlas : RtImageGIOut, RtImageLamps };
	const UINT aoImages = aoLamps ? 13u : mergedNow ? (glowAtlas ? 12u : 11u) : (glowAtlas && RtImageGIOut >= 0 && RtImageReservoir[1][1] >= 0 ? 12u : 6u);
	const int giImages[13] = { RtImageIn, RtImageReservoir[prev][0], RtImageReservoir[prev][1], alphaAtlas, RtImageLight, albedoAtlas,
		RtImageReservoir[cur][0], RtImageReservoir[cur][1], RtImageGIOut, RtImageGlowList,
		glowAtlas ? RtCore::GlowAtlasImage() : lampsBound ? albedoAtlas : RtImageGlowList,
		RtImageCache >= 0 ? RtImageCache : RtImageGIOut, RtImageLamps };
	const int cacheImages[13] = { RtImageCache, RtImageCache, RtImageCache, alphaAtlas, RtImageCache, albedoAtlas, RtImageCache, RtImageCache,
		RtImageCache, RtImageCache, RtImageCache, glowAtlas ? RtCore::GlowAtlasImage() : lampsBound ? albedoAtlas : RtImageCache, RtImageLamps };
	const UINT cacheGroups = RtAmbient::CacheCells / (cacheNow ? (UINT)cc.cacheC.w : 1u) / 64u;
	const UINT cacheGroups2 = RtAmbient::CacheCells / (cacheNow ? (std::max)((UINT)cc2.cacheC.w, 1u) : 1u) / 64u;
	const bool glowOk = (giPass || mergedNow) && RtImageGIOut >= 0 && RtImageGlowList >= 0 && RtFillGlowLights(Device, rt.GlowDirect);
	if ((giPass || mergedNow) && !glowOk) { RtGIHistory = false; return; }
	if (!RtCore::CopyIn(RtImageIn, rtInputTexture) || (gi && !RtCore::CopyIn(RtImageLight, rtLightTexture)) ||
		(glowOk && !RtCore::CopyIn(RtImageGlowList, RtGlowTexture)) ||
		(cacheNow && !RtCore::AddPass(RtCacheShader, cacheImages, lampsBound ? 13 : glowAtlas ? 12 : 6, 0x1, &cc, sizeof(cc), cacheGroups, 1)) ||
		(cacheNow && coarseUpdate && !RtCore::AddPass(RtCacheShader, cacheImages, lampsBound ? 13 : glowAtlas ? 12 : 6, 0x1, &cc2, sizeof(cc2), cacheGroups2, 1)) ||
		(runAoPass && !RtCore::AddPass(RtShader, images, aoImages, mergedNow ? (cacheNow ? 0x702 : 0x706) : 0x6, &c, sizeof(c), ((aoInterleave >= 2 ? (traceW + 1) / 2 : traceW) + 7) / 8,
			((aoInterleave >= 4 ? (traceH + 1) / 2 : traceH) + 7) / 8)) ||
		(giPass && !RtCore::AddPass(RtGIShader, giImages, lampsBound ? 13 : cacheNow ? 12 : glowAtlas ? 11 : 10, 0x1C0, &g, sizeof(g), (traceW + 7) / 8, (traceH + 7) / 8)) ||
		(aoOrSky && !RtCore::CopyOut(RtImageOut, rtRawSurface)) ||
		(gi && !RtCore::CopyOut(giPass || mergedNow ? RtImageGIOut : RtImageGI, rtGISurface))) { RtGIHistory = false; RtCacheValid = false; return; }
	RtCacheValid = cacheNow;
	RtCacheCellSize = rt.CacheCellSize;
	RtCacheFlags = cacheFlags;
	if (giPass || mergedNow) giParity++;
	RtGIHistory = giPass || mergedNow;
	RtAOTraced = aoOn;
	RtSkyTraced = skyOn;
	RtGITraced = gi;
	RtTracedFrame = TheFrameRateManager->FrameNumber;
	if (traced++ == 0)
		Logger::Log("UNOFFICIAL RT AO/GI: traced (%ux%u, %d AO rays of %.0f units, sky %s, GI %s).", width, height, aoOn ? rt.RayCount : 0, rt.Distance,
			skyOn ? "on" : "off", gi ? "on (1 bounce ray)" : "off");
}

std::string AmbientLightEffect::RtStatusText() {
	const RtAmbient::Settings& s = RtAmbient::Current;
	if (!s.Enabled && !s.GI && !s.Sky)
		return "RT AO / Sky / GI all off (AOMode / SkyMode / GIMode set to Raster or Off)";
	const unsigned frame = TheFrameRateManager ? TheFrameRateManager->FrameNumber : 0;
	const char* state = !RtAmbient::PassesWanted() ? "on but Vulkan passes are off" :
		!RtAmbient::CoreReady() ? "on but the RT core is not running (no helper, or still starting)" : "running";
	char t[450];
	sprintf_s(t, "RT AO %s / Sky %s / GI %s (%s) | traced this frame %s (last f%u%s) | %d AO rays of %.0f units, %d sky rays, GI %d reuse, Denoise %s, Interleave %d",
		s.Enabled ? (RtAOTraced ? "on, traced" : "on") : "off",
		s.Sky ? (RtSkyTraced ? "on, traced" : "on") : "off",
		s.GI ? (RtGITraced ? "on, traced" : "on") : "off",
		state,
		RtTracedFrame == frame ? "yes" : "no", RtTracedFrame == 0xFFFFFFFF ? 0u : RtTracedFrame, RtTracedFrame == 0xFFFFFFFF ? ", never" : "",
		s.Enabled ? s.RayCount : 0, s.Distance, s.Sky ? s.SkyRays : 0, s.GIReuse, s.Denoise ? "on" : "off", s.Interleave);
	return t;
}
