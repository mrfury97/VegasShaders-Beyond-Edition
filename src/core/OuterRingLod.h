#pragma once
// UNOFFICIAL 2026-12-06 (1.10-assetbank): Static-only Outer-Ring LOD manager (Phase 3).
// Keeps uGridsToLoad=5 untouched while streaming outer-ring static REFR/SCOL meshes (e.g. 9x9 / 11x11)
// into 64-bit Vulkan mega-buffers + mip-capped shared VkImages via AssetBank, and computes an exact
// camera-relative clip rectangle to suppress overlapping vanilla / xLODGen Object LOD cleanly.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "AssetBank.h"
#include "AlphaCoverageMips.h"
#include "MaterialRules.h"
#include "MaterialResolver.h"
#include "../NewVegas/nvse/Game.h"
#include "../NewVegas/nvse/GameNi.h"
#include "../NewVegas/Managers.h"
#include "../core/SettingManager.h"

namespace OuterRingLod {

struct OuterMatResolved {
	float   roughMin = -1.0f;
	float   roughMax = -1.0f;
	float   metal    = 0.0f;
	float   envAmount = 0.0f;
	float   envNoMask = 0.04f;
	uint8_t matClass = 1u;
	uint8_t metalMode = 0u;
	bool    hasRule  = false;
	bool    envLive  = false;
	bool    noHighlightGlobal = false;
	bool    rmaosOn = false;
	bool    rmaosMetalFromMap = true;
	float   rmaosAoStrength = 0.8f;
	bool    replaceAuthored = false;
	MaterialResolver::GlobalSettings   globals  = {};
	MaterialResolver::ResolvedMaterial resolved = {};
};
using MaterialResolveFn = void(*)(const char* diffPath, uint32_t flags, float envMapScale, bool hasEnvMask, float specPower, bool isEmissive, OuterMatResolved& out);

namespace detail {

	struct TexEntry {
		bool                    requested = false;
		bool                    ready     = false;
		bool                    failed    = false;
		uint8_t                 retries   = 0;
		uint8_t                 bindlessRetries = 0;
		uint8_t                 alphaCutoffU8 = 0;
		uint32_t                maxDim    = 1024u;
		uint64_t                reqId     = 0;
		uint64_t                submitMs  = 0;
		ID3D9NvrExtSharedImage* image     = nullptr;
		uint64_t                remoteId  = 0;
		uint64_t                vramBytes = 0;
		UINT                    slot      = 0;
		std::string             path;
		std::string             cacheKey;
	};

	struct CellInst {
		uint32_t firstIndex;
		uint32_t indexCount;
		int32_t  vertexOffset;
		uint32_t flags;
		float    pos[3];
		float    rot[3];
		float    scale;
		float    rotScale[9];
		float    boundRadius;
		float    alphaRef;
		float    bmin[3];
		float    bmax[3];
		float    worldOffMin[3];
		float    worldOffMax[3];
		float    emit[3];
		float    specPower;
		float    envMapScale;
		int16_t  diffTexId; // -1 = none
		int16_t  normTexId; // -1 = none
		int16_t  glowTexId; // -1 = none (terrain splat: diff1)
		int16_t  extraTexId[5]; // objects: [0]=_rmaos, [1]=_m envMask; terrain: diff2, diff3, norm1, norm2, norm3
		uint32_t refFid;
		uint32_t xespParentFid;
		uint32_t xespFlags;
		bool     disabledCached;
		bool     notCastShadowCached;
	};

	struct LoadedCell {
		int32_t               cellX = 0;
		int32_t               cellY = 0;
		int32_t               distFromCam = 0;
		bool                  loadFailed = false;
		bool                  baseReadyCached = false;
		uint8_t               failedReloads = 0;
		uint64_t              nextReloadRetryMs = 0ull;
		uint64_t              readySinceMs = 0;
		uint32_t              vbSlot = NVR_OUTER_SLOT_NONE;
		uint32_t              loadedMinRadius = 0u;
		float                 bminZ = 1.0e30f;
		float                 bmaxZ = -1.0e30f;
		std::vector<CellInst> insts;
		std::vector<uint32_t> shadowInstIndices;
	};

	struct InFlightCell {
		uint64_t reqId     = 0;
		int      mode      = 0;
		int32_t  cx        = 0;
		int32_t  cy        = 0;
		uint32_t vbSlot    = NVR_OUTER_SLOT_NONE;
		uint32_t minRadius = 0u;
		uint64_t submitMs  = 0;
	};

	struct RetiredSlot {
		uint32_t slot       = NVR_OUTER_SLOT_NONE;
		uint32_t retireTick = 0;
	};

	static constexpr uint32_t kMaxInFlightCells = 8u;
	static constexpr size_t   kBulkSlotBytes    = 2u * 1024u * 1024u; // 8 * 2 MiB = 16 MiB NVR_ASSET_BULK_BYTES
	static constexpr float    kOuterFeatherWidth = 2560.0f;
	static constexpr uint64_t kReqTimeoutMs     = 30000ull;

	inline int64_t CellKey(int32_t cx, int32_t cy) {
		return ((int64_t)cx << 32) | (uint32_t)cy;
	}

	inline bool ShutdownRegistered = false;
	inline ID3D9NvrExtAsset* AssetExt = nullptr;
	inline ID3D9NvrExtBuffer* OuterVertBuf = nullptr;
	inline ID3D9NvrExtBuffer* OuterIdxBuf  = nullptr;
	inline MaterialResolveFn  MatResolver  = nullptr;

	inline TESWorldSpace* CurrentWorld = nullptr;
	inline bool           WorldScanned     = false;
	inline uint64_t       ScanReqId        = 0;
	inline uint64_t       ScanSubmitMs     = 0;
	inline uint64_t       ScanRetryAfterMs = 0;
	inline uint32_t       ScanFailCount    = 0;
	inline bool           ScanFailed       = false;
	inline InFlightCell   InFlightCells[kMaxInFlightCells] = {};

	inline bool    HasPrevGrid       = false;
	inline int32_t LastGridX = 0, LastGridY = 0, LastRIn = 2, LastROut = 4;
	inline int32_t LastROutObj = 4, LastROutTree = 4, LastROutGrass = 3;
	inline int32_t ActiveMaxObjRing = 2, ActiveMaxTerRing = 2;
	inline float   SmoothObjRadius = 0.0f;
	inline float   SmoothTerRadius = 0.0f;
	inline uint64_t LastTickMs = 0;
	inline uint32_t OuterCellGeneration = 0;

	struct PendingCell {
		LoadedCell data;
		uint64_t   queuedMs = 0;
	};
	struct HandoffEntry {
		int64_t  cellKey = 0;
		uint32_t lastSeenTick = 0;
	};
	inline std::unordered_map<int64_t, LoadedCell>  Cells;
	inline std::unordered_map<int64_t, PendingCell> PendingCells;
	inline std::unordered_map<int64_t, LoadedCell>  TerrainCells;
	inline std::unordered_map<int64_t, LoadedCell>  GrassCells;
	inline std::unordered_map<int64_t, uint64_t>    InnerReadyMs;
	inline std::unordered_map<int64_t, uint64_t>    InnerLandReadyMs;
	struct FlatU32Set {
		std::vector<uint32_t> slots;
		size_t mask = 0;
		size_t count = 0;

		static __forceinline uint32_t Hash(uint32_t k) {
			k ^= k >> 16;
			k *= 0x7feb352du;
			k ^= k >> 15;
			k *= 0x846ca68bu;
			k ^= k >> 16;
			return k;
		}
		void clear() {
			if (count) {
				std::fill(slots.begin(), slots.end(), 0u);
				count = 0;
			}
		}
		void grow(size_t newCap) {
			std::vector<uint32_t> next(newCap, 0u);
			const size_t newMask = newCap - 1;
			for (uint32_t k : slots) {
				if (!k) continue;
				size_t i = Hash(k) & newMask;
				while (next[i]) i = (i + 1) & newMask;
				next[i] = k;
			}
			slots.swap(next);
			mask = newMask;
		}
		void insert(uint32_t k) {
			if (!k) return;
			if (slots.empty()) grow(256u);
			else if ((count + 1) * 2 > slots.size()) grow(slots.size() * 2);
			size_t i = Hash(k) & mask;
			while (slots[i]) {
				if (slots[i] == k) return;
				i = (i + 1) & mask;
			}
			slots[i] = k;
			count++;
		}
		__forceinline bool contains(uint32_t k) const {
			if (!count || !k) return false;
			size_t i = Hash(k) & mask;
			for (;;) {
				const uint32_t cur = slots[i];
				if (cur == k) return true;
				if (!cur) return false;
				i = (i + 1) & mask;
			}
		}
	};
	inline FlatU32Set                               OuterCoveredRefs;
	inline std::unordered_set<uint32_t>             NearRefsSeen;
	inline std::unordered_map<uint32_t, HandoffEntry> HandedOffRefs;
	inline bool                                    OuterCoveredDirty = true;
	inline std::unordered_map<std::string, int32_t> TexPathToId;
	inline std::vector<TexEntry>                    Textures;
	inline uint64_t                                 LiveTexVramBytes = 0;
	inline bool                                     LoggedVramBudgetCap = false;
	inline std::vector<int32_t>                     PendingTexIds;
	inline std::vector<int32_t>                     RetryTexIds;
	inline std::vector<int32_t>                     PendingRebindTexIds;
	inline std::vector<int32_t>                     FreeTexIds;
	inline std::vector<uint32_t>                    FreeTerrainSlots;
	inline std::vector<uint32_t>                    FreeGrassSlots;
	inline std::vector<RetiredSlot>                 RetiredTerrainSlots;
	inline std::vector<RetiredSlot>                 RetiredGrassSlots;
	struct DeferredTexRelease {
		UINT                    slot       = 0u;
		ID3D9NvrExtSharedImage* image      = nullptr;
		uint64_t                remoteId   = 0;
		uint32_t                retireTick = 0;
	};
	inline std::vector<DeferredTexRelease>          DeferredTexReleases;
	static constexpr uint32_t                       kTexGpuReleaseDelayTicks = 10u;
	inline uint32_t                                 TickCounter = 0;

	inline void QueueTexRelease(UINT slot, ID3D9NvrExtSharedImage* img, uint64_t remoteId, bool immediate = false) {
		if (slot == 0u && !img && !remoteId) return;
		if (immediate) {
			if (slot != 0u && AssetExt) AssetExt->UnregisterBindlessSlot(slot);
			if (img) img->Release();
			if (remoteId && AssetBank::IsReady()) AssetBank::ReleaseRemoteResource(remoteId);
			return;
		}
		DeferredTexReleases.push_back({ slot, img, remoteId, TickCounter + kTexGpuReleaseDelayTicks });
	}

	inline void DrainDeferredTexReleases(bool forceAll = false) {
		for (size_t i = 0; i < DeferredTexReleases.size(); ) {
			if (forceAll || (int32_t)(TickCounter - DeferredTexReleases[i].retireTick) >= 0) {
				const DeferredTexRelease r = DeferredTexReleases[i];
				DeferredTexReleases[i] = DeferredTexReleases.back();
				DeferredTexReleases.pop_back();
				if (r.slot != 0u && AssetExt) AssetExt->UnregisterBindlessSlot(r.slot);
				if (r.image) r.image->Release();
				if (r.remoteId && AssetBank::IsReady()) AssetBank::ReleaseRemoteResource(r.remoteId);
			} else {
				i++;
			}
		}
	}
	inline std::unordered_map<uint64_t, OuterMatResolved> MatCache;
	inline std::vector<std::pair<int64_t, int32_t>> ActiveOuterKeys;
	inline std::vector<std::pair<int64_t, int32_t>> ActiveTerrainKeys;
	inline std::vector<std::pair<int64_t, int32_t>> ActiveGrassKeys;

	inline bool    LoggedFirstRender = false;
	inline bool    LoggedFirstGrass  = false;
	inline bool    LoggedFirstBush   = false;
	inline bool    LoggedFirstShadow = false;
	inline bool    LoggedFirstWater  = false;
	inline bool    LoggedVramTexCap  = false;
	inline uint64_t BindlessRetryHoldUntilMs = 0ull;
	inline bool     NeedBindlessRebind       = false;
	inline uint32_t OuterGridMoveGeneration  = 0u;
	inline uint32_t OuterCasterGeneration    = 0u;
	inline int32_t LoggedObjRingMax  = 0;
	inline int32_t LoggedTerRingMax  = 0;

	inline double   OuterAnchor[3]      = {};
	inline bool     HasOuterAnchor      = false;
	inline bool     StaticInstsDirty    = true;
	inline bool     StaticTexDirty      = false;
	inline uint64_t LastStaticRebuildMs = 0ull;
	inline uint32_t StaticInstCount     = 0u;
	inline bool     HasInnerTerTail     = false;
	inline bool     HasInnerObjTail     = false;
	inline bool     HasFadingGrass      = false;
	inline bool     LastSmoothTerActive = false;
	inline bool     LastSmoothObjActive = false;
	inline float    LastShadowGenTerR   = 0.0f;
	inline float    LastShadowGenObjR   = 0.0f;
	inline uint32_t LastMatSettingsRev  = 0xFFFFFFFFu;
	inline uint32_t LastMatRev          = 0u;
	inline uint32_t DisabledPollCursor  = 0u;

	inline void ResetSlotPools() {
		FreeTerrainSlots.clear();
		FreeTerrainSlots.reserve(NVR_OUTER_TERRAIN_SLOTS);
		for (uint32_t s = NVR_OUTER_TERRAIN_SLOTS; s > 0u; s--)
			FreeTerrainSlots.push_back(s - 1u);
		FreeGrassSlots.clear();
		FreeGrassSlots.reserve(NVR_OUTER_GRASS_SLOTS);
		for (uint32_t s = NVR_OUTER_GRASS_SLOTS; s > 0u; s--)
			FreeGrassSlots.push_back(s - 1u);
		RetiredTerrainSlots.clear();
		RetiredGrassSlots.clear();
	}

	inline void EulerXYZ(float rx, float ry, float rz, float m[3][3]) {
		const float cx = cosf(rx), sx = sinf(rx);
		const float cy = cosf(ry), sy = sinf(ry);
		const float cz = cosf(rz), sz = sinf(rz);
		m[0][0] = cy * cz;                 m[0][1] = cy * sz;                 m[0][2] = -sy;
		m[1][0] = sx * sy * cz - cx * sz;  m[1][1] = sx * sy * sz + cx * cz;  m[1][2] = sx * cy;
		m[2][0] = cx * sy * cz + sx * sz;  m[2][1] = cx * sy * sz - sx * cz;  m[2][2] = cx * cy;
	}

	inline int ReadOuterGridSetting() {
		if (!TheSettingManager) return 11;
		static UInt32 sRev = 0xFFFFFFFFu;
		static int sVal = 11;
		const UInt32 rev = TheSettingManager->SettingsRevision;
		if (sRev != rev) {
			sRev = rev;
			SettingManager::Configuration::ConfigNode node;
			if (!TheSettingManager->Config.FillNode(&node, "Main.Main.Performance", "GpuDrivenWorldOuterRing"))
				sVal = 11;
			else if (node.IntValue <= 0)
				sVal = 0;
			else
				sVal = std::clamp(node.IntValue, 7, 33) | 1; // keep odd (7..33) with two-tier distance streaming
		}
		return sVal;
	}

	inline uint32_t ReadOuterTexMaxSetting() {
		uint32_t maxDim = 1024u;
		SettingManager::Configuration::ConfigNode node;
		if (TheSettingManager && TheSettingManager->Config.FillNode(&node, "Main.Main.Performance", "GpuDrivenWorldOuterTexMax"))
			maxDim = (uint32_t)std::clamp(node.IntValue, 256, 2048);
		const uint32_t vramMB = AssetBank::GetDeviceLocalVramMB();
		if (vramMB > 0u && vramMB <= 8704u && maxDim > 512u) {
			if (!LoggedVramTexCap) {
				LoggedVramTexCap = true;
				Logger::Log("UNOFFICIAL OuterRingLod: GPU VRAM=%u MB (<=8.5 GB) - capping outer textures to 512px (config=%u) to stay within VRAM budget & 32-bit VA",
					vramMB, maxDim);
			}
			maxDim = 512u;
		}
		const AssetBank::VramGovernorState gov = AssetBank::GetVramGovernor();
		if (gov.valid) {
			if (gov.pressure >= AssetBank::VramPressure::OverBudget && maxDim > 256u)
				maxDim = 256u;
			else if (gov.pressure >= AssetBank::VramPressure::Elevated && maxDim > 512u)
				maxDim = 512u;
		}
		return maxDim;
	}

	inline int ReadOuterTerrainGridSetting() {
		const int master = ReadOuterGridSetting();
		if (master < 7) return 0;
		return (std::min)(master + 4, 37) | 1; // terrain extends +4 cells beyond statics (max 37x37)
	}

	inline uint32_t ReadOuterTerrainTexMaxSetting() {
		return ReadOuterTexMaxSetting();
	}

	inline int ReadOuterTreeGridSetting() {
		return ReadOuterGridSetting();
	}

	inline int ReadOuterGrassGridSetting() {
		if (!TheSettingManager) return 7;
		static UInt32 sRev = 0xFFFFFFFFu;
		static uint32_t sVram = 0xFFFFFFFFu;
		static int sVal = 7;
		const UInt32 rev = TheSettingManager->SettingsRevision;
		const uint32_t vramMB = AssetBank::GetDeviceLocalVramMB();
		if (sRev != rev || sVram != vramMB) {
			sRev = rev;
			sVram = vramMB;
			SettingManager::Configuration::ConfigNode node;
			if (!TheSettingManager->Config.FillNode(&node, "Main.Main.Performance", "GpuDrivenWorldOuterGrassRing"))
				sVal = 7;
			else if (node.IntValue <= 0)
				sVal = 0;
			else {
				const int maxGrass = (vramMB > 0u && vramMB <= 8704u) ? 17 : 21;
				sVal = std::clamp(node.IntValue, 5, maxGrass) | 1; // keep odd (5..17/21) for outer grass & bushes
			}
		}
		return sVal;
	}

