#pragma once
// UNOFFICIAL 2026-12-21 StormLightning (experimental fork, Under Development):
// RDR2-inspired 3D volumetric storm lightning rendered via Vulkan (Compute\StormLightning.spv) right after VolumetricClouds
// and before Reflections, VolumetricFog, Bloom, and PrecipitationsWorld so puddles/lakes reflect bolts & glowing clouds,
// bloom naturally halos the HDR plasma core, and fog blends atmospheric perspective automatically.
//
// Features:
//  - Real-time VolumetricClouds intelligence: downsamples TESR_CloudHistory into a 32x18 non-stalling readback grid so
//    bolts and cloud plumes ONLY originate inside actual dense volumetric clouds (never out of clear starry sky).
//  - Up to 4 simultaneous world-space events (ground strikes, standalone intra-cloud plumes, plume+strike combos, triple volleys)
//  - True 3D fractal branched Lichtenberg polylines + GPU micro-crackle organic displacement along every segment
//  - Authentic RDR2 timing: cloud pre-ignition -> rapid downward stepped leader -> return stroke -> 1-3 flickering restrikes
//    where secondary branches fade out while the main ionized channel persists and re-flashes
//  - True 3D depth occlusion via TESR_DepthBuffer so bolts naturally strike behind distant mountains, hills, and buildings
//  - Near / Mid / Far depth tiers mapped to real cloud elevations & distances with atmospheric perspective haze
//  - Volumetric cloud-deck plume scattering strictly masked to real VolumetricClouds opacity (zero clear-sky halo)
//  - Localized RDR2-style terrain illumination pool directly beneath each strike/plume + physically attenuated directional flash
//  - Weather-transition ramp starting right as a rainy weather begins transitioning in (RainTransitionStart)
//  - Clean suppression of weather mod's flat full-sky flash (saves/restores TESWeather::padEC lightningColor) while
//    keeping DNW's native thunder sounds active and syncing strikes to native weather flash events.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "DxvkCompute.h"
#include "FrameClock.h"
#include "GpuProfiler.h"
#include "MixCheck.h"
#include "RainState.h"
#include "RenderRect.h"
#include "CapturedNormals.h"
#include "DeferredWetness.h"
#include "../effects/VolumetricClouds/VolumetricClouds.h"

namespace StormLightning {

	static constexpr int kMaxEvents = 4;
	static constexpr int kMaxSegments = 160;
	static constexpr float kMetresPerUnit = 0.0142857f; // 1 m = 70 FNV units (matches VolumetricClouds.glsl)
	static constexpr UINT kCloudGridW = 32;
	static constexpr UINT kCloudGridH = 18;

	enum EventKind : int {
		kKindNone = 0,
		kKindGroundStrike = 1,
		kKindCloudPlume = 2,
	};

	enum DepthTier : int {
		kTierNear = 0,
		kTierMid = 1,
		kTierFar = 2,
	};

	struct CloudAnchor {
		float dirX, dirY, dirZ; // unit world direction toward a real dense volumetric cloud cell
		float opacity;          // 0..1 volumetric cloud opacity (1 - transmittance)
		float elevZ;            // dirZ (elevation sine)
	};

	struct CpuSegment {
		float ax, ay, az; // camera-independent world position A
		float bx, by, bz; // camera-independent world position B
		float thickness;  // relative thickness (1.0 trunk, 0.35..0.58 branch)
		float tOrder;     // 0..1 propagation order along stepped leader
		bool isBranch;
		bool isCrawler = false; // horizontal/upward in-cloud spider filament (attenuated by foreground cloud bellies)
	};

	struct LightningEvent {
		bool active = false;
		EventKind kind = kKindNone;
		DepthTier tier = kTierMid;
		float age = 0.0f;           // seconds (negative = staggered launch delay for multi-strikes)
		float duration = 0.85f;
		float leaderTime = 0.14f;   // seconds for stepped leader to reach ground
		float originW[3] = {};      // cloud-base discharge origin (world units)
		float targetW[3] = {};      // ground strike point / plume ground projection (world units)
		float distHoriz = 100000.0f;// horizontal distance from camera at spawn (world units)
		float glowRadius = 25000.0f;// cloud scatter radius (world units)
		float poolRadius = 35000.0f;// ground light pool radius (world units)
		float baseThickness = 1.0f;
		float seed = 0.0f;
		int restrikeCount = 0;
		float restrikeT[3] = {};    // timestamps of restrikes after initial return stroke
		float restrikeAmp[3] = {};
		std::vector<CpuSegment> segments;
	};

	// Matches StormLightning.frag std140 UBO layout exactly.
	struct GpuEvent {
		float originRel[4]; // xyz = camera-relative cloud origin (world units), w = cloudGlowIntensity
		float targetRel[4]; // xyz = camera-relative ground target (world units), w = groundPoolIntensity
		float params[4];    // x = trunkIntensity, y = branchIntensity, z = leaderProgress (0..1), w = worldFlashIntensity
		float radii[4];     // x = cloudGlowRadius, y = groundPoolRadius, z = boltThicknessScale, w = hazeFactor (0..1)
		float meta[4];      // x = segStart, y = segCount, z = kind (1 strike, 2 plume), w = seed
	};

	struct GpuSegment {
		float aRel[4]; // xyz = camera-relative A, w = thickness
		float bRel[4]; // xyz = camera-relative B, w = tOrder (+10.0f if secondary branch)
	};

	struct GpuUniforms {
		float projectionTransform[16];
		float viewTransform[16];
		float cameraData[4];         // x nearZ, y farZ, z 0, w 0
		float cameraPosition[4];     // xyz world cam pos, w time
		float reciprocalResolution[4];
		float renderScale[4];        // xy scale, zw 1/scale
		float cloudHistoryScale[4];  // xy scale, zw jitter offset (from VolumetricClouds)
		float cloudShape[4];         // x base (m), y thickness (m), z coverage, w density
		float cloudNoise[4];         // x shapeTile (m), y detailTile (m), z erosion, w weatherTile (m)
		float cloudWind[4];          // xy wind offset (m), z detail drift (m), w type bias
		float colorParams[4];        // rgb plasma tint, w boltBrightness
		float lightParams[4];        // x cloudGlowStr, y groundPoolStr, z worldFlashStr, w boltThickness
		float countParams[4];        // x eventCount, y totalSegments, z cloudsValid, w albedoValid
		float adaptParams[4];        // xyz unit world dir toward last bright strike, w postEyeDip (0..0.62)
		GpuEvent events[kMaxEvents];
		GpuSegment segments[kMaxSegments];
	};

	struct PushConstants {
		uint32_t linearSampler;
		uint32_t pointSampler;
		uint32_t wrapSampler;
		uint32_t flags; // bit 0: hasClouds, bit 1: hasAlbedo, bit 2: hasCloudVolumes
	};

	// Runtime state
	inline LightningEvent Events[kMaxEvents];
	inline uint32_t RngState = 0x9E3779B9u;
	inline float NextSpawnTimer = 2.5f;
	inline float SimClock = 0.0f;
	inline double LastFrameTime = -1.0;
	inline int PendingTestKind = -1; // -1 none, 0 mid strike, 1 plume, 2 combo, 3 triple, 4 near strike
	inline int LastScriptTrigger = 0;
	inline bool TestTriggerInitialized = false;
	inline float EyeAdaptLevel = 0.0f; // smooth physical eye-adaptation state (0..1) charged by bright strikes, decays gently after flash
	inline float LastFlashDirW[3] = { 0.0f, 1.0f, 0.25f };
	inline bool FrameActiveForPost = false; // set by Pass 1 (Step 17) when Pass 2 (Step 38.5) has world-flash or post-exposure work

	// Real-time VolumetricClouds occupancy probe (32x18 non-stalling readback)
	inline IDirect3DSurface9* CloudGridRt = nullptr;
	inline IDirect3DSurface9* CloudGridSys = nullptr;
	inline D3DFORMAT CloudGridFmt = D3DFMT_UNKNOWN;
	inline bool CloudGridPending = false;
	inline int CloudGridTick = 0;
	inline int CloudGridKickTick = -100;
	inline D3DXMATRIX CloudGridView = {};
	inline D3DXMATRIX CloudGridProj = {};
	inline bool CloudGridHasData = false;
	inline bool CloudGridAvailable = false; // true when VolumetricClouds is active & sampled
	inline bool CloudGridLogged = false;
	inline std::vector<CloudAnchor> LiveCloudAnchors;

	// Native TESWeather thunder sync state (NEVER zeroes TESWeather::padEC lightningColor, which caused the engine
	// to lerp ambient/moonlight/sky to RGB(0,0,0) black on every native thunderstorm flash!)
	inline float PrevSkyFlashSlots[8] = {};
	inline bool HavePrevSkySlots = false;
	inline float SyncCooldown = 0.0f;
	inline int SkyFlashLogCount = 0;

	// Vulkan pipeline resources
	inline ID3D9NvrExtPipeline* Pipeline = nullptr;
	inline ID3D9NvrExtBuffer* Ubo = nullptr;
	inline IDirect3DVolumeTexture9* DummyVolTex = nullptr;
	inline bool PipeTried = false;
	inline bool PipeFailed = false;

	inline uint32_t XorShift() {
		uint32_t x = RngState;
		x ^= x << 13;
		x ^= x >> 17;
		x ^= x << 5;
		RngState = x ? x : 0x6D2B79F5u;
		return RngState;
	}
	inline float Rand01() { return (float)(XorShift() & 0x00FFFFFFu) * (1.0f / 16777216.0f); }
	inline float RandRange(float lo, float hi) { return lo + (hi - lo) * Rand01(); }

	struct Settings {
		bool Enabled = false;
		bool ReplaceWeatherFlash = true;
		bool SyncToWeatherThunder = true;
		float RainTransitionStart = 0.05f;
		float Frequency = 1.0f;
		float PlumeChance = 0.40f;
		float MultiStrikeChance = 0.30f;
		float Branching = 1.0f;
		float RestrikeChance = 0.75f;
		float NearWeight = 0.45f;
		float MidWeight = 1.0f;
		float FarWeight = 1.0f;
		float BoltBrightness = 1.5f;
		float BoltThickness = 1.0f;
		float CloudGlowStrength = 1.4f;
		float CloudGlowRadius = 1.0f;
		float GroundPoolStrength = 1.35f;
		float WorldFlashStrength = 0.85f;
		float ColorR = 0.78f;
		float ColorG = 0.88f;
		float ColorB = 1.00f;
		bool ForceActive = false;
	};

