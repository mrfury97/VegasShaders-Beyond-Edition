#pragma once

// UNOFFICIAL 2026-12-19 (Tier 3 Step 3): Retained-Mode Ring-0 Scene Database.
// Maintains persistent GPU instance spans for static exterior refs inside loaded uGrids cells
// (STAT / SCOL / TREE; dynamic, animated, scripted, or blended refs stay on Gamebryo / near GDW).
// Zero per-frame instance upload once ingested: only dirty/toggled/evicted slots or >8192u anchor
// shifts upload to the persistent sRing0InstBuf.

#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "Ring0Classifier.h"
#include "../NewVegas/nvse/Game.h"
#include "../NewVegas/nvse/GameNi.h"

namespace Ring0World {

	constexpr uint32_t kMaxRing0Instances = 32768u; // 32768 * 144 B = 4.5 MiB persistent SSBO
	constexpr uint32_t kMaxRefsPerFrame   = 64u;
	constexpr double   kIngestBudgetMs    = 1.5;
	constexpr uint32_t kPollRefsPerFrame  = 64u;
	constexpr double   kReanchorDist      = 8192.0;
	constexpr uint32_t kFlagCastsShadow   = 0x00100000u; // matches GW_FLAG_CASTS_SHADOW in GpuWorldCommon.glsl

	struct CellKey {
		uint32_t wsFid = 0u;
		int32_t  cx = 0;
		int32_t  cy = 0;
		bool operator==(const CellKey& o) const noexcept {
			return wsFid == o.wsFid && cx == o.cx && cy == o.cy;
		}
	};

	struct CellKeyHash {
		size_t operator()(const CellKey& k) const noexcept {
			size_t h = (size_t)k.wsFid * 2654435761u;
			h ^= (size_t)(uint32_t)k.cx * 2246822519u + 0x9e3779b9u + (h << 6) + (h >> 2);
			h ^= (size_t)(uint32_t)k.cy * 3266489917u + 0x9e3779b9u + (h << 6) + (h >> 2);
			return h;
		}
	};

	// Raw 144-byte copy of GpuWorldInstance so Ring0World.h stays independent of GDW internals.
	struct alignas(16) RawInstance {
		uint8_t data[144];
	};
	static_assert(sizeof(RawInstance) == 144, "RawInstance must match GpuWorldInstance (144 bytes)");

	struct OwnedInfo {
		uint32_t cellIdx = 0u;
		uint32_t geomIdx = 0u;
		uint32_t refIdx  = 0u;
		uint32_t slotIdx = 0u;
		uint32_t refFid  = 0u;
		const NiGeometryData*       gd = nullptr;
		const NiGeometryBufferData* bd = nullptr;
		const void*                 shadeProp = nullptr;
		const void*                 shader    = nullptr;
		uint32_t                    ulFlags0  = 0u;
		uint32_t                    ulFlags1  = 0u;
		float                       fDepthBias = 0.0f;
		const void*                 alphaPtr  = nullptr;
		Ring0Classifier::TransformSnapshot snap = {};
		bool isSpecular = false;
		bool hasRmaos   = false;
		bool active     = false;
	};

	struct Ring0GeomEntry {
		const NiGeometry*           geom = nullptr;
		const NiGeometryData*       gd   = nullptr;
		const NiGeometryBufferData* bd   = nullptr;
		const void*                 shadeProp = nullptr;
		const void*                 shader    = nullptr;
		uint32_t                    slotIdx   = Ring0Classifier::SlotAllocator::kInvalid;
		uint32_t                    savedIndexCount = 0u;
		uint32_t                    refIdx    = 0u;
		uint32_t                    refFid    = 0u;
		double                      wx = 0.0, wy = 0.0, wz = 0.0; // exact world translation for re-anchoring
		Ring0Classifier::TransformSnapshot snap = {};
		bool                        isSpecular       = false;
		bool                        hasRmaos         = false;
		bool                        castsShadow      = false;
		bool                        currentlyVisible = false;
		bool                        active           = false;
		uint32_t                    texSlots[6]      = {}; // diff, norm, glow, rmaos, envMask, parallax
		RawInstance                 instTemplate     = {};
	};

	struct Ring0RefEntry {
		uint32_t refFid = 0u;
		uint8_t  formType = 0u;
		TESObjectREFR* refr = nullptr;
		NiNode*  node   = nullptr;
		Ring0Classifier::TransformSnapshot snap = {};
		Ring0Classifier::TransformSnapshot nodeWorldSnap = {};
		uint32_t xespParentFid = 0u;
		uint8_t  xespFlags     = 0u;
		uint32_t geomBegin     = 0u;
		uint32_t geomCount     = 0u;
		bool     disabledCached   = false;
		bool     demoted          = false;
		bool     wholeRefRetained = false;
	};

	struct Ring0Cell {
		CellKey key = {};
		TESObjectCELL* cellPtr = nullptr;
		// UNOFFICIAL 2026-12-27: store formIDs instead of raw TESObjectREFR* so incremental ingestion across frames
		// (especially after save load) never dereferences a freed/recycled TESObjectREFR (fixes crash at Ring0World GetNode).
		std::vector<uint32_t> pendingRefFids;
		uint32_t ingestCursor = 0u;
		bool     ingested     = false;
		bool     alive        = false;
		std::vector<Ring0RefEntry>  refs;
		std::vector<Ring0GeomEntry> geoms;
		std::vector<uint32_t>       shadowInstSlots;
	};

	struct Stats {
		uint32_t cells     = 0u;
		uint32_t refs      = 0u;
		uint32_t wholeRefs = 0u;
		uint32_t geoms     = 0u;
		uint32_t demoted   = 0u;
		uint32_t highWater = 0u;
	};

	namespace detail {
		// Flat open-addressed NiGeometry* -> OwnedInfo table (replaces std::unordered_map on TryClaimPass hot path).
		struct FlatOwnedMap {
			struct Entry {
				const NiGeometry* key = nullptr;
				OwnedInfo val = {};
			};
			std::vector<Entry> slots;
			uint32_t mask = 0u;
			uint32_t count = 0u;

