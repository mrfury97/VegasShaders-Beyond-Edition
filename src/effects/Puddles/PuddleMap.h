#pragma once
// 2026-11-12 Puddles, map mode (README.md "Puddle map"; Compute/PuddleMap.comp): the large-scale puddle terms (the noise field, the
// rim wander, the rain cover as the top surface's height) computed once per texel of a world-space map round the camera on the NVR
// DXVK extension, instead of in every surface pixel, where they cost the ps_3_0 shaders the temps that forced the lean and dry
// fallbacks (and left 7-layer land, which has no sampler for the ortho map, without any rain cover).
//
// Mode: WETNESS_EFFECTS 3 (ShaderRecord::BuildDefines) when [Shaders.Puddles.Status] and [Shaders.WetnessEffects.Status] are on at
// startup, [Shaders.Puddles.Main] MapMode is on and the extension is there (ModeAtStart). Otherwise WETNESS_EFFECTS 2: the in-shader
// path, unchanged.
//
// TESR_PuddleMap: rgba16f 2048 x 1024, two cascades of 1024 x 1024 side by side (near 4 units a texel, far 20), each snapped to its own
// texel grid round the camera. Built only on frames the ortho map was drawn (its transform is this frame's then), when a cascade
// should move (the camera left the middle quarter of its window), the settings it uses changed, or it holds nothing yet. The
// surfaces read it through TESR_PuddleMapNear / Far, which always describe the BUILT windows (Wetness.hlsl PuddleMapRead):
//   Near: xy the near cascade's texel (0, 0) corner (world), z 1 / its extent (world units), w the camera z the heights are relative to
//   Far:  xyz the same for the far cascade, w 1 = the map holds data (0: the surfaces take "no water, open sky")
#include <algorithm>
#include <cmath>
#include "../../core/DxvkCompute.h"
#include "../../core/GpuProfiler.h"

namespace PuddleMap {
	inline constexpr UINT kSize = 1024;						// one cascade's side, texels
	inline constexpr float kTexel[2] = { 4.0f, 20.0f };		// world units per texel: near, far
	inline bool MapMode = false;							// decided once, before the first shader compiles (ModeAtStart)
	inline bool ModeDecided = false;
	inline IDirect3DTexture9* Texture = nullptr;
	inline IDirect3DSurface9* Surface = nullptr;
	inline ID3D9NvrExtPipeline* Pipeline = nullptr;
	inline bool Failed = false;
	inline D3DXVECTOR4 Near(0.0f, 0.0f, 0.0f, 0.0f), Far(0.0f, 0.0f, 0.0f, 0.0f);	// TESR_PuddleMapNear / Far
	inline float Built[2][2] = { { 0.0f, 0.0f }, { 0.0f, 0.0f } };		// the built windows' corners
	inline float BuiltCameraZ = 0.0f, BuiltInvSize = -1.0f, BuiltQuality = -1.0f;
	inline bool HasData = false;
	inline UINT Builds = 0;

	struct Push {
		float cascade[2][4];
		float ortho[3][4];
		float inverse[3][4];
		float camera[4];
		float params[4];
		INT32 orthoSize[2];
	};
	static_assert(sizeof(Push) == 168, "PuddleMap.comp push block");
	inline const NVR_EXT_BINDING_DESC Bindings[] = {
		{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE, 0, NVR_EXT_VIEW_2D, FALSE, 0 },	// TESR_OrthoMapBuffer
		{ 1, 1, NVR_EXT_BIND_STORAGE_IMAGE, 1, NVR_EXT_VIEW_2D, TRUE,  0 },	// TESR_PuddleMap
	};