	inline float ReadOptF(const char* sec, const char* key, float def, float lo, float hi) {
		if (!TheSettingManager) return def;
		SettingManager::Configuration::ConfigNode node;
		if (!TheSettingManager->Config.FillNode(&node, sec, key)) return def;
		return std::clamp(node.FloatValue, lo, hi);
	}
	inline bool ReadOptB(const char* sec, const char* key, bool def) {
		if (!TheSettingManager) return def;
		SettingManager::Configuration::ConfigNode node;
		if (!TheSettingManager->Config.FillNode(&node, sec, key)) return def;
		return node.BoolValue;
	}

	inline Settings ReadSettings() {
		Settings s;
		s.Enabled = ReadOptB("Shaders.Lightning.Status", "Enabled", false);
		const char* m = "Shaders.Lightning.Main";
		s.ReplaceWeatherFlash = ReadOptB(m, "ReplaceWeatherFlash", true);
		s.SyncToWeatherThunder = ReadOptB(m, "SyncToWeatherThunder", true);
		s.RainTransitionStart = ReadOptF(m, "RainTransitionStart", 0.05f, 0.0f, 0.5f);
		s.Frequency = ReadOptF(m, "Frequency", 1.0f, 0.0f, 3.0f);
		s.PlumeChance = ReadOptF(m, "PlumeChance", 0.40f, 0.0f, 1.0f);
		s.MultiStrikeChance = ReadOptF(m, "MultiStrikeChance", 0.30f, 0.0f, 1.0f);
		s.Branching = ReadOptF(m, "Branching", 1.0f, 0.0f, 2.0f);
		s.RestrikeChance = ReadOptF(m, "RestrikeChance", 0.75f, 0.0f, 1.0f);
		s.NearWeight = ReadOptF(m, "NearWeight", 0.45f, 0.0f, 2.0f);
		s.MidWeight = ReadOptF(m, "MidWeight", 1.0f, 0.0f, 2.0f);
		s.FarWeight = ReadOptF(m, "FarWeight", 1.0f, 0.0f, 2.0f);
		s.BoltBrightness = ReadOptF(m, "BoltBrightness", 1.5f, 0.0f, 4.0f);
		s.BoltThickness = ReadOptF(m, "BoltThickness", 1.0f, 0.3f, 3.0f);
		s.CloudGlowStrength = ReadOptF(m, "CloudGlowStrength", 1.4f, 0.0f, 4.0f);
		s.CloudGlowRadius = ReadOptF(m, "CloudGlowRadius", 1.0f, 0.3f, 3.0f);
		s.GroundPoolStrength = ReadOptF(m, "GroundPoolStrength", 1.35f, 0.0f, 4.0f);
		s.WorldFlashStrength = ReadOptF(m, "WorldFlashStrength", 0.85f, 0.0f, 3.0f);
		s.ColorR = ReadOptF(m, "ColorR", 0.78f, 0.0f, 1.0f);
		s.ColorG = ReadOptF(m, "ColorG", 0.88f, 0.0f, 1.0f);
		s.ColorB = ReadOptF(m, "ColorB", 1.00f, 0.0f, 1.0f);
		s.ForceActive = ReadOptB(m, "ForceActive", false);
		return s;
	}

	inline void RequestTestStrike(int kind) { PendingTestKind = kind; }

	// NOTE: We intentionally NEVER modify TESWeather::padEC (lightningColor) — zeroing it made FNV's Sky::Update
	// lerp the entire world's sky, fog, ambient, and moonlight to pure black RGB(0,0,0) whenever a thunder flash fired!
	// Instead, ReplaceWeatherFlash clears Sky::fFlash (pad0F8[2]) right after detecting the native trigger so DNW's
	// thunder audio and sync stay intact without blackening the world or leaving a flat washout.

	inline float HalfToFloat(uint16_t h) {
		const uint32_t sign = (uint32_t)(h & 0x8000u) << 16;
		const uint32_t exp  = (h >> 10) & 0x1Fu;
		const uint32_t mant = h & 0x03FFu;
		uint32_t bits = 0;
		if (exp == 0) {
			if (mant == 0) bits = sign;
			else {
				float f = (float)mant * (1.0f / 16777216.0f); // 2^-24
				return (h & 0x8000u) ? -f : f;
			}
		}
		else if (exp == 31) {
			return 1.0f;
		}
		else {
			bits = sign | ((exp + 112u) << 23) | (mant << 13);
		}
		float out = 0.0f;
		std::memcpy(&out, &bits, sizeof(out));
		return out;
	}

	inline float ReadCloudGridTransmittance(const D3DLOCKED_RECT& lr, UINT x, UINT y, D3DFORMAT fmt) {
		const uint8_t* row = static_cast<const uint8_t*>(lr.pBits) + y * lr.Pitch;
		if (fmt == D3DFMT_A16B16G16R16F) {
			const uint16_t* px = reinterpret_cast<const uint16_t*>(row) + x * 4;
			return std::clamp(HalfToFloat(px[3]), 0.0f, 1.0f);
		}
		if (fmt == D3DFMT_A32B32G32R32F) {
			const float* px = reinterpret_cast<const float*>(row) + x * 4;
			return std::clamp(px[3], 0.0f, 1.0f);
		}
		// D3DFMT_A8R8G8B8 / A8B8G8R8
		return (float)row[x * 4 + 3] * (1.0f / 255.0f);
	}

	// Non-stalling 32x18 readback of VolumetricClouds' TESR_CloudHistory alpha (transmittance) so we know
	// the exact world directions where dense volumetric clouds actually sit in the sky!
	inline void UpdateCloudOccupancyMap(IDirect3DDevice9* Device) {
		VolumetricCloudsEffect* vc = TheShaderManager ? TheShaderManager->Effects.VolumetricClouds : nullptr;
		IDirect3DTexture9* histTex = (vc && vc->Enabled && vc->ShouldRender() && vc->Textures.HistoryRead)
			? vc->Textures.HistoryRead : nullptr;
		if (!Device || !histTex || !TheRenderManager) {
			CloudGridAvailable = false;
			return;
		}
		CloudGridAvailable = true;

		IDirect3DSurface9* srcSurf = nullptr;
		D3DSURFACE_DESC srcDesc = {};
		if (FAILED(histTex->GetSurfaceLevel(0, &srcSurf)) || !srcSurf) return;
		if (FAILED(srcSurf->GetDesc(&srcDesc))) { srcSurf->Release(); return; }

		// Match TESR_CloudHistory's native format (A16B16G16R16F) so StretchRect never fails cross-format conversion.
		const D3DFORMAT wantFmt = (srcDesc.Format == D3DFMT_A16B16G16R16F || srcDesc.Format == D3DFMT_A32B32G32R32F ||
			srcDesc.Format == D3DFMT_A8R8G8B8 || srcDesc.Format == D3DFMT_A8B8G8R8) ? srcDesc.Format : D3DFMT_A8R8G8B8;

		if (CloudGridRt && CloudGridFmt != wantFmt) {
			CloudGridRt->Release(); CloudGridRt = nullptr;
			if (CloudGridSys) { CloudGridSys->Release(); CloudGridSys = nullptr; }
			CloudGridPending = false;
			CloudGridFmt = D3DFMT_UNKNOWN;
		}
		if (!CloudGridRt) {
			if (FAILED(Device->CreateRenderTarget(kCloudGridW, kCloudGridH, wantFmt, D3DMULTISAMPLE_NONE, 0, FALSE, &CloudGridRt, nullptr))) {
				srcSurf->Release();
				return;
			}
			CloudGridFmt = wantFmt;
		}
		if (!CloudGridSys) {
			if (FAILED(Device->CreateOffscreenPlainSurface(kCloudGridW, kCloudGridH, wantFmt, D3DPOOL_SYSTEMMEM, &CloudGridSys, nullptr))) {
				srcSurf->Release();
				return;
			}
		}

		CloudGridTick++;
		// UNOFFICIAL 2026-12-23 (Refrain 2): true zero-stall async readback!
		// Step 2: harvest GetRenderTargetData that was queued >= 4 frames ago using D3DLOCK_DONOTWAIT.
		// Previously GetRenderTargetData + blocking LockRect ran back-to-back on the same frame (tick % 8 == 4),
		// forcing a synchronous full-GPU pipeline drain (~35-48 ms stutter every 8th frame!).
		if (CloudGridPending && (CloudGridTick - CloudGridKickTick) >= 4) {
			D3DLOCKED_RECT lr = {};
			const HRESULT lockHr = CloudGridSys->LockRect(&lr, nullptr, D3DLOCK_READONLY | D3DLOCK_DONOTWAIT);
			if (SUCCEEDED(lockHr)) {
				CloudGridPending = false;
				LiveCloudAnchors.clear();
				LiveCloudAnchors.reserve(128);
				const float invP00 = (fabsf(CloudGridProj._11) > 1e-4f) ? (1.0f / CloudGridProj._11) : 1.0f;
				const float invP11 = (fabsf(CloudGridProj._22) > 1e-4f) ? (1.0f / CloudGridProj._22) : 1.0f;
				const float fwdX = CloudGridView._13, fwdY = CloudGridView._23, fwdZ = CloudGridView._33;
				const float rgtX = CloudGridView._11, rgtY = CloudGridView._21, rgtZ = CloudGridView._31;
				const float upX  = CloudGridView._12, upY  = CloudGridView._22, upZ  = CloudGridView._32;

				// Scan upper sky region for genuine dense cloud bellies (skip screen edges so bolt heads stay well inside clouds)
				for (UINT y = 1; y < kCloudGridH - 2; ++y) {
					const float v = ((float)y + 0.5f) / (float)kCloudGridH;
					for (UINT x = 1; x < kCloudGridW - 1; ++x) {
						const float opacity = 1.0f - ReadCloudGridTransmittance(lr, x, y, CloudGridFmt);
						if (opacity < 0.25f) continue;

						// Require local 5-tap cloud continuity so bolts emerge from real cloud bellies, not isolated 1px wisps
						const float avgOp = (opacity
							+ (1.0f - ReadCloudGridTransmittance(lr, x - 1, y, CloudGridFmt))
							+ (1.0f - ReadCloudGridTransmittance(lr, x + 1, y, CloudGridFmt))
							+ (1.0f - ReadCloudGridTransmittance(lr, x, y - 1, CloudGridFmt))
							+ (1.0f - ReadCloudGridTransmittance(lr, x, y + 1, CloudGridFmt))) * 0.2f;
						if (avgOp < 0.20f) continue;

						const float u = ((float)x + 0.5f) / (float)kCloudGridW;
						const float sx = invP00 * (2.0f * u - 1.0f);
						const float sy = -invP11 * (2.0f * v - 1.0f);
						float dx = fwdX + sx * rgtX + sy * upX;
						float dy = fwdY + sx * rgtY + sy * upY;
						float dz = fwdZ + sx * rgtZ + sy * upZ;
						const float dLen = sqrtf(dx * dx + dy * dy + dz * dz);
						if (dLen < 1e-4f) continue;
						dx /= dLen; dy /= dLen; dz /= dLen;
						// Must be above horizon (elev >= ~4.5 deg) so it sits cleanly in the sky cloud deck
						if (dz < 0.08f) continue;

						LiveCloudAnchors.push_back({ dx, dy, dz, avgOp, dz });
					}
				}
				CloudGridSys->UnlockRect();
				CloudGridHasData = true;
				if (!CloudGridLogged) {
					CloudGridLogged = true;
					Logger::Log("UNOFFICIAL StormLightning: VolumetricClouds occupancy grid active (%ux%u fmt=%u, %zu dense cloud cells, async zero-stall)",
						kCloudGridW, kCloudGridH, (unsigned)CloudGridFmt, LiveCloudAnchors.size());
				}
			}
			else if (lockHr != D3DERR_WASSTILLDRAWING) {
				CloudGridPending = false;
			}
		}

		// Step 1: kick off GPU downsample + async GetRenderTargetData every 12 frames (~5-8 Hz), harvested >= 4 frames later
		if (!CloudGridPending && (CloudGridTick - CloudGridKickTick) >= 12) {
			if (SUCCEEDED(Device->StretchRect(srcSurf, nullptr, CloudGridRt, nullptr, D3DTEXF_LINEAR)) &&
				SUCCEEDED(Device->GetRenderTargetData(CloudGridRt, CloudGridSys))) {
				CloudGridView = TheRenderManager->viewMatrix;
				CloudGridProj = TheRenderManager->projMatrix;
				CloudGridKickTick = CloudGridTick;
				CloudGridPending = true;
			}
		}
		srcSurf->Release();
	}

