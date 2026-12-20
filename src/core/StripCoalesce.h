#pragma once

// Collapses multi-strip NiTriStrips (such as LAND 16-strip quads) into a single
// D3DPT_TRIANGLELIST draw call via a cached static D3DPOOL_DEFAULT index buffer.
// Pure strip-expansion math is always available for offline unit tests.

#include <cstdint>
#include <cstring>
#include <vector>

namespace StripCoalesce {

	inline uint32_t ExpandStripsToTriList(
		const uint16_t* indices, uint32_t indexCount,
		const uint16_t* lengths, uint32_t numArrays,
		std::vector<uint16_t>& outList) {
		outList.clear();
		if (!indices || !lengths || numArrays == 0u || indexCount < 3u)
			return 0u;
		uint32_t reserveTris = 0u;
		for (uint32_t a = 0u; a < numArrays; a++) {
			if (lengths[a] >= 3u) reserveTris += (uint32_t)(lengths[a] - 2u);
		}
		if (reserveTris == 0u) return 0u;
		outList.reserve((size_t)reserveTris * 3u);

		uint32_t cursor = 0u;
		for (uint32_t a = 0u; a < numArrays; a++) {
			const uint32_t len = lengths[a];
			if (len == 0u) continue;
			if (cursor >= indexCount || len > indexCount - cursor)
				break; // clamp safely on malformed strip metadata
			for (uint32_t j = 0u; j + 2u < len; j++) {
				const uint16_t i0 = indices[cursor + j];
				const uint16_t i1 = indices[cursor + j + 1u];
				const uint16_t i2 = indices[cursor + j + 2u];
				if (i0 == i1 || i1 == i2 || i0 == i2) continue;
				if ((j & 1u) == 0u) {
					outList.push_back(i0);
					outList.push_back(i1);
					outList.push_back(i2);
				} else {
					outList.push_back(i0);
					outList.push_back(i2);
					outList.push_back(i1);
				}
			}
			cursor += len;
		}
		return (uint32_t)(outList.size() / 3u);
	}

} // namespace StripCoalesce

#if defined(STRIP_COALESCE_RUNTIME)

#include <unordered_map>

namespace StripCoalesce {

	struct CacheKey {
		const void* bd = nullptr;
		const void* origIB = nullptr;
		uint32_t    indexCount = 0u;
		uint32_t    numArrays = 0u;
		uint32_t    triCount = 0u;

		bool operator==(const CacheKey& o) const noexcept {
			return bd == o.bd && origIB == o.origIB &&
				indexCount == o.indexCount && numArrays == o.numArrays && triCount == o.triCount;
		}
	};

	struct CacheKeyHash {
		size_t operator()(const CacheKey& k) const noexcept {
			size_t h = (size_t)(uintptr_t)k.bd * 11400714819323198485ull;
			h ^= (size_t)(uintptr_t)k.origIB * 14029467366897019727ull + (h << 6) + (h >> 2);
			h ^= ((size_t)k.indexCount ^ ((size_t)k.numArrays << 13) ^ ((size_t)k.triCount << 21)) + 0x9e3779b9u + (h << 6) + (h >> 2);
			return h;
		}
	};

	struct CacheEntry {
		IDirect3DIndexBuffer9* listIB = nullptr;
		uint32_t               triCount = 0u;
		uint32_t               lastFrame = 0u;
	};

	inline std::unordered_map<CacheKey, CacheEntry, CacheKeyHash> sCache;
	inline std::vector<uint16_t> sExpandScratch;
	inline uint64_t sStatDrawn = 0u;
	inline uint64_t sStatDipsSaved = 0u;
	inline uint64_t sStatCurIbMiss = 0u;
	inline uint64_t sStatBuildFail = 0u;
	inline uint32_t sLastLogFrame = 0u;
	constexpr size_t kMaxCacheEntries = 1024u;

	inline void ReleaseResources() {
		for (auto& kv : sCache) {
			if (kv.second.listIB) {
				kv.second.listIB->Release();
				kv.second.listIB = nullptr;
			}
		}
		sCache.clear();
		sExpandScratch.clear();
		sExpandScratch.shrink_to_fit();
	}

	inline void PruneStale(uint32_t frame) {
		if (sCache.size() <= 512u) return;
		for (auto it = sCache.begin(); it != sCache.end(); ) {
			if (frame - it->second.lastFrame > 600u) {
				if (it->second.listIB) it->second.listIB->Release();
				it = sCache.erase(it);
			} else {
				++it;
			}
		}
	}