			static inline uint32_t Hash(const NiGeometry* p) noexcept {
				uint32_t h = (uint32_t)((uintptr_t)p >> 4);
				h ^= h >> 16; h *= 0x7feb352du;
				h ^= h >> 15; h *= 0x846ca68bu;
				h ^= h >> 16;
				return h;
			}

			bool Empty() const noexcept { return count == 0u; }

			void Clear() {
				if (!slots.empty()) {
					for (auto& e : slots) e.key = nullptr;
				}
				count = 0u;
			}

			void Grow(uint32_t newCap) {
				std::vector<Entry> next(newCap);
				const uint32_t newMask = newCap - 1u;
				for (const auto& e : slots) {
					if (!e.key) continue;
					uint32_t idx = Hash(e.key) & newMask;
					while (next[idx].key) idx = (idx + 1u) & newMask;
					next[idx] = e;
				}
				slots.swap(next);
				mask = newMask;
			}

			const OwnedInfo* Find(const NiGeometry* g) const noexcept {
				if (!count || !g) return nullptr;
				uint32_t idx = Hash(g) & mask;
				for (;;) {
					const Entry& e = slots[idx];
					if (!e.key) return nullptr;
					if (e.key == g) return &e.val;
					idx = (idx + 1u) & mask;
				}
			}

			void Insert(const NiGeometry* g, const OwnedInfo& oi) {
				if (!g) return;
				if (slots.empty()) {
					slots.resize(8192u);
					mask = 8191u;
				} else if ((count + 1u) * 2u >= (uint32_t)slots.size()) {
					Grow((uint32_t)slots.size() * 2u);
				}
				uint32_t idx = Hash(g) & mask;
				for (;;) {
					Entry& e = slots[idx];
					if (!e.key) {
						e.key = g;
						e.val = oi;
						count++;
						return;
					}
					if (e.key == g) {
						e.val = oi;
						return;
					}
					idx = (idx + 1u) & mask;
				}
			}

			// Backward-shift deletion keeps probe chains short with zero tombstones.
			void Erase(const NiGeometry* g) noexcept {
				if (!count || !g) return;
				uint32_t idx = Hash(g) & mask;
				for (;;) {
					if (!slots[idx].key) return;
					if (slots[idx].key == g) break;
					idx = (idx + 1u) & mask;
				}
				uint32_t hole = idx;
				uint32_t cur = (hole + 1u) & mask;
				while (slots[cur].key) {
					const uint32_t ideal = Hash(slots[cur].key) & mask;
					const uint32_t distCur = (cur - ideal) & mask;
					const uint32_t distHole = (cur - hole) & mask;
					if (distCur >= distHole) {
						slots[hole] = slots[cur];
						hole = cur;
					}
					cur = (cur + 1u) & mask;
				}
				slots[hole].key = nullptr;
				count--;
			}
		};

		inline Ring0Classifier::SlotAllocator sSlots;
		inline std::vector<Ring0Cell>         sCells;
		inline std::vector<TESObjectCELL*>    sLastGridCells;
		inline FlatOwnedMap                   sOwned;
		inline Ring0Classifier::PtrRefCountSet sActiveBuffDataRefs;
		inline Ring0Classifier::FlatNodeMap   sWholeNodeMap;
		inline Ring0Classifier::FlatNodeMap   sWholeRefMap;
		inline bool                           sWholeNodeMapDirty = false;
		inline bool                           sBucketMasksDirty = true;
		inline uint8_t                        sCachedMainBucketMask = 0u;
		inline uint8_t                        sCachedShadowBucketMask = 0u;
		inline std::vector<uint32_t>          sDirtySlots;
		inline std::vector<uint8_t>           sDirtyMark; // dedup dirty slot uploads within a frame
		inline double   sAnchor[3]      = {};
		inline bool     sAnchorValid    = false;
		inline uint32_t sActiveWsFid    = 0u;
		inline uint32_t sPollCellCursor = 0u;
		inline uint32_t sPollRefCursor  = 0u;
		inline uint32_t sDemotedTotal   = 0u;
		inline bool     sNeedFullReupload = false;
		inline double   sQpcInvMs       = 0.0;
		inline std::vector<RawInstance> sReuploadScratch;

		inline void EnsureQpc() {
			if (sQpcInvMs > 0.0) return;
			LARGE_INTEGER freq = {};
			if (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0)
				sQpcInvMs = 1000.0 / (double)freq.QuadPart;
		}

		inline void MarkSlotDirty(uint32_t slot) {
			if (slot == Ring0Classifier::SlotAllocator::kInvalid || slot >= kMaxRing0Instances) return;
			if (sDirtyMark.size() < kMaxRing0Instances) sDirtyMark.assign(kMaxRing0Instances, 0u);
			if (!sDirtyMark[slot]) {
				sDirtyMark[slot] = 1u;
				sDirtySlots.push_back(slot);
			}
		}

		inline void WriteInstOffset(RawInstance& raw, float ox, float oy, float oz) {
			std::memcpy(raw.data + 12u, &ox, 4u); // row0.w
			std::memcpy(raw.data + 28u, &oy, 4u); // row1.w
			std::memcpy(raw.data + 44u, &oz, 4u); // row2.w
		}

		inline void WriteInstIndexCount(RawInstance& raw, uint32_t idxCnt) {
			std::memcpy(raw.data + 84u, &idxCnt, 4u); // geom.y (offset 5*16 + 4 = 84)
		}

		inline void SetInstFlag(RawInstance& raw, uint32_t bit) {
			uint32_t flags = 0u;
			std::memcpy(&flags, raw.data + 92u, 4u); // geom.w (offset 5*16 + 12 = 92)
			flags |= bit;
			std::memcpy(raw.data + 92u, &flags, 4u);
		}

		inline Ring0Classifier::TransformSnapshot SnapshotRef(const TESObjectREFR* r) {
			Ring0Classifier::TransformSnapshot s;
			s.px = r->pos.x; s.py = r->pos.y; s.pz = r->pos.z;
			s.rx = r->rot.x; s.ry = r->rot.y; s.rz = r->rot.z;
			s.scale = r->scale;
			return s;
		}

