#pragma once
// UNOFFICIAL 2026-12-06 (1.10-assetbank): 64-bit asynchronous Vulkan Asset & Memory Server.
// Included inside anonymous namespace in NvrRtHelper.cpp (uses VulkanDevice, FindMemoryType, OpenLog, Log, ExeDir).

#include "NvrAssetProtocol.h"
#include "NvrAssetBsa.inl"
#include "NvrAssetDds.inl"
#include "NvrAssetEsm.inl"
#include "NvrAssetNif.inl"
#include "../../src/core/AlphaCoverageMips.h"

namespace NvrAsset {

struct ServerResource {
	VkImage        image = VK_NULL_HANDLE;
	VkBuffer       buffer = VK_NULL_HANDLE;
	VkDeviceMemory memory = VK_NULL_HANDLE;
	uint64_t       timelineVal = 0;
	uint32_t       slabId = 0;
	uint64_t       slabOffset = 0;
	uint64_t       slabSize = 0;
	uint64_t       allocSize = 0;
	uint64_t       releaseAfterMs = 0;
};

struct UploadSlot {
	VkCommandBuffer cmdBuf = VK_NULL_HANDLE;
	VkFence         fence = VK_NULL_HANDLE;
	Buffer          staging = {};
	bool            inFlight = false;
};

struct TextureSlab {
	uint32_t       slabId = 0;
	uint32_t       memTypeIndex = 0;
	uint32_t       poolTag = 0; // NvrAssetTexPool(flags): 0=World, 1=Rmaos, 2=Offload, 3=MipTail
	VkDeviceMemory memory = VK_NULL_HANDLE;
	VkDeviceSize   size = 0;
	std::vector<std::pair<uint64_t, uint64_t>> freeSpans;
	uint32_t       liveAllocs = 0;
	uint64_t       emptySinceMs = 0;
};

static inline const char* PoolTagName(uint32_t poolTag) {
	switch (poolTag & 3u) {
		case 0u: return "world";
		case 1u: return "rmaos";
		case 2u: return "offload";
		case 3u: return "miptail";
		default: return "world";
	}
}

static inline float PoolTagPriority(uint32_t poolTag) {
	switch (poolTag & 3u) {
		case 0u: return 0.35f; // OuterRingLod world textures
		case 1u: return 0.25f; // PBR _rmaos / _coat sidecars (evictable under OS paging)
		case 2u: return 0.40f; // TextureOffload streaming textures
		case 3u: return 0.75f; // Mip-tails (always resident fallback)
		default: return 0.35f;
	}
}

struct SpanAllocator {
	struct Span { uint32_t off; uint32_t cnt; };
	std::vector<Span> freeSpans;
	uint32_t cap = 0u;
	uint32_t used = 0u;

	void Reset(uint32_t c) {
		cap = c;
		used = 0u;
		freeSpans.clear();
		if (c > 0u) freeSpans.push_back({ 0u, c });
	}

	bool Alloc(uint32_t n, uint32_t& outOff) {
		if (n == 0u) { outOff = 0u; return true; }
		for (size_t i = 0; i < freeSpans.size(); i++) {
			if (freeSpans[i].cnt >= n) {
				outOff = freeSpans[i].off;
				if (freeSpans[i].cnt == n) {
					freeSpans.erase(freeSpans.begin() + i);
				} else {
					freeSpans[i].off += n;
					freeSpans[i].cnt -= n;
				}
				used += n;
				return true;
			}
		}
		return false;
	}

	void Free(uint32_t off, uint32_t n) {
		if (n == 0u) return;
		used = (used >= n) ? (used - n) : 0u;
		size_t pos = 0;
		while (pos < freeSpans.size() && freeSpans[pos].off < off) pos++;
		freeSpans.insert(freeSpans.begin() + pos, { off, n });
		if (pos + 1 < freeSpans.size() && freeSpans[pos].off + freeSpans[pos].cnt == freeSpans[pos + 1].off) {
			freeSpans[pos].cnt += freeSpans[pos + 1].cnt;
			freeSpans.erase(freeSpans.begin() + pos + 1);
		}
		if (pos > 0 && freeSpans[pos - 1].off + freeSpans[pos - 1].cnt == freeSpans[pos].off) {
			freeSpans[pos - 1].cnt += freeSpans[pos].cnt;
			freeSpans.erase(freeSpans.begin() + pos);
		}
	}
};

struct DecodedTexJob {
	NvrAssetRequest      req = {};
	const char*          srcTag = nullptr;
	std::vector<uint8_t> rawFile;
	NvrDds::ParsedDds    dds = {};
	int32_t              failStatus = 0;
	char                 failDetail[64] = {};
};

struct TexWorkerPool {
	struct BatchState {
		DecodedTexJob*                 jobs = nullptr;
		size_t                         jobCount = 0;
		const NvrBsa::AssetFilesystem* fs = nullptr;
		std::atomic<size_t>            nextIdx{ 0 };
		std::atomic<size_t>            remaining{ 0 };
	};

	std::vector<std::thread>        threads;
	std::mutex                      mtx;
	std::condition_variable         cvWork;
	std::condition_variable         cvDone;
	bool                            stopping = false;
	uint64_t                        epoch = 0;
	std::shared_ptr<BatchState>     curBatch;

	void Start(size_t numThreads = 3u) {
		Stop();
		stopping = false;
		threads.reserve(numThreads);
		for (size_t t = 0; t < numThreads; t++) {
			threads.emplace_back([this]() { WorkerLoop(); });
		}
	}

	void Stop() {
		{
			std::lock_guard<std::mutex> lk(mtx);
			stopping = true;
			epoch++;
			curBatch.reset();
			cvWork.notify_all();
			cvDone.notify_all();
		}
		for (auto& th : threads) {
			if (th.joinable()) th.join();
		}
		threads.clear();
	}

	void Run(DecodedTexJob* j, size_t n, const NvrBsa::AssetFilesystem* assetFs) {
		if (!n || !j || !assetFs) return;
		if (threads.empty()) {
			for (size_t i = 0; i < n; i++) ProcessOne(j[i], *assetFs);
			return;
		}
		auto batch = std::make_shared<BatchState>();
		batch->jobs = j;
		batch->jobCount = n;
		batch->fs = assetFs;
		batch->nextIdx.store(0u, std::memory_order_relaxed);
		batch->remaining.store(n, std::memory_order_release);
		{
			std::lock_guard<std::mutex> lk(mtx);
			curBatch = batch;
			epoch++;
			cvWork.notify_all();
		}
		std::unique_lock<std::mutex> lk(mtx);
		cvDone.wait(lk, [this, &batch]() { return stopping || batch->remaining.load(std::memory_order_acquire) == 0u; });
		if (curBatch == batch) curBatch.reset();
	}

private:
	static void ProcessOne(DecodedTexJob& job, const NvrBsa::AssetFilesystem& assetFs) {
		if (!assetFs.ReadAsset(job.req.relPath,
			(job.req.flags & NVR_ASSET_TEX_PREFER_LOOSE) != 0,
			(job.req.flags & NVR_ASSET_TEX_ALLOW_BSA) != 0,
			job.rawFile, &job.srcTag)) {
			job.failStatus = -2;
			strncpy_s(job.failDetail, sizeof(job.failDetail), "not found", _TRUNCATE);
			return;
		}
		if ((job.req.flags & NVR_ASSET_TEX_ALPHA_MIPS) != 0u) {
			const uint32_t cutByte = (job.req.extra & 0xFFu);
			const float cutoff = (cutByte > 0u) ? ((float)cutByte / 255.0f) : 0.5f;
			AlphaCoverageMips::RebuildDdsInPlace(job.rawFile, cutoff);
		}
		if (!NvrDds::Parse(job.rawFile, job.req.minMip, job.req.maxDim, job.dds) || !job.dds.dstPayloadBytes) {
			std::vector<uint8_t>().swap(job.rawFile);
			job.failStatus = -3;
			strncpy_s(job.failDetail, sizeof(job.failDetail), "unsupported or bad DDS", _TRUNCATE);
			return;
		}
	}

	void WorkerLoop() {
		uint64_t myEpoch = 0;
		for (;;) {
			std::shared_ptr<BatchState> batch;
			{
				std::unique_lock<std::mutex> lk(mtx);
				cvWork.wait(lk, [this, &myEpoch]() { return stopping || (epoch != myEpoch && curBatch != nullptr); });
				if (stopping) return;
				myEpoch = epoch;
				batch   = curBatch;
			}
			if (!batch) continue;
			for (;;) {
				const size_t i = batch->nextIdx.fetch_add(1u, std::memory_order_relaxed);
				if (i >= batch->jobCount) break;
				ProcessOne(batch->jobs[i], *batch->fs);
				if (batch->remaining.fetch_sub(1u, std::memory_order_acq_rel) == 1u) {
					std::lock_guard<std::mutex> lk(mtx);
					cvDone.notify_one();
				}
			}
		}
	}
};

struct AssetServerCtx {
	VulkanDevice   vk;
	VkQueue        queue = VK_NULL_HANDLE;
	VkCommandPool  cmdPool = VK_NULL_HANDLE;
	static constexpr uint32_t kUploadSlots = 6u;
	UploadSlot     uploadSlots[kUploadSlots] = {};
	uint32_t       uploadSlotIdx = 0;
	VkSemaphore    semDone = VK_NULL_HANDLE;
	uint64_t       nextTimeline = 0;

	PFN_vkGetMemoryWin32HandleKHR  getMemoryWin32Handle = nullptr;
	PFN_vkGetSemaphoreCounterValue getSemaphoreCounter = nullptr;

	HANDLE         parentProc = nullptr;
	HANDLE         shmHandle = nullptr;
	NvrAssetShared* shared = nullptr;
	HANDLE         bulkHandle = nullptr;
	uint8_t*       bulkPtr = nullptr;
	HANDLE         reqEvent = nullptr;
	HANDLE         doneEvent = nullptr;

	TexWorkerPool  workerPool;
	NvrBsa::AssetFilesystem fs;
	struct CachedSubmesh {
		uint32_t firstIndex;
		uint32_t indexCount;
		int32_t  vertexOffset;
		uint32_t flags;
		float    bmin[3];
		float    bmax[3];
		float    emit[3];
		float    specPower;
		float    alphaRef;
		int32_t  nifShapeIdx = -1;
		std::string nodeName;
		std::string diffuseTex;
		std::string normalTex;
		std::string glowTex;
		std::string rmaosTex;
		std::string envMaskTex;
		float envMapScale = 0.0f;
	};

	struct OuterMeshEntry {
		bool     tried = false;
		float    cachedUnitMaxRad = -1.0f;
		uint32_t refCount = 0u;
		uint64_t zeroRefSinceMs = 0ull;
		uint32_t vertStart = 0u;
		uint32_t vertCount = 0u;
		uint32_t idxStart = 0u;
		uint32_t idxCount = 0u;
		std::vector<CachedSubmesh> subs;
	};

	struct OuterGrassMeshEntry {
		bool tried = false;
		std::vector<NvrNif::ParsedSubmesh> subs;
	};

	struct ExportedBuf {
		VkBuffer       buffer = VK_NULL_HANDLE;
		VkDeviceMemory memory = VK_NULL_HANDLE;
		VkBufferUsageFlags usage = 0;
		VkDeviceSize   size = 0;
		VkDeviceSize   allocSize = 0;
		uint32_t       memTypeIndex = 0;
	};

	struct RetiredOuterSpan {
		uint32_t vOff = 0;
		uint32_t vCnt = 0;
		uint32_t iOff = 0;
		uint32_t iCnt = 0;
		uint64_t readyMs = 0;
	};

	uint64_t       nextResourceId = 1;
	std::unordered_map<uint64_t, ServerResource> resources;
	std::vector<ServerResource> deferredReleases;

	bool           useTextureSlabs = false;
	uint32_t       nextSlabId = 1u;
	std::vector<TextureSlab> slabs;

	// Outer-ring LOD 64-bit compact 32B mega-buffers & ESM/NIF state
	static constexpr uint32_t kTerrainSlots      = NVR_OUTER_TERRAIN_SLOTS; // covers 37x37 (1369) + headroom
	static constexpr uint32_t kTerrainSlotVerts  = 1248u;     // 4 * 289 land + 81 water
	static constexpr uint32_t kTerrainSlotIdx    = 6528u;     // 4 * 1536 land + 384 water
	static constexpr uint32_t kGrassSlots        = NVR_OUTER_GRASS_SLOTS;   // covers 21x21 (441) + headroom
	static constexpr uint32_t kGrassSlotVerts8G  = 5120u;
	static constexpr uint32_t kGrassSlotIdx8G    = 8192u;
	static constexpr uint32_t kGrassSlotVertsHi  = 10240u;
	static constexpr uint32_t kGrassSlotIdxHi    = 15360u;
	uint32_t       outerGrassSlotVerts   = kGrassSlotVerts8G;
	uint32_t       outerGrassSlotIdx     = kGrassSlotIdx8G;

	uint32_t       outerMaxAllVerts      = 16777216u;
	uint32_t       outerMaxAllIndices    = 50331648u;
	uint32_t       outerStaticMaxVerts   = 0u;
	uint32_t       outerStaticMaxIndices = 0u;
	uint32_t       outerTerrainVertBase  = 0u;
	uint32_t       outerTerrainIdxBase   = 0u;
	uint32_t       outerGrassVertBase    = 0u;
	uint32_t       outerGrassIdxBase     = 0u;

	ExportedBuf    outerVertBuf;
	ExportedBuf    outerIdxBuf;
	SpanAllocator  outerStaticVertAlloc;
	SpanAllocator  outerStaticIdxAlloc;
	std::vector<RetiredOuterSpan> outerRetiredSpans;
	std::unordered_map<int64_t, std::vector<std::string>> outerCellNifs;
	std::unordered_map<int64_t, uint64_t> outerCellLastReqId;
	uint32_t       outerStaticCellLoads = 0;
	uint32_t       outerRmaosHits = 0;
	uint64_t       lastOuterSweepMs = 0ull;
	uint64_t       lastTelemetryMs = 0ull;
	NvrEsm::WorldCatalog outerCatalog;
	std::unordered_map<std::string, OuterMeshEntry> outerMeshCache;
	std::unordered_map<std::string, OuterGrassMeshEntry> outerGrassCache;
};

inline uint16_t FloatToHalf(float f) {
	if (!std::isfinite(f)) f = 0.0f;
	f = std::clamp(f, -65000.0f, 65000.0f);
	uint32_t x = 0;
	memcpy(&x, &f, 4);
	const uint32_t sign = (x >> 16) & 0x8000u;
	const int exp = (int)((x >> 23) & 0xFFu) - 127 + 15;
	const uint32_t mant = x & 0x007FFFFFu;
	if (exp <= 0) {
		if (exp < -10) return (uint16_t)sign;
		const uint32_t m = mant | 0x00800000u;
		const int shift = 14 - exp;
		uint32_t h = m >> shift;
		if ((m >> (shift - 1)) & 1u) h++;
		return (uint16_t)(sign | h);
	} else if (exp >= 31) {
		return (uint16_t)(sign | 0x7BFFu);
	}
	uint32_t h = sign | ((uint32_t)exp << 10) | (mant >> 13);
	if (mant & 0x00001000u) h++;
	return (uint16_t)h;
}

inline uint32_t PackOctSnorm2x16(float nx, float ny, float nz) {
	const float len = sqrtf(nx * nx + ny * ny + nz * nz);
	if (!(len > 1.0e-6f)) { nx = 0.0f; ny = 0.0f; nz = 1.0f; }
	else { nx /= len; ny /= len; nz /= len; }
	const float l1 = fabsf(nx) + fabsf(ny) + fabsf(nz);
	float ox = nx / l1;
	float oy = ny / l1;
	if (nz < 0.0f) {
		const float sx = (1.0f - fabsf(oy)) * (ox >= 0.0f ? 1.0f : -1.0f);
		const float sy = (1.0f - fabsf(ox)) * (oy >= 0.0f ? 1.0f : -1.0f);
		ox = sx;
		oy = sy;
	}
	const int16_t qx = (int16_t)std::clamp((int)lrintf(std::clamp(ox, -1.0f, 1.0f) * 32767.0f), -32767, 32767);
	const int16_t qy = (int16_t)std::clamp((int)lrintf(std::clamp(oy, -1.0f, 1.0f) * 32767.0f), -32767, 32767);
	return (uint32_t)(uint16_t)qx | ((uint32_t)(uint16_t)qy << 16u);
}

inline uint32_t PackSnorm4x8(float tx, float ty, float tz, float hasTan) {
	int8_t q[4] = {};
	if (hasTan > 0.5f) {
		const float len = sqrtf(tx * tx + ty * ty + tz * tz);
		if (!(len > 1.0e-6f)) { tx = 1.0f; ty = 0.0f; tz = 0.0f; }
		else { tx /= len; ty /= len; tz /= len; }
		q[0] = (int8_t)std::clamp((int)lrintf(std::clamp(tx, -1.0f, 1.0f) * 127.0f), -127, 127);
		q[1] = (int8_t)std::clamp((int)lrintf(std::clamp(ty, -1.0f, 1.0f) * 127.0f), -127, 127);
		q[2] = (int8_t)std::clamp((int)lrintf(std::clamp(tz, -1.0f, 1.0f) * 127.0f), -127, 127);
		q[3] = 127;
	}
	return (uint32_t)(uint8_t)q[0]
	     | ((uint32_t)(uint8_t)q[1] << 8u)
	     | ((uint32_t)(uint8_t)q[2] << 16u)
	     | ((uint32_t)(uint8_t)q[3] << 24u);
}

inline NvrOuterVertex PackOuterVertex(const NvrGpuWorldVertex& v) {
	NvrOuterVertex o = {};
	o.pos[0]   = v.posU[0];
	o.pos[1]   = v.posU[1];
	o.pos[2]   = v.posU[2];
	o.uvHalf   = (uint32_t)FloatToHalf(v.posU[3]) | ((uint32_t)FloatToHalf(v.normV[3]) << 16u);
	o.normOct  = PackOctSnorm2x16(v.normV[0], v.normV[1], v.normV[2]);
	o.tanSnorm = PackSnorm4x8(v.tanSign[0], v.tanSign[1], v.tanSign[2], v.tanSign[3]);
	o.color    = v.extra[0];
	o.splat    = v.extra[1];
	return o;
}

inline void ResetOuterPartitions(AssetServerCtx& ctx) {
	ctx.outerStaticVertAlloc.Reset(ctx.outerStaticMaxVerts);
	ctx.outerStaticIdxAlloc.Reset(ctx.outerStaticMaxIndices);
	ctx.outerRetiredSpans.clear();
	ctx.outerCellNifs.clear();
	ctx.outerCellLastReqId.clear();
	ctx.outerStaticCellLoads = 0;
	ctx.outerRmaosHits = 0;
	ctx.lastOuterSweepMs = 0ull;
}

inline UploadSlot* AcquireUploadSlot(AssetServerCtx& ctx, VkDeviceSize needed) {
	UploadSlot& slot = ctx.uploadSlots[ctx.uploadSlotIdx];
	ctx.uploadSlotIdx = (ctx.uploadSlotIdx + 1u) % AssetServerCtx::kUploadSlots;
	if (slot.inFlight) {
		for (;;) {
			const VkResult wr = vkWaitForFences(ctx.vk.device, 1, &slot.fence, VK_TRUE, 50000000ull);
			if (wr == VK_SUCCESS) break;
			if (wr != VK_TIMEOUT) return nullptr;
			if ((ctx.shared && ctx.shared->quit) ||
			    (ctx.parentProc && WaitForSingleObject(ctx.parentProc, 0) == WAIT_OBJECT_0))
				return nullptr;
		}
		slot.inFlight = false;
	}
	if (!slot.staging.buffer || slot.staging.size < needed) {
		if (slot.staging.buffer) {
			DestroyBuffer(ctx.vk, slot.staging);
			slot.staging = {};
		}
		const VkDeviceSize allocSize = std::max<VkDeviceSize>(needed, 16ull << 20);
		if (!CreateBuffer(ctx.vk, allocSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true, slot.staging, false))
			return nullptr;
	}
	vkResetFences(ctx.vk.device, 1, &slot.fence);
	vkResetCommandBuffer(slot.cmdBuf, 0);
	VkCommandBufferBeginInfo cbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
	cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	if (vkBeginCommandBuffer(slot.cmdBuf, &cbi) != VK_SUCCESS)
		return nullptr;
	return &slot;
}

inline VkResult SubmitUploadSlot(AssetServerCtx& ctx, UploadSlot& slot, uint64_t signalVal) {
	vkEndCommandBuffer(slot.cmdBuf);
	VkTimelineSemaphoreSubmitInfo tsInfo = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
	tsInfo.signalSemaphoreValueCount = 1;
	tsInfo.pSignalSemaphoreValues    = &signalVal;

	VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, &tsInfo };
	si.commandBufferCount   = 1;
	si.pCommandBuffers      = &slot.cmdBuf;
	si.signalSemaphoreCount = 1;
	si.pSignalSemaphores    = &ctx.semDone;