	inline bool IsCellBaseReady(const LoadedCell& lc, bool isTerrain = false, bool strict = false) {
		if (lc.loadFailed) return false;
		if (lc.insts.empty()) return true; // empty cell / world border never blocks a ring
		uint32_t total = 0, ready = 0;
		auto checkTex = [&](int32_t tid) {
			if (tid < 0 || (size_t)tid >= Textures.size()) return;
			total++;
			const TexEntry& te = Textures[tid];
			if (te.ready || te.failed) ready++;
		};
		for (const CellInst& ci : lc.insts) {
			checkTex(ci.diffTexId);
			checkTex(ci.normTexId);
			if (isTerrain) {
				checkTex(ci.glowTexId);
				for (int e = 0; e < 5; e++) checkTex(ci.extraTexId[e]);
			} else {
				checkTex(ci.extraTexId[0]); // _rmaos when present
			}
		}
		if (isTerrain || strict) return total == 0 || ready == total; // terrain & handoff ring: strict 100%
		return total == 0 || ready == total || (total >= 20u && (total - ready) <= 2u);
	}

	inline bool IsCellBaseReadyCached(LoadedCell& lc, bool isTerrain = false, bool strict = false) {
		if (lc.baseReadyCached) return true;
		if (IsCellBaseReady(lc, isTerrain, true)) {
			lc.baseReadyCached = true;
			return true;
		}
		if (strict) return false;
		return IsCellBaseReady(lc, isTerrain, false);
	}

	inline void ClearWorldResources(bool keepBuffers) {
		const uint64_t drainDeadline = GetTickCount64() + 250ull;
		for (uint32_t s = 0; s < kMaxInFlightCells; s++) {
			if (!InFlightCells[s].reqId) continue;
			AssetBank::CompletionItem tmp = {};
			const uint64_t now = GetTickCount64();
			const DWORD waitMs = (drainDeadline > now) ? (DWORD)(drainDeadline - now) : 0u;
			if (waitMs > 0u && AssetBank::WaitForRequest(InFlightCells[s].reqId, tmp, waitMs))
				AssetBank::ReleaseCompletionItem(tmp);
			else
				AssetBank::CancelRequest(InFlightCells[s].reqId);
			InFlightCells[s] = {};
		}
		if (ScanReqId) {
			AssetBank::CompletionItem tmp = {};
			const uint64_t now = GetTickCount64();
			const DWORD waitMs = (drainDeadline > now) ? (DWORD)(drainDeadline - now) : 0u;
			if (waitMs > 0u && AssetBank::WaitForRequest(ScanReqId, tmp, waitMs))
				AssetBank::ReleaseCompletionItem(tmp);
			else
				AssetBank::CancelRequest(ScanReqId);
			ScanReqId = 0;
		}
		if (keepBuffers && AssetBank::IsReady() && !Cells.empty()) {
			NvrAssetRequest resetReq = {};
			resetReq.op    = NVR_ASSET_OP_EVICT_OUTER_CELL;
			resetReq.flags = 1u;
			AssetBank::SubmitRequest(resetReq);
		}
		Cells.clear();
		PendingCells.clear();
		TerrainCells.clear();
		GrassCells.clear();
		InnerReadyMs.clear();
		InnerLandReadyMs.clear();
		OuterCoveredRefs.clear();
		NearRefsSeen.clear();
		HandedOffRefs.clear();
		OuterCoveredDirty = true;
		ActiveOuterKeys.clear();
		ActiveTerrainKeys.clear();
		ActiveGrassKeys.clear();
		ActiveMaxObjRing = 2;
		ActiveMaxTerRing = 2;
		SmoothObjRadius  = 0.0f;
		SmoothTerRadius  = 0.0f;
		HasPrevGrid      = false;
		OuterCellGeneration++;
		OuterGridMoveGeneration++;
		OuterCasterGeneration++;
		BindlessRetryHoldUntilMs = 0ull;
		NeedBindlessRebind       = false;
		WorldScanned     = false;
		ScanReqId        = 0;
		ScanSubmitMs     = 0;
		ScanRetryAfterMs = 0;
		ScanFailCount    = 0;
		ScanFailed       = false;
		LoggedFirstRender = false;
		LoggedFirstGrass  = false;
		LoggedFirstBush   = false;
		LoggedFirstShadow = false;
		LoggedFirstWater  = false;
		LoggedObjRingMax  = 0;
		LoggedTerRingMax  = 0;
		LoggedVramBudgetCap = false;
		LiveTexVramBytes  = 0;
		HasOuterAnchor    = false;
		StaticInstsDirty  = true;
		StaticTexDirty    = false;
		LastStaticRebuildMs = 0ull;
		StaticInstCount   = 0u;
		HasInnerTerTail   = false;
		HasInnerObjTail   = false;
		HasFadingGrass    = false;
		LastSmoothTerActive = false;
		LastSmoothObjActive = false;
		LastShadowGenTerR   = 0.0f;
		LastShadowGenObjR   = 0.0f;
		DisabledPollCursor = 0u;

		for (int32_t pid : PendingTexIds) {
			if (pid >= 0 && (size_t)pid < Textures.size() && Textures[pid].reqId)
				AssetBank::CancelRequest(Textures[pid].reqId);
		}
		for (TexEntry& te : Textures) {
			QueueTexRelease(te.slot, te.image, te.remoteId, !keepBuffers);
		}
		if (!keepBuffers) {
			DrainDeferredTexReleases(true);
		}
		Textures.clear();
		TexPathToId.clear();
		PendingTexIds.clear();
		RetryTexIds.clear();
		PendingRebindTexIds.clear();
		FreeTexIds.clear();
		MatCache.clear();
		ResetSlotPools();

		if (!keepBuffers) {
			if (OuterVertBuf) { OuterVertBuf->Release(); OuterVertBuf = nullptr; }
			if (OuterIdxBuf)  { OuterIdxBuf->Release();  OuterIdxBuf  = nullptr; }
			CurrentWorld = nullptr;
		}
	}

	inline int32_t InternTexPath(const std::string& path, uint32_t maxDim, uint8_t alphaCutoffU8 = 0u) {
		if (path.empty()) return -1;
		std::string key = path;
		if (alphaCutoffU8 > 0u) {
			key.append("#a");
			key.append(std::to_string((unsigned)alphaCutoffU8));
		}
		auto it = TexPathToId.find(key);
		if (it != TexPathToId.end()) return it->second;
		int32_t id = -1;
		if (!FreeTexIds.empty()) {
			id = FreeTexIds.back();
			FreeTexIds.pop_back();
			Textures[id] = TexEntry{};
		} else {
			id = (int32_t)Textures.size();
			Textures.emplace_back();
		}
		TexPathToId.emplace(key, id);
		Textures[id].maxDim        = maxDim;
		Textures[id].alphaCutoffU8 = alphaCutoffU8;
		Textures[id].path          = path;
		Textures[id].cacheKey      = std::move(key);
		// Request async via AssetBank with HIGH PRIORITY ahead of TextureOffload
		NvrAssetRequest req = {};
		req.op     = NVR_ASSET_OP_LOAD_TEXTURE;
		req.flags  = NVR_ASSET_TEX_ALLOW_BSA | NVR_ASSET_TEX_PREFER_LOOSE | NVR_ASSET_TEX_HIGH_PRIORITY | NVR_ASSET_TEX_POOL_WORLD;
		if (alphaCutoffU8 > 0u) {
			req.flags |= NVR_ASSET_TEX_ALPHA_MIPS;
			req.extra  = (uint32_t)alphaCutoffU8;
		}
		req.maxDim = maxDim;
		strncpy_s(req.relPath, sizeof(req.relPath), path.c_str(), _TRUNCATE);
		const uint64_t reqId = AssetBank::SubmitRequest(req);
		if (reqId) {
			Textures[id].requested = true;
			Textures[id].reqId     = reqId;
			Textures[id].submitMs  = GetTickCount64();
			PendingTexIds.push_back(id);
		} else {
			RetryTexIds.push_back(id);
		}
		return id;
	}

	inline void DrainPendingTextures(bool* outBindlessFull = nullptr) {
		const uint64_t nowMs = GetTickCount64();
		if (AssetExt && nowMs >= BindlessRetryHoldUntilMs) {
			for (size_t i = 0; i < RetryTexIds.size(); ) {
				const int32_t id = RetryTexIds[i];
				TexEntry& te = Textures[id];
				NvrAssetRequest req = {};
				req.op     = NVR_ASSET_OP_LOAD_TEXTURE;
				req.flags  = NVR_ASSET_TEX_ALLOW_BSA | NVR_ASSET_TEX_PREFER_LOOSE | NVR_ASSET_TEX_HIGH_PRIORITY | NVR_ASSET_TEX_POOL_WORLD;
				if (te.alphaCutoffU8 > 0u) {
					req.flags |= NVR_ASSET_TEX_ALPHA_MIPS;
					req.extra  = (uint32_t)te.alphaCutoffU8;
				}
				req.maxDim = te.maxDim;
				strncpy_s(req.relPath, sizeof(req.relPath), te.path.c_str(), _TRUNCATE);
				const uint64_t reqId = AssetBank::SubmitRequest(req);
				if (!reqId) break; // ring still full; retry remaining next tick
				te.requested = true;
				te.reqId     = reqId;
				te.submitMs  = nowMs;
				PendingTexIds.push_back(id);
				RetryTexIds[i] = RetryTexIds.back();
				RetryTexIds.pop_back();
			}
		}
		for (size_t i = 0; i < PendingTexIds.size(); ) {
			const int32_t id = PendingTexIds[i];
			TexEntry& te = Textures[id];
			AssetBank::CompletionItem item = {};
			if (!AssetBank::TryTakeCompletion(te.reqId, item)) {
				if (te.submitMs && (nowMs - te.submitMs) > kReqTimeoutMs && !AssetBank::HasCompletion(te.reqId)) {
					AssetBank::CancelRequest(te.reqId);
					PendingTexIds[i] = PendingTexIds.back();
					PendingTexIds.pop_back();
					te.reqId     = 0;
					te.requested = false;
					te.submitMs  = 0;
					if (++te.retries <= 2u) {
						RetryTexIds.push_back(id);
					} else {
						te.failed = true;
					}
					continue;
				}
				i++;
				continue;
			}
			PendingTexIds[i] = PendingTexIds.back();
			PendingTexIds.pop_back();
			te.reqId    = 0;
			te.submitMs = 0;

			if (item.comp.status == 0 && item.image) {
				UINT slot = 0;
				const HRESULT hrReg = AssetExt ? AssetExt->RegisterSharedImage(item.image, FALSE, &slot) : E_FAIL;
				if (SUCCEEDED(hrReg) && slot != 0u) {
					te.image     = item.image;
					te.remoteId  = item.comp.resourceId;
					te.vramBytes = item.comp.allocationSize;
					te.slot      = slot;
					te.ready     = true;
					te.retries   = 0;
					te.bindlessRetries = 0;
					LiveTexVramBytes += te.vramBytes;
					StaticTexDirty = true;
				} else {
					item.image->Release();
					if (item.comp.resourceId) AssetBank::ReleaseRemoteResource(item.comp.resourceId);
					if (hrReg == D3DERR_OUTOFVIDEOMEMORY || !AssetExt) {
						if (hrReg == D3DERR_OUTOFVIDEOMEMORY) {
							if (outBindlessFull) *outBindlessFull = true;
							const uint8_t shift = (te.bindlessRetries < 3u) ? te.bindlessRetries : 3u;
							if (te.bindlessRetries < 255u) te.bindlessRetries++;
							BindlessRetryHoldUntilMs = nowMs + (1000ull << shift);
							te.requested = false;
							RetryTexIds.push_back(id);
						} else {
							te.failed = true;
						}
					} else {
						te.failed = true;
					}
				}
			} else {
				if (item.image) item.image->Release();
				if (item.comp.resourceId) AssetBank::ReleaseRemoteResource(item.comp.resourceId);
				te.failed = true;
			}
		}
	}

	inline bool EnsureOuterBuffersInitialized() {
		if (OuterVertBuf && OuterIdxBuf) return true;
		if (!AssetBank::IsReady()) return false;

		NvrAssetRequest r0 = {};
		r0.op    = NVR_ASSET_OP_INIT_OUTER_BUFFERS;
		r0.extra = 0u;
		AssetBank::CompletionItem c0 = {};
		if (!AssetBank::WaitForRequest(AssetBank::SubmitRequest(r0), c0, 2000) || c0.comp.status != 0 || !c0.buffer) {
			Logger::Log("[WARNING] UNOFFICIAL OuterRingLod: init vertex mega-buffer failed (%d: %s)", c0.comp.status, c0.comp.detail);
			return false;
		}

		NvrAssetRequest r1 = {};
		r1.op    = NVR_ASSET_OP_INIT_OUTER_BUFFERS;
		r1.extra = 1u;
		AssetBank::CompletionItem c1 = {};
		if (!AssetBank::WaitForRequest(AssetBank::SubmitRequest(r1), c1, 2000) || c1.comp.status != 0 || !c1.buffer) {
			c0.buffer->Release();
			Logger::Log("[WARNING] UNOFFICIAL OuterRingLod: init index mega-buffer failed (%d: %s)", c1.comp.status, c1.comp.detail);
			return false;
		}

		OuterVertBuf = c0.buffer;
		OuterIdxBuf  = c1.buffer;
		Logger::Log("UNOFFICIAL OuterRingLod: 64-bit mega-buffers ready (VB=%.0f MB, IB=%.0f MB, 0B 32-bit VA)",
			(double)OuterVertBuf->GetSize() / (1024.0 * 1024.0),
			(double)OuterIdxBuf->GetSize() / (1024.0 * 1024.0));
		return true;
	}

	inline bool StartWorldScan(TESWorldSpace* world) {
		if (!world || !DataHandler || !AssetBank::GetBulkPtr()) {
			Logger::Log("[WARNING] UNOFFICIAL OuterRingLod: StartWorldScan failed (missing world/DataHandler/BulkPtr)");
			return false;
		}
		ModInfo* const* table = nullptr;
		const UInt32 count = DataHandler->modList.SafeLoadedMods(table);
		if (!table || !count) {
			Logger::Log("[WARNING] UNOFFICIAL OuterRingLod: StartWorldScan failed (empty mod list)");
			return false;
		}

		std::string pluginList;
		std::string worldFile;
		char modName[0x105] = {};
		for (UInt32 i = 0; i < count; i++) {
			if (ModList::SafeCopyName(table[i], modName, sizeof(modName))) {
				pluginList += modName;
				pluginList += '\n';
			}
		}
		const UInt32 wModIdx = world->refID >> 24;
		if (wModIdx >= count || !ModList::SafeCopyName(table[wModIdx], modName, sizeof(modName))) {
			Logger::Log("[WARNING] UNOFFICIAL OuterRingLod: StartWorldScan failed (bad world modIdx=%u count=%u ref=%08X)",
				wModIdx, count, world->refID);
			return false;
		}
		worldFile = modName;

		if (pluginList.size() > NVR_ASSET_BULK_CTRL_BYTES ||
		    NVR_ASSET_BULK_CTRL_OFFSET + pluginList.size() > AssetBank::GetBulkBytes()) {
			Logger::Log("[WARNING] UNOFFICIAL OuterRingLod: StartWorldScan failed (pluginList %u > ctrl %u / bulk %u)",
				(unsigned)pluginList.size(), (unsigned)NVR_ASSET_BULK_CTRL_BYTES, (unsigned)AssetBank::GetBulkBytes());
			return false;
		}
		memcpy(AssetBank::GetBulkPtr() + NVR_ASSET_BULK_CTRL_OFFSET, pluginList.data(), pluginList.size());

		NvrAssetRequest req = {};
		req.op         = NVR_ASSET_OP_SCAN_WORLD;
		req.resourceId = NVR_ASSET_BULK_CTRL_OFFSET;
		req.size       = pluginList.size();
		req.extra      = world->refID & 0x00FFFFFFu;
		strncpy_s(req.relPath, sizeof(req.relPath), worldFile.c_str(), _TRUNCATE);
		ScanReqId = AssetBank::SubmitRequestBlocking(req, 2000);
		if (!ScanReqId) {
			Logger::Log("[WARNING] UNOFFICIAL OuterRingLod: StartWorldScan failed (AssetBank reqRing busy/unavailable for %s %06X)",
				worldFile.c_str(), req.extra);
			return false;
		}
		ScanSubmitMs = GetTickCount64();
		return true;
	}

	inline bool RefreshCellDisabled(LoadedCell& cell) {
		bool changed = false;
		const bool rebuildShadowIdx = cell.shadowInstIndices.empty() && !cell.insts.empty();
		if (rebuildShadowIdx) cell.shadowInstIndices.reserve(cell.insts.size());
		bool needShadowUpdate = rebuildShadowIdx;
		for (size_t idx = 0; idx < cell.insts.size(); idx++) {
			CellInst& ci = cell.insts[idx];
			bool dis = false, noSh = false;
			if (ci.refFid) {
				TESForm* ref = CdeclCall<TESForm*>(0x4839C0, ci.refFid);
				if (ref) {
					if (ref->flags & 0x800u) dis = true;
					if (ref->flags & 0x200u) noSh = true;
				}
			}
			if (!dis && ci.xespParentFid) {
				TESForm* par = CdeclCall<TESForm*>(0x4839C0, ci.xespParentFid);
				if (par) {
					const bool parDisabled = (par->flags & 0x800u) != 0;
					const bool opposite    = (ci.xespFlags & 1u) != 0;
					if (parDisabled != opposite) dis = true;
				}
			}
			if (ci.disabledCached != dis) {
				ci.disabledCached = dis;
				changed = true;
				needShadowUpdate = true;
			}
			if (ci.notCastShadowCached != noSh) {
				ci.notCastShadowCached = noSh;
				needShadowUpdate = true;
			}
			if (rebuildShadowIdx && !ci.disabledCached && !ci.notCastShadowCached &&
			    (ci.flags & 0x00080000u) == 0u && (ci.flags & 0x00020000u) == 0u) {
				cell.shadowInstIndices.push_back((uint32_t)idx);
			}
		}
		if (needShadowUpdate && !rebuildShadowIdx) {
			cell.shadowInstIndices.clear();
			for (size_t idx = 0; idx < cell.insts.size(); idx++) {
				const CellInst& ci = cell.insts[idx];
				if (!ci.disabledCached && !ci.notCastShadowCached &&
				    (ci.flags & 0x00080000u) == 0u && (ci.flags & 0x00020000u) == 0u) {
					cell.shadowInstIndices.push_back((uint32_t)idx);
				}
			}
		}
		return changed;
	}

} // namespace detail

