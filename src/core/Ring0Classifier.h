#pragma once

// Pure static-vs-dynamic eligibility classifier and slot allocator for Tier 3 Ring-0 retained cells.
// Shared between src/core/Ring0World.h and tests/audit_stability_tests.cpp (zero D3D9/Vulkan deps).

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace Ring0Classifier {

	// TESForm::FormType (verified in src/NewVegas/nvse/Game.h)
	constexpr uint8_t  kFormStat = 0x20u;
	constexpr uint8_t  kFormScol = 0x21u;
	constexpr uint8_t  kFormMstt = 0x22u;
	constexpr uint8_t  kFormTree = 0x25u;

	// TESForm::flags (verified in OuterRingLod.h & FNV 1.4.0.525)
	constexpr uint32_t kFlagNoShadow = 0x00000200u;
	constexpr uint32_t kFlagDeleted  = 0x00000020u;
	constexpr uint32_t kFlagDisabled = 0x00000800u;

	// BSExtraData::type bytes (verified in F:\Claude Brain\fnv_decomp)
	constexpr uint8_t  kExtraScript            = 0x0Du; // ExtraScript (fnv_decomp extradataobjects.cpp:359)
	constexpr uint8_t  kExtraAnim              = 0x10u; // ExtraAnim (fnv_decomp extradataobjects.cpp:5711)
	constexpr uint8_t  kExtraHealth            = 0x25u; // ExtraHealth (fnv_decomp extradataobjects.cpp:1124)
	constexpr uint8_t  kExtraEnableStateParent = 0x37u; // ExtraEnableStateParent (tracked live, NOT rejected)
	constexpr uint8_t  kExtraRefraction        = 0x48u; // ExtraRefractionProperty (Game.h:116)
	constexpr uint8_t  kExtraActivateRef       = 0x53u; // ExtraActivateRef (fnv_decomp extradatalist.cpp:5472)

	// RTTI-verified FNV 1.4.0.525 vtables
	constexpr uint32_t kVtblNiSourceTexture   = 0x0109B9ECu;
	constexpr uint32_t kVtblNiRenderedTexture = 0x0109DF8Cu;
	constexpr uint32_t kVtblNiSwitchNode      = 0x010A001Cu;
	constexpr uint32_t kVtblNiLODNode         = 0x010A0B64u;
	constexpr uint32_t kVtblNiBillboardNode   = 0x0102BF44u;
	constexpr uint32_t kVtblNiParticles       = 0x010A11D4u;

	enum class RetainResult : uint8_t {
		Eligible = 0,
		EligibleDisabled,
		RejectFormType,
		RejectDeleted,
		RejectDynamicExtra,
		RejectHasController,
		RejectDynamicNode,
		RejectNoNode,
	};

	struct TransformSnapshot {
		float px = 0.0f, py = 0.0f, pz = 0.0f;
		float rx = 0.0f, ry = 0.0f, rz = 0.0f;
		float scale = 1.0f;
	};

	struct RefrClassifyInput {
		uint8_t  formType = 0u;
		uint32_t formFlags = 0u;
		uint8_t  extraPresence[0x15] = {};
		bool     hasNode = false;
		bool     baseHasScript = false;
		bool     baseDestructible = false;
	};

	struct NodeClassifyInput {
		bool hasController = false;
		bool isSkinned = false;
		bool isSwitchOrLod = false;
		bool isParticles = false;
		bool isAppCulled = false;
		bool hasPlantWind = false;
	};

	inline bool IsStaticFormType(uint8_t formType) noexcept {
		return formType == kFormStat || formType == kFormScol || formType == kFormMstt || formType == kFormTree;
	}

	inline bool HasExtraBit(const uint8_t presence[0x15], uint8_t extraType) noexcept {
		const uint32_t idx = (uint32_t)extraType >> 3u;
		if (idx >= 0x15u) return false;
		return (presence[idx] & (uint8_t)(1u << (extraType & 7u))) != 0u;
	}

	inline bool HasDynamicExtra(const uint8_t presence[0x15]) noexcept {
		return HasExtraBit(presence, kExtraScript) ||
		       HasExtraBit(presence, kExtraAnim) ||
		       HasExtraBit(presence, kExtraHealth) ||
		       HasExtraBit(presence, kExtraRefraction) ||
		       HasExtraBit(presence, kExtraActivateRef);
	}

	inline bool IsDynamicNodeVtbl(uint32_t vtbl) noexcept {
		return vtbl == kVtblNiSwitchNode || vtbl == kVtblNiLODNode ||
		       vtbl == kVtblNiBillboardNode || vtbl == kVtblNiParticles;
	}

	inline RetainResult ClassifyRefr(const RefrClassifyInput& in) noexcept {
		if (!in.hasNode) return RetainResult::RejectNoNode;
		if ((in.formFlags & kFlagDeleted) != 0u) return RetainResult::RejectDeleted;
		if (!IsStaticFormType(in.formType)) return RetainResult::RejectFormType;
		if (in.formType == kFormMstt && (in.baseHasScript || in.baseDestructible))
			return RetainResult::RejectDynamicExtra;
		if (HasDynamicExtra(in.extraPresence)) return RetainResult::RejectDynamicExtra;
		if ((in.formFlags & kFlagDisabled) != 0u) return RetainResult::EligibleDisabled;
		return RetainResult::Eligible;
	}

	inline RetainResult ClassifyNode(const NodeClassifyInput& in) noexcept {
		if (in.hasController) return RetainResult::RejectHasController;
		if (in.isSkinned || in.isSwitchOrLod || in.isParticles || in.hasPlantWind)
			return RetainResult::RejectDynamicNode;
		return RetainResult::Eligible;
	}

	inline bool HasTransformChanged(const TransformSnapshot& a, const TransformSnapshot& b, float eps = 1.0e-3f) noexcept {
		return std::fabs(a.px - b.px) > eps || std::fabs(a.py - b.py) > eps || std::fabs(a.pz - b.pz) > eps ||
		       std::fabs(a.rx - b.rx) > eps || std::fabs(a.ry - b.ry) > eps || std::fabs(a.rz - b.rz) > eps ||
		       std::fabs(a.scale - b.scale) > eps;
	}

	// Returns true when the ref should be drawn (matching OuterRingLod::RefreshCellDisabled).
	inline bool EvalEnableState(uint32_t refFlags, bool hasParent, uint32_t parentFlags, uint8_t xespFlags) noexcept {
		if ((refFlags & kFlagDeleted) != 0u) return false;
		if ((refFlags & kFlagDisabled) != 0u) return false;
		if (hasParent) {
			const bool parentDisabled = (parentFlags & kFlagDisabled) != 0u;
			const bool opposite = (xespFlags & 1u) != 0u;
			if (parentDisabled != opposite) return false;
		}
		return true;
	}

	// Reusable dense slot allocator for the persistent Ring-0 GPU instance buffer.
	class SlotAllocator {
	public:
		static constexpr uint32_t kInvalid = 0xFFFFFFFFu;

		void Reset(uint32_t capacity) {
			cap_ = capacity;
			highWater_ = 0u;
			liveCount_ = 0u;
			freeList_.clear();
		}

		uint32_t Alloc() {
			if (!freeList_.empty()) {
				const uint32_t slot = freeList_.back();
				freeList_.pop_back();
				liveCount_++;
				return slot;
			}
			if (highWater_ >= cap_) return kInvalid;
			liveCount_++;
			return highWater_++;
		}

		void Free(uint32_t slot) {
			if (slot >= highWater_ || slot >= cap_) return;
			freeList_.push_back(slot);
			if (liveCount_ > 0u) liveCount_--;
		}

		uint32_t Capacity()  const noexcept { return cap_; }
		uint32_t HighWater() const noexcept { return highWater_; }
		uint32_t LiveCount() const noexcept { return liveCount_; }

	private:
		uint32_t cap_ = 0u;
		uint32_t highWater_ = 0u;
		uint32_t liveCount_ = 0u;
		std::vector<uint32_t> freeList_;
	};

	// Open-addressed pointer->ref lookup table for O(1) whole-ref bypass in FadeOnVisibleHook.
	// Zero heap allocation after construction; tombstone-safe within kMaxProbe steps.
	class FlatNodeMap {
	public:
		static constexpr uint32_t kCap = 8192u;
		static constexpr uint32_t kMask = kCap - 1u;
		static constexpr uint32_t kMaxProbe = 64u;

		struct Entry {
			const void* key = nullptr;
			uint32_t    gen = 0u;
			uint32_t    cellIdx = 0u;
			uint32_t    refIdx = 0u;
			uint32_t    refFid = 0u;
			bool        active = false;
		};

		FlatNodeMap() : table_(kCap) {}

		void Clear() noexcept {
			std::fill(table_.begin(), table_.end(), Entry{});
			count_ = 0u;
		}

		bool Insert(const void* key, uint32_t cellIdx, uint32_t refIdx, uint32_t refFid) noexcept {
			if (!key) return false;
			const uint32_t start = HashPtr(key) & kMask;
			uint32_t firstDead = kCap;
			for (uint32_t p = 0u; p < kMaxProbe; p++) {
				const uint32_t idx = (start + p) & kMask;
				Entry& e = table_[idx];
				if (e.key == key) {
					e.cellIdx = cellIdx;
					e.refIdx = refIdx;
					e.refFid = refFid;
					e.gen++;
					if (!e.active) {
						e.active = true;
						count_++;
					}
					return true;
				}
				if (e.key == nullptr) {
					Entry& dst = (firstDead < kCap) ? table_[firstDead] : e;
					dst.key = key;
					dst.cellIdx = cellIdx;
					dst.refIdx = refIdx;
					dst.refFid = refFid;
					dst.gen++;
					dst.active = true;
					count_++;
					return true;
				}
				if (!e.active && firstDead == kCap) {
					firstDead = idx;
				}
			}
			if (firstDead < kCap) {
				Entry& dst = table_[firstDead];
				dst.key = key;
				dst.cellIdx = cellIdx;
				dst.refIdx = refIdx;
				dst.refFid = refFid;
				dst.gen++;
				dst.active = true;
				count_++;
				return true;
			}
			return false;
		}

		const Entry* Find(const void* key) const noexcept {
			if (!key || count_ == 0u) return nullptr;
			const uint32_t start = HashPtr(key) & kMask;
			for (uint32_t p = 0u; p < kMaxProbe; p++) {
				const Entry& e = table_[(start + p) & kMask];
				if (e.key == nullptr) return nullptr;
				if (e.key == key) return e.active ? &e : nullptr;
			}
			return nullptr;
		}

		bool Deactivate(const void* key) noexcept {
			if (!key || count_ == 0u) return false;
			const uint32_t start = HashPtr(key) & kMask;
			for (uint32_t p = 0u; p < kMaxProbe; p++) {
				Entry& e = table_[(start + p) & kMask];
				if (e.key == nullptr) return false;
				if (e.key == key) {
					if (!e.active) return false;
					e.active = false;
					if (count_ > 0u) count_--;
					return true;
				}
			}
			return false;
		}

		uint32_t Count() const noexcept { return count_; }

	private:
		static uint32_t HashPtr(const void* p) noexcept {
			uint32_t x = (uint32_t)(uintptr_t)p;
			x ^= x >> 16;
			x *= 0x7feb352du;
			x ^= x >> 15;
			x *= 0x846ca68bu;
			x ^= x >> 16;
			return x;
		}

		std::vector<Entry> table_;
		uint32_t count_ = 0u;
	};

	// Returns true when any non-zero slot in slots[0..5] matches target.
	inline bool UsesAnyTexSlot(const uint32_t slots[6], uint32_t target) noexcept {
		if (!slots || target == 0u) return false;
		return slots[0] == target || slots[1] == target || slots[2] == target ||
		       slots[3] == target || slots[4] == target || slots[5] == target;
	}

	// Refcounted pointer set keeping live Ring-0 NiGeometryBufferData* pinned against inner LRU eviction.
	class PtrRefCountSet {
	public:
		void Add(const void* ptr) {
			if (!ptr) return;
			refs_[ptr]++;
		}

		void Remove(const void* ptr) noexcept {
			if (!ptr) return;
			auto it = refs_.find(ptr);
			if (it == refs_.end()) return;
			if (it->second <= 1u) refs_.erase(it);
			else it->second--;
		}

		bool Contains(const void* ptr) const noexcept {
			return ptr != nullptr && refs_.find(ptr) != refs_.end();
		}

		void Clear() noexcept { refs_.clear(); }
		size_t Size() const noexcept { return refs_.size(); }

	private:
		std::unordered_map<const void*, uint32_t> refs_;
	};

} // namespace Ring0Classifier
