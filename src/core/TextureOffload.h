#pragma once
// UNOFFICIAL 2026-12-17 (Tier 3 VRAM — TextureOffload v2): UE5-style Mip-Tail Texture Streaming Pool.
// Keeps FalloutNV.exe 32-bit VA AND 64-bit GPU VRAM bounded even in 30+ GB 2K/4K modded worldspaces:
//   - Observes static world BSShaderPPLightingProperty / Lighting30ShaderProperty textures (>= TextureOffloadMinDim).
//   - State 1 (MipTail, NVR_ASSET_TEX_POOL_MIPTAIL, priority 0.75): always-resident <= 256x256 mip chain (~64 KB each).
//     Installed immediately via 1x1 D3D9 stub + DXVK SetTextureOverride + COM OffloadLease, releasing 98% of the
//     original 2K/4K D3D9 texture's VRAM right away (even under Critical/OverBudget pressure, because it is net-freeing).
//   - State 2 (FullRes, NVR_ASSET_TEX_POOL_OFFLOAD, priority 0.40): promoted asynchronously in camera-distance order
//     within a VramGovernor-scaled streaming pool budget (Normal 100%, Elevated 60%, Critical 30% + 1024px cap,
//     OverBudget 15% + pause promotes).
//   - Atomic swap: SetTextureOverride(stub, fullImg/tailImg) + GpuDrivenWorld::ForgetSourceTexture(stub) + 10-frame
//     GPU-safe deferred release of demoted full-res handles.
//   - Worldspace transition flush: demotes all unseen FullRes textures back to MipTail 1.5s after worldspace switch
//     so POOL_OFFLOAD 32 MiB slabs drain and free back to the OS automatically.
//   - Strictly excludes UI/menus, FaceGen/characters/actors, landscape/terrain, cubemaps, dynamic/RT/CPU-locked textures.

#include <d3d9.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cfloat>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "AssetBank.h"
#include "../NewVegas/nvse/Game.h"
#include "../NewVegas/nvse/GameNi.h"
#include "../NewVegas/Managers.h"
#include "../core/SettingManager.h"
#include "HookTimer.h"

namespace GpuDrivenWorld { void ForgetSourceTexture(IDirect3DBaseTexture9* dTex); }
namespace OuterRingLod { bool IsStreamingHot(); }

namespace TextureOffload {

	constexpr uint32_t kMipTailMaxDim       = 256u;
	constexpr uint32_t kGpuSafeReleaseDelay = 10u;  // frames (> 6-present bindless retirement)
	constexpr uint32_t kDemoteCooldownFrames = 180u;

	struct StreamingPolicy {
		uint64_t fullCapBytes    = 0ull;
		uint32_t fullCapCount    = 0u;
		uint32_t targetMaxDim    = 0u;     // 0 = native full res, 1024 = critical pressure cap
		uint32_t maxFullInFlight = 16u;
		uint32_t demoteIdleMs    = 30000u; // demote unseen FullRes after this idle time
		bool     allowPromotes   = true;
	};

	inline StreamingPolicy ComputeStreamingPolicy(uint32_t vramMB, bool hasSlabs, AssetBank::VramPressure pressure) {
		StreamingPolicy p = {};
		uint64_t baseBytes = 0ull;
		uint32_t baseCount = 0u;
		if (vramMB > 0u && vramMB <= 8704u) {
			baseBytes = hasSlabs ? (1024ull << 20) : (512ull << 20);
			baseCount = hasSlabs ? 1024u : 320u;
		} else if (vramMB > 0u && vramMB <= 12800u) {
			baseBytes = 2048ull << 20;
			baseCount = hasSlabs ? 1536u : 1024u;
		} else {
			baseBytes = 3584ull << 20;
			baseCount = hasSlabs ? 2560u : 1536u;
		}

		switch (pressure) {
			case AssetBank::VramPressure::Normal:
				p.fullCapBytes    = baseBytes;
				p.fullCapCount    = baseCount;
				p.targetMaxDim    = 0u;
				p.maxFullInFlight = 16u;
				p.demoteIdleMs    = 30000u;
				p.allowPromotes   = true;
				break;
			case AssetBank::VramPressure::Elevated:
				p.fullCapBytes    = (baseBytes * 60ull) / 100ull;
				p.fullCapCount    = (baseCount * 65u) / 100u;
				p.targetMaxDim    = 0u;
				p.maxFullInFlight = 8u;
				p.demoteIdleMs    = 12000u;
				p.allowPromotes   = true;
				break;
			case AssetBank::VramPressure::Critical:
				p.fullCapBytes    = (baseBytes * 30ull) / 100ull;
				p.fullCapCount    = (baseCount * 40u) / 100u;
				p.targetMaxDim    = 1024u;
				p.maxFullInFlight = 4u;
				p.demoteIdleMs    = 4000u;
				p.allowPromotes   = true;
				break;
			case AssetBank::VramPressure::OverBudget:
			default:
				p.fullCapBytes    = (baseBytes * 15ull) / 100ull;
				p.fullCapCount    = (baseCount * 20u) / 100u;
				p.targetMaxDim    = 1024u;
				p.maxFullInFlight = 0u;
				p.demoteIdleMs    = 1500u;
				p.allowPromotes   = false;
				break;
		}
		return p;
	}

namespace detail {

	// {6F2D8C9A-4B1E-4A7F-915C-3E8210D4A801}
	static const GUID kOffloadLeaseGuid = {
		0x6f2d8c9au, 0x4b1eu, 0x4a7fu, { 0x91u, 0x5cu, 0x3eu, 0x82u, 0x10u, 0xd4u, 0xa8u, 0x01u }
	};