	inline void SetMaterialResolver(MaterialResolveFn fn) { detail::MatResolver = fn; }

	inline void Shutdown() {
		detail::ClearWorldResources(false);
		detail::AssetExt = nullptr;
	}

	inline void OnDisabled() {
		detail::SmoothObjRadius   = 0.0f;
		detail::SmoothTerRadius   = 0.0f;
		detail::LastShadowGenObjR = 0.0f;
		detail::LastShadowGenTerR = 0.0f;
		detail::OuterCellGeneration++;
		detail::OuterCasterGeneration++;
		// (2026-12-09 audit) give back the ring's textures, cells and buffers while the GPU-driven world is off; nothing else
		// frees them until it comes back on. ResetPools on re-enable registers everything again.
		detail::ClearWorldResources(true);
		detail::CurrentWorld = nullptr;
	}

	inline void OnReenabled() {
		detail::ScanFailed       = false;
		detail::ScanFailCount    = 0;
		detail::ScanRetryAfterMs = 0;
		detail::LoggedObjRingMax = 0;
		detail::LoggedTerRingMax = 0;
		detail::OuterCellGeneration++;
		detail::OuterCasterGeneration++;
	}

	inline void OnWorldSpaceChanging(TESWorldSpace* nextWorld) {
		if (nextWorld && detail::CurrentWorld && nextWorld != detail::CurrentWorld) {
			detail::ClearWorldResources(true);
			detail::CurrentWorld = nextWorld;
		}
	}

	// Keep in-flight completions drained while paused/disabled or indoors so AssetBank never reaps them after 60s.
	inline void PollIdle() {
		if (!AssetBank::IsReady()) return;
		const uint64_t nowMs = GetTickCount64();
		if (!detail::WorldScanned && detail::ScanReqId) {
			AssetBank::CompletionItem sc = {};
			if (AssetBank::TryTakeCompletion(detail::ScanReqId, sc)) {
				detail::ScanReqId = 0;
				detail::ScanSubmitMs = 0;
				if (sc.comp.status == 0) {
					detail::WorldScanned     = true;
					detail::ScanFailed       = false;
					detail::ScanFailCount    = 0;
					Logger::Log("UNOFFICIAL OuterRingLod: catalog scanned (%s)", sc.comp.detail);
				} else {
					detail::ScanFailed       = true;
					detail::ScanFailCount++;
					detail::ScanRetryAfterMs = nowMs + 2000ull;
				}
			} else if (detail::ScanSubmitMs && (nowMs - detail::ScanSubmitMs) > detail::kReqTimeoutMs && !AssetBank::HasCompletion(detail::ScanReqId)) {
				AssetBank::CancelRequest(detail::ScanReqId);
				detail::ScanReqId        = 0;
				detail::ScanSubmitMs     = 0;
				detail::ScanFailed       = true;
				detail::ScanFailCount++;
				detail::ScanRetryAfterMs = nowMs + 2000ull;
			}
		}
		for (uint32_t slot = 0; slot < detail::kMaxInFlightCells; slot++) {
			detail::InFlightCell& slotSt = detail::InFlightCells[slot];
			if (!slotSt.reqId) continue;
			AssetBank::CompletionItem cc = {};
			const bool got = AssetBank::TryTakeCompletion(slotSt.reqId, cc);
			const bool timedOut = !got && slotSt.submitMs && (nowMs - slotSt.submitMs) > detail::kReqTimeoutMs && !AssetBank::HasCompletion(slotSt.reqId);
			if (!got && !timedOut) continue;
			if (got) {
				if (slotSt.mode == 0 && cc.comp.status == 0 &&
				    detail::Cells.find(detail::CellKey(slotSt.cx, slotSt.cy)) == detail::Cells.end()) {
					NvrAssetRequest evReq = {};
					evReq.op         = NVR_ASSET_OP_EVICT_OUTER_CELL;
					evReq.minMip     = (uint32_t)slotSt.cx;
					evReq.maxDim     = (uint32_t)slotSt.cy;
					evReq.resourceId = slotSt.reqId;
					AssetBank::SubmitRequest(evReq);
				}
				AssetBank::ReleaseCompletionItem(cc);
			} else {
				if (slotSt.mode == 0) {
					NvrAssetRequest evReq = {};
					evReq.op         = NVR_ASSET_OP_EVICT_OUTER_CELL;
					evReq.minMip     = (uint32_t)slotSt.cx;
					evReq.maxDim     = (uint32_t)slotSt.cy;
					evReq.resourceId = slotSt.reqId;
					AssetBank::SubmitRequest(evReq);
				}
				AssetBank::CancelRequest(slotSt.reqId);
			}
			if (slotSt.mode == 1 && slotSt.vbSlot != NVR_OUTER_SLOT_NONE)
				detail::FreeTerrainSlots.push_back(slotSt.vbSlot);
			else if (slotSt.mode == 2 && slotSt.vbSlot != NVR_OUTER_SLOT_NONE)
				detail::FreeGrassSlots.push_back(slotSt.vbSlot);
			slotSt = {};
		}
		if (!detail::PendingTexIds.empty()) {
			detail::DrainPendingTextures();
		}
		if (!detail::DeferredTexReleases.empty()) {
			detail::TickCounter++;
			detail::DrainDeferredTexReleases(false);
		}
	}

	namespace detail {
		inline void RebindBindlessTextures() {
			NeedBindlessRebind = false;
			PendingRebindTexIds.clear();
			if (!AssetExt) return;
			for (size_t id = 0; id < Textures.size(); id++) {
				TexEntry& te = Textures[id];
				te.bindlessRetries = 0u;
				if (te.ready && te.image) {
					UINT newSlot = 0;
					const HRESULT hr = AssetExt->RegisterSharedImage(te.image, FALSE, &newSlot);
					if (SUCCEEDED(hr) && newSlot != 0u) {
						te.slot = newSlot;
					} else {
						te.slot = 0u;
						if (hr == D3DERR_OUTOFVIDEOMEMORY) {
							PendingRebindTexIds.push_back((int32_t)id);
							BindlessRetryHoldUntilMs = GetTickCount64() + 1000ull;
						} else {
							te.ready     = false;
							te.requested = false;
							te.reqId     = 0;
							te.submitMs  = 0;
							QueueTexRelease(0u, te.image, te.remoteId, false);
							te.image     = nullptr;
							te.remoteId  = 0;
							LiveTexVramBytes = (LiveTexVramBytes >= te.vramBytes) ? (LiveTexVramBytes - te.vramBytes) : 0ull;
							te.vramBytes = 0;
							te.failed = true;
						}
					}
				} else {
					te.slot = 0u;
				}
			}
		}
	} // namespace detail

	// Called right after GpuDrivenWorld::ResetPools() clears DXVK's bindless texture table
	// (e.g. entering/leaving an interior cell) so existing 64-bit shared images get fresh slots.
	// When deferRebind is true (indoors), skip immediate exterior slot registration until exterior Tick resumes.
	inline void OnBindlessReset(bool deferRebind = false) {
		// Old bindless slot indices were already wiped by sBindless->ResetTextures(); clear them so deferred
		// drains never unregister a newly allocated slot, while still keeping shared images alive for in-flight GPU work.
		for (detail::DeferredTexRelease& r : detail::DeferredTexReleases) r.slot = 0u;
		if (!detail::AssetExt) return;
		detail::StaticInstsDirty = true;
		detail::OuterCellGeneration++;
		detail::OuterCasterGeneration++;
		detail::BindlessRetryHoldUntilMs = 0ull;
		for (auto& kv : detail::Cells) kv.second.baseReadyCached = false;
		for (auto& kv : detail::TerrainCells) kv.second.baseReadyCached = false;
		for (auto& kv : detail::PendingCells) kv.second.data.baseReadyCached = false;
		if (deferRebind) {
			detail::NeedBindlessRebind = true;
			for (detail::TexEntry& te : detail::Textures) {
				te.bindlessRetries = 0u;
				te.slot = 0u;
			}
			return;
		}
		detail::RebindBindlessTextures();
	}

	inline ID3D9NvrExtBuffer* GetVertexBuffer() { return detail::OuterVertBuf; }
	inline ID3D9NvrExtBuffer* GetIndexBuffer()  { return detail::OuterIdxBuf; }

	inline bool IsRefCoveredByOuter(uint32_t refFid) {
		return detail::OuterCoveredRefs.contains(refFid);
	}

	inline void NotifyNearRefDrawn(uint32_t refFid) {
		if (refFid != 0u) detail::NearRefsSeen.insert(refFid);
	}

	inline bool HasRenderableData() {
		return detail::OuterVertBuf && detail::OuterIdxBuf
			&& detail::WorldScanned && !detail::NeedBindlessRebind
			&& (!detail::Cells.empty() || !detail::TerrainCells.empty() || !detail::GrassCells.empty())
			&& (detail::ReadOuterGridSetting() >= 7 || detail::ReadOuterTerrainGridSetting() >= 9 ||
			    detail::ReadOuterTreeGridSetting() >= 7 || detail::ReadOuterGrassGridSetting() >= 5);
	}

	inline bool IsGrassActive() {
		return HasRenderableData()
			&& detail::ReadOuterGrassGridSetting() >= 5
			&& detail::LastROutGrass >= detail::LastRIn
			&& !detail::ActiveGrassKeys.empty()
			&& !detail::GrassCells.empty();
	}

