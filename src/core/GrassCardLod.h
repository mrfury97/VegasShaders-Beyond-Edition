#pragma once

// Verbatim UV-stratified connected-component LOD1/LOD2 decimation for GpuGrassCard prototypes.
// Preserves original UVs, normals, and vertex colors (no synthetic flat quads), anchors the
// tallest silhouette blades, stratifies across 4x4 UV tiles and a 4x4/5x5 spatial grid, and
// gently widens kept components horizontally around their own 2D centroids to hold visual mass.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <numeric>
#include <vector>

namespace GrassCardLod {

	struct TierConfig {
		uint32_t minInputTris = 9u;
		uint32_t targetTris = 16u;
		uint32_t maxRatioDenom = 2u;   // require keptTris * maxRatioDenom < inputTris
		uint32_t maxKeptTris = 0u;     // optional upper cap (e.g. lod1Tris - 1 for LOD2)
		float    widenMin = 1.12f;
		float    widenMax = 1.38f;
	};

	template <typename VertexT, typename IndexT = uint32_t>
	struct TierMesh {
		std::vector<VertexT> verts;
		std::vector<IndexT>  indices;
		uint32_t             triCount = 0u;
		float                horizWiden = 1.0f;
		bool                 valid = false;
	};

	struct ThinLodParams {
		float nearEnd;      // Ring 0 -> Ring 1 boundary (foreground Early-Z)
		float lod1Dist;     // LOD0 -> LOD1 transition distance
		float lod2Dist;     // LOD1 -> LOD2 transition distance
		float thinStart;    // Stochastic thinning start distance
		float thinEnd;      // Stochastic thinning ramp end distance
		float thinStrength; // Max cull fraction at thinEnd [0..0.85]
	};

	inline ThinLodParams ComputeThinLodParams(float fadeStart, float fadeRange, uint32_t totalTufts = 0u, float avgLod0Tris = 0.0f) {
		const float fs = (fadeStart > 100.0f) ? fadeStart : 3000.0f;
		const float fe = fs + ((fadeRange > 1.0f) ? fadeRange : 1000.0f);
		const float baseLod1 = (std::max)(1800.0f, (std::min)(3800.0f, fs * 0.65f));
		const float baseLod2 = (std::max)(baseLod1 * 1.85f, baseLod1 + 2600.0f);
		const float baseNearEnd = (std::min)(800.0f, baseLod1 * 0.35f);
		const float baseThinStart = (std::max)(baseLod2 * 0.85f, 5200.0f);
		const float baseThinEnd = (std::max)(baseThinStart + 2000.0f, (std::min)(fe, baseThinStart + 7000.0f));
		const float baseThinStrength = 0.25f;

		// Gate polycount pressure on actual total scene triangle load (totalTufts * avgLod0Tris),
		// not raw per-tuft avgLod0Tris alone, so low-tuft high-poly remesh Mojave scenes (~8-15k tufts)
		// keep full LOD0/LOD1 distances instead of crushing 90% of grass onto LOD2 at 23-46m.
		const double totalTriLoad = static_cast<double>(totalTufts) * static_cast<double>((std::max)(avgLod0Tris, 12.0f));
		if (totalTufts <= 55000u && totalTriLoad <= 10.0e6) {
			return { baseNearEnd, baseLod1, baseLod2, baseThinStart, baseThinEnd, baseThinStrength };
		}

		// 360-degree camera-rotation-invariant pressure from scene tuft count and total triangle load
		const float tuftPressure = (totalTufts > 55000u)
			? std::clamp((static_cast<float>(totalTufts) - 55000.0f) / 180000.0f, 0.0f, 1.0f)
			: 0.0f;
		const float polyLoadPressure = (totalTriLoad > 10.0e6)
			? std::clamp(static_cast<float>((totalTriLoad - 10.0e6) / 38.0e6), 0.0f, 1.0f)
			: 0.0f;
		const float pressure = std::clamp((std::max)(tuftPressure, polyLoadPressure * 0.85f), 0.0f, 1.0f);

		const float lod1 = baseLod1 + ((std::min)(baseLod1, 950.0f) - baseLod1) * pressure;
		const float lod2 = (std::max)(lod1 + 600.0f, baseLod2 + ((std::min)(baseLod2, 2100.0f) - baseLod2) * pressure);
		const float nearEnd = (std::min)(600.0f, lod1 * 0.40f);
		const float targetThinStart = (std::min)(baseThinStart, (std::max)(lod2 * 0.90f, 1800.0f));
		const float thinStart = baseThinStart + (targetThinStart - baseThinStart) * pressure;
		const float targetThinEnd = (std::max)(thinStart + 2000.0f, (std::min)(fe, thinStart + 4200.0f));
		const float thinEnd = (std::max)(thinStart + 2000.0f, baseThinEnd + (targetThinEnd - baseThinEnd) * pressure);
		const float budgetThin = (totalTufts > 55000u) ? (1.0f - 55000.0f / static_cast<float>(totalTufts)) : 0.0f;
		const float polyThin = polyLoadPressure * 0.45f;
		const float thinStrength = std::clamp((std::max)(baseThinStrength, (std::max)(budgetThin, polyThin)), 0.25f, 0.85f);
		return { nearEnd, lod1, lod2, thinStart, thinEnd, thinStrength };
	}