	inline float ComputeStormActivity(const Settings& s, Sky* sky, bool& approachingOnly) {
		approachingOnly = false;
		if (s.ForceActive) return 1.0f;
		if (RainState::ForcedSnow()) return 0.0f;
		if (RainState::ForcedRain()) return 1.0f;
		if (!sky) return 0.0f;

		const float pct = std::clamp(sky->weatherPercent, 0.0f, 1.0f);
		const bool curRainy = sky->firstWeather && (sky->firstWeather->weatherType & TESWeather::kType_Rainy) != 0;
		const bool prevRainy = sky->secondWeather && sky->secondWeather != sky->firstWeather &&
			(sky->secondWeather->weatherType & TESWeather::kType_Rainy) != 0;

		float activity = 0.0f;
		if (curRainy) {
			if (pct >= s.RainTransitionStart) {
				const float rampEnd = (std::max)(s.RainTransitionStart + 0.35f, 0.40f);
				const float t = std::clamp((pct - s.RainTransitionStart) / (std::max)(rampEnd - s.RainTransitionStart, 0.05f), 0.0f, 1.0f);
				activity = t * t * (3.0f - 2.0f * t);
				if (t < 0.40f) approachingOnly = true;
			}
		}
		else if (prevRainy) {
			const float t = 1.0f - std::clamp((pct - 0.10f) / 0.65f, 0.0f, 1.0f);
			activity = t * t * (3.0f - 2.0f * t);
			if (activity < 0.45f) approachingOnly = true;
		}
		return activity;
	}

	inline bool DetectNativeWeatherFlash(Sky* sky, float dt, float stormActivity, bool suppressNativeFlash) {
		if (SyncCooldown > 0.0f) SyncCooldown = (std::max)(0.0f, SyncCooldown - dt);
		if (!sky || stormActivity <= 0.01f) { HavePrevSkySlots = false; return false; }

		float cur[8] = {};
		for (int i = 0; i < 8; ++i) {
			float f = 0.0f;
			std::memcpy(&f, &sky->pad0F8[i], sizeof(float));
			cur[i] = std::isfinite(f) ? f : 0.0f;
		}
		bool triggered = false;
		if (HavePrevSkySlots && SyncCooldown <= 0.0f) {
			for (int i = 1; i <= 6; ++i) {
				if (PrevSkyFlashSlots[i] <= 0.02f && cur[i] >= 0.15f && cur[i] <= 1.05f) {
					triggered = true;
					SyncCooldown = 1.6f;
					if (SkyFlashLogCount < 6) {
						SkyFlashLogCount++;
						Logger::Log("UNOFFICIAL StormLightning: synced native Sky flash slot[%d] %.3f -> %.3f (weatherPct=%.2f)",
							i, PrevSkyFlashSlots[i], cur[i], sky->weatherPercent);
					}
					break;
				}
			}
		}
		// Cleanly end the native flat sky-flash decay after triggering without touching TESWeather::padEC (no black flash!)
		if (suppressNativeFlash && cur[2] > 0.001f && cur[2] <= 1.05f) {
			sky->pad0F8[2] = 0u;
			cur[2] = 0.0f;
		}
		for (int i = 0; i < 8; ++i) PrevSkyFlashSlots[i] = cur[i];
		HavePrevSkySlots = true;
		return triggered;
	}

	inline int PickFreeSlot() {
		int oldestIdx = 0;
		float bestAge = -1e9f;
		for (int i = 0; i < kMaxEvents; ++i) {
			if (!Events[i].active) return i;
			if (Events[i].age > bestAge) { bestAge = Events[i].age; oldestIdx = i; }
		}
		return oldestIdx;
	}

	inline DepthTier PickDepthTier(const Settings& s, bool approachingOnly) {
		float wNear = approachingOnly ? 0.0f : s.NearWeight;
		float wMid = approachingOnly ? s.MidWeight * 0.35f : s.MidWeight;
		float wFar = (std::max)(s.FarWeight, approachingOnly ? 1.0f : 0.0f);
		float total = wNear + wMid + wFar;
		if (total <= 1e-4f) return kTierMid;
		float r = Rand01() * total;
		if (r < wNear) return kTierNear;
		if (r < wNear + wMid) return kTierMid;
		return kTierFar;
	}

	// Pick a genuine dense volumetric cloud anchor matching the requested tier & optional preferred azimuth / separation.
	// Returns false if VolumetricClouds is active and there are NO real clouds in view (so we NEVER spawn bolts from clear starry sky!).
	inline bool PickCloudAnchor(DepthTier tier, float preferAzOffset, bool usePreferAz,
		const std::vector<float>& avoidAzimuths, CloudAnchor& outAnchor) {
		if (!CloudGridAvailable || !CloudGridHasData) return false;
		if (LiveCloudAnchors.empty()) return false;

		const D3DXMATRIX& view = TheRenderManager->viewMatrix;
		float fwdX = view._13, fwdY = view._23, fwdZ = view._33;
		float fwdH = sqrtf(fwdX * fwdX + fwdY * fwdY);
		float baseAz = (fwdH > 1e-3f) ? atan2f(fwdY, fwdX) : 0.0f;

		// Elevation range corresponding to Near / Mid / Far at cloud base altitude
		float minElev = 0.08f, maxElev = 0.85f;
		if (tier == kTierFar)       { minElev = 0.08f; maxElev = 0.25f; }
		else if (tier == kTierMid)  { minElev = 0.16f; maxElev = 0.45f; }
		else                        { minElev = 0.30f; maxElev = 0.78f; }

		auto scoreCandidate = [&](const CloudAnchor& a, bool strictElev) -> float {
			// Must be generally in front of current camera
			const float dotFwd = a.dirX * fwdX + a.dirY * fwdY + a.dirZ * fwdZ;
			if (dotFwd < 0.30f) return 0.0f;
			if (strictElev && (a.elevZ < minElev || a.elevZ > maxElev)) return 0.0f;

			// Strongly favor dense cloud bellies (opacity^2)
			float w = a.opacity * a.opacity;
			// Prefer higher-cloud bellies slightly over grazing horizon slivers for Mid/Near
			if (tier != kTierFar) w *= (0.4f + 0.6f * std::clamp((a.elevZ - 0.08f) / 0.25f, 0.0f, 1.0f));

			const float az = atan2f(a.dirY, a.dirX);
			auto angDiff = [](float a1, float a2) {
				float d = a1 - a2;
				while (d > 3.14159265f) d -= 6.2831853f;
				while (d < -3.14159265f) d += 6.2831853f;
				return fabsf(d);
			};
			if (usePreferAz) {
				const float dPref = angDiff(az, baseAz + preferAzOffset);
				w *= expf(-dPref * dPref * 4.5f);
			}
			for (float av : avoidAzimuths) {
				const float dAv = angDiff(az, av);
				if (dAv < 0.18f) w *= 0.04f; // keep multi-strikes / plume+strike cleanly separated across clouds
				else if (dAv < 0.32f) w *= 0.35f;
			}
			return w;
		};

		// Pass 1: strict tier elevation; Pass 2: any dense cloud in view if none at that elevation
		for (int pass = 0; pass < 2; ++pass) {
			const bool strictElev = (pass == 0);
			float totalW = 0.0f;
			for (const CloudAnchor& a : LiveCloudAnchors) totalW += scoreCandidate(a, strictElev);
			if (totalW > 1e-4f) {
				float pick = Rand01() * totalW;
				for (const CloudAnchor& a : LiveCloudAnchors) {
					pick -= scoreCandidate(a, strictElev);
					if (pick <= 0.0f) { outAnchor = a; return true; }
				}
				outAnchor = LiveCloudAnchors.back();
				return true;
			}
		}
		return false;
	}