	struct ReadyImage {
		ID3D9NvrExtSharedImage* image = nullptr;
		uint64_t remoteId   = 0;
		uint32_t width      = 0;
		uint32_t height     = 0;
		uint32_t vkFormat   = 0;
		uint64_t vramBytes  = 0;
		uint32_t readyFrame = 0;
	};

	struct StreamEntry {
		uint64_t                entryId = 0;
		std::string             normPath;
		IDirect3DBaseTexture9*  stub = nullptr; // non-owning; stub's ComPrivateData holds OffloadLease -> this entry

		// Always-resident mip-tail (<= 256x256, POOL_MIPTAIL)
		ID3D9NvrExtSharedImage* tailImg      = nullptr;
		uint64_t                tailRemoteId = 0;
		uint64_t                tailBytes    = 0;
		uint32_t                tailW        = 0;
		uint32_t                tailH        = 0;

		// Optional promoted full-res image (POOL_OFFLOAD)
		ID3D9NvrExtSharedImage* fullImg      = nullptr;
		uint64_t                fullRemoteId = 0;
		uint64_t                fullBytes    = 0;
		uint32_t                fullW        = 0;
		uint32_t                fullH        = 0;
		uint32_t                fullMaxDim   = 0; // 0 = native, 1024 = capped under Critical pressure

		uint32_t origMaxDim        = 0;
		uint32_t lastSeenFrame     = 0;
		uint64_t lastSeenMs        = 0;
		float    minDistSq         = FLT_MAX;
		uint64_t fullReqId         = 0;
		uint32_t reqFullMaxDim     = 0;
		uint32_t lastDemoteFrame   = 0;
		bool     fullFailed        = false;
		std::atomic<bool> dead{ false };
	};

	struct TailInFlightReq {
		uint64_t    reqId = 0;
		std::string normPath;
	};

	struct FullInFlightReq {
		uint64_t reqId     = 0;
		uint64_t entryId   = 0;
		uint32_t reqMaxDim = 0;
	};

	struct RetiredOrig {
		IDirect3DBaseTexture9* orig = nullptr;
		uint32_t retireFrame = 0;
	};

	struct DeferredGpuRelease {
		ID3D9NvrExtSharedImage* image    = nullptr;
		uint64_t                remoteId = 0;
		uint32_t                readyFrame = 0;
	};

	inline bool ShutdownRegistered = false;
	inline bool ShuttingDown       = false;
	inline bool Enabled            = false;
	inline uint32_t MinDim         = 1024u;
	inline uint32_t CurrentFrame   = 0u;
	inline uint64_t CurrentMs      = 0ull;
	inline uint64_t NextEntryId    = 1ull;
	inline ID3D9NvrExtAsset* AssetExt = nullptr;

	inline std::unordered_map<const IDirect3DBaseTexture9*, std::shared_ptr<StreamEntry>> EntriesByStub;
	inline std::unordered_map<uint64_t, std::shared_ptr<StreamEntry>>                     EntriesById;
	inline std::unordered_set<const IDirect3DBaseTexture9*>                               SkippedOrigs;
	inline std::unordered_map<std::string, ReadyImage>                                    ReadyTailsByPath;
	inline std::unordered_set<std::string>                                                TailInFlightPaths;
	inline std::unordered_set<std::string>                                                FailedPaths;
	inline std::vector<TailInFlightReq>                                                   TailInFlight;
	inline std::vector<FullInFlightReq>                                                   FullInFlight;
	inline std::vector<RetiredOrig>                                                       RetiredOrigs;
	inline std::vector<DeferredGpuRelease>                                                DeferredReleases;

	inline uint32_t TotalOffloadedCount = 0u;
	inline uint32_t TotalPromotes       = 0u;
	inline uint32_t TotalDemotes        = 0u;
	inline uint64_t LiveTailBytes       = 0ull;
	inline uint32_t LiveTailCount       = 0u;
	inline uint64_t LiveFullBytes       = 0ull;
	inline uint32_t LiveFullCount       = 0u;
	inline uint64_t LastTelemetryLogMs  = 0ull;

	inline bool     WsDemotePending     = false;
	inline uint64_t WsDemoteCutoffMs    = 0ull;
	inline uint64_t WsDemoteReadyAtMs   = 0ull;
	inline uint32_t WsDemoteCount       = 0u;
	inline uint64_t WsDemoteBytes       = 0ull;

	inline std::mutex ForgetMutex;
	inline std::vector<IDirect3DBaseTexture9*>         PendingForgetStubs;
	inline std::vector<std::shared_ptr<StreamEntry>>   PendingDeadEntries;

	// Attached to each 1x1 D3D9 stub via SetPrivateData(D3DSPD_IUNKNOWN).
	// May be released from any Gamebryo thread; queues entry teardown back onto the main render thread.
	class OffloadLease final : public IUnknown {
	public:
		explicit OffloadLease(std::shared_ptr<StreamEntry> entry)
			: m_entry(std::move(entry)) {}

		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
			if (!ppv) return E_POINTER;
			if (IsEqualIID(riid, IID_IUnknown)) {
				*ppv = static_cast<IUnknown*>(this);
				AddRef();
				return S_OK;
			}
			*ppv = nullptr;
			return E_NOINTERFACE;
		}

		ULONG STDMETHODCALLTYPE AddRef() override {
			return (ULONG)InterlockedIncrement(&m_refs);
		}

