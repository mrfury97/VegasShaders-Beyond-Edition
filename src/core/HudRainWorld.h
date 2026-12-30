#pragma once

// UNOFFICIAL 2026-12-08 HudRainWorld (Compute/HudRainWorld.comp): deferred world-object raindrops (AllObjects)
// running as a Vulkan compute pass right after WorldSurface / BloodFluid and before DeferredSun / DeferredLamps /
// FlashlightDeferred. Replaces HUD_RAIN_ON inside SM 3.0 Object/Parallax/Skin templates.

#include <algorithm>
#include <cmath>
#include <cstring>
#include "GpuProfiler.h"
#include "CapturedNormals.h"
#include "DeferredDepth.h"
#include "DeferredRenderer.h"
#include "DxvkCompute.h"
#include "LinearScene.h"
#include "RenderRect.h"
#include "RtLightUnits.h"
#include "../effects/ShadowsExteriors/ShadowsExterior.h"
#include "../effects/WetnessEffects/HudRaindrops.h"

namespace HudRainWorld {

	inline ID3D9NvrExtPipeline* ComputePipeline = nullptr;
	inline ID3D9NvrExtBuffer* ComputeUbo = nullptr;
	inline IDirect3DTexture9* CopyTex = nullptr;
	inline IDirect3DSurface9* CopySurf = nullptr;
	inline D3DFORMAT CopyFmt = D3DFMT_UNKNOWN;
	inline UINT CopyW = 0, CopyH = 0;
	inline IDirect3DTexture9* ComputeRt0DummyTex = nullptr;
	inline IDirect3DSurface9* ComputeRt0DummySurf = nullptr;
	inline bool ComputeTried = false, ComputeFailed = false;
	inline unsigned long long StatDispatches = 0;

	struct ComputePush {
		UINT pointSampler;
		UINT linearClamp;
		UINT mipWrap;
		UINT pad;
	};
	struct ComputeConstants {
		int   viewport[4];       // 0: box.left, box.top, box.w, box.h
		int   texSize[4];        // 1: t.Width, t.Height, 0, 0
		float cam[6][4];         // 2..7: DeferredDepth::Frame[0..5]
		float shadowOrtho[16];   // 8..11: TESR_ShadowCameraToLightTransformOrtho
		float world[4];          // 12: xyz = camPos, w = isExterior
		float draw[4];           // 13: x = 1, y = threshold, z = clock, w = refraction * 0.01
		float look[4];           // 14: x = reflection, y = gloss, z = wetGloss, w = dropSize
		float worldParams[4];    // 15: x = worldWet, y = darkness, z = orthoTexel, w = debugView
		float gamma[4];          // 16: x = gamma, y = 1/gamma, z = isLinear, w = depthMode
		float ambient[4];        // 17: xyz = flat outdoor ambient, w = skyScale
		float skySH[9][4];       // 18..26: TESR_SkyIrradianceObjects[0..8]
	};
	static_assert(sizeof(ComputeConstants) == 27 * 16, "HudRainWorld ComputeConstants layout mismatch");

	inline void ReleaseCopy() {
		if (CopySurf) { CopySurf->Release(); CopySurf = nullptr; }
		if (CopyTex) { CopyTex->Release(); CopyTex = nullptr; }
		CopyFmt = D3DFMT_UNKNOWN;
		CopyW = CopyH = 0;
	}

	inline void ReleaseResources() {
		ReleaseCopy();
		if (ComputeRt0DummySurf) { ComputeRt0DummySurf->Release(); ComputeRt0DummySurf = nullptr; }
		if (ComputeRt0DummyTex) { ComputeRt0DummyTex->Release(); ComputeRt0DummyTex = nullptr; }
		ComputeTried = false;
		ComputeFailed = false;
	}