	// ShaderRecord::BuildDefines: the mode, decided once (the shaders of a session all compile one way)
	inline bool ModeAtStart() {
		if (!ModeDecided) {
			ModeDecided = true;
			MapMode = TheSettingManager->GetSettingI("Shaders.Puddles.Status", "Enabled") && TheSettingManager->GetSettingI("Shaders.WetnessEffects.Status", "Enabled") &&
				TheSettingManager->GetSettingI("Shaders.Puddles.Main", "MapMode") != 0 && DxvkCompute::Available() && DxvkCompute::HasSpirv("PuddleMap");
			Logger::Log("UNOFFICIAL Puddles: %s", MapMode ? "map mode (WETNESS_EFFECTS 3: the large-scale terms in Compute\\PuddleMap on the NVR DXVK extension)" :
				"in-shader mode (WETNESS_EFFECTS 2)");
		}
		return MapMode;
	}

	inline void RegisterConstants() {
		TheShaderManager->RegisterConstant("TESR_PuddleMapNear", &Near);
		TheShaderManager->RegisterConstant("TESR_PuddleMapFar", &Far);
	}

	// the texture, only in map mode (the shaders bind TESR_PuddleMap by name)
	inline void RegisterTextures() {
		if (!ModeAtStart() || Texture) return;
		TheTextureManager->InitTexture("TESR_PuddleMap", &Texture, &Surface, kSize * 2, kSize, D3DFMT_A16B16G16R16F);
		Logger::Log("UNOFFICIAL Puddles: the puddle map %s (%ux%u rgba16f)", Texture ? "is made" : "was REFUSED: no water and no rain cover this session",
			kSize * 2, kSize);
		if (!Texture) Failed = true;
	}

	inline void Fail(const char* why) {
		Logger::Log("UNOFFICIAL Puddles: the puddle map is off for this session (%s): the surfaces see no standing water and open sky.", why);
		Failed = true; HasData = false;
		DxvkCompute::Drop(Pipeline);
	}

	// 2026-11-12 diagnostic + 2026-12-25 CPU puddle cache helper: IEEE 754 binary16 -> float
	inline float Half(unsigned short h) {
		const unsigned sign = (h >> 15) & 1, exp = (h >> 10) & 0x1F, man = h & 0x3FF;
		float v = exp == 0 ? std::ldexp((float)man, -24) : exp == 31 ? 65504.0f : std::ldexp((float)(man | 0x400), (int)exp - 25);
		return sign ? -v : v;
	}

	// UNOFFICIAL 2026-12-25 Footstep puddle ripples (ring buffer of 8 expanding concentric ripples read by DeferredWetness.hlsl c20..c27)
	inline constexpr int kMaxStepRipples = 8;
	struct StepRipple {
		float  x = 0.0f, y = 0.0f;
		double bornAt = -1e9;
		float  strength = 0.0f;
	};
	inline StepRipple StepRipples[kMaxStepRipples] = {};
	inline int StepRippleCursor = 0;
	inline double RippleClock = -1.0;

	inline void ResetStepRipples() {
		for (int i = 0; i < kMaxStepRipples; i++) { StepRipples[i] = {}; }
		StepRippleCursor = 0;
	}

	inline void PushStepRipple(float wx, float wy, double now, float strength) {
		if (strength <= 0.01f) return;
		RippleClock = now;
		StepRipple& r = StepRipples[StepRippleCursor];
		StepRippleCursor = (StepRippleCursor + 1) % kMaxStepRipples;
		r.x = wx;
		r.y = wy;
		r.bornAt = now;
		r.strength = std::clamp(strength, 0.0f, 2.5f);
	}

	inline void FillStepRipples(float out[kMaxStepRipples][4], double fallbackNow) {
		const double now = (RippleClock >= 0.0) ? RippleClock : fallbackNow;
		for (int i = 0; i < kMaxStepRipples; i++) {
			const StepRipple& r = StepRipples[i];
			const double age = now - r.bornAt;
			if (r.strength > 0.01f && age > 0.0 && age < 1.35) {
				out[i][0] = r.x;
				out[i][1] = r.y;
				out[i][2] = (float)age;
				out[i][3] = r.strength;
			} else {
				out[i][0] = out[i][1] = out[i][2] = out[i][3] = 0.0f;
			}
		}
	}