	inline float ComputeShadowThinStrength(uint32_t totalTufts, float avgLod0Tris) {
		const double totalTriLoad = static_cast<double>(totalTufts) * static_cast<double>((std::max)(avgLod0Tris, 12.0f));
		const float budgetThin = (totalTufts > 40000u) ? (1.0f - 35000.0f / static_cast<float>(totalTufts)) : 0.0f;
		const float polyThin = (totalTriLoad > 10.0e6)
			? (0.50f + 0.28f * std::clamp(static_cast<float>((totalTriLoad - 10.0e6) / 38.0e6), 0.0f, 1.0f))
			: 0.50f;
		return std::clamp((std::max)(0.50f, (std::max)(budgetThin, polyThin)), 0.50f, 0.88f);
	}

	// IEEE 754 binary32 -> binary16 (round-to-nearest-even, finite clamp) matching GLSL unpackHalf2x16.
	inline uint16_t FloatToHalf(float v) {
		if (!std::isfinite(v)) return 0u;
		if (v > 65504.0f) v = 65504.0f;
		if (v < -65504.0f) v = -65504.0f;
		uint32_t bits = 0u;
		std::memcpy(&bits, &v, sizeof(bits));
		const uint32_t sign = (bits >> 16u) & 0x8000u;
		const int32_t exp = static_cast<int32_t>((bits >> 23u) & 0xFFu) - 127;
		const uint32_t mant = bits & 0x007FFFFFu;
		if (exp < -24) return static_cast<uint16_t>(sign);
		if (exp < -14) {
			const uint32_t shift = static_cast<uint32_t>(-14 - exp);
			const uint32_t full = (0x00800000u | mant);
			const uint32_t sub = (full + (1u << (shift + 12u))) >> (shift + 13u);
			return static_cast<uint16_t>(sign | sub);
		}
		if (exp > 15) return static_cast<uint16_t>(sign | 0x7BFFu);
		const uint32_t hExp = static_cast<uint32_t>(exp + 15) << 10u;
		const uint32_t hMant = (mant + 0x00001000u) >> 13u;
		return static_cast<uint16_t>(sign | (hExp + hMant));
	}

	inline float PackHalf2x16Float(float lo, float hi) {
		const uint32_t packed = static_cast<uint32_t>(FloatToHalf(lo)) | (static_cast<uint32_t>(FloatToHalf(hi)) << 16u);
		float out = 0.0f;
		std::memcpy(&out, &packed, sizeof(out));
		return out;
	}

	struct NearestTuftRef {
		uint32_t drawIdx;
		uint32_t tuftIdx;
		float    distSq;
	};