	inline bool EnsureAlbedoCopy(IDirect3DDevice9* d, UINT w, UINT h, D3DFORMAT fmt) {
		if (CopyTex && CopySurf && CopyW == w && CopyH == h && CopyFmt == fmt) return true;
		ReleaseCopy();
		if (FAILED(d->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, fmt, D3DPOOL_DEFAULT, &CopyTex, NULL)) ||
			FAILED(CopyTex->GetSurfaceLevel(0, &CopySurf))) {
			ReleaseCopy();
			Logger::Log("[ERROR] UNOFFICIAL HudRainWorld: could not create Albedo copy target (%ux%u)", w, h);
			return false;
		}
		CopyFmt = fmt;
		CopyW = w;
		CopyH = h;
		return true;
	}

	inline bool EnsureReady(IDirect3DDevice9* d) {
		if (ComputeFailed) return false;
		if (!DxvkCompute::PassesOnRect() || !DxvkCompute::Available() || DxvkCompute::KeptOnD3D9("HudRainWorld")) return false;
		if (TheSettingManager->GetSettingI("Main.Main.Performance", "NvrDxvkDeferred") == 0) return false;
		if (!ComputePipeline) {
			if (ComputeTried) return false;
			ComputeTried = true;
			static const NVR_EXT_BINDING_DESC kBindings[] = {
				{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE,  0, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_albedoCopy
				{ 1, 1, NVR_EXT_BIND_SAMPLED_IMAGE,  1, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_normals
				{ 1, 2, NVR_EXT_BIND_SAMPLED_IMAGE,  2, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_depth
				{ 1, 3, NVR_EXT_BIND_SAMPLED_IMAGE,  3, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_dropTex
				{ 1, 4, NVR_EXT_BIND_SAMPLED_IMAGE,  4, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_ortho
				{ 1, 5, NVR_EXT_BIND_STORAGE_IMAGE,  5, NVR_EXT_VIEW_2D, TRUE,  0 }, // i_scene
				{ 1, 6, NVR_EXT_BIND_STORAGE_IMAGE,  6, NVR_EXT_VIEW_2D, TRUE,  0 }, // i_albedo
				{ 1, 7, NVR_EXT_BIND_STORAGE_IMAGE,  7, NVR_EXT_VIEW_2D, TRUE,  0 }, // i_material
				{ 1, 8, NVR_EXT_BIND_STORAGE_IMAGE,  8, NVR_EXT_VIEW_2D, TRUE,  0 }, // i_payload
				{ 2, 0, NVR_EXT_BIND_UNIFORM_BUFFER, 0, NVR_EXT_VIEW_2D, FALSE, 0 }, // Constants
				{ 0, 0, NVR_EXT_BIND_SAMPLER,        0, NVR_EXT_VIEW_2D, FALSE, 0 }, // pointSampler
				{ 0, 0, NVR_EXT_BIND_SAMPLER,        1, NVR_EXT_VIEW_2D, FALSE, 4 }, // linearClamp
				{ 0, 0, NVR_EXT_BIND_SAMPLER,        2, NVR_EXT_VIEW_2D, FALSE, 8 }, // mipWrap
			};
			ComputePipeline = DxvkCompute::CreatePipeline("HudRainWorld", kBindings, _countof(kBindings), sizeof(ComputePush), true);
			if (ComputePipeline) ComputeUbo = DxvkCompute::CreateBuffer(sizeof(ComputeConstants), NVR_EXT_BUFFER_UNIFORM | NVR_EXT_BUFFER_TRANSFER_DST, "HudRainWorld UBO");
			if (!ComputePipeline || !ComputeUbo) {
				DxvkCompute::Drop(ComputePipeline);
				DxvkCompute::Drop(ComputeUbo);
				ComputeFailed = true;
				Logger::Log("[WARNING] UNOFFICIAL HudRainWorld: Compute\\HudRainWorld.spv could not be set up; world AllObjects raindrops disabled");
				return false;
			}
			Logger::Log("UNOFFICIAL HudRainWorld: Vulkan compute path ready (Compute\\HudRainWorld.spv)");
		}
		if (!ComputeRt0DummySurf) {
			if (FAILED(d->CreateTexture(1, 1, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &ComputeRt0DummyTex, NULL)) ||
				FAILED(ComputeRt0DummyTex->GetSurfaceLevel(0, &ComputeRt0DummySurf))) {
				ComputeFailed = true;
				return false;
			}
		}
		return true;
	}

	inline void Apply(IDirect3DDevice9* d) {
		if (!d || !DeferredRenderer::Live || !CapturedNormals::V2Compiled || !CapturedNormals::Drawn) return;
		if (!CapturedNormals::AlbedoSurface || !CapturedNormals::MaterialSurface || !CapturedNormals::Texture) return;
		if (!TheSettingManager || !TheShaderManager) return;

		HudRaindropsEffect* hr = TheShaderManager->Effects.HudRaindrops;
		if (!hr || !hr->IsWorldActive()) return;

		IDirect3DBaseTexture9* dropTex = TheTextureManager
			? TheTextureManager->GetFileTexture("Data\\Textures\\Effects\\hud_raindrops.dds", TextureRecord::TextureRecordType::PlanarBuffer)
			: nullptr;
		if (!dropTex) {
			static bool warnedDrop = false;
			if (!warnedDrop) {
				warnedDrop = true;
				Logger::Log("[ERROR] UNOFFICIAL HudRainWorld: Data\\Textures\\Effects\\hud_raindrops.dds could not be loaded; pass skipped");
			}
			return;
		}

		IDirect3DSurface9* target = nullptr;
		if (FAILED(d->GetRenderTarget(0, &target)) || !target) return;
		D3DSURFACE_DESC t = {}, aDesc = {}, mDesc = {};
		if (FAILED(target->GetDesc(&t)) || FAILED(CapturedNormals::AlbedoSurface->GetDesc(&aDesc)) ||
			FAILED(CapturedNormals::MaterialSurface->GetDesc(&mDesc))) {
			target->Release();
			return;
		}
		if (t.Format != D3DFMT_A16B16G16R16F || aDesc.Format != D3DFMT_A16B16G16R16F || mDesc.Format != D3DFMT_A16B16G16R16F ||
			t.Width != aDesc.Width || t.Height != aDesc.Height || t.Width != mDesc.Width || t.Height != mDesc.Height ||
			t.MultiSampleType != D3DMULTISAMPLE_NONE || aDesc.MultiSampleType != D3DMULTISAMPLE_NONE || mDesc.MultiSampleType != D3DMULTISAMPLE_NONE) {
			target->Release();
			return;
		}

		if (!EnsureReady(d) || !EnsureAlbedoCopy(d, t.Width, t.Height, aDesc.Format)) {
			target->Release();
			return;
		}

		ID3D9NvrExt* ext = DxvkCompute::Extension();
		ID3D9NvrExtSampler* pointSamp = DxvkCompute::PointClamp();
		ID3D9NvrExtSampler* linearSamp = DxvkCompute::LinearClamp();
		ID3D9NvrExtSampler* mipWrap = DxvkCompute::MipSampler(false, NVR_EXT_ADDRESS_WRAP);
		if (!mipWrap) mipWrap = DxvkCompute::LinearWrap();
		if (!ext || !pointSamp || !linearSamp || !mipWrap) {
			target->Release();
			return;
		}

		const bool linearDepth = DeferredDepth::EnsureLinear(d);
		const bool rawDepth = !linearDepth && DeferredDepth::Ready() && DeferredDepth::Texture != nullptr;
		if (!DeferredDepth::Ready() && !linearDepth) DeferredDepth::FillFrame(d);

		IDirect3DTexture9* depthTex = nullptr;
		float depthMode = 0.0f;
		D3DXVECTOR4 camFrame[6] = {};
		memcpy(camFrame, DeferredDepth::Frame, sizeof(camFrame));
		if (linearDepth && DeferredDepth::LinearTexture) {
			depthTex = DeferredDepth::LinearTexture;
			depthMode = 1.0f;
		} else if (rawDepth) {
			depthTex = DeferredDepth::Texture;
			depthMode = 2.0f;
		} else if (TheTextureManager && TheTextureManager->DepthTexture && TheRenderManager) {
			D3DSURFACE_DESC dDesc = {};
			if (SUCCEEDED(TheTextureManager->DepthTexture->GetLevelDesc(0, &dDesc)) && dDesc.Width > 0 && dDesc.Height > 0) {
				TheRenderManager->ResolveDepthBuffer(TheTextureManager->DepthTexture);
				depthTex = TheTextureManager->DepthTexture;
				depthMode = 2.0f;
				camFrame[5].z = 1.0f / (float)dDesc.Width;
				camFrame[5].w = 1.0f / (float)dDesc.Height;
			}
		}
		if (camFrame[5].z <= 0.0f || camFrame[5].w <= 0.0f) {
			camFrame[5].z = 1.0f / (float)t.Width;
			camFrame[5].w = 1.0f / (float)t.Height;
		}

		D3DVIEWPORT9 savedVp = {}; d->GetViewport(&savedVp);
		D3DVIEWPORT9 vp = {}; RenderRect::ResolveSceneViewport(d, false, false, vp);
		RECT box = {
			(std::max)(0L, (LONG)vp.X),
			(std::max)(0L, (LONG)vp.Y),
			(std::min)((LONG)t.Width, (LONG)(vp.X + vp.Width)),
			(std::min)((LONG)t.Height, (LONG)(vp.Y + vp.Height))
		};
		if (box.right <= box.left || box.bottom <= box.top) {
			target->Release();
			return;
		}

		const auto& gs = TheShaderManager->GameState;
		const D3DXVECTOR4& camPos = TheRenderManager->CameraPosition;
		const float world[4] = {
			_finite(camPos.x) ? camPos.x : 0.0f,
			_finite(camPos.y) ? camPos.y : 0.0f,
			_finite(camPos.z) ? camPos.z : 0.0f,
			gs.isExterior ? 1.0f : 0.0f
		};

		auto orthoIt = TheTextureManager->TextureNames.find("TESR_OrthoMapBuffer");
		IDirect3DBaseTexture9* orthoTex = (orthoIt != TheTextureManager->TextureNames.end() && orthoIt->second) ? *orthoIt->second : nullptr;
		ShadowsExteriorEffect* shadows = TheShaderManager->Effects.ShadowsExteriors;
		auto orthoMatIt = TheShaderManager->FindConstant("TESR_ShadowCameraToLightTransformOrtho");
		float orthoTexel = 0.0f;
		D3DXMATRIX orthoMat;
		D3DXMatrixIdentity(&orthoMat);
		if (orthoTex && orthoMatIt != TheShaderManager->ConstantsTable.end() && orthoMatIt->second &&
			shadows && shadows->ShadowMapOrthoTexture && TheShaderManager->orthoRequired) {
			orthoTexel = shadows->ShadowMaps[ShadowsExteriorEffect::MapOrtho].ShadowMapInverseResolution;
			memcpy(&orthoMat, orthoMatIt->second, sizeof(orthoMat));
		} else {
			orthoTex = dropTex; // valid dummy binding (skipped in shader when orthoTexel <= 0)
		}

		D3DXVECTOR4 sh[9] = {};
		D3DXVECTOR4 amb = { 0.0f, 0.0f, 0.0f, 0.0f };
		if (gs.isExterior) {
			const D3DXVECTOR4& sa = TheShaderManager->ShaderConst.sunAmbient;
			const D3DXVECTOR3 flat = RtLightUnits::DecodeColor(sa.x, sa.y, sa.z, RtLightUnits::AmbientScale());
			amb = D3DXVECTOR4(flat.x, flat.y, flat.z, RtLightUnits::SkyScale());
			auto found = TheShaderManager->FindConstant("TESR_SkyIrradianceObjects");
			if (found != TheShaderManager->ConstantsTable.end() && found->second) memcpy(sh, found->second, sizeof(sh));
		}

		const float gamma = LinearScene::Gamma > 1.0f ? LinearScene::Gamma : 2.2f;

		ComputeConstants cb = {};
		cb.viewport[0] = (int)box.left;
		cb.viewport[1] = (int)box.top;
		cb.viewport[2] = (int)(box.right - box.left);
		cb.viewport[3] = (int)(box.bottom - box.top);
		cb.texSize[0] = (int)t.Width;
		cb.texSize[1] = (int)t.Height;
		memcpy(cb.cam, camFrame, sizeof(cb.cam));
		memcpy(cb.shadowOrtho, &orthoMat, sizeof(cb.shadowOrtho));
		memcpy(cb.world, world, sizeof(cb.world));
		cb.draw[0] = 1.0f;
		cb.draw[1] = 0.5f - 0.45f * hr->Settings.Density;
		cb.draw[2] = hr->GetClock();
		cb.draw[3] = hr->Settings.Refraction * 0.01f;
		cb.look[0] = hr->Settings.Reflection;
		cb.look[1] = hr->Settings.Gloss;
		cb.look[2] = hr->Settings.WetGloss;
		cb.look[3] = hr->Settings.DropSize;
		cb.worldParams[0] = hr->GetWorldWet();
		cb.worldParams[1] = hr->Settings.Darkness;
		cb.worldParams[2] = orthoTexel;
		cb.worldParams[3] = (float)hr->Settings.DebugView;
		cb.gamma[0] = gamma;
		cb.gamma[1] = 1.0f / gamma;
		cb.gamma[2] = LinearScene::Linear ? 1.0f : 0.0f;
		cb.gamma[3] = depthMode;
		memcpy(cb.ambient, &amb.x, sizeof(cb.ambient));
		memcpy(cb.skySH, sh, sizeof(cb.skySH));

		if (FAILED(ext->UpdateBuffer(ComputeUbo, 0, sizeof(cb), &cb))) {
			target->Release();
			return;
		}

		const UINT w = (UINT)(box.right - box.left);
		const UINT h = (UINT)(box.bottom - box.top);

		static GpuTimer computeTimer("HudRain world (compute)");
		GpuProfileScope gpu(computeTimer, d);

		d->StretchRect(CapturedNormals::AlbedoSurface, &box, CopySurf, &box, D3DTEXF_NONE);

		IDirect3DBaseTexture9* depthBind = depthTex
			? static_cast<IDirect3DBaseTexture9*>(depthTex)
			: static_cast<IDirect3DBaseTexture9*>(CapturedNormals::Texture);
		const bool hasPayload = CapturedNormals::PayloadCompiled && CapturedNormals::MaterialPayloadSurface != nullptr && CapturedNormals::PayloadDrawn;
		if (!CapturedNormals::PayloadDummySurf && !hasPayload) {
			d->CreateRenderTarget(1, 1, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &CapturedNormals::PayloadDummySurf, NULL);
		}
		IDirect3DSurface9* payloadBind = hasPayload ? CapturedNormals::MaterialPayloadSurface : CapturedNormals::PayloadDummySurf;
		NVR_EXT_RESOURCE_BINDING bindings[] = {
			{ 0, NVR_EXT_BIND_SAMPLED_IMAGE,  CopyTex,                          0, 0, 0, FALSE },
			{ 1, NVR_EXT_BIND_SAMPLED_IMAGE,  CapturedNormals::Texture,         0, 0, 0, FALSE },
			{ 2, NVR_EXT_BIND_SAMPLED_IMAGE,  depthBind,                        0, 0, 0, FALSE },
			{ 3, NVR_EXT_BIND_SAMPLED_IMAGE,  dropTex,                          0, 0, 0, FALSE },
			{ 4, NVR_EXT_BIND_SAMPLED_IMAGE,  orthoTex,                         0, 0, 0, FALSE },
			{ 5, NVR_EXT_BIND_STORAGE_IMAGE,  target,                           0, 0, 0, FALSE },
			{ 6, NVR_EXT_BIND_STORAGE_IMAGE,  CapturedNormals::AlbedoSurface,   0, 0, 0, FALSE },
			{ 7, NVR_EXT_BIND_STORAGE_IMAGE,  CapturedNormals::MaterialSurface, 0, 0, 0, FALSE },
			{ 8, NVR_EXT_BIND_STORAGE_IMAGE,  payloadBind,                      0, 0, 0, FALSE },
			{ 0, NVR_EXT_BIND_UNIFORM_BUFFER, ComputeUbo,                       0, 0, sizeof(cb), FALSE },
			{ 0, NVR_EXT_BIND_SAMPLER,        pointSamp,                        0, 0, 0, FALSE },
			{ 1, NVR_EXT_BIND_SAMPLER,        linearSamp,                       0, 0, 0, FALSE },
			{ 2, NVR_EXT_BIND_SAMPLER,        mipWrap,                          0, 0, 0, FALSE },
		};
		ComputePush push = {};
		push.pad = hasPayload ? 1u : 0u;
		NVR_EXT_DISPATCH_DESC dispatch = {};
		dispatch.pPipeline = ComputePipeline;
		dispatch.BindingCount = _countof(bindings);
		dispatch.pBindings = bindings;
		dispatch.pPushData = &push;
		dispatch.PushDataSize = sizeof(push);
		dispatch.GroupsX = (w + 7u) / 8u;
		dispatch.GroupsY = (h + 7u) / 8u;
		dispatch.GroupsZ = 1u;

		DxvkCompute::PreLoad(bindings, _countof(bindings));
		d->SetRenderTarget(0, ComputeRt0DummySurf);
		const HRESULT res = ext->Dispatch(&dispatch);
		d->SetRenderTarget(0, target);
		d->SetViewport(&savedVp);
		if (FAILED(res)) {
			ComputeFailed = true;
			Logger::Log("[WARNING] UNOFFICIAL HudRainWorld: compute dispatch failed (%08lX); world AllObjects raindrops disabled", res);
			target->Release();
			return;
		}
		StatDispatches++;
		target->Release();
	}

}