	inline void BuildFractalChain(const float a[3], const float b[3], int depth, float jitterScale,
		float thickness, float tStart, float tEnd, bool isBranch, std::vector<CpuSegment>& out, int maxAdd, bool isCrawler = false) {
		struct Pt { float x, y, z, t; };
		std::vector<Pt> pts;
		pts.push_back({ a[0], a[1], a[2], tStart });
		pts.push_back({ b[0], b[1], b[2], tEnd });

		const float dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
		const float len = sqrtf(dx * dx + dy * dy + dz * dz);
		if (len < 1.0f) return;

		const float tx = dx / len, ty = dy / len, tz = dz / len;
		float ux = (fabsf(tz) < 0.9f) ? -ty : 0.0f;
		float uy = (fabsf(tz) < 0.9f) ? tx : -tz;
		float uz = (fabsf(tz) < 0.9f) ? 0.0f : ty;
		const float uLen = (std::max)(sqrtf(ux * ux + uy * uy + uz * uz), 1e-4f);
		ux /= uLen; uy /= uLen; uz /= uLen;
		const float vx = ty * uz - tz * uy;
		const float vy = tz * ux - tx * uz;
		const float vz = tx * uy - ty * ux;

		float disp = len * jitterScale;
		for (int d = 0; d < depth; ++d) {
			if ((int)(pts.size() - 1) * 2 > maxAdd) break;
			std::vector<Pt> next;
			next.reserve(pts.size() * 2 - 1);
			for (size_t i = 0; i + 1 < pts.size(); ++i) {
				const Pt& p0 = pts[i];
				const Pt& p1 = pts[i + 1];
				next.push_back(p0);
				const float o1 = RandRange(-disp, disp);
				const float o2 = RandRange(-disp, disp);
				Pt mid;
				mid.x = 0.5f * (p0.x + p1.x) + ux * o1 + vx * o2;
				mid.y = 0.5f * (p0.y + p1.y) + uy * o1 + vy * o2;
				mid.z = 0.5f * (p0.z + p1.z) + uz * o1 + vz * o2;
				mid.t = 0.5f * (p0.t + p1.t);
				next.push_back(mid);
			}
			next.push_back(pts.back());
			pts.swap(next);
			disp *= 0.54f;
		}

		for (size_t i = 0; i + 1 < pts.size() && (int)out.size() < kMaxSegments; ++i) {
			CpuSegment seg;
			seg.ax = pts[i].x; seg.ay = pts[i].y; seg.az = pts[i].z;
			seg.bx = pts[i + 1].x; seg.by = pts[i + 1].y; seg.bz = pts[i + 1].z;
			const float frac = (float)i / (float)(std::max)((size_t)1, pts.size() - 1);
			seg.thickness = isBranch ? thickness * (1.0f - 0.68f * frac) : thickness * (1.08f - 0.25f * frac);
			seg.tOrder = pts[i + 1].t;
			seg.isBranch = isBranch;
			seg.isCrawler = isCrawler;
			out.push_back(seg);
		}
	}

	inline bool SpawnSingleEvent(const Settings& s, EventKind kind, DepthTier tier,
		float preferAzOffset, bool usePreferAz, float delaySec, std::vector<float>& usedAzimuths) {
		if (!TheRenderManager) return false;
		const D3DXVECTOR4 camPos = TheRenderManager->CameraPosition;

		// Cloud-base height from VolumetricClouds (metres -> FNV units)
		float cloudBaseUnits = 75000.0f;
		if (TheShaderManager && TheShaderManager->Effects.VolumetricClouds) {
			const float baseM = TheShaderManager->Effects.VolumetricClouds->Settings.Base;
			if (baseM > 100.0f) cloudBaseUnits = baseM / kMetresPerUnit;
		}
		const float baseAbove = (std::max)(cloudBaseUnits - camPos.z, 18000.0f);

		float dirX = 0.0f, dirY = 1.0f, dirZ = 0.28f;
		float dist = 100000.0f;
		float originH = baseAbove;

		CloudAnchor anchor = {};
		if (CloudGridAvailable) {
			// Strict cloud intelligence: ONLY spawn inside a real visible volumetric cloud!
			if (!PickCloudAnchor(tier, preferAzOffset, usePreferAz, usedAzimuths, anchor)) {
				return false;
			}
			// Slight sub-cell jitter within the cloud belly so repeated strikes don't hit identical coordinates
			dirX = anchor.dirX + RandRange(-0.025f, 0.025f);
			dirY = anchor.dirY + RandRange(-0.025f, 0.025f);
			dirZ = (std::max)(anchor.dirZ + RandRange(-0.015f, 0.015f), 0.08f);
			const float dLen = sqrtf(dirX * dirX + dirY * dirY + dirZ * dirZ);
			dirX /= dLen; dirY /= dLen; dirZ /= dLen;

			// Ray intersection with the real VolumetricClouds base layer (plus slight depth tucked INSIDE the cloud belly!)
			const float tuck = baseAbove * RandRange(0.06f, 0.16f);
			const float tCloud = (baseAbove + tuck) / dirZ;
			const float horizNorm = (std::max)(sqrtf(dirX * dirX + dirY * dirY), 0.05f);
			dist = std::clamp(tCloud * horizNorm, 14000.0f, 440000.0f);
			originH = dist * (dirZ / horizNorm);
			// Reclassify effective tier from true 3D distance to that real cloud!
			if (dist < 44000.0f) tier = kTierNear;
			else if (dist < 160000.0f) tier = kTierMid;
			else tier = kTierFar;
		}
		else {
			// Fallback when VolumetricClouds is disabled: use classic azimuth + tier distance
			const D3DXMATRIX& view = TheRenderManager->viewMatrix;
			float fwdX = view._13, fwdY = view._23;
			float fwdLen = sqrtf(fwdX * fwdX + fwdY * fwdY);
			if (fwdLen < 1e-3f) { fwdX = 0.0f; fwdY = 1.0f; }
			else { fwdX /= fwdLen; fwdY /= fwdLen; }
			const float az = atan2f(fwdY, fwdX) + (usePreferAz ? preferAzOffset : RandRange(-0.85f, 0.85f));
			dirX = cosf(az); dirY = sinf(az);
			if (tier == kTierNear)      dist = RandRange(14000.0f, 38000.0f);
			else if (tier == kTierMid)  dist = RandRange(42000.0f, 145000.0f);
			else                        dist = RandRange(150000.0f, 390000.0f);
			originH = std::clamp(baseAbove, dist * 0.24f, dist * 0.65f);
		}

		const float hLen = (std::max)(sqrtf(dirX * dirX + dirY * dirY), 1e-4f);
		const float hDirX = dirX / hLen, hDirY = dirY / hLen;
		const float rightX = -hDirY, rightY = hDirX;
		usedAzimuths.push_back(atan2f(hDirY, hDirX));

		const int slot = PickFreeSlot();
		LightningEvent& ev = Events[slot];
		ev = LightningEvent{};
		ev.active = true;
		ev.kind = kind;
		ev.tier = tier;
		ev.age = -delaySec;
		ev.seed = RandRange(0.0f, 100.0f);
		ev.distHoriz = dist;

		// Natural diagonal horizontal drift from cloud belly down to ground (like RDR2 Stills 1, 3, 5, 6)
		const float driftLat = RandRange(-0.32f, 0.32f) * originH;
		const float driftRad = RandRange(-0.10f, 0.10f) * originH;

		ev.originW[0] = camPos.x + hDirX * dist;
		ev.originW[1] = camPos.y + hDirY * dist;
		ev.originW[2] = camPos.z + originH;

		ev.targetW[0] = ev.originW[0] + rightX * driftLat + hDirX * driftRad;
		ev.targetW[1] = ev.originW[1] + rightY * driftLat + hDirY * driftRad;
		ev.targetW[2] = camPos.z - RandRange(1800.0f, 6000.0f);

		ev.glowRadius = originH * RandRange(0.95f, 1.45f) * s.CloudGlowRadius;
		ev.poolRadius = (tier == kTierNear ? 24000.0f : tier == kTierMid ? 56000.0f : 115000.0f) * RandRange(0.8f, 1.25f);
		ev.baseThickness = (tier == kTierNear ? 1.25f : tier == kTierMid ? 0.96f : 0.72f) * RandRange(0.85f, 1.15f);

		if (kind == kKindGroundStrike) {
			ev.leaderTime = RandRange(0.09f, 0.15f);
			ev.duration = RandRange(0.68f, 1.02f);
			ev.restrikeCount = 0;
			if (Rand01() < s.RestrikeChance) {
				ev.restrikeCount = 1 + (int)(Rand01() * 2.4f);
				if (ev.restrikeCount > 3) ev.restrikeCount = 3;
				float curT = ev.leaderTime + RandRange(0.14f, 0.22f);
				for (int r = 0; r < ev.restrikeCount; ++r) {
					ev.restrikeT[r] = curT;
					ev.restrikeAmp[r] = RandRange(0.50f, 0.92f) * (1.0f - 0.18f * (float)r);
					curT += RandRange(0.13f, 0.23f);
				}
				ev.duration = (std::max)(ev.duration, curT + 0.18f);
			}

			// 16 macro segments + GPU domain-warped micro-crackle yields 200+ segments of organic jaggedness
			ev.segments.reserve(48);
			BuildFractalChain(ev.originW, ev.targetW, 4, 0.16f, 1.0f, 0.0f, 1.0f, false, ev.segments, 16, false);

			const int trunkCount = (int)ev.segments.size();
			const int targetBranches = (int)std::round(RandRange(2.0f, 4.0f) * s.Branching);
			const int numBranches = std::clamp(targetBranches, 0, 4);
			for (int b = 0; b < numBranches && trunkCount >= 4 && (int)ev.segments.size() < 32; ++b) {
				const int nodeIdx = std::clamp((int)(RandRange(0.16f, 0.70f) * (float)trunkCount), 2, trunkCount - 2);
				const CpuSegment& parent = ev.segments[nodeIdx];
				const float startP[3] = { parent.ax, parent.ay, parent.az };
				const float remFrac = 1.0f - parent.tOrder;
				const float bLen = originH * RandRange(0.16f, 0.36f) * (0.45f + 0.55f * remFrac);
				const float sideSign = (b & 1) ? 1.0f : -1.0f;
				const float bLat = sideSign * bLen * RandRange(0.50f, 1.05f);
				const float bRad = RandRange(-0.30f, 0.30f) * bLen;
				const float bDown = bLen * RandRange(0.55f, 1.05f);
				const float endP[3] = {
					startP[0] + rightX * bLat + hDirX * bRad,
					startP[1] + rightY * bLat + hDirY * bRad,
					startP[2] - bDown
				};
				const float btEnd = (std::min)(1.0f, parent.tOrder + RandRange(0.15f, 0.32f));
				BuildFractalChain(startP, endP, 2, 0.21f, RandRange(0.36f, 0.54f), parent.tOrder, btEnd, true, ev.segments, 4, false);
			}

			// Delicate horizontal/upward in-cloud spider crawlers radiating across the storm cloud underside
			const int numCrawlers = std::clamp((int)std::round(RandRange(2.0f, 3.5f) * s.Branching), 0, 3);
			for (int c = 0; c < numCrawlers && (int)ev.segments.size() < 44; ++c) {
				const float sideSign = (c == 0) ? -1.0f : (c == 1 ? 1.0f : (Rand01() < 0.5f ? -1.0f : 1.0f));
				const float cLen = originH * RandRange(0.32f, 0.72f);
				const float cLat = sideSign * cLen * RandRange(0.65f, 1.15f);
				const float cRad = RandRange(-0.45f, 0.45f) * cLen;
				const float cUp  = cLen * RandRange(-0.08f, 0.36f);
				const float endP[3] = {
					ev.originW[0] + rightX * cLat + hDirX * cRad,
					ev.originW[1] + rightY * cLat + hDirY * cRad,
					ev.originW[2] + cUp
				};
				BuildFractalChain(ev.originW, endP, 2, 0.24f, RandRange(0.24f, 0.38f), 0.0f, RandRange(0.22f, 0.45f), true, ev.segments, 4, true);
			}
		}
		else {
			ev.leaderTime = 0.06f;
			ev.duration = RandRange(0.52f, 0.90f);
			ev.glowRadius *= 1.30f;
			ev.restrikeCount = (Rand01() < 0.55f) ? 1 : 0;
			ev.restrikeT[0] = RandRange(0.22f, 0.38f);
			ev.restrikeAmp[0] = RandRange(0.45f, 0.80f);

			// Sprawling intra-cloud spider/crawler branches weaving through backlit storm cloud crevices
			const int numCrawlers = (s.Branching > 0.1f) ? std::clamp((int)std::round(RandRange(3.0f, 5.0f) * s.Branching), 2, 5) : 0;
			ev.segments.reserve(24);
			for (int c = 0; c < numCrawlers && (int)ev.segments.size() < 24; ++c) {
				const float ang = ((float)c / (float)(std::max)(numCrawlers, 1)) * 6.2831853f + RandRange(-0.45f, 0.45f);
				const float cLen = originH * RandRange(0.38f, 0.88f);
				const float cLat = cosf(ang) * cLen;
				const float cRad = RandRange(-0.45f, 0.45f) * cLen;
				const float cUp  = sinf(ang) * cLen * 0.42f + cLen * RandRange(0.0f, 0.18f);
				const float endP[3] = {
					ev.originW[0] + rightX * cLat + hDirX * cRad,
					ev.originW[1] + rightY * cLat + hDirY * cRad,
					ev.originW[2] + cUp
				};
				BuildFractalChain(ev.originW, endP, 2, 0.24f, RandRange(0.24f, 0.40f), 0.0f, RandRange(0.35f, 0.80f), true, ev.segments, 4, true);
			}
		}
		return true;
	}