	// Distance-priority selector for RT grass tufts: keeps the nearest maxCount tufts
	// regardless of pass arrival order, then groups kept refs by drawIdx for O(1) per-draw setup.
	inline uint32_t SelectNearestTufts(std::vector<NearestTuftRef>& refs, uint32_t maxCount) {
		const uint32_t total = static_cast<uint32_t>(refs.size());
		if (maxCount == 0u || total == 0u) return 0u;
		uint32_t keep = total;
		if (total > maxCount) {
			std::nth_element(refs.begin(), refs.begin() + maxCount, refs.end(),
				[](const NearestTuftRef& a, const NearestTuftRef& b) {
					if (a.distSq != b.distSq) return a.distSq < b.distSq;
					if (a.drawIdx != b.drawIdx) return a.drawIdx < b.drawIdx;
					return a.tuftIdx < b.tuftIdx;
				});
			keep = maxCount;
		}
		std::sort(refs.begin(), refs.begin() + keep,
			[](const NearestTuftRef& a, const NearestTuftRef& b) {
				if (a.drawIdx != b.drawIdx) return a.drawIdx < b.drawIdx;
				return a.tuftIdx < b.tuftIdx;
			});
		return keep;
	}

	// Deterministic world-locked hash matching GpuGrassCardCull.comp HashUnit3 bit-for-bit.
	inline float HashUnit3(int32_t cx, int32_t cy, int32_t cz) {
		const uint32_t ux = static_cast<uint32_t>(cx) ^ 0x9E3779B9u;
		const uint32_t uy = static_cast<uint32_t>(cy) ^ 0x85EBCA6Bu;
		const uint32_t uz = static_cast<uint32_t>(cz) ^ 0xC2B2AE35u;
		uint32_t h = ux * 374761393u + uy * 668265263u + uz * 2147483647u;
		h = (h ^ (h >> 13u)) * 1274126177u;
		h ^= (h >> 16u);
		return static_cast<float>(h & 0x00FFFFFFu) * (1.0f / 16777216.0f);
	}