	// UNOFFICIAL 2026-12-25 Zero-stall double-buffered 64x64 async puddle crop around the player (256x256 world units at 4u/texel)
	// Gives CPU exact standing-water + roof-cover + basin-concavity matching PuddleMap.comp 1:1 with zero GPU pipeline flush.
	inline constexpr UINT kCropDim = 64;
	inline IDirect3DDevice9* CropDevice = nullptr;
	inline IDirect3DTexture9* CropTex[2] = {};
	inline IDirect3DSurface9* CropRT[2] = {};
	inline IDirect3DSurface9* CropSys[2] = {};
	inline bool  CropPending[2] = { false, false };
	inline float CropOriginX[2] = {};
	inline float CropOriginY[2] = {};
	inline float CropBuiltZ[2] = {};
	inline int   CropWriteIdx = 0;
	inline UINT  CropLastFrame = 0;
	inline bool  CpuValid = false;
	inline float CpuOriginX = 0.0f, CpuOriginY = 0.0f, CpuBuiltZ = 0.0f;
	inline float CpuPatch[kCropDim * kCropDim * 4] = {};

	inline void ResetState() {
		HasData = false;
		Near = D3DXVECTOR4(0.0f, 0.0f, 0.0f, 0.0f);
		Far  = D3DXVECTOR4(0.0f, 0.0f, 0.0f, 0.0f);
		Built[0][0] = Built[0][1] = Built[1][0] = Built[1][1] = 0.0f;
		BuiltCameraZ = 0.0f;
		BuiltInvSize = -1.0f;
		BuiltQuality = -1.0f;
		CpuValid = false;
		CropPending[0] = CropPending[1] = false;
		ResetStepRipples();
	}

	inline void ReleaseCrop() {
		for (int i = 0; i < 2; i++) {
			if (CropSys[i]) { CropSys[i]->Release(); CropSys[i] = nullptr; }
			if (CropRT[i])  { CropRT[i]->Release();  CropRT[i] = nullptr; }
			if (CropTex[i]) { CropTex[i]->Release(); CropTex[i] = nullptr; }
			CropPending[i] = false;
		}
		CropDevice = nullptr;
		CpuValid = false;
	}

	inline float CpuFract(float x) { return x - floorf(x); }
	inline float CpuPuddleHash(float px, float py) {
		float x = CpuFract(px * 0.1031f);
		float y = CpuFract(py * 0.1030f);
		float z = CpuFract(7.13f * 0.0973f);
		const float d = x * (y + 33.33f) + y * (x + 33.33f) + z * (z + 33.33f);
		x += d; y += d; z += d;
		return CpuFract((x + y) * z);
	}
	inline float CpuPuddleNoise(float px, float py) {
		const float ix = floorf(px), iy = floorf(py);
		const float fx = px - ix, fy = py - iy;
		const float ux = fx * fx * (3.0f - 2.0f * fx);
		const float uy = fy * fy * (3.0f - 2.0f * fy);
		const float a = CpuPuddleHash(ix, iy);
		const float b = CpuPuddleHash(ix + 1.0f, iy);
		const float c = CpuPuddleHash(ix, iy + 1.0f);
		const float d = CpuPuddleHash(ix + 1.0f, iy + 1.0f);
		return (a + (b - a) * ux) + ((c + (d - c) * ux) - (a + (b - a) * ux)) * uy;
	}