		inline Ring0Classifier::TransformSnapshot SnapshotGeom(const NiGeometry* g) {
			Ring0Classifier::TransformSnapshot s;
			s.px = g->m_worldTransform.pos.x;
			s.py = g->m_worldTransform.pos.y;
			s.pz = g->m_worldTransform.pos.z;
			s.rx = g->m_worldTransform.rot.data[0][0];
			s.ry = g->m_worldTransform.rot.data[1][1];
			s.rz = g->m_worldTransform.rot.data[2][2];
			s.scale = g->m_worldTransform.scale;
			return s;
		}

		inline Ring0Classifier::TransformSnapshot SnapshotNodeWorld(const NiAVObject* obj) {
			Ring0Classifier::TransformSnapshot s;
			s.px = obj->m_worldTransform.pos.x;
			s.py = obj->m_worldTransform.pos.y;
			s.pz = obj->m_worldTransform.pos.z;
			s.rx = obj->m_worldTransform.rot.data[0][0];
			s.ry = obj->m_worldTransform.rot.data[1][1];
			s.rz = obj->m_worldTransform.rot.data[2][2];
			s.scale = obj->m_worldTransform.scale;
			return s;
		}

		inline bool IsBaseDestructibleSafe(void* baseForm) {
			if (!baseForm) return true;
			__try {
				return CdeclCall<bool>(0x004753D0u, baseForm);
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				return true;
			}
		}

		inline void ReadExtraEnableParent(TESObjectREFR* refr, uint32_t& outParentFid, uint8_t& outFlags) {
			outParentFid = 0u;
			outFlags = 0u;
			if (!refr || !Ring0Classifier::HasExtraBit(refr->extraDataList.m_presenceBitfield, Ring0Classifier::kExtraEnableStateParent))
				return;
			__try {
				BSExtraData* ed = refr->extraDataList.GetExtraData((BSExtraData::ExtraDataType)Ring0Classifier::kExtraEnableStateParent);
				if (ed) {
					TESObjectREFR* parent = *(TESObjectREFR* const*)((const uint8_t*)ed + 0x0Cu);
					outFlags = *((const uint8_t*)ed + 0x10u);
					if (parent) outParentFid = parent->refID;
				}
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				outParentFid = 0u;
				outFlags = 0u;
			}
		}

		inline TESObjectREFR* ResolveLiveRefSafe(uint32_t fid) {
			if (!fid) return nullptr;
			__try {
				TESForm* f = CdeclCall<TESForm*>(0x004839C0u, fid);
				if (!f || (uintptr_t)f < 0x10000u) return nullptr;
				if (f->formType != 0x3Au) return nullptr; // placed world TESObjectREFR
				TESObjectREFR* refr = (TESObjectREFR*)f;
				if (!refr->baseForm || (uintptr_t)refr->baseForm < 0x10000u) return nullptr;
				return refr;
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				return nullptr;
			}
		}

		inline NiNode* GetNodeSafe(TESObjectREFR* refr) {
			if (!refr || (uintptr_t)refr < 0x10000u) return nullptr;
			__try {
				const uintptr_t rs = *(const uintptr_t*)((const uint8_t*)refr + 0x64u);
				if (rs < 0x10000u) return nullptr;
				NiNode* root = *(NiNode* const*)(rs + 0x14u);
				if (!root || (uintptr_t)root < 0x10000u) return nullptr;
				return root;
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				return nullptr;
			}
		}

		inline bool CollectCellRefPtrs(TESObjectCELL* cell, std::vector<uint32_t>& outRefFids) {
			outRefFids.clear();
			if (!cell) return false;
			__try {
				uint32_t guard = 0u;
				for (auto* node = &cell->objectList.First; node && guard < 16384u; node = node->next, guard++) {
					TESObjectREFR* refr = node->item;
					if (!refr || !refr->baseForm || !refr->refID) continue;
					const uint8_t ft = refr->baseForm->formType;
					if (ft == Ring0Classifier::kFormStat || ft == Ring0Classifier::kFormScol ||
						ft == Ring0Classifier::kFormMstt || ft == Ring0Classifier::kFormTree)
						outRefFids.push_back(refr->refID);
				}
				return true;
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				outRefFids.clear();
				return false;
			}
		}

		inline bool GatherStaticGeomsSafe(NiNode* root, std::vector<NiGeometry*>& outGeoms, bool& outSawDynamic) {
			outGeoms.clear();
			outSawDynamic = false;
			if (!root) return false;
			struct Frame { NiAVObject* obj; uint32_t depth; };
			Frame stack[128];
			uint32_t sp = 0u;
			stack[sp++] = { root, 0u };
			__try {
				while (sp > 0u) {
					const Frame cur = stack[--sp];
					NiAVObject* obj = cur.obj;
					if (!obj || cur.depth > 32u) { outSawDynamic = true; continue; }
					// Culled child subtrees are skipped by Gamebryo too; do not poison whole-ref bypass for them.
					if (cur.depth > 0u && (obj->m_flags & NiAVObject::APP_CULLED) != 0u) continue;
					const uint32_t vt = *(const uint32_t*)obj;
					if (obj->m_controller != nullptr) { outSawDynamic = true; continue; }
					if (Ring0Classifier::IsDynamicNodeVtbl(vt)) { outSawDynamic = true; continue; }
					if (NiNode* node = obj->IsNiNode()) {
						if (!node->m_children.data) continue;
						const uint16_t n = node->m_children.end;
						for (uint16_t i = 0u; i < n; i++) {
							NiAVObject* child = node->m_children.data[i];
							if (!child) continue;
							if (sp < 128u) stack[sp++] = { child, cur.depth + 1u };
							else outSawDynamic = true;
						}
					} else if (vt == 0x0109D454u || vt == 0x0109CD44u) {
						NiGeometry* g = (NiGeometry*)obj;
						if (g->skinInstance != nullptr) { outSawDynamic = true; continue; }
						if (!g->geomData || !g->geomData->m_pkBuffData) { outSawDynamic = true; continue; }
						outGeoms.push_back(g);
					} else {
						outSawDynamic = true;
					}
				}
				return true;
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				outGeoms.clear();
				outSawDynamic = true;
				return false;
			}
		}