	inline void Tick(IDirect3DDevice9* dev, ID3D9NvrExtAsset* asset, bool* outBindlessFull = nullptr) {
		(void)dev;
		if (asset) detail::AssetExt = asset;
		if (!detail::DeferredTexReleases.empty()) {
			detail::TickCounter++;
			detail::DrainDeferredTexReleases(false);
		}
		const int objGridTarget   = detail::ReadOuterGridSetting();
		const int terGridTarget   = detail::ReadOuterTerrainGridSetting();
		const int treeGridTarget  = detail::ReadOuterTreeGridSetting();
		const int grassGridTarget = detail::ReadOuterGrassGridSetting();
		if ((objGridTarget < 7 && terGridTarget < 9 && treeGridTarget < 7 && grassGridTarget < 5) || !AssetBank::IsReady() || !asset) {
			detail::SmoothObjRadius = 0.0f;
			detail::SmoothTerRadius = 0.0f;
			return;
		}
		if (!detail::ShutdownRegistered) {
			detail::ShutdownRegistered = true;
			AssetBank::RegisterShutdownCallback(Shutdown);
		}

		TESWorldSpace* world = Player ? Player->GetWorldSpace() : nullptr;
		if (!world || !Tes || !Tes->gridCellArray || Tes->gridCellArray->size < 3u) {
			detail::SmoothObjRadius = 0.0f;
			detail::SmoothTerRadius = 0.0f;
			detail::ActiveOuterKeys.clear();
			detail::ActiveTerrainKeys.clear();
			detail::ActiveGrassKeys.clear();
			return;
		}

		if (world != detail::CurrentWorld) {
			detail::ClearWorldResources(true);
			detail::CurrentWorld = world;
		}
		if (detail::NeedBindlessRebind) {
			detail::RebindBindlessTextures();
		}
		if (!detail::WorldScanned && !detail::ScanReqId) {
			const uint64_t nowMs = GetTickCount64();
			if (detail::ScanFailed && (nowMs < detail::ScanRetryAfterMs || detail::ScanFailCount >= 5u))
				return;
			if (!detail::EnsureOuterBuffersInitialized() || !detail::StartWorldScan(world)) {
				detail::ScanFailed = true;
				detail::ScanFailCount++;
				detail::ScanRetryAfterMs = nowMs + 2000ull;
				Logger::Log("[WARNING] UNOFFICIAL OuterRingLod: world scan attempt %u failed; %s",
					detail::ScanFailCount,
					detail::ScanFailCount < 5u ? "will retry in 2s" : "giving up until world change or re-enable");
				return;
			}
			detail::ScanFailed = false;
		}

		if (!detail::WorldScanned && detail::ScanReqId) {
			AssetBank::CompletionItem sc = {};
			if (AssetBank::TryTakeCompletion(detail::ScanReqId, sc)) {
				detail::ScanReqId    = 0;
				detail::ScanSubmitMs = 0;
				if (sc.comp.status == 0) {
					detail::WorldScanned  = true;
					detail::ScanFailed    = false;
					detail::ScanFailCount = 0;
					Logger::Log("UNOFFICIAL OuterRingLod: catalog scanned (%s)", sc.comp.detail);
				} else {
					detail::ScanFailed       = true;
					detail::ScanFailCount++;
					detail::ScanRetryAfterMs = GetTickCount64() + 2000ull;
					Logger::Log("[WARNING] UNOFFICIAL OuterRingLod: world scan failed (%d: %s, attempt %u)",
						sc.comp.status, sc.comp.detail, detail::ScanFailCount);
				}
			} else if (detail::ScanSubmitMs && (GetTickCount64() - detail::ScanSubmitMs) > detail::kReqTimeoutMs && !AssetBank::HasCompletion(detail::ScanReqId)) {
				AssetBank::CancelRequest(detail::ScanReqId);
				detail::ScanReqId        = 0;
				detail::ScanSubmitMs     = 0;
				detail::ScanFailed       = true;
				detail::ScanFailCount++;
				detail::ScanRetryAfterMs = GetTickCount64() + 2000ull;
				Logger::Log("[WARNING] UNOFFICIAL OuterRingLod: world scan timed out after 30s (attempt %u)", detail::ScanFailCount);
			}
			return;
		}
		if (!detail::WorldScanned) return;

		detail::TickCounter++;
		{
			auto drainRetired = [](std::vector<detail::RetiredSlot>& retired, std::vector<uint32_t>& freeList) {
				for (size_t i = 0; i < retired.size(); ) {
					if ((uint32_t)(detail::TickCounter - retired[i].retireTick) >= 4u) {
						freeList.push_back(retired[i].slot);
						retired[i] = retired.back();
						retired.pop_back();
					} else {
						i++;
					}
				}
			};
			drainRetired(detail::RetiredTerrainSlots, detail::FreeTerrainSlots);
			drainRetired(detail::RetiredGrassSlots,   detail::FreeGrassSlots);
			detail::DrainDeferredTexReleases(false);
		}

		detail::DrainPendingTextures(outBindlessFull);
		if (!detail::PendingRebindTexIds.empty() && detail::AssetExt && GetTickCount64() >= detail::BindlessRetryHoldUntilMs) {
			uint32_t tried = 0u;
			for (size_t i = 0; i < detail::PendingRebindTexIds.size() && tried < 64u; ) {
				const int32_t id = detail::PendingRebindTexIds[i];
				if (id < 0 || (size_t)id >= detail::Textures.size() || !detail::Textures[id].ready || !detail::Textures[id].image) {
					detail::PendingRebindTexIds[i] = detail::PendingRebindTexIds.back();
					detail::PendingRebindTexIds.pop_back();
					continue;
				}
				detail::TexEntry& te = detail::Textures[id];
				UINT newSlot = 0;
				const HRESULT hr = detail::AssetExt->RegisterSharedImage(te.image, FALSE, &newSlot);
				tried++;
				if (SUCCEEDED(hr) && newSlot != 0u) {
					te.slot = newSlot;
					detail::StaticTexDirty = true;
					detail::PendingRebindTexIds[i] = detail::PendingRebindTexIds.back();
					detail::PendingRebindTexIds.pop_back();
				} else if (hr == D3DERR_OUTOFVIDEOMEMORY) {
					if (outBindlessFull) *outBindlessFull = true;
					detail::BindlessRetryHoldUntilMs = GetTickCount64() + 1000ull;
					break;
				} else {
					te.slot = 0u;
					te.ready = false;
					te.failed = true;
					detail::QueueTexRelease(0u, te.image, te.remoteId, false);
					te.image = nullptr;
					te.remoteId = 0;
					detail::LiveTexVramBytes = (detail::LiveTexVramBytes >= te.vramBytes) ? (detail::LiveTexVramBytes - te.vramBytes) : 0ull;
					te.vramBytes = 0;
					detail::PendingRebindTexIds[i] = detail::PendingRebindTexIds.back();
					detail::PendingRebindTexIds.pop_back();
				}
			}
		}

		// Poll all 8 concurrent in-flight cell load slots
		for (uint32_t slot = 0; slot < detail::kMaxInFlightCells; slot++) {
			detail::InFlightCell& slotSt = detail::InFlightCells[slot];
			if (!slotSt.reqId) continue;
			AssetBank::CompletionItem cc = {};
			if (!AssetBank::TryTakeCompletion(slotSt.reqId, cc)) {
				const uint64_t nowMs = GetTickCount64();
				if (slotSt.submitMs && (nowMs - slotSt.submitMs) > detail::kReqTimeoutMs && !AssetBank::HasCompletion(slotSt.reqId)) {
					static uint32_t sTimeoutLogs = 0;
					if (sTimeoutLogs < 8u) {
						sTimeoutLogs++;
						Logger::Log("[WARNING] UNOFFICIAL OuterRingLod: cell (%d,%d) mode=%d timed out after 30s; retrying",
							slotSt.cx, slotSt.cy, slotSt.mode);
					}
					if (slotSt.mode == 0) {
						NvrAssetRequest evReq = {};
						evReq.op         = NVR_ASSET_OP_EVICT_OUTER_CELL;
						evReq.minMip     = (uint32_t)slotSt.cx;
						evReq.maxDim     = (uint32_t)slotSt.cy;
						evReq.resourceId = slotSt.reqId;
						AssetBank::SubmitRequest(evReq);
					}
					AssetBank::CancelRequest(slotSt.reqId);
					if (slotSt.mode == 1 && slotSt.vbSlot != NVR_OUTER_SLOT_NONE)
						detail::FreeTerrainSlots.push_back(slotSt.vbSlot);
					else if (slotSt.mode == 2 && slotSt.vbSlot != NVR_OUTER_SLOT_NONE)
						detail::FreeGrassSlots.push_back(slotSt.vbSlot);
					slotSt = {};
				}
				continue;
			}

			const int32_t  cx     = slotSt.cx;
			const int32_t  cy     = slotSt.cy;
			const int      mode   = slotSt.mode;
			const uint32_t vbSlot = slotSt.vbSlot;
			const uint32_t minRad = slotSt.minRadius;
			slotSt = {};

			detail::LoadedCell lc;
			lc.cellX = cx;
			lc.cellY = cy;
			lc.loadedMinRadius = minRad;
			const uint32_t texMaxDim = (mode == 1) ? detail::ReadOuterTerrainTexMaxSetting() : detail::ReadOuterTexMaxSetting();
			const size_t slotOff = (size_t)slot * detail::kBulkSlotBytes;
			if (cc.comp.status == 0 && cc.comp.bufferSize >= sizeof(NvrOuterCellHeader) && AssetBank::GetBulkPtr() &&
			    slotOff + cc.comp.bufferSize <= AssetBank::GetBulkBytes()) {
				const uint8_t* bulk = AssetBank::GetBulkPtr() + slotOff;
				NvrOuterCellHeader hdr = {};
				memcpy(&hdr, bulk, sizeof(hdr));
				const size_t maxInsts = (hdr.texTableOffset >= sizeof(hdr)) ? ((hdr.texTableOffset - sizeof(hdr)) / sizeof(NvrOuterSubmeshInst)) : 0u;
				const size_t texRegionBytes = (hdr.totalBytes >= hdr.texTableOffset) ? (hdr.totalBytes - hdr.texTableOffset) : 0u;
				if (hdr.totalBytes <= cc.comp.bufferSize && hdr.texTableOffset >= sizeof(hdr) &&
				    hdr.texTableOffset <= hdr.totalBytes && hdr.instCount <= maxInsts && hdr.texCount <= texRegionBytes) {
					std::vector<std::string> localTexPaths(hdr.texCount);
					std::vector<int32_t> localTexMap(hdr.texCount, -1);
					const char* tp = (const char*)(bulk + hdr.texTableOffset);
					const char* tend = (const char*)(bulk + hdr.totalBytes);
					for (uint32_t t = 0; t < hdr.texCount && tp < tend; t++) {
						const size_t rem = (size_t)(tend - tp);
						const size_t slen = strnlen(tp, rem);
						if (slen > 0 && slen < rem) {
							localTexPaths[t].assign(tp, slen);
						}
						tp += slen + 1u;
					}

					lc.insts.reserve(hdr.instCount);
					const NvrOuterSubmeshInst* src = reinterpret_cast<const NvrOuterSubmeshInst*>(bulk + sizeof(NvrOuterCellHeader));
					for (uint32_t i = 0; i < hdr.instCount; i++) {
						const NvrOuterSubmeshInst& s = src[i];
						detail::CellInst ci = {};
						ci.firstIndex   = s.firstIndex;
						ci.indexCount   = s.indexCount;
						ci.vertexOffset = s.vertexOffset;
						ci.flags        = s.flags;
						memcpy(ci.pos, s.pos, 12);
						memcpy(ci.rot, s.rot, 12);
						ci.scale        = s.scale;
						ci.alphaRef     = s.alphaRef;
						memcpy(ci.bmin, s.bmin, 12);
						memcpy(ci.bmax, s.bmax, 12);
						memcpy(ci.emit, s.emit, 12);
						ci.specPower    = s.specPower;
						ci.envMapScale  = s.envMapScale;
						auto toTexId = [&](uint32_t idx, uint8_t alphaCutoffU8) -> int16_t {
							if (idx >= localTexPaths.size() || localTexPaths[idx].empty()) return -1;
							int32_t tid = -1;
							if (alphaCutoffU8 == 0u) {
								tid = localTexMap[idx];
								if (tid < 0) {
									tid = detail::InternTexPath(localTexPaths[idx], texMaxDim, 0u);
									localTexMap[idx] = tid;
								}
							} else {
								tid = detail::InternTexPath(localTexPaths[idx], texMaxDim, alphaCutoffU8);
							}
							if (tid >= 0 && tid <= 32767) return (int16_t)tid;
							return -1;
						};
						uint8_t diffAlphaCut = 0u;
						if (s.diffTexIdx < localTexPaths.size() && !localTexPaths[s.diffTexIdx].empty()) {
							const bool isOuterGrass = (s.flags & 0x00020000u) != 0u;
							const bool isAlphaTest  = (s.flags & 0x0002u) != 0u;
							const bool isBush       = (s.xespFlags & 0x40u) != 0u;
							if (isOuterGrass || (isAlphaTest && (isBush || AlphaCoverageMips::IsFoliageTexturePath(localTexPaths[s.diffTexIdx].c_str())))) {
								diffAlphaCut = AlphaCoverageMips::QuantizeCutoff(s.alphaRef > 0.0f ? s.alphaRef : 0.5f);
							}
						}
						ci.diffTexId    = toTexId(s.diffTexIdx, diffAlphaCut);
						ci.normTexId    = toTexId(s.normTexIdx, 0u);
						ci.glowTexId    = toTexId(s.glowTexIdx, 0u);
						for (int e = 0; e < 5; e++)
							ci.extraTexId[e] = toTexId(s.extraTexIdx[e], 0u);
						ci.refFid       = s.refFid;
						ci.xespParentFid= s.xespParentFid;
						ci.xespFlags    = s.xespFlags;
						float rMat[3][3];
						detail::EulerXYZ(ci.rot[0], ci.rot[1], ci.rot[2], rMat);
						for (int row = 0; row < 3; row++)
							for (int col = 0; col < 3; col++)
								ci.rotScale[row * 3 + col] = rMat[row][col] * ci.scale;
						for (int row = 0; row < 3; row++) {
							float mn = 0.0f, mx = 0.0f;
							for (int col = 0; col < 3; col++) {
								const float m = ci.rotScale[row * 3 + col];
								const float a = m * ci.bmin[col];
								const float b = m * ci.bmax[col];
								if (a < b) { mn += a; mx += b; }
								else       { mn += b; mx += a; }
							}
							ci.worldOffMin[row] = mn;
							ci.worldOffMax[row] = mx;
						}
						const float dxL = ci.bmax[0] - ci.bmin[0];
						const float dyL = ci.bmax[1] - ci.bmin[1];
						const float dzL = ci.bmax[2] - ci.bmin[2];
						ci.boundRadius = 0.5f * ci.scale * sqrtf(dxL * dxL + dyL * dyL + dzL * dzL);
						lc.bminZ = (std::min)(lc.bminZ, ci.pos[2] + ci.worldOffMin[2]);
						lc.bmaxZ = (std::max)(lc.bmaxZ, ci.pos[2] + ci.worldOffMax[2]);
						lc.insts.push_back(ci);
					}
					detail::RefreshCellDisabled(lc);
				}
			} else if (cc.comp.status != 0) {
				lc.loadFailed = true;
				static uint32_t sFailLogs = 0;
				if (sFailLogs < 8u) {
					sFailLogs++;
					Logger::Log("[WARNING] UNOFFICIAL OuterRingLod: cell (%d,%d) mode=%d failed (%d: %s)",
						cx, cy, mode, cc.comp.status, cc.comp.detail);
				}
			}

			const int64_t key = detail::CellKey(cx, cy);
			const int32_t curGx = (Tes && Tes->gridCellArray) ? Tes->gridCellArray->worldX : detail::LastGridX;
			const int32_t curGy = (Tes && Tes->gridCellArray) ? Tes->gridCellArray->worldY : detail::LastGridY;
			const int32_t nearCheb = (std::max)(std::abs(cx - curGx), std::abs(cy - curGy));
			const int32_t nearLim = detail::LastRIn + 1;
			if (mode == 1) {
				if (!lc.loadFailed && !lc.insts.empty()) {
					detail::OuterCellGeneration++;
					if (nearCheb <= nearLim) detail::OuterCasterGeneration++;
				}
				if (lc.insts.empty() || lc.loadFailed) {
					if (vbSlot != NVR_OUTER_SLOT_NONE) detail::FreeTerrainSlots.push_back(vbSlot);
					lc.vbSlot = NVR_OUTER_SLOT_NONE;
				} else {
					lc.vbSlot = vbSlot;
				}
				auto prevIt = detail::TerrainCells.find(key);
				if (prevIt != detail::TerrainCells.end() && prevIt->second.vbSlot != NVR_OUTER_SLOT_NONE) {
					detail::RetiredTerrainSlots.push_back({ prevIt->second.vbSlot, detail::TickCounter });
				}
				detail::TerrainCells[key] = std::move(lc);
				detail::StaticInstsDirty = true;
			} else if (mode == 2) {
				if (lc.insts.empty() || lc.loadFailed) {
					if (vbSlot != NVR_OUTER_SLOT_NONE) detail::FreeGrassSlots.push_back(vbSlot);
					lc.vbSlot = NVR_OUTER_SLOT_NONE;
				} else {
					lc.vbSlot = vbSlot;
					lc.readySinceMs = GetTickCount64();
					detail::HasFadingGrass = true;
				}
				auto prevIt = detail::GrassCells.find(key);
				if (prevIt != detail::GrassCells.end() && prevIt->second.vbSlot != NVR_OUTER_SLOT_NONE) {
					detail::RetiredGrassSlots.push_back({ prevIt->second.vbSlot, detail::TickCounter });
				}
				detail::GrassCells[key] = std::move(lc);
				detail::StaticInstsDirty = true;
			} else {
				if (lc.loadFailed) {
					auto exIt = detail::Cells.find(key);
					if (exIt != detail::Cells.end()) {
						if (exIt->second.failedReloads < 255u) exIt->second.failedReloads++;
						exIt->second.nextReloadRetryMs = GetTickCount64() + 5000ull * (uint64_t)exIt->second.failedReloads;
						continue;
					}
				}
				if (!lc.loadFailed && (cc.comp.flags & 1u) != 0u) {
					auto exIt = detail::Cells.find(key);
					if (exIt != detail::Cells.end() && exIt->second.insts.size() >= lc.insts.size()) {
						if (exIt->second.failedReloads < 255u) exIt->second.failedReloads++;
						exIt->second.nextReloadRetryMs = GetTickCount64() + 5000ull * (uint64_t)exIt->second.failedReloads;
						continue;
					}
					const uint8_t prevFails = (exIt != detail::Cells.end()) ? exIt->second.failedReloads : 0u;
					lc.loadedMinRadius   = 0xFFFFFFFFu;
					lc.failedReloads     = (prevFails < 255u) ? (uint8_t)(prevFails + 1u) : 255u;
					lc.nextReloadRetryMs = GetTickCount64() + 5000ull * (uint64_t)lc.failedReloads;
				}
				if (detail::Cells.find(key) != detail::Cells.end() && !lc.loadFailed && !detail::IsCellBaseReady(lc, false)) {
					detail::PendingCell pc;
					pc.data     = std::move(lc);
					pc.queuedMs = GetTickCount64();
					detail::PendingCells[key] = std::move(pc);
				} else {
					if (!lc.loadFailed && !lc.insts.empty()) {
						detail::OuterCellGeneration++;
						if (nearCheb <= nearLim) detail::OuterCasterGeneration++;
					}
					detail::PendingCells.erase(key);
					detail::Cells[key] = std::move(lc);
					detail::OuterCoveredDirty = true;
					detail::StaticInstsDirty  = true;
				}
			}
		}

		if (!detail::PendingCells.empty()) {
			const uint64_t pendNow = GetTickCount64();
			const int32_t curGx = (Tes && Tes->gridCellArray) ? Tes->gridCellArray->worldX : detail::LastGridX;
			const int32_t curGy = (Tes && Tes->gridCellArray) ? Tes->gridCellArray->worldY : detail::LastGridY;
			const int32_t nearLim = detail::LastRIn + 1;
			for (auto pit = detail::PendingCells.begin(); pit != detail::PendingCells.end(); ) {
				if (detail::IsCellBaseReadyCached(pit->second.data, false) || pendNow >= pit->second.queuedMs + 5000ull) {
					const int32_t nearCheb = (std::max)(std::abs(pit->second.data.cellX - curGx), std::abs(pit->second.data.cellY - curGy));
					if (nearCheb <= nearLim) detail::OuterCasterGeneration++;
					detail::Cells[pit->first] = std::move(pit->second.data);
					detail::OuterCoveredDirty = true;
					detail::StaticInstsDirty  = true;
					detail::OuterCellGeneration++;
					pit = detail::PendingCells.erase(pit);
				} else {
					++pit;
				}
			}
		}

		const GridCellArray* grid = Tes->gridCellArray;
		const int32_t gx = grid->worldX;
		const int32_t gy = grid->worldY;
		const int32_t prevGx = detail::LastGridX;
		const int32_t prevGy = detail::LastGridY;
		const bool hadPrevGrid = detail::HasPrevGrid;
		const bool gridMoved = hadPrevGrid && (gx != prevGx || gy != prevGy);
		const int32_t cellJump = gridMoved ? (std::max)(std::abs(gx - prevGx), std::abs(gy - prevGy)) : 0;
		// Guard against transient (0,0) grid coordinates during exterior cell transitions when the player is far from (0,0).
		const bool farFromZeroPos = Player && (std::abs(Player->pos.x) > 12288.0f || std::abs(Player->pos.y) > 12288.0f);
		const bool transientZeroGrid = (gx == 0 && gy == 0) &&
			((hadPrevGrid && (std::abs(prevGx) > 3 || std::abs(prevGy) > 3)) || farFromZeroPos);
		if (!transientZeroGrid) {
			detail::HasPrevGrid = true;
			if (gridMoved) {
				detail::StaticInstsDirty = true;
				detail::OuterGridMoveGeneration++;
			}
			if (gridMoved || !detail::OuterCoveredDirty) detail::OuterCoveredDirty = gridMoved ? true : detail::OuterCoveredDirty;
		}
		const int32_t rIn       = (int32_t)(grid->size / 2u);
		const int32_t rOutObj   = (objGridTarget >= 7)   ? (int32_t)(objGridTarget / 2)   : rIn;
		const int32_t rOutTree  = (treeGridTarget >= 7)  ? (int32_t)(treeGridTarget / 2)  : rIn;
		const int32_t rOutTer   = (terGridTarget >= 9)   ? (int32_t)(terGridTarget / 2)   : rIn;
		const int32_t rOutGrass = (grassGridTarget >= 5) ? (int32_t)(grassGridTarget / 2) : 0;
		const int32_t rOutCell  = (std::max)(rOutObj, (std::max)(rOutTree, rOutGrass));
		if (!transientZeroGrid) {
			detail::LastGridX = gx; detail::LastGridY = gy; detail::LastRIn = rIn;
			detail::LastROutObj = rOutObj; detail::LastROutTree = rOutTree; detail::LastROutGrass = rOutGrass;
			detail::LastROut = (std::max)(rOutCell, (std::max)(rOutTer, rOutGrass));
		}

		if (!detail::HandedOffRefs.empty()) {
			uint32_t checkedUnloaded = 0u;
			for (auto it = detail::HandedOffRefs.begin(); it != detail::HandedOffRefs.end(); ) {
				const int32_t cx = (int32_t)(it->second.cellKey >> 32);
				const int32_t cy = (int32_t)(uint32_t)it->second.cellKey;
				if (std::abs(cx - gx) > rIn || std::abs(cy - gy) > rIn) {
					it = detail::HandedOffRefs.erase(it);
					continue;
				}
				if ((uint32_t)(detail::TickCounter - it->second.lastSeenTick) > 4u && checkedUnloaded < 64u) {
					checkedUnloaded++;
					TESForm* ref = CdeclCall<TESForm*>(0x4839C0, it->first);
					const bool alive = ref && !(ref->flags & 0x800u) &&
						(ref->formType != 0x3Au || ((TESObjectREFR*)ref)->GetNode() != nullptr);
					if (!alive) {
						it = detail::HandedOffRefs.erase(it);
						detail::StaticInstsDirty = true;
						continue;
					}
					it->second.lastSeenTick = detail::TickCounter;
				}
				++it;
			}
		}

		// Evict distant cells & retire their GPU slots / textures BEFORE scanning & submitting new candidates.
		if (!transientZeroGrid) {
			bool evictedAny = false;
			const AssetBank::VramGovernorState evictGov = AssetBank::GetVramGovernor();
			const int32_t evictObj = (evictGov.valid && evictGov.pressure >= AssetBank::VramPressure::Elevated) ? rOutCell : (rOutCell + 1);
			for (auto it = detail::PendingCells.begin(); it != detail::PendingCells.end(); ) {
				if (std::abs(it->second.data.cellX - gx) > evictObj || std::abs(it->second.data.cellY - gy) > evictObj) {
					if (detail::Cells.find(it->first) == detail::Cells.end()) {
						NvrAssetRequest evReq = {};
						evReq.op     = NVR_ASSET_OP_EVICT_OUTER_CELL;
						evReq.minMip = (uint32_t)it->second.data.cellX;
						evReq.maxDim = (uint32_t)it->second.data.cellY;
						evReq.flags  = 0u;
						AssetBank::SubmitRequest(evReq);
					}
					it = detail::PendingCells.erase(it);
					evictedAny = true;
				} else
					++it;
			}
			for (auto it = detail::Cells.begin(); it != detail::Cells.end(); ) {
				if (std::abs(it->second.cellX - gx) > evictObj || std::abs(it->second.cellY - gy) > evictObj) {
					NvrAssetRequest evReq = {};
					evReq.op     = NVR_ASSET_OP_EVICT_OUTER_CELL;
					evReq.minMip = (uint32_t)it->second.cellX;
					evReq.maxDim = (uint32_t)it->second.cellY;
					evReq.flags  = 0u;
					AssetBank::SubmitRequest(evReq);
					it = detail::Cells.erase(it);
					evictedAny = true;
					detail::OuterCoveredDirty = true;
					detail::StaticInstsDirty  = true;
					detail::OuterCellGeneration++;
				} else
					++it;
			}
			const int32_t evictTer = (evictGov.valid && evictGov.pressure >= AssetBank::VramPressure::Elevated) ? rOutTer : (rOutTer + 1);
			for (auto it = detail::TerrainCells.begin(); it != detail::TerrainCells.end(); ) {
				if (std::abs(it->second.cellX - gx) > evictTer || std::abs(it->second.cellY - gy) > evictTer) {
					if (it->second.vbSlot != NVR_OUTER_SLOT_NONE)
						detail::RetiredTerrainSlots.push_back({ it->second.vbSlot, detail::TickCounter });
					it = detail::TerrainCells.erase(it);
					evictedAny = true;
					detail::StaticInstsDirty = true;
					detail::OuterCellGeneration++;
				} else
					++it;
			}
			const int32_t evictGrass = (grassGridTarget >= 5 && rOutGrass >= rIn) ? rOutGrass : -1;
			for (auto it = detail::GrassCells.begin(); it != detail::GrassCells.end(); ) {
				if (evictGrass < 0 || std::abs(it->second.cellX - gx) > evictGrass || std::abs(it->second.cellY - gy) > evictGrass) {
					if (it->second.vbSlot != NVR_OUTER_SLOT_NONE)
						detail::RetiredGrassSlots.push_back({ it->second.vbSlot, detail::TickCounter });
					it = detail::GrassCells.erase(it);
					evictedAny = true;
					detail::StaticInstsDirty = true;
					detail::OuterCellGeneration++;
				} else
					++it;
			}
			if (evictedAny && !detail::Textures.empty()) {
				std::vector<uint8_t> used(detail::Textures.size(), 0u);
				auto markMap = [&](const std::unordered_map<int64_t, detail::LoadedCell>& m) {
					for (const auto& kv : m) {
						for (const detail::CellInst& ci : kv.second.insts) {
							auto mark = [&](int32_t tid) { if (tid >= 0 && (size_t)tid < used.size()) used[tid] = 1u; };
							mark(ci.diffTexId); mark(ci.normTexId); mark(ci.glowTexId);
							for (int e = 0; e < 5; e++) mark(ci.extraTexId[e]);
						}
					}
				};
				markMap(detail::TerrainCells);
				markMap(detail::Cells);
				markMap(detail::GrassCells);
				for (const auto& kv : detail::PendingCells) {
					for (const detail::CellInst& ci : kv.second.data.insts) {
						auto mark = [&](int32_t tid) { if (tid >= 0 && (size_t)tid < used.size()) used[tid] = 1u; };
						mark(ci.diffTexId); mark(ci.normTexId); mark(ci.glowTexId);
						for (int e = 0; e < 5; e++) mark(ci.extraTexId[e]);
					}
				}

				for (size_t i = 0; i < detail::PendingTexIds.size(); ) {
					const int32_t pid = detail::PendingTexIds[i];
					if (pid >= 0 && (size_t)pid < used.size() && !used[pid]) {
						detail::TexEntry& te = detail::Textures[pid];
						if (te.reqId) AssetBank::CancelRequest(te.reqId);
						if (!te.cacheKey.empty()) detail::TexPathToId.erase(te.cacheKey);
						te = detail::TexEntry{};
						detail::FreeTexIds.push_back(pid);
						detail::PendingTexIds[i] = detail::PendingTexIds.back();
						detail::PendingTexIds.pop_back();
					} else {
						i++;
					}
				}
				for (size_t i = 0; i < detail::RetryTexIds.size(); ) {
					const int32_t rid = detail::RetryTexIds[i];
					if (rid >= 0 && (size_t)rid < used.size() && !used[rid]) {
						detail::TexEntry& te = detail::Textures[rid];
						if (!te.cacheKey.empty()) detail::TexPathToId.erase(te.cacheKey);
						te = detail::TexEntry{};
						detail::FreeTexIds.push_back(rid);
						detail::RetryTexIds[i] = detail::RetryTexIds.back();
						detail::RetryTexIds.pop_back();
					} else {
						i++;
					}
				}
				for (size_t i = 0; i < detail::PendingRebindTexIds.size(); ) {
					const int32_t rid = detail::PendingRebindTexIds[i];
					if (rid < 0 || ((size_t)rid < used.size() && !used[rid])) {
						detail::PendingRebindTexIds[i] = detail::PendingRebindTexIds.back();
						detail::PendingRebindTexIds.pop_back();
					} else {
						i++;
					}
				}
				bool anyTexFreed = false;
				for (size_t ti = 0; ti < detail::Textures.size(); ti++) {
					if (used[ti]) continue;
					detail::TexEntry& te = detail::Textures[ti];
					if (!te.ready && !te.image && !te.remoteId && te.path.empty()) continue;
					if (te.ready) anyTexFreed = true;
					detail::QueueTexRelease(te.slot, te.image, te.remoteId, false);
					detail::LiveTexVramBytes = (detail::LiveTexVramBytes >= te.vramBytes) ? (detail::LiveTexVramBytes - te.vramBytes) : 0ull;
					if (!te.cacheKey.empty()) detail::TexPathToId.erase(te.cacheKey);
					te = detail::TexEntry{};
					detail::FreeTexIds.push_back((int32_t)ti);
				}
				if (anyTexFreed) {
					detail::OuterCellGeneration++;
				}
				detail::MatCache.clear();
			}
		}

		if (detail::OuterCoveredDirty) {
			detail::OuterCoveredDirty = false;
			detail::OuterCoveredRefs.clear();
			for (int32_t dy = -(rIn + 1); dy <= (rIn + 1); dy++) {
				for (int32_t dx = -(rIn + 1); dx <= (rIn + 1); dx++) {
					auto cit = detail::Cells.find(detail::CellKey(gx + dx, gy + dy));
					if (cit == detail::Cells.end()) continue;
					for (const detail::CellInst& ci : cit->second.insts) {
						if (ci.refFid != 0u) detail::OuterCoveredRefs.insert(ci.refFid);
					}
				}
			}
		}

		constexpr uint64_t kHoldMs    = 250ull;
		constexpr uint64_t kFadeMs    = 600ull;
		constexpr uint64_t kHandoffMs = kHoldMs + kFadeMs;
		const uint64_t nowMs = GetTickCount64();
		const float dt = detail::LastTickMs ? std::clamp((float)(nowMs - detail::LastTickMs) * 0.001f, 0.0f, 0.1f) : 0.016f;
		detail::LastTickMs = nowMs;

		std::unordered_map<int64_t, uint64_t> nextInnerReady;
		std::unordered_map<int64_t, uint64_t> nextInnerLandReady;
		if (grid->gridCells && grid->size > 0 && grid->size <= 15u) {
			const uint32_t total = grid->size * grid->size;
			for (uint32_t i = 0; i < total; i++) {
				TESObjectCELL* cell = grid->gridCells[i];
				if (!cell || !cell->coords || cell->GetNode() == nullptr) continue;
				const int64_t k = detail::CellKey(cell->coords->x, cell->coords->y);
				auto prev = detail::InnerReadyMs.find(k);
				nextInnerReady.emplace(k, (prev != detail::InnerReadyMs.end()) ? prev->second : nowMs);
				if (cell->GetChildNode(TESObjectCELL::kCellNode_Land) != nullptr) {
					auto prevL = detail::InnerLandReadyMs.find(k);
					nextInnerLandReady.emplace(k, (prevL != detail::InnerLandReadyMs.end()) ? prevL->second : nowMs);
				}
			}
		}
		detail::InnerReadyMs.swap(nextInnerReady);
		detail::InnerLandReadyMs.swap(nextInnerLandReady);
		auto isInnerHandedOff = [&](int64_t k) -> bool {
			auto it = detail::InnerReadyMs.find(k);
			return it != detail::InnerReadyMs.end() && (nowMs - it->second) >= kHandoffMs;
		};
		auto isInnerLandHandedOff = [&](int64_t k) -> bool {
			auto it = detail::InnerLandReadyMs.find(k);
			return it != detail::InnerLandReadyMs.end() && (nowMs - it->second) >= kHandoffMs;
		};

		// Horizontal camera forward vector for prioritizing cells in front of the player
		float fwdX = 0.0f, fwdY = 0.0f;
		bool hasFwd = false;
		if (TheRenderManager) {
			const float fx = TheRenderManager->CameraForward.x;
			const float fy = TheRenderManager->CameraForward.y;
			const float fl = sqrtf(fx * fx + fy * fy);
			if (fl > 1.0e-4f) { fwdX = fx / fl; fwdY = fy / fl; hasFwd = true; }
		}
		auto isFwdCell = [&](int32_t dx, int32_t dy) -> bool {
			if (!hasFwd) return true;
			const float len = sqrtf((float)(dx * dx + dy * dy));
			return len < 1.0e-3f || (((float)dx * fwdX + (float)dy * fwdY) / len) >= -0.35f;
		};
		auto cellLoadPriority = [&](int32_t dx, int32_t dy) -> int32_t {
			const int32_t cheb = (std::max)(std::abs(dx), std::abs(dy));
			const int32_t d2 = dx * dx + dy * dy;
			// Complete the first outer ring (ring 3) first so the Object/Terrain LOD
			// cutout boxes activate immediately instead of waiting for distant forward rings.
			if (cheb <= rIn + 1) return d2;
			const float dot = (float)dx * fwdX + (float)dy * fwdY;
			return (dot < -0.5f) ? (d2 * 4) : d2;
		};
		auto isCellInFlight = [&](int mode, int32_t cx, int32_t cy) -> bool {
			for (uint32_t s = 0; s < detail::kMaxInFlightCells; s++) {
				const detail::InFlightCell& st = detail::InFlightCells[s];
				if (st.reqId && st.mode == mode && st.cx == cx && st.cy == cy) return true;
			}
			return false;
		};

		struct CandCell { int mode; int32_t cx, cy, cheb, score; uint32_t minRadius; };
		std::vector<CandCell> cands;
		const int32_t ring3MaxD2 = (rIn + 1) * (rIn + 1) * 2;
		bool anyRing3TerOrObjMissing = false;
		const uint32_t vramMB = AssetBank::GetDeviceLocalVramMB();
		const bool is8GbGpu = (vramMB > 0u && vramMB <= 8704u);
		const int32_t kFullDetailObjRing = is8GbGpu ? 9 : 12;
		const AssetBank::VramGovernorState vramGov = AssetBank::GetVramGovernor();
		const double vramFrac = vramGov.valid ? vramGov.usageFrac : 0.0;
		const uint64_t outerTexBudgetBytes = is8GbGpu
			? ((AssetBank::SupportsSlabs() && vramFrac < 0.96) ? (768ull << 20) : (512ull << 20))
			: ((vramMB <= 12800u) ? (1536ull << 20) : (3072ull << 20));
		const size_t maxLiveTexCap = is8GbGpu ? ((AssetBank::SupportsSlabs() && vramFrac < 0.96) ? 3200u : 2400u) : 4800u;

		// 1. Scan outer terrain ring
		detail::ActiveTerrainKeys.clear();
		detail::HasInnerTerTail = false;
		int32_t maxTerRing = rIn;
		std::vector<int32_t> tCounts(rOutTer + 1, 0), tReady(rOutTer + 1, 0);
		std::vector<int32_t> tFwdCounts(rOutTer + 1, 0), tFwdReady(rOutTer + 1, 0);
		if (rOutTer > rIn) {
			for (int32_t dy = -rOutTer; dy <= rOutTer; dy++) {
				for (int32_t dx = -rOutTer; dx <= rOutTer; dx++) {
					const int32_t cheb = (std::max)(std::abs(dx), std::abs(dy));
					const int32_t cx = gx + dx, cy = gy + dy;
					const int64_t k = detail::CellKey(cx, cy);
					if (cheb <= rIn) {
						if (!isInnerLandHandedOff(k) && detail::TerrainCells.find(k) != detail::TerrainCells.end()) {
							detail::ActiveTerrainKeys.emplace_back(k, dx * dx + dy * dy);
							detail::HasInnerTerTail = true;
						}
						continue;
					}
					tCounts[cheb]++;
					const bool fwd = isFwdCell(dx, dy);
					if (fwd) tFwdCounts[cheb]++;
					auto it = detail::TerrainCells.find(k);
					if (it != detail::TerrainCells.end()) {
						if (detail::IsCellBaseReadyCached(it->second, true)) {
							tReady[cheb]++;
							if (fwd) tFwdReady[cheb]++;
						}
						detail::ActiveTerrainKeys.emplace_back(k, dx * dx + dy * dy);
					} else if (!isCellInFlight(1, cx, cy)) {
						const int32_t prio = cellLoadPriority(dx, dy);
						if (cheb <= rIn + 1 || prio <= ring3MaxD2) anyRing3TerOrObjMissing = true;
						cands.push_back({ 1, cx, cy, cheb, prio * 4 + 0, 0u });
					}
				}
			}
			std::sort(detail::ActiveTerrainKeys.begin(), detail::ActiveTerrainKeys.end(),
				[](const auto& a, const auto& b) { return a.second < b.second; });

			for (int32_t r = rIn + 1; r <= rOutTer; r++) {
				if (tCounts[r] > 0 && (tReady[r] == tCounts[r] || (tFwdCounts[r] > 0 && tFwdReady[r] == tFwdCounts[r] && tReady[r] * 4 >= tCounts[r] * 3)))
					maxTerRing = r;
				else
					break;
			}
				detail::LoggedTerRingMax = (std::min)(detail::LoggedTerRingMax, maxTerRing);
			if (maxTerRing > detail::LoggedTerRingMax) {
				detail::LoggedTerRingMax = maxTerRing;
				Logger::Log("UNOFFICIAL OuterRingLod: Terrain LOD cutout active (ring radius %d->%d, grid=%dx%d, terrainCells=%u, textures=%u)",
					rIn, maxTerRing, terGridTarget, terGridTarget, (unsigned)detail::TerrainCells.size(), (unsigned)detail::Textures.size());
			}
		}
		detail::ActiveMaxTerRing = maxTerRing;

		// 2. Scan outer static object + tree/bush ring
		detail::ActiveOuterKeys.clear();
		detail::HasInnerObjTail = false;
		int32_t maxObjRing = rIn;
		std::vector<int32_t> oCounts(rOutCell + 1, 0), oReady(rOutCell + 1, 0);
		std::vector<int32_t> oFwdCounts(rOutCell + 1, 0), oFwdReady(rOutCell + 1, 0);
		if (rOutCell > rIn) {
			for (int32_t dy = -rOutCell; dy <= rOutCell; dy++) {
				for (int32_t dx = -rOutCell; dx <= rOutCell; dx++) {
					const int32_t cheb = (std::max)(std::abs(dx), std::abs(dy));
					const int32_t cx = gx + dx, cy = gy + dy;
					const int64_t k = detail::CellKey(cx, cy);
					if (cheb <= rIn) {
						auto itIn = detail::Cells.find(k);
						if (itIn != detail::Cells.end()) {
							const bool fallbackDone = isInnerHandedOff(k);
							bool anyPending = false;
							for (const detail::CellInst& ci : itIn->second.insts) {
								if (ci.refFid == 0u) {
									if (!fallbackDone) { anyPending = true; break; }
								} else if (detail::HandedOffRefs.find(ci.refFid) == detail::HandedOffRefs.end()) {
									anyPending = true;
									break;
								}
							}
							if (anyPending) {
								detail::ActiveOuterKeys.emplace_back(k, dx * dx + dy * dy);
								detail::HasInnerObjTail = true;
							}
						}
						if (cheb == rIn) {
							auto pendIt = detail::PendingCells.find(k);
							const bool pendFull = (pendIt != detail::PendingCells.end() && pendIt->second.data.loadedMinRadius == 0u);
							if (itIn == detail::Cells.end()) {
								if (!pendFull && !isCellInFlight(0, cx, cy)) {
									const int32_t prio = cellLoadPriority(dx, dy);
									cands.push_back({ 0, cx, cy, cheb, prio * 4 + 3, 0u });
								}
							} else if (itIn->second.loadedMinRadius > 0u && !pendFull && !isCellInFlight(0, cx, cy) &&
							           itIn->second.failedReloads < 3u && nowMs >= itIn->second.nextReloadRetryMs) {
								const int32_t prio = cellLoadPriority(dx, dy);
								cands.push_back({ 0, cx, cy, cheb, prio * 4 + 3, 0u });
							}
						}
						continue;
					}
					oCounts[cheb]++;
					const bool fwd = isFwdCell(dx, dy);
					if (fwd) oFwdCounts[cheb]++;
					const uint32_t wantMinRad = is8GbGpu
						? ((cheb <= 5) ? 0u : ((cheb <= 7) ? 24u : ((cheb <= 9) ? 56u : 120u)))
						: ((cheb <= 7) ? 0u : ((cheb <= 10) ? 24u : ((cheb <= 12) ? 56u : 120u)));
					auto it = detail::Cells.find(k);
					if (it != detail::Cells.end()) {
						if (detail::IsCellBaseReadyCached(it->second, false, cheb <= rIn + 1)) {
							oReady[cheb]++;
							if (fwd) oFwdReady[cheb]++;
						}
						detail::ActiveOuterKeys.emplace_back(k, dx * dx + dy * dy);
						auto pendIt = detail::PendingCells.find(k);
						const bool pendCoversTier = (pendIt != detail::PendingCells.end() && pendIt->second.data.loadedMinRadius <= wantMinRad);
						if (it->second.loadedMinRadius > wantMinRad && !pendCoversTier && !isCellInFlight(0, cx, cy) &&
						    it->second.failedReloads < 3u && nowMs >= it->second.nextReloadRetryMs) {
							const int32_t prio = cellLoadPriority(dx, dy);
							cands.push_back({ 0, cx, cy, cheb, prio * 4 + 1, wantMinRad });
						}
					} else if (!isCellInFlight(0, cx, cy)) {
						const int32_t prio = cellLoadPriority(dx, dy);
						if (cheb <= rIn + 1 || prio <= ring3MaxD2) anyRing3TerOrObjMissing = true;
						cands.push_back({ 0, cx, cy, cheb, prio * 4 + 1, wantMinRad });
					}
				}
			}
			std::sort(detail::ActiveOuterKeys.begin(), detail::ActiveOuterKeys.end(),
				[](const auto& a, const auto& b) { return a.second < b.second; });

			for (int32_t r = rIn + 1; r <= rOutObj; r++) {
				if (oCounts[r] > 0 && (oReady[r] == oCounts[r] || (oFwdCounts[r] > 0 && oFwdReady[r] == oFwdCounts[r] && oReady[r] * 10 >= oCounts[r] * 7)))
					maxObjRing = r;
				else
					break;
			}
				detail::LoggedObjRingMax = (std::min)(detail::LoggedObjRingMax, maxObjRing);
			if (maxObjRing > detail::LoggedObjRingMax) {
				detail::LoggedObjRingMax = maxObjRing;
				Logger::Log("UNOFFICIAL OuterRingLod: Object LOD cutout active (ring radius %d->%d, grid=%dx%d, objectCells=%u, textures=%u)",
					rIn, maxObjRing, objGridTarget, objGridTarget, (unsigned)detail::Cells.size(), (unsigned)detail::Textures.size());
			}
		}
		detail::ActiveMaxObjRing = maxObjRing;

		// Smooth camera-centered circular horizon radius update with hysteresis (no collapse on fast flight!)
		auto updateSmoothRadius = [&](float& smoothR, int32_t maxRing, int32_t ring3FwdReady, int32_t ring3FwdTotal) {
			const float targetR = (maxRing > rIn) ? ((float)maxRing * 4096.0f - 256.0f) : 0.0f;
			if (cellJump >= 8) {
				smoothR = targetR;
			} else if (targetR <= 0.0f) {
				if (smoothR > 0.0f) {
					if (ring3FwdTotal > 0 && ring3FwdReady * 2 >= ring3FwdTotal)
						smoothR = (std::max)((float)rIn * 4096.0f + 1024.0f, smoothR - 6144.0f * dt);
					else
						smoothR = (std::max)(0.0f, smoothR - 8192.0f * dt);
				}
			} else if (smoothR <= 0.0f) {
				smoothR = (std::min)(targetR, (float)rIn * 4096.0f + 14336.0f * dt);
			} else if (targetR < smoothR) {
				if (smoothR - targetR > 2048.0f)
					smoothR = (std::max)(targetR, smoothR - 4096.0f * dt);
			} else {
				smoothR = (std::min)(targetR, smoothR + 14336.0f * dt);
			}
		};
		const int32_t ring3Idx = rIn + 1;
		updateSmoothRadius(detail::SmoothTerRadius, maxTerRing, (rOutTer > rIn) ? tFwdReady[ring3Idx] : 0, (rOutTer > rIn) ? tFwdCounts[ring3Idx] : 0);
		updateSmoothRadius(detail::SmoothObjRadius, maxObjRing, (rOutObj > rIn) ? oFwdReady[ring3Idx] : 0, (rOutObj > rIn) ? oFwdCounts[ring3Idx] : 0);
		const bool terActiveNow = detail::SmoothTerRadius > 0.0f;
		const bool objActiveNow = detail::SmoothObjRadius > 0.0f;
		if (terActiveNow != detail::LastSmoothTerActive || objActiveNow != detail::LastSmoothObjActive) {
			detail::LastSmoothTerActive = terActiveNow;
			detail::LastSmoothObjActive = objActiveNow;
			detail::StaticInstsDirty = true;
			detail::LastShadowGenTerR = detail::SmoothTerRadius;
			detail::LastShadowGenObjR = detail::SmoothObjRadius;
			detail::OuterCellGeneration++;
		} else if (fabsf(detail::SmoothTerRadius - detail::LastShadowGenTerR) >= 1024.0f ||
		           fabsf(detail::SmoothObjRadius - detail::LastShadowGenObjR) >= 1024.0f) {
			detail::LastShadowGenTerR = detail::SmoothTerRadius;
			detail::LastShadowGenObjR = detail::SmoothObjRadius;
			detail::OuterCellGeneration++;
		}
		if (!detail::ActiveOuterKeys.empty()) {
			const size_t nCells = detail::ActiveOuterKeys.size();
			const size_t nPoll = (std::min<size_t>)(nCells, 4u);
			for (size_t k = 0; k < nPoll; k++) {
				const size_t idx = (detail::DisabledPollCursor + k) % nCells;
				auto cit = detail::Cells.find(detail::ActiveOuterKeys[idx].first);
				if (cit != detail::Cells.end() && detail::RefreshCellDisabled(cit->second)) {
					detail::StaticInstsDirty = true;
					detail::OuterCasterGeneration++;
				}
			}
			detail::DisabledPollCursor = (uint32_t)((detail::DisabledPollCursor + nPoll) % nCells);
		}

		// 3. Scan outer batched grass ring (every cell to rOutGrass; the near edge is the distance fade, 2026-12-09)
		detail::ActiveGrassKeys.clear();
		if (grassGridTarget >= 5 && rOutGrass >= rIn) {
			const int32_t grassPenalty = anyRing3TerOrObjMissing ? 1000 : 0;
			for (int32_t dy = -rOutGrass; dy <= rOutGrass; dy++) {
				for (int32_t dx = -rOutGrass; dx <= rOutGrass; dx++) {
					const int32_t cheb = (std::max)(std::abs(dx), std::abs(dy));
					// (2026-12-09) no per-cell inner cut: the distance fade (GetOuterGrassFade, GpuWorld.frag) is the only near limit.
					// The old 'cheb < rIn' test dropped a whole row of tufts at once on each grid shift (pop-out) and brought the
					// trailing row back at full density (pop-in), and it cut farther out than the fade, leaving a bare band.
					const int32_t cx = gx + dx, cy = gy + dy;
					const int64_t k = detail::CellKey(cx, cy);
					auto it = detail::GrassCells.find(k);
					if (it != detail::GrassCells.end()) {
						detail::ActiveGrassKeys.emplace_back(k, dx * dx + dy * dy);
					} else if (!isCellInFlight(2, cx, cy)) {
						const int32_t prio = cellLoadPriority(dx, dy);
						cands.push_back({ 2, cx, cy, cheb, (prio + grassPenalty) * 4 + 2, 0u });
					}
				}
			}
			std::sort(detail::ActiveGrassKeys.begin(), detail::ActiveGrassKeys.end(),
				[](const auto& a, const auto& b) { return a.second < b.second; });
		}

		// Fill free concurrent bulk cell slots with ring-gated texture backpressure so Ring 3/4 finish rapidly
		std::vector<uint32_t> freeSlots;
		for (uint32_t s = 0; s < detail::kMaxInFlightCells; s++) {
			if (!detail::InFlightCells[s].reqId) freeSlots.push_back(s);
		}
		if (!freeSlots.empty() && !cands.empty()) {
			const size_t pendingTex = detail::PendingTexIds.size() + detail::RetryTexIds.size();
			const size_t liveTex = detail::Textures.size() - detail::FreeTexIds.size();
			std::sort(cands.begin(), cands.end(),
				[](const CandCell& a, const CandCell& b) { return a.score < b.score; });
			size_t slotIdx = 0;
			for (size_t i = 0; i < cands.size() && slotIdx < freeSlots.size(); i++) {
				const CandCell& c = cands[i];
				const bool vramHardCap = (vramFrac >= 0.92);
				const bool texBudgetHit = (liveTex > maxLiveTexCap || detail::LiveTexVramBytes >= outerTexBudgetBytes);
				if (c.cheb > rIn + 1 && (vramHardCap || (c.mode != 1 && texBudgetHit))) {
					if (!detail::LoggedVramBudgetCap) {
						detail::LoggedVramBudgetCap = true;
						Logger::Log("UNOFFICIAL OuterRingLod: outer texture VRAM budget reached (%.1f/%.1f MB, liveTex=%u, vram=%.1f%%) - pausing rings beyond ring 3",
							(double)detail::LiveTexVramBytes / (1024.0 * 1024.0), (double)outerTexBudgetBytes / (1024.0 * 1024.0),
							(unsigned)liveTex, vramFrac * 100.0);
					}
					continue;
				}
				if (pendingTex > 256u && c.cheb > rIn + 1) continue;
				if (pendingTex > 96u && c.cheb > rIn + 1) {
					const int32_t maxR = (c.mode == 1) ? maxTerRing : maxObjRing;
					if (c.cheb > maxR + 1) continue;
				}
				uint32_t vbSlot = NVR_OUTER_SLOT_NONE;
				if (c.mode == 1) {
					if (detail::FreeTerrainSlots.empty()) continue;
					vbSlot = detail::FreeTerrainSlots.back();
					detail::FreeTerrainSlots.pop_back();
				} else if (c.mode == 2) {
					if (detail::FreeGrassSlots.empty()) continue;
					vbSlot = detail::FreeGrassSlots.back();
					detail::FreeGrassSlots.pop_back();
				}
				const uint32_t slot = freeSlots[slotIdx];
				NvrAssetRequest req = {};
				req.op         = (c.mode == 1) ? NVR_ASSET_OP_LOAD_OUTER_TERRAIN
				               : ((c.mode == 0) ? NVR_ASSET_OP_LOAD_OUTER_CELL : NVR_ASSET_OP_LOAD_OUTER_GRASS);
				req.flags      = (c.mode == 0) ? 0u : vbSlot;
				req.minMip     = (uint32_t)c.cx;
				req.maxDim     = (uint32_t)c.cy;
				req.resourceId = (uint64_t)slot * (uint64_t)detail::kBulkSlotBytes;
				req.size       = (uint64_t)detail::kBulkSlotBytes;
				req.extra      = (c.mode == 0) ? c.minRadius : 0u;
				const uint64_t id = AssetBank::SubmitRequest(req);
				if (!id) {
					if (c.mode == 1) detail::FreeTerrainSlots.push_back(vbSlot);
					else if (c.mode == 2) detail::FreeGrassSlots.push_back(vbSlot);
					break; // ring full
				}
				detail::InFlightCells[slot] = { id, c.mode, c.cx, c.cy, vbSlot, c.minRadius, GetTickCount64() };
				slotIdx++;
			}
		}
	}