	// Called once per ~4 frames while puddles are active to keep CpuPatch fresh around (centerX, centerY) with zero stall
	inline void UpdateCpuCache(IDirect3DDevice9* device, float centerX, float centerY) {
		if (!MapMode || Failed || !HasData || !Surface || !device) return;
		if (CropDevice && CropDevice != device) ReleaseCrop();
		const UINT frame = TheFrameRateManager ? TheFrameRateManager->FrameNumber : 0u;
		if (CropLastFrame != 0u && (frame - CropLastFrame) < 4u) return;
		CropLastFrame = frame;

		if (!CropRT[0]) {
			bool ok = true;
			for (int i = 0; i < 2; i++) {
				if (FAILED(device->CreateTexture(kCropDim, kCropDim, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &CropTex[i], nullptr)) ||
					FAILED(CropTex[i]->GetSurfaceLevel(0, &CropRT[i])) ||
					FAILED(device->CreateOffscreenPlainSurface(kCropDim, kCropDim, D3DFMT_A16B16G16R16F, D3DPOOL_SYSTEMMEM, &CropSys[i], nullptr))) {
					ok = false;
					break;
				}
			}
			if (!ok) { ReleaseCrop(); return; }
			CropDevice = device;
		}

		// 1. Harvest the PREVIOUS slot (submitted >= 4 frames ago, non-blocking -> zero flush)
		const int readIdx = 1 - CropWriteIdx;
		if (CropPending[readIdx]) {
			D3DLOCKED_RECT lock = {};
			const HRESULT lockHr = CropSys[readIdx]->LockRect(&lock, nullptr, D3DLOCK_READONLY | D3DLOCK_DONOTWAIT);
			if (SUCCEEDED(lockHr)) {
				for (UINT y = 0; y < kCropDim; y++) {
					const unsigned short* src = (const unsigned short*)((const char*)lock.pBits + y * lock.Pitch);
					float* dst = CpuPatch + y * kCropDim * 4;
					for (UINT x = 0; x < kCropDim * 4; x++) dst[x] = Half(src[x]);
				}
				CropSys[readIdx]->UnlockRect();
				CpuOriginX = CropOriginX[readIdx];
				CpuOriginY = CropOriginY[readIdx];
				CpuBuiltZ  = CropBuiltZ[readIdx];
				CpuValid = true;
				CropPending[readIdx] = false;
			} else if (lockHr != D3DERR_WASSTILLDRAWING) {
				CropPending[readIdx] = false;
			}
		}

		// 2. Submit a tiny 64x64 crop around (centerX, centerY) from the near cascade into CropWriteIdx
		const int halfC = (int)(kCropDim / 2);
		int tx0 = (int)floorf((centerX - Built[0][0]) / kTexel[0]) - halfC;
		int ty0 = (int)floorf((centerY - Built[0][1]) / kTexel[0]) - halfC;
		tx0 = std::clamp(tx0, 0, (int)kSize - (int)kCropDim);
		ty0 = std::clamp(ty0, 0, (int)kSize - (int)kCropDim);
		RECT srcRect = { tx0, ty0, tx0 + (LONG)kCropDim, ty0 + (LONG)kCropDim };
		if (SUCCEEDED(device->StretchRect(Surface, &srcRect, CropRT[CropWriteIdx], nullptr, D3DTEXF_POINT)) &&
			SUCCEEDED(device->GetRenderTargetData(CropRT[CropWriteIdx], CropSys[CropWriteIdx]))) {
			CropOriginX[CropWriteIdx] = Built[0][0] + (float)tx0 * kTexel[0];
			CropOriginY[CropWriteIdx] = Built[0][1] + (float)ty0 * kTexel[0];
			CropBuiltZ[CropWriteIdx]  = BuiltCameraZ;
			CropPending[CropWriteIdx] = true;
			CropWriteIdx ^= 1;
		}
	}