	const VkResult vr = vkQueueSubmit(ctx.queue, 1, &si, slot.fence);
	if (vr == VK_SUCCESS) slot.inFlight = true;
	return vr;
}

inline void WaitAllUploadSlots(AssetServerCtx& ctx) {
	for (uint32_t i = 0; i < AssetServerCtx::kUploadSlots; i++) {
		if (ctx.uploadSlots[i].inFlight) {
			vkWaitForFences(ctx.vk.device, 1, &ctx.uploadSlots[i].fence, VK_TRUE, UINT64_MAX);
			ctx.uploadSlots[i].inFlight = false;
		}
	}
}

inline bool AllocFromSlab(TextureSlab& slab, uint64_t size, uint64_t align, uint64_t& outOff) {
	align = std::max<uint64_t>(align, 1ull);
	for (size_t i = 0; i < slab.freeSpans.size(); i++) {
		const uint64_t sOff = slab.freeSpans[i].first;
		const uint64_t sLen = slab.freeSpans[i].second;
		const uint64_t alignedOff = (sOff + align - 1ull) & ~(align - 1ull);
		const uint64_t pad = alignedOff - sOff;
		if (pad <= sLen && size <= (sLen - pad)) {
			outOff = alignedOff;
			const uint64_t rem = sLen - pad - size;
			slab.freeSpans.erase(slab.freeSpans.begin() + i);
			size_t ins = i;
			if (pad > 0ull) {
				slab.freeSpans.insert(slab.freeSpans.begin() + ins, { sOff, pad });
				ins++;
			}
			if (rem > 0ull) {
				slab.freeSpans.insert(slab.freeSpans.begin() + ins, { alignedOff + size, rem });
			}
			slab.liveAllocs++;
			slab.emptySinceMs = 0;
			return true;
		}
	}
	return false;
}

inline void FreeToSlab(TextureSlab& slab, uint64_t off, uint64_t size) {
	if (slab.liveAllocs > 0u) slab.liveAllocs--;
	if (slab.liveAllocs == 0u) slab.emptySinceMs = GetTickCount64();
	if (!size) return;
	size_t pos = 0;
	while (pos < slab.freeSpans.size() && slab.freeSpans[pos].first < off) pos++;
	slab.freeSpans.insert(slab.freeSpans.begin() + pos, { off, size });
	if (pos + 1 < slab.freeSpans.size() && slab.freeSpans[pos].first + slab.freeSpans[pos].second == slab.freeSpans[pos + 1].first) {
		slab.freeSpans[pos].second += slab.freeSpans[pos + 1].second;
		slab.freeSpans.erase(slab.freeSpans.begin() + pos + 1);
	}
	if (pos > 0 && slab.freeSpans[pos - 1].first + slab.freeSpans[pos - 1].second == slab.freeSpans[pos].first) {
		slab.freeSpans[pos - 1].second += slab.freeSpans[pos].second;
		slab.freeSpans.erase(slab.freeSpans.begin() + pos);
	}
}

inline void FreeToTextureSlab(AssetServerCtx& ctx, uint32_t slabId, uint64_t off, uint64_t size) {
	for (TextureSlab& slab : ctx.slabs) {
		if (slab.slabId == slabId) {
			FreeToSlab(slab, off, size);
			return;
		}
	}
}

inline void PushCompletion(AssetServerCtx& ctx, const NvrAssetCompletion& c);
inline bool DuplicateExportedMemoryHandle(AssetServerCtx& ctx, VkDeviceMemory mem, HANDLE& outParentHandle, char* errBuf, size_t errCap);

inline bool AllocFromTextureSlabs(
	AssetServerCtx& ctx, uint64_t size, uint64_t align, uint32_t memType, uint32_t poolTag,
	uint32_t& outSlabId, uint64_t& outOff, VkDeviceMemory& outMem, bool* outBudgetCapped = nullptr)
{
	if (outBudgetCapped) *outBudgetCapped = false;
	// 32 MiB lifetime-segregated slabs halve worst-case straggler slack vs 64 MiB while staying well below driver alloc limits.
	constexpr uint64_t kSlabBytes = 32ull << 20;
	const size_t maxSlabs = (ctx.shared && ctx.shared->deviceLocalVramMB > 0u)
		? std::clamp<size_t>((size_t)(ctx.shared->deviceLocalVramMB / 32u) / 3u, 32u, 96u)
		: 64u;
	if (!ctx.useTextureSlabs || !size || size > (16ull << 20)) return false;

	poolTag &= 3u;
	for (TextureSlab& slab : ctx.slabs) {
		if (slab.memTypeIndex != memType || slab.poolTag != poolTag) continue;
		if (AllocFromSlab(slab, size, align, outOff)) {
			outSlabId = slab.slabId;
			outMem    = slab.memory;
			return true;
		}
	}
	if (ctx.slabs.size() >= maxSlabs) {
		if (outBudgetCapped) *outBudgetCapped = true;
		return false;
	}
	if (ctx.shared && ctx.shared->helperVramBudgetBytes > 0ull) {
		const uint64_t capPct = (poolTag == 0u || poolTag == 2u) ? 92ull : 98ull;
		if (ctx.shared->helperVramUsageBytes >= (ctx.shared->helperVramBudgetBytes * capPct) / 100ull) {
			if (outBudgetCapped) *outBudgetCapped = true;
			return false;
		}
	}

	VkExportMemoryAllocateInfo exportInfo = { VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO };
	exportInfo.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
#ifdef VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME
	VkMemoryPriorityAllocateInfoEXT prioInfo = { VK_STRUCTURE_TYPE_MEMORY_PRIORITY_ALLOCATE_INFO_EXT };
	prioInfo.priority = PoolTagPriority(poolTag);
	if (ctx.vk.hasMemoryPriority) exportInfo.pNext = &prioInfo;
#endif
	VkMemoryAllocateInfo allocInfo = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &exportInfo };
	allocInfo.allocationSize  = kSlabBytes;
	allocInfo.memoryTypeIndex = memType;

	VkDeviceMemory slabMem = VK_NULL_HANDLE;
	if (vkAllocateMemory(ctx.vk.device, &allocInfo, nullptr, &slabMem) != VK_SUCCESS || !slabMem)
		return false;

	HANDLE parentHandle = nullptr;
	char errBuf[64] = {};
	if (!DuplicateExportedMemoryHandle(ctx, slabMem, parentHandle, errBuf, sizeof(errBuf))) {
		vkFreeMemory(ctx.vk.device, slabMem, nullptr);
		return false;
	}

	TextureSlab slab = {};
	slab.slabId       = ctx.nextSlabId++;
	slab.memTypeIndex = memType;
	slab.poolTag      = poolTag;
	slab.memory       = slabMem;
	slab.size         = kSlabBytes;
	slab.freeSpans.push_back({ 0ull, kSlabBytes });

	AllocFromSlab(slab, size, align, outOff);
	outSlabId = slab.slabId;
	outMem    = slab.memory;
	ctx.slabs.push_back(std::move(slab));

	// Push SLAB_CREATED completion FIFO ahead of any texture completions referencing this slabId
	NvrAssetCompletion sc = {};
	sc.reqId           = 0;
	sc.op              = NVR_ASSET_OP_SLAB_CREATED;
	sc.status          = 0;
	sc.resourceId      = outSlabId;
	sc.handleToParent  = (uint64_t)(uintptr_t)parentHandle;
	sc.allocationSize  = kSlabBytes;
	sc.memoryTypeIndex = memType;
	snprintf(sc.detail, sizeof(sc.detail), "slab=%u size=32MB pool=%s memType=%u", outSlabId, PoolTagName(poolTag), memType);
	PushCompletion(ctx, sc);
	Log("AssetServer: created 32 MiB shared slab #%u (pool=%s, memType=%u, totalSlabs=%u)",
		outSlabId, PoolTagName(poolTag), memType, (unsigned)ctx.slabs.size());
	return true;
}

inline void DrainRetiredOuterSpans(AssetServerCtx& ctx, uint64_t nowMs, bool forceWait) {
	if (ctx.outerRetiredSpans.empty()) return;
	for (size_t i = 0; i < ctx.outerRetiredSpans.size(); ) {
		const auto& sp = ctx.outerRetiredSpans[i];
		if (forceWait || nowMs >= sp.readyMs) {
			ctx.outerStaticVertAlloc.Free(sp.vOff, sp.vCnt);
			ctx.outerStaticIdxAlloc.Free(sp.iOff, sp.iCnt);
			ctx.outerRetiredSpans[i] = ctx.outerRetiredSpans.back();
			ctx.outerRetiredSpans.pop_back();
		} else {
			i++;
		}
	}
}

inline void SweepZeroRefOuterMeshes(AssetServerCtx& ctx, uint64_t nowMs, bool forceAll = false, const std::string* skipKey = nullptr, const std::unordered_set<std::string>* skipSet = nullptr) {
	for (auto it = ctx.outerMeshCache.begin(); it != ctx.outerMeshCache.end(); ) {
		if ((skipKey && it->first == *skipKey) || (skipSet && skipSet->count(it->first))) { ++it; continue; }
		const AssetServerCtx::OuterMeshEntry& me = it->second;
		const bool hasSpan = (me.vertCount > 0u || me.idxCount > 0u);
		const bool expireSpan = hasSpan && (me.zeroRefSinceMs != 0ull) && (forceAll || nowMs >= me.zeroRefSinceMs + 5000ull);
		const bool expireEmpty = !hasSpan && me.tried && me.zeroRefSinceMs != 0ull && nowMs >= me.zeroRefSinceMs + 5000ull;
		if (me.refCount == 0u && (expireSpan || expireEmpty)) {
			if (hasSpan) {
				ctx.outerRetiredSpans.push_back({
					me.vertStart, me.vertCount,
					me.idxStart, me.idxCount,
					me.zeroRefSinceMs + 500ull
				});
			}
			it = ctx.outerMeshCache.erase(it);
		} else {
			++it;
		}
	}
}

inline void UpdateHelperTelemetry(AssetServerCtx& ctx, bool forceVramQuery) {
	if (!ctx.shared) return;
	uint64_t slabTotal = 0ull, slabUsed = 0ull;
	for (const TextureSlab& slab : ctx.slabs) {
		uint64_t freeBytes = 0ull;
		for (const auto& sp : slab.freeSpans) freeBytes += sp.second;
		slabTotal += (uint64_t)slab.size;
		slabUsed  += (slab.size > freeBytes) ? ((uint64_t)slab.size - freeBytes) : 0ull;
	}
	uint64_t dedBytes = 0ull;
	uint32_t dedCount = 0u;
	for (const auto& kv : ctx.resources) {
		const ServerResource& r = kv.second;
		if (r.image != VK_NULL_HANDLE && r.slabId == 0u) {
			dedBytes += r.allocSize;
			dedCount++;
		}
	}
	for (const ServerResource& r : ctx.deferredReleases) {
		if (r.image != VK_NULL_HANDLE && r.slabId == 0u) {
			dedBytes += r.allocSize;
			dedCount++;
		}
	}
	ctx.shared->helperSlabCount       = (uint32_t)ctx.slabs.size();
	ctx.shared->helperSlabTotalBytes  = slabTotal;
	ctx.shared->helperSlabUsedBytes   = slabUsed;
	ctx.shared->helperDedicatedCount  = dedCount;
	ctx.shared->helperDedicatedBytes  = dedBytes;

	const uint64_t nowMs = GetTickCount64();
	if (forceVramQuery || nowMs >= ctx.lastTelemetryMs + 1000ull) {
		ctx.lastTelemetryMs = nowMs;
		if (ctx.vk.hasMemoryBudget && ctx.vk.physical) {
			VkPhysicalDeviceMemoryBudgetPropertiesEXT budget = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT };
			VkPhysicalDeviceMemoryProperties2 props2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, &budget };
			vkGetPhysicalDeviceMemoryProperties2(ctx.vk.physical, &props2);
			uint64_t totBudget = 0ull, totUsage = 0ull;
			for (uint32_t h = 0; h < props2.memoryProperties.memoryHeapCount && h < VK_MAX_MEMORY_HEAPS; h++) {
				if (props2.memoryProperties.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
					totBudget += (uint64_t)budget.heapBudget[h];
					totUsage  += (uint64_t)budget.heapUsage[h];
				}
			}
			ctx.shared->helperVramBudgetBytes = totBudget;
			ctx.shared->helperVramUsageBytes  = totUsage;
		}
	}
}

inline void DrainReleases(AssetServerCtx& ctx, bool forceWait) {
	const uint64_t nowMs = GetTickCount64();
	if (!forceWait) UpdateHelperTelemetry(ctx, false);
	if (forceWait || nowMs >= ctx.lastOuterSweepMs + 500ull) {
		ctx.lastOuterSweepMs = nowMs;
		SweepZeroRefOuterMeshes(ctx, nowMs, forceWait);
	}
	DrainRetiredOuterSpans(ctx, nowMs, forceWait);

	if (!ctx.deferredReleases.empty()) {
		uint64_t completed = 0;
		if (!forceWait && ctx.getSemaphoreCounter)
			ctx.getSemaphoreCounter(ctx.vk.device, ctx.semDone, &completed);
		if (forceWait)
			vkDeviceWaitIdle(ctx.vk.device);

		for (size_t i = 0; i < ctx.deferredReleases.size(); ) {
			const ServerResource& r = ctx.deferredReleases[i];
			if (forceWait || (completed >= r.timelineVal && nowMs >= r.releaseAfterMs)) {
				if (r.image)  vkDestroyImage(ctx.vk.device, r.image, nullptr);
				if (r.buffer) vkDestroyBuffer(ctx.vk.device, r.buffer, nullptr);
				if (r.slabId != 0u) {
					FreeToTextureSlab(ctx, r.slabId, r.slabOffset, r.slabSize);
				} else if (r.memory) {
					vkFreeMemory(ctx.vk.device, r.memory, nullptr);
				}
				ctx.deferredReleases[i] = ctx.deferredReleases.back();
				ctx.deferredReleases.pop_back();
			} else {
				i++;
			}
		}
	}

	// Reclaim empty 32 MiB slabs beyond 1 warm slab per (memoryType, poolTag) after 5s grace period
	if (!ctx.slabs.empty()) {
		std::unordered_map<uint64_t, uint32_t> emptyCountByKey;
		for (size_t i = 0; i < ctx.slabs.size(); ) {
			TextureSlab& slab = ctx.slabs[i];
			if (slab.liveAllocs == 0u) {
				bool hasPendingRel = false;
				for (const ServerResource& dr : ctx.deferredReleases) {
					if (dr.slabId == slab.slabId) { hasPendingRel = true; break; }
				}
				if (hasPendingRel) { i++; continue; }
				const uint64_t key = ((uint64_t)slab.memTypeIndex << 4) | (uint64_t)(slab.poolTag & 3u);
				uint32_t& cnt = emptyCountByKey[key];
				cnt++;
				if (forceWait || (cnt > 1u && slab.emptySinceMs != 0ull && nowMs >= slab.emptySinceMs + 5000ull)) {
					const uint32_t freedId = slab.slabId;
					const uint32_t freedPool = slab.poolTag;
					const uint64_t freedSize = slab.size;
					if (slab.memory) vkFreeMemory(ctx.vk.device, slab.memory, nullptr);
					if (!forceWait) {
						NvrAssetCompletion sc = {};
						sc.op             = NVR_ASSET_OP_SLAB_FREED;
						sc.status         = 0;
						sc.resourceId     = freedId;
						sc.allocationSize = freedSize;
						snprintf(sc.detail, sizeof(sc.detail), "slab=%u pool=%s freed", freedId, PoolTagName(freedPool));
						PushCompletion(ctx, sc);
					}
					ctx.slabs.erase(ctx.slabs.begin() + i);
					Log("AssetServer: freed empty %llu MiB shared slab #%u (pool=%s, remainingSlabs=%u)",
						(unsigned long long)(freedSize >> 20), freedId, PoolTagName(freedPool), (unsigned)ctx.slabs.size());
					continue;
				}
			}
			i++;
		}
	}
}

inline void PushCompletion(AssetServerCtx& ctx, const NvrAssetCompletion& c) {
	uint32_t h = ctx.shared->cmpHead;
	uint32_t next = (h + 1u) & NVR_ASSET_RING_MASK;
	while (next == ctx.shared->cmpTail) {
		if (WaitForSingleObject(ctx.parentProc, 1) == WAIT_OBJECT_0 || ctx.shared->quit) return;
	}
	ctx.shared->cmpRing[h] = c;
	MemoryBarrier();
	ctx.shared->cmpHead = next;
}

inline void HandlePing(AssetServerCtx& ctx, const NvrAssetRequest& req) {
	NvrAssetCompletion c = {};
	c.reqId  = req.reqId;
	c.op     = req.op;
	c.status = 0;
	strncpy_s(c.detail, sizeof(c.detail), ctx.vk.properties.deviceName, _TRUNCATE);
	PushCompletion(ctx, c);
}

