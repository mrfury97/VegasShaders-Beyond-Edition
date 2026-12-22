#pragma once

// Zero-dependency main-thread hook sub-timer for DeepProbe (Phase 0).
// Gated on HookTimer::Active: single branch (~0 ns) when probe is off;
// flat __rdtsc() slot array when on (no heap allocations, no hash maps, no locks).

#include <cstdint>
#include <cstring>
#include <intrin.h>

namespace HookTimer {

	enum Slot : unsigned {
		kGdwBeginFrame = 0,
		kGdwRing0Tick,
		kGdwTryClaimPass,
		kGdwTryClaimNoLight,
		kGdwUnclaimedScan,
		kGdwGrassLeaf,
		kGdwRenderWorld,
		kRenderPassStandardHook,
		kRenderPassSkinnedHook,
		kCapturedNormalsBeforeDraw,
		kShadowRenderShadowMaps,
		kShadowWalkSunCascades,
		kShadowWalkSunCell,
		kShadowAtlasUpdate,
		kObjectMotionNoteRigid,
		kObjectMotionNoteSkinned,
		kObjectMotionRender,
		kTextureOffloadObserve,
		kSlotCount
	};

	static constexpr const char* kSlotNames[kSlotCount] = {
		"GDW::BeginFrame",
		"GDW::Ring0Tick",
		"GDW::TryClaimPass",
		"GDW::TryClaimNoLight",
		"GDW::UnclaimedScan",
		"GDW::Grass/Leaf",
		"GDW::RenderWorld",
		"RenderPassStandardHook (VS)",
		"RenderPassSkinnedHook (VS)",
		"CapturedNormals::BeforeDraw",
		"ShadowManager::RenderShadowMaps",
		"ShadowManager::WalkSunCascades",
		"ShadowManager::WalkSunCell",
		"ShadowAtlas::Update",
		"ObjectMotion::NoteRigid",
		"ObjectMotion::NoteSkinned",
		"ObjectMotion::Render",
		"TextureOffload::ObserveWorldTexture"
	};

	struct Stat {
		uint64_t ticks;
		uint64_t maxTicks;
		uint64_t calls;
	};

	inline bool Active = false;
	inline Stat Stats[kSlotCount] = {};

	inline void Reset() {
		std::memset(Stats, 0, sizeof(Stats));
	}

	inline void AddTicks(Slot s, uint64_t dt) {
		Stat& st = Stats[s];
		st.ticks += dt;
		if (dt > st.maxTicks) st.maxTicks = dt;
		st.calls++;
	}

	struct Scope {
		Slot slot;
		uint64_t t0;
		uint64_t excluded;
		bool on;

		__forceinline explicit Scope(Slot s) : slot(s), t0(0), excluded(0), on(Active) {
			if (on) t0 = __rdtsc();
		}
		__forceinline ~Scope() {
			if (on) {
				const uint64_t now = __rdtsc();
				const uint64_t dt = now >= t0 ? (now - t0) : 0ull;
				const uint64_t net = dt > excluded ? (dt - excluded) : 0ull;
				AddTicks(slot, net);
			}
		}
		Scope(const Scope&) = delete;
		Scope& operator=(const Scope&) = delete;
	};

	// Subtracts an inner call (e.g. vanilla RenderPassStandard / RenderPassSkinned) from its enclosing Scope.
	struct ExcludeScope {
		Scope& parent;
		uint64_t t0;
		bool on;

		__forceinline explicit ExcludeScope(Scope& p) : parent(p), t0(0), on(p.on) {
			if (on) t0 = __rdtsc();
		}
		__forceinline ~ExcludeScope() {
			if (on) {
				const uint64_t now = __rdtsc();
				if (now >= t0) parent.excluded += (now - t0);
			}
		}
		ExcludeScope(const ExcludeScope&) = delete;
		ExcludeScope& operator=(const ExcludeScope&) = delete;
	};

} // namespace HookTimer