	template <typename VertexT, typename IndexT>
	inline TierMesh<VertexT, IndexT> BuildTier(
		const VertexT* verts,
		uint32_t vertCount,
		const IndexT* indices,
		uint32_t indexCount,
		const TierConfig& cfg)
	{
		TierMesh<VertexT, IndexT> out;
		const uint32_t triTotal = indexCount / 3u;
		if (!verts || !indices || vertCount < 3u || triTotal < cfg.minInputTris || cfg.targetTris == 0u)
			return out;

		// 1. Connected components via union-find over vertex indices referenced by valid triangles
		std::vector<uint32_t> parent(vertCount);
		std::iota(parent.begin(), parent.end(), 0u);
		auto findRoot = [&](uint32_t x) {
			while (parent[x] != x) {
				parent[x] = parent[parent[x]];
				x = parent[x];
			}
			return x;
		};
		auto unite = [&](uint32_t a, uint32_t b) {
			a = findRoot(a);
			b = findRoot(b);
			if (a != b) parent[b] = a;
		};

		std::vector<uint32_t> validTris;
		validTris.reserve(triTotal);
		for (uint32_t t = 0u; t < triTotal; t++) {
			const uint32_t i0 = indices[t * 3u + 0u];
			const uint32_t i1 = indices[t * 3u + 1u];
			const uint32_t i2 = indices[t * 3u + 2u];
			if (i0 >= vertCount || i1 >= vertCount || i2 >= vertCount) continue;
			if (i0 == i1 || i1 == i2 || i0 == i2) continue;
			unite(i0, i1);
			unite(i1, i2);
			validTris.push_back(t);
		}
		const uint32_t inputTris = static_cast<uint32_t>(validTris.size());
		if (inputTris < cfg.minInputTris) return out;

		// Group triangles by component root
		std::vector<int32_t> rootToComp(vertCount, -1);
		struct Comp {
			std::vector<uint32_t> tris;
			float area = 0.0f;
			double cxSum = 0.0, cySum = 0.0, wSum = 0.0;
			double uSum = 0.0, vSum = 0.0;
			float cx = 0.0f, cy = 0.0f;
			float zMin = 1.0e30f, zMax = -1.0e30f;
			float hSpan = 0.0f;
			float eff = 0.0f;
			uint32_t uvTile = 0u;
			bool kept = false;
		};
		std::vector<Comp> comps;
		float minX = 1.0e30f, maxX = -1.0e30f, minY = 1.0e30f, maxY = -1.0e30f;
		float maxR = 0.0f;

		for (uint32_t t : validTris) {
			const uint32_t i0 = indices[t * 3u + 0u];
			const uint32_t i1 = indices[t * 3u + 1u];
			const uint32_t i2 = indices[t * 3u + 2u];
			const uint32_t r = findRoot(i0);
			int32_t cid = rootToComp[r];
			if (cid < 0) {
				cid = static_cast<int32_t>(comps.size());
				rootToComp[r] = cid;
				comps.emplace_back();
			}
			Comp& c = comps[static_cast<size_t>(cid)];
			c.tris.push_back(t);

			const VertexT& v0 = verts[i0];
			const VertexT& v1 = verts[i1];
			const VertexT& v2 = verts[i2];

			const float e1x = v1.px - v0.px, e1y = v1.py - v0.py, e1z = v1.pz - v0.pz;
			const float e2x = v2.px - v0.px, e2y = v2.py - v0.py, e2z = v2.pz - v0.pz;
			const float nx = e1y * e2z - e1z * e2y;
			const float ny = e1z * e2x - e1x * e2z;
			const float nz = e1x * e2y - e1y * e2x;
			const float triArea = 0.5f * sqrtf(nx * nx + ny * ny + nz * nz);
			const float w = (triArea > 1.0e-6f) ? triArea : 1.0e-6f;
			const double tcx = (static_cast<double>(v0.px) + v1.px + v2.px) * (1.0 / 3.0);
			const double tcy = (static_cast<double>(v0.py) + v1.py + v2.py) * (1.0 / 3.0);
			const double tcu = (static_cast<double>(v0.u) + v1.u + v2.u) * (1.0 / 3.0);
			const double tcv = (static_cast<double>(v0.v) + v1.v + v2.v) * (1.0 / 3.0);

			c.area += triArea;
			c.cxSum += tcx * w;
			c.cySum += tcy * w;
			c.uSum  += tcu * w;
			c.vSum  += tcv * w;
			c.wSum  += w;

			const float zs[3] = { v0.pz, v1.pz, v2.pz };
			for (int k = 0; k < 3; k++) {
				if (zs[k] < c.zMin) c.zMin = zs[k];
				if (zs[k] > c.zMax) c.zMax = zs[k];
			}
			const float xs[3] = { v0.px, v1.px, v2.px };
			const float ys[3] = { v0.py, v1.py, v2.py };
			for (int k = 0; k < 3; k++) {
				if (xs[k] < minX) minX = xs[k];
				if (xs[k] > maxX) maxX = xs[k];
				if (ys[k] < minY) minY = ys[k];
				if (ys[k] > maxY) maxY = ys[k];
				const float rad = sqrtf(xs[k] * xs[k] + ys[k] * ys[k]);
				if (rad > maxR) maxR = rad;
			}
		}

		const uint32_t maxAllowedByRatio = (cfg.maxRatioDenom > 0u && inputTris > 1u)
			? ((inputTris - 1u) / cfg.maxRatioDenom)
			: inputTris;
		uint32_t budget = (std::min)(cfg.targetTris, maxAllowedByRatio);
		if (cfg.maxKeptTris > 0u) budget = (std::min)(budget, cfg.maxKeptTris);
		if (budget == 0u) return out;

		auto finalizeComps = [&](std::vector<Comp>& compList, float& outTotalArea) {
			float maxH = 1.0e-4f;
			float totalArea = 0.0f;
			for (Comp& c : compList) {
				const double invW = (c.wSum > 0.0) ? (1.0 / c.wSum) : 0.0;
				c.cx = static_cast<float>(c.cxSum * invW);
				c.cy = static_cast<float>(c.cySum * invW);
				c.hSpan = (std::max)(c.zMax - c.zMin, 0.0f);
				if (c.hSpan > maxH) maxH = c.hSpan;
				totalArea += c.area;

				const float avgU = static_cast<float>(c.uSum * invW);
				const float avgV = static_cast<float>(c.vSum * invW);
				const float fu = avgU - floorf(avgU);
				const float fv = avgV - floorf(avgV);
				const uint32_t bu = static_cast<uint32_t>(std::clamp(static_cast<int>(floorf(fu * 4.0f)), 0, 3));
				const uint32_t bv = static_cast<uint32_t>(std::clamp(static_cast<int>(floorf(fv * 4.0f)), 0, 3));
				c.uvTile = bv * 4u + bu;
			}
			for (Comp& c : compList) {
				const float nTris = static_cast<float>(c.tris.size());
				c.eff = (c.area / sqrtf((std::max)(nTris, 1.0f))) * (0.35f + c.hSpan / maxH);
			}
			outTotalArea = totalArea;
		};

		auto selectComps = [&](std::vector<Comp>& compList, float totalArea, uint32_t& outKeptTris, float& outKeptArea) {
			uint32_t keptTris = 0u;
			float keptArea = 0.0f;
			auto tryKeep = [&](size_t cid) -> bool {
				Comp& c = compList[cid];
				if (c.kept) return false;
				const uint32_t ct = static_cast<uint32_t>(c.tris.size());
				if (keptTris + ct > budget) return false;
				c.kept = true;
				keptTris += ct;
				keptArea += c.area;
				return true;
			};

			// Step 1: Anchor top-1 tallest silhouette component + up to 2 largest-area mid-body components
			// so LOD1/LOD2 keep both silhouette height and dense lower/mid clump volume (not bare white tip spikes).
			std::vector<size_t> byHeight(compList.size());
			std::iota(byHeight.begin(), byHeight.end(), 0u);
			std::sort(byHeight.begin(), byHeight.end(), [&](size_t a, size_t b) {
				if (compList[a].zMax != compList[b].zMax) return compList[a].zMax > compList[b].zMax;
				return compList[a].eff > compList[b].eff;
			});
			const float maxZTop = compList.empty() ? 0.0f : compList[byHeight[0]].zMax;
			for (size_t cid : byHeight) {
				if (tryKeep(cid)) break;
			}
			std::vector<size_t> byBody(compList.size());
			std::iota(byBody.begin(), byBody.end(), 0u);
			std::sort(byBody.begin(), byBody.end(), [&](size_t a, size_t b) {
				const bool aMid = (compList[a].zMax <= maxZTop * 0.88f);
				const bool bMid = (compList[b].zMax <= maxZTop * 0.88f);
				if (aMid != bMid) return aMid;
				return compList[a].area > compList[b].area;
			});
			uint32_t bodyAnchored = 0u;
			for (size_t cid : byBody) {
				if (bodyAnchored >= 2u) break;
				if (tryKeep(cid)) bodyAnchored++;
			}

			// Step 2: UV-tile area-proportional quota with 4x4 (narrow) or 5x5 (wide carpet) spatial stratification
			const int gridN = (maxR > 40.0f) ? 5 : 4;
			const float spanX = (std::max)(maxX - minX, 1.0e-3f);
			const float spanY = (std::max)(maxY - minY, 1.0e-3f);

			std::vector<size_t> tileComps[16];
			float tileArea[16] = {};
			for (size_t cid = 0u; cid < compList.size(); cid++) {
				const uint32_t tile = compList[cid].uvTile & 15u;
				tileComps[tile].push_back(cid);
				tileArea[tile] += compList[cid].area;
			}
			uint32_t tileOrder[16];
			std::iota(tileOrder, tileOrder + 16, 0u);
			std::sort(tileOrder, tileOrder + 16, [&](uint32_t a, uint32_t b) {
				return tileArea[a] > tileArea[b];
			});

			const float safeTotalArea = (totalArea > 1.0e-6f) ? totalArea : 1.0f;
			for (uint32_t tile : tileOrder) {
				if (keptTris >= budget) break;
				auto& list = tileComps[tile];
				if (list.empty()) continue;

				const float share = tileArea[tile] / safeTotalArea;
				uint32_t tileQuota = static_cast<uint32_t>(floorf(static_cast<float>(budget) * share + 0.5f));
				if (tileQuota == 0u) tileQuota = 1u;
				uint32_t tileUsed = 0u;
				for (size_t cid : list) {
					if (compList[cid].kept) tileUsed += static_cast<uint32_t>(compList[cid].tris.size());
				}
				if (tileUsed >= tileQuota) continue;

				// Pick highest-efficiency unselected component per occupied spatial cell first
				int32_t cellBest[25];
				for (int i = 0; i < 25; i++) cellBest[i] = -1;
				for (size_t cid : list) {
					if (compList[cid].kept) continue;
					const int gx = std::clamp(static_cast<int>(floorf(((compList[cid].cx - minX) / spanX) * static_cast<float>(gridN))), 0, gridN - 1);
					const int gy = std::clamp(static_cast<int>(floorf(((compList[cid].cy - minY) / spanY) * static_cast<float>(gridN))), 0, gridN - 1);
					const int cell = gy * gridN + gx;
					if (cellBest[cell] < 0 || compList[cid].eff > compList[static_cast<size_t>(cellBest[cell])].eff)
						cellBest[cell] = static_cast<int32_t>(cid);
				}
				std::vector<size_t> strat;
				strat.reserve(25u);
				for (int i = 0; i < gridN * gridN; i++) {
					if (cellBest[i] >= 0) strat.push_back(static_cast<size_t>(cellBest[i]));
				}
				std::sort(strat.begin(), strat.end(), [&](size_t a, size_t b) { return compList[a].eff > compList[b].eff; });
				for (size_t cid : strat) {
					if (tileUsed >= tileQuota || keptTris >= budget) break;
					if (tryKeep(cid)) tileUsed += static_cast<uint32_t>(compList[cid].tris.size());
				}

				// Top up remaining tile quota by efficiency
				if (tileUsed < tileQuota && keptTris < budget) {
					std::sort(list.begin(), list.end(), [&](size_t a, size_t b) { return compList[a].eff > compList[b].eff; });
					for (size_t cid : list) {
						if (tileUsed >= tileQuota || keptTris >= budget) break;
						if (tryKeep(cid)) tileUsed += static_cast<uint32_t>(compList[cid].tris.size());
					}
				}
			}

			// Global efficiency top-up for any remaining budget
			if (keptTris < budget) {
				std::vector<size_t> byEff(compList.size());
				std::iota(byEff.begin(), byEff.end(), 0u);
				std::sort(byEff.begin(), byEff.end(), [&](size_t a, size_t b) { return compList[a].eff > compList[b].eff; });
				for (size_t cid : byEff) {
					if (keptTris >= budget) break;
					tryKeep(cid);
				}
			}
			outKeptTris = keptTris;
			outKeptArea = keptArea;
		};

		float totalArea = 0.0f;
		uint32_t keptTris = 0u;
		float keptArea = 0.0f;
		if (comps.size() >= 2u) {
			finalizeComps(comps, totalArea);
			selectComps(comps, totalArea, keptTris, keptArea);
		}

		// Welded-mesh / oversized-component fallback: treat each valid triangle as its own component so
		// single-component or mostly-welded high-poly mod grass still hits its LOD1/LOD2 triangle budget.
		if ((comps.size() < 2u || keptTris == 0u || (keptTris * 2u < budget && comps.size() <= 4u)) &&
			inputTris >= cfg.minInputTris && budget >= 2u && budget * cfg.maxRatioDenom < inputTris) {
			comps.clear();
			comps.reserve(validTris.size());
			for (uint32_t t : validTris) {
				const uint32_t i0 = indices[t * 3u + 0u];
				const uint32_t i1 = indices[t * 3u + 1u];
				const uint32_t i2 = indices[t * 3u + 2u];
				const VertexT& v0 = verts[i0];
				const VertexT& v1 = verts[i1];
				const VertexT& v2 = verts[i2];

				const float e1x = v1.px - v0.px, e1y = v1.py - v0.py, e1z = v1.pz - v0.pz;
				const float e2x = v2.px - v0.px, e2y = v2.py - v0.py, e2z = v2.pz - v0.pz;
				const float nx = e1y * e2z - e1z * e2y;
				const float ny = e1z * e2x - e1x * e2z;
				const float nz = e1x * e2y - e1y * e2x;
				const float triArea = 0.5f * sqrtf(nx * nx + ny * ny + nz * nz);
				const float w = (triArea > 1.0e-6f) ? triArea : 1.0e-6f;

				Comp c;
				c.tris.push_back(t);
				c.area = triArea;
				c.cxSum = (static_cast<double>(v0.px) + v1.px + v2.px) * (1.0 / 3.0) * w;
				c.cySum = (static_cast<double>(v0.py) + v1.py + v2.py) * (1.0 / 3.0) * w;
				c.uSum  = (static_cast<double>(v0.u)  + v1.u  + v2.u)  * (1.0 / 3.0) * w;
				c.vSum  = (static_cast<double>(v0.v)  + v1.v  + v2.v)  * (1.0 / 3.0) * w;
				c.wSum  = w;
				c.zMin  = (std::min)(v0.pz, (std::min)(v1.pz, v2.pz));
				c.zMax  = (std::max)(v0.pz, (std::max)(v1.pz, v2.pz));
				comps.push_back(std::move(c));
			}
			finalizeComps(comps, totalArea);
			selectComps(comps, totalArea, keptTris, keptArea);
		}

		if (keptTris == 0u || keptTris * cfg.maxRatioDenom >= inputTris) return out;
		if (cfg.maxKeptTris > 0u && keptTris > cfg.maxKeptTris) return out;

		// Step 3: Gently widen each kept component horizontally around its own (cx, cy) while keeping UVs/normals/vcolors verbatim
		const float areaRatio = (totalArea > 1.0e-6f) ? (keptArea / totalArea) : 1.0f;
		const float horizWiden = std::clamp(powf(1.0f / (std::max)(areaRatio, 0.12f), 0.35f), cfg.widenMin, cfg.widenMax);

		std::vector<int32_t> remap(vertCount, -1);
		out.verts.reserve(keptTris * 2u);
		out.indices.reserve(keptTris * 3u);

		for (const Comp& c : comps) {
			if (!c.kept) continue;
			for (uint32_t t : c.tris) {
				for (uint32_t k = 0u; k < 3u; k++) {
					const uint32_t oldIdx = indices[t * 3u + k];
					int32_t ni = remap[oldIdx];
					if (ni < 0) {
						VertexT v = verts[oldIdx];
						v.px = c.cx + (v.px - c.cx) * horizWiden;
						v.py = c.cy + (v.py - c.cy) * horizWiden;
						ni = static_cast<int32_t>(out.verts.size());
						remap[oldIdx] = ni;
						out.verts.push_back(v);
					}
					out.indices.push_back(static_cast<IndexT>(ni));
				}
			}
		}

		out.triCount   = static_cast<uint32_t>(out.indices.size() / 3u);
		out.horizWiden = horizWiden;
		out.valid      = (out.triCount > 0u && !out.verts.empty());
		return out;
	}