inline void HandleListSuffixes(AssetServerCtx& ctx, const NvrAssetRequest& req) {
	NvrAssetCompletion c = {};
	c.reqId  = req.reqId;
	c.op     = req.op;
	c.status = 0;

	std::vector<std::string> suffixes;
	{
		const char* p = req.relPath;
		while (*p) {
			const char* sep = strchr(p, '|');
			std::string s = sep ? std::string(p, sep - p) : std::string(p);
			for (char& ch : s) ch = (char)std::tolower((unsigned char)ch);
			if (!s.empty()) suffixes.push_back(std::move(s));
			if (!sep) break;
			p = sep + 1;
		}
	}

	std::unordered_map<std::string, uint8_t> seen;
	size_t writePos = 0;
	const size_t totalCap = (ctx.bulkPtr && ctx.shared) ? (size_t)ctx.shared->bulkBytes : 0u;
	const size_t bulkOff  = (req.resourceId < totalCap) ? (size_t)req.resourceId : 0u;
	const size_t avail    = totalCap - bulkOff;
	const size_t reqCap   = (req.size > 0 && req.size <= avail) ? (size_t)req.size : avail;
	const size_t cap      = (reqCap > 1u) ? (reqCap - 1u) : 0u;
	uint8_t* dstPtr       = ctx.bulkPtr ? (ctx.bulkPtr + bulkOff) : nullptr;
	uint32_t matchCount = 0;
	if (!suffixes.empty() && cap > 0u && dstPtr) {
		for (const auto& arc : ctx.fs.archives) {
			for (const auto& kv : arc->entries) {
				const std::string& path = kv.first;
				bool matched = false;
				for (const std::string& suf : suffixes) {
					if (path.size() >= suf.size() && path.compare(path.size() - suf.size(), suf.size(), suf) == 0) {
						matched = true;
						break;
					}
				}
				if (!matched || !seen.emplace(path, 1).second) continue;
				const size_t needed = path.size() + 1u;
				if (writePos + needed > cap) break;
				memcpy(dstPtr + writePos, path.data(), path.size());
				writePos += path.size();
				dstPtr[writePos++] = '\n';
				matchCount++;
			}
		}
		dstPtr[writePos] = '\0';
	}
	c.bufferSize = writePos;
	snprintf(c.detail, sizeof(c.detail), "%u matches", matchCount);
	PushCompletion(ctx, c);
}

inline void CloseParentHandle(AssetServerCtx& ctx, HANDLE parentHandle) {
	if (parentHandle && ctx.parentProc)
		DuplicateHandle(ctx.parentProc, parentHandle, nullptr, nullptr, 0, FALSE, DUPLICATE_CLOSE_SOURCE);
}

inline void HandleLoadTextureBatch(AssetServerCtx& ctx, std::deque<NvrAssetRequest>& q, std::deque<DecodedTexJob>& preDecoded) {
	struct BatchItem {
		NvrAssetRequest req = {};
		const char* srcTag = nullptr;
		std::vector<uint8_t> rawFile;
		NvrDds::ParsedDds dds = {};
		VkDeviceSize stagedOff = 0;
		VkImage image = VK_NULL_HANDLE;
		VkDeviceMemory memory = VK_NULL_HANDLE;
		uint32_t slabId = 0;
		uint64_t slabOffset = 0;
		uint32_t memType = 0;
		VkDeviceSize allocSize = 0;
		HANDLE parentHandle = nullptr;
		uint32_t imgFlags = 0;
		bool valid = false;
	};

	constexpr size_t kMaxBatchCount = 32u;
	constexpr VkDeviceSize kMaxBatchStaging = 32ull * 1024ull * 1024ull;

	if (preDecoded.empty() && !q.empty()) {
		const size_t n = (std::min)(q.size(), kMaxBatchCount);
		std::vector<DecodedTexJob> jobs(n);
		for (size_t i = 0; i < n; i++) {
			jobs[i].req = q.front();
			q.pop_front();
		}
		ctx.workerPool.Run(jobs.data(), jobs.size(), &ctx.fs);
		for (size_t i = 0; i < jobs.size(); i++)
			preDecoded.push_back(std::move(jobs[i]));
	}

	std::vector<BatchItem> items;
	items.reserve(kMaxBatchCount);
	VkDeviceSize totalStaging = 0;

	while (!preDecoded.empty() && items.size() < kMaxBatchCount) {
		DecodedTexJob& job = preDecoded.front();
		if (job.failStatus != 0) {
			NvrAssetCompletion c = {};
			c.reqId = job.req.reqId; c.op = job.req.op; c.status = job.failStatus;
			if (job.failStatus == -3) {
				static uint32_t sBadDdsLogs = 0;
				if (sBadDdsLogs < 16u) {
					sBadDdsLogs++;
					Log("OuterRing/Texture unsupported or bad DDS: '%s'", job.req.relPath);
				}
			}
			strncpy_s(c.detail, sizeof(c.detail), job.failDetail, _TRUNCATE);
			PushCompletion(ctx, c);
			preDecoded.pop_front();
			continue;
		}

		const VkDeviceSize alignedBytes = (job.dds.dstPayloadBytes + 255ull) & ~255ull;
		if (!items.empty() && totalStaging + alignedBytes > kMaxBatchStaging)
			break; // leave remaining pre-decoded jobs for next batch

		BatchItem bi = {};
		bi.req       = job.req;
		bi.srcTag    = job.srcTag;
		const uint8_t* oldBase = job.rawFile.data();
		const ptrdiff_t payloadOff = (job.dds.payload && oldBase) ? (job.dds.payload - oldBase) : -1;
		bi.rawFile   = std::move(job.rawFile);
		bi.dds       = job.dds;
		if (payloadOff >= 0) bi.dds.payload = bi.rawFile.data() + payloadOff;
		bi.stagedOff = totalStaging;
		bi.valid     = true;
		totalStaging += alignedBytes;
		items.push_back(std::move(bi));
		preDecoded.pop_front();
	}

	if (items.empty()) return;

	UploadSlot* slot = AcquireUploadSlot(ctx, totalStaging);
	if (!slot) {
		for (const BatchItem& bi : items) {
			NvrAssetCompletion c = {};
			c.reqId = bi.req.reqId; c.op = bi.req.op; c.status = -4;
			strncpy_s(c.detail, sizeof(c.detail), "staging alloc failed", _TRUNCATE);
			PushCompletion(ctx, c);
		}
		return;
	}

	std::vector<VkImageMemoryBarrier> toDstBars;
	std::vector<VkImageMemoryBarrier> toReadBars;
	std::vector<size_t> readyIndices;
	toDstBars.reserve(items.size());
	toReadBars.reserve(items.size());
	readyIndices.reserve(items.size());

	for (size_t idx = 0; idx < items.size(); idx++) {
		BatchItem& bi = items[idx];
		NvrDds::CopyExpandedToStaging(bi.dds, (uint8_t*)slot->staging.mapped + bi.stagedOff);
		std::vector<uint8_t>().swap(bi.rawFile);
		bi.dds.payload = nullptr;

		NvrAssetCompletion failC = {};
		failC.reqId = bi.req.reqId;
		failC.op    = bi.req.op;

		const VkFormat baseFmt = (VkFormat)bi.dds.vkFormat;
		const VkFormat srgbFmt = bi.dds.allowSrgbView ? (VkFormat)NvrDds::PickVkSrgbCounterpart(bi.dds.vkFormat) : VK_FORMAT_UNDEFINED;
		VkFormat fmtList[2] = { baseFmt, srgbFmt };

		VkExternalMemoryImageCreateInfo extImgInfo = { VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO };
		extImgInfo.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;

		VkImageFormatListCreateInfo fmtListInfo = { VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, &extImgInfo };
		fmtListInfo.viewFormatCount = 2;
		fmtListInfo.pViewFormats    = fmtList;

		VkImageCreateInfo imgInfo = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
		imgInfo.pNext         = (srgbFmt != VK_FORMAT_UNDEFINED) ? (const void*)&fmtListInfo : (const void*)&extImgInfo;
		imgInfo.flags         = (srgbFmt != VK_FORMAT_UNDEFINED) ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0u;
		imgInfo.imageType     = VK_IMAGE_TYPE_2D;
		imgInfo.format        = baseFmt;
		imgInfo.extent        = { bi.dds.width, bi.dds.height, 1u };
		imgInfo.mipLevels     = bi.dds.mipLevels;
		imgInfo.arrayLayers   = 1u;
		imgInfo.samples       = VK_SAMPLE_COUNT_1_BIT;
		imgInfo.tiling        = VK_IMAGE_TILING_OPTIMAL;
		imgInfo.usage         = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
		imgInfo.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
		imgInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		bi.imgFlags           = imgInfo.flags;

		VkResult vr = vkCreateImage(ctx.vk.device, &imgInfo, nullptr, &bi.image);
		if (vr != VK_SUCCESS) {
			failC.status = -5; snprintf(failC.detail, sizeof(failC.detail), "vkCreateImage %d", (int)vr);
			PushCompletion(ctx, failC); bi.valid = false; continue;
		}

		VkMemoryRequirements memReq = {};
		vkGetImageMemoryRequirements(ctx.vk.device, bi.image, &memReq);
		int32_t memType = FindMemoryType(ctx.vk, memReq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
		if (memType < 0) memType = FindMemoryType(ctx.vk, memReq.memoryTypeBits, 0);
		if (memType < 0) {
			vkDestroyImage(ctx.vk.device, bi.image, nullptr); bi.image = VK_NULL_HANDLE;
			failC.status = -6; strncpy_s(failC.detail, sizeof(failC.detail), "no memory type", _TRUNCATE);
			PushCompletion(ctx, failC); bi.valid = false; continue;
		}
		bi.memType   = (uint32_t)memType;
		bi.allocSize = memReq.size;

		const uint32_t poolTag = NvrAssetTexPool(bi.req.flags);
		VkDeviceMemory slabMem = VK_NULL_HANDLE;
		bool slabBudgetCapped = false;
		if (AllocFromTextureSlabs(ctx, memReq.size, memReq.alignment, bi.memType, poolTag, bi.slabId, bi.slabOffset, slabMem, &slabBudgetCapped)) {
			vr = vkBindImageMemory(ctx.vk.device, bi.image, slabMem, bi.slabOffset);
			if (vr != VK_SUCCESS) {
				FreeToTextureSlab(ctx, bi.slabId, bi.slabOffset, bi.allocSize);
				bi.slabId = 0; bi.slabOffset = 0;
				vkDestroyImage(ctx.vk.device, bi.image, nullptr); bi.image = VK_NULL_HANDLE;
				failC.status = -8; snprintf(failC.detail, sizeof(failC.detail), "vkBindImageMemory(slab) %d", (int)vr);
				PushCompletion(ctx, failC); bi.valid = false; continue;
			}
		} else if (slabBudgetCapped) {
			vkDestroyImage(ctx.vk.device, bi.image, nullptr); bi.image = VK_NULL_HANDLE;
			failC.status = -11; snprintf(failC.detail, sizeof(failC.detail), "slab/vram budget cap (slabs=%u)", (unsigned)ctx.slabs.size());
			PushCompletion(ctx, failC); bi.valid = false; continue;
		} else {
			VkExportMemoryAllocateInfo exportInfo = { VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO };
			exportInfo.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
#ifdef VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME
			VkMemoryPriorityAllocateInfoEXT prioInfo = { VK_STRUCTURE_TYPE_MEMORY_PRIORITY_ALLOCATE_INFO_EXT };
			prioInfo.priority = PoolTagPriority(poolTag);
			if (ctx.vk.hasMemoryPriority) exportInfo.pNext = &prioInfo;
#endif
			VkMemoryDedicatedAllocateInfo dedicatedInfo = { VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, &exportInfo };
			dedicatedInfo.image = bi.image;
			VkMemoryAllocateInfo allocInfo = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &dedicatedInfo };
			allocInfo.allocationSize  = memReq.size;
			allocInfo.memoryTypeIndex = bi.memType;

			vr = vkAllocateMemory(ctx.vk.device, &allocInfo, nullptr, &bi.memory);
			if (vr != VK_SUCCESS) {
				vkDestroyImage(ctx.vk.device, bi.image, nullptr); bi.image = VK_NULL_HANDLE;
				failC.status = -7; snprintf(failC.detail, sizeof(failC.detail), "vkAllocateMemory %d", (int)vr);
				PushCompletion(ctx, failC); bi.valid = false; continue;
			}
			vr = vkBindImageMemory(ctx.vk.device, bi.image, bi.memory, 0);
			if (vr != VK_SUCCESS) {
				vkFreeMemory(ctx.vk.device, bi.memory, nullptr);
				vkDestroyImage(ctx.vk.device, bi.image, nullptr);
				bi.memory = VK_NULL_HANDLE; bi.image = VK_NULL_HANDLE;
				failC.status = -8; snprintf(failC.detail, sizeof(failC.detail), "vkBindImageMemory %d", (int)vr);
				PushCompletion(ctx, failC); bi.valid = false; continue;
			}

			HANDLE localHandle = nullptr;
			VkMemoryGetWin32HandleInfoKHR getHandle = { VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR };
			getHandle.memory     = bi.memory;
			getHandle.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
			vr = ctx.getMemoryWin32Handle(ctx.vk.device, &getHandle, &localHandle);
			if (vr != VK_SUCCESS || !localHandle) {
				vkFreeMemory(ctx.vk.device, bi.memory, nullptr);
				vkDestroyImage(ctx.vk.device, bi.image, nullptr);
				bi.memory = VK_NULL_HANDLE; bi.image = VK_NULL_HANDLE;
				failC.status = -9; snprintf(failC.detail, sizeof(failC.detail), "GetWin32Handle %d", (int)vr);
				PushCompletion(ctx, failC); bi.valid = false; continue;
			}
			if (!DuplicateHandle(GetCurrentProcess(), localHandle, ctx.parentProc, &bi.parentHandle, 0, FALSE,
			                     DUPLICATE_SAME_ACCESS | DUPLICATE_CLOSE_SOURCE)) {
				vkFreeMemory(ctx.vk.device, bi.memory, nullptr);
				vkDestroyImage(ctx.vk.device, bi.image, nullptr);
				bi.memory = VK_NULL_HANDLE; bi.image = VK_NULL_HANDLE;
				failC.status = -10; snprintf(failC.detail, sizeof(failC.detail), "DuplicateHandle err %lu", GetLastError());
				PushCompletion(ctx, failC); bi.valid = false; continue;
			}
		}

		VkImageMemoryBarrier toDst = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
		toDst.srcAccessMask    = 0;
		toDst.dstAccessMask    = VK_ACCESS_TRANSFER_WRITE_BIT;
		toDst.oldLayout        = VK_IMAGE_LAYOUT_UNDEFINED;
		toDst.newLayout        = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		toDst.image            = bi.image;
		toDst.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, bi.dds.mipLevels, 0, 1 };
		toDstBars.push_back(toDst);

		VkImageMemoryBarrier toRead = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
		toRead.srcAccessMask    = VK_ACCESS_TRANSFER_WRITE_BIT;
		toRead.dstAccessMask    = 0;
		toRead.oldLayout        = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		toRead.newLayout        = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		toRead.image            = bi.image;
		toRead.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, bi.dds.mipLevels, 0, 1 };
		toReadBars.push_back(toRead);

		readyIndices.push_back(idx);
	}

	if (readyIndices.empty()) {
		vkEndCommandBuffer(slot->cmdBuf);
		return;
	}

	vkCmdPipelineBarrier(slot->cmdBuf, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
		0, 0, nullptr, 0, nullptr, (uint32_t)toDstBars.size(), toDstBars.data());

	std::vector<VkBufferImageCopy> copies;
	for (size_t idx : readyIndices) {
		const BatchItem& bi = items[idx];
		copies.resize(bi.dds.mipLevels);
		for (uint32_t m = 0; m < bi.dds.mipLevels; m++) {
			copies[m] = {};
			copies[m].bufferOffset     = bi.stagedOff + bi.dds.mips[m].dstOffset;
			copies[m].imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, m, 0, 1 };
			copies[m].imageExtent      = { bi.dds.mips[m].width, bi.dds.mips[m].height, 1 };
		}
		vkCmdCopyBufferToImage(slot->cmdBuf, slot->staging.buffer, bi.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			(uint32_t)copies.size(), copies.data());
	}

	vkCmdPipelineBarrier(slot->cmdBuf, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
		0, 0, nullptr, 0, nullptr, (uint32_t)toReadBars.size(), toReadBars.data());

	const uint64_t signalVal = ++ctx.nextTimeline;
	const VkResult vr = SubmitUploadSlot(ctx, *slot, signalVal);
	if (vr != VK_SUCCESS) {
		for (size_t idx : readyIndices) {
			BatchItem& bi = items[idx];
			CloseParentHandle(ctx, bi.parentHandle);
			if (bi.slabId != 0u) FreeToTextureSlab(ctx, bi.slabId, bi.slabOffset, bi.allocSize);
			else if (bi.memory)  vkFreeMemory(ctx.vk.device, bi.memory, nullptr);
			vkDestroyImage(ctx.vk.device, bi.image, nullptr);
			NvrAssetCompletion c = {};
			c.reqId = bi.req.reqId; c.op = bi.req.op; c.status = -11;
			snprintf(c.detail, sizeof(c.detail), "vkQueueSubmit %d", (int)vr);
			PushCompletion(ctx, c);
		}
		return;
	}

	for (size_t idx : readyIndices) {
		const BatchItem& bi = items[idx];
		const uint64_t resId = ctx.nextResourceId++;
		ServerResource res = {};
		res.image       = bi.image;
		res.memory      = bi.slabId ? VK_NULL_HANDLE : bi.memory;
		res.timelineVal = signalVal;
		res.slabId      = bi.slabId;
		res.slabOffset  = bi.slabOffset;
		res.slabSize    = bi.allocSize;
		res.allocSize   = bi.allocSize;
		ctx.resources.emplace(resId, res);

		NvrAssetCompletion c = {};
		c.reqId           = bi.req.reqId;
		c.op              = bi.req.op;
		c.status          = 0;
		c.resourceId      = resId;
		c.timelineVal     = signalVal;
		c.handleToParent  = (uint64_t)(uintptr_t)bi.parentHandle;
		c.vkFormat        = bi.dds.vkFormat;
		c.width           = bi.dds.width;
		c.height          = bi.dds.height;
		c.mipLevels       = bi.dds.mipLevels;
		c.usage           = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
		c.flags           = bi.imgFlags;
		c.layout          = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		c.memoryTypeIndex = bi.memType;
		c.allocationSize  = bi.allocSize;
		c.dedicated       = bi.slabId ? 0u : 1u;
		c.allowSrgbView   = bi.dds.allowSrgbView ? 1u : 0u;
		c.slabId          = bi.slabId;
		c.slabOffset      = bi.slabOffset;
		strncpy_s(c.detail, sizeof(c.detail), bi.srcTag ? bi.srcTag : "", _TRUNCATE);
		PushCompletion(ctx, c);
	}
}