	inline bool IsObjClipActive() {
		return detail::SmoothObjRadius > 0.0f;
	}

	inline float GetActiveObjRadius() {
		return detail::SmoothObjRadius;
	}

	inline float GetActiveTerRadius() {
		return detail::SmoothTerRadius;
	}

	inline bool IsStreamingHot() {
		return !detail::WorldScanned
			|| detail::ActiveMaxObjRing <= detail::LastRIn
			|| detail::ActiveMaxTerRing <= detail::LastRIn
			|| (detail::PendingTexIds.size() + detail::RetryTexIds.size()) > 24u;
	}

	inline bool GetActiveLodClipParams(float ditherOff, float outClip[4]) {
		if (detail::SmoothObjRadius <= 0.0f) return false;
		outClip[0] = detail::SmoothObjRadius;
		outClip[1] = 1.0f / detail::kOuterFeatherWidth;
		outClip[2] = ditherOff;
		outClip[3] = 1.0f;
		return true;
	}

	inline bool GetActiveTreeBillboardClipParams(float ditherOff, float outClip[4]) {
		if (detail::SmoothObjRadius <= 0.0f || detail::LastROutGrass < detail::LastRIn + 1) return false;
		const float bushRad = ((float)detail::LastROutGrass + 0.15f) * 4096.0f;
		const float r = (std::min)(detail::SmoothObjRadius, bushRad);
		if (r <= (float)detail::LastRIn * 4096.0f) return false;
		outClip[0] = r;
		outClip[1] = 1.0f / detail::kOuterFeatherWidth;
		outClip[2] = ditherOff;
		outClip[3] = 1.0f;
		return true;
	}