	inline void MaybeLog(uint32_t frame) {
		if (!GpuTimer::Enabled) return;
		if (sLastLogFrame != 0u && frame - sLastLogFrame < 240u) return;
		if (sStatDrawn == 0u && sStatCurIbMiss == 0u && sStatBuildFail == 0u) return;
		sLastLogFrame = frame;
		Logger::Log("UNOFFICIAL StripCoalesce: drawn=%llu saved=%llu curIBmiss=%llu buildFail=%llu cache=%u",
			(unsigned long long)sStatDrawn, (unsigned long long)sStatDipsSaved,
			(unsigned long long)sStatCurIbMiss, (unsigned long long)sStatBuildFail,
			(unsigned)sCache.size());
		sStatDrawn = 0u;
		sStatDipsSaved = 0u;
		sStatCurIbMiss = 0u;
		sStatBuildFail = 0u;
	}

	inline bool TryDraw(IDirect3DDevice9* dev, NiGeometry* geom) {
		if (!dev || !geom || !geom->geomData || !geom->geomData->m_pkBuffData) return false;
		const NiGeometryBufferData* bd = geom->geomData->m_pkBuffData;
		if (bd->PrimitiveType != D3DPT_TRIANGLESTRIP) return false;
		if (bd->NumArrays <= 1u || bd->NumArrays > 1024u) return false;
		if (!bd->IB || !bd->ArrayLengths || !bd->IndexArray) return false;
		if (bd->VertCount == 0u || bd->IndexCount < 3u || bd->TriCount == 0u) return false;

		IDirect3DIndexBuffer9* curIB = nullptr;
		if (FAILED(dev->GetIndices(&curIB)) || curIB != bd->IB) {
			if (curIB) curIB->Release();
			sStatCurIbMiss++;
			if (TheFrameRateManager) MaybeLog(TheFrameRateManager->FrameNumber);
			return false;
		}
		curIB->Release();

		const uint32_t frame = TheFrameRateManager ? TheFrameRateManager->FrameNumber : 0u;
		CacheKey key = { bd, bd->IB, bd->IndexCount, bd->NumArrays, bd->TriCount };
		auto it = sCache.find(key);
		if (it == sCache.end()) {
			if (sCache.size() >= kMaxCacheEntries) {
				PruneStale(frame);
				if (sCache.size() >= kMaxCacheEntries) {
					sStatBuildFail++;
					return false;
				}
			}
			uint32_t tris = 0u;
			__try {
				tris = ExpandStripsToTriList(bd->IndexArray, bd->IndexCount, bd->ArrayLengths, bd->NumArrays, sExpandScratch);
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				sStatBuildFail++;
				return false;
			}
			if (tris == 0u || sExpandScratch.empty()) {
				sStatBuildFail++;
				return false;
			}
			const UINT bytes = (UINT)(sExpandScratch.size() * sizeof(uint16_t));
			IDirect3DIndexBuffer9* ib = nullptr;
			if (FAILED(dev->CreateIndexBuffer(bytes, D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &ib, nullptr)) || !ib) {
				sStatBuildFail++;
				return false;
			}
			void* dst = nullptr;
			if (FAILED(ib->Lock(0u, bytes, &dst, 0u)) || !dst) {
				ib->Release();
				sStatBuildFail++;
				return false;
			}
			std::memcpy(dst, sExpandScratch.data(), bytes);
			ib->Unlock();
			CacheEntry ce = { ib, tris, frame };
			it = sCache.emplace(key, ce).first;
		}

		CacheEntry& entry = it->second;
		entry.lastFrame = frame;
		if (FAILED(dev->SetIndices(entry.listIB))) return false;
		const HRESULT hr = dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, (INT)bd->BaseVertexIndex, 0u, bd->VertCount, 0u, entry.triCount);
		dev->SetIndices(bd->IB);
		if (FAILED(hr)) return false;

		sStatDrawn++;
		sStatDipsSaved += (uint64_t)(bd->NumArrays - 1u);
		if (frame && (frame & 255u) == 0u) PruneStale(frame);
		MaybeLog(frame);
		return true;
	}

} // namespace StripCoalesce

#endif // STRIP_COALESCE_RUNTIME