inline bool CreateExportableBuffer(
	AssetServerCtx& ctx, VkDeviceSize bytes, VkBufferUsageFlags usage, bool useBda,
	VkBuffer& outBuf, VkDeviceMemory& outMem, uint32_t& outMemType, VkDeviceSize& outAllocSize, HANDLE& outParentHandle, char* errBuf, size_t errCap)
{
	outBuf = VK_NULL_HANDLE; outMem = VK_NULL_HANDLE; outParentHandle = nullptr;
	VkBufferUsageFlags finalUsage = usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	if (useBda && ctx.vk.hasBda) finalUsage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;

	VkExternalMemoryBufferCreateInfo extBufInfo = { VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO };
	extBufInfo.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;

	VkBufferCreateInfo bufInfo = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &extBufInfo };
	bufInfo.size        = bytes;
	bufInfo.usage       = finalUsage;
	bufInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

	VkResult vr = vkCreateBuffer(ctx.vk.device, &bufInfo, nullptr, &outBuf);
	if (vr != VK_SUCCESS) { snprintf(errBuf, errCap, "vkCreateBuffer %d", (int)vr); return false; }

	VkMemoryRequirements memReq = {};
	vkGetBufferMemoryRequirements(ctx.vk.device, outBuf, &memReq);
	int32_t memType = FindMemoryType(ctx.vk, memReq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	if (memType < 0) memType = FindMemoryType(ctx.vk, memReq.memoryTypeBits, 0);
	if (memType < 0) {
		vkDestroyBuffer(ctx.vk.device, outBuf, nullptr); outBuf = VK_NULL_HANDLE;
		snprintf(errBuf, errCap, "no memory type");
		return false;
	}

	VkExportMemoryAllocateInfo exportInfo = { VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO };
	exportInfo.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
#ifdef VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME
	VkMemoryPriorityAllocateInfoEXT prioInfo = { VK_STRUCTURE_TYPE_MEMORY_PRIORITY_ALLOCATE_INFO_EXT };
	prioInfo.priority = 0.60f; // Persistent geometry mega-buffers
	if (ctx.vk.hasMemoryPriority) exportInfo.pNext = &prioInfo;
#endif

	VkMemoryDedicatedAllocateInfo dedicatedInfo = { VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, &exportInfo };
	dedicatedInfo.buffer = outBuf;

	VkMemoryAllocateFlagsInfo bdaFlags = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, &dedicatedInfo };
	bdaFlags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;

	VkMemoryAllocateInfo allocInfo = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
	allocInfo.pNext           = (useBda && ctx.vk.hasBda) ? (const void*)&bdaFlags : (const void*)&dedicatedInfo;
	allocInfo.allocationSize  = memReq.size;
	allocInfo.memoryTypeIndex = (uint32_t)memType;

	vr = vkAllocateMemory(ctx.vk.device, &allocInfo, nullptr, &outMem);
	if (vr != VK_SUCCESS) {
		vkDestroyBuffer(ctx.vk.device, outBuf, nullptr); outBuf = VK_NULL_HANDLE;
		snprintf(errBuf, errCap, "vkAllocateMemory %d", (int)vr);
		return false;
	}
	vr = vkBindBufferMemory(ctx.vk.device, outBuf, outMem, 0);
	if (vr != VK_SUCCESS) {
		vkFreeMemory(ctx.vk.device, outMem, nullptr); outMem = VK_NULL_HANDLE;
		vkDestroyBuffer(ctx.vk.device, outBuf, nullptr); outBuf = VK_NULL_HANDLE;
		snprintf(errBuf, errCap, "vkBindBufferMemory %d", (int)vr);
		return false;
	}

	HANDLE localHandle = nullptr;
	VkMemoryGetWin32HandleInfoKHR getHandle = { VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR };
	getHandle.memory     = outMem;
	getHandle.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
	vr = ctx.getMemoryWin32Handle(ctx.vk.device, &getHandle, &localHandle);
	if (vr != VK_SUCCESS || !localHandle) {
		vkFreeMemory(ctx.vk.device, outMem, nullptr); outMem = VK_NULL_HANDLE;
		vkDestroyBuffer(ctx.vk.device, outBuf, nullptr); outBuf = VK_NULL_HANDLE;
		snprintf(errBuf, errCap, "GetWin32Handle %d", (int)vr);
		return false;
	}
	if (!DuplicateHandle(GetCurrentProcess(), localHandle, ctx.parentProc, &outParentHandle, 0, FALSE,
	                     DUPLICATE_SAME_ACCESS | DUPLICATE_CLOSE_SOURCE)) {
		vkFreeMemory(ctx.vk.device, outMem, nullptr); outMem = VK_NULL_HANDLE;
		vkDestroyBuffer(ctx.vk.device, outBuf, nullptr); outBuf = VK_NULL_HANDLE;
		snprintf(errBuf, errCap, "DuplicateHandle err %lu", GetLastError());
		return false;
	}

	outMemType   = (uint32_t)memType;
	outAllocSize = memReq.size;
	return true;
}

inline bool DuplicateExportedMemoryHandle(AssetServerCtx& ctx, VkDeviceMemory mem, HANDLE& outParentHandle, char* errBuf, size_t errCap) {
	outParentHandle = nullptr;
	HANDLE localHandle = nullptr;
	VkMemoryGetWin32HandleInfoKHR getHandle = { VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR };
	getHandle.memory     = mem;
	getHandle.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
	VkResult vr = ctx.getMemoryWin32Handle(ctx.vk.device, &getHandle, &localHandle);
	if (vr != VK_SUCCESS || !localHandle) { snprintf(errBuf, errCap, "GetWin32Handle %d", (int)vr); return false; }
	if (!DuplicateHandle(GetCurrentProcess(), localHandle, ctx.parentProc, &outParentHandle, 0, FALSE,
	                     DUPLICATE_SAME_ACCESS | DUPLICATE_CLOSE_SOURCE)) {
		snprintf(errBuf, errCap, "DuplicateHandle err %lu", GetLastError());
		return false;
	}
	return true;
}

inline void DestroyOuterBuffers(AssetServerCtx& ctx) {
	WaitAllUploadSlots(ctx);
	if (ctx.outerVertBuf.buffer) vkDestroyBuffer(ctx.vk.device, ctx.outerVertBuf.buffer, nullptr);
	if (ctx.outerVertBuf.memory) vkFreeMemory(ctx.vk.device, ctx.outerVertBuf.memory, nullptr);
	if (ctx.outerIdxBuf.buffer)  vkDestroyBuffer(ctx.vk.device, ctx.outerIdxBuf.buffer, nullptr);
	if (ctx.outerIdxBuf.memory)  vkFreeMemory(ctx.vk.device, ctx.outerIdxBuf.memory, nullptr);
	ctx.outerVertBuf = {};
	ctx.outerIdxBuf  = {};
	ResetOuterPartitions(ctx);
	ctx.outerMeshCache.clear();
	ctx.outerGrassCache.clear();
}