	inline uint32_t GetShadowGeneration() {
		return detail::OuterCellGeneration;
	}

	inline uint32_t GetGridMoveGeneration() {
		return detail::OuterGridMoveGeneration;
	}

	inline uint32_t GetCasterGeneration() {
		return detail::OuterCasterGeneration;
	}

	inline bool GetActiveTerrainClipParams(float ditherOff, float outClip[4]) {
		if (detail::SmoothTerRadius <= 0.0f) return false;
		outClip[0] = detail::SmoothTerRadius;
		outClip[1] = 1.0f / detail::kOuterFeatherWidth;
		outClip[2] = ditherOff;
		outClip[3] = 1.0f;
		return true;
	}

	inline void GetOuterGrassFade(float nearStart, float nearRange, float outFade[4]) {
		if (detail::LastROutGrass < detail::LastRIn || detail::ReadOuterGrassGridSetting() < 5) {
			outFade[0] = outFade[1] = outFade[2] = outFade[3] = 0.0f;
			return;
		}
		const float nStart = (nearStart > 100.0f) ? nearStart : 7000.0f;
		const float nRange = (nearRange > 100.0f) ? nearRange : 1500.0f;
		// Loaded inner TallGrassGroup cells end near LastRIn * 4096u (~8192u at uGridsToLoad=5).
		// Cap outer-grass fade-in so it reaches 100% density before the 5x5 cell border (8192u), preventing
		// any bald ring or cell-edge density drop even with high INI fGrassStartFadeDistance (e.g. 11200).
		const float innerCellRadius = (float)(std::max)(detail::LastRIn, 1) * 4096.0f;
		const float maxBridgeStart  = (std::max)(innerCellRadius - 1400.0f, 3072.0f);
		const float effStart        = (std::min)(nStart, maxBridgeStart);
		const float effRange        = std::clamp(nRange, 800.0f, 1800.0f);
		const float outerEnd        = ((float)detail::LastROutGrass + 0.15f) * 4096.0f;
		const float innerStart      = std::clamp(effStart - 400.0f, 1024.0f, (std::max)(1024.0f, outerEnd - 2048.0f));
		const float maxInnerEnd     = (detail::LastROutGrass > detail::LastRIn)
			? (std::min)(innerCellRadius, outerEnd - 1024.0f)
			: (outerEnd - 1024.0f);
		const float innerEnd        = std::clamp(effStart + effRange * 0.75f, innerStart + 800.0f, (std::max)(innerStart + 800.0f, maxInnerEnd));
		const float fadeOutStart    = std::clamp((std::max)(outerEnd - 3072.0f, innerEnd + 256.0f), innerEnd, (std::max)(innerEnd, outerEnd - 512.0f));
		outFade[0] = innerStart;
		outFade[1] = innerEnd;
		outFade[2] = fadeOutStart;
		outFade[3] = outerEnd;
	}

	namespace detail {
		template <typename InstT, typename MatAllocFn>
		inline bool PackOuterInstance(
			const CellInst& src,
			const double anchor[3],
			float instFade,
			int32_t cellCheb,
			bool isBush,
			bool isOuterGrass,
			bool isOuterWater,
			bool isTerrainSplat,
			InstT& inst,
			MatAllocFn&& allocMat)
		{
			if (isOuterWater) return false;
			auto resolveSlot = [](int32_t tid) -> UINT {
				if (tid >= 0 && (size_t)tid < Textures.size() && Textures[tid].ready)
					return Textures[tid].slot;
				return 0u;
			};
			const UINT diffSlot = resolveSlot(src.diffTexId);
			if (!isTerrainSplat && !isOuterWater && diffSlot == 0u) return false;

			const UINT normSlot = resolveSlot(src.normTexId);
			const UINT glowSlot = resolveSlot(src.glowTexId);

			inst = {};
			inst.row0[0] = src.rotScale[0]; inst.row0[1] = src.rotScale[1]; inst.row0[2] = src.rotScale[2];
			inst.row0[3] = (float)((double)src.pos[0] - anchor[0]);
			inst.row1[0] = src.rotScale[3]; inst.row1[1] = src.rotScale[4]; inst.row1[2] = src.rotScale[5];
			inst.row1[3] = (float)((double)src.pos[1] - anchor[1]);
			inst.row2[0] = src.rotScale[6]; inst.row2[1] = src.rotScale[7]; inst.row2[2] = src.rotScale[8];
			inst.row2[3] = (float)((double)src.pos[2] - anchor[2]) - ((isOuterWater && cellCheb <= LastRIn) ? 2.0f : 0.0f);

			inst.bmin[0] = src.bmin[0]; inst.bmin[1] = src.bmin[1]; inst.bmin[2] = src.bmin[2];
			inst.bmin[3] = src.alphaRef;
			inst.bmax[0] = src.bmax[0]; inst.bmax[1] = src.bmax[1]; inst.bmax[2] = src.bmax[2];
			inst.bmax[3] = instFade;

			inst.geom[0] = src.firstIndex;
			inst.geom[1] = src.indexCount;
			inst.geom[2] = (UInt32)src.vertexOffset;
			uint32_t fl  = src.flags | 0x0008u | 0x2000u; // HAS_SUN | IS_EXTERIOR
			if (isBush) fl |= 0x00040000u; // GW_FLAG_OUTER_BUSH (tied to grass distance)
			if (((fl >> 8u) & 0xFu) == 0u) fl |= (1u << 8u); // default matClass=1 for non-terrain
			if (!isTerrainSplat && glowSlot == 0u) fl &= ~0x8000u;

			if (isTerrainSplat) {
				inst.geom[3] = fl;
				const UINT d0 = diffSlot;
				const UINT d1 = glowSlot;
				const UINT d2 = resolveSlot(src.extraTexId[0]);
				const UINT d3 = resolveSlot(src.extraTexId[1]);
				const UINT dFall = d0 ? d0 : (d1 ? d1 : (d2 ? d2 : d3));
				inst.tex[0] = d0 ? d0 : dFall;
				inst.tex[1] = d1 ? d1 : dFall;
				inst.tex[2] = d2 ? d2 : dFall;
				inst.tex[3] = d3 ? d3 : dFall;

				const uint32_t nSlots[4] = {
					normSlot,
					resolveSlot(src.extraTexId[2]),
					resolveSlot(src.extraTexId[3]),
					resolveSlot(src.extraTexId[4])
				};
				memcpy(inst.matParams, nSlots, sizeof(nSlots));
				inst.matParams2[0] = 0.0f;
				inst.matParams2[1] = 0.04f;
				inst.matParams2[2] = 10.0f;
				inst.matParams2[3] = -1.0f;
			} else if (isOuterWater) {
				inst.geom[3] = fl;
				inst.tex[0] = diffSlot;
				inst.tex[1] = normSlot ? normSlot : diffSlot;
				inst.tex[2] = 0u;
				inst.tex[3] = 0u;
				inst.matParams[0]  = -1.0f;
				inst.matParams[1]  = 0.0f;
				inst.matParams[2]  = src.emit[0];
				inst.matParams[3]  = src.emit[1];
				inst.matParams2[0] = src.emit[2];
				inst.matParams2[1] = 0.02f;
				inst.matParams2[2] = 10.0f;
				inst.matParams2[3] = -1.0f;
			} else {
				const UINT envMaskSlot = (!isOuterGrass && src.extraTexId[1] >= 0) ? resolveSlot(src.extraTexId[1]) : 0u;
				const bool hasEnvMask  = !isOuterGrass && (src.extraTexId[1] >= 0) && (envMaskSlot != 0u);
				const float emitLuma   = 0.2126f * src.emit[0] + 0.7152f * src.emit[1] + 0.0722f * src.emit[2];
				const bool isEmissive  = emitLuma > 0.25f;

				OuterMatResolved mr = {};
				if (!isOuterGrass && MatResolver && src.diffTexId >= 0 && (size_t)src.diffTexId < Textures.size()) {
					const uint64_t spBits = (std::min<uint64_t>)((uint64_t)(std::clamp(src.specPower, 0.0f, 4096.0f) * 16.0f + 0.5f), 0xFFFFull);
					const uint64_t evBits = (std::min<uint64_t>)((uint64_t)(std::clamp(src.envMapScale, 0.0f, 16.0f) * 256.0f + 0.5f), 0x3FFFull);
					const uint64_t flBits = ((fl & 0x0004u) ? 1ull : 0ull) | ((fl & 0x4000u) ? 2ull : 0ull) | ((fl & 0x8000u) ? 4ull : 0ull);
					const uint64_t mkey = (flBits << 48)
						| (((uint64_t)(uint32_t)src.diffTexId & 0xFFFFull) << 32)
						| (spBits << 16)
						| (evBits << 2)
						| (isEmissive ? 2ull : 0ull)
						| (hasEnvMask ? 1ull : 0ull);
					auto mit = MatCache.find(mkey);
					if (mit != MatCache.end()) {
						mr = mit->second;
					} else {
						MatResolver(Textures[src.diffTexId].path.c_str(), fl, src.envMapScale, hasEnvMask, src.specPower, isEmissive, mr);
						if (MatCache.size() >= 8192u) MatCache.clear();
						MatCache.emplace(mkey, mr);
					}
					if (mr.matClass > 0u && mr.matClass <= 15u)
						fl = (fl & ~0x0F00u) | ((uint32_t)mr.matClass << 8u);
					if ((fl & 0x0002u) != 0u && (((fl >> 8u) & 0xFu) == 1u) &&
						AlphaCoverageMips::IsFoliageTexturePath(Textures[src.diffTexId].path.c_str()))
						fl = (fl & ~0x0F00u) | (5u << 8u);
				}
				const UINT rmaosSlot = (!isOuterGrass && mr.rmaosOn) ? resolveSlot(src.extraTexId[0]) : 0u;

				const bool isSpecular  = (fl & 0x0004u) != 0u;
				const bool isEnvMapped = (fl & 0x4000u) != 0u;
				const bool useEnvMap   = !isOuterGrass && isEnvMapped && mr.envLive && (rmaosSlot == 0u || !mr.rmaosMetalFromMap);
				if (!useEnvMap) fl &= ~0x4000u;
				if (mr.noHighlightGlobal && !isSpecular && !useEnvMap && rmaosSlot == 0u && !mr.resolved.ruleReflective) fl |= 0x0080u;
				inst.geom[3] = fl;

				inst.tex[0] = diffSlot;
				inst.tex[1] = normSlot;
				inst.tex[2] = glowSlot;
				inst.tex[3] = (rmaosSlot != 0u) ? rmaosSlot : (envMaskSlot);

				const float baseShine = std::clamp(src.specPower, 2.0f, 2048.0f);
				const float packedShine = mr.replaceAuthored ? -baseShine : baseShine;
				inst.matParams[0]  = mr.roughMin;
				inst.matParams[1]  = useEnvMap ? (std::clamp(src.envMapScale, 0.0f, 4.0f) * mr.envAmount) : mr.metal;
				inst.matParams[2]  = src.emit[0];
				inst.matParams[3]  = src.emit[1];
				inst.matParams2[0] = src.emit[2];
				if (!isOuterGrass) {
					MaterialResolver::GlobalSettings gs = mr.globals;
					gs.rmaosEnabled = mr.rmaosOn;
					gs.rmaosAoStrength = mr.rmaosAoStrength;
					gs.rmaosMetalFromMap = mr.rmaosMetalFromMap;
					gs.envLive = mr.envLive;
					gs.envAmount = mr.envAmount;
					gs.envNoMask = mr.envNoMask;
					const auto desc = MaterialResolver::BuildGpuDesc(mr.resolved, gs, rmaosSlot, envMaskSlot, 0u);
					inst.matParams2[1] = (float)allocMat(desc);
				} else {
					inst.matParams2[1] = 0.0f;
				}
				inst.matParams2[2] = packedShine;
				inst.matParams2[3] = mr.roughMax;
			}
			return true;
		}
	} // namespace detail