	// Evaluates standing puddle water (0..1) at world (wx, wy, wz) matching Wetness.hlsl + PuddleMap.comp.
	inline float SampleStandingWater(float wx, float wy, float wz, float level, float coverage, float edgeSoftness, float invSize, float quality) {
		if (level <= 0.001f || coverage <= 0.001f || quality < 0.5f) return 0.0f;
		float field = 0.0f, wander = 0.5f, basin = 0.0f, open = 1.0f;
		bool usedMap = false;
		if (CpuValid) {
			const float fx = (wx - CpuOriginX) / kTexel[0] - 0.5f;
			const float fy = (wy - CpuOriginY) / kTexel[0] - 0.5f;
			if (fx >= 0.0f && fy >= 0.0f && fx <= (float)(kCropDim - 1) && fy <= (float)(kCropDim - 1)) {
				const int x0 = std::clamp((int)floorf(fx), 0, (int)kCropDim - 2);
				const int y0 = std::clamp((int)floorf(fy), 0, (int)kCropDim - 2);
				const float tx = std::clamp(fx - (float)x0, 0.0f, 1.0f);
				const float ty = std::clamp(fy - (float)y0, 0.0f, 1.0f);
				const float* p00 = CpuPatch + (y0 * kCropDim + x0) * 4;
				const float* p10 = p00 + 4;
				const float* p01 = p00 + kCropDim * 4;
				const float* p11 = p01 + 4;
				auto bilerp = [&](int ch) {
					const float a = p00[ch] + (p10[ch] - p00[ch]) * tx;
					const float b = p01[ch] + (p11[ch] - p01[ch]) * tx;
					return a + (b - a) * ty;
				};
				field = bilerp(0);
				const float topRel = bilerp(1);
				wander = bilerp(2);
				basin = bilerp(3);
				const float occ = std::clamp(((wz + 2.0f) - (topRel + CpuBuiltZ)) / 16.0f + 0.5f, 0.0f, 1.0f);
				open = std::clamp(occ * 2.0f, 0.0f, 1.0f);
				usedMap = true;
			}
		}
		if (!usedMap) {
			const float px = wx * invSize, py = wy * invSize;
			const float wx0 = CpuPuddleNoise(px * 1.45f + 3.7f, py * 1.45f + 9.1f) * 2.0f - 1.0f;
			const float wy0 = CpuPuddleNoise(px * 1.45f + 19.3f, py * 1.45f + 5.4f) * 2.0f - 1.0f;
			const float pwx = px + wx0 * 0.36f, pwy = py + wy0 * 0.36f;
			float n = CpuPuddleNoise(pwx, pwy) * 0.52f
				+ CpuPuddleNoise(pwx * 2.17f + 17.7f, pwy * 2.17f + 8.3f) * 0.30f
				+ CpuPuddleNoise(pwx * 4.93f + 41.3f, pwy * 4.93f + 27.1f) * 0.18f;
			if (quality > 2.5f) n = n * 0.88f + CpuPuddleNoise(pwx * 10.3f + 63.1f, pwy * 10.3f + 11.9f) * 0.12f;
			const float st = std::clamp((n - 0.18f) / 0.64f, 0.0f, 1.0f);
			field = st * st * (3.0f - 2.0f * st);
			wander = CpuPuddleNoise(pwx * 3.7f + 5.1f, pwy * 3.7f + 14.2f) * 0.65f
				+ CpuPuddleNoise(pwx * 8.9f + 29.4f, pwy * 8.9f + 3.8f) * 0.35f;
		}
		const float t = 1.0f - level * coverage;
		const float soft = (std::max)(edgeSoftness, 1e-3f) * (0.5f + wander);
		const float shore = std::clamp(((field + basin) - t) / soft, 0.0f, 1.0f);
		return shore * shore * (3.0f - 2.0f * shore) * open;
	}