		inline void ClearGeomSlot(Ring0GeomEntry& ge) {
			if (ge.active && ge.bd)
				sActiveBuffDataRefs.Remove(ge.bd);
			if (ge.geom) {
				if (const OwnedInfo* cur = sOwned.Find(ge.geom)) {
					if (cur->slotIdx == ge.slotIdx)
						sOwned.Erase(ge.geom);
				}
			}
			if (ge.slotIdx != Ring0Classifier::SlotAllocator::kInvalid) {
				WriteInstIndexCount(ge.instTemplate, 0u);
				MarkSlotDirty(ge.slotIdx);
				sSlots.Free(ge.slotIdx);
				ge.slotIdx = Ring0Classifier::SlotAllocator::kInvalid;
			}
			ge.active = false;
			ge.currentlyVisible = false;
			sBucketMasksDirty = true;
		}

		inline void ReleaseCell(Ring0Cell& c) {
			for (auto& ge : c.geoms) {
				if (ge.active || ge.slotIdx != Ring0Classifier::SlotAllocator::kInvalid)
					ClearGeomSlot(ge);
			}
			c.refs.clear();
			c.geoms.clear();
			c.shadowInstSlots.clear();
			c.pendingRefFids.clear();
			c.ingestCursor = 0u;
			c.ingested = false;
			c.alive = false;
			sWholeNodeMapDirty = true;
			sBucketMasksDirty = true;
		}

		inline void DemoteRefInternal(Ring0Cell& c, uint32_t refIdx) {
			if (refIdx >= c.refs.size()) return;
			Ring0RefEntry& r = c.refs[refIdx];
			if (r.demoted) return;
			sWholeNodeMap.Deactivate(r.node);
			sWholeRefMap.Deactivate(r.refr);
			r.demoted = true;
			r.wholeRefRetained = false;
			sDemotedTotal++;
			const uint32_t end = r.geomBegin + r.geomCount;
			for (uint32_t gi = r.geomBegin; gi < end && gi < c.geoms.size(); gi++) {
				if (c.geoms[gi].active)
					ClearGeomSlot(c.geoms[gi]);
			}
		}

		inline void SetRefVisibleInternal(Ring0Cell& c, uint32_t refIdx, bool visible) {
			if (refIdx >= c.refs.size()) return;
			Ring0RefEntry& r = c.refs[refIdx];
			if (r.demoted) return;
			const uint32_t end = r.geomBegin + r.geomCount;
			for (uint32_t gi = r.geomBegin; gi < end && gi < c.geoms.size(); gi++) {
				Ring0GeomEntry& ge = c.geoms[gi];
				if (!ge.active || ge.currentlyVisible == visible) continue;
				ge.currentlyVisible = visible;
				WriteInstIndexCount(ge.instTemplate, visible ? ge.savedIndexCount : 0u);
				MarkSlotDirty(ge.slotIdx);
				sBucketMasksDirty = true;
			}
		}
	} // namespace detail

	inline void InvalidateAll() {
		detail::sOwned.Clear();
		detail::sActiveBuffDataRefs.Clear();
		detail::sWholeNodeMap.Clear();
		detail::sWholeRefMap.Clear();
		detail::sWholeNodeMapDirty = false;
		detail::sBucketMasksDirty = true;
		detail::sCachedMainBucketMask = 0u;
		detail::sCachedShadowBucketMask = 0u;
		detail::sCells.clear();
		detail::sLastGridCells.clear();
		detail::sDirtySlots.clear();
		if (!detail::sDirtyMark.empty()) std::fill(detail::sDirtyMark.begin(), detail::sDirtyMark.end(), 0u);
		detail::sSlots.Reset(kMaxRing0Instances);
		detail::sAnchorValid = false;
		detail::sActiveWsFid = 0u;
		detail::sPollCellCursor = 0u;
		detail::sPollRefCursor = 0u;
		detail::sNeedFullReupload = false;
	}

	inline uint32_t HighWaterSlots() noexcept {
		return detail::sSlots.HighWater();
	}

	inline uint32_t WholeNodeCount() noexcept {
		return detail::sWholeNodeMap.Count();
	}

	inline uint32_t WholeRefCount() noexcept {
		return detail::sWholeRefMap.Count();
	}

	inline bool IsWholeNodeRetained(const void* fadeNode) noexcept {
		return fadeNode != nullptr && detail::sWholeNodeMap.Find(fadeNode) != nullptr;
	}

	inline bool IsWholeRefRetained(const void* refr) noexcept {
		return refr != nullptr && detail::sWholeRefMap.Find(refr) != nullptr;
	}

	inline bool UsesBufferData(const NiGeometryBufferData* bd) noexcept {
		return detail::sActiveBuffDataRefs.Contains(bd);
	}

	inline uint32_t InvalidateCellsUsingSlot(uint32_t slot) {
		if (slot == 0u || detail::sCells.empty()) return 0u;
		uint32_t released = 0u;
		for (auto& c : detail::sCells) {
			if (!c.alive) continue;
			bool hit = false;
			for (const auto& ge : c.geoms) {
				if (ge.active && Ring0Classifier::UsesAnyTexSlot(ge.texSlots, slot)) {
					hit = true;
					break;
				}
			}
			if (hit) {
				detail::ReleaseCell(c);
				released++;
			}
		}
		if (released > 0u) {
			detail::sLastGridCells.clear();
			detail::sWholeNodeMap.Clear();
			detail::sWholeRefMap.Clear();
			detail::sWholeNodeMapDirty = true;
			detail::sBucketMasksDirty = true;
		}
		return released;
	}

	inline bool HasPendingIngest() noexcept {
		if (detail::sCells.empty()) return true;
		for (const auto& c : detail::sCells) {
			if (c.alive && !c.ingested) return true;
		}
		return false;
	}