		ULONG STDMETHODCALLTYPE Release() override {
			const LONG r = InterlockedDecrement(&m_refs);
			if (r == 0) {
				delete this;
				return 0;
			}
			return (ULONG)r;
		}

	private:
		~OffloadLease() {
			if (m_entry) {
				m_entry->dead.store(true, std::memory_order_release);
				if (!ShuttingDown) {
					std::lock_guard<std::mutex> lk(ForgetMutex);
					PendingDeadEntries.push_back(std::move(m_entry));
				}
			}
		}

		volatile LONG                m_refs = 1;
		std::shared_ptr<StreamEntry> m_entry;
	};

	inline void QueueGpuRelease(ID3D9NvrExtSharedImage* img, uint64_t remoteId, uint32_t delayFrames = kGpuSafeReleaseDelay) {
		if (!img && !remoteId) return;
		DeferredReleases.push_back({ img, remoteId, CurrentFrame + delayFrames });
	}

	inline void DrainDeferredReleases(uint32_t frameId, bool forceAll = false) {
		for (size_t i = 0; i < DeferredReleases.size(); ) {
			if (forceAll || (int32_t)(frameId - DeferredReleases[i].readyFrame) >= 0) {
				if (DeferredReleases[i].image) DeferredReleases[i].image->Release();
				if (DeferredReleases[i].remoteId && AssetBank::IsReady())
					AssetBank::ReleaseRemoteResource(DeferredReleases[i].remoteId);
				DeferredReleases[i] = DeferredReleases.back();
				DeferredReleases.pop_back();
			} else {
				i++;
			}
		}
	}

	inline bool DemoteEntryToTail(StreamEntry& e) {
		if (!e.fullImg || !e.tailImg || !e.stub || !AssetExt) return false;
		if (FAILED(AssetExt->SetTextureOverride(e.stub, e.tailImg)))
			return false;

		GpuDrivenWorld::ForgetSourceTexture(e.stub);

		if (LiveFullBytes >= e.fullBytes) LiveFullBytes -= e.fullBytes;
		else LiveFullBytes = 0ull;
		if (LiveFullCount > 0u) LiveFullCount--;

		QueueGpuRelease(e.fullImg, e.fullRemoteId, kGpuSafeReleaseDelay);
		e.fullImg         = nullptr;
		e.fullRemoteId    = 0;
		e.fullBytes       = 0;
		e.fullW           = 0;
		e.fullH           = 0;
		e.fullMaxDim      = 0;
		e.lastDemoteFrame = CurrentFrame;
		TotalDemotes++;
		return true;
	}

	inline void ReadSettings() {
		Enabled = false;
		MinDim  = 1024u;
		if (!TheSettingManager) return;

		SettingManager::Configuration::ConfigNode node;
		if (TheSettingManager->Config.FillNode(&node, "Main.Main.Performance", "TextureOffload"))
			Enabled = node.BoolValue;
		if (TheSettingManager->Config.FillNode(&node, "Main.Main.Performance", "TextureOffloadMinDim"))
			MinDim = (uint32_t)std::clamp(node.IntValue, 512, 4096);
		if (Enabled) {
			const bool rtExt = TheSettingManager->Config.FillNode(&node, "Main.Main.RayTracing", "RTExteriors") && node.BoolValue;
			const bool rtInt = TheSettingManager->Config.FillNode(&node, "Main.Main.RayTracing", "RTInteriors") && node.BoolValue;
			const bool hitTex = !TheSettingManager->Config.FillNode(&node, "Main.Main.RayTracing", "HitTextures") || node.BoolValue;
			if ((rtExt || rtInt) && hitTex) {
				Enabled = false;
				static bool sLoggedRtGuard = false;
				if (!sLoggedRtGuard) {
					sLoggedRtGuard = true;
					Logger::Log("UNOFFICIAL TextureOffload: paused while RayTracing HitTextures is active (1x1 stubs break RT HitTextures sampling)");
				}
			}
		}
	}

	inline std::string NormalizeTexPath(const char* raw) {
		if (!raw || !raw[0]) return {};
		std::string s = raw;
		for (char& c : s) {
			if (c == '/') c = '\\';
			else c = (char)std::tolower((unsigned char)c);
		}
		while (!s.empty() && s.front() == '\\') s.erase(s.begin());
		if (s.rfind("data\\", 0) == 0) s.erase(0, 5);
		if (s.rfind("textures\\", 0) != 0) s.insert(0, "textures\\");
		if (s.size() < 5 || s.compare(s.size() - 4, 4, ".dds") != 0) return {};
		return s;
	}

	inline bool HasAnySubstr(const std::string& hay, std::initializer_list<const char*> needles) {
		for (const char* n : needles) {
			if (hay.find(n) != std::string::npos) return true;
		}
		return false;
	}

	inline bool IsPathAllowed(const std::string& p) {
		if (p.empty() || p.size() >= 256u) return false;
		// UI / menus / fonts / Pip-Boy / map
		if (HasAnySubstr(p, {
			"interface\\", "menus\\", "fonts\\", "pipboy", "\\loading", "hud\\", "cursor", "shared\\", "map\\"
		})) return false;
		// FaceGen / characters / actors / creatures / skin / hair / eyes / gear
		if (HasAnySubstr(p, {
			"characters\\", "actors\\", "creatures\\", "facegen",
			"\\head", "\\eyes", "_eyes", "\\hair", "_hair",
			"\\skin", "_skin", "armor\\", "clothes",
			"\\hand", "_hand", "\\body", "_body", "\\face", "_face",
			"\\beard", "_beard", "\\brow", "_brow", "\\teeth", "_teeth", "\\mouth", "_mouth"
		})) return false;
		// Landscape / terrain / LOD / sky / water / FX / decals / particles / PBR sidecars
		if (HasAnySubstr(p, {
			"landscape\\", "terrain\\", "lod\\", "sky\\", "water\\", "effects\\",
			"blood", "decal", "particles", "_rmaos.dds", "_coat.dds"
		})) return false;
		return true;
	}