	template <typename InstT, typename UploadFn, typename MatAllocFn>
	inline bool SyncPersistentInstances(
		const double camOrigin[3],
		uint32_t maxInstances,
		double outAnchor[3],
		uint32_t& outTotalCount,
		UploadFn&& uploadSpan,
		MatAllocFn&& allocMat)
	{
		outTotalCount = 0u;
		static std::vector<InstT> sStaticScratch;
		static std::vector<InstT> sTailScratch;
		if (!HasRenderableData() || maxInstances <= 4096u) {
			detail::NearRefsSeen.clear();
			if (sStaticScratch.capacity() > 65536u) std::vector<InstT>().swap(sStaticScratch);
			if (sTailScratch.capacity() > 16384u) std::vector<InstT>().swap(sTailScratch);
			return false;
		}

		if (!detail::HasOuterAnchor ||
		    fabs(camOrigin[0] - detail::OuterAnchor[0]) > 65536.0 ||
		    fabs(camOrigin[1] - detail::OuterAnchor[1]) > 65536.0 ||
		    fabs(camOrigin[2] - detail::OuterAnchor[2]) > 65536.0) {
			detail::OuterAnchor[0] = camOrigin[0];
			detail::OuterAnchor[1] = camOrigin[1];
			detail::OuterAnchor[2] = camOrigin[2];
			detail::HasOuterAnchor   = true;
			detail::StaticInstsDirty = true;
		}
		{
			const uint32_t rev = TheSettingManager ? TheSettingManager->SettingsRevision : 0u;
			const uint32_t matRev = MaterialRules::MaterialRevision();
			if (rev != detail::LastMatSettingsRev || matRev != detail::LastMatRev) {
				detail::LastMatSettingsRev = rev;
				detail::LastMatRev = matRev;
				detail::MatCache.clear();
				detail::StaticInstsDirty = true;
			}
		}
		outAnchor[0] = detail::OuterAnchor[0];
		outAnchor[1] = detail::OuterAnchor[1];
		outAnchor[2] = detail::OuterAnchor[2];

		constexpr uint64_t kHoldMs    = 250ull;
		constexpr uint64_t kFadeMs    = 600ull;
		constexpr uint64_t kHandoffMs = kHoldMs + kFadeMs;
		const uint64_t nowMs = GetTickCount64();

		const uint32_t staticCap = maxInstances - 4096u;

		if (detail::HasFadingGrass) {
			static uint64_t sLastGrassPromoteMs = 0ull;
			bool anyExpired = false;
			bool anyStillInTail = false;
			for (const auto& kd : detail::ActiveGrassKeys) {
				auto cit = detail::GrassCells.find(kd.first);
				if (cit == detail::GrassCells.end() || cit->second.readySinceMs == 0ull) continue;
				if (nowMs >= cit->second.readySinceMs + 500ull)
					anyExpired = true;
				else
					anyStillInTail = true;
			}
			const bool promoteNow = anyExpired && (detail::StaticInstsDirty || (nowMs >= sLastGrassPromoteMs + 500ull));
			if (promoteNow) {
				sLastGrassPromoteMs = nowMs;
				for (const auto& kd : detail::ActiveGrassKeys) {
					auto cit = detail::GrassCells.find(kd.first);
					if (cit != detail::GrassCells.end() && cit->second.readySinceMs != 0ull && nowMs >= cit->second.readySinceMs + 500ull)
						cit->second.readySinceMs = 0ull;
				}
				detail::StaticInstsDirty = true;
			}
			detail::HasFadingGrass = anyStillInTail || (anyExpired && !promoteNow);
		}

		const bool needStaticRebuild = detail::StaticInstsDirty ||
			(detail::StaticTexDirty && (detail::PendingTexIds.empty() || nowMs >= detail::LastStaticRebuildMs + 250ull));
		if (needStaticRebuild) {
			sStaticScratch.clear();
			if (sStaticScratch.capacity() < 4096u) sStaticScratch.reserve(4096u);
			uint32_t bushEmitted = 0u, waterEmitted = 0u, grassEmitted = 0u;
			const int grassGridSetting = detail::ReadOuterGrassGridSetting();

			auto emitStaticCells = [&](const std::vector<std::pair<int64_t, int32_t>>& keys, const std::unordered_map<int64_t, detail::LoadedCell>& cellMap, bool filterObjTree, bool outerClipReady, bool isGrassList) {
				for (const auto& kd : keys) {
					if (sStaticScratch.size() >= staticCap) break;
					auto cit = cellMap.find(kd.first);
					if (cit == cellMap.end()) continue;
					const int32_t cellCheb = (std::max)(std::abs(cit->second.cellX - detail::LastGridX), std::abs(cit->second.cellY - detail::LastGridY));
					if (!isGrassList && cellCheb <= detail::LastRIn) continue;
					if (isGrassList && cit->second.readySinceMs != 0ull) continue;
					if (!filterObjTree && !isGrassList && !outerClipReady) continue;

					for (const detail::CellInst& src : cit->second.insts) {
						if (sStaticScratch.size() >= staticCap) break;
						if (src.disabledCached) continue;
						const bool isTree = (src.xespFlags & 0x80u) != 0u;
						const bool isBush = (src.xespFlags & 0x40u) != 0u;
						if (filterObjTree) {
							if (isBush) {
								if (detail::LastROutGrass < detail::LastRIn || grassGridSetting < 5 || cellCheb > detail::LastROutGrass) continue;
							} else {
								if (!outerClipReady) continue;
								if (isTree ? (cellCheb > detail::LastROutTree) : (cellCheb > detail::LastROutObj)) continue;
							}
						}
						const bool isTerrainSplat = (((src.flags >> 8u) & 0xFu) == 4u);
						const bool isOuterGrass   = (src.flags & 0x00020000u) != 0u;
						const bool isOuterWater   = (src.flags & 0x00080000u) != 0u;

						InstT inst;
						if (!detail::PackOuterInstance(src, detail::OuterAnchor, 1.0f, cellCheb, isBush, isOuterGrass, isOuterWater, isTerrainSplat, inst, allocMat))
							continue;
						if (isBush) bushEmitted++;
						if (isOuterWater) waterEmitted++;
						if (isOuterGrass) grassEmitted++;
						sStaticScratch.push_back(inst);
					}
				}
			};

			emitStaticCells(detail::ActiveTerrainKeys, detail::TerrainCells, false, detail::SmoothTerRadius > 0.0f, false);
			emitStaticCells(detail::ActiveOuterKeys,   detail::Cells,        true,  detail::SmoothObjRadius > 0.0f, false);
			emitStaticCells(detail::ActiveGrassKeys,   detail::GrassCells,   false, true,                           true);

			if (!sStaticScratch.empty()) {
				if (!uploadSpan(0u, sStaticScratch.data(), (uint32_t)sStaticScratch.size()))
					return false;
			}
			detail::StaticInstCount     = (uint32_t)sStaticScratch.size();
			detail::StaticInstsDirty    = false;
			detail::StaticTexDirty      = false;
			detail::LastStaticRebuildMs = nowMs;

			if (!detail::LoggedFirstGrass && grassEmitted > 0u) {
				detail::LoggedFirstGrass = true;
				Logger::Log("UNOFFICIAL OuterRingLod: outer grass active (%u grass batches across %u grass cells, 0B 32-bit VA)",
					grassEmitted, (unsigned)detail::ActiveGrassKeys.size());
			}
			if (!detail::LoggedFirstBush && bushEmitted > 0u) {
				detail::LoggedFirstBush = true;
				Logger::Log("UNOFFICIAL OuterRingLod: outer bushes active (%u bush instances across %u object cells)",
					bushEmitted, (unsigned)detail::ActiveOuterKeys.size());
			}
			if (!detail::LoggedFirstWater && waterEmitted > 0u) {
				detail::LoggedFirstWater = true;
				Logger::Log("UNOFFICIAL OuterRingLod: outer water active (%u water instances across %u terrain + %u object cells)",
					waterEmitted, (unsigned)detail::ActiveTerrainKeys.size(), (unsigned)detail::ActiveOuterKeys.size());
			}
			if (!detail::LoggedFirstRender && detail::StaticInstCount > 0u) {
				detail::LoggedFirstRender = true;
				Logger::Log("UNOFFICIAL OuterRingLod: first persistent outer-ring draw (%u static instances across %u terrain + %u object cells, 0B 32-bit VA)",
					detail::StaticInstCount, (unsigned)detail::ActiveTerrainKeys.size(), (unsigned)detail::ActiveOuterKeys.size());
			}
		}

		// Rebuild ONLY the tiny inner-ring handoff tail (cellCheb <= LastRIn) + newly fading-in grass cells
		sTailScratch.clear();
		const uint32_t tailCap = (maxInstances > detail::StaticInstCount) ? (maxInstances - detail::StaticInstCount) : 0u;
		if (tailCap > 0u && (detail::HasInnerTerTail || detail::HasInnerObjTail || detail::HasFadingGrass)) {
			const int grassGridSetting = detail::ReadOuterGrassGridSetting();
			if (detail::HasInnerTerTail) {
				for (const auto& kd : detail::ActiveTerrainKeys) {
					if (sTailScratch.size() >= tailCap) break;
					auto cit = detail::TerrainCells.find(kd.first);
					if (cit == detail::TerrainCells.end()) continue;
					const int32_t cellCheb = (std::max)(std::abs(cit->second.cellX - detail::LastGridX), std::abs(cit->second.cellY - detail::LastGridY));
					if (cellCheb > detail::LastRIn) continue;

					float cellFade = -1.0f;
					auto rit = detail::InnerLandReadyMs.find(kd.first);
					if (rit != detail::InnerLandReadyMs.end() && nowMs > rit->second + kHoldMs) {
						const uint64_t el = nowMs - (rit->second + kHoldMs);
						if (el >= kFadeMs) continue;
						cellFade = -std::clamp(1.0f - (float)el / (float)kFadeMs, 0.02f, 0.995f);
					}
					for (const detail::CellInst& src : cit->second.insts) {
						if (sTailScratch.size() >= tailCap) break;
						if (src.disabledCached) continue;
						const bool isTerrainSplat = (((src.flags >> 8u) & 0xFu) == 4u);
						const bool isOuterWater   = (src.flags & 0x00080000u) != 0u;
						InstT inst;
						if (detail::PackOuterInstance(src, detail::OuterAnchor, cellFade, cellCheb, false, false, isOuterWater, isTerrainSplat, inst, allocMat))
							sTailScratch.push_back(inst);
					}
				}
			}

			if (detail::HasInnerObjTail) {
				for (const auto& kd : detail::ActiveOuterKeys) {
					if (sTailScratch.size() >= tailCap) break;
					auto cit = detail::Cells.find(kd.first);
					if (cit == detail::Cells.end()) continue;
					const int32_t cellCheb = (std::max)(std::abs(cit->second.cellX - detail::LastGridX), std::abs(cit->second.cellY - detail::LastGridY));
					if (cellCheb > detail::LastRIn) continue;

					auto rit = detail::InnerReadyMs.find(kd.first);
					for (const detail::CellInst& src : cit->second.insts) {
						if (sTailScratch.size() >= tailCap) break;
						if (src.disabledCached) continue;
						const bool isTree = (src.xespFlags & 0x80u) != 0u;
						const bool isBush = (src.xespFlags & 0x40u) != 0u;
						const bool isSpt  = (src.xespFlags & 0x20u) != 0u;
						if (isBush) {
							if (detail::LastROutGrass < detail::LastRIn || grassGridSetting < 5 || cellCheb > detail::LastROutGrass) continue;
						} else {
							if (isTree ? (cellCheb > detail::LastROutTree) : (cellCheb > detail::LastROutObj)) continue;
						}
						if (src.refFid != 0u) {
							if (detail::NearRefsSeen.find(src.refFid) != detail::NearRefsSeen.end()) {
								detail::HandedOffRefs[src.refFid] = { kd.first, detail::TickCounter };
								continue;
							}
							if (detail::HandedOffRefs.find(src.refFid) != detail::HandedOffRefs.end()) continue;
							TESForm* ref = CdeclCall<TESForm*>(0x4839C0, src.refFid);
							if (ref && (ref->flags & 0x800u)) continue;
							if (ref && ref->formType == 0x3Au) {
								TESObjectREFR* refr = (TESObjectREFR*)ref;
								if (!refr->baseForm || refr->baseForm->formType != TESForm::kFormType_StaticCollection) {
									const float dx = refr->pos.x - src.pos[0];
									const float dy = refr->pos.y - src.pos[1];
									const float dz = refr->pos.z - src.pos[2];
									if (dx * dx + dy * dy + dz * dz > 16384.0f) {
										detail::HandedOffRefs[src.refFid] = { kd.first, detail::TickCounter };
										continue;
									}
								}
								if (!isSpt) {
									if (NiNode* rnode = refr->GetNode()) {
										if (BSFadeNode* fn = rnode->IsFadeNode()) {
											if (fn->FadeAlpha >= 0.98f && rit != detail::InnerReadyMs.end() && nowMs > rit->second + 1500ull) {
												detail::HandedOffRefs[src.refFid] = { kd.first, detail::TickCounter };
												continue;
											}
										}
									}
								}
							}
						} else {
							if (rit != detail::InnerReadyMs.end() && nowMs > rit->second + kHandoffMs) continue;
						}
						const bool isTerrainSplat = (((src.flags >> 8u) & 0xFu) == 4u);
						const bool isOuterGrass   = (src.flags & 0x00020000u) != 0u;
						const bool isOuterWater   = (src.flags & 0x00080000u) != 0u;
						InstT inst;
						if (detail::PackOuterInstance(src, detail::OuterAnchor, -1.0f, cellCheb, isBush, isOuterGrass, isOuterWater, isTerrainSplat, inst, allocMat))
							sTailScratch.push_back(inst);
					}
				}
			}

			if (detail::HasFadingGrass) {
				for (const auto& kd : detail::ActiveGrassKeys) {
					if (sTailScratch.size() >= tailCap) break;
					auto cit = detail::GrassCells.find(kd.first);
					if (cit == detail::GrassCells.end() || cit->second.readySinceMs == 0ull) continue;
					const uint64_t el = (nowMs > cit->second.readySinceMs) ? (nowMs - cit->second.readySinceMs) : 0ull;
					const float gFade = (el >= 500ull) ? 1.0f : std::clamp((float)el / 500.0f, 0.02f, 0.995f);
					const int32_t cellCheb = (std::max)(std::abs(cit->second.cellX - detail::LastGridX), std::abs(cit->second.cellY - detail::LastGridY));
					for (const detail::CellInst& src : cit->second.insts) {
						if (sTailScratch.size() >= tailCap) break;
						if (src.disabledCached) continue;
						const bool isOuterGrass = (src.flags & 0x00020000u) != 0u;
						InstT inst;
						if (detail::PackOuterInstance(src, detail::OuterAnchor, gFade, cellCheb, false, isOuterGrass, false, false, inst, allocMat))
							sTailScratch.push_back(inst);
					}
				}
			}
			if (!sTailScratch.empty()) {
				if (!uploadSpan(detail::StaticInstCount, sTailScratch.data(), (uint32_t)sTailScratch.size()))
					return false;
			}
		}

		detail::NearRefsSeen.clear();
		outTotalCount = detail::StaticInstCount + (uint32_t)sTailScratch.size();
		return outTotalCount > 0u;
	}

