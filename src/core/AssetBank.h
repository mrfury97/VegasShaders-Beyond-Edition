#pragma once
// UNOFFICIAL 2026-12-06 (1.10-assetbank): 32-bit client for the 64-bit NvrRtHelper.exe --asset-server.
// Manages IPC, timeline semaphore synchronization, external VkImage / VkBuffer import via ID3D9NvrExtAsset,
// bindless registration, D3D9 SetTextureOverride, and startup verification self-test.

#include <d3d9.h>
#include <shlobj.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <deque>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "NvrDxvkExt.h"
#include "RtVideoMemory.h"
#include "../NewVegas/nvse/Game.h"
#include "Paths.h"
#include "../../tools/nvr-rt-helper/NvrAssetProtocol.h"

namespace GpuDrivenWorld { void ResetBindlessForTrim(); }

namespace AssetBank {

	struct CompletionItem {
		NvrAssetCompletion comp = {};
		ID3D9NvrExtSharedImage* image = nullptr;
		ID3D9NvrExtBuffer*      buffer = nullptr;
		uint64_t                arrivalMs = 0;
	};

	namespace detail {
		inline bool                      Initialized = false;
		inline bool                      Available = false;
		inline bool                      SelfTested = false;
		inline HANDLE                    Process = nullptr;
		inline HANDLE                    Mapping = nullptr;
		inline HANDLE                    BulkMapping = nullptr;
		inline HANDLE                    ReqEvent = nullptr;
		inline HANDLE                    DoneEvent = nullptr;
		inline NvrAssetShared*           Shared = nullptr;
		inline uint8_t*                  BulkPtr = nullptr;
		inline IDirect3DDevice9*         Device = nullptr;
		inline ID3D9NvrExt*              Ext = nullptr;
		struct DeferredRelease {
			uint64_t resourceId = 0;
			uint32_t readyTick = 0;
		};

		inline ID3D9NvrExtShare*         Share = nullptr;
		inline ID3D9NvrExtAsset*         Asset = nullptr;
		inline ID3D9NvrExtAsset2*        Asset2 = nullptr;
		inline ID3D9NvrExtAsset3*        Asset3 = nullptr;
		inline ID3D9NvrExtSharedFence*   SemDone = nullptr;
		inline uint64_t                  NextReqId = 1;
		inline uint64_t                  LastWaitedTimeline = 0;
		inline std::unordered_map<uint32_t, ID3D9NvrExtSharedMemory*> ImportedSlabs;
		inline std::unordered_map<uint64_t, CompletionItem> Completed;
		inline std::unordered_set<uint64_t> CancelledReqIds;
		inline std::deque<uint64_t>         CancelledReqFifo;
		inline std::vector<void(*)()>    ShutdownCallbacks;
		inline std::unordered_set<std::string> BsaSidecars;
		inline std::mutex                ReqMutex;
		inline std::vector<uint64_t>     PendingReleases;
		inline std::vector<DeferredRelease> DelayedReleases;
		inline std::atomic<uint32_t>     PollTick{ 0u };
		inline uint64_t                  CachedBudgetBytes = 0ull;
		inline uint64_t                  CachedUsageBytes = 0ull;
		inline uint64_t                  CachedBudgetMs = 0ull;
		inline uint64_t                  LastTelemetryLogMs = 0ull;
		inline uint64_t                  PendingWsTrimAtMs = 0ull;
		inline uint64_t                  LastPressureTrimMs = 0ull;
		inline uint32_t                  InitFailCount = 0u;
		inline uint64_t                  NextInitRetryMs = 0ull;

		inline uint32_t FreeRingSlotsLocked() {
			if (!Shared) return 0u;
			const uint32_t h = Shared->reqHead;
			const uint32_t t = Shared->reqTail;
			const uint32_t used = (h - t) & NVR_ASSET_RING_MASK;
			return (NVR_ASSET_RING_CAPACITY - 1u) - used;
		}

		inline std::string NormalizeSidecarKey(const std::string& p) {
			std::string s;
			s.reserve(p.size());
			for (char c : p) {
				if (c == '/') s.push_back('\\');
				else s.push_back((char)std::tolower((unsigned char)c));
			}
			if (s.compare(0, 5, "data\\") == 0) s.erase(0, 5);
			return s;
		}

		inline std::wstring GameDirW() {
			wchar_t buf[MAX_PATH] = {};
			GetModuleFileNameW(nullptr, buf, MAX_PATH);
			std::wstring p(buf);
			size_t sl = p.find_last_of(L"\\/");
			return sl == std::wstring::npos ? L"." : p.substr(0, sl);
		}

		inline std::string WideToUtf8(const std::wstring& w) {
			if (w.empty()) return std::string();
			int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
			std::string s(n > 0 ? n : 0, 0);
			if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
			return s;
		}

		inline bool FileExistsW(const std::wstring& p) {
			DWORD a = GetFileAttributesW(p.c_str());
			return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
		}

		inline void CollectBsas(const std::string& dataDirUtf8, std::vector<std::string>& out) {
			std::unordered_set<std::string> seen;
			auto add = [&](std::string name) {
				while (!name.empty() && (name.front() == ' ' || name.front() == '\t')) name.erase(name.begin());
				while (!name.empty() && (name.back() == ' ' || name.back() == '\t' || name.back() == '\r' || name.back() == '\n')) name.pop_back();
				if (name.empty() || name.size() >= 127) return;
				std::string low = name;
				for (char& c : low) c = (char)std::tolower((unsigned char)c);
				if (seen.count(low)) return;
				std::string full = dataDirUtf8 + "\\" + name;
				DWORD a = GetFileAttributesA(full.c_str());
				if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_DIRECTORY)) return;
				seen.insert(low);
				out.push_back(std::move(name));
			};

			auto parseIniArchiveList = [&](const std::string& iniPath) {
				char buf[4096] = {};
				if (GetPrivateProfileStringA("Archive", "SArchiveList", "", buf, sizeof(buf), iniPath.c_str()) > 0) {
					const char* p = buf;
					while (*p) {
						const char* c = strchr(p, ',');
						std::string tok = c ? std::string(p, c - p) : std::string(p);
						add(tok);
						if (!c) break;
						p = c + 1;
					}
				}
			};

			char docs[MAX_PATH] = {};
			if (SUCCEEDED(SHGetFolderPathA(nullptr, CSIDL_MYDOCUMENTS, nullptr, SHGFP_TYPE_CURRENT, docs))) {
				parseIniArchiveList(std::string(docs) + "\\My Games\\FalloutNV\\FalloutCustom.ini");
				parseIniArchiveList(std::string(docs) + "\\My Games\\FalloutNV\\Fallout.ini");
			}
			parseIniArchiveList(WideToUtf8(GameDirW()) + "\\Fallout_default.ini");

			// Fallback vanilla BSAs if INI didn't list them
			const char* fallback[] = {
				"Fallout - Misc.bsa",
				"Fallout - Meshes.bsa",
				"Fallout - Meshes2.bsa",
				"Fallout - Textures.bsa",
				"Fallout - Textures2.bsa",
				"Update.bsa"
			};
			for (const char* f : fallback) add(f);

			// Mod-paired BSAs matching loaded plugin stems
			if (DataHandler) {
				ModInfo* const* table = nullptr;
				const UInt32 count = DataHandler->modList.SafeLoadedMods(table);
				for (UInt32 i = 0; i < count && table; i++) {
					char nameBuf[0x104] = {};
					if (!ModList::SafeCopyName(table[i], nameBuf, sizeof(nameBuf))) continue;
					std::string stem = nameBuf;
					size_t dot = stem.rfind('.');
					if (dot != std::string::npos) stem.resize(dot);
					add(stem + ".bsa");
					add(stem + " - Main.bsa");
					add(stem + "-Main.bsa");
					add(stem + " - Meshes.bsa");
					add(stem + "-Meshes.bsa");
					add(stem + " - Textures.bsa");
					add(stem + "-Textures.bsa");
					add(stem + " - Misc.bsa");
				}
			}