	template <typename FlushSlotFn>
	inline bool FlushDirtySlots(FlushSlotFn&& flushSlot) {
		if (detail::sDirtySlots.empty()) return true;
		// Build quick slot->RawInstance lookup only for dirty slots (typically 0..few dozen/frame)
		std::unordered_map<uint32_t, const RawInstance*> dirtyMap;
		dirtyMap.reserve(detail::sDirtySlots.size() * 2u + 8u);
		for (const auto& c : detail::sCells) {
			if (!c.alive) continue;
			for (const auto& ge : c.geoms) {
				if (ge.slotIdx < detail::sDirtyMark.size() && detail::sDirtyMark[ge.slotIdx])
					dirtyMap[ge.slotIdx] = &ge.instTemplate;
			}
		}
		RawInstance zero = {};
		bool ok = true;
		for (uint32_t s : detail::sDirtySlots) {
			auto it = dirtyMap.find(s);
			const RawInstance& inst = (it != dirtyMap.end()) ? *it->second : zero;
			if (!flushSlot(s, inst)) { ok = false; break; }
		}
		for (uint32_t ds : detail::sDirtySlots) {
			if (ds < detail::sDirtyMark.size()) detail::sDirtyMark[ds] = 0u;
		}
		detail::sDirtySlots.clear();
		return ok;
	}

	inline bool TryBypassFadeNode(void* fadeNode, uint32_t& outRefFid) {
		outRefFid = 0u;
		if (!fadeNode) return false;
		const auto* e = detail::sWholeNodeMap.Find(fadeNode);
		if (!e) return false;
		if (e->cellIdx >= detail::sCells.size()) return false;
		Ring0Cell& c = detail::sCells[e->cellIdx];
		if (!c.alive || e->refIdx >= c.refs.size()) return false;
		Ring0RefEntry& r = c.refs[e->refIdx];
		if (r.demoted || !r.wholeRefRetained || r.node != fadeNode || !r.refr) return false;

		TESObjectREFR* refr = r.refFid ? detail::ResolveLiveRefSafe(r.refFid) : nullptr;
		if (!refr || refr != r.refr) {
			detail::DemoteRefInternal(c, e->refIdx);
			return false;
		}
		__try {
			if ((refr->flags & Ring0Classifier::kFlagDeleted) != 0u ||
				Ring0Classifier::HasTransformChanged(detail::SnapshotRef(refr), r.snap) ||
				Ring0Classifier::HasTransformChanged(detail::SnapshotNodeWorld(r.node), r.nodeWorldSnap)) {
				detail::DemoteRefInternal(c, e->refIdx);
				return false;
			}
			const bool nodeCulled = (r.node->m_flags & NiAVObject::APP_CULLED) != 0u;
			bool hasPar = false;
			uint32_t parFlags = 0u;
			if (r.xespParentFid) {
				TESForm* par = CdeclCall<TESForm*>(0x004839C0u, r.xespParentFid);
				if (par) { hasPar = true; parFlags = par->flags; }
			}
			const bool wantVis = !nodeCulled && Ring0Classifier::EvalEnableState(refr->flags, hasPar, parFlags, r.xespFlags);
			if (wantVis != !r.disabledCached) {
				r.disabledCached = !wantVis;
				detail::SetRefVisibleInternal(c, e->refIdx, wantVis);
			}
			outRefFid = r.refFid;
			return true;
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			detail::DemoteRefInternal(c, e->refIdx);
			return false;
		}
	}

	inline void GetAnchor(double outAnchor[3]) noexcept {
		outAnchor[0] = detail::sAnchor[0];
		outAnchor[1] = detail::sAnchor[1];
		outAnchor[2] = detail::sAnchor[2];
	}

	inline const OwnedInfo* LookupOwned(const NiGeometry* g) noexcept {
		const OwnedInfo* oi = detail::sOwned.Find(g);
		return (oi && oi->active) ? oi : nullptr;
	}

	inline void DemoteByGeom(const NiGeometry* g) {
		if (!g) return;
		const OwnedInfo* oi = detail::sOwned.Find(g);
		if (!oi) return;
		const uint32_t ci = oi->cellIdx;
		const uint32_t ri = oi->refIdx;
		if (ci < detail::sCells.size())
			detail::DemoteRefInternal(detail::sCells[ci], ri);
		else
			detail::sOwned.Erase(g);
	}

	inline Stats GetStats() noexcept {
		Stats st;
		st.highWater = detail::sSlots.HighWater();
		st.demoted = detail::sDemotedTotal;
		for (const auto& c : detail::sCells) {
			if (!c.alive) continue;
			st.cells++;
			for (const auto& r : c.refs) {
				if (r.demoted) continue;
				st.refs++;
				if (r.wholeRefRetained) st.wholeRefs++;
			}
			for (const auto& g : c.geoms) {
				if (g.active) st.geoms++;
			}
		}
		return st;
	}

	// Returns 4-bit masks matching GpuWorldCull.comp / GpuShadowRing0Cull.comp buckets:
	// bit 0 = opaque back, bit 1 = opaque two-sided, bit 2 = discard/alpha back, bit 3 = discard/alpha two-sided.
	inline void GetBucketMasks(uint8_t& outMainMask, uint8_t& outShadowMask) noexcept {
		if (!detail::sBucketMasksDirty) {
			outMainMask = detail::sCachedMainBucketMask;
			outShadowMask = detail::sCachedShadowBucketMask;
			return;
		}
		uint8_t mainM = 0u, shadM = 0u;
		for (const auto& c : detail::sCells) {
			if (!c.alive) continue;
			for (const auto& ge : c.geoms) {
				if (!ge.active || !ge.currentlyVisible) continue;
				uint32_t flags = 0u;
				float bmaxW = 1.0f;
				std::memcpy(&bmaxW, ge.instTemplate.data + 76u, 4u); // bmax.w (offset 4*16 + 12)
				std::memcpy(&flags, ge.instTemplate.data + 92u, 4u); // geom.w (offset 5*16 + 12)
				const bool twoSided = (flags & 0x1u) != 0u;
				const bool alphaDisc = ((flags & 0x2u) != 0u) || (std::fabs(bmaxW) < 0.999f);
				const uint8_t bit = (uint8_t)(1u << ((alphaDisc ? 2u : 0u) | (twoSided ? 1u : 0u)));
				mainM |= bit;
				if (flags & kFlagCastsShadow)
					shadM |= (uint8_t)(1u << ((((flags & 0x2u) != 0u) ? 2u : 0u) | (twoSided ? 1u : 0u)));
				if (mainM == 0xFu && shadM == 0xFu) break;
			}
			if (mainM == 0xFu && shadM == 0xFu) break;
		}
		detail::sCachedMainBucketMask = mainM;
		detail::sCachedShadowBucketMask = shadM;
		detail::sBucketMasksDirty = false;
		outMainMask = mainM;
		outShadowMask = shadM;
	}