	inline void SpawnStormPattern(const Settings& s, bool approachingOnly, bool preferGroundStrike) {
		const DepthTier tier = PickDepthTier(s, approachingOnly);
		const float plumeProb = approachingOnly ? (std::min)(0.85f, s.PlumeChance + 0.30f) : s.PlumeChance;
		const bool isPlume = !preferGroundStrike && (Rand01() < plumeProb);
		std::vector<float> usedAz;

		if (!approachingOnly && Rand01() < s.MultiStrikeChance) {
			if (Rand01() < 0.50f) {
				const bool swap = Rand01() < 0.5f;
				SpawnSingleEvent(s, kKindGroundStrike, tier, swap ? 0.35f : -0.35f, true, 0.0f, usedAz);
				SpawnSingleEvent(s, kKindCloudPlume, (tier == kTierNear) ? kTierMid : tier, swap ? -0.35f : 0.35f, true, RandRange(0.03f, 0.14f), usedAz);
			}
			else {
				const int count = (Rand01() < 0.45f) ? 3 : 2;
				const DepthTier vTier = (tier == kTierNear) ? kTierMid : tier;
				const float offsets3[3] = { -0.45f, 0.0f, 0.45f };
				const float offsets2[2] = { -0.32f, 0.32f };
				for (int i = 0; i < count; ++i) {
					const float pref = (count == 3) ? offsets3[i] : offsets2[i];
					SpawnSingleEvent(s, kKindGroundStrike, vTier, pref, true, i == 0 ? 0.0f : RandRange(0.02f, 0.11f), usedAz);
				}
			}
		}
		else {
			SpawnSingleEvent(s, isPlume ? kKindCloudPlume : kKindGroundStrike, tier, 0.0f, false, 0.0f, usedAz);
		}
	}

	inline void EvaluateEventEnvelope(const LightningEvent& ev, float& outTrunk, float& outBranch,
		float& outLeader, float& outCloudGlow, float& outGroundPool, float& outWorldFlash) {
		outTrunk = outBranch = outLeader = outCloudGlow = outGroundPool = outWorldFlash = 0.0f;
		if (!ev.active || ev.age < 0.0f || ev.age > ev.duration) return;

		const float t = ev.age;
		if (ev.kind == kKindCloudPlume) {
			const float rise = std::clamp(t / 0.07f, 0.0f, 1.0f);
			const float decay = expf(-(std::max)(0.0f, t - 0.07f) * 4.8f);
			float pulse = rise * decay;
			if (ev.restrikeCount > 0 && t > ev.restrikeT[0]) {
				const float dtR = t - ev.restrikeT[0];
				const float rRise = std::clamp(dtR / 0.03f, 0.0f, 1.0f);
				pulse = (std::max)(pulse, ev.restrikeAmp[0] * rRise * expf(-(std::max)(0.0f, dtR - 0.03f) * 6.0f));
			}
			const float flutter = 0.88f + 0.12f * sinf(t * 78.0f + ev.seed);
			pulse *= flutter;
			outLeader = std::clamp(t / 0.12f, 0.0f, 1.0f);
			outCloudGlow = pulse * 1.25f;
			outBranch = pulse * 0.50f;
			outGroundPool = pulse * 0.45f;
			outWorldFlash = pulse * 0.14f;
			return;
		}

		const float preGlowT = 0.045f;
		const float contactT = preGlowT + ev.leaderTime;
		const float preCloud = std::clamp(t / preGlowT, 0.0f, 1.0f) * 0.45f;

		if (t < preGlowT) {
			outLeader = 0.0f;
			outCloudGlow = preCloud;
			return;
		}
		outLeader = std::clamp((t - preGlowT) / (std::max)(ev.leaderTime, 0.03f), 0.0f, 1.0f);

		if (t < contactT) {
			outTrunk = 0.35f + 0.30f * outLeader;
			outBranch = 0.30f + 0.35f * outLeader;
			outCloudGlow = 0.45f + 0.35f * outLeader;
			outGroundPool = 0.12f * outLeader * outLeader;
			outWorldFlash = 0.06f * outLeader;
			return;
		}

		const float postT = t - contactT;
		const float stroke0 = expf(-postT * 10.5f);
		float mainPulse = stroke0;
		for (int r = 0; r < ev.restrikeCount; ++r) {
			const float rt = ev.restrikeT[r] + preGlowT;
			if (t >= rt) {
				const float dr = t - rt;
				const float rRise = std::clamp(dr / 0.018f, 0.0f, 1.0f);
				const float rPulse = ev.restrikeAmp[r] * rRise * expf(-(std::max)(0.0f, dr - 0.018f) * 11.5f);
				mainPulse = (std::max)(mainPulse, rPulse);
			}
		}
		const float flutter = 0.90f + 0.10f * sinf(t * 95.0f + ev.seed);
		const float fadeOut = 1.0f - std::clamp((t - (ev.duration - 0.14f)) / 0.14f, 0.0f, 1.0f);

		outTrunk = mainPulse * flutter * fadeOut;
		outBranch = stroke0 * expf(-postT * 5.0f) * fadeOut;
		outCloudGlow = (std::max)(mainPulse * 1.25f, expf(-postT * 4.5f) * 0.58f) * fadeOut;
		outGroundPool = (std::max)(mainPulse * 1.15f, stroke0 * 0.90f) * fadeOut;
		// Physical inverse-square foreground flash attenuation so Mid/Far strikes keep foreground dark & dramatic like RDR2
		const float dRatio = ev.distHoriz / 26000.0f;
		const float distAtten = 1.0f / (1.0f + dRatio * dRatio);
		outWorldFlash = mainPulse * distAtten * fadeOut;
	}