inline void HandleUploadBuffer(AssetServerCtx& ctx, const NvrAssetRequest& req) {
	NvrAssetCompletion c = {};
	c.reqId = req.reqId;
	c.op    = req.op;

	const uint64_t bulkOffset = req.resourceId;
	const uint64_t bytes = req.size;
	if (!bytes || !ctx.bulkPtr || bulkOffset > ctx.shared->bulkBytes || bytes > ctx.shared->bulkBytes - bulkOffset) {
		c.status = -2;
		strncpy_s(c.detail, sizeof(c.detail), "bad bulk buffer range", _TRUNCATE);
		PushCompletion(ctx, c);
		return;
	}
	UploadSlot* slot = AcquireUploadSlot(ctx, bytes);
	if (!slot) {
		c.status = -2;
		strncpy_s(c.detail, sizeof(c.detail), "staging alloc failed", _TRUNCATE);
		PushCompletion(ctx, c);
		return;
	}
	memcpy(slot->staging.mapped, ctx.bulkPtr + bulkOffset, (size_t)bytes);

	const bool useBda = (req.extra & 1u) != 0;
	VkBufferUsageFlags usage = (VkBufferUsageFlags)req.flags | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	VkBuffer buffer = VK_NULL_HANDLE;
	VkDeviceMemory memory = VK_NULL_HANDLE;
	uint32_t memType = 0;
	VkDeviceSize allocSize = 0;
	HANDLE parentHandle = nullptr;
	if (!CreateExportableBuffer(ctx, bytes, usage, useBda, buffer, memory, memType, allocSize, parentHandle, c.detail, sizeof(c.detail))) {
		vkEndCommandBuffer(slot->cmdBuf);
		c.status = -3;
		PushCompletion(ctx, c);
		return;
	}

	VkBufferCopy region = { 0, 0, bytes };
	vkCmdCopyBuffer(slot->cmdBuf, slot->staging.buffer, buffer, 1, &region);

	VkBufferMemoryBarrier bar = { VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
	bar.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	bar.dstAccessMask = 0;
	bar.buffer        = buffer;
	bar.offset        = 0;
	bar.size          = VK_WHOLE_SIZE;
	vkCmdPipelineBarrier(slot->cmdBuf, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
		0, 0, nullptr, 1, &bar, 0, nullptr);

	const uint64_t signalVal = ++ctx.nextTimeline;
	const VkResult vr = SubmitUploadSlot(ctx, *slot, signalVal);
	if (vr != VK_SUCCESS) {
		CloseParentHandle(ctx, parentHandle);
		vkFreeMemory(ctx.vk.device, memory, nullptr);
		vkDestroyBuffer(ctx.vk.device, buffer, nullptr);
		c.status = -9;
		snprintf(c.detail, sizeof(c.detail), "vkQueueSubmit %d", (int)vr);
		PushCompletion(ctx, c);
		return;
	}

	const uint64_t resId = ctx.nextResourceId++;
	ServerResource res = {};
	res.buffer      = buffer;
	res.memory      = memory;
	res.timelineVal = signalVal;
	ctx.resources.emplace(resId, res);

	c.status          = 0;
	c.resourceId      = resId;
	c.timelineVal     = signalVal;
	c.handleToParent  = (uint64_t)(uintptr_t)parentHandle;
	c.usage           = usage | (useBda && ctx.vk.hasBda ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT : 0u);
	c.memoryTypeIndex = memType;
	c.allocationSize  = allocSize;
	c.bufferSize      = bytes;
	c.dedicated       = 1u;
	c.deviceAddress   = (useBda && ctx.vk.hasBda) ? 1u : 0u;
	PushCompletion(ctx, c);
}

inline void HandleInitOuterBuffers(AssetServerCtx& ctx, const NvrAssetRequest& req) {
	NvrAssetCompletion c = {};
	c.reqId = req.reqId;
	c.op    = req.op;

	const bool is8GbGpu = (ctx.shared->deviceLocalVramMB > 0u && ctx.shared->deviceLocalVramMB <= 8704u);
	ctx.outerMaxAllVerts      = is8GbGpu ? 8388608u  : 16777216u; // 256 MiB or 512 MiB @ 32B NvrOuterVertex
	ctx.outerMaxAllIndices    = is8GbGpu ? 33554432u : 50331648u; // 128 MiB or 192 MiB @ 4B uint32 index
	ctx.outerGrassSlotVerts   = is8GbGpu ? AssetServerCtx::kGrassSlotVerts8G : AssetServerCtx::kGrassSlotVertsHi;
	ctx.outerGrassSlotIdx     = is8GbGpu ? AssetServerCtx::kGrassSlotIdx8G   : AssetServerCtx::kGrassSlotIdxHi;
	ctx.outerStaticMaxVerts   = ctx.outerMaxAllVerts   - AssetServerCtx::kTerrainSlots * AssetServerCtx::kTerrainSlotVerts - AssetServerCtx::kGrassSlots * ctx.outerGrassSlotVerts;
	ctx.outerStaticMaxIndices = ctx.outerMaxAllIndices - AssetServerCtx::kTerrainSlots * AssetServerCtx::kTerrainSlotIdx   - AssetServerCtx::kGrassSlots * ctx.outerGrassSlotIdx;
	ctx.outerTerrainVertBase  = ctx.outerStaticMaxVerts;
	ctx.outerTerrainIdxBase   = ctx.outerStaticMaxIndices;
	ctx.outerGrassVertBase    = ctx.outerTerrainVertBase + AssetServerCtx::kTerrainSlots * AssetServerCtx::kTerrainSlotVerts;
	ctx.outerGrassIdxBase     = ctx.outerTerrainIdxBase  + AssetServerCtx::kTerrainSlots * AssetServerCtx::kTerrainSlotIdx;

	const uint64_t kVertBytes = (uint64_t)ctx.outerMaxAllVerts * sizeof(NvrOuterVertex);
	const uint64_t kIdxBytes  = (uint64_t)ctx.outerMaxAllIndices * sizeof(uint32_t);

	if (req.extra == 0u) {
		vkDeviceWaitIdle(ctx.vk.device);
		DestroyOuterBuffers(ctx);

		HANDLE vh = nullptr;
		const VkBufferUsageFlags vUsage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
		if (!CreateExportableBuffer(ctx, kVertBytes, vUsage, false, ctx.outerVertBuf.buffer, ctx.outerVertBuf.memory,
		                            ctx.outerVertBuf.memTypeIndex, ctx.outerVertBuf.allocSize, vh, c.detail, sizeof(c.detail))) {
			c.status = -2;
			PushCompletion(ctx, c);
			return;
		}
		ctx.outerVertBuf.usage = vUsage;
		ctx.outerVertBuf.size  = kVertBytes;

		c.status          = 0;
		c.handleToParent  = (uint64_t)(uintptr_t)vh;
		c.usage           = ctx.outerVertBuf.usage;
		c.memoryTypeIndex = ctx.outerVertBuf.memTypeIndex;
		c.allocationSize  = ctx.outerVertBuf.allocSize;
		c.bufferSize      = ctx.outerVertBuf.size;
		c.dedicated       = 1u;
		PushCompletion(ctx, c);
		return;
	}

	if (ctx.outerIdxBuf.buffer || ctx.outerIdxBuf.memory) {
		WaitAllUploadSlots(ctx);
		vkDeviceWaitIdle(ctx.vk.device);
		if (ctx.outerIdxBuf.buffer) vkDestroyBuffer(ctx.vk.device, ctx.outerIdxBuf.buffer, nullptr);
		if (ctx.outerIdxBuf.memory) vkFreeMemory(ctx.vk.device, ctx.outerIdxBuf.memory, nullptr);
		ctx.outerIdxBuf = {};
	}

	HANDLE ih = nullptr;
	const VkBufferUsageFlags iUsage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	if (!CreateExportableBuffer(ctx, kIdxBytes, iUsage, false, ctx.outerIdxBuf.buffer, ctx.outerIdxBuf.memory,
	                            ctx.outerIdxBuf.memTypeIndex, ctx.outerIdxBuf.allocSize, ih, c.detail, sizeof(c.detail))) {
		c.status = -3;
		PushCompletion(ctx, c);
		return;
	}
	ctx.outerIdxBuf.usage = iUsage;
	ctx.outerIdxBuf.size  = kIdxBytes;

	c.status          = 0;
	c.handleToParent  = (uint64_t)(uintptr_t)ih;
	c.usage           = ctx.outerIdxBuf.usage;
	c.memoryTypeIndex = ctx.outerIdxBuf.memTypeIndex;
	c.allocationSize  = ctx.outerIdxBuf.allocSize;
	c.bufferSize      = ctx.outerIdxBuf.size;
	c.dedicated       = 1u;
	PushCompletion(ctx, c);
}

inline void HandleScanWorld(AssetServerCtx& ctx, const NvrAssetRequest& req) {
	NvrAssetCompletion c = {};
	c.reqId = req.reqId;
	c.op    = req.op;

	std::vector<std::string> plugins;
	const size_t totalCap = (ctx.bulkPtr && ctx.shared) ? (size_t)ctx.shared->bulkBytes : 0u;
	const size_t bulkOff  = (req.resourceId < totalCap) ? (size_t)req.resourceId : 0u;
	if (ctx.bulkPtr && req.size > 0 && bulkOff + (size_t)req.size <= totalCap) {
		const char* p = reinterpret_cast<const char*>(ctx.bulkPtr + bulkOff);
		const size_t n = (size_t)req.size;
		size_t start = 0;
		for (size_t i = 0; i <= n; i++) {
			if (i == n || p[i] == '\n' || p[i] == '\0') {
				if (i > start) plugins.emplace_back(p + start, i - start);
				start = i + 1;
			}
		}
	}
	if (plugins.empty() || !req.relPath[0]) {
		c.status = -2;
		strncpy_s(c.detail, sizeof(c.detail), "missing plugin list or worldFile", _TRUNCATE);
		PushCompletion(ctx, c);
		return;
	}

	WaitAllUploadSlots(ctx);
	ctx.outerMeshCache.clear();
	ctx.outerGrassCache.clear();
	ResetOuterPartitions(ctx);

	if (!ctx.outerCatalog.Scan(ctx.shared->dataDir, plugins, req.relPath, req.extra)) {
		c.status = -3;
		strncpy_s(c.detail, sizeof(c.detail), "world scan failed", _TRUNCATE);
		PushCompletion(ctx, c);
		return;
	}
	c.status = 0;
	snprintf(c.detail, sizeof(c.detail), "cells=%u refs=%u stat=%u scol=%u land=%u ltex=%u water=%u",
		(unsigned)ctx.outerCatalog.cells.size(), ctx.outerCatalog.refCount,
		ctx.outerCatalog.statCount, ctx.outerCatalog.scolCount,
		ctx.outerCatalog.landCount, (unsigned)ctx.outerCatalog.ltexTextures.size(),
		(unsigned)ctx.outerCatalog.cellWater.size());
	Log("OuterRing world scan (%s %06X): %s", req.relPath, req.extra, c.detail);
	PushCompletion(ctx, c);
}

inline std::string FindRmaosTex(const NvrBsa::AssetFilesystem& fs, const std::string& diffTex) {
	if (diffTex.size() <= 13 || diffTex.compare(0, 9, "textures\\") != 0 ||
		diffTex.compare(diffTex.size() - 4, 4, ".dds") != 0)
		return {};
	const std::string stem = diffTex.substr(9, diffTex.size() - 13);
	auto tryStem = [&](const std::string& s) -> std::string {
		const std::string pbrCand = "textures\\pbr\\" + s + "_rmaos.dds";
		if (fs.AssetExists(pbrCand)) return pbrCand;
		const std::string flatCand = "textures\\" + s + "_rmaos.dds";
		if (fs.AssetExists(flatCand)) return flatCand;
		return {};
	};
	std::string found = tryStem(stem);
	if (!found.empty()) return found;
	if (stem.size() > 2 && stem.compare(stem.size() - 2, 2, "_d") == 0)
		return tryStem(stem.substr(0, stem.size() - 2));
	return {};
}

inline void ReleaseCellNifs(AssetServerCtx& ctx, const std::vector<std::string>& oldPaths, const std::unordered_set<std::string>* keepSet, uint64_t readyMs) {
	(void)readyMs;
	const uint64_t nowMs = GetTickCount64();
	for (const std::string& p : oldPaths) {
		if (keepSet && keepSet->count(p)) continue;
		auto mit = ctx.outerMeshCache.find(p);
		if (mit == ctx.outerMeshCache.end()) continue;
		if (mit->second.refCount > 0u) mit->second.refCount--;
		if (mit->second.refCount == 0u) {
			mit->second.zeroRefSinceMs = nowMs;
		}
	}
}

inline void HandleEvictOuterCell(AssetServerCtx& ctx, const NvrAssetRequest& req, std::deque<NvrAssetRequest>& qCell) {
	if (req.flags == 1u) {
		WaitAllUploadSlots(ctx);
		ctx.outerMeshCache.clear();
		ResetOuterPartitions(ctx);
		return;
	}
	const int32_t cx = (int32_t)req.minMip;
	const int32_t cy = (int32_t)req.maxDim;
	const int64_t key = NvrEsm::WorldCatalog::CellKey(cx, cy);
	if (req.resourceId != 0ull) {
		for (auto it = qCell.begin(); it != qCell.end(); ) {
			if (it->reqId == req.resourceId) {
				NvrAssetCompletion staleC = {};
				staleC.reqId = it->reqId;
				staleC.op = it->op;
				staleC.status = -1;
				strncpy_s(staleC.detail, sizeof(staleC.detail), "cancelled by client evict", _TRUNCATE);
				PushCompletion(ctx, staleC);
				it = qCell.erase(it);
			} else {
				++it;
			}
		}
		auto ridIt = ctx.outerCellLastReqId.find(key);
		if (ridIt == ctx.outerCellLastReqId.end() || ridIt->second != req.resourceId) return;
	}
	auto cit = ctx.outerCellNifs.find(key);
	if (cit == ctx.outerCellNifs.end()) return;
	const uint64_t readyMs = GetTickCount64() + 500ull;
	ReleaseCellNifs(ctx, cit->second, nullptr, readyMs);
	ctx.outerCellNifs.erase(cit);
	ctx.outerCellLastReqId.erase(key);
}

inline void HandleLoadOuterCell(AssetServerCtx& ctx, const NvrAssetRequest& req, int mode) {
	// mode: 0 = static/tree objects, 1 = splat terrain quads, 2 = batched distant grass chunks
	NvrAssetCompletion c = {};
	c.reqId = req.reqId;
	c.op    = req.op;

	const int32_t cx = (int32_t)req.minMip;
	const int32_t cy = (int32_t)req.maxDim;
	if (!ctx.outerCatalog.ready || !ctx.outerVertBuf.buffer || !ctx.outerIdxBuf.buffer) {
		c.status = -2;
		strncpy_s(c.detail, sizeof(c.detail), "outer catalog/buffers not ready", _TRUNCATE);
		PushCompletion(ctx, c);
		return;
	}
	if (mode == 1 && req.flags >= AssetServerCtx::kTerrainSlots) {
		c.status = -5;
		strncpy_s(c.detail, sizeof(c.detail), "invalid terrain slot", _TRUNCATE);
		PushCompletion(ctx, c);
		return;
	}
	if (mode == 2 && req.flags >= AssetServerCtx::kGrassSlots) {
		c.status = -5;
		strncpy_s(c.detail, sizeof(c.detail), "invalid grass slot", _TRUNCATE);
		PushCompletion(ctx, c);
		return;
	}

	struct PendingSpanUpload {
		uint64_t                    vertDstOff = 0; // element index
		uint64_t                    idxDstOff = 0;  // element index
		std::vector<NvrOuterVertex> verts;
		std::vector<uint32_t>       indices;
	};
	std::vector<PendingSpanUpload> spanUploads;

	uint32_t batchVertStart = 0;
	uint32_t batchIdxStart  = 0;
	std::vector<NvrOuterVertex> newVerts;
	std::vector<uint32_t>       newIndices;

	std::vector<NvrOuterSubmeshInst> insts;
	std::vector<std::string> texPaths;
	std::unordered_map<std::string, uint32_t> texIndexMap;
	auto internTex = [&](const std::string& p) -> uint32_t {
		if (p.empty()) return 0xFFFFFFFFu;
		auto it = texIndexMap.find(p);
		if (it != texIndexMap.end()) return it->second;
		const uint32_t idx = (uint32_t)texPaths.size();
		texPaths.push_back(p);
		texIndexMap.emplace(p, idx);
		return idx;
	};

	bool anySpanSkipped = false;
	const int64_t cellKey = NvrEsm::WorldCatalog::CellKey(cx, cy);
	std::unordered_set<std::string> usedNifs;
	std::vector<std::string> newlyUploadedNifs;
	auto rollbackNewNifs = [&]() {
		for (const std::string& np : newlyUploadedNifs) {
			auto mit = ctx.outerMeshCache.find(np);
			if (mit == ctx.outerMeshCache.end()) continue;
			AssetServerCtx::OuterMeshEntry& me = mit->second;
			if (me.vertCount > 0u) ctx.outerStaticVertAlloc.Free(me.vertStart, me.vertCount);
			if (me.idxCount > 0u) ctx.outerStaticIdxAlloc.Free(me.idxStart, me.idxCount);
			me.tried = false;
			me.vertStart = me.vertCount = me.idxStart = me.idxCount = 0u;
			me.subs.clear();
		}
		newlyUploadedNifs.clear();
	};
	if (mode == 0) {
	const float minBoundRad = (float)req.extra;
	auto allocOuterSpan = [&](uint32_t needV, uint32_t needI, uint32_t& outV, uint32_t& outI, const char* nifPath) -> bool {
		auto tryAlloc = [&]() -> bool {
			if (!ctx.outerStaticVertAlloc.Alloc(needV, outV)) return false;
			if (!ctx.outerStaticIdxAlloc.Alloc(needI, outI)) {
				ctx.outerStaticVertAlloc.Free(outV, needV);
				outV = 0u;
				return false;
			}
			return true;
		};
		if (tryAlloc()) return true;
		const uint64_t sweepNow = GetTickCount64();
		const std::string protectedPath(nifPath);
		SweepZeroRefOuterMeshes(ctx, sweepNow, true, &protectedPath, &usedNifs);
		DrainRetiredOuterSpans(ctx, sweepNow, false);
		if (tryAlloc()) return true;
		static uint32_t sWarnCount = 0u;
		if (sWarnCount < 16u) {
			sWarnCount++;
			Log("OuterRing static pool full (v=%u/%u i=%u/%u), skipping %s (need +%uv +%ui)",
				ctx.outerStaticVertAlloc.used, ctx.outerStaticMaxVerts,
				ctx.outerStaticIdxAlloc.used, ctx.outerStaticMaxIndices,
				nifPath, needV, needI);
		}
		return false;
	};
	auto cit = ctx.outerCatalog.cells.find(cellKey);
	if (cit != ctx.outerCatalog.cells.end()) {
		std::vector<uint8_t> nifBytes;
		std::vector<NvrNif::ParsedSubmesh> parsed;
		for (const NvrEsm::OuterPlacement& pl : cit->second) {
			AssetServerCtx::OuterMeshEntry& entry = ctx.outerMeshCache[pl.nifPath];
			if (!entry.tried && minBoundRad > 0.0f && !pl.isWater && entry.cachedUnitMaxRad >= 0.0f &&
				entry.cachedUnitMaxRad * pl.scale < minBoundRad) {
				continue;
			}
			if (!entry.tried) {
				if (pl.nifPath.compare(0, 4, "spt:") == 0) {
					auto sit = ctx.outerCatalog.sptDefs.find(pl.nifPath);
					if (sit == ctx.outerCatalog.sptDefs.end()) {
						entry.tried = true;
					} else {
						const NvrEsm::SptDef& sd = sit->second;
						if (minBoundRad > 0.0f && !pl.isWater) {
							const float dx = sd.width * 1.15f;
							const float dy = sd.width * 1.15f;
							const float dz = sd.height + 4.0f;
							const float rad = 0.5f * pl.scale * sqrtf(dx * dx + dy * dy + dz * dz);
							if (rad < minBoundRad) continue;
						}
						std::string texPath;
						if (!sd.billboardTex.empty() && ctx.fs.AssetExists(sd.billboardTex))
							texPath = sd.billboardTex;
						else if (!sd.fallbackTex.empty() && ctx.fs.AssetExists(sd.fallbackTex))
							texPath = sd.fallbackTex;
						if (texPath.empty()) {
							entry.tried = true;
						} else {
							const float halfW = sd.width * 0.5f;
							const float H = sd.height;
							const uint32_t needV = sd.isBush ? 16u : 12u;
							const uint32_t needI = sd.isBush ? 24u : 18u;
							uint32_t vStart = 0, iStart = 0;
							if (!allocOuterSpan(needV, needI, vStart, iStart, pl.nifPath.c_str())) {
								anySpanSkipped = true;
								continue;
							}
							entry.tried     = true;
							entry.vertStart = vStart;
							entry.vertCount = needV;
							entry.idxStart  = iStart;
							entry.idxCount  = needI;
							static uint32_t sSptLogs = 0;
							if (sSptLogs < 8u) {
								sSptLogs++;
								Log("OuterRing SPT mesh '%s' -> '%s' (w=%.0f h=%.0f bush=%d)",
									pl.nifPath.c_str(), texPath.c_str(), sd.width, sd.height, sd.isBush ? 1 : 0);
							}

							AssetServerCtx::CachedSubmesh cs = {};
							cs.vertexOffset = (int32_t)vStart;
							cs.firstIndex   = iStart;
							cs.indexCount   = needI;
							cs.nifShapeIdx  = -1;
							// matClass=2 | TWO_SIDED | ALPHA_TEST | HAS_SUN | NO_HIGHLIGHT | IS_EXTERIOR
							cs.flags        = (2u << 8u) | 0x0001u | 0x0002u | 0x0008u | 0x0080u | 0x2000u;
							cs.bmin[0]      = -halfW * 1.15f; cs.bmin[1] = -halfW * 1.15f; cs.bmin[2] = -2.0f;
							cs.bmax[0]      =  halfW * 1.15f; cs.bmax[1] =  halfW * 1.15f; cs.bmax[2] = H + 2.0f;
							cs.specPower    = 8.0f;
							cs.alphaRef     = 0.38f;
							cs.diffuseTex   = texPath;

							const float invHalfW = 1.0f / (std::max)(halfW, 1.0f);
							auto makeVert = [invHalfW](float px, float py, float pz, float u, float vCoord) {
								NvrGpuWorldVertex v = {};
								v.posU[0] = px; v.posU[1] = py; v.posU[2] = pz; v.posU[3] = u;
								float nx = (px * invHalfW) * 0.35f, ny = (py * invHalfW) * 0.35f, nz = 0.92f;
								const float len = sqrtf(nx * nx + ny * ny + nz * nz);
								if (len > 1.0e-5f) { nx /= len; ny /= len; nz /= len; }
								v.normV[0] = nx; v.normV[1] = ny; v.normV[2] = nz; v.normV[3] = vCoord;
								v.tanSign[0] = 1.0f; v.tanSign[1] = 0.0f; v.tanSign[2] = 0.0f; v.tanSign[3] = 0.0f;
								v.extra[0] = 0xFFFFFFFFu;
								return PackOuterVertex(v);
							};

							PendingSpanUpload spU = {};
							spU.vertDstOff = vStart;
							spU.idxDstOff  = iStart;
							spU.verts.reserve(needV);
							spU.indices.reserve(needI);

							static const float kAngs[3] = { 0.0f, 1.04719755f, 2.09439510f }; // 0, 60, 120 deg
							uint32_t vBase = 0;
							for (int p = 0; p < 3; p++) {
								const float ca = cosf(kAngs[p]), sa = sinf(kAngs[p]);
								const float x0 = -ca * halfW, y0 = -sa * halfW;
								const float x1 =  ca * halfW, y1 =  sa * halfW;
								const float tx0 = x0 * 1.14f, ty0 = y0 * 1.14f;
								const float tx1 = x1 * 1.14f, ty1 = y1 * 1.14f;
								spU.verts.push_back(makeVert(x0,  y0,  0.0f, 0.0f, 1.0f));
								spU.verts.push_back(makeVert(x1,  y1,  0.0f, 1.0f, 1.0f));
								spU.verts.push_back(makeVert(tx1, ty1, H,    1.0f, 0.0f));
								spU.verts.push_back(makeVert(tx0, ty0, H,    0.0f, 0.0f));
								spU.indices.push_back(vBase + 0u); spU.indices.push_back(vBase + 1u); spU.indices.push_back(vBase + 2u);
								spU.indices.push_back(vBase + 0u); spU.indices.push_back(vBase + 2u); spU.indices.push_back(vBase + 3u);
								vBase += 4u;
							}
							if (sd.isBush) {
								const float zc = H * 0.35f;
								const float dz = H * 0.28f;
								const float cw = halfW * 0.85f;
								spU.verts.push_back(makeVert(-cw, -cw, zc - dz, 0.0f, 1.0f));
								spU.verts.push_back(makeVert( cw, -cw, zc - dz, 1.0f, 1.0f));
								spU.verts.push_back(makeVert( cw,  cw, zc + dz, 1.0f, 0.0f));
								spU.verts.push_back(makeVert(-cw,  cw, zc + dz, 0.0f, 0.0f));
								spU.indices.push_back(vBase + 0u); spU.indices.push_back(vBase + 1u); spU.indices.push_back(vBase + 2u);
								spU.indices.push_back(vBase + 0u); spU.indices.push_back(vBase + 2u); spU.indices.push_back(vBase + 3u);
							}
							spanUploads.push_back(std::move(spU));
							entry.subs.push_back(std::move(cs));
							newlyUploadedNifs.push_back(pl.nifPath);
						}
					}
				} else if (ctx.fs.ReadAsset(pl.nifPath.c_str(), true, true, nifBytes) && NvrNif::ExtractStatic(nifBytes, parsed)) {
					float unitMaxRad = 0.0f;
					for (const NvrNif::ParsedSubmesh& ps : parsed) {
						const float dx = ps.bmax[0] - ps.bmin[0];
						const float dy = ps.bmax[1] - ps.bmin[1];
						const float dz = ps.bmax[2] - ps.bmin[2];
						const float urad = 0.5f * sqrtf(dx * dx + dy * dy + dz * dz);
						if (urad > unitMaxRad) unitMaxRad = urad;
					}
					entry.cachedUnitMaxRad = unitMaxRad;
					if (minBoundRad > 0.0f && !pl.isWater && unitMaxRad * pl.scale < minBoundRad) {
						continue; // skip clutter before allocating pool space; keep cachedUnitMaxRad for fast reject next time
					}
					uint32_t needV = 0, needI = 0;
					for (const NvrNif::ParsedSubmesh& ps : parsed) {
						if (ps.vertices.empty() || ps.indices.empty()) continue;
						needV += (uint32_t)ps.vertices.size();
						needI += (uint32_t)ps.indices.size();
					}
					uint32_t vStart = 0, iStart = 0;
					if (!allocOuterSpan(needV, needI, vStart, iStart, pl.nifPath.c_str())) {
						anySpanSkipped = true;
						continue;
					}
					entry.tried     = true;
					entry.vertStart = vStart;
					entry.vertCount = needV;
					entry.idxStart  = iStart;
					entry.idxCount  = needI;

					PendingSpanUpload spU = {};
					spU.vertDstOff = vStart;
					spU.idxDstOff  = iStart;
					spU.verts.reserve(needV);
					spU.indices.reserve(needI);
					uint32_t subVOff = 0u, subIOff = 0u;
					for (const NvrNif::ParsedSubmesh& ps : parsed) {
						const uint32_t nv = (uint32_t)ps.vertices.size();
						const uint32_t ni = (uint32_t)ps.indices.size();
						if (!nv || !ni) continue;

						AssetServerCtx::CachedSubmesh cs = {};
						cs.vertexOffset = (int32_t)(vStart + subVOff);
						cs.firstIndex   = iStart + subIOff;
						cs.indexCount   = ni;
						cs.flags        = ps.flags;
						memcpy(cs.bmin, ps.bmin, 12);
						memcpy(cs.bmax, ps.bmax, 12);
						memcpy(cs.emit, ps.emit, 12);
						cs.specPower    = ps.specPower;
						cs.alphaRef     = ps.alphaRef;
						cs.envMapScale  = ps.envMapScale;
						cs.nifShapeIdx  = ps.nifShapeIdx;
						cs.nodeName     = ps.nodeName;
						cs.diffuseTex   = ps.diffuseTex;
						cs.normalTex    = ps.normalTex;
						cs.glowTex      = ps.glowTex;
						cs.envMaskTex   = ps.envMaskTex;
						cs.rmaosTex     = FindRmaosTex(ctx.fs, cs.diffuseTex);
						if (!cs.rmaosTex.empty()) ctx.outerRmaosHits++;

						for (const NvrGpuWorldVertex& gv : ps.vertices)
							spU.verts.push_back(PackOuterVertex(gv));
						spU.indices.insert(spU.indices.end(), ps.indices.begin(), ps.indices.end());
						subVOff += nv;
						subIOff += ni;
						entry.subs.push_back(std::move(cs));
					}
					if (!spU.verts.empty() || !spU.indices.empty())
						spanUploads.push_back(std::move(spU));
					newlyUploadedNifs.push_back(pl.nifPath);
				} else {
					entry.tried = true; // missing/unparseable NIF
				}
			}

			if (entry.tried && !entry.subs.empty())
				usedNifs.insert(pl.nifPath);

			const std::vector<NvrEsm::AltTex>* altList = nullptr;
			if (pl.baseFid) {
				auto ait = ctx.outerCatalog.formAltTex.find(pl.baseFid);
				if (ait != ctx.outerCatalog.formAltTex.end() && !ait->second.empty())
					altList = &ait->second;
			}
			for (size_t subIdx = 0; subIdx < entry.subs.size(); subIdx++) {
				const AssetServerCtx::CachedSubmesh& cs = entry.subs[subIdx];
				if (minBoundRad > 0.0f && !pl.isWater) {
					const float dx = cs.bmax[0] - cs.bmin[0];
					const float dy = cs.bmax[1] - cs.bmin[1];
					const float dz = cs.bmax[2] - cs.bmin[2];
					const float rad = 0.5f * pl.scale * sqrtf(dx * dx + dy * dy + dz * dz);
					if (rad < minBoundRad) continue;
				}
				std::string useDiff    = cs.diffuseTex;
				std::string useNorm    = cs.normalTex;
				std::string useGlow    = cs.glowTex;
				std::string useEnvMask = cs.envMaskTex;
				std::string useRmaos   = cs.rmaosTex;
				uint32_t useFlags      = cs.flags;
				if (altList) {
					const NvrEsm::AltTex* matched = nullptr;
					for (const NvrEsm::AltTex& at : *altList) {
						if (at.index3D >= 0 && at.index3D == cs.nifShapeIdx && !at.nodeNameLow.empty() && at.nodeNameLow == cs.nodeName) {
							matched = &at;
							break;
						}
					}
					if (!matched) {
						for (const NvrEsm::AltTex& at : *altList) {
							if (!at.nodeNameLow.empty() && at.nodeNameLow == cs.nodeName) {
								matched = &at;
								break;
							}
						}
					}
					if (!matched && cs.nifShapeIdx >= 0) {
						for (const NvrEsm::AltTex& at : *altList) {
							if (at.index3D >= 0 && at.index3D == cs.nifShapeIdx) {
								matched = &at;
								break;
							}
						}
					}
					if (!matched) {
						for (const NvrEsm::AltTex& at : *altList) {
							if (at.index3D == (int32_t)subIdx) {
								matched = &at;
								break;
							}
						}
					}
					if (!matched && entry.subs.size() == 1u && altList->size() == 1u)
						matched = &(*altList)[0];
					if (matched) {
						auto tit = ctx.outerCatalog.txstMap.find(matched->txstFid);
						if (tit != ctx.outerCatalog.txstMap.end() && !tit->second.diff.empty()) {
							useDiff = tit->second.diff;
							if (!tit->second.norm.empty()) useNorm = tit->second.norm;
							if (!tit->second.glow.empty()) {
								useGlow = tit->second.glow;
								useFlags |= NvrNif::kGwFlagHasGlow;
							}
							if (!tit->second.envMask.empty()) useEnvMask = tit->second.envMask;
							useRmaos = FindRmaosTex(ctx.fs, useDiff);
						}
					}
				}
				NvrOuterSubmeshInst oi = {};
				oi.firstIndex    = cs.firstIndex;
				oi.indexCount    = cs.indexCount;
				oi.vertexOffset  = cs.vertexOffset;
				oi.flags         = useFlags;
				oi.pos[0]        = pl.pos[0]; oi.pos[1] = pl.pos[1]; oi.pos[2] = pl.pos[2];
				oi.rot[0]        = pl.rot[0]; oi.rot[1] = pl.rot[1]; oi.rot[2] = pl.rot[2];
				oi.scale         = pl.scale;
				oi.alphaRef      = cs.alphaRef;
				memcpy(oi.bmin, cs.bmin, 12);
				memcpy(oi.bmax, cs.bmax, 12);
				memcpy(oi.emit, cs.emit, 12);
				oi.specPower     = cs.specPower;
				oi.diffTexIdx    = internTex(useDiff);
				oi.normTexIdx    = internTex(useNorm);
				oi.glowTexIdx    = internTex(useGlow);
				oi.refFid         = pl.refFid;
				oi.xespParentFid  = pl.xespParentFid;
				oi.xespFlags      = (pl.xespFlags & 0x1Fu)
				                  | (pl.isTree ? 0x80u : 0u)
				                  | (pl.isBush ? 0x40u : 0u)
				                  | (pl.isSpt  ? 0x20u : 0u);
				oi.extraTexIdx[0] = internTex(useRmaos);
				oi.extraTexIdx[1] = internTex(useEnvMask);
				for (int e = 2; e < 5; e++) oi.extraTexIdx[e] = 0xFFFFFFFFu;
				oi.envMapScale    = cs.envMapScale;
				if (pl.isWater) {
					float shallowRgb[3] = {}, deepRgb[3] = {};
					ctx.outerCatalog.ResolveWaterColors(pl.waterFid, shallowRgb, deepRgb);
					oi.flags       = (1u << 8u) | 0x00080000u | 0x0008u | 0x0004u | 0x2000u | 0x1000u;
					oi.emit[0]     = deepRgb[0];
					oi.emit[1]     = deepRgb[1];
					oi.emit[2]     = deepRgb[2];
					oi.diffTexIdx  = internTex("textures\\water\\water_nrm.dds");
					oi.normTexIdx  = oi.diffTexIdx;
					oi.glowTexIdx  = 0xFFFFFFFFu;
					for (int e = 0; e < 5; e++) oi.extraTexIdx[e] = 0xFFFFFFFFu;
					oi.xespFlags   = (pl.xespFlags & 0x1Fu);
				}
				insts.push_back(oi);
			}
		}
	}
	}

	// Emit real ESM splat-textured outer-ring terrain quadrants (4 x 17x17 quads = 33x33 cell grid)
	if (mode == 1) {
		NvrEsm::CellLandData land = {};
		if (ctx.outerCatalog.ReadCellLand(cx, cy, land)) {
			const uint32_t slot = req.flags;
			batchVertStart = ctx.outerTerrainVertBase + slot * AssetServerCtx::kTerrainSlotVerts;
			batchIdxStart  = ctx.outerTerrainIdxBase  + slot * AssetServerCtx::kTerrainSlotIdx;
			uint32_t localVertCursor = batchVertStart;
			uint32_t localIdxCursor  = batchIdxStart;

			const float cellOrgX = (float)cx * 4096.0f;
			const float cellOrgY = (float)cy * 4096.0f;
			for (int q = 0; q < 4; q++) {
				if ((localVertCursor - batchVertStart) + 289u > AssetServerCtx::kTerrainSlotVerts ||
				    (localIdxCursor  - batchIdxStart)  + 1536u > AssetServerCtx::kTerrainSlotIdx) break;
				const int r0 = (q & 2) ? 16 : 0;
				const int c0 = (q & 1) ? 16 : 0;
				const NvrEsm::LandQuadData& qd = land.quads[q];

				const int32_t vOff = (int32_t)localVertCursor;
				const uint32_t iFirst = localIdxCursor;
				float bmin[3] = { 1e30f, 1e30f, 1e30f };
				float bmax[3] = { -1e30f, -1e30f, -1e30f };

				for (int lr = 0; lr < 17; lr++) {
					const int r = r0 + lr;
					for (int lc = 0; lc < 17; lc++) {
						const int c = c0 + lc;
						const int pIdx = lr * 17 + lc;
						const float lx = (float)c * 128.0f;
						const float ly = (float)r * 128.0f;
						const float lz = land.heights[r][c];
						bmin[0] = (std::min)(bmin[0], lx); bmin[1] = (std::min)(bmin[1], ly); bmin[2] = (std::min)(bmin[2], lz);
						bmax[0] = (std::max)(bmax[0], lx); bmax[1] = (std::max)(bmax[1], ly); bmax[2] = (std::max)(bmax[2], lz);

						const float nx = land.normals[r][c][0];
						const float ny = land.normals[r][c][1];
						const float nz = land.normals[r][c][2];
						// Tangent along +X projected orthogonal to vertex normal
						float tx = 1.0f - nx * nx, ty = -nx * ny, tz = -nx * nz;
						const float tlen = sqrtf(tx * tx + ty * ty + tz * tz);
						if (tlen > 1.0e-5f) { tx /= tlen; ty /= tlen; tz /= tlen; }
						else { tx = 1.0f; ty = 0.0f; tz = 0.0f; }

						NvrGpuWorldVertex v = {};
						v.posU[0]    = lx;
						v.posU[1]    = ly;
						v.posU[2]    = lz;
						v.posU[3]    = (float)c * 0.5f;
						v.normV[0]   = nx;
						v.normV[1]   = ny;
						v.normV[2]   = nz;
						v.normV[3]   = (float)r * 0.5f;
						v.tanSign[0] = tx;
						v.tanSign[1] = ty;
						v.tanSign[2] = tz;
						v.tanSign[3] = 1.0f;
						const uint32_t vr = land.vclr[r][c][0];
						const uint32_t vg = land.vclr[r][c][1];
						const uint32_t vb = land.vclr[r][c][2];
						v.extra[0]   = (255u << 24) | (vr << 16) | (vg << 8) | vb;
						v.extra[1]   = (uint32_t)qd.weights[pIdx][0]
						             | ((uint32_t)qd.weights[pIdx][1] << 8)
						             | ((uint32_t)qd.weights[pIdx][2] << 16)
						             | ((uint32_t)qd.weights[pIdx][3] << 24);
						newVerts.push_back(PackOuterVertex(v));
					}
				}

				for (int lr = 0; lr < 16; lr++) {
					for (int lc = 0; lc < 16; lc++) {
						const uint32_t v00 = (uint32_t)(lr * 17 + lc);
						const uint32_t v10 = v00 + 1u;
						const uint32_t v01 = v00 + 17u;
						const uint32_t v11 = v01 + 1u;
						newIndices.push_back(v00); newIndices.push_back(v10); newIndices.push_back(v11);
						newIndices.push_back(v00); newIndices.push_back(v11); newIndices.push_back(v01);
					}
				}
				localVertCursor += 289u;
				localIdxCursor  += 1536u;

				NvrOuterSubmeshInst ti = {};
				ti.firstIndex    = iFirst;
				ti.indexCount    = 1536u;
				ti.vertexOffset  = vOff;
				ti.flags         = (4u << 8u) | 0x0008u | 0x2000u | 0x1000u | 0x0040u; // matClass=4 (LAND), HAS_SUN | IS_EXTERIOR | HAS_VCOLOR | HAS_TANGENT
				ti.pos[0]        = cellOrgX;
				ti.pos[1]        = cellOrgY;
				ti.pos[2]        = 0.0f;
				ti.scale         = 1.0f;
				memcpy(ti.bmin, bmin, 12);
				memcpy(ti.bmax, bmax, 12);
				ti.specPower     = 10.0f;
				ti.diffTexIdx    = internTex(qd.layers[0].diff);
				ti.normTexIdx    = internTex(qd.layers[0].norm);
				ti.glowTexIdx    = internTex(qd.layers[1].diff);
				ti.extraTexIdx[0]= internTex(qd.layers[2].diff);
				ti.extraTexIdx[1]= internTex(qd.layers[3].diff);
				ti.extraTexIdx[2]= internTex(qd.layers[1].norm);
				ti.extraTexIdx[3]= internTex(qd.layers[2].norm);
				ti.extraTexIdx[4]= internTex(qd.layers[3].norm);
				insts.push_back(ti);
			}

			// Emit cell water sheet (Lake Mead, Lake Las Vegas, Colorado River, basins) where terrain dips below waterZ
			float waterZ = 0.0f, shallowRgb[3] = {}, deepRgb[3] = {};
			bool isDefWater = false;
			if (ctx.outerCatalog.GetCellWater(cx, cy, waterZ, shallowRgb, deepRgb, isDefWater)) {
				bool anyWetVert = false;
				for (int r = 0; r < 33 && !anyWetVert; r++) {
					for (int c = 0; c < 33; c++) {
						if (land.heights[r][c] < waterZ + 4.0f) { anyWetVert = true; break; }
					}
				}
				if (anyWetVert &&
				    (localVertCursor - batchVertStart) + 81u <= AssetServerCtx::kTerrainSlotVerts &&
				    (localIdxCursor  - batchIdxStart)  + 384u <= AssetServerCtx::kTerrainSlotIdx) {
					const int32_t wVertOff = (int32_t)localVertCursor;
					const uint32_t wIdxFirst = localIdxCursor;
					const uint32_t sr = (uint32_t)std::clamp((int)(shallowRgb[0] * 255.0f + 0.5f), 0, 255);
					const uint32_t sg = (uint32_t)std::clamp((int)(shallowRgb[1] * 255.0f + 0.5f), 0, 255);
					const uint32_t sb = (uint32_t)std::clamp((int)(shallowRgb[2] * 255.0f + 0.5f), 0, 255);

					for (int lr = 0; lr < 9; lr++) {
						for (int lc = 0; lc < 9; lc++) {
							const float lx = (float)lc * 512.0f;
							const float ly = (float)lr * 512.0f;
							const float landH = land.heights[lr * 4][lc * 4];
							const float depthNorm = std::clamp((waterZ - landH) / 450.0f, 0.0f, 1.0f);
							const uint32_t da = (uint32_t)std::clamp((int)(depthNorm * 254.0f + 0.5f), 0, 254);

							NvrGpuWorldVertex v = {};
							v.posU[0]    = lx;
							v.posU[1]    = ly;
							v.posU[2]    = waterZ;
							v.posU[3]    = (float)lc * 0.125f;
							v.normV[0]   = 0.0f;
							v.normV[1]   = 0.0f;
							v.normV[2]   = 1.0f;
							v.normV[3]   = (float)lr * 0.125f;
							v.tanSign[0] = 1.0f;
							v.tanSign[1] = 0.0f;
							v.tanSign[2] = 0.0f;
							v.tanSign[3] = 1.0f;
							v.extra[0]   = (da << 24) | (sr << 16) | (sg << 8) | sb;
							newVerts.push_back(PackOuterVertex(v));
						}
					}

					uint32_t wIdxCount = 0;
					float wMinX = 4096.0f, wMinY = 4096.0f, wMaxX = 0.0f, wMaxY = 0.0f;
					for (int lr = 0; lr < 8; lr++) {
						for (int lc = 0; lc < 8; lc++) {
							bool wetQuad = false;
							for (int dr = 0; dr <= 4 && !wetQuad; dr++) {
								for (int dc = 0; dc <= 4; dc++) {
									if (land.heights[lr * 4 + dr][lc * 4 + dc] < waterZ + 8.0f) { wetQuad = true; break; }
								}
							}
							if (!wetQuad) continue;
							const uint32_t v00 = (uint32_t)(lr * 9 + lc);
							const uint32_t v10 = v00 + 1u;
							const uint32_t v01 = v00 + 9u;
							const uint32_t v11 = v01 + 1u;
							newIndices.push_back(v00); newIndices.push_back(v10); newIndices.push_back(v11);
							newIndices.push_back(v00); newIndices.push_back(v11); newIndices.push_back(v01);
							wIdxCount += 6u;
							wMinX = (std::min)(wMinX, (float)lc * 512.0f);
							wMinY = (std::min)(wMinY, (float)lr * 512.0f);
							wMaxX = (std::max)(wMaxX, (float)(lc + 1) * 512.0f);
							wMaxY = (std::max)(wMaxY, (float)(lr + 1) * 512.0f);
						}
					}
					if (wIdxCount > 0u) {
						localVertCursor += 81u;
						localIdxCursor  += wIdxCount;
						NvrOuterSubmeshInst wi = {};
						wi.firstIndex   = wIdxFirst;
						wi.indexCount   = wIdxCount;
						wi.vertexOffset = wVertOff;
						wi.flags        = (1u << 8u) | 0x00080000u | 0x0008u | 0x0004u | 0x2000u | 0x1000u; // matClass=1 | GW_FLAG_OUTER_WATER | HAS_SUN | SPECULAR | IS_EXTERIOR | HAS_VCOLOR
						wi.pos[0]       = cellOrgX;
						wi.pos[1]       = cellOrgY;
						wi.pos[2]       = 0.0f;
						wi.scale        = 1.0f;
						wi.bmin[0]      = wMinX; wi.bmin[1] = wMinY; wi.bmin[2] = waterZ - 4.0f;
						wi.bmax[0]      = wMaxX; wi.bmax[1] = wMaxY; wi.bmax[2] = waterZ + 4.0f;
						wi.emit[0]      = deepRgb[0];
						wi.emit[1]      = deepRgb[1];
						wi.emit[2]      = deepRgb[2];
						wi.specPower    = 10.0f;
						wi.diffTexIdx   = internTex("textures\\water\\water_nrm.dds");
						wi.normTexIdx   = wi.diffTexIdx;
						wi.glowTexIdx   = 0xFFFFFFFFu;
						for (int e = 0; e < 5; e++) wi.extraTexIdx[e] = 0xFFFFFFFFu;
						insts.push_back(wi);
					} else {
						newVerts.resize(newVerts.size() - 81u);
					}
				}
			}
		}
	}

	// Emit GPU-batched distant grass chunks scattered onto this cell's LAND heightfield (1 draw per grass texture)
	if (mode == 2) {
		NvrEsm::CellLandData land = {};
		if (ctx.outerCatalog.ReadCellLand(cx, cy, land)) {
			const float cellOrgX = (float)cx * 4096.0f;
			const float cellOrgY = (float)cy * 4096.0f;

			struct GrassBatch {
				std::string diffTex;
				std::string normTex;
				std::vector<NvrGpuWorldVertex> verts;
				std::vector<uint32_t> indices;
				float bmin[3] = { 1e30f, 1e30f, 1e30f };
				float bmax[3] = { -1e30f, -1e30f, -1e30f };
			};
			std::unordered_map<std::string, GrassBatch> batches;
			std::vector<uint8_t> nifBytes;

			auto hashU32 = [](uint32_t x) -> uint32_t {
				x ^= x >> 16; x *= 0x7feb352du;
				x ^= x >> 15; x *= 0x846ca68bu;
				x ^= x >> 16;
				return x;
			};

			float cellWaterZ = 0.0f, wShallowTmp[3] = {}, wDeepTmp[3] = {};
			bool wDefTmp = false;
			const bool hasCellWater = ctx.outerCatalog.GetCellWater(cx, cy, cellWaterZ, wShallowTmp, wDeepTmp, wDefTmp);

			constexpr int kGrid = 36; // 36x36 = 1296 candidate tufts per cell
			constexpr int kGridTot = kGrid * kGrid;
			constexpr float kStep = 4096.0f / (float)kGrid;
			const uint32_t maxCellTufts = (ctx.outerGrassSlotVerts >= AssetServerCtx::kGrassSlotVertsHi) ? 850u : 420u;
			const uint32_t cellSeed = hashU32((uint32_t)(cx * 73856093) ^ (uint32_t)(cy * 19349663));
			uint32_t tuftsEmitted = 0;
			uint32_t slotVertsUsed = 0;
			uint32_t slotIdxUsed = 0;
			for (int iter = 0; iter < kGridTot && tuftsEmitted < maxCellTufts; iter++) {
				const int cellIdx = (int)(((uint32_t)iter * 317u + cellSeed) % (uint32_t)kGridTot);
				const int gy = cellIdx / kGrid;
				const int gx = cellIdx % kGrid;
				const uint32_t seed = hashU32(cellSeed ^ (uint32_t)(gy * 83492791 + gx * 2971215073u));
				const float jx = ((float)(seed & 0xFFu) / 255.0f - 0.5f) * (kStep * 0.80f);
				const float jy = ((float)((seed >> 8) & 0xFFu) / 255.0f - 0.5f) * (kStep * 0.80f);
				const float lx = std::clamp(((float)gx + 0.5f) * kStep + jx, 16.0f, 4080.0f);
				const float ly = std::clamp(((float)gy + 0.5f) * kStep + jy, 16.0f, 4080.0f);

				const float fc = lx / 128.0f;
				const float fr = ly / 128.0f;
				const int c0 = std::clamp((int)floorf(fc), 0, 31);
				const int r0 = std::clamp((int)floorf(fr), 0, 31);
				const float tx = fc - (float)c0;
				const float ty = fr - (float)r0;

				const float h00 = land.heights[r0][c0],     h10 = land.heights[r0][c0 + 1];
				const float h01 = land.heights[r0 + 1][c0], h11 = land.heights[r0 + 1][c0 + 1];
				const float lz = (h00 * (1.0f - tx) + h10 * tx) * (1.0f - ty) + (h01 * (1.0f - tx) + h11 * tx) * ty;
				if (hasCellWater && lz < cellWaterZ + 6.0f) continue;

				const float nz = land.normals[r0][c0][2];
				const int q = ((r0 >= 16) ? 2 : 0) | ((c0 >= 16) ? 1 : 0);
				const int lr = (r0 >= 16) ? (r0 - 16) : r0;
				const int lc = (c0 >= 16) ? (c0 - 16) : c0;
				const int pIdx = lr * 17 + lc;
				const NvrEsm::LandQuadData& qd = land.quads[q];

				uint32_t candFids[4] = {};
				uint32_t candWeights[4] = {};
				uint32_t candCount = 0;
				uint32_t totalGrassWeight = 0;
				for (int k = 0; k < 4; k++) {
					const uint8_t w = qd.weights[pIdx][k];
					if (w < 48u || !qd.layerFids[k]) continue;
					auto gitCheck = ctx.outerCatalog.ltexGrasses.find(qd.layerFids[k]);
					if (gitCheck == ctx.outerCatalog.ltexGrasses.end() || gitCheck->second.empty()) continue;
					candFids[candCount] = qd.layerFids[k];
					candWeights[candCount] = w;
					totalGrassWeight += w;
					candCount++;
				}
				if (candCount == 0u || totalGrassWeight < 48u) continue;

				const uint32_t hPick = hashU32(seed ^ 0x517cc1b7u);
				uint32_t rPick = hPick % totalGrassWeight;
				uint32_t ltexFid = candFids[0];
				for (uint32_t ci = 0; ci < candCount; ci++) {
					if (rPick < candWeights[ci]) { ltexFid = candFids[ci]; break; }
					rPick -= candWeights[ci];
				}
				auto git = ctx.outerCatalog.ltexGrasses.find(ltexFid);
				if (git == ctx.outerCatalog.ltexGrasses.end() || git->second.empty()) continue;

				const uint32_t h2 = hashU32(seed ^ 0x9E3779B9u);
				const uint32_t grasFid = git->second[h2 % git->second.size()];
				auto dfit = ctx.outerCatalog.grasDefs.find(grasFid);
				if (dfit == ctx.outerCatalog.grasDefs.end()) continue;
				const NvrEsm::GrasDef& gd = dfit->second;

				const float minCos = cosf(std::clamp((float)gd.maxSlope, 5.0f, 89.0f) * 0.0174532925f);
				if (nz < minCos) continue;
				const uint32_t prob = (uint32_t)std::clamp((int)gd.density * 6 + 64, 96, 255);
				if (((h2 >> 8) & 0xFFu) >= prob) continue;

				AssetServerCtx::OuterGrassMeshEntry& ge = ctx.outerGrassCache[gd.nifPath];
				if (!ge.tried) {
					ge.tried = true;
					if (ctx.fs.ReadAsset(gd.nifPath.c_str(), true, true, nifBytes)) {
						NvrNif::ExtractStatic(nifBytes, ge.subs);
						for (NvrNif::ParsedSubmesh& ps : ge.subs) {
							if (ps.vertices.size() <= 16u || ps.indices.empty()) continue;
							float uMin = 1e9f, uMax = -1e9f, vMin = 1e9f, vMax = -1e9f;
							float zMid = 0.5f * (ps.bmin[2] + ps.bmax[2]);
							float vTopSum = 0.0f, vBotSum = 0.0f;
							int nTop = 0, nBot = 0;
							for (const NvrGpuWorldVertex& gv : ps.vertices) {
								uMin = (std::min)(uMin, gv.posU[3]);
								uMax = (std::max)(uMax, gv.posU[3]);
								vMin = (std::min)(vMin, gv.normV[3]);
								vMax = (std::max)(vMax, gv.normV[3]);
								if (gv.posU[2] >= zMid) { vTopSum += gv.normV[3]; nTop++; }
								else                    { vBotSum += gv.normV[3]; nBot++; }
							}
							uMin = std::clamp(uMin, 0.0f, 1.0f);
							uMax = std::clamp(uMax, 0.0f, 1.0f);
							vMin = std::clamp(vMin, 0.0f, 1.0f);
							vMax = std::clamp(vMax, 0.0f, 1.0f);
							if (uMax <= uMin + 1.0e-3f) { uMin = 0.0f; uMax = 1.0f; }
							if (vMax <= vMin + 1.0e-3f) { vMin = 0.0f; vMax = 1.0f; }
							const float vTopMean = (nTop > 0) ? (vTopSum / (float)nTop) : vMin;
							const float vBotMean = (nBot > 0) ? (vBotSum / (float)nBot) : vMax;
							const float vTop = (vTopMean <= vBotMean) ? vMin : vMax;
							const float vBot = (vTopMean <= vBotMean) ? vMax : vMin;

							const float halfW = (std::max)(18.0f, (std::max)(ps.bmax[0] - ps.bmin[0], ps.bmax[1] - ps.bmin[1]) * 0.5f);
							const float zMin = ps.bmin[2];
							const float zMax = (std::max)(ps.bmax[2], zMin + 24.0f);
							static const float kPlaneAngs[3] = { 0.0f, 1.04719755f, 2.09439510f };

							std::vector<NvrGpuWorldVertex> cVerts;
							std::vector<uint32_t> cIdx;
							cVerts.reserve(12u);
							cIdx.reserve(18u);
							auto addV = [](float px, float py, float pz, float u, float vC, float nx, float ny, uint32_t vcol) {
								NvrGpuWorldVertex v = {};
								v.posU[0] = px; v.posU[1] = py; v.posU[2] = pz; v.posU[3] = u;
								float vx = nx * 0.25f, vy = ny * 0.25f, vz = 0.97f;
								const float len = sqrtf(vx * vx + vy * vy + vz * vz);
								if (len > 1.0e-5f) { vx /= len; vy /= len; vz /= len; }
								v.normV[0] = vx; v.normV[1] = vy; v.normV[2] = vz; v.normV[3] = vC;
								v.tanSign[0] = 1.0f; v.tanSign[1] = 0.0f; v.tanSign[2] = 0.0f; v.tanSign[3] = 0.0f;
								v.extra[0] = vcol;
								return v;
							};
							// Grounded dark root vertex color (~0.40) at base, full brightness at tips (matches inner GpuGrassCard rootAo)
							constexpr uint32_t kRootCol = 0xFF666666u;
							constexpr uint32_t kTipCol  = 0xFFFFFFFFu;
							for (int p = 0; p < 3; p++) {
								const float ca = cosf(kPlaneAngs[p]), sa = sinf(kPlaneAngs[p]);
								const float x0 = -ca * halfW, y0 = -sa * halfW;
								const float x1 =  ca * halfW, y1 =  sa * halfW;
								const float tx0 = x0 * 1.10f, ty0 = y0 * 1.10f;
								const float tx1 = x1 * 1.10f, ty1 = y1 * 1.10f;
								const uint32_t vb = (uint32_t)cVerts.size();
								cVerts.push_back(addV(x0,  y0,  zMin, uMin, vBot, -ca, -sa, kRootCol));
								cVerts.push_back(addV(x1,  y1,  zMin, uMax, vBot,  ca,  sa, kRootCol));
								cVerts.push_back(addV(tx1, ty1, zMax, uMax, vTop,  ca,  sa, kTipCol));
								cVerts.push_back(addV(tx0, ty0, zMax, uMin, vTop, -ca, -sa, kTipCol));
								cIdx.push_back(vb + 0u); cIdx.push_back(vb + 1u); cIdx.push_back(vb + 2u);
								cIdx.push_back(vb + 0u); cIdx.push_back(vb + 2u); cIdx.push_back(vb + 3u);
							}
							ps.vertices = std::move(cVerts);
							ps.indices  = std::move(cIdx);
						}
					}
				}
				if (ge.subs.empty()) continue;

				uint32_t tuftV = 0u, tuftI = 0u;
				for (const NvrNif::ParsedSubmesh& ps : ge.subs) {
					if (ps.vertices.empty() || ps.indices.empty() || ps.diffuseTex.empty()) continue;
					tuftV += (uint32_t)ps.vertices.size();
					tuftI += (uint32_t)ps.indices.size();
				}
				if (!tuftV || !tuftI) continue;
				if (slotVertsUsed + tuftV > ctx.outerGrassSlotVerts ||
				    slotIdxUsed   + tuftI > ctx.outerGrassSlotIdx)
					break;

				const float yaw = ((float)((h2 >> 16) & 0xFFu) / 255.0f) * 6.2831853f;
				const float cyw = cosf(yaw), syw = sinf(yaw);
				const float rVar = 1.0f + (((float)((h2 >> 24) & 0xFFu) / 255.0f) * 2.0f - 1.0f) * (gd.heightRange * 0.5f);
				// Match inner remeshed tuft dimensions closely instead of oversized 1.45x billboards
				const float scXY = 1.08f * rVar;
				const float scZ  = 1.02f * rVar;
				const uint32_t vr = land.vclr[r0][c0][0];
				const uint32_t vg = land.vclr[r0][c0][1];
				const uint32_t vb = land.vclr[r0][c0][2];

				for (const NvrNif::ParsedSubmesh& ps : ge.subs) {
					if (ps.vertices.empty() || ps.indices.empty() || ps.diffuseTex.empty()) continue;
					GrassBatch& b = batches[ps.diffuseTex];
					if (b.diffTex.empty()) { b.diffTex = ps.diffuseTex; b.normTex = ps.normalTex; }
					const uint32_t baseV = (uint32_t)b.verts.size();
					const float zSpan = (std::max)(ps.bmax[2] - ps.bmin[2], 1.0f);
					for (NvrGpuWorldVertex v : ps.vertices) {
						const float hFrac = std::clamp((v.posU[2] - ps.bmin[2]) / zSpan, 0.0f, 1.0f);
						const float vx = v.posU[0] * scXY, vy = v.posU[1] * scXY, vz = v.posU[2] * scZ;
						const float rx = vx * cyw - vy * syw + lx;
						const float ry = vx * syw + vy * cyw + ly;
						const float rz = vz + lz - 2.0f;
						v.posU[0] = rx; v.posU[1] = ry; v.posU[2] = rz;
						const float nx = v.normV[0], ny = v.normV[1];
						v.normV[0] = nx * cyw - ny * syw;
						v.normV[1] = nx * syw + ny * cyw;
						// Preserve NIF vertex color & root-to-tip AO instead of overwriting with flat land.vclr.
						// Guard against NIFs whose raw vertex color channel is unused/all-black (0,0,0).
						const bool nifHasVCol = (ps.flags & NvrNif::kGwFlagHasVColor) != 0u;
						uint32_t origR = (v.extra[0] >> 16) & 0xFFu;
						uint32_t origG = (v.extra[0] >> 8)  & 0xFFu;
						uint32_t origB =  v.extra[0]        & 0xFFu;
						const bool replacedCard = (ps.vertices.size() == 12u && ps.indices.size() == 18u && (origR == 0x66u || origR == 0xFFu) && origR == origG && origG == origB);
						if ((!nifHasVCol && !replacedCard) || (origR == 0u && origG == 0u && origB == 0u)) {
							origR = origG = origB = 255u;
						}
						const float rootAo = (origR == 255u && origG == 255u && origB == 255u)
							? (0.42f + 0.58f * powf(hFrac, 0.75f))
							: 1.0f;
						const uint32_t outR = (uint32_t)std::clamp((int)lrintf(((float)(origR * vr) / 255.0f) * rootAo), 0, 255);
						const uint32_t outG = (uint32_t)std::clamp((int)lrintf(((float)(origG * vg) / 255.0f) * rootAo), 0, 255);
						const uint32_t outB = (uint32_t)std::clamp((int)lrintf(((float)(origB * vb) / 255.0f) * rootAo), 0, 255);
						v.extra[0] = (255u << 24) | (outR << 16) | (outG << 8) | outB;
						b.bmin[0] = (std::min)(b.bmin[0], rx); b.bmin[1] = (std::min)(b.bmin[1], ry); b.bmin[2] = (std::min)(b.bmin[2], rz);
						b.bmax[0] = (std::max)(b.bmax[0], rx); b.bmax[1] = (std::max)(b.bmax[1], ry); b.bmax[2] = (std::max)(b.bmax[2], rz);
						b.verts.push_back(v);
					}
					for (uint32_t idx : ps.indices) b.indices.push_back(baseV + idx);
				}
				slotVertsUsed += tuftV;
				slotIdxUsed   += tuftI;
				tuftsEmitted++;
			}

			const uint32_t slot = req.flags;
			batchVertStart = ctx.outerGrassVertBase + slot * ctx.outerGrassSlotVerts;
			batchIdxStart  = ctx.outerGrassIdxBase  + slot * ctx.outerGrassSlotIdx;
			uint32_t localVertCursor = batchVertStart;
			uint32_t localIdxCursor  = batchIdxStart;

			for (auto& kv : batches) {
				GrassBatch& b = kv.second;
				const uint32_t nv = (uint32_t)b.verts.size();
				const uint32_t ni = (uint32_t)b.indices.size();
				if (!nv || !ni) continue;
				if ((localVertCursor - batchVertStart) + nv > ctx.outerGrassSlotVerts ||
				    (localIdxCursor  - batchIdxStart)  + ni > ctx.outerGrassSlotIdx) break;

				NvrOuterSubmeshInst gi = {};
				gi.firstIndex   = localIdxCursor;
				gi.indexCount   = ni;
				gi.vertexOffset = (int32_t)localVertCursor;
				// matClass=7 (Grass/Foliage), TWO_SIDED | ALPHA_TEST | HAS_SUN | IS_EXTERIOR | HAS_VCOLOR | GW_FLAG_OUTER_GRASS
				gi.flags        = (7u << 8u) | 0x0001u | 0x0002u | 0x0008u | 0x2000u | 0x1000u | 0x00020000u;
				gi.pos[0]       = cellOrgX;
				gi.pos[1]       = cellOrgY;
				gi.pos[2]       = 0.0f;
				gi.scale        = 1.0f;
				gi.alphaRef     = 0.35f;
				memcpy(gi.bmin, b.bmin, 12);
				memcpy(gi.bmax, b.bmax, 12);
				gi.specPower    = 10.0f;
				gi.diffTexIdx   = internTex(b.diffTex);
				gi.normTexIdx   = internTex(b.normTex);
				gi.glowTexIdx   = 0xFFFFFFFFu;
				for (int e = 0; e < 5; e++) gi.extraTexIdx[e] = 0xFFFFFFFFu;

				for (const NvrGpuWorldVertex& gv : b.verts)
					newVerts.push_back(PackOuterVertex(gv));
				newIndices.insert(newIndices.end(), b.indices.begin(), b.indices.end());
				localVertCursor += nv;
				localIdxCursor  += ni;
				insts.push_back(gi);
			}
		}
	}

	uint64_t signalVal = 0;
	if (!spanUploads.empty() || !newVerts.empty() || !newIndices.empty()) {
		VkDeviceSize totalVBytes = (VkDeviceSize)newVerts.size() * sizeof(NvrOuterVertex);
		VkDeviceSize totalIBytes = (VkDeviceSize)newIndices.size() * sizeof(uint32_t);
		for (const auto& spU : spanUploads) {
			totalVBytes += (VkDeviceSize)spU.verts.size() * sizeof(NvrOuterVertex);
			totalIBytes += (VkDeviceSize)spU.indices.size() * sizeof(uint32_t);
		}
		UploadSlot* upSlot = AcquireUploadSlot(ctx, totalVBytes + totalIBytes);
		if (!upSlot) {
			rollbackNewNifs();
			c.status = -3;
			strncpy_s(c.detail, sizeof(c.detail), "outer staging alloc failed", _TRUNCATE);
			PushCompletion(ctx, c);
			return;
		}

		std::vector<VkBufferCopy> vertCopies;
		std::vector<VkBufferCopy> idxCopies;
		std::vector<VkBufferMemoryBarrier> bars;
		VkDeviceSize stagOff = 0;
		auto appendCopy = [&](std::vector<VkBufferCopy>& list, VkBuffer dstBuf, uint64_t dstByteOff, const void* src, VkDeviceSize bytes) {
			if (!bytes || !src) return;
			memcpy((uint8_t*)upSlot->staging.mapped + stagOff, src, (size_t)bytes);
			list.push_back({ stagOff, dstByteOff, bytes });
			VkBufferMemoryBarrier b = { VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
			b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			b.dstAccessMask = 0;
			b.buffer        = dstBuf;
			b.offset        = dstByteOff;
			b.size          = bytes;
			bars.push_back(b);
			stagOff += bytes;
		};

		for (const auto& spU : spanUploads) {
			appendCopy(vertCopies, ctx.outerVertBuf.buffer, spU.vertDstOff * sizeof(NvrOuterVertex),
				spU.verts.data(), (VkDeviceSize)spU.verts.size() * sizeof(NvrOuterVertex));
			appendCopy(idxCopies, ctx.outerIdxBuf.buffer, spU.idxDstOff * sizeof(uint32_t),
				spU.indices.data(), (VkDeviceSize)spU.indices.size() * sizeof(uint32_t));
		}
		if (!newVerts.empty()) {
			appendCopy(vertCopies, ctx.outerVertBuf.buffer, (VkDeviceSize)batchVertStart * sizeof(NvrOuterVertex),
				newVerts.data(), (VkDeviceSize)newVerts.size() * sizeof(NvrOuterVertex));
		}
		if (!newIndices.empty()) {
			appendCopy(idxCopies, ctx.outerIdxBuf.buffer, (VkDeviceSize)batchIdxStart * sizeof(uint32_t),
				newIndices.data(), (VkDeviceSize)newIndices.size() * sizeof(uint32_t));
		}

		if (!vertCopies.empty())
			vkCmdCopyBuffer(upSlot->cmdBuf, upSlot->staging.buffer, ctx.outerVertBuf.buffer, (uint32_t)vertCopies.size(), vertCopies.data());
		if (!idxCopies.empty())
			vkCmdCopyBuffer(upSlot->cmdBuf, upSlot->staging.buffer, ctx.outerIdxBuf.buffer, (uint32_t)idxCopies.size(), idxCopies.data());
		vkCmdPipelineBarrier(upSlot->cmdBuf, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
			0, 0, nullptr, (uint32_t)bars.size(), bars.data(), 0, nullptr);

		signalVal = ++ctx.nextTimeline;
		const VkResult vr = SubmitUploadSlot(ctx, *upSlot, signalVal);
		if (vr != VK_SUCCESS) {
			rollbackNewNifs();
			c.status = -4;
			snprintf(c.detail, sizeof(c.detail), "vkQueueSubmit %d", (int)vr);
			PushCompletion(ctx, c);
			return;
		}
	}

	const size_t totalCap = ctx.bulkPtr ? (size_t)ctx.shared->bulkBytes : 0u;
	const size_t bulkOff  = (req.resourceId < totalCap) ? (size_t)req.resourceId : 0u;
	const size_t cap      = (req.size > 0 && bulkOff + (size_t)req.size <= totalCap) ? (size_t)req.size : (totalCap - bulkOff);
	uint8_t* dstBulk      = ctx.bulkPtr ? (ctx.bulkPtr + bulkOff) : nullptr;
	size_t texBytes = 0;
	for (const std::string& tp : texPaths) texBytes += tp.size() + 1u;
	const size_t headerBytes = sizeof(NvrOuterCellHeader);
	const size_t availForInsts = (cap > headerBytes + texBytes) ? (cap - headerBytes - texBytes) : 0u;
	const uint32_t instCount = (uint32_t)std::min<size_t>(insts.size(), availForInsts / sizeof(NvrOuterSubmeshInst));
	const uint32_t texOff = (uint32_t)(headerBytes + (size_t)instCount * sizeof(NvrOuterSubmeshInst));
	const uint32_t totalBytes = (uint32_t)(texOff + texBytes);

	if (totalBytes <= cap && dstBulk) {
		NvrOuterCellHeader hdr = {};
		hdr.cellX          = cx;
		hdr.cellY          = cy;
		hdr.instCount      = instCount;
		hdr.texCount       = (uint32_t)texPaths.size();
		hdr.texTableOffset = texOff;
		hdr.totalBytes     = totalBytes;
		memcpy(dstBulk, &hdr, sizeof(hdr));
		if (instCount > 0)
			memcpy(dstBulk + headerBytes, insts.data(), (size_t)instCount * sizeof(NvrOuterSubmeshInst));
		size_t wp = texOff;
		for (const std::string& tp : texPaths) {
			memcpy(dstBulk + wp, tp.data(), tp.size());
			dstBulk[wp + tp.size()] = '\0';
			wp += tp.size() + 1u;
		}
	} else {
		rollbackNewNifs();
		c.status = -5;
		strncpy_s(c.detail, sizeof(c.detail), "cell bulk overflow", _TRUNCATE);
		PushCompletion(ctx, c);
		return;
	}

	if (mode == 0) {
		auto oldIt = ctx.outerCellNifs.find(cellKey);
		if (anySpanSkipped && oldIt != ctx.outerCellNifs.end()) {
			// Client discards partial reloads if it already holds an existing cell; keep old NIFs pinned until a full replacement succeeds.
			std::unordered_set<std::string> existing(oldIt->second.begin(), oldIt->second.end());
			for (const std::string& np : usedNifs) {
				if (existing.insert(np).second) {
					AssetServerCtx::OuterMeshEntry& me = ctx.outerMeshCache[np];
					me.refCount++;
					me.zeroRefSinceMs = 0ull;
					oldIt->second.push_back(np);
				}
			}
		} else {
			for (const std::string& np : usedNifs) {
				AssetServerCtx::OuterMeshEntry& me = ctx.outerMeshCache[np];
				me.refCount++;
				me.zeroRefSinceMs = 0ull;
			}
			if (oldIt != ctx.outerCellNifs.end()) {
				ReleaseCellNifs(ctx, oldIt->second, nullptr, GetTickCount64() + 500ull);
				oldIt->second.assign(usedNifs.begin(), usedNifs.end());
			} else if (!usedNifs.empty()) {
				std::vector<std::string> list(usedNifs.begin(), usedNifs.end());
				ctx.outerCellNifs.emplace(cellKey, std::move(list));
			}
		}
		ctx.outerCellLastReqId[cellKey] = req.reqId;

		++ctx.outerStaticCellLoads;
		if (ctx.outerStaticCellLoads == 24u || (ctx.outerStaticCellLoads % 64u) == 0u) {
			Log("outerStaticPool loads=%u verts=%u/%u idx=%u/%u rmaos=%u cachedNifs=%u",
				ctx.outerStaticCellLoads,
				ctx.outerStaticVertAlloc.used, ctx.outerStaticMaxVerts,
				ctx.outerStaticIdxAlloc.used, ctx.outerStaticMaxIndices,
				ctx.outerRmaosHits, (unsigned)ctx.outerMeshCache.size());
		}
	}

	c.status      = 0;
	if (mode == 0 && anySpanSkipped) c.flags |= 1u;
	c.timelineVal = signalVal;
	c.bufferSize  = totalBytes;
	snprintf(c.detail, sizeof(c.detail), "cell=(%d,%d) inst=%u tex=%u v=%u i=%u",
		cx, cy, instCount, (unsigned)texPaths.size(), ctx.outerStaticVertAlloc.used, ctx.outerStaticIdxAlloc.used);
	PushCompletion(ctx, c);
}

inline int RunAssetServer(int argc, wchar_t** argv, const wchar_t* logName) {
	const wchar_t* shmName = nullptr;
	for (int i = 1; i + 1 < argc; i++) {
		if (!wcscmp(argv[i], L"--shm")) shmName = argv[i + 1];
	}
	OpenLog(logName ? logName : L"NvrAssetHelper.log");
	if (!shmName) {
		Log("asset-server: missing --shm <name>");
		return 1;
	}

	AssetServerCtx ctx = {};
	for (int attempt = 0; attempt < 200; attempt++) {
		ctx.shmHandle = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, shmName);
		if (ctx.shmHandle) break;
		Sleep(5);
	}
	if (!ctx.shmHandle) {
		Log("asset-server: OpenFileMappingW failed (%lu)", GetLastError());
		return 2;
	}
	ctx.shared = (NvrAssetShared*)MapViewOfFile(ctx.shmHandle, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(NvrAssetShared));
	if (!ctx.shared || ctx.shared->magic != NVR_ASSET_PROTOCOL_MAGIC || ctx.shared->version != NVR_ASSET_PROTOCOL_VERSION) {
		Log("asset-server: invalid shared header");
		return 2;
	}

	auto failAsset = [&](const char* msg) -> int {
		Log("asset-server FAILED: %s", msg);
		strncpy_s(ctx.shared->statusMsg, sizeof(ctx.shared->statusMsg), msg, _TRUNCATE);
		MemoryBarrier();
		ctx.shared->state = NVR_ASSET_STATE_FAILED;
		if (ctx.doneEvent) SetEvent(ctx.doneEvent);
		return 3;
	};

	const std::wstring base(shmName);
	ctx.reqEvent  = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, (base + NVR_ASSET_SHM_REQ_SUFFIX).c_str());
	ctx.doneEvent = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, (base + NVR_ASSET_SHM_DONE_SUFFIX).c_str());
	ctx.bulkHandle = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, (base + NVR_ASSET_SHM_BULK_SUFFIX).c_str());
	if (!ctx.reqEvent || !ctx.doneEvent || !ctx.bulkHandle)
		return failAsset("missing IPC events or bulk SHM");

	ctx.bulkPtr = (uint8_t*)MapViewOfFile(ctx.bulkHandle, FILE_MAP_ALL_ACCESS, 0, 0, (SIZE_T)ctx.shared->bulkBytes);
	if (!ctx.bulkPtr)
		return failAsset("MapViewOfFile bulk SHM failed");

	ctx.parentProc = OpenProcess(PROCESS_DUP_HANDLE | SYNCHRONIZE, FALSE, ctx.shared->parentPid);
	if (!ctx.parentProc)
		return failAsset("OpenProcess(parentPid) failed");

	while (!ctx.shared->setupDone && !ctx.shared->quit) {
		if (WaitForSingleObject(ctx.parentProc, 5) == WAIT_OBJECT_0) return 0;
	}
	if (ctx.shared->quit) return 0;

	if (!CreateVulkanDevice(ctx.vk, ctx.shared->deviceLuid, ctx.shared->deviceLuidValid != 0, ctx.shared->deviceUuid, false))
		return failAsset(ctx.shared->statusMsg[0] ? ctx.shared->statusMsg : "CreateVulkanDevice(non-RT) failed");

	ctx.queue = ctx.vk.queue;
	ctx.getMemoryWin32Handle = (PFN_vkGetMemoryWin32HandleKHR)vkGetDeviceProcAddr(ctx.vk.device, "vkGetMemoryWin32HandleKHR");
	ctx.getSemaphoreCounter  = (PFN_vkGetSemaphoreCounterValue)vkGetDeviceProcAddr(ctx.vk.device, "vkGetSemaphoreCounterValue");
	if (!ctx.getMemoryWin32Handle || !ctx.vk.importSemaphoreWin32Handle)
		return failAsset("missing VK_KHR_external_memory_win32 / semaphore entry points");

	VkSemaphoreTypeCreateInfo semType = { VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
	semType.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
	semType.initialValue  = 0;
	VkSemaphoreCreateInfo semInfo = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &semType };
	if (vkCreateSemaphore(ctx.vk.device, &semInfo, nullptr, &ctx.semDone) != VK_SUCCESS)
		return failAsset("vkCreateSemaphore(timeline) failed");

	VkImportSemaphoreWin32HandleInfoKHR impSem = { VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR };
	impSem.semaphore  = ctx.semDone;
	impSem.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT;
	impSem.handle     = (HANDLE)(uintptr_t)ctx.shared->semDoneHandle;
	const VkResult semVr = ctx.vk.importSemaphoreWin32Handle(ctx.vk.device, &impSem);
	CloseHandle((HANDLE)(uintptr_t)ctx.shared->semDoneHandle);
	if (semVr != VK_SUCCESS)
		return failAsset("vkImportSemaphoreWin32HandleKHR failed");

	VkCommandPoolCreateInfo poolInfo = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
	poolInfo.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	poolInfo.queueFamilyIndex = ctx.vk.queueFamily;
	if (vkCreateCommandPool(ctx.vk.device, &poolInfo, nullptr, &ctx.cmdPool) != VK_SUCCESS)
		return failAsset("vkCreateCommandPool failed");

	VkCommandBufferAllocateInfo cbInfo = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
	cbInfo.commandPool        = ctx.cmdPool;
	cbInfo.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	cbInfo.commandBufferCount = AssetServerCtx::kUploadSlots;
	VkCommandBuffer cbs[AssetServerCtx::kUploadSlots] = {};
	if (vkAllocateCommandBuffers(ctx.vk.device, &cbInfo, cbs) != VK_SUCCESS)
		return failAsset("vkAllocateCommandBuffers failed");

	VkFenceCreateInfo fenceInfo = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
	for (uint32_t i = 0; i < AssetServerCtx::kUploadSlots; i++) {
		ctx.uploadSlots[i].cmdBuf = cbs[i];
		if (vkCreateFence(ctx.vk.device, &fenceInfo, nullptr, &ctx.uploadSlots[i].fence) != VK_SUCCESS)
			return failAsset("vkCreateFence failed");
	}

	ctx.fs.dataDir = ctx.shared->dataDir;
	uint32_t loadedBsas = 0;
	const uint32_t bsaN = std::min<uint32_t>(ctx.shared->bsaCount, NVR_ASSET_MAX_BSAS);
	for (uint32_t i = 0; i < bsaN; i++) {
		if (ctx.shared->bsaNames[i][0] && ctx.fs.LoadBsa(ctx.shared->bsaNames[i])) loadedBsas++;
	}

	VkDeviceSize devLocalBytes = 0;
	for (uint32_t h = 0; h < ctx.vk.memory.memoryHeapCount; h++) {
		if (ctx.vk.memory.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
			devLocalBytes += ctx.vk.memory.memoryHeaps[h].size;
	}
	ctx.shared->deviceLocalVramMB = (uint32_t)(devLocalBytes >> 20);

	// Probe shared non-dedicated Win32 external memory slab compatibility
	if ((ctx.shared->clientFlags & NVR_ASSET_CLIENT_SLABS) != 0u) {
		auto getImgFmtProps2 = (PFN_vkGetPhysicalDeviceImageFormatProperties2)vkGetInstanceProcAddr(
			ctx.vk.instance, "vkGetPhysicalDeviceImageFormatProperties2");
		if (getImgFmtProps2) {
			const VkFormat kProbeFmts[4] = {
				VK_FORMAT_BC1_RGBA_UNORM_BLOCK,
				VK_FORMAT_BC3_UNORM_BLOCK,
				VK_FORMAT_BC7_UNORM_BLOCK,
				VK_FORMAT_R8G8B8A8_UNORM,
			};
			bool allOk = true;
			for (VkFormat fmt : kProbeFmts) {
				VkPhysicalDeviceExternalImageFormatInfo extFmtInfo = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO };
				extFmtInfo.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
				VkPhysicalDeviceImageFormatInfo2 fmtInfo2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2, &extFmtInfo };
				fmtInfo2.format = fmt;
				fmtInfo2.type   = VK_IMAGE_TYPE_2D;
				fmtInfo2.tiling = VK_IMAGE_TILING_OPTIMAL;
				fmtInfo2.usage  = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
				fmtInfo2.flags  = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
				VkExternalImageFormatProperties extProps = { VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES };
				VkImageFormatProperties2 props2 = { VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, &extProps };
				if (getImgFmtProps2(ctx.vk.physical, &fmtInfo2, &props2) != VK_SUCCESS ||
					(extProps.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT) == 0 ||
					(extProps.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT) != 0) {
					allOk = false;
					break;
				}
			}
			ctx.useTextureSlabs = allOk;
		}
	}
	ctx.workerPool.Start(3u);

	snprintf(ctx.shared->statusMsg, sizeof(ctx.shared->statusMsg),
		"AssetServer ready on %s (VRAM=%u MB, %u/%u BSAs indexed, slabs=%s)",
		ctx.vk.properties.deviceName, ctx.shared->deviceLocalVramMB, loadedBsas, bsaN,
		ctx.useTextureSlabs ? "yes" : "dedicated-only");
	ctx.shared->serverFlags = ctx.useTextureSlabs ? NVR_ASSET_SERVER_SLABS : 0u;
	UpdateHelperTelemetry(ctx, true);
	Log("%s", ctx.shared->statusMsg);
	MemoryBarrier();
	ctx.shared->state = NVR_ASSET_STATE_READY;
	SetEvent(ctx.doneEvent);

	const HANDLE waitHandles[2] = { ctx.reqEvent, ctx.parentProc };
	std::deque<NvrAssetRequest> qCtrl, qCell, qHighTex, qLowTex;
	std::deque<DecodedTexJob> preDecodedHigh, preDecodedLow;
	auto drainRing = [&]() {
		while (ctx.shared->reqTail != ctx.shared->reqHead && !ctx.shared->quit) {
			const uint32_t idx = ctx.shared->reqTail;
			const NvrAssetRequest req = ctx.shared->reqRing[idx];
			MemoryBarrier();
			ctx.shared->reqTail = (idx + 1u) & NVR_ASSET_RING_MASK;
			switch (req.op) {
				case NVR_ASSET_OP_PING:
				case NVR_ASSET_OP_UPLOAD_BUFFER:
				case NVR_ASSET_OP_LIST_SUFFIXES:
				case NVR_ASSET_OP_INIT_OUTER_BUFFERS:
				case NVR_ASSET_OP_SCAN_WORLD:
				case NVR_ASSET_OP_EVICT_OUTER_CELL:
				case NVR_ASSET_OP_RELEASE:
				case NVR_ASSET_OP_SHUTDOWN:
					qCtrl.push_back(req);
					break;
				case NVR_ASSET_OP_LOAD_OUTER_TERRAIN:
				case NVR_ASSET_OP_LOAD_OUTER_CELL:
				case NVR_ASSET_OP_LOAD_OUTER_GRASS:
					qCell.push_back(req);
					break;
				case NVR_ASSET_OP_LOAD_TEXTURE:
					if (req.flags & NVR_ASSET_TEX_HIGH_PRIORITY) qHighTex.push_back(req);
					else qLowTex.push_back(req);
					break;
				default:
					break;
			}
		}
	};

	while (!ctx.shared->quit) {
		drainRing();
		if (qCtrl.empty() && qCell.empty() && qHighTex.empty() && qLowTex.empty() &&
		    preDecodedHigh.empty() && preDecodedLow.empty()) {
			DWORD w = WaitForMultipleObjects(2, waitHandles, FALSE, 100);
			if (w == WAIT_OBJECT_0 + 1) break; // parent exited
			DrainReleases(ctx, false);
			continue;
		}

		while ((!qCtrl.empty() || !qCell.empty() || !qHighTex.empty() || !qLowTex.empty() ||
		        !preDecodedHigh.empty() || !preDecodedLow.empty()) && !ctx.shared->quit) {
			drainRing();
			if (!qCtrl.empty()) {
				const NvrAssetRequest req = qCtrl.front();
				qCtrl.pop_front();
				bool pushed = false;
				switch (req.op) {
					case NVR_ASSET_OP_PING:               HandlePing(ctx, req); pushed = true; break;
					case NVR_ASSET_OP_UPLOAD_BUFFER:      HandleUploadBuffer(ctx, req); pushed = true; break;
					case NVR_ASSET_OP_LIST_SUFFIXES:      HandleListSuffixes(ctx, req); pushed = true; break;
					case NVR_ASSET_OP_INIT_OUTER_BUFFERS: HandleInitOuterBuffers(ctx, req); pushed = true; break;
					case NVR_ASSET_OP_EVICT_OUTER_CELL:   HandleEvictOuterCell(ctx, req, qCell); break;
					case NVR_ASSET_OP_SCAN_WORLD:
						while (!qCell.empty()) {
							const NvrAssetRequest oldReq = qCell.front();
							qCell.pop_front();
							NvrAssetCompletion staleC = {};
							staleC.reqId  = oldReq.reqId;
							staleC.op     = oldReq.op;
							staleC.status = -1;
							strncpy_s(staleC.detail, sizeof(staleC.detail), "superseded by world scan", _TRUNCATE);
							PushCompletion(ctx, staleC);
						}
						HandleScanWorld(ctx, req);
						pushed = true;
						break;
					case NVR_ASSET_OP_RELEASE: {
						auto it = ctx.resources.find(req.resourceId);
						if (it != ctx.resources.end()) {
							it->second.releaseAfterMs = GetTickCount64() + 250ull;
							ctx.deferredReleases.push_back(it->second);
							ctx.resources.erase(it);
						}
						break;
					}
					case NVR_ASSET_OP_SHUTDOWN:
						ctx.shared->quit = 1;
						break;
					default:
						break;
				}
				if (pushed) SetEvent(ctx.doneEvent);
				DrainReleases(ctx, false);
				continue;
			}
			if (!qCell.empty()) {
				const NvrAssetRequest req = qCell.front();
				qCell.pop_front();
				const int mode = (req.op == NVR_ASSET_OP_LOAD_OUTER_TERRAIN) ? 1
				               : ((req.op == NVR_ASSET_OP_LOAD_OUTER_GRASS) ? 2 : 0);
				HandleLoadOuterCell(ctx, req, mode);
				SetEvent(ctx.doneEvent);
				DrainReleases(ctx, false);
				continue;
			}
			if (!preDecodedHigh.empty() || !qHighTex.empty()) {
				HandleLoadTextureBatch(ctx, qHighTex, preDecodedHigh);
				SetEvent(ctx.doneEvent);
				DrainReleases(ctx, false);
				continue;
			}
			if (!preDecodedLow.empty() || !qLowTex.empty()) {
				HandleLoadTextureBatch(ctx, qLowTex, preDecodedLow);
				SetEvent(ctx.doneEvent);
				DrainReleases(ctx, false);
				continue;
			}
		}
	}

	ctx.workerPool.Stop();
	WaitAllUploadSlots(ctx);
	DrainReleases(ctx, true);
	for (auto& kv : ctx.resources) {
		if (kv.second.image)  vkDestroyImage(ctx.vk.device, kv.second.image, nullptr);
		if (kv.second.buffer) vkDestroyBuffer(ctx.vk.device, kv.second.buffer, nullptr);
		if (kv.second.memory) vkFreeMemory(ctx.vk.device, kv.second.memory, nullptr);
	}
	ctx.resources.clear();
	for (TextureSlab& slab : ctx.slabs) {
		if (slab.memory) vkFreeMemory(ctx.vk.device, slab.memory, nullptr);
	}
	ctx.slabs.clear();
	DestroyOuterBuffers(ctx);
	for (uint32_t i = 0; i < AssetServerCtx::kUploadSlots; i++) {
		DestroyBuffer(ctx.vk, ctx.uploadSlots[i].staging);
		if (ctx.uploadSlots[i].fence) vkDestroyFence(ctx.vk.device, ctx.uploadSlots[i].fence, nullptr);
	}
	if (ctx.cmdPool)  vkDestroyCommandPool(ctx.vk.device, ctx.cmdPool, nullptr);
	if (ctx.semDone)  vkDestroySemaphore(ctx.vk.device, ctx.semDone, nullptr);
	vkDestroyDevice(ctx.vk.device, nullptr);
	vkDestroyInstance(ctx.vk.instance, nullptr);
	ctx.shared->state = NVR_ASSET_STATE_EXITED;
	SetEvent(ctx.doneEvent);
	Log("asset-server exited cleanly");
	if (g_log) fclose(g_log);
	return 0;
}

} // namespace NvrAsset