			// Catch any remaining non-sound/voice archives in Data\ (e.g. standalone replacers or non-standard BSA names)
			WIN32_FIND_DATAA fd = {};
			HANDLE hf = FindFirstFileA((dataDirUtf8 + "\\*.bsa").c_str(), &fd);
			if (hf != INVALID_HANDLE_VALUE) {
				do {
					if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
					std::string low = fd.cFileName;
					for (char& c : low) c = (char)std::tolower((unsigned char)c);
					auto endsWith = [&](const char* suf) {
						const size_t sl = strlen(suf);
						return low.size() >= sl && low.compare(low.size() - sl, sl, suf) == 0;
					};
					if (endsWith("sound.bsa") || endsWith("sounds.bsa") ||
					    endsWith("voice.bsa") || endsWith("voices.bsa") ||
					    endsWith("menuvoices.bsa") || endsWith("radio.bsa") || endsWith("music.bsa"))
						continue;
					add(fd.cFileName);
				} while (FindNextFileA(hf, &fd));
				FindClose(hf);
			}
			if (out.size() > NVR_ASSET_MAX_BSAS) out.resize(NVR_ASSET_MAX_BSAS);
		}
	} // namespace detail

	inline bool IsReady() {
		return detail::Available && detail::Shared && detail::Shared->state == NVR_ASSET_STATE_READY;
	}

	inline ID3D9NvrExtAsset* GetExtAsset() { return detail::Asset; }
	inline ID3D9NvrExtAsset2* GetExtAsset2() { return detail::Asset2; }
	inline ID3D9NvrExtAsset3* GetExtAsset3() { return detail::Asset3; }

	inline bool GetDxvkMemoryStats(NVR_EXT_VRAM_STATS& out) {
		out = {};
		if (!detail::Asset3) return false;
		return SUCCEEDED(detail::Asset3->GetDxvkMemoryStats(&out));
	}

	inline void NotifyWorldSpaceChanged() {
		// Schedule a Gamebryo unused-texture purge + DXVK chunk defrag/trim 2.0s after transition
		// so new worldspace cells finish loading and old cell scenegraph refs have been dropped.
		detail::PendingWsTrimAtMs = GetTickCount64() + 2000ull;
	}

	inline void PurgeGamebryoUnusedTextures() {
		// BSTexturePalette::PurgeUnusedTextures (FalloutNV 1.4.0.525 @ 0x00A61CD0):
		// Acquires internal spinlock and releases only NiTexture entries with m_uiRefCount == 2 (unreferenced).
		// 0x011F4468 = texture entry map pointer; 0x011A95FC = max textures to purge per call.
		if (!*(void* const*)0x011F4468) return;
		volatile int* maxPurge = (volatile int*)0x011A95FC;
		const int prevMax = *maxPurge;
		*maxPurge = 0x7FFFFFFF;
		using PurgeFn = void(__cdecl*)();
		((PurgeFn)0x00A61CD0)();
		*maxPurge = prevMax;
	}

	inline bool TrimDxvkMemory(UINT flags, const char* reason, bool purgeGamebryo) {
		if (purgeGamebryo) {
			PurgeGamebryoUnusedTextures();
			// Only wipe bindless slots when live defragmentation is explicitly requested;
			// freeing empty chunks (NVR_EXT_TRIM_FREE_EMPTY) must never yank live descriptors.
			if ((flags & NVR_EXT_TRIM_DEFRAG) != 0u) {
				GpuDrivenWorld::ResetBindlessForTrim();
			}
		}
		if (!detail::Asset3) return false;
		NVR_EXT_VRAM_STATS before = {}, after = {};
		const HRESULT hr = detail::Asset3->TrimMemory(flags, &before, &after);
		if (FAILED(hr)) return false;
		// Refresh cached OS VRAM budget immediately after trim
		detail::CachedBudgetMs = 0ull;
		const double mb = 1.0 / (1024.0 * 1024.0);
		Logger::Log(
			"UNOFFICIAL AssetBank VRAM trim (%s): dxvkAlloc %.1f->%.1f MB (used %.1f->%.1f MB), chunks %u->%u (mov=%u emp=%u), osUsage %.1f->%.1f MB",
			reason ? reason : "manual",
			(double)before.DeviceLocalAllocatedBytes * mb, (double)after.DeviceLocalAllocatedBytes * mb,
			(double)before.DeviceLocalUsedBytes * mb, (double)after.DeviceLocalUsedBytes * mb,
			before.DeviceLocalChunkCount, after.DeviceLocalChunkCount,
			after.DeviceLocalMovableChunks, after.DeviceLocalEmptyChunks,
			(double)before.OsUsageBytes * mb, (double)after.OsUsageBytes * mb);
		return true;
	}
	inline bool SupportsSlabs() {
		return detail::Asset2 != nullptr && detail::Shared != nullptr && (detail::Shared->serverFlags & NVR_ASSET_SERVER_SLABS) != 0u;
	}
	struct HelperTelemetry {
		uint64_t vramBudgetBytes = 0;
		uint64_t vramUsageBytes  = 0;
		uint64_t slabTotalBytes  = 0;
		uint64_t slabUsedBytes   = 0;
		uint64_t dedicatedBytes  = 0;
		uint32_t slabCount       = 0;
		uint32_t dedicatedCount  = 0;
	};
	inline bool GetHelperTelemetry(HelperTelemetry& out) {
		out = {};
		if (!detail::Shared) return false;
		out.vramBudgetBytes = detail::Shared->helperVramBudgetBytes;
		out.vramUsageBytes  = detail::Shared->helperVramUsageBytes;
		out.slabTotalBytes  = detail::Shared->helperSlabTotalBytes;
		out.slabUsedBytes   = detail::Shared->helperSlabUsedBytes;
		out.dedicatedBytes  = detail::Shared->helperDedicatedBytes;
		out.slabCount       = detail::Shared->helperSlabCount;
		out.dedicatedCount  = detail::Shared->helperDedicatedCount;
		return true;
	}
	inline ID3D9NvrExtShare* GetExtShare() { return detail::Share; }
	inline uint8_t* GetBulkPtr() { return detail::BulkPtr; }
	inline size_t GetBulkBytes() { return detail::Shared ? (size_t)detail::Shared->bulkBytes : 0u; }

	inline bool GetVramBudget(uint64_t& outBudgetBytes, uint64_t& outUsageBytes) {
		outBudgetBytes = 0ull;
		outUsageBytes  = 0ull;
		const uint64_t nowMs = GetTickCount64();
		if (!detail::CachedBudgetMs || (nowMs - detail::CachedBudgetMs) >= 100ull) {
			UINT64 b = 0, u = 0;
			bool ok = false;
			if (detail::Asset2) {
				ok = SUCCEEDED(detail::Asset2->GetVramBudget(&b, &u)) && b > 0ull;
			}
			if (!ok) {
				// Fallback to DXGI 1.4 local video memory query when Asset2 is unavailable.
				static IDXGIAdapter3* fallbackAdapter = nullptr;
				static bool fallbackLooked = false;
				if (!fallbackLooked) {
					fallbackLooked = true;
					typedef HRESULT(WINAPI* CreateFactoryFn)(REFIID, void**);
					if (HMODULE dxgi = GetModuleHandleA("dxgi.dll")) {
						if (auto create = (CreateFactoryFn)GetProcAddress(dxgi, "CreateDXGIFactory1")) {
							IDXGIFactory1* fac = nullptr;
							if (SUCCEEDED(create(__uuidof(IDXGIFactory1), (void**)&fac)) && fac) {
								IDXGIAdapter1* ad = nullptr;
								if (SUCCEEDED(fac->EnumAdapters1(0, &ad)) && ad) {
									if (FAILED(ad->QueryInterface(__uuidof(IDXGIAdapter3), (void**)&fallbackAdapter)))
										fallbackAdapter = nullptr;
									ad->Release();
								}
								fac->Release();
							}
						}
					}
				}
				if (fallbackAdapter) {
					DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
					if (SUCCEEDED(fallbackAdapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)) && info.Budget > 0ull) {
						b = info.Budget;
						u = info.CurrentUsage;
						ok = true;
					}
				}
			}
			if (!ok) return false;
			detail::CachedBudgetBytes = b;
			detail::CachedUsageBytes  = u;
			detail::CachedBudgetMs    = nowMs;
		}
		outBudgetBytes = detail::CachedBudgetBytes;
		outUsageBytes  = detail::CachedUsageBytes;
		return outBudgetBytes > 0ull;
	}

	// Central VRAM Governor: single pressure classification shared by RmaosDraw, OuterRingLod, and TextureOffload.
	enum class VramPressure : uint32_t {
		Normal     = 0, // < 80% of OS budget
		Elevated   = 1, // 80%..92% of OS budget: proactively evict stale unseen caches
		Critical   = 2, // 92%..100% of OS budget: aggressive trim + cap streaming texture resolution
		OverBudget = 3, // >= 100% of OS budget: Windows VRAM paging risk — pause non-essential allocs + aggressive trim
	};

	struct VramGovernorState {
		uint64_t     budgetBytes     = 0;
		uint64_t     usageBytes      = 0;
		uint64_t     softTargetBytes = 0; // 85% of budgetBytes
		double       usageFrac       = 0.0;
		VramPressure pressure        = VramPressure::Normal;
		bool         valid           = false;
	};

	inline const char* VramPressureName(VramPressure p) {
		switch (p) {
			case VramPressure::Normal:     return "normal";
			case VramPressure::Elevated:   return "elevated";
			case VramPressure::Critical:   return "critical";
			case VramPressure::OverBudget: return "OVER_BUDGET";
			default:                       return "normal";
		}
	}

	inline VramGovernorState ClassifyVramPressure(uint64_t budgetBytes, uint64_t usageBytes) {
		VramGovernorState st = {};
		st.budgetBytes = budgetBytes;
		st.usageBytes  = usageBytes;
		if (budgetBytes == 0ull) return st;
		st.valid           = true;
		st.softTargetBytes = (budgetBytes * 85ull) / 100ull;
		st.usageFrac       = (double)usageBytes / (double)budgetBytes;
		if (st.usageFrac >= 1.00)      st.pressure = VramPressure::OverBudget;
		else if (st.usageFrac >= 0.92) st.pressure = VramPressure::Critical;
		else if (st.usageFrac >= 0.80) st.pressure = VramPressure::Elevated;
		else                           st.pressure = VramPressure::Normal;
		return st;
	}

	inline VramGovernorState GetVramGovernor() {
		uint64_t b = 0ull, u = 0ull;
		const bool hasGame = GetVramBudget(b, u);
		VramGovernorState best = hasGame ? ClassifyVramPressure(b, u) : VramGovernorState{};
		HelperTelemetry ht = {};
		if (GetHelperTelemetry(ht) && ht.vramBudgetBytes > 0ull) {
			const VramGovernorState helperSt = ClassifyVramPressure(ht.vramBudgetBytes, ht.vramUsageBytes);
			if (helperSt.valid && (!best.valid || helperSt.usageFrac > best.usageFrac))
				best = helperSt;
		}
		// 32-bit process VAS pressure: throttle streaming/offload before hitting the 4 GB VA ceiling even on 16+ GB GPUs.
		MEMORYSTATUSEX ms = {};
		ms.dwLength = sizeof(ms);
		if (GlobalMemoryStatusEx(&ms) && ms.ullTotalVirtual > 0ull) {
			const uint64_t availVa = (uint64_t)ms.ullAvailVirtual;
			VramPressure vaP = VramPressure::Normal;
			if (availVa < (300ull << 20))      vaP = VramPressure::OverBudget;
			else if (availVa < (500ull << 20)) vaP = VramPressure::Critical;
			else if (availVa < (900ull << 20)) vaP = VramPressure::Elevated;
			if (vaP > best.pressure) {
				best.pressure = vaP;
				best.valid = true;
			}
		}
		return best;
	}

	inline void RegisterShutdownCallback(void (*fn)()) {
		if (!fn) return;
		if (std::find(detail::ShutdownCallbacks.begin(), detail::ShutdownCallbacks.end(), fn) == detail::ShutdownCallbacks.end())
			detail::ShutdownCallbacks.push_back(fn);
	}

	inline bool HasBsaSidecar(const std::string& relPath) {
		if (detail::BsaSidecars.empty()) return false;
		return detail::BsaSidecars.count(detail::NormalizeSidecarKey(relPath)) != 0;
	}

	inline bool HasCompletion(uint64_t reqId) {
		return reqId != 0 && detail::Completed.find(reqId) != detail::Completed.end();
	}

	inline bool TryTakeCompletion(uint64_t reqId, CompletionItem& out) {
		if (!reqId) return false;
		auto it = detail::Completed.find(reqId);
		if (it == detail::Completed.end()) return false;
		out = it->second;
		detail::Completed.erase(it);
		return true;
	}

	inline uint64_t SubmitRequest(NvrAssetRequest req) {
		std::lock_guard<std::mutex> lk(detail::ReqMutex);
		if (!IsReady()) return 0;
		uint64_t id = detail::NextReqId++;
		req.reqId = id;
		uint32_t h = detail::Shared->reqHead;
		uint32_t next = (h + 1u) & NVR_ASSET_RING_MASK;
		if (next == detail::Shared->reqTail) return 0; // ring full
		detail::Shared->reqRing[h] = req;
		MemoryBarrier();
		detail::Shared->reqHead = next;
		SetEvent(detail::ReqEvent);
		return id;
	}

	inline void ReleaseRemoteResource(uint64_t resourceId) {
		if (!resourceId) return;
		std::lock_guard<std::mutex> lk(detail::ReqMutex);
		if (!IsReady()) return;
		const uint32_t nowTick = detail::PollTick.load(std::memory_order_relaxed);
		detail::DelayedReleases.push_back({ resourceId, nowTick + 8u });
	}

	inline void FlushPendingReleases(size_t maxBatch = 256u) {
		std::lock_guard<std::mutex> lk(detail::ReqMutex);
		if (!IsReady()) return;
		const uint32_t nowTick = detail::PollTick.load(std::memory_order_relaxed);
		for (size_t i = 0; i < detail::DelayedReleases.size(); ) {
			if ((int32_t)(nowTick - detail::DelayedReleases[i].readyTick) >= 0) {
				detail::PendingReleases.push_back(detail::DelayedReleases[i].resourceId);
				detail::DelayedReleases[i] = detail::DelayedReleases.back();
				detail::DelayedReleases.pop_back();
			} else {
				i++;
			}
		}
		if (detail::PendingReleases.empty()) return;
		size_t sent = 0;
		while (sent < maxBatch && !detail::PendingReleases.empty() && detail::FreeRingSlotsLocked() > 256u) {
			const uint64_t rid = detail::PendingReleases.back();
			detail::PendingReleases.pop_back();
			NvrAssetRequest req = {};
			req.reqId      = detail::NextReqId++;
			req.op         = NVR_ASSET_OP_RELEASE;
			req.resourceId = rid;
			const uint32_t h = detail::Shared->reqHead;
			detail::Shared->reqRing[h] = req;
			MemoryBarrier();
			detail::Shared->reqHead = (h + 1u) & NVR_ASSET_RING_MASK;
			sent++;
		}
		if (sent > 0) SetEvent(detail::ReqEvent);
	}

	inline uint32_t GetDeviceLocalVramMB() {
		return detail::Shared ? (uint32_t)detail::Shared->deviceLocalVramMB : 0u;
	}

	inline void ReleaseCompletionItem(CompletionItem& item) {
		if (item.image)  { item.image->Release();  item.image  = nullptr; }
		if (item.buffer) { item.buffer->Release(); item.buffer = nullptr; }
		if (item.comp.resourceId) {
			ReleaseRemoteResource(item.comp.resourceId);
			item.comp.resourceId = 0;
		}
	}

	inline void CancelRequest(uint64_t reqId) {
		if (!reqId) return;
		auto it = detail::Completed.find(reqId);
		if (it != detail::Completed.end()) {
			ReleaseCompletionItem(it->second);
			detail::Completed.erase(it);
			return;
		}
		if (detail::CancelledReqIds.insert(reqId).second) {
			detail::CancelledReqFifo.push_back(reqId);
			while (detail::CancelledReqFifo.size() > 8192u) {
				detail::CancelledReqIds.erase(detail::CancelledReqFifo.front());
				detail::CancelledReqFifo.pop_front();
			}
		}
	}

	inline void SignalSemDoneOnHelperExit() {
		if (!detail::SemDone || detail::LastWaitedTimeline == 0ull) return;
		const uint64_t want = detail::LastWaitedTimeline + 64ull;
		detail::LastWaitedTimeline = 0ull;
		uint64_t completed = 0ull;
		if (SUCCEEDED(detail::SemDone->GetCompletedValue(&completed)) && completed >= want)
			return;
		detail::SemDone->SignalFromHost(want);
	}

	inline void PollCompletions() {
		if (!detail::Available || !detail::Shared) return;
		detail::PollTick.fetch_add(1u, std::memory_order_relaxed);
		FlushPendingReleases();
		uint64_t maxTimelineToWait = detail::LastWaitedTimeline;

		while (detail::Shared->cmpTail != detail::Shared->cmpHead) {
			const uint32_t t = detail::Shared->cmpTail;
			const NvrAssetCompletion c = detail::Shared->cmpRing[t];
			MemoryBarrier();
			detail::Shared->cmpTail = (t + 1u) & NVR_ASSET_RING_MASK;

			if (c.op == NVR_ASSET_OP_SLAB_CREATED) {
				HANDLE h = (HANDLE)(uintptr_t)c.handleToParent;
				if (c.status == 0 && h && detail::Asset2) {
					NVR_EXT_IMPORT_MEMORY_DESC mdesc = {};
					mdesc.AllocationSize  = c.allocationSize;
					mdesc.MemoryTypeIndex = c.memoryTypeIndex;
					mdesc.Handle          = h;
					mdesc.pDebugName      = "AssetBank Texture Slab";
					ID3D9NvrExtSharedMemory* mem = nullptr;
					const HRESULT hr = detail::Asset2->ImportSharedMemory(&mdesc, &mem);
					CloseHandle(h);
					if (SUCCEEDED(hr) && mem) {
						detail::ImportedSlabs[(uint32_t)c.resourceId] = mem;
						Logger::Log("UNOFFICIAL AssetBank: imported %llu MiB shared slab #%llu (%s, totalSlabs=%u)",
							(unsigned long long)(c.allocationSize >> 20), (unsigned long long)c.resourceId, c.detail, (unsigned)detail::ImportedSlabs.size());
					} else {
						Logger::Log("[WARNING] AssetBank: ImportSharedMemory slab #%llu failed (hr=0x%08lX)",
							(unsigned long long)c.resourceId, hr);
					}
				} else if (h) {
					CloseHandle(h);
				}
				continue;
			}
			if (c.op == NVR_ASSET_OP_SLAB_FREED) {
				auto sit = detail::ImportedSlabs.find((uint32_t)c.resourceId);
				if (sit != detail::ImportedSlabs.end()) {
					if (sit->second) sit->second->Release();
					detail::ImportedSlabs.erase(sit);
					Logger::Log("UNOFFICIAL AssetBank: released empty %llu MiB shared slab #%llu (%s, remainingSlabs=%u)",
						(unsigned long long)(c.allocationSize ? (c.allocationSize >> 20) : 32ull), (unsigned long long)c.resourceId, c.detail, (unsigned)detail::ImportedSlabs.size());
				}
				continue;
			}

			if (detail::CancelledReqIds.erase(c.reqId) > 0u) {
				if (c.handleToParent) CloseHandle((HANDLE)(uintptr_t)c.handleToParent);
				if (c.resourceId) ReleaseRemoteResource(c.resourceId);
				continue;
			}

			CompletionItem item = {};
			item.comp = c;
			item.arrivalMs = GetTickCount64();
			if (c.status == 0 && c.op == NVR_ASSET_OP_LOAD_TEXTURE && c.slabId != 0u && c.handleToParent == 0u) {
				auto sit = detail::ImportedSlabs.find(c.slabId);
				if (sit != detail::ImportedSlabs.end() && detail::Asset2) {
					NVR_EXT_SLAB_IMAGE_DESC sdesc = {};
					sdesc.VkFormat       = c.vkFormat;
					sdesc.Width          = c.width;
					sdesc.Height         = c.height;
					sdesc.MipLevels      = c.mipLevels;
					sdesc.Usage          = c.usage;
					sdesc.Flags          = c.flags;
					sdesc.Layout         = c.layout;
					sdesc.AllowSrgbView  = c.allowSrgbView != 0;
					sdesc.MemoryOffset   = c.slabOffset;
					sdesc.AllocationSize = c.allocationSize;
					sdesc.pDebugName     = "AssetBank Slab Texture";
					const HRESULT hr = detail::Asset2->CreateImageOnSharedMemory(&sdesc, sit->second, &item.image);
					if (FAILED(hr)) {
						item.comp.status = (int32_t)hr;
						Logger::Log("[WARNING] AssetBank: CreateImageOnSharedMemory failed (hr=0x%08lX, slab=%u off=%llu size=%llu)",
							hr, c.slabId, (unsigned long long)c.slabOffset, (unsigned long long)c.allocationSize);
						if (c.resourceId) { ReleaseRemoteResource(c.resourceId); item.comp.resourceId = 0u; }
					} else if (c.timelineVal > maxTimelineToWait) {
						maxTimelineToWait = c.timelineVal;
					}
				} else {
					item.comp.status = -12;
					Logger::Log("[WARNING] AssetBank: missing slab #%u for texture completion", c.slabId);
					if (c.resourceId) { ReleaseRemoteResource(c.resourceId); item.comp.resourceId = 0u; }
				}
			} else if (c.status == 0 && c.handleToParent) {
				HANDLE h = (HANDLE)(uintptr_t)c.handleToParent;
				if (c.op == NVR_ASSET_OP_LOAD_TEXTURE) {
					NVR_EXT_IMPORT_IMAGE_DESC desc = {};
					desc.VkFormat        = c.vkFormat;
					desc.Width           = c.width;
					desc.Height          = c.height;
					desc.MipLevels       = c.mipLevels;
					desc.Usage           = c.usage;
					desc.Flags           = c.flags;
					desc.Layout          = c.layout;
					desc.MemoryTypeIndex = c.memoryTypeIndex;
					desc.AllocationSize  = c.allocationSize;
					desc.Dedicated       = c.dedicated != 0;
					desc.AllowSrgbView   = c.allowSrgbView != 0;
					desc.Handle          = h;
					desc.pDebugName      = "AssetBank Texture";
					const HRESULT hr = detail::Asset->ImportSharedImage(&desc, &item.image);
					CloseHandle(h);
					if (FAILED(hr)) {
						item.comp.status = (int32_t)hr;
						Logger::Log("[WARNING] AssetBank: ImportSharedImage failed (hr=0x%08lX, %ux%u fmt=%u mips=%u)",
							hr, c.width, c.height, c.vkFormat, c.mipLevels);
						if (c.resourceId) { ReleaseRemoteResource(c.resourceId); item.comp.resourceId = 0u; }
					} else if (c.timelineVal > maxTimelineToWait) {
						maxTimelineToWait = c.timelineVal;
					}
				} else if (c.op == NVR_ASSET_OP_UPLOAD_BUFFER || c.op == NVR_ASSET_OP_INIT_OUTER_BUFFERS) {
					NVR_EXT_IMPORT_BUFFER_DESC desc = {};
					desc.Size            = c.bufferSize;
					desc.AllocationSize  = c.allocationSize;
					desc.Usage           = c.usage;
					desc.MemoryTypeIndex = c.memoryTypeIndex;
					desc.DeviceAddress   = c.deviceAddress != 0;
					desc.Dedicated       = c.dedicated != 0;
					desc.Handle          = h;
					desc.pDebugName      = "AssetBank Buffer";
					const HRESULT hr = detail::Asset->ImportSharedBuffer(&desc, &item.buffer);
					CloseHandle(h);
					if (FAILED(hr)) {
						item.comp.status = (int32_t)hr;
						Logger::Log("[WARNING] AssetBank: ImportSharedBuffer failed (hr=0x%08lX, size=%llu)",
							hr, (unsigned long long)c.bufferSize);
						if (c.resourceId) { ReleaseRemoteResource(c.resourceId); item.comp.resourceId = 0u; }
					} else if (c.timelineVal > maxTimelineToWait) {
						maxTimelineToWait = c.timelineVal;
					}
				} else {
					CloseHandle(h);
				}
			} else if (c.status == 0 && c.timelineVal > maxTimelineToWait) {
				maxTimelineToWait = c.timelineVal;
			}
			detail::Completed.emplace(c.reqId, item);
		}

		if (maxTimelineToWait > detail::LastWaitedTimeline && detail::Share && detail::SemDone) {
			detail::Share->WaitShared(detail::SemDone, maxTimelineToWait);
			detail::LastWaitedTimeline = maxTimelineToWait;
		}

		if (detail::Process && WaitForSingleObject(detail::Process, 0) == WAIT_OBJECT_0) {
			SignalSemDoneOnHelperExit();
			detail::Available = false;
			return;
		}

		static uint64_t sLastReapMs = 0;
		const uint64_t nowMs = GetTickCount64();
		if (!detail::Completed.empty() && (nowMs - sLastReapMs) >= 1000ull) {
			sLastReapMs = nowMs;
			for (auto it = detail::Completed.begin(); it != detail::Completed.end(); ) {
				if (it->second.arrivalMs && (nowMs - it->second.arrivalMs) > 60000ull) {
					ReleaseCompletionItem(it->second);
					it = detail::Completed.erase(it);
				} else {
					++it;
				}
			}
		}
	}

	inline uint64_t SubmitRequestBlocking(NvrAssetRequest req, DWORD timeoutMs = 2000) {
		if (const uint64_t id = SubmitRequest(req)) return id;
		if (!IsReady()) return 0;
		const ULONGLONG deadline = GetTickCount64() + timeoutMs;
		for (;;) {
			if (detail::ReqEvent) SetEvent(detail::ReqEvent);
			PollCompletions();
			if (const uint64_t id = SubmitRequest(req)) return id;
			const ULONGLONG now = GetTickCount64();
			if (now >= deadline || !IsReady()) return 0;
			if (detail::Process && WaitForSingleObject(detail::Process, 0) == WAIT_OBJECT_0) return 0;
			if (detail::DoneEvent) WaitForSingleObject(detail::DoneEvent, (DWORD)(std::min<ULONGLONG>)(5, deadline - now));
			else Sleep(2);
		}
	}

	inline bool WaitForRequest(uint64_t reqId, CompletionItem& out, DWORD timeoutMs = 1500) {
		if (!reqId) return false;
		const ULONGLONG deadline = GetTickCount64() + timeoutMs;
		for (;;) {
			PollCompletions();
			auto it = detail::Completed.find(reqId);
			if (it != detail::Completed.end()) {
				out = it->second;
				detail::Completed.erase(it);
				return true;
			}
			const ULONGLONG now = GetTickCount64();
			if (now >= deadline) return false;
			if (WaitForSingleObject(detail::Process, 0) == WAIT_OBJECT_0) return false;
			WaitForSingleObject(detail::DoneEvent, (DWORD)(std::min<ULONGLONG>)(10, deadline - now));
		}
	}

	inline void RunSelfTest(IDirect3DDevice9* dev) {
		if (detail::SelfTested || !IsReady()) return;
		detail::SelfTested = true;

		LARGE_INTEGER freq = {}, t0 = {}, t1 = {};
		QueryPerformanceFrequency(&freq);
		QueryPerformanceCounter(&t0);

		NvrAssetRequest ping = {};
		ping.op = NVR_ASSET_OP_PING;
		CompletionItem pingCmp = {};
		if (!WaitForRequest(SubmitRequest(ping), pingCmp, 1000) || pingCmp.comp.status != 0) {
			Logger::Log("[WARNING] UNOFFICIAL AssetBank: self-test FAILED at PING (status=%d)", pingCmp.comp.status);
			return;
		}
		QueryPerformanceCounter(&t1);
		const double pingMs = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart;

		// Test 2: load a real DDS, import VkImage, register bindless + unregister, SetTextureOverride on 1x1 stub
		const char* candidates[] = {
			"textures\\water\\defaultwater.dds",
			"textures\\effects\\gradradial.dds",
			"textures\\effects\\bluenoise256.dds",
			"textures\\water\\water_d.dds"
		};
		CompletionItem imgCmp = {};
		bool imgOk = false;
		for (const char* path : candidates) {
			NvrAssetRequest treq = {};
			treq.op    = NVR_ASSET_OP_LOAD_TEXTURE;
			treq.flags = NVR_ASSET_TEX_ALLOW_BSA | NVR_ASSET_TEX_PREFER_LOOSE;
			strncpy_s(treq.relPath, sizeof(treq.relPath), path, _TRUNCATE);
			if (WaitForRequest(SubmitRequest(treq), imgCmp, 2000) && imgCmp.comp.status == 0 && imgCmp.image) {
				imgOk = true;
				break;
			}
		}
		if (!imgOk) {
			Logger::Log("[WARNING] UNOFFICIAL AssetBank: self-test FAILED at LOAD_TEXTURE (%d: %s)",
				imgCmp.comp.status, imgCmp.comp.detail);
			return;
		}

		UINT slot = 0;
		HRESULT hrReg = detail::Asset->RegisterSharedImage(imgCmp.image, FALSE, &slot);
		HRESULT hrUnreg = SUCCEEDED(hrReg) ? detail::Asset->UnregisterBindlessSlot(slot) : hrReg;

		IDirect3DTexture9* stub = nullptr;
		HRESULT hrStub = dev->CreateTexture(1, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &stub, nullptr);
		HRESULT hrOvrSet = SUCCEEDED(hrStub) ? detail::Asset->SetTextureOverride(stub, imgCmp.image) : hrStub;
		HRESULT hrOvrClr = SUCCEEDED(hrStub) ? detail::Asset->SetTextureOverride(stub, nullptr) : hrStub;
		if (stub) stub->Release();
		imgCmp.image->Release();
		ReleaseRemoteResource(imgCmp.comp.resourceId);

		if (FAILED(hrReg) || slot == 0 || FAILED(hrUnreg) || FAILED(hrOvrSet) || FAILED(hrOvrClr)) {
			Logger::Log("[WARNING] UNOFFICIAL AssetBank: self-test FAILED at bindless/override (reg=0x%08lX slot=%u unreg=0x%08lX ovr=0x%08lX/0x%08lX)",
				hrReg, slot, hrUnreg, hrOvrSet, hrOvrClr);
			return;
		}

		// Test 3: upload 4 KiB buffer via bulk SHM + import
		if (detail::BulkPtr && GetBulkBytes() >= NVR_ASSET_BULK_CTRL_OFFSET + 4096) {
			memset(detail::BulkPtr + NVR_ASSET_BULK_CTRL_OFFSET, 0x5Au, 4096);
		}
		NvrAssetRequest breq = {};
		breq.op         = NVR_ASSET_OP_UPLOAD_BUFFER;
		breq.flags      = 0x80u | 0x40u; // VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | INDEX_BUFFER_BIT
		breq.resourceId = NVR_ASSET_BULK_CTRL_OFFSET;
		breq.size       = 4096;
		CompletionItem bufCmp = {};
		const bool bufOk = WaitForRequest(SubmitRequest(breq), bufCmp, 2000)
			&& bufCmp.comp.status == 0 && bufCmp.buffer && bufCmp.buffer->GetSize() == 4096;
		UINT gotBytes = bufCmp.buffer ? bufCmp.buffer->GetSize() : 0u;
		if (bufCmp.buffer) bufCmp.buffer->Release();
		if (bufCmp.comp.resourceId) ReleaseRemoteResource(bufCmp.comp.resourceId);

		if (!bufOk) {
			Logger::Log("[WARNING] UNOFFICIAL AssetBank: self-test FAILED at UPLOAD_BUFFER (%d: %s)",
				bufCmp.comp.status, bufCmp.comp.detail);
			return;
		}

		NVR_EXT_VRAM_STATS dxvkSt = {};
		const bool asset3Ok = GetDxvkMemoryStats(dxvkSt);
		Logger::Log("UNOFFICIAL AssetBank: self-test PASS (ping=%.2f ms, image=%ux%u mips=%u slot=%u src=%s, override=OK, buffer=%uB, asset3=%s dxvk=%llu/%lluMB)",
			pingMs, imgCmp.comp.width, imgCmp.comp.height, imgCmp.comp.mipLevels, slot, imgCmp.comp.detail, gotBytes,
			asset3Ok ? "yes" : "no",
			(unsigned long long)(dxvkSt.DeviceLocalUsedBytes >> 20),
			(unsigned long long)(dxvkSt.DeviceLocalAllocatedBytes >> 20));
	}

	inline void Shutdown() {
		{
			std::lock_guard<std::mutex> lk(detail::ReqMutex);
			detail::Available = false;
			detail::PendingReleases.clear();
			detail::DelayedReleases.clear();
		}
		auto callbacks = detail::ShutdownCallbacks;
		for (auto fn : callbacks) if (fn) fn();
		detail::BsaSidecars.clear();

		for (auto& kv : detail::Completed) {
			ReleaseCompletionItem(kv.second);
		}
		detail::Completed.clear();
		detail::CancelledReqIds.clear();
		detail::CancelledReqFifo.clear();

		if (detail::Shared) {
			detail::Shared->quit = 1;
			MemoryBarrier();
			if (detail::ReqEvent) SetEvent(detail::ReqEvent);
		}
		if (detail::Process) {
			if (WaitForSingleObject(detail::Process, 1500) != WAIT_OBJECT_0) {
				Logger::Log("[WARNING] UNOFFICIAL AssetBank: helper did not exit within 1.5s; terminating");
				TerminateProcess(detail::Process, 1);
				WaitForSingleObject(detail::Process, 500);
			}
			CloseHandle(detail::Process);
			detail::Process = nullptr;
		}
		SignalSemDoneOnHelperExit();
		for (auto& kv : detail::ImportedSlabs) {
			if (kv.second) kv.second->Release();
		}
		detail::ImportedSlabs.clear();
		if (detail::SemDone) { detail::SemDone->Release(); detail::SemDone = nullptr; }
		if (detail::Asset3)  { detail::Asset3->Release();  detail::Asset3  = nullptr; }
		if (detail::Asset2)  { detail::Asset2->Release();  detail::Asset2  = nullptr; }
		if (detail::Asset)   { detail::Asset->Release();   detail::Asset = nullptr; }
		if (detail::Share)   { detail::Share->Release();   detail::Share = nullptr; }
		if (detail::Ext)     { detail::Ext->Release();     detail::Ext = nullptr; }
		detail::CachedBudgetBytes = 0ull;
		detail::CachedUsageBytes  = 0ull;
		detail::CachedBudgetMs    = 0ull;
		detail::LastTelemetryLogMs = 0ull;
		detail::PendingWsTrimAtMs  = 0ull;
		detail::LastPressureTrimMs = 0ull;
		detail::PollTick.store(0u, std::memory_order_relaxed);
		NvrAssetShared* sharedToUnmap = nullptr;
		{
			std::lock_guard<std::mutex> lk(detail::ReqMutex);
			detail::Available = false;
			sharedToUnmap = detail::Shared;
			detail::Shared = nullptr;
		}
		if (detail::BulkPtr) { UnmapViewOfFile(detail::BulkPtr); detail::BulkPtr = nullptr; }
		if (detail::BulkMapping) { CloseHandle(detail::BulkMapping); detail::BulkMapping = nullptr; }
		if (sharedToUnmap)  { UnmapViewOfFile(sharedToUnmap); }
		if (detail::Mapping) { CloseHandle(detail::Mapping); detail::Mapping = nullptr; }
		if (detail::ReqEvent) { CloseHandle(detail::ReqEvent); detail::ReqEvent = nullptr; }
		if (detail::DoneEvent) { CloseHandle(detail::DoneEvent); detail::DoneEvent = nullptr; }
		detail::Device = nullptr;
		detail::Available = false;
		detail::Initialized = false;
		detail::SelfTested = false;
		detail::LastWaitedTimeline = 0;
	}

	inline bool Init(IDirect3DDevice9* dev) {
		if (detail::Initialized) return detail::Available;
		detail::Initialized = true;
		if (!dev) return false;

		SettingManager::Configuration::ConfigNode node;
		const bool wanted = !TheSettingManager->Config.FillNode(&node, "Main.Main.Misc", "AssetHelper") || node.BoolValue;
		if (!wanted) return false;

		if (FAILED(dev->QueryInterface(__uuidof(ID3D9NvrExt), (void**)&detail::Ext)) || !detail::Ext)
			return false;
		if (FAILED(detail::Ext->QueryInterface(__uuidof(ID3D9NvrExtShare), (void**)&detail::Share)) || !detail::Share)
			return false;
		if (FAILED(detail::Ext->QueryInterface(__uuidof(ID3D9NvrExtAsset), (void**)&detail::Asset)) || !detail::Asset) {
			Logger::Log("UNOFFICIAL AssetBank: ID3D9NvrExtAsset unavailable in d3d9.dll (needs 1.10-assetbank); staying off");
			return false;
		}
		detail::Ext->QueryInterface(__uuidof(ID3D9NvrExtAsset2), (void**)&detail::Asset2);
		detail::Ext->QueryInterface(__uuidof(ID3D9NvrExtAsset3), (void**)&detail::Asset3);

		NVR_EXT_SHARE_INFO sinfo = {};
		detail::Share->GetShareInfo(&sinfo);
		if (!sinfo.Supported) {
			Logger::Log("UNOFFICIAL AssetBank: Vulkan external memory sharing unsupported; staying off");
			return false;
		}

		const std::wstring game = detail::GameDirW();
		const std::wstring candidates[] = { game, game + L"\\Data\\NVSE\\Plugins\\NvrRt" };
		std::wstring exe, helperDir;
		for (const std::wstring& dir : candidates) {
			if (detail::FileExistsW(dir + L"\\NvrRtHelper.exe")) {
				helperDir = dir;
				exe = dir + L"\\NvrRtHelper.exe";
				break;
			}
		}
		if (exe.empty()) {
			Logger::Log("UNOFFICIAL AssetBank: NvrRtHelper.exe not found; staying off");
			return false;
		}

		if (FAILED(detail::Share->CreateSharedFence(0, &detail::SemDone)) || !detail::SemDone) {
			Logger::Log("[WARNING] UNOFFICIAL AssetBank: CreateSharedFence failed; staying off");
			Shutdown();
			return false;
		}

		static volatile LONG sSeq = 0;
		wchar_t base[112] = {};
		swprintf_s(base, L"Local\\NvrAsset-%lu-%llu-%ld", GetCurrentProcessId(), (unsigned long long)GetTickCount64(), InterlockedIncrement(&sSeq));
		detail::Mapping     = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(NvrAssetShared), base);
		detail::Shared      = detail::Mapping ? (NvrAssetShared*)MapViewOfFile(detail::Mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(NvrAssetShared)) : nullptr;
		detail::BulkMapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, NVR_ASSET_BULK_BYTES, (std::wstring(base) + NVR_ASSET_SHM_BULK_SUFFIX).c_str());
		detail::BulkPtr     = detail::BulkMapping ? (uint8_t*)MapViewOfFile(detail::BulkMapping, FILE_MAP_ALL_ACCESS, 0, 0, NVR_ASSET_BULK_BYTES) : nullptr;
		detail::ReqEvent    = CreateEventW(nullptr, FALSE, FALSE, (std::wstring(base) + NVR_ASSET_SHM_REQ_SUFFIX).c_str());
		detail::DoneEvent   = CreateEventW(nullptr, FALSE, FALSE, (std::wstring(base) + NVR_ASSET_SHM_DONE_SUFFIX).c_str());
		if (!detail::Shared || !detail::BulkPtr || !detail::ReqEvent || !detail::DoneEvent) {
			Logger::Log("[WARNING] UNOFFICIAL AssetBank: SHM setup failed; staying off");
			Shutdown();
			return false;
		}

		memset(detail::Shared, 0, sizeof(NvrAssetShared));
		detail::Shared->magic           = NVR_ASSET_PROTOCOL_MAGIC;
		detail::Shared->version         = NVR_ASSET_PROTOCOL_VERSION;
		detail::Shared->size            = sizeof(NvrAssetShared);
		detail::Shared->parentPid       = GetCurrentProcessId();
		detail::Shared->vendorId        = sinfo.VendorId;
		detail::Shared->deviceLuidValid = sinfo.DeviceLUIDValid ? 1u : 0u;
		memcpy(detail::Shared->deviceLuid, sinfo.DeviceLUID, 8);
		memcpy(detail::Shared->deviceUuid, sinfo.DeviceUUID, 16);
		detail::Shared->bulkBytes       = NVR_ASSET_BULK_BYTES;

		const std::string dataDirUtf8 = detail::WideToUtf8(game + L"\\Data");
		strncpy_s(detail::Shared->dataDir, sizeof(detail::Shared->dataDir), dataDirUtf8.c_str(), _TRUNCATE);

		std::vector<std::string> bsas;
		detail::CollectBsas(dataDirUtf8, bsas);
		detail::Shared->bsaCount = (uint32_t)bsas.size();
		for (size_t i = 0; i < bsas.size(); i++)
			strncpy_s(detail::Shared->bsaNames[i], sizeof(detail::Shared->bsaNames[i]), bsas[i].c_str(), _TRUNCATE);

		std::wstring cmdLine = L"\"" + exe + L"\" --asset-server --shm " + base + L" --log NvrAssetHelper.log";
		STARTUPINFOW si = { sizeof(si) };
		PROCESS_INFORMATION pi = {};
		if (!CreateProcessW(exe.c_str(), &cmdLine[0], nullptr, nullptr, FALSE,
			CREATE_NO_WINDOW | ABOVE_NORMAL_PRIORITY_CLASS, nullptr, helperDir.c_str(), &si, &pi)) {
			Logger::Log("[WARNING] UNOFFICIAL AssetBank: CreateProcessW failed (err=%lu)", GetLastError());
			Shutdown();
			return false;
		}
		CloseHandle(pi.hThread);
		detail::Process = pi.hProcess;

		HANDLE localSem = nullptr;
		HANDLE remoteSem = nullptr;
		const HRESULT hrSem = detail::SemDone->CreateHandle(&localSem);
		if (FAILED(hrSem) || !localSem) {
			if (localSem) CloseHandle(localSem);
			Logger::Log("[WARNING] UNOFFICIAL AssetBank: failed to create semaphore handle (hr=0x%08lX)", hrSem);
			Shutdown();
			return false;
		}
		// DUPLICATE_CLOSE_SOURCE always closes localSem even when DuplicateHandle returns FALSE.
		if (!DuplicateHandle(GetCurrentProcess(), localSem, detail::Process, &remoteSem, 0, FALSE,
			DUPLICATE_SAME_ACCESS | DUPLICATE_CLOSE_SOURCE)) {
			Logger::Log("[WARNING] UNOFFICIAL AssetBank: failed to duplicate semaphore handle (err=%lu)", GetLastError());
			Shutdown();
			return false;
		}
		detail::Shared->semDoneHandle = (uint64_t)(uintptr_t)remoteSem;
		detail::Shared->clientFlags   = detail::Asset2 ? NVR_ASSET_CLIENT_SLABS : 0u;
		MemoryBarrier();
		detail::Shared->setupDone = 1;
		SetEvent(detail::ReqEvent);

		const ULONGLONG deadline = GetTickCount64() + 2000;
		while (detail::Shared->state == NVR_ASSET_STATE_STARTING) {
			const ULONGLONG now = GetTickCount64();
			if (now >= deadline) break;
			if (WaitForSingleObject(detail::Process, 0) == WAIT_OBJECT_0) break;
			WaitForSingleObject(detail::DoneEvent, (DWORD)(std::min<ULONGLONG>)(25, deadline - now));
		}

		if (detail::Shared->state != NVR_ASSET_STATE_READY) {
			Logger::Log("[WARNING] UNOFFICIAL AssetBank: helper did not become ready (state=%u, msg=%s)",
				detail::Shared->state, detail::Shared->statusMsg);
			Shutdown();
			return false;
		}

		detail::Device = dev;
		detail::Available = true;
		detail::InitFailCount = 0u;
		detail::NextInitRetryMs = 0ull;
		Logger::Log("UNOFFICIAL AssetBank: %s", detail::Shared->statusMsg);

		// Index BSA _rmaos.dds / _coat.dds sidecars once at startup so RmaosDraw::Find can resolve them without touching 32-bit I/O.
		{
			detail::BsaSidecars.clear();
			NvrAssetRequest lreq = {};
			lreq.op         = NVR_ASSET_OP_LIST_SUFFIXES;
			lreq.resourceId = NVR_ASSET_BULK_CTRL_OFFSET;
			lreq.size       = NVR_ASSET_BULK_CTRL_BYTES;
			strncpy_s(lreq.relPath, sizeof(lreq.relPath), "_rmaos.dds|_coat.dds", _TRUNCATE);
			CompletionItem lcmp = {};
			if (WaitForRequest(SubmitRequest(lreq), lcmp, 1500) && lcmp.comp.status == 0 && lcmp.comp.bufferSize > 0 &&
			    detail::BulkPtr && GetBulkBytes() >= NVR_ASSET_BULK_CTRL_OFFSET + NVR_ASSET_BULK_CTRL_BYTES) {
				const size_t n = (std::min<size_t>)((size_t)lcmp.comp.bufferSize, NVR_ASSET_BULK_CTRL_BYTES);
				const char* ctrlBase = (const char*)(detail::BulkPtr + NVR_ASSET_BULK_CTRL_OFFSET);
				size_t start = 0;
				for (size_t i = 0; i < n; i++) {
					if (ctrlBase[i] == '\n' || ctrlBase[i] == '\0') {
						if (i > start) {
							std::string key(ctrlBase + start, i - start);
							key = detail::NormalizeSidecarKey(key);
							if (!key.empty()) detail::BsaSidecars.insert(std::move(key));
						}
						start = i + 1;
					}
				}
				if (n > start) {
					std::string key(ctrlBase + start, n - start);
					key = detail::NormalizeSidecarKey(key);
					if (!key.empty()) detail::BsaSidecars.insert(std::move(key));
				}
				if (!detail::BsaSidecars.empty())
					Logger::Log("UNOFFICIAL AssetBank: %u BSA PBR sidecar(s) indexed", (unsigned)detail::BsaSidecars.size());
			}
		}

		RunSelfTest(dev);
		return true;
	}

	inline void Tick(IDirect3DDevice9* dev) {
		if (detail::Initialized && detail::Device && dev && dev != detail::Device) {
			detail::InitFailCount = 0u;
			detail::NextInitRetryMs = 0ull;
			Shutdown();
		}
		if (!detail::Initialized) {
			const uint64_t nowMs = GetTickCount64();
			if (detail::InitFailCount >= 4u) return;
			if (detail::NextInitRetryMs != 0ull && nowMs < detail::NextInitRetryMs) return;
			if (!Init(dev) && !detail::Initialized) {
				detail::InitFailCount++;
				const uint64_t backoffMs = 5000ull << (std::min)(detail::InitFailCount - 1u, 3u);
				detail::NextInitRetryMs = GetTickCount64() + backoffMs;
				if (detail::InitFailCount >= 4u)
					Logger::Log("[WARNING] UNOFFICIAL AssetBank: helper init failed %u times; stopping retries for this session", detail::InitFailCount);
				else
					Logger::Log("[WARNING] UNOFFICIAL AssetBank: helper init failed (attempt %u/4); retrying in %llu ms", detail::InitFailCount, (unsigned long long)backoffMs);
			}
			return;
		}
		if (detail::Available) {
			PollCompletions();
			const uint64_t nowMs = GetTickCount64();

			// Worldspace / interior-exterior transition settle: free genuinely empty DXVK chunks safely
			// without live chunk defragmentation (NVR_EXT_TRIM_DEFRAG) or bindless resets, which can
			// trigger nvlddmkm 153 / VK_ERROR_DEVICE_LOST when relocating active GPU textures/buffers.
			if (detail::PendingWsTrimAtMs != 0ull && nowMs >= detail::PendingWsTrimAtMs) {
				detail::PendingWsTrimAtMs = 0ull;
				const VramGovernorState gov = GetVramGovernor();
				const bool purgeGamebryo = gov.valid && gov.pressure >= VramPressure::Elevated;
				TrimDxvkMemory(NVR_EXT_TRIM_FREE_EMPTY, "worldspace", purgeGamebryo);
				detail::LastPressureTrimMs = nowMs;
			}

			if (detail::LastTelemetryLogMs == 0ull) {
				detail::LastTelemetryLogMs = nowMs;
			} else if (nowMs - detail::LastTelemetryLogMs >= 10000ull) {
				detail::LastTelemetryLogMs = nowMs;
				const VramGovernorState gov = GetVramGovernor();
				HelperTelemetry ht = {};
				GetHelperTelemetry(ht);
				NVR_EXT_VRAM_STATS dxvkSt = {};
				const bool hasDxvkSt = GetDxvkMemoryStats(dxvkSt);

				// Under Critical/OverBudget pressure, free empty DXVK chunks and purge Gamebryo caches (30 s cooldown prevents hitches).
				if (gov.valid && gov.pressure >= VramPressure::Critical && (nowMs - detail::LastPressureTrimMs) >= 30000ull &&
					((hasDxvkSt && dxvkSt.DeviceLocalEmptyChunks > 0u) || gov.pressure >= VramPressure::OverBudget)) {
					detail::LastPressureTrimMs = nowMs;
					TrimDxvkMemory(NVR_EXT_TRIM_FREE_EMPTY, "pressure", true);
					if (hasDxvkSt) GetDxvkMemoryStats(dxvkSt);
				}

				const double mb = 1.0 / (1024.0 * 1024.0);
				const double gamePct = gov.valid ? (100.0 * gov.usageFrac) : 0.0;
				const double helpPct = ht.vramBudgetBytes > 0ull ? (100.0 * (double)ht.vramUsageBytes / (double)ht.vramBudgetBytes) : 0.0;
				const double slackMB = ht.slabTotalBytes > ht.slabUsedBytes ? (double)(ht.slabTotalBytes - ht.slabUsedBytes) * mb : 0.0;
				if (hasDxvkSt) {
					Logger::Log(
						"UNOFFICIAL AssetBank VRAM [10s]: game=%.1f/%.1f MB (%.1f%% %s) | dxvk=%.1f/%.1f MB (chunks=%u mov=%u emp=%u) | helper=%.1f/%.1f MB (%.1f%%) | slabs=%u (used=%.1f/%.1f MB, slack=%.1f MB) | dedicated=%u (%.1f MB)",
						(double)gov.usageBytes * mb, (double)gov.budgetBytes * mb, gamePct, VramPressureName(gov.pressure),
						(double)dxvkSt.DeviceLocalUsedBytes * mb, (double)dxvkSt.DeviceLocalAllocatedBytes * mb,
						dxvkSt.DeviceLocalChunkCount, dxvkSt.DeviceLocalMovableChunks, dxvkSt.DeviceLocalEmptyChunks,
						(double)ht.vramUsageBytes * mb, (double)ht.vramBudgetBytes * mb, helpPct,
						ht.slabCount, (double)ht.slabUsedBytes * mb, (double)ht.slabTotalBytes * mb, slackMB,
						ht.dedicatedCount, (double)ht.dedicatedBytes * mb);
				} else {
					Logger::Log(
						"UNOFFICIAL AssetBank VRAM [10s]: game=%.1f/%.1f MB (%.1f%% %s) | helper=%.1f/%.1f MB (%.1f%%) | slabs=%u (used=%.1f/%.1f MB, slack=%.1f MB) | dedicated=%u (%.1f MB)",
						(double)gov.usageBytes * mb, (double)gov.budgetBytes * mb, gamePct, VramPressureName(gov.pressure),
						(double)ht.vramUsageBytes * mb, (double)ht.vramBudgetBytes * mb, helpPct,
						ht.slabCount, (double)ht.slabUsedBytes * mb, (double)ht.slabTotalBytes * mb, slackMB,
						ht.dedicatedCount, (double)ht.dedicatedBytes * mb);
				}
			}
		}
	}

	inline ID3D9NvrExtAsset* GetAssetExt() {
		return detail::Asset;
	}

} // namespace AssetBank