	// 2026-11-12 diagnostic: the frame after the first build, the near cascade's texels round the camera are read back once and logged
	// (field, top height relative to the build's camera z, wander), with the camera's own height: what the map holds, in numbers.
	inline UINT ReadbackAfter = 0;
	inline bool ReadbackDone = false;
	inline void Readback() {
		ReadbackDone = true;
		IDirect3DDevice9* device = TheRenderManager->device;
		IDirect3DSurface9* copy = nullptr;
		if (!Surface || FAILED(device->CreateOffscreenPlainSurface(kSize * 2, kSize, D3DFMT_A16B16G16R16F, D3DPOOL_SYSTEMMEM, &copy, nullptr))) return;
		if (SUCCEEDED(device->GetRenderTargetData(Surface, copy))) {
			D3DLOCKED_RECT lock;
			if (SUCCEEDED(copy->LockRect(&lock, nullptr, D3DLOCK_READONLY))) {
				const D3DXVECTOR4& camera = TheRenderManager->CameraPosition;
				const int cx = (int)((camera.x - Built[0][0]) / kTexel[0]), cy = (int)((camera.y - Built[0][1]) / kTexel[0]);
				for (int dy = -64; dy <= 64; dy += 64)
					for (int dx = -64; dx <= 64; dx += 64) {
						const int x = std::clamp(cx + dx, 0, (int)kSize - 1), y = std::clamp(cy + dy, 0, (int)kSize - 1);
						const unsigned short* t = (const unsigned short*)((const char*)lock.pBits + y * lock.Pitch) + x * 4;
						Logger::Log("UNOFFICIAL Puddles: map texel near (%d, %d): field %.3f, top %.1f (world %.1f), wander %.3f | camera z %.1f, built at z %.1f",
							x, y, Half(t[0]), Half(t[1]), Half(t[1]) + BuiltCameraZ, Half(t[2]), camera.z, BuiltCameraZ);
					}
				copy->UnlockRect();
			}
		}
		copy->Release();
	}

	// once a frame, before the world (PuddlesShaders::UpdateConstants): the readers' constants from the BUILT windows
	inline void UpdateConstants() {
		if (!MapMode) return;
		if (HasData && !ReadbackDone && ReadbackAfter && TheFrameRateManager->FrameNumber > ReadbackAfter) Readback();	// once a session (the log)
		Near = D3DXVECTOR4(Built[0][0], Built[0][1], 1.0f / (kTexel[0] * kSize), BuiltCameraZ);
		Far = D3DXVECTOR4(Built[1][0], Built[1][1], 1.0f / (kTexel[1] * kSize), HasData && !Failed ? 1.0f : 0.0f);
	}