	inline void Update(IDirect3DDevice9* Device, const Settings& s) {
		const float dt = std::clamp((float)(ElapsedOncePerFrame(LastFrameTime) * TunedClockRate), 0.0f, 0.1f);
		SimClock += dt;
		if (SimClock > 3600.0f) SimClock -= 3600.0f;

		Sky* sky = Tes ? Tes->sky : nullptr;
		const bool exterior = TheShaderManager && TheShaderManager->GameState.isExterior && !TheShaderManager->GameState.isUnderwater;

		if (!s.Enabled || !exterior) {
			for (int i = 0; i < kMaxEvents; ++i) Events[i].active = false;
			HavePrevSkySlots = false;
			EyeAdaptLevel = 0.0f;
			return;
		}

		bool approachingOnly = false;
		const float stormActivity = ComputeStormActivity(s, sky, approachingOnly);
		const bool suppressNow = s.ReplaceWeatherFlash && (stormActivity > 0.001f || s.ForceActive);

		if (TheSettingManager) {
			SettingManager::Configuration::ConfigNode tnode;
			if (TheSettingManager->Config.FillNode(&tnode, "Shaders.Lightning.Main", "TestTrigger")) {
				const int tv = tnode.IntValue;
				if (!TestTriggerInitialized) {
					TestTriggerInitialized = true;
					LastScriptTrigger = tv; // ignore stale saved TestTrigger on initial load
				}
				else if (tv != LastScriptTrigger) {
					LastScriptTrigger = tv;
					if (tv >= 1 && tv <= 5) PendingTestKind = tv - 1;
				}
			}
		}

		// Keep the 32x18 real-time VolumetricClouds density grid fresh ONLY when a storm/rain is active or triggered (zero clear-weather overhead)
		if (stormActivity > 0.001f || s.ForceActive || PendingTestKind >= 0 || CloudGridPending) {
			UpdateCloudOccupancyMap(Device);
		}

		if (PendingTestKind >= 0) {
			const int k = PendingTestKind;
			PendingTestKind = -1;
			std::vector<float> usedAz;
			if (k == 0) {
				SpawnSingleEvent(s, kKindGroundStrike, kTierMid, 0.0f, false, 0.0f, usedAz);
			}
			else if (k == 1) {
				SpawnSingleEvent(s, kKindCloudPlume, kTierMid, 0.0f, false, 0.0f, usedAz);
			}
			else if (k == 2) {
				SpawnSingleEvent(s, kKindGroundStrike, kTierMid, -0.35f, true, 0.0f, usedAz);
				SpawnSingleEvent(s, kKindCloudPlume, kTierMid, 0.35f, true, 0.04f, usedAz);
			}
			else if (k == 3) {
				SpawnSingleEvent(s, kKindGroundStrike, kTierFar, -0.45f, true, 0.0f, usedAz);
				SpawnSingleEvent(s, kKindGroundStrike, kTierMid, 0.0f, true, 0.03f, usedAz);
				SpawnSingleEvent(s, kKindGroundStrike, kTierMid, 0.45f, true, 0.05f, usedAz);
			}
			else if (k == 4) {
				SpawnSingleEvent(s, kKindGroundStrike, kTierNear, 0.0f, false, 0.0f, usedAz);
			}
		}

		const bool nativeFlash = DetectNativeWeatherFlash(sky, dt, stormActivity, suppressNow);
		if (s.SyncToWeatherThunder && nativeFlash) {
			SpawnStormPattern(s, approachingOnly, true);
		}

		if (stormActivity > 0.01f && s.Frequency > 0.01f) {
			NextSpawnTimer -= dt * stormActivity * s.Frequency;
			if (NextSpawnTimer <= 0.0f) {
				SpawnStormPattern(s, approachingOnly, false);
				NextSpawnTimer = RandRange(3.2f, 9.5f);
			}
		}
		else {
			NextSpawnTimer = (std::min)(NextSpawnTimer, 1.5f);
		}

		float adaptCharge = 0.0f;
		float bestDirDrive = 0.0f;
		const D3DXVECTOR4 camPos = TheRenderManager ? TheRenderManager->CameraPosition : D3DXVECTOR4(0, 0, 0, 0);
		for (int i = 0; i < kMaxEvents; ++i) {
			if (!Events[i].active) continue;
			Events[i].age += dt;
			if (Events[i].age > Events[i].duration) {
				Events[i].active = false;
				continue;
			}
			float tI, bI, lP, cI, pI, fI;
			EvaluateEventEnvelope(Events[i], tI, bI, lP, cI, pI, fI);
			const float haze = std::clamp((Events[i].distHoriz - 60000.0f) / 360000.0f, 0.0f, 0.65f);
			const float skyDistAtten = 1.0f - haze * 0.74f;
			const float plumeScale = (Events[i].kind == kKindCloudPlume) ? 0.45f : 1.0f;
			const float strokeDrive = (std::max)(tI, cI * 0.35f);
			const float evDrive = (std::max)(fI, strokeDrive * skyDistAtten * plumeScale) * s.WorldFlashStrength;
			adaptCharge += evDrive;
			if (evDrive > bestDirDrive && evDrive > 0.04f) {
				bestDirDrive = evDrive;
				float dx = 0.5f * (Events[i].originW[0] + Events[i].targetW[0]) - camPos.x;
				float dy = 0.5f * (Events[i].originW[1] + Events[i].targetW[1]) - camPos.y;
				float dz = 0.5f * (Events[i].originW[2] + Events[i].targetW[2]) - camPos.z;
				const float dLen = sqrtf(dx * dx + dy * dy + dz * dz);
				if (dLen > 1.0f) {
					LastFlashDirW[0] = dx / dLen;
					LastFlashDirW[1] = dy / dLen;
					LastFlashDirW[2] = dz / dLen;
				}
			}
		}
		const float targetAdapt = std::clamp(adaptCharge, 0.0f, 1.0f);
		const float adaptRate = (targetAdapt > EyeAdaptLevel) ? 20.0f : 3.2f;
		EyeAdaptLevel += (targetAdapt - EyeAdaptLevel) * (1.0f - expf(-dt * adaptRate));
		if (EyeAdaptLevel < 1e-4f) EyeAdaptLevel = 0.0f;
	}

	inline bool AnyVisibleActive() {
		if (EyeAdaptLevel > 0.015f) return true;
		for (int i = 0; i < kMaxEvents; ++i) {
			if (Events[i].active && Events[i].age >= 0.0f && Events[i].age <= Events[i].duration) return true;
		}
		return false;
	}