	template <typename ShadowInstVec, typename IndCmdVec>
	inline uint32_t BuildSunShadowInstances(
		const double camOrigin[3],
		const float vpRows[4][4],
		float minCasterRadius,
		bool twoSidedGlobal,
		float landDrop,
		uint32_t instBase,
		uint32_t maxNewInsts,
		ShadowInstVec& outInsts,
		IndCmdVec outBuckets[4],
		int sunCascadeIdx = 1)
	{
		if (!HasRenderableData() || !maxNewInsts) return 0u;
		const bool drawObjs = !detail::ActiveOuterKeys.empty();
		const bool drawTer  = !detail::ActiveTerrainKeys.empty();
		if (!drawObjs && !drawTer) return 0u;
		const uint64_t nowMs = GetTickCount64();
		constexpr uint64_t kHandoffMs = 850ull; // matches kHoldMs (250) + kFadeMs (600) in Tick/BuildInstances

		float planes[6][4];
		float planeLens[6];
		for (int c = 0; c < 4; c++) {
			planes[0][c] = vpRows[3][c] + vpRows[0][c];
			planes[1][c] = vpRows[3][c] - vpRows[0][c];
			planes[2][c] = vpRows[3][c] + vpRows[1][c];
			planes[3][c] = vpRows[3][c] - vpRows[1][c];
			planes[4][c] = vpRows[2][c];
			planes[5][c] = vpRows[3][c] - vpRows[2][c];
		}
		for (int p = 0; p < 6; p++) {
			planeLens[p] = sqrtf(planes[p][0] * planes[p][0] + planes[p][1] * planes[p][1] + planes[p][2] * planes[p][2]);
		}
		auto boxOutsideLight = [&](const float b0[3], const float b1[3]) -> bool {
			const float cx = 0.5f * (b0[0] + b1[0]);
			const float cy = 0.5f * (b0[1] + b1[1]);
			const float cz = 0.5f * (b0[2] + b1[2]);
			const float ex = 0.5f * (b1[0] - b0[0]);
			const float ey = 0.5f * (b1[1] - b0[1]);
			const float ez = 0.5f * (b1[2] - b0[2]);
			for (int p = 0; p < 6; p++) {
				const float d = planes[p][0] * cx + planes[p][1] * cy + planes[p][2] * cz + planes[p][3];
				const float r = fabsf(planes[p][0]) * ex + fabsf(planes[p][1]) * ey + fabsf(planes[p][2]) * ez;
				if (d + r < -16.0f * planeLens[p]) return true;
			}
			return false;
		};

		const float minRadSq = minCasterRadius * minCasterRadius;
		const float objMaxDist = detail::SmoothObjRadius;
		const float objMaxDistSq = objMaxDist * objMaxDist;
		const bool anyHandedOff = !detail::HandedOffRefs.empty();
		uint32_t emitted = 0u;

		auto emitShadowCells = [&](const std::vector<std::pair<int64_t, int32_t>>& keys, const std::unordered_map<int64_t, detail::LoadedCell>& cellMap, bool isTerrain) {
			const int32_t cas0MaxD2 = 2 * detail::LastRIn * detail::LastRIn;
			for (const auto& kd : keys) {
				if (emitted >= maxNewInsts) break;
				if (sunCascadeIdx == 0 && kd.second > cas0MaxD2) break;
				auto cit = cellMap.find(kd.first);
				if (cit == cellMap.end()) continue;
				const detail::LoadedCell& cell = cit->second;
				if (cell.shadowInstIndices.empty()) continue;
				const int32_t cellCheb = (std::max)(std::abs(cell.cellX - detail::LastGridX), std::abs(cell.cellY - detail::LastGridY));
				if (sunCascadeIdx == 0 && cellCheb > detail::LastRIn) continue;
				if (cellCheb > detail::LastRIn) {
					if (isTerrain ? (detail::SmoothTerRadius <= 0.0f) : (detail::SmoothObjRadius <= 0.0f)) continue;
				} else if (isTerrain) {
					auto rit = detail::InnerLandReadyMs.find(kd.first);
					if (rit != detail::InnerLandReadyMs.end() && nowMs >= rit->second + kHandoffMs) continue;
				}
				const bool inInnerRing = (cellCheb <= detail::LastRIn);
				bool innerFallbackDone = false;
				if (inInnerRing) {
					auto innerReadyIt = detail::InnerReadyMs.find(kd.first);
					innerFallbackDone = (innerReadyIt != detail::InnerReadyMs.end() && nowMs >= innerReadyIt->second + kHandoffMs);
				}

				const float zDrop = isTerrain ? landDrop : 0.0f;
				const float zLo = (cell.bminZ <= cell.bmaxZ) ? (cell.bminZ - (float)camOrigin[2] - zDrop) : -32768.0f;
				const float zHi = (cell.bminZ <= cell.bmaxZ) ? (cell.bmaxZ - (float)camOrigin[2] - zDrop) : 32768.0f;
				const float cb0[3] = {
					(float)((double)cell.cellX * 4096.0 - camOrigin[0]) - 512.0f,
					(float)((double)cell.cellY * 4096.0 - camOrigin[1]) - 512.0f,
					zLo
				};
				const float cb1[3] = {
					(float)((double)(cell.cellX + 1) * 4096.0 - camOrigin[0]) + 512.0f,
					(float)((double)(cell.cellY + 1) * 4096.0 - camOrigin[1]) + 512.0f,
					zHi
				};
				if (boxOutsideLight(cb0, cb1)) continue;

				for (uint32_t sIdx : cell.shadowInstIndices) {
					const detail::CellInst& src = cell.insts[sIdx];
					if (emitted >= maxNewInsts) break;
					if (!isTerrain) {
						if (sunCascadeIdx >= 3 && (src.xespFlags & 0x40u) != 0u) continue; // skip bushes only from Cascade 3
						if ((src.flags & 0x00020000u) != 0u) continue;
						const bool isTree = (src.xespFlags & 0x80u) != 0u;
						const bool isBush = (src.xespFlags & 0x40u) != 0u;
						if (isBush ? (cellCheb > detail::LastROutGrass) : (isTree ? (cellCheb > detail::LastROutTree) : (cellCheb > detail::LastROutObj))) continue;
						if (inInnerRing) {
							if (src.refFid != 0u) {
								if (anyHandedOff && detail::HandedOffRefs.find(src.refFid) != detail::HandedOffRefs.end()) continue;
							} else if (innerFallbackDone) {
								continue;
							}
						}
					}

					if (src.disabledCached || src.notCastShadowCached) continue;

					const float rx = (float)((double)src.pos[0] - camOrigin[0]);
					const float ry = (float)((double)src.pos[1] - camOrigin[1]);
					const float rz = (float)((double)src.pos[2] - camOrigin[2]) - zDrop;
					if (!isTerrain && !inInnerRing && (rx * rx + ry * ry) > objMaxDistSq) continue;

					if (!isTerrain && minCasterRadius > 0.0f && cellCheb > detail::LastRIn + 1 && (src.boundRadius * src.boundRadius) < minRadSq)
						continue;

					const float wb0[3] = { rx + src.worldOffMin[0], ry + src.worldOffMin[1], rz + src.worldOffMin[2] };
					const float wb1[3] = { rx + src.worldOffMax[0], ry + src.worldOffMax[1], rz + src.worldOffMax[2] };
					if (boxOutsideLight(wb0, wb1)) continue;

					const bool wantAlpha = !isTerrain && ((src.flags & 0x0002u) != 0u);
					UINT diffSlot = 0u;
					if (wantAlpha) {
						const int32_t tid = src.diffTexId;
						if (tid < 0 || (size_t)tid >= detail::Textures.size() || !detail::Textures[tid].ready || detail::Textures[tid].slot == 0u)
							continue;
						diffSlot = detail::Textures[tid].slot;
					}

					const bool instTwoSided = twoSidedGlobal || (!isTerrain && ((src.flags & 0x0001u) != 0u));
					const int bucket = (wantAlpha ? 2 : 0) + (instTwoSided ? 1 : 0);

					typename ShadowInstVec::value_type inst = {};
					inst.row0[0] = src.rotScale[0]; inst.row0[1] = src.rotScale[1]; inst.row0[2] = src.rotScale[2]; inst.row0[3] = rx;
					inst.row1[0] = src.rotScale[3]; inst.row1[1] = src.rotScale[4]; inst.row1[2] = src.rotScale[5]; inst.row1[3] = ry;
					inst.row2[0] = src.rotScale[6]; inst.row2[1] = src.rotScale[7]; inst.row2[2] = src.rotScale[8]; inst.row2[3] = rz;
					inst.info[0] = 0u;
					inst.info[1] = diffSlot;

					const uint32_t globalInstIdx = instBase + (uint32_t)outInsts.size();
					outInsts.push_back(inst);
					outBuckets[bucket].push_back({ src.indexCount, 1u, src.firstIndex, (SInt32)src.vertexOffset, globalInstIdx });
					emitted++;
				}
			}
		};

		if (drawTer)  emitShadowCells(detail::ActiveTerrainKeys, detail::TerrainCells, true);
		if (drawObjs) emitShadowCells(detail::ActiveOuterKeys,   detail::Cells,        false);

		if (!detail::LoggedFirstShadow && emitted > 0u) {
			detail::LoggedFirstShadow = true;
			Logger::Log("UNOFFICIAL OuterRingLod: sun shadow casters active (%u instances rendered into sun cascades)", emitted);
		}
		return emitted;
	}

	template <typename ShadowInstVec, typename CmdVec>
	inline uint32_t BuildReflCubeInstances(
		const double camOrigin[3],
		const float vpRows[4][4],
		bool twoSidedGlobal,
		uint32_t instBase,
		uint32_t maxNewInsts,
		ShadowInstVec& outInsts,
		CmdVec outBuckets[4])
	{
		if (!HasRenderableData() || !maxNewInsts) return 0u;
		const uint64_t nowMs = GetTickCount64();
		constexpr uint64_t kHandoffMs = 850ull;
		float planes[6][4];
		float planeLens[6];
		for (int c = 0; c < 4; c++) {
			planes[0][c] = vpRows[3][c] + vpRows[0][c];
			planes[1][c] = vpRows[3][c] - vpRows[0][c];
			planes[2][c] = vpRows[3][c] + vpRows[1][c];
			planes[3][c] = vpRows[3][c] - vpRows[1][c];
			planes[4][c] = vpRows[2][c];
			planes[5][c] = vpRows[3][c] - vpRows[2][c];
		}
		for (int p = 0; p < 6; p++) {
			planeLens[p] = sqrtf(planes[p][0] * planes[p][0] + planes[p][1] * planes[p][1] + planes[p][2] * planes[p][2]);
		}
		auto boxOutside = [&](const float b0[3], const float b1[3]) -> bool {
			const float cx = 0.5f * (b0[0] + b1[0]);
			const float cy = 0.5f * (b0[1] + b1[1]);
			const float cz = 0.5f * (b0[2] + b1[2]);
			const float ex = 0.5f * (b1[0] - b0[0]);
			const float ey = 0.5f * (b1[1] - b0[1]);
			const float ez = 0.5f * (b1[2] - b0[2]);
			for (int p = 0; p < 6; p++) {
				const float d = planes[p][0] * cx + planes[p][1] * cy + planes[p][2] * cz + planes[p][3];
				const float r = fabsf(planes[p][0]) * ex + fabsf(planes[p][1]) * ey + fabsf(planes[p][2]) * ez;
				if (d + r < -16.0f * planeLens[p]) return true;
			}
			return false;
		};

		const float objMaxDist = detail::SmoothObjRadius;
		uint32_t emitted = 0u;

		auto emitReflCells = [&](const std::vector<std::pair<int64_t, int32_t>>& keys, const std::unordered_map<int64_t, detail::LoadedCell>& cellMap, bool isTerrain) {
			for (const auto& kd : keys) {
				if (emitted >= maxNewInsts) break;
				auto cit = cellMap.find(kd.first);
				if (cit == cellMap.end()) continue;
				const detail::LoadedCell& cell = cit->second;
				const int32_t cellCheb = (std::max)(std::abs(cell.cellX - detail::LastGridX), std::abs(cell.cellY - detail::LastGridY));
				if (cellCheb > detail::LastRIn) {
					if (isTerrain ? (detail::SmoothTerRadius <= 0.0f) : (detail::SmoothObjRadius <= 0.0f)) continue;
				} else if (isTerrain) {
					auto rit = detail::InnerLandReadyMs.find(kd.first);
					if (rit != detail::InnerLandReadyMs.end() && nowMs >= rit->second + kHandoffMs) continue;
				}
				auto innerReadyIt = detail::InnerReadyMs.find(kd.first);
				const bool innerFallbackDone = (cellCheb <= detail::LastRIn) &&
					(innerReadyIt != detail::InnerReadyMs.end() && nowMs >= innerReadyIt->second + kHandoffMs);

				const float cb0[3] = {
					(float)((double)cell.cellX * 4096.0 - camOrigin[0]) - 512.0f,
					(float)((double)cell.cellY * 4096.0 - camOrigin[1]) - 512.0f,
					-32768.0f
				};
				const float cb1[3] = {
					(float)((double)(cell.cellX + 1) * 4096.0 - camOrigin[0]) + 512.0f,
					(float)((double)(cell.cellY + 1) * 4096.0 - camOrigin[1]) + 512.0f,
					32768.0f
				};
				if (boxOutside(cb0, cb1)) continue;

				for (const detail::CellInst& src : cell.insts) {
					if (emitted >= maxNewInsts) break;
					if ((src.flags & (0x00020000u | 0x00040000u | 0x00080000u)) != 0u) continue;
					if (!isTerrain) {
						const bool isTree = (src.xespFlags & 0x80u) != 0u;
						const bool isBush = (src.xespFlags & 0x40u) != 0u;
						if (isBush || cellCheb > (isTree ? detail::LastROutTree : detail::LastROutObj)) continue;
						if (cellCheb <= detail::LastRIn) {
							if (src.refFid != 0u) {
								if (detail::HandedOffRefs.find(src.refFid) != detail::HandedOffRefs.end()) continue;
							} else if (innerFallbackDone) {
								continue;
							}
						}
					}

					if (src.disabledCached) continue;

					const float rx = (float)((double)src.pos[0] - camOrigin[0]);
					const float ry = (float)((double)src.pos[1] - camOrigin[1]);
					const float rz = (float)((double)src.pos[2] - camOrigin[2]);
					if (!isTerrain && cellCheb > detail::LastRIn && (rx * rx + ry * ry) > objMaxDist * objMaxDist) continue;

					if (!isTerrain && (src.boundRadius * src.boundRadius) < 256.0f) continue;

					const float wb0[3] = { rx + src.worldOffMin[0], ry + src.worldOffMin[1], rz + src.worldOffMin[2] };
					const float wb1[3] = { rx + src.worldOffMax[0], ry + src.worldOffMax[1], rz + src.worldOffMax[2] };
					if (boxOutside(wb0, wb1)) continue;

					if (src.diffTexId < 0 || (size_t)src.diffTexId >= detail::Textures.size() ||
						!detail::Textures[src.diffTexId].ready || detail::Textures[src.diffTexId].slot == 0u)
						continue;
					const UINT diffSlot = detail::Textures[src.diffTexId].slot;

					UINT glowSlot = 0u;
					if (!isTerrain && src.glowTexId >= 0 && (size_t)src.glowTexId < detail::Textures.size() &&
						detail::Textures[src.glowTexId].ready)
						glowSlot = detail::Textures[src.glowTexId].slot;

					const bool wantAlpha = !isTerrain && ((src.flags & 0x0002u) != 0u);
					const bool instTwoSided = twoSidedGlobal || (!isTerrain && ((src.flags & 0x0001u) != 0u));
					const int bucket = (wantAlpha ? 2 : 0) + (instTwoSided ? 1 : 0);

					typename ShadowInstVec::value_type inst = {};
					inst.row0[0] = src.rotScale[0]; inst.row0[1] = src.rotScale[1]; inst.row0[2] = src.rotScale[2]; inst.row0[3] = rx;
					inst.row1[0] = src.rotScale[3]; inst.row1[1] = src.rotScale[4]; inst.row1[2] = src.rotScale[5]; inst.row1[3] = ry;
					inst.row2[0] = src.rotScale[6]; inst.row2[1] = src.rotScale[7]; inst.row2[2] = src.rotScale[8]; inst.row2[3] = rz;
					inst.info[0] = (!isTerrain && (src.flags & 0x1000u) != 0u) ? 0x1000u : 0u;
					inst.info[1] = diffSlot;
					inst.info[2] = 0u;
					inst.info[3] = glowSlot;

					const uint32_t globalInstIdx = instBase + (uint32_t)outInsts.size();
					outInsts.push_back(inst);
					outBuckets[bucket].push_back({ src.indexCount, 1u, src.firstIndex, (SInt32)src.vertexOffset, globalInstIdx });
					emitted++;
				}
			}
		};

		if (!detail::ActiveTerrainKeys.empty() && detail::OuterVertBuf && detail::OuterIdxBuf)
			emitReflCells(detail::ActiveTerrainKeys, detail::TerrainCells, true);
		if (!detail::ActiveOuterKeys.empty() && detail::OuterVertBuf && detail::OuterIdxBuf)
			emitReflCells(detail::ActiveOuterKeys, detail::Cells, false);
		return emitted;
	}

} // namespace OuterRingLod