	template <typename VertexT, typename IndexT = uint32_t>
	struct LodPair {
		TierMesh<VertexT, IndexT> lod1;
		TierMesh<VertexT, IndexT> lod2;
	};

	template <typename VertexT, typename IndexT>
	inline LodPair<VertexT, IndexT> BuildLod1AndLod2(
		const VertexT* verts,
		uint32_t vertCount,
		const IndexT* indices,
		uint32_t indexCount)
	{
		LodPair<VertexT, IndexT> res;
		const uint32_t triCount = indexCount / 3u;
		if (triCount <= 8u) return res;

		TierConfig c1;
		c1.minInputTris  = 9u;
		c1.targetTris    = (std::min)(std::clamp((triCount * 42u) / 100u, 14u, 160u), (triCount * 65u) / 100u);
		c1.maxRatioDenom = 1u;
		c1.maxKeptTris   = (triCount * 70u) / 100u;
		c1.widenMin      = 1.05f;
		c1.widenMax      = 1.24f;
		res.lod1 = BuildTier(verts, vertCount, indices, indexCount, c1);

		if (triCount >= 24u) {
			TierConfig c2;
			c2.minInputTris  = 24u;
			c2.targetTris    = (std::min)(std::clamp((triCount * 18u) / 100u, 8u, 64u), (triCount - 1u) / 2u);
			c2.maxRatioDenom = 2u;
			c2.maxKeptTris   = res.lod1.valid ? (res.lod1.triCount > 1u ? res.lod1.triCount - 1u : 0u) : 0u;
			c2.widenMin      = 1.12f;
			c2.widenMax      = 1.38f;
			if (!res.lod1.valid || c2.maxKeptTris > 0u) {
				res.lod2 = BuildTier(verts, vertCount, indices, indexCount, c2);
			}
		}
		return res;
	}

} // namespace GrassCardLod