	inline bool IsSurfaceEligible(IDirect3DBaseTexture9* orig, uint32_t minDim, uint32_t* outMaxDim = nullptr) {
		if (!orig || orig->GetType() != D3DRTYPE_TEXTURE) return false;
		IDirect3DTexture9* tex2d = static_cast<IDirect3DTexture9*>(orig);
		D3DSURFACE_DESC desc = {};
		if (FAILED(tex2d->GetLevelDesc(0u, &desc))) return false;
		if (desc.Usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL | D3DUSAGE_DYNAMIC)) return false;
		if (desc.Pool == D3DPOOL_SYSTEMMEM || desc.Pool == D3DPOOL_SCRATCH) return false;
		if (desc.Width <= 1u && desc.Height <= 1u) return false;
		const uint32_t maxD = (std::max)(desc.Width, desc.Height);
		if (maxD < minDim) return false;
		if (outMaxDim) *outMaxDim = maxD;
		return true;
	}

	inline void ClearTextureFromStages(IDirect3DDevice9* dev, IDirect3DBaseTexture9* orig) {
		if (TheRenderManager && TheRenderManager->renderState) {
			for (UInt32 s = 0; s < 8u; s++) {
				if (TheRenderManager->renderState->GetTexture(s) == orig)
					TheRenderManager->renderState->SetTexture(s, nullptr);
			}
		}
		if (dev) {
			for (DWORD s = 0; s < 8u; s++) {
				IDirect3DBaseTexture9* bound = nullptr;
				if (SUCCEEDED(dev->GetTexture(s, &bound)) && bound) {
					if (bound == orig) dev->SetTexture(s, nullptr);
					bound->Release();
				}
			}
		}
	}

	inline void DrainPendingDeadAndForgets() {
		std::vector<IDirect3DBaseTexture9*> toForget;
		std::vector<std::shared_ptr<StreamEntry>> deadEntries;
		{
			std::lock_guard<std::mutex> lk(ForgetMutex);
			toForget.swap(PendingForgetStubs);
			deadEntries.swap(PendingDeadEntries);
		}
		for (IDirect3DBaseTexture9* p : toForget) {
			GpuDrivenWorld::ForgetSourceTexture(p);
		}
		for (auto& e : deadEntries) {
			if (!e) continue;
			if (e->stub) {
				EntriesByStub.erase(e->stub);
				GpuDrivenWorld::ForgetSourceTexture(e->stub);
			}
			EntriesById.erase(e->entryId);
			if (e->fullReqId) {
				AssetBank::CancelRequest(e->fullReqId);
				e->fullReqId = 0;
			}
			if (e->tailImg || e->tailRemoteId) {
				if (LiveTailBytes >= e->tailBytes) LiveTailBytes -= e->tailBytes;
				else LiveTailBytes = 0ull;
				if (LiveTailCount > 0u) LiveTailCount--;
				QueueGpuRelease(e->tailImg, e->tailRemoteId, kGpuSafeReleaseDelay);
				e->tailImg = nullptr;
				e->tailRemoteId = 0;
			}
			if (e->fullImg || e->fullRemoteId) {
				if (LiveFullBytes >= e->fullBytes) LiveFullBytes -= e->fullBytes;
				else LiveFullBytes = 0ull;
				if (LiveFullCount > 0u) LiveFullCount--;
				QueueGpuRelease(e->fullImg, e->fullRemoteId, kGpuSafeReleaseDelay);
				e->fullImg = nullptr;
				e->fullRemoteId = 0;
			}
		}
	}

	inline void DrainTailCompletions() {
		for (size_t i = 0; i < TailInFlight.size(); ) {
			AssetBank::CompletionItem item = {};
			if (!AssetBank::TryTakeCompletion(TailInFlight[i].reqId, item)) {
				i++;
				continue;
			}
			std::string path = std::move(TailInFlight[i].normPath);
			TailInFlight[i] = std::move(TailInFlight.back());
			TailInFlight.pop_back();
			TailInFlightPaths.erase(path);

			if (item.comp.status == 0 && item.image && item.comp.width > 1u && item.comp.height > 1u) {
				auto existing = ReadyTailsByPath.find(path);
				if (existing != ReadyTailsByPath.end()) {
					if (existing->second.image) existing->second.image->Release();
					if (existing->second.remoteId && AssetBank::IsReady())
						AssetBank::ReleaseRemoteResource(existing->second.remoteId);
				}
				ReadyImage ri = {};
				ri.image      = item.image;
				ri.remoteId   = item.comp.resourceId;
				ri.width      = item.comp.width;
				ri.height     = item.comp.height;
				ri.vkFormat   = item.comp.vkFormat;
				ri.vramBytes  = item.comp.allocationSize ? item.comp.allocationSize : item.comp.bufferSize;
				ri.readyFrame = CurrentFrame;
				ReadyTailsByPath[std::move(path)] = ri;
			} else {
				if (item.image) item.image->Release();
				if (item.comp.resourceId && AssetBank::IsReady())
					AssetBank::ReleaseRemoteResource(item.comp.resourceId);
				FailedPaths.insert(std::move(path));
			}
		}
		for (auto it = ReadyTailsByPath.begin(); it != ReadyTailsByPath.end(); ) {
			if ((uint32_t)(CurrentFrame - it->second.readyFrame) > 180u) {
				if (it->second.image) it->second.image->Release();
				if (it->second.remoteId && AssetBank::IsReady())
					AssetBank::ReleaseRemoteResource(it->second.remoteId);
				it = ReadyTailsByPath.erase(it);
			} else {
				++it;
			}
		}
	}

	inline void DrainFullCompletions() {
		for (size_t i = 0; i < FullInFlight.size(); ) {
			AssetBank::CompletionItem item = {};
			if (!AssetBank::TryTakeCompletion(FullInFlight[i].reqId, item)) {
				i++;
				continue;
			}
			const FullInFlightReq req = FullInFlight[i];
			FullInFlight[i] = FullInFlight.back();
			FullInFlight.pop_back();

			auto eit = EntriesById.find(req.entryId);
			if (eit == EntriesById.end() || !eit->second || eit->second->dead.load(std::memory_order_acquire) || !eit->second->stub) {
				if (item.image) item.image->Release();
				if (item.comp.resourceId && AssetBank::IsReady())
					AssetBank::ReleaseRemoteResource(item.comp.resourceId);
				continue;
			}

			StreamEntry& e = *eit->second;
			if (e.fullReqId == req.reqId) e.fullReqId = 0;

			if (item.comp.status == 0 && item.image && item.comp.width > 1u && item.comp.height > 1u && AssetExt) {
				if (SUCCEEDED(AssetExt->SetTextureOverride(e.stub, item.image))) {
					const uint64_t newBytes = item.comp.allocationSize ? item.comp.allocationSize : item.comp.bufferSize;
					if (e.fullImg || e.fullRemoteId) {
						if (LiveFullBytes >= e.fullBytes) LiveFullBytes -= e.fullBytes;
						else LiveFullBytes = 0ull;
						QueueGpuRelease(e.fullImg, e.fullRemoteId, kGpuSafeReleaseDelay);
					} else {
						LiveFullCount++;
					}
					e.fullImg      = item.image;
					e.fullRemoteId = item.comp.resourceId;
					e.fullBytes    = newBytes;
					e.fullW        = item.comp.width;
					e.fullH        = item.comp.height;
					e.fullMaxDim   = req.reqMaxDim;
					LiveFullBytes += newBytes;
					TotalPromotes++;
					GpuDrivenWorld::ForgetSourceTexture(e.stub);
					continue;
				}
			}

			if (item.image) item.image->Release();
			if (item.comp.resourceId && AssetBank::IsReady())
				AssetBank::ReleaseRemoteResource(item.comp.resourceId);
			e.fullFailed = true;
		}
	}

	inline void RetireExpiredOriginals(uint32_t frameId) {
		for (size_t i = 0; i < RetiredOrigs.size(); ) {
			if ((int32_t)(frameId - RetiredOrigs[i].retireFrame) >= 0) {
				if (RetiredOrigs[i].orig) RetiredOrigs[i].orig->Release();
				RetiredOrigs[i] = RetiredOrigs.back();
				RetiredOrigs.pop_back();
			} else {
				i++;
			}
		}
	}

	inline void TickStreamingPool() {
		// 1. Worldspace settle demote: drop all unseen old-worldspace FullRes back to MipTail
		if (WsDemotePending && CurrentMs >= WsDemoteReadyAtMs) {
			uint32_t demotedThisFrame = 0u;
			uint32_t remainingStale = 0u;
			for (auto& kv : EntriesByStub) {
				StreamEntry* e = kv.second.get();
				if (!e || e->dead.load(std::memory_order_acquire) || !e->fullImg) continue;
				if (e->lastSeenMs <= WsDemoteCutoffMs) {
					if (demotedThisFrame < 64u) {
						const uint64_t bytes = e->fullBytes;
						if (DemoteEntryToTail(*e)) {
							demotedThisFrame++;
							WsDemoteCount++;
							WsDemoteBytes += bytes;
						}
					} else {
						remainingStale++;
					}
				}
			}
			if (remainingStale == 0u) {
				WsDemotePending = false;
				if (WsDemoteCount > 0u) {
					Logger::Log("UNOFFICIAL TextureOffload worldspace demote: demoted %u stale full-res textures (%.1f MB freed to mip-tail; full=%u/%.1f MB)",
						WsDemoteCount, (double)WsDemoteBytes / (1024.0 * 1024.0),
						LiveFullCount, (double)LiveFullBytes / (1024.0 * 1024.0));
				}
			}
		}

		const AssetBank::VramGovernorState gov = AssetBank::GetVramGovernor();
		const AssetBank::VramPressure pressure = gov.valid ? gov.pressure : AssetBank::VramPressure::Normal;
		const StreamingPolicy policy = ComputeStreamingPolicy(
			AssetBank::GetDeviceLocalVramMB(), AssetBank::SupportsSlabs(), pressure);

		// 2. LRU demotion pass (unseen idle textures + over-cap eviction, max 24/frame)
		const bool needIdleTrim = (LiveFullBytes > (policy.fullCapBytes * 70ull) / 100ull)
			|| (pressure >= AssetBank::VramPressure::Elevated);
		const bool overCap = (LiveFullBytes > policy.fullCapBytes) || (LiveFullCount > policy.fullCapCount);

		if (LiveFullCount > 0u && (needIdleTrim || overCap)) {
			struct DemoteCand {
				StreamEntry* e;
				bool         activeNow;
				uint32_t     lastSeenFrame;
				float        minDistSq;
			};
			std::vector<DemoteCand> cands;
			cands.reserve(LiveFullCount);
			for (auto& kv : EntriesByStub) {
				StreamEntry* e = kv.second.get();
				if (!e || e->dead.load(std::memory_order_acquire) || !e->fullImg) continue;
				const bool activeNow = (CurrentFrame - e->lastSeenFrame) <= 2u;
				const bool idleExpired = (CurrentMs > e->lastSeenMs) && ((CurrentMs - e->lastSeenMs) >= policy.demoteIdleMs);
				if (idleExpired || overCap) {
					// Under Normal/Elevated, never evict a texture actively drawn this frame
					if (activeNow && pressure < AssetBank::VramPressure::Critical)
						continue;
					cands.push_back({ e, activeNow, e->lastSeenFrame, e->minDistSq });
				}
			}

			if (!cands.empty()) {
				// Evict unseen textures first (oldest first), then active textures farthest-first
				std::sort(cands.begin(), cands.end(), [](const DemoteCand& a, const DemoteCand& b) {
					if (a.activeNow != b.activeNow) return !a.activeNow;
					if (!a.activeNow) return a.lastSeenFrame < b.lastSeenFrame;
					return a.minDistSq > b.minDistSq;
				});

				const uint64_t targetBytes = (policy.fullCapBytes * 85ull) / 100ull;
				const uint32_t targetCount = (policy.fullCapCount * 85u) / 100u;
				uint32_t demoted = 0u;
				for (const DemoteCand& c : cands) {
					if (demoted >= 24u) break;
					const bool idleExpired = (CurrentMs > c.e->lastSeenMs) && ((CurrentMs - c.e->lastSeenMs) >= policy.demoteIdleMs);
					const bool stillOver = (LiveFullBytes > targetBytes) || (LiveFullCount > targetCount);
					if (!idleExpired && !stillOver) break;
					if (DemoteEntryToTail(*c.e)) demoted++;
				}
			}
		}

		// 3. Distance-prioritized promotion pass (TailResident -> FullRes, closest textures first)
		const uint32_t effectiveMaxInFlight = OuterRingLod::IsStreamingHot()
			? (std::min)(policy.maxFullInFlight, 4u)
			: policy.maxFullInFlight;

		if (policy.allowPromotes && FullInFlight.size() < effectiveMaxInFlight
			&& LiveFullBytes < policy.fullCapBytes && LiveFullCount < policy.fullCapCount) {
			struct PromoteCand {
				StreamEntry* e;
				float        minDistSq;
			};
			std::vector<PromoteCand> promos;
			for (auto& kv : EntriesByStub) {
				StreamEntry* e = kv.second.get();
				if (!e || e->dead.load(std::memory_order_acquire) || e->fullReqId != 0 || e->fullFailed) continue;
				if ((CurrentFrame - e->lastSeenFrame) > 2u) continue;
				const bool needsUpgrade = (e->fullImg != nullptr)
					&& (policy.targetMaxDim == 0u && e->fullMaxDim > 0u && e->origMaxDim > e->fullMaxDim);
				if (e->fullImg != nullptr && !needsUpgrade) continue;
				if (e->lastDemoteFrame != 0u && (CurrentFrame - e->lastDemoteFrame) < kDemoteCooldownFrames) {
					if (!(pressure == AssetBank::VramPressure::Normal && e->minDistSq < (1500.0f * 1500.0f)))
						continue;
				}
				promos.push_back({ e, e->minDistSq });
			}

			if (!promos.empty()) {
				std::sort(promos.begin(), promos.end(), [](const PromoteCand& a, const PromoteCand& b) {
					return a.minDistSq < b.minDistSq;
				});
				const size_t budgetSlots = effectiveMaxInFlight - FullInFlight.size();
				const size_t nSubmit = (std::min)(promos.size(), budgetSlots);
				for (size_t i = 0; i < nSubmit; i++) {
					StreamEntry* e = promos[i].e;
					NvrAssetRequest req = {};
					req.op     = NVR_ASSET_OP_LOAD_TEXTURE;
					req.flags  = NVR_ASSET_TEX_ALLOW_BSA | NVR_ASSET_TEX_PREFER_LOOSE | NVR_ASSET_TEX_POOL_OFFLOAD;
					req.maxDim = policy.targetMaxDim;
					strncpy_s(req.relPath, sizeof(req.relPath), e->normPath.c_str(), _TRUNCATE);
					const uint64_t reqId = AssetBank::SubmitRequest(req);
					if (reqId) {
						e->fullReqId     = reqId;
						e->reqFullMaxDim = policy.targetMaxDim;
						FullInFlight.push_back({ reqId, e->entryId, policy.targetMaxDim });
					}
				}
			}
		}

		// 4. Reset per-frame closest distance tracker for next frame's observations
		for (auto& kv : EntriesByStub) {
			if (kv.second) kv.second->minDistSq = FLT_MAX;
		}

		// 5. Periodic 10-second streaming telemetry
		if (LiveTailCount > 0u) {
			if (LastTelemetryLogMs == 0ull) {
				LastTelemetryLogMs = CurrentMs;
			} else if (CurrentMs - LastTelemetryLogMs >= 10000ull) {
				LastTelemetryLogMs = CurrentMs;
				const double mb = 1.0 / (1024.0 * 1024.0);
				Logger::Log(
					"UNOFFICIAL TextureOffload [10s]: tails=%u (%.1f MB) | full=%u/%u (%.1f/%.1f MB, maxDim=%u) | promotes=%u demotes=%u inFlight=t%u/f%u",
					LiveTailCount, (double)LiveTailBytes * mb,
					LiveFullCount, policy.fullCapCount,
					(double)LiveFullBytes * mb, (double)policy.fullCapBytes * mb,
					policy.targetMaxDim, TotalPromotes, TotalDemotes,
					(unsigned)TailInFlight.size(), (unsigned)FullInFlight.size());
			}
		}
	}

} // namespace detail

	inline void OnWorldSpaceChanged() {
		if (!detail::Enabled || detail::LiveFullCount == 0u) return;
		const uint64_t nowMs = GetTickCount64();
		detail::WsDemotePending   = true;
		detail::WsDemoteCutoffMs  = nowMs;
		detail::WsDemoteReadyAtMs = nowMs + 1500ull; // settle 1.5s, before 2.0s DXVK trim
		detail::WsDemoteCount     = 0u;
		detail::WsDemoteBytes     = 0ull;
	}

	inline void Shutdown() {
		detail::ShuttingDown = true;
		{
			std::lock_guard<std::mutex> lk(detail::ForgetMutex);
			detail::PendingForgetStubs.clear();
			detail::PendingDeadEntries.clear();
		}

		for (auto& kv : detail::EntriesByStub) {
			if (kv.second) {
				if (kv.second->tailImg) { kv.second->tailImg->Release(); kv.second->tailImg = nullptr; }
				if (kv.second->tailRemoteId && AssetBank::IsReady()) {
					AssetBank::ReleaseRemoteResource(kv.second->tailRemoteId);
					kv.second->tailRemoteId = 0;
				}
				if (kv.second->fullImg) { kv.second->fullImg->Release(); kv.second->fullImg = nullptr; }
				if (kv.second->fullRemoteId && AssetBank::IsReady()) {
					AssetBank::ReleaseRemoteResource(kv.second->fullRemoteId);
					kv.second->fullRemoteId = 0;
				}
			}
		}
		detail::EntriesByStub.clear();
		detail::EntriesById.clear();

		for (auto& kv : detail::ReadyTailsByPath) {
			if (kv.second.image) kv.second.image->Release();
			if (kv.second.remoteId && AssetBank::IsReady())
				AssetBank::ReleaseRemoteResource(kv.second.remoteId);
		}
		detail::ReadyTailsByPath.clear();
		for (const detail::TailInFlightReq& r : detail::TailInFlight)
			AssetBank::CancelRequest(r.reqId);
		detail::TailInFlight.clear();
		detail::TailInFlightPaths.clear();
		for (const detail::FullInFlightReq& r : detail::FullInFlight)
			AssetBank::CancelRequest(r.reqId);
		detail::FullInFlight.clear();
		detail::FailedPaths.clear();

		detail::DrainDeferredReleases(0u, true);

		for (const detail::RetiredOrig& ro : detail::RetiredOrigs) {
			if (ro.orig) ro.orig->Release();
		}
		detail::RetiredOrigs.clear();
		detail::SkippedOrigs.clear();
		detail::LiveTailBytes      = 0ull;
		detail::LiveTailCount      = 0u;
		detail::LiveFullBytes      = 0ull;
		detail::LiveFullCount      = 0u;
		detail::LastTelemetryLogMs = 0ull;
		detail::WsDemotePending    = false;
		detail::AssetExt           = nullptr;
	}

	inline void BeginFrame(IDirect3DDevice9* dev, uint32_t frameId) {
		(void)dev;
		detail::CurrentFrame = frameId;
		detail::CurrentMs    = GetTickCount64();
		detail::DrainPendingDeadAndForgets();
		detail::RetireExpiredOriginals(frameId);
		detail::DrainDeferredReleases(frameId, false);
		detail::ReadSettings();
		if (!detail::Enabled || !AssetBank::IsReady()) return;

		if (!detail::ShutdownRegistered) {
			detail::ShutdownRegistered = true;
			AssetBank::RegisterShutdownCallback(Shutdown);
		}
		detail::ShuttingDown = false;
		if (!detail::AssetExt) detail::AssetExt = AssetBank::GetAssetExt();
		if (!detail::AssetExt) return;

		detail::DrainTailCompletions();
		detail::DrainFullCompletions();
		detail::TickStreamingPool();
	}

	inline void ObserveWorldTexture(IDirect3DDevice9* dev, NiSourceTexture* tex, float distSq = 0.0f) {
		HookTimer::Scope _htTo(HookTimer::kTextureOffloadObserve);
		if (!detail::Enabled || !AssetBank::IsReady() || !detail::AssetExt || !dev || !tex) return;
		NiDX9TextureData* rd = tex->GetDX9RendererData();
		if (!rd || !rd->dTexture) return;

		IDirect3DBaseTexture9* orig = rd->dTexture;

		// Fast path: already offloaded stub -> touch lastSeen and closest camera distance
		auto sit = detail::EntriesByStub.find(orig);
		if (sit != detail::EntriesByStub.end()) {
			detail::StreamEntry* e = sit->second.get();
			if (e && !e->dead.load(std::memory_order_acquire)) {
				e->lastSeenFrame = detail::CurrentFrame;
				e->lastSeenMs    = detail::CurrentMs;
				if (distSq < e->minDistSq) e->minDistSq = distSq;
			}
			return;
		}
		if (detail::SkippedOrigs.count(orig)) return;

		auto markSkip = [&](const IDirect3DBaseTexture9* ptr) {
			if (detail::SkippedOrigs.size() >= 8192u) detail::SkippedOrigs.clear();
			detail::SkippedOrigs.insert(ptr);
		};

		const std::string normPath = detail::NormalizeTexPath(tex->ddsPath1);
		if (!detail::IsPathAllowed(normPath) || detail::FailedPaths.count(normPath)) {
			markSkip(orig);
			return;
		}

		// Step 1: If <= 256x256 MipTail is ready, swap orig -> 1x1 stub immediately (net frees 98% of D3D9 VRAM)
		auto rit = detail::ReadyTailsByPath.find(normPath);
		if (rit != detail::ReadyTailsByPath.end()) {
			const detail::ReadyImage ri = rit->second;
			uint32_t origMaxDim = 0u;
			if (!detail::IsSurfaceEligible(orig, detail::MinDim, &origMaxDim)) {
				markSkip(orig);
				return;
			}

			detail::DrainPendingDeadAndForgets();
			IDirect3DTexture9* stub = nullptr;
			if (FAILED(dev->CreateTexture(1u, 1u, 1u, 0u, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &stub, nullptr)) || !stub)
				return;

			if (FAILED(detail::AssetExt->SetTextureOverride(stub, ri.image))) {
				stub->Release();
				if (ri.image) ri.image->Release();
				if (ri.remoteId) AssetBank::ReleaseRemoteResource(ri.remoteId);
				detail::ReadyTailsByPath.erase(rit);
				detail::FailedPaths.insert(normPath);
				return;
			}

			auto entry = std::make_shared<detail::StreamEntry>();
			entry->entryId       = detail::NextEntryId++;
			entry->normPath      = normPath;
			entry->stub          = stub;
			entry->tailImg       = ri.image;
			entry->tailRemoteId  = ri.remoteId;
			entry->tailBytes     = ri.vramBytes;
			entry->tailW         = ri.width;
			entry->tailH         = ri.height;
			entry->origMaxDim    = origMaxDim;
			entry->lastSeenFrame = detail::CurrentFrame;
			entry->lastSeenMs    = detail::CurrentMs;
			entry->minDistSq     = distSq;

			detail::OffloadLease* lease = new detail::OffloadLease(entry);
			if (FAILED(stub->SetPrivateData(detail::kOffloadLeaseGuid, static_cast<IUnknown*>(lease), sizeof(IUnknown*), D3DSPD_IUNKNOWN))) {
				entry->stub         = nullptr;
				entry->tailImg      = nullptr;
				entry->tailRemoteId = 0;
				stub->Release();
				lease->Release();
				if (ri.image) ri.image->Release();
				if (ri.remoteId) AssetBank::ReleaseRemoteResource(ri.remoteId);
				detail::ReadyTailsByPath.erase(rit);
				detail::FailedPaths.insert(normPath);
				return;
			}
			lease->Release(); // DXVK ComPrivateData now owns its reference on the stub

			detail::ClearTextureFromStages(dev, orig);
			{
				std::lock_guard<std::mutex> lk(detail::ForgetMutex);
				detail::PendingForgetStubs.push_back(orig);
			}

			// Swap rendererData->dTexture in place while preserving rd->width / rd->height / rd->Levels
			rd->dTexture = stub;
			detail::RetiredOrigs.push_back({ orig, detail::CurrentFrame + 4u });
			detail::EntriesByStub[stub] = entry;
			detail::EntriesById[entry->entryId] = entry;
			detail::ReadyTailsByPath.erase(rit);

			detail::LiveTailCount++;
			detail::LiveTailBytes += ri.vramBytes;
			detail::TotalOffloadedCount++;
			if (detail::TotalOffloadedCount <= 12u || (detail::TotalOffloadedCount % 100u) == 0u) {
				Logger::Log("UNOFFICIAL TextureOffload: miptail %s (orig=%upx -> tail=%ux%u, %.1f KB; liveTails=%u/%.1f MB full=%u/%.1f MB)",
					normPath.c_str(), origMaxDim, ri.width, ri.height,
					(double)ri.vramBytes / 1024.0,
					detail::LiveTailCount, (double)detail::LiveTailBytes / (1024.0 * 1024.0),
					detail::LiveFullCount, (double)detail::LiveFullBytes / (1024.0 * 1024.0));
			}
			return;
		}

		// Step 2: Request <= 256x256 MipTail async in POOL_MIPTAIL (always runs, even under high VRAM pressure)
		const size_t maxTailInFlight = OuterRingLod::IsStreamingHot() ? 8u : 64u;
		if (detail::TailInFlightPaths.count(normPath) || detail::TailInFlight.size() >= maxTailInFlight) return;
		if (!detail::IsSurfaceEligible(orig, detail::MinDim)) {
			markSkip(orig);
			return;
		}

		NvrAssetRequest req = {};
		req.op     = NVR_ASSET_OP_LOAD_TEXTURE;
		req.flags  = NVR_ASSET_TEX_ALLOW_BSA | NVR_ASSET_TEX_PREFER_LOOSE | NVR_ASSET_TEX_POOL_MIPTAIL;
		req.maxDim = kMipTailMaxDim; // <= 256x256 always-resident mip-tail
		strncpy_s(req.relPath, sizeof(req.relPath), normPath.c_str(), _TRUNCATE);
		const uint64_t reqId = AssetBank::SubmitRequest(req);
		if (reqId) {
			detail::TailInFlightPaths.insert(normPath);
			detail::TailInFlight.push_back({ reqId, normPath });
		}
	}

} // namespace TextureOffload