	inline bool EnsurePipeline() {
		if (PipeFailed) return false;
		if (!DxvkCompute::Available() || !DxvkCompute::PassesOnRect()) return false;
		if (Pipeline && Ubo) return true;
		if (PipeTried) return false;
		PipeTried = true;

		static const NVR_EXT_BINDING_DESC kBindings[] = {
			{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE,  0, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_rendered
			{ 1, 1, NVR_EXT_BIND_SAMPLED_IMAGE,  1, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_depth
			{ 1, 2, NVR_EXT_BIND_SAMPLED_IMAGE,  2, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_normals
			{ 1, 3, NVR_EXT_BIND_SAMPLED_IMAGE,  3, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_clouds (Pass 1) / t_material (Pass 2)
			{ 1, 4, NVR_EXT_BIND_SAMPLED_IMAGE,  4, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_albedo (TESR_AlbedoBuffer)
			{ 1, 5, NVR_EXT_BIND_SAMPLED_IMAGE,  5, NVR_EXT_VIEW_3D, FALSE, 0 }, // t_cloudShape (TESR_CloudShape 3D)
			{ 1, 6, NVR_EXT_BIND_SAMPLED_IMAGE,  6, NVR_EXT_VIEW_3D, FALSE, 0 }, // t_cloudDetail (TESR_CloudDetail 3D)
			{ 1, 7, NVR_EXT_BIND_SAMPLED_IMAGE,  7, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_wetFilm (DeferredWetness::FilmTexture in Pass 2)
			{ 2, 0, NVR_EXT_BIND_UNIFORM_BUFFER, 0, NVR_EXT_VIEW_2D, FALSE, 0 }, // Constants
			{ 0, 0, NVR_EXT_BIND_SAMPLER,        0, NVR_EXT_VIEW_2D, FALSE, 0 }, // linearSampler
			{ 0, 0, NVR_EXT_BIND_SAMPLER,        1, NVR_EXT_VIEW_2D, FALSE, 4 }, // pointSampler
			{ 0, 0, NVR_EXT_BIND_SAMPLER,        2, NVR_EXT_VIEW_2D, FALSE, 8 }, // wrapSampler
		};
		Pipeline = DxvkCompute::CreateGraphicsPipeline("StormLightning", kBindings, _countof(kBindings), sizeof(PushConstants), true, 1, NVR_EXT_BLEND_NONE);
		if (Pipeline) Ubo = DxvkCompute::CreateBuffer(sizeof(GpuUniforms), NVR_EXT_BUFFER_UNIFORM | NVR_EXT_BUFFER_TRANSFER_DST, "StormLightning UBO");
		if (!Pipeline || !Ubo) {
			DxvkCompute::Drop(Pipeline);
			DxvkCompute::Drop(Ubo);
			PipeFailed = true;
			Logger::Log("[WARNING] UNOFFICIAL StormLightning: Compute\\StormLightning.spv could not be initialized");
			return false;
		}
		Logger::Log("UNOFFICIAL StormLightning: Vulkan RDR2-style storm lightning ready (Compute\\StormLightning.spv)");
		return true;
	}

	inline IDirect3DBaseTexture9* NamedTex(const char* name) {
		auto it = TheTextureManager->TextureNames.find(name);
		return (it == TheTextureManager->TextureNames.end() || !it->second) ? nullptr : *it->second;
	}

	inline void Render(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget, IDirect3DSurface9* RenderedSurface) {
		FrameActiveForPost = false;
		const Settings s = ReadSettings();
		Update(Device, s);
		if (!s.Enabled || !AnyVisibleActive()) return;
		if (!EnsurePipeline()) return;

		IDirect3DBaseTexture9* rendered = TheTextureManager->RenderedTexture;
		IDirect3DBaseTexture9* depth = NamedTex("TESR_DepthBuffer");
		IDirect3DBaseTexture9* normals = NamedTex("TESR_NormalsBuffer");
		if (!rendered || !depth || !normals) return;

		VolumetricCloudsEffect* vc = TheShaderManager->Effects.VolumetricClouds;
		IDirect3DBaseTexture9* clouds = (vc && vc->Enabled && vc->ShouldRender() && vc->Textures.HistoryRead) ? vc->Textures.HistoryRead : nullptr;
		IDirect3DBaseTexture9* cloudShapeTex = vc ? vc->ExtFileTexture("TESR_CloudShape") : nullptr;
		IDirect3DBaseTexture9* cloudDetailTex = vc ? vc->ExtFileTexture("TESR_CloudDetail") : nullptr;
		IDirect3DBaseTexture9* cloudWeatherTex = vc ? vc->ExtFileTexture("TESR_CloudWeather") : nullptr;
		const bool hasCloudVolumes = (cloudShapeTex != nullptr && cloudDetailTex != nullptr);
		if (!hasCloudVolumes && !DummyVolTex && Device) {
			if (SUCCEEDED(Device->CreateVolumeTexture(1, 1, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &DummyVolTex, nullptr)) && DummyVolTex) {
				D3DLOCKED_BOX lb = {};
				if (SUCCEEDED(DummyVolTex->LockBox(0, &lb, nullptr, 0))) {
					*(UInt32*)lb.pBits = 0u;
					DummyVolTex->UnlockBox(0);
				}
			}
		}
		if (!hasCloudVolumes && !DummyVolTex) return;
		IDirect3DBaseTexture9* bindCloudShape = hasCloudVolumes ? cloudShapeTex : static_cast<IDirect3DBaseTexture9*>(DummyVolTex);
		IDirect3DBaseTexture9* bindCloudDetail = hasCloudVolumes ? cloudDetailTex : static_cast<IDirect3DBaseTexture9*>(DummyVolTex);
		IDirect3DBaseTexture9* albedo = (CapturedNormals::AlbedoTexture && CapturedNormals::AlbedoData.x > 0.5f)
			? static_cast<IDirect3DBaseTexture9*>(CapturedNormals::AlbedoTexture) : nullptr;

		GpuUniforms u = {};
		auto copyConst = [&](const char* name, void* dst, size_t bytes) -> bool {
			auto it = TheShaderManager->FindConstant(name);
			if (it != TheShaderManager->ConstantsTable.end() && it->second) {
				std::memcpy(dst, it->second, bytes);
				return true;
			}
			return false;
		};
		if (!copyConst("TESR_ProjectionTransform", u.projectionTransform, sizeof(u.projectionTransform))) return;
		if (!copyConst("TESR_ViewTransform", u.viewTransform, sizeof(u.viewTransform))) return;
		if (!copyConst("TESR_CameraData", u.cameraData, sizeof(u.cameraData))) return;
		if (!copyConst("TESR_ReciprocalResolution", u.reciprocalResolution, sizeof(u.reciprocalResolution))) return;
		if (!copyConst("TESR_RenderScale", u.renderScale, sizeof(u.renderScale))) {
			u.renderScale[0] = u.renderScale[1] = u.renderScale[2] = u.renderScale[3] = 1.0f;
		}
		if (vc) {
			std::memcpy(u.cloudHistoryScale, &vc->Constants.HistoryScale, sizeof(u.cloudHistoryScale));
			std::memcpy(u.cloudShape, &vc->Constants.Shape, sizeof(u.cloudShape));
			std::memcpy(u.cloudNoise, &vc->Constants.Noise, sizeof(u.cloudNoise));
			std::memcpy(u.cloudWind, &vc->Constants.Wind, sizeof(u.cloudWind));
		}
		else {
			u.cloudHistoryScale[0] = u.cloudHistoryScale[1] = 1.0f;
			u.cloudShape[0] = 1200.0f; u.cloudShape[1] = 1800.0f; u.cloudShape[2] = 0.7f; u.cloudShape[3] = 0.04f;
			u.cloudNoise[0] = 9000.0f; u.cloudNoise[1] = 1800.0f; u.cloudNoise[2] = 0.35f; u.cloudNoise[3] = 30000.0f;
		}

		const D3DXVECTOR4 cam = TheRenderManager->CameraPosition;
		u.cameraPosition[0] = cam.x; u.cameraPosition[1] = cam.y; u.cameraPosition[2] = cam.z; u.cameraPosition[3] = SimClock;
		u.colorParams[0] = s.ColorR; u.colorParams[1] = s.ColorG; u.colorParams[2] = s.ColorB; u.colorParams[3] = s.BoltBrightness;
		u.lightParams[0] = s.CloudGlowStrength; u.lightParams[1] = s.GroundPoolStrength;
		u.lightParams[2] = s.WorldFlashStrength; u.lightParams[3] = s.BoltThickness;

		// Pack world water height in cameraData.z (sentinel -1e9 if unavailable) and live rain wetness in cameraData.w
		float waterSettings[4] = { -1.0e9f, 0.0f, 0.0f, 0.0f };
		if (copyConst("TESR_WaterSettings", waterSettings, sizeof(waterSettings))) {
			u.cameraData[2] = waterSettings[0];
		} else {
			u.cameraData[2] = -1.0e9f;
		}
		float rainWet = std::clamp(RainState::Factor(), 0.0f, 1.0f);
		if (s.ForceActive && rainWet < 0.65f) rainWet = 0.65f;
		u.cameraData[3] = rainWet;

		int gpuEventCount = 0;
		int gpuSegCount = 0;
		float adaptNow = 0.0f;
		for (int i = 0; i < kMaxEvents; ++i) {
			const LightningEvent& ev = Events[i];
			float trunkI, branchI, leaderP, cloudI, poolI, flashI;
			EvaluateEventEnvelope(ev, trunkI, branchI, leaderP, cloudI, poolI, flashI);
			if (trunkI <= 1e-4f && branchI <= 1e-4f && cloudI <= 1e-4f && poolI <= 1e-4f && flashI <= 1e-4f) continue;
			const float haze = std::clamp((ev.distHoriz - 60000.0f) / 360000.0f, 0.0f, 0.65f);
			const float skyDistAtten = 1.0f - haze * 0.74f;
			const float plumeScale = (ev.kind == kKindCloudPlume) ? 0.45f : 1.0f;
			const float strokeDrive = (std::max)(trunkI, cloudI * 0.35f);
			adaptNow += (std::max)(flashI, strokeDrive * skyDistAtten * plumeScale) * s.WorldFlashStrength;

			GpuEvent& ge = u.events[gpuEventCount];
			ge.originRel[0] = ev.originW[0] - cam.x;
			ge.originRel[1] = ev.originW[1] - cam.y;
			ge.originRel[2] = ev.originW[2] - cam.z;
			ge.originRel[3] = cloudI;

			ge.targetRel[0] = ev.targetW[0] - cam.x;
			ge.targetRel[1] = ev.targetW[1] - cam.y;
			ge.targetRel[2] = ev.targetW[2] - cam.z;
			ge.targetRel[3] = poolI;

			ge.params[0] = trunkI;
			ge.params[1] = branchI;
			ge.params[2] = leaderP;
			ge.params[3] = flashI;

			ge.radii[0] = ev.glowRadius;
			ge.radii[1] = ev.poolRadius;
			ge.radii[2] = ev.baseThickness;
			ge.radii[3] = haze;

			const int segStart = gpuSegCount;
			for (const CpuSegment& cs : ev.segments) {
				if (gpuSegCount >= kMaxSegments) break;
				GpuSegment& gs = u.segments[gpuSegCount++];
				gs.aRel[0] = cs.ax - cam.x; gs.aRel[1] = cs.ay - cam.y; gs.aRel[2] = cs.az - cam.z; gs.aRel[3] = cs.thickness;
				gs.bRel[0] = cs.bx - cam.x; gs.bRel[1] = cs.by - cam.y; gs.bRel[2] = cs.bz - cam.z;
				gs.bRel[3] = cs.tOrder + (cs.isCrawler ? 20.0f : (cs.isBranch ? 10.0f : 0.0f));
			}
			ge.meta[0] = (float)segStart;
			ge.meta[1] = (float)(gpuSegCount - segStart);
			ge.meta[2] = (float)ev.kind;
			ge.meta[3] = ev.seed;
			gpuEventCount++;
		}
		// Authentic post-flash camera/eye auto-exposure dip (applied in Pass 2 AFTER Reflections & VolumetricFog so
		// bright lights, traced reflections bouncing on wet surfaces, and the fading residual bolt shine through
		// while the dark sky & unlit world briefly dip ~2.6-2.9 stops like real-life footage!)
		const float postEyeDip = std::clamp((EyeAdaptLevel - adaptNow * 1.12f) * 1.32f, 0.0f, 0.96f);
		u.adaptParams[0] = LastFlashDirW[0];
		u.adaptParams[1] = LastFlashDirW[1];
		u.adaptParams[2] = LastFlashDirW[2];
		u.adaptParams[3] = postEyeDip;
		if (gpuEventCount == 0 && postEyeDip <= 0.004f) return;

		u.countParams[0] = (float)gpuEventCount;
		u.countParams[1] = (float)gpuSegCount;
		u.countParams[2] = clouds ? 1.0f : 0.0f;
		u.countParams[3] = albedo ? 1.0f : 0.0f;

		ID3D9NvrExt* ext = DxvkCompute::Extension();
		ID3D9NvrExtSampler* linear = DxvkCompute::LinearClamp();
		ID3D9NvrExtSampler* point = DxvkCompute::PointClamp();
		ID3D9NvrExtSampler* wrap = DxvkCompute::LinearWrap();
		if (!ext || !linear || !point || !wrap) return;
		if (FAILED(ext->UpdateBuffer(Ubo, 0, sizeof(u), &u))) return;

		// Arm Pass 2 (Step 38.5: world sky-dome lighting + wet/puddle reflections + aerial haze + HDR auto-exposure)
		FrameActiveForPost = true;

		// Pass 1 (Step 17): ONLY needs to draw when sky/cloud/bolt events are active; if only postEyeDip is decaying, skip Pass 1!
		if (gpuEventCount == 0) return;

		static GpuTimer lightningTimer("Storm lightning (sky + bolts)");
		GpuProfileScope gpu(lightningTimer, Device);

		FrameChain& chain = TheShaderManager->Chain;
		const bool inChain = chain.Owns(RenderTarget, RenderedSurface);
		IDirect3DSurface9* targetSurface = inChain ? chain.Output() : RenderTarget;

		NVR_EXT_RESOURCE_BINDING bindings[] = {
			{ 0, NVR_EXT_BIND_SAMPLED_IMAGE,  rendered,                0, 0, 0, FALSE },
			{ 1, NVR_EXT_BIND_SAMPLED_IMAGE,  depth,                   0, 0, 0, FALSE },
			{ 2, NVR_EXT_BIND_SAMPLED_IMAGE,  normals,                 0, 0, 0, FALSE },
			{ 3, NVR_EXT_BIND_SAMPLED_IMAGE,  clouds ? clouds : depth, 0, 0, 0, FALSE },
			{ 4, NVR_EXT_BIND_SAMPLED_IMAGE,  albedo ? albedo : depth, 0, 0, 0, FALSE },
			{ 5, NVR_EXT_BIND_SAMPLED_IMAGE,  bindCloudShape,          0, 0, 0, FALSE },
			{ 6, NVR_EXT_BIND_SAMPLED_IMAGE,  bindCloudDetail,                        0, 0, 0, FALSE },
			{ 7, NVR_EXT_BIND_SAMPLED_IMAGE,  cloudWeatherTex ? cloudWeatherTex : depth, 0, 0, 0, FALSE },
			{ 0, NVR_EXT_BIND_UNIFORM_BUFFER, Ubo,                                    0, 0, sizeof(u), FALSE },
			{ 0, NVR_EXT_BIND_SAMPLER,        linear,                                 0, 0, 0, FALSE },
			{ 1, NVR_EXT_BIND_SAMPLER,        point,                                  0, 0, 0, FALSE },
			{ 2, NVR_EXT_BIND_SAMPLER,        wrap,                                   0, 0, 0, FALSE },
		};
		PushConstants push = { 0u, 1u, 2u, (clouds ? 1u : 0u) | (albedo ? 2u : 0u) | (hasCloudVolumes ? 4u : 0u) | (cloudWeatherTex ? 64u : 0u) }; // bit 3 = 0 -> Pass 1 (Sky + Bolts)

		NVR_EXT_DRAW_DESC draw = {};
		draw.pPipeline = Pipeline;
		draw.TargetCount = 1;
		draw.Targets[0].pResource = targetSurface;
		draw.BindingCount = _countof(bindings);
		draw.pBindings = bindings;
		draw.pPushData = &push;
		draw.PushDataSize = sizeof(push);

		const bool rectActive = RenderRect::Active();
		const UINT rw = rectActive ? RenderRect::Width(TheRenderManager->width) : 0;
		const UINT rh = rectActive ? RenderRect::Height(TheRenderManager->height) : 0;
		if (rectActive && rw > 0 && rh > 0) {
			D3DSURFACE_DESC d = {};
			if (SUCCEEDED(targetSurface->GetDesc(&d)) && d.Width == TheRenderManager->width && d.Height == TheRenderManager->height) {
				draw.ViewportX = 0; draw.ViewportY = 0; draw.ViewportWidth = rw; draw.ViewportHeight = rh;
			}
		}

		MixCheck::SetPass("StormLightning");
		DxvkCompute::PreLoad(bindings, _countof(bindings));
		const HRESULT hr = ext->Draw(&draw);
		if (SUCCEEDED(hr)) {
			MixCheck::NoteWrite(static_cast<IDirect3DResource9*>(static_cast<void*>(draw.Targets[0].pResource)), MixCheck::kVulkan);
			if (inChain) chain.Commit();
			else if (RenderedSurface && RenderedSurface != RenderTarget) {
				Device->StretchRect(RenderTarget, nullptr, RenderedSurface, nullptr, D3DTEXF_NONE);
			}
		}
	}

	// Pass 2 (Step 38.5 — runs AFTER Reflections, Puddles/Wetness, VolumetricFog, GodRays, and BEFORE LumaExposureBloom):
	// Applies full world sky-dome diffuse bounce, directional bolt key light, wet/puddle sky + bolt reflections,
	// periwinkle atmospheric aerial haze, and authentic HDR post-flash camera/eye auto-exposure recovery.
	inline void RenderPostWorld(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget, IDirect3DSurface9* RenderedSurface) {
		if (!FrameActiveForPost) return;
		FrameActiveForPost = false;
		if (!Pipeline || !Ubo) return;

		IDirect3DBaseTexture9* rendered = TheTextureManager->RenderedTexture;
		IDirect3DBaseTexture9* depth = NamedTex("TESR_DepthBuffer");
		IDirect3DBaseTexture9* normals = NamedTex("TESR_NormalsBuffer");
		VolumetricCloudsEffect* vc = TheShaderManager->Effects.VolumetricClouds;
		IDirect3DBaseTexture9* cloudShapeTex = vc ? vc->ExtFileTexture("TESR_CloudShape") : nullptr;
		IDirect3DBaseTexture9* cloudDetailTex = vc ? vc->ExtFileTexture("TESR_CloudDetail") : nullptr;
		IDirect3DBaseTexture9* bindCloudShape = (cloudShapeTex && cloudDetailTex) ? cloudShapeTex : static_cast<IDirect3DBaseTexture9*>(DummyVolTex);
		IDirect3DBaseTexture9* bindCloudDetail = (cloudShapeTex && cloudDetailTex) ? cloudDetailTex : static_cast<IDirect3DBaseTexture9*>(DummyVolTex);
		if (!rendered || !depth || !normals || !bindCloudShape || !bindCloudDetail) return;

		IDirect3DBaseTexture9* albedo = (CapturedNormals::AlbedoTexture && CapturedNormals::AlbedoData.x > 0.5f)
			? static_cast<IDirect3DBaseTexture9*>(CapturedNormals::AlbedoTexture) : nullptr;
		IDirect3DBaseTexture9* material = (CapturedNormals::MaterialTexture && CapturedNormals::MaterialData.x > 0.5f)
			? static_cast<IDirect3DBaseTexture9*>(CapturedNormals::MaterialTexture) : nullptr;
		IDirect3DBaseTexture9* wetFilm = DeferredWetness::FilmReady()
			? static_cast<IDirect3DBaseTexture9*>(DeferredWetness::FilmTexture) : nullptr;

		ID3D9NvrExt* ext = DxvkCompute::Extension();
		ID3D9NvrExtSampler* linear = DxvkCompute::LinearClamp();
		ID3D9NvrExtSampler* point = DxvkCompute::PointClamp();
		ID3D9NvrExtSampler* wrap = DxvkCompute::LinearWrap();
		if (!ext || !linear || !point || !wrap) return;

		static GpuTimer lightningPostTimer("Storm lightning (world + adapt)");
		GpuProfileScope gpu(lightningPostTimer, Device);

		FrameChain& chain = TheShaderManager->Chain;
		const bool inChain = chain.Owns(RenderTarget, RenderedSurface);
		IDirect3DSurface9* targetSurface = inChain ? chain.Output() : RenderTarget;

		// Reuse binding 3 for CapturedNormals::MaterialTexture and bind DeferredWetness::FilmTexture on slot 7 in Pass 2
		NVR_EXT_RESOURCE_BINDING bindings[] = {
			{ 0, NVR_EXT_BIND_SAMPLED_IMAGE,  rendered,                    0, 0, 0, FALSE },
			{ 1, NVR_EXT_BIND_SAMPLED_IMAGE,  depth,                       0, 0, 0, FALSE },
			{ 2, NVR_EXT_BIND_SAMPLED_IMAGE,  normals,                     0, 0, 0, FALSE },
			{ 3, NVR_EXT_BIND_SAMPLED_IMAGE,  material ? material : depth, 0, 0, 0, FALSE },
			{ 4, NVR_EXT_BIND_SAMPLED_IMAGE,  albedo ? albedo : depth,     0, 0, 0, FALSE },
			{ 5, NVR_EXT_BIND_SAMPLED_IMAGE,  bindCloudShape,              0, 0, 0, FALSE },
			{ 6, NVR_EXT_BIND_SAMPLED_IMAGE,  bindCloudDetail,             0, 0, 0, FALSE },
			{ 7, NVR_EXT_BIND_SAMPLED_IMAGE,  wetFilm ? wetFilm : depth,   0, 0, 0, FALSE },
			{ 0, NVR_EXT_BIND_UNIFORM_BUFFER, Ubo,                         0, 0, sizeof(GpuUniforms), FALSE },
			{ 0, NVR_EXT_BIND_SAMPLER,        linear,                      0, 0, 0, FALSE },
			{ 1, NVR_EXT_BIND_SAMPLER,        point,                       0, 0, 0, FALSE },
			{ 2, NVR_EXT_BIND_SAMPLER,        wrap,                        0, 0, 0, FALSE },
		};
		// bit 3 (8u) = Pass 2 (World + Wet Reflections + Aerial Haze + HDR Auto-Exposure); bit 4 (16u) = hasMaterial; bit 5 (32u) = hasWetFilm
		PushConstants push = { 0u, 1u, 2u, (albedo ? 2u : 0u) | 8u | (material ? 16u : 0u) | (wetFilm ? 32u : 0u) };

		NVR_EXT_DRAW_DESC draw = {};
		draw.pPipeline = Pipeline;
		draw.TargetCount = 1;
		draw.Targets[0].pResource = targetSurface;
		draw.BindingCount = _countof(bindings);
		draw.pBindings = bindings;
		draw.pPushData = &push;
		draw.PushDataSize = sizeof(push);

		const bool rectActive = RenderRect::Active();
		const UINT rw = rectActive ? RenderRect::Width(TheRenderManager->width) : 0;
		const UINT rh = rectActive ? RenderRect::Height(TheRenderManager->height) : 0;
		if (rectActive && rw > 0 && rh > 0) {
			D3DSURFACE_DESC d = {};
			if (SUCCEEDED(targetSurface->GetDesc(&d)) && d.Width == TheRenderManager->width && d.Height == TheRenderManager->height) {
				draw.ViewportX = 0; draw.ViewportY = 0; draw.ViewportWidth = rw; draw.ViewportHeight = rh;
			}
		}

		MixCheck::SetPass("StormLightningPost");
		DxvkCompute::PreLoad(bindings, _countof(bindings));
		const HRESULT hr = ext->Draw(&draw);
		if (SUCCEEDED(hr)) {
			MixCheck::NoteWrite(static_cast<IDirect3DResource9*>(static_cast<void*>(draw.Targets[0].pResource)), MixCheck::kVulkan);
			if (inChain) chain.Commit();
			else if (RenderedSurface && RenderedSurface != RenderTarget) {
				Device->StretchRect(RenderTarget, nullptr, RenderedSurface, nullptr, D3DTEXF_NONE);
			}
		}
	}

	inline void Shutdown() {
		if (CloudGridRt) { CloudGridRt->Release(); CloudGridRt = nullptr; }
		if (CloudGridSys) { CloudGridSys->Release(); CloudGridSys = nullptr; }
		CloudGridFmt = D3DFMT_UNKNOWN;
		CloudGridPending = false;
		CloudGridKickTick = -100;
		CloudGridHasData = false;
		CloudGridLogged = false;
		TestTriggerInitialized = false;
		EyeAdaptLevel = 0.0f;
		FrameActiveForPost = false;
		LiveCloudAnchors.clear();
		DxvkCompute::Drop(Pipeline);
		DxvkCompute::Drop(Ubo);
		if (DummyVolTex) { DummyVolTex->Release(); DummyVolTex = nullptr; }
		PipeTried = false;
		PipeFailed = false;
	}
}