	// BuildGeomFn: bool(NiGeometry* g, const double anchor[3], RawInstance& outInst, uint32_t& outIdxCount, bool& outSpec, bool& outHasRmaos, bool& outCastsShadow, bool& outNeedsLegacyEnvPass, uint32_t outTexSlots[6])
	// FlushSlotFn: bool(uint32_t slotIdx, const RawInstance& inst)
	// FlushAllFn:  bool(const RawInstance* src, uint32_t count)
	template <typename BuildGeomFn, typename FlushSlotFn, typename FlushAllFn>
	inline bool TickFrame(
		bool enabled,
		bool isExterior,
		const double camOrigin[3],
		BuildGeomFn&& buildGeom,
		FlushSlotFn&& flushSlot,
		FlushAllFn&& flushAll)
	{
		if (!enabled || !isExterior || !Tes || !Tes->gridCellArray || !Tes->gridCellArray->gridCells) {
			if (!detail::sCells.empty()) InvalidateAll();
			return false;
		}
		detail::EnsureQpc();
		if (detail::sSlots.Capacity() != kMaxRing0Instances)
			detail::sSlots.Reset(kMaxRing0Instances);

		const uint32_t wsFid = Tes->worldSpace ? Tes->worldSpace->refID : 0u;
		if (wsFid != detail::sActiveWsFid) {
			InvalidateAll();
			detail::sActiveWsFid = wsFid;
		}

		if (!detail::sAnchorValid) {
			detail::sAnchor[0] = camOrigin[0];
			detail::sAnchor[1] = camOrigin[1];
			detail::sAnchor[2] = camOrigin[2];
			detail::sAnchorValid = true;
		} else {
			const double dx = camOrigin[0] - detail::sAnchor[0];
			const double dy = camOrigin[1] - detail::sAnchor[1];
			const double dz = camOrigin[2] - detail::sAnchor[2];
			if (dx * dx + dy * dy + dz * dz > kReanchorDist * kReanchorDist) {
				detail::sAnchor[0] = camOrigin[0];
				detail::sAnchor[1] = camOrigin[1];
				detail::sAnchor[2] = camOrigin[2];
				for (auto& c : detail::sCells) {
					if (!c.alive) continue;
					for (auto& ge : c.geoms) {
						if (!ge.active) continue;
						detail::WriteInstOffset(ge.instTemplate,
							(float)(ge.wx - detail::sAnchor[0]),
							(float)(ge.wy - detail::sAnchor[1]),
							(float)(ge.wz - detail::sAnchor[2]));
					}
				}
				detail::sNeedFullReupload = true;
			}
		}

		// Sync loaded gridCellArray cells (fast memcmp skip in steady state: zero heap alloc)
		const GridCellArray* grid = Tes->gridCellArray;
		const uint32_t totalGrid = (uint32_t)grid->size * (uint32_t)grid->size;
		const bool gridUnchanged = (totalGrid > 0u && totalGrid == detail::sLastGridCells.size() &&
			std::memcmp(detail::sLastGridCells.data(), grid->gridCells, totalGrid * sizeof(TESObjectCELL*)) == 0);
		if (!gridUnchanged) {
			std::unordered_set<CellKey, CellKeyHash> liveKeys;
			liveKeys.reserve(totalGrid * 2u + 8u);
			for (uint32_t i = 0u; i < totalGrid; i++) {
				TESObjectCELL* cell = grid->gridCells[i];
				if (!cell || cell->IsInterior() || !cell->coords) continue;
				CellKey k = { wsFid, cell->coords->x, cell->coords->y };
				liveKeys.insert(k);
				bool found = false;
				for (auto& ec : detail::sCells) {
					if (ec.alive && ec.key == k) {
						if (ec.cellPtr != cell) {
							detail::ReleaseCell(ec);
							ec.key = k;
							ec.cellPtr = cell;
							ec.alive = true;
							detail::CollectCellRefPtrs(cell, ec.pendingRefFids);
						}
						found = true;
						break;
					}
				}
				if (!found) {
					uint32_t dstIdx = (uint32_t)detail::sCells.size();
					for (uint32_t ci = 0u; ci < (uint32_t)detail::sCells.size(); ci++) {
						if (!detail::sCells[ci].alive) { dstIdx = ci; break; }
					}
					if (dstIdx == (uint32_t)detail::sCells.size()) detail::sCells.emplace_back();
					Ring0Cell& nc = detail::sCells[dstIdx];
					nc.key = k;
					nc.cellPtr = cell;
					nc.ingestCursor = 0u;
					nc.ingested = false;
					nc.alive = true;
					detail::CollectCellRefPtrs(cell, nc.pendingRefFids);
				}
			}

			// Evict cells no longer in gridCellArray
			for (auto& c : detail::sCells) {
				if (c.alive && liveKeys.find(c.key) == liveKeys.end())
					detail::ReleaseCell(c);
			}
			detail::sLastGridCells.assign(grid->gridCells, grid->gridCells + totalGrid);
		}

		// Incremental budgeted cell ingestion
		LARGE_INTEGER t0 = {}, t1 = {};
		QueryPerformanceCounter(&t0);
		uint32_t refsIngested = 0u;
		std::vector<NiGeometry*> tmpGeoms;
		tmpGeoms.reserve(32u);
		for (uint32_t ci = 0u; ci < (uint32_t)detail::sCells.size() && refsIngested < kMaxRefsPerFrame; ci++) {
			Ring0Cell& c = detail::sCells[ci];
			if (!c.alive || c.ingested) continue;
			while (c.ingestCursor < (uint32_t)c.pendingRefFids.size() && refsIngested < kMaxRefsPerFrame) {
				if (refsIngested > 0u && (refsIngested & 7u) == 0u) {
					QueryPerformanceCounter(&t1);
					if (detail::sQpcInvMs > 0.0 && (double)(t1.QuadPart - t0.QuadPart) * detail::sQpcInvMs >= kIngestBudgetMs)
						break;
				}
				const uint32_t refFid = c.pendingRefFids[c.ingestCursor++];
				refsIngested++;
				TESObjectREFR* refr = detail::ResolveLiveRefSafe(refFid);
				if (!refr || !refr->baseForm) continue;
				NiNode* node = detail::GetNodeSafe(refr);
				Ring0Classifier::RefrClassifyInput rIn = {};
				rIn.formType = refr->baseForm->formType;
				rIn.formFlags = refr->flags;
				std::memcpy(rIn.extraPresence, refr->extraDataList.m_presenceBitfield, 0x15u);
				rIn.hasNode = (node != nullptr);
				rIn.baseDestructible = (rIn.formType == Ring0Classifier::kFormMstt) &&
					detail::IsBaseDestructibleSafe(refr->baseForm);
				const auto rRes = Ring0Classifier::ClassifyRefr(rIn);
				if (rRes != Ring0Classifier::RetainResult::Eligible &&
				    rRes != Ring0Classifier::RetainResult::EligibleDisabled)
					continue;
				if (node->m_controller != nullptr) continue;

				bool sawDynamic = false;
				if (!detail::GatherStaticGeomsSafe(node, tmpGeoms, sawDynamic) || tmpGeoms.empty())
					continue;

				uint32_t xespParentFid = 0u;
				uint8_t  xespFlags = 0u;
				detail::ReadExtraEnableParent(refr, xespParentFid, xespFlags);
				bool hasPar = false;
				uint32_t parFlags = 0u;
				if (xespParentFid) {
					TESForm* par = CdeclCall<TESForm*>(0x004839C0u, xespParentFid);
					if (par) { hasPar = true; parFlags = par->flags; }
				}
				const bool nodeCulled = (node->m_flags & NiAVObject::APP_CULLED) != 0u;
				const bool isVis = !nodeCulled && Ring0Classifier::EvalEnableState(refr->flags, hasPar, parFlags, xespFlags);

				const uint32_t refIdx = (uint32_t)c.refs.size();
				const uint32_t gBegin = (uint32_t)c.geoms.size();
				bool allOk = !sawDynamic;
				for (NiGeometry* g : tmpGeoms) {
					if (detail::sOwned.Find(g) != nullptr) { allOk = false; continue; }
					const uint32_t slot = detail::sSlots.Alloc();
					if (slot == Ring0Classifier::SlotAllocator::kInvalid) { allOk = false; break; }
					RawInstance raw = {};
					uint32_t idxCnt = 0u;
					bool isSpec = false, hasRmaos = false, castsSh = false, needsLegacyEnvPass = false;
					uint32_t texSlots[6] = {};
					if (!buildGeom(g, detail::sAnchor, raw, idxCnt, isSpec, hasRmaos, castsSh, needsLegacyEnvPass, texSlots) || idxCnt < 3u) {
						detail::sSlots.Free(slot);
						allOk = false;
						continue;
					}
					if (needsLegacyEnvPass) allOk = false;
					if (!isVis) detail::WriteInstIndexCount(raw, 0u);
					const uint32_t gIdx = (uint32_t)c.geoms.size();
					Ring0GeomEntry ge = {};
					ge.geom = g;
					ge.gd = g->geomData;
					ge.bd = g->geomData->m_pkBuffData;
					ge.shadeProp = g->propertyState.m_spShadeProperty;
					ge.shader = g->shader;
					ge.slotIdx = slot;
					ge.savedIndexCount = idxCnt;
					ge.refIdx = refIdx;
					ge.refFid = refr->refID;
					ge.wx = (double)g->m_worldTransform.pos.x;
					ge.wy = (double)g->m_worldTransform.pos.y;
					ge.wz = (double)g->m_worldTransform.pos.z;
					ge.snap = detail::SnapshotGeom(g);
					ge.isSpecular = isSpec;
					ge.hasRmaos = hasRmaos;
					ge.castsShadow = castsSh && ((refr->flags & Ring0Classifier::kFlagNoShadow) == 0u);
					ge.currentlyVisible = isVis;
					ge.active = true;
					std::memcpy(ge.texSlots, texSlots, sizeof(ge.texSlots));
					if (ge.bd) detail::sActiveBuffDataRefs.Add(ge.bd);
					ge.instTemplate = raw;
					c.geoms.push_back(ge);
					if (ge.castsShadow) c.shadowInstSlots.push_back(slot);

					OwnedInfo oi = {};
					oi.cellIdx = ci;
					oi.geomIdx = gIdx;
					oi.refIdx  = refIdx;
					oi.slotIdx = slot;
					oi.refFid  = refr->refID;
					oi.gd      = ge.gd;
					oi.bd      = ge.bd;
					oi.shadeProp = ge.shadeProp;
					oi.shader    = ge.shader;
					if (const BSShaderProperty* sp = (const BSShaderProperty*)ge.shadeProp) {
						oi.ulFlags0   = sp->ulFlags[0];
						oi.ulFlags1   = sp->ulFlags[1];
						oi.fDepthBias = sp->fDepthBias;
					}
					oi.alphaPtr   = g->propertyState.m_spAlphaProperty;
					oi.snap    = ge.snap;
					oi.isSpecular = isSpec;
					oi.hasRmaos   = hasRmaos;
					oi.active     = true;
					detail::sOwned.Insert(g, oi);
					detail::MarkSlotDirty(slot);
				}
				const uint32_t gCount = (uint32_t)c.geoms.size() - gBegin;
				if (gCount > 0u) {
					// Keep TREE sun shadows on WalkSunCell so Forms.Trees stays independent of Forms.Statics.
					const bool ring0ShadowType = (rIn.formType == Ring0Classifier::kFormStat ||
						rIn.formType == Ring0Classifier::kFormScol ||
						rIn.formType == Ring0Classifier::kFormMstt);
					if (allOk && ring0ShadowType) {
						for (uint32_t gi = gBegin; gi < gBegin + gCount && gi < (uint32_t)c.geoms.size(); gi++) {
							if (c.geoms[gi].castsShadow)
								detail::SetInstFlag(c.geoms[gi].instTemplate, kFlagCastsShadow);
						}
					}
					Ring0RefEntry re = {};
					re.refFid = refr->refID;
					re.formType = rIn.formType;
					re.refr = refr;
					re.node = node;
					re.snap = detail::SnapshotRef(refr);
					re.nodeWorldSnap = detail::SnapshotNodeWorld(node);
					re.xespParentFid = xespParentFid;
					re.xespFlags = xespFlags;
					re.geomBegin = gBegin;
					re.geomCount = gCount;
					re.disabledCached = !isVis;
					re.demoted = false;
					re.wholeRefRetained = allOk;
					c.refs.push_back(re);
					if (re.wholeRefRetained) {
						detail::sWholeNodeMap.Insert(re.node, ci, refIdx, re.refFid);
						detail::sWholeRefMap.Insert(re.refr, ci, refIdx, re.refFid);
					}
					detail::sBucketMasksDirty = true;
				}
			}
			if (c.ingestCursor >= (uint32_t)c.pendingRefFids.size()) {
				c.ingested = true;
				c.pendingRefFids.clear();
				c.pendingRefFids.shrink_to_fit();
			}
		}

		// Round-robin live escape-hatch poll (enable/disable/XESP, SetPos/SetAngle/SetScale, node swap, delete)
		// GDW-02: Wrap all raw ref/node/XESP dereferences in SEH (matching TryBypassFadeNode) and validate par >= 0x10000.
		auto pollRefStateSafe = [](const Ring0RefEntry& r, bool& outDemote, bool& outWantVis) {
			outDemote = false;
			outWantVis = !r.disabledCached;
			__try {
				TESObjectREFR* refr = r.refFid ? detail::ResolveLiveRefSafe(r.refFid) : nullptr;
				if (!refr || (uintptr_t)refr < 0x10000u || refr != r.refr || (refr->flags & Ring0Classifier::kFlagDeleted) != 0u) {
					outDemote = true;
					return;
				}
				NiNode* curNode = detail::GetNodeSafe(refr);
				if (!curNode || (uintptr_t)curNode < 0x10000u || curNode != r.node) {
					outDemote = true;
					return;
				}
				if (Ring0Classifier::HasTransformChanged(detail::SnapshotRef(refr), r.snap) ||
					Ring0Classifier::HasTransformChanged(detail::SnapshotNodeWorld(curNode), r.nodeWorldSnap)) {
					outDemote = true;
					return;
				}
				bool hasPar = false;
				uint32_t parFlags = 0u;
				if (r.xespParentFid) {
					TESForm* par = CdeclCall<TESForm*>(0x004839C0u, r.xespParentFid);
					if (par && (uintptr_t)par >= 0x10000u) { hasPar = true; parFlags = par->flags; }
				}
				const bool nodeCulled = (curNode->m_flags & NiAVObject::APP_CULLED) != 0u;
				outWantVis = !nodeCulled && Ring0Classifier::EvalEnableState(refr->flags, hasPar, parFlags, r.xespFlags);
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				outDemote = true;
			}
		};
		if (!detail::sCells.empty()) {
			uint32_t polled = 0u;
			const uint32_t nCells = (uint32_t)detail::sCells.size();
			for (uint32_t step = 0u; step < nCells && polled < kPollRefsPerFrame; step++) {
				const uint32_t ci = (detail::sPollCellCursor + step) % nCells;
				Ring0Cell& c = detail::sCells[ci];
				if (!c.alive || c.refs.empty()) continue;
				const uint32_t start = (step == 0u) ? (detail::sPollRefCursor % (uint32_t)c.refs.size()) : 0u;
				uint32_t ri = start;
				for (; ri < (uint32_t)c.refs.size() && polled < kPollRefsPerFrame; ri++) {
					polled++;
					Ring0RefEntry& r = c.refs[ri];
					if (r.demoted) continue;
					bool needDemote = false;
					bool wantVis = !r.disabledCached;
					pollRefStateSafe(r, needDemote, wantVis);
					if (needDemote) {
						detail::DemoteRefInternal(c, ri);
						continue;
					}
					if (wantVis != !r.disabledCached) {
						r.disabledCached = !wantVis;
						detail::SetRefVisibleInternal(c, ri, wantVis);
					}
				}
				if (polled >= kPollRefsPerFrame) {
					detail::sPollCellCursor = ci;
					detail::sPollRefCursor = ri;
					break;
				}
			}
		}

		// Rebuild whole-node lookup after any cell eviction or replacement so indices stay exact
		if (detail::sWholeNodeMapDirty) {
			detail::sWholeNodeMap.Clear();
			detail::sWholeRefMap.Clear();
			for (uint32_t ci = 0u; ci < (uint32_t)detail::sCells.size(); ci++) {
				const Ring0Cell& c = detail::sCells[ci];
				if (!c.alive) continue;
				for (uint32_t ri = 0u; ri < (uint32_t)c.refs.size(); ri++) {
					const Ring0RefEntry& r = c.refs[ri];
					if (!r.demoted && r.wholeRefRetained && r.node) {
						detail::sWholeNodeMap.Insert(r.node, ci, ri, r.refFid);
						detail::sWholeRefMap.Insert(r.refr, ci, ri, r.refFid);
					}
				}
			}
			detail::sWholeNodeMapDirty = false;
		}

		// Flush either full re-anchor or only dirty slots
		const uint32_t hw = detail::sSlots.HighWater();
		if (hw == 0u) return false;
		if (detail::sNeedFullReupload) {
			detail::sReuploadScratch.assign(hw, RawInstance{});
			for (const auto& c : detail::sCells) {
				if (!c.alive) continue;
				for (const auto& ge : c.geoms) {
					if (ge.active && ge.slotIdx < hw)
						detail::sReuploadScratch[ge.slotIdx] = ge.instTemplate;
				}
			}
			if (!flushAll(detail::sReuploadScratch.data(), hw)) return false;
			detail::sNeedFullReupload = false;
			for (uint32_t s : detail::sDirtySlots) {
				if (s < detail::sDirtyMark.size()) detail::sDirtyMark[s] = 0u;
			}
			detail::sDirtySlots.clear();
		} else if (!detail::sDirtySlots.empty()) {
			if (!FlushDirtySlots(flushSlot)) return false;
		}

		return !detail::sOwned.Empty();
	}

} // namespace Ring0World