	// after the ortho map's draw in a frame it was drawn (ShadowManager::RenderShadowMaps; the transform is this frame's camera's)
	inline void Build(IDirect3DDevice9* device, const D3DXMATRIX& cameraToOrtho, IDirect3DTexture9* ortho, UINT orthoRes, float invSize, float quality) {
		if (!MapMode || Failed || !Texture || !ortho || !orthoRes) return;
		if (!DxvkCompute::Available()) { Fail("no NVR DXVK extension"); return; }
		const D3DXVECTOR4& camera = TheRenderManager->CameraPosition;
		bool rebuild = !HasData || invSize != BuiltInvSize || quality != BuiltQuality;
		float wanted[2][2];
		for (int c = 0; c < 2; c++) {
			const float extent = kTexel[c] * kSize;
			const float cx = Built[c][0] + extent * 0.5f, cy = Built[c][1] + extent * 0.5f;
			const bool move = !HasData || std::fabs(camera.x - cx) > extent * 0.125f || std::fabs(camera.y - cy) > extent * 0.125f;
			wanted[c][0] = move ? std::floor((camera.x - extent * 0.5f) / kTexel[c]) * kTexel[c] : Built[c][0];
			wanted[c][1] = move ? std::floor((camera.y - extent * 0.5f) / kTexel[c]) * kTexel[c] : Built[c][1];
			rebuild |= move;
		}
		// the cover heights change with the world's top surfaces and the camera's height: the near map also on a vertical move, and every
		// 8th ortho draw anyway (things drawn in, doors, a cell streaming in)
		rebuild |= std::fabs(camera.z - BuiltCameraZ) > 64.0f || (Builds % 8) == 7;
		Builds++;
		if (!rebuild) return;
		if (!Pipeline) {
			Pipeline = DxvkCompute::CreatePipeline("PuddleMap", Bindings, _countof(Bindings), sizeof(Push), false);
			if (!Pipeline) { Fail("the PuddleMap pipeline was refused"); return; }
		}
		D3DXMATRIX inverse;
		if (!D3DXMatrixInverse(&inverse, nullptr, &cameraToOrtho)) return;
		Push push = {};
		for (int c = 0; c < 2; c++) {
			push.cascade[c][0] = wanted[c][0]; push.cascade[c][1] = wanted[c][1]; push.cascade[c][2] = kTexel[c];
			// w: the same window as the last build (its texels may keep their cover where the rain map has nothing now; the heights are
			// relative to the build's camera z, so a vertical move counts as moved too)
			push.cascade[c][3] = HasData && wanted[c][0] == Built[c][0] && wanted[c][1] == Built[c][1] && std::fabs(camera.z - BuiltCameraZ) < 4.0f ? 1.0f : 0.0f;
		}
		// the shaders use the matrix row_major as mul(float4(p, 1), M): output j = dot(p, column j)
		for (int r = 0; r < 3; r++)
			for (int k = 0; k < 4; k++) { push.ortho[r][k] = cameraToOrtho.m[k][r]; push.inverse[r][k] = inverse.m[k][r]; }
		push.camera[0] = camera.x; push.camera[1] = camera.y; push.camera[2] = camera.z; push.camera[3] = 0.0f;
		push.params[0] = invSize; push.params[1] = quality; push.params[2] = 1.0f / (float)orthoRes; push.params[3] = 1.0f;
		push.orthoSize[0] = (INT32)orthoRes; push.orthoSize[1] = (INT32)orthoRes;
		NVR_EXT_RESOURCE_BINDING bindings[2] = {};
		bindings[0] = { 0, NVR_EXT_BIND_SAMPLED_IMAGE, ortho,   0, 0, 0, FALSE };
		bindings[1] = { 1, NVR_EXT_BIND_STORAGE_IMAGE, Texture, 0, 0, 0, FALSE };
		NVR_EXT_DISPATCH_DESC dispatch = {};
		dispatch.pPipeline = Pipeline;
		dispatch.BindingCount = 2;
		dispatch.pBindings = bindings;
		dispatch.pPushData = &push;
		dispatch.PushDataSize = sizeof(push);
		dispatch.GroupsX = kSize * 2 / 8;
		dispatch.GroupsY = kSize / 8;
		dispatch.GroupsZ = 1;
		HRESULT result;
		{
			static GpuTimer timer("  Puddle map");
			GpuProfileScope gpu(timer, device);
			DxvkCompute::PreLoad(bindings, 2);
			result = DxvkCompute::Extension()->Dispatch(&dispatch);
		}
		if (FAILED(result)) { Fail("the dispatch failed"); return; }
		for (int c = 0; c < 2; c++) { Built[c][0] = wanted[c][0]; Built[c][1] = wanted[c][1]; }
		BuiltCameraZ = camera.z; BuiltInvSize = invSize; BuiltQuality = quality;
		if (!HasData) {
			Logger::Log("UNOFFICIAL Puddles: the puddle map is built (first time this session). Ortho %u texels; transform rows x (%.5f %.5f %.5f %.3f) y (%.5f %.5f %.5f %.3f) z (%.6f %.6f %.6f %.4f); camera %.1f %.1f %.1f",
				orthoRes, push.ortho[0][0], push.ortho[0][1], push.ortho[0][2], push.ortho[0][3], push.ortho[1][0], push.ortho[1][1], push.ortho[1][2], push.ortho[1][3],
				push.ortho[2][0], push.ortho[2][1], push.ortho[2][2], push.ortho[2][3], camera.x, camera.y, camera.z);
			ReadbackAfter = TheFrameRateManager->FrameNumber + 2;
		}
		HasData = true;
		UpdateConstants();	// the world after this reads the new windows
	}
}
